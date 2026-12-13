/****************************************************************************
 * pnut-os/src/telephony/call.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <pnut/log.h>
#include <pnut/loop.h>

#include "call.h"

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The reasons a call ended, for the log: pnut.TelephonyCall.Reason's */

static FAR const char *const g_call_reasons[] =
{
  "not ended", "hung up here", "ended there", "missed", "declined",
  "busy", "no answer", "failed", "lost"
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void call_poll_done(FAR void *arg, int result, FAR const char *reply);

/****************************************************************************
 * Name: call_now
 *
 * Description:
 *   Milliseconds of the monotonic clock: the topic's answered and ended.
 *
 ****************************************************************************/

static uint64_t call_now(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/****************************************************************************
 * Name: call_send
 ****************************************************************************/

static int call_sendf(FAR struct call_s *call, FAR const char *command,
                      FAR const char *prefix, uint32_t timeout,
                      uint8_t flags, at_done_t done)
{
  if (!call->ready)
    {
      return -ENODEV;
    }

  return call->ops->command(call->arg, command, prefix,
                            timeout > 0 ? timeout : AT_TIMEOUT, flags, done,
                            call);
}

static int call_send(FAR struct call_s *call, FAR const char *command,
                     FAR const char *prefix, uint32_t timeout,
                     at_done_t done)
{
  return call_sendf(call, command, prefix, timeout, 0, done);
}

/****************************************************************************
 * Name: call_last
 *
 * Description:
 *   An answer's last line, without its end, cut to size.
 *
 ****************************************************************************/

static void call_last(FAR const char *reply, FAR char *line, size_t size)
{
  FAR const char *start = reply;
  FAR const char *p;
  size_t n;

  for (p = reply; *p != '\0'; p++)
    {
      if (*p == '\n' && p[1] != '\0')
        {
          start = p + 1;
        }
    }

  n = strcspn(start, "\n");
  if (n >= size)
    {
      n = size - 1;
    }

  memcpy(line, start, n);
  line[n] = '\0';
}

/****************************************************************************
 * Name: call_announce, call_route
 ****************************************************************************/

static void call_announce(FAR struct call_s *call)
{
  call->ops->changed(call->arg, &call->call);
}

static void call_route(FAR struct call_s *call, bool modem)
{
  if (call->routed == modem)
    {
      return;
    }

  call->routed = modem;
  if (call->ops->route != NULL)
    {
      call->ops->route(call->arg, modem);
    }
}

/****************************************************************************
 * Name: call_timer
 *
 * Description:
 *   The poll's timer, while a call is under way.
 *
 ****************************************************************************/

static void call_tick(FAR struct pnut_loop_s *loop,
                      FAR struct pnut_timer_s *timer, FAR void *arg)
{
  call_poll(arg);
}

static void call_timer(FAR struct call_s *call, bool on)
{
  FAR struct pnut_loop_s *loop = call->module->loop;

  if (on && call->timer == NULL)
    {
      if (pnut_timer_start(loop, CALL_POLL_MS, CALL_POLL_MS, call_tick,
                           call, &call->timer) < 0)
        {
          call->timer = NULL;
          pnut_log(call->module, PNUT_LOG_WARNING,
                   "No timer: the call read on the modem's word only");
        }
    }
  else if (!on && call->timer != NULL)
    {
      pnut_timer_cancel(loop, call->timer);
      call->timer = NULL;
    }
}

/****************************************************************************
 * Name: call_begin
 *
 * Description:
 *   A new call: ringing here, or dialled.
 *
 ****************************************************************************/

static void call_begin(FAR struct call_s *call, bool incoming,
                       FAR const char *number)
{
  memset(&call->call, 0, sizeof(call->call));
  if (++call->ids == 0)
    {
      call->ids = 1;
    }

  call->call.id       = call->ids;
  call->call.state    = incoming ? PNUT_TELEPHONY_CALL_STATE_INCOMING :
                        PNUT_TELEPHONY_CALL_STATE_DIALING;
  call->call.incoming = incoming;
  call->call.began    = (int64_t)time(NULL);
  strlcpy(call->number, number, sizeof(call->number));
  call->call.number_known = call->number[0] != '\0';

  call->since    = call_now();
  call->dialled  = 0;
  call->index    = 0;
  call->heard    = 0;
  call->seen     = false;
  call->hanging  = false;
  call->hupping  = false;
  call->hup_ath  = false;
  call->lost     = false;
  call->waiting  = false;
  call->others   = false;
  call->second_at = 0;
  call->holding  = false;
  call->tones[0] = '\0';

  call_timer(call, true);
  pnut_log(call->module, PNUT_LOG_INFO, "Call %" PRIu32 ": %s",
           call->call.id, incoming ? "ringing here" : "dialling");

  /* A call dialled is heard from the start: the network's ringing */

  if (!incoming)
    {
      call_route(call, true);
    }

  call_announce(call);
}

/****************************************************************************
 * Name: call_why
 *
 * Description:
 *   Why the call under way ended, from what is known of it.
 *
 ****************************************************************************/

static uint32_t call_why(FAR const struct call_s *call)
{
  if (call->lost)
    {
      return PNUT_TELEPHONY_CALL_REASON_LOST;
    }

  if (call->call.answered != 0)
    {
      return call->hanging ? PNUT_TELEPHONY_CALL_REASON_HUNG_UP :
             PNUT_TELEPHONY_CALL_REASON_REMOTE;
    }

  if (call->call.incoming)
    {
      return call->hanging ? PNUT_TELEPHONY_CALL_REASON_DECLINED :
             PNUT_TELEPHONY_CALL_REASON_MISSED;
    }

  if (call->hanging)
    {
      return PNUT_TELEPHONY_CALL_REASON_HUNG_UP;
    }

  if (call->heard != 0)
    {
      return call->heard;
    }

  return call->call.state == PNUT_TELEPHONY_CALL_STATE_ALERTING ?
         PNUT_TELEPHONY_CALL_REASON_NO_ANSWER :
         PNUT_TELEPHONY_CALL_REASON_FAILED;
}

/****************************************************************************
 * Name: call_unmute
 *
 * Description:
 *   The microphone unmuted after a call muted: the modem keeps AT+CMUT
 *   across calls.  Owed until done: sent again once the modem is back if
 *   it went, and once the next call is ACTIVE if refused outside a call.
 *
 ****************************************************************************/

static void call_unmuted(FAR void *arg, int result, FAR const char *reply)
{
  FAR struct call_s *call = arg;

  if (result == OK)
    {
      call->unmute = false;
    }
}

static void call_unmute(FAR struct call_s *call)
{
  call->unmute = true;
  call_send(call, "AT+CMUT=0", NULL, 0, call_unmuted);
}

/****************************************************************************
 * Name: call_end
 ****************************************************************************/

static void call_end(FAR struct call_s *call, uint32_t reason)
{
  bool muted = call->call.muted || call->muting;

  if (!call_busy(call))
    {
      return;
    }

  call->call.state  = PNUT_TELEPHONY_CALL_STATE_ENDED;
  call->call.reason = reason;
  call->call.ended  = call_now();
  call->call.muted  = false;
  call->call.held   = false;
  call->tones[0]    = '\0';

  call_timer(call, false);
  call_route(call, false);
  pnut_log(call->module, PNUT_LOG_INFO, "Call %" PRIu32 " ended: %s",
           call->call.id, reason < sizeof(g_call_reasons) /
           sizeof(g_call_reasons[0]) ? g_call_reasons[reason] : "?");
  call_announce(call);

  if (muted)
    {
      call_unmute(call);
    }
}

/****************************************************************************
 * Name: call_mine
 *
 * Description:
 *   Whether a call AT+CLCC lists is the one under way: by its index once
 *   seen; before, by its direction and a state it may be in.
 *
 ****************************************************************************/

static bool call_mine(FAR const struct call_s *call,
                      FAR const struct tel_clcc_s *c)
{
  if (call->seen)
    {
      return c->index == call->index;
    }

  if (c->incoming != call->call.incoming)
    {
      return false;
    }

  if (call->call.incoming)
    {
      return c->stat == TEL_CLCC_INCOMING || c->stat == TEL_CLCC_ACTIVE ||
             c->stat == TEL_CLCC_HELD;
    }

  return c->stat != TEL_CLCC_INCOMING;
}

/****************************************************************************
 * Name: call_number
 *
 * Description:
 *   The other end's number came, after the call began: kept for CallInfo,
 *   and said on the call topic (number_known), announced unless announce
 *   is false (the caller announces).  The number is logged at debug only.
 *
 ****************************************************************************/

static void call_number(FAR struct call_s *call, FAR const char *number,
                        bool announce)
{
  strlcpy(call->number, number, sizeof(call->number));
  call->call.number_known = true;
  pnut_log(call->module, PNUT_LOG_INFO, "Call %" PRIu32 ": its number came",
           call->call.id);
  pnut_log(call->module, PNUT_LOG_DEBUG, "Call %" PRIu32 ": %s",
           call->call.id, call->number);
  if (announce)
    {
      call_announce(call);
    }
}

/****************************************************************************
 * Name: call_follow
 *
 * Description:
 *   The call under way, as AT+CLCC lists it: its state followed, whether
 *   it is on hold, and its number if it came only now; announced when
 *   any of these changed.
 *
 ****************************************************************************/

static void call_follow(FAR struct call_s *call,
                        FAR const struct tel_clcc_s *c)
{
  bool changed = false;            /* Besides the state */
  uint32_t state;
  bool held;

  switch (c->stat)
    {
      case TEL_CLCC_ACTIVE:
      case TEL_CLCC_HELD:
        state = PNUT_TELEPHONY_CALL_STATE_ACTIVE;
        break;

      case TEL_CLCC_DIALING:
        state = PNUT_TELEPHONY_CALL_STATE_DIALING;
        break;

      case TEL_CLCC_ALERTING:
        state = PNUT_TELEPHONY_CALL_STATE_ALERTING;
        break;

      default:
        state = PNUT_TELEPHONY_CALL_STATE_INCOMING;
        break;
    }

  call->seen  = true;
  call->index = c->index;
  if (call->number[0] == '\0' && c->number[0] != '\0')
    {
      call_number(call, c->number, false);
      changed = true;
    }

  held = c->stat == TEL_CLCC_HELD;
  if (held != call->call.held)
    {
      call->call.held = held;
      pnut_log(call->module, PNUT_LOG_INFO, "Call %" PRIu32 ": %s",
               call->call.id, held ? "on hold" : "off hold");
      changed = true;
    }

  if (state == call->call.state)
    {
      if (changed)
        {
          call_announce(call);
        }

      return;
    }

  if (state == PNUT_TELEPHONY_CALL_STATE_ACTIVE && call->call.answered == 0)
    {
      call->call.answered = call_now();
      call_route(call, true);

      /* An unmute owed, refused outside a call: in one now, unless this
       * call is muted, or a mute is on its way
       */

      if (call->unmute && !call->call.muted && !call->muting)
        {
          call_unmute(call);
        }
    }

  call->call.state = state;
  pnut_log(call->module, PNUT_LOG_INFO, "Call %" PRIu32 ": %s",
           call->call.id,
           state == PNUT_TELEPHONY_CALL_STATE_ACTIVE ? "answered" :
           state == PNUT_TELEPHONY_CALL_STATE_ALERTING ? "ringing there" :
           "dialling");
  call_announce(call);
}

/****************************************************************************
 * Name: call_unseen
 *
 * Description:
 *   A call dialled that AT+CLCC has not listed since ATD's answer: given
 *   up, FAILED, and AT+CHUP sent in case the modem is only slow, unless
 *   the modem listed another call, which AT+CHUP would end.  If it places
 *   the call all the same, a later read takes it up.
 *
 ****************************************************************************/

static void call_dropped(FAR void *arg, int result, FAR const char *reply)
{
  if (result != -ECANCELED)
    {
      call_poll(arg);
    }
}

static void call_unseen(FAR struct call_s *call, bool alone)
{
  call_end(call, call_why(call));
  if (alone && call_send(call, "AT+CHUP", NULL, 0, call_dropped) < 0)
    {
      pnut_log(call->module, PNUT_LOG_WARNING, "Call %" PRIu32
               ": not hung up, the modem busy", call->call.id);
    }
}

/****************************************************************************
 * Name: call_update
 *
 * Description:
 *   AT+CLCC's answer: the call under way followed, or ended when it is no
 *   longer listed; with none under way, one listed is taken up: ringing
 *   here, or one already there as the modem came (Telephony restarted, the
 *   modem left on), or else one still listed as waiting.  A second call
 *   waiting is left alone while one is under way.
 *
 ****************************************************************************/

static void call_update(FAR struct call_s *call, FAR const char *reply)
{
  FAR const char *p = reply;
  struct tel_clcc_s mine;
  struct tel_clcc_s other;
  struct tel_clcc_s waiter;
  struct tel_clcc_s c;
  char line[128];
  bool found = false;
  bool another = false;
  bool waits = false;
  size_t n;

  while (*p != '\0')
    {
      n = strcspn(p, "\n");
      if (n < sizeof(line))
        {
          memcpy(line, p, n);
          line[n] = '\0';
          if (tel_clcc(line, &c) == OK && c.voice)
            {
              if (call_busy(call) && !found && call_mine(call, &c))
                {
                  mine  = c;
                  found = true;
                }
              else if (c.stat == TEL_CLCC_WAITING)
                {
                  if (!waits)
                    {
                      waiter = c;
                    }

                  waits = true;
                }
              else if (c.stat != TEL_CLCC_DISCONNECT && !another)
                {
                  other   = c;
                  another = true;
                }
            }
        }

      p += n;
      if (*p == '\n')
        {
          p++;
        }
    }

  if (waits && !call->waiting)
    {
      pnut_log(call->module, PNUT_LOG_INFO,
               "A second call waits: left alone, one call at a time");
    }

  call->waiting = waits;
  call->others  = call_busy(call) && (another || waits);

  if (call_busy(call))
    {
      if (found && mine.stat != TEL_CLCC_DISCONNECT)
        {
          call_follow(call, &mine);
        }
      else if (call->seen || call->hanging || call->heard != 0 ||
               call->lost || call->call.incoming)
        {
          call_end(call, call_why(call));
        }
      else if (call_now() - call->since >= CALL_UNSEEN_MS)
        {
          call_unseen(call, !another && !waits);
        }
    }

  /* A call waiting with none other may stay listed as waiting: it rings
   * here all the same
   */

  if (!call_busy(call) && !another && waits)
    {
      other   = waiter;
      another = true;
    }

  if (!call_busy(call) && another)
    {
      call_begin(call, other.incoming, other.number);
      call_follow(call, &other);
      call->others = false;       /* The next read tells */
    }
}

/****************************************************************************
 * Name: call_poll_done
 ****************************************************************************/

static void call_poll_done(FAR void *arg, int result, FAR const char *reply)
{
  FAR struct call_s *call = arg;

  call->polling = false;
  if (result == -ECANCELED)
    {
      call->again = false;
      return;
    }

  if (result == OK)
    {
      call_update(call, reply);
    }

  if (call->again)
    {
      call->again = false;
      call_poll(call);
    }
}

/****************************************************************************
 * Name: call_dialled, call_answered, call_hung, call_athed
 *
 * Description:
 *   ATD, ATA, AT+CHUP and ATH answered: the calls read again.  ATD
 *   refused: the call was not placed, and ends; its error line says why
 *   (BUSY, NO ANSWER, or another).  A hang-up answered, taken or not, may
 *   be tried again.
 *
 ****************************************************************************/

static void call_dialled(FAR void *arg, int result, FAR const char *reply)
{
  FAR struct call_s *call = arg;
  char last[48];

  if (result == -ECANCELED || !call_busy(call) ||
      call->call.id != call->dialled)
    {
      return;
    }

  if (result == -EIO)
    {
      call_last(reply, last, sizeof(last));
      if (strcmp(last, "BUSY") == 0)
        {
          call->heard = PNUT_TELEPHONY_CALL_REASON_BUSY;
        }
      else if (strcmp(last, "NO ANSWER") == 0)
        {
          call->heard = PNUT_TELEPHONY_CALL_REASON_NO_ANSWER;
        }

      pnut_log(call->module, PNUT_LOG_INFO, "Call %" PRIu32
               ": not placed: %s", call->call.id, last);
      call_end(call, call_why(call));
      return;
    }

  /* Placed, or no answer: AT+CLCC has a while from now to list it */

  call->since = call_now();
  call_poll(call);
}

static void call_answered(FAR void *arg, int result, FAR const char *reply)
{
  FAR struct call_s *call = arg;
  char last[48];

  if (result == -ECANCELED)
    {
      return;
    }

  if (result < 0)
    {
      call_last(reply, last, sizeof(last));
      pnut_log(call->module, PNUT_LOG_WARNING, "Call %" PRIu32
               ": not answered: %s", call->call.id,
               result == -EIO ? last : "no answer");
    }

  call_poll(call);
}

static void call_athed(FAR void *arg, int result, FAR const char *reply)
{
  FAR struct call_s *call = arg;

  call->hupping = false;
  call->hup_ath = false;
  if (result != -ECANCELED)
    {
      call_poll(call);
    }
}

static void call_hung(FAR void *arg, int result, FAR const char *reply)
{
  FAR struct call_s *call = arg;
  char last[48];

  call->hupping = false;
  if (result == -ECANCELED)
    {
      return;
    }

  /* Taken, but if the call stays, ATH the next time */

  if (result == OK)
    {
      call->hup_ath = true;
    }

  /* ATH only when AT+CHUP is refused: on the AT channel it may end what
   * else is up there, and mobile data has its own channel
   */

  if (result != OK && call_busy(call) && call->hanging)
    {
      call_last(reply, last, sizeof(last));
      pnut_log(call->module, PNUT_LOG_WARNING, "Call %" PRIu32
               ": AT+CHUP failed: %s; ATH", call->call.id,
               result == -EIO ? last : "no answer");
      if (call_send(call, "ATH", NULL, 0, call_athed) >= 0)
        {
          call->hupping = true;
          return;
        }
    }

  call_poll(call);
}

/****************************************************************************
 * Name: call_muted
 ****************************************************************************/

static void call_muted(FAR void *arg, int result, FAR const char *reply)
{
  FAR struct call_s *call = arg;

  call->muting = false;
  if (result == OK && !call->mute)
    {
      call->unmute = false;           /* Unmuted: nothing owed */
    }

  if (result == -ECANCELED || !call_busy(call) ||
      call->call.id != call->mute_for)
    {
      return;
    }

  if (result != OK)
    {
      pnut_log(call->module, PNUT_LOG_WARNING, "Call %" PRIu32
               ": the microphone not %s", call->call.id,
               call->mute ? "muted" : "unmuted");
      return;
    }

  if (call->call.muted != call->mute)
    {
      call->call.muted = call->mute;
      pnut_log(call->module, PNUT_LOG_INFO, "Call %" PRIu32 ": %s",
               call->call.id, call->mute ? "muted" : "unmuted");
      call_announce(call);
    }
}

/****************************************************************************
 * Name: call_tone_next
 *
 * Description:
 *   The next tone waiting, one command each (3GPP 27.007's AT+VTS takes
 *   one).  Tones are never logged: they may be a PIN.
 *
 ****************************************************************************/

static void call_toned(FAR void *arg, int result, FAR const char *reply);

static void call_tone_next(FAR struct call_s *call)
{
  char cmd[12];

  if (call->toning || call->tones[0] == '\0')
    {
      return;
    }

  snprintf(cmd, sizeof(cmd), "AT+VTS=%c", call->tones[0]);
  memmove(call->tones, call->tones + 1, strlen(call->tones));
  if (call_sendf(call, cmd, NULL, 0, AT_SECRET, call_toned) < 0)
    {
      pnut_log(call->module, PNUT_LOG_WARNING, "Call %" PRIu32
               ": tones dropped, the modem busy", call->call.id);
      call->tones[0] = '\0';
      return;
    }

  call->toning = true;
}

static void call_toned(FAR void *arg, int result, FAR const char *reply)
{
  FAR struct call_s *call = arg;

  call->toning = false;
  if (result == -ECANCELED)
    {
      return;
    }

  if (result != OK)
    {
      pnut_log(call->module, PNUT_LOG_WARNING, "Call %" PRIu32
               ": a tone refused", call->call.id);
    }

  if (call_busy(call) &&
      call->call.state == PNUT_TELEPHONY_CALL_STATE_ACTIVE)
    {
      call_tone_next(call);
    }
  else
    {
      call->tones[0] = '\0';
    }
}

/****************************************************************************
 * Name: call_hold_told, call_hold_listed, call_held
 *
 * Description:
 *   Hold's steps: the modem's list read afresh, since a second call that
 *   began to wait after the last read would be answered by AT+CHLD=2 (the
 *   modem tells of no call waiting unasked); AT+CHLD=2 sent from its
 *   answer alone, when it lists no other call, none rang a moment ago,
 *   the call is still answered and not as asked, and nothing else waits
 *   on the AT channel (call_hold()).  AT+CHLD=2 answered: the calls read
 *   again, which says whether the call is on hold.
 *
 ****************************************************************************/

static bool call_crowded(FAR const struct call_s *call)
{
  return call->waiting || call->others ||
         (call->second_at != 0 &&
          call_now() - call->second_at < CALL_SECOND_MS);
}

static void call_hold_told(FAR struct call_s *call, int result)
{
  if (!call->hold_asked)
    {
      return;
    }

  call->hold_asked = false;
  if (call->ops->held != NULL)
    {
      call->ops->held(call->arg, result);
    }
}

static void call_held(FAR void *arg, int result, FAR const char *reply);

static void call_hold_listed(FAR void *arg, int result,
                             FAR const char *reply)
{
  FAR struct call_s *call = arg;
  int ret;

  if (result != OK)
    {
      call->holding = false;
      call_hold_told(call, result == -ECANCELED ? -ENODEV : -EIO);
      return;
    }

  call_update(call, reply);
  if (!call_busy(call) || call->call.id != call->hold_for ||
      call->call.state != PNUT_TELEPHONY_CALL_STATE_ACTIVE)
    {
      ret = -ENOENT;
    }
  else if (call_crowded(call))
    {
      ret = -EALREADY;
    }
  else if (call->call.held == call->hold_want)
    {
      ret = OK;
    }
  else if (call->ops->idle != NULL && !call->ops->idle(call->arg))
    {
      /* Other commands wait: AT+CHLD=2 would go after them, the list
       * older by then.  Read again, behind them.
       */

      if (++call->hold_reads < CALL_HOLD_READS &&
          call_send(call, "AT+CLCC", "+CLCC:", 0, call_hold_listed) >= 0)
        {
          return;
        }

      ret = -EAGAIN;
    }
  else if (call_send(call, "AT+CHLD=2", NULL, 0, call_held) < 0)
    {
      ret = -EAGAIN;
    }
  else
    {
      pnut_log(call->module, PNUT_LOG_INFO, "Call %" PRIu32 ": %s",
               call->call.id, call->hold_want ? "holding" : "resuming");
      call_hold_told(call, OK);
      return;
    }

  if (ret == -EALREADY)
    {
      pnut_log(call->module, PNUT_LOG_INFO, "Call %" PRIu32
               ": not held, another call is there", call->call.id);
    }

  call->holding = false;
  call_hold_told(call, ret);
}

static void call_held(FAR void *arg, int result, FAR const char *reply)
{
  FAR struct call_s *call = arg;
  char last[48];

  call->holding = false;
  if (result == -ECANCELED)
    {
      return;
    }

  if (result != OK)
    {
      call_last(reply, last, sizeof(last));
      pnut_log(call->module, PNUT_LOG_WARNING, "Call %" PRIu32
               ": AT+CHLD=2 failed: %s", call->call.id,
               result == -EIO ? last : "no answer");
    }

  call_poll(call);
}

/****************************************************************************
 * Name: call_clip
 ****************************************************************************/

static void call_clip(FAR void *arg, int result, FAR const char *reply)
{
  FAR struct call_s *call = arg;
  char last[48];

  call->clipping = false;
  if (result == OK)
    {
      call->clip = true;
    }
  else if (result != -ECANCELED)
    {
      call_last(reply, last, sizeof(last));
      pnut_log(call->module, PNUT_LOG_INFO,
               "The caller's number not asked for yet: %s",
               result == -EIO ? last : "no answer");
    }
}

/****************************************************************************
 * Name: call_second
 *
 * Description:
 *   A RING or +CLIP while the call under way is not the one ringing here:
 *   a second call, waiting from now, until AT+CLCC no longer lists one.
 *
 ****************************************************************************/

static void call_second(FAR struct call_s *call)
{
  if (call->call.state == PNUT_TELEPHONY_CALL_STATE_INCOMING)
    {
      return;
    }

  if (!call->waiting)
    {
      pnut_log(call->module, PNUT_LOG_INFO,
               "A second call rings: left alone, one call at a time");
    }

  call->waiting   = true;
  call->second_at = call_now();
}

/****************************************************************************
 * Name: call_find
 *
 * Description:
 *   Whether id names the call under way (0 for it, whichever).
 *
 ****************************************************************************/

static bool call_find(FAR const struct call_s *call, uint32_t id)
{
  return call_busy(call) && (id == 0 || id == call->call.id);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void call_init(FAR struct call_s *call, FAR struct pnut_module_s *module,
               FAR const struct call_ops_s *ops, FAR void *arg)
{
  memset(call, 0, sizeof(*call));
  call->module     = module;
  call->ops        = ops;
  call->arg        = arg;
  call->call.state = PNUT_TELEPHONY_CALL_STATE_IDLE;
}

void call_stop(FAR struct call_s *call)
{
  call_timer(call, false);
  call->ready = false;
}

void call_ready(FAR struct call_s *call)
{
  call->ready   = true;
  call->polling = false;
  call->again   = false;
  call->muting  = false;
  call->toning  = false;
  call->hupping = false;
  call->holding = false;
  call_hold_told(call, -ENODEV);
  if (call->unmute)
    {
      call_unmute(call);
    }

  call_poll(call);
}

void call_gone(FAR struct call_s *call)
{
  /* Nothing more goes to the modem; what is out is cancelled */

  call->ready    = false;
  call->polling  = false;
  call->again    = false;
  call->toning   = false;
  call->hupping  = false;
  call->holding  = false;
  call->clip     = false;
  call->clipping = false;
  if (call_busy(call))
    {
      call->lost = true;
      call_end(call, PNUT_TELEPHONY_CALL_REASON_LOST);
    }

  call->muting = false;
  call_timer(call, false);
}

void call_off_air(FAR struct call_s *call)
{
  if (call_busy(call))
    {
      pnut_log(call->module, PNUT_LOG_INFO,
               "Call %" PRIu32 ": airplane mode, the call goes",
               call->call.id);
      call->lost = true;
    }
}

void call_sim(FAR struct call_s *call)
{
  if (!call->clip && !call->clipping &&
      call_send(call, "AT+CLIP=1", NULL, 0, call_clip) >= 0)
    {
      call->clipping = true;
    }
}

bool call_urc(FAR struct call_s *call, FAR const char *line)
{
  char number[TEL_NUMBER];

  if (strcmp(line, "RING") == 0)
    {
      /* The caller's number follows, or AT+CLCC lists it.  With a call
       * under way that is not the one ringing here, a second call: it
       * waits, from now (Hold must not answer it)
       */

      if (!call_busy(call))
        {
          call_poll(call);
        }
      else
        {
          call_second(call);
        }

      return true;
    }

  if (strncmp(line, "+CLIP:", 6) == 0)
    {
      if (tel_clip(line, number, sizeof(number)) < 0)
        {
          return true;
        }

      if (!call_busy(call) && call->ready)
        {
          call_begin(call, true, number);
          if (!call->polling)
            {
              call_poll(call);
            }
        }
      else if (call->call.state == PNUT_TELEPHONY_CALL_STATE_INCOMING)
        {
          if (call->number[0] == '\0' && number[0] != '\0')
            {
              call_number(call, number, true);
            }
        }
      else if (call_busy(call))
        {
          call_second(call);
        }

      return true;
    }

  if (strncmp(line, "BUSY", 4) == 0 || strncmp(line, "NO ANSWER", 9) == 0)
    {
      if (call_busy(call) && !call->call.incoming)
        {
          call->heard = line[0] == 'B' ? PNUT_TELEPHONY_CALL_REASON_BUSY :
                        PNUT_TELEPHONY_CALL_REASON_NO_ANSWER;
          call_poll(call);
        }

      return true;
    }

  if (strncmp(line, "NO CARRIER", 10) == 0 ||
      strncmp(line, "NO DIALTONE", 11) == 0 ||
      strncmp(line, "VOICE CALL:", 11) == 0)
    {
      if (call_busy(call))
        {
          call_poll(call);
        }

      return true;
    }

  /* A call the modem tells of: perhaps one not seen yet */

  if (strncmp(line, "MISSED_CALL", 11) == 0 ||
      strncmp(line, "+CLCC:", 6) == 0)
    {
      call_poll(call);
      return true;
    }

  if (strcmp(line, "PB DONE") == 0)
    {
      call_sim(call);
      return true;
    }

  return false;
}

void call_poll(FAR struct call_s *call)
{
  if (!call->ready)
    {
      return;
    }

  if (call->polling)
    {
      call->again = true;
      return;
    }

  if (call_send(call, "AT+CLCC", "+CLCC:", 0, call_poll_done) >= 0)
    {
      call->polling = true;
    }
}

bool call_busy(FAR const struct call_s *call)
{
  return call->call.state == PNUT_TELEPHONY_CALL_STATE_INCOMING ||
         call->call.state == PNUT_TELEPHONY_CALL_STATE_DIALING ||
         call->call.state == PNUT_TELEPHONY_CALL_STATE_ALERTING ||
         call->call.state == PNUT_TELEPHONY_CALL_STATE_ACTIVE;
}

int call_dial(FAR struct call_s *call, FAR const char *number,
              FAR uint32_t *id)
{
  char cmd[TEL_NUMBER + 8];
  int ret;

  if (!call->ready)
    {
      return -ENODEV;
    }

  if (call_busy(call))
    {
      return -EBUSY;
    }

  if (!tel_number(number))
    {
      return -EINVAL;
    }

  /* A code: USSD, or the network's services (a PIN's change among
   * them), which come later
   */

  if (number[strlen(number) - 1] == '#')
    {
      return -ENOTSUP;
    }

  snprintf(cmd, sizeof(cmd), "ATD%s;", number);
  ret = call_send(call, cmd, NULL, CALL_DIAL_MS, call_dialled);
  if (ret < 0)
    {
      pnut_log(call->module, PNUT_LOG_WARNING, "Cannot dial: %d", ret);
      return -EAGAIN;
    }

  call_begin(call, false, number);
  call->dialled = call->call.id;
  *id           = call->call.id;
  return OK;
}

int call_answer(FAR struct call_s *call, uint32_t id)
{
  if (!call_find(call, id) ||
      call->call.state != PNUT_TELEPHONY_CALL_STATE_INCOMING)
    {
      return -ENOENT;
    }

  if (call_send(call, "ATA", NULL, CALL_DIAL_MS, call_answered) < 0)
    {
      return -EAGAIN;
    }

  pnut_log(call->module, PNUT_LOG_INFO, "Call %" PRIu32 ": answering",
           call->call.id);
  return OK;
}

int call_hangup(FAR struct call_s *call, uint32_t id)
{
  if (!call_find(call, id))
    {
      return -ENOENT;
    }

  /* One out: its answer reads the calls.  Else sent again, since the one
   * before did not end the call
   */

  if (call->hupping)
    {
      return OK;
    }

  if (call_send(call, call->hup_ath ? "ATH" : "AT+CHUP", NULL, 0,
                call->hup_ath ? call_athed : call_hung) < 0)
    {
      return -EAGAIN;
    }

  call->hanging = true;
  call->hupping = true;
  pnut_log(call->module, PNUT_LOG_INFO, "Call %" PRIu32 ": %s%s",
           call->call.id,
           call->call.state == PNUT_TELEPHONY_CALL_STATE_INCOMING ?
           "declining" : "hanging up", call->hup_ath ? ", ATH" : "");
  return OK;
}

int call_mute(FAR struct call_s *call, uint32_t id, bool muted)
{
  if (!call_find(call, id) ||
      call->call.state == PNUT_TELEPHONY_CALL_STATE_INCOMING)
    {
      return -ENOENT;
    }

  if (call->muting)
    {
      return -EAGAIN;
    }

  /* Unmuted already, unless an unmute is owed: the modem may be muted */

  if (call->call.muted == muted && (muted || !call->unmute))
    {
      return OK;
    }

  if (call_send(call, muted ? "AT+CMUT=1" : "AT+CMUT=0", NULL, 0,
                call_muted) < 0)
    {
      return -EAGAIN;
    }

  call->muting   = true;
  call->mute     = muted;
  call->mute_for = call->call.id;
  return OK;
}

int call_tones(FAR struct call_s *call, uint32_t id,
               FAR const char *tones)
{
  size_t have = strlen(call->tones);
  size_t n = strlen(tones);
  size_t i;
  int c;

  if (!call_find(call, id) ||
      call->call.state != PNUT_TELEPHONY_CALL_STATE_ACTIVE)
    {
      return -ENOENT;
    }

  if (n == 0 || n >= CALL_TONES)
    {
      return -EINVAL;
    }

  for (i = 0; i < n; i++)
    {
      c = toupper((unsigned char)tones[i]);
      if (!isdigit(c) && c != '*' && c != '#' && (c < 'A' || c > 'D'))
        {
          return -EINVAL;
        }
    }

  if (have + n >= CALL_TONES)
    {
      return -EAGAIN;
    }

  for (i = 0; i < n; i++)
    {
      call->tones[have + i] = (char)toupper((unsigned char)tones[i]);
    }

  call->tones[have + n] = '\0';
  call_tone_next(call);
  return OK;
}

int call_hold(FAR struct call_s *call, uint32_t id, bool held)
{
  if (!call_find(call, id) ||
      call->call.state != PNUT_TELEPHONY_CALL_STATE_ACTIVE)
    {
      return -ENOENT;
    }

  if (call_crowded(call))
    {
      return -EALREADY;
    }

  if (call->holding)
    {
      return -EAGAIN;
    }

  if (call->call.held == held)
    {
      return OK;
    }

  if (call_send(call, "AT+CLCC", "+CLCC:", 0, call_hold_listed) < 0)
    {
      return -EAGAIN;
    }

  call->holding    = true;
  call->hold_asked = true;
  call->hold_reads = 0;
  call->hold_want  = held;
  call->hold_for   = call->call.id;
  return -EINPROGRESS;
}

uint32_t call_info(FAR const struct call_s *call, FAR char *number,
                   size_t size)
{
  strlcpy(number, call->number, size);
  return call->call.id;
}
