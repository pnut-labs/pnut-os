/****************************************************************************
 * pnut-os/src/apps/clock/clock_alarms.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Clock's alarms (clock.md, Clock 2): the Alarms list (CL1), an alarm's
 * Form (CL2) and its Repeat, the Time, Snooze and Sound sheets, and the
 * Confirms, all through Time's alarms.  Enter opens an alarm; Options ›
 * Turn on/off flips it, Delete alarm asks first, Stopwatch switches the
 * view (until the header's view menu, U-V).  Add an alarm asks the
 * time first (letter keys type it, rule 07), then opens the Form.  The
 * Form's middle acts on its row, so Save is first in Options, and Back
 * with changes asks "Discard your changes?" (the apps' one save rule).
 * Saving sets the alarm whole, on.  An alarm's label is never logged
 * above debug.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <pnut/log.h>
#include <pnut/msg.h>

#include "clockapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CLOCK_TIMEOUT  5000

/* The Sound sheet's one item: vibration, until Audio plays (Clock 6) */

#define CLOCK_SOUND_VIBRATE  1

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* An option and its command letter: never one the key map steers with
 * (W A S D Q E), which the system UI draws the option without
 */

static void clock_option(FAR pnut_ui_show_request_t *in, uint32_t id,
                         FAR const char *label, FAR const char *letter)
{
  FAR pnut_ui_option_t *o = &in->options[in->options_count++];

  o->id = id;
  strlcpy(o->label, label, sizeof(o->label));
  strlcpy(o->letter, letter, sizeof(o->letter));
}

static FAR pnut_ui_form_row_t *clock_form_row(FAR pnut_ui_show_request_t *in,
                                              uint32_t id, int kind,
                                              FAR const char *label)
{
  FAR pnut_ui_form_row_t *r =
    &in->content.form.rows[in->content.form.rows_count++];

  r->id   = id;
  r->kind = kind;
  strlcpy(r->label, label, sizeof(r->label));
  return r;
}

static void clock_choice_item(FAR pnut_ui_show_request_t *in, uint32_t id,
                              FAR const char *title, FAR const char *detail)
{
  FAR pnut_ui_choice_item_t *c =
    &in->content.choice.items[in->content.choice.items_count++];

  c->id = id;
  strlcpy(c->title, title, sizeof(c->title));
  strlcpy(c->detail, detail, sizeof(c->detail));
}

/* One of the alarms read, by id, or NULL */

static FAR struct clockapp_alarm_s *clock_find(FAR struct clockapp_s *d,
                                               uint32_t id)
{
  int i;

  for (i = 0; i < d->nlist; i++)
    {
      if (d->list[i].id == id)
        {
          return &d->list[i];
        }
    }

  return NULL;
}

/* The Alarms list's row at index i: an alarm, or Add an alarm last */

static void clock_row(FAR struct clockapp_s *d, FAR pnut_ui_row_t *row,
                      uint16_t i, int64_t now)
{
  FAR const struct clockapp_alarm_s *a;

  memset(row, 0, sizeof(*row));
  if (i >= d->nlist)
    {
      row->id = CLOCKAPP_ROW_ADD;
      strlcpy(row->title, _("Add an alarm"), sizeof(row->title));
      strlcpy(row->detail, d->nlist < CLOCKAPP_MAX ?
              _("Letter keys type the time") : _("24 alarms at most"),
              sizeof(row->detail));
      row->trailer = PNUT_UI_ROW_TRAILER_CHEVRON;
      return;
    }

  a = &d->list[i];
  row->id = a->id;
  clockapp_hhmm(a->minute, row->title, sizeof(row->title));
  clockapp_detail(d, a, now, row->detail, sizeof(row->detail));
  row->which_value = PNUT_UI_ROW_TEXT_TAG;
  strlcpy(row->value.text, a->on ? _("On") : _("Off"),
          sizeof(row->value.text));
}

/* The record Set gives Time: the alarm whole, the caller's own */

