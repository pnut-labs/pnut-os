/****************************************************************************
 * pnut-os/src/apps/reminders/remapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Reminders app (RFC 0037, reminders.md, the canvas's Rem-* boards):
 * the lists (R1), Today, Scheduled and a list's reminders (R2), each row a
 * box ticked in place by Enter, and E opening it; a ticked one stays where
 * it is, "Done just now", until the owner leaves the view (Rem-Spec,
 * Behaviour 02: the List turns pages without telling the app); Done (R7),
 * newest first, Enter undoing; a reminder's form (R3) and quick add (R5),
 * remedit.c; Due now (R6), opened from a due reminder's notification:
 * Done, Snooze, Close.  The reminders and the lists are remstore's and
 * remlists', read at start and written as they change (not read, the app
 * says so, and writes nothing nor changes Time's alarms); the nearest 32
 * due ones are handed to Time's alarms (remsync.c), which post each as
 * the app's notification as it goes off; an app asked to stop stays until
 * they are, its loop's finish time at most.  Dates are the phone's, in
 * its zone, from Time's topic.  A reminder's title and a list's name are
 * never logged.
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

#include "dates.h"
#include "remapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define REMAPP_CREDIT    8
#define REMAPP_TIMEOUT   5000

/* The place kept with the system UI: what was shown (0 the lists, Today,
 * Scheduled or a list, REMAPP_PLACE_DONE), then the list's id, 4 bytes,
 * least significant first
 */

#define REMAPP_PLACE_DONE  4
#define REMAPP_PLACE_SIZE  5

/* Snoozes (Rem-Spec: 10 min, 1 h, tomorrow 09:00) */

#define REMAPP_SNOOZE_10   600
#define REMAPP_SNOOZE_60   3600

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void remapp_show_done(FAR struct remapp_s *d, uint32_t list,
                             uint8_t back);
static void remapp_show_due(FAR struct remapp_s *d, uint64_t id,
                            uint8_t from);
static void remapp_show_unread(FAR struct remapp_s *d);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void remapp_log(FAR struct remapp_s *d, int level,
                       FAR const char *what, int status)
{
  pnut_log(&d->module, level, "%s: %d", what, status);
}

/* The system UI answered a request: a refusal is logged */

static void remapp_done_cb(FAR struct pnut_ui_client_s *client, int status,
                           FAR const pnut_ui_reply_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct remapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "ui refused: %d, %u", status,
               err != NULL ? (unsigned)err->code : 0);
    }
}

static void remapp_put32(FAR uint8_t *p, uint32_t v)
{
  int i;

  for (i = 0; i < 4; i++)
    {
      p[i] = (uint8_t)(v >> (8 * i));
    }
}

static uint32_t remapp_get32(FAR const uint8_t *p)
{
  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
         (uint32_t)p[3] << 24;
}

/* Leave: the app is done; its loop stops once the system UI answers (or
 * ends its stream, which it does first), after a sync of the alarms going
 * on (a snooze, a tick just made reach Time: remapp_finish)
 */

static void remapp_left(FAR struct pnut_ui_client_s *client, int status,
                        FAR const pnut_ui_reply_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct remapp_s *d = arg;

  pnut_loop_stop(d->module.loop, d->ret);
}

static void remapp_leave(FAR struct remapp_s *d)
{
  pnut_ui_leave_request_t in;

  if (d->leaving)
    {
      return;
    }

  d->leaving = true;
  memset(&in, 0, sizeof(in));
  if (pnut_ui_leave(&d->ui, &in, REMAPP_TIMEOUT, remapp_left, d) < 0)
    {
      remapp_left(&d->ui, PNUT_STATUS_UNAVAILABLE, NULL, NULL, d);
    }
}

/* Its place, for the system UI to give back if the app is stopped behind:
 * the lists, a view, or Done
 */

static void remapp_place(FAR struct remapp_s *d)
{
  FAR pnut_ui_resume_request_t *in = &d->resume;

  memset(in, 0, sizeof(*in));
  in->token.size = REMAPP_PLACE_SIZE;
  if (d->screen == REMAPP_VIEW)
    {
      in->token.bytes[0] = d->what;
      remapp_put32(in->token.bytes + 1, d->list);
    }
  else if (d->screen == REMAPP_DONE)
    {
      in->token.bytes[0] = REMAPP_PLACE_DONE;
      remapp_put32(in->token.bytes + 1, d->done_list);
    }

  if (pnut_ui_resume(&d->ui, in, REMAPP_TIMEOUT, remapp_done_cb, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "place not kept");
    }
}

/* The place given back, shown; false when it is none, or its list is
 * gone
 */

static bool remapp_unplace(FAR struct remapp_s *d)
{
  FAR const uint8_t *p = d->token.bytes;
  uint32_t list;

  if (d->token.size != REMAPP_PLACE_SIZE)
    {
      return false;
    }

  list = remapp_get32(p + 1);
  switch (p[0])
    {
      case REMAPP_TODAY:
      case REMAPP_SCHEDULED:
        remapp_show_view(d, p[0], 0, 0);
        return true;

      case REMAPP_LIST:
        if (remlists_find(&d->lists, list) == NULL)
          {
            return false;
          }

        remapp_show_view(d, REMAPP_LIST, list, 0);
        return true;

      case REMAPP_PLACE_DONE:
        if (list != 0 && remlists_find(&d->lists, list) == NULL)
          {
            return false;
          }

        remapp_show_done(d, list, REMAPP_LISTS);
        return true;

      default:
        return false;
    }
}

/* A reminder's rank by its priority: high first, low last */

static uint8_t remapp_rank(uint32_t priority)
{
  if (priority >= 1 && priority <= 4)
    {
      return 0;
    }

  return priority >= 6 ? 2 : 1;
}

/* Whether a reminder was done today, in the phone's zone */

static bool remapp_done_today(FAR struct remapp_s *d,
                              FAR const pnut_reminder_t *r, uint32_t today)
{
  return r->completed != 0 &&
         remapp_local_date(&d->tz, r->completed, NULL) == today;
}

/* The reminders done today that the view counts: Today's all, a list's
 * its own
 */

static uint16_t remapp_count_done(FAR struct remapp_s *d, uint32_t today)
{
  FAR const pnut_reminder_t *r;
  uint32_t count = remstore_count(&d->store);
  uint16_t n = 0;
  uint32_t i;

  for (i = 0; i < count; i++)
    {
      r = remstore_at(&d->store, i);
      if (remapp_done_today(d, r, today) &&
          (d->what == REMAPP_TODAY ||
           (d->what == REMAPP_LIST && r->list == d->list)))
        {
          n++;
        }
    }

  return n;
}

/* A view's order (Rem-Spec, Behaviour 03; Rem-Today): overdue first,
 * then by due date and time (a day's without a time after its timed
 * ones), then priority; no due date last
 */

