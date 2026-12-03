/****************************************************************************
 * pnut-os/src/apps/calendar/calapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Calendar app (RFC 0037, calendar.md, the canvas's Cal-* boards): a
 * day's events, a List (C1) or Empty, all-day ones first; a month, the
 * Month template (C3; calmonth.c), the other view of the header's menu
 * (U-V); an event, a Detail (C4); New and Edit, a Form with its Date, Time
 * and Choice sheets (C6, C15; caledit.c); Delete, which asks first, and for
 * a repeating event which ones (C14); a reminder, a Detail (C9), opened
 * from its notification, snoozed for 10 minutes.  One calendar, "On this
 * phone": the events are calstore's, read at start and written as they
 * change; the next 32 reminders are handed to Time's alarms (calalert.c),
 * which posts each as the app's notification as it goes off; an app that
 * leaves stays until they are, its loop's finish time at most.  Times are
 * shown in the phone's zone, from Time's topic.  An event's title and place
 * are never logged.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/msg.h>
#include <pnut/timer.h>

#include "calapp.h"
#include "dates.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CALAPP_CREDIT    8
#define CALAPP_TIMEOUT   5000

/* The resume token: what was shown, the day, the event and its
 * occurrence's date, then the view (one of 17 bytes, from before the
 * Month, is the Day's)
 */

#define CALAPP_PLACE_DAY    1
#define CALAPP_PLACE_EVENT  2
#define CALAPP_PLACE_MONTH  3
#define CALAPP_PLACE_OLD    17
#define CALAPP_PLACE_SIZE   18

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void calapp_sync_step(FAR struct calapp_s *d);
static bool calapp_notified_alert(FAR struct calapp_s *d);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void calapp_put32(FAR uint8_t *p, uint32_t v)
{
  p[0] = v;
  p[1] = v >> 8;
  p[2] = v >> 16;
  p[3] = v >> 24;
}

static uint32_t calapp_get32(FAR const uint8_t *p)
{
  return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
         (uint32_t)p[3] << 24;
}

/* The system UI answered a request: a refusal is logged */

static void calapp_done(FAR struct pnut_ui_client_s *client, int status,
                        FAR const pnut_ui_reply_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct calapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "ui refused: %d, %u", status,
               err != NULL ? (unsigned)err->code : 0);
    }
}

/* Leave: the app is done; its loop stops once the system UI answers */

static void calapp_left(FAR struct pnut_ui_client_s *client, int status,
                        FAR const pnut_ui_reply_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct calapp_s *d = arg;

  pnut_loop_stop(d->module.loop, d->ret);
}

static void calapp_leave(FAR struct calapp_s *d)
{
  pnut_ui_leave_request_t in;

  if (d->leaving)
    {
      return;
    }

  d->leaving = true;
  memset(&in, 0, sizeof(in));
  if (pnut_ui_leave(&d->ui, &in, CALAPP_TIMEOUT, calapp_left, d) < 0)
    {
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

/* Its place, for the system UI to give back if the app is stopped behind:
 * the day, or the month, or the event open there, and the view it is
 * in.  A Form or a reminder gives back what it was opened over.
 */

void calapp_place(FAR struct calapp_s *d)
{
  FAR pnut_ui_resume_request_t *in = &d->resume;
  uint64_t id = d->occ.id;
  int i;

  memset(in, 0, sizeof(*in));
  in->token.bytes[0] = d->screen == CALAPP_EVENT ||
                       (d->screen == CALAPP_EDIT && d->editing != 0) ?
                       CALAPP_PLACE_EVENT :
                       d->view == CALAPP_MONTH ? CALAPP_PLACE_MONTH :
                       CALAPP_PLACE_DAY;
  calapp_put32(in->token.bytes + 1, d->day);
  for (i = 0; i < 8; i++)
    {
      in->token.bytes[5 + i] = (uint8_t)(id >> (8 * i));
    }

  calapp_put32(in->token.bytes + 13, d->occ.date);
  in->token.bytes[17] = d->view;
  in->token.size = CALAPP_PLACE_SIZE;
  if (pnut_ui_resume(&d->ui, in, CALAPP_TIMEOUT, calapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "place not kept");
    }
}

static uint32_t calapp_today(FAR struct calapp_s *d)
{
  return calapp_local_date(&d->tz, calapp_now(d));
}

/* The options of a day: Next day, Previous day, Today (T), Go to date
 * (G), New event (N), in calendar.md's order; Month comes with its view
 */

static void calapp_day_options(FAR pnut_ui_show_request_t *in)
{
  static const uint8_t ids[5] =
  {
    CALAPP_OPT_NEXT, CALAPP_OPT_PREV, CALAPP_OPT_TODAY, CALAPP_OPT_GOTO,
    CALAPP_OPT_NEW
  };

  static FAR const char * const letters[5] =
  {
    "", "", "t", "g", "n"
  };

  FAR const char *labels[5];
  int i;

  labels[0] = _("Next day");
  labels[1] = _("Previous day");
  labels[2] = _("Today");
  labels[3] = _("Go to date");
  labels[4] = _("New event");
  in->options_count = 5;
  for (i = 0; i < 5; i++)
    {
      in->options[i].id = ids[i];
      strlcpy(in->options[i].label, labels[i],
              sizeof(in->options[i].label));
      strlcpy(in->options[i].letter, letters[i],
              sizeof(in->options[i].letter));
    }
}

/* A row of the day: its index + 1 for an id; the title; the time, or All
 * day, and the place; the next to start today bold (C1)
 */

static void calapp_row(FAR struct calapp_s *d, FAR pnut_ui_row_t *row,
                       uint16_t i, uint16_t next)
{
  FAR const struct calrepeat_occ_s *occ = &d->occs[i];
  FAR const pnut_calendar_event_t *ev = calstore_find(&d->store, occ->id);
  char detail[CALAPP_TEXT * 2];
  char span[48];

  memset(row, 0, sizeof(*row));
  row->id = i + 1;
  if (ev == NULL)
    {
      return;
    }

  calapp_cut(calapp_title(ev), row->title, sizeof(row->title));
  calapp_span(&d->tz, ev, occ, d->day, span, sizeof(span));
  if (ev->place[0] != '\0')
    {
      snprintf(detail, sizeof(detail), "%s \xc2\xb7 %s", span, ev->place);
      calapp_cut(detail, row->detail, sizeof(row->detail));
    }
  else
    {
      calapp_cut(span, row->detail, sizeof(row->detail));
    }

  row->unread = i + 1 == next;
}

/* The next occurrence to start, shown today: its index + 1, or 0 */

static uint16_t calapp_next(FAR struct calapp_s *d)
{
  time_t now = calapp_now(d);
  uint16_t i;

  if (d->day != calapp_local_date(&d->tz, now))
    {
      return 0;
    }

  for (i = 0; i < d->nocc; i++)
    {
      if (!d->occs[i].all_day && d->occs[i].start > now)
        {
          return i + 1;
        }
    }

  return 0;
}

static void calapp_rows(FAR struct calapp_s *d, uint32_t first)
{
  FAR pnut_ui_rows_request_t *in = &d->rows;
  uint16_t next = calapp_next(d);
  uint32_t i;

  memset(in, 0, sizeof(*in));
  in->screen = CALAPP_DAY;
  in->first = first;
  for (i = first; i < d->nocc && in->rows_count < CALAPP_ROWS; i++)
    {
      calapp_row(d, &in->rows[in->rows_count++], (uint16_t)i, next);
    }

  if (pnut_ui_rows(&d->ui, in, CALAPP_TIMEOUT, calapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "rows not sent");
    }
}

static void calapp_show_remind(FAR struct calapp_s *d)
{
  calapp_build_remind(d, calapp_now(d));
  if (d->screen != CALAPP_REMIND)
    {
      calapp_show_day(d, calapp_today(d), 0);  /* Its event is gone */
      return;
    }

  calapp_send(d);
  calapp_place(d);
}

/* The events could not be read: said so, and nothing written */

static void calapp_unreadable(FAR struct calapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = CALAPP_DAY;
  strlcpy(in->title, _("Calendar"), sizeof(in->title));
  in->middle_off = true;
  in->which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
  strlcpy(in->content.empty.heading, _("Couldn\xe2\x80\x99t read the "
                                       "calendar"),
          sizeof(in->content.empty.heading));
  strlcpy(in->content.empty.text, _("Its events stay as they are on this "
                                    "phone."),
          sizeof(in->content.empty.text));
  strlcpy(in->content.empty.icon, "calendar",
          sizeof(in->content.empty.icon));
  d->screen = CALAPP_DAY;
  calapp_send(d);
}

/* A delete the owner confirmed: the event, or which ones of it */

static void calapp_delete(FAR struct calapp_s *d)
{
  int ret;

  switch (d->scope)
    {
      case CALAPP_SCOPE_ONE:
        ret = calstore_delete_one(&d->store, d->occ.id, d->occ.date,
                                  &d->tz);
        break;

      case CALAPP_SCOPE_FOLLOWING:
        ret = calstore_delete_following(&d->store, d->occ.id, d->occ.date,
                                        &d->tz);
        break;

      default:
        ret = calstore_delete(&d->store, d->occ.id);
        break;
    }

  if (ret == -ENOSPC && d->scope == CALAPP_SCOPE_ONE)
    {
      /* An event skips 8 dates at most (calendar.md, Data) */

      calapp_build_confirm(d, CALAPP_ASK_FAILED, _("Not deleted"),
                           _("A repeating event skips 8 dates at most. "
                             "Delete this and following instead."),
                           _("OK"));
      calapp_send(d);
      return;
    }

  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "delete: %d", ret);
      calapp_failed(d, ret);
      return;
    }

  calapp_sync(d);
  calapp_show_day(d, d->day, 0);
}

