/****************************************************************************
 * pnut-os/src/apps/messages/msg_inbox.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The inbox: a List of the conversations, newest first (M1).  They are read
 * whole when it is shown (the system UI keeps 200 rows), so its pages are
 * answered from memory.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>

#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/msg.h>
#include <pnut/timer.h>

#include "msgapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MSGAPP_RETRY     2000     /* The conversations read again after */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A peer's lead in the inbox (Proto-Messages): its initials, or for a
 * number its last two digits (no contacts yet)
 */

static void msgapp_lead(FAR const char *peer, FAR char *out, size_t size)
{
  size_t len = strlen(peer);
  size_t n = 0;
  size_t i;

  if (len > 0 && (peer[0] == '+' || (peer[0] >= '0' && peer[0] <= '9')))
    {
      strlcpy(out, len >= 2 ? peer + len - 2 : peer, size);
      return;
    }

  for (i = 0; peer[i] != '\0' && n < 2 && n + 1 < size; i++)
    {
      if ((peer[i] >= 'a' && peer[i] <= 'z') ||
          (peer[i] >= 'A' && peer[i] <= 'Z') ||
          (peer[i] >= '0' && peer[i] <= '9'))
        {
          out[n++] = peer[i] >= 'a' && peer[i] <= 'z' ?
                     peer[i] - 'a' + 'A' : peer[i];
        }
    }

  out[n] = '\0';
}

/* An inbox row: its id the conversation's, so that a key acts on the
 * conversation it was pressed on, also once the inbox was read again in
 * a new order
 */

static void msgapp_row(FAR struct msgapp_s *d, FAR pnut_ui_row_t *row,
                       uint16_t i)
{
  FAR const struct msgapp_conv_s *c = &d->convs[i];

  memset(row, 0, sizeof(*row));
  row->id = (uint32_t)c->id;
  row->initials = true;
  msgapp_lead(msgapp_name(c), row->lead, sizeof(row->lead));
  words_cut(msgapp_name(c), row->title, sizeof(row->title));
  strlcpy(row->detail, c->latest, sizeof(row->detail));
  row->which_value = PNUT_UI_ROW_AT_TAG;
  row->value.at = c->stored;
  row->unread = c->unread > 0;
}

/* The inbox shown: its first rows, the focus on the conversation asked;
 * with none, Empty
 */

static void msgapp_show_inbox(FAR struct msgapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  uint64_t notified = d->notified;
  uint16_t i;

  d->unreadable = false;
  if (d->retry != NULL)
    {
      pnut_timer_cancel(d->module.loop, d->retry);    /* Read after all */
      d->retry = NULL;
    }

  /* Opened for a notification: its conversation instead, while it is
   * there
   */

  d->notified = 0;
  for (i = 0; i < d->nconvs && notified != 0; i++)
    {
      if (d->convs[i].id == notified)
        {
          msgapp_open_thread(d, &d->convs[i]);
          return;
        }
    }

  memset(in, 0, sizeof(*in));
  in->screen = MSGAPP_INBOX;
  strlcpy(in->title, _("Messages"), sizeof(in->title));
  d->screen = MSGAPP_INBOX;

  if (d->nconvs == 0)
    {
      in->middle_off = true;
      in->which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
      strlcpy(in->content.empty.heading, _("No messages"),
              sizeof(in->content.empty.heading));
      strlcpy(in->content.empty.text,
              _("Messages that come by SMS show here."),
              sizeof(in->content.empty.text));
      strlcpy(in->content.empty.icon, "messages",
              sizeof(in->content.empty.icon));
      msgapp_show(d);
      msgapp_place(d);
      return;
    }

  in->options_count = 2;
  in->options[0].id = MSGAPP_OPT_READ;
  strlcpy(in->options[0].label, _("Mark read"),
          sizeof(in->options[0].label));
  strlcpy(in->options[0].letter, "r", sizeof(in->options[0].letter));
  in->options[1].id = MSGAPP_OPT_DELETE;
  strlcpy(in->options[1].label, _("Delete conversation"),
          sizeof(in->options[1].label));
  strlcpy(in->options[1].letter, "x", sizeof(in->options[1].letter));

  in->which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  in->content.list.count = d->nconvs;
  for (i = 0; i < d->nconvs && i < MSGAPP_ROWS; i++)
    {
      msgapp_row(d, &in->content.list.rows[i], i);
      if (d->convs[i].id == d->focus)
        {
          in->focus = in->content.list.rows[i].id;
        }
    }

  in->content.list.rows_count = i;
  msgapp_show(d);
  msgapp_place(d);
}

static void msgapp_retry_due(FAR struct pnut_loop_s *loop,
                             FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct msgapp_s *d = arg;

  d->retry = NULL;
  if (d->screen == MSGAPP_INBOX)
    {
      msgapp_inbox(d);
    }
}

/* The conversations could not be read (Messages refused, or did not answer
 * in time while it reads its files at start): said so, not "No messages",
 * once, and read again shortly until they are
 */

static void msgapp_unreadable(FAR struct msgapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  if (d->retry == NULL &&
      pnut_timer_start(d->module.loop, MSGAPP_RETRY, 0, msgapp_retry_due,
                       d, &d->retry) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "not read again");
    }

  if (d->unreadable && d->screen == MSGAPP_INBOX)
    {
      return;                     /* Shown already */
    }

  d->unreadable = true;
  memset(in, 0, sizeof(*in));
  in->screen = MSGAPP_INBOX;
  strlcpy(in->title, _("Messages"), sizeof(in->title));
  in->middle_off = true;
  in->which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
  strlcpy(in->content.empty.heading, _("Couldn\xe2\x80\x99t read messages"),
          sizeof(in->content.empty.heading));
  strlcpy(in->content.empty.text, _("Trying again in a moment."),
          sizeof(in->content.empty.text));
  strlcpy(in->content.empty.icon, "messages",
          sizeof(in->content.empty.icon));
  d->screen = MSGAPP_INBOX;
  msgapp_show(d);
  msgapp_place(d);
}

