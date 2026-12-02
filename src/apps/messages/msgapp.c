/****************************************************************************
 * pnut-os/src/apps/messages/msgapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Messages app (RFC 0037, the canvas's Proto-Messages and Msg-*
 * boards): the inbox, a List of the conversations, newest first (M1), and
 * a conversation's thread, a Conversation with a composer that counts an
 * SMS (M11); the messages store's (RFC 0029) through Messages, the system
 * UI's through pnut.Ui.  The inbox's conversations are read whole when it
 * is shown (the system UI keeps 200 rows), so its pages are answered from
 * memory; a thread's messages are read a page of six at a time, newest
 * first, and the messages topic says what changed.  Deleting asks first.
 * A message's text, a peer and a number are never logged (RFC 0026).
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

#include "msgapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MSGAPP_CREDIT    8
#define MSGAPP_TIMEOUT   5000

/* What a page of messages is read for */

#define MSGAPP_READ_SHOW   1      /* The thread's first screen */
#define MSGAPP_READ_OLDER  2      /* An older page the system UI asked */
#define MSGAPP_READ_FRESH  3      /* The newest again: something changed */
#define MSGAPP_READ_MARK   4      /* The newest's id, to mark read */

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void msgapp_inbox(FAR struct msgapp_s *d);
static void msgapp_read_page(FAR struct msgapp_s *d, uint64_t after);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void msgapp_log(FAR struct msgapp_s *d, int level,
                       FAR const char *what, int status)
{
  pnut_log(&d->module, level, "%s: %d", what, status);
}

/* The system UI answered a request: a refusal is logged */

static void msgapp_done(FAR struct pnut_ui_client_s *client, int status,
                        FAR const pnut_ui_reply_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct msgapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "ui refused: %d, %u", status,
               err != NULL ? (unsigned)err->code : 0);
    }
}

static void msgapp_show(FAR struct msgapp_s *d)
{
  int ret = pnut_ui_show(&d->ui, &d->show, MSGAPP_TIMEOUT, msgapp_done, d);

  if (ret < 0)
    {
      msgapp_log(d, PNUT_LOG_WARNING, "show", ret);
    }
}

static void msgapp_change(FAR struct msgapp_s *d)
{
  int ret = pnut_ui_update(&d->ui, &d->update, MSGAPP_TIMEOUT, msgapp_done,
                           d);

  if (ret < 0)
    {
      msgapp_log(d, PNUT_LOG_WARNING, "update", ret);
    }
}

/* Leave: the app is done; its loop stops once the system UI answers */

static void msgapp_left(FAR struct pnut_ui_client_s *client, int status,
                        FAR const pnut_ui_reply_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct msgapp_s *d = arg;

  pnut_loop_stop(d->module.loop, d->ret);
}