static int remapp_key_cmp(FAR const void *a, FAR const void *b)
{
  FAR const struct remapp_key_s *x = a;
  FAR const struct remapp_key_s *y = b;
  uint32_t dx = x->date != 0 ? x->date : UINT32_MAX;
  uint32_t dy = y->date != 0 ? y->date : UINT32_MAX;

  if (dx != dy)
    {
      return dx < dy ? -1 : 1;
    }

  if (x->minute != y->minute)
    {
      return x->minute < y->minute ? -1 : 1;
    }

  if (x->rank != y->rank)
    {
      return x->rank < y->rank ? -1 : 1;
    }

  return x->id < y->id ? -1 : x->id > y->id;
}

/* Done's (R7): newest first */

static int remapp_done_cmp(FAR const void *a, FAR const void *b)
{
  FAR const struct remapp_key_s *x = a;
  FAR const struct remapp_key_s *y = b;

  if (x->at != y->at)
    {
      return x->at > y->at ? -1 : 1;
    }

  return x->id > y->id ? -1 : x->id < y->id;
}

/* The rows taken anew: the reminders the view, or Done, shows now, in
 * their order, as many as the system UI keeps
 */

static void remapp_take(FAR struct remapp_s *d, bool done)
{
  FAR const pnut_reminder_t *r;
  uint32_t today = remapp_today(d);
  uint32_t count = remstore_count(&d->store);
  uint32_t n = 0;
  uint32_t i;
  bool in;

  d->done_today = done ? 0 : remapp_count_done(d, today);
  for (i = 0; i < count; i++)
    {
      r = remstore_at(&d->store, i);
      if (done)
        {
          in = r->completed != 0 &&
               (d->done_list == 0 || r->list == d->done_list);
        }
      else
        {
          switch (d->what)
            {
              case REMAPP_TODAY:
                in = r->completed == 0 && r->due_date != 0 &&
                     r->due_date <= today;
                break;

              case REMAPP_SCHEDULED:
                in = r->completed == 0 && r->due_date > today;
                break;

              default:
                in = r->completed == 0 && r->list == d->list;
                break;
            }
        }

      if (!in)
        {
          continue;
        }

      d->keys[n].id     = r->id;
      d->keys[n].at     = r->completed;
      d->keys[n].date   = r->due_date;
      d->keys[n].minute = r->has_due_time ? (int16_t)r->due_time :
                          24 * 60;
      d->keys[n].rank   = remapp_rank(r->priority);
      n++;
    }

  qsort(d->keys, n, sizeof(d->keys[0]),
        done ? remapp_done_cmp : remapp_key_cmp);
  d->nrows = n < REMAPP_ROWS ? n : REMAPP_ROWS;
  for (i = 0; i < d->nrows; i++)
    {
      memset(&d->rows[i], 0, sizeof(d->rows[i]));
      d->rows[i].id = d->keys[i].id;
    }
}

/* Whether the view shows Done today's row: Today's and a list's, when
 * they show anything
 */

static bool remapp_has_done_row(FAR struct remapp_s *d)
{
  return d->what != REMAPP_SCHEDULED &&
         (d->nrows > 0 || d->done_today > 0);
}

/* Done today's row (Rem-Today): "Done today · 2", opening Done */

static void remapp_done_row(FAR struct remapp_s *d, FAR pnut_ui_row_t *row)
{
  memset(row, 0, sizeof(*row));
  row->id = REMAPP_ROW_DONE_TODAY;
  strlcpy(row->lead, "tick", sizeof(row->lead));
  snprintf(row->title, sizeof(row->title), _("Done today \xc2\xb7 %u"),
           (unsigned)d->done_today);
  row->trailer = PNUT_UI_ROW_TRAILER_CHEVRON;
}

/* The view's title */

static FAR const char *remapp_view_title(FAR struct remapp_s *d)
{
  switch (d->what)
    {
      case REMAPP_TODAY:
        return _("Today");

      case REMAPP_SCHEDULED:
        return _("Scheduled");

      default:
        return remapp_list_name(d, d->list);
    }
}

/* The header's views (U-V, Cat-List-View): Today, Scheduled and Done,
 * the one shown marked; none on a list's own view
 */

static void remapp_views(FAR struct remapp_s *d, uint32_t shown)
{
  FAR pnut_ui_views_t *v = &d->show.views;

  memset(v, 0, sizeof(*v));
  if (shown == 0)
    {
      return;
    }

  d->show.has_views = true;
  v->views_count = 3;
  v->views[0].id = REMAPP_VIEW_TODAY;
  strlcpy(v->views[0].label, _("Today"), sizeof(v->views[0].label));
  strlcpy(v->views[0].icon, "calendar", sizeof(v->views[0].icon));
  v->views[1].id = REMAPP_VIEW_SCHEDULED;
  strlcpy(v->views[1].label, _("Scheduled"), sizeof(v->views[1].label));
  strlcpy(v->views[1].icon, "calendar", sizeof(v->views[1].icon));
  v->views[2].id = REMAPP_VIEW_DONE;
  strlcpy(v->views[2].label, _("Done"), sizeof(v->views[2].label));
  strlcpy(v->views[2].icon, "tick", sizeof(v->views[2].icon));
  v->view = shown;
}

static void remapp_option(FAR pnut_ui_show_request_t *in, uint32_t id,
                          FAR const char *label, FAR const char *letter)
{
  FAR pnut_ui_option_t *o = &in->options[in->options_count++];

  o->id = id;
  strlcpy(o->label, label, sizeof(o->label));
  strlcpy(o->letter, letter, sizeof(o->letter));
}

static void remapp_empty(FAR pnut_ui_show_request_t *in,
                         FAR const char *heading, FAR const char *text)
{
  in->which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
  strlcpy(in->content.empty.heading, heading,
          sizeof(in->content.empty.heading));
  strlcpy(in->content.empty.text, text, sizeof(in->content.empty.text));
  strlcpy(in->content.empty.icon, "reminders",
          sizeof(in->content.empty.icon));
}

/* A row ticked or emptied: how a view's, or Done's, says it now */

static FAR const pnut_reminder_t *remapp_row_of(FAR struct remapp_s *d,
                                                uint32_t id,
                                                FAR uint16_t *index)
{
  uint16_t i;

  for (i = 0; id != 0 && i < d->nrows; i++)
    {
      if ((uint32_t)d->rows[i].id == id)
        {
          *index = i;
          return remstore_find(&d->store, d->rows[i].id);
        }
    }

  return NULL;
}

/* A reminder's middle softkey on a view (Done) or Done (Undo), its box's
 * new state: done, or not done again; the row and Done today's said anew
 */