/* What the owner did on a sheet */

static void calapp_sheet_input(FAR struct calapp_s *d,
                               FAR const pnut_ui_input_t *in)
{
  FAR const pnut_calendar_event_t *ev;
  uint8_t asking = d->asking;
  char question[CALAPP_TEXT * 2];
  char detail[CALAPP_TEXT * 3];
  char date[32];

  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_CANCELLED:
        d->asking = 0;            /* The screen beneath, as it stands */
        d->notified = false;      /* A Form kept over a notification */
        return;

      case PNUT_UI_INPUT_ACTION_CONFIRMED:
        d->asking = 0;
        if (asking == CALAPP_ASK_DELETE)
          {
            calapp_delete(d);
          }
        else if (asking == CALAPP_ASK_DISCARD)
          {
            if (d->notified)
              {
                if (!calapp_notified_alert(d))
                  {
                    calapp_show_day(d, calapp_today(d), 0);
                  }
              }
            else if (d->edit_from == CALAPP_EVENT &&
                     calapp_occurrence(d, d->occ.id, d->occ.date, &d->occ))
              {
                calapp_show_event(d);
              }
            else
              {
                calapp_show_day(d, d->day, d->editing);
              }
          }

        return;

      case PNUT_UI_INPUT_ACTION_CHOICE_MADE:
        if (asking == CALAPP_ASK_WHICH_DEL && in->row >= CALAPP_SCOPE_ONE &&
            in->row <= CALAPP_SCOPE_ALL)
          {
            /* Then a Confirm naming which ones: no delete without one */

            d->scope = (uint8_t)in->row;
            calapp_date(d->occ.date, date, sizeof(date));
            if (d->scope == CALAPP_SCOPE_ONE)
              {
                snprintf(question, sizeof(question),
                         _("Delete only %s?"), date);
              }
            else if (d->scope == CALAPP_SCOPE_FOLLOWING)
              {
                snprintf(question, sizeof(question),
                         _("Delete %s and after?"), date);
              }
            else
              {
                strlcpy(question, _("Delete all of them?"),
                        sizeof(question));
              }

            ev = calstore_find(&d->store, d->occ.id);
            snprintf(detail, sizeof(detail),
                     _("\xe2\x80\x9c%s\xe2\x80\x9d is removed from this "
                       "phone."), ev != NULL ? calapp_title(ev) : "");
            calapp_build_confirm(d, CALAPP_ASK_DELETE, question, detail,
                                 _("Delete"));
            calapp_send(d);
            return;
          }

        if (asking == CALAPP_ASK_WHICH_SAVE)
          {
            d->asking = 0;
            if (in->row == CALAPP_SCOPE_FOLLOWING ||
                in->row == CALAPP_SCOPE_ALL)
              {
                calapp_edit_save(d, (uint8_t)in->row);
              }

            return;
          }

        calapp_edit_input(d, in);
        return;

      case PNUT_UI_INPUT_ACTION_DATE_CHOSEN:
        if (asking == CALAPP_ASK_GOTO &&
            in->which_value == PNUT_UI_INPUT_DAY_TAG)
          {
            d->asking = 0;
            calapp_show_day(d, dates_make(in->value.day.year,
                                          in->value.day.month,
                                          in->value.day.day), 0);
            return;
          }

        calapp_edit_input(d, in);
        return;

      case PNUT_UI_INPUT_ACTION_TIME_SET:
        calapp_edit_input(d, in);
        return;

      default:
        return;
    }
}

/* Event › Delete, or the Form's: asks first; a repeating event, which
 * ones (C14), "Only this one" first
 */

