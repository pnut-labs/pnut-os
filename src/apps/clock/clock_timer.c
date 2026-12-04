/****************************************************************************
 * pnut-os/src/apps/clock/clock_timer.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Clock's timers (clock.md, Clock 3; CL4 on the List, as the note's
 * choice 2 has it, without the big head block): up to 8 saved timers
 * ("Eggs", 6 min), kept in their file in the app's data.  One started is
 * handed to Time's alarms as an alarm counting down (its id
 * CLOCKAPP_TIMER_FIRST plus its slot, its label the timer's name), which
 * rings it through the system UI's ringing screen with Clock closed;
 * +1 min there is Time's snooze of a minute.  Time is the truth of a
 * timer that runs: read with the alarms, one gone from Time rang and was
 * stopped (or missed).  Paused, Time holds nothing: the app keeps the
 * seconds left.
 *
 * The Timer list: the timers that run, are paused or ring first, the
 * soonest first, then the others as they were saved; New timer last, its
 * minutes asked on the Number sheet (letter keys type them), started at
 * once.  A timer's row acts on its own (as Rem-Today's): Enter and the
 * middle softkey start, pause, resume or stop it, E and a tap open its
 * Form (Minutes, Label; Save first in Options, Back with changes asks).
 * The List does not tell the app where its focus goes, nor takes a label
 * a row, so the middle softkey's one label is true of every timer: what
 * each does when all are alike (Start, Pause, Resume, Stop), else
 * Go/Stop, each row's detail saying its state.  Rule 06: a running
 * timer's row says when it ends and about how long is left, updated as
 * its minutes go down, every 10 s in its last minute, while the view is
 * on top.  Options: Cancel timer (back to its minutes), Delete timer
 * (asks first).  A label is never logged above debug.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/msg.h>
#include <pnut/timer.h>

#include "clockapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CLOCK_TIMEOUT    5000
#define CLOCK_DOT        " \xc2\xb7 "

/* The file: its mark, version and slots, then each slot: used, state,
 * minutes (16 bits), the seconds left (32), its start and its end (64),
 * its label, little-endian
 */

#define TIMERS_MAGIC     "pstm"
#define TIMERS_VERSION   1
#define TIMERS_HEADER    8
#define TIMERS_RECORD    (24 + CLOCKAPP_LABEL)
#define TIMERS_FILE      (TIMERS_HEADER + CLOCKAPP_TIMERS * TIMERS_RECORD)
#define TIMERS_PATH_MAX  96

/* A running timer's row says how long is left in minutes, then in its
 * last minute in steps of 10 s; updated just past each change
 */

#define TIMER_MINUTE_MS  60000
#define TIMER_STEP_MS    10000
#define TIMER_LATE_MS    50

/* The Timer list's Show holds every timer and New timer, unpaged */

#if CLOCKAPP_TIMERS + 1 > CLOCKAPP_ROWS
#  error "The Timer list's rows do not fit a Show"
#endif

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void timer_put32(FAR uint8_t *p, uint32_t v)
{
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16);
  p[3] = (uint8_t)(v >> 24);
}

static uint32_t timer_get32(FAR const uint8_t *p)
{
  return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
         (uint32_t)p[3] << 24;
}

static uint32_t timer_id(int slot)
{
  return CLOCKAPP_TIMER_FIRST + (uint32_t)slot;
}

/* The slot of a row's or an alarm's id, or -1 */

static int timer_slot(uint32_t id)
{
  return id >= CLOCKAPP_TIMER_FIRST &&
         id < CLOCKAPP_TIMER_FIRST + CLOCKAPP_TIMERS ?
         (int)(id - CLOCKAPP_TIMER_FIRST) : -1;
}

static bool timer_active(FAR const struct clockapp_timer_s *t)
{
  return t->state == CLOCKAPP_TIMER_RUNNING ||
         t->state == CLOCKAPP_TIMER_RINGING;
}

/* A timer's name: its label, or its length ("6 min") */

static void timer_name(FAR const struct clockapp_timer_s *t, FAR char *buf,
                       size_t size)
{
  if (t->label[0] != '\0')
    {
      clockapp_cut(t->label, buf, size);
      return;
    }

  clockapp_minutes((int64_t)t->minutes * TIMER_MINUTE_MS, buf, size);
}

/* How long is left, as the row says it ("about 3 min left", "50 s
 * left"), and a number that changes as the words do
 */

static uint32_t timer_left(int64_t left_ms, FAR char *buf, size_t size)
{
  uint32_t n;

  if (left_ms > TIMER_MINUTE_MS)
    {
      n = (uint32_t)((left_ms + TIMER_MINUTE_MS - 1) / TIMER_MINUTE_MS);
      snprintf(buf, size, _("about %u min left"), (unsigned int)n);
      return n * 60;
    }

  n = left_ms > 0 ? (uint32_t)((left_ms + TIMER_STEP_MS - 1) /
                               TIMER_STEP_MS) * 10 : 0;
  snprintf(buf, size, _("%u s left"), (unsigned int)n);
  return n;
}

