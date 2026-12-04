/****************************************************************************
 * pnut-os/src/apps/notes/notesapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Notes app (RFC 0037, the canvas's Notes boards, N1, N3, N4 and
 * N7): a List of the notes, pinned first, then the newest, each with its
 * first line, the next one and when it was written; Empty without any.
 * Options: New note, Pin (which unpins a pinned one), Delete, which asks
 * first.  The notes are the store's (notestore.c), read and written on
 * the loop's worker, one job at a time.
 *
 * A note opened is read in the Editor's read-only mode (N3, choice 1B),
 * its middle Edit typing it (N4), raw Markdown; New note types a new one.
 * The Editor sends its text up after a pause in typing, on Done and
 * before it goes (edtext.c reads it back): each saved at once, a save
 * after the one before, so that a note is kept at every pause (Note-Spec).
 * Done shows the note read; Cancel, typed into, asks first, then puts the
 * note back as it was opened (a new one's file deleted).  A save that
 * fails says so under the text.  Its place is its resume token: the note,
 * read or typed, and where typing was.  Stop waits for the last text to
 * be saved.  A note's text, title and file name are never logged
 * (RFC 0026).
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
#define NOTESAPP_LEVEL    4       /* The Editor: catalogue level 4 */

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void notesapp_list(FAR struct notesapp_s *d);
static void notesapp_next(FAR struct notesapp_s *d);
static void notesapp_failed(FAR struct notesapp_s *d);
static void notesapp_pump(FAR struct notesapp_s *d);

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

/* Its place, for the system UI to give back if the app is stopped behind
 * (RFC 0037): the note read or typed (a new one not saved yet: only that
 * it was new), where typing was; nothing for the list
 */

static void notesapp_place(FAR struct notesapp_s *d)
{
  FAR pnut_ui_resume_request_t *in = &d->resume;
  size_t len = strlen(d->open);
  uint32_t cursor = UINT32_MAX;
  uint8_t mode = 0;
  int i;

  memset(in, 0, sizeof(*in));
  if (d->screen == NOTESAPP_READ && len > 0)
    {
      mode = NOTESAPP_PLACE_READ;
    }
  else if (d->screen == NOTESAPP_NOTE)
    {
      mode = len > 0 ? NOTESAPP_PLACE_EDIT : NOTESAPP_PLACE_NEW;
      cursor = d->has_cursor ? d->cursor : UINT32_MAX;
    }

  if (mode != 0)
    {
      in->token.bytes[0] = mode;
      for (i = 0; i < 4; i++)
        {
          in->token.bytes[1 + i] = (uint8_t)(cursor >> (8 * i));
        }

      memcpy(in->token.bytes + NOTESAPP_PLACE_HEAD, d->open, len);
      in->token.size = NOTESAPP_PLACE_HEAD + len;
    }

  if (pnut_ui_resume(&d->ui, in, NOTESAPP_TIMEOUT, notesapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "place not kept");
    }
}

/* The note a resume token names, asked to be opened as it was; false for
 * none (the list), or one that does not hold together
 */

static bool notesapp_unplace(FAR struct notesapp_s *d,
                             FAR const pnut_ui_welcome_token_t *token)
{
  size_t len;
  uint8_t mode;
  int i;

  if (token->size < NOTESAPP_PLACE_HEAD ||
      token->size > NOTESAPP_PLACE_HEAD + NOTES_NAME_MAX)
    {
      return false;
    }

  mode = token->bytes[0];
  len  = token->size - NOTESAPP_PLACE_HEAD;
  if ((mode != NOTESAPP_PLACE_READ && mode != NOTESAPP_PLACE_EDIT &&
       mode != NOTESAPP_PLACE_NEW) ||
      (mode == NOTESAPP_PLACE_NEW) != (len == 0) ||
      memchr(token->bytes + NOTESAPP_PLACE_HEAD, '\0', len) != NULL ||
      memchr(token->bytes + NOTESAPP_PLACE_HEAD, '/', len) != NULL)
    {
      return false;
    }

  d->want = mode;
  memcpy(d->want_name, token->bytes + NOTESAPP_PLACE_HEAD, len);
  d->want_name[len] = '\0';
  d->want_cursor = 0;
  for (i = 0; i < 4; i++)
    {
      d->want_cursor |= (uint32_t)token->bytes[1 + i] << (8 * i);
    }

  return true;
}

/* The list shown, as the notes are now */

