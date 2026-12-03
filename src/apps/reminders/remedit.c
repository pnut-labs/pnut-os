/****************************************************************************
 * pnut-os/src/apps/reminders/remedit.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Reminders' forms: a reminder (R3, Rem-Edit): Title, Due, Repeat,
 * Priority, List, the Due row opening the Date sheet, then a Choice of no
 * time (it alerts at 09:00) or a time, then the Time sheet; quick add
 * (R5, Rem-Add): one line, read (remparse.c, choice 2a) as it is
 * committed, what was understood under it, Add in Options; a list's name
 * (New list, Rename).  Save, or Add, comes first in Options; Back with
 * changes asks "Discard your changes?" (Calendar's rule, reminders.md's
 * missing designs).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <pnut/daynames.h>
#include <pnut/log.h>

#include "dates.h"
#include "remapp.h"
#include "remparse.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The Repeat Choice's items: a repeat's value + 1, or the reminder's own
 * every n
 */

#define REMEDIT_REPEAT_SAME  6

/* The List Choice holds 12 (ui.proto's UiChoice) */

#define REMEDIT_LISTS \
  (sizeof(((FAR pnut_ui_choice_t *)0)->items) / \
   sizeof(((FAR pnut_ui_choice_t *)0)->items[0]))

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool remedit_is_form(uint8_t screen)
{
  return screen == REMAPP_EDIT || screen == REMAPP_ADD ||
         screen == REMAPP_NAME;
}

/* The day a repeat is named by: its due date, or today */

static uint32_t remedit_base(FAR struct remapp_s *d)
{
  return d->edit.due_date != 0 ? d->edit.due_date : remapp_today(d);
}

/* A repeat's name, as the Choice and the Repeat row say it */

static FAR char *remedit_repeat_name(FAR struct remapp_s *d, int repeat,
                                     FAR char *buf, size_t size)
{
  uint32_t base = remedit_base(d);
  char day[24];

  switch (repeat)
    {
      case PNUT_REMINDER_REPEAT_DAILY:
        strlcpy(buf, _("Every day"), size);
        break;

      case PNUT_REMINDER_REPEAT_WEEKLY:
        snprintf(buf, size, _("Every week on %s"),
                 pnut_weekday_name(dates_wday(dates_days(base)),
                                   PNUT_DAYNAME_SHORT));
        break;

      case PNUT_REMINDER_REPEAT_MONTHLY:
        snprintf(buf, size, _("Every month on day %d"), DATES_DAY(base));
        break;

      case PNUT_REMINDER_REPEAT_YEARLY:
        snprintf(day, sizeof(day), C_("day-month", "%d %s"),
                 DATES_DAY(base),
                 pnut_month_name(DATES_MONTH(base) - 1,
                                 PNUT_DAYNAME_SHORT));
        snprintf(buf, size, _("Every year on %s"), day);
        break;

      default:
        strlcpy(buf, _("Never"), size);
        break;
    }

  return buf;
}

/* The Repeat row's text: the Choice's name, or its every n, capitalised */

static FAR char *remedit_repeat_row(FAR struct remapp_s *d, FAR char *buf,
                                    size_t size)
{
  if (d->edit.interval > 1 &&
      d->edit.repeat != PNUT_REMINDER_REPEAT_NEVER)
    {
      remapp_repeat(&d->edit, d->edit.repeat, buf, size);
      if (buf[0] >= 'a' && buf[0] <= 'z')
        {
          buf[0] -= 'a' - 'A';
        }

      return buf;
    }

  return remedit_repeat_name(d, d->edit.repeat, buf, size);
}

/* A form's row as it stands */