static FAR const pnut_alarm_t *clock_record(FAR struct clockapp_s *d,
                                            FAR const struct
                                            clockapp_alarm_s *a, bool on)
{
  FAR pnut_alarm_t *r = &d->set;

  memset(r, 0, sizeof(*r));
  r->id     = a->id;
  r->on     = on;
  r->kind   = PNUT_ALARM_KIND_RING;
  r->minute = a->minute;
  r->days   = a->days & 0x7f;
  r->snooze = a->snooze;
  strlcpy(r->label, a->label, sizeof(r->label));
  return r;
}

/* A new alarm's id: the first of 1 to 24 not taken, or 0 */

static uint32_t clock_free_id(FAR struct clockapp_s *d)
{
  uint32_t id;

  for (id = 1; id <= CLOCKAPP_MAX; id++)
    {
      if (clock_find(d, id) == NULL)
        {
          return id;
        }
    }

  return 0;
}

/* A Form's row replaced, as the owner changed it on a sheet */

static void clock_update_row(FAR struct clockapp_s *d, uint32_t id)
{
  FAR pnut_ui_update_request_t *up = &d->update;
  FAR const pnut_ui_form_row_t *r = NULL;
  int i;

  clockapp_build_edit(d);
  for (i = 0; i < d->show.content.form.rows_count; i++)
    {
      if (d->show.content.form.rows[i].id == id)
        {
          r = &d->show.content.form.rows[i];
        }
    }

  if (r == NULL)
    {
      return;
    }

  memset(up, 0, sizeof(*up));
  up->screen = CLOCKAPP_EDIT_SCR;
  up->which_change = PNUT_UI_UPDATE_REQUEST_FORM_ROW_TAG;
  up->change.form_row = *r;
  if (pnut_ui_update(&d->ui, up, CLOCK_TIMEOUT, clockapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "row not updated");
    }
}

static void clock_show_edit(FAR struct clockapp_s *d)
{
  clockapp_build_edit(d);
  clockapp_send(d);
}

/* Back to the Alarms list, read again, focused on an alarm */

static void clock_back_to_list(FAR struct clockapp_s *d, uint32_t focus)
{
  memset(&d->edit, 0, sizeof(d->edit));
  d->asking = 0;
  if (focus != 0)
    {
      d->focus = focus;
    }

  clockapp_show_alarms(d);
}

/* Add an alarm: its time asked first, then its Form */

static void clock_add(FAR struct clockapp_s *d)
{
  if (d->nlist >= CLOCKAPP_MAX)
    {
      return;                     /* The row says so */
    }

  memset(&d->edit, 0, sizeof(d->edit));
  d->edit.isnew    = true;
  d->edit.changed  = true;
  d->edit.a.on     = true;
  d->edit.a.minute = CLOCKAPP_TIME_NEW;
  d->edit.a.snooze = CLOCKAPP_SNOOZE_NEW;
  d->edit.row      = CLOCKAPP_ROW_TIME;
  clockapp_build_time(d, d->edit.a.minute);
  clockapp_send(d);
}

static void clock_open(FAR struct clockapp_s *d, uint32_t id)
{
  FAR struct clockapp_alarm_s *a = clock_find(d, id);

  if (a == NULL)
    {
      return;
    }

  memset(&d->edit, 0, sizeof(d->edit));
  d->edit.a   = *a;
  d->edit.row = CLOCKAPP_ROW_TIME;
  d->focus    = id;
  clock_show_edit(d);
}

static void clock_ask(FAR struct clockapp_s *d, uint8_t what,
                      uint32_t subject, FAR const char *question,
                      FAR const char *detail, FAR const char *confirm)
{
  d->asking  = what;
  d->subject = subject;
  clockapp_build_confirm(d, question, detail, confirm);
  clockapp_send(d);
}

/* Delete alarm: the Confirm names it by its time, its repeat and label */

static void clock_ask_delete(FAR struct clockapp_s *d,
                             FAR const struct clockapp_alarm_s *a)
{
  char question[sizeof(((FAR pnut_ui_confirm_t *)0)->question)];
  char detail[sizeof(((FAR pnut_ui_row_t *)0)->detail)];
  char at[8];

  if (a->id == 0)
    {
      return;                     /* Never Cancel's 0, every alarm */
    }

  clockapp_hhmm(a->minute, at, sizeof(at));
  snprintf(question, sizeof(question), _("Delete the %s alarm?"), at);
  clockapp_detail(d, a, clockapp_now(d), detail, sizeof(detail));
  clock_ask(d, CLOCKAPP_ASK_DELETE, a->id, question, detail, _("Delete"));
}

