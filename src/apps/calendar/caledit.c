/****************************************************************************
 * pnut-os/src/apps/calendar/caledit.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* New event and Edit event (C6, C15): a Form of Title, All day, Starts,
 * Ends, Repeat, Reminder and Where.  Starts and Ends open the Date sheet,
 * then for a timed event the Time sheet; Repeat and Reminder a Choice
 * sheet.  Times are the phone's zone's.  Save is the first of Options
 * (calendar.md, Missing designs); Back with changes asks "Discard your
 * changes?" first.  An occurrence of a repeating event is edited as that
 * occurrence; saved, it asks which ones (C14, choice 3b: this and
 * following, or all of them).  Delete, in Options, asks as Event's does.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>

#include <pnut/log.h>

#include "calapp.h"
#include "dates.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A new event: an hour long, 10 minutes' reminder; on a day not today at
 * 09:00.  An all-day one's reminder, on the day at 09:00.
 */

#define CALEDIT_LENGTH     3600
#define CALEDIT_REMIND     (-600)
#define CALEDIT_MORNING    (9 * 60)
#define CALEDIT_ALL_DAY    (9 * 3600)

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* An instant's wall time in the phone's zone, minutes since midnight */

static uint32_t caledit_minutes(FAR const struct pnut_tz_s *tz, int64_t at)
{
  struct tm tm;

  pnut_tz_local(tz, (time_t)at, &tm, NULL);
  return tm.tm_hour * 60 + tm.tm_min;
}

/* The instant of a wall time on a date in the phone's zone */

static int64_t caledit_instant(FAR const struct pnut_tz_s *tz, uint32_t date,
                               uint32_t minutes)
{
  struct tm tm;

  memset(&tm, 0, sizeof(tm));
  tm.tm_year = DATES_YEAR(date) - 1900;
  tm.tm_mon  = DATES_MONTH(date) - 1;
  tm.tm_mday = DATES_DAY(date);
  tm.tm_hour = minutes / 60;
  tm.tm_min  = minutes % 60;
  return (int64_t)pnut_tz_utc(tz, &tm);
}

/* The last day of a timed event, its end exclusive */

static uint32_t caledit_last_day(FAR const struct pnut_tz_s *tz,
                                 FAR const pnut_calendar_event_t *ev)
{
  return calapp_local_date(tz, ev->end > ev->start ? ev->end - 1 :
                                                     ev->start);
}

