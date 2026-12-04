/****************************************************************************
 * pnut-os/src/apps/clock/clockapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Clock app (RFC 0037, clock.md; the canvas's Clock-* boards): its
 * alarms are Time's (proto/pnut/alarms.proto), which keeps them, wakes
 * for them and rings them with Clock closed; Clock lists, sets and
 * removes its own.  The Alarms view (CL1) is a List of them by time, Add
 * an alarm last.  They are read whole from Time (24 at most) whenever
 * they may have changed: the app shown, an alarm's event on the alarm
 * topic, a change of the zone.  Its timers (clock_timer.c) are read with
 * them: Time holds those that run.  Its views, Alarms, Timer and
 * Stopwatch, are the header's (U-V, Cat-List-View): the title marked,
 * their menu the system UI's.  A label, the owner's text, is never logged
 * above debug (RFC 0026).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/msg.h>
#include <pnut/timer.h>

#include "clockapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CLOCK_CREDIT   8
#define CLOCK_TIMEOUT  5000
#define CLOCK_RETRY    2000       /* The alarms read again after */

/* The resume token: its mark, then the view and the focused alarm */

#define CLOCK_TOKEN    'c'

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int64_t clock_wall_ms(FAR void *arg)
{
  struct timespec ts;

  clock_gettime(CLOCK_REALTIME, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void clock_log(FAR struct clockapp_s *d, int level,
                      FAR const char *what, int status)
{
  pnut_log(&d->module, level, "%s: %d", what, status);
}

/* Leave: the app is done; its loop stops once the system UI answers */

static void clock_left(FAR struct pnut_ui_client_s *client, int status,
                       FAR const pnut_ui_reply_t *out,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct clockapp_s *d = arg;

  pnut_loop_stop(d->module.loop, d->ret);
}

static void clock_leave(FAR struct clockapp_s *d)
{
  pnut_ui_leave_request_t in;

  if (d->leaving)
    {
      return;
    }

  d->leaving = true;
  memset(&in, 0, sizeof(in));
  if (pnut_ui_leave(&d->ui, &in, CLOCK_TIMEOUT, clock_left, d) < 0)
    {
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

/* Its place given back: the view (0 for none), and the alarm focused */

static uint8_t clock_unplace(FAR struct clockapp_s *d)
{
  if (d->ntoken >= 4 && d->token[0] == CLOCK_TOKEN)
    {
      d->focus = d->token[2] | (uint32_t)d->token[3] << 8;
      return d->token[1];
    }

  return 0;
}

/* Couldn't read the alarms: said so, once, and read again shortly */

static void clock_retry_due(FAR struct pnut_loop_s *loop,
                            FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct clockapp_s *d = arg;

  d->retry = NULL;
  clockapp_list(d);
}

static void clock_unreadable(FAR struct clockapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  if (d->retry == NULL &&
      pnut_timer_start(d->module.loop, CLOCK_RETRY, 0, clock_retry_due, d,
                       &d->retry) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "not read again");
    }

  if (d->unreadable || d->loaded || !d->welcomed)
    {
      return;                     /* Shown, or the last read still shown */
    }

  d->unreadable = true;
  memset(in, 0, sizeof(*in));
  in->screen = CLOCKAPP_ALARMS_SCR;
  strlcpy(in->title, _("Alarms"), sizeof(in->title));
  clockapp_views(in, CLOCKAPP_ALARMS_SCR);
  in->middle_off = true;
  in->which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
  strlcpy(in->content.empty.heading, _("Couldn\xe2\x80\x99t read alarms"),
          sizeof(in->content.empty.heading));
  strlcpy(in->content.empty.text, _("Trying again in a moment."),
          sizeof(in->content.empty.text));
  strlcpy(in->content.empty.icon, "clock", sizeof(in->content.empty.icon));
  clockapp_send(d);
}

/* The Alarms list drawn from the alarms read */

static void clock_draw_alarms(FAR struct clockapp_s *d)
{
  d->unreadable = false;
  d->owed = false;
  clockapp_build_alarms(d);
  clockapp_send(d);
  clockapp_place(d);
}

/* Time's alarms read: Clock's ring alarms of wall time, by their time,
 * then id; timers and others left out
 */

static int clock_cmp(FAR const void *a, FAR const void *b)
{
  FAR const struct clockapp_alarm_s *x = a;
  FAR const struct clockapp_alarm_s *y = b;

  if (x->minute != y->minute)
    {
      return x->minute < y->minute ? -1 : 1;
    }

  return x->id < y->id ? -1 : x->id > y->id ? 1 : 0;
}

/* One of the timers, as Time holds it: its end (a +1 min's too) */

static void clock_got_timer(FAR struct clockapp_s *d,
                            FAR const pnut_alarm_t *in)
{
  FAR struct clockapp_tgot_s *g;
  int64_t left;

  if (!in->countdown || in->kind != PNUT_ALARM_KIND_RING ||
      in->id < CLOCKAPP_TIMER_FIRST ||
      in->id >= CLOCKAPP_TIMER_FIRST + CLOCKAPP_TIMERS)
    {
      return;
    }

  g = &d->tgot[in->id - CLOCKAPP_TIMER_FIRST];
  memset(g, 0, sizeof(*g));
  g->there   = true;
  g->ringing = in->ringing;
  g->end     = in->until != 0 ? in->until : in->at;
  strlcpy(g->label, in->label, sizeof(g->label));

  /* Its length, should the app have lost it: what is left, in minutes */

  left = (g->end - clockapp_now(d) + 59) / 60;
  g->minutes = (uint16_t)(left < 1 ? 1 : left > CLOCKAPP_TIMER_MAX ?
                          CLOCKAPP_TIMER_MAX : left);
}

static void clock_listed(FAR struct pnut_alarms_client_s *client,
                         int status, FAR const pnut_alarms_page_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct clockapp_s *d = arg;
  FAR const pnut_alarm_t *in;
  FAR struct clockapp_alarm_s *a;
  int i;

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      /* Read before: those shown still, the screen owed shown */

      clock_log(d, PNUT_LOG_WARNING, "alarms", status);
      d->listing = false;
      d->again = false;
      clock_unreadable(d);
      if (d->loaded && d->owed && d->screen == CLOCKAPP_ALARMS_SCR &&
          d->welcomed && !d->hidden)
        {
          clock_draw_alarms(d);
        }

      return;
    }

  for (i = 0; i < out->alarms_count; i++)
    {
      in = &out->alarms[i];
      clock_got_timer(d, in);
      if (in->at != 0 || in->kind != PNUT_ALARM_KIND_RING || in->id == 0 ||
          in->id > CLOCKAPP_MAX || d->ngot >= CLOCKAPP_MAX)
        {
          continue;
        }

      a = &d->got[d->ngot++];
      memset(a, 0, sizeof(*a));
      a->id      = in->id;
      a->on      = in->on;
      a->minute  = (uint16_t)in->minute;
      a->days    = (uint8_t)in->days;
      a->snooze  = (uint8_t)in->snooze;
      a->ringing = in->ringing;
      a->next    = in->next;
      a->until   = in->until;
      strlcpy(a->label, in->label, sizeof(a->label));
    }

  /* The next page, after this one's last */

  if (out->more && out->alarms_count > 0)
    {
      memset(&d->ask, 0, sizeof(d->ask));
      strlcpy(d->ask.after_app, out->alarms[out->alarms_count - 1].app,
              sizeof(d->ask.after_app));
      d->ask.after_id = out->alarms[out->alarms_count - 1].id;
      if (pnut_alarms_list(&d->alarms, &d->ask, CLOCK_TIMEOUT, clock_listed,
                           d) >= 0)
        {
          return;
        }

      clock_listed(client, PNUT_STATUS_UNAVAILABLE, NULL, NULL, d);
      return;
    }

  qsort(d->got, d->ngot, sizeof(d->got[0]), clock_cmp);
  memcpy(d->list, d->got, d->ngot * sizeof(d->got[0]));
  d->nlist   = d->ngot;
  d->loaded  = true;
  d->listing = false;

  /* The timers as Time holds them, unless a request about them was out
   * as this List began, or asked since: then a List after its answer
   */

  if (!d->tbusy_listing && d->tasked_listing == d->tasked)
    {
      clockapp_timers_sync(d);
    }

  if (d->again)
    {
      d->again = false;
      clockapp_list(d);
      return;
    }

  if (d->retry != NULL)
    {
      pnut_timer_cancel(d->module.loop, d->retry);
      d->retry = NULL;
    }

  if (d->screen == CLOCKAPP_ALARMS_SCR && d->welcomed && !d->hidden)
    {
      clock_draw_alarms(d);
    }
}

/* The alarms read again; one read at a time, another after it */

void clockapp_list(FAR struct clockapp_s *d)
{
  if (!d->alarms_open)
    {
      return;                     /* Read once Time is reached */
    }

  if (d->listing)
    {
      d->again = true;
      return;
    }

  d->listing = true;
  d->ngot = 0;
  memset(d->tgot, 0, sizeof(d->tgot));
  d->tbusy_listing  = d->tbusy > 0;
  d->tasked_listing = d->tasked;
  memset(&d->ask, 0, sizeof(d->ask));
  if (pnut_alarms_list(&d->alarms, &d->ask, CLOCK_TIMEOUT, clock_listed,
                       d) < 0)
    {
      clock_listed(&d->alarms, PNUT_STATUS_UNAVAILABLE, NULL, NULL, d);
    }
}

/* What the owner did: Back on a view leaves, another view chosen in the
 * header's menu is shown; the rest is the screen's own
 */

static void clock_input(FAR struct clockapp_s *d,
                        FAR const pnut_ui_input_t *in)
{
  bool view = in->screen == CLOCKAPP_ALARMS_SCR ||
              in->screen == CLOCKAPP_TIMER_SCR ||
              in->screen == CLOCKAPP_WATCH_SCR;

  if (view && in->action == PNUT_UI_INPUT_ACTION_BACK)
    {
      clock_leave(d);
      return;
    }

  if (view && in->action == PNUT_UI_INPUT_ACTION_VIEW_CHOSEN)
    {
      if (in->screen == d->screen)
        {
          clockapp_view(d, in->view);
        }

      return;
    }

  if (in->screen == CLOCKAPP_WATCH_SCR)
    {
      clockapp_watch_input(d, in);
      return;
    }

  if (clockapp_timer_screen(d, in))
    {
      clockapp_timer_input(d, in);
      return;
    }

  clockapp_alarms_input(d, in);
}

/* On top again (Shown): its screen shown again, as it was; a sheet over
 * it is gone.  The alarms are read again, as they may have gone off
 * meanwhile.
 */

static void clock_shown(FAR struct clockapp_s *d)
{
  d->hidden = false;
  d->asking = 0;
  switch (d->screen)
    {
      case CLOCKAPP_EDIT_SCR:
        clockapp_build_edit(d);
        clockapp_send(d);
        clockapp_list(d);
        break;

      case CLOCKAPP_REPEAT_SCR:
        clockapp_build_repeat(d);
        clockapp_send(d);
        clockapp_list(d);
        break;

      case CLOCKAPP_WATCH_SCR:
        clockapp_show_watch(d);
        break;

      case CLOCKAPP_TIMER_SCR:
        clockapp_show_timers(d);
        clockapp_list(d);
        break;

      case CLOCKAPP_TIMER_EDIT:
        clockapp_build_timer(d);
        clockapp_send(d);
        clockapp_list(d);
        break;

      default:
        clockapp_show_alarms(d);
        break;
    }
}

/* The first screen, once the system UI is there: the view it was on,
 * focused where it was, or Alarms
 */

static void clock_begin(FAR struct clockapp_s *d)
{
  uint8_t view = 0;

  if (!d->welcomed || d->screen != 0)
    {
      return;
    }

  if (d->resumed)
    {
      d->resumed = false;
      view = clock_unplace(d);
    }

  if (d->notified != 0)
    {
      clockapp_note(d);           /* Its alarm, on Alarms */
      return;
    }

  if (view == CLOCKAPP_WATCH_SCR)
    {
      clockapp_show_watch(d);
      return;
    }

  if (view == CLOCKAPP_TIMER_SCR)
    {
      clockapp_show_timers(d);
      clockapp_list(d);
      return;
    }

  clockapp_show_alarms(d);
}

static void clock_welcome(FAR struct clockapp_s *d,
                          FAR const pnut_ui_welcome_t *w)
{
  static const char sunday[] = "US CA MX BR JP KR TW HK IL PH";

  d->welcomed = true;
  d->resumed  = w->reason == PNUT_UI_WELCOME_REASON_RESUMED;
  d->ntoken   = w->token.size < sizeof(d->token) ? w->token.size :
                sizeof(d->token);
  memcpy(d->token, w->token.bytes, d->ntoken);

  /* The week starts on Monday, but in the regions where it starts on
   * Sunday
   */

  d->sunday = strlen(w->region) == 2 && strstr(sunday, w->region) != NULL;

  /* Started for a notification of its own: its alarm */

  if (w->reason == PNUT_UI_WELCOME_REASON_NOTIFIED &&
      clockapp_notified(d, w->action, w->action_data.bytes,
                        w->action_data.size) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "notification not Clock's");
    }
}

static void clock_event(FAR struct pnut_ui_client_s *client, int status,
                        FAR const pnut_ui_event_t *ev, FAR void *arg)
{
  FAR struct clockapp_s *d = arg;

  if (ev == NULL)
    {
      pnut_log(&d->module, PNUT_LOG_INFO, "the system UI ended it: %d",
               status);
      d->ui_open = false;
      pnut_loop_stop(d->module.loop, d->ret);
      return;
    }

  pnut_ui_open_credit(client, d->stream, 1);
  switch (ev->which_kind)
    {
      case PNUT_UI_EVENT_WELCOME_TAG:
        clock_welcome(d, &ev->kind.welcome);
        clock_begin(d);
        break;

      case PNUT_UI_EVENT_INPUT_TAG:
        clock_input(d, &ev->kind.input);
        break;

      case PNUT_UI_EVENT_PAGE_TAG:
        if (ev->kind.page.screen == CLOCKAPP_ALARMS_SCR)
          {
            clockapp_alarms_rows(d, ev->kind.page.first);
          }
        else if (ev->kind.page.screen == CLOCKAPP_WATCH_SCR)
          {
            clockapp_watch_rows(d, ev->kind.page.first);
          }
        else if (ev->kind.page.screen == CLOCKAPP_TIMER_SCR)
          {
            clockapp_timer_rows(d, ev->kind.page.first);
          }

        break;

      case PNUT_UI_EVENT_TEXT_TAG:
        clockapp_alarms_text(d, &ev->kind.text);
        clockapp_timer_text(d, &ev->kind.text);
        break;

      case PNUT_UI_EVENT_NOTIFIED_TAG:
        if (clockapp_notified(d, ev->kind.notified.action,
                              ev->kind.notified.action_data.bytes,
                              ev->kind.notified.action_data.size) == 0)
          {
            clockapp_watch_idle(d);
            clockapp_timer_idle(d);
            clockapp_note(d);
          }

        break;

      case PNUT_UI_EVENT_HIDDEN_TAG:
        d->hidden = true;
        clockapp_watch_idle(d);
        clockapp_timer_idle(d);
        break;

      case PNUT_UI_EVENT_SHOWN_TAG:
        clock_shown(d);
        break;

      case PNUT_UI_EVENT_STOP_TAG:
        clock_leave(d);           /* Its place given as it changed */
        break;

      default:
        break;
    }
}

static void clock_opened(FAR struct pnut_ui_client_s *client, int status,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct clockapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      clock_log(d, PNUT_LOG_ERROR, "open", status);
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static void clock_ui_state(FAR struct pnut_ui_client_s *client,
                           bool connected, FAR void *arg)
{
  FAR struct clockapp_s *d = arg;
  pnut_ui_open_request_t in;

  if (!connected)
    {
      if (d->ui_open)
        {
          pnut_log(&d->module, PNUT_LOG_INFO, "the system UI went");
          pnut_loop_stop(d->module.loop, 0);
        }

      return;
    }

  d->ui_open = true;
  memset(&in, 0, sizeof(in));
  in.level = CLOCKAPP_LEVEL;
  if (pnut_ui_open(client, &in, CLOCK_CREDIT, CLOCK_TIMEOUT, clock_opened,
                   clock_event, d, &d->stream) < 0)
    {
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static void clock_alarms_state(FAR struct pnut_alarms_client_s *client,
                               bool connected, FAR void *arg)
{
  FAR struct clockapp_s *d = arg;

  d->alarms_open = connected;
  if (connected)
    {
      clockapp_stop_owed(d);
      clockapp_list(d);
    }
}

/* An alarm went off, snoozed or stopped: Clock's read again */

static void clock_alarm_event(FAR struct pnut_alarm_event_reader_s *reader,
                              FAR const pnut_alarm_event_t *msg,
                              FAR void *arg)
{
  FAR struct clockapp_s *d = arg;

  if (strcmp(msg->app, CLOCKAPP_ID) == 0)
    {
      clockapp_list(d);
    }
}

/* The zone, and a step of the clock, from Time */

static void clock_time(FAR struct pnut_time_change_reader_s *reader,
                       FAR const pnut_time_change_t *msg, FAR void *arg)
{
  FAR struct clockapp_s *d = arg;
  struct pnut_tz_s tz;

  if (msg->rule[0] != '\0' && pnut_tz_parse(msg->rule, &tz) == 0)
    {
      d->tz = tz;
    }

  if (d->loaded && d->screen == CLOCKAPP_ALARMS_SCR && !d->hidden)
    {
      clockapp_list(d);              /* Today and tomorrow may have moved */
    }
}

static int clock_start(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct clockapp_s *d = (FAR struct clockapp_s *)module;
  int ret;

  /* The stopwatch as it was left: run on meanwhile, if it ran */

  ret = clockapp_watch_load(d);
  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "stopwatch not read: %d", ret);
    }

  /* The timers saved; those that ran, as Time says once it is reached */

  ret = clockapp_timers_load(d);
  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "timers not read: %d", ret);
    }

  ret = pnut_alarms_connect(loop, CLOCKAPP_ALARMS, clock_alarms_state, d,
                            &d->alarms);
  if (ret >= 0)
    {
      ret = pnut_ui_connect(loop, CLOCKAPP_UI, clock_ui_state, d, &d->ui);
    }

  if (ret < 0)
    {
      return ret;
    }

  if (pnut_alarm_event_subscribe(loop, clock_alarm_event, d,
                                 &d->events) >= 0)
    {
      d->events_open = true;
    }

  if (pnut_time_change_subscribe(loop, clock_time, d, &d->times) >= 0)
    {
      d->times_open = true;
    }

  pnut_module_ready(module);
  return 0;
}

