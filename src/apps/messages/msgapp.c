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
 * SMS (M11), or as the conversation's transport says; the messages store's
 * (RFC 0029) through Messages, the system UI's through pnut.Ui.  The
 * inbox's conversations are read whole when it is shown (the system UI
 * keeps 200 rows), so its pages are answered from memory; a thread's
 * messages are read a page of six at a time, newest first, and the messages
 * topic says what changed.  The reply typed in a thread is kept for it from
 * the composer's echoes and given back with each Show of it, until it is
 * sent, the conversation is deleted, or another thread is opened (R54).
 * Deleting asks first.  Enter on a bubble reads its message again and shows
 * it whole, in the Editor's read-only mode (a bubble holds 320 bytes of up
 * to 1530).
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
#include <pnut/timer.h>

#include "msgapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MSGAPP_CREDIT    8
#define MSGAPP_TIMEOUT   5000
#define MSGAPP_RETRY     2000     /* The conversations read again after */

/* What a page of messages is read for */

#define MSGAPP_READ_SHOW   1      /* The thread's first screen */
#define MSGAPP_READ_OLDER  2      /* An older page the system UI asked */
#define MSGAPP_READ_FRESH  3      /* The newest again: something changed */
#define MSGAPP_READ_MARK   4      /* The newest's id, to mark read */
#define MSGAPP_READ_WHOLE  5      /* A message to read whole */

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void msgapp_inbox(FAR struct msgapp_s *d);
static void msgapp_open_thread(FAR struct msgapp_s *d,
                               FAR const struct msgapp_conv_s *c);
static void msgapp_read_page(FAR struct msgapp_s *d, uint64_t after);
static void msgapp_ask_remove(FAR struct msgapp_s *d, uint32_t row);
static void msgapp_read(FAR struct msgapp_s *d, uint8_t what,
                        uint64_t after);
static void msgapp_whole_next(FAR struct msgapp_s *d);
static void msgapp_drop_read(FAR struct msgapp_s *d);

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

/* A text copied, cut at a whole character when it is longer */

static void msgapp_cut(FAR char *out, FAR const char *text, size_t size)
{
  size_t n = strlen(text);

  if (n >= size)
    {
      n = size - 1;
      while (n > 0 && ((uint8_t)text[n] & 0xc0) == 0x80)
        {
          n--;
        }
    }

  memcpy(out, text, n);
  out[n] = '\0';
}

/* What a conversation is called: its title, a channel's name, or its peer */

static FAR const char *msgapp_name(FAR const struct msgapp_conv_s *c)
{
  return c->title[0] != '\0' ? c->title : c->peer;
}

/* The transport of the thread open, as Messages described it, or NULL: not
 * registered now
 */

static FAR const pnut_messages_transport_t *
msgapp_way(FAR struct msgapp_s *d)
{
  int i;

  for (i = 0; i < d->ways.transports_count; i++)
    {
      if (strcmp(d->ways.transports[i].name, d->thread.transport) == 0)
        {
          return &d->ways.transports[i];
        }
    }

  return NULL;
}

static FAR const char *msgapp_icon(FAR struct msgapp_s *d)
{
  FAR const pnut_messages_transport_t *way = msgapp_way(d);

  return way != NULL && way->icon[0] != '\0' ? way->icon : "messages";
}

/* The transports read: kept.  Nothing is drawn for them alone: the next
 * thread shown, and the next key typed, go by them.
 */

static void msgapp_ways(FAR struct pnut_messages_client_s *client,
                        int status,
                        FAR const pnut_messages_transports_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct msgapp_s *d = arg;

  if (status == PNUT_STATUS_OK && out != NULL)
    {
      d->ways = *out;
    }
}

static void msgapp_ask_ways(FAR struct msgapp_s *d)
{
  pnut_messages_transports_request_t in;

  memset(&in, 0, sizeof(in));
  if (pnut_messages_transports(&d->msgs, &in, MSGAPP_TIMEOUT, msgapp_ways,
                               d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "transports not asked");
    }
}