/* Time's answers: the alarms read again, and the screen they lead to */

static void clock_set_done(FAR struct pnut_alarms_client_s *client,
                           int status, FAR const pnut_alarms_reply_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct clockapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "not set: %d, %u", status,
               err != NULL ? (unsigned)err->code : 0);
    }

  clockapp_list(d);
}

static void clock_saved(FAR struct pnut_alarms_client_s *client, int status,
                        FAR const pnut_alarms_reply_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct clockapp_s *d = arg;

  d->edit.saving = false;
  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "not saved: %d, %u", status,
               err != NULL ? (unsigned)err->code : 0);
      if (d->screen == CLOCKAPP_EDIT_SCR && !d->hidden)
        {
          clock_ask(d, CLOCKAPP_ASK_RETRY, 0,
                    _("Couldn\xe2\x80\x99t save the alarm"),
                    status == PNUT_STATUS_UNAVAILABLE && err != NULL &&
                    err->code == PNUT_ALARMS_ERROR_CODE_FULL ?
                    _("The phone keeps no more alarms.") :
                    _("Time didn\xe2\x80\x99t answer."),
                    _("Try again"));
        }

      return;
    }

  pnut_log(&d->module, PNUT_LOG_DEBUG, "alarm %lu saved",
           (unsigned long)d->edit.a.id);
  clock_back_to_list(d, d->edit.a.id);
}

static void clock_cancelled(FAR struct pnut_alarms_client_s *client,
                            int status, FAR const pnut_alarms_reply_t *out,
                            FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct clockapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "not deleted: %d, %u", status,
               err != NULL ? (unsigned)err->code : 0);
    }

  clockapp_list(d);
}

static void clock_save(FAR struct clockapp_s *d)
{
  if (d->edit.saving)
    {
      return;
    }

  if (d->edit.isnew && d->edit.a.id == 0)
    {
      d->edit.a.id = clock_free_id(d);
      if (d->edit.a.id == 0)
        {
          return;                 /* 24 already: Add said so */
        }
    }

  d->edit.saving = true;
  if (pnut_alarms_set(&d->alarms, clock_record(d, &d->edit.a, true),
                      CLOCK_TIMEOUT, clock_saved, d) < 0)
    {
      clock_saved(&d->alarms, PNUT_STATUS_UNAVAILABLE, NULL, NULL, d);
    }
}

static void clock_toggle(FAR struct clockapp_s *d,
                         FAR const struct clockapp_alarm_s *a)
{
  d->focus = a->id;
  if (pnut_alarms_set(&d->alarms, clock_record(d, a, !a->on),
                      CLOCK_TIMEOUT, clock_set_done, d) < 0)
    {
      clock_set_done(&d->alarms, PNUT_STATUS_UNAVAILABLE, NULL, NULL, d);
    }
}

static void clock_delete(FAR struct clockapp_s *d, uint32_t id)
{
  pnut_alarms_id_request_t in;

  if (id == 0)
    {
      return;                     /* 0 would be every one of Clock's */
    }

  memset(&in, 0, sizeof(in));
  in.id   = id;
  if (d->focus == id)
    {
      d->focus = 0;
    }

  if (pnut_alarms_cancel(&d->alarms, &in, CLOCK_TIMEOUT, clock_cancelled,
                         d) < 0)
    {
      clock_cancelled(&d->alarms, PNUT_STATUS_UNAVAILABLE, NULL, NULL, d);
    }
}

/* The keys on each screen and sheet */

static void clock_list_input(FAR struct clockapp_s *d,
                             FAR const pnut_ui_input_t *in)
{
  FAR struct clockapp_alarm_s *a = clock_find(d, in->row);

  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_ROW_OPENED:
        if (in->row == CLOCKAPP_ROW_ADD)
          {
            clock_add(d);
          }
        else if (a != NULL)
          {
            clock_open(d, a->id);
          }

        break;

      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
        if (in->option == CLOCKAPP_OPT_WATCH)
          {
            clockapp_show_watch(d);   /* The view menu's, until U-V */
            break;
          }

        if (a == NULL)
          {
            break;                /* Add an alarm's row: none of these */
          }

        if (in->option == CLOCKAPP_OPT_TOGGLE)
          {
            clock_toggle(d, a);
          }
        else if (in->option == CLOCKAPP_OPT_DELETE)
          {
            clock_ask_delete(d, a);
          }

        break;

      default:
        break;
    }
}