static void msgapp_leave(FAR struct msgapp_s *d)
{
  pnut_ui_leave_request_t in;

  if (d->leaving)
    {
      return;
    }

  d->leaving = true;
  memset(&in, 0, sizeof(in));
  if (pnut_ui_leave(&d->ui, &in, MSGAPP_TIMEOUT, msgapp_left, d) < 0)
    {
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

/* Its place, for the system UI to give back if the app is stopped behind:
 * the thread open (its id, transport and peer), or nothing for the inbox
 */

static void msgapp_place(FAR struct msgapp_s *d)
{
  FAR pnut_ui_resume_request_t *in = &d->resume;
  size_t t;
  size_t p;

  memset(in, 0, sizeof(*in));
  if (d->screen == MSGAPP_THREAD)
    {
      t = strlen(d->thread.transport) + 1;
      p = strlen(d->thread.peer) + 1;
      memcpy(in->token.bytes, &d->thread.id, sizeof(d->thread.id));
      memcpy(in->token.bytes + 8, d->thread.transport, t);
      memcpy(in->token.bytes + 8 + t, d->thread.peer, p);
      in->token.size = 8 + t + p;
    }

  if (pnut_ui_resume(&d->ui, in, MSGAPP_TIMEOUT, msgapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "place not kept");
    }
}

/* A thread from a resume token, or false */

static bool msgapp_unplace(FAR struct msgapp_s *d,
                           FAR const pnut_ui_welcome_token_t *token)
{
  FAR const char *transport = (FAR const char *)token->bytes + 8;
  FAR const char *peer;
  size_t t;

  if (token->size < 8 + 2)
    {
      return false;
    }

  t = strnlen(transport, token->size - 8);
  if (t == token->size - 8 || t >= sizeof(d->thread.transport))
    {
      return false;
    }

  peer = transport + t + 1;
  if (strnlen(peer, token->size - 9 - t) == token->size - 9 - t ||
      strlen(peer) >= sizeof(d->thread.peer))
    {
      return false;
    }

  memset(&d->thread, 0, sizeof(d->thread));
  memcpy(&d->thread.id, token->bytes, sizeof(d->thread.id));
  strlcpy(d->thread.transport, transport, sizeof(d->thread.transport));
  strlcpy(d->thread.peer, peer, sizeof(d->thread.peer));
  return d->thread.id != 0;
}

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

static void msgapp_row(FAR struct msgapp_s *d, FAR pnut_ui_row_t *row,
                       uint16_t i)
{
  FAR const struct msgapp_conv_s *c = &d->convs[i];

  memset(row, 0, sizeof(*row));
  row->id = i + 1;
  row->initials = true;
  msgapp_lead(c->peer, row->lead, sizeof(row->lead));
  strlcpy(row->title, c->peer, sizeof(row->title));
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
  uint16_t i;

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
          in->focus = i + 1;
        }
    }

  in->content.list.rows_count = i;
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
      msgapp_show_inbox(d);       /* What it has: empty, or the last */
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
      strlcpy(mine->latest, c->latest, sizeof(mine->latest));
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

/* The inbox: its conversations read again, then shown */

static void msgapp_inbox(FAR struct msgapp_s *d)
{
  pnut_messages_page_request_t in;
  int ret;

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
      msgapp_show_inbox(d);
    }
}

/* A message as a bubble: its text cut on a character's start, its time,
 * its mark
 */

static void msgapp_bubble(FAR struct msgapp_s *d, FAR pnut_ui_bubble_t *b,
                          FAR const pnut_messages_message_t *m)
{
  size_t len = strlen(m->text);

  memset(b, 0, sizeof(*b));
  b->id  = (uint32_t)m->id;
  b->out = m->out;
  if (len > MSGAPP_TEXT)
    {
      len = MSGAPP_TEXT;
      while (len > 0 && ((uint8_t)m->text[len] & 0xc0) == 0x80)
        {
          len--;
        }

      b->cut = true;
    }

  memcpy(b->text, m->text, len);
  b->text[len] = '\0';
  strlcpy(b->from, m->sender, sizeof(b->from));
  b->at = !m->out && m->sent != 0 ? m->sent : m->stored;
  strlcpy(b->icon, "messages", sizeof(b->icon));
  if (m->out)
    {
      switch (m->status)
        {
          case PNUT_MESSAGES_MESSAGE_STATUS_QUEUED:
          case PNUT_MESSAGES_MESSAGE_STATUS_SENDING:
          case PNUT_MESSAGES_MESSAGE_STATUS_UNCONFIRMED:
            b->mark = PNUT_UI_BUBBLE_MARK_SENDING;
            break;

          case PNUT_MESSAGES_MESSAGE_STATUS_SENT:
            b->mark = PNUT_UI_BUBBLE_MARK_SENT;
            break;

          case PNUT_MESSAGES_MESSAGE_STATUS_DELIVERED:
            b->mark = PNUT_UI_BUBBLE_MARK_DELIVERED;
            break;

          case PNUT_MESSAGES_MESSAGE_STATUS_FAILED:
            b->mark = PNUT_UI_BUBBLE_MARK_FAILED;
            break;

          default:
            break;
        }
    }
}

