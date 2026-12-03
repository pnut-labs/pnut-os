/****************************************************************************
 * pnut-os/src/apps/notes/notesapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Notes app (RFC 0037, the canvas's Notes boards, N1 and N7): a List
 * of the notes, pinned first, then the newest, each with its first line,
 * the next one and when it was written; Empty without any.  Options: New
 * note, Pin (which unpins a pinned one), Delete, which asks first.  The
 * notes are the store's (notestore.c), read and written on the loop's
 * worker, one job at a time.  A note opened, or a new one, shows that the
 * editor is still to come, until it is built (the Editor template, N4).
 * A note's text and title are never logged (RFC 0026).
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

#include "notesapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NOTESAPP_CREDIT   8
#define NOTESAPP_TIMEOUT  5000
#define NOTESAPP_LEVEL    1       /* List, Empty and Confirm: level 1 */

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void notesapp_list(FAR struct notesapp_s *d);
static void notesapp_next(FAR struct notesapp_s *d);
static void notesapp_failed(FAR struct notesapp_s *d);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The system UI answered a request: a refusal is logged */

static void notesapp_done(FAR struct pnut_ui_client_s *client, int status,
                          FAR const pnut_ui_reply_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct notesapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "ui refused: %d, %u", status,
               err != NULL ? (unsigned)err->code : 0);
    }
}

static void notesapp_send(FAR struct notesapp_s *d)
{
  int ret = pnut_ui_show(&d->ui, &d->show, NOTESAPP_TIMEOUT, notesapp_done,
                         d);

  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "show: %d", ret);
    }
}

/* Leave: the app is done; its loop stops once the system UI answers */

static void notesapp_left(FAR struct pnut_ui_client_s *client, int status,
                          FAR const pnut_ui_reply_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct notesapp_s *d = arg;

  pnut_loop_stop(d->module.loop, d->ret);
}

static void notesapp_leave(FAR struct notesapp_s *d)
{
  pnut_ui_leave_request_t in;

  if (d->leaving)
    {
      return;
    }

  d->leaving = true;
  memset(&in, 0, sizeof(in));
  if (pnut_ui_leave(&d->ui, &in, NOTESAPP_TIMEOUT, notesapp_left, d) < 0)
    {
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static void notesapp_option(FAR pnut_ui_show_request_t *in, uint32_t id,
                            FAR const char *label, FAR const char *letter)
{
  FAR pnut_ui_option_t *o = &in->options[in->options_count++];

  o->id = id;
  strlcpy(o->label, label, sizeof(o->label));
  strlcpy(o->letter, letter, sizeof(o->letter));
}

/* A note's title as a row and a Confirm name it: its first line, or its
 * file's name for one with no text
 */

static FAR const char *notesapp_title(FAR const struct notes_entry_s *e)
{
  return e->title[0] != '\0' ? e->title : e->name;
}

/* The list shown, as the notes are now */

static void notesapp_show_list(FAR struct notesapp_s *d)
{
  notesapp_build_list(d);
  d->screen = NOTESAPP_LIST;
  notesapp_send(d);
}

/* Back to the list: shown now, or once the notes being read again are */

static void notesapp_to_list(FAR struct notesapp_s *d)
{
  d->screen = NOTESAPP_LIST;
  if (d->job == NOTES_LIST)
    {
      return;                     /* notesapp_listed() shows it */
    }

  if (!d->listed || d->unreadable)
    {
      notesapp_list(d);
      return;
    }

  notesapp_show_list(d);
}

/* A page of rows the system UI asked for: from the notes listed */

static void notesapp_rows(FAR struct notesapp_s *d, uint32_t first)
{
  FAR pnut_ui_rows_request_t *in = &d->rows;
  uint32_t i;

  memset(in, 0, sizeof(*in));
  in->screen = NOTESAPP_LIST;
  in->first = first;
  for (i = first; i < d->store.count && in->rows_count < NOTESAPP_ROWS;
       i++)
    {
      notesapp_row(d, &in->rows[in->rows_count++], (uint16_t)i);
    }

  if (pnut_ui_rows(&d->ui, in, NOTESAPP_TIMEOUT, notesapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "rows not sent");
    }
}

/* The notes listed: shown when the list is the screen (or none is yet),
 * a page owed answered, then the next job
 */

static void notesapp_listed(FAR struct notes_s *n, int ret, FAR void *arg)
{
  FAR struct notesapp_s *d = arg;

  d->job = 0;
  d->gen = d->gen % NOTESAPP_GEN_MAX + 1;
  d->listed = true;
  d->unreadable = ret < 0;
  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "list: %d", ret);
    }

  if (d->relist)
    {
      d->relist = false;          /* Changed meanwhile: read again */
      notesapp_list(d);
      return;
    }

  if (!d->leaving && (d->screen == 0 || d->screen == NOTESAPP_LIST))
    {
      notesapp_show_list(d);
      notesapp_failed(d);
    }

  if (d->page_owed)
    {
      d->page_owed = false;
      notesapp_rows(d, d->page_first);
    }

  notesapp_next(d);
}