static void timer_append(FAR char *buf, size_t size, FAR const char *text)
{
  size_t n = strlen(buf);

  if (n + 1 < size)
    {
      clockapp_cut(text, buf + n, size - n);
    }
}

/* The timers in the list's order: those that run, are paused or ring,
 * the soonest to end first, then the others by slot; how many
 */

static int timer_order(FAR struct clockapp_s *d, FAR uint8_t *order)
{
  FAR const struct clockapp_timer_s *a;
  FAR const struct clockapp_timer_s *b;
  int64_t now = clockapp_now(d);
  int64_t ea;
  int64_t eb;
  uint8_t slot;
  int n = 0;
  int i;
  int j;

  for (i = 0; i < CLOCKAPP_TIMERS; i++)
    {
      if (d->timers[i].used)
        {
          order[n++] = (uint8_t)i;
        }
    }

  /* Insertion: few, and kept stable */

  for (i = 1; i < n; i++)
    {
      slot = order[i];
      a = &d->timers[slot];
      ea = a->state == CLOCKAPP_TIMER_PAUSED ? now + a->left : a->end;
      for (j = i; j > 0; j--)
        {
          b = &d->timers[order[j - 1]];
          eb = b->state == CLOCKAPP_TIMER_PAUSED ? now + b->left : b->end;
          if (a->state == CLOCKAPP_TIMER_IDLE ||
              (b->state != CLOCKAPP_TIMER_IDLE && eb <= ea))
            {
              break;
            }

          order[j] = order[j - 1];
        }

      order[j] = slot;
    }

  return n;
}

/* A free slot, or -1 */

static int timer_free(FAR struct clockapp_s *d)
{
  int i;

  for (i = 0; i < CLOCKAPP_TIMERS; i++)
    {
      if (!d->timers[i].used)
        {
          return i;
        }
    }

  return -1;
}

/* The timers kept in their file, a failure logged */

static void timer_keep(FAR struct clockapp_s *d)
{
  int ret = clockapp_timers_save(d);

  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "timers not kept: %d", ret);
    }
}

/* Time's answers: its alarms read again, which says what runs */

static void timer_answered(FAR struct clockapp_s *d, int status,
                           FAR const pnut_error_t *err)
{
  if (d->tbusy > 0)
    {
      d->tbusy--;
    }

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "timer not taken: %d, %u",
               status, err != NULL ? (unsigned)err->code : 0);
    }

  clockapp_list(d);
}

static void timer_set_done(FAR struct pnut_alarms_client_s *client,
                           int status, FAR const pnut_alarms_reply_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  timer_answered(arg, status, err);
}

/* A timer handed to Time: an alarm counting down to its end, named as the
 * ringing screen shows it ("Timer · Eggs", "Timer · 6 min")
 */

static void timer_set(FAR struct clockapp_s *d, int slot)
{
  FAR const struct clockapp_timer_s *t = &d->timers[slot];
  FAR pnut_alarm_t *r = &d->set;

  memset(r, 0, sizeof(*r));
  r->id        = timer_id(slot);
  r->on        = true;
  r->kind      = PNUT_ALARM_KIND_RING;
  r->at        = t->end;
  r->countdown = true;
  timer_name(t, r->label, sizeof(r->label));

  d->tbusy++;
  d->tasked++;
  if (pnut_alarms_set(&d->alarms, r, CLOCK_TIMEOUT, timer_set_done, d) < 0)
    {
      timer_answered(d, PNUT_STATUS_UNAVAILABLE, NULL);
    }
}

/* A timer taken from Time: removed, or its ring stopped */

static void timer_cancel(FAR struct clockapp_s *d, int slot, bool ringing)
{
  pnut_alarms_id_request_t in;
  int ret;

  memset(&in, 0, sizeof(in));
  in.id = timer_id(slot);
  d->tbusy++;
  d->tasked++;
  ret = ringing ?
        pnut_alarms_stop(&d->alarms, &in, CLOCK_TIMEOUT, timer_set_done,
                         d) :
        pnut_alarms_cancel(&d->alarms, &in, CLOCK_TIMEOUT, timer_set_done,
                           d);
  if (ret < 0)
    {
      timer_answered(d, PNUT_STATUS_UNAVAILABLE, NULL);
    }
}

/* The rows' timer: due as the first running timer's row changes its
 * words, while the Timer list is on top
 */

static void timer_tick_due(FAR struct pnut_loop_s *loop,
                           FAR struct pnut_timer_s *timer, FAR void *arg);