/* Its place, for the system UI to give back if the app is stopped behind:
 * the thread open (its id, transport and peer; then, where any is more than
 * an SMS's, its title and whether it is a group's and read-only), or
 * nothing for the inbox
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
      if (d->thread.title[0] != '\0' || d->thread.group ||
          d->thread.read_only)
        {
          p = in->token.size;
          t = strlen(d->thread.title) + 1;
          memcpy(in->token.bytes + p, d->thread.title, t);
          in->token.bytes[p + t] = (d->thread.group ? 1 : 0) |
                                   (d->thread.read_only ? 2 : 0);
          in->token.size = p + t + 1;
        }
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
  FAR const char *title;
  size_t left;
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

  title = peer + strlen(peer) + 1;
  left  = token->size - (size_t)(title - (FAR const char *)token->bytes);
  t     = strnlen(title, left);
  if (t + 2 == left && t < sizeof(d->thread.title))
    {
      strlcpy(d->thread.title, title, sizeof(d->thread.title));
      d->thread.group     = (title[t + 1] & 1) != 0;
      d->thread.read_only = (title[t + 1] & 2) != 0;
    }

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
  msgapp_cut(row->title, msgapp_name(c), sizeof(row->title));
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

/* The inbox: its conversations read again, then shown */

static void msgapp_inbox(FAR struct msgapp_s *d)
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

/* A message as a bubble: its text cut on a character's start, its time,
 * its mark.  One over 320 bytes (RFC 0029 allows 1530) is cut with an
 * ellipsis; Enter on it reads it whole (msgapp_open_whole()).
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
  msgapp_cut(b->from, m->sender, sizeof(b->from));
  b->at = !m->out && m->sent != 0 ? m->sent : m->stored;
  strlcpy(b->icon, msgapp_icon(d), sizeof(b->icon));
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

/* The thread on screen, as the system UI holds it (tpl_conversation.c):
 * the index of a message's bubble, by the id it was given, or -1
 */

static int msgapp_seen_find(FAR struct msgapp_s *d, uint32_t id)
{
  int i;

  for (i = 0; id != 0 && i < d->nseen; i++)
    {
      if ((uint32_t)d->seen[i].id == id)
        {
          return i;
        }
    }

  return -1;
}

static void msgapp_seen_drop(FAR struct msgapp_s *d, int i)
{
  memmove(&d->seen[i], &d->seen[i + 1],
          (d->nseen - i - 1) * sizeof(d->seen[0]));
  d->nseen--;
}

/* A bubble's first words, for a Confirm: cut on a character's start, an
 * ellipsis after them when cut
 */

static void msgapp_gist(FAR const char *text, FAR char *gist)
{
  size_t len = strlen(text);

  if (len < MSGAPP_GIST - 3)
    {
      memcpy(gist, text, len + 1);
      return;
    }

  len = MSGAPP_GIST - 4;
  while (len > 0 && ((uint8_t)text[len] & 0xc0) == 0x80)
    {
      len--;
    }

  memcpy(gist, text, len);
  strlcpy(gist + len, "\xe2\x80\xa6", MSGAPP_GIST - len);
}

/* A message's bubble put at index n (0: the oldest; nseen: the newest) */

static void msgapp_seen_put(FAR struct msgapp_s *d,
                            FAR const pnut_messages_message_t *m, int n)
{
  memmove(&d->seen[n + 1], &d->seen[n],
          (d->nseen - n) * sizeof(d->seen[0]));
  d->seen[n].id = m->id;
  msgapp_gist(m->text, d->seen[n].gist);
  d->nseen++;
}

/* A message's bubble sent as an Update: its own replaced, or a new one,
 * the newest, the oldest making room when the system UI is full; none
 * added while the newest are dropped
 */