static void msgapp_marked(FAR struct pnut_messages_client_s *client,
                          int status, FAR const pnut_messages_reply_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  if (status != PNUT_STATUS_OK)
    {
      msgapp_log(arg, PNUT_LOG_WARNING, "mark read", status);
    }
}

/* Read up to the newest message shown */

static void msgapp_mark(FAR struct msgapp_s *d, uint64_t conversation,
                        uint64_t upto)
{
  pnut_messages_mark_read_request_t in;

  memset(&in, 0, sizeof(in));
  in.conversation = conversation;
  in.upto = upto;
  if (pnut_messages_mark_read(&d->msgs, &in, MSGAPP_TIMEOUT, msgapp_marked,
                              d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "not marked read");
    }
}

/* The thread's first screen: its newest messages, the composer */

static void msgapp_show_thread(FAR struct msgapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_conversation_t *c = &in->content.conversation;
  int i;

  memset(in, 0, sizeof(*in));
  in->screen = MSGAPP_THREAD;
  strlcpy(in->title, d->thread.peer, sizeof(in->title));
  strlcpy(in->middle, _("Send"), sizeof(in->middle));
  in->options_count = 1;
  in->options[0].id = MSGAPP_OPT_REMOVE;
  strlcpy(in->options[0].label, _("Delete message"),
          sizeof(in->options[0].label));
  strlcpy(in->options[0].letter, "x", sizeof(in->options[0].letter));
  in->which_content = PNUT_UI_SHOW_REQUEST_CONVERSATION_TAG;

  /* Oldest first, the newest at the foot */

  for (i = 0; i < d->ngot; i++)
    {
      msgapp_bubble(d, &c->bubbles[i], &d->got[d->ngot - 1 - i]);
    }

  c->bubbles_count = d->ngot;
  c->more = d->more;
  c->has_field = true;
  strlcpy(c->field.placeholder, _("Message"),
          sizeof(c->field.placeholder));
  strlcpy(c->field.via, _("SMS"), sizeof(c->field.via));
  strlcpy(c->field.via_icon, "messages", sizeof(c->field.via_icon));
  c->field.live = true;
  msgapp_sms_count("", c->field.hint, sizeof(c->field.hint));
  d->loaded = d->ngot;
  d->oldest = d->ngot > 0 ? d->got[d->ngot - 1].id : 0;
  d->screen = MSGAPP_THREAD;
  msgapp_show(d);
  msgapp_place(d);
  if (d->ngot > 0 && d->thread.unread > 0)
    {
      msgapp_mark(d, d->thread.id, d->got[0].id);
      d->thread.unread = 0;
    }
}

/* An older page, oldest first, above what is loaded */

static void msgapp_older_done(FAR struct msgapp_s *d)
{
  FAR pnut_ui_bubbles_request_t *in = &d->bubbles;
  int i;

  memset(in, 0, sizeof(*in));
  in->screen = MSGAPP_THREAD;
  in->first = d->first;
  for (i = 0; i < d->ngot; i++)
    {
      msgapp_bubble(d, &in->bubbles[i], &d->got[d->ngot - 1 - i]);
    }

  in->bubbles_count = d->ngot;
  in->more = d->more;
  d->loaded += d->ngot;
  if (d->ngot > 0)
    {
      d->oldest = d->got[d->ngot - 1].id;
    }

  if (pnut_ui_bubbles(&d->ui, in, MSGAPP_TIMEOUT, msgapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "older page not sent");
    }
}

/* The newest again: each bubble replaced or added, newest last; read */