static void remapp_tick(FAR struct remapp_s *d, uint32_t id, bool on)
{
  FAR struct remapp_row_s *row;
  FAR const pnut_reminder_t *r;
  pnut_reminder_t back;
  uint32_t today = remapp_today(d);
  uint16_t i;
  int ret = OK;

  r = remapp_row_of(d, id, &i);
  if (r == NULL)
    {
      return;
    }

  row = &d->rows[i];
  if (on)
    {
      row->due_date = r->due_date;
      row->snoozed  = r->snoozed;
      ret = r->completed != 0 ? -EALREADY :
            remstore_done(&d->store, row->id, remapp_now(d), today);
      if (ret >= 0)
        {
          row->tick = ret == 1 ? REMAPP_TICK_MOVED : REMAPP_TICK_DONE;
          if (d->screen == REMAPP_DONE)
            {
              row->tick = REMAPP_TICK_NONE;
            }
        }
    }
  else if (row->tick == REMAPP_TICK_MOVED ||
           (row->tick == REMAPP_TICK_DONE && r->completed != 0))
    {
      /* As it was before this visit's tick, in one write: its due date,
       * not done, and its snooze, which the tick ended
       */

      back           = *r;
      back.completed = 0;
      back.due_date  = row->due_date;
      back.snoozed   = row->snoozed;
      ret = remstore_save(&d->store, &back);
      if (ret >= 0)
        {
          row->tick = REMAPP_TICK_NONE;
        }
    }
  else
    {
      ret = remstore_undone(&d->store, row->id);
      if (ret >= 0)
        {
          row->tick = d->screen == REMAPP_DONE ? REMAPP_TICK_UNDONE :
                      REMAPP_TICK_NONE;
        }
    }

  if (ret < 0 && ret != -EALREADY)
    {
      remapp_log(d, PNUT_LOG_WARNING, "tick", ret);
    }

  /* The row as it stands (its box put back when not saved), then Done
   * today's count
   */

  memset(&d->update, 0, sizeof(d->update));
  d->update.screen = d->screen;
  d->update.which_change = PNUT_UI_UPDATE_REQUEST_ROW_TAG;
  remapp_view_row(d, &d->update.change.row, i);
  remapp_send_update(d);
  if (d->screen == REMAPP_VIEW && remapp_has_done_row(d))
    {
      d->done_today = remapp_count_done(d, today);
      memset(&d->update, 0, sizeof(d->update));
      d->update.screen = REMAPP_VIEW;
      d->update.which_change = PNUT_UI_UPDATE_REQUEST_ROW_TAG;
      remapp_done_row(d, &d->update.change.row);
      remapp_send_update(d);
    }

  if (ret < 0 && ret != -EALREADY)
    {
      remapp_failed(d, ret);
    }

  remapp_sync(d);
}

/* Due now (R6), from a notification, or the app's Options: Done, a
 * snooze, Close
 */

static void remapp_close_due(FAR struct remapp_s *d)
{
  uint8_t from = d->due_from;

  d->due = 0;
  switch (from)
    {
      case REMAPP_LISTS:
        remapp_show_lists(d, 0);
        break;

      case REMAPP_VIEW:
        remapp_show_view(d, d->what, d->list, 0);
        break;

      case REMAPP_DONE:
        remapp_show_done(d, d->done_list, d->done_back);
        break;

      case REMAPP_EDIT:
        d->screen = REMAPP_EDIT;
        remapp_build_edit(d);
        remapp_send(d);
        break;

      case REMAPP_ADD:
        d->screen = REMAPP_ADD;
        remapp_build_add(d);
        remapp_send(d);
        break;

      case REMAPP_NAME:
        d->screen = REMAPP_NAME;
        remapp_build_name(d);
        remapp_send(d);
        break;

      default:
        remapp_leave(d);          /* Opened for it */
        break;
    }
}

static void remapp_due_done(FAR struct remapp_s *d)
{
  int ret = remstore_done(&d->store, d->due, remapp_now(d),
                          remapp_today(d));

  if (ret < 0 && ret != -EALREADY)
    {
      remapp_log(d, PNUT_LOG_WARNING, "done", ret);
      remapp_failed(d, ret);
      return;
    }

  remapp_sync(d);
  remapp_close_due(d);
}

static void remapp_snooze(FAR struct remapp_s *d, uint32_t option)
{
  FAR const pnut_reminder_t *found = remstore_find(&d->store, d->due);
  pnut_reminder_t r;
  int64_t now = remapp_now(d);
  int ret;

  if (found == NULL)
    {
      remapp_close_due(d);
      return;
    }

  r = *found;
  switch (option)
    {
      case REMAPP_OPT_SNOOZE_10:
        r.snoozed = now + REMAPP_SNOOZE_10;
        break;

      case REMAPP_OPT_SNOOZE_60:
        r.snoozed = now + REMAPP_SNOOZE_60;
        break;

      default:
        r.snoozed = remalert_at(&d->tz, dates_add(remapp_today(d), 1),
                                REMALERT_NO_TIME);
        break;
    }

  ret = remstore_save(&d->store, &r);
  if (ret < 0)
    {
      remapp_log(d, PNUT_LOG_WARNING, "snooze", ret);
      remapp_failed(d, ret);
      return;
    }

  remapp_sync(d);
  remapp_close_due(d);
}

/* Confirmed: what the sheet asked done */

static void remapp_confirmed(FAR struct remapp_s *d)
{
  uint8_t asking = d->asking;
  uint32_t list;
  int ret = OK;

  d->asking = 0;
  switch (asking)
    {
      case REMAPP_ASK_DELETE:
        ret = remstore_delete(&d->store, d->subject);
        if (ret >= 0)
          {
            remapp_sync(d);
            if (d->beneath == REMAPP_EDIT)
              {
                d->screen = 0;
                remapp_back_from_edit(d);
                return;
              }

            remapp_show_view(d, d->what, d->list, 0);
          }

        break;

      case REMAPP_ASK_DELETE_LIST:
        list = (uint32_t)d->subject;
        ret = remstore_delete_list(&d->store, list);
        if (ret >= 0)
          {
            ret = remlists_remove(&d->lists, list);
          }

        if (ret >= 0)
          {
            ret = remlists_save(&d->lists, d->lists_path);
          }

        remapp_sync(d);
        if (ret >= 0)
          {
            remapp_show_lists(d, REMAPP_ROW_TODAY);
          }

        break;

      case REMAPP_ASK_CLEAR:
        ret = remstore_delete_done(&d->store, d->done_list);
        if (ret >= 0)
          {
            remapp_show_done(d, d->done_list, d->done_back);
          }

        break;

      case REMAPP_ASK_DISCARD:
        d->screen = 0;
        remapp_back_from_edit(d);
        return;

      default:
        return;
    }

  if (ret < 0)
    {
      remapp_log(d, PNUT_LOG_WARNING, "change", ret);
      remapp_failed(d, ret);
    }
}

/* Lists > Options: on the list focused */

static void remapp_lists_option(FAR struct remapp_s *d, uint32_t option,
                                uint32_t row)
{
  FAR pnut_reminders_list_t *l = NULL;
  FAR const pnut_reminder_t *r;
  char question[sizeof(((FAR pnut_ui_confirm_t *)0)->question)];
  unsigned long n = 0;
  uint32_t i;

  d->lists_row = row;              /* Focused again after the form */
  if (row != REMAPP_ROW_TODAY && row != REMAPP_ROW_SCHEDULED)
    {
      l = remlists_find(&d->lists, row);
    }

  switch (option)
    {
      case REMAPP_OPT_NEW:
        d->what = REMAPP_LIST;
        d->list = l != NULL ? l->id : REMLISTS_INBOX;
        remapp_add_open(d);
        return;

      case REMAPP_OPT_NEW_LIST:
        remapp_name_open(d, 0);
        return;

      default:
        break;
    }

  if (l == NULL)
    {
      remapp_say(d, _("Choose one of your lists"),
                 _("Rename and Delete work on the lists under Today and "
                   "Scheduled."));
      return;
    }

  if (l->id == REMLISTS_INBOX)
    {
      remapp_say(d, _("Inbox stays"),
                 _("Inbox can't be renamed or deleted. Its reminders "
                   "can."));
      return;
    }

  if (option == REMAPP_OPT_RENAME)
    {
      remapp_name_open(d, l->id);
      return;
    }

  for (i = 0; i < remstore_count(&d->store); i++)
    {
      r = remstore_at(&d->store, i);
      n += r->list == l->id;
    }

  snprintf(question, sizeof(question),
           NG_("Delete %s and its %lu reminder?",
               "Delete %s and its %lu reminders?", n), l->name, n);
  d->subject = l->id;
  d->beneath = REMAPP_LISTS;
  remapp_build_confirm(d, REMAPP_ASK_DELETE_LIST, question,
                       _("They are removed from this phone."), _("Delete"));
  remapp_send(d);
}