static void timer_tick_arm(FAR struct clockapp_s *d)
{
  FAR const struct clockapp_timer_s *t;
  int64_t now = clockapp_now_ms(d);
  int64_t wait = INT64_MAX;
  int64_t left;
  int64_t step;
  int i;

  clockapp_timer_idle(d);
  if (d->screen != CLOCKAPP_TIMER_SCR || d->hidden)
    {
      return;
    }

  for (i = 0; i < CLOCKAPP_TIMERS; i++)
    {
      t = &d->timers[i];
      if (!t->used || t->state != CLOCKAPP_TIMER_RUNNING)
        {
          continue;
        }

      left = t->end * 1000 - now;
      if (left <= 0)
        {
          continue;               /* Time rings it, and says so */
        }

      step = left > TIMER_MINUTE_MS ? TIMER_MINUTE_MS : TIMER_STEP_MS;
      step = (left - 1) % step + 1 + TIMER_LATE_MS;
      wait = step < wait ? step : wait;
    }

  if (wait != INT64_MAX &&
      pnut_timer_start(d->module.loop, (uint32_t)wait, 0, timer_tick_due, d,
                       &d->ttick) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "no timers' timer");
    }
}

/* Each running timer's row whose words changed, updated alone */

static void timer_tick_due(FAR struct pnut_loop_s *loop,
                           FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct clockapp_s *d = arg;
  FAR pnut_ui_update_request_t *up = &d->update;
  int64_t now = clockapp_now_ms(d);
  char left[48];
  uint32_t code;
  int i;

  d->ttick = NULL;
  if (d->screen != CLOCKAPP_TIMER_SCR || d->hidden)
    {
      return;
    }

  for (i = 0; i < CLOCKAPP_TIMERS; i++)
    {
      if (!d->timers[i].used ||
          d->timers[i].state != CLOCKAPP_TIMER_RUNNING)
        {
          continue;
        }

      code = timer_left(d->timers[i].end * 1000 - now, left, sizeof(left));
      if (code == d->tshown[i])
        {
          continue;
        }

      memset(up, 0, sizeof(*up));
      up->screen = CLOCKAPP_TIMER_SCR;
      up->which_change = PNUT_UI_UPDATE_REQUEST_ROW_TAG;
      clockapp_timer_row(d, (uint8_t)i, now, &up->change.row);
      if (pnut_ui_update(&d->ui, up, CLOCK_TIMEOUT, clockapp_done, d) < 0)
        {
          pnut_log(&d->module, PNUT_LOG_WARNING, "timer not shown");
        }
    }

  timer_tick_arm(d);
}

/* What the owner did to a timer: started, paused, resumed, its ring
 * stopped; kept, handed to Time, and the list shown, focused on it
 */

static void timer_act(FAR struct clockapp_s *d, int slot)
{
  FAR struct clockapp_timer_s *t = &d->timers[slot];
  int64_t now = clockapp_now(d);
  int64_t left;

  d->tfocus = timer_id(slot);
  switch (t->state)
    {
      case CLOCKAPP_TIMER_IDLE:
      case CLOCKAPP_TIMER_PAUSED:
        left     = t->state == CLOCKAPP_TIMER_PAUSED && t->left > 0 ?
                   t->left : (int64_t)t->minutes * 60;
        t->state = CLOCKAPP_TIMER_RUNNING;
        t->start = now;
        t->end   = now + left;
        t->left  = 0;
        timer_keep(d);
        timer_set(d, slot);
        break;

      case CLOCKAPP_TIMER_RUNNING:
        left     = t->end - now;
        t->state = CLOCKAPP_TIMER_PAUSED;
        t->left  = left > 0 ? (uint32_t)left : 1;
        t->start = 0;
        t->end   = 0;
        timer_keep(d);
        timer_cancel(d, slot, false);
        break;

      default:
        t->state = CLOCKAPP_TIMER_IDLE;
        t->start = 0;
        t->end   = 0;
        timer_keep(d);
        timer_cancel(d, slot, true);
        break;
    }

  clockapp_show_timers(d);
}

/* Cancel timer: back to its minutes, taken from Time if it is there */

static void timer_reset(FAR struct clockapp_s *d, int slot)
{
  FAR struct clockapp_timer_s *t = &d->timers[slot];
  bool active = timer_active(t);

  if (t->state == CLOCKAPP_TIMER_IDLE)
    {
      return;
    }

  t->state = CLOCKAPP_TIMER_IDLE;
  t->start = 0;
  t->end   = 0;
  t->left  = 0;
  d->tfocus = timer_id(slot);
  timer_keep(d);
  if (active)
    {
      timer_cancel(d, slot, false);
    }

  clockapp_show_timers(d);
}

/* Delete timer, confirmed: gone from its slot, and from Time */

static void timer_remove(FAR struct clockapp_s *d, int slot)
{
  FAR struct clockapp_timer_s *t = &d->timers[slot];
  bool active = timer_active(t);

  memset(t, 0, sizeof(*t));
  d->tfocus = 0;
  timer_keep(d);
  if (active)
    {
      timer_cancel(d, slot, false);
    }

  memset(&d->tedit, 0, sizeof(d->tedit));
  clockapp_show_timers(d);
}

/* New timer: its minutes chosen, kept in a free slot and started */

static void timer_new(FAR struct clockapp_s *d, uint32_t minutes)
{
  FAR struct clockapp_timer_s *t;
  int slot = timer_free(d);

  if (slot < 0)
    {
      return;                     /* 8 already: the row says so */
    }

  t = &d->timers[slot];
  memset(t, 0, sizeof(*t));
  t->used    = true;
  t->minutes = (uint16_t)minutes;
  timer_act(d, slot);
}