static void clock_edit_input(FAR struct clockapp_s *d,
                             FAR const pnut_ui_input_t *in)
{
  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_ROW_OPENED:
        d->edit.row = in->row;
        if (in->row == CLOCKAPP_ROW_TIME)
          {
            clockapp_build_time(d, d->edit.a.minute);
            clockapp_send(d);
          }
        else if (in->row == CLOCKAPP_ROW_REPEAT)
          {
            clockapp_build_repeat(d);
            clockapp_send(d);
          }
        else if (in->row == CLOCKAPP_ROW_SNOOZE)
          {
            clockapp_build_snooze(d);
            clockapp_send(d);
          }
        else if (in->row == CLOCKAPP_ROW_SOUND)
          {
            clockapp_build_sound(d);
            clockapp_send(d);
          }

        break;

      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
        if (in->row != 0)
          {
            d->edit.row = in->row;
          }

        if (in->option == CLOCKAPP_OPT_SAVE)
          {
            clock_save(d);
          }
        else if (in->option == CLOCKAPP_OPT_DELETE && !d->edit.isnew)
          {
            clock_ask_delete(d, &d->edit.a);
          }

        break;

      case PNUT_UI_INPUT_ACTION_BACK:
        if (d->edit.changed)
          {
            clock_ask(d, CLOCKAPP_ASK_DISCARD, 0,
                      _("Discard your changes?"), "", _("Discard"));
          }
        else
          {
            clock_back_to_list(d, d->edit.a.id);
          }

        break;

      default:
        break;
    }
}

static void clock_repeat_input(FAR struct clockapp_s *d,
                               FAR const pnut_ui_input_t *in)
{
  uint8_t bit;

  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_VALUE_CHANGED:
        if (in->row < 1 || in->row > 7 ||
            in->which_value != PNUT_UI_INPUT_ON_TAG)
          {
            break;
          }

        bit = (uint8_t)(1 << (in->row - 1));
        if (in->value.on)
          {
            d->edit.a.days |= bit;
          }
        else
          {
            d->edit.a.days &= (uint8_t)~bit;
          }

        d->edit.changed = true;
        break;

      case PNUT_UI_INPUT_ACTION_BACK:
        d->edit.row = CLOCKAPP_ROW_REPEAT;
        clock_show_edit(d);
        break;

      default:
        break;
    }
}

static void clock_time_set(FAR struct clockapp_s *d,
                           FAR const pnut_ui_input_t *in)
{
  if (in->which_value != PNUT_UI_INPUT_MINUTES_TAG ||
      in->value.minutes >= 24 * 60)
    {
      return;
    }

  if (d->edit.a.minute != in->value.minutes)
    {
      d->edit.a.minute = (uint16_t)in->value.minutes;
      d->edit.changed  = true;
    }

  /* Add an alarm's time: its Form next; an alarm's: its row */

  if (d->screen == CLOCKAPP_ALARMS_SCR && d->edit.isnew)
    {
      d->edit.row = CLOCKAPP_ROW_TIME;
      clock_show_edit(d);
    }
  else if (d->screen == CLOCKAPP_EDIT_SCR)
    {
      clock_update_row(d, CLOCKAPP_ROW_TIME);
    }
}

static void clock_snooze_made(FAR struct clockapp_s *d, uint32_t item)
{
  if (item < 1 || item > 61 || d->screen != CLOCKAPP_EDIT_SCR)
    {
      return;
    }

  if (d->edit.a.snooze != item - 1)
    {
      d->edit.a.snooze = (uint8_t)(item - 1);
      d->edit.changed  = true;
      clock_update_row(d, CLOCKAPP_ROW_SNOOZE);
    }
}