/* A view's, or the form's, Delete reminder: asked first */

static void remapp_ask_delete(FAR struct remapp_s *d, uint64_t id)
{
  FAR const pnut_reminder_t *r = remstore_find(&d->store, id);
  char question[sizeof(((FAR pnut_ui_confirm_t *)0)->question)];
  char title[48];

  if (r == NULL)
    {
      return;
    }

  remapp_cut(r->title, title, sizeof(title));
  snprintf(question, sizeof(question),
           _("Delete \xe2\x80\x9c%s\xe2\x80\x9d?"), title);
  d->subject = id;
  d->beneath = d->screen;
  remapp_build_confirm(d, REMAPP_ASK_DELETE, question,
                       _("It is removed from this phone."), _("Delete"));
  remapp_send(d);
}

/* A view chosen from the header's menu */

static void remapp_view_chosen(FAR struct remapp_s *d, uint32_t view)
{
  switch (view)
    {
      case REMAPP_VIEW_TODAY:
        remapp_show_view(d, REMAPP_TODAY, 0, 0);
        break;

      case REMAPP_VIEW_SCHEDULED:
        remapp_show_view(d, REMAPP_SCHEDULED, 0, 0);
        break;

      case REMAPP_VIEW_DONE:
        remapp_show_done(d, 0, REMAPP_LISTS);
        break;

      default:
        break;
    }
}

static void remapp_input(FAR struct remapp_s *d,
                         FAR const pnut_ui_input_t *in)
{
  bool on = in->which_value == PNUT_UI_INPUT_ON_TAG && in->value.on;

  /* The reminders not read: Back leaves, nothing else is done */

  if (d->unread)
    {
      if (in->screen == REMAPP_UNREAD && d->screen == REMAPP_UNREAD &&
          in->action == PNUT_UI_INPUT_ACTION_BACK)
        {
          remapp_leave(d);
        }

      return;
    }

  /* A sheet's answer: the forms' own, or what this file asked */

  if (in->screen == REMAPP_SHEET)
    {
      if (in->action == PNUT_UI_INPUT_ACTION_CONFIRMED &&
          d->asking >= REMAPP_ASK_DELETE)
        {
          remapp_confirmed(d);
        }
      else if (d->asking >= REMAPP_ASK_DELETE)
        {
          d->asking = 0;
        }
      else
        {
          remapp_form_input(d, in);
        }

      return;
    }

  if (in->screen != d->screen)
    {
      return;                     /* About a screen left */
    }

  if (in->action == PNUT_UI_INPUT_ACTION_VIEW_CHOSEN)
    {
      remapp_view_chosen(d, in->view);
      return;
    }

  switch (d->screen)
    {
      case REMAPP_LISTS:
        if (in->action == PNUT_UI_INPUT_ACTION_BACK)
          {
            remapp_leave(d);
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_ROW_OPENED)
          {
            if (in->row == REMAPP_ROW_TODAY)
              {
                remapp_show_view(d, REMAPP_TODAY, 0, 0);
              }
            else if (in->row == REMAPP_ROW_SCHEDULED)
              {
                remapp_show_view(d, REMAPP_SCHEDULED, 0, 0);
              }
            else if (remlists_find(&d->lists, in->row) != NULL)
              {
                remapp_show_view(d, REMAPP_LIST, in->row, 0);
              }
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_OPTION_CHOSEN)
          {
            remapp_lists_option(d, in->option, in->row);
          }

        break;

      case REMAPP_VIEW:
        if (in->action == PNUT_UI_INPUT_ACTION_BACK)
          {
            remapp_show_lists(d, d->what == REMAPP_TODAY ?
                              REMAPP_ROW_TODAY :
                              d->what == REMAPP_SCHEDULED ?
                              REMAPP_ROW_SCHEDULED : d->list);
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_MIDDLE &&
                 in->row != 0)
          {
            remapp_tick(d, in->row, on);
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_MIDDLE ||
                 (in->action == PNUT_UI_INPUT_ACTION_OPTION_CHOSEN &&
                  in->option == REMAPP_OPT_NEW))
          {
            remapp_add_open(d);
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_ROW_OPENED &&
                 in->row == REMAPP_ROW_DONE_TODAY)
          {
            remapp_show_done(d, d->what == REMAPP_LIST ? d->list : 0,
                             REMAPP_VIEW);
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_ROW_OPENED)
          {
            uint16_t i;

            if (remapp_row_of(d, in->row, &i) != NULL)
              {
                d->focus = in->row;
                remapp_edit_open(d, d->rows[i].id);
              }
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_OPTION_CHOSEN &&
                 in->option == REMAPP_OPT_DELETE)
          {
            uint16_t i;

            if (remapp_row_of(d, in->row, &i) != NULL)
              {
                remapp_ask_delete(d, d->rows[i].id);
              }
          }

        break;

      case REMAPP_DONE:
        if (in->action == PNUT_UI_INPUT_ACTION_BACK)
          {
            if (d->done_back == REMAPP_VIEW)
              {
                remapp_show_view(d, d->what, d->list, 0);
              }
            else
              {
                remapp_show_lists(d, 0);
              }
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_MIDDLE &&
                 in->row != 0)
          {
            remapp_tick(d, in->row, on);
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_OPTION_CHOSEN &&
                 in->option == REMAPP_OPT_CLEAR)
          {
            char detail[sizeof(((FAR pnut_ui_confirm_t *)0)->detail)];
            unsigned long n;

            /* Those Done shows: a list's, or every list's */

            n = remstore_count_done(&d->store, d->done_list);
            snprintf(detail, sizeof(detail),
                     NG_("%lu done reminder is removed from this phone.",
                         "%lu done reminders are removed from this "
                         "phone.", n), n);
            d->beneath = REMAPP_DONE;
            remapp_build_confirm(d, REMAPP_ASK_CLEAR,
                                 _("Delete all done?"), detail,
                                 _("Delete"));
            remapp_send(d);
          }

        break;

      case REMAPP_DUE:
        if (in->action == PNUT_UI_INPUT_ACTION_BACK)
          {
            remapp_close_due(d);
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_ROW_OPENED)
          {
            remapp_due_done(d);
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_OPTION_CHOSEN &&
                 in->option == REMAPP_OPT_OPEN)
          {
            d->what = REMAPP_TODAY;
            d->list = 0;
            remapp_edit_open(d, d->due);
          }
        else if (in->action == PNUT_UI_INPUT_ACTION_OPTION_CHOSEN)
          {
            remapp_snooze(d, in->option);
          }

        break;

      default:
        if (in->action == PNUT_UI_INPUT_ACTION_OPTION_CHOSEN &&
            in->option == REMAPP_OPT_DELETE && d->screen == REMAPP_EDIT)
          {
            remapp_ask_delete(d, d->edit.id);
          }
        else
          {
            remapp_form_input(d, in);
          }

        break;
    }
}

