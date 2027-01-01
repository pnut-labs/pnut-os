/****************************************************************************
 * pnut-os/src/meshcore/mc_queue.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* What the MeshCore provider sends (mc_queue.h; RFC 0039).
 *
 * The calls only write down what happened.  mc_queue_run() then does one
 * thing after another, looking at the whole queue anew each time, since
 * whoever is told of something may call back: what is over is told, a wait
 * that ended is seen to, and the most urgent packet goes.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include <pnut/crypto.h>

#include "pnut/mesh_provider.pb.h"
#include "pnut/radio.pb.h"

#include "mc_queue.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define QUEUE_ITEMS       (MC_QUEUE_TEXTS + MC_QUEUE_PACKETS)

/* A try's wait for its receipt, in ms, MeshCore's own: to everyone 500 and
 * 16 times the packet's air; along a way 500, and 6 times the air and 250
 * for each hop and one more
 */

#define QUEUE_WAIT        500
#define QUEUE_WAIT_AIRS   16
#define QUEUE_HOP         250
#define QUEUE_HOP_AIRS    6

/* The air of a try that did not go out, or that Radio did not answer for,
 * before Radio told of any packet's (a guess: about the longest text's at
 * the EU preset)
 */

#define QUEUE_AIR_US      1000000

#define QUEUE_AGAIN_MS    200     /* After SENDING, the same packet again, */
#define QUEUE_AGAIN_FOR   3000    /* for so long */
#define QUEUE_REPLY_MS    10000   /* A reply waits no longer for its turn */
#define QUEUE_SOON_MS     500     /* A direct message waits for a reply due
                                   * within it: a returned path's pause */
#define QUEUE_BUSY_MS     60000   /* An automatic advert on a busy channel, */
#define QUEUE_BUSY_TIMES  5       /* and how often it goes again */

#define SENT              PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_SENT
#define DELIVERED         PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_DELIVERED
#define FAILED            PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_FAILED

#define WHY_NONE          PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_NONE
#define WHY_NO_ANSWER     PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_NO_ANSWER
#define WHY_CHANNEL_BUSY \
  PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_CHANNEL_BUSY
#define WHY_AIR_TIME      PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_AIR_TIME
#define WHY_NOT_ALLOWED \
  PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_NOT_ALLOWED
#define WHY_BAD_PEER      PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_BAD_PEER
#define WHY_RADIO         PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_RADIO

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool mc_queue_is_text(uint8_t kind)
{
  return kind == MC_QUEUE_DM || kind == MC_QUEUE_CHANNEL;
}

/****************************************************************************
 * Name: mc_queue_add
 *
 * Description:
 *   A place for a text or a packet, as far as there are any for its sort:
 *   the owner's texts have theirs whatever else waits.
 *
 ****************************************************************************/

static FAR struct mc_queue_item_s *mc_queue_add(FAR struct mc_queue_s *queue,
                                                uint8_t kind,
                                                uint32_t number,
                                                uint64_t due)
{
  FAR struct mc_queue_item_s *item = NULL;
  int same = 0;
  int i;

  for (i = 0; i < QUEUE_ITEMS; i++)
    {
      if (!queue->items[i].taken)
        {
          item = &queue->items[i];
        }
      else if (mc_queue_is_text(queue->items[i].kind) ==
               mc_queue_is_text(kind))
        {
          same++;
        }
    }

  if (item == NULL ||
      same >= (mc_queue_is_text(kind) ? MC_QUEUE_TEXTS : MC_QUEUE_PACKETS))
    {
      return NULL;
    }

  memset(item, 0, sizeof(*item));
  item->taken  = true;
  item->kind   = kind;
  item->number = number;
  item->seq    = ++queue->seq;
  item->due    = due;
  return item;
}

/* A place given back.  Radio may still be at work on what it held: its
 * answer is then nobody's.
 */