void calapp_ask_delete(FAR struct calapp_s *d)
{
  FAR const pnut_calendar_event_t *ev = calstore_find(&d->store, d->occ.id);
  char detail[CALAPP_TEXT * 3];

  if (ev == NULL)
    {
      return;
    }

  if (ev->repeat != PNUT_CALENDAR_EVENT_REPEAT_NEVER)
    {
      calapp_build_choice(d, CALAPP_ASK_WHICH_DEL);
      calapp_send(d);
      return;
    }

  d->scope = CALAPP_SCOPE_ALL;
  snprintf(detail, sizeof(detail),
           _("\xe2\x80\x9c%s\xe2\x80\x9d is removed from this phone."),
           calapp_title(ev));
  calapp_build_confirm(d, CALAPP_ASK_DELETE, _("Delete this event?"),
                       detail, _("Delete"));
  calapp_send(d);
}

static void calapp_snooze(FAR struct calapp_s *d)
{
  time_t now = calapp_now(d);

  if (calalert_snooze(&d->plan, &d->remind, now + CALAPP_SNOOZE, now) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "not snoozed");
    }

  calapp_sync(d);
  calapp_show_day(d, (d->remind.flags & CALALERT_ALL_DAY) != 0 ?
                  d->remind.date :
                  calapp_local_date(&d->tz, d->remind.start),
                  d->remind.event);
}

/* The Month (C3): a move of the grid's focus answered with that day's
 * marks and events; the day chosen (Enter, the middle softkey Day, a tap
 * on it) shown in the Day view; an event opened; Options as the Day's,
 * but for the next and previous day
 */

static void calapp_month_input(FAR struct calapp_s *d,
                               FAR const pnut_ui_input_t *in)
{
  uint32_t day = 0;

  if (in->which_value == PNUT_UI_INPUT_DAY_TAG)
    {
      day = dates_make(in->value.day.year, in->value.day.month,
                       in->value.day.day);
    }

  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_BACK:
        calapp_leave(d);
        break;

      case PNUT_UI_INPUT_ACTION_DAY_FOCUSED:
        calapp_month_focused(d, dates_valid(day) ? day : d->day);
        break;

      case PNUT_UI_INPUT_ACTION_DATE_CHOSEN:
        d->view = CALAPP_DAY;
        calapp_show_day(d, dates_valid(day) ? day : d->day, 0);
        break;

      case PNUT_UI_INPUT_ACTION_ROW_OPENED:
        if (in->row >= 1 && in->row <= d->nocc)
          {
            d->occ = d->occs[in->row - 1];
            d->focus = in->row;
            calapp_show_event(d);
          }

        break;

      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
        if (in->option == CALAPP_OPT_TODAY)
          {
            calapp_show_month(d, calapp_today(d));
          }
        else if (in->option == CALAPP_OPT_GOTO)
          {
            calapp_build_date(d, CALAPP_ASK_GOTO, _("Go to date"), d->day);
            calapp_send(d);
          }
        else if (in->option == CALAPP_OPT_NEW)
          {
            calapp_edit_new(d);
          }

        break;

      default:
        break;
    }
}

static void calapp_input(FAR struct calapp_s *d,
                         FAR const pnut_ui_input_t *in)
{
  uint32_t i;

  if (in->screen == CALAPP_SHEET)
    {
      calapp_sheet_input(d, in);
      return;
    }

  if (in->screen != d->screen)
    {
      return;                     /* About a screen gone meanwhile */
    }

  /* Another view chosen in the header's menu */

  if ((d->screen == CALAPP_DAY || d->screen == CALAPP_MONTH) &&
      in->action == PNUT_UI_INPUT_ACTION_VIEW_CHOSEN)
    {
      if (in->view == CALAPP_DAY || in->view == CALAPP_MONTH)
        {
          d->view = (uint8_t)in->view;
          calapp_show_day(d, d->day, 0);
        }

      return;
    }

  switch (d->screen)
    {
      case CALAPP_MONTH:
        calapp_month_input(d, in);
        break;

      case CALAPP_DAY:
        if (in->action == PNUT_UI_INPUT_ACTION_BACK)
          {
            calapp_leave(d);
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_ROW_OPENED &&
                 in->row >= 1 && in->row <= d->nocc)
          {
            d->occ = d->occs[in->row - 1];
            d->focus = in->row;
            calapp_show_event(d);
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_MIDDLE)
          {
            calapp_edit_new(d);
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_OPTION_CHOSEN)
          {
            switch (in->option)
              {
                case CALAPP_OPT_NEXT:
                  calapp_show_day(d, dates_add(d->day, 1), 0);
                  break;

                case CALAPP_OPT_PREV:
                  calapp_show_day(d, dates_add(d->day, -1), 0);
                  break;

                case CALAPP_OPT_TODAY:
                  calapp_show_day(d, calapp_today(d), 0);
                  break;

                case CALAPP_OPT_GOTO:
                  calapp_build_date(d, CALAPP_ASK_GOTO, _("Go to date"),
                                    d->day);
                  calapp_send(d);
                  break;

                case CALAPP_OPT_NEW:
                  calapp_edit_new(d);
                  break;

                default:
                  break;
              }
          }

        break;

      case CALAPP_EVENT:
        if (in->action == PNUT_UI_INPUT_ACTION_BACK)
          {
            calapp_show_day(d, d->day, d->occ.id);
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_ROW_OPENED ||
                 (in->action == PNUT_UI_INPUT_ACTION_OPTION_CHOSEN &&
                  in->option == CALAPP_OPT_EDIT))
          {
            calapp_edit_open(d);
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_OPTION_CHOSEN &&
                 in->option == CALAPP_OPT_DELETE)
          {
            calapp_ask_delete(d);
          }

        break;

      case CALAPP_EDIT:
        calapp_edit_input(d, in);
        break;

      case CALAPP_REMIND:
        if (in->action == PNUT_UI_INPUT_ACTION_ROW_OPENED)
          {
            if (calapp_occurrence(d, d->remind.event, d->remind.date,
                                  &d->occ))
              {
                d->day = d->occ.all_day ? d->occ.date :
                         calapp_local_date(&d->tz, d->occ.start);
                calapp_show_event(d);
              }
            else
              {
                calapp_show_day(d, calapp_today(d), 0);
              }
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_OPTION_CHOSEN &&
                 in->option == CALAPP_OPT_SNOOZE)
          {
            calapp_snooze(d);
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_BACK ||
                 (in->action == PNUT_UI_INPUT_ACTION_OPTION_CHOSEN &&
                  in->option == CALAPP_OPT_DISMISS))
          {
            i = (d->remind.flags & CALALERT_ALL_DAY) != 0 ?
                d->remind.date :
                calapp_local_date(&d->tz, d->remind.start);
            calapp_show_day(d, i, d->remind.event);
          }

        break;

      default:
        break;
    }
}