/* List the notes, or once the job out is done */

static void notesapp_list(FAR struct notesapp_s *d)
{
  int ret;

  if (d->job != 0)
    {
      d->relist = true;
      return;
    }

  ret = notes_start_list(d->module.loop, &d->store, notesapp_listed, d);
  if (ret < 0)
    {
      notesapp_listed(&d->store, ret, d);
      return;
    }

  d->job = NOTES_LIST;
}

/* A pin or a delete that failed, said over the list once it is shown
 * again: the note may have changed all the same (notestore.h)
 */

static void notesapp_failed(FAR struct notesapp_s *d)
{
  uint8_t op = d->failed;

  d->failed = 0;
  if (op == 0 || d->screen != NOTESAPP_LIST || d->leaving)
    {
      return;
    }

  notesapp_build_confirm(d, NOTESAPP_OPT_FAILED,
                         op == NOTES_PIN ? _("Couldn\xe2\x80\x99t pin the "
                                             "note") :
                                           _("Couldn\xe2\x80\x99t delete "
                                             "the note"),
                         d->failed_ret == -ENOSPC ?
                         _("The phone\xe2\x80\x99s storage is full.") :
                         _("Try again in a moment."), _("OK"));
  notesapp_send(d);
}

static void notesapp_fail(FAR struct notesapp_s *d, uint8_t op, int ret)
{
  pnut_log(&d->module, PNUT_LOG_WARNING, "%s: %d",
           op == NOTES_PIN ? "pin" : "delete", ret);
  d->failed = op;
  d->failed_ret = ret;
}

/* A pin or a delete done: the notes read again */

static void notesapp_op_done(FAR struct notes_s *n, int ret, FAR void *arg)
{
  FAR struct notesapp_s *d = arg;
  uint8_t op = d->job;

  d->job = 0;
  if (ret < 0)
    {
      notesapp_fail(d, op, ret);
    }

  notesapp_list(d);
}

/* The next job: a pin or a delete waiting, then a list asked for */

static void notesapp_next(FAR struct notesapp_s *d)
{
  uint8_t op = d->op;
  int ret;

  if (d->job != 0 || d->leaving)
    {
      return;
    }

  if (op != 0)
    {
      d->op = 0;
      ret = op == NOTES_PIN ?
            notes_start_pin(d->module.loop, &d->store, d->op_name,
                            d->op_pinned, notesapp_op_done, d) :
            notes_start_delete(d->module.loop, &d->store, d->op_name,
                               notesapp_op_done, d);
      if (ret < 0)
        {
          notesapp_fail(d, op, ret);
          notesapp_list(d);
          return;
        }

      d->job = op;
      return;
    }

  if (d->relist)
    {
      d->relist = false;
      notesapp_list(d);
    }
}

/* A pin or a delete asked for: done once the job out is; one waits at a
 * time, as the owner can ask no faster (a Confirm, or a pin's redraw)
 */

