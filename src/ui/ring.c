/****************************************************************************
 * pnut-os/src/ui/ring.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* An alarm ringing (Clock-Ringing; RFC 0037, layer 5): Time's alarm topic
 * read, the alarms that ring kept, the newest shown full screen over every
 * other screen, Stop and Snooze asked of Time.  Time vibrates while one
 * rings (Haptics' alarm effect, alarms.c), and ends a ring nobody answers
 * after 10 minutes (snoozed, or missed): the topic says so, and the screen
 * goes.  A timer's has no snooze: its left softkey, +1 min, has Time ring
 * it again in a minute (a Snooze of one minute, three at most), any other
 * key or tap stops it (clock.md, Timer ringing).  No sound until Audio
 * (#79).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include <pnut/log.h>
#include <pnut/msg.h>

#include "describe.h"
#include "display.h"
#include "full.h"
#include "ring.h"
#include "text.h"
#include "theme.h"
#include "ui.h"

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* What the owner did on the ringing screen: a key or a tap, Enter or the
 * middle softkey held, the left softkey
 */

enum ring_press_e
{
  RING_ANY = 0,
  RING_HELD,
  RING_LEFT
};

/* The ringing screen's state: its parts, the alarm it shows */

struct ring_scr_s
{
  struct full_s full;
  char app[65];
  uint32_t id;
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void ring_list(FAR struct ring_s *r);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The alarm of an app and id among those ringing, or -1 */

static int ring_find(FAR const struct ring_s *r, FAR const char *app,
                     uint32_t id)
{
  int i;

  for (i = 0; i < r->count; i++)
    {
      if (r->alarms[i].id == id && strcmp(r->alarms[i].app, app) == 0)
        {
          return i;
        }
    }

  return -1;
}

/* One no longer ringing: off the list (whatever the screen shows) */

static void ring_drop(FAR struct ring_s *r, FAR const char *app,
                      uint32_t id)
{
  int i = ring_find(r, app, id);

  if (i < 0)
    {
      return;
    }

  memmove(&r->alarms[i], &r->alarms[i + 1],
          (r->count - i - 1) * sizeof(r->alarms[0]));
  r->count--;
}

/* One that rings: the newest, shown; the oldest let go of when there are
 * RING_MAX (Time still rings it: a List after the others brings it back)
 */

static void ring_add(FAR struct ring_s *r,
                     FAR const struct ring_alarm_s *a)
{
  ring_drop(r, a->app, a->id);
  if (r->count == RING_MAX)
    {
      memmove(&r->alarms[0], &r->alarms[1],
              (RING_MAX - 1) * sizeof(r->alarms[0]));
      r->count--;
    }

  r->alarms[r->count++] = *a;
}

/* The ringing screen on the stack, or NULL */

static FAR struct screen_s *ring_screen(FAR struct ui_s *ui)
{
  int i;

  for (i = ui->depth - 1; i >= 0; i--)
    {
      if (ui->stack[i]->cls == &g_scr_ring)
        {
          return ui->stack[i];
        }
    }

  return NULL;
}

/* The screen's texts from the alarm shown */

static void ring_draw(FAR struct screen_s *s,
                      FAR const struct ring_alarm_s *a)
{
  FAR struct ring_scr_s *st = s->state;
  FAR char *label = s->ui->texts[0];
  FAR char *line = s->ui->texts[1];
  char big[8];
  struct tm tm;

  strlcpy(st->app, a->app, sizeof(st->app));
  st->id = a->id;

  /* "ALARM · WORK": the label, as drawn, after what it is */

  strlcpy(label, a->timer ? UI_T_RING_TIMER : UI_T_RING_ALARM,
          UI_TEXT_MAX);
  if (a->label[0] != '\0')
    {
      strlcat(label, UI_DOT, UI_TEXT_MAX);
      describe_text(a->label, line, UI_TEXT_MAX);
      strlcat(label, line, UI_TEXT_MAX);
    }

  status_local(&s->ui->status, (time_t)a->at, &tm);
  snprintf(big, sizeof(big), "%02d:%02d", tm.tm_hour, tm.tm_min);
  describe_date(&tm, line, UI_TEXT_MAX);

  /* A timer's: +1 min on its left softkey while one is left, any other
   * key stops it; an alarm's: a snooze, if one is left, and the hold
   */

  if (a->timer)
    {
      full_set(&st->full, label, big, line,
               a->snooze ? UI_T_RING_HOW_PLUS : UI_T_RING_HOW_TIMER);
      full_keys(&st->full, a->snooze ? UI_T_PLUS_MINUTE : "", UI_T_STOP,
                "");
      return;
    }

  full_set(&st->full, label, big, line,
           a->snooze ? UI_T_RING_HOW : UI_T_RING_HOW_STOP);
  full_keys(&st->full, a->snooze ? UI_T_SNOOZE : "", UI_T_HOLD, "");
}

/* What Time answered a Stop or a Snooze: done, that alarm is off the
 * list (the topic says so too, or may have dropped it); refused or not
 * answered, it still rings: the owner may ask again, and List says what
 * Time has
 */

static void ring_answered(FAR struct ring_s *r, int status,
                          FAR const char *what)
{
  r->asked = false;
  if (status == PNUT_STATUS_OK)
    {
      ring_drop(r, r->asked_app, r->asked_id);
      ring_check(r);
      return;
    }

  pnut_log(&r->ui->module, PNUT_LOG_WARNING, "Alarm of %s: %s: %d",
           r->asked_app, what, status);
  ring_list(r);
}

static void ring_stopped(FAR struct pnut_alarms_client_s *client,
                         int status, FAR const pnut_alarms_reply_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  ring_answered(arg, status, "not stopped");
}

static void ring_snoozed(FAR struct pnut_alarms_client_s *client,
                         int status, FAR const pnut_alarms_reply_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  ring_answered(arg, status, "not snoozed");
}

/* The owner's answer to the one shown: held, Stop; else Snooze, if it
 * may be; a timer's, its left softkey a Snooze of a minute while one is
 * left (+1 min), Stop for any other key.  Once per ring: another key
 * meanwhile is nothing.
 */

static void ring_answer(FAR struct ring_s *r, FAR struct screen_s *s,
                        int press)
{
  FAR struct ring_scr_s *st = s->state;
  pnut_alarms_snooze_request_t snooze;
  pnut_alarms_id_request_t id;
  int i = ring_find(r, st->app, st->id);
  uint32_t minutes = 0;
  bool stop = press == RING_HELD;
  int ret;

  if (r->asked || i < 0)
    {
      return;
    }

  if (r->alarms[i].timer)
    {
      stop    = press != RING_LEFT || !r->alarms[i].snooze;
      minutes = 1;
    }
  else if (!stop && !r->alarms[i].snooze)
    {
      return;
    }

  strlcpy(r->asked_app, st->app, sizeof(r->asked_app));
  r->asked_id = st->id;
  if (stop)
    {
      memset(&id, 0, sizeof(id));
      strlcpy(id.app, st->app, sizeof(id.app));
      id.id = st->id;
      ret = pnut_alarms_stop(&r->client, &id, RING_TIMEOUT_MS,
                             ring_stopped, r);
    }
  else
    {
      memset(&snooze, 0, sizeof(snooze));
      strlcpy(snooze.app, st->app, sizeof(snooze.app));
      snooze.id      = st->id;
      snooze.minutes = minutes;   /* 0: the alarm's own */
      ret = pnut_alarms_snooze(&r->client, &snooze, RING_TIMEOUT_MS,
                               ring_snoozed, r);
    }

  if (ret < 0)
    {
      pnut_log(&r->ui->module, PNUT_LOG_WARNING,
               "Alarm of %s: cannot ask Time: %d", st->app, ret);
      return;
    }

  r->asked = true;
}

/* List's pages: those that ring kept as found, the next page asked; at
 * the end, what was found is what rings (List again first if the topic
 * told of a change meanwhile)
 */

static void ring_page(FAR struct ring_s *r);

static void ring_listed(FAR struct pnut_alarms_client_s *client, int status,
                        FAR const pnut_alarms_page_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct ring_s *r = arg;
  FAR const pnut_alarm_t *alarm;
  FAR struct ring_alarm_s *a;
  pb_size_t i;
  int old;
  int j;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&r->ui->module, PNUT_LOG_WARNING, "Alarms not listed: %d",
               status);
      r->listing = false;
      r->stale   = true;          /* Again as it connects, or the next
                                   * event */
      return;
    }

  for (i = 0; i < out->alarms_count; i++)
    {
      alarm = &out->alarms[i];
      if (!alarm->ringing || alarm->kind != PNUT_ALARM_KIND_RING)
        {
          continue;
        }

      /* Past RING_MAX, the newest kept: in place of the oldest */

      if (r->nfound == RING_MAX)
        {
          for (old = 0, j = 1; j < RING_MAX; j++)
            {
              old = r->found[j].at < r->found[old].at ? j : old;
            }

          if (r->found[old].at >= alarm->rang)
            {
              continue;
            }

          a = &r->found[old];
        }
      else
        {
          a = &r->found[r->nfound++];
        }

      memset(a, 0, sizeof(*a));
      strlcpy(a->app, alarm->app, sizeof(a->app));
      a->id     = alarm->id;
      strlcpy(a->label, alarm->label, sizeof(a->label));
      a->at     = alarm->rang;
      a->timer  = alarm->countdown;
      a->snooze = (alarm->snooze != 0 || alarm->countdown) &&
                  alarm->snoozed < 3;
    }

  if (out->more && out->alarms_count > 0)
    {
      alarm = &out->alarms[out->alarms_count - 1];
      strlcpy(r->page.after_app, alarm->app, sizeof(r->page.after_app));
      r->page.after_id = alarm->id;
      ring_page(r);
      return;
    }

  r->listing = false;
  if (r->relist)
    {
      ring_list(r);
      return;
    }

  /* What rings, oldest first: the newest shown */

  r->count = 0;
  while (r->nfound > 0)
    {
      for (old = 0, j = 1; j < r->nfound; j++)
        {
          old = r->found[j].at < r->found[old].at ? j : old;
        }

      r->alarms[r->count++] = r->found[old];
      r->found[old] = r->found[--r->nfound];
    }

  ring_check(r);
}

