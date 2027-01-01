/****************************************************************************
 * pnut-os/src/apps/messages/msg_thread.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A conversation's thread: a Conversation with a composer that counts an
 * SMS (M11), or as the conversation's transport says.  Its messages are
 * read a page of six at a time, newest first, for whichever page needs
 * them: the thread, or a message read whole.  The reply typed in it is kept
 * from the composer's echoes and given back with each Show of it, until it
 * is sent, the conversation is deleted, or another thread is opened (R54).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>
#include <time.h>

#include <pnut/log.h>
#include <pnut/msg.h>

#include "msgapp.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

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
  words_cut(m->sender, b->from, sizeof(b->from));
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
      words_cut(way != NULL ? way->label : d->thread.transport, f->via,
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
  words_cut(msgapp_name(&d->thread), in->title, sizeof(in->title));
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

/* A message sent from the composer: its bubble, the composer emptied */

static void msgapp_sent(FAR struct pnut_messages_client_s *client,
                        int status, FAR const pnut_messages_sent_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct msgapp_s *d = arg;
  FAR pnut_messages_message_t *m = &d->sent;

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

  memset(m, 0, sizeof(*m));
  m->id = out->message;
  m->out = true;
  strlcpy(m->text, d->send.text, sizeof(m->text));
  m->stored = time(NULL);
  m->status = out->status;        /* Failed at once, its transport quiet */
  msgapp_change_bubble(d, m);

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

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* The thread on screen, as the system UI holds it (tpl_conversation.c):
 * the index of a message's bubble, by the id it was given, or -1
 */

int msgapp_seen_find(FAR struct msgapp_s *d, uint32_t id)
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

void msgapp_seen_drop(FAR struct msgapp_s *d, int i)
{
  memmove(&d->seen[i], &d->seen[i + 1],
          (d->nseen - i - 1) * sizeof(d->seen[0]));
  d->nseen--;
}

/* The reply kept for a thread forgotten: sent, the conversation deleted,
 * or another thread opened (R54)
 */

void msgapp_undraft(FAR struct msgapp_s *d)
{
  d->draft_of = 0;
  d->draft[0] = '\0';
}

void msgapp_read_page(FAR struct msgapp_s *d, uint64_t after)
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

void msgapp_read(FAR struct msgapp_s *d, uint8_t what,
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

void msgapp_drop_read(FAR struct msgapp_s *d)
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

void msgapp_open_thread(FAR struct msgapp_s *d,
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

void msgapp_text(FAR struct msgapp_s *d, FAR const pnut_ui_text_t *t)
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

/* An older page asked, from first (the bubbles the system UI holds): read
 * on from the oldest held.  Every page asked is answered: one that cannot
 * be read now (none left, another read out, or off the thread) at once,
 * empty; one asked again while an older page is read, by that page.
 */

void msgapp_older(FAR struct msgapp_s *d, uint32_t first)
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

/* Back to the inbox, a bubble opened, or an option of it */

void msgapp_thread_input(FAR struct msgapp_s *d,
                         FAR const pnut_ui_input_t *in)
{
  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_BACK:
        d->focus = d->thread.id;
        msgapp_inbox(d);
        break;

      case PNUT_UI_INPUT_ACTION_ROW_OPENED:
        msgapp_open_whole(d, in->row);        /* Enter on a bubble */
        break;

      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
        if (in->option == MSGAPP_OPT_REMOVE)
          {
            msgapp_ask_remove(d, in->row);
          }

        break;

      default:
        break;
    }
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