static void clock_stop(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct clockapp_s *d = (FAR struct clockapp_s *)module;

  if (d->events_open)
    {
      pnut_alarm_event_unsubscribe(&d->events);
      d->events_open = false;
    }

  if (d->times_open)
    {
      pnut_time_change_unsubscribe(&d->times);
      d->times_open = false;
    }

  if (d->retry != NULL)
    {
      pnut_timer_cancel(loop, d->retry);
      d->retry = NULL;
    }

  clockapp_watch_idle(d);
  clockapp_timer_idle(d);
  pnut_ui_disconnect(&d->ui);
  pnut_alarms_disconnect(&d->alarms);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void clockapp_init(FAR struct clockapp_s *d)
{
  memset(d, 0, sizeof(*d));
  d->module.name  = "clock-app";
  d->module.start = clock_start;
  d->module.stop  = clock_stop;
  d->now          = clock_wall_ms;
  d->view         = CLOCKAPP_ALARMS_SCR;
  d->watch_path   = CLOCKAPP_WATCH_PATH;
  d->timers_path  = CLOCKAPP_TIMERS_PATH;
  pnut_tz_parse("UTC0", &d->tz);
}

int64_t clockapp_now_ms(FAR struct clockapp_s *d)
{
  return d->now(d->now_arg);
}

int64_t clockapp_now(FAR struct clockapp_s *d)
{
  return clockapp_now_ms(d) / 1000;
}

/* The system UI answered a request: a refusal is logged */

void clockapp_done(FAR struct pnut_ui_client_s *client, int status,
                   FAR const pnut_ui_reply_t *out,
                   FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct clockapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "ui refused: %d, %u", status,
               err != NULL ? (unsigned)err->code : 0);
    }
}

