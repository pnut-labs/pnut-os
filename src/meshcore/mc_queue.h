/****************************************************************************
 * pnut-os/src/meshcore/mc_queue.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_MESHCORE_MC_QUEUE_H
#define __PNUT_OS_MESHCORE_MC_QUEUE_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MC_QUEUE_TEXTS     4      /* The owner's texts at once: what Attach
                                   * says (texts) */
#define MC_QUEUE_PACKETS   12     /* Everything else at once */
#define MC_QUEUE_LATE      16     /* Texts that failed, their receipts still
                                   * taken */
#define MC_QUEUE_LATE_MS   600000 /* ... for 10 minutes */

#define MC_QUEUE_TRIES     3      /* A direct message's; and a channel's
                                   * text's, while the channel is busy */
#define MC_QUEUE_ID        32     /* A node's id: its public key */
#define MC_QUEUE_RECEIPT   4      /* The bytes of a receipt that count */
#define MC_QUEUE_DATA      255    /* The longest packet Radio takes */

/* mc_queue_answer()'s result when Radio said nothing in time */

#define MC_QUEUE_NO_ANSWER (-1)

/* mc_queue_run()'s answer when only an event can bring more to do */

#define MC_QUEUE_IDLE      UINT32_MAX

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* What a packet is, in the order they go on the air */

enum mc_queue_kind_e
{
  MC_QUEUE_REPLY = 0,             /* A receipt, or a returned path */
  MC_QUEUE_DM,                    /* A text to a node */
  MC_QUEUE_CHANNEL,               /* A text into a channel */
  MC_QUEUE_ADVERT,                /* An advert by hand */
  MC_QUEUE_UPKEEP                 /* An automatic advert */
};

/* A direct message's packet for one of its tries */

struct mc_queue_try_s
{
  uint8_t data[MC_QUEUE_DATA];
  uint8_t len;
  int8_t hops;                    /* Of the way it goes along: 0 for a
                                   * neighbour; -1 to everyone */
  uint8_t receipt[MC_QUEUE_RECEIPT];
};

/* What became of a packet, or of a text */

struct mc_queue_told_s
{
  uint8_t kind;                   /* enum mc_queue_kind_e */
  uint8_t result;                 /* MeshProviderReportRequest.Result: SENT,
                                   * DELIVERED or FAILED */
  uint8_t reason;                 /* ... .Reason, FAILED's */
  uint32_t number;                /* The caller's */
  uint32_t wait_s;                /* AIR_TIME: when it fits again; 0:
                                   * never */
};

/* What the queue calls, from mc_queue_run() alone.  send() and told() may
 * call back any function here but mc_queue_run() itself; make() and
 * unroute() none.
 */

struct mc_queue_ops_s
{
  /* Make a direct message's packet, just before it goes: attempt is 0, 1
   * or 2, the number that the packet carries.  Along the way to the node
   * if there is one, unless everyone is set: then to everyone.  It may be
   * asked for the same attempt again, and gives the same receipt then.
   *
   * Returns zero (OK), or a negated errno value when it cannot be made any
   * more, the node gone: the text fails, BAD_PEER, though a try of it may
   * have gone out before.  What can be wrong from the start, the text or
   * the id, is for the caller to find before mc_queue_dm().
   */

  CODE int (*make)(FAR void *arg, uint32_t order, int attempt,
                   bool everyone, FAR struct mc_queue_try_s *out);

  /* The way to a node brought no receipt: drop it.  Called once, when the
   * packet of the third try was made and before it goes, so the node is
   * known; and not for a way learned since the try that failed.
   */

  CODE void (*unroute)(FAR void *arg, FAR const uint8_t *id);

  /* Send a packet with Radio's Send, spare as its field of that name.  The
   * bytes are good for the call alone.  Give the Send 10 s and the
   * packet's own time on the air: the queue does not time it.
   *
   * Returns zero (OK), and mc_queue_answer() is called once, later; or a
   * negated errno value when the call could not be made: no answer comes,
   * and it is as if Radio had said SENDING.
   */