static void mc_queue_free(FAR struct mc_queue_s *queue,
                          FAR struct mc_queue_item_s *item)
{
  if (queue->sending == item)
    {
      queue->sending = NULL;
    }

  item->taken = false;
}

/* What became of it is known: mc_queue_run() tells it, and frees it */

static void mc_queue_over(FAR struct mc_queue_item_s *item, uint8_t result,
                          uint8_t reason, uint32_t wait_s)
{
  item->over   = true;
  item->result = result;
  item->reason = reason;
  item->wait_s = wait_s;
}

static void mc_queue_tell(FAR struct mc_queue_s *queue, uint8_t kind,
                          uint32_t number, uint8_t result, uint8_t reason,
                          uint32_t wait_s)
{
  struct mc_queue_told_s told;

  memset(&told, 0, sizeof(told));
  told.kind   = kind;
  told.result = result;
  told.reason = reason;
  told.number = number;
  told.wait_s = wait_s;
  queue->ops->told(queue->arg, &told);
}

/* How long a try waits for its receipt, in ms, the air in whole ones */

static uint64_t mc_queue_wait(uint32_t air_us, int hops)
{
  uint64_t air = air_us / 1000;

  if (hops < 0)
    {
      return QUEUE_WAIT + QUEUE_WAIT_AIRS * air;
    }

  return QUEUE_WAIT + (QUEUE_HOP_AIRS * air + QUEUE_HOP) * (hops + 1);
}

/* Whether a receipt is one of a DM's tries', of those that may come */

static bool mc_queue_matches(uint8_t made,
                             FAR uint8_t (*receipts)[MC_QUEUE_RECEIPT],
                             FAR const uint8_t *receipt)
{
  int i;

  for (i = 0; i < MC_QUEUE_TRIES; i++)
    {
      if ((made & (1 << i)) != 0 &&
          pnut_equal(receipts[i], receipt, MC_QUEUE_RECEIPT))
        {
          return true;
        }
    }

  return false;
}

/****************************************************************************
 * Name: mc_queue_unanswered
 *
 * Description:
 *   A DM's last wait ended: it failed, and its receipts are kept, in the
 *   place of the oldest when all are taken.
 *
 ****************************************************************************/

static void mc_queue_unanswered(FAR struct mc_queue_s *queue,
                                FAR struct mc_queue_item_s *item,
                                uint64_t now)
{
  FAR struct mc_queue_late_s *late = &queue->late[0];
  int i;

  for (i = 0; i < MC_QUEUE_LATE && late->taken; i++)
    {
      if (!queue->late[i].taken || queue->late[i].until < late->until)
        {
          late = &queue->late[i];
        }
    }

  late->taken  = true;
  late->came   = false;
  late->made   = item->u.dm.made;
  late->number = item->number;
  late->until  = now + MC_QUEUE_LATE_MS;
  memcpy(late->id, item->u.dm.id, sizeof(late->id));
  memcpy(late->receipts, item->u.dm.receipts, sizeof(late->receipts));
  mc_queue_over(item, FAILED, WHY_NO_ANSWER, 0);
}

/****************************************************************************
 * Name: mc_queue_see_to
 *
 * Description:
 *   One text or packet: whether there was something to tell of it, or a
 *   time of its own that has come.
 *
 ****************************************************************************/

static bool mc_queue_see_to(FAR struct mc_queue_s *queue,
                            FAR struct mc_queue_item_s *item, uint64_t now)
{
  uint8_t kind = item->kind;
  uint8_t result = item->result;
  uint8_t reason = item->reason;
  uint32_t number = item->number;
  uint32_t wait_s = item->wait_s;

  if (kind == MC_QUEUE_DM && !item->u.dm.said &&
      (item->u.dm.out || (item->over && result == DELIVERED)))
    {
      item->u.dm.said = true;
      mc_queue_tell(queue, kind, number, SENT, WHY_NONE, 0);
      return true;
    }

  if (item->over)
    {
      mc_queue_free(queue, item);
      mc_queue_tell(queue, kind, number, result, reason, wait_s);
      return true;
    }

  if (queue->sending == item)
    {
      return false;
    }

  if (kind == MC_QUEUE_DM && item->attempt == MC_QUEUE_TRIES &&
      now >= item->due)
    {
      mc_queue_unanswered(queue, item, now);
      return true;
    }

  if (kind == MC_QUEUE_REPLY && now >= item->due + QUEUE_REPLY_MS)
    {
      mc_queue_over(item, FAILED, WHY_RADIO, 0);
      return true;
    }

  return false;
}