static void ring_page(FAR struct ring_s *r)
{
  int ret;

  ret = pnut_alarms_list(&r->client, &r->page, RING_TIMEOUT_MS,
                         ring_listed, r);
  if (ret < 0)
    {
      pnut_log(&r->ui->module, PNUT_LOG_WARNING, "Cannot list alarms: %d",
               ret);
      r->listing = false;
      r->stale   = true;
    }
}

/* Ask Time what rings: every app's alarms, a page at a time; once
 * connected, once this List ends
 */

static void ring_list(FAR struct ring_s *r)
{
  if (!r->connected)
    {
      r->stale = true;
      return;
    }

  if (r->listing)
    {
      r->relist = true;
      return;
    }

  r->listing = true;
  r->relist  = false;
  r->stale   = false;
  r->nfound  = 0;
  memset(&r->page, 0, sizeof(r->page));
  ring_page(r);
}

static void ring_state(FAR struct pnut_alarms_client_s *client,
                       bool connected, FAR void *arg)
{
  FAR struct ring_s *r = arg;

  r->connected = connected;
  if (connected)
    {
      ring_list(r);               /* Time (back): what rings now */
    }
  else
    {
      r->listing = false;
      r->asked   = false;
    }
}

/* The topic: an alarm went off, or its ring ended.  The first event read
 * may be old, and the topic drops events past its 4: on the first, or a
 * gap, Time's List says what rings.
 */