static void msgapp_fresh_done(FAR struct msgapp_s *d)
{
  int i;

  for (i = d->ngot - 1; i >= 0; i--)
    {
      memset(&d->update, 0, sizeof(d->update));
      d->update.screen = MSGAPP_THREAD;
      d->update.which_change = PNUT_UI_UPDATE_REQUEST_BUBBLE_TAG;
      msgapp_bubble(d, &d->update.change.bubble, &d->got[i]);
      msgapp_change(d);
    }

  if (d->ngot > 0 && !d->got[0].out &&
      d->got[0].status == PNUT_MESSAGES_MESSAGE_STATUS_UNREAD)
    {
      msgapp_mark(d, d->thread.id, d->got[0].id);
    }
}

/* A page of messages read: kept, the next asked until six, then used */

static void msgapp_page(FAR struct pnut_messages_client_s *client,
                        int status, FAR const pnut_messages_page_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct msgapp_s *d = arg;
  uint8_t reading = d->reading;
  int i;

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      msgapp_log(d, PNUT_LOG_WARNING, "read", status);
      d->reading = 0;
      if (reading == MSGAPP_READ_SHOW)
        {
          msgapp_show_inbox(d);   /* The thread cannot be read */
        }

      return;
    }

  for (i = 0; i < out->messages_count && d->ngot < MSGAPP_BUBBLES; i++)
    {
      d->got[d->ngot++] = out->messages[i];
    }

  d->more = out->more;
  if (reading == MSGAPP_READ_MARK)
    {
      d->reading = 0;
      if (d->ngot > 0)
        {
          msgapp_mark(d, d->thread.id, d->got[0].id);
        }

      msgapp_inbox(d);
      return;
    }

  if (out->more && d->ngot < MSGAPP_BUBBLES && out->messages_count > 0)
    {
      msgapp_read_page(d, d->got[d->ngot - 1].id);
      return;
    }

  d->reading = 0;
  switch (reading)
    {
      case MSGAPP_READ_SHOW:
        msgapp_show_thread(d);
        break;

      case MSGAPP_READ_OLDER:
        msgapp_older_done(d);
        break;

      case MSGAPP_READ_FRESH:
        msgapp_fresh_done(d);
        break;

      default:
        break;
    }
}

static void msgapp_read_page(FAR struct msgapp_s *d, uint64_t after)
{
  pnut_messages_read_request_t in;
  int ret;

  memset(&in, 0, sizeof(in));
  in.conversation = d->thread.id;
  in.after = after;
  ret = pnut_messages_read(&d->msgs, &in, MSGAPP_TIMEOUT, msgapp_page, d);
  if (ret < 0)
    {
      msgapp_log(d, PNUT_LOG_WARNING, "read", ret);
      d->reading = 0;
    }
}

/* Start reading a page of the thread, for what, after a message's id (0:
 * the newest); one at a time
 */

static void msgapp_read(FAR struct msgapp_s *d, uint8_t what,
                        uint64_t after)
{
  if (d->reading != 0)
    {
      return;
    }

  d->reading = what;
  d->ngot = 0;
  msgapp_read_page(d, after);
}

static void msgapp_open_thread(FAR struct msgapp_s *d,
                               FAR const struct msgapp_conv_s *c)
{
  d->thread = *c;
  d->focus  = c->id;
  d->reading = 0;
  msgapp_read(d, MSGAPP_READ_SHOW, 0);
}

/* A Confirm sheet over the screen: deleting asks first */

static void msgapp_confirm(FAR struct msgapp_s *d, uint32_t option,
                           uint64_t subject, FAR const char *question,
                           FAR const char *detail)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  d->asking = option;
  d->subject = subject;
  memset(in, 0, sizeof(*in));
  in->screen = MSGAPP_SHEET;
  in->sheet = true;
  in->which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  strlcpy(in->content.confirm.question, question,
          sizeof(in->content.confirm.question));
  strlcpy(in->content.confirm.detail, detail,
          sizeof(in->content.confirm.detail));
  strlcpy(in->content.confirm.confirm, _("Delete"),
          sizeof(in->content.confirm.confirm));
  msgapp_show(d);
}

