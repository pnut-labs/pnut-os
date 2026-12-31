/****************************************************************************
 * pnut-os/src/meshcore/mc_traffic.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* What the MeshCore provider hears and sends (RFC 0039): struct mc_ops_s's
 * calls handed to the files that see to them, and what those share
 * (mc_traffic.h).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <pnut/log.h>

#include "mc_crypt.h"
#include "mc_traffic.h"

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* The worker's: a secret shared with a node */

struct traffic_shared_s
{
  int ret;
  uint8_t own[PNUT_ED25519_SECRET];
  uint8_t id[PNUT_ED25519_PUBLIC];
  uint8_t shared[MC_CRYPT_SECRET];
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: traffic_make, traffic_unroute, traffic_send, traffic_told
 *
 * Description:
 *   What the queue calls (struct mc_queue_ops_s).
 *
 ****************************************************************************/

static int traffic_make(FAR void *arg, uint32_t order, int attempt,
                        bool everyone, FAR struct mc_queue_try_s *out)
{
  return mc_say_make(arg, order, attempt, everyone, out);
}

static void traffic_unroute(FAR void *arg, FAR const uint8_t *id)
{
  FAR struct mc_traffic_s *t = arg;
  FAR struct mc_peer_s *peer = mc_peers_find(&t->mc->peers, id);

  if (peer != NULL)
    {
      mc_peers_unroute(peer);
    }
}

static int traffic_send(FAR void *arg, FAR const uint8_t *data, size_t len,
                        bool spare)
{
  FAR struct mc_traffic_s *t = arg;
  struct mc_packet_s packet;
  uint8_t id[MC_PACKET_ID];

  /* A repeater's copy of it is not news */

  if (mc_packet_read(data, len, &packet) >= 0)
    {
      mc_packet_id(&packet, id);
      mc_seen_before(&t->seen, id);
    }

  return mc_send(t->mc, data, len, spare);
}

static void traffic_told(FAR void *arg,
                         FAR const struct mc_queue_told_s *told)
{
  FAR struct mc_traffic_s *t = arg;
  FAR struct mc_traffic_reply_s *reply;

  switch (told->kind)
    {
      case MC_QUEUE_REPLY:
        reply       = &t->replies[told->number];
        reply->used = false;
        if (reply->answers &&
            told->result == PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_FAILED)
          {
            mc_seen_unanswer(&t->seen, reply->packet);
          }
        break;

      case MC_QUEUE_DM:
      case MC_QUEUE_CHANNEL:
        mc_say_told(t, told);
        break;

      default:
        mc_announce_told(t, told);
        break;
    }
}

static const struct mc_queue_ops_s g_traffic_queue =
{
  .make    = traffic_make,
  .unroute = traffic_unroute,
  .send    = traffic_send,
  .told    = traffic_told,
};

/****************************************************************************
 * Name: traffic_drop
 *
 * Description:
 *   All that is under way is over, unreported.  What was heard and sent
 *   stays known; what was to be answered still is not.
 *
 ****************************************************************************/

static void traffic_drop(FAR struct mc_traffic_s *t)
{
  int i;

  for (i = 0; i < MC_QUEUE_PACKETS; i++)
    {
      if (t->replies[i].used && t->replies[i].answers)
        {
          mc_seen_unanswer(&t->seen, t->replies[i].packet);
        }
    }

  mc_queue_drop(&t->queue);
  mc_hear_drop(t);
  mc_say_drop(t);
  mc_announce_drop(t);
  memset(t->replies, 0, sizeof(t->replies));
  memset(t->secrets, 0, sizeof(t->secrets));
  t->know = false;
}

/****************************************************************************
 * Name: traffic_run, ...
 *
 * Description:
 *   What mc.c calls (struct mc_ops_s).
 *
 ****************************************************************************/

static void traffic_run(FAR void *arg)
{
  FAR struct mc_traffic_s *t = arg;

  t->run = true;
  mc_announce_near(t);
  mc_traffic_go(t);
}

static void traffic_stop(FAR void *arg)
{
  FAR struct mc_traffic_s *t = arg;

  t->run = false;
  traffic_drop(t);
  mc_traffic_go(t);
}

static void traffic_renewed(FAR void *arg)
{
  FAR struct mc_traffic_s *t = arg;

  traffic_drop(t);
  if (t->run)
    {
      mc_announce_near(t);
    }

  mc_traffic_go(t);
}

static void traffic_radio(FAR void *arg, bool on)
{
  FAR struct mc_traffic_s *t = arg;

  t->on = on;
  if (on)
    {
      t->warned = false;
    }

  mc_queue_radio(&t->queue, on);
  if (on && t->preset != t->mc->preset)
    {
      /* Others hear us there than before.  The first is the start's */

      if (t->preset != NULL)
        {
          mc_announce_near(t);
        }

      t->preset = t->mc->preset;
    }

  mc_traffic_go(t);
}

static void traffic_allowed(FAR void *arg, bool allowed)
{
  FAR struct mc_traffic_s *t = arg;

  if (allowed)
    {
      mc_queue_allowed(&t->queue);
    }

  mc_traffic_go(t);
}

static void traffic_clock(FAR void *arg, bool known)
{
  mc_traffic_go(arg);
}

static void traffic_settings(FAR void *arg)
{
  mc_traffic_go(arg);
}

static void traffic_heard(FAR void *arg,
                          FAR const pnut_radio_packet_t *packet)
{
  mc_hear_packet(arg, packet);
  mc_traffic_go(arg);
}

static void traffic_answer(FAR void *arg, int result, uint32_t air_us,
                           uint32_t wait_s)
{
  FAR struct mc_traffic_s *t = arg;

  switch (result)
    {
      case PNUT_RADIO_ERROR_CODE_BAND:
      case PNUT_RADIO_ERROR_CODE_POWER:
      case PNUT_RADIO_ERROR_CODE_CONFIG:
      case PNUT_RADIO_ERROR_CODE_FAILED:
        if (!t->warned)
          {
            t->warned = true;
            pnut_log(&t->mc->module, PNUT_LOG_WARNING,
                     "Nothing can be sent: the settings do not fit, or the "
                     "radio failed (code %d)", result);
          }
        break;

      default:
        break;
    }

  mc_queue_answer(&t->queue, result, air_us, wait_s, mc_now(t->mc));
  mc_traffic_go(t);
}

static void traffic_text(FAR void *arg,
                         FAR const pnut_mesh_provider_text_t *in)
{
  mc_say_text(arg, in);
  mc_traffic_go(arg);
}

static void traffic_give_up(FAR void *arg, uint32_t order)
{
  mc_say_give_up(arg, order);
  mc_traffic_go(arg);
}

static void traffic_stored(FAR void *arg, FAR const char *key, bool kept)
{
  mc_hear_stored(arg, key, kept);
  mc_traffic_go(arg);
}

static void traffic_advertise(FAR void *arg, uint32_t order, bool neighbours)
{
  mc_announce_order(arg, order, neighbours);
  mc_traffic_go(arg);
}

static void traffic_received(FAR void *arg, uint32_t number, bool taken)
{
  mc_hear_received(arg, number, taken);
  mc_traffic_go(arg);
}

/****************************************************************************
 * Name: traffic_expired, traffic_arm
 ****************************************************************************/

static void traffic_expired(FAR struct pnut_loop_s *loop,
                            FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct mc_traffic_s *t = arg;

  t->timer = NULL;
  mc_traffic_go(t);
}

static void traffic_arm(FAR struct mc_traffic_s *t, uint32_t wait)
{
  int ret;

  if (t->timer != NULL)
    {
      pnut_timer_cancel(t->mc->module.loop, t->timer);
      t->timer = NULL;
    }

  if (wait == MC_QUEUE_IDLE)
    {
      return;
    }

  ret = pnut_timer_start(t->mc->module.loop, wait, 0, traffic_expired, t,
                         &t->timer);
  if (ret < 0)
    {
      t->timer = NULL;
      pnut_log(&t->mc->module, PNUT_LOG_ERROR, "No timer: %d", ret);
    }
}

/****************************************************************************
 * Name: traffic_shared_run, traffic_shared_done
 ****************************************************************************/

static void traffic_shared_run(FAR void *body)
{
  FAR struct traffic_shared_s *work = body;

  work->ret = mc_crypt_shared(work->own, work->id, work->shared);
}

static void traffic_shared_done(FAR struct mc_s *mc, FAR void *body)
{
  FAR struct mc_traffic_s *t = mc->traffic;
  FAR struct traffic_shared_s *work = body;
  int i;

  for (i = 0; i < MC_WORKS + 1; i++)
    {
      if (t->secrets[i].used &&
          memcmp(t->secrets[i].id, work->id, sizeof(work->id)) == 0)
        {
          t->secrets[i].used = false;
        }
    }

  mc_peers_secret(&mc->peers, work->id, work->ret < 0 ? NULL : work->shared);
  mc_hear_go_on(t);
  mc_say_go_on(t);
  mc_traffic_go(t);
}

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct mc_ops_s g_mc_traffic =
{
  .run       = traffic_run,
  .stop      = traffic_stop,
  .renewed   = traffic_renewed,
  .radio     = traffic_radio,
  .allowed   = traffic_allowed,
  .clock     = traffic_clock,
  .settings  = traffic_settings,
  .heard     = traffic_heard,
  .answer    = traffic_answer,
  .text      = traffic_text,
  .give_up   = traffic_give_up,
  .stored    = traffic_stored,
  .advertise = traffic_advertise,
  .received  = traffic_received,
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mc_traffic_new, mc_traffic_free
 ****************************************************************************/

FAR struct mc_traffic_s *mc_traffic_new(FAR struct mc_s *mc)
{
  FAR struct mc_traffic_s *t = calloc(1, sizeof(*t));

  if (t != NULL)
    {
      t->mc = mc;
      mc_queue_init(&t->queue, &g_traffic_queue, t);
      mc_seen_init(&t->seen);
    }

  return t;
}

void mc_traffic_free(FAR struct mc_traffic_s *t)
{
  traffic_arm(t, MC_QUEUE_IDLE);
  pnut_wipe(t, sizeof(*t));
  free(t);
}

/****************************************************************************
 * Name: mc_traffic_go
 ****************************************************************************/

void mc_traffic_go(FAR struct mc_traffic_s *t)
{
  uint32_t wait;
  uint32_t next;
  uint64_t now;

  t->again = true;
  if (t->going)
    {
      return;
    }

  t->going = true;
  do
    {
      t->again = false;
      now  = mc_now(t->mc);
      wait = mc_queue_run(&t->queue, now);
      next = mc_announce_run(t, now);
      wait = next < wait ? next : wait;
      next = mc_say_run(t, now);
      wait = next < wait ? next : wait;
      if (t->know)
        {
          t->know = false;
          mc_know(t->mc);
        }
    }
  while (t->again);

  t->going = false;
  traffic_arm(t, wait);
}

/****************************************************************************
 * Name: mc_traffic_secret
 ****************************************************************************/

int mc_traffic_secret(FAR struct mc_traffic_s *t, FAR const uint8_t *id)
{
  FAR struct mc_traffic_secret_s *place = NULL;
  struct traffic_shared_s work;
  int ret;
  int i;

  for (i = 0; i < MC_WORKS + 1; i++)
    {
      if (!t->secrets[i].used)
        {
          place = &t->secrets[i];
        }
      else if (memcmp(t->secrets[i].id, id, sizeof(t->secrets[i].id)) == 0)
        {
          return OK;
        }
    }

  if (place == NULL)
    {
      return -EBUSY;
    }

  memset(&work, 0, sizeof(work));
  memcpy(work.own, t->mc->secret, sizeof(work.own));
  memcpy(work.id, id, sizeof(work.id));
  ret = mc_work(t->mc, true, traffic_shared_run, traffic_shared_done, &work,
                sizeof(work));
  pnut_wipe(&work, sizeof(work));
  if (ret < 0)
    {
      return ret;
    }

  place->used = true;
  memcpy(place->id, id, sizeof(place->id));
  return OK;
}

/****************************************************************************
 * Name: mc_traffic_keep
 ****************************************************************************/

FAR struct mc_peer_s *mc_traffic_keep(FAR struct mc_traffic_s *t,
                                      FAR const uint8_t *id)
{
  FAR struct mc_peer_s *peer = mc_peers_keep(&t->mc->peers, id);

  if (peer == NULL)
    {
      mc_peers_mark(&t->mc->peers);
      peer    = mc_peers_keep(&t->mc->peers, id);
      t->know = true;
    }

  return peer;
}

/****************************************************************************
 * Name: mc_traffic_frame, mc_traffic_seal
 ****************************************************************************/

int mc_traffic_frame(FAR struct mc_traffic_s *t, uint8_t type,
                     FAR const struct mc_peer_s *along,
                     FAR const uint8_t *payload, size_t len,
                     FAR uint8_t *raw)
{
  FAR const struct mc_preset_s *preset = t->mc->preset;
  struct mc_packet_s packet;

  memset(&packet, 0, sizeof(packet));
  packet.type    = type;
  packet.len     = (uint8_t)len;
  packet.payload = payload;
  if (along != NULL)
    {
      packet.way     = MC_PACKET_DIRECT;
      packet.pathlen = along->path_len;
      packet.path    = along->path;
    }
  else
    {
      /* A text may be ordered before the radio was ever open */

      if (preset == NULL)
        {
          preset = mc_preset_find(t->mc->settings.values.preset);
        }

      packet.way     = MC_PACKET_FLOOD;
      packet.pathlen = mc_packet_pathlen(0, preset != NULL ?
                                         preset->hash_size : 1);
    }

  return mc_packet_write(&packet, raw, MC_QUEUE_DATA);
}

int mc_traffic_seal(FAR struct mc_traffic_s *t, uint8_t type,
                    FAR const struct mc_peer_s *peer, bool way,
                    FAR const uint8_t *plain, size_t len, FAR uint8_t *raw)
{
  struct mc_packet_sealed_s sealed;
  uint8_t payload[MC_PACKET_PAYLOAD];
  int ret;

  ret = mc_crypt_seal(peer->secret, plain, len, &payload[2],
                      sizeof(payload) - 2);
  if (ret < 0)
    {
      return ret;
    }

  sealed.to     = peer->id[0];
  sealed.from   = t->mc->pub[0];
  sealed.len    = (uint8_t)ret;
  sealed.sealed = &payload[2];
  ret = mc_packet_sealed_write(type, &sealed, payload, sizeof(payload));
  if (ret < 0)
    {
      return ret;
    }

  return mc_traffic_frame(t, type, way ? peer : NULL, payload, ret, raw);
}

/****************************************************************************
 * Name: mc_traffic_reply
 ****************************************************************************/

void mc_traffic_reply(FAR struct mc_traffic_s *t, FAR const uint8_t *raw,
                      size_t len, uint64_t when, FAR const uint8_t *answers)
{
  FAR struct mc_traffic_reply_s *reply;
  uint64_t now = mc_now(t->mc);
  int i;

  for (i = 0; i < MC_QUEUE_PACKETS && t->replies[i].used; i++)
    {
    }

  if (i == MC_QUEUE_PACKETS ||
      (answers != NULL && mc_seen_answered(&t->seen, answers, now)) ||
      mc_queue_packet(&t->queue, MC_QUEUE_REPLY, i, raw, len, when, now) < 0)
    {
      return;
    }

  reply          = &t->replies[i];
  reply->used    = true;
  reply->answers = answers != NULL;
  if (answers != NULL)
    {
      memcpy(reply->packet, answers, sizeof(reply->packet));
      mc_seen_answer(&t->seen, answers, now);
    }
}

/****************************************************************************
 * Name: mc_traffic_random
 ****************************************************************************/

void mc_traffic_random(FAR struct mc_traffic_s *t, FAR void *buf,
                       size_t len)
{
  if (t->mc->config.random(buf, len) < 0)
    {
      memset(buf, 0, len);
    }
}
