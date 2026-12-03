/****************************************************************************
 * pnut-os/src/system/alarms_post.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* An alarm's notifications (RFC 0020), posted by Time's program for the
 * alarm's app, as Time's alarms tell of each event.  A ring alarm's
 * (Clock 5, clock.md):
 *
 *   - Snoozed: "Snoozed until 07:25", titled with its label (or "Alarm"),
 *     ongoing, on the app's "snoozed" channel, posted quietly (the owner
 *     just snoozed it); opened, the app shows the alarm; its Stop button
 *     has the app stop the snooze.  One per alarm: a group of its own.
 *   - Missed: "Missed alarm", its time (the one it went off for, not
 *     when it last rang after a snooze) and label, on the "missed"
 *     channel; opened, the app shows the alarm.  The snoozed one goes.
 *   - Ringing again, stopped, removed or replaced: the snoozed one taken
 *     back.
 *
 * A notify alarm's (Calendar's reminders, calendar.md choice 1a;
 * Reminders' due alerts), which no reader of the alarm topic can post:
 * the alarm gone from List once it went off.
 *
 *   - Due: on the alarm's own channel, titled with its label (or, without
 *     one, the time it was due: "07:25"), no text; opened, it starts the
 *     app with the action "alarm", its data the alarm's id.  No button
 *     (Reminders' Done would need the alarm to say so: a field of its
 *     own), not ongoing.  A group of its own per alarm: a repeating one's
 *     replaces its last.
 *   - Missed (more than 15 minutes late: after a restart, or a step of
 *     the clock): the same, posted quietly, carrying when it was due, its
 *     time in the list (else Notifications would show when it was posted,
 *     or keep an earlier one's of its group).
 *   - Snoozed, stopped: nothing.  Time neither rings nor snoozes one;
 *     Reminders keeps a snooze of its own, as a one-off alarm.
 *
 * Until Notifications takes them, they wait in a queue (alarms_post.h),
 * where the ring alarms' come first: a notify alarm's has room only while
 * 8 places stay free, and 16 of an app's at most; past them the newest
 * goes.  A ring alarm's, the queue full, has the oldest notify alarm's go,
 * or, with none, the oldest; never the one sent.  How many went is
 * logged, never which.  A post refused as not found (the app has no
 * manifest, or the channel is not in it) is logged, the app's id told; a
 * take-back of nothing is not.
 *
 * Their words are the app's, from its catalogue (RFC 0037: a service
 * posting for an app uses the app's domain, as Messages' does); the
 * Clock app's lists this file.  A notify alarm's carry none of this
 * file's.  A label is never logged.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <pnut/log.h>
#include <pnut/msg.h>
#include <pnut/timer.h>

#ifdef CONFIG_LIBC_LOCALE_GETTEXT
#  include <libintl.h>
#endif

#include "alarms_post.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define POST_TIMEOUT  5000
#define POST_DOT      " \xc2\xb7 "        /* The middle dot between parts */

/* Its words, marked, and translated in the alarm's app's domain where
 * they are used.  Without gettext (the tests), the English.
 */

#ifndef N_
#  define N_(s)  s
#endif

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR const char *post_text(FAR const char *app, FAR const char *s)
{
#ifdef CONFIG_LIBC_LOCALE_GETTEXT
  return dgettext(app, s);
#else
  return s;
#endif
}

static FAR const struct pnut_tz_s *post_zone(FAR struct alarms_post_s *p)
{
  FAR const struct pnut_tz_s *tz = NULL;

  if (p->config.zone != NULL)
    {
      tz = p->config.zone(p->config.clock);
    }

  return tz != NULL ? tz : &p->utc;
}

/* A time of day in the zone, 24-hour ("07:25") */

static void post_hhmm(FAR struct alarms_post_s *p, int64_t t,
                      FAR char *buf, size_t size)
{
  struct tm tm;

  pnut_tz_local(post_zone(p), (time_t)t, &tm, NULL);
  snprintf(buf, size, "%02d:%02d", tm.tm_hour, tm.tm_min);
}

static void post_group(FAR const char *kind, uint32_t id, FAR char *buf,
                       size_t size)
{
  snprintf(buf, size, "%s-%" PRIu32, kind, id);
}

static void post_action(FAR pnut_notification_action_t *a,
                        FAR const char *name, FAR const char *label,
                        uint32_t id)
{
  int i;

  strlcpy(a->name, name, sizeof(a->name));
  strlcpy(a->label, label, sizeof(a->label));
  for (i = 0; i < 4; i++)
    {
      a->data.bytes[i] = (uint8_t)(id >> (8 * i));
    }

  a->data.size = 4;
}