/* A page of conversations read: kept, the next asked, or the inbox shown
 * once all are (or as many as the system UI keeps)
 */

static void msgapp_convs(FAR struct pnut_messages_client_s *client,
                         int status,
                         FAR const pnut_messages_conversations_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct msgapp_s *d = arg;
  FAR const pnut_messages_conversation_t *c;
  FAR struct msgapp_conv_s *mine;
  pnut_messages_page_request_t in;
  int i;

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      msgapp_log(d, PNUT_LOG_WARNING, "conversations", status);
      d->loading = false;
      d->again = false;
      msgapp_unreadable(d);
      return;
    }

  for (i = 0; i < out->conversations_count && d->nconvs < MSGAPP_CONVS;
       i++)
    {
      c = &out->conversations[i];
      mine = &d->convs[d->nconvs++];
      mine->id = c->id;
      strlcpy(mine->transport, c->transport, sizeof(mine->transport));
      strlcpy(mine->peer, c->peer, sizeof(mine->peer));
      strlcpy(mine->title, c->title, sizeof(mine->title));
      strlcpy(mine->latest, c->latest, sizeof(mine->latest));
      mine->group     = c->group;
      mine->read_only = c->read_only;
      mine->stored = c->stored;
      mine->count  = c->count;
      mine->unread = c->unread;
    }

  if (out->more && d->nconvs < MSGAPP_CONVS && out->conversations_count > 0)
    {
      memset(&in, 0, sizeof(in));
      in.after = d->convs[d->nconvs - 1].id;
      if (pnut_messages_conversations(&d->msgs, &in, MSGAPP_TIMEOUT,
                                      msgapp_convs, d) >= 0)
        {
          return;
        }
    }

  d->loading = false;
  if (d->again)
    {
      d->again = false;
      msgapp_inbox(d);
      return;
    }

  msgapp_show_inbox(d);
}

/* The inbox's conversation of a row's id, or NULL (not read again yet) */

static FAR const struct msgapp_conv_s *
msgapp_conv_of(FAR struct msgapp_s *d, uint32_t row)
{
  uint16_t i;

  for (i = 0; row != 0 && i < d->nconvs; i++)
    {
      if ((uint32_t)d->convs[i].id == row)
        {
          return &d->convs[i];
        }
    }

  return NULL;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* The inbox: its conversations read again, then shown */

void msgapp_inbox(FAR struct msgapp_s *d)
{
  pnut_messages_page_request_t in;
  int ret;

  /* The thread left: a message to read whole no longer shown */

  d->whole_owed = false;
  d->whole_wait = false;
  if (d->reading == MSGAPP_READ_WHOLE)
    {
      msgapp_drop_read(d);
    }

  if (d->loading)
    {
      d->again = true;
      return;
    }

  d->loading = true;
  d->nconvs  = 0;
  memset(&in, 0, sizeof(in));
  ret = pnut_messages_conversations(&d->msgs, &in, MSGAPP_TIMEOUT,
                                    msgapp_convs, d);
  if (ret < 0)
    {
      msgapp_log(d, PNUT_LOG_WARNING, "conversations", ret);
      d->loading = false;
      msgapp_unreadable(d);
    }
}

/* The inbox's page asked: from memory */

void msgapp_rows(FAR struct msgapp_s *d, uint32_t first)
{
  FAR pnut_ui_rows_request_t *in = &d->rows;
  uint32_t i;

  memset(in, 0, sizeof(*in));
  in->screen = MSGAPP_INBOX;
  in->first = first;
  for (i = first; i < d->nconvs && in->rows_count < MSGAPP_ROWS; i++)
    {
      msgapp_row(d, &in->rows[in->rows_count++], (uint16_t)i);
    }

  if (pnut_ui_rows(&d->ui, in, MSGAPP_TIMEOUT, msgapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "rows not sent");
    }
}

/* A conversation opened, or an option of it */

void msgapp_inbox_input(FAR struct msgapp_s *d,
                        FAR const pnut_ui_input_t *in)
{
  FAR const struct msgapp_conv_s *c = msgapp_conv_of(d, in->row);
  char question[sizeof(((FAR pnut_ui_confirm_t *)0)->question)];
  char name[sizeof(((FAR pnut_ui_show_request_t *)0)->title)];
  char line[64];

  if (c == NULL)
    {
      return;
    }

  if (in->action == PNUT_UI_INPUT_ACTION_ROW_OPENED)
    {
      msgapp_open_thread(d, c);
    }
  else if (in->action == PNUT_UI_INPUT_ACTION_OPTION_CHOSEN)
    {
      if (in->option == MSGAPP_OPT_DELETE)
        {
          words_cut(msgapp_name(c), name, sizeof(name));
          snprintf(question, sizeof(question),
                   _("Delete the conversation with %s?"), name);
          snprintf(line, sizeof(line),
                   NG_("%lu message is removed from this phone.",
                       "All %lu messages are removed from this "
                       "phone.", c->count),
                   (unsigned long)c->count);
          msgapp_confirm(d, MSGAPP_OPT_DELETE, c->id, question, line);
        }
      else if (in->option == MSGAPP_OPT_READ)
        {
          d->thread = *c;
          d->focus = c->id;
          msgapp_read(d, MSGAPP_READ_MARK, 0);
        }
    }
}
