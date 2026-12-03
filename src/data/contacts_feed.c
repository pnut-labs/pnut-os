/****************************************************************************
 * pnut-os/src/data/contacts_feed.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The call history's feed (RFC 0038, C3): Telephony's call topic says how
 * a call goes, never its number (RFC 0005); CallInfo gives the number to
 * the data program.  Each call is asked its number while under way (or
 * once ended, until the next call: CallInfo gives the last one's), and
 * goes into Contacts once it ended: the topic keeps an ended call until
 * the next, so one that ended before this started, which the program's
 * last run kept, is not given again.  A call is told apart by its id and
 * when it began, as Telephony started again counts from 1 again.  Ended
 * with no number yet, it is asked once more (Telephony may have begun it
 * from AT+CLCC before +CLIP told the number), and a failed ask once more
 * a little later; then it is kept as withheld.  No number is logged.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <inttypes.h>
#include <string.h>
#include <time.h>

#include <pnut/log.h>
#include <pnut/msg.h>
#include <pnut/timer.h>

#include "contacts_feed.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CFEED_TIMEOUT  5000
#define CFEED_RETRY    1000         /* A failed ask asked again after */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint64_t cfeed_now(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void cfeed_unretry(FAR struct cfeed_s *f)
{
  if (f->retry != NULL)
    {
      pnut_timer_cancel(f->module.loop, f->retry);
      f->retry = NULL;
    }
}

/* The call ended into the history, once */

static void cfeed_give(FAR struct cfeed_s *f)
{
  pnut_contacts_call_t call;
  int ret;

  cfeed_unretry(f);
  f->waiting = false;
  f->fed = f->ended.id;
  cfeed_to_call(&f->ended, f->known ? f->number : "", &call);
  ret = contacts_call(f->contacts, &call);
  if (ret < 0)
    {
      pnut_log(&f->module, PNUT_LOG_WARNING, "Call %" PRIu32
               " not kept: %d", f->ended.id, ret);
    }
}

static void cfeed_ask(FAR struct cfeed_s *f);

static void cfeed_retry_due(FAR struct pnut_loop_s *loop,
                            FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct cfeed_s *f = arg;

  f->retry = NULL;
  if (f->waiting)
    {
      cfeed_ask(f);
    }
}

static void cfeed_info(FAR struct pnut_telephony_client_s *client,
                       int status, FAR const pnut_telephony_call_info_t *out,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct cfeed_s *f = arg;
  bool failed = status != PNUT_STATUS_OK;

  f->asking = false;
  if (!failed && out != NULL && out->id == f->id)
    {
      strlcpy(f->number, out->number, sizeof(f->number));
      f->known = true;
    }
  else if (failed)
    {
      pnut_log(&f->module, PNUT_LOG_WARNING, "Call %" PRIu32
               ": no number: %d", f->id, status);
    }

  if (!f->waiting || f->ended.id != f->id)
    {
      return;
    }

  /* Ended: kept with its number.  None yet: an answer from while it rang
   * is asked again (the number may have come since); a failed ask, once
   * more a little later; then it is kept without
   */

  if (f->number[0] != '\0')
    {
      cfeed_give(f);
    }
  else if (!f->final)
    {
      cfeed_ask(f);
    }
  else if (failed && !f->retried &&
           pnut_timer_start(f->module.loop, CFEED_RETRY, 0, cfeed_retry_due,
                            f, &f->retry) >= 0)
    {
      f->retried = true;
    }
  else
    {
      cfeed_give(f);
    }
}

static void cfeed_ask(FAR struct cfeed_s *f)
{
  pnut_telephony_call_info_request_t in;

  if (f->asking)
    {
      return;
    }

  f->final = f->waiting;          /* Asked once it ended: the last word */
  memset(&in, 0, sizeof(in));
  if (pnut_telephony_call_info(&f->tel, &in, CFEED_TIMEOUT, cfeed_info,
                               f) < 0)
    {
      cfeed_info(&f->tel, PNUT_STATUS_UNAVAILABLE, NULL, NULL, f);
      return;
    }

  f->asking = true;
}

static void cfeed_call(FAR struct pnut_telephony_call_reader_s *reader,
                       FAR const pnut_telephony_call_t *msg, FAR void *arg)
{
  FAR struct cfeed_s *f = arg;

  if (msg->id == 0)
    {
      return;                     /* No call since Telephony started */
    }

  /* Another call: by its id, or by when it began (Telephony started
   * again counts from 1 again), or under way again once kept.  One ended
   * still waiting for its number is kept without it.
   */

  if (msg->id != f->id || msg->began != f->began ||
      (msg->state != PNUT_TELEPHONY_CALL_STATE_ENDED && msg->id == f->fed))
    {
      if (f->waiting)
        {
          cfeed_give(f);
        }

      f->id      = msg->id;
      f->began   = msg->began;
      f->known   = false;
      f->final   = false;         /* An ask still out is the last one's */
      f->retried = false;
      f->fed     = 0;
      f->number[0] = '\0';
    }

  if (msg->state != PNUT_TELEPHONY_CALL_STATE_ENDED)
    {
      if (!f->known)
        {
          cfeed_ask(f);
        }

      return;
    }

  /* Ended: kept once; one that ended before this started was the last
   * run's
   */

  if (msg->id == f->fed || f->waiting || msg->ended < f->since)
    {
      f->fed = msg->ended < f->since ? msg->id : f->fed;
      return;
    }

  f->ended   = *msg;
  f->waiting = true;
  if (f->number[0] != '\0')
    {
      cfeed_give(f);
    }
  else
    {
      cfeed_ask(f);               /* Answered: cfeed_info gives it */
    }
}

static void cfeed_tel_state(FAR struct pnut_telephony_client_s *client,
                            bool connected, FAR void *arg)
{
}

static int cfeed_start(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct cfeed_s *f = (FAR struct cfeed_s *)module;
  int ret;

  f->since = cfeed_now();
  ret = pnut_telephony_connect(loop, f->telephony, cfeed_tel_state, f,
                               &f->tel);
  if (ret >= 0)
    {
      f->tel_open = true;
      ret = pnut_telephony_call_subscribe(loop, cfeed_call, f, &f->reader);
    }

  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_WARNING, "No calls kept: %d", ret);
    }
  else
    {
      f->reading = true;
    }

  pnut_module_ready(module);
  return 0;
}