  CODE int (*send)(FAR void *arg, FAR const uint8_t *data, size_t len,
                   bool spare);

  /* A text or a packet went out, or is over:
   *
   *   SENT       The first of a DM's tries that went out, or may have
   *              (Radio did not answer): DELIVERED or FAILED follows.
   *              Anything else has gone out, and it is over.
   *   DELIVERED  A DM, by the node's receipt.  Also one told FAILED,
   *              NO_ANSWER, up to 10 minutes before; with another reason no
   *              receipt is taken any more, though a try went out.
   *   FAILED     Over: CHANNEL_BUSY, AIR_TIME (with wait_s), NOT_ALLOWED,
   *              NO_ANSWER, BAD_PEER, RADIO.  A text's CHANNEL_BUSY: at
   *              each of its three tries, so that nothing of it went out.
   *              RADIO also for a reply that waited 10 s for its turn.
   *
   * A reply that failed does not count as answered.  An automatic advert
   * that failed is due at its next time.  A packet that failed with RADIO
   * may have gone out all the same: an advert's time is not to be used
   * again.
   */

  CODE void (*told)(FAR void *arg, FAR const struct mc_queue_told_s *told);
};

/* A text or a packet in the queue */

struct mc_queue_item_s
{
  /* This file's own */

  bool taken;
  bool over;                      /* To be told, then freed */
  bool held;                      /* Until sending is allowed again */
  bool again;                     /* Radio says SENDING, since then */
  uint8_t kind;
  uint8_t attempt;                /* A DM's tries used; a channel's text's
                                   * or an automatic advert's times on a
                                   * busy channel */
  uint8_t result;                 /* Once over */
  uint8_t reason;
  uint32_t wait_s;
  uint32_t number;
  uint32_t seq;                   /* The order they came in */
  uint64_t due;                   /* When it may go; after a DM's last try,
                                   * when it fails */
  uint64_t since;
  union
  {
    struct
    {
      uint8_t id[MC_QUEUE_ID];
      uint8_t receipts[MC_QUEUE_TRIES][MC_QUEUE_RECEIPT];
      uint8_t made;               /* Which of them may come, a bit each: a
                                   * try's that Radio did not keep back */
      int8_t hops;                /* The last try's */
      bool going;                 /* The last try goes along the way known */
      bool along;                 /* That way failed it: a try went out */
      bool out;                   /* It is on the air, or may be */
      bool said;                  /* ... and SENT was told */
      uint32_t air_us;            /* Its last time on the air; 0: none */
    } dm;

    struct
    {
      uint8_t len;
      uint8_t data[MC_QUEUE_DATA];
    } packet;
  } u;
};

/* A DM that no receipt came for */

struct mc_queue_late_s
{
  bool taken;
  bool came;                      /* A receipt did after all: to be told */
  uint8_t made;
  uint8_t id[MC_QUEUE_ID];
  uint8_t receipts[MC_QUEUE_TRIES][MC_QUEUE_RECEIPT];
  uint32_t number;
  uint64_t until;
};

/* What the MeshCore provider sends (RFC 0039): one packet at a time through
 * Radio, in the order of their kinds, a direct message in three tries, and
 * what each of Radio's refusals means for each of them.
 *
 * It keeps no clock and starts no timer.  Its caller calls mc_queue_run()
 * after every other call here, and again after the ms that it answers; all
 * that has to be sent or told comes from there.
 *
 * About 6 KB: on the heap, not on a stack.
 */

struct mc_queue_s
{
  /* This file's own */

  FAR const struct mc_queue_ops_s *ops;
  FAR void *arg;
  bool on;                        /* The radio is open */
  bool busy;                      /* Radio's answer is waited for */
  uint32_t seq;
  uint32_t air_us;                /* The last packet's time on the air */
  uint64_t hold;                  /* Nothing goes before */