/* The reminder of a notification, from the plan as it was before any
 * sync: shown, or false when there is none
 */

static bool calapp_notified_alert(FAR struct calapp_s *d)
{
  FAR const struct calalert_s *a;

  d->notified = false;
  a = calalert_find(&d->plan, d->notified_alarm, calapp_now(d));
  if (a == NULL)
    {
      return false;
    }

  d->remind = *a;
  calapp_show_remind(d);
  return true;
}

/* A notification's action: the alarm's id, 4 bytes (CALAPP_ACTION) */

static void calapp_action(FAR struct calapp_s *d, FAR const char *action,
                          FAR const uint8_t *data, size_t len)
{
  d->notified = true;
  d->notified_alarm = strcmp(action, CALAPP_ACTION) == 0 && len == 4 ?
                      calapp_get32(data) : 0;
}

/* The place the system UI gave back: the event open there, or the day */

static bool calapp_unplace(FAR struct calapp_s *d)
{
  FAR const uint8_t *p = d->token.bytes;
  uint64_t id = 0;
  uint32_t day;
  int i;

  if (d->token.size != CALAPP_PLACE_SIZE &&
      d->token.size != CALAPP_PLACE_OLD)
    {
      return false;
    }

  day = calapp_get32(p + 1);
  if (!dates_valid(day))
    {
      return false;
    }

  d->day  = day;
  d->view = d->token.size == CALAPP_PLACE_SIZE &&
            (p[17] == CALAPP_MONTH || p[0] == CALAPP_PLACE_MONTH) ?
            CALAPP_MONTH : CALAPP_DAY;
  for (i = 0; i < 8; i++)
    {
      id |= (uint64_t)p[5 + i] << (8 * i);
    }

  if (p[0] == CALAPP_PLACE_EVENT &&
      calapp_occurrence(d, id, calapp_get32(p + 13), &d->occ))
    {
      calapp_show_event(d);
      return true;
    }

  calapp_show_day(d, day, 0);
  return true;
}

/* The first screen, once Welcome and the zone came: the reminder of a
 * notification, the place it was stopped in, or today; then the
 * reminders handed to Time
 */

static void calapp_begin(FAR struct calapp_s *d)
{
  if (!d->welcomed || !d->zoned || d->screen != 0)
    {
      return;
    }

  if (!d->loaded)
    {
      calapp_unreadable(d);
      return;
    }

  if (d->notified && calapp_notified_alert(d))
    {
      calapp_sync(d);
      return;
    }

  if (!d->resumed || !calapp_unplace(d))
    {
      calapp_show_day(d, calapp_today(d), 0);
    }

  d->resumed = false;
  calapp_sync(d);
}

static void calapp_zone_waited(FAR struct pnut_loop_s *loop,
                               FAR struct pnut_timer_s *timer,
                               FAR void *arg)
{
  FAR struct calapp_s *d = arg;

  d->zone_wait = NULL;
  if (!d->zoned)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "no zone: UTC");
      d->zoned = true;
      calapp_begin(d);
    }
}

/* Shown again: the screen as it stands, sent again (a sheet that was
 * open is gone); the day read again
 */

static void calapp_shown(FAR struct calapp_s *d)
{
  /* A sheet that was open went with what it asked; a notification's
   * Discard among them
   */

  d->asking = 0;
  if (d->screen != 0)
    {
      d->notified = false;
    }

  switch (d->screen)
    {
      case CALAPP_EVENT:
        if (calapp_occurrence(d, d->occ.id, d->occ.date, &d->occ))
          {
            calapp_show_event(d);
          }
        else
          {
            calapp_show_day(d, d->day, 0);
          }

        break;

      case CALAPP_EDIT:
        d->edit_row = 0;
        calapp_build_edit(d);
        calapp_send(d);
        break;

      case CALAPP_REMIND:
        calapp_show_remind(d);
        break;

      case CALAPP_DAY:
      case CALAPP_MONTH:
        calapp_show_day(d, d->day, 0);
        break;

      default:
        d->screen = 0;
        calapp_begin(d);
        break;
    }
}

static void calapp_event(FAR struct pnut_ui_client_s *client, int status,
                         FAR const pnut_ui_event_t *ev, FAR void *arg)
{
  FAR struct calapp_s *d = arg;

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
        d->welcomed = true;
        d->resumed  = ev->kind.welcome.reason ==
                      PNUT_UI_WELCOME_REASON_RESUMED;
        d->token    = ev->kind.welcome.token;
        if (ev->kind.welcome.reason == PNUT_UI_WELCOME_REASON_NOTIFIED)
          {
            calapp_action(d, ev->kind.welcome.action,
                          ev->kind.welcome.action_data.bytes,
                          ev->kind.welcome.action_data.size);
          }

        calapp_begin(d);
        break;

      case PNUT_UI_EVENT_INPUT_TAG:
        calapp_input(d, &ev->kind.input);
        break;

      case PNUT_UI_EVENT_PAGE_TAG:
        if (ev->kind.page.screen == CALAPP_DAY && d->screen == CALAPP_DAY)
          {
            calapp_rows(d, ev->kind.page.first);
          }

        break;

      case PNUT_UI_EVENT_TEXT_TAG:
        calapp_edit_text(d, &ev->kind.text);
        break;

      case PNUT_UI_EVENT_NOTIFIED_TAG:
        calapp_action(d, ev->kind.notified.action,
                      ev->kind.notified.action_data.bytes,
                      ev->kind.notified.action_data.size);
        if (!d->loaded || d->screen == 0)
          {
            break;                /* Shown once the first screen is */
          }

        /* A Form changed: its changes are not dropped unasked */

        if (d->screen == CALAPP_EDIT && calapp_edit_changed(d))
          {
            calapp_build_confirm(d, CALAPP_ASK_DISCARD,
                                 _("Discard your changes?"), "",
                                 _("Discard"));
            calapp_send(d);
            break;
          }

        d->asking = 0;
        if (!calapp_notified_alert(d))
          {
            calapp_show_day(d, calapp_today(d), 0);
          }

        break;

      case PNUT_UI_EVENT_SHOWN_TAG:
        calapp_shown(d);
        break;

      case PNUT_UI_EVENT_STOP_TAG:
        calapp_leave(d);          /* Its place given as it changed */
        break;

      default:
        break;
    }
}