static void msgapp_deleted(FAR struct pnut_messages_client_s *client,
                           int status, FAR const pnut_messages_reply_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct msgapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      msgapp_log(d, PNUT_LOG_WARNING, "delete", status);
      return;
    }

  if (d->screen == MSGAPP_INBOX)
    {
      msgapp_inbox(d);
    }
}

/* The owner confirmed: the conversation, or the message, deleted */

static void msgapp_delete(FAR struct msgapp_s *d)
{
  pnut_messages_delete_request_t in;

  memset(&in, 0, sizeof(in));
  if (d->asking == MSGAPP_OPT_DELETE)
    {
      in.conversation = d->subject;
    }
  else
    {
      in.conversation = d->thread.id;
      in.message = d->subject;
      memset(&d->update, 0, sizeof(d->update));
      d->update.screen = MSGAPP_THREAD;
      d->update.which_change = PNUT_UI_UPDATE_REQUEST_REMOVED_TAG;
      d->update.change.removed = (uint32_t)d->subject;
      msgapp_change(d);
      d->loaded -= d->loaded > 0;
    }

  d->asking = 0;
  if (pnut_messages_delete(&d->msgs, &in, MSGAPP_TIMEOUT, msgapp_deleted,
                           d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "not deleted");
    }
}

/* A message sent from the composer: its bubble, the composer emptied */

static void msgapp_sent(FAR struct pnut_messages_client_s *client,
                        int status, FAR const pnut_messages_sent_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct msgapp_s *d = arg;
  pnut_messages_message_t m;

  memset(&d->update, 0, sizeof(d->update));
  d->update.screen = MSGAPP_THREAD;
  if (status != PNUT_STATUS_OK || out == NULL)
    {
      msgapp_log(d, PNUT_LOG_WARNING, "send", status);
      d->update.which_change = PNUT_UI_UPDATE_REQUEST_HINT_TAG;
      strlcpy(d->update.change.hint, _("Not sent"),
              sizeof(d->update.change.hint));
      msgapp_change(d);
      return;
    }

  memset(&m, 0, sizeof(m));
  m.id = out->message;
  m.out = true;
  strlcpy(m.text, d->send.text, sizeof(m.text));
  m.stored = time(NULL);
  m.status = PNUT_MESSAGES_MESSAGE_STATUS_QUEUED;
  d->update.which_change = PNUT_UI_UPDATE_REQUEST_BUBBLE_TAG;
  msgapp_bubble(d, &d->update.change.bubble, &m);
  msgapp_change(d);
  d->loaded++;

  memset(&d->update, 0, sizeof(d->update));
  d->update.screen = MSGAPP_THREAD;
  d->update.which_change = PNUT_UI_UPDATE_REQUEST_DRAFT_TAG;
  msgapp_change(d);

  memset(&d->update, 0, sizeof(d->update));
  d->update.screen = MSGAPP_THREAD;
  d->update.which_change = PNUT_UI_UPDATE_REQUEST_HINT_TAG;
  msgapp_sms_count("", d->update.change.hint,
                   sizeof(d->update.change.hint));
  msgapp_change(d);
}

static void msgapp_text(FAR struct msgapp_s *d, FAR const pnut_ui_text_t *t)
{
  if (t->screen != MSGAPP_THREAD || d->screen != MSGAPP_THREAD)
    {
      return;
    }

  if (t->live)
    {
      /* The counter: quiet, drawn with the next redraw (RFC 0037) */

      memset(&d->update, 0, sizeof(d->update));
      d->update.screen = MSGAPP_THREAD;
      d->update.quiet = true;
      d->update.which_change = PNUT_UI_UPDATE_REQUEST_HINT_TAG;
      msgapp_sms_count(t->text, d->update.change.hint,
                       sizeof(d->update.change.hint));
      msgapp_change(d);
      return;
    }

  memset(&d->send, 0, sizeof(d->send));
  strlcpy(d->send.transport, d->thread.transport,
          sizeof(d->send.transport));
  strlcpy(d->send.peer, d->thread.peer, sizeof(d->send.peer));
  strlcpy(d->send.text, t->text, sizeof(d->send.text));
  if (pnut_messages_send(&d->msgs, &d->send, MSGAPP_TIMEOUT, msgapp_sent,
                         d) < 0)
    {
      msgapp_sent(&d->msgs, PNUT_STATUS_UNAVAILABLE, NULL, NULL, d);
    }
}

