/****************************************************************************
 * pnut-os/src/meshcore/mc_say.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The owner's texts, to a node and into a channel (mc_say.h) */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include <pnut/crypto.h>
#include <pnut/log.h>

#include "mc_crypt.h"
#include "mc_traffic.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SAY_RESULT(name) PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_ ## name
#define SAY_REASON(name) PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_ ## name

/* The layer hears of a text's time once in so many ms; so after a restart
 * later ones may have been used, by as many seconds and as long as the layer
 * takes to have it on flash
 */

#define SAY_OWN_MS       60000
#define SAY_UNSURE_S     120

/* A time used that is further ahead of a clock that is known came from one
 * that was wrong, in seconds
 */

#define SAY_AHEAD_S      600

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void say_fails(FAR struct mc_traffic_s *t, uint32_t order,
                      uint8_t reason)
{
  pnut_mesh_provider_report_request_t report;

  memset(&report, 0, sizeof(report));
  report.order  = order;
  report.result = SAY_RESULT(FAILED);
  report.reason = reason;
  mc_report(t->mc, &report);
}

/****************************************************************************
 * Name: say_time
 *
 * Description:
 *   The second that a text carries, which no text before it carried: the
 *   receipt, and the other side's memory of repeats, are made of it.  Over a
 *   restart too, which is why the layer keeps the last.
 *
 *   It is the clock's, where that is later than the last one, and the second
 *   after the last where it is not: with several texts in a second, a clock
 *   put back a little, or one that is not known.
 *
 ****************************************************************************/

static uint32_t say_time(FAR struct mc_traffic_s *t)
{
  FAR struct mc_s *mc = t->mc;
  int64_t clock = mc_wall(mc);
  int64_t last = mc->text_last;
  int64_t limit = SAY_AHEAD_S;

  if (t->say.timed)
    {
      limit += SAY_UNSURE_S;      /* Which the last may be ahead by itself */
    }

  if (mc->clock && last - clock > limit)
    {
      last = clock;
    }
  else
    {
      if (!t->say.timed)
        {
          last += SAY_UNSURE_S;
        }

      last = clock > last ? clock : last + 1;
    }

  t->say.timed  = true;
  mc->text_last = last;
  return (uint32_t)last;
}

static FAR struct mc_say_text_s *say_find(FAR struct mc_traffic_s *t,
                                          uint32_t order)
{
  int i;

  for (i = 0; i < t->say.count; i++)
    {
      if (t->say.texts[i].order == order)
        {
          return &t->say.texts[i];
        }
    }

  return NULL;
}

static void say_forget(FAR struct mc_traffic_s *t, uint32_t order)
{
  FAR struct mc_say_text_s *text = say_find(t, order);
  int after;

  if (text != NULL)
    {
      after = --t->say.count - (text - t->say.texts);
      memmove(text, text + 1, after * sizeof(*text));
      memset(&t->say.texts[t->say.count], 0, sizeof(*text));
    }
}

/****************************************************************************
 * Name: say_queue
 *
 * Description:
 *   A text to the queue, once its node's secret is there, which is asked for
 *   here.
 *
 * Returned Value:
 *   Zero (OK), also while it waits for the secret; or why it fails.
 *
 ****************************************************************************/

static int say_queue(FAR struct mc_traffic_s *t,
                     FAR struct mc_say_text_s *text)
{
  FAR struct mc_peer_s *peer = mc_traffic_keep(t, text->id);
  int ret;

  if (peer == NULL)
    {
      return SAY_REASON(RADIO);
    }

  switch (peer->shared)
    {
      case MC_PEERS_SECRET_NEVER:
        return SAY_REASON(BAD_PEER);

      case MC_PEERS_SECRET_NONE:
        ret = mc_traffic_secret(t, text->id);
        return ret < 0 && ret != -EBUSY ? SAY_REASON(RADIO) : OK;

      default:
        text->queued = true;
        ret = mc_queue_dm(&t->queue, text->order, text->id, mc_now(t->mc));
        return ret < 0 ? SAY_REASON(RADIO) : OK;
    }
}