static void clock_confirmed(FAR struct clockapp_s *d)
{
  uint8_t what = d->asking;

  d->asking = 0;
  switch (what)
    {
      case CLOCKAPP_ASK_DELETE:
        clock_delete(d, d->subject);
        if (d->screen == CLOCKAPP_EDIT_SCR)
          {
            clock_back_to_list(d, 0);
          }

        break;

      case CLOCKAPP_ASK_DISCARD:
        clock_back_to_list(d, d->edit.isnew ? 0 : d->edit.a.id);
        break;

      case CLOCKAPP_ASK_RETRY:
        clock_save(d);
        break;

      default:
        break;
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void clockapp_build_alarms(FAR struct clockapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  int64_t now = clockapp_now(d);
  uint16_t i;

  memset(in, 0, sizeof(*in));
  in->screen = CLOCKAPP_ALARMS_SCR;
  strlcpy(in->title, _("Alarms"), sizeof(in->title));
  strlcpy(in->middle, _("Open"), sizeof(in->middle));
  if (d->nlist > 0)
    {
      clock_option(in, CLOCKAPP_OPT_TOGGLE, _("Turn on/off"), "o");
      clock_option(in, CLOCKAPP_OPT_DELETE, _("Delete alarm"), "x");
    }

  clock_option(in, CLOCKAPP_OPT_WATCH, _("Stopwatch"), "t");
  in->which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  in->content.list.count = d->nlist + 1;
  for (i = 0; i <= d->nlist && i < CLOCKAPP_ROWS; i++)
    {
      clock_row(d, &in->content.list.rows[i], i, now);
      if (in->content.list.rows[i].id == d->focus)
        {
          in->focus = d->focus;
        }
    }

  in->content.list.rows_count = i;
}

void clockapp_build_edit(FAR struct clockapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR const struct clockapp_alarm_s *a = &d->edit.a;
  FAR pnut_ui_form_row_t *r;

  memset(in, 0, sizeof(*in));
  in->screen = CLOCKAPP_EDIT_SCR;
  strlcpy(in->title, d->edit.isnew ? _("New alarm") : _("Alarm"),
          sizeof(in->title));
  clock_option(in, CLOCKAPP_OPT_SAVE, _("Save"), "v");
  if (!d->edit.isnew)
    {
      clock_option(in, CLOCKAPP_OPT_DELETE, _("Delete alarm"), "x");
    }

  in->which_content = PNUT_UI_SHOW_REQUEST_FORM_TAG;

  r = clock_form_row(in, CLOCKAPP_ROW_TIME, PNUT_UI_FORM_ROW_KIND_TIME,
                     _("Time"));
  r->which_value   = PNUT_UI_FORM_ROW_MINUTES_TAG;
  r->value.minutes = a->minute;

  r = clock_form_row(in, CLOCKAPP_ROW_REPEAT, PNUT_UI_FORM_ROW_KIND_CHOICE,
                     _("Repeat"));
  r->which_value = PNUT_UI_FORM_ROW_TEXT_TAG;
  clockapp_repeat(a->days, d->sunday, r->value.text, sizeof(r->value.text));

  r = clock_form_row(in, CLOCKAPP_ROW_SOUND, PNUT_UI_FORM_ROW_KIND_CHOICE,
                     _("Sound"));
  r->which_value = PNUT_UI_FORM_ROW_TEXT_TAG;
  strlcpy(r->value.text, _("Vibration only"), sizeof(r->value.text));

  r = clock_form_row(in, CLOCKAPP_ROW_SNOOZE, PNUT_UI_FORM_ROW_KIND_CHOICE,
                     _("Snooze"));
  r->which_value = PNUT_UI_FORM_ROW_TEXT_TAG;
  clockapp_snooze(a->snooze, r->value.text, sizeof(r->value.text));

  r = clock_form_row(in, CLOCKAPP_ROW_LABEL, PNUT_UI_FORM_ROW_KIND_TEXT,
                     _("Label"));
  r->which_value = PNUT_UI_FORM_ROW_TEXT_TAG;
  clockapp_cut(a->label, r->value.text, sizeof(r->value.text));

  in->focus = d->edit.row != 0 ? d->edit.row : CLOCKAPP_ROW_TIME;
}

void clockapp_build_repeat(FAR struct clockapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_form_row_t *r;
  int wday;
  int i;

  memset(in, 0, sizeof(*in));
  in->screen = CLOCKAPP_REPEAT_SCR;
  strlcpy(in->title, _("Repeat"), sizeof(in->title));
  in->which_content = PNUT_UI_SHOW_REQUEST_FORM_TAG;

  /* The region's first day first: a row's id is its day's bit, plus 1 */

  for (i = 0; i < 7; i++)
    {
      wday = d->sunday ? (i + 6) % 7 : i;
      r = clock_form_row(in, wday + 1, PNUT_UI_FORM_ROW_KIND_SWITCH,
                         clockapp_weekday(wday));
      r->which_value = PNUT_UI_FORM_ROW_ON_TAG;
      r->value.on    = (d->edit.a.days & (1 << wday)) != 0;
    }
}

void clockapp_build_time(FAR struct clockapp_s *d, unsigned int minute)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = CLOCKAPP_TIME_SHEET;
  in->sheet  = true;
  strlcpy(in->title, _("Alarm time"), sizeof(in->title));
  in->which_content = PNUT_UI_SHOW_REQUEST_TIME_TAG;
  in->content.time.minutes = minute % (24 * 60);
}

void clockapp_build_snooze(FAR struct clockapp_s *d)
{
  static const uint8_t minutes[] =
  {
    5, 10, 15
  };

  FAR pnut_ui_show_request_t *in = &d->show;
  char title[sizeof(((FAR pnut_ui_choice_item_t *)0)->title)];
  int i;

  memset(in, 0, sizeof(*in));
  in->screen = CLOCKAPP_SNOOZE_SHEET;
  in->sheet  = true;
  strlcpy(in->title, _("Snooze"), sizeof(in->title));
  in->which_content = PNUT_UI_SHOW_REQUEST_CHOICE_TAG;
  clock_choice_item(in, 1, _("Off"), _("Rings for 10 min at most"));
  for (i = 0; i < sizeof(minutes); i++)
    {
      snprintf(title, sizeof(title), _("%u min"), minutes[i]);
      clock_choice_item(in, minutes[i] + 1, title, _("Up to 3 times"));
    }

  in->content.choice.chosen = d->edit.a.snooze + 1;
}

void clockapp_build_sound(FAR struct clockapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = CLOCKAPP_SOUND_SHEET;
  in->sheet  = true;
  strlcpy(in->title, _("Sound"), sizeof(in->title));
  in->which_content = PNUT_UI_SHOW_REQUEST_CHOICE_TAG;
  clock_choice_item(in, CLOCK_SOUND_VIBRATE, _("Vibration only"),
                    _("Sounds come later"));
  in->content.choice.chosen = CLOCK_SOUND_VIBRATE;
}

void clockapp_build_confirm(FAR struct clockapp_s *d,
                            FAR const char *question,
                            FAR const char *detail,
                            FAR const char *confirm)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = CLOCKAPP_ASK_SHEET;
  in->sheet  = true;
  in->which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  strlcpy(in->content.confirm.question, question,
          sizeof(in->content.confirm.question));
  strlcpy(in->content.confirm.detail, detail,
          sizeof(in->content.confirm.detail));
  strlcpy(in->content.confirm.confirm, confirm,
          sizeof(in->content.confirm.confirm));
}