static void msgapp_input(FAR struct msgapp_s *d,
                         FAR const pnut_ui_input_t *in)
{
  FAR const struct msgapp_conv_s *c;
  char line[64];

  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_BACK:
        if (in->screen == MSGAPP_THREAD)
          {
            d->focus = d->thread.id;
            msgapp_inbox(d);
          }
        else
          {
            msgapp_leave(d);
          }

        break;

      case PNUT_UI_INPUT_ACTION_ROW_OPENED:
        if (in->screen == MSGAPP_INBOX && in->row >= 1 &&
            in->row <= d->nconvs)
          {
            msgapp_open_thread(d, &d->convs[in->row - 1]);
          }

        break;

      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
        if (in->screen == MSGAPP_INBOX && in->row >= 1 &&
            in->row <= d->nconvs)
          {
            c = &d->convs[in->row - 1];
            if (in->option == MSGAPP_OPT_DELETE)
              {
                snprintf(line, sizeof(line),
                         NG_("%lu message is removed from this phone.",
                             "All %lu messages are removed from this "
                             "phone.", c->count),
                         (unsigned long)c->count);
                msgapp_confirm(d, MSGAPP_OPT_DELETE, c->id,
                               _("Delete this conversation?"), line);
              }
            else if (in->option == MSGAPP_OPT_READ)
              {
                d->thread = *c;
                d->focus = c->id;
                msgapp_read(d, MSGAPP_READ_MARK, 0);
              }
          }
        else if (in->screen == MSGAPP_THREAD &&
                 in->option == MSGAPP_OPT_REMOVE && in->row != 0)
          {
            msgapp_confirm(d, MSGAPP_OPT_REMOVE, in->row,
                           _("Delete this message?"),
                           _("It is removed from this phone."));
          }

        break;

      case PNUT_UI_INPUT_ACTION_CONFIRMED:
        if (in->screen == MSGAPP_SHEET && d->asking != 0)
          {
            msgapp_delete(d);
          }

        break;

      case PNUT_UI_INPUT_ACTION_CANCELLED:
        d->asking = 0;
        break;

      default:
        break;
    }
}

/* The inbox's page asked: from memory */

static void msgapp_rows(FAR struct msgapp_s *d, uint32_t first)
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

/* The first screen, once both the system UI and Messages are there: the
 * thread it was in, if it was stopped behind, else the inbox
 */

static void msgapp_begin(FAR struct msgapp_s *d)
{
  if (!d->welcomed || !d->msgs_open || d->screen != 0 || d->loading ||
      d->reading != 0)
    {
      return;
    }

  if (d->resumed && msgapp_unplace(d, &d->welcome.token))
    {
      d->resumed = false;
      d->focus = d->thread.id;
      msgapp_read(d, MSGAPP_READ_SHOW, 0);
      return;
    }

  msgapp_inbox(d);
}