/* Something told, or a time that has come: whether there was any */

static bool mc_queue_settle(FAR struct mc_queue_s *queue, uint64_t now)
{
  int i;

  for (i = 0; i < MC_QUEUE_LATE; i++)
    {
      if (queue->late[i].taken && queue->late[i].came)
        {
          queue->late[i].taken = false;
          mc_queue_tell(queue, MC_QUEUE_DM, queue->late[i].number,
                        DELIVERED, WHY_NONE, 0);
          return true;
        }
    }

  for (i = 0; i < QUEUE_ITEMS; i++)
    {
      if (queue->items[i].taken &&
          mc_queue_see_to(queue, &queue->items[i], now))
        {
          return true;
        }
    }

  return false;
}

/* Whether a text or a packet has one to go, now or when it is due.
 *
 * Not a DM that waits for its last receipt, nor one behind another to the
 * same node, nor one just before a reply.  The reply may tell its node the
 * way to us: without that, the DM's receipt comes to everyone, which costs
 * air, and another reply.
 *
 * Nor a channel's text behind another one, whichever channel's: one that
 * waits for its next try would else be overtaken.
 */

static bool mc_queue_goes(FAR const struct mc_queue_s *queue,
                          FAR const struct mc_queue_item_s *item,
                          uint64_t now)
{
  FAR const struct mc_queue_item_s *other;
  int i;

  if (!item->taken || item->over || item->held)
    {
      return false;
    }

  if (!mc_queue_is_text(item->kind))
    {
      return true;
    }

  for (i = 0; i < QUEUE_ITEMS; i++)
    {
      other = &queue->items[i];
      if (other->taken && other->kind == item->kind &&
          other->seq < item->seq &&
          (item->kind == MC_QUEUE_CHANNEL ||
           memcmp(other->u.dm.id, item->u.dm.id, MC_QUEUE_ID) == 0))
        {
          return false;
        }

      if (item->kind == MC_QUEUE_DM && other->taken &&
          other->kind == MC_QUEUE_REPLY && !other->over &&
          other->due > now && other->due - now <= QUEUE_SOON_MS)
        {
          return false;
        }
    }

  return item->attempt < MC_QUEUE_TRIES;
}

/* The most urgent of those that are due: by kind, then the one due first,
 * then the one that came first
 */

static FAR struct mc_queue_item_s *
mc_queue_next(FAR struct mc_queue_s *queue, uint64_t now)
{
  FAR struct mc_queue_item_s *best = NULL;
  FAR struct mc_queue_item_s *item;
  int i;

  for (i = 0; i < QUEUE_ITEMS; i++)
    {
      item = &queue->items[i];
      if (!mc_queue_goes(queue, item, now) || item->due > now)
        {
          continue;
        }

      if (best == NULL || item->kind < best->kind ||
          (item->kind == best->kind &&
           (item->due < best->due ||
            (item->due == best->due && item->seq < best->seq))))
        {
          best = item;
        }
    }

  return best;
}

/****************************************************************************
 * Name: mc_queue_make
 *
 * Description:
 *   A DM's packet for its next try, which is the queue's until the next one
 *   is made.  With the third, the way that failed the ones before is
 *   dropped.
 *
 ****************************************************************************/