static void calapp_opened(FAR struct pnut_ui_client_s *client, int status,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct calapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_ERROR, "open: %d", status);
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static void calapp_ui_state(FAR struct pnut_ui_client_s *client,
                            bool connected, FAR void *arg)
{
  FAR struct calapp_s *d = arg;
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
  in.level = 4;                   /* The Form, Choice, Date, Time, Month */
  if (pnut_ui_open(client, &in, CALAPP_CREDIT, CALAPP_TIMEOUT,
                   calapp_opened, calapp_event, d, &d->stream) < 0)
    {
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

/* The phone's zone: kept, and what is shown drawn again in it */

static void calapp_timed(FAR struct pnut_time_change_reader_s *reader,
                         FAR const pnut_time_change_t *msg, FAR void *arg)
{
  FAR struct calapp_s *d = arg;
  struct pnut_tz_s tz;
  bool changed;

  if (pnut_tz_parse(msg->rule, &tz) < 0)
    {
      return;
    }

  changed = d->zoned && (strcmp(d->zone, msg->zone) != 0 ||
                         memcmp(&tz, &d->tz, sizeof(tz)) != 0);
  d->tz = tz;
  strlcpy(d->zone, msg->zone, sizeof(d->zone));
  if (!d->zoned)
    {
      d->zoned = true;
      calapp_begin(d);
    }
  else if (changed && d->screen != 0 && d->screen != CALAPP_EDIT &&
           d->asking == 0)
    {
      calapp_shown(d);
      calapp_sync(d);
    }
}

/* Time's alarms: a sync, one request at a time */

static void calapp_synced(FAR struct pnut_alarms_client_s *client,
                          int status, FAR const pnut_alarms_reply_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct calapp_s *d = arg;

  /* A set refused is set again by the next sync; a removal refused (but
   * for an alarm Time no longer has) leaves Time an alarm the plan does
   * not name: all are removed at the next start
   */

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "alarm %u: %d, %u",
               (unsigned)d->op + 1, status,
               err != NULL ? (unsigned)err->code : 0);
      if (d->op < CALALERT_SLOTS && d->ops[d->op] == CALALERT_SET)
        {
          d->plan.slots[d->op].flags |= CALALERT_PENDING;
        }
      else if (d->op < CALALERT_SLOTS &&
               (err == NULL ||
                err->code != PNUT_ALARMS_ERROR_CODE_NOT_FOUND))
        {
          d->unclean = true;
        }
    }

  if (d->op == CALALERT_SLOTS)
    {
      d->unclean  = status != PNUT_STATUS_OK;   /* Tried again next run */
      d->clear_all = false;
      d->op = 0;
    }
  else
    {
      d->ops[d->op] = CALALERT_KEEP;
      d->op++;
    }

  calapp_sync_step(d);
}

static void calapp_sync_step(FAR struct calapp_s *d)
{
  FAR const pnut_calendar_event_t *ev;
  pnut_alarms_id_request_t in;
  int ret = 0;

  if (!d->alarms_open)
    {
      return;                     /* Once connected */
    }

  /* All removed first, when Time may hold others (op CALALERT_SLOTS); not
   * once the app is going, as it may not stay to set them again: they are
   * set over those Time holds, and all removed at the next start
   */

  if (d->clear_all && d->op == 0 && (d->leaving || d->ending))
    {
      pnut_log(&d->module, PNUT_LOG_INFO, "leaving: all removed next start");
      d->unclean   = true;
      d->clear_all = false;
    }
  else if (d->clear_all && d->op == 0)
    {
      d->op = CALALERT_SLOTS;
      memset(&in, 0, sizeof(in));
      ret = pnut_alarms_cancel(&d->alarms, &in, CALAPP_TIMEOUT,
                               calapp_synced, d);
      if (ret >= 0)
        {
          return;
        }

      d->unclean   = true;            /* Tried again next start */
      d->clear_all = false;
      d->op = 0;
    }

  while (d->op < CALALERT_SLOTS && d->ops[d->op] == CALALERT_KEEP)
    {
      d->op++;
    }

  if (d->op < CALALERT_SLOTS)
    {
      if (d->ops[d->op] == CALALERT_SET)
        {
          ev = calstore_find(&d->store, d->plan.slots[d->op].event);
          calalert_alarm(&d->plan.slots[d->op], d->op,
                         ev != NULL ? calapp_title(ev) : "", &d->tz,
                         &d->alarm);
          ret = pnut_alarms_set(&d->alarms, &d->alarm, CALAPP_TIMEOUT,
                                calapp_synced, d);
        }
      else
        {
          memset(&in, 0, sizeof(in));
          in.id = d->op + 1;
          ret = pnut_alarms_cancel(&d->alarms, &in, CALAPP_TIMEOUT,
                                   calapp_synced, d);
        }

      if (ret >= 0)
        {
          return;
        }

      /* Neither it nor the others are asked: the next sync sets them,
       * the next start removes what Time may hold
       */

      pnut_log(&d->module, PNUT_LOG_WARNING, "alarms not asked: %d", ret);

      for (; d->op < CALALERT_SLOTS; d->op++)
        {
          if (d->ops[d->op] == CALALERT_SET)
            {
              d->plan.slots[d->op].flags |= CALALERT_PENDING;
            }
          else if (d->ops[d->op] == CALALERT_CANCEL)
            {
              d->unclean = true;
            }

          d->ops[d->op] = CALALERT_KEEP;
        }
    }

  /* Done: the plan as Time has it now */

  d->syncing = false;
  d->plan.unsynced = d->unclean;
  ret = calalert_save(d->plan_path, &d->plan);
  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "plan not kept: %d", ret);
    }

  if (d->sync_again)
    {
      d->sync_again = false;
      calapp_sync(d);
    }

  /* Asked to stop, it may now (calapp_finish) */

  if (d->ending && !d->syncing)
    {
      pnut_module_finished(&d->module);
    }
}

static void calapp_alarms_state(FAR struct pnut_alarms_client_s *client,
                                bool connected, FAR void *arg)
{
  FAR struct calapp_s *d = arg;

  d->alarms_open = connected;
  if (connected && d->syncing)
    {
      calapp_sync_step(d);
    }
}