static void timer_ask(FAR struct clockapp_s *d, uint8_t what, int slot,
                      FAR const char *question, FAR const char *detail,
                      FAR const char *confirm)
{
  d->asking  = what;
  d->subject = slot >= 0 ? timer_id(slot) : 0;
  clockapp_build_confirm(d, question, detail, confirm);
  clockapp_send(d);
}

static void timer_ask_delete(FAR struct clockapp_s *d, int slot)
{
  char question[sizeof(((FAR pnut_ui_confirm_t *)0)->question)];
  char name[CLOCKAPP_LABEL];

  timer_name(&d->timers[slot], name, sizeof(name));
  snprintf(question, sizeof(question),
           _("Delete the \xe2\x80\x9c%s\xe2\x80\x9d timer?"), name);
  timer_ask(d, CLOCKAPP_ASK_DEL_TIMER, slot, question,
            _("Its minutes and label go from this phone."), _("Delete"));
}

/* A timer's Form: opened as it is kept; a row replaced as a sheet
 * changed it; Save
 */

static void timer_open(FAR struct clockapp_s *d, int slot)
{
  FAR const struct clockapp_timer_s *t = &d->timers[slot];

  memset(&d->tedit, 0, sizeof(d->tedit));
  d->tedit.slot    = (uint8_t)slot;
  d->tedit.minutes = t->minutes;
  d->tedit.row     = CLOCKAPP_ROW_MINUTES;
  strlcpy(d->tedit.label, t->label, sizeof(d->tedit.label));
  d->tfocus = timer_id(slot);
  clockapp_build_timer(d);
  clockapp_send(d);
}

static void timer_update_row(FAR struct clockapp_s *d, uint32_t id)
{
  FAR pnut_ui_update_request_t *up = &d->update;
  int i;

  clockapp_build_timer(d);
  for (i = 0; i < d->show.content.form.rows_count; i++)
    {
      if (d->show.content.form.rows[i].id != id)
        {
          continue;
        }

      memset(up, 0, sizeof(*up));
      up->screen = CLOCKAPP_TIMER_EDIT;
      up->which_change = PNUT_UI_UPDATE_REQUEST_FORM_ROW_TAG;
      up->change.form_row = d->show.content.form.rows[i];
      if (pnut_ui_update(&d->ui, up, CLOCK_TIMEOUT, clockapp_done, d) < 0)
        {
          pnut_log(&d->module, PNUT_LOG_WARNING, "row not updated");
        }

      return;
    }
}

static void timer_back(FAR struct clockapp_s *d)
{
  d->asking = 0;
  memset(&d->tedit, 0, sizeof(d->tedit));
  clockapp_show_timers(d);
}

static void timer_save(FAR struct clockapp_s *d)
{
  FAR struct clockapp_timer_s *t = &d->timers[d->tedit.slot];
  bool renamed = strcmp(t->label, d->tedit.label) != 0;

  if (!t->used)
    {
      timer_back(d);              /* Deleted meanwhile */
      return;
    }

  t->minutes = d->tedit.minutes;
  strlcpy(t->label, d->tedit.label, sizeof(t->label));
  pnut_log(&d->module, PNUT_LOG_DEBUG, "timer %u saved",
           (unsigned)d->tedit.slot);
  timer_keep(d);

  /* Running: Time's name for it too, its end as it was */

  if (renamed && t->state == CLOCKAPP_TIMER_RUNNING)
    {
      timer_set(d, d->tedit.slot);
    }

  timer_back(d);
}

/* The keys on the Timer list, its Form, the minutes' sheet, the asks */

static void timer_list_input(FAR struct clockapp_s *d,
                             FAR const pnut_ui_input_t *in)
{
  int slot = timer_slot(in->row);

  if (slot >= 0 && !d->timers[slot].used)
    {
      slot = -1;                  /* A row gone meanwhile */
    }

  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_MIDDLE:
        if (slot >= 0)
          {
            timer_act(d, slot);
          }

        break;

      case PNUT_UI_INPUT_ACTION_ROW_OPENED:
        if (in->row == CLOCKAPP_ROW_ADD && timer_free(d) >= 0)
          {
            d->tfocus = CLOCKAPP_ROW_ADD;
            clockapp_build_minutes(d, CLOCKAPP_TIMER_NEW);
            clockapp_send(d);
          }
        else if (slot >= 0)
          {
            timer_open(d, slot);
          }

        break;

      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
        if (slot >= 0 && in->option == CLOCKAPP_OPT_CANCEL)
          {
            timer_reset(d, slot);
          }
        else if (slot >= 0 && in->option == CLOCKAPP_OPT_DEL_TIMER)
          {
            timer_ask_delete(d, slot);
          }

        break;

      default:
        break;
    }
}