static bool mc_queue_make(FAR struct mc_queue_s *queue,
                          FAR struct mc_queue_item_s *item)
{
  FAR struct mc_queue_try_s *made = &queue->made;
  bool last = item->attempt == MC_QUEUE_TRIES - 1;

  memset(made, 0, sizeof(*made));
  if (queue->ops->make(queue->arg, item->number, item->attempt, last,
                       made) < 0)
    {
      mc_queue_over(item, FAILED, WHY_BAD_PEER, 0);
      return false;
    }

  /* Not before: a node whose packet was made is known to the caller */

  if (last && item->u.dm.along)
    {
      item->u.dm.along = false;
      queue->ops->unroute(queue->arg, item->u.dm.id);
    }

  item->u.dm.hops  = made->hops;
  item->u.dm.made |= 1 << item->attempt;
  item->u.dm.going = made->hops >= 0;
  memcpy(item->u.dm.receipts[item->attempt], made->receipt,
         MC_QUEUE_RECEIPT);
  return true;
}

/* Send the next packet, if it may go: whether anything was done */

static bool mc_queue_send(FAR struct mc_queue_s *queue, uint64_t now)
{
  FAR struct mc_queue_item_s *item;
  FAR const uint8_t *data;
  size_t len;

  if (!queue->on || queue->busy || now < queue->hold)
    {
      return false;
    }

  item = mc_queue_next(queue, now);
  if (item == NULL)
    {
      return false;
    }

  if (item->kind != MC_QUEUE_DM)
    {
      data = item->u.packet.data;
      len  = item->u.packet.len;
    }
  else if (mc_queue_make(queue, item))
    {
      data = queue->made.data;
      len  = queue->made.len;
    }
  else
    {
      return true;
    }

  /* Radio's connection may be found lost inside the call, and
   * mc_queue_radio() called from there
   */

  queue->busy    = true;
  queue->sending = item;
  if (queue->ops->send(queue->arg, data, len,
                       item->kind == MC_QUEUE_UPKEEP) < 0)
    {
      mc_queue_answer(queue, PNUT_RADIO_ERROR_CODE_SENDING, 0, 0, now);
    }

  return true;
}

/* The ms until something is due, with nothing left to do now */

static uint32_t mc_queue_until(FAR const struct mc_queue_s *queue,
                               uint64_t now)
{
  FAR const struct mc_queue_item_s *item;
  uint64_t next = UINT64_MAX;
  uint64_t due;
  int i;

  for (i = 0; i < QUEUE_ITEMS; i++)
    {
      item = &queue->items[i];
      if (!item->taken || item == queue->sending)
        {
          continue;
        }

      if (item->kind == MC_QUEUE_DM && item->attempt == MC_QUEUE_TRIES &&
          item->due < next)
        {
          next = item->due;
        }

      if (item->kind == MC_QUEUE_REPLY && item->due + QUEUE_REPLY_MS < next)
        {
          next = item->due + QUEUE_REPLY_MS;
        }

      if (queue->on && !queue->busy && mc_queue_goes(queue, item, now))
        {
          due = item->due > queue->hold ? item->due : queue->hold;
          if (due < next)
            {
              next = due;
            }
        }
    }

  if (next == UINT64_MAX)
    {
      return MC_QUEUE_IDLE;
    }

  return next - now < MC_QUEUE_IDLE ? (uint32_t)(next - now) :
         MC_QUEUE_IDLE - 1;
}

/* The air to count a wait with: the packet's own, if it had any (0: none),
 * or the last one's that went out
 */

static uint32_t mc_queue_air(FAR const struct mc_queue_s *queue,
                             uint32_t own)
{
  return own > 0 ? own : queue->air_us > 0 ? queue->air_us : QUEUE_AIR_US;
}

/****************************************************************************
 * Name: mc_queue_dm_answer
 *
 * Description:
 *   What Radio's answer means for a DM's try.  One that went out, or may
 *   have, waits for its receipt.  One that found the channel busy is used
 *   too, and waits as long.
 *
 *   What else Radio refuses is the end of a DM of which nothing went out
 *   yet.  After one that did it is a try used, since a receipt of that one
 *   may still come; but not where sending is not allowed.
 *
 ****************************************************************************/

