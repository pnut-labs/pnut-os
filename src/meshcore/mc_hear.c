/****************************************************************************
 * pnut-os/src/meshcore/mc_hear.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* What the MeshCore provider does with a packet heard (mc_hear.h).
 *
 * The first thing that is not right ends it, without a word: most packets
 * are somebody else's.  A packet names the two sides by a byte each, so the
 * secret that opens it tells who sent it; and since the check that says so
 * is of two bytes, one in 65,536 opens with a wrong one.  Then its inside
 * makes no sense, and the next node, or channel, with that byte is tried.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include <pnut/log.h>
#include <pnut/node.h>

#include "mc_advert.h"
#include "mc_crypt.h"
#include "mc_traffic.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* What goes back waits so long after the end of the packet it is for, in ms:
 * its sender listens again by then.  A receipt; a returned path for one that
 * came by everyone; one for a receipt that came so though we have a way.
 */

#define HEAR_RECEIPT_MS   200
#define HEAR_RETURNED_MS  500
#define HEAR_WAY_MS       3000

/* A receipt's bytes on the air: the value, the try's number, a random one */

#define HEAR_RECEIPT      (MC_PACKET_RECEIPT + 2)
#define HEAR_NOTHING      4       /* Random bytes in the place of one */

/* The log is told of the packets passed over so often, at most, in ms */

#define HEAR_TOLD_MS      60000

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* The worker's: an advert's signature looked at, then what is told of it */