static int calapp_start(FAR struct pnut_module_s *module,
                        FAR struct pnut_loop_s *loop)
{
  FAR struct calapp_s *d = (FAR struct calapp_s *)module;
  int ret;

  /* The events and the plan, read before anything is shown */

  ret = calstore_init(&d->store, d->path);
  if (ret >= 0)
    {
      ret = calstore_load(&d->store);
    }

  d->loaded = ret >= 0;
  if (!d->loaded)
    {
      pnut_log(&d->module, PNUT_LOG_ERROR, "events not read: %d", ret);
    }

  ret = calalert_load(d->plan_path, &d->plan);
  if (ret < 0 || d->plan.unsynced)
    {
      d->clear_all = true;
      calalert_touch(&d->plan, 0);
    }

  if (pnut_time_change_subscribe(loop, calapp_timed, d, &d->time) >= 0)
    {
      d->time_open = true;
    }

  if (pnut_timer_start(loop, CALAPP_ZONE_WAIT, 0, calapp_zone_waited, d,
                       &d->zone_wait) < 0)
    {
      d->zoned = true;
    }

  if (pnut_alarms_connect(loop, CALAPP_ALARMS, calapp_alarms_state, d,
                          &d->alarms) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "no alarms");
    }

  ret = pnut_ui_connect(loop, CALAPP_UI, calapp_ui_state, d, &d->ui);
  if (ret < 0)
    {
      return ret;
    }

  pnut_module_ready(module);
  return 0;
}

static void calapp_stop(FAR struct pnut_module_s *module,
                        FAR struct pnut_loop_s *loop)
{
  FAR struct calapp_s *d = (FAR struct calapp_s *)module;

  if (d->time_open)
    {
      pnut_time_change_unsubscribe(&d->time);
      d->time_open = false;
    }

  if (d->zone_wait != NULL)
    {
      pnut_timer_cancel(loop, d->zone_wait);
      d->zone_wait = NULL;
    }

  pnut_ui_disconnect(&d->ui);
  pnut_alarms_disconnect(&d->alarms);
  calstore_free(&d->store);
}

/* Asked to stop (it left, the system UI ended it or went, a SIGTERM): a
 * sync running is finished first, as a reminder not handed to Time is
 * missing until the app is opened again; for the loop's finish time at
 * most (CONFIG_PNUT_LIB_FINISH, 2 s, under the 3 s the system UI gives
 * its task to exit: RFC 0037).  Cut short, its plan stays unsynced, all
 * handed again at the next start.
 */

static int calapp_finish(FAR struct pnut_module_s *module,
                         FAR struct pnut_loop_s *loop)
{
  FAR struct calapp_s *d = (FAR struct calapp_s *)module;

  d->ending = true;
  if (!d->syncing)
    {
      return 0;
    }

  pnut_log(&d->module, PNUT_LOG_INFO, "stopping once its alarms are set");
  return -EINPROGRESS;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void calapp_init(FAR struct calapp_s *d)
{
  memset(d, 0, sizeof(*d));
  d->module.name   = "calendar-app";
  d->module.start  = calapp_start;
  d->module.stop   = calapp_stop;
  d->module.finish = calapp_finish;
  d->path          = CALSTORE_PATH;
  d->plan_path     = CALALERT_PATH;
  d->view          = CALAPP_DAY;
  pnut_tz_parse("UTC0", &d->tz);
}

time_t calapp_now(FAR struct calapp_s *d)
{
  return d->now != NULL ? d->now() : time(NULL);
}

bool calapp_occurrence(FAR struct calapp_s *d, uint64_t id, uint32_t date,
                       FAR struct calrepeat_occ_s *occ)
{
  FAR const pnut_calendar_event_t *ev = calstore_find(&d->store, id);

  return ev != NULL && calrepeat_on(ev, &d->tz, date, occ);
}

/* The header's views (Cat-List-View): Day and Month, the one shown
 * marked; no icon of the system's set tells them apart yet
 */

void calapp_views(FAR pnut_ui_show_request_t *in, uint8_t view)
{
  FAR pnut_ui_view_t *v = in->views.views;

  in->has_views = true;
  memset(&in->views, 0, sizeof(in->views));
  in->views.views_count = CALAPP_VIEWS;
  v[0].id = CALAPP_DAY;
  strlcpy(v[0].label, _("Day"), sizeof(v[0].label));
  v[1].id = CALAPP_MONTH;
  strlcpy(v[1].label, _("Month"), sizeof(v[1].label));
  in->views.view = view;
}

void calapp_send(FAR struct calapp_s *d)
{
  int ret = pnut_ui_show(&d->ui, &d->show, CALAPP_TIMEOUT, calapp_done, d);

  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "show: %d", ret);
    }
}

void calapp_send_update(FAR struct calapp_s *d)
{
  int ret = pnut_ui_update(&d->ui, &d->update, CALAPP_TIMEOUT, calapp_done,
                           d);

  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "update: %d", ret);
    }
}

/* A save or a delete that could not be: why, on a sheet */

void calapp_failed(FAR struct calapp_s *d, int ret)
{
  if (ret == -ENOSPC)
    {
      calapp_build_confirm(d, CALAPP_ASK_FAILED, _("The calendar is full"),
                           _("It holds 300 events. Delete some to make "
                             "room."), _("OK"));
    }
  else if (ret == -EINVAL)
    {
      calapp_build_confirm(d, CALAPP_ASK_FAILED, _("Not saved"),
                           _("It would end before it starts, or have no "
                             "day left."), _("OK"));
    }
  else
    {
      calapp_build_confirm(d, CALAPP_ASK_FAILED, _("Not saved"),
                           _("This phone\xe2\x80\x99s storage could not be "
                             "written."), _("OK"));
    }

  calapp_send(d);
}

void calapp_build_day(FAR struct calapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  char date[32];
  uint16_t next;
  size_t n;
  uint16_t i;

  n = d->loaded ? calrepeat_day(calstore_at(&d->store, 0),
                                calstore_count(&d->store), &d->tz, d->day,
                                d->occs, CALAPP_DAY_MAX) : 0;
  d->nocc = n < CALAPP_DAY_MAX ? (uint16_t)n : CALAPP_DAY_MAX;

  memset(in, 0, sizeof(*in));
  in->screen = CALAPP_DAY;
  calapp_date(d->day, date, sizeof(date));
  strlcpy(in->title, date, sizeof(in->title));
  calapp_day_options(in);
  calapp_views(in, CALAPP_DAY);
  d->screen = CALAPP_DAY;

  if (d->nocc == 0)
    {
      in->which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
      strlcpy(in->middle, _("New"), sizeof(in->middle));
      snprintf(in->content.empty.heading, sizeof(in->content.empty.heading),
               _("Nothing on %s"), date);
      strlcpy(in->content.empty.text, _("New adds an event."),
              sizeof(in->content.empty.text));
      strlcpy(in->content.empty.icon, "calendar",
              sizeof(in->content.empty.icon));
      return;
    }

  next = calapp_next(d);
  in->which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  in->content.list.count = d->nocc;
  for (i = 0; i < d->nocc && i < CALAPP_ROWS; i++)
    {
      calapp_row(d, &in->content.list.rows[i], i, next);
    }

  in->content.list.rows_count = i;
  if (d->focus >= 1 && d->focus <= i)
    {
      in->focus = d->focus;
    }
}