  /* What that answer is about; NULL once it was dropped */

  FAR struct mc_queue_item_s *sending;
  struct mc_queue_item_s items[MC_QUEUE_TEXTS + MC_QUEUE_PACKETS];
  struct mc_queue_late_s late[MC_QUEUE_LATE];
  struct mc_queue_try_s made;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* Every "now" is in ms, of the monotonic clock */

/****************************************************************************
 * Name: mc_queue_init
 *
 * Description:
 *   Set an empty queue up, the radio not open.
 *
 * Input Parameters:
 *   ops - What it calls: it stays the caller's, and stays there.
 *   arg - Given to each of them.
 *
 ****************************************************************************/

void mc_queue_init(FAR struct mc_queue_s *queue,
                   FAR const struct mc_queue_ops_s *ops, FAR void *arg);

/****************************************************************************
 * Name: mc_queue_run
 *
 * Description:
 *   Do what there is to do now: tell what became of texts and packets, and
 *   send the next packet.
 *
 * Returned Value:
 *   The ms until it wants to be called again, 1 at least; MC_QUEUE_IDLE
 *   when nothing waits for a time.
 *
 ****************************************************************************/

uint32_t mc_queue_run(FAR struct mc_queue_s *queue, uint64_t now);

/****************************************************************************
 * Name: mc_queue_dm
 *
 * Description:
 *   A text to a node: up to three tries, each asked for with make().  Two
 *   go along the way to the node, if one is known, the third to everyone.
 *   Texts to one node go one after another, each once the one before is
 *   over; those to others at the same time.  None goes in the half second
 *   before a reply is due.
 *
 *   A try that found the channel busy counts, though it did not go out: the
 *   next one comes after the wait there would have been for its receipt.
 *
 *   The caller has the node's shared secret by now, and gives the texts to
 *   one node in the order they were ordered in.
 *
 * Input Parameters:
 *   order - The layer's number for it.
 *   id    - The node's, MC_QUEUE_ID bytes.
 *
 * Returned Value:
 *   Zero (OK); -ENOSPC with MC_QUEUE_TEXTS texts there, a channel's among
 *   them.
 *
 ****************************************************************************/

int mc_queue_dm(FAR struct mc_queue_s *queue, uint32_t order,
                FAR const uint8_t *id, uint64_t now);

/****************************************************************************
 * Name: mc_queue_packet
 *
 * Description:
 *   A packet of any other kind, whole, sent once.
 *
 *   A text into a channel that finds the channel busy goes again, three
 *   times in all, after the waits of a text to a node by everyone.  Such
 *   texts go one after another, whichever channel each is for, each once
 *   the one before is over: they arrive in the order they came here.
 *
 *   A reply waits 10 s for its turn, from when it may go, then it is
 *   dropped.  The others wait for as long as the radio is not open: an
 *   automatic advert may go out much later than it was made, and what it
 *   says of the time is then that old.
 *
 * Input Parameters:
 *   kind      - Any but MC_QUEUE_DM.
 *   number    - The layer's number for it, or one of the caller's own: told
 *               with what becomes of it.
 *   data, len - The packet, copied.
 *   when      - Not to be sent before; a time that has passed, or 0, is
 *               now.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL for a packet that is empty or over MC_QUEUE_DATA
 *   bytes, or a DM; -ENOSPC with no room: MC_QUEUE_TEXTS texts, or
 *   MC_QUEUE_PACKETS of the other kinds together.  Adverts may wait for
 *   hours, in places that replies need: the caller has one of each kind
 *   here at a time, and not one more for each time it is due.
 *
 ****************************************************************************/

int mc_queue_packet(FAR struct mc_queue_s *queue, uint8_t kind,
                    uint32_t number, FAR const uint8_t *data, size_t len,
                    uint64_t when, uint64_t now);

/****************************************************************************
 * Name: mc_queue_receipt
 *
 * Description:
 *   A receipt was heard, whichever way it came.  One of any of a DM's tries
 *   that went out, or may have, delivers it, and the rest of them do not
 *   go.
 *
 * Input Parameters:
 *   receipt - Its first MC_QUEUE_RECEIPT bytes.
 *
 * Returned Value:
 *   The id of the node it is from, good until the next call here; NULL for
 *   one that nobody waits for (any more).
 *
 ****************************************************************************/

FAR const uint8_t *mc_queue_receipt(FAR struct mc_queue_s *queue,
                                    FAR const uint8_t *receipt,
                                    uint64_t now);

/****************************************************************************
 * Name: mc_queue_route
 *
 * Description:
 *   The way to a node was learned, from a returned path: the caller has
 *   kept it already.  A DM's next try takes it, as make() does; and the
 *   third try, which goes to everyone, does not have it dropped as the one
 *   that failed.
 *
 ****************************************************************************/

void mc_queue_route(FAR struct mc_queue_s *queue, FAR const uint8_t *id);

/****************************************************************************
 * Name: mc_queue_answer
 *
 * Description:
 *   Radio's answer to the last send().  It is called once for each, the
 *   text given up meanwhile or not, since nothing else goes until then.
 *   Where the answer will not come, its client closed, the caller says
 *   MC_QUEUE_NO_ANSWER itself.
 *
 *   A try's wait for its receipt begins here.
 *
 * Input Parameters:
 *   result - PNUT_RADIO_ERROR_CODE_NONE: it went out; the code of Radio's
 *            refusal; MC_QUEUE_NO_ANSWER for a call that timed out, lost
 *            its connection, or failed without a code.
 *   air_us - The time on the air, as the answer has it.
 *   wait_s - The refusal's (pnut.Error), or 0.
 *
 ****************************************************************************/

void mc_queue_answer(FAR struct mc_queue_s *queue, int result,
                     uint32_t air_us, uint32_t wait_s, uint64_t now);

/* Whether Radio's answer is waited for: Configure waits for its end */

bool mc_queue_sending(FAR const struct mc_queue_s *queue);

/****************************************************************************
 * Name: mc_queue_radio
 *
 * Description:
 *   The radio is open, or not (any more): while it is not, nothing is
 *   sent, and the waits run on.  Also for a pause, while the radio is set
 *   up anew.
 *
 *   A refusal that says it is not open (NOT_OPEN, NO_RADIO, BUSY, OFF,
 *   PERMISSION, NOT_YET) does the same without a word, until this says that
 *   it is: so it is called each time Radio's Open was answered, not only
 *   where that changed something for the caller.
 *
 ****************************************************************************/

void mc_queue_radio(FAR struct mc_queue_s *queue, bool on);

/****************************************************************************
 * Name: mc_queue_allowed
 *
 * Description:
 *   The topic radio says that packets may be sent: there is a region, and
 *   no airplane mode.  Automatic adverts that Radio refused for want of one
 *   go now.  Called each time the topic says so, not only when that
 *   changed.
 *
 ****************************************************************************/

void mc_queue_allowed(FAR struct mc_queue_s *queue);

/****************************************************************************
 * Name: mc_queue_give_up, mc_queue_drop
 *
 * Description:
 *   A text given up, by the layer's order; or everything, when the mesh is
 *   stopped, the layer's connection lost, or the identity another.  None of
 *   it is told any more, and no receipt of it is taken.
 *
 *   Radio's answer to the send under way is waited for all the same, and
 *   nothing new goes before mc_queue_answer().  pnut_client_close() drops a
 *   call without one: the caller says MC_QUEUE_NO_ANSWER after it.
 *
 ****************************************************************************/

void mc_queue_give_up(FAR struct mc_queue_s *queue, uint32_t order);
void mc_queue_drop(FAR struct mc_queue_s *queue);

#endif /* __PNUT_OS_MESHCORE_MC_QUEUE_H */