/****************************************************************************
 * Name: say_node, say_channel
 *
 * Description:
 *   A text to a node, and one into a channel: zero (OK), or why it fails.
 *
 ****************************************************************************/

static int say_node(FAR struct mc_traffic_s *t,
                    FAR const pnut_mesh_provider_text_t *in)
{
  FAR struct mc_say_text_s *text;
  uint8_t plain[MC_TEXT_PLAIN];
  uint8_t id[PNUT_ED25519_PUBLIC];
  int ret;

  if (!mc_node_key(in->peer, id) ||
      memcmp(id, t->mc->pub, sizeof(id)) == 0)
    {
      return SAY_REASON(BAD_PEER);
    }

  ret = mc_text_node_write(0, 0, in->text, plain, sizeof(plain));
  pnut_wipe(plain, sizeof(plain));
  if (ret < 0)
    {
      return SAY_REASON(BAD_TEXT);
    }

  if (t->say.count == MC_QUEUE_TEXTS)
    {
      return SAY_REASON(RADIO);   /* More than the layer may order */
    }

  text = &t->say.texts[t->say.count++];
  memset(text, 0, sizeof(*text));
  text->order = in->order;
  text->time  = say_time(t);
  memcpy(text->id, id, sizeof(text->id));
  strlcpy(text->text, in->text, sizeof(text->text));

  ret = say_queue(t, text);
  if (ret != OK)
    {
      say_forget(t, in->order);
    }

  return ret;
}