struct hear_advert_s
{
  int ret;
  uint32_t time;
  uint8_t key[PNUT_ED25519_PUBLIC];
  uint8_t signature[PNUT_ED25519_SIGNATURE];
  uint8_t packet[MC_PACKET_ID];
  uint8_t len;
  uint8_t app[MC_PACKET_APP];
  bool shared;
  uint8_t hops;
  int32_t rssi_dbm;
  int32_t snr_cdb;
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A packet that was nothing for us: counted, and the count in the log now
 * and then
 */

static void hear_passed(FAR struct mc_traffic_s *t)
{
  uint64_t now = mc_now(t->mc);

  t->hear.passed++;
  if (t->hear.passed_told == 0 ||
      now - t->hear.passed_told >= HEAR_TOLD_MS)
    {
      pnut_log(&t->mc->module, PNUT_LOG_DEBUG,
               "Packets passed over since the last word of it: %lu",
               (unsigned long)t->hear.passed);
      t->hear.passed      = 0;
      t->hear.passed_told = now;
    }
}

/* A packet's end, as Radio says it: never one still to come */

static uint64_t hear_ended(FAR struct mc_traffic_s *t,
                           FAR const pnut_radio_packet_t *in)
{
  uint64_t now = mc_now(t->mc);

  return in->ended_ms < now ? in->ended_ms : now;
}

/****************************************************************************
 * Name: hear_way_back
 *
 * Description:
 *   A returned path to a node, along the way to it: how a packet of its
 *   came, and nothing more.  answers is that packet's identity, if this is
 *   the answer to it, or NULL.
 *
 ****************************************************************************/

static void hear_way_back(FAR struct mc_traffic_s *t,
                          FAR const struct mc_peer_s *peer,
                          FAR const struct mc_packet_s *packet,
                          uint64_t when, FAR const uint8_t *answers)
{
  struct mc_packet_returned_s returned;
  uint8_t plain[MC_PACKET_PLAIN];
  uint8_t raw[MC_QUEUE_DATA];
  uint8_t nothing[HEAR_NOTHING];
  int len;

  mc_traffic_random(t, nothing, sizeof(nothing));
  returned.pathlen = packet->pathlen;
  returned.path    = packet->path;
  returned.extra   = MC_PACKET_EXTRA_NONE;
  returned.bytes   = nothing;
  returned.len     = sizeof(nothing);
  len = mc_packet_returned_write(&returned, plain, sizeof(plain));
  if (len > 0)
    {
      len = mc_traffic_seal(t, MC_PACKET_RETURNED, peer, true, plain, len,
                            raw);
    }

  if (len > 0)
    {
      mc_traffic_reply(t, raw, len, when, answers);
    }
}

/****************************************************************************
 * Name: hear_receipt
 *
 * Description:
 *   A receipt sent alone.  Come by everyone, though we have a way to its
 *   node, it says that the node has none to us: it is told ours.
 *
 ****************************************************************************/

static bool hear_receipt(FAR struct mc_traffic_s *t,
                         FAR const pnut_radio_packet_t *in,
                         FAR const struct mc_packet_s *packet)
{
  FAR const uint8_t *receipt = mc_packet_receipt(packet);
  FAR const uint8_t *id;
  FAR struct mc_peer_s *peer;

  if (receipt == NULL)
    {
      return false;
    }

  id = mc_queue_receipt(&t->queue, receipt, mc_now(t->mc));
  if (id == NULL)
    {
      return false;
    }

  peer = mc_peers_find(&t->mc->peers, id);
  if (peer != NULL && peer->routed &&
      peer->shared == MC_PEERS_SECRET_MADE && mc_packet_flooded(packet))
    {
      hear_way_back(t, peer, packet, hear_ended(t, in) + HEAR_WAY_MS, NULL);
    }

  return true;
}

/****************************************************************************
 * Name: hear_text_add
 *
 * Description:
 *   A text to the layer, and its place here: in that of the oldest where
 *   there is none, which the layer has said nothing of for longest.
 *
 * Returned Value:
 *   Its place, to fill in; NULL when the layer has no room for it.
 *
 ****************************************************************************/

static FAR struct mc_hear_text_s *
hear_text_add(FAR struct mc_traffic_s *t,
              FAR const pnut_mesh_provider_received_request_t *in,
              FAR const uint8_t *packet)
{
  FAR struct mc_hear_text_s *text = &t->hear.texts[0];
  uint32_t number = ++t->hear.number;
  int i;

  if (mc_received(t->mc, in, number) < 0)
    {
      mc_seen_forget(&t->seen, packet);
      return NULL;
    }

  for (i = 1; i < MC_HEAR_TEXTS; i++)
    {
      if (t->hear.texts[i].number < text->number)
        {
          text = &t->hear.texts[i];
        }
    }

  memset(text, 0, sizeof(*text));
  text->number = number;
  text->group  = in->group;
  strlcpy(text->key, in->key, sizeof(text->key));
  memcpy(text->packet, packet, sizeof(text->packet));
  return text;
}

/* What the log says of a text: what it is, never whose */

static void hear_logged(FAR struct mc_traffic_s *t, FAR const char *what,
                        FAR const struct mc_text_s *text,
                        FAR const struct mc_packet_s *packet)
{
  if (mc_packet_flooded(packet))
    {
      pnut_log(&t->mc->module, PNUT_LOG_INFO, "%s came: %d bytes, %d hops",
               what, text->len, mc_packet_hops(packet->pathlen));
    }
  else
    {
      pnut_log(&t->mc->module, PNUT_LOG_INFO, "%s came: %d bytes, direct",
               what, text->len);
    }
}

/* What a text, or a node, is told with besides: how it was heard.  Of one
 * that came along a way nobody knows the hops.
 */

#define HEAR_SIGNAL(out, in, packet) \
  do \
    { \
      (out)->has_hops     = mc_packet_flooded(packet); \
      (out)->hops         = mc_packet_flooded(packet) ? \
                            mc_packet_hops((packet)->pathlen) : 0; \
      (out)->has_rssi_dbm = true; \
      (out)->rssi_dbm     = (in)->rssi_dbm; \
      (out)->has_snr_cdb  = true; \
      (out)->snr_cdb      = (in)->snr_cdb; \
    } \
  while (0)

/****************************************************************************
 * Name: hear_node_text, hear_returned
 *
 * Description:
 *   A packet that a node's secret opened, as each of the two things it may
 *   be: whether it can be read so, and all is done about it.  The node's id
 *   is a copy: its place may be another's after this.
 *
 ****************************************************************************/

static bool hear_node_text(FAR struct mc_traffic_s *t,
                           FAR const pnut_radio_packet_t *in,
                           FAR const struct mc_packet_s *packet,
                           FAR const uint8_t *id, FAR const uint8_t *plain,
                           size_t len)
{
  FAR struct mc_hear_text_s *kept;
  pnut_mesh_provider_received_request_t out;
  struct mc_text_s text;
  uint8_t identity[MC_PACKET_ID];

  if (mc_text_node_read(plain, len, &text) < 0)
    {
      return false;
    }

  mc_peers_use(&t->mc->peers, id);

  memset(&out, 0, sizeof(out));
  mc_node_id(id, out.peer);
  mc_text_clean(text.body, text.bodylen, true, out.text, sizeof(out.text));
  mc_text_node_key(id, &text, out.key);
  out.sent = text.time;
  HEAR_SIGNAL(&out, in, packet);
  hear_logged(t, "A DM", &text, packet);

  mc_packet_id(packet, identity);
  kept = hear_text_add(t, &out, identity);
  if (kept != NULL)
    {
      memcpy(kept->from, id, sizeof(kept->from));
      mc_crypt_receipt(plain, len, id, kept->receipt);
      kept->attempt = text.attempt;
      kept->flooded = mc_packet_flooded(packet);
      kept->pathlen = packet->pathlen;
      kept->ended   = hear_ended(t, in);
      memcpy(kept->path, packet->path,
             mc_packet_path_bytes(packet->pathlen));
    }

  return true;
}

static bool hear_returned(FAR struct mc_traffic_s *t,
                          FAR const pnut_radio_packet_t *in,
                          FAR const struct mc_packet_s *packet,
                          FAR const uint8_t *id, FAR const uint8_t *plain,
                          size_t len)
{
  struct mc_packet_returned_s returned;
  pnut_mesh_provider_heard_request_t out;
  FAR struct mc_peer_s *peer;
  uint8_t identity[MC_PACKET_ID];

  if (mc_packet_returned_read(plain, len, &returned) < 0)
    {
      return false;
    }

  peer = mc_peers_use(&t->mc->peers, id);
  mc_peers_route(peer, returned.pathlen, returned.path);
  mc_queue_route(&t->queue, id);
  if (returned.extra == MC_PACKET_EXTRA_RECEIPT)
    {
      mc_queue_receipt(&t->queue, returned.bytes, mc_now(t->mc));
    }

  if (mc_packet_flooded(packet))
    {
      mc_packet_id(packet, identity);
      hear_way_back(t, peer, packet, hear_ended(t, in) + HEAR_RETURNED_MS,
                    identity);
    }

  memset(&out, 0, sizeof(out));
  mc_node_id(id, out.id);
  HEAR_SIGNAL(&out, in, packet);
  mc_heard(t->mc, &out);
  return true;
}

/****************************************************************************
 * Name: hear_from_node
 *
 * Description:
 *   A packet from one node to another, both named by a byte: ours, if a
 *   node we know has the secret that opens it.  Those whose secret is known
 *   are tried first; then the others', one made after another, and the
 *   packet waits.
 *
 ****************************************************************************/

static void hear_from_node(FAR struct mc_traffic_s *t,
                           FAR const pnut_radio_packet_t *in,
                           FAR const struct mc_packet_s *packet)
{
  struct mc_packet_sealed_s sealed;
  uint8_t plain[MC_PACKET_PLAIN];
  uint8_t from[PNUT_ED25519_PUBLIC];
  uint8_t id[PNUT_ED25519_PUBLIC];
  FAR struct mc_peer_s *peer = NULL;
  bool unmade = false;
  bool read = false;
  int len;
  int i;

  if (mc_packet_sealed_read(packet, &sealed) < 0 ||
      sealed.to != t->mc->pub[0])
    {
      hear_passed(t);
      return;
    }

  while (!read &&
         (peer = mc_peers_next(&t->mc->peers, sealed.from, peer)) != NULL)
    {
      if (peer->shared == MC_PEERS_SECRET_NONE && !unmade)
        {
          unmade = true;
          memcpy(id, peer->id, sizeof(id));
        }

      len = peer->shared != MC_PEERS_SECRET_MADE ? -EBADMSG :
            mc_crypt_open(peer->secret, sealed.sealed, sealed.len, plain,
                          sizeof(plain));
      if (len > 0)
        {
          memcpy(from, peer->id, sizeof(from));
          read = packet->type == MC_PACKET_TEXT ?
                 hear_node_text(t, in, packet, from, plain, len) :
                 hear_returned(t, in, packet, from, plain, len);
        }
    }

  pnut_wipe(plain, sizeof(plain));
  if (read)
    {
      return;
    }

  if (!unmade)
    {
      hear_passed(t);
      return;
    }

  for (i = 0; i < MC_HEAR_PACKETS && t->hear.waits[i]; i++)
    {
    }

  if (i < MC_HEAR_PACKETS && mc_traffic_secret(t, id) >= 0)
    {
      t->hear.waits[i]   = true;
      t->hear.packets[i] = *in;
      return;
    }

  /* Another repeater's copy of it has its chance */

  mc_packet_id(packet, id);
  mc_seen_forget(&t->seen, id);
}

/****************************************************************************
 * Name: hear_channel
 *
 * Description:
 *   A text into a channel, if one of ours has the key that opens it.
 *
 ****************************************************************************/

static bool hear_channel_text(FAR struct mc_traffic_s *t,
                              FAR const pnut_radio_packet_t *in,
                              FAR const struct mc_packet_s *packet,
                              FAR const struct mc_channel_s *channel,
                              FAR const uint8_t *plain, size_t len)
{
  pnut_mesh_provider_received_request_t out;
  struct mc_text_s text;
  uint8_t identity[MC_PACKET_ID];

  if (mc_text_channel_read(plain, len, &text) < 0)
    {
      return false;
    }

  memset(&out, 0, sizeof(out));
  strlcpy(out.peer, channel->told.id, sizeof(out.peer));
  out.group = true;
  mc_text_clean(text.text, text.namelen, false, out.sender,
                sizeof(out.sender));
  mc_text_clean(text.body, text.bodylen, true, out.text, sizeof(out.text));
  mc_text_channel_key(channel->told.id, &text, out.key);
  out.sent = text.time;
  HEAR_SIGNAL(&out, in, packet);
  hear_logged(t, "A channel's text", &text, packet);

  mc_packet_id(packet, identity);
  hear_text_add(t, &out, identity);
  return true;
}

static void hear_channel(FAR struct mc_traffic_s *t,
                         FAR const pnut_radio_packet_t *in,
                         FAR const struct mc_packet_s *packet)
{
  FAR const struct mc_channel_s *channel;
  struct mc_packet_sealed_s sealed;
  uint8_t plain[MC_PACKET_PLAIN];
  bool read = false;
  int len;
  int i;

  if (mc_packet_sealed_read(packet, &sealed) < 0)
    {
      hear_passed(t);
      return;
    }

  for (i = 0; !read && i < t->mc->nchannels; i++)
    {
      channel = &t->mc->channels[i];
      if (channel->hash != sealed.to)
        {
          continue;
        }

      len = mc_crypt_open(channel->secret, sealed.sealed, sealed.len, plain,
                          sizeof(plain));
      read = len > 0 &&
             hear_channel_text(t, in, packet, channel, plain, len);
    }

  pnut_wipe(plain, sizeof(plain));
  if (!read)
    {
      hear_passed(t);
    }
}

/****************************************************************************
 * Name: hear_advert, hear_advert_run, hear_advert_done
 *
 * Description:
 *   A node that tells of itself.  Its signature is slow to look at, so one
 *   that is no news is passed over before that.
 *
 ****************************************************************************/

static bool hear_news(FAR struct mc_traffic_s *t, FAR const uint8_t *key,
                      uint32_t time)
{
  FAR struct mc_peer_s *peer = mc_peers_find(&t->mc->peers, key);

  return peer == NULL || time > peer->announced;
}

static void hear_advert_run(FAR void *body)
{
  FAR struct hear_advert_s *work = body;

  work->ret = mc_crypt_verify(work->key, work->time, work->app, work->len,
                              work->signature);
}

static void hear_advert_done(FAR struct mc_s *mc, FAR void *body)
{
  FAR struct mc_traffic_s *t = mc->traffic;
  FAR struct hear_advert_s *work = body;
  pnut_mesh_provider_heard_request_t out;
  FAR struct mc_peer_s *peer;
  struct mc_advert_s advert;

  if (work->ret < 0 || !hear_news(t, work->key, work->time) ||
      mc_advert_read(work->app, work->len, &advert) < 0)
    {
      hear_passed(t);
      return;
    }

  memset(&out, 0, sizeof(out));
  mc_node_id(work->key, out.id);
  strlcpy(out.name, advert.name, sizeof(out.name));
  out.kind      = advert.kind;
  out.announced = work->time;
  if (!work->shared)
    {
      out.has_hops     = true;
      out.hops         = work->hops;
      out.has_rssi_dbm = true;
      out.rssi_dbm     = work->rssi_dbm;
      out.has_snr_cdb  = true;
      out.snr_cdb      = work->snr_cdb;
    }

  if (mc_heard(mc, &out) < 0)
    {
      mc_seen_forget(&t->seen, work->packet);
      return;
    }

  peer = mc_peers_use(&mc->peers, work->key);
  if (peer != NULL)
    {
      mc_peers_announced(peer, work->time);
    }
}

static void hear_advert(FAR struct mc_traffic_s *t,
                        FAR const pnut_radio_packet_t *in,
                        FAR const struct mc_packet_s *packet)
{
  struct mc_packet_advert_s advert;
  struct hear_advert_s work;

  if (mc_packet_advert_read(packet, &advert) < 0 ||
      memcmp(advert.key, t->mc->pub, sizeof(t->mc->pub)) == 0 ||
      !hear_news(t, advert.key, advert.time))
    {
      hear_passed(t);
      return;
    }

  memset(&work, 0, sizeof(work));
  work.time     = advert.time;
  work.len      = advert.len;
  work.shared   = mc_packet_shared(packet);
  work.hops     = mc_packet_hops(packet->pathlen);
  work.rssi_dbm = in->rssi_dbm;
  work.snr_cdb  = in->snr_cdb;
  memcpy(work.key, advert.key, sizeof(work.key));
  memcpy(work.signature, advert.signature, sizeof(work.signature));
  memcpy(work.app, advert.app, advert.len);
  mc_packet_id(packet, work.packet);
  if (mc_work(t->mc, false, hear_advert_run, hear_advert_done, &work,
              sizeof(work)) < 0)
    {
      mc_seen_forget(&t->seen, work.packet);
    }
}

/****************************************************************************
 * Name: hear_answer
 *
 * Description:
 *   The receipt of a text that is on flash: inside a returned path, to
 *   everyone, for one that came so; else alone, along the way to its sender,
 *   or to everyone without one.
 *
 ****************************************************************************/

static void hear_answer(FAR struct mc_traffic_s *t,
                        FAR const struct mc_hear_text_s *text)
{
  FAR const struct mc_peer_s *peer = mc_traffic_keep(t, text->from);
  struct mc_packet_returned_s returned;
  uint8_t plain[MC_PACKET_PLAIN];
  uint8_t raw[MC_QUEUE_DATA];
  uint8_t receipt[HEAR_RECEIPT];
  int len;

  if (peer == NULL)
    {
      return;
    }

  memcpy(receipt, text->receipt, sizeof(text->receipt));
  receipt[MC_PACKET_RECEIPT] = text->attempt;
  mc_traffic_random(t, &receipt[MC_PACKET_RECEIPT + 1], 1);
  if (!text->flooded)
    {
      len = mc_traffic_frame(t, MC_PACKET_ACK, peer->routed ? peer : NULL,
                             receipt, sizeof(receipt), raw);
    }
  else if (peer->shared != MC_PEERS_SECRET_MADE)
    {
      return;                     /* It has gone, and come back, since */
    }
  else
    {
      returned.pathlen = text->pathlen;
      returned.path    = text->path;
      returned.extra   = MC_PACKET_EXTRA_RECEIPT;
      returned.bytes   = receipt;
      returned.len     = sizeof(receipt);
      len = mc_packet_returned_write(&returned, plain, sizeof(plain));
      if (len > 0)
        {
          len = mc_traffic_seal(t, MC_PACKET_RETURNED, peer, false, plain,
                                len, raw);
        }
    }

  if (len > 0)
    {
      mc_traffic_reply(t, raw, len, text->ended + HEAR_RECEIPT_MS,
                       text->packet);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mc_hear_packet
 ****************************************************************************/

void mc_hear_packet(FAR struct mc_traffic_s *t,
                    FAR const pnut_radio_packet_t *in)
{
  struct mc_packet_s packet;
  uint8_t id[MC_PACKET_ID];

  if (!t->run || in->crc_error ||
      mc_packet_read(in->data.bytes, in->data.size, &packet) < 0)
    {
      hear_passed(t);
      return;
    }

  /* On its way to somebody, or to us: the last repeater brings it again, so
   * it is not remembered.  A receipt counts all the same.
   */

  if (mc_packet_on_its_way(&packet))
    {
      if (packet.type != MC_PACKET_ACK || !hear_receipt(t, in, &packet))
        {
          hear_passed(t);
        }

      return;
    }

  /* One that was answered lately is nobody's either: a text, or a returned
   * path, which would bring an old way back
   */

  mc_packet_id(&packet, id);
  if (!mc_packet_whole(&packet) || mc_seen_before(&t->seen, id) ||
      mc_seen_answered(&t->seen, id, mc_now(t->mc)))
    {
      hear_passed(t);
      return;
    }

  switch (packet.type)
    {
      case MC_PACKET_TEXT:
      case MC_PACKET_RETURNED:
        hear_from_node(t, in, &packet);
        break;

      case MC_PACKET_CHANNEL:
        hear_channel(t, in, &packet);
        break;

      case MC_PACKET_ADVERT:
        hear_advert(t, in, &packet);
        break;

      default:
        if (!hear_receipt(t, in, &packet))
          {
            hear_passed(t);
          }
        break;
    }
}

/****************************************************************************
 * Name: mc_hear_go_on
 ****************************************************************************/

void mc_hear_go_on(FAR struct mc_traffic_s *t)
{
  pnut_radio_packet_t in;
  struct mc_packet_s packet;
  int i;

  for (i = 0; i < MC_HEAR_PACKETS; i++)
    {
      if (t->hear.waits[i])
        {
          /* Its place is free for it, if it has to wait for another node's
           * secret
           */

          in = t->hear.packets[i];
          t->hear.waits[i] = false;
          if (mc_packet_read(in.data.bytes, in.data.size, &packet) >= 0)
            {
              hear_from_node(t, &in, &packet);
            }
        }
    }
}

/****************************************************************************
 * Name: mc_hear_received, mc_hear_stored
 ****************************************************************************/

void mc_hear_received(FAR struct mc_traffic_s *t, uint32_t number,
                      bool taken)
{
  FAR struct mc_hear_text_s *text = NULL;
  int i;

  for (i = 0; i < MC_HEAR_TEXTS; i++)
    {
      if (t->hear.texts[i].number == number)
        {
          text = &t->hear.texts[i];
        }
    }

  if (text == NULL)
    {
      return;
    }

  if (!taken)
    {
      mc_seen_forget(&t->seen, text->packet);
      text->number = 0;
      return;
    }

  /* The receipt of the newest try will do for all of them */

  for (i = 0; i < MC_HEAR_TEXTS; i++)
    {
      if (t->hear.texts[i].number < number &&
          strcmp(t->hear.texts[i].key, text->key) == 0)
        {
          t->hear.texts[i].number = 0;
        }
    }
}

void mc_hear_stored(FAR struct mc_traffic_s *t, FAR const char *key,
                    bool kept)
{
  struct mc_hear_text_s newest;
  FAR struct mc_hear_text_s *text;
  int i;

  newest.number = 0;
  for (i = 0; i < MC_HEAR_TEXTS; i++)
    {
      text = &t->hear.texts[i];
      if (text->number == 0 || strcmp(text->key, key) != 0)
        {
          continue;
        }

      if (text->number > newest.number)
        {
          newest = *text;
        }

      if (!kept)
        {
          mc_seen_forget(&t->seen, text->packet);
        }

      text->number = 0;
    }

  if (kept && newest.number != 0 && !newest.group)
    {
      hear_answer(t, &newest);
    }
}

/****************************************************************************
 * Name: mc_hear_drop
 ****************************************************************************/

void mc_hear_drop(FAR struct mc_traffic_s *t)
{
  struct mc_packet_s packet;
  uint8_t id[MC_PACKET_ID];
  int i;

  for (i = 0; i < MC_HEAR_PACKETS; i++)
    {
      if (t->hear.waits[i] &&
          mc_packet_read(t->hear.packets[i].data.bytes,
                         t->hear.packets[i].data.size, &packet) >= 0)
        {
          mc_packet_id(&packet, id);
          mc_seen_forget(&t->seen, id);
        }

      t->hear.waits[i] = false;
    }

  for (i = 0; i < MC_HEAR_TEXTS; i++)
    {
      if (t->hear.texts[i].number != 0)
        {
          mc_seen_forget(&t->seen, t->hear.texts[i].packet);
          t->hear.texts[i].number = 0;
        }
    }
}