void clockapp_send(FAR struct clockapp_s *d)
{
  int ret = pnut_ui_show(&d->ui, &d->show, CLOCK_TIMEOUT, clockapp_done,
                         d);

  if (ret < 0)
    {
      clock_log(d, PNUT_LOG_WARNING, "show", ret);
    }
  else if (!d->show.sheet)
    {
      d->screen = (uint8_t)d->show.screen;
    }
}

/* Its place, for the system UI to give back if the app is stopped behind:
 * the view and the alarm focused
 */

void clockapp_place(FAR struct clockapp_s *d)
{
  FAR pnut_ui_resume_request_t *in = &d->resume;

  memset(in, 0, sizeof(*in));
  in->token.bytes[0] = CLOCK_TOKEN;
  in->token.bytes[1] = d->view;
  in->token.bytes[2] = (uint8_t)d->focus;
  in->token.bytes[3] = (uint8_t)(d->focus >> 8);
  in->token.size = 4;
  if (pnut_ui_resume(&d->ui, in, CLOCK_TIMEOUT, clockapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "place not kept");
    }
}

/* The header's views (Cat-List-View): their names, the one shown marked;
 * no icon of the system's set fits them yet
 */

void clockapp_views(FAR pnut_ui_show_request_t *in, uint8_t view)
{
  static const uint8_t ids[] =
  {
    CLOCKAPP_ALARMS_SCR, CLOCKAPP_TIMER_SCR, CLOCKAPP_WATCH_SCR
  };

  FAR const char *labels[sizeof(ids)];
  FAR pnut_ui_view_t *v;
  int i;

  labels[0] = _("Alarms");
  labels[1] = _("Timer");
  labels[2] = _("Stopwatch");
  in->has_views = true;
  in->views.views_count = 0;
  for (i = 0; i < sizeof(ids); i++)
    {
      v = &in->views.views[in->views.views_count++];
      memset(v, 0, sizeof(*v));
      v->id = ids[i];
      strlcpy(v->label, labels[i], sizeof(v->label));
    }

  in->views.view = view;
}

/* Another view chosen in the header's menu: shown, the one left at rest
 * (the stopwatch's and the timers' timers stopped); the timers read again
 * from Time, as one may have rung meanwhile
 */

void clockapp_view(FAR struct clockapp_s *d, uint32_t view)
{
  switch (view)
    {
      case CLOCKAPP_ALARMS_SCR:
        clockapp_watch_idle(d);
        clockapp_timer_idle(d);
        clockapp_show_alarms(d);
        break;

      case CLOCKAPP_TIMER_SCR:
        clockapp_watch_idle(d);
        clockapp_show_timers(d);
        clockapp_list(d);
        break;

      case CLOCKAPP_WATCH_SCR:
        clockapp_timer_idle(d);
        clockapp_show_watch(d);
        break;

      default:
        break;                    /* None of Clock's */
    }
}

/* The Alarms view: shown once the alarms are read again */

void clockapp_show_alarms(FAR struct clockapp_s *d)
{
  d->view   = CLOCKAPP_ALARMS_SCR;
  d->screen = CLOCKAPP_ALARMS_SCR;
  d->owed   = true;
  clockapp_list(d);
}