static int say_channel(FAR struct mc_traffic_s *t,
                       FAR const pnut_mesh_provider_text_t *in)
{
  FAR const struct mc_channel_s *channel;
  struct mc_packet_sealed_s sealed;
  uint8_t plain[MC_TEXT_PLAIN];
  uint8_t payload[MC_PACKET_PAYLOAD];
  uint8_t raw[MC_QUEUE_DATA];
  int len;
  int i;

  for (i = 0; i < t->mc->nchannels &&
       strcmp(t->mc->channels[i].told.id, in->peer) != 0; i++)
    {
    }

  if (i == t->mc->nchannels)
    {
      return SAY_REASON(BAD_PEER);
    }

  channel = &t->mc->channels[i];
  len = mc_text_channel_write(0, t->mc->name, in->text, plain,
                              sizeof(plain));
  if (len > 0)
    {
      mc_text_channel_write(say_time(t), t->mc->name, in->text, plain,
                            sizeof(plain));
      len = mc_crypt_seal(channel->secret, plain, len, &payload[1],
                          sizeof(payload) - 1);
    }

  pnut_wipe(plain, sizeof(plain));
  if (len < 0)
    {
      return SAY_REASON(BAD_TEXT);
    }

  sealed.to     = channel->hash;
  sealed.from   = 0;
  sealed.len    = (uint8_t)len;
  sealed.sealed = &payload[1];
  len = mc_packet_sealed_write(MC_PACKET_CHANNEL, &sealed, payload,
                               sizeof(payload));
  if (len > 0)
    {
      len = mc_traffic_frame(t, MC_PACKET_CHANNEL, NULL, payload, len, raw);
    }

  if (len < 0 ||
      mc_queue_packet(&t->queue, MC_QUEUE_CHANNEL, in->order, raw, len, 0,
                      mc_now(t->mc)) < 0)
    {
      return SAY_REASON(RADIO);
    }

  return OK;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mc_say_text
 ****************************************************************************/

void mc_say_text(FAR struct mc_traffic_s *t,
                 FAR const pnut_mesh_provider_text_t *in)
{
  int why;

  why = !t->run || !t->mc->identity ? SAY_REASON(NOT_ALLOWED) :
        in->group ? say_channel(t, in) : say_node(t, in);
  if (why != OK)
    {
      pnut_log(&t->mc->module, PNUT_LOG_INFO,
               "A text cannot be sent: reason %d", why);
      say_fails(t, in->order, why);
    }
}

/****************************************************************************
 * Name: mc_say_give_up, mc_say_drop
 ****************************************************************************/

void mc_say_give_up(FAR struct mc_traffic_s *t, uint32_t order)
{
  mc_queue_give_up(&t->queue, order);
  say_forget(t, order);
}

void mc_say_drop(FAR struct mc_traffic_s *t)
{
  memset(t->say.texts, 0, sizeof(t->say.texts));
  t->say.count = 0;
  t->say.owed  = false;
}

/****************************************************************************
 * Name: mc_say_go_on
 ****************************************************************************/

void mc_say_go_on(FAR struct mc_traffic_s *t)
{
  uint32_t order;
  int why;
  int i = 0;

  while (i < t->say.count)
    {
      order = t->say.texts[i].order;
      why   = t->say.texts[i].queued ? OK : say_queue(t, &t->say.texts[i]);
      if (why == OK)
        {
          i++;
        }
      else
        {
          say_forget(t, order);
          say_fails(t, order, why);
        }
    }
}

/****************************************************************************
 * Name: mc_say_make
 ****************************************************************************/

int mc_say_make(FAR struct mc_traffic_s *t, uint32_t order, int attempt,
                bool everyone, FAR struct mc_queue_try_s *out)
{
  FAR struct mc_say_text_s *text = say_find(t, order);
  FAR struct mc_peer_s *peer;
  uint8_t plain[MC_TEXT_PLAIN];
  bool way;
  int len;

  if (text == NULL)
    {
      return -ENOENT;
    }

  peer = mc_peers_find(&t->mc->peers, text->id);
  if (peer == NULL || peer->shared != MC_PEERS_SECRET_MADE)
    {
      return -ENOENT;
    }

  way = !everyone && peer->routed;
  len = mc_text_node_write(text->time, attempt, text->text, plain,
                           sizeof(plain));
  if (len > 0 &&
      mc_crypt_receipt(plain, len, t->mc->pub, out->receipt) < 0)
    {
      len = -EINVAL;
    }

  if (len > 0)
    {
      len = mc_traffic_seal(t, MC_PACKET_TEXT, peer, way, plain, len,
                            out->data);
    }

  pnut_wipe(plain, sizeof(plain));
  if (len < 0)
    {
      return len;
    }

  out->len  = (uint8_t)len;
  out->hops = way ? mc_peers_hops(peer) : -1;
  pnut_log(&t->mc->module, PNUT_LOG_INFO, "A DM: %d bytes, try %d of %d, %s",
           (int)strlen(text->text), attempt + 1, MC_QUEUE_TRIES,
           way ? "along its way" : "to everyone");
  return OK;
}

/****************************************************************************
 * Name: mc_say_told
 ****************************************************************************/

void mc_say_told(FAR struct mc_traffic_s *t,
                 FAR const struct mc_queue_told_s *told)
{
  pnut_mesh_provider_report_request_t report;

  memset(&report, 0, sizeof(report));
  report.order  = told->number;
  report.result = told->result;
  report.reason = told->reason;
  report.wait_s = told->wait_s;
  if (told->result == SAY_RESULT(DELIVERED))
    {
      report.how = PNUT_MESH_PROVIDER_TEXTS_RECEIPT_ACKNOWLEDGED;
    }

  if (told->result == SAY_RESULT(SENT))
    {
      t->say.owed = true;
      t->again    = true;
    }
  else
    {
      say_forget(t, told->number);
    }

  mc_report(t->mc, &report);
}

/****************************************************************************
 * Name: mc_say_run, mc_say_own_told
 ****************************************************************************/

uint32_t mc_say_run(FAR struct mc_traffic_s *t, uint64_t now)
{
  if (!t->say.owed)
    {
      return MC_QUEUE_IDLE;
    }

  if (t->say.told != 0 && now - t->say.told < SAY_OWN_MS)
    {
      return (uint32_t)(t->say.told + SAY_OWN_MS - now);
    }

  mc_say_own_told(t, now);
  mc_own_node(t->mc);
  return MC_QUEUE_IDLE;
}

void mc_say_own_told(FAR struct mc_traffic_s *t, uint64_t now)
{
  t->say.owed = false;
  t->say.told = now;
}