static void remedit_row(FAR struct remapp_s *d, uint32_t id,
                        FAR pnut_ui_form_row_t *row)
{
  FAR const char *name;
  char text[REMAPP_TEXT];

  memset(row, 0, sizeof(*row));
  row->id = id;
  row->kind = PNUT_UI_FORM_ROW_KIND_CHOICE;
  row->which_value = PNUT_UI_FORM_ROW_TEXT_TAG;
  switch (id)
    {
      case REMAPP_ROW_TITLE:
        if (d->screen != REMAPP_ADD)
          {
            row->kind = PNUT_UI_FORM_ROW_KIND_TEXT;
          }

        strlcpy(row->label, _("Title"), sizeof(row->label));
        remapp_cut(d->edit.title, row->value.text,
                   sizeof(row->value.text));
        break;

      case REMAPP_ROW_DUE:
        strlcpy(row->label, _("Due"), sizeof(row->label));
        remapp_due_row(d, &d->edit, row->value.text,
                       sizeof(row->value.text));
        break;

      case REMAPP_ROW_REPEAT:
        strlcpy(row->label, _("Repeat"), sizeof(row->label));
        remedit_repeat_row(d, row->value.text, sizeof(row->value.text));
        break;

      case REMAPP_ROW_PRIORITY:
        strlcpy(row->label, d->screen == REMAPP_ADD &&
                (d->read & REMPARSE_PRIORITY) != 0 ?
                _("Priority \xc2\xb7 from \xe2\x80\x9c!\xe2\x80\x9d") :
                _("Priority"), sizeof(row->label));
        strlcpy(row->value.text, remapp_priority(d->edit.priority),
                sizeof(row->value.text));
        break;

      case REMAPP_ROW_LIST:
        strlcpy(row->label, _("List"), sizeof(row->label));
        name = remapp_list_name(d, d->edit.list);
        if (d->screen == REMAPP_ADD)
          {
            snprintf(text, sizeof(text), _("%s \xc2\xb7 change in Options"),
                     name);
            name = text;
          }

        remapp_cut(name, row->value.text, sizeof(row->value.text));
        break;

      case REMAPP_ROW_LINE:
        /* No label: the box the whole row wide, as R5 draws it (its
         * line over the box, "Type it the way you'd say it", waits for a
         * Form row with its label above)
         */

        row->kind = PNUT_UI_FORM_ROW_KIND_TEXT;
        strlcpy(row->value.text, d->line, sizeof(row->value.text));
        break;

      default:
        row->kind = PNUT_UI_FORM_ROW_KIND_TEXT;
        strlcpy(row->label, _("Name"), sizeof(row->label));
        strlcpy(row->value.text, d->name, sizeof(row->value.text));
        break;
    }
}

/* A row of the form shown, replaced */

static void remedit_update(FAR struct remapp_s *d, uint32_t id)
{
  memset(&d->update, 0, sizeof(d->update));
  d->update.screen = d->screen;
  d->update.which_change = PNUT_UI_UPDATE_REQUEST_FORM_ROW_TAG;
  remedit_row(d, id, &d->update.change.form_row);
  remapp_send_update(d);
}

static void remedit_option(FAR pnut_ui_show_request_t *in, uint32_t id,
                           FAR const char *label, FAR const char *letter)
{
  FAR pnut_ui_option_t *o = &in->options[in->options_count++];

  o->id = id;
  strlcpy(o->label, label, sizeof(o->label));
  strlcpy(o->letter, letter, sizeof(o->letter));
}

static void remedit_form(FAR struct remapp_s *d, FAR const uint32_t *ids,
                         int n)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  int i;

  in->which_content = PNUT_UI_SHOW_REQUEST_FORM_TAG;
  for (i = 0; i < n; i++)
    {
      remedit_row(d, ids[i], &in->content.form.rows[i]);
    }

  in->content.form.rows_count = n;
}

static void remedit_choice_item(FAR pnut_ui_choice_t *c, uint32_t id,
                                FAR const char *title,
                                FAR const char *detail)
{
  FAR pnut_ui_choice_item_t *item = &c->items[c->items_count++];

  item->id = id;
  remapp_cut(title, item->title, sizeof(item->title));
  remapp_cut(detail, item->detail, sizeof(item->detail));
}

/* Back to the screen the form came from, the reminder focused */

static void remedit_saved(FAR struct remapp_s *d, uint64_t id)
{
  d->focus = (uint32_t)id;
  d->screen = 0;
  remapp_sync(d);
  remapp_back_from_edit(d);
}

/* Whether the form moved the reminder's due: its day, or its time */