static void notesapp_show_list(FAR struct notesapp_s *d)
{
  notesapp_build_list(d);
  d->screen = NOTESAPP_LIST;
  notesapp_send(d);
}

/* Back to the list: shown now, or once the notes are read again (they
 * could not be, or a note was saved since), focused on the note left
 */

static void notesapp_to_list(FAR struct notesapp_s *d)
{
  if (d->open[0] != '\0')
    {
      strlcpy(d->focus, d->open, sizeof(d->focus));
    }

  d->screen = NOTESAPP_LIST;
  d->owed   = 0;
  notesapp_place(d);
  if (d->job == NOTES_LIST)
    {
      return;                     /* notesapp_listed() shows it */
    }

  if (!d->listed || d->unreadable || d->stale)
    {
      d->stale = false;
      notesapp_list(d);
      return;
    }

  notesapp_show_list(d);
  notesapp_failed(d);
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

  notesapp_pump(d);
}

/* List the notes, or once the job out is done and the saves waiting
 * (after a Discard, say) are
 */

static void notesapp_list(FAR struct notesapp_s *d)
{
  int ret;

  if (d->job != 0 || d->save != 0)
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

/* A job that failed, said over the list (or the note read) once it is
 * shown again: a pin's or a delete's note may have changed all the same
 * (notestore.h); a note that could not be opened; Discard that could not
 * put a note back
 */

static void notesapp_failed(FAR struct notesapp_s *d)
{
  FAR const char *question;
  FAR const char *detail;
  uint8_t op = d->failed;

  if (op == 0 || d->leaving ||
      (d->screen != NOTESAPP_LIST && d->screen != NOTESAPP_READ) ||
      (d->screen == NOTESAPP_READ && op != NOTES_SAVE))
    {
      return;
    }

  d->failed = 0;
  detail = d->failed_ret == -ENOSPC ?
           _("The phone\xe2\x80\x99s storage is full.") :
           _("Try again in a moment.");
  switch (op)
    {
      case NOTES_PIN:
        question = _("Couldn\xe2\x80\x99t pin the note");
        break;

      case NOTES_DELETE:
        question = _("Couldn\xe2\x80\x99t delete the note");
        break;

      case NOTES_READ:
        question = _("Couldn\xe2\x80\x99t open the note");
        if (d->failed_ret == -EFBIG)
          {
            detail = _("A note holds 32 KB at most.");
          }

        break;

      default:
        question = _("Couldn\xe2\x80\x99t discard the changes");
        detail = _("The note keeps them.");
        break;
    }

  notesapp_build_confirm(d, NOTESAPP_OPT_FAILED, question, detail, _("OK"));
  notesapp_send(d);
}

static void notesapp_fail(FAR struct notesapp_s *d, uint8_t op, int ret)
{
  pnut_log(&d->module, PNUT_LOG_WARNING, "%s: %d",
           op == NOTES_PIN ? "pin" : op == NOTES_DELETE ? "delete" :
           op == NOTES_READ ? "read" : "discard", ret);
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
  notesapp_pump(d);
}

/* The note's text read: shown as asked, typed or read; a note gone gives
 * the list, read again; one that could not be read, the list and why
 */

static void notesapp_read_done(FAR struct notes_s *n, int ret,
                               FAR void *arg)
{
  FAR struct notesapp_s *d = arg;

  d->job = 0;
  if (d->read_job_epoch != d->epoch || d->leaving)
    {
      notesapp_pump(d);           /* Another note asked meanwhile */
      return;
    }

  if (ret < 0)
    {
      if (ret != -ENOENT)
        {
          notesapp_fail(d, NOTES_READ, ret);
        }

      d->open[0] = '\0';
      d->stale   = true;
      notesapp_to_list(d);
      notesapp_pump(d);
      return;
    }

  d->orig_len = n->job.len;
  notes_title(d->orig, d->orig_len, d->open_title);
  d->owed = d->read_mode == NOTESAPP_PLACE_READ ? NOTESAPP_READ :
                                                  NOTESAPP_NOTE;
  notesapp_pump(d);
}

/* The line under the Editor: why the text was not saved, or its keys */

static void notesapp_line(FAR struct notesapp_s *d, FAR const char *line)
{
  if (d->screen != NOTESAPP_NOTE)
    {
      return;
    }

  memset(&d->update, 0, sizeof(d->update));
  d->update.screen = NOTESAPP_NOTE;
  d->update.which_change = PNUT_UI_UPDATE_REQUEST_LINE_TAG;
  strlcpy(d->update.change.line, line, sizeof(d->update.change.line));
  d->line_set = line[0] != '\0';
  if (pnut_ui_update(&d->ui, &d->update, NOTESAPP_TIMEOUT, notesapp_done,
                     d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "line not sent");
    }
}

/* A save of the Editor's text that failed, said under it (Done stays in
 * the Editor).  A note emptied is not saved: nothing said after a pause;
 * on Done, a new one never saved is left, nothing kept.
 */

static void notesapp_save_failed(FAR struct notesapp_s *d, int ret,
                                 bool done)
{
  if (ret == -ENODATA && !done)
    {
      return;
    }

  if (ret == -ENODATA && d->open[0] == '\0')
    {
      notesapp_to_list(d);
      return;
    }

  notesapp_line(d, ret == -ENOSPC ? _("Not saved: no room") :
                   ret == -EFBIG ? _("Full: a note holds 32 KB") :
                   ret == -ENODATA ? _("Not saved: a note can\xe2\x80\x99t "
                                       "be empty") :
                   _("Not saved: try again"));
}

/* A save done: the Editor's text (its note's file named as it is now, a
 * new one's made), or Discard's.  What the owner sees follows only when
 * it is still for the opening the save was asked in: Done's Reading, or
 * why it failed.  A text saved while the note is read (typed after Done,
 * sent up as the Editor gave way to Reading) is the note's too: Reading
 * shows it.
 */

static void notesapp_saved(FAR struct notes_s *n, int ret, FAR void *arg)
{
  FAR struct notesapp_s *d = arg;
  bool current = d->saving_epoch == d->epoch && !d->leaving;
  uint8_t what = d->saving;

  d->job    = 0;
  d->saving = 0;
  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "save: %d", ret);
    }

  if (what == NOTESAPP_SAVE_DISCARD)
    {
      if (ret < 0)
        {
          notesapp_fail(d, NOTES_SAVE, ret);
          notesapp_failed(d);
        }
      else if (d->created)
        {
          d->open[0] = '\0';      /* The new note's file deleted */
          d->created = false;
          d->changed = false;
        }
      else
        {
          strlcpy(d->open, n->job.name, sizeof(d->open));
          d->changed = false;
        }

      d->stale = true;
      notesapp_pump(d);
      return;
    }

  if (ret == OK)
    {
      d->created = d->created || d->open[0] == '\0';
      d->changed = true;
      d->stale   = true;
      strlcpy(d->open, n->job.name, sizeof(d->open));
    }

  if (current && ret == OK)
    {
      if (d->line_set)
        {
          notesapp_line(d, "");
        }

      if (d->saving_done || d->screen == NOTESAPP_READ)
        {
          d->adopt   = true;      /* Its text, the note's now */
          d->screen  = NOTESAPP_READ;
          d->owed    = NOTESAPP_READ;
        }
      else
        {
          notesapp_place(d);      /* Its file's name, where typing was */
        }
    }
  else if (current)
    {
      notesapp_save_failed(d, ret, d->saving_done);
    }

  notesapp_pump(d);
}