static void msgapp_change_bubble(FAR struct msgapp_s *d,
                                 FAR const pnut_messages_message_t *m)
{
  int i = msgapp_seen_find(d, (uint32_t)m->id);

  if (i < 0 && d->newer)
    {
      return;                     /* Shown when the newest come back */
    }

  memset(&d->update, 0, sizeof(d->update));
  d->update.screen = MSGAPP_THREAD;
  d->update.which_change = PNUT_UI_UPDATE_REQUEST_BUBBLE_TAG;
  msgapp_bubble(d, &d->update.change.bubble, m);
  if (i >= 0)
    {
      msgapp_gist(m->text, d->seen[i].gist);
    }
  else
    {
      if (d->nseen == MSGAPP_KEPT)
        {
          msgapp_seen_drop(d, 0);
          d->more = true;
        }

      msgapp_seen_put(d, m, d->nseen);
    }

  msgapp_change(d);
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

/* The reply kept for a thread forgotten: sent, the conversation deleted,
 * or another thread opened (R54)
 */

static void msgapp_undraft(FAR struct msgapp_s *d)
{
  d->draft_of = 0;
  d->draft[0] = '\0';
}

/* The thread's composer: the network it goes by, the reply kept for it,
 * counted
 */

static void msgapp_composer(FAR struct msgapp_s *d, FAR pnut_ui_field_t *f)
{
  FAR const pnut_messages_transport_t *way = msgapp_way(d);

  strlcpy(f->placeholder, _("Message"), sizeof(f->placeholder));
  if (strcmp(d->thread.transport, "sms") == 0)
    {
      strlcpy(f->via, _("SMS"), sizeof(f->via));
    }
  else
    {
      msgapp_cut(f->via, way != NULL ? way->label : d->thread.transport,
                 sizeof(f->via));
    }

  strlcpy(f->via_icon, msgapp_icon(d), sizeof(f->via_icon));
  f->live = true;
  if (d->draft_of != 0 && d->draft_of == d->thread.id)
    {
      strlcpy(f->text, d->draft, sizeof(f->text));
    }

  msgapp_count(d, f->text, f->hint, sizeof(f->hint));
}

/* The thread's first screen: its newest messages, and the composer, but
 * where its transport was removed: only to read
 */

static void msgapp_show_thread(FAR struct msgapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_conversation_t *c = &in->content.conversation;
  int i;

  d->unreadable = false;
  memset(in, 0, sizeof(*in));
  in->screen = MSGAPP_THREAD;
  msgapp_cut(in->title, msgapp_name(&d->thread), sizeof(in->title));
  strlcpy(in->middle, _("Send"), sizeof(in->middle));
  in->middle_off = d->thread.read_only;
  in->options_count = 1;
  in->options[0].id = MSGAPP_OPT_REMOVE;
  strlcpy(in->options[0].label, _("Delete message"),
          sizeof(in->options[0].label));
  strlcpy(in->options[0].letter, "x", sizeof(in->options[0].letter));
  in->which_content = PNUT_UI_SHOW_REQUEST_CONVERSATION_TAG;

  /* Oldest first, the newest at the foot */

  d->nseen = 0;
  d->newer = false;
  for (i = 0; i < d->ngot; i++)
    {
      msgapp_bubble(d, &c->bubbles[i], &d->got[d->ngot - 1 - i]);
      msgapp_seen_put(d, &d->got[d->ngot - 1 - i], i);
    }

  c->bubbles_count = d->ngot;
  c->more = d->more;
  c->has_field = !d->thread.read_only;
  if (c->has_field)
    {
      msgapp_composer(d, &c->field);
    }

  d->screen = MSGAPP_THREAD;
  msgapp_show(d);
  msgapp_place(d);

  /* Opened: read up to its newest shown, also with nothing unread, which
   * tells Messages it was opened (its "Couldn't send" goes); behind, not
   * until it is on top again (R12)
   */

  if (d->ngot > 0 && !d->hidden)
    {
      msgapp_mark(d, d->thread.id, d->got[0].id);
      d->thread.unread = 0;
    }
}

/* An older page asked from first that is not read: answered all the same,
 * empty, with whether older ones are left.  Every page asked is answered:
 * the system UI owes it as it owes a page of rows (RFC 0037's late
 * answers, host.c), showing "Waiting for" and then "isn't responding"
 * without it, and its W asks no more until it came.
 */

static void msgapp_no_page(FAR struct msgapp_s *d, uint32_t first)
{
  FAR pnut_ui_bubbles_request_t *in = &d->bubbles;

  memset(in, 0, sizeof(*in));
  in->screen = MSGAPP_THREAD;
  in->first = first;
  in->more = d->more;
  if (pnut_ui_bubbles(&d->ui, in, MSGAPP_TIMEOUT, msgapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "older page not sent");
    }
}

/* An older page, oldest first, above what is loaded; more: whether older
 * ones are left above it.  The system UI takes it only from where it was
 * asked (its rule: the bubbles it holds then); one from elsewhere, as a
 * bubble came or went meanwhile, would be dropped: answered empty instead,
 * whether older ones are left staying as the pages taken said, and W asks
 * again from where the system UI is.
 */

static void msgapp_older_done(FAR struct msgapp_s *d, bool more)
{
  FAR pnut_ui_bubbles_request_t *in = &d->bubbles;
  int i;

  if (d->first != d->nseen)
    {
      msgapp_no_page(d, d->first);
      return;
    }

  memset(in, 0, sizeof(*in));
  in->screen = MSGAPP_THREAD;
  in->first = d->first;
  for (i = 0; i < d->ngot; i++)
    {
      msgapp_bubble(d, &in->bubbles[i], &d->got[d->ngot - 1 - i]);
    }

  in->bubbles_count = d->ngot;
  in->more = more;
  d->more = more;

  /* Each above the oldest, the page's newest first, as the system UI puts
   * them; full, the newest makes room (the owner's decision: the window
   * scrolls on)
   */

  for (i = 0; i < d->ngot; i++)
    {
      if (msgapp_seen_find(d, (uint32_t)d->got[i].id) < 0)
        {
          if (d->nseen == MSGAPP_KEPT)
            {
              d->dropped = d->seen[d->nseen - 1].id;
              msgapp_seen_drop(d, d->nseen - 1);
              d->newer = true;
            }

          msgapp_seen_put(d, &d->got[i], 0);
        }
    }

  if (pnut_ui_bubbles(&d->ui, in, MSGAPP_TIMEOUT, msgapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "older page not sent");
    }
}

/* The newest again: each bubble on screen replaced, and those newer than
 * it added, newest last.  An older one not on screen is not: it is above
 * the oldest held (one deleted made room in the newest six), and comes
 * with the older page.  Read, once it is on screen: not behind (R12), nor
 * while the newest are dropped for older pages (newer); the Show that
 * brings it reads it then.
 */

static void msgapp_fresh_done(FAR struct msgapp_s *d)
{
  int k;
  int i;

  for (k = 0; k < d->ngot; k++)
    {
      if (msgapp_seen_find(d, (uint32_t)d->got[k].id) >= 0)
        {
          break;                  /* The newest on screen */
        }
    }

  for (i = d->ngot - 1; i >= 0; i--)
    {
      if (i < k || msgapp_seen_find(d, (uint32_t)d->got[i].id) >= 0)
        {
          msgapp_change_bubble(d, &d->got[i]);
        }
    }

  if (d->ngot > 0 && !d->hidden && !d->got[0].out &&
      d->got[0].status == PNUT_MESSAGES_MESSAGE_STATUS_UNREAD &&
      msgapp_seen_find(d, (uint32_t)d->got[0].id) >= 0)
    {
      msgapp_mark(d, d->thread.id, d->got[0].id);
    }
}

/* A message read whole shown: the Editor's read-only mode, its text
 * written after the Show (kept: not while the one before is written)
 */

static void msgapp_show_whole(FAR struct msgapp_s *d)
{
  uint8_t was = d->screen;
  int ret;

  msgapp_build_whole(d);
  d->screen = MSGAPP_MESSAGE;
  ret = edtext_show(&d->ed, &d->show, d->whole, strlen(d->whole));
  if (ret < 0)
    {
      msgapp_log(d, PNUT_LOG_WARNING, "whole", ret);
      d->screen = was;            /* Not sent: still what it was */
    }
}

/* The text written down (or not): a message to read whole that waited
 * for it now read (from the thread), or shown again (Shown meanwhile)
 */

static void msgapp_written(FAR struct edtext_s *ed, int status)
{
  FAR struct msgapp_s *d = ed->arg;

  if (status != PNUT_STATUS_OK)
    {
      msgapp_log(d, PNUT_LOG_WARNING, "text not written", status);
    }

  if (!d->whole_wait)
    {
      return;
    }

  d->whole_wait = false;
  if (d->screen == MSGAPP_THREAD)
    {
      d->whole_owed = true;
      msgapp_whole_next(d);
    }
  else if (d->screen == MSGAPP_MESSAGE)
    {
      msgapp_show_whole(d);
    }
}

/* A message to read whole asked while another read was out: read now */

static void msgapp_whole_next(FAR struct msgapp_s *d)
{
  if (d->whole_owed && d->reading == 0)
    {
      d->whole_owed  = false;
      d->whole_pages = 0;
      msgapp_read(d, MSGAPP_READ_WHOLE, d->whole_after);
    }
}

/* A page read for the message to read whole: shown once found, from the
 * thread still on screen with no question over it; else the next page,
 * while it may still come
 */

static void msgapp_whole_page(FAR struct msgapp_s *d,
                              FAR const pnut_messages_page_t *out)
{
  int i;

  for (i = 0; i < out->messages_count; i++)
    {
      if ((uint32_t)out->messages[i].id != d->whole_row)
        {
          continue;
        }

      d->reading = 0;
      if (d->screen == MSGAPP_THREAD && d->ed.writing)
        {
          d->whole_wait = true;   /* Read again once the text is down */
        }
      else if (d->screen == MSGAPP_THREAD && d->asking == 0)
        {
          strlcpy(d->whole, out->messages[i].text, sizeof(d->whole));
          msgapp_show_whole(d);
        }

      msgapp_whole_next(d);
      return;
    }

  if (d->screen == MSGAPP_THREAD && out->more &&
      out->messages_count > 0 &&
      ++d->whole_pages < MSGAPP_WHOLE_PAGES)
    {
      msgapp_read_page(d, out->messages[out->messages_count - 1].id);
      return;
    }

  d->reading = 0;
  if (d->screen == MSGAPP_THREAD)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "message to read not found");
    }

  msgapp_whole_next(d);
}