static bool remedit_due_moved(FAR const pnut_reminder_t *r,
                              FAR const pnut_reminder_t *was)
{
  return r->due_date != was->due_date ||
         r->has_due_time != was->has_due_time ||
         (r->has_due_time && r->due_time != was->due_time);
}

/* Save (R3), or Add (R5): a title first.  A snooze is the reminder's as
 * it stands (one made while the form was open kept), and ends with a due
 * moved, which alerts anew.
 */

static void remedit_save(FAR struct remapp_s *d)
{
  FAR const pnut_reminder_t *now;
  pnut_reminder_t r = d->edit;
  int ret;

  if (r.title[0] == '\0')
    {
      remapp_say(d, _("A reminder needs a title"),
                 d->screen == REMAPP_ADD ?
                 _("Type it in the line at the top.") :
                 _("Type one in the Title row."));
      return;
    }

  now = r.id != 0 ? remstore_find(&d->store, r.id) : NULL;
  r.snoozed = now != NULL ? now->snoozed : 0;
  if (remedit_due_moved(&r, &d->orig))
    {
      r.snoozed = 0;
    }

  ret = remstore_save(&d->store, &r);
  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "save: %d", ret);
      remapp_failed(d, ret);
      return;
    }

  remedit_saved(d, r.id);
}

/* A list's name saved: made or renamed, then the lists written */

static void remedit_save_name(FAR struct remapp_s *d)
{
  char detail[sizeof(((FAR pnut_ui_confirm_t *)0)->detail)];
  uint32_t id = d->naming;
  int ret;

  ret = id == 0 ? remlists_add(&d->lists, d->name, &id) :
        remlists_rename(&d->lists, id, d->name);
  if (ret == OK)
    {
      ret = remlists_save(&d->lists, d->lists_path);
    }

  switch (ret)
    {
      case OK:
        d->screen = 0;
        remapp_show_lists(d, id);
        break;

      case -EEXIST:
        snprintf(detail, sizeof(detail),
                 _("A list named %s is already here."), d->name);
        remapp_say(d, _("Name taken"), detail);
        break;

      case -ENOSPC:
        remapp_say(d, _("Lists are full"),
                   _("The phone keeps 16 lists, Inbox among them."));
        break;

      case -EINVAL:
        remapp_say(d, _("A list needs a name"),
                   _("Type one in the Name row."));
        break;

      default:
        pnut_log(&d->module, PNUT_LOG_WARNING, "lists: %d", ret);
        remapp_failed(d, ret);
        break;
    }
}

/* Quick add's line read: what was understood, the rows under it said
 * anew.  The list stays as chosen.
 */

static void remedit_read(FAR struct remapp_s *d)
{
  struct remparse_now_s now;
  pnut_reminder_t r;
  int ret;

  memset(&now, 0, sizeof(now));
  now.today = remapp_today(d);
  now.minute = (uint16_t)remapp_minute(d);
  now.month_first = d->month_first;
  memset(&r, 0, sizeof(r));
  r.list = d->edit.list;
  ret = remparse(d->line, &now, &r);
  d->read = ret > 0 ? (uint8_t)ret : 0;
  if (ret == -ENODATA)
    {
      r.title[0] = '\0';
    }

  strlcpy(d->edit.title, r.title, sizeof(d->edit.title));
  d->edit.due_date     = r.due_date;
  d->edit.has_due_time = r.has_due_time;
  d->edit.due_time     = r.due_time;
  d->edit.priority     = r.priority;
  if (d->edit.due_date == 0)
    {
      d->edit.repeat   = PNUT_REMINDER_REPEAT_NEVER;
      d->edit.interval = 0;
    }
}

/* A sheet over the form, built and sent */

static void remedit_sheet(FAR struct remapp_s *d, uint8_t asking)
{
  d->beneath = d->screen;
  switch (asking)
    {
      case REMAPP_ASK_DATE:
        remapp_build_date(d, d->edit.due_date != 0 ? d->edit.due_date :
                          remapp_today(d));
        break;

      case REMAPP_ASK_TIME:
        remapp_build_time(d, d->edit.has_due_time ? d->edit.due_time :
                          REMALERT_NO_TIME);
        break;

      default:
        remapp_build_choice(d, asking);
        break;
    }

  remapp_send(d);
}