/* The save waiting started: the Editor's newest text, under the note's
 * file (a new one's made); or Discard's: a new note's file deleted, a
 * note that changed put back as it was opened, or nothing to do
 */

static void notesapp_save_start(FAR struct notesapp_s *d)
{
  FAR const char *name = d->open[0] != '\0' ? d->open : NULL;
  uint8_t what = d->save;
  int ret;

  d->save         = 0;
  d->saving       = what;
  d->saving_epoch = d->save_epoch;
  d->saving_done  = d->save_done;
  d->save_done    = false;
  if (what == NOTESAPP_SAVE_TEXT)
    {
      ret = notes_start_save(d->module.loop, &d->store, name, d->text,
                             d->text_len, notesapp_saved, d);
    }
  else if (d->created && name != NULL)
    {
      ret = notes_start_delete(d->module.loop, &d->store, name,
                               notesapp_saved, d);
    }
  else if (d->changed && name != NULL)
    {
      ret = notes_start_save(d->module.loop, &d->store, name, d->orig,
                             d->orig_len, notesapp_saved, d);
    }
  else
    {
      d->saving = 0;              /* Nothing was saved: nothing to undo */
      return;
    }

  if (ret < 0)
    {
      d->job = NOTES_SAVE;
      notesapp_saved(&d->store, ret, d);
      return;
    }

  d->job = NOTES_SAVE;
}

