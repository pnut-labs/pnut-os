/****************************************************************************
 * pnut-os/src/apps/messages/msgapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Messages app (RFC 0037, the canvas's Proto-Messages and Msg-*
 * boards), its core: its connections to the system UI (pnut.Ui) and to
 * Messages (RFC 0029), whose store it shows and whose topic says what
 * changed; what it shows first, and its place, kept for when it is stopped
 * behind; the owner's keys, each given to the page it was pressed on; what
 * a page sends; and deleting, which asks first.  Its pages: the inbox
 * (msg_inbox.c), a conversation's thread (msg_thread.c), a message read
 * whole (msg_whole.c).
 *
 * A message's text, a peer and a number are never logged (RFC 0026).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/msg.h>
#include <pnut/timer.h>

#include "msgapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MSGAPP_CREDIT    8

/****************************************************************************
 * Private Functions
 ****************************************************************************/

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

/* A key's meaning, to the page it was pressed on, by the event's screen */

static void msgapp_input(FAR struct msgapp_s *d,
                         FAR const pnut_ui_input_t *in)
{
  if (in->action == PNUT_UI_INPUT_ACTION_CONFIRMED)
    {
      if (in->screen == MSGAPP_SHEET && d->asking != 0)
        {
          msgapp_delete(d);
        }
    }
  else if (in->action == PNUT_UI_INPUT_ACTION_CANCELLED)
    {
      d->asking = 0;
    }
  else if (in->screen == MSGAPP_THREAD)
    {
      msgapp_thread_input(d, in);
    }
  else if (in->screen == MSGAPP_MESSAGE)
    {
      msgapp_whole_input(d, in);
    }
  else if (in->action == PNUT_UI_INPUT_ACTION_BACK)
    {
      msgapp_leave(d);
    }
  else if (in->screen == MSGAPP_INBOX)
    {
      msgapp_inbox_input(d, in);
    }
}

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

void msgapp_log(FAR struct msgapp_s *d, int level,
                FAR const char *what, int status)
{
  pnut_log(&d->module, level, "%s: %d", what, status);
}

/* The system UI answered a request: a refusal is logged */

void msgapp_done(FAR struct pnut_ui_client_s *client, int status,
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

void msgapp_show(FAR struct msgapp_s *d)
{
  int ret = pnut_ui_show(&d->ui, &d->show, MSGAPP_TIMEOUT, msgapp_done, d);

  if (ret < 0)
    {
      msgapp_log(d, PNUT_LOG_WARNING, "show", ret);
    }
}

void msgapp_change(FAR struct msgapp_s *d)
{
  int ret = pnut_ui_update(&d->ui, &d->update, MSGAPP_TIMEOUT, msgapp_done,
                           d);

  if (ret < 0)
    {
      msgapp_log(d, PNUT_LOG_WARNING, "update", ret);
    }
}

/* What a conversation is called: its title, a channel's name, or its peer */

FAR const char *msgapp_name(FAR const struct msgapp_conv_s *c)
{
  return c->title[0] != '\0' ? c->title : c->peer;
}

/* Its place, for the system UI to give back if the app is stopped behind:
 * the thread open (its id, transport and peer; then, where any is more than
 * an SMS's, its title and whether it is a group's and read-only), or
 * nothing for the inbox
 */

void msgapp_place(FAR struct msgapp_s *d)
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

/* A Confirm sheet over the screen: deleting asks first */

void msgapp_confirm(FAR struct msgapp_s *d, uint32_t option,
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

void msgapp_init(FAR struct msgapp_s *d)
{
  memset(d, 0, sizeof(*d));
  d->module.name  = "messages-app";
  d->module.start = msgapp_start;
  d->module.stop  = msgapp_stop;
  edtext_init(&d->ed, &d->ui, NULL, 0, msgapp_written, NULL, d);
}