static FAR pnut_ui_form_row_t *caledit_row(FAR pnut_ui_show_request_t *in,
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

static void caledit_text(FAR pnut_ui_show_request_t *in, uint32_t id,
                         int kind, FAR const char *label,
                         FAR const char *text)
{
  FAR pnut_ui_form_row_t *r = caledit_row(in, id, kind, label);

  r->which_value = PNUT_UI_FORM_ROW_TEXT_TAG;
  calapp_cut(text, r->value.text, sizeof(r->value.text));
}

/* Starts and Ends as C6 and C15 write them: "Tue 22 Sep · 18:30"; an
 * all-day event's first day, its last and how many
 */

static void caledit_starts(FAR struct calapp_s *d, FAR char *buf,
                           size_t size)
{
  FAR const pnut_calendar_event_t *ev = &d->edit;
  char date[32];
  char at[16];

  if (ev->all_day)
    {
      calapp_date(ev->start_date, buf, size);
      return;
    }

  snprintf(buf, size, C_("date-time", "%s \xc2\xb7 %s"),
           calapp_date(calapp_local_date(&d->tz, ev->start), date,
                       sizeof(date)),
           calapp_clock(&d->tz, ev->start, at, sizeof(at)));
}

static void caledit_ends(FAR struct calapp_s *d, FAR char *buf, size_t size)
{
  FAR const pnut_calendar_event_t *ev = &d->edit;
  char date[32];
  char at[16];
  int32_t days;

  if (ev->all_day)
    {
      days = dates_days(ev->end_date) - dates_days(ev->start_date);
      calapp_date(dates_add(ev->end_date, -1), date, sizeof(date));
      if (days <= 1)
        {
          strlcpy(buf, date, size);
          return;
        }

      snprintf(buf, size, NG_("%s \xc2\xb7 %d day", "%s \xc2\xb7 %d days",
                              (unsigned long)days), date, (int)days);
      return;
    }

  snprintf(buf, size, C_("date-time", "%s \xc2\xb7 %s"),
           calapp_date(calapp_local_date(&d->tz, ev->end), date,
                       sizeof(date)),
           calapp_clock(&d->tz, ev->end, at, sizeof(at)));
}

/* The screen the Form was opened from, again */

static void caledit_close(FAR struct calapp_s *d)
{
  if (d->edit_from == CALAPP_EVENT &&
      calapp_occurrence(d, d->occ.id, d->occ.date, &d->occ))
    {
      calapp_show_event(d);
    }
  else
    {
      calapp_show_day(d, d->day, d->editing);
    }
}

/* The Form shown again, as the event now stands, a row focused */

static void caledit_reshow(FAR struct calapp_s *d, uint32_t row)
{
  d->asking = 0;
  d->edit_row = row;
  calapp_build_edit(d);
  calapp_send(d);
}

/* All day switched: an all-day event on the days the times were on, or a
 * timed one on its first day at the time it had (09:00 for none), as long
 * as it was, an hour for none; the reminder moved to the other list's
 * first (calendar.md, Missing designs)
 */

static void caledit_all_day(FAR struct calapp_s *d, bool on)
{
  FAR pnut_calendar_event_t *ev = &d->edit;
  int64_t length;
  uint32_t minutes;
  uint32_t days;

  if (on == ev->all_day)
    {
      return;
    }

  if (on)
    {
      ev->start_date = calapp_local_date(&d->tz, ev->start);
      ev->end_date   = dates_add(caledit_last_day(&d->tz, ev), 1);
      ev->reminder   = CALEDIT_ALL_DAY;
    }
  else
    {
      days    = dates_days(ev->end_date) - dates_days(ev->start_date);
      length  = ev->end > ev->start ? ev->end - ev->start : CALEDIT_LENGTH;
      minutes = ev->start != 0 ? caledit_minutes(&d->tz, ev->start) :
                                 CALEDIT_MORNING;
      if (days > 1 && length < (int64_t)days * 86400 - 86400)
        {
          length = (int64_t)(days - 1) * 86400 + CALEDIT_LENGTH;
        }

      ev->start    = caledit_instant(&d->tz, ev->start_date, minutes);
      ev->end      = ev->start + length;
      ev->reminder = CALEDIT_REMIND;
    }

  ev->all_day = on;
}

/* A date chosen for Starts or Ends: an all-day event's at once; a timed
 * one's kept for its Time sheet.  An end before the start moves the start
 * with it, the event as long as it was.
 */

static void caledit_date(FAR struct calapp_s *d, uint8_t asking,
                         uint32_t date)
{
  FAR pnut_calendar_event_t *ev = &d->edit;
  int32_t days;

  if (!dates_valid(date))
    {
      caledit_reshow(d, asking == CALAPP_ASK_START_DATE ?
                     CALAPP_ROW_STARTS : CALAPP_ROW_ENDS);
      return;
    }

  if (ev->all_day)
    {
      days = dates_days(ev->end_date) - dates_days(ev->start_date);
      days = days >= 1 ? days : 1;
      if (asking == CALAPP_ASK_START_DATE)
        {
          ev->start_date = date;
          ev->end_date   = dates_add(date, days);
          caledit_reshow(d, CALAPP_ROW_STARTS);
        }
      else
        {
          ev->end_date = dates_add(date, 1);
          if (ev->end_date <= ev->start_date)
            {
              ev->start_date = dates_add(ev->end_date, -days);
            }

          caledit_reshow(d, CALAPP_ROW_ENDS);
        }

      return;
    }

  d->edit_date = date;
  if (asking == CALAPP_ASK_START_DATE)
    {
      calapp_build_time(d, CALAPP_ASK_START_TIME, _("Starts"),
                        caledit_minutes(&d->tz, ev->start));
    }
  else
    {
      calapp_build_time(d, CALAPP_ASK_END_TIME, _("Ends"),
                        caledit_minutes(&d->tz, ev->end));
    }

  calapp_send(d);
}

static void caledit_time(FAR struct calapp_s *d, uint8_t asking,
                         uint32_t minutes)
{
  FAR pnut_calendar_event_t *ev = &d->edit;
  int64_t length = ev->end > ev->start ? ev->end - ev->start : 0;
  int64_t at;

  if (minutes >= 24 * 60 || !dates_valid(d->edit_date))
    {
      caledit_reshow(d, asking == CALAPP_ASK_START_TIME ?
                     CALAPP_ROW_STARTS : CALAPP_ROW_ENDS);
      return;
    }

  at = caledit_instant(&d->tz, d->edit_date, minutes);
  if (asking == CALAPP_ASK_START_TIME)
    {
      ev->start = at;
      ev->end   = at + length;
      caledit_reshow(d, CALAPP_ROW_STARTS);
      return;
    }

  ev->end = at;
  if (ev->end < ev->start)
    {
      ev->start = ev->end - length;
    }

  caledit_reshow(d, CALAPP_ROW_ENDS);
}

/* A Choice made: the repeat, or the reminder, from the lists the sheet
 * was built of (calapp_build_choice())
 */

static void caledit_choice(FAR struct calapp_s *d, uint8_t asking,
                           uint32_t item)
{
  static const int32_t timed[] =
  {
    0, -300, -600, -900, -1800, -3600, -86400
  };

  static const int32_t all_day[] =
  {
    CALEDIT_ALL_DAY, -6 * 3600
  };

  FAR pnut_calendar_event_t *ev = &d->edit;
  uint32_t count = ev->all_day ? 2 : 7;

  if (asking == CALAPP_ASK_REPEAT)
    {
      if (item >= 1 && item <= PNUT_CALENDAR_EVENT_REPEAT_YEARLY + 1)
        {
          ev->repeat = (pnut_calendar_event_repeat_t)(item - 1);
        }

      caledit_reshow(d, CALAPP_ROW_REPEAT);
      return;
    }

  if (item == 1)
    {
      ev->has_reminder = false;
    }
  else if (item >= 2 && item < 2 + count)
    {
      ev->has_reminder = true;
      ev->reminder = ev->all_day ? all_day[item - 2] : timed[item - 2];
    }

  caledit_reshow(d, CALAPP_ROW_REMIND);
}

/* The event as it is saved: an all-day one with no times or zone, a timed
 * one with no dates
 */

static void caledit_clean(FAR pnut_calendar_event_t *ev)
{
  if (ev->all_day)
    {
      ev->start = 0;
      ev->end   = 0;
      ev->zone[0] = '\0';
    }
  else
    {
      ev->start_date = 0;
      ev->end_date   = 0;
    }
}

/* Where the saved event is shown: the day the Form's occurrence starts
 * on, its Event there when the Form came from one
 */

static void caledit_saved(FAR struct calapp_s *d, uint64_t id,
                          uint32_t day)
{
  uint16_t i;

  if (calstore_find(&d->store, id) == NULL)
    {
      calapp_show_day(d, d->day, 0);
      return;
    }

  if (d->edit_from == CALAPP_EVENT)
    {
      d->day = day;
      calapp_build_day(d);
      for (i = 0; i < d->nocc; i++)
        {
          if (d->occs[i].id == id)
            {
              d->occ = d->occs[i];
              d->focus = i + 1;
              calapp_show_event(d);
              return;
            }
        }
    }

  calapp_show_day(d, day, id);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void calapp_edit_new(FAR struct calapp_s *d)
{
  FAR pnut_calendar_event_t *ev = &d->edit;
  time_t now = calapp_now(d);
  uint32_t minutes = CALEDIT_MORNING;

  /* Today: the next whole hour, while it is today */

  if (d->day == calapp_local_date(&d->tz, now))
    {
      minutes = (caledit_minutes(&d->tz, now) / 60 + 1) * 60;
      if (minutes > 23 * 60)
        {
          minutes = 23 * 60;
        }
    }

  memset(ev, 0, sizeof(*ev));
  ev->start = caledit_instant(&d->tz, d->day, minutes);
  ev->end   = ev->start + CALEDIT_LENGTH;
  strlcpy(ev->zone, d->zone, sizeof(ev->zone));
  ev->has_reminder = true;
  ev->reminder     = CALEDIT_REMIND;
  d->orig          = *ev;
  d->editing       = 0;
  d->edit_repeats  = false;
  d->edit_from     = d->screen == CALAPP_EVENT ? CALAPP_EVENT : CALAPP_DAY;
  d->edit_row      = CALAPP_ROW_TITLE;
  memset(&d->occ, 0, sizeof(d->occ));
  caledit_reshow(d, CALAPP_ROW_TITLE);
}

void calapp_edit_open(FAR struct calapp_s *d)
{
  FAR const pnut_calendar_event_t *ev = calstore_find(&d->store, d->occ.id);
  FAR pnut_calendar_event_t *e = &d->edit;
  int32_t days;

  if (ev == NULL)
    {
      calapp_show_day(d, d->day, 0);
      return;
    }

  /* The occurrence open, as the Form shows it: its own start and end */

  *e = *ev;
  if (e->all_day)
    {
      days = dates_days(ev->end_date) - dates_days(ev->start_date);
      e->start_date = d->occ.date;
      e->end_date   = dates_add(d->occ.date, days);
    }
  else
    {
      e->start = d->occ.start;
      e->end   = d->occ.end;
    }

  d->orig         = *e;
  d->editing      = ev->id;
  d->edit_repeats = ev->repeat != PNUT_CALENDAR_EVENT_REPEAT_NEVER;
  d->edit_from    = CALAPP_EVENT;
  caledit_reshow(d, CALAPP_ROW_TITLE);
}

void calapp_build_edit(FAR struct calapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR const pnut_calendar_event_t *ev = &d->edit;
  FAR pnut_ui_form_row_t *r;
  char text[CALAPP_TEXT * 2];
  int n;

  memset(in, 0, sizeof(*in));
  in->screen = CALAPP_EDIT;
  strlcpy(in->title, d->editing != 0 ? _("Edit event") : _("New event"),
          sizeof(in->title));
  in->which_content = PNUT_UI_SHOW_REQUEST_FORM_TAG;

  /* Save first (calendar.md, Missing designs); Delete for an event saved */

  n = 0;
  in->options[n].id = CALAPP_OPT_SAVE;
  strlcpy(in->options[n].label, _("Save"), sizeof(in->options[n].label));
  n++;
  if (d->editing != 0)
    {
      in->options[n].id = CALAPP_OPT_DELETE;
      strlcpy(in->options[n].label, _("Delete"),
              sizeof(in->options[n].label));
      strlcpy(in->options[n].letter, "x", sizeof(in->options[n].letter));
      n++;
    }

  in->options_count = n;

  caledit_text(in, CALAPP_ROW_TITLE, PNUT_UI_FORM_ROW_KIND_TEXT,
               _("Title"), ev->title);

  r = caledit_row(in, CALAPP_ROW_ALL_DAY, PNUT_UI_FORM_ROW_KIND_SWITCH,
                  _("All day"));
  r->which_value = PNUT_UI_FORM_ROW_ON_TAG;
  r->value.on    = ev->all_day;

  caledit_starts(d, text, sizeof(text));
  caledit_text(in, CALAPP_ROW_STARTS, PNUT_UI_FORM_ROW_KIND_CHOICE,
               _("Starts"), text);
  caledit_ends(d, text, sizeof(text));
  caledit_text(in, CALAPP_ROW_ENDS, PNUT_UI_FORM_ROW_KIND_CHOICE, _("Ends"),
               text);
  calapp_repeat(ev, ev->repeat, &d->tz, false, text, sizeof(text));
  caledit_text(in, CALAPP_ROW_REPEAT, PNUT_UI_FORM_ROW_KIND_CHOICE,
               _("Repeat"), text);
  calapp_reminder(ev->has_reminder, ev->reminder, ev->all_day, text,
                  sizeof(text));
  caledit_text(in, CALAPP_ROW_REMIND, PNUT_UI_FORM_ROW_KIND_CHOICE,
               _("Reminder"), text);
  caledit_text(in, CALAPP_ROW_PLACE, PNUT_UI_FORM_ROW_KIND_TEXT,
               _("Where"), ev->place);

  in->focus = d->edit_row >= CALAPP_ROW_TITLE &&
              d->edit_row <= CALAPP_ROW_PLACE ? d->edit_row : 0;
  d->screen = CALAPP_EDIT;
}

void calapp_edit_input(FAR struct calapp_s *d,
                       FAR const pnut_ui_input_t *in)
{
  FAR pnut_calendar_event_t *ev = &d->edit;
  uint8_t asking = d->asking;

  if (d->screen != CALAPP_EDIT)
    {
      return;
    }

  /* A sheet's answer */

  if (in->screen == CALAPP_SHEET)
    {
      d->asking = 0;
      switch (in->action)
        {
          case PNUT_UI_INPUT_ACTION_CHOICE_MADE:
            if (asking == CALAPP_ASK_REPEAT || asking == CALAPP_ASK_REMIND)
              {
                caledit_choice(d, asking, in->row);
              }

            break;

          case PNUT_UI_INPUT_ACTION_DATE_CHOSEN:
            if ((asking == CALAPP_ASK_START_DATE ||
                 asking == CALAPP_ASK_END_DATE) &&
                in->which_value == PNUT_UI_INPUT_DAY_TAG)
              {
                caledit_date(d, asking, dates_make(in->value.day.year,
                                                   in->value.day.month,
                                                   in->value.day.day));
              }

            break;

          case PNUT_UI_INPUT_ACTION_TIME_SET:
            if ((asking == CALAPP_ASK_START_TIME ||
                 asking == CALAPP_ASK_END_TIME) &&
                in->which_value == PNUT_UI_INPUT_MINUTES_TAG)
              {
                caledit_time(d, asking, in->value.minutes);
              }

            break;

          default:
            break;
        }

      return;
    }

  if (in->row != 0)
    {
      d->edit_row = in->row;
    }

  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_BACK:
        if (calapp_edit_changed(d))
          {
            calapp_build_confirm(d, CALAPP_ASK_DISCARD,
                                 _("Discard your changes?"), "",
                                 _("Discard"));
            calapp_send(d);
          }
        else
          {
            caledit_close(d);
          }

        break;

      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
        if (in->option == CALAPP_OPT_SAVE)
          {
            calapp_edit_save(d, 0);
          }
        else if (in->option == CALAPP_OPT_DELETE && d->editing != 0)
          {
            calapp_ask_delete(d);
          }

        break;

      case PNUT_UI_INPUT_ACTION_VALUE_CHANGED:
        if (in->row == CALAPP_ROW_ALL_DAY &&
            in->which_value == PNUT_UI_INPUT_ON_TAG)
          {
            caledit_all_day(d, in->value.on);
            caledit_reshow(d, CALAPP_ROW_ALL_DAY);
          }

        break;

      case PNUT_UI_INPUT_ACTION_ROW_OPENED:
        switch (in->row)
          {
            case CALAPP_ROW_STARTS:
              calapp_build_date(d, CALAPP_ASK_START_DATE, _("Starts"),
                                ev->all_day ? ev->start_date :
                                calapp_local_date(&d->tz, ev->start));
              calapp_send(d);
              break;

            case CALAPP_ROW_ENDS:
              calapp_build_date(d, CALAPP_ASK_END_DATE, _("Ends"),
                                ev->all_day ?
                                dates_add(ev->end_date, -1) :
                                calapp_local_date(&d->tz, ev->end));
              calapp_send(d);
              break;

            case CALAPP_ROW_REPEAT:
              calapp_build_choice(d, CALAPP_ASK_REPEAT);
              calapp_send(d);
              break;

            case CALAPP_ROW_REMIND:
              calapp_build_choice(d, CALAPP_ASK_REMIND);
              calapp_send(d);
              break;

            default:
              break;
          }

        break;

      default:
        break;
    }
}

void calapp_edit_text(FAR struct calapp_s *d, FAR const pnut_ui_text_t *t)
{
  if (d->screen != CALAPP_EDIT || t->screen != CALAPP_EDIT || t->live)
    {
      return;
    }

  if (t->row == CALAPP_ROW_TITLE)
    {
      calapp_cut(t->text, d->edit.title, sizeof(d->edit.title));
    }
  else if (t->row == CALAPP_ROW_PLACE)
    {
      calapp_cut(t->text, d->edit.place, sizeof(d->edit.place));
    }
  else
    {
      return;
    }

  d->edit_row = t->row;
}

bool calapp_edit_changed(FAR const struct calapp_s *d)
{
  FAR const pnut_calendar_event_t *a = &d->edit;
  FAR const pnut_calendar_event_t *b = &d->orig;

  if (strcmp(a->title, b->title) != 0 || strcmp(a->place, b->place) != 0 ||
      a->all_day != b->all_day || a->repeat != b->repeat ||
      a->has_reminder != b->has_reminder ||
      (a->has_reminder && a->reminder != b->reminder))
    {
      return true;
    }

  if (a->all_day)
    {
      return a->start_date != b->start_date || a->end_date != b->end_date;
    }

  return a->start != b->start || a->end != b->end;
}

void calapp_edit_save(FAR struct calapp_s *d, uint8_t scope)
{
  pnut_calendar_event_t ev;
  uint32_t day;
  int ret;

  ev = d->edit;
  caledit_clean(&ev);
  day = ev.all_day ? ev.start_date : calapp_local_date(&d->tz, ev.start);

  /* A repeating event's occurrence: which ones first (C14, choice 3b) */

  if (d->editing != 0 && d->edit_repeats && scope == 0)
    {
      calapp_build_choice(d, CALAPP_ASK_WHICH_SAVE);
      calapp_send(d);
      return;
    }

  if (d->editing == 0)
    {
      ev.id = 0;
      ret = calstore_save(&d->store, &ev, &d->tz);
    }
  else if (!d->edit_repeats)
    {
      ev.id = d->editing;
      ret = calstore_save(&d->store, &ev, &d->tz);
    }
  else if (scope == CALAPP_SCOPE_FOLLOWING)
    {
      ret = calstore_change_following(&d->store, d->editing, d->occ.date,
                                      &ev, &d->tz);
    }
  else
    {
      ret = calstore_change_all(&d->store, d->editing, d->occ.date, &ev,
                                &d->tz);
    }

  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "not saved: %d", ret);
      calapp_failed(d, ret);
      return;
    }

  /* Its reminders set again: a title, a time may have changed */

  if (d->editing != 0)
    {
      calalert_touch(&d->plan, d->editing);
    }

  calalert_touch(&d->plan, ev.id);
  calapp_sync(d);
  caledit_saved(d, ev.id, day);
}