/* A sheet's answer: the form's rows changed by it */

static void remedit_answer(FAR struct remapp_s *d,
                           FAR const pnut_ui_input_t *in)
{
  uint8_t asking = d->asking;
  uint32_t list;

  d->asking = 0;
  if (in->action == PNUT_UI_INPUT_ACTION_CANCELLED)
    {
      return;
    }

  switch (asking)
    {
      case REMAPP_ASK_DATE:
        if (in->action == PNUT_UI_INPUT_ACTION_DATE_CHOSEN &&
            in->which_value == PNUT_UI_INPUT_DAY_TAG)
          {
            d->edit_date = dates_make(in->value.day.year,
                                      in->value.day.month,
                                      in->value.day.day);
            if (d->edit_date != 0)
              {
                remedit_sheet(d, REMAPP_ASK_TIME_KIND);
              }
          }

        return;

      case REMAPP_ASK_TIME_KIND:
        if (in->row == REMAPP_KIND_TIME)
          {
            remedit_sheet(d, REMAPP_ASK_TIME);
            return;
          }

        d->edit.due_date = d->edit_date;
        d->edit.has_due_time = false;
        d->edit.due_time = 0;
        break;

      case REMAPP_ASK_TIME:
        if (in->which_value != PNUT_UI_INPUT_MINUTES_TAG ||
            in->value.minutes >= 24 * 60)
          {
            return;
          }

        d->edit.due_date = d->edit_date;
        d->edit.has_due_time = true;
        d->edit.due_time = in->value.minutes;
        break;

      case REMAPP_ASK_REPEAT:
        if (in->row == 0 || in->row > REMEDIT_REPEAT_SAME)
          {
            return;
          }

        if (in->row != REMEDIT_REPEAT_SAME)
          {
            d->edit.repeat = in->row - 1;
            d->edit.interval = 0;
          }

        if (d->edit.repeat != PNUT_REMINDER_REPEAT_NEVER &&
            d->edit.due_date == 0)
          {
            d->edit.due_date = remapp_today(d);   /* A repeat needs one */
          }

        break;

      case REMAPP_ASK_PRIORITY:
        d->edit.priority = in->row == REMAPP_PRIO_HIGH ? REMSTORE_HIGH :
                           in->row == REMAPP_PRIO_LOW ? REMSTORE_LOW : 0;
        d->read &= ~REMPARSE_PRIORITY;
        remedit_update(d, REMAPP_ROW_PRIORITY);
        return;

      case REMAPP_ASK_LIST:
        list = in->row;
        if (remlists_find(&d->lists, list) != NULL)
          {
            d->edit.list = list;
            remedit_update(d, REMAPP_ROW_LIST);
          }

        return;

      default:
        return;
    }

  /* The day, a time or a repeat: Due, and Repeat (named by the day) */

  remedit_update(d, REMAPP_ROW_DUE);
  if (d->screen == REMAPP_EDIT)
    {
      remedit_update(d, REMAPP_ROW_REPEAT);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* The form (R3): Save first, No due date, Delete for one kept */

void remapp_build_edit(FAR struct remapp_s *d)
{
  static const uint32_t ids[] =
  {
    REMAPP_ROW_TITLE, REMAPP_ROW_DUE, REMAPP_ROW_REPEAT,
    REMAPP_ROW_PRIORITY, REMAPP_ROW_LIST
  };

  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = REMAPP_EDIT;
  strlcpy(in->title, d->edit.id == 0 ? _("New reminder") : _("Reminder"),
          sizeof(in->title));
  remedit_option(in, REMAPP_OPT_SAVE, _("Save"), "");
  if (d->edit.due_date != 0)
    {
      remedit_option(in, REMAPP_OPT_NO_DUE, _("No due date"), "");
    }

  if (d->edit.id != 0)
    {
      remedit_option(in, REMAPP_OPT_DELETE, _("Delete reminder"), "x");
    }

  remedit_form(d, ids, sizeof(ids) / sizeof(ids[0]));
}

/* Quick add (R5): the line, then what was understood; Add first */

void remapp_build_add(FAR struct remapp_s *d)
{
  static const uint32_t ids[] =
  {
    REMAPP_ROW_LINE, REMAPP_ROW_TITLE, REMAPP_ROW_DUE,
    REMAPP_ROW_PRIORITY, REMAPP_ROW_LIST
  };

  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = REMAPP_ADD;
  strlcpy(in->title, _("New reminder"), sizeof(in->title));
  remedit_option(in, REMAPP_OPT_ADD, _("Add"), "");
  remedit_option(in, REMAPP_OPT_LIST, _("Change list"), "l");
  remedit_option(in, REMAPP_OPT_MORE, _("More details"), "m");
  in->focus = REMAPP_ROW_LINE;
  remedit_form(d, ids, sizeof(ids) / sizeof(ids[0]));
}

/* New list, Rename: one row, Save in Options */

void remapp_build_name(FAR struct remapp_s *d)
{
  static const uint32_t ids[] =
  {
    REMAPP_ROW_NAME
  };

  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = REMAPP_NAME;
  strlcpy(in->title, d->naming == 0 ? _("New list") : _("Rename list"),
          sizeof(in->title));
  remedit_option(in, REMAPP_OPT_SAVE, _("Save"), "");
  remedit_form(d, ids, 1);
}

void remapp_build_choice(FAR struct remapp_s *d, uint8_t asking)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_choice_t *c = &in->content.choice;
  char text[REMAPP_TEXT];
  char at[8];
  size_t k;
  int i;

  d->asking = asking;
  memset(in, 0, sizeof(*in));
  in->screen = REMAPP_SHEET;
  in->sheet  = true;
  in->which_content = PNUT_UI_SHOW_REQUEST_CHOICE_TAG;
  switch (asking)
    {
      case REMAPP_ASK_TIME_KIND:
        strlcpy(in->title, _("Time"), sizeof(in->title));
        remedit_choice_item(c, REMAPP_KIND_NONE, _("No time"),
                            _("It alerts at 09:00"));
        remedit_choice_item(c, REMAPP_KIND_TIME, _("At a time"),
                            d->edit.has_due_time ?
                            remapp_clock(d->edit.due_time, at, sizeof(at)) :
                            "");
        c->chosen = d->edit.has_due_time ? REMAPP_KIND_TIME :
                    REMAPP_KIND_NONE;
        break;

      case REMAPP_ASK_REPEAT:
        strlcpy(in->title, _("Repeat"), sizeof(in->title));
        for (i = PNUT_REMINDER_REPEAT_NEVER;
             i <= PNUT_REMINDER_REPEAT_YEARLY; i++)
          {
            remedit_choice_item(c, i + 1,
                                remedit_repeat_name(d, i, text,
                                                    sizeof(text)), "");
          }

        c->chosen = d->edit.repeat + 1;
        if (d->edit.interval > 1 &&
            d->edit.repeat != PNUT_REMINDER_REPEAT_NEVER)
          {
            remedit_choice_item(c, REMEDIT_REPEAT_SAME,
                                remedit_repeat_row(d, text, sizeof(text)),
                                "");
            c->chosen = REMEDIT_REPEAT_SAME;
          }

        break;

      case REMAPP_ASK_PRIORITY:
        strlcpy(in->title, _("Priority"), sizeof(in->title));
        remedit_choice_item(c, REMAPP_PRIO_HIGH, _("High"),
                            _("Shows \xe2\x80\x9c!!\xe2\x80\x9d"));
        remedit_choice_item(c, REMAPP_PRIO_NORMAL, _("Normal"), "");
        remedit_choice_item(c, REMAPP_PRIO_LOW, _("Low"),
                            _("Sorts lower"));
        c->chosen = d->edit.priority >= 1 && d->edit.priority <= 4 ?
                    REMAPP_PRIO_HIGH : d->edit.priority >= 6 ?
                    REMAPP_PRIO_LOW : REMAPP_PRIO_NORMAL;
        break;

      default:

        /* The lists, as many as the sheet holds, the reminder's always
         * among them
         */

        strlcpy(in->title, _("List"), sizeof(in->title));
        for (k = 0; k < d->lists.lists_count; k++)
          {
            if (c->items_count == REMEDIT_LISTS - 1 &&
                remlists_find(&d->lists, d->edit.list) != NULL &&
                d->lists.lists[k].id != d->edit.list)
              {
                bool later = false;
                size_t j;

                for (j = k; j < d->lists.lists_count; j++)
                  {
                    later |= d->lists.lists[j].id == d->edit.list;
                  }

                if (later)
                  {
                    continue;
                  }
              }

            if (c->items_count == REMEDIT_LISTS)
              {
                break;
              }

            remedit_choice_item(c, d->lists.lists[k].id,
                                remapp_list_name(d, d->lists.lists[k].id),
                                "");
          }

        c->chosen = d->edit.list;
        break;
    }
}

void remapp_build_date(FAR struct remapp_s *d, uint32_t date)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  d->asking = REMAPP_ASK_DATE;
  memset(in, 0, sizeof(*in));
  in->screen = REMAPP_SHEET;
  in->sheet  = true;
  strlcpy(in->title, _("Due"), sizeof(in->title));
  in->which_content = PNUT_UI_SHOW_REQUEST_DATE_TAG;
  in->content.date.has_day = true;
  in->content.date.day.year  = DATES_YEAR(date);
  in->content.date.day.month = DATES_MONTH(date);
  in->content.date.day.day   = DATES_DAY(date);
}