static void notesapp_op(FAR struct notesapp_s *d, uint8_t op,
                        FAR const char *name, bool pinned)
{
  if (d->op != 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "busy: dropped");
      return;
    }

  d->op = op;
  d->op_pinned = pinned;
  strlcpy(d->op_name, name, sizeof(d->op_name));
  notesapp_next(d);
}

/* A note opened, or a new one (name NULL) */

static void notesapp_open(FAR struct notesapp_s *d, FAR const char *name,
                          FAR const char *title)
{
  strlcpy(d->open, name != NULL ? name : "", sizeof(d->open));
  strlcpy(d->open_title, title != NULL ? title : "",
          sizeof(d->open_title));
  if (name != NULL)
    {
      strlcpy(d->focus, name, sizeof(d->focus));  /* Back: there */
    }

  notesapp_build_note(d);
  d->screen = NOTESAPP_NOTE;
  notesapp_send(d);
}

/* List > Options > Delete: the Confirm names the note */

static void notesapp_ask_delete(FAR struct notesapp_s *d, int i)
{
  FAR const struct notes_entry_s *e = &d->store.entries[i];
  char question[sizeof(((FAR pnut_ui_confirm_t *)0)->question)];

  snprintf(question, sizeof(question), _("Delete %s?"),
           notesapp_title(e));
  notesapp_build_confirm(d, NOTESAPP_OPT_DELETE, question,
                         _("The note is removed from this phone. This "
                           "can\xe2\x80\x99t be undone."), _("Delete"));
  strlcpy(d->subject, e->name, sizeof(d->subject));
  notesapp_send(d);
}

/* The owner confirmed a delete: the focus goes to the note after it (or
 * before, for the last), then it is deleted
 */

static void notesapp_delete(FAR struct notesapp_s *d)
{
  int i = d->job == NOTES_LIST ? -1 : notes_find(&d->store, d->subject);

  if (i >= 0 && i + 1 < d->store.count)
    {
      strlcpy(d->focus, d->store.entries[i + 1].name, sizeof(d->focus));
    }
  else if (i > 0)
    {
      strlcpy(d->focus, d->store.entries[i - 1].name, sizeof(d->focus));
    }

  notesapp_op(d, NOTES_DELETE, d->subject, false);
}

static void notesapp_input(FAR struct notesapp_s *d,
                           FAR const pnut_ui_input_t *in)
{
  FAR const struct notes_entry_s *e;
  int i;

  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_BACK:
        if (in->screen == NOTESAPP_NOTE)
          {
            notesapp_to_list(d);
          }
        else
          {
            notesapp_leave(d);
          }

        break;

      case PNUT_UI_INPUT_ACTION_ROW_OPENED:
        i = in->screen == NOTESAPP_LIST ? notesapp_index(d, in->row) : -1;
        if (i >= 0)
          {
            e = &d->store.entries[i];
            notesapp_open(d, e->name, notesapp_title(e));
          }

        break;

      case PNUT_UI_INPUT_ACTION_MIDDLE:
        if (in->screen == NOTESAPP_LIST && d->listed && !d->unreadable)
          {
            notesapp_open(d, NULL, NULL);       /* Empty's New */
          }

        break;

      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
        if (in->screen != NOTESAPP_LIST)
          {
            break;
          }

        if (in->option == NOTESAPP_OPT_NEW)
          {
            notesapp_open(d, NULL, NULL);
            break;
          }

        i = notesapp_index(d, in->row);
        if (i < 0)
          {
            break;
          }

        e = &d->store.entries[i];
        if (in->option == NOTESAPP_OPT_PIN)
          {
            strlcpy(d->focus, e->name, sizeof(d->focus));
            notesapp_op(d, NOTES_PIN, e->name, !e->pinned);
          }
        else if (in->option == NOTESAPP_OPT_DELETE)
          {
            notesapp_ask_delete(d, i);
          }

        break;

      case PNUT_UI_INPUT_ACTION_CONFIRMED:
        if (in->screen == NOTESAPP_SHEET &&
            d->asking == NOTESAPP_OPT_DELETE)
          {
            notesapp_delete(d);
          }

        d->asking = 0;
        break;

      case PNUT_UI_INPUT_ACTION_CANCELLED:
        d->asking = 0;
        break;

      default:
        break;
    }
}