static void ring_event(FAR struct pnut_alarm_event_reader_s *reader,
                       FAR const pnut_alarm_event_t *msg, FAR void *arg)
{
  FAR struct ring_s *r = arg;
  struct ring_alarm_s a;
  bool gap = !r->seen || msg->seq != r->seq + 1;

  r->seen = true;
  r->seq  = msg->seq;
  if (r->listing)
    {
      r->relist = true;           /* Its pages may be from before */
    }

  if (gap)
    {
      ring_list(r);
      return;
    }

  if (msg->kind != PNUT_ALARM_KIND_RING)
    {
      return;                     /* A notification's, Time's to post */
    }

  pnut_log(&r->ui->module, PNUT_LOG_DEBUG, "Alarm %" PRIu32 " of %s: %d",
           msg->id, msg->app, (int)msg->what);
  if (msg->what != PNUT_ALARM_EVENT_WHAT_DUE)
    {
      ring_drop(r, msg->app, msg->id);
      ring_check(r);
      return;
    }

  /* Shown at once, as a snooze may be; List says whether it may, and
   * whether it is a timer's
   */

  memset(&a, 0, sizeof(a));
  strlcpy(a.app, msg->app, sizeof(a.app));
  a.id     = msg->id;
  strlcpy(a.label, msg->label, sizeof(a.label));
  a.at     = msg->due;
  a.snooze = true;
  ring_add(r, &a);
  ring_check(r);
  ring_list(r);
}