static void cfeed_stop(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct cfeed_s *f = (FAR struct cfeed_s *)module;

  cfeed_unretry(f);
  if (f->reading)
    {
      pnut_telephony_call_unsubscribe(&f->reader);
      f->reading = false;
    }

  if (f->tel_open)
    {
      pnut_telephony_disconnect(&f->tel);
      f->tel_open = false;
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void cfeed_init(FAR struct cfeed_s *f, FAR struct contacts_s *contacts,
                FAR const char *telephony)
{
  memset(f, 0, sizeof(*f));
  f->module.name  = "calls-feed";
  f->module.start = cfeed_start;
  f->module.stop  = cfeed_stop;
  f->contacts     = contacts;
  f->telephony    = telephony;
}

void cfeed_to_call(FAR const pnut_telephony_call_t *in,
                   FAR const char *number, FAR pnut_contacts_call_t *out)
{
  memset(out, 0, sizeof(*out));
  strlcpy(out->number, number, sizeof(out->number));
  out->direction = in->incoming ? PNUT_CONTACTS_CALL_DIRECTION_IN :
                                  PNUT_CONTACTS_CALL_DIRECTION_OUT;
  out->began = in->began;
  if (in->answered != 0)
    {
      out->result  = PNUT_CONTACTS_CALL_RESULT_ANSWERED;
      out->seconds = in->ended > in->answered ?
                     (uint32_t)((in->ended - in->answered + 500) / 1000) :
                     0;
    }
  else if (!in->incoming)
    {
      out->result = PNUT_CONTACTS_CALL_RESULT_UNANSWERED;
    }
  else if (in->reason == PNUT_TELEPHONY_CALL_REASON_DECLINED)
    {
      out->result = PNUT_CONTACTS_CALL_RESULT_DECLINED;
    }
  else
    {
      out->result = PNUT_CONTACTS_CALL_RESULT_MISSED;
    }
}