void remapp_build_time(FAR struct remapp_s *d, uint32_t minutes)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  d->asking = REMAPP_ASK_TIME;
  memset(in, 0, sizeof(*in));
  in->screen = REMAPP_SHEET;
  in->sheet  = true;
  strlcpy(in->title, _("Time"), sizeof(in->title));
  in->which_content = PNUT_UI_SHOW_REQUEST_TIME_TAG;
  in->content.time.minutes = minutes;
}

/* Quick add, from the lists (the list focused, or Inbox) or a view (its
 * list, or Inbox)
 */

void remapp_add_open(FAR struct remapp_s *d)
{
  memset(&d->edit, 0, sizeof(d->edit));
  d->edit.list = d->what == REMAPP_LIST &&
                 remlists_find(&d->lists, d->list) != NULL ?
                 d->list : REMLISTS_INBOX;
  d->orig = d->edit;
  d->line[0] = '\0';
  d->read = 0;
  d->edit_from = d->screen;
  d->screen = REMAPP_ADD;
  d->asking = 0;
  remapp_build_add(d);
  remapp_send(d);
}

void remapp_edit_open(FAR struct remapp_s *d, uint64_t id)
{
  FAR const pnut_reminder_t *r = remstore_find(&d->store, id);

  if (r == NULL)
    {
      return;
    }

  d->edit = *r;
  d->orig = *r;
  d->edit_from = d->screen == REMAPP_DUE ? REMAPP_VIEW : d->screen;
  d->screen = REMAPP_EDIT;
  d->asking = 0;
  remapp_build_edit(d);
  remapp_send(d);
}