/* A page of rows asked: from the rows as shown */

static void remapp_rows(FAR struct remapp_s *d, uint32_t first)
{
  FAR pnut_ui_rows_request_t *in = &d->rows_out;
  uint32_t i;

  memset(in, 0, sizeof(*in));
  in->screen = d->screen;
  in->first = first;
  for (i = first; i < d->nrows && in->rows_count < REMAPP_PAGE; i++)
    {
      remapp_view_row(d, &in->rows[in->rows_count++], (uint16_t)i);
    }

  if (i == d->nrows && in->rows_count < REMAPP_PAGE &&
      d->screen == REMAPP_VIEW && remapp_has_done_row(d))
    {
      remapp_done_row(d, &in->rows[in->rows_count++]);
    }

  if (pnut_ui_rows(&d->ui, in, REMAPP_TIMEOUT, remapp_done_cb, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "rows not sent");
    }
}

/* A notification's action: Due now, or its button's Done; the reminder's
 * id in 4 bytes, least significant first
 */

static void remapp_action(FAR struct remapp_s *d, FAR const char *action,
                          FAR const uint8_t *data, size_t len)
{
  d->notified = 0;
  if (len != 4)
    {
      return;
    }

  if (strcmp(action, REMAPP_ACTION_OPEN) == 0)
    {
      d->notified = REMAPP_NOTIFIED_OPEN;
    }
  else if (strcmp(action, REMAPP_ACTION_DONE) == 0)
    {
      d->notified = REMAPP_NOTIFIED_DONE;
    }

  d->notified_id = remapp_get32(data);
}

/* What a notification asked, from the screen shown (0: none yet) */

static void remapp_notified(FAR struct remapp_s *d, uint8_t from)
{
  FAR const pnut_reminder_t *r;
  uint8_t notified = d->notified;
  int ret;

  d->notified = 0;
  if (d->unread)
    {
      remapp_show_unread(d);      /* Nothing done: it could not be read */
      return;
    }

  r = remstore_find(&d->store, d->notified_id);
  if (notified == REMAPP_NOTIFIED_OPEN && r != NULL && r->completed == 0)
    {
      remapp_show_due(d, r->id, from);
      return;
    }

  if (notified == REMAPP_NOTIFIED_DONE && r != NULL)
    {
      ret = remstore_done(&d->store, r->id, remapp_now(d),
                          remapp_today(d));
      if (ret < 0 && ret != -EALREADY)
        {
          remapp_log(d, PNUT_LOG_WARNING, "done", ret);
        }

      remapp_sync(d);
    }

  if (from == 0 || from == REMAPP_LISTS || from == REMAPP_VIEW ||
      from == REMAPP_DONE || from == REMAPP_DUE)
    {
      remapp_show_view(d, REMAPP_TODAY, 0, 0);
    }
}

/* The first screen, once Welcome and the zone came: a notification's,
 * the place given back, or the lists
 */

static void remapp_begin(FAR struct remapp_s *d)
{
  if (!d->welcomed || !d->zoned || d->screen != 0)
    {
      return;
    }

  if (d->unread)
    {
      d->notified = 0;
      remapp_show_unread(d);
      return;
    }

  if (d->notified != 0)
    {
      remapp_notified(d, 0);
      return;
    }

  if (d->resumed && remapp_unplace(d))
    {
      return;
    }

  remapp_show_lists(d, 0);
}

/* The screen shown again, as it was (Shown) */

static void remapp_again(FAR struct remapp_s *d)
{
  switch (d->screen)
    {
      case REMAPP_LISTS:
        remapp_build_lists(d);
        break;

      case REMAPP_VIEW:
        remapp_build_view(d, false);
        break;

      case REMAPP_DONE:
        remapp_build_done(d, false);
        break;

      case REMAPP_EDIT:
        remapp_build_edit(d);
        break;

      case REMAPP_ADD:
        remapp_build_add(d);
        break;

      case REMAPP_NAME:
        remapp_build_name(d);
        break;

      case REMAPP_DUE:
        remapp_build_due(d);
        break;

      case REMAPP_UNREAD:
        remapp_build_unread(d);
        break;

      default:
        remapp_begin(d);
        return;
    }

  d->asking = 0;                  /* A sheet went with it */
  remapp_send(d);
}

static void remapp_event(FAR struct pnut_ui_client_s *client, int status,
                         FAR const pnut_ui_event_t *ev, FAR void *arg)
{
  FAR struct remapp_s *d = arg;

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
        d->month_first = strcmp(ev->kind.welcome.region, "US") == 0;
        if (ev->kind.welcome.reason == PNUT_UI_WELCOME_REASON_NOTIFIED)
          {
            remapp_action(d, ev->kind.welcome.action,
                          ev->kind.welcome.action_data.bytes,
                          ev->kind.welcome.action_data.size);
          }

        remapp_begin(d);
        break;

      case PNUT_UI_EVENT_INPUT_TAG:
        remapp_input(d, &ev->kind.input);
        break;

      case PNUT_UI_EVENT_PAGE_TAG:
        if (ev->kind.page.screen == d->screen &&
            (d->screen == REMAPP_VIEW || d->screen == REMAPP_DONE))
          {
            remapp_rows(d, ev->kind.page.first);
          }

        break;

      case PNUT_UI_EVENT_TEXT_TAG:
        remapp_form_text(d, &ev->kind.text);
        break;

      case PNUT_UI_EVENT_NOTIFIED_TAG:
        remapp_action(d, ev->kind.notified.action,
                      ev->kind.notified.action_data.bytes,
                      ev->kind.notified.action_data.size);
        if (d->notified != 0 && d->screen != 0)
          {
            d->asking = 0;        /* A sheet goes under it */
            remapp_notified(d, d->screen == REMAPP_DUE ? d->due_from :
                            d->screen);
          }

        break;

      case PNUT_UI_EVENT_HIDDEN_TAG:
        d->hidden = true;
        break;

      case PNUT_UI_EVENT_SHOWN_TAG:
        d->hidden = false;
        remapp_again(d);
        break;

      case PNUT_UI_EVENT_STOP_TAG:
        remapp_leave(d);          /* Its place given as it changed */
        break;

      default:
        break;
    }
}