static void timer_edit_input(FAR struct clockapp_s *d,
                             FAR const pnut_ui_input_t *in)
{
  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_ROW_OPENED:
        if (in->row == CLOCKAPP_ROW_MINUTES)
          {
            d->tedit.row = CLOCKAPP_ROW_MINUTES;
            clockapp_build_minutes(d, d->tedit.minutes);
            clockapp_send(d);
          }

        break;

      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
        if (in->row != 0)
          {
            d->tedit.row = in->row;
          }

        if (in->option == CLOCKAPP_OPT_SAVE)
          {
            timer_save(d);
          }
        else if (in->option == CLOCKAPP_OPT_DEL_TIMER)
          {
            timer_ask_delete(d, d->tedit.slot);
          }

        break;

      case PNUT_UI_INPUT_ACTION_BACK:
        if (d->tedit.changed)
          {
            timer_ask(d, CLOCKAPP_ASK_DROP_TIMER, d->tedit.slot,
                      _("Discard your changes?"), "", _("Discard"));
          }
        else
          {
            timer_back(d);
          }

        break;

      default:
        break;
    }
}

static void timer_minutes_set(FAR struct clockapp_s *d,
                              FAR const pnut_ui_input_t *in)
{
  int64_t v = in->value.number;

  if (in->action != PNUT_UI_INPUT_ACTION_VALUE_SET ||
      in->which_value != PNUT_UI_INPUT_NUMBER_TAG || v < 1 ||
      v > CLOCKAPP_TIMER_MAX)
    {
      return;
    }

  if (d->screen == CLOCKAPP_TIMER_SCR)
    {
      timer_new(d, (uint32_t)v);
    }
  else if (d->screen == CLOCKAPP_TIMER_EDIT && d->tedit.minutes != v)
    {
      d->tedit.minutes = (uint16_t)v;
      d->tedit.changed = true;
      timer_update_row(d, CLOCKAPP_ROW_MINUTES);
    }
}