/* The next job: a save first (the owner's text), then a note to read,
 * then a pin or a delete waiting, then a list asked for.  Stopping: the
 * saves alone.
 */

static void notesapp_next(FAR struct notesapp_s *d)
{
  uint8_t op = d->op;
  int ret;

  if (d->job != 0 || d->leaving)
    {
      return;
    }

  /* The Editor's text, once read whole (the save reads it) */

  if (d->save != 0)
    {
      if (d->save == NOTESAPP_SAVE_TEXT && d->ed.reading)
        {
          return;
        }

      notesapp_save_start(d);
      if (d->job != 0)
        {
          return;
        }
    }

  if (d->stopping)
    {
      return;
    }

  /* A note's text, read into orig once it is not being written */

  if (d->read_owed)
    {
      if (d->ed.writing)
        {
          return;
        }

      d->read_owed = false;
      d->read_job_epoch = d->epoch;
      ret = notes_start_read(d->module.loop, &d->store, d->open, d->orig,
                             sizeof(d->orig), notesapp_read_done, d);
      d->job = NOTES_READ;
      if (ret < 0)
        {
          notesapp_read_done(&d->store, ret, d);
        }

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
  notesapp_pump(d);
}

/* The Editor's texts all saved, none waiting: another note may be opened,
 * the app may leave
 */

static bool notesapp_settled(FAR struct notesapp_s *d)
{
  return !d->ev_waiting && !d->ed.reading && d->save == 0 &&
         d->saving == 0;
}

/* A note asked to be opened (a NOTESAPP_PLACE_*; name for one to read),
 * once the one before is settled
 */

static void notesapp_want(FAR struct notesapp_s *d, uint8_t mode,
                          FAR const char *name)
{
  d->want = mode;
  strlcpy(d->want_name, name != NULL ? name : "", sizeof(d->want_name));
  d->want_cursor = UINT32_MAX;
  notesapp_pump(d);
}

/* ... opened: a new opening (texts of the one before are dropped); a note
 * read first, a new one typed at once
 */

static void notesapp_open(FAR struct notesapp_s *d)
{
  uint8_t mode = d->want;

  d->want = 0;
  d->epoch++;
  d->created    = false;
  d->changed    = false;
  d->latest     = false;
  d->adopt      = false;
  d->line_set   = false;
  d->owed       = 0;
  d->has_cursor = d->want_cursor != UINT32_MAX;
  d->cursor     = d->has_cursor ? d->want_cursor : 0;
  strlcpy(d->open, d->want_name, sizeof(d->open));
  d->open_title[0] = '\0';
  if (mode == NOTESAPP_PLACE_NEW)
    {
      d->orig_len = 0;
      d->orig[0]  = '\0';
      d->screen   = NOTESAPP_NOTE;
      d->owed     = NOTESAPP_NOTE;
      return;
    }

  strlcpy(d->focus, d->open, sizeof(d->focus));  /* Back: there */
  d->screen    = mode == NOTESAPP_PLACE_EDIT ? NOTESAPP_NOTE :
                                               NOTESAPP_READ;
  d->read_owed = true;
  d->read_mode = mode;
}

/* The text saved for Reading taken as the note's, as if opened so: what
 * Reading shows, Edit types and Discard puts back.  Done once its text is
 * not being written down (Reading's own, say), before another is read.
 */

static void notesapp_adopt(FAR struct notesapp_s *d)
{
  d->adopt = false;
  memcpy(d->orig, d->text, d->text_len + 1);
  d->orig_len   = d->text_len;
  d->latest     = false;
  d->has_cursor = false;
  d->changed    = false;
  d->created    = false;
  notes_title(d->orig, d->orig_len, d->open_title);
}

/* The note read (N3): its text as opened, or as adopted since */

static void notesapp_show_reading(FAR struct notesapp_s *d)
{
  int ret;

  notesapp_build_reading(d);
  d->screen = NOTESAPP_READ;
  ret = edtext_show(&d->ed, &d->show, d->orig, d->orig_len);
  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "reading: %d", ret);
    }

  notesapp_place(d);
}

/* The note typed (N4): its newest text, or as opened */