static void remapp_opened(FAR struct pnut_ui_client_s *client, int status,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct remapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      remapp_log(d, PNUT_LOG_ERROR, "open", status);
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static void remapp_ui_state(FAR struct pnut_ui_client_s *client,
                            bool connected, FAR void *arg)
{
  FAR struct remapp_s *d = arg;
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
  in.level = 3;                   /* The Form, Choice, Date and Time */
  if (pnut_ui_open(client, &in, REMAPP_CREDIT, REMAPP_TIMEOUT,
                   remapp_opened, remapp_event, d, &d->stream) < 0)
    {
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static void remapp_alarms_state(FAR struct pnut_alarms_client_s *client,
                                bool connected, FAR void *arg)
{
  FAR struct remapp_s *d = arg;

  d->alarms_open = connected;
  if (connected)
    {
      remapp_sync(d);
    }
}

/* The phone's zone: kept, and what is shown drawn again in it */

static void remapp_timed(FAR struct pnut_time_change_reader_s *reader,
                         FAR const pnut_time_change_t *msg, FAR void *arg)
{
  FAR struct remapp_s *d = arg;
  struct pnut_tz_s tz;

  if (pnut_tz_parse(msg->rule, &tz) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "a zone's rule not read");
      return;
    }

  d->tz = tz;
  if (!d->zoned)
    {
      d->zoned = true;
      if (d->zone_wait != NULL)
        {
          pnut_timer_cancel(d->module.loop, d->zone_wait);
          d->zone_wait = NULL;
        }

      remapp_sync(d);
      remapp_begin(d);
      return;
    }

  remapp_sync(d);                 /* A day's 09:00 is the zone's */
}

static void remapp_zone_waited(FAR struct pnut_loop_s *loop,
                               FAR struct pnut_timer_s *timer,
                               FAR void *arg)
{
  FAR struct remapp_s *d = arg;

  d->zone_wait = NULL;
  if (!d->zoned)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "no zone: UTC");
      d->zoned = true;
      remapp_sync(d);
      remapp_begin(d);
    }
}

static int remapp_start(FAR struct pnut_module_s *module,
                        FAR struct pnut_loop_s *loop)
{
  FAR struct remapp_s *d = (FAR struct remapp_s *)module;
  int ret;

  /* The reminders and the lists.  A lists file that does not decode is
   * Inbox alone; a list the file lacks gives its reminders to Inbox.  A
   * read that failed otherwise (the flash, memory) is said, and nothing
   * is written nor Time's alarms changed: the next start reads again.
   */

  ret = remlists_load(&d->lists, d->lists_path);
  if (ret == -EINVAL)
    {
      remapp_log(d, PNUT_LOG_WARNING, "lists not decoded: Inbox", ret);
    }
  else if (ret < 0)
    {
      remapp_log(d, PNUT_LOG_ERROR, "lists not read", ret);
      d->unread = true;
    }

  ret = remstore_init(&d->store, d->path);
  if (ret >= 0)
    {
      d->loaded = true;
      ret = remstore_load(&d->store);
    }

  if (ret < 0)
    {
      remapp_log(d, PNUT_LOG_ERROR, "reminders not read", ret);
      d->unread = true;
    }

  if (!d->unread)
    {
      remstore_adopt(&d->store, &d->lists);
    }

  ret = pnut_alarms_connect(loop, REMAPP_ALARMS, remapp_alarms_state, d,
                            &d->alarms);
  if (ret >= 0)
    {
      ret = pnut_ui_connect(loop, REMAPP_UI, remapp_ui_state, d, &d->ui);
    }

  if (ret < 0)
    {
      return ret;
    }

  if (pnut_time_change_subscribe(loop, remapp_timed, d, &d->time) >= 0)
    {
      d->time_open = true;
    }

  if (pnut_timer_start(loop, REMAPP_ZONE_WAIT, 0, remapp_zone_waited, d,
                       &d->zone_wait) < 0)
    {
      d->zoned = true;
    }

  pnut_module_ready(module);
  return 0;
}

static void remapp_stop(FAR struct pnut_module_s *module,
                        FAR struct pnut_loop_s *loop)
{
  FAR struct remapp_s *d = (FAR struct remapp_s *)module;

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
  if (d->loaded)
    {
      remstore_free(&d->store);
      d->loaded = false;
    }
}

/* Asked to stop (it left, the system UI ended it or went, a SIGTERM): a
 * sync running is finished first, as a due reminder not handed to Time
 * (a snooze, one just added) would not alert until the app is opened
 * again; for the loop's finish time at most (CONFIG_PNUT_LIB_FINISH,
 * under the time the system UI gives its task to exit: RFC 0037).  Cut
 * short, the next start hands Time what it lacks.
 */