static void timer_confirmed(FAR struct clockapp_s *d)
{
  uint8_t what = d->asking;
  int slot = timer_slot(d->subject);

  d->asking = 0;
  if (what == CLOCKAPP_ASK_DEL_TIMER && slot >= 0 && d->timers[slot].used)
    {
      timer_remove(d, slot);
    }
  else if (what == CLOCKAPP_ASK_DROP_TIMER)
    {
      timer_back(d);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int clockapp_timers_load(FAR struct clockapp_s *d)
{
  FAR struct clockapp_timer_s *t;
  FAR const uint8_t *p;
  char temp[TIMERS_PATH_MAX];
  uint8_t buf[TIMERS_FILE];
  ssize_t got;
  int i;

  memset(d->timers, 0, sizeof(d->timers));
  got = clockapp_file_read(d->timers_path, buf, sizeof(buf));
  if (got == -ENOENT)
    {
      /* A restart between the old file's removal and the rename (NuttX's
       * rename removes first): the new one alone
       */

      snprintf(temp, sizeof(temp), "%s.new", d->timers_path);
      got = clockapp_file_read(temp, buf, sizeof(buf));
    }

  if (got < 0)
    {
      return got == -ENOENT ? OK : (int)got;
    }

  if (got != TIMERS_FILE || memcmp(buf, TIMERS_MAGIC, 4) != 0 ||
      buf[4] != TIMERS_VERSION || buf[5] != CLOCKAPP_TIMERS)
    {
      return -EINVAL;
    }

  for (i = 0; i < CLOCKAPP_TIMERS; i++)
    {
      p = buf + TIMERS_HEADER + i * TIMERS_RECORD;
      t = &d->timers[i];
      t->used    = p[0] != 0;
      t->state   = p[1];
      t->minutes = (uint16_t)(p[2] | p[3] << 8);
      t->left    = timer_get32(p + 4);
      t->start   = clockapp_get64(p + 8);
      t->end     = clockapp_get64(p + 16);
      memcpy(t->label, p + 24, CLOCKAPP_LABEL);
      t->label[CLOCKAPP_LABEL - 1] = '\0';

      /* One that does not hold together is dropped, the others kept */

      if (!t->used || t->minutes < 1 || t->minutes > CLOCKAPP_TIMER_MAX ||
          t->state > CLOCKAPP_TIMER_RINGING ||
          (timer_active(t) && t->end <= 0))
        {
          memset(t, 0, sizeof(*t));
        }
    }

  return OK;
}

int clockapp_timers_save(FAR struct clockapp_s *d)
{
  FAR const struct clockapp_timer_s *t;
  uint8_t buf[TIMERS_FILE];
  FAR uint8_t *p;
  int i;

  memset(buf, 0, sizeof(buf));
  memcpy(buf, TIMERS_MAGIC, 4);
  buf[4] = TIMERS_VERSION;
  buf[5] = CLOCKAPP_TIMERS;
  for (i = 0; i < CLOCKAPP_TIMERS; i++)
    {
      t = &d->timers[i];
      if (!t->used)
        {
          continue;
        }

      p = buf + TIMERS_HEADER + i * TIMERS_RECORD;
      p[0] = 1;
      p[1] = t->state;
      p[2] = (uint8_t)t->minutes;
      p[3] = (uint8_t)(t->minutes >> 8);
      timer_put32(p + 4, t->left);
      clockapp_put64(p + 8, t->start);
      clockapp_put64(p + 16, t->end);
      memcpy(p + 24, t->label, strnlen(t->label, CLOCKAPP_LABEL - 1));
    }

  return clockapp_file_write(d->timers_path, buf, sizeof(buf));
}

/* What Time's List found of the timers: those it holds run, or ring
 * (their end Time's, +1 min's too); one the app ran that Time no longer
 * holds rang and was stopped, or was missed: not started again; one Time
 * holds that the app lost is taken in.  Paused ones are the app's alone.
 * Whether any changed.
 */

void clockapp_timers_sync(FAR struct clockapp_s *d)
{
  FAR struct clockapp_timer_s *t;
  FAR const struct clockapp_tgot_s *g;
  bool changed = false;
  uint8_t state;
  int i;

  for (i = 0; i < CLOCKAPP_TIMERS; i++)
    {
      t = &d->timers[i];
      g = &d->tgot[i];
      if (g->there)
        {
          state = g->ringing ? CLOCKAPP_TIMER_RINGING :
                               CLOCKAPP_TIMER_RUNNING;
          if (!t->used)
            {
              memset(t, 0, sizeof(*t));
              t->used    = true;
              t->minutes = g->minutes;
              t->start   = clockapp_now(d);
              strlcpy(t->label, g->label, sizeof(t->label));
            }

          if (t->state != state || t->end != g->end)
            {
              t->state = state;
              t->end   = g->end;
              t->left  = 0;
              changed  = true;
            }
        }
      else if (t->used && timer_active(t))
        {
          t->state = CLOCKAPP_TIMER_IDLE;
          t->start = 0;
          t->end   = 0;
          changed  = true;
        }
    }

  if (!changed)
    {
      return;
    }

  timer_keep(d);
  if (d->screen == CLOCKAPP_TIMER_SCR && d->welcomed && !d->hidden)
    {
      clockapp_show_timers(d);
    }
}

void clockapp_timer_row(FAR struct clockapp_s *d, uint8_t slot,
                        int64_t now_ms, FAR pnut_ui_row_t *row)
{
  FAR const struct clockapp_timer_s *t = &d->timers[slot];
  char length[32];
  char left[48];
  char at[8];

  memset(row, 0, sizeof(*row));
  row->id      = timer_id(slot);
  row->acts    = true;
  row->trailer = PNUT_UI_ROW_TRAILER_CHEVRON;
  timer_name(t, row->title, sizeof(row->title));
  clockapp_minutes((int64_t)t->minutes * TIMER_MINUTE_MS, length,
                   sizeof(length));
  d->tshown[slot] = 0;

  switch (t->state)
    {
      case CLOCKAPP_TIMER_RUNNING:
        row->unread = true;
        clockapp_at(d, t->end, at, sizeof(at));
        d->tshown[slot] = timer_left(t->end * 1000 - now_ms, left,
                                     sizeof(left));
        snprintf(row->detail, sizeof(row->detail), _("Ends %s"), at);
        timer_append(row->detail, sizeof(row->detail), CLOCK_DOT);
        timer_append(row->detail, sizeof(row->detail), left);
        break;

      case CLOCKAPP_TIMER_PAUSED:
        timer_left((int64_t)t->left * 1000, left, sizeof(left));
        strlcpy(row->detail, _("Paused"), sizeof(row->detail));
        timer_append(row->detail, sizeof(row->detail), CLOCK_DOT);
        timer_append(row->detail, sizeof(row->detail), left);
        break;

      case CLOCKAPP_TIMER_RINGING:
        row->unread = true;
        strlcpy(row->detail, _("Ringing"), sizeof(row->detail));
        break;

      default:
        if (t->label[0] != '\0')
          {
            snprintf(row->detail, sizeof(row->detail),
                     _("%s \xc2\xb7 not started"), length);
          }
        else
          {
            strlcpy(row->detail, _("Not started"), sizeof(row->detail));
          }

        break;
    }
}

void clockapp_build_timers(FAR struct clockapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_option_t *o;
  FAR pnut_ui_row_t *row;
  int64_t now = clockapp_now_ms(d);
  uint8_t order[CLOCKAPP_TIMERS];
  bool active = false;
  bool alike = true;
  uint8_t state;
  int n;
  int i;

  memset(in, 0, sizeof(*in));
  in->screen = CLOCKAPP_TIMER_SCR;
  strlcpy(in->title, _("Timer"), sizeof(in->title));
  n = timer_order(d, order);

  /* Options on the timer focused: Cancel timer while any runs, is
   * paused or rings; Delete timer; their letters none that steers nor V
   */

  for (i = 0; i < n; i++)
    {
      active = active || d->timers[order[i]].state != CLOCKAPP_TIMER_IDLE;
    }

  if (active)
    {
      o = &in->options[in->options_count++];
      o->id = CLOCKAPP_OPT_CANCEL;
      strlcpy(o->label, _("Cancel timer"), sizeof(o->label));
      strlcpy(o->letter, "c", sizeof(o->letter));
    }

  if (n > 0)
    {
      o = &in->options[in->options_count++];
      o->id = CLOCKAPP_OPT_DEL_TIMER;
      strlcpy(o->label, _("Delete timer"), sizeof(o->label));
      strlcpy(o->letter, "x", sizeof(o->letter));
    }

  clockapp_views(in, CLOCKAPP_TIMER_SCR);
  in->which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  in->content.list.count = n + 1;
  for (i = 0; i < n; i++)
    {
      row = &in->content.list.rows[i];
      clockapp_timer_row(d, order[i], now, row);
      if (row->id == d->tfocus)
        {
          in->focus = d->tfocus;
        }
    }

  row = &in->content.list.rows[n];
  memset(row, 0, sizeof(*row));
  row->id = CLOCKAPP_ROW_ADD;
  strlcpy(row->title, _("New timer"), sizeof(row->title));
  strlcpy(row->detail, n < CLOCKAPP_TIMERS ?
          _("Letter keys type minutes") : _("8 timers at most"),
          sizeof(row->detail));
  row->trailer = PNUT_UI_ROW_TRAILER_CHEVRON;
  if (d->tfocus == CLOCKAPP_ROW_ADD)
    {
      in->focus = CLOCKAPP_ROW_ADD;
    }

  in->content.list.rows_count = n + 1;

  /* The middle softkey: the List runs it on the row focused at the press
   * and keeps this one label as the focus moves, so it is true of every
   * timer: what each of them does, when all are alike; Go/Stop when
   * not, each row's detail saying its state.  None: New timer's Start
   * (among timers the List says Open on its row).
   */

  state = n > 0 ? d->timers[order[0]].state : CLOCKAPP_TIMER_IDLE;
  for (i = 1; i < n; i++)
    {
      alike = alike && d->timers[order[i]].state == state;
    }

  if (!alike)
    {
      /* A kitchen timer's one button: it starts, pauses, resumes or
       * stops the timer focused
       */

      strlcpy(in->middle, _("Go/Stop"), sizeof(in->middle));
      return;
    }

  switch (state)
    {
      case CLOCKAPP_TIMER_RUNNING:
        strlcpy(in->middle, _("Pause"), sizeof(in->middle));
        break;

      case CLOCKAPP_TIMER_PAUSED:
        strlcpy(in->middle, _("Resume"), sizeof(in->middle));
        break;

      case CLOCKAPP_TIMER_RINGING:
        strlcpy(in->middle, _("Stop"), sizeof(in->middle));
        break;

      default:
        strlcpy(in->middle, _("Start"), sizeof(in->middle));
        break;
    }
}

void clockapp_build_timer(FAR struct clockapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_form_row_t *r;
  FAR pnut_ui_option_t *o;

  memset(in, 0, sizeof(*in));
  in->screen = CLOCKAPP_TIMER_EDIT;
  strlcpy(in->title, _("Timer"), sizeof(in->title));

  o = &in->options[in->options_count++];
  o->id = CLOCKAPP_OPT_SAVE;
  strlcpy(o->label, _("Save"), sizeof(o->label));
  strlcpy(o->letter, "v", sizeof(o->letter));
  o = &in->options[in->options_count++];
  o->id = CLOCKAPP_OPT_DEL_TIMER;
  strlcpy(o->label, _("Delete timer"), sizeof(o->label));
  strlcpy(o->letter, "x", sizeof(o->letter));

  in->which_content = PNUT_UI_SHOW_REQUEST_FORM_TAG;
  r = &in->content.form.rows[in->content.form.rows_count++];
  r->id   = CLOCKAPP_ROW_MINUTES;
  r->kind = PNUT_UI_FORM_ROW_KIND_VALUE;
  strlcpy(r->label, _("Minutes"), sizeof(r->label));
  r->which_value = PNUT_UI_FORM_ROW_TEXT_TAG;
  clockapp_minutes((int64_t)d->tedit.minutes * TIMER_MINUTE_MS,
                   r->value.text, sizeof(r->value.text));

  r = &in->content.form.rows[in->content.form.rows_count++];
  r->id   = CLOCKAPP_ROW_TLABEL;
  r->kind = PNUT_UI_FORM_ROW_KIND_TEXT;
  strlcpy(r->label, _("Label"), sizeof(r->label));
  r->which_value = PNUT_UI_FORM_ROW_TEXT_TAG;
  clockapp_cut(d->tedit.label, r->value.text, sizeof(r->value.text));

  in->focus = d->tedit.row != 0 ? d->tedit.row : CLOCKAPP_ROW_MINUTES;
}

void clockapp_build_minutes(FAR struct clockapp_s *d, unsigned int minutes)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = CLOCKAPP_MINUTES_SHEET;
  in->sheet  = true;
  strlcpy(in->title, d->screen == CLOCKAPP_TIMER_EDIT ? _("Minutes") :
          _("New timer"), sizeof(in->title));
  in->which_content = PNUT_UI_SHOW_REQUEST_NUMBER_TAG;
  in->content.number.value = minutes;
  in->content.number.min   = 1;
  in->content.number.max   = CLOCKAPP_TIMER_MAX;
  strlcpy(in->content.number.unit, _("min"),
          sizeof(in->content.number.unit));
  strlcpy(in->content.number.hint, d->screen == CLOCKAPP_TIMER_EDIT ?
          _("Letter keys type the minutes") :
          _("It starts as you set it"), sizeof(in->content.number.hint));
}

/* The Timer view shown, its rows' timer armed while one runs; its place
 * given as the view changes
 */

void clockapp_show_timers(FAR struct clockapp_s *d)
{
  bool moved = d->view != CLOCKAPP_TIMER_SCR ||
               d->screen != CLOCKAPP_TIMER_SCR;

  d->view = CLOCKAPP_TIMER_SCR;
  clockapp_build_timers(d);
  clockapp_send(d);
  if (moved)
    {
      clockapp_place(d);
    }

  timer_tick_arm(d);
}

bool clockapp_timer_screen(FAR struct clockapp_s *d,
                           FAR const pnut_ui_input_t *in)
{
  return in->screen == CLOCKAPP_TIMER_SCR ||
         in->screen == CLOCKAPP_TIMER_EDIT ||
         in->screen == CLOCKAPP_MINUTES_SHEET ||
         (in->screen == CLOCKAPP_ASK_SHEET &&
          (d->asking == CLOCKAPP_ASK_DEL_TIMER ||
           d->asking == CLOCKAPP_ASK_DROP_TIMER));
}

void clockapp_timer_input(FAR struct clockapp_s *d,
                          FAR const pnut_ui_input_t *in)
{
  switch (in->screen)
    {
      case CLOCKAPP_TIMER_SCR:
        if (d->screen == CLOCKAPP_TIMER_SCR)
          {
            timer_list_input(d, in);
          }

        break;

      case CLOCKAPP_TIMER_EDIT:
        if (d->screen == CLOCKAPP_TIMER_EDIT)
          {
            timer_edit_input(d, in);
          }

        break;

      case CLOCKAPP_MINUTES_SHEET:
        timer_minutes_set(d, in);
        break;

      default:
        if (in->action == PNUT_UI_INPUT_ACTION_CONFIRMED)
          {
            timer_confirmed(d);
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_CANCELLED)
          {
            d->asking = 0;
          }

        break;
    }
}

/* The Form's Label committed */

void clockapp_timer_text(FAR struct clockapp_s *d,
                         FAR const pnut_ui_text_t *in)
{
  char label[CLOCKAPP_LABEL];

  if (in->screen != CLOCKAPP_TIMER_EDIT || in->row != CLOCKAPP_ROW_TLABEL ||
      in->live || d->screen != CLOCKAPP_TIMER_EDIT)
    {
      return;
    }

  clockapp_cut(in->text, label, sizeof(label));
  if (strcmp(label, d->tedit.label) != 0)
    {
      strlcpy(d->tedit.label, label, sizeof(d->tedit.label));
      d->tedit.changed = true;
    }

  d->tedit.row = CLOCKAPP_ROW_TLABEL;
}

/* A page of the Timer list asked: from memory */

void clockapp_timer_rows(FAR struct clockapp_s *d, uint32_t first)
{
  FAR pnut_ui_rows_request_t *in = &d->rows;
  FAR pnut_ui_row_t *row;
  int64_t now = clockapp_now_ms(d);
  uint8_t order[CLOCKAPP_TIMERS];
  int n = timer_order(d, order);
  uint32_t i;

  memset(in, 0, sizeof(*in));
  in->screen = CLOCKAPP_TIMER_SCR;
  in->first = first;
  for (i = first; i <= (uint32_t)n && in->rows_count < CLOCKAPP_ROWS; i++)
    {
      row = &in->rows[in->rows_count++];
      if (i < (uint32_t)n)
        {
          clockapp_timer_row(d, order[i], now, row);
          continue;
        }

      memset(row, 0, sizeof(*row));
      row->id = CLOCKAPP_ROW_ADD;
      strlcpy(row->title, _("New timer"), sizeof(row->title));
      strlcpy(row->detail, n < CLOCKAPP_TIMERS ?
              _("Letter keys type minutes") : _("8 timers at most"),
              sizeof(row->detail));
      row->trailer = PNUT_UI_ROW_TRAILER_CHEVRON;
    }

  if (pnut_ui_rows(&d->ui, in, CLOCK_TIMEOUT, clockapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "rows not sent");
    }
}

/* Behind, or another view, or the app ending: no rows' timer */

void clockapp_timer_idle(FAR struct clockapp_s *d)
{
  if (d->ttick != NULL)
    {
      pnut_timer_cancel(d->module.loop, d->ttick);
      d->ttick = NULL;
    }
}
