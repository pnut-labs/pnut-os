/****************************************************************************
 * pnut-os/src/telephony/call.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_TELEPHONY_CALL_H
#define __PNUT_OS_TELEPHONY_CALL_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/module.h>
#include <pnut/timer.h>

#include "pnut/telephony.pb.h"

#include "at.h"
#include "parse.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CALL_POLL_MS    1000        /* AT+CLCC, while a call is under way */
#define CALL_DIAL_MS    20000       /* For ATD's and ATA's answer */
#define CALL_UNSEEN_MS  5000        /* A call dialled that AT+CLCC never
                                     * lists: gone this long after ATD's
                                     * answer */
#define CALL_TONES      33          /* Tones waiting, 32, and the NUL */
#define CALL_SECOND_MS  5000        /* A second call's RING or +CLIP
                                     * refuses Hold this long after */
#define CALL_HOLD_READS 5           /* Hold's reads of the list, waiting
                                     * for the AT channel to be free */

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct call_ops_s
{
  /* A command on the AT channel, done called with its result as for
   * at_command(): zero (OK), or a negated errno value when it cannot be
   * queued.  flags: AT_SECRET for one never logged, or zero.
   */

  CODE int (*command)(FAR void *arg, FAR const char *command,
                      FAR const char *prefix, uint32_t timeout,
                      uint8_t flags, at_done_t done, FAR void *done_arg);

  /* The call changed: msg is what the call topic is to say */

  CODE void (*changed)(FAR void *arg, FAR const pnut_telephony_call_t *msg);

  /* The speaker to the modem for a call, or back to the codec: Audio's
   * Route (RFC 0032).  NULL for none.
   */

  CODE void (*route)(FAR void *arg, bool modem);

  /* Hold's answer, once the modem's list was read afresh (call_hold()):
   * zero once AT+CHLD=2 is sent, or the call is already as asked;
   * -EALREADY: a second call waits; -ENOENT: the call ended or changed;
   * -EAGAIN: the modem's queue is full; -ENODEV: the modem went; -EIO:
   * the list could not be read.  NULL for none.
   */

  CODE void (*held)(FAR void *arg, int result);

  /* Whether no other command waits on the AT channel, so that one sent
   * now goes next: AT+CHLD=2 is sent only then.  NULL: always.
   */

  CODE bool (*idle)(FAR void *arg);
};

/* Telephony's calls (RFC 0030, step 3): one at a time.  The modem's
 * list of calls (AT+CLCC) is what is true: it is read each second while a
 * call is under way, and at once after a command or a line the modem
 * sends unasked about a call.  A second call, while one is under way, is
 * left alone until the first ends (call waiting comes later).  The call
 * topic says when the call is on hold, as the modem lists it, and when
 * its number has come (number_known), announced again then: a caller's
 * number can come after the ring.
 */

struct call_s
{
  FAR const struct call_ops_s *ops;
  FAR void *arg;
  FAR struct pnut_module_s *module;   /* For its loop and log */
  FAR struct pnut_timer_s *timer;     /* The poll's */

  bool ready;                     /* The modem is on */
  uint32_t ids;                   /* Calls since the start */
  pnut_telephony_call_t call;     /* As announced */
  char number[TEL_NUMBER];        /* The other end's: CallInfo's */

  /* The call under way */

  uint64_t since;                 /* Its start, then ATD's answer: ms of
                                   * the monotonic clock */
  uint32_t dialled;               /* The call ATD is out for */
  uint8_t index;                  /* AT+CLCC's, once listed */
  uint8_t heard;                  /* The end the modem said: a Reason */
  bool seen;                      /* AT+CLCC listed it */
  bool hanging;                   /* Hung up, or declined, here */
  bool hupping;                   /* AT+CHUP out, or ATH after it */
  bool hup_ath;                   /* AT+CHUP taken, the call kept: ATH
                                   * next */
  bool lost;                      /* Off the air: the modem dropped it */
  bool routed;                    /* The speaker asked for */
  bool waiting;                   /* A second call waits: as AT+CLCC
                                   * last listed, or a RING or +CLIP of
                                   * another call since */
  bool others;                    /* AT+CLCC last listed another call
                                   * besides this one, waiting or not */
  uint64_t second_at;             /* A second call's last RING or +CLIP,
                                   * ms; 0 none */

  /* Commands out */