static void mc_queue_dm_answer(FAR struct mc_queue_s *queue,
                               FAR struct mc_queue_item_s *item,
                               uint8_t reason, bool out, uint32_t air_us,
                               uint32_t wait_s, uint64_t now)
{
  bool last = item->attempt == MC_QUEUE_TRIES - 1;

  if (out)
    {
      item->u.dm.out    = true;
      item->u.dm.along |= item->u.dm.going;
    }
  else if (reason == WHY_NOT_ALLOWED ||
           (!item->u.dm.out && (reason != WHY_CHANNEL_BUSY || last)))
    {
      mc_queue_over(item, FAILED, reason, wait_s);
      return;
    }

  if (air_us > 0)
    {
      item->u.dm.air_us = air_us;
    }

  item->due = now + mc_queue_wait(mc_queue_air(queue, item->u.dm.air_us),
                                  item->u.dm.hops);
  item->attempt++;
}

/* What Radio's refusal means for a channel's text: one that found the
 * channel busy goes again, as often as a DM to everyone, and after the same
 * waits.  Radio sent nothing of it, so nobody has it twice.
 */

static void mc_queue_channel_refused(FAR struct mc_queue_s *queue,
                                     FAR struct mc_queue_item_s *item,
                                     uint8_t reason, uint32_t wait_s,
                                     uint64_t now)
{
  item->attempt++;
  if (reason == WHY_CHANNEL_BUSY && item->attempt < MC_QUEUE_TRIES)
    {
      item->due = now + mc_queue_wait(mc_queue_air(queue, 0), -1);
    }
  else
    {
      mc_queue_over(item, FAILED, reason, wait_s);
    }
}

/* What Radio's refusal means for an automatic advert */

static void mc_queue_upkeep_refused(FAR struct mc_queue_item_s *item,
                                    uint8_t reason, uint32_t wait_s,
                                    uint64_t now)
{
  if (reason == WHY_NOT_ALLOWED)
    {
      item->held = true;
    }
  else if (reason == WHY_AIR_TIME && wait_s > 0)
    {
      item->due = now + (uint64_t)wait_s * 1000;
    }
  else if (reason == WHY_CHANNEL_BUSY && item->attempt < QUEUE_BUSY_TIMES)
    {
      item->attempt++;
      item->due = now + QUEUE_BUSY_MS;
    }
  else
    {
      mc_queue_over(item, FAILED, reason, wait_s);
    }
}

/* Radio is past what it said SENDING for: the next time it says so, each
 * packet has its 3 s anew
 */