static void notesapp_show_note(FAR struct notesapp_s *d)
{
  int ret;

  notesapp_build_note(d);
  d->screen    = NOTESAPP_NOTE;
  d->line_set  = false;
  d->cancelled = false;           /* Its texts taken again */
  ret = edtext_show(&d->ed, &d->show, d->latest ? d->text : d->orig,
                    d->latest ? d->text_len : d->orig_len);
  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "editor: %d", ret);
    }

  notesapp_place(d);
}

/* What waits, done as soon as it can be, in turn: a text saved for
 * Reading adopted, then a text sent up read (each once nothing is written
 * or read, nor saved from text); the next job; a note opened; a screen
 * owed shown (once its text is settled); the app left when Stop came
 */

static void notesapp_step(FAR struct notesapp_s *d)
{
  if (d->leaving)
    {
      return;
    }

  if (d->adopt && !edtext_busy(&d->ed))
    {
      notesapp_adopt(d);
    }

  if (d->ev_waiting && !edtext_busy(&d->ed) &&
      d->saving != NOTESAPP_SAVE_TEXT)
    {
      d->ev_waiting = false;
      if (d->ev_epoch == d->epoch)
        {
          d->read_epoch = d->epoch;
          edtext_edited(&d->ed, &d->ev);
        }
    }

  notesapp_next(d);

  if (d->want != 0 && !d->stopping && notesapp_settled(d))
    {
      notesapp_open(d);
      notesapp_next(d);
    }

  if (d->owed != 0 && !d->ev_waiting && !edtext_busy(&d->ed) &&
      !d->read_owed && d->job != NOTES_READ && d->want == 0 &&
      !d->stopping)
    {
      if (d->owed == NOTESAPP_READ)
        {
          d->owed = 0;
          notesapp_show_reading(d);
        }
      else
        {
          d->owed = 0;
          notesapp_show_note(d);
        }
    }

  if (d->stopping && notesapp_settled(d))
    {
      notesapp_leave(d);
    }
}

static void notesapp_pump(FAR struct notesapp_s *d)
{
  if (d->pumping)
    {
      d->pump_again = true;
      return;
    }

  d->pumping = true;
  do
    {
      d->pump_again = false;
      notesapp_step(d);
    }
  while (d->pump_again);

  d->pumping = false;
}

/* The Editor's text written down, or not: what waited for it goes on */

static void notesapp_written(FAR struct edtext_s *ed, int status)
{
  FAR struct notesapp_s *d = ed->arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "text not written: %d",
               status);
    }

  notesapp_pump(d);
}

/* A text the Editor sent up, read back: saved, unless it is the note as
 * the file holds it (opened, nothing saved since); Done's then shown read
 * at once.  A read for an opening gone (Discard, another note) is
 * dropped.  A reading that failed leaves text as it was (it is read into
 * up) and is asked once more, unless a newer text replaced it (that one
 * comes, or waits).
 */

static void notesapp_text_read(FAR struct edtext_s *ed, int status,
                               FAR const pnut_ui_edited_t *ev,
                               FAR const char *text, size_t len)
{
  FAR struct notesapp_s *d = ed->arg;

  if (status != PNUT_STATUS_OK)
    {
      if (status != PNUT_STATUS_NOTFOUND)
        {
          pnut_log(&d->module, PNUT_LOG_WARNING, "text not read: %d",
                   status);
        }

      if (status != PNUT_STATUS_NOTFOUND && d->read_epoch == d->epoch &&
          !d->ev_waiting && ev->serial != d->retried)
        {
          d->retried    = ev->serial;
          d->ev         = *ev;
          d->ev_epoch   = d->read_epoch;
          d->ev_waiting = true;
        }

      notesapp_pump(d);
      return;
    }

  if (d->read_epoch != d->epoch)
    {
      notesapp_pump(d);
      return;
    }

  memcpy(d->text, text, len + 1); /* Nothing writes or saves it now */
  d->text_len   = len;
  d->latest     = true;
  d->has_cursor = true;
  d->cursor     = ev->cursor;
  if (!d->changed && len == d->orig_len &&
      memcmp(text, d->orig, len) == 0)
    {
      if (ev->why == PNUT_UI_EDITED_WHY_DONE && d->open[0] == '\0')
        {
          notesapp_to_list(d);    /* A new note of nothing: not kept */
        }
      else if (ev->why == PNUT_UI_EDITED_WHY_DONE)
        {
          d->latest     = false;
          d->has_cursor = false;
          d->screen     = NOTESAPP_READ;
          d->owed       = NOTESAPP_READ;
        }

      notesapp_pump(d);
      return;
    }

  d->save       = NOTESAPP_SAVE_TEXT;
  d->save_epoch = d->epoch;
  d->save_done  = d->save_done || ev->why == PNUT_UI_EDITED_WHY_DONE;
  notesapp_pump(d);
}