static int remapp_finish(FAR struct pnut_module_s *module,
                         FAR struct pnut_loop_s *loop)
{
  FAR struct remapp_s *d = (FAR struct remapp_s *)module;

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

void remapp_init(FAR struct remapp_s *d)
{
  memset(d, 0, sizeof(*d));
  d->module.name   = "reminders-app";
  d->module.start  = remapp_start;
  d->module.stop   = remapp_stop;
  d->module.finish = remapp_finish;
  d->path          = REMSTORE_PATH;
  d->lists_path    = REMLISTS_PATH;
  remlists_init(&d->lists);
  pnut_tz_parse("UTC0", &d->tz);
}

time_t remapp_now(FAR struct remapp_s *d)
{
  return d->now != NULL ? d->now() : time(NULL);
}

uint32_t remapp_today(FAR struct remapp_s *d)
{
  return remapp_local_date(&d->tz, remapp_now(d), NULL);
}

int remapp_minute(FAR struct remapp_s *d)
{
  int minute;

  remapp_local_date(&d->tz, remapp_now(d), &minute);
  return minute;
}

void remapp_send(FAR struct remapp_s *d)
{
  int ret = pnut_ui_show(&d->ui, &d->show, REMAPP_TIMEOUT, remapp_done_cb,
                         d);

  if (ret < 0)
    {
      remapp_log(d, PNUT_LOG_WARNING, "show", ret);
    }
}

void remapp_send_update(FAR struct remapp_s *d)
{
  int ret = pnut_ui_update(&d->ui, &d->update, REMAPP_TIMEOUT,
                           remapp_done_cb, d);

  if (ret < 0)
    {
      remapp_log(d, PNUT_LOG_WARNING, "update", ret);
    }
}

/* The reminders not read (no board: Messages' "Couldn't read"): Empty,
 * no Options, Back leaving; no place kept, so that the one before stays
 */

void remapp_build_unread(FAR struct remapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = REMAPP_UNREAD;
  strlcpy(in->title, _("Reminders"), sizeof(in->title));
  in->middle_off = true;
  remapp_empty(in, _("Couldn\xe2\x80\x99t read reminders"),
               _("Nothing was changed. Open Reminders again to try once "
                 "more."));
}

static void remapp_show_unread(FAR struct remapp_s *d)
{
  d->screen = REMAPP_UNREAD;
  d->asking = 0;
  remapp_build_unread(d);
  remapp_send(d);
}

/* The lists (R1): Today and Scheduled, each with its count and a line
 * about it, then the lists, Inbox first
 */

void remapp_build_lists(FAR struct remapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR const pnut_reminder_t *r;
  FAR pnut_ui_row_t *row;
  uint32_t open[REMLISTS_MAX];
  uint32_t late[REMLISTS_MAX];
  uint32_t today = remapp_today(d);
  uint32_t ntoday = 0;
  uint32_t nlate = 0;
  uint32_t nlater = 0;
  uint32_t next = 0;
  uint32_t count = remstore_count(&d->store);
  uint32_t i;
  int k;
  char date[24];

  memset(open, 0, sizeof(open));
  memset(late, 0, sizeof(late));
  for (i = 0; i < count; i++)
    {
      r = remstore_at(&d->store, i);
      if (r->completed != 0)
        {
          continue;
        }

      for (k = 0; k < d->lists.lists_count; k++)
        {
          if (d->lists.lists[k].id == r->list)
            {
              open[k]++;
              late[k] += r->due_date != 0 && r->due_date < today;
            }
        }

      if (r->due_date != 0 && r->due_date <= today)
        {
          ntoday++;
          nlate += r->due_date < today;
        }
      else if (r->due_date > today)
        {
          nlater++;
          next = next == 0 || r->due_date < next ? r->due_date : next;
        }
    }

  memset(in, 0, sizeof(*in));
  in->screen = REMAPP_LISTS;
  strlcpy(in->title, _("Reminders"), sizeof(in->title));
  strlcpy(in->middle, _("Open"), sizeof(in->middle));
  remapp_option(in, REMAPP_OPT_NEW, _("New reminder"), "n");
  remapp_option(in, REMAPP_OPT_NEW_LIST, _("New list"), "l");
  remapp_option(in, REMAPP_OPT_RENAME, _("Rename list"), "r");
  remapp_option(in, REMAPP_OPT_DELETE_LIST, _("Delete list"), "x");
  in->focus = d->focus;
  in->which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;

  row = &in->content.list.rows[0];
  row->id = REMAPP_ROW_TODAY;
  strlcpy(row->lead, "calendar", sizeof(row->lead));
  strlcpy(row->title, _("Today"), sizeof(row->title));
  if (nlate > 0)
    {
      snprintf(row->detail, sizeof(row->detail),
               NG_("%lu overdue", "%lu overdue", nlate),
               (unsigned long)nlate);
    }

  row->which_value = PNUT_UI_ROW_TEXT_TAG;
  snprintf(row->value.text, sizeof(row->value.text), "%lu",
           (unsigned long)ntoday);

  row = &in->content.list.rows[1];
  row->id = REMAPP_ROW_SCHEDULED;
  strlcpy(row->lead, "calendar", sizeof(row->lead));
  strlcpy(row->title, _("Scheduled"), sizeof(row->title));
  if (next != 0)
    {
      snprintf(row->detail, sizeof(row->detail), C_("next", "Next: %s"),
               remapp_date(next, date, sizeof(date)));
    }

  row->which_value = PNUT_UI_ROW_TEXT_TAG;
  snprintf(row->value.text, sizeof(row->value.text), "%lu",
           (unsigned long)nlater);

  for (k = 0; k < d->lists.lists_count; k++)
    {
      row = &in->content.list.rows[2 + k];
      row->id = d->lists.lists[k].id;
      strlcpy(row->lead, "reminders", sizeof(row->lead));
      strlcpy(row->title, remapp_list_name(d, row->id), sizeof(row->title));
      if (late[k] > 0)
        {
          snprintf(row->detail, sizeof(row->detail),
                   NG_("%lu overdue", "%lu overdue", late[k]),
                   (unsigned long)late[k]);
        }

      row->which_value = PNUT_UI_ROW_TEXT_TAG;
      snprintf(row->value.text, sizeof(row->value.text), "%lu",
               (unsigned long)open[k]);
    }

  in->content.list.count = 2 + d->lists.lists_count;
  in->content.list.rows_count = in->content.list.count;
}

void remapp_show_lists(FAR struct remapp_s *d, uint32_t focus)
{
  d->screen = REMAPP_LISTS;
  d->focus  = focus;
  d->lists_row = focus;
  d->asking = 0;
  remapp_build_lists(d);
  remapp_send(d);
  remapp_place(d);
}

/* A row of the view (R2) or of Done (R7): its box, the title, when it is
 * due and its list, "!!" for high priority; ticked in this visit, "Done
 * just now"
 */

void remapp_view_row(FAR struct remapp_s *d, FAR pnut_ui_row_t *row,
                     uint16_t i)
{
  FAR const struct remapp_row_s *mine = &d->rows[i];
  FAR const pnut_reminder_t *r = remstore_find(&d->store, mine->id);
  uint32_t day;
  int minute;
  char part[24];

  memset(row, 0, sizeof(*row));
  row->id = (uint32_t)mine->id;
  row->acts = true;
  row->has_box = true;
  if (r == NULL)
    {
      strlcpy(row->title, _("Deleted"), sizeof(row->title));
      return;
    }

  remapp_cut(r->title, row->title, sizeof(row->title));
  if (d->screen == REMAPP_DONE)
    {
      /* Done (Rem-Done): when it was done, its list */

      row->box = r->completed != 0;
      if (r->completed != 0)
        {
          day = remapp_local_date(&d->tz, r->completed, &minute);
          if (day == remapp_today(d))
            {
              snprintf(row->detail, sizeof(row->detail), _("Today %s"),
                       remapp_clock(minute, part, sizeof(part)));
            }
          else if (dates_days(remapp_today(d)) - dates_days(day) < 7)
            {
              remapp_day(day, row->detail, sizeof(row->detail));
            }
          else
            {
              remapp_date(day, row->detail, sizeof(row->detail));
            }
        }

      strlcat(row->detail, row->detail[0] != '\0' ? " \xc2\xb7 " : "",
              sizeof(row->detail));
      strlcat(row->detail, remapp_list_name(d, r->list),
              sizeof(row->detail));
      return;
    }

  row->box = mine->tick == REMAPP_TICK_DONE ||
             mine->tick == REMAPP_TICK_MOVED;
  if (row->box)
    {
      strlcpy(row->detail, _("Done just now"), sizeof(row->detail));
      if (d->what != REMAPP_LIST)
        {
          strlcat(row->detail, " \xc2\xb7 ", sizeof(row->detail));
          strlcat(row->detail, remapp_list_name(d, r->list),
                  sizeof(row->detail));
        }
    }
  else
    {
      remapp_due_words(d, r, d->what != REMAPP_LIST, row->detail,
                       sizeof(row->detail));
    }

  if (r->priority >= 1 && r->priority <= 4)
    {
      row->which_value = PNUT_UI_ROW_TEXT_TAG;
      strlcpy(row->value.text, "!!", sizeof(row->value.text));
    }
}

/* A view (R2): its rows, Done today's last; nothing, Empty */

void remapp_build_view(FAR struct remapp_s *d, bool fresh)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  uint16_t i;

  if (fresh)
    {
      remapp_take(d, false);
    }

  memset(in, 0, sizeof(*in));
  in->screen = REMAPP_VIEW;
  strlcpy(in->title, remapp_view_title(d), sizeof(in->title));
  if (d->what != REMAPP_LIST)
    {
      remapp_views(d, d->what == REMAPP_TODAY ? REMAPP_VIEW_TODAY :
                   REMAPP_VIEW_SCHEDULED);
    }

  remapp_option(in, REMAPP_OPT_NEW, _("New reminder"), "n");
  if (d->nrows == 0 && !remapp_has_done_row(d))
    {
      strlcpy(in->middle, _("New"), sizeof(in->middle));
      if (d->what == REMAPP_TODAY)
        {
          remapp_empty(in, _("Nothing due today"),
                       _("Reminders due today and overdue ones show "
                         "here."));
        }
      else if (d->what == REMAPP_SCHEDULED)
        {
          remapp_empty(in, _("Nothing scheduled"),
                       _("Reminders due after today show here."));
        }
      else
        {
          snprintf(in->content.empty.heading,
                   sizeof(in->content.empty.heading),
                   _("No reminders in %s"), remapp_list_name(d, d->list));
          remapp_empty(in, in->content.empty.heading,
                       _("New adds one to this list."));
        }

      return;
    }

  strlcpy(in->middle, _("Done"), sizeof(in->middle));
  remapp_option(in, REMAPP_OPT_DELETE, _("Delete reminder"), "x");
  in->which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  in->content.list.count = d->nrows + (remapp_has_done_row(d) ? 1 : 0);
  for (i = 0; i < d->nrows && i < REMAPP_PAGE; i++)
    {
      remapp_view_row(d, &in->content.list.rows[i], i);
      if ((uint32_t)d->rows[i].id == d->focus)
        {
          in->focus = d->focus;
        }
    }

  if (i < REMAPP_PAGE && remapp_has_done_row(d))
    {
      remapp_done_row(d, &in->content.list.rows[i++]);
    }

  in->content.list.rows_count = i;
}