  bool polling;                   /* AT+CLCC */
  bool again;                     /* and asked for again meanwhile */
  bool muting;                    /* AT+CMUT */
  bool mute;                      /* What it asks */
  uint32_t mute_for;              /* and for which call */
  bool unmute;                    /* AT+CMUT=0 owed: the modem away, or
                                   * refused outside a call */
  bool toning;                    /* AT+VTS */
  char tones[CALL_TONES];         /* Waiting to go */
  bool holding;                   /* Hold: AT+CLCC, then AT+CHLD=2 */
  bool hold_asked;                /* Its answer owed (ops' held) */
  bool hold_want;                 /* What it asks */
  uint32_t hold_for;              /* and for which call */
  uint8_t hold_reads;             /* The list read, so many times */
  bool clipping;                  /* AT+CLIP=1 */
  bool clip;                      /* and taken, since the modem came */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: call_init, call_stop
 *
 * Description:
 *   Set up the calls, no call yet (IDLE); let their timer go.
 *
 ****************************************************************************/

void call_init(FAR struct call_s *call, FAR struct pnut_module_s *module,
               FAR const struct call_ops_s *ops, FAR void *arg);
void call_stop(FAR struct call_s *call);

/****************************************************************************
 * Name: call_ready, call_gone, call_off_air, call_sim
 *
 * Description:
 *   The modem is on: commands may go, and a call already there, ringing
 *   or not, is taken up.  It went: a call under way ends, LOST.  Airplane
 *   mode came on: a call under way, which the modem drops, ends LOST.  The
 *   SIM is ready, or its phone book read: the caller's number asked for
 *   (AT+CLIP=1), which the modem refuses before; once taken, not again
 *   until the modem comes again.
 *
 ****************************************************************************/

void call_ready(FAR struct call_s *call);
void call_gone(FAR struct call_s *call);
void call_off_air(FAR struct call_s *call);
void call_sim(FAR struct call_s *call);

/****************************************************************************
 * Name: call_urc
 *
 * Description:
 *   A line the modem sent unasked.
 *
 * Returned Value:
 *   True when it was the calls' (RING, +CLIP, a call's end, PB DONE...).
 *
 ****************************************************************************/

bool call_urc(FAR struct call_s *call, FAR const char *line);

/****************************************************************************
 * Name: call_poll
 *
 * Description:
 *   Read the modem's calls now (AT+CLCC), or once more after the read out.
 *
 ****************************************************************************/

void call_poll(FAR struct call_s *call);

/****************************************************************************
 * Name: call_busy
 *
 * Description:
 *   Whether a call is under way: ringing, dialled or answered.
 *
 ****************************************************************************/

bool call_busy(FAR const struct call_s *call);

/****************************************************************************
 * Name: call_dial, call_answer, call_hangup, call_mute, call_tones
 *
 * Description:
 *   Telephony's methods (RFC 0030): done once the modem has the command;
 *   what follows is announced.  id is the call's, or 0 for the one under
 *   way.  The number dialled: a phone's characters (tel_number()), not
 *   ending in '#' (codes come later).  An emergency number is dialled as
 *   any: the modem decides.  Tones: 1 to 32 of 0-9, '*', '#', A-D.  A
 *   hang-up that did not end the call may be asked again: AT+CHUP again,
 *   or ATH after an AT+CHUP the modem took; while one is out, nothing
 *   more is sent.  Mute as it is answers OK with nothing sent, except
 *   Mute(false) while an unmute is owed (the modem may still be muted).
 *
 * Returned Value:
 *   Zero (OK); -ENODEV: the modem is not on; -EBUSY: a call is under way;
 *   -ENOENT: no such call, or not in that state (answer: ringing here;
 *   mute: not ringing here; tones: answered); -EINVAL: a number or tones
 *   not allowed; -ENOTSUP: a code; -EAGAIN: the modem's queue is full,
 *   or a mute is on its way.
 *
 ****************************************************************************/

int call_dial(FAR struct call_s *call, FAR const char *number,
              FAR uint32_t *id);
int call_answer(FAR struct call_s *call, uint32_t id);
int call_hangup(FAR struct call_s *call, uint32_t id);
int call_mute(FAR struct call_s *call, uint32_t id, bool muted);
int call_tones(FAR struct call_s *call, uint32_t id,
               FAR const char *tones);

/****************************************************************************
 * Name: call_hold
 *
 * Description:
 *   Put the call under way on hold, or take it off (AT+CHLD=2, which with
 *   one call holds the active one or resumes the held one, would answer
 *   a second call that waits, and would swap to another call).  The
 *   modem's list is read first (AT+CLCC): only from its answer, if it
 *   lists no other call, no second call has rung in the last
 *   CALL_SECOND_MS, the call is still answered and not as asked, and no
 *   other command waits on the AT channel (else the list is read again,
 *   CALL_HOLD_READS times at most), is AT+CHLD=2 sent; then the ops' held
 *   says how it went.  The modem may still take a second call between
 *   the list and AT+CHLD=2: it tells of none unasked (call waiting's
 *   reports are off), so that moment cannot be closed here.  The call
 *   topic's held follows the modem's list.  id as call_dial()'s others.
 *
 * Returned Value:
 *   Zero (OK): the call is already as asked, nothing sent; -EINPROGRESS:
 *   the list asked for, the answer to come (ops' held); -ENOENT: no such
 *   call, or not answered (ACTIVE); -EALREADY: another call is known,
 *   waiting or not, or rang a moment ago; -EAGAIN: the modem's queue is
 *   full, or a hold is on its way.
 *
 ****************************************************************************/

int call_hold(FAR struct call_s *call, uint32_t id, bool held);

/****************************************************************************
 * Name: call_info
 *
 * Description:
 *   The other end's number, of the call under way or else of the last one;
 *   empty when withheld or not known.
 *
 * Returned Value:
 *   The call's id; 0 before the first.
 *
 ****************************************************************************/

uint32_t call_info(FAR const struct call_s *call, FAR char *number,
                   size_t size);

#endif /* __PNUT_OS_TELEPHONY_CALL_H */