void calapp_show_day(FAR struct calapp_s *d, uint32_t day, uint64_t focus)
{
  uint16_t i;

  d->asking = 0;
  if (!dates_valid(day))
    {
      day = calapp_today(d);
    }

  if (d->view == CALAPP_MONTH && d->loaded)
    {
      calapp_show_month(d, day);
      return;
    }

  if (day != d->day)
    {
      d->focus = 0;
    }

  d->day = day;
  if (!d->loaded)
    {
      calapp_unreadable(d);
      return;
    }

  calapp_build_day(d);
  for (i = 0; focus != 0 && i < d->nocc; i++)
    {
      if (d->occs[i].id == focus)
        {
          d->focus = i + 1;

          /* Focused among the rows sent only: the List takes no other */

          if (d->show.which_content == PNUT_UI_SHOW_REQUEST_LIST_TAG &&
              i < d->show.content.list.rows_count)
            {
              d->show.focus = i + 1;
            }

          break;
        }
    }

  calapp_send(d);
  calapp_place(d);
}

void calapp_build_event(FAR struct calapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR const pnut_calendar_event_t *ev = calstore_find(&d->store, d->occ.id);
  FAR pnut_ui_item_t *item;
  char text[96];

  memset(in, 0, sizeof(*in));
  in->screen = CALAPP_EVENT;
  if (ev == NULL)
    {
      return;
    }

  calapp_cut(calapp_title(ev), in->title, sizeof(in->title));
  strlcpy(in->middle, _("Edit"), sizeof(in->middle));
  in->options_count = 2;
  in->options[0].id = CALAPP_OPT_EDIT;
  strlcpy(in->options[0].label, _("Edit"), sizeof(in->options[0].label));
  in->options[1].id = CALAPP_OPT_DELETE;
  strlcpy(in->options[1].label, _("Delete"),
          sizeof(in->options[1].label));
  strlcpy(in->options[1].letter, "x", sizeof(in->options[1].letter));
  in->which_content = PNUT_UI_SHOW_REQUEST_DETAIL_TAG;

  /* Every item takes the focus, so that the middle softkey edits from
   * any of them (C4: Edit, until People comes)
   */

  item = &in->content.detail.items[in->content.detail.items_count++];
  item->id = 1;
  strlcpy(item->label, _("When"), sizeof(item->label));
  item->which_value = PNUT_UI_ITEM_TEXT_TAG;
  calapp_when(&d->tz, ev, &d->occ, text, sizeof(text));
  strlcpy(item->value.text, text, sizeof(item->value.text));

  if (ev->place[0] != '\0')
    {
      item = &in->content.detail.items[in->content.detail.items_count++];
      item->id = 2;
      strlcpy(item->label, _("Where"), sizeof(item->label));
      item->which_value = PNUT_UI_ITEM_TEXT_TAG;
      strlcpy(item->value.text, ev->place, sizeof(item->value.text));
    }

  item = &in->content.detail.items[in->content.detail.items_count++];
  item->id = 3;
  strlcpy(item->label, _("Calendar"), sizeof(item->label));
  item->which_value = PNUT_UI_ITEM_TEXT_TAG;
  strlcpy(item->value.text, _("On this phone"), sizeof(item->value.text));

  item = &in->content.detail.items[in->content.detail.items_count++];
  item->id = 4;
  strlcpy(item->label, _("Repeat"), sizeof(item->label));
  item->which_value = PNUT_UI_ITEM_TEXT_TAG;
  calapp_repeat(ev, ev->repeat, &d->tz, true, item->value.text,
                sizeof(item->value.text));

  item = &in->content.detail.items[in->content.detail.items_count++];
  item->id = 5;
  strlcpy(item->label, _("Reminder"), sizeof(item->label));
  item->which_value = PNUT_UI_ITEM_TEXT_TAG;
  calapp_reminder(ev->has_reminder, ev->reminder, ev->all_day,
                  item->value.text, sizeof(item->value.text));
  d->screen = CALAPP_EVENT;
}

void calapp_show_event(FAR struct calapp_s *d)
{
  d->asking = 0;
  calapp_build_event(d);
  if (d->screen != CALAPP_EVENT)
    {
      calapp_show_day(d, d->day, 0);
      return;
    }

  calapp_send(d);
  calapp_place(d);
}

void calapp_build_remind(FAR struct calapp_s *d, time_t now)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR const pnut_calendar_event_t *ev;
  FAR pnut_ui_item_t *item;
  struct calrepeat_occ_s occ;
  char text[96];

  memset(in, 0, sizeof(*in));
  in->screen = CALAPP_REMIND;
  ev = calstore_find(&d->store, d->remind.event);
  if (ev == NULL || !calrepeat_on(ev, &d->tz, d->remind.date, &occ))
    {
      return;
    }

  strlcpy(in->title, _("Reminder"), sizeof(in->title));
  strlcpy(in->middle, _("Open"), sizeof(in->middle));
  in->options_count = 2;
  in->options[0].id = CALAPP_OPT_SNOOZE;
  strlcpy(in->options[0].label, _("Snooze 10 min"),
          sizeof(in->options[0].label));
  strlcpy(in->options[0].letter, "z", sizeof(in->options[0].letter));
  in->options[1].id = CALAPP_OPT_DISMISS;
  strlcpy(in->options[1].label, _("Dismiss"),
          sizeof(in->options[1].label));
  in->which_content = PNUT_UI_SHOW_REQUEST_DETAIL_TAG;

  /* C9: how soon over the title; when, today's time alone; where */

  d->remind.start = occ.start;
  item = &in->content.detail.items[in->content.detail.items_count++];
  item->id = 1;
  calapp_soon(&d->tz, now, &d->remind, item->label, sizeof(item->label));
  item->which_value = PNUT_UI_ITEM_TEXT_TAG;
  strlcpy(item->value.text, calapp_title(ev), sizeof(item->value.text));

  item = &in->content.detail.items[in->content.detail.items_count++];
  item->id = 2;
  strlcpy(item->label, _("When"), sizeof(item->label));
  item->which_value = PNUT_UI_ITEM_TEXT_TAG;
  if (!occ.all_day && calapp_local_date(&d->tz, occ.start) ==
                      calapp_local_date(&d->tz, now))
    {
      calapp_span(&d->tz, ev, &occ, occ.date, text, sizeof(text));
    }
  else
    {
      calapp_when(&d->tz, ev, &occ, text, sizeof(text));
    }

  strlcpy(item->value.text, text, sizeof(item->value.text));
  if (ev->place[0] != '\0')
    {
      item = &in->content.detail.items[in->content.detail.items_count++];
      item->id = 3;
      strlcpy(item->label, _("Where"), sizeof(item->label));
      item->which_value = PNUT_UI_ITEM_TEXT_TAG;
      strlcpy(item->value.text, ev->place, sizeof(item->value.text));
    }

  d->screen = CALAPP_REMIND;
}