/* The screen it is on, shown again (Shown); the notes read again if they
 * could not be
 */

static void notesapp_again(FAR struct notesapp_s *d)
{
  if (d->screen == NOTESAPP_NOTE)
    {
      notesapp_build_note(d);
      notesapp_send(d);
    }
  else if (d->screen == NOTESAPP_LIST)
    {
      notesapp_to_list(d);
    }
}

static void notesapp_event(FAR struct pnut_ui_client_s *client, int status,
                           FAR const pnut_ui_event_t *ev, FAR void *arg)
{
  FAR struct notesapp_s *d = arg;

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
        if (!d->welcomed)
          {
            d->welcomed = true;
            notesapp_list(d);
          }

        break;

      case PNUT_UI_EVENT_INPUT_TAG:
        notesapp_input(d, &ev->kind.input);
        break;

      case PNUT_UI_EVENT_PAGE_TAG:
        if (ev->kind.page.screen != NOTESAPP_LIST)
          {
            break;
          }

        if (d->job == NOTES_LIST)
          {
            d->page_owed = true;  /* Answered once listed */
            d->page_first = ev->kind.page.first;
          }
        else
          {
            notesapp_rows(d, ev->kind.page.first);
          }

        break;

      case PNUT_UI_EVENT_HIDDEN_TAG:
        d->hidden = true;
        break;

      case PNUT_UI_EVENT_SHOWN_TAG:
        d->hidden = false;
        notesapp_again(d);
        break;

      case PNUT_UI_EVENT_STOP_TAG:
        notesapp_leave(d);
        break;

      default:
        break;
    }
}