void remapp_show_view(FAR struct remapp_s *d, uint8_t what, uint32_t list,
                      uint32_t focus)
{
  d->screen = REMAPP_VIEW;
  d->what   = what;
  d->list   = what == REMAPP_LIST ? list : 0;
  d->focus  = focus;
  d->asking = 0;
  remapp_build_view(d, true);
  remapp_send(d);
  remapp_place(d);
}

/* Done (R7): newest first, Undo on the middle softkey */

void remapp_build_done(FAR struct remapp_s *d, bool fresh)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  uint16_t i;

  if (fresh)
    {
      remapp_take(d, true);
    }

  memset(in, 0, sizeof(*in));
  in->screen = REMAPP_DONE;
  strlcpy(in->title, _("Done"), sizeof(in->title));
  if (d->done_list == 0)
    {
      remapp_views(d, REMAPP_VIEW_DONE);
    }

  if (d->nrows == 0)
    {
      in->middle_off = true;
      remapp_empty(in, _("Nothing done yet"),
                   _("Reminders you tick stay here until you delete "
                     "them."));
      return;
    }

  strlcpy(in->middle, _("Undo"), sizeof(in->middle));
  remapp_option(in, REMAPP_OPT_CLEAR, _("Delete all done"), "x");
  in->which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  in->content.list.count = d->nrows;
  for (i = 0; i < d->nrows && i < REMAPP_PAGE; i++)
    {
      remapp_view_row(d, &in->content.list.rows[i], i);
    }

  in->content.list.rows_count = i;
}

static void remapp_show_done(FAR struct remapp_s *d, uint32_t list,
                             uint8_t back)
{
  d->screen    = REMAPP_DONE;
  d->done_list = list;
  d->done_back = back;
  d->asking    = 0;
  remapp_build_done(d, true);
  remapp_send(d);
  remapp_place(d);
}

/* Due now (R6): "Due now · 16:00", the title, its list; the middle Done,
 * the snoozes in Options, Back closes
 */

void remapp_build_due(FAR struct remapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR const pnut_reminder_t *r = remstore_find(&d->store, d->due);
  FAR pnut_ui_item_t *item;
  uint32_t today = remapp_today(d);
  char part[40];

  memset(in, 0, sizeof(*in));
  in->screen = REMAPP_DUE;
  strlcpy(in->title, _("Reminder"), sizeof(in->title));
  strlcpy(in->middle, _("Done"), sizeof(in->middle));
  remapp_option(in, REMAPP_OPT_SNOOZE_10, _("Snooze 10 minutes"), "");
  remapp_option(in, REMAPP_OPT_SNOOZE_60, _("Snooze 1 hour"), "");
  remapp_option(in, REMAPP_OPT_SNOOZE_DAY,
                _("Snooze until tomorrow 09:00"), "");
  remapp_option(in, REMAPP_OPT_OPEN, _("Open reminder"), "o");
  in->focus = REMAPP_ITEM_TITLE;
  in->which_content = PNUT_UI_SHOW_REQUEST_DETAIL_TAG;
  if (r == NULL)
    {
      return;
    }

  item = &in->content.detail.items[0];
  item->id = REMAPP_ITEM_TITLE;
  if (r->due_date == today && r->has_due_time)
    {
      snprintf(item->label, sizeof(item->label), _("Due now \xc2\xb7 %s"),
               remapp_clock(r->due_time, part, sizeof(part)));
    }
  else if (r->due_date == today)
    {
      strlcpy(item->label, _("Due today"), sizeof(item->label));
    }
  else
    {
      remapp_due_words(d, r, false, item->label, sizeof(item->label));
    }

  item->which_value = PNUT_UI_ITEM_TEXT_TAG;
  remapp_cut(r->title, item->value.text, sizeof(item->value.text));

  item = &in->content.detail.items[1];
  strlcpy(item->label, _("List"), sizeof(item->label));
  item->which_value = PNUT_UI_ITEM_TEXT_TAG;
  strlcpy(item->value.text, remapp_list_name(d, r->list),
          sizeof(item->value.text));
  in->content.detail.items_count = 2;
}

static void remapp_show_due(FAR struct remapp_s *d, uint64_t id,
                            uint8_t from)
{
  d->due      = id;
  d->due_from = from;
  d->screen   = REMAPP_DUE;
  d->asking   = 0;
  remapp_build_due(d);
  remapp_send(d);
}

void remapp_build_confirm(FAR struct remapp_s *d, uint8_t asking,
                          FAR const char *question, FAR const char *detail,
                          FAR const char *confirm)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  d->asking = asking;
  memset(in, 0, sizeof(*in));
  in->screen = REMAPP_SHEET;
  in->sheet  = true;
  in->which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  remapp_cut(question, in->content.confirm.question,
             sizeof(in->content.confirm.question));
  remapp_cut(detail, in->content.confirm.detail,
             sizeof(in->content.confirm.detail));
  strlcpy(in->content.confirm.confirm, confirm,
          sizeof(in->content.confirm.confirm));
}

/* A sheet that says what happened, OK to go on */

void remapp_say(FAR struct remapp_s *d, FAR const char *question,
                FAR const char *detail)
{
  d->beneath = d->screen;
  remapp_build_confirm(d, REMAPP_ASK_SAID, question, detail, _("OK"));
  remapp_send(d);
}

/* A change not made: why */

void remapp_failed(FAR struct remapp_s *d, int ret)
{
  switch (ret)
    {
      case -ENOSPC:
        remapp_say(d, _("Reminders are full"),
                   _("The phone keeps 400 reminders, done ones included. "
                     "Delete all done to make room."));
        break;

      default:
        remapp_say(d, _("Not saved"),
                   _("The phone's storage didn't take it. Try again."));
        break;
    }
}