/* The text cut to fit at a character's start */

static void post_cut(FAR const char *text, FAR char *buf, size_t size)
{
  size_t n = strlen(text);

  if (n >= size)
    {
      n = size - 1;
      while (n > 0 && ((uint8_t)text[n] & 0xc0) == 0x80)
        {
          n--;
        }
    }

  memcpy(buf, text, n);
  buf[n] = '\0';
}

static void post_pump(FAR struct alarms_post_s *p);

/* The oldest done with: sent and answered, or given up */

static void post_pop(FAR struct alarms_post_s *p)
{
  p->head  = (p->head + 1) % ALARMS_POST_QUEUE;
  p->count--;
  p->tries = 0;
}

static void post_retry_due(FAR struct pnut_loop_s *loop,
                           FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct alarms_post_s *p = arg;

  p->retry = NULL;
  post_pump(p);
}

static void post_retry(FAR struct alarms_post_s *p)
{
  if (p->retry == NULL &&
      pnut_timer_start(p->module.loop, ALARMS_POST_RETRY, 0, post_retry_due,
                       p, &p->retry) < 0)
    {
      pnut_log(&p->module, PNUT_LOG_WARNING, "No timer to try again");
    }
}

/* One of the queue's gone for no room, the i-th from the oldest (never
 * the one sent: its answer is the oldest's), the later ones moved up
 */

static void post_drop(FAR struct alarms_post_s *p, uint8_t i)
{
  if (i == 0)
    {
      post_pop(p);                /* Its tries go with it */
    }
  else
    {
      for (; i + 1 < p->count; i++)
        {
          p->queue[(p->head + i) % ALARMS_POST_QUEUE] =
            p->queue[(p->head + i + 1) % ALARMS_POST_QUEUE];
        }

      p->count--;
    }

  p->dropped++;
}

/* The oldest's answer.  Done with: OK, not found (nothing to take back;
 * a post's app or channel unknown, logged), or refused for good (denied:
 * the owner's Don't allow; invalid).  Else (not now: the caller not known
 * yet, Notifications not ready, no room, no answer, the connection gone)
 * sent again in a while, ALARMS_POST_TRIES times at most.
 */

static void post_answered(FAR struct alarms_post_s *p, int status,
                          uint32_t code)
{
  FAR const struct alarms_post_op_s *op = &p->queue[p->head];

  p->inflight = false;
  if (!p->started)
    {
      return;                     /* Stopping */
    }

  switch (status)
    {
      case PNUT_STATUS_OK:
        post_pop(p);
        break;

      case PNUT_STATUS_NOTFOUND:

        /* A post's app without a manifest, or its channel not in it: the
         * app's id told, never its words
         */

        if (!op->cancel)
          {
            pnut_log(&p->module, PNUT_LOG_WARNING,
                     "Not posted for %s: %d, %" PRIu32, op->app, status,
                     code);
          }

        post_pop(p);
        break;

      case PNUT_STATUS_DENIED:
      case PNUT_STATUS_INVALID:
        pnut_log(&p->module, PNUT_LOG_WARNING, "Refused: %d, %" PRIu32,
                 status, code);
        post_pop(p);
        break;

      default:
        if (++p->tries >= ALARMS_POST_TRIES)
          {
            pnut_log(&p->module, PNUT_LOG_WARNING,
                     "Given up after %d tries: %d, %" PRIu32,
                     ALARMS_POST_TRIES, status, code);
            post_pop(p);
            break;
          }

        post_retry(p);
        return;
    }

  post_pump(p);
}

static void post_posted(FAR struct pnut_notifications_client_s *client,
                        int status,
                        FAR const pnut_notifications_post_reply_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  post_answered(arg, status, err != NULL ? err->code : 0);
}

static void post_cancelled(FAR struct pnut_notifications_client_s *client,
                           int status,
                           FAR const pnut_notifications_reply_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  post_answered(arg, status, err != NULL ? err->code : 0);
}

/* One of the queue's, sent: 0, or a negated errno (-EBUSY: no call free
 * now, sent once one is answered)
 */