/* Enter on a bubble: its message read again, whole, from the page that
 * starts with it, after the next newer bubble's (the newest held's: after
 * the last dropped for older pages, else from the newest, on through
 * pages while new ones came since); once the read out is done
 */

static void msgapp_open_whole(FAR struct msgapp_s *d, uint32_t row)
{
  int k = msgapp_seen_find(d, row);

  if (k < 0 || d->screen != MSGAPP_THREAD || d->loading ||
      d->asking != 0)
    {
      return;                     /* Not the thread's, or it is left */
    }

  d->whole_row   = row;
  d->whole_after = k + 1 < d->nseen ? d->seen[k + 1].id :
                   d->newer ? d->dropped : 0;
  d->whole_owed  = true;
  msgapp_whole_next(d);
}

/* The read out failed (refused, not answered in time, or not even asked):
 * a thread that cannot be read gives the inbox, read again (it may be gone
 * meanwhile); an older page asked is answered all the same, empty
 */

static void msgapp_read_failed(FAR struct msgapp_s *d)
{
  uint8_t reading = d->reading;

  d->reading = 0;
  if (reading == MSGAPP_READ_SHOW)
    {
      msgapp_inbox(d);
    }
  else if (reading == MSGAPP_READ_OLDER)
    {
      msgapp_no_page(d, d->first);
    }

  msgapp_whole_next(d);
}