void remapp_name_open(FAR struct remapp_s *d, uint32_t list)
{
  FAR pnut_reminders_list_t *l = remlists_find(&d->lists, list);

  d->naming = l != NULL ? list : 0;
  strlcpy(d->name, l != NULL ? l->name : "", sizeof(d->name));
  strlcpy(d->name_orig, d->name, sizeof(d->name_orig));
  d->edit_from = d->screen;
  d->screen = REMAPP_NAME;
  d->asking = 0;
  remapp_build_name(d);
  remapp_send(d);
}

void remapp_form_text(FAR struct remapp_s *d, FAR const pnut_ui_text_t *t)
{
  if (t->screen != d->screen || t->live)
    {
      return;
    }

  switch (t->row)
    {
      case REMAPP_ROW_LINE:
        if (d->screen == REMAPP_ADD)
          {
            remapp_cut(t->text, d->line, sizeof(d->line));
            remedit_read(d);
            remedit_update(d, REMAPP_ROW_TITLE);
            remedit_update(d, REMAPP_ROW_DUE);
            remedit_update(d, REMAPP_ROW_PRIORITY);
          }

        break;

      case REMAPP_ROW_TITLE:
        if (d->screen == REMAPP_EDIT)
          {
            remapp_cut(t->text, d->edit.title, sizeof(d->edit.title));
          }

        break;

      case REMAPP_ROW_NAME:
        if (d->screen == REMAPP_NAME)
          {
            remapp_cut(t->text, d->name, sizeof(d->name));
          }

        break;

      default:
        break;
    }
}