static int post_send(FAR struct alarms_post_s *p,
                     FAR const struct alarms_post_op_s *op)
{
  FAR pnut_notifications_cancel_request_t *c = &p->cancel;
  FAR pnut_notifications_post_request_t *r = &p->post;
  FAR pnut_notification_t *n = &r->notification;
  char at[8];

  if (op->cancel)
    {
      memset(c, 0, sizeof(*c));
      strlcpy(c->app, op->app, sizeof(c->app));
      post_group(ALARMS_POST_SNOOZED, op->id, c->group, sizeof(c->group));
      return pnut_notifications_cancel(&p->client, c, POST_TIMEOUT,
                                       post_cancelled, p);
    }

  memset(r, 0, sizeof(*r));
  r->has_notification = true;
  strlcpy(n->app, op->app, sizeof(n->app));
  post_hhmm(p, op->at, at, sizeof(at));
  n->has_main = true;
  post_action(&n->main, op->notify ? ALARMS_POST_ALARM : ALARMS_POST_OPEN,
              "", op->id);
  if (op->notify)
    {
      /* A notify alarm's: its label, or the time it was due.  Quiet once
       * it went off late, carrying when it was due: Notifications takes
       * a quiet post's own time (never later than now), its group's
       * earlier one replaced; without it, the time it is posted, or the
       * earlier one's
       */

      strlcpy(n->channel, op->channel, sizeof(n->channel));
      post_group(ALARMS_POST_ALARM, op->id, n->group, sizeof(n->group));
      post_cut(op->label[0] != '\0' ? op->label : at, n->title,
               sizeof(n->title));
      r->quiet = op->missed;
      if (op->missed)
        {
          n->time = op->at;
        }
    }
  else if (op->missed)
    {
      strlcpy(n->channel, ALARMS_POST_MISSED, sizeof(n->channel));
      post_group(ALARMS_POST_MISSED, op->id, n->group, sizeof(n->group));
      strlcpy(n->title, post_text(op->app, N_("Missed alarm")),
              sizeof(n->title));
      strlcpy(n->text, at, sizeof(n->text));
      if (op->label[0] != '\0')
        {
          strlcat(n->text, POST_DOT, sizeof(n->text));
          strlcat(n->text, op->label, sizeof(n->text));
        }
    }
  else
    {
      strlcpy(n->channel, ALARMS_POST_SNOOZED, sizeof(n->channel));
      post_group(ALARMS_POST_SNOOZED, op->id, n->group, sizeof(n->group));
      post_cut(op->label[0] != '\0' ? op->label :
               post_text(op->app, N_("Alarm")), n->title,
               sizeof(n->title));
      snprintf(n->text, sizeof(n->text),
               post_text(op->app, N_("Snoozed until %s")), at);
      n->has_extra = true;
      post_action(&n->extra, ALARMS_POST_STOP,
                  post_text(op->app, N_("Stop")), op->id);
      n->ongoing = true;
      r->quiet   = true;          /* The owner snoozed it just now */
    }

  return pnut_notifications_post(&p->client, r, POST_TIMEOUT, post_posted,
                                 p);
}

/* What waits, the oldest sent once Notifications is reached, one at a
 * time, kept until it is answered; one that cannot be sent at all is
 * dropped
 */

static void post_pump(FAR struct alarms_post_s *p)
{
  int ret;

  while (p->count > 0 && p->connected && !p->inflight &&
         p->retry == NULL)
    {
      ret = post_send(p, &p->queue[p->head]);
      if (ret >= 0)
        {
          p->inflight = true;
          return;
        }

      if (ret == -EBUSY)
        {
          post_retry(p);
          return;
        }

      pnut_log(&p->module, PNUT_LOG_WARNING, "Not sent: %d", ret);
      post_pop(p);
    }
}

static void post_queue(FAR struct alarms_post_s *p,
                       FAR const pnut_alarm_t *alarm, bool cancel,
                       bool missed, int64_t at)
{
  FAR struct alarms_post_op_s *op;
  uint8_t first = p->inflight ? 1 : 0;      /* The oldest not sent */
  uint8_t mine = 0;
  uint8_t i;

  /* A notify alarm's: room kept for the ring alarms', and for the other
   * apps'; else it goes, the newest
   */

  if (alarm->kind == PNUT_ALARM_KIND_NOTIFY)
    {
      for (i = 0; i < p->count; i++)
        {
          op = &p->queue[(p->head + i) % ALARMS_POST_QUEUE];
          if (op->notify && strcmp(op->app, alarm->app) == 0)
            {
              mine++;
            }
        }

      if (p->count >= ALARMS_POST_QUEUE - ALARMS_POST_RING_KEEP ||
          mine >= ALARMS_POST_APP_MAX)
        {
          p->dropped++;
          return;
        }
    }

  /* A ring alarm's, the queue full: the oldest notify alarm's goes, or,
   * with none, the oldest; never the one sent
   */

  else if (p->count == ALARMS_POST_QUEUE)
    {
      for (i = first; i < p->count; i++)
        {
          if (p->queue[(p->head + i) % ALARMS_POST_QUEUE].notify)
            {
              break;
            }
        }

      post_drop(p, i < p->count ? i : first);
    }

  op = &p->queue[(p->head + p->count) % ALARMS_POST_QUEUE];
  p->count++;
  memset(op, 0, sizeof(*op));
  op->cancel = cancel;
  op->notify = alarm->kind == PNUT_ALARM_KIND_NOTIFY;
  op->missed = missed;
  op->id     = alarm->id;
  op->at     = at;
  strlcpy(op->app, alarm->app, sizeof(op->app));
  strlcpy(op->label, alarm->label, sizeof(op->label));
  if (op->notify)
    {
      strlcpy(op->channel, alarm->channel, sizeof(op->channel));
    }
}