static void msgapp_event(FAR struct pnut_ui_client_s *client, int status,
                         FAR const pnut_ui_event_t *ev, FAR void *arg)
{
  FAR struct msgapp_s *d = arg;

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
        d->welcome  = ev->kind.welcome;
        d->welcomed = true;
        d->resumed  = ev->kind.welcome.reason ==
                      PNUT_UI_WELCOME_REASON_RESUMED;
        msgapp_begin(d);
        break;

      case PNUT_UI_EVENT_INPUT_TAG:
        msgapp_input(d, &ev->kind.input);
        break;

      case PNUT_UI_EVENT_PAGE_TAG:
        if (ev->kind.page.screen == MSGAPP_INBOX)
          {
            msgapp_rows(d, ev->kind.page.first);
          }
        else if (ev->kind.page.screen == MSGAPP_THREAD && d->more &&
                 d->reading == 0)
          {
            d->first = ev->kind.page.first;
            msgapp_read(d, MSGAPP_READ_OLDER, d->oldest);
          }

        break;

      case PNUT_UI_EVENT_TEXT_TAG:
        msgapp_text(d, &ev->kind.text);
        break;

      case PNUT_UI_EVENT_SHOWN_TAG:
        if (d->screen == MSGAPP_THREAD)
          {
            d->screen = 0;
            msgapp_read(d, MSGAPP_READ_SHOW, 0);
          }
        else
          {
            d->screen = 0;
            msgapp_inbox(d);
          }

        break;

      case PNUT_UI_EVENT_STOP_TAG:
        msgapp_leave(d);          /* Its place given as it changed */
        break;

      default:
        break;
    }
}

static void msgapp_opened(FAR struct pnut_ui_client_s *client, int status,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct msgapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      msgapp_log(d, PNUT_LOG_ERROR, "open", status);
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static void msgapp_ui_state(FAR struct pnut_ui_client_s *client,
                            bool connected, FAR void *arg)
{
  FAR struct msgapp_s *d = arg;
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
  in.level = 2;
  if (pnut_ui_open(client, &in, MSGAPP_CREDIT, MSGAPP_TIMEOUT,
                   msgapp_opened, msgapp_event, d, &d->stream) < 0)
    {
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static void msgapp_msgs_state(FAR struct pnut_messages_client_s *client,
                              bool connected, FAR void *arg)
{
  FAR struct msgapp_s *d = arg;

  d->msgs_open = connected;
  if (connected)
    {
      msgapp_begin(d);
    }
}

/* That a conversation changed: the thread open read again, or the inbox */

static void msgapp_changed(FAR struct pnut_messages_change_reader_s *reader,
                           FAR const pnut_messages_change_t *msg,
                           FAR void *arg)
{
  FAR struct msgapp_s *d = arg;

  if (d->screen == MSGAPP_THREAD &&
      (msg->conversation == d->thread.id || msg->conversation == 0))
    {
      msgapp_read(d, MSGAPP_READ_FRESH, 0);
    }
  else if (d->screen == MSGAPP_INBOX)
    {
      d->focus = msg->conversation != 0 ? msg->conversation : d->focus;
      msgapp_inbox(d);
    }
}

static int msgapp_start(FAR struct pnut_module_s *module,
                        FAR struct pnut_loop_s *loop)
{
  FAR struct msgapp_s *d = (FAR struct msgapp_s *)module;
  int ret;

  ret = pnut_messages_connect(loop, MSGAPP_MESSAGES, msgapp_msgs_state, d,
                              &d->msgs);
  if (ret >= 0)
    {
      ret = pnut_ui_connect(loop, MSGAPP_UI, msgapp_ui_state, d, &d->ui);
    }

  if (ret < 0)
    {
      return ret;
    }

  if (pnut_messages_change_subscribe(loop, msgapp_changed, d,
                                     &d->changes) >= 0)
    {
      d->changes_open = true;
    }

  pnut_module_ready(module);
  return 0;
}

static void msgapp_stop(FAR struct pnut_module_s *module,
                        FAR struct pnut_loop_s *loop)
{
  FAR struct msgapp_s *d = (FAR struct msgapp_s *)module;

  if (d->changes_open)
    {
      pnut_messages_change_unsubscribe(&d->changes);
      d->changes_open = false;
    }

  pnut_ui_disconnect(&d->ui);
  pnut_messages_disconnect(&d->msgs);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void msgapp_init(FAR struct msgapp_s *d)
{
  memset(d, 0, sizeof(*d));
  d->module.name  = "messages-app";
  d->module.start = msgapp_start;
  d->module.stop  = msgapp_stop;
}