static void mc_queue_anew(FAR struct mc_queue_s *queue)
{
  int i;

  for (i = 0; i < QUEUE_ITEMS; i++)
    {
      queue->items[i].again = false;
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mc_queue_init
 ****************************************************************************/

void mc_queue_init(FAR struct mc_queue_s *queue,
                   FAR const struct mc_queue_ops_s *ops, FAR void *arg)
{
  memset(queue, 0, sizeof(*queue));
  queue->ops = ops;
  queue->arg = arg;
}

/****************************************************************************
 * Name: mc_queue_run
 ****************************************************************************/

uint32_t mc_queue_run(FAR struct mc_queue_s *queue, uint64_t now)
{
  while (mc_queue_settle(queue, now) || mc_queue_send(queue, now))
    {
    }

  return mc_queue_until(queue, now);
}

/****************************************************************************
 * Name: mc_queue_dm
 ****************************************************************************/

int mc_queue_dm(FAR struct mc_queue_s *queue, uint32_t order,
                FAR const uint8_t *id, uint64_t now)
{
  FAR struct mc_queue_item_s *item;

  item = mc_queue_add(queue, MC_QUEUE_DM, order, now);
  if (item == NULL)
    {
      return -ENOSPC;
    }

  memcpy(item->u.dm.id, id, MC_QUEUE_ID);
  return OK;
}

/****************************************************************************
 * Name: mc_queue_packet
 ****************************************************************************/

int mc_queue_packet(FAR struct mc_queue_s *queue, uint8_t kind,
                    uint32_t number, FAR const uint8_t *data, size_t len,
                    uint64_t when, uint64_t now)
{
  FAR struct mc_queue_item_s *item;

  if (kind == MC_QUEUE_DM || kind > MC_QUEUE_UPKEEP || len == 0 ||
      len > MC_QUEUE_DATA)
    {
      return -EINVAL;
    }

  item = mc_queue_add(queue, kind, number, when > now ? when : now);
  if (item == NULL)
    {
      return -ENOSPC;
    }

  memcpy(item->u.packet.data, data, len);
  item->u.packet.len = (uint8_t)len;
  return OK;
}

/****************************************************************************
 * Name: mc_queue_receipt
 ****************************************************************************/

FAR const uint8_t *mc_queue_receipt(FAR struct mc_queue_s *queue,
                                    FAR const uint8_t *receipt,
                                    uint64_t now)
{
  FAR struct mc_queue_item_s *item;
  FAR struct mc_queue_late_s *late;
  int i;

  for (i = 0; i < QUEUE_ITEMS; i++)
    {
      item = &queue->items[i];
      if (item->taken && !item->over && item->kind == MC_QUEUE_DM &&
          mc_queue_matches(item->u.dm.made, item->u.dm.receipts, receipt))
        {
          mc_queue_over(item, DELIVERED, WHY_NONE, 0);
          return item->u.dm.id;
        }
    }

  for (i = 0; i < MC_QUEUE_LATE; i++)
    {
      late = &queue->late[i];
      if (late->taken && !late->came && now < late->until &&
          mc_queue_matches(late->made, late->receipts, receipt))
        {
          late->came = true;
          return late->id;
        }
    }

  return NULL;
}

/****************************************************************************
 * Name: mc_queue_route
 ****************************************************************************/

void mc_queue_route(FAR struct mc_queue_s *queue, FAR const uint8_t *id)
{
  FAR struct mc_queue_item_s *item;
  int i;

  for (i = 0; i < QUEUE_ITEMS; i++)
    {
      item = &queue->items[i];
      if (item->taken && item->kind == MC_QUEUE_DM &&
          memcmp(item->u.dm.id, id, MC_QUEUE_ID) == 0)
        {
          item->u.dm.along = false;
          item->u.dm.going = false;
        }
    }
}

/****************************************************************************
 * Name: mc_queue_answer
 ****************************************************************************/

void mc_queue_answer(FAR struct mc_queue_s *queue, int result,
                     uint32_t air_us, uint32_t wait_s, uint64_t now)
{
  FAR struct mc_queue_item_s *item = queue->sending;
  uint8_t reason = WHY_NONE;
  bool out = false;

  if (!queue->busy)
    {
      return;
    }

  queue->busy    = false;
  queue->sending = NULL;

  /* A try that Radio kept back has no receipt to come.  One that the radio
   * failed on may have gone out.
   */

  if (item != NULL && item->kind == MC_QUEUE_DM &&
      result != PNUT_RADIO_ERROR_CODE_NONE &&
      result != PNUT_RADIO_ERROR_CODE_FAILED && result != MC_QUEUE_NO_ANSWER)
    {
      item->u.dm.made &= ~(1 << item->attempt);
    }

  if (result != PNUT_RADIO_ERROR_CODE_NONE)
    {
      air_us = 0;
    }

  if (result != PNUT_RADIO_ERROR_CODE_SENDING)
    {
      mc_queue_anew(queue);
    }

  switch (result)
    {
      case PNUT_RADIO_ERROR_CODE_NONE:
        queue->air_us = air_us;
        out = true;
        break;

      case MC_QUEUE_NO_ANSWER:
        reason = WHY_RADIO;
        out    = true;            /* As far as anybody knows */
        break;

      case PNUT_RADIO_ERROR_CODE_NO_RADIO:
      case PNUT_RADIO_ERROR_CODE_BUSY:
      case PNUT_RADIO_ERROR_CODE_NOT_OPEN:
      case PNUT_RADIO_ERROR_CODE_OFF:
      case PNUT_RADIO_ERROR_CODE_PERMISSION:
      case PNUT_RADIO_ERROR_CODE_NOT_YET:
        queue->on = false;
        return;

      case PNUT_RADIO_ERROR_CODE_SENDING:
        queue->hold = now + QUEUE_AGAIN_MS;
        reason      = WHY_CHANNEL_BUSY;
        break;

      case PNUT_RADIO_ERROR_CODE_CHANNEL_BUSY:
        reason = WHY_CHANNEL_BUSY;
        break;

      case PNUT_RADIO_ERROR_CODE_AIR_TIME:
        reason = WHY_AIR_TIME;
        break;

      case PNUT_RADIO_ERROR_CODE_NO_PLAN:
      case PNUT_RADIO_ERROR_CODE_AIRPLANE:
        reason = WHY_NOT_ALLOWED;
        break;

      default:
        reason = WHY_RADIO;
        break;
    }

  if (item == NULL || item->over)
    {
      return;
    }

  if (result == PNUT_RADIO_ERROR_CODE_SENDING)
    {
      if (!item->again)
        {
          item->again = true;
          item->since = now;
        }

      if (now - item->since < QUEUE_AGAIN_FOR)
        {
          return;
        }
    }

  item->again = false;
  if (reason != WHY_AIR_TIME)
    {
      wait_s = 0;
    }

  if (item->kind == MC_QUEUE_DM)
    {
      mc_queue_dm_answer(queue, item, reason, out, air_us, wait_s, now);
    }
  else if (reason == WHY_NONE)
    {
      mc_queue_over(item, SENT, WHY_NONE, 0);
    }
  else if (item->kind == MC_QUEUE_CHANNEL)
    {
      mc_queue_channel_refused(queue, item, reason, wait_s, now);
    }
  else if (item->kind == MC_QUEUE_UPKEEP)
    {
      mc_queue_upkeep_refused(item, reason, wait_s, now);
    }
  else
    {
      mc_queue_over(item, FAILED, reason, wait_s);
    }
}

bool mc_queue_sending(FAR const struct mc_queue_s *queue)
{
  return queue->busy;
}

/****************************************************************************
 * Name: mc_queue_radio
 ****************************************************************************/

void mc_queue_radio(FAR struct mc_queue_s *queue, bool on)
{
  if (on && !queue->on)
    {
      mc_queue_anew(queue);
    }

  queue->on = on;
}

/****************************************************************************
 * Name: mc_queue_allowed
 ****************************************************************************/

void mc_queue_allowed(FAR struct mc_queue_s *queue)
{
  int i;

  for (i = 0; i < QUEUE_ITEMS; i++)
    {
      queue->items[i].held = false;
    }
}

/****************************************************************************
 * Name: mc_queue_give_up, mc_queue_drop
 ****************************************************************************/

void mc_queue_give_up(FAR struct mc_queue_s *queue, uint32_t order)
{
  int i;

  for (i = 0; i < QUEUE_ITEMS; i++)
    {
      if (queue->items[i].taken &&
          mc_queue_is_text(queue->items[i].kind) &&
          queue->items[i].number == order)
        {
          mc_queue_free(queue, &queue->items[i]);
        }
    }

  for (i = 0; i < MC_QUEUE_LATE; i++)
    {
      if (queue->late[i].number == order)
        {
          queue->late[i].taken = false;
        }
    }
}

void mc_queue_drop(FAR struct mc_queue_s *queue)
{
  int i;

  for (i = 0; i < QUEUE_ITEMS; i++)
    {
      mc_queue_free(queue, &queue->items[i]);
    }

  for (i = 0; i < MC_QUEUE_LATE; i++)
    {
      queue->late[i].taken = false;
    }
}