/* A page of messages read: kept, the next asked until six, then used */

static void msgapp_page(FAR struct pnut_messages_client_s *client,
                        int status, FAR const pnut_messages_page_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct msgapp_s *d = arg;
  uint8_t reading = d->reading;
  int i;

  /* The answer to a read dropped, whatever it is: the read waiting for it
   * asked now.  A dropped Mark read still marks its conversation read,
   * up to the newest the answer has.
   */

  if (d->dropping)
    {
      d->dropping = false;
      if (d->marking != 0 && status == PNUT_STATUS_OK && out != NULL &&
          out->messages_count > 0)
        {
          msgapp_mark(d, d->marking, out->messages[0].id);
        }

      if (reading != 0)
        {
          msgapp_read_page(d, d->start);
        }

      return;
    }

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      msgapp_log(d, PNUT_LOG_WARNING, "read", status);
      msgapp_read_failed(d);
      return;
    }

  if (reading == MSGAPP_READ_WHOLE)
    {
      msgapp_whole_page(d, out);
      return;
    }

  for (i = 0; i < out->messages_count && d->ngot < MSGAPP_BUBBLES; i++)
    {
      d->got[d->ngot++] = out->messages[i];
    }

  /* Whether older ones are left: as the first screen says, and an older
   * page once the system UI takes it (msgapp_older_done); the newest again
   * says nothing of what is above the oldest held
   */

  if (reading == MSGAPP_READ_SHOW)
    {
      d->more = out->more;
    }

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
        msgapp_older_done(d, out->more);
        break;

      case MSGAPP_READ_FRESH:
        msgapp_fresh_done(d);
        break;

      default:
        break;
    }

  msgapp_whole_next(d);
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
      msgapp_read_failed(d);
    }
}