/****************************************************************************
 * The ringing screen
 ****************************************************************************/

static void ring_build(FAR struct screen_s *s)
{
  FAR struct ring_scr_s *st = s->state;
  FAR struct ring_s *r = &s->ui->ring;

  full_build(s, &st->full, &g_ui_num_l);
  if (r->count > 0)
    {
      ring_draw(s, &r->alarms[r->count - 1]);
    }
}

/* Any key snoozes; Enter or the middle softkey held stops (a timer's:
 * the left softkey +1 min, any other key stops)
 */

static bool ring_key(FAR struct screen_s *s, uint8_t action, uint32_t ch)
{
  ring_answer(&s->ui->ring, s, action == UI_ACT_HOLD ? RING_HELD :
                               action == UI_ACT_SOFT_LEFT ? RING_LEFT :
                               RING_ANY);
  return true;
}

/* A tap anywhere snoozes, or stops a timer (the softkeys send their
 * keys)
 */

static void ring_tap(FAR struct screen_s *s, uint16_t id)
{
  if (id == FULL_TAP)
    {
      ring_answer(&s->ui->ring, s, RING_ANY);
    }
}

static void ring_status(FAR struct screen_s *s, uint8_t what)
{
  FAR struct ring_scr_s *st = s->state;

  full_status(&st->full);
}

static void ring_leave(FAR struct screen_s *s)
{
  FAR struct ring_scr_s *st = s->state;

  full_leave(&st->full);
}

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct screen_class_s g_scr_ring =
{
  "ring",
  ring_build,
  ring_key,
  ring_tap,
  ring_status,
  ring_leave,
  sizeof(struct ring_scr_s),
  true
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int ring_start(FAR struct ring_s *r, FAR struct ui_s *ui,
               FAR const char *service)
{
  int ret;

  memset(r, 0, sizeof(*r));
  r->ui = ui;
  ret = pnut_alarms_connect(ui->module.loop, service, ring_state, r,
                            &r->client);
  if (ret < 0)
    {
      return ret;
    }

  r->open = true;
  ret = pnut_alarm_event_subscribe(ui->module.loop, ring_event, r,
                                   &r->reader);
  if (ret < 0)
    {
      ring_stop(r);
      return ret;
    }

  r->reading = true;
  return OK;
}

void ring_stop(FAR struct ring_s *r)
{
  if (r->reading)
    {
      pnut_alarm_event_unsubscribe(&r->reader);
      r->reading = false;
    }

  if (r->open)
    {
      pnut_alarms_disconnect(&r->client);
      r->open = false;
    }

  r->connected = false;
}

void ring_check(FAR struct ring_s *r)
{
  FAR struct ui_s *ui = r->ui;
  FAR struct screen_s *s = ring_screen(ui);
  FAR const struct ring_alarm_s *a;
  FAR struct ring_scr_s *st;

  if (r->count == 0)
    {
      if (s != NULL)
        {
          if (s == ui_top(ui))
            {
              display_switch(&ui->display);   /* Not beneath a call's */
            }

          ui_remove(ui, s);
          ui_place(ui);
        }

      return;
    }

  if (ui->depth == 0)
    {
      return;                     /* Once Home is there */
    }

  a = &r->alarms[r->count - 1];
  if (s == NULL)
    {
      /* Beneath a call's screen (callscr.c), shown once the call ends */

      if (ui_top(ui)->cls->full)
        {
          if (ui_insert(ui, ui->depth - 1, &g_scr_ring, NULL) < 0)
            {
              pnut_log(&ui->module, PNUT_LOG_ERROR, "No ringing screen");
            }

          return;
        }

      display_switch(&ui->display);
      if (ui_push(ui, &g_scr_ring, NULL) < 0)
        {
          pnut_log(&ui->module, PNUT_LOG_ERROR, "No ringing screen");
        }

      ui_place(ui);
      return;
    }

  /* Another alarm, the newest, or the one shown as List now has it */

  st = s->state;
  if (st->id != a->id || strcmp(st->app, a->app) != 0)
    {
      ui_arm(s);
    }

  ring_draw(s, a);
  ui_place(ui);
}

void ring_snooze(FAR struct ring_s *r)
{
  FAR struct screen_s *s = ring_screen(r->ui);

  if (s != NULL && r->count > 0)
    {
      ring_answer(r, s, RING_ANY);
    }
}