void calapp_build_confirm(FAR struct calapp_s *d, uint8_t asking,
                          FAR const char *question, FAR const char *detail,
                          FAR const char *confirm)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  d->asking = asking;
  memset(in, 0, sizeof(*in));
  in->screen = CALAPP_SHEET;
  in->sheet = true;
  in->which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  strlcpy(in->content.confirm.question, question,
          sizeof(in->content.confirm.question));
  strlcpy(in->content.confirm.detail, detail,
          sizeof(in->content.confirm.detail));
  strlcpy(in->content.confirm.confirm, confirm,
          sizeof(in->content.confirm.confirm));
}

void calapp_build_choice(FAR struct calapp_s *d, uint8_t asking)
{
  static const int32_t timed[] =
  {
    0, -300, -600, -900, -1800, -3600, -86400
  };

  static const int32_t all_day[] =
  {
    9 * 3600, -6 * 3600
  };

  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_choice_t *c = &in->content.choice;
  FAR pnut_ui_choice_item_t *item;
  FAR const pnut_calendar_event_t *ev;
  FAR const int32_t *list;
  char what[CALAPP_TEXT];
  char text[CALAPP_TEXT * 2];
  char date[32];
  int count;
  int i;

  d->asking = asking;
  memset(in, 0, sizeof(*in));
  in->screen = CALAPP_SHEET;
  in->sheet = true;
  in->which_content = PNUT_UI_SHOW_REQUEST_CHOICE_TAG;

  switch (asking)
    {
      case CALAPP_ASK_REPEAT:
        strlcpy(in->title, _("Repeat"), sizeof(in->title));
        for (i = PNUT_CALENDAR_EVENT_REPEAT_NEVER;
             i <= PNUT_CALENDAR_EVENT_REPEAT_YEARLY; i++)
          {
            item = &c->items[c->items_count++];
            item->id = i + 1;
            calapp_repeat(&d->edit, i, &d->tz, false, item->title,
                          sizeof(item->title));
          }

        c->chosen = d->edit.repeat + 1;
        break;

      case CALAPP_ASK_REMIND:
        strlcpy(in->title, _("Reminder"), sizeof(in->title));
        list  = d->edit.all_day ? all_day : timed;
        count = d->edit.all_day ? 2 : 7;
        item = &c->items[c->items_count++];
        item->id = 1;
        calapp_reminder(false, 0, false, item->title, sizeof(item->title));
        if (!d->edit.has_reminder)
          {
            c->chosen = 1;
          }

        for (i = 0; i < count; i++)
          {
            item = &c->items[c->items_count++];
            item->id = i + 2;
            calapp_reminder(true, list[i], d->edit.all_day, item->title,
                            sizeof(item->title));
            if (d->edit.has_reminder && d->edit.reminder == list[i])
              {
                c->chosen = item->id;
              }
          }

        break;

      default:

        /* Which ones (C14): to delete, three, "Only this one" first; to
         * change, two (choice 3b)
         */

        calapp_date(d->occ.date, date, sizeof(date));
        strlcpy(in->title, asking == CALAPP_ASK_WHICH_DEL ?
                _("Delete a repeating event") :
                _("Change a repeating event"), sizeof(in->title));
        if (asking == CALAPP_ASK_WHICH_DEL)
          {
            item = &c->items[c->items_count++];
            item->id = CALAPP_SCOPE_ONE;
            strlcpy(item->title, _("Only this one"), sizeof(item->title));
            strlcpy(item->detail, date, sizeof(item->detail));
          }

        item = &c->items[c->items_count++];
        item->id = CALAPP_SCOPE_FOLLOWING;
        strlcpy(item->title, _("This and following"), sizeof(item->title));
        snprintf(item->detail, sizeof(item->detail), _("from %s on"), date);

        item = &c->items[c->items_count++];
        item->id = CALAPP_SCOPE_ALL;
        strlcpy(item->title, _("All of them"), sizeof(item->title));
        ev = calstore_find(&d->store, d->occ.id);
        ev = ev != NULL ? ev : &d->edit;
        calapp_repeat(ev, ev->repeat, &d->tz, false, what, sizeof(what));
        snprintf(text, sizeof(text), C_("all-of-them", "%s, past ones too"),
                 what);
        calapp_cut(text, item->detail, sizeof(item->detail));
        break;
    }
}

void calapp_build_date(FAR struct calapp_s *d, uint8_t asking,
                       FAR const char *title, uint32_t date)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  d->asking = asking;
  memset(in, 0, sizeof(*in));
  in->screen = CALAPP_SHEET;
  in->sheet = true;
  strlcpy(in->title, title, sizeof(in->title));
  in->which_content = PNUT_UI_SHOW_REQUEST_DATE_TAG;
  in->content.date.has_day = true;
  in->content.date.day.year  = DATES_YEAR(date);
  in->content.date.day.month = DATES_MONTH(date);
  in->content.date.day.day   = DATES_DAY(date);
}

void calapp_build_time(FAR struct calapp_s *d, uint8_t asking,
                       FAR const char *title, uint32_t minutes)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  d->asking = asking;
  memset(in, 0, sizeof(*in));
  in->screen = CALAPP_SHEET;
  in->sheet = true;
  strlcpy(in->title, title, sizeof(in->title));
  in->which_content = PNUT_UI_SHOW_REQUEST_TIME_TAG;
  in->content.time.minutes = minutes;
}

void calapp_sync(FAR struct calapp_s *d)
{
  size_t n;
  int ret;
  int j;

  if (!d->loaded || !d->zoned)
    {
      return;
    }

  if (d->syncing)
    {
      d->sync_again = true;
      return;
    }

  n = calalert_want(&d->plan, calstore_at(&d->store, 0),
                    calstore_count(&d->store), &d->tz, calapp_now(d),
                    d->want);
  calalert_assign(&d->plan, d->want, n, calapp_now(d), &d->next, d->ops);
  for (j = 0; j < CALALERT_SLOTS && !d->clear_all; j++)
    {
      if (d->ops[j] != CALALERT_KEEP)
        {
          break;
        }
    }

  d->plan = d->next;
  if (j == CALALERT_SLOTS)
    {
      return;                     /* Time has them all */
    }

  /* Written as it begins, unsynced: a sync cut short is done again whole
   * at the next start
   */

  d->plan.unsynced = true;
  ret = calalert_save(d->plan_path, &d->plan);
  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "plan not kept: %d", ret);
    }

  d->syncing = true;
  d->op = 0;
  calapp_sync_step(d);
}