void clockapp_alarms_input(FAR struct clockapp_s *d,
                           FAR const pnut_ui_input_t *in)
{
  switch (in->screen)
    {
      case CLOCKAPP_ALARMS_SCR:
        clock_list_input(d, in);
        break;

      case CLOCKAPP_EDIT_SCR:
        clock_edit_input(d, in);
        break;

      case CLOCKAPP_REPEAT_SCR:
        clock_repeat_input(d, in);
        break;

      case CLOCKAPP_TIME_SHEET:
        if (in->action == PNUT_UI_INPUT_ACTION_TIME_SET)
          {
            clock_time_set(d, in);
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_CANCELLED &&
                 d->screen == CLOCKAPP_ALARMS_SCR)
          {
            memset(&d->edit, 0, sizeof(d->edit));   /* No alarm added */
          }

        break;

      case CLOCKAPP_SNOOZE_SHEET:
        if (in->action == PNUT_UI_INPUT_ACTION_CHOICE_MADE)
          {
            clock_snooze_made(d, in->row);
          }

        break;

      case CLOCKAPP_ASK_SHEET:
        if (in->action == PNUT_UI_INPUT_ACTION_CONFIRMED)
          {
            clock_confirmed(d);
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_CANCELLED)
          {
            d->asking = 0;
          }

        break;

      default:
        break;
    }
}