/* Start reading a page of the thread, for what, after a message's id (0:
 * the newest); one at a time.  While a dropped read's answer is awaited,
 * asked once it came.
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
  d->start = after;
  if (!d->dropping)
    {
      msgapp_read_page(d, after);
    }
}

/* The read going on is for what went before: its Read out dropped as its
 * answer comes (a read still waiting behind a dropped one is never asked);
 * a Mark read out is kept, done from that answer.  Only the read out
 * says what the answer is for: one waiting behind it changes nothing.
 */

static void msgapp_drop_read(FAR struct msgapp_s *d)
{
  if (d->reading != 0)
    {
      if (!d->dropping)
        {
          d->marking = d->reading == MSGAPP_READ_MARK ? d->thread.id : 0;
        }

      d->dropping = true;
      d->reading  = 0;
    }
}

static void msgapp_open_thread(FAR struct msgapp_s *d,
                               FAR const struct msgapp_conv_s *c)
{
  if (c->id != d->draft_of)
    {
      msgapp_undraft(d);          /* Another thread's */
    }

  msgapp_drop_read(d);
  d->whole_owed = false;
  d->whole_wait = false;
  d->thread = *c;
  d->focus  = c->id;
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
  int i;

  memset(&in, 0, sizeof(in));
  if (d->asking == MSGAPP_OPT_DELETE)
    {
      in.conversation = d->subject;
      if (d->subject == d->draft_of)
        {
          msgapp_undraft(d);
        }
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
      i = msgapp_seen_find(d, (uint32_t)d->subject);
      if (i >= 0)
        {
          msgapp_seen_drop(d, i);
        }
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

  d->sending = false;
  memset(&d->update, 0, sizeof(d->update));
  d->update.screen = MSGAPP_THREAD;
  if (status != PNUT_STATUS_OK || out == NULL)
    {
      /* Refused: not sent.  Not answered in time: Messages may have
       * queued it all the same (its bubble then comes with the topic),
       * so not "Not sent", which would have it sent twice.  A character
       * that its transport does not take may not show: said.
       */

      msgapp_log(d, PNUT_LOG_WARNING, "send", status);
      d->update.which_change = PNUT_UI_UPDATE_REQUEST_HINT_TAG;
      strlcpy(d->update.change.hint, status == PNUT_STATUS_TIMEOUT ?
              _("Not confirmed") : err != NULL &&
              err->code == PNUT_MESSAGES_ERROR_CODE_BAD_TEXT ?
              _("Not sent: character not allowed") : _("Not sent"),
              sizeof(d->update.change.hint));
      msgapp_change(d);
      return;
    }

  memset(&m, 0, sizeof(m));
  m.id = out->message;
  m.out = true;
  strlcpy(m.text, d->send.text, sizeof(m.text));
  m.stored = time(NULL);
  m.status = out->status;         /* Failed at once, its transport quiet */
  msgapp_change_bubble(d, &m);

  memset(&d->update, 0, sizeof(d->update));
  d->update.screen = MSGAPP_THREAD;
  d->update.which_change = PNUT_UI_UPDATE_REQUEST_DRAFT_TAG;
  msgapp_change(d);
  msgapp_undraft(d);              /* As the composer: emptied */

  memset(&d->update, 0, sizeof(d->update));
  d->update.screen = MSGAPP_THREAD;
  d->update.which_change = PNUT_UI_UPDATE_REQUEST_HINT_TAG;
  msgapp_count(d, "", d->update.change.hint, sizeof(d->update.change.hint));
  msgapp_change(d);
}

static void msgapp_text(FAR struct msgapp_s *d, FAR const pnut_ui_text_t *t)
{
  if (t->screen != MSGAPP_THREAD || d->screen != MSGAPP_THREAD)
    {
      return;
    }

  /* The composer's text, kept for the thread: what an echo or a submit
   * says is in it, until it is sent (R54)
   */

  d->draft_of = d->thread.id;
  strlcpy(d->draft, t->text, sizeof(d->draft));

  if (t->live)
    {
      /* The counter: quiet, drawn with the next redraw (RFC 0037) */

      memset(&d->update, 0, sizeof(d->update));
      d->update.screen = MSGAPP_THREAD;
      d->update.quiet = true;
      d->update.which_change = PNUT_UI_UPDATE_REQUEST_HINT_TAG;
      msgapp_count(d, t->text, d->update.change.hint,
                   sizeof(d->update.change.hint));
      msgapp_change(d);
      return;
    }

  /* Sent only on a person's own submit (RFC 0037), never the developer
   * shell's keys: the composer's text kept, as it was
   */

  if (!t->by_hand)
    {
      pnut_log(&d->module, PNUT_LOG_INFO, "send refused: not by hand");
      return;
    }

  /* One send at a time: Enter again before Messages answered would send
   * the same SMS twice; the composer is emptied once it answers
   */

  if (d->sending)
    {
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
      return;
    }

  d->sending = true;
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

static void msgapp_input(FAR struct msgapp_s *d,
                         FAR const pnut_ui_input_t *in)
{
  FAR const struct msgapp_conv_s *c;
  char question[sizeof(((FAR pnut_ui_confirm_t *)0)->question)];
  char name[sizeof(((FAR pnut_ui_show_request_t *)0)->title)];
  char line[64];

  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_BACK:
        if (in->screen == MSGAPP_MESSAGE)
          {
            /* The thread again, its newest (a read out dropped) */

            if (d->screen == MSGAPP_MESSAGE)
              {
                d->whole_owed = false;
                d->whole_wait = false;
                msgapp_drop_read(d);
                msgapp_read(d, MSGAPP_READ_SHOW, 0);
              }
          }
        else if (in->screen == MSGAPP_THREAD)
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
        c = msgapp_conv_of(d, in->row);
        if (in->screen == MSGAPP_INBOX && c != NULL)
          {
            msgapp_open_thread(d, c);
          }
        else if (in->screen == MSGAPP_THREAD)
          {
            msgapp_open_whole(d, in->row);    /* Enter on a bubble */
          }

        break;

      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
        c = msgapp_conv_of(d, in->row);
        if (in->screen == MSGAPP_INBOX && c != NULL)
          {
            if (in->option == MSGAPP_OPT_DELETE)
              {
                msgapp_cut(name, msgapp_name(c), sizeof(name));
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
        else if (in->screen == MSGAPP_THREAD &&
                 in->option == MSGAPP_OPT_REMOVE)
          {
            msgapp_ask_remove(d, in->row);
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

/* Thread > Options > Delete message: the Confirm names the message, by
 * its words.  From the composer, where no bubble is focused, the newest on
 * screen.
 */

static void msgapp_ask_remove(FAR struct msgapp_s *d, uint32_t row)
{
  char line[sizeof(((FAR pnut_ui_confirm_t *)0)->detail)];
  int i = row != 0 ? msgapp_seen_find(d, row) : d->nseen - 1;

  if (i < 0 && row == 0)
    {
      return;                     /* No message on screen */
    }

  if (i < 0)
    {
      msgapp_confirm(d, MSGAPP_OPT_REMOVE, row, _("Delete this message?"),
                     _("It is removed from this phone."));
      return;
    }

  snprintf(line, sizeof(line), _("\xe2\x80\x9c%s\xe2\x80\x9d is removed "
                                 "from this phone."), d->seen[i].gist);
  msgapp_confirm(d, MSGAPP_OPT_REMOVE, d->seen[i].id,
                 _("Delete this message?"), line);
}

/* An older page asked, from first (the bubbles the system UI holds): read
 * on from the oldest held.  Every page asked is answered: one that cannot
 * be read now (none left, another read out, or off the thread) at once,
 * empty; one asked again while an older page is read, by that page.
 */

static void msgapp_older(FAR struct msgapp_s *d, uint32_t first)
{
  if (d->reading == MSGAPP_READ_OLDER)
    {
      return;
    }

  if (d->screen != MSGAPP_THREAD || !d->more || d->reading != 0 ||
      d->nseen == 0)
    {
      msgapp_no_page(d, first);
      return;
    }

  d->first = first;
  msgapp_read(d, MSGAPP_READ_OLDER, d->seen[0].id);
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

/* A notification's action (Messages' own, src/data/messages.c): "open",
 * the conversation's id in 8 bytes, least significant first
 */

static void msgapp_action(FAR struct msgapp_s *d, FAR const char *action,
                          FAR const uint8_t *data, size_t len)
{
  uint64_t id = 0;
  size_t i;

  if (strcmp(action, "open") != 0 || len != 8)
    {
      return;
    }

  for (i = 0; i < 8; i++)
    {
      id |= (uint64_t)data[i] << (8 * i);
    }

  d->notified = id;
}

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
        if (ev->kind.welcome.reason == PNUT_UI_WELCOME_REASON_NOTIFIED)
          {
            msgapp_action(d, ev->kind.welcome.action,
                          ev->kind.welcome.action_data.bytes,
                          ev->kind.welcome.action_data.size);
          }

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
        else if (ev->kind.page.screen == MSGAPP_THREAD &&
                 ev->kind.page.newer)
          {
            /* Its newest back, after older pages dropped them: the
             * thread shown again, a read still out dropped (or, when it
             * cannot be read, the inbox).  Off the thread, the Show of
             * the screen coming answers it.
             */

            if (d->screen == MSGAPP_THREAD)
              {
                msgapp_drop_read(d);
                msgapp_read(d, MSGAPP_READ_SHOW, 0);
              }
          }
        else if (ev->kind.page.screen == MSGAPP_THREAD)
          {
            msgapp_older(d, ev->kind.page.first);
          }

        break;

      case PNUT_UI_EVENT_TEXT_TAG:
        msgapp_text(d, &ev->kind.text);
        break;

      case PNUT_UI_EVENT_NOTIFIED_TAG:
        msgapp_action(d, ev->kind.notified.action,
                      ev->kind.notified.action_data.bytes,
                      ev->kind.notified.action_data.size);
        if (d->notified != 0)
          {
            /* Read, then its conversation opened: the thread Shown began
             * reading again is not shown
             */

            msgapp_drop_read(d);
            d->screen = 0;
            msgapp_inbox(d);
          }

        break;

      case PNUT_UI_EVENT_HIDDEN_TAG:
        d->hidden = true;         /* Behind, kept warm: no marking read */
        break;

      case PNUT_UI_EVENT_SHOWN_TAG:
        d->hidden = false;
        if (d->screen == MSGAPP_THREAD)
          {
            /* Read again and shown, marked read: a read still out from
             * behind is dropped.  Still the thread's screen meanwhile:
             * what its composer echoes or submits counts (R54).
             */

            msgapp_drop_read(d);
            msgapp_read(d, MSGAPP_READ_SHOW, 0);
          }
        else if (d->screen == MSGAPP_MESSAGE)
          {
            /* The message read whole, again: once its text is down */

            if (d->ed.writing)
              {
                d->whole_wait = true;
              }
            else
              {
                msgapp_show_whole(d);
              }
          }
        else
          {
            d->screen = 0;        /* A Show owed: also "Couldn't read" */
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
  in.level = 4;                   /* The Editor: catalogue level 4 */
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
      msgapp_ask_ways(d);         /* First: known by the first thread */
      msgapp_begin(d);
    }
}

/* That a conversation changed: the thread open read again, or the inbox;
 * or only the transports, which are read again
 */

static void msgapp_changed(FAR struct pnut_messages_change_reader_s *reader,
                           FAR const pnut_messages_change_t *msg,
                           FAR void *arg)
{
  FAR struct msgapp_s *d = arg;

  if (msg->states)
    {
      msgapp_ask_ways(d);
      return;
    }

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

  if (d->retry != NULL)
    {
      pnut_timer_cancel(loop, d->retry);
      d->retry = NULL;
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
  edtext_init(&d->ed, &d->ui, NULL, 0, msgapp_written, NULL, d);
}

void msgapp_count(FAR struct msgapp_s *d, FAR const char *text,
                  FAR char *buf, size_t size)
{
  FAR const pnut_messages_transport_t *way = msgapp_way(d);
  FAR const pnut_messages_texts_t *texts;

  buf[0] = '\0';
  if (way == NULL)
    {
      if (strcmp(d->thread.transport, "sms") == 0)
        {
          msgapp_sms_count(text, buf, size);
        }

      return;
    }

  texts = d->thread.group ? &way->group : &way->direct;
  if (texts->unit == PNUT_MESSAGES_TEXTS_UNIT_SMS_PARTS)
    {
      msgapp_sms_count(text, buf, size);
    }
  else if (texts->max != 0)
    {
      snprintf(buf, size, "%lu/%lu", (unsigned long)strlen(text),
               (unsigned long)texts->max);
    }
}

void msgapp_build_whole(FAR struct msgapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = MSGAPP_MESSAGE;
  msgapp_cut(in->title, msgapp_name(&d->thread), sizeof(in->title));
  in->which_content = PNUT_UI_SHOW_REQUEST_EDITOR_TAG;
  in->content.editor.size = strlen(d->whole);
  in->content.editor.read_only = true;
}