/* The Editor's Cancel, typed into (or the note saved since it was
 * opened): asks first.  A new note's question is its own.
 */

static void notesapp_ask_discard(FAR struct notesapp_s *d)
{
  if (d->open[0] == '\0' || d->created)
    {
      notesapp_build_confirm(d, NOTESAPP_OPT_DISCARD,
                             _("Discard this note?"),
                             _("What you wrote isn\xe2\x80\x99t kept."),
                             _("Discard"));
    }
  else
    {
      notesapp_build_confirm(d, NOTESAPP_OPT_DISCARD,
                             _("Discard your changes?"),
                             _("The note goes back to how it was when you "
                               "opened it."), _("Discard"));
    }

  notesapp_send(d);
}

/* Discard confirmed: the texts of this opening dropped (and any the
 * Editor sends up after), the note put back as it was opened (a new one's
 * file deleted), once what is saving now is done; then the note read, or
 * the list for a new one
 */

static void notesapp_discard(FAR struct notesapp_s *d)
{
  bool fresh = d->open[0] == '\0' || d->created;

  d->epoch++;
  d->cancelled  = true;
  d->ev_waiting = false;
  d->save       = NOTESAPP_SAVE_DISCARD;
  d->save_epoch = d->epoch;
  d->save_done  = false;
  d->latest     = false;
  d->has_cursor = false;
  d->line_set   = false;
  if (fresh)
    {
      notesapp_to_list(d);
    }
  else
    {
      d->screen = NOTESAPP_READ;
      d->owed   = NOTESAPP_READ;
    }

  notesapp_pump(d);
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

/* Back: from the note typed, Discard asked when it was typed into (or
 * saved since opened), else the note read (the list for a new one), a
 * text the Editor sends up after dropped; from the note read, the list;
 * from the list, the app leaves
 */

static void notesapp_back(FAR struct notesapp_s *d,
                          FAR const pnut_ui_input_t *in)
{
  switch (in->screen)
    {
      case NOTESAPP_NOTE:
        if (d->screen != NOTESAPP_NOTE)
          {
            break;
          }

        if (in->edited || d->changed)
          {
            notesapp_ask_discard(d);
          }
        else if (d->open[0] == '\0')
          {
            notesapp_to_list(d);
          }
        else
          {
            d->latest     = false;
            d->has_cursor = false;
            d->cancelled  = true;
            d->screen     = NOTESAPP_READ;
            d->owed       = NOTESAPP_READ;
            notesapp_pump(d);
          }

        break;

      case NOTESAPP_READ:
        if (d->screen == NOTESAPP_READ)
          {
            notesapp_to_list(d);
          }

        break;

      default:
        notesapp_leave(d);
        break;
    }
}

static void notesapp_input(FAR struct notesapp_s *d,
                           FAR const pnut_ui_input_t *in)
{
  FAR const struct notes_entry_s *e;
  uint32_t asking = d->asking;
  int i;

  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_BACK:
        notesapp_back(d, in);
        break;

      case PNUT_UI_INPUT_ACTION_ROW_OPENED:
        i = in->screen == NOTESAPP_LIST ? notesapp_index(d, in->row) : -1;
        if (i >= 0)
          {
            e = &d->store.entries[i];
            notesapp_want(d, NOTESAPP_PLACE_READ, e->name);
          }

        break;

      case PNUT_UI_INPUT_ACTION_MIDDLE:
        if (in->screen == NOTESAPP_LIST && d->listed && !d->unreadable)
          {
            notesapp_want(d, NOTESAPP_PLACE_NEW, NULL);   /* Empty's New */
          }
        else if (in->screen == NOTESAPP_READ &&
                 d->screen == NOTESAPP_READ)
          {
            /* Edit: the note typed as read, or a newer text of it its
             * save has not made the note's yet (latest)
             */

            d->screen = NOTESAPP_NOTE;
            d->owed   = NOTESAPP_NOTE;
            notesapp_pump(d);
          }

        break;

      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
        if (in->screen != NOTESAPP_LIST)
          {
            break;
          }

        if (in->option == NOTESAPP_OPT_NEW)
          {
            notesapp_want(d, NOTESAPP_PLACE_NEW, NULL);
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
        d->asking = 0;
        if (in->screen != NOTESAPP_SHEET)
          {
            break;
          }

        if (asking == NOTESAPP_OPT_DELETE)
          {
            notesapp_delete(d);
          }
        else if (asking == NOTESAPP_OPT_DISCARD &&
                 d->screen == NOTESAPP_NOTE)
          {
            notesapp_discard(d);
          }

        break;

      case PNUT_UI_INPUT_ACTION_CANCELLED:
        d->asking = 0;
        break;

      default:
        break;
    }
}

/* The screen it is on, shown again (Shown): the note typed with its
 * newest text, once it is read; the notes read again if they could not
 * be
 */

static void notesapp_again(FAR struct notesapp_s *d)
{
  if (d->screen == NOTESAPP_NOTE || d->screen == NOTESAPP_READ)
    {
      d->owed = d->screen;
      notesapp_pump(d);
    }
  else if (d->screen == NOTESAPP_LIST)
    {
      notesapp_to_list(d);
    }
}

/* A text the Editor sent up (UiEdited): the newest waits to be read; one
 * not of the note open's Editor is dropped, as is one sent after Cancel
 * or Discard left it (on Reading, only Done's takes it)
 */

static void notesapp_edited(FAR struct notesapp_s *d,
                            FAR const pnut_ui_edited_t *ev)
{
  if (ev->screen != NOTESAPP_NOTE || d->cancelled ||
      (d->screen != NOTESAPP_NOTE && d->screen != NOTESAPP_READ))
    {
      pnut_log(&d->module, PNUT_LOG_DEBUG, "a text of no note: dropped");
      return;
    }

  d->ev = *ev;
  d->ev_epoch = d->epoch;
  d->ev_waiting = true;
  notesapp_pump(d);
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
        if (d->welcomed)
          {
            break;
          }

        d->welcomed = true;
        if (ev->kind.welcome.reason == PNUT_UI_WELCOME_REASON_RESUMED &&
            notesapp_unplace(d, &ev->kind.welcome.token))
          {
            notesapp_pump(d);     /* The note it was on */
            break;
          }

        notesapp_list(d);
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

      case PNUT_UI_EVENT_EDITED_TAG:
        notesapp_edited(d, &ev->kind.edited);
        break;

      case PNUT_UI_EVENT_HIDDEN_TAG:
        d->hidden = true;
        break;

      case PNUT_UI_EVENT_SHOWN_TAG:
        d->hidden = false;
        notesapp_again(d);
        break;

      case PNUT_UI_EVENT_STOP_TAG:
        d->stopping = true;       /* Left once its texts are saved */
        notesapp_pump(d);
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
  edtext_init(&d->ed, &d->ui, d->up, sizeof(d->up), notesapp_written,
              notesapp_text_read, d);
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

/* N4: the note typed, raw Markdown, from where typing was (the end when
 * not known); a new one "New note", Done off until it holds text.  The
 * line under it is the Editor's keys.
 */

void notesapp_build_note(FAR struct notesapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_editor_t *e = &in->content.editor;
  bool fresh = d->open[0] == '\0' || d->created;

  memset(in, 0, sizeof(*in));
  in->screen = NOTESAPP_NOTE;
  strlcpy(in->title, fresh ? _("New note") : _("Editing"),
          sizeof(in->title));
  in->which_content = PNUT_UI_SHOW_REQUEST_EDITOR_TAG;
  e->size = d->latest ? d->text_len : d->orig_len;
  e->required = true;
  if (fresh)
    {
      strlcpy(e->placeholder, _("Title on the first line"),
              sizeof(e->placeholder));
    }

  if (d->has_cursor)
    {
      e->has_cursor = true;
      e->cursor = d->cursor;
    }
}

/* N3 (choice 1B): the note read as it was opened, its raw text in pages;
 * middle Edit
 */

void notesapp_build_reading(FAR struct notesapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_editor_t *e = &in->content.editor;

  memset(in, 0, sizeof(*in));
  in->screen = NOTESAPP_READ;
  strlcpy(in->title, d->open_title[0] != '\0' ? d->open_title : d->open,
          sizeof(in->title));
  strlcpy(in->middle, _("Edit"), sizeof(in->middle));
  in->which_content = PNUT_UI_SHOW_REQUEST_EDITOR_TAG;
  e->size = d->orig_len;
  e->read_only = true;
}