static void post_state(FAR struct pnut_notifications_client_s *client,
                       bool connected, FAR void *arg)
{
  FAR struct alarms_post_s *p = arg;

  p->connected = connected;
  if (connected)
    {
      if (p->dropped > 0)
        {
          pnut_log(&p->module, PNUT_LOG_WARNING,
                   "%" PRIu32 " notifications of alarms dropped",
                   p->dropped);
          p->dropped = 0;
        }

      /* Reached (again): what waits sent now */

      if (p->retry != NULL)
        {
          pnut_timer_cancel(p->module.loop, p->retry);
          p->retry = NULL;
        }

      post_pump(p);
    }
}

static int post_start(FAR struct pnut_module_s *module,
                      FAR struct pnut_loop_s *loop)
{
  FAR struct alarms_post_s *p = (FAR struct alarms_post_s *)module;
  int ret;

  ret = pnut_notifications_connect(loop, p->config.notifications,
                                   post_state, p, &p->client);
  if (ret < 0)
    {
      return ret;
    }

  p->started = true;
  pnut_module_ready(module);
  return 0;
}

static void post_stop(FAR struct pnut_module_s *module,
                      FAR struct pnut_loop_s *loop)
{
  FAR struct alarms_post_s *p = (FAR struct alarms_post_s *)module;

  if (p->started)
    {
      p->started = false;
      if (p->retry != NULL)
        {
          pnut_timer_cancel(loop, p->retry);
          p->retry = NULL;
        }

      pnut_notifications_disconnect(&p->client);
      p->connected = false;
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void alarms_post_init(FAR struct alarms_post_s *post,
                      FAR const struct alarms_post_config_s *config)
{
  memset(post, 0, sizeof(*post));
  post->config       = *config;
  post->module.name  = "alarms-post";
  post->module.start = post_start;
  post->module.stop  = post_stop;
  pnut_tz_parse("UTC0", &post->utc);
}

void alarms_post_event(FAR void *arg, FAR const pnut_alarm_t *alarm,
                       uint8_t what, int64_t due)
{
  FAR struct alarms_post_s *p = arg;

  if (p == NULL || alarm->id == 0)
    {
      return;
    }

  /* A notify alarm's (a counted-down one's too), as it goes off: due, or
   * missed, more than 15 minutes late, posted quietly.  Time neither
   * rings nor snoozes one: nothing else.
   */

  if (alarm->kind == PNUT_ALARM_KIND_NOTIFY)
    {
      if (what != PNUT_ALARM_EVENT_WHAT_DUE &&
          what != PNUT_ALARM_EVENT_WHAT_MISSED)
        {
          return;
        }

      post_queue(p, alarm, false, what == PNUT_ALARM_EVENT_WHAT_MISSED,
                 due);
      post_pump(p);
      return;
    }

  /* Ring alarms of a wall time alone: a timer's are its app's own */

  if (alarm->kind != PNUT_ALARM_KIND_RING || alarm->countdown)
    {
      return;
    }

  switch (what)
    {
      case PNUT_ALARM_EVENT_WHAT_SNOOZED:
        post_queue(p, alarm, false, false, alarm->until);
        break;

      case PNUT_ALARM_EVENT_WHAT_MISSED:

        /* Its own time, the one it went off for: the event's due is when
         * it last rang, later than that once a snooze rang again
         */

        post_queue(p, alarm, true, false, 0);
        post_queue(p, alarm, false, true,
                   alarm->due != 0 ? alarm->due : due);
        break;

      case PNUT_ALARM_EVENT_WHAT_DUE:
      case PNUT_ALARM_EVENT_WHAT_STOPPED:
        post_queue(p, alarm, true, false, 0);
        break;

      default:
        return;
    }

  post_pump(p);
}