void remapp_form_input(FAR struct remapp_s *d,
                       FAR const pnut_ui_input_t *in)
{
  if (in->screen == REMAPP_SHEET)
    {
      if (remedit_is_form(d->screen))
        {
          remedit_answer(d, in);
        }

      return;
    }

  if (!remedit_is_form(d->screen) || in->screen != d->screen)
    {
      return;
    }

  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_BACK:
        remapp_form_back(d);
        break;

      case PNUT_UI_INPUT_ACTION_ROW_OPENED:
        if (in->row == REMAPP_ROW_DUE)
          {
            remedit_sheet(d, REMAPP_ASK_DATE);
          }
        else if (in->row == REMAPP_ROW_REPEAT)
          {
            remedit_sheet(d, REMAPP_ASK_REPEAT);
          }
        else if (in->row == REMAPP_ROW_PRIORITY)
          {
            remedit_sheet(d, REMAPP_ASK_PRIORITY);
          }
        else if (in->row == REMAPP_ROW_LIST)
          {
            remedit_sheet(d, REMAPP_ASK_LIST);
          }
        else if (in->row == REMAPP_ROW_TITLE && d->screen == REMAPP_ADD)
          {
            d->screen = REMAPP_EDIT;      /* The title typed in the form */
            remapp_build_edit(d);
            remapp_send(d);
          }

        break;

      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
        switch (in->option)
          {
            case REMAPP_OPT_SAVE:
              if (d->screen == REMAPP_NAME)
                {
                  remedit_save_name(d);
                }
              else
                {
                  remedit_save(d);
                }

              break;

            case REMAPP_OPT_ADD:
              remedit_save(d);
              break;

            case REMAPP_OPT_LIST:
              remedit_sheet(d, REMAPP_ASK_LIST);
              break;

            case REMAPP_OPT_MORE:
              d->screen = REMAPP_EDIT;
              remapp_build_edit(d);
              remapp_send(d);
              break;

            case REMAPP_OPT_NO_DUE:
              d->edit.due_date = 0;
              d->edit.has_due_time = false;
              d->edit.due_time = 0;
              d->edit.repeat = PNUT_REMINDER_REPEAT_NEVER;
              d->edit.interval = 0;
              remapp_build_edit(d);
              remapp_send(d);
              break;

            default:
              break;
          }

        break;

      default:
        break;
    }
}

bool remapp_form_changed(FAR const struct remapp_s *d)
{
  FAR const pnut_reminder_t *a = &d->edit;
  FAR const pnut_reminder_t *b = &d->orig;

  if (d->screen == REMAPP_NAME)
    {
      return strcmp(d->name, d->name_orig) != 0;
    }

  if (d->screen == REMAPP_ADD && d->line[0] != '\0')
    {
      return true;
    }

  return strcmp(a->title, b->title) != 0 || a->list != b->list ||
         a->due_date != b->due_date || a->has_due_time != b->has_due_time ||
         (a->has_due_time && a->due_time != b->due_time) ||
         a->repeat != b->repeat || a->interval != b->interval ||
         a->priority != b->priority;
}

/* Back: with changes, asked first */

void remapp_form_back(FAR struct remapp_s *d)
{
  if (remapp_form_changed(d))
    {
      d->beneath = d->screen;
      remapp_build_confirm(d, REMAPP_ASK_DISCARD,
                           _("Discard your changes?"), "", _("Discard"));
      remapp_send(d);
      return;
    }

  d->screen = 0;
  remapp_back_from_edit(d);
}

void remapp_back_from_edit(FAR struct remapp_s *d)
{
  switch (d->edit_from)
    {
      case REMAPP_VIEW:
        remapp_show_view(d, d->what, d->list, d->focus);
        break;

      default:
        remapp_show_lists(d, d->lists_row);
        break;
    }
}