/* A Form's text row committed: the alarm's label */

void clockapp_alarms_text(FAR struct clockapp_s *d,
                          FAR const pnut_ui_text_t *in)
{
  char label[CLOCKAPP_LABEL];

  if (in->screen != CLOCKAPP_EDIT_SCR || in->row != CLOCKAPP_ROW_LABEL ||
      in->live)
    {
      return;
    }

  clockapp_cut(in->text, label, sizeof(label));
  if (strcmp(label, d->edit.a.label) != 0)
    {
      strlcpy(d->edit.a.label, label, sizeof(d->edit.a.label));
      d->edit.changed = true;
    }

  d->edit.row = CLOCKAPP_ROW_LABEL;
}

int clockapp_notified(FAR struct clockapp_s *d, FAR const char *action,
                      FAR const uint8_t *data, size_t len)
{
  uint32_t id;

  if (len != 4)
    {
      return -EINVAL;
    }

  id = data[0] | (uint32_t)data[1] << 8 | (uint32_t)data[2] << 16 |
       (uint32_t)data[3] << 24;
  if (id == 0)
    {
      return -EINVAL;             /* Never Stop's 0, every one */
    }

  if (strcmp(action, "open") == 0)
    {
      d->notified = CLOCKAPP_NOTE_OPEN;
    }
  else if (strcmp(action, "stop") == 0)
    {
      d->notified = CLOCKAPP_NOTE_STOP;
    }
  else
    {
      return -EINVAL;
    }

  d->notified_id = id;
  return OK;
}

static void clock_stopped(FAR struct pnut_alarms_client_s *client,
                          int status, FAR const pnut_alarms_reply_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct clockapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "not stopped: %d, %u", status,
               err != NULL ? (unsigned)err->code : 0);
    }

  clockapp_list(d);
}

void clockapp_stop_owed(FAR struct clockapp_s *d)
{
  pnut_alarms_id_request_t in;

  if (!d->stop_owed || !d->alarms_open || d->notified_id == 0)
    {
      return;
    }

  d->stop_owed = false;
  memset(&in, 0, sizeof(in));
  in.id = d->notified_id;
  if (pnut_alarms_stop(&d->alarms, &in, CLOCK_TIMEOUT, clock_stopped,
                       d) < 0)
    {
      clock_stopped(&d->alarms, PNUT_STATUS_UNAVAILABLE, NULL, NULL, d);
    }
}

/* The notification's alarm shown on Alarms: its snooze stopped first for
 * Stop.  An alarm open with changes not saved stays open, as Back would
 * ask first: the snooze is stopped all the same.
 */

void clockapp_note(FAR struct clockapp_s *d)
{
  uint8_t what = d->notified;

  if (what == 0)
    {
      return;
    }

  d->notified = 0;
  if (what == CLOCKAPP_NOTE_STOP)
    {
      d->stop_owed = true;
      clockapp_stop_owed(d);
    }

  if ((d->screen == CLOCKAPP_EDIT_SCR || d->screen == CLOCKAPP_REPEAT_SCR) &&
      d->edit.changed)
    {
      return;
    }

  memset(&d->edit, 0, sizeof(d->edit));
  d->asking = 0;
  d->focus  = d->notified_id;
  clockapp_show_alarms(d);
}

/* A page of the Alarms list asked: from memory */

void clockapp_alarms_rows(FAR struct clockapp_s *d, uint32_t first)
{
  FAR pnut_ui_rows_request_t *in = &d->rows;
  int64_t now = clockapp_now(d);
  uint32_t i;

  memset(in, 0, sizeof(*in));
  in->screen = CLOCKAPP_ALARMS_SCR;
  in->first = first;
  for (i = first; i <= d->nlist && in->rows_count < CLOCKAPP_ROWS; i++)
    {
      clock_row(d, &in->rows[in->rows_count++], (uint16_t)i, now);
    }

  if (pnut_ui_rows(&d->ui, in, CLOCK_TIMEOUT, clockapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "rows not sent");
    }
}