static void notesapp_opened(FAR struct pnut_ui_client_s *client, int status,
                            FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct notesapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_ERROR, "open: %d", status);
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static void notesapp_ui_state(FAR struct pnut_ui_client_s *client,
                              bool connected, FAR void *arg)
{
  FAR struct notesapp_s *d = arg;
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
  in.level = NOTESAPP_LEVEL;
  if (pnut_ui_open(client, &in, NOTESAPP_CREDIT, NOTESAPP_TIMEOUT,
                   notesapp_opened, notesapp_event, d, &d->stream) < 0)
    {
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static int notesapp_start(FAR struct pnut_module_s *module,
                          FAR struct pnut_loop_s *loop)
{
  FAR struct notesapp_s *d = (FAR struct notesapp_s *)module;
  int ret;

  ret = pnut_ui_connect(loop, NOTESAPP_UI, notesapp_ui_state, d, &d->ui);
  if (ret < 0)
    {
      return ret;
    }

  pnut_module_ready(module);
  return 0;
}

static void notesapp_stop(FAR struct pnut_module_s *module,
                          FAR struct pnut_loop_s *loop)
{
  FAR struct notesapp_s *d = (FAR struct notesapp_s *)module;

  pnut_ui_disconnect(&d->ui);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void notesapp_init(FAR struct notesapp_s *d, FAR const char *dir)
{
  memset(d, 0, sizeof(*d));
  d->module.name  = "notes-app";
  d->module.start = notesapp_start;
  d->module.stop  = notesapp_stop;
  notes_init(&d->store, dir);     /* A path too long: NOTES_DIR's isn't */
}

void notesapp_row(FAR struct notesapp_s *d, FAR pnut_ui_row_t *row,
                  uint16_t i)
{
  FAR const struct notes_entry_s *e = &d->store.entries[i];

  memset(row, 0, sizeof(*row));
  row->id = (d->gen << NOTESAPP_ROW_BITS) | (i + 1);
  strlcpy(row->lead, e->pinned ? "pin" : "notes", sizeof(row->lead));
  strlcpy(row->title, notesapp_title(e), sizeof(row->title));
  strlcpy(row->detail, e->preview, sizeof(row->detail));
  row->which_value = PNUT_UI_ROW_AT_TAG;
  row->value.at = e->modified;
}

int notesapp_index(FAR struct notesapp_s *d, uint32_t row)
{
  uint32_t i = (row & ((1 << NOTESAPP_ROW_BITS) - 1)) - 1;

  /* Not while the notes are listed again: their entries are the
   * worker's
   */

  if (d->job == NOTES_LIST || (row >> NOTESAPP_ROW_BITS) != d->gen ||
      i >= d->store.count)
    {
      return -1;
    }

  return (int)i;
}

void notesapp_build_list(FAR struct notesapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_list_t *list = &in->content.list;
  int focus = d->focus[0] != '\0' ? notes_find(&d->store, d->focus) : -1;
  uint16_t i;

  memset(in, 0, sizeof(*in));
  in->screen = NOTESAPP_LIST;
  strlcpy(in->title, _("Notes"), sizeof(in->title));

  if (d->unreadable || d->store.count == 0)
    {
      in->which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
      strlcpy(in->content.empty.icon, "notes",
              sizeof(in->content.empty.icon));
      if (d->unreadable)
        {
          in->middle_off = true;
          strlcpy(in->content.empty.heading,
                  _("Couldn\xe2\x80\x99t read notes"),
                  sizeof(in->content.empty.heading));
          strlcpy(in->content.empty.text,
                  _("They are read again when you come back."),
                  sizeof(in->content.empty.text));
        }
      else
        {
          strlcpy(in->middle, _("New"), sizeof(in->middle));
          strlcpy(in->content.empty.heading, _("No notes"),
                  sizeof(in->content.empty.heading));
          strlcpy(in->content.empty.text,
                  _("Notes you write are kept here."),
                  sizeof(in->content.empty.text));
        }

      return;
    }

  notesapp_option(in, NOTESAPP_OPT_NEW, _("New note"), "n");
  notesapp_option(in, NOTESAPP_OPT_PIN, _("Pin"), "p");
  notesapp_option(in, NOTESAPP_OPT_DELETE, _("Delete"), "x");

  in->which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  list->count = d->store.count;
  for (i = 0; i < d->store.count && i < NOTESAPP_ROWS; i++)
    {
      notesapp_row(d, &list->rows[i], i);
    }

  list->rows_count = i;
  if (focus >= 0 && focus < NOTESAPP_ROWS)
    {
      in->focus = list->rows[focus].id;
    }
}

void notesapp_build_confirm(FAR struct notesapp_s *d, uint32_t option,
                            FAR const char *question,
                            FAR const char *detail,
                            FAR const char *confirm)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  d->asking = option;
  memset(in, 0, sizeof(*in));
  in->screen = NOTESAPP_SHEET;
  in->sheet = true;
  in->which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  strlcpy(in->content.confirm.question, question,
          sizeof(in->content.confirm.question));
  strlcpy(in->content.confirm.detail, detail,
          sizeof(in->content.confirm.detail));
  strlcpy(in->content.confirm.confirm, confirm,
          sizeof(in->content.confirm.confirm));
}

/* TODO(N4): the Editor (the Editor template and the Text call), in place
 * of this: a note opened or a new one says the editor is still to come
 */

void notesapp_build_note(FAR struct notesapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR const char *title = d->open_title[0] != '\0' ? d->open_title :
                          _("New note");

  memset(in, 0, sizeof(*in));
  in->screen = NOTESAPP_NOTE;
  strlcpy(in->title, title, sizeof(in->title));
  in->middle_off = true;
  in->which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
  strlcpy(in->content.empty.icon, "notes", sizeof(in->content.empty.icon));
  strlcpy(in->content.empty.heading, title,
          sizeof(in->content.empty.heading));
  strlcpy(in->content.empty.text,
          _("Writing and editing come with the editor, still being "
            "built."), sizeof(in->content.empty.text));
}
