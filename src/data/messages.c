/****************************************************************************
 * pnut-os/src/data/messages.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Messages (RFC 0029): the device's one store of text messages, served to
 * the system UI, the Messages app and the developer's shell, and filled
 * by the transports: sms, Telephony's; each mesh's, the mesh layer's; an
 * app's own.  Up to eight are registered at once, each described by its
 * program, with a state of its own; who may do what is asked of Service
 * states, by the caller's program and its permissions.  The store's files
 * are read at start on a worker; every change after that goes to the
 * workers one at a time, and is answered once it is on flash.  Message
 * texts, peers, senders and titles are never logged (RFC 0026).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pnut/log.h>
#include <pnut/msg.h>
#include <pnut/sms.h>
#include <pnut/worker.h>

#ifdef CONFIG_LIBC_LOCALE_GETTEXT
#  include <libintl.h>
#endif

#include "messages.h"

/* Messages' notifications' texts, translated in the app's own domain
 * (RFC 0037; the owner, 2026-11-20): Messages and its service share one
 * catalogue.  Without gettext, the English.
 */

#ifdef CONFIG_LIBC_LOCALE_GETTEXT
#  define _(s)  dgettext(MESSAGES_APP, s)
#else
#  define _(s)  (s)
#endif

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void msg_next(FAR struct messages_s *m);
static void msg_written(FAR struct pnut_loop_s *loop, FAR void *arg);
static bool msg_submit(FAR struct messages_s *m, uint8_t kind,
                       pnut_job_run_t run, pnut_job_done_t done,
                       FAR void *work);
static int msg_state(FAR const struct messages_transport_s *t);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: msg_from_work
 *
 * Description:
 *   The module whose work a job had: each job is given its part of the
 *   module's work, and touches nothing else.
 *
 ****************************************************************************/

static FAR struct messages_s *msg_from_work(FAR void *arg)
{
  return (FAR struct messages_s *)((FAR char *)arg -
                                   offsetof(struct messages_s, work));
}

/****************************************************************************
 * Name: msg_fail
 ****************************************************************************/

static void msg_fail(FAR struct messages_s *m,
                     FAR const struct pnut_request_s *req, int status,
                     uint32_t code, FAR const char *text)
{
  pnut_messages_fail(&m->server, req, status, code, text);
}

/****************************************************************************
 * Name: msg_notify, msg_notify_all, msg_notify_full
 *
 * Description:
 *   The Messages app's notifications (RFC 0029, RFC 0020): one for each
 *   conversation with unread messages, its group the conversation's id,
 *   its title the conversation's, or the peer, and its text the newest's
 *   start, taken back once none is unread; posted quietly unless a delivery
 *   is announced; a group conversation's on a channel of its own.  A store
 *   full, and a message that could not be sent, have their own.  Neither
 *   the peer nor the text is logged.
 *
 ****************************************************************************/

static void msg_sync(FAR struct messages_s *m);
static void msg_due_run(FAR struct messages_s *m);

/* An answer: room for one more call, the calls waiting first, then the
 * re-sync's
 */

static void msg_notified(FAR struct pnut_notifications_client_s *client,
                         int status,
                         FAR const pnut_notifications_post_reply_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  msg_due_run(arg);
  msg_sync(arg);
}

static void msg_unnotified(FAR struct pnut_notifications_client_s *client,
                           int status,
                           FAR const pnut_notifications_reply_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  msg_due_run(arg);
  msg_sync(arg);
}

static bool msg_notify_ready(FAR struct messages_s *m)
{
  return m->notifs_open && m->loaded &&
         pnut_client_connected(m->notifs.client);
}

/* Posted for the Messages app, its main action opening a conversation;
 * with time, when what it tells happened (0: now), taken when quiet
 */

static int msg_post(FAR struct messages_s *m, FAR const char *channel,
                    FAR const char *group, FAR const char *title,
                    FAR const char *text, uint64_t conversation,
                    int64_t time, bool quiet)
{
  FAR pnut_notifications_post_request_t *req;
  FAR pnut_notification_t *n;
  int ret;
  int i;

  req = calloc(1, sizeof(*req));       /* About 2 KB: not on the stack */
  if (req == NULL)
    {
      return -ENOMEM;
    }

  req->has_notification = true;
  req->quiet            = quiet;
  n = &req->notification;
  strlcpy(n->app, MESSAGES_APP, sizeof(n->app));
  strlcpy(n->channel, channel, sizeof(n->channel));
  strlcpy(n->group, group, sizeof(n->group));
  strlcpy(n->title, title, sizeof(n->title));
  strlcpy(n->text, text, sizeof(n->text));
  n->time     = time;
  n->has_main = true;
  strlcpy(n->main.name, "open", sizeof(n->main.name));
  for (i = 0; i < 8; i++)
    {
      n->main.data.bytes[i] = (uint8_t)(conversation >> (8 * i));
    }

  n->main.data.size = 8;
  ret = pnut_notifications_post(&m->notifs, req, 0, msg_notified, m);
  if (ret < 0)
    {
      pnut_log(&m->module, PNUT_LOG_DEBUG, "Cannot post a notification");
    }

  free(req);
  return ret;
}

/* A group taken back; with forget, its lines in the history too: only
 * for a conversation deleted, never for one read (R2)
 */

static int msg_unpost(FAR struct messages_s *m, FAR const char *group,
                      bool forget)
{
  pnut_notifications_cancel_request_t req;
  int ret;

  memset(&req, 0, sizeof(req));
  strlcpy(req.app, MESSAGES_APP, sizeof(req.app));
  strlcpy(req.group, group, sizeof(req.group));
  req.forget = forget;
  ret = pnut_notifications_cancel(&m->notifs, &req, 0, msg_unnotified, m);
  if (ret < 0)
    {
      pnut_log(&m->module, PNUT_LOG_DEBUG,
               "Cannot take a notification back");
    }

  return ret;
}

/* A conversation's "Couldn't send" taken back: the conversation opened
 * (marked read), a message sent into it again, its last failed one sent or
 * delivered after all, or gone (D10), and then its history lines with it.
 * Whether one was posted is not known (it may be from before a restart)
 */

static int msg_unfail(FAR struct messages_s *m, uint64_t conversation)
{
  char group[32];

  if (!msg_notify_ready(m))
    {
      return -ENOTCONN;
    }

  snprintf(group, sizeof(group), "failed-%" PRIu64, conversation);
  return msg_unpost(m, group,
                    store_find(&m->store, conversation) == NULL);
}

/* What a conversation is called: its title, or its peer */

static FAR const char *msg_title(FAR const struct store_conv_s *conv)
{
  return conv->about.title[0] != '\0' ? conv->about.title : conv->peer;
}

/* A conversation's notification in step with it: posted while it has
 * unread messages, taken back when it has none
 */

static void msg_tell(FAR struct messages_s *m, uint64_t conversation,
                     uint8_t what, bool loud);

static int msg_notify(FAR struct messages_s *m, uint64_t conversation,
                      bool quiet)
{
  FAR struct store_conv_s *conv;
  char group[24];
  int ret;

  if (!msg_notify_ready(m))
    {
      return -ENOTCONN;
    }

  snprintf(group, sizeof(group), "%" PRIu64, conversation);
  conv = store_find(&m->store, conversation);
  if (conv == NULL)
    {
      /* Deleted: all its notifications taken back (D10), its history
       * lines with them (R2)
       */

      ret = msg_unpost(m, group, true);
      if (ret >= 0)
        {
          msg_tell(m, conversation, MESSAGES_DUE_UNFAIL, false);
        }

      return ret;
    }

  if (conv->unread == 0)
    {
      return msg_unpost(m, group, false);   /* Read: the history keeps it */
    }

  /* Posted again (quietly), it carries its newest message's time, not
   * the time of the re-post (D11)
   */

  return msg_post(m, conv->about.group ? "groups" : "new", group,
                  msg_title(conv), conv->latest, conversation, conv->stored,
                  quiet);
}

/* "Couldn't send" posted while its conversation is there: with an alert,
 * or quietly once Notifications is back from away (R8); with the time the
 * send failed, by which a late one is placed (R51)
 */

static int msg_post_failed(FAR struct messages_s *m, uint64_t conversation,
                           int64_t when, bool quiet)
{
  FAR struct store_conv_s *conv;
  char group[32];

  if (!msg_notify_ready(m))
    {
      return -ENOTCONN;
    }

  conv = store_find(&m->store, conversation);
  if (conv == NULL)
    {
      return 0;
    }

  snprintf(group, sizeof(group), "failed-%" PRIu64, conversation);
  return msg_post(m, "failed", group, msg_title(conv),
                  _("Couldn\xe2\x80\x99t send"), conversation, when, quiet);
}

/* The store full: "A message could not be kept" posted under the app's
 * own name, or taken back
 */

static int msg_post_full(FAR struct messages_s *m, bool quiet)
{
  if (!msg_notify_ready(m))
    {
      return -ENOTCONN;
    }

  return msg_post(m, "full", "full", _("Messages"),
                  _("A message could not be kept"), 0, 0, quiet);
}

static int msg_unfull(FAR struct messages_s *m)
{
  if (!msg_notify_ready(m))
    {
      return -ENOTCONN;
    }

  return msg_unpost(m, "full", false);
}

/* A call waiting sent */

static int msg_due_send(FAR struct messages_s *m,
                        FAR const struct messages_due_s *d)
{
  switch (d->what)
    {
      case MESSAGES_DUE_NOTE:
        return msg_notify(m, d->conversation, !d->loud);

      case MESSAGES_DUE_FAILED:
        return msg_post_failed(m, d->conversation, d->time, !d->loud);

      case MESSAGES_DUE_FULL:
        return msg_post_full(m, !d->loud);

      case MESSAGES_DUE_UNFULL:
        return msg_unfull(m);

      default:
        return msg_unfail(m, d->conversation);
    }
}

/* Whether a waiting call is undone by a later one: a post and its
 * take-back, of one conversation's "Couldn't send", or of the store's
 * full
 */

static bool msg_due_undoes(FAR const struct messages_due_s *later,
                           FAR const struct messages_due_s *w)
{
  if (later->conversation != w->conversation)
    {
      return false;
    }

  if (later->what == MESSAGES_DUE_FAILED ||
      later->what == MESSAGES_DUE_UNFAIL)
    {
      return w->what == MESSAGES_DUE_FAILED ||
             w->what == MESSAGES_DUE_UNFAIL;
    }

  return (later->what == MESSAGES_DUE_FULL ||
          later->what == MESSAGES_DUE_UNFULL) &&
         (w->what == MESSAGES_DUE_FULL || w->what == MESSAGES_DUE_UNFULL);
}

/* A call kept waiting: again at the front, as it was; or at the end, a
 * conversation's own once (an alert kept), and a "Couldn't send" or the
 * store's full posted or taken back after what came before it, the one
 * it undoes no longer waiting.  No room: one given up, the last before
 * the front, the oldest before the end.
 */

static void msg_due_keep(FAR struct messages_s *m,
                         FAR const struct messages_due_s *d, bool front)
{
  FAR struct messages_due_s *w;
  uint8_t kept = 0;
  uint8_t i;

  if (front)
    {
      if (m->ndue == MESSAGES_DUE)
        {
          m->ndue--;
        }

      memmove(&m->due[1], &m->due[0], m->ndue * sizeof(m->due[0]));
      m->due[0] = *d;
      m->ndue++;
      return;
    }

  for (i = 0; i < m->ndue; i++)
    {
      w = &m->due[i];
      if (w->conversation == d->conversation &&
          w->what == MESSAGES_DUE_NOTE && d->what == MESSAGES_DUE_NOTE)
        {
          w->loud = w->loud || d->loud;
          return;
        }

      if (!msg_due_undoes(d, w))
        {
          m->due[kept++] = *w;
        }
    }

  m->ndue = kept;
  if (m->ndue == MESSAGES_DUE)
    {
      pnut_log(&m->module, PNUT_LOG_WARNING,
               "Notifications behind: a change not told");
      m->ndue--;
      memmove(&m->due[0], &m->due[1], m->ndue * sizeof(m->due[0]));
    }

  m->due[m->ndue++] = *d;
}

/* The calls waiting, the first first, while there is room */

static void msg_due_run(FAR struct messages_s *m)
{
  struct messages_due_s d;

  while (m->ndue > 0 && msg_notify_ready(m))
    {
      d = m->due[0];
      m->ndue--;
      memmove(&m->due[0], &m->due[1], m->ndue * sizeof(m->due[0]));
      if (msg_due_send(m, &d) < 0)
        {
          msg_due_keep(m, &d, true);
          return;                 /* No room: at the next answer */
        }
    }
}

/* With Notifications away, what waits: what the re-sync cannot make up
 * for, a conversation gone and a "Couldn't send" posted or taken back,
 * told once it is back, quietly (R8, A26); a conversation still there is
 * posted again quietly by the re-sync, the store's full told again
 */

static bool msg_due_away_keeps(FAR struct messages_s *m,
                               FAR const struct messages_due_s *d)
{
  return d->what == MESSAGES_DUE_FAILED || d->what == MESSAGES_DUE_UNFAIL ||
         (d->what == MESSAGES_DUE_NOTE &&
          store_find(&m->store, d->conversation) == NULL);
}

static void msg_due_away(FAR struct messages_s *m)
{
  uint8_t kept = 0;
  uint8_t i;

  for (i = 0; i < m->ndue; i++)
    {
      if (msg_due_away_keeps(m, &m->due[i]))
        {
          m->due[kept] = m->due[i];
          m->due[kept++].loud = false;
        }
    }

  m->ndue = kept;
}

/* A "Couldn't send" posted or taken back, kept count of: the notices
 * Messages has up (it cannot see one the owner dismissed, nor one from
 * before it started).  Full: the oldest forgotten.
 */

static void msg_failed_up(FAR struct messages_s *m, uint64_t conversation,
                          bool up)
{
  uint8_t i;

  for (i = 0; i < m->nfailed_up; i++)
    {
      if (m->failed_up[i] == conversation)
        {
          m->nfailed_up--;
          memmove(&m->failed_up[i], &m->failed_up[i + 1],
                  (m->nfailed_up - i) * sizeof(m->failed_up[0]));
          break;
        }
    }

  if (!up)
    {
      return;
    }

  if (m->nfailed_up == MESSAGES_NOTICES)
    {
      m->nfailed_up--;
      memmove(&m->failed_up[0], &m->failed_up[1],
              m->nfailed_up * sizeof(m->failed_up[0]));
    }

  m->failed_up[m->nfailed_up++] = conversation;
}

/* A change told now, or once there is room: a call that found none (8
 * in flight, a re-sync going on) waits, sent at the next answer before
 * the re-sync's.  With Notifications away, only what the re-sync cannot
 * make up for waits, told quietly once it is back.
 */

static void msg_tell(FAR struct messages_s *m, uint64_t conversation,
                     uint8_t what, bool loud)
{
  struct messages_due_s d;

  if (!m->notifs_open)
    {
      return;
    }

  memset(&d, 0, sizeof(d));
  d.conversation = conversation;
  d.what         = what;
  d.loud         = loud;
  if (what == MESSAGES_DUE_FAILED || what == MESSAGES_DUE_UNFAIL)
    {
      msg_failed_up(m, conversation, what == MESSAGES_DUE_FAILED);
    }

  /* A failure keeps its time while it waits (R51) */

  if (what == MESSAGES_DUE_FAILED)
    {
      d.time = (int64_t)time(NULL);
    }

  if (!msg_notify_ready(m))
    {
      if (msg_due_away_keeps(m, &d))
        {
          d.loud = false;
          msg_due_keep(m, &d, false);
        }

      return;
    }

  /* Calls waiting: this one after them, in order */

  if (m->ndue > 0)
    {
      msg_due_keep(m, &d, false);
      msg_due_run(m);
      return;
    }

  if (msg_due_send(m, &d) < 0)
    {
      msg_due_keep(m, &d, false);
    }
}

/* The conversation the re-sync takes next: the oldest past its cursor (by
 * its newest message's time, then its id), so that one moved or gone
 * meanwhile makes it miss none; or NULL
 */

static FAR struct store_conv_s *msg_sync_next(FAR struct messages_s *m)
{
  FAR struct store_conv_s *next = NULL;
  FAR struct store_conv_s *c;
  uint32_t i;

  for (i = 0; i < m->store.nconvs; i++)
    {
      c = &m->store.convs[i];
      if ((c->stored > m->sync_stored ||
           (c->stored == m->sync_stored && c->id > m->sync_id)) &&
          (next == NULL || c->stored < next->stored ||
           (c->stored == next->stored && c->id < next->id)))
        {
          next = c;
        }
    }

  return next;
}

/* Whether the re-sync leaves an unread conversation alone: Notifications
 * keeps an app's 16 at most, its own oldest going to the history (D8),
 * so only the newest unread are posted again, as many as it keeps less
 * the notices up, a "Couldn't send" and the store's full (one there, or
 * that may be kept from before) (R7, R20)
 */

static bool msg_sync_skips(FAR struct messages_s *m,
                           FAR const struct store_conv_s *c)
{
  FAR const struct store_conv_s *o;
  uint32_t notices = m->nfailed_up + (m->full_posted ? 1 : 0);
  uint32_t newer = 0;
  uint32_t i;

  if (c->unread == 0)
    {
      return false;               /* Taken back */
    }

  for (i = 0; i < m->store.nconvs; i++)
    {
      o = &m->store.convs[i];
      newer += o->unread > 0 &&
               (o->stored > c->stored ||
                (o->stored == c->stored && o->id > c->id));
    }

  return newer + notices >= MESSAGES_NOTICES;
}

/* Notifications reached (again): every conversation brought in step,
 * quietly, the oldest first (posted anew, the newest is listed first), a
 * call at a time as the client has room (8 in flight), the rest as
 * answers come back; an unread one past those Notifications keeps gets
 * no call
 */

static void msg_sync(FAR struct messages_s *m)
{
  FAR struct store_conv_s *c;

  while (m->syncing && msg_notify_ready(m))
    {
      c = msg_sync_next(m);
      if (c == NULL)
        {
          m->syncing = false;     /* Done: later changes come one by one */
          return;
        }

      if (!msg_sync_skips(m, c) && msg_notify(m, c->id, true) < 0)
        {
          return;                 /* No room: at the next answer */
        }

      m->sync_stored = c->stored;
      m->sync_id     = c->id;
    }
}

/* The store full: posted as it becomes full (quietly when told again:
 * one that may be kept from before), taken back once room is made, the
 * store within its limit (D10); each waiting with the other calls when
 * they found no room
 */

static void msg_notify_full(FAR struct messages_s *m, bool quiet)
{
  if (!msg_notify_ready(m))
    {
      return;
    }

  if (m->full && (!m->full_posted || m->full_maybe))
    {
      quiet          = quiet || m->full_maybe;
      m->full_posted = true;
      m->full_maybe  = false;
      msg_tell(m, 0, MESSAGES_DUE_FULL, !quiet);
    }
  else if (!m->full && m->full_posted &&
           m->store.bytes <= m->store.limit)
    {
      m->full_posted = false;
      m->full_maybe  = false;
      msg_tell(m, 0, MESSAGES_DUE_UNFULL, false);
    }
}

static void msg_notify_all(FAR struct messages_s *m)
{
  if (m->notifs_synced || !msg_notify_ready(m))
    {
      return;
    }

  m->notifs_synced = true;
  m->syncing       = true;
  m->sync_stored   = INT64_MIN;
  m->sync_id       = 0;
  msg_due_run(m);

  /* Full: told again.  Not full: Notifications may have kept it from
   * before (a restart of either), taken back once there is room, or told
   * again if the store is found full
   */

  m->full_posted = !m->full;
  m->full_maybe  = !m->full;
  msg_notify_full(m, true);
  msg_sync(m);
}

static void msg_notifs_state(FAR struct pnut_notifications_client_s *client,
                             bool connected, FAR void *arg)
{
  FAR struct messages_s *m = arg;

  /* Reached again: Notifications may have restarted; everything posted
   * again, quietly
   */

  m->notifs_synced = false;
  if (connected)
    {
      msg_notify_all(m);
    }
  else
    {
      msg_due_away(m);
    }
}

/****************************************************************************
 * Name: msg_announce, msg_publish, msg_states
 *
 * Description:
 *   On the messages topic: that a conversation changed, its id; or that
 *   only the transports did.  With the unread messages in all, whether the
 *   store is full, and the transports with their states; no text, no peer,
 *   no title.
 *
 ****************************************************************************/

static void msg_announce(FAR struct messages_s *m, uint64_t conversation,
                         bool states)
{
  FAR pnut_messages_change_t *msg = &m->change;
  FAR pnut_messages_transport_brief_t *b;
  FAR const struct messages_transport_s *t;
  int ret;
  int i;

  if (m->changes == NULL)
    {
      return;
    }

  memset(msg, 0, sizeof(*msg));
  msg->conversation = conversation;
  msg->unread       = store_unread(&m->store);
  msg->full         = m->full;
  msg->seq          = ++m->seq;
  msg->states       = states;
  for (i = 0; i < MESSAGES_TRANSPORTS; i++)
    {
      t = &m->transports[i];
      if (!t->used || t->removed)
        {
          continue;
        }

      b = &msg->transports[msg->transports_count++];
      b->state = (pnut_messages_transport_state_t)msg_state(t);
      strlcpy(b->transport, t->about.name, sizeof(b->transport));
      strlcpy(b->label, t->about.label, sizeof(b->label));
      strlcpy(b->reason, t->about.reason, sizeof(b->reason));
    }

  ret = pnut_messages_change_publish(m->changes, msg);
  if (ret < 0)
    {
      pnut_log(&m->module, PNUT_LOG_WARNING,
               "Cannot announce a change: %d", ret);
    }
}

static void msg_publish(FAR struct messages_s *m, uint64_t conversation)
{
  if (conversation != 0)
    {
      msg_tell(m, conversation, MESSAGES_DUE_NOTE, m->loud);
    }

  msg_notify_full(m, false);
  msg_announce(m, conversation, false);
}

static void msg_states(FAR struct messages_s *m)
{
  msg_announce(m, 0, true);
}

/****************************************************************************
 * Name: msg_slot
 *
 * Description:
 *   A place in the queue for a job, cleared, to be filled there (a job is
 *   too large for the loop's stack): at the front for Messages' own,
 *   which put the store in order before the next caller's.
 *
 * Returned Value:
 *   The place; NULL when the queue is full.
 *
 ****************************************************************************/

static FAR struct messages_job_s *msg_slot(FAR struct messages_s *m,
                                           bool front)
{
  FAR struct messages_job_s *job;
  uint8_t i;

  if (m->count == MESSAGES_QUEUE)
    {
      return NULL;
    }

  if (front)
    {
      m->head = (uint8_t)((m->head + MESSAGES_QUEUE - 1) % MESSAGES_QUEUE);
      i = m->head;
    }
  else
    {
      i = (uint8_t)((m->head + m->count) % MESSAGES_QUEUE);
    }

  m->count++;
  job = &m->queue[i];
  memset(job, 0, sizeof(*job));
  return job;
}

/****************************************************************************
 * Name: msg_own
 *
 * Description:
 *   One of Messages' own jobs about a conversation, unless it waits
 *   already.  A full queue drops it: the newest text is read again at the
 *   next start, and a conversation left empty removed then.
 *
 ****************************************************************************/

static void msg_own(FAR struct messages_s *m, uint8_t kind,
                    uint64_t conversation)
{
  FAR struct messages_job_s *job;
  uint8_t i;

  for (i = 0; i < m->count; i++)
    {
      job = &m->queue[(m->head + i) % MESSAGES_QUEUE];
      if (!job->answer && job->kind == kind &&
          job->in.conversation == conversation)
        {
          return;                 /* Waiting already */
        }
    }

  job = msg_slot(m, true);
  if (job != NULL)
    {
      job->kind = kind;
      job->in.conversation = conversation;
    }
}

/****************************************************************************
 * Name: msg_after
 *
 * Description:
 *   After a change: room made where the store passed its limit, the store
 *   no longer full once it is within it, a segment of deleted messages
 *   rewritten after a deletion, or once a busy group's oldest went (RFC
 *   0029), and a conversation's newest text read again where its newest
 *   went.  Announced.
 *
 ****************************************************************************/

static void msg_after(FAR struct messages_s *m, uint64_t conversation,
                      bool deleted)
{
  FAR struct store_conv_s *conv;

  if (m->full && m->store.bytes <= m->store.limit)
    {
      m->full = false;
    }

  msg_publish(m, conversation);
  conv = store_find(&m->store, conversation);
  if (conv != NULL && conv->nsegs > 0 && conv->count == 0)
    {
      /* Every message deleted: its files go, the texts with them */

      msg_own(m, MESSAGES_EMPTY, conversation);
    }
  else if (conv != NULL && conv->stale)
    {
      msg_own(m, MESSAGES_LATEST, conversation);
    }

  m->compact = m->compact || deleted || m->store.dropped;
  m->room    = m->store.bytes > m->store.limit;
  m->store.dropped = false;
}

/****************************************************************************
 * Name: msg_work_free
 *
 * Description:
 *   What a plan took from the heap, given back once its job has run, or
 *   could not.
 *
 ****************************************************************************/

static void msg_work_free(FAR struct messages_s *m)
{
  switch (m->work_kind)
    {
      case MESSAGES_WORK_LOAD:
        store_free(&m->work.load.store);
        break;

      case MESSAGES_WORK_REMOVE:
        free(m->work.remove.paths);
        m->work.remove.paths = NULL;
        break;

      case MESSAGES_WORK_REWRITE:
        free(m->work.rewrite.kept);
        free(m->work.rewrite.live);
        m->work.rewrite.kept = NULL;
        m->work.rewrite.live = NULL;
        break;

      default:
        break;
    }

  m->work_kind = MESSAGES_WORK_NONE;
}

/****************************************************************************
 * Name: msg_store_failed
 *
 * Description:
 *   A write, read or removal that failed on the flash: logged, and its
 *   caller told.
 *
 ****************************************************************************/

static void msg_store_failed(FAR struct messages_s *m, int ret)
{
  pnut_log(&m->module, PNUT_LOG_ERROR, "The store failed: %d", ret);
  if (m->current.answer)
    {
      msg_fail(m, &m->current.req, PNUT_STATUS_INTERNAL,
               PNUT_MESSAGES_ERROR_CODE_STORE, "the store failed");
    }
}

/****************************************************************************
 * Name: msg_*_run
 *
 * Description:
 *   The jobs, on a worker: each given its part of the work.
 *
 ****************************************************************************/

static void msg_load_run(FAR void *arg)
{
  FAR struct messages_load_s *load = arg;

  load->ret = store_load(&load->store);
}

static void msg_write_run(FAR void *arg)
{
  store_write_run((FAR struct store_write_s *)arg);
}

static void msg_read_run(FAR void *arg)
{
  store_read_run((FAR struct store_read_s *)arg);
}

static void msg_remove_run(FAR void *arg)
{
  store_remove_run((FAR struct store_remove_s *)arg);
}

static void msg_rewrite_run(FAR void *arg)
{
  store_rewrite_run((FAR struct store_rewrite_s *)arg);
}

/****************************************************************************
 * Name: msg_load, msg_retry, msg_broken
 *
 * Description:
 *   The store's files read on a worker: at start, and again while the
 *   store is broken, MESSAGES_RETRY ms after it broke, so that a file
 *   read wrong for a moment, or an index short of what is on flash, comes
 *   right without a restart.
 *
 ****************************************************************************/

static void msg_loaded(FAR struct pnut_loop_s *loop, FAR void *arg);
static void msg_retry(FAR struct pnut_loop_s *loop,
                      FAR struct pnut_timer_s *timer, FAR void *arg);

static uint32_t msg_retry_ms(FAR struct messages_s *m)
{
  uint32_t ms = m->config.retry != 0 ? m->config.retry : MESSAGES_RETRY;

  /* Longer each time it fails, up to 16 times as long */

  return ms << (m->retries < 4 ? m->retries : 4);
}

static void msg_retry_timer(FAR struct messages_s *m)
{
  if (pnut_timer_start(m->module.loop, msg_retry_ms(m), 0, msg_retry, m,
                       &m->retry) < 0)
    {
      m->retry = NULL;
      pnut_log(&m->module, PNUT_LOG_ERROR,
               "No timer: the store is read again at the next start");
    }
}

static int msg_load(FAR struct messages_s *m)
{
  int ret;

  store_init(&m->work.load.store, m->config.dir, m->config.limit,
             m->config.segmax);

  /* Failed a few times in a row: a segment that cannot be read is set
   * aside, so that the rest of the store works again
   */

  m->work.load.store.set_aside = m->retries >= MESSAGES_ASIDE_TRIES;
  m->work_kind = MESSAGES_WORK_LOAD;
  ret = pnut_job_submit(m->module.loop, msg_load_run, msg_loaded,
                        &m->work.load);
  if (ret < 0)
    {
      msg_work_free(m);
      return ret;
    }

  m->working = true;
  return OK;
}

static void msg_retry(FAR struct pnut_loop_s *loop,
                      FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct messages_s *m = arg;

  m->retry = NULL;
  if (m->stopped)
    {
      return;
    }

  if (m->working || msg_load(m) < 0)
    {
      msg_retry_timer(m);
    }
}

static void msg_broken(FAR struct messages_s *m)
{
  m->failed  = true;
  m->room    = false;
  m->compact = false;
  if (m->retry == NULL)
    {
      msg_retry_timer(m);
    }
}

/****************************************************************************
 * Name: msg_loaded
 *
 * Description:
 *   The store's files read: the index taken, conversations left with no
 *   message removed, and the module ready.  A store that cannot be read
 *   fails every request that needs it.
 *
 ****************************************************************************/

static void msg_loaded(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct messages_s *m = msg_from_work(arg);
  uint32_t msgs = 0;
  uint32_t i;

  m->working = false;
  if (m->stopped)
    {
      msg_work_free(m);
      return;
    }

  m->loaded = true;
  if (m->work.load.ret < 0)
    {
      pnut_log(&m->module, m->failed ? PNUT_LOG_DEBUG : PNUT_LOG_ERROR,
               "Cannot read the store: %d; again in %" PRIu32 " ms",
               m->work.load.ret, msg_retry_ms(m));
      msg_work_free(m);
      msg_broken(m);
      if (m->retries < UINT8_MAX)
        {
          m->retries++;
        }
    }
  else
    {
      store_move(&m->store, &m->work.load.store);
      m->work_kind = MESSAGES_WORK_NONE;
      m->failed    = false;
      m->fresh     = true;
      m->retries   = 0;
      m->hand      = true;        /* A transport may have been waiting */
      m->stray     = true;        /* The firmware before may have left some */

      /* One went quiet before the ids were known: what was queued then is
       * what the store has now
       */

      for (i = 0; i < MESSAGES_TRANSPORTS; i++)
        {
          if (m->transports[i].fail_below > m->store.next_msg)
            {
              m->transports[i].fail_below = m->store.next_msg;
            }
        }

      for (i = 0; i < m->store.nconvs; i++)
        {
          msgs += m->store.convs[i].count;
          if (m->store.convs[i].count == 0)
            {
              msg_own(m, MESSAGES_EMPTY, m->store.convs[i].id);
            }
        }

      pnut_log(&m->module, PNUT_LOG_INFO,
               "The store: %" PRIu32 " conversations, %" PRIu32
               " messages, %" PRIu64 " bytes", m->store.nconvs, msgs,
               m->store.bytes);
      if (m->store.cut > 0)
        {
          pnut_log(&m->module, PNUT_LOG_WARNING,
                   "%" PRIu32 " segments cut back to their last whole "
                   "record", m->store.cut);
        }

      if (m->store.bad > 0)
        {
          pnut_log(&m->module, PNUT_LOG_WARNING,
                   "%" PRIu32 " files with no head left aside",
                   m->store.bad);
        }

      if (m->store.aside > 0)
        {
          pnut_log(&m->module, PNUT_LOG_ERROR,
                   "%" PRIu32 " segments that could not be read set aside "
                   "(" STORE_ASIDE "): their messages are not shown",
                   m->store.aside);
        }

      m->room = m->store.bytes > m->store.limit || m->full;
    }

  if (!m->module.ready)
    {
      pnut_module_ready(&m->module);
    }

  msg_publish(m, 0);
  msg_notify_all(m);
  msg_next(m);
}

/****************************************************************************
 * Name: msg_named, msg_state, msg_carries
 *
 * Description:
 *   The transport of that name, registered since Messages started, or
 *   NULL; its state, a ready one waiting while it has no Take open, as when
 *   its program is not there: nothing can go; whether a program carries the
 *   transport, or any (NULL).
 *
 ****************************************************************************/

static FAR struct messages_transport_s *
msg_named(FAR struct messages_s *m, FAR const char *name)
{
  int i;

  for (i = 0; i < MESSAGES_TRANSPORTS; i++)
    {
      if (m->transports[i].used &&
          strcmp(m->transports[i].about.name, name) == 0)
        {
          return &m->transports[i];
        }
    }

  return NULL;
}

static int msg_state(FAR const struct messages_transport_s *t)
{
  return t->about.state == PNUT_MESSAGES_TRANSPORT_STATE_READY &&
         !t->stream.open ?
         PNUT_MESSAGES_TRANSPORT_STATE_WAITING : (int)t->about.state;
}

static bool msg_carries(FAR struct messages_s *m, FAR const char *program,
                        FAR const char *transport)
{
  FAR const struct messages_transport_s *t;
  int i;

  for (i = 0; i < MESSAGES_TRANSPORTS; i++)
    {
      t = &m->transports[i];
      if (t->used && !t->removed && t->program[0] != '\0' &&
          strcmp(t->program, program) == 0 &&
          (transport == NULL || strcmp(t->about.name, transport) == 0))
        {
          return true;
        }
    }

  return false;
}

/****************************************************************************
 * Name: msg_known_at, msg_known_out, msg_known_spare
 *
 * Description:
 *   Among the peers remembered without a conversation: where one is, or -1;
 *   one taken out; and the one to lose for a new one of the transport t.
 *   That is the one described longest ago of the transport that has the
 *   most then, so that none can push out what another keeps within its
 *   share.
 *
 ****************************************************************************/

static int msg_known_at(FAR struct messages_s *m, FAR const char *transport,
                        FAR const char *peer)
{
  FAR const struct messages_transport_s *t = msg_named(m, transport);
  int i;

  for (i = 0; t != NULL && i < m->nknown; i++)
    {
      if (&m->transports[m->known[i].transport] == t &&
          strcmp(m->known[i].peer, peer) == 0)
        {
          return i;
        }
    }

  return -1;
}

static void msg_known_out(FAR struct messages_s *m, int i)
{
  m->nknown--;
  memmove(&m->known[i], &m->known[i + 1],
          (m->nknown - i) * sizeof(m->known[0]));
}

static int msg_known_spare(FAR struct messages_s *m,
                           FAR const struct messages_transport_s *t)
{
  int counts[MESSAGES_TRANSPORTS];
  int most = (int)(t - m->transports);
  int i;

  memset(counts, 0, sizeof(counts));
  counts[most] = 1;               /* The new one */
  for (i = 0; i < m->nknown; i++)
    {
      counts[m->known[i].transport]++;
    }

  for (i = 0; i < MESSAGES_TRANSPORTS; i++)
    {
      most = counts[i] > counts[most] ? i : most;
    }

  for (i = 0; m->known[i].transport != most; i++);

  return i;
}

/****************************************************************************
 * Name: msg_known_drop, msg_remember, msg_forget, msg_about
 *
 * Description:
 *   A peer no longer remembered.  What a peer without a conversation is,
 *   remembered for the one it may get, in place of what was said before; or
 *   forgotten, where nothing is said of it.  All of a transport's forgotten,
 *   as it goes: not as its program does, since the owner may write
 *   meanwhile, and it says all of it again once it is back.  What a
 *   conversation is, or would be from its first message on; NULL when
 *   nothing was said.
 *
 ****************************************************************************/

static void msg_known_drop(FAR struct messages_s *m,
                           FAR const char *transport, FAR const char *peer)
{
  int i = msg_known_at(m, transport, peer);

  if (i >= 0)
    {
      msg_known_out(m, i);
    }
}

static void msg_remember(FAR struct messages_s *m, FAR const char *transport,
                         FAR const char *peer,
                         FAR const pnut_messages_about_t *about)
{
  FAR const struct messages_transport_s *t = msg_named(m, transport);
  FAR struct messages_known_s *known;

  msg_known_drop(m, transport, peer);
  if (t == NULL || t->removed ||
      (!about->group && !about->public && about->title[0] == '\0'))
    {
      return;
    }

  if (m->nknown == MESSAGES_KNOWN)
    {
      msg_known_out(m, msg_known_spare(m, t));
    }

  known = &m->known[m->nknown++];
  known->transport    = (uint8_t)(t - m->transports);
  known->about        = *about;
  known->about.closed = false;
  strlcpy(known->peer, peer, sizeof(known->peer));
}

static void msg_forget(FAR struct messages_s *m,
                       FAR const struct messages_transport_s *t)
{
  int i;

  for (i = m->nknown - 1; i >= 0; i--)
    {
      if (&m->transports[m->known[i].transport] == t)
        {
          msg_known_out(m, i);
        }
    }
}

static FAR const pnut_messages_about_t *
msg_about(FAR struct messages_s *m, FAR const char *transport,
          FAR const char *peer)
{
  FAR const struct store_conv_s *conv;
  int i;

  conv = store_find_peer(&m->store, transport, peer);
  if (conv != NULL)
    {
      return &conv->about;
    }

  i = msg_known_at(m, transport, peer);
  return i >= 0 ? &m->known[i].about : NULL;
}

/* What a Describe says */

static void msg_said(FAR const struct messages_job_s *job,
                     FAR pnut_messages_about_t *about)
{
  FAR const pnut_messages_describe_request_t *in = &job->in.describe;

  memset(about, 0, sizeof(*about));
  about->group  = in->group;
  about->public = in->public;
  strlcpy(about->title, in->title, sizeof(about->title));
}

/****************************************************************************
 * Name: msg_takes, msg_requeue, msg_hand_over
 *
 * Description:
 *   Whether a transport takes a message now: its Take open with credit,
 *   itself ready, nothing queued before that is to fail, and nothing it had
 *   taken before to be marked, which this one would be too; a message
 *   that could not be handed over, queued again or failed; a message
 *   written as sending, pushed to its transport (RFC 0029).
 *
 ****************************************************************************/

static bool msg_takes(FAR const struct messages_transport_s *t)
{
  return t->used && !t->removed && !t->failing && !t->unconfirm &&
         t->stream.open && t->stream.credit > 0 &&
         t->about.state == PNUT_MESSAGES_TRANSPORT_STATE_READY;
}

static void msg_requeue(FAR struct messages_s *m, uint64_t message,
                        uint8_t status, FAR const char *reason)
{
  /* One at a time: the one waits before any other hand-over */

  if (m->requeue || m->requeue_held)
    {
      pnut_log(&m->module, PNUT_LOG_WARNING,
               "Message %" PRIu64 "'s status not put right", message);
      return;
    }

  m->requeue        = true;
  m->requeue_msg    = message;
  m->requeue_status = status;
  strlcpy(m->requeue_reason, reason, sizeof(m->requeue_reason));
}

static void msg_hand_over(FAR struct messages_s *m,
                          FAR const char *transport);

/****************************************************************************
 * Name: msg_later, msg_hand_later
 *
 * Description:
 *   The timer after which what did not go to flash is tried again: whether
 *   it runs.  And a hand-over that did not go (the message's read or its
 *   status's write not planned, not submitted, or failed on flash): tried
 *   again then, so that the queue does not stay put until something else
 *   asks for one, nor spins on a failure that lasts.  A store with no room
 *   is given some first.
 *
 ****************************************************************************/

static void msg_hand_again(FAR struct pnut_loop_s *loop,
                           FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct messages_s *m = arg;

  m->hand_later  = NULL;
  m->hand        = true;
  m->upkeep_held = false;
  if (m->requeue_held)
    {
      m->requeue_held = false;
      m->requeue      = true;
    }

  msg_next(m);
}

static bool msg_later(FAR struct messages_s *m)
{
  uint32_t ms = m->config.later != 0 ? m->config.later : MESSAGES_HAND_MS;

  if (m->hand_later == NULL &&
      pnut_timer_start(m->module.loop, ms, 0, msg_hand_again, m,
                       &m->hand_later) < 0)
    {
      m->hand_later = NULL;
    }

  return m->hand_later != NULL;
}

static void msg_hand_later(FAR struct messages_s *m, uint64_t id, int ret)
{
  if (ret == -ENOSPC)
    {
      m->room = true;
    }

  if (!msg_later(m))
    {
      pnut_log(&m->module, PNUT_LOG_WARNING,
               "Message %" PRIu64 " not handed over (%d)", id, ret);
      return;
    }

  pnut_log(&m->module, PNUT_LOG_INFO,
           "Message %" PRIu64 " not handed over (%d): again in a while", id,
           ret);
}

/****************************************************************************
 * Name: msg_requeue_later
 *
 * Description:
 *   A status put right (msg_requeue()) whose write did not go: held, and
 *   tried again with the hand-overs' timer, which wait for it; not at
 *   once, so that a failure that lasts does not spin.
 *
 ****************************************************************************/

static void msg_requeue_later(FAR struct messages_s *m,
                              FAR const struct messages_job_s *job, int ret)
{
  if (m->requeue || m->requeue_held)
    {
      pnut_log(&m->module, PNUT_LOG_WARNING,
               "Message %" PRIu64 "'s status not put right (%d)",
               job->in.hand.message, ret);
      return;
    }

  m->requeue_msg    = job->in.hand.message;
  m->requeue_status = job->in.hand.status;
  m->requeue_held   = true;
  strlcpy(m->requeue_reason, job->in.hand.reason,
          sizeof(m->requeue_reason));
  msg_hand_later(m, job->in.hand.message, ret);
  if (m->hand_later == NULL)
    {
      m->requeue_held = false;    /* No timer: the hand-overs go on */
      pnut_log(&m->module, PNUT_LOG_WARNING,
               "Message %" PRIu64 "'s status not put right (%d)",
               job->in.hand.message, ret);
    }
}

static void msg_push_again(FAR struct pnut_loop_s *loop,
                           FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct messages_s *m = arg;

  m->push = NULL;
  msg_hand_over(m, m->pushing_to);
  msg_next(m);
}

static void msg_hand_over(FAR struct messages_s *m,
                          FAR const char *transport)
{
  FAR struct messages_transport_s *t = msg_named(m, transport);
  int ret = -ENOTCONN;

  m->pushing = false;

  /* Gone quiet, or for good, as it was written, whatever it is by now: it
   * fails with what was queued (msg_fail_queued())
   */

  if (t != NULL && t->failing)
    {
      t->fail_also = m->handing.message;
      m->hand      = true;
      return;
    }

  /* Not to one no longer ready since it was written: queued again */

  if (t != NULL && t->stream.open &&
      t->about.state == PNUT_MESSAGES_TRANSPORT_STATE_READY)
    {
      ret = pnut_messages_take_push(&m->server, &t->stream, &m->handing);
    }

  /* No room on the connection now: it stays sending, and goes in a
   * moment; nothing else is handed over meanwhile
   */

  if (ret == -EBUSY &&
      pnut_timer_start(m->module.loop, MESSAGES_PUSH_MS, 0, msg_push_again,
                       m, &m->push) == 0)
    {
      m->pushing = true;
      strlcpy(m->pushing_to, transport, sizeof(m->pushing_to));
      return;
    }

  if (ret < 0)
    {
      pnut_log(&m->module, PNUT_LOG_WARNING,
               "Message %" PRIu64 " not handed to %s: %d; queued again",
               m->handing.message, transport, ret);
      msg_requeue(m, m->handing.message,
                  PNUT_MESSAGES_MESSAGE_STATUS_QUEUED, "");
    }

  m->hand = true;                 /* The next, if credit is left */
}

/****************************************************************************
 * Name: msg_refuses
 *
 * Description:
 *   Whether a transport does not take a text, into a group or to a peer, by
 *   what it says of itself.
 *
 * Returned Value:
 *   Zero (OK), it takes it; -EPROTONOSUPPORT, it has none of that kind;
 *   -EFBIG, too long; -EILSEQ, not clean.
 *
 ****************************************************************************/

static int msg_refuses(FAR const struct messages_transport_s *t, bool group,
                       FAR const char *text)
{
  if (group ? !t->about.has_group : !t->about.has_direct)
    {
      return -EPROTONOSUPPORT;
    }

  if (messages_over(group ? &t->about.group : &t->about.direct, text))
    {
      return -EFBIG;
    }

  return t->about.clean && !messages_clean(text) ? -EILSEQ : 0;
}

/****************************************************************************
 * Name: msg_hand_read
 *
 * Description:
 *   A queued message read: written as sending, then handed over.  One its
 *   transport would not have taken, sent before it said which texts it
 *   takes or others since, fails.
 *
 ****************************************************************************/

static void msg_hand_read(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct messages_s *m = msg_from_work(arg);
  FAR struct messages_job_s *job = &m->current;
  FAR struct store_read_s *r = &m->work.read;
  FAR struct messages_transport_s *t;
  FAR struct store_conv_s *conv;
  int ret;

  m->working   = false;
  m->work_kind = MESSAGES_WORK_NONE;
  if (m->stopped)
    {
      return;
    }

  conv = store_find(&m->store, job->in.hand.conversation);
  if (r->ret < 0 || r->n != 1 || conv == NULL ||
      r->records[0].which_kind != PNUT_MESSAGES_RECORD_MESSAGE_TAG)
    {
      /* Failed, so that the queue behind it moves */

      pnut_log(&m->module, PNUT_LOG_ERROR,
               "Message %" PRIu64 " cannot be read (%d): failed",
               job->in.hand.message, r->ret);
      msg_requeue(m, job->in.hand.message,
                  PNUT_MESSAGES_MESSAGE_STATUS_FAILED, MESSAGES_UNREAD);
      m->hand = true;
      msg_next(m);
      return;
    }

  t   = msg_named(m, job->transport);
  ret = t != NULL ? msg_refuses(t, conv->about.group,
                                r->records[0].kind.message.text) : 0;
  if (ret < 0)
    {
      msg_requeue(m, job->in.hand.message,
                  PNUT_MESSAGES_MESSAGE_STATUS_FAILED,
                  ret == -EPROTONOSUPPORT ? MESSAGES_NO_KIND :
                  ret == -EFBIG ? MESSAGES_TOO_LONG : MESSAGES_BAD_TEXT);
      m->hand = true;
      msg_next(m);
      return;
    }

  /* Copied before the write's plan takes the work's place */

  memset(&m->handing, 0, sizeof(m->handing));
  m->handing.conversation = job->in.hand.conversation;
  m->handing.message      = job->in.hand.message;
  m->handing.group        = conv->about.group;
  strlcpy(m->handing.peer, conv->peer, sizeof(m->handing.peer));
  strlcpy(m->handing.text, r->records[0].kind.message.text,
          sizeof(m->handing.text));

  ret = store_plan_status(&m->store, job->in.hand.message,
                          PNUT_MESSAGES_MESSAGE_STATUS_SENDING,
                          PNUT_MESSAGES_MESSAGE_RECEIPT_NO_RECEIPT, "",
                          &m->work.write);
  if (ret < 0)
    {
      msg_hand_later(m, job->in.hand.message, ret);
      msg_next(m);
      return;
    }

  if (!msg_submit(m, MESSAGES_WORK_WRITE, msg_write_run, msg_written,
                  &m->work.write))
    {
      msg_hand_later(m, job->in.hand.message, -EAGAIN);
      msg_next(m);
    }
}

/****************************************************************************
 * Name: msg_is_upkeep, msg_upkeep_more, msg_upkeep_later
 *
 * Description:
 *   Whether a job is msg_upkeep()'s; one of a transport's messages marked,
 *   or one of its conversations closed or opened: the next, if any is left,
 *   this one again if it did not go; in a while, when it did not go to
 *   flash, or could not be planned: every other upkeep, and that transport's
 *   hand-overs, wait for it.  With no timer to be had, the next write that
 *   goes lets it on.
 *
 ****************************************************************************/

static bool msg_is_upkeep(uint8_t kind)
{
  return kind == MESSAGES_UNCONFIRM || kind == MESSAGES_FAIL ||
         kind == MESSAGES_CLOSE || kind == MESSAGES_STRAY;
}

static void msg_upkeep_more(FAR struct messages_s *m,
                            FAR const struct messages_job_s *job)
{
  FAR struct messages_transport_s *t;

  if (job->kind == MESSAGES_STRAY)
    {
      m->stray = true;
      return;
    }

  t = msg_named(m, job->transport);
  if (t == NULL)
    {
      return;
    }

  switch (job->kind)
    {
      case MESSAGES_UNCONFIRM:
        t->unconfirm = true;
        break;

      case MESSAGES_FAIL:
        t->failing = true;
        break;

      default:

        /* Not over what was asked meanwhile: registered again */

        if (t->closing == MESSAGES_CLOSING_NONE)
          {
            t->closing = t->removed ? MESSAGES_CLOSING : MESSAGES_OPENING;
          }
        break;
    }
}

static void msg_upkeep_later(FAR struct messages_s *m, int ret)
{
  bool timer = msg_later(m);

  msg_upkeep_more(m, &m->current);
  m->upkeep_held = true;
  pnut_log(&m->module, PNUT_LOG_WARNING,
           "Messages or conversations not marked (%d): again %s", ret,
           timer ? "in a while" : "with the next write");
}

/****************************************************************************
 * Name: msg_sent_reply
 *
 * Description:
 *   A Send, or a SendAgain, answered: the message, and how it is.
 *
 ****************************************************************************/

static void msg_sent_reply(FAR struct messages_s *m, uint64_t conversation,
                           uint64_t message)
{
  FAR const struct messages_job_s *job = &m->current;
  pnut_messages_sent_t sent;

  memset(&sent, 0, sizeof(sent));
  sent.conversation = conversation;
  sent.message      = message;
  sent.status       = job->refused ? PNUT_MESSAGES_MESSAGE_STATUS_FAILED :
                      job->at_once ? PNUT_MESSAGES_MESSAGE_STATUS_SENDING :
                      PNUT_MESSAGES_MESSAGE_STATUS_QUEUED;
  if (job->refused)
    {
      strlcpy(sent.reason, store_reason(&m->store, message),
              sizeof(sent.reason));
    }

  if (job->kind == MESSAGES_AGAIN)
    {
      pnut_messages_send_again_reply(&m->server, &job->req, PNUT_STATUS_OK,
                                     &sent);
    }
  else
    {
      pnut_messages_send_reply(&m->server, &job->req, PNUT_STATUS_OK, &sent);
    }
}

/****************************************************************************
 * Name: msg_after_all, msg_has_failed
 *
 * Description:
 *   Whether a change on flash, not in the index yet, is a report that a
 *   failed message was sent or delivered after all: its receipt came late
 *   (RFC 0029), or its owner sent it again, and the older try's failure was
 *   told only then; whether any message of a conversation is failed.
 *
 ****************************************************************************/

static bool msg_after_all(FAR struct messages_s *m)
{
  FAR const struct messages_job_s *job = &m->current;
  FAR struct store_conv_s *conv;
  FAR struct store_msg_s *msg;

  if (job->kind != MESSAGES_REPORT ||
      job->in.report.status == PNUT_MESSAGES_MESSAGE_STATUS_FAILED)
    {
      return false;
    }

  conv = store_find(&m->store, m->work.write.conversation);
  msg  = conv != NULL ? store_msg(conv, m->work.write.message) : NULL;
  return msg != NULL && msg->status == PNUT_MESSAGES_MESSAGE_STATUS_FAILED;
}

static bool msg_has_failed(FAR struct messages_s *m, uint64_t conversation)
{
  FAR const struct store_conv_s *conv = store_find(&m->store, conversation);
  uint32_t i;

  for (i = 0; conv != NULL && i < conv->nmsgs; i++)
    {
      if (conv->msgs[i].status == PNUT_MESSAGES_MESSAGE_STATUS_FAILED &&
          !(conv->msgs[i].flags & STORE_DELETED))
        {
          return true;
        }
    }

  return false;
}

/****************************************************************************
 * Name: msg_written
 *
 * Description:
 *   A change on flash: in the index, answered, and announced.
 *
 ****************************************************************************/

static void msg_written(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct messages_s *m = msg_from_work(arg);
  FAR struct store_write_s *w = &m->work.write;
  FAR struct messages_job_s *job = &m->current;
  FAR struct store_conv_s *conv;
  pnut_messages_delivered_t delivered;
  pnut_messages_reply_t reply;
  bool after_all;

  m->working   = false;
  m->work_kind = MESSAGES_WORK_NONE;
  if (m->stopped)
    {
      return;
    }

  if (w->ret < 0)
    {
      msg_store_failed(m, w->ret);
      if (job->kind == MESSAGES_HAND)
        {
          msg_hand_later(m, job->in.hand.message, w->ret);
        }
      else if (job->kind == MESSAGES_REQUEUE)
        {
          msg_requeue_later(m, job, w->ret);
        }
      else if (msg_is_upkeep(job->kind))
        {
          msg_upkeep_later(m, w->ret);
        }

      msg_next(m);
      return;
    }

  m->fresh       = false;
  m->upkeep_held = m->upkeep_held && m->hand_later != NULL;
  after_all      = msg_after_all(m);
  if (store_commit(&m->store, w) < 0)
    {
      /* On flash, but not in the index: no more writes until the next
       * start reads them
       */

      pnut_log(&m->module, PNUT_LOG_ERROR,
               "No memory for the index: the store is read again");
      msg_broken(m);
    }

  /* The peer has a conversation, which says what it is */

  conv = store_find(&m->store, w->conversation);
  if (conv != NULL)
    {
      msg_known_drop(m, conv->transport, conv->peer);
    }

  /* A message written as sending goes to its transport now: one queued
   * for long, or a send taken at once
   */

  if (job->kind == MESSAGES_HAND)
    {
      msg_hand_over(m, job->transport);
    }
  else if (job->kind == MESSAGES_SEND && job->at_once)
    {
      memset(&m->handing, 0, sizeof(m->handing));
      m->handing.conversation = w->conversation;
      m->handing.message      = w->message;
      m->handing.group        = conv != NULL && conv->about.group;
      strlcpy(m->handing.peer, job->in.send.peer, sizeof(m->handing.peer));
      strlcpy(m->handing.text, job->in.send.text, sizeof(m->handing.text));
      msg_hand_over(m, job->in.send.transport);
    }
  else if (job->kind == MESSAGES_SEND || job->kind == MESSAGES_AGAIN ||
           job->kind == MESSAGES_REQUEUE)
    {
      m->hand  = true;            /* Queued: its transport may take it */
      m->stray = job->kind == MESSAGES_REQUEUE || m->stray;
    }
  else if (msg_is_upkeep(job->kind))
    {
      msg_upkeep_more(m, job);
    }

  if (job->answer)
    {
      memset(&reply, 0, sizeof(reply));
      switch (job->kind)
        {
          case MESSAGES_REPORT:
            pnut_messages_report_reply(&m->server, &job->req,
                                       PNUT_STATUS_OK, &reply);
            break;

          case MESSAGES_SEND:
          case MESSAGES_AGAIN:
            msg_sent_reply(m, w->conversation, w->message);
            break;

          case MESSAGES_DESCRIBE:
            pnut_messages_describe_reply(&m->server, &job->req,
                                         PNUT_STATUS_OK, &reply);
            break;

          case MESSAGES_DELIVER:
            memset(&delivered, 0, sizeof(delivered));
            delivered.conversation = w->conversation;
            delivered.message      = w->message;
            pnut_messages_deliver_reply(&m->server, &job->req,
                                        PNUT_STATUS_OK, &delivered);
            break;

          case MESSAGES_MARK_READ:
            pnut_messages_mark_read_reply(&m->server, &job->req,
                                          PNUT_STATUS_OK, &reply);
            break;

          default:
            pnut_messages_delete_reply(&m->server, &job->req,
                                       PNUT_STATUS_OK, &reply);
            break;
        }
    }

  /* A delivery is announced loudly; a message that could not be sent (its
   * transport's report, or gone quiet; its record unreadable at the
   * hand-over) has a notification of its own, taken back when it was sent
   * or delivered after all, unless another there is failed
   */

  m->loud = job->kind == MESSAGES_DELIVER;
  msg_after(m, w->conversation, job->kind == MESSAGES_DELETE);
  m->loud = false;
  if ((job->kind == MESSAGES_REPORT &&
       job->in.report.status == PNUT_MESSAGES_MESSAGE_STATUS_FAILED) ||
      (job->kind == MESSAGES_REQUEUE &&
       job->in.hand.status == PNUT_MESSAGES_MESSAGE_STATUS_FAILED) ||
      job->kind == MESSAGES_FAIL || job->kind == MESSAGES_STRAY ||
      job->refused)
    {
      msg_tell(m, w->conversation, MESSAGES_DUE_FAILED, true);
    }
  else if (job->kind == MESSAGES_MARK_READ || job->kind == MESSAGES_SEND ||
           job->kind == MESSAGES_AGAIN ||
           (after_all && !msg_has_failed(m, w->conversation)))
    {
      msg_tell(m, w->conversation, MESSAGES_DUE_UNFAIL, false);
    }

  msg_next(m);
}

/****************************************************************************
 * Name: msg_page_read
 *
 * Description:
 *   A page of messages read: answered with their statuses now.
 *
 ****************************************************************************/

static void msg_page_read(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct messages_s *m = msg_from_work(arg);
  FAR pnut_messages_page_t *page;

  m->working   = false;
  m->work_kind = MESSAGES_WORK_NONE;
  if (m->stopped)
    {
      return;
    }

  if (m->work.read.ret < 0)
    {
      msg_store_failed(m, m->work.read.ret);
      msg_next(m);
      return;
    }

  page = &m->answer.page;
  if (store_page(&m->store, &m->work.read, page) < 0)
    {
      msg_fail(m, &m->current.req, PNUT_STATUS_NOTFOUND,
               PNUT_MESSAGES_ERROR_CODE_NOT_FOUND, "no such conversation");
    }
  else
    {
      page->more = m->more;
      pnut_messages_read_reply(&m->server, &m->current.req, PNUT_STATUS_OK,
                               page);
    }

  msg_next(m);
}

/****************************************************************************
 * Name: msg_latest_read
 ****************************************************************************/

static void msg_latest_read(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct messages_s *m = msg_from_work(arg);

  m->working   = false;
  m->work_kind = MESSAGES_WORK_NONE;
  if (m->stopped)
    {
      return;
    }

  store_latest(&m->store, &m->work.read);
  msg_publish(m, m->work.read.conversation);
  msg_next(m);
}

/****************************************************************************
 * Name: msg_removed
 *
 * Description:
 *   A conversation's files removed: out of the index, answered, announced.
 *
 ****************************************************************************/

static void msg_removed(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct messages_s *m = msg_from_work(arg);
  FAR struct store_remove_s *rm = &m->work.remove;
  FAR const struct store_conv_s *conv;
  pnut_messages_reply_t reply;
  uint64_t conversation = rm->conversation;

  m->working = false;
  if (m->stopped)
    {
      msg_work_free(m);
      return;
    }

  /* Gone, and begun again, it is what its transport said it is: only a
   * transport gives a title, or says public, but a Send alone can make a
   * group
   */

  conv = store_find(&m->store, conversation);
  if (rm->ret >= 0 && conv != NULL &&
      (conv->about.title[0] != '\0' || conv->about.public))
    {
      msg_remember(m, conv->transport, conv->peer, &conv->about);
    }

  store_removed(&m->store, rm);
  m->work_kind = MESSAGES_WORK_NONE;
  if (rm->ret < 0)
    {
      /* Some files went: the flash changed under the index, which is
       * read again from those left (the one that stayed first then, so
       * this ends).  None went: the conversation stays as it is, to be
       * deleted again.
       */

      msg_store_failed(m, rm->ret);
      if (rm->done > 0)
        {
          msg_broken(m);
        }

      msg_next(m);
      return;
    }

  m->fresh = false;

  if (m->current.answer)
    {
      memset(&reply, 0, sizeof(reply));
      pnut_messages_delete_reply(&m->server, &m->current.req,
                                 PNUT_STATUS_OK, &reply);
    }

  msg_after(m, conversation, false);
  msg_next(m);
}

/****************************************************************************
 * Name: msg_rewritten
 *
 * Description:
 *   A segment rewritten to make room: the index follows, a conversation
 *   left with no message goes, and room is made again while the store is
 *   over its limit.
 *
 ****************************************************************************/

static void msg_rewritten(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct messages_s *m = msg_from_work(arg);
  FAR struct store_rewrite_s *rw = &m->work.rewrite;
  FAR struct store_conv_s *conv;
  uint64_t conversation = rw->conversation;

  m->working = false;
  if (m->stopped)
    {
      msg_work_free(m);
      return;
    }

  /* The plan's memory given back either way */

  store_rewritten(&m->store, rw);
  m->work_kind = MESSAGES_WORK_NONE;
  if (rw->ret < 0)
    {
      pnut_log(&m->module, PNUT_LOG_ERROR, "Cannot rewrite a segment: %d",
               rw->ret);
      if (rw->ret == -ESTALE && !m->fresh)
        {
          msg_broken(m);            /* The index and the file disagree */
        }
      else if (m->store.bytes > m->store.limit && !m->full)
        {
          m->full = true;           /* Sends refused: the topic says so */
          msg_publish(m, 0);
        }

      msg_next(m);
      return;
    }

  m->fresh = false;
  conv = store_find(&m->store, conversation);
  if (conv != NULL && conv->nmsgs == 0)
    {
      msg_own(m, MESSAGES_EMPTY, conversation);
    }

  msg_after(m, conversation, false);
  msg_next(m);
}

/****************************************************************************
 * Name: msg_submit
 ****************************************************************************/

static bool msg_submit(FAR struct messages_s *m, uint8_t kind,
                       pnut_job_run_t run, pnut_job_done_t done,
                       FAR void *work)
{
  int ret;

  m->work_kind = kind;
  ret = pnut_job_submit(m->module.loop, run, done, work);
  if (ret < 0)
    {
      msg_work_free(m);
      msg_store_failed(m, ret);
      return false;
    }

  m->working = true;
  return true;
}

/****************************************************************************
 * Name: msg_plan_failed
 *
 * Description:
 *   A job its plan refused: its caller told why.
 *
 ****************************************************************************/

static void msg_plan_failed(FAR struct messages_s *m, int ret)
{
  FAR struct messages_job_s *job = &m->current;

  if (!job->answer)
    {
      return;
    }

  switch (ret)
    {
      case -ENOENT:
        msg_fail(m, &job->req, PNUT_STATUS_NOTFOUND,
                 PNUT_MESSAGES_ERROR_CODE_NOT_FOUND,
                 "no such conversation or message");
        break;

      case -ENOSPC:
        msg_fail(m, &job->req, PNUT_STATUS_UNAVAILABLE,
                 PNUT_MESSAGES_ERROR_CODE_FULL, "the store is full");
        break;

      case -EINVAL:
        msg_fail(m, &job->req, PNUT_STATUS_INVALID,
                 PNUT_MESSAGES_ERROR_CODE_INVALID, "does not encode");
        break;

      case -EFBIG:
        msg_fail(m, &job->req, PNUT_STATUS_INVALID,
                 PNUT_MESSAGES_ERROR_CODE_TOO_LONG,
                 "longer than its transport takes");
        break;

      case -EILSEQ:
        msg_fail(m, &job->req, PNUT_STATUS_INVALID,
                 PNUT_MESSAGES_ERROR_CODE_BAD_TEXT,
                 "a character that its transport does not take");
        break;

      case -EPROTONOSUPPORT:
        msg_fail(m, &job->req, PNUT_STATUS_INVALID,
                 PNUT_MESSAGES_ERROR_CODE_INVALID,
                 "its transport has no such conversations");
        break;

      case -EROFS:
        msg_fail(m, &job->req, PNUT_STATUS_DENIED,
                 PNUT_MESSAGES_ERROR_CODE_READ_ONLY,
                 "its transport was removed");
        break;

      case -EPERM:
        msg_fail(m, &job->req, PNUT_STATUS_INVALID,
                 PNUT_MESSAGES_ERROR_CODE_INVALID,
                 "only one that failed, or is not known to be sent");
        break;

      default:
        msg_fail(m, &job->req, PNUT_STATUS_INTERNAL,
                 PNUT_MESSAGES_ERROR_CODE_STORE, "the store failed");
        break;
    }
}

/****************************************************************************
 * Name: msg_wanted, msg_hidden, msg_list
 *
 * Description:
 *   Whether the current job's caller may see a transport's conversations;
 *   whether it may not see a conversation there is; a page of those it may,
 *   answered.
 *
 ****************************************************************************/

struct msg_wanted_s
{
  FAR struct messages_s *m;
  FAR const char *program;
};

static bool msg_wanted(FAR const char *transport, FAR void *arg)
{
  FAR const struct msg_wanted_s *w = arg;

  return msg_carries(w->m, w->program, transport);
}

static bool msg_hidden(FAR struct messages_s *m, uint64_t conversation)
{
  FAR struct store_conv_s *conv = store_find(&m->store, conversation);

  return m->current.program[0] != '\0' && conv != NULL &&
         !msg_carries(m, m->current.program, conv->transport);
}

static void msg_list(FAR struct messages_s *m,
                     FAR const struct pnut_request_s *req,
                     FAR const char *program, uint64_t after)
{
  FAR pnut_messages_conversations_t *out = &m->answer.conversations;
  struct msg_wanted_s w;

  w.m       = m;
  w.program = program;
  if (store_conversations(&m->store, after,
                          program[0] != '\0' ? msg_wanted : NULL, &w,
                          out) < 0)
    {
      msg_fail(m, req, PNUT_STATUS_NOTFOUND,
               PNUT_MESSAGES_ERROR_CODE_NOT_FOUND, "no such conversation");
      return;
    }

  pnut_messages_conversations_reply(&m->server, req, PNUT_STATUS_OK, out);
}

/****************************************************************************
 * Name: msg_gone
 *
 * Description:
 *   Whether a transport was removed: here, or in a run before, which its
 *   closed conversations tell.  One never heard of may still register.
 *
 ****************************************************************************/

static bool msg_gone(FAR struct messages_s *m, FAR const char *name)
{
  FAR const struct messages_transport_s *t = msg_named(m, name);

  return t != NULL ? t->removed :
         store_closed(&m->store, name, true) != NULL;
}

/****************************************************************************
 * Name: msg_plan_send
 *
 * Description:
 *   A Send planned: refused when its transport has no such conversations,
 *   takes no text so long, or was removed; stored as failed when it is
 *   quiet, as sending when it takes it at once, nothing older waiting (in
 *   the send's one write, RFC 0029), else as queued, also for a transport
 *   that has not registered yet.
 *
 * Returned Value:
 *   As store_plan_message(); as msg_refuses(), or -EROFS, when it is
 *   refused; -ENOMEM.
 *
 ****************************************************************************/

static int msg_plan_send(FAR struct messages_s *m,
                         FAR struct messages_job_s *job)
{
  FAR const pnut_messages_send_request_t *in = &job->in.send;
  FAR pnut_messages_message_record_t *rec;
  FAR struct messages_transport_s *t = msg_named(m, in->transport);
  FAR const pnut_messages_about_t *known;
  pnut_messages_about_t about;
  uint64_t c;
  uint64_t id;
  int ret;

  memset(&about, 0, sizeof(about));
  about.group = in->group;
  known = msg_about(m, in->transport, in->peer);
  if (known != NULL)
    {
      about = *known;
    }

  if (msg_gone(m, in->transport))
    {
      return -EROFS;
    }

  if (t != NULL)
    {
      ret = msg_refuses(t, about.group, in->text);
      if (ret < 0)
        {
          return ret;
        }
    }

  /* The record is large: on the heap, not the loop's stack */

  rec = calloc(1, sizeof(*rec));
  if (rec == NULL)
    {
      return -ENOMEM;
    }

  rec->out    = true;
  rec->status = PNUT_MESSAGES_MESSAGE_STATUS_QUEUED;
  rec->stored = (int64_t)time(NULL);
  strlcpy(rec->text, in->text, sizeof(rec->text));
  if (t != NULL && t->about.state == PNUT_MESSAGES_TRANSPORT_STATE_QUIET)
    {
      rec->status  = PNUT_MESSAGES_MESSAGE_STATUS_FAILED;
      job->refused = true;
      strlcpy(rec->reason, t->about.reason, sizeof(rec->reason));
    }

  /* Not while another waits for room to go: handing holds it */

  else if (t != NULL && msg_takes(t) && !m->pushing &&
           store_oldest_queued(&m->store, in->transport, &c, &id) ==
           -ENOENT)
    {
      rec->status  = PNUT_MESSAGES_MESSAGE_STATUS_SENDING;
      job->at_once = true;
    }

  ret = store_plan_message(&m->store, in->transport, in->peer, &about, NULL,
                           rec, &m->work.write);
  free(rec);
  if (ret == -ENOSPC)
    {
      m->room = true;             /* Perhaps there is room by now */
    }

  return ret;
}

/****************************************************************************
 * Name: msg_plan_again
 *
 * Description:
 *   A SendAgain planned: the message queued, or, its transport quiet,
 *   failed with the reason now.
 *
 * Returned Value:
 *   As store_plan_status(); -EPERM for one that may still go, or went;
 *   -EROFS when its transport was removed; -EIO while what was queued for
 *   it is still to fail, the flash failing: it would fail with that.
 *
 ****************************************************************************/

static int msg_plan_again(FAR struct messages_s *m,
                          FAR struct messages_job_s *job)
{
  FAR struct messages_transport_s *t;
  FAR struct store_conv_s *conv;
  FAR struct store_msg_s *msg;

  conv = store_find(&m->store, job->in.again.conversation);
  msg  = conv != NULL ? store_msg(conv, job->in.again.message) : NULL;
  if (msg == NULL || (msg->flags & STORE_DELETED) ||
      msg_hidden(m, conv->id))
    {
      return -ENOENT;
    }

  if (msg->status != PNUT_MESSAGES_MESSAGE_STATUS_FAILED &&
      msg->status != PNUT_MESSAGES_MESSAGE_STATUS_UNCONFIRMED)
    {
      return -EPERM;
    }

  if (msg_gone(m, conv->transport))
    {
      return -EROFS;
    }

  t = msg_named(m, conv->transport);
  if (t != NULL && t->failing)
    {
      return -EIO;
    }

  job->refused = t != NULL &&
                 t->about.state == PNUT_MESSAGES_TRANSPORT_STATE_QUIET;
  return store_plan_status(&m->store, msg->id,
                           job->refused ?
                           PNUT_MESSAGES_MESSAGE_STATUS_FAILED :
                           PNUT_MESSAGES_MESSAGE_STATUS_QUEUED,
                           PNUT_MESSAGES_MESSAGE_RECEIPT_NO_RECEIPT,
                           job->refused ? t->about.reason : "",
                           &m->work.write);
}

/****************************************************************************
 * Name: msg_plan_deliver
 *
 * Description:
 *   A delivery planned, with what its transport says of the conversation,
 *   or, where it leaves its title out, said before.  One it made before it
 *   was removed is kept, its conversation closed.
 *
 ****************************************************************************/

static int msg_plan_deliver(FAR struct messages_s *m,
                            FAR struct messages_job_s *job)
{
  FAR const pnut_messages_deliver_request_t *in = &job->in.deliver;
  FAR const pnut_messages_about_t *known;
  FAR pnut_messages_message_record_t *rec;
  pnut_messages_about_t about;
  int ret;

  rec = calloc(1, sizeof(*rec));
  if (rec == NULL)
    {
      return -ENOMEM;
    }

  memset(&about, 0, sizeof(about));
  about.group  = in->group;
  about.public = in->public;
  about.closed = msg_gone(m, job->transport);
  strlcpy(about.title, in->title, sizeof(about.title));
  known = msg_about(m, job->transport, in->peer);
  if (known != NULL && about.title[0] == '\0')
    {
      strlcpy(about.title, known->title, sizeof(about.title));
      about.public = about.public || known->public;
    }

  rec->status       = PNUT_MESSAGES_MESSAGE_STATUS_UNREAD;
  rec->stored       = (int64_t)time(NULL);
  rec->sent         = in->sent;
  rec->has_hops     = in->has_hops;
  rec->hops         = in->hops;
  rec->has_rssi_dbm = in->has_rssi_dbm;
  rec->rssi_dbm     = in->rssi_dbm;
  rec->has_snr_cdb  = in->has_snr_cdb;
  rec->snr_cdb      = in->snr_cdb;
  strlcpy(rec->text, in->text, sizeof(rec->text));
  strlcpy(rec->key, in->key, sizeof(rec->key));
  ret = store_plan_message(&m->store, job->transport, in->peer, &about,
                           in->sender, rec, &m->work.write);
  free(rec);
  return ret;
}

/****************************************************************************
 * Name: msg_upkeep_submit
 *
 * Description:
 *   An upkeep's write, planned with ret, handed to a worker; or tried again
 *   in a while.
 *
 * Returned Value:
 *   true when a worker has it.
 *
 ****************************************************************************/

static bool msg_upkeep_submit(FAR struct messages_s *m, int ret)
{
  if (ret >= 0)
    {
      if (msg_submit(m, MESSAGES_WORK_WRITE, msg_write_run, msg_written,
                     &m->work.write))
        {
          return true;
        }

      ret = -EAGAIN;
    }

  msg_upkeep_later(m, ret);
  return false;
}

/****************************************************************************
 * Name: msg_start_job
 *
 * Description:
 *   The current job planned, and handed to a worker; or answered at once
 *   when it needs no worker.
 *
 * Returned Value:
 *   true when a worker has it.
 *
 ****************************************************************************/

static bool msg_start_job(FAR struct messages_s *m)
{
  FAR struct messages_job_s *job = &m->current;
  FAR struct messages_transport_s *t;
  pnut_messages_reply_t reply;
  int ret;

  memset(&reply, 0, sizeof(reply));
  switch (job->kind)
    {
      case MESSAGES_LIST:
        msg_list(m, &job->req, job->program, job->in.list.after);
        return false;

      case MESSAGES_READ:
        ret = msg_hidden(m, job->in.read.conversation) ? -ENOENT :
              store_plan_page(&m->store, job->in.read.conversation,
                              job->in.read.after, &m->work.read, &m->more);
        if (ret < 0)
          {
            break;
          }

        if (m->work.read.n == 0)
          {
            FAR pnut_messages_page_t *page =
              &m->answer.page;

            memset(page, 0, sizeof(*page));
            pnut_messages_read_reply(&m->server, &job->req,
                                     PNUT_STATUS_OK, page);
            return false;
          }

        return msg_submit(m, MESSAGES_WORK_READ, msg_read_run,
                          msg_page_read, &m->work.read);

      case MESSAGES_MARK_READ:
        ret = msg_hidden(m, job->in.mark_read.conversation) ? -ENOENT :
              store_plan_read(&m->store, job->in.mark_read.conversation,
                              job->in.mark_read.upto, &m->work.write);
        if (ret == -EALREADY)
          {
            pnut_messages_mark_read_reply(&m->server, &job->req,
                                          PNUT_STATUS_OK, &reply);
            msg_tell(m, job->in.mark_read.conversation,
                     MESSAGES_DUE_UNFAIL, false);
            return false;
          }

        if (ret < 0)
          {
            break;
          }

        return msg_submit(m, MESSAGES_WORK_WRITE, msg_write_run,
                          msg_written, &m->work.write);

      case MESSAGES_DELETE:
        if (msg_hidden(m, job->in.delete.conversation))
          {
            ret = -ENOENT;
            break;
          }

        if (job->in.delete.message == 0)
          {
            ret = store_plan_remove(&m->store, job->in.delete.conversation,
                                    &m->work.remove);
            if (ret < 0)
              {
                break;
              }

            return msg_submit(m, MESSAGES_WORK_REMOVE, msg_remove_run,
                              msg_removed, &m->work.remove);
          }

        ret = store_plan_delete(&m->store, job->in.delete.conversation,
                                job->in.delete.message, &m->work.write);
        if (ret < 0)
          {
            break;
          }

        return msg_submit(m, MESSAGES_WORK_WRITE, msg_write_run,
                          msg_written, &m->work.write);

      case MESSAGES_SEND:
        ret = msg_plan_send(m, job);
        if (ret < 0)
          {
            break;
          }

        return msg_submit(m, MESSAGES_WORK_WRITE, msg_write_run,
                          msg_written, &m->work.write);

      case MESSAGES_AGAIN:
        ret = msg_plan_again(m, job);
        if (ret == -EALREADY)
          {
            /* Failed for the same reason still */

            msg_sent_reply(m, job->in.again.conversation,
                           job->in.again.message);
            return false;
          }

        if (ret < 0)
          {
            break;
          }

        return msg_submit(m, MESSAGES_WORK_WRITE, msg_write_run,
                          msg_written, &m->work.write);

      case MESSAGES_DESCRIBE:
        {
          FAR const pnut_messages_describe_request_t *in =
            &job->in.describe;
          FAR struct store_conv_s *conv;
          pnut_messages_about_t about;

          msg_said(job, &about);
          conv = store_find_peer(&m->store, job->transport, in->peer);
          if (conv == NULL)
            {
              msg_remember(m, job->transport, in->peer, &about);
              ret = -EALREADY;
            }
          else
            {
              about.closed = msg_gone(m, job->transport);
              ret = store_plan_about(&m->store, conv->id, &about,
                                     &m->work.write);
            }

          if (ret == -EALREADY)
            {
              pnut_messages_describe_reply(&m->server, &job->req,
                                           PNUT_STATUS_OK, &reply);
              return false;
            }

          if (ret < 0)
            {
              break;
            }

          return msg_submit(m, MESSAGES_WORK_WRITE, msg_write_run,
                            msg_written, &m->work.write);
        }

      case MESSAGES_DELIVER:
        ret = msg_plan_deliver(m, job);
        if (ret == -EEXIST)
          {
            /* Stored already, as before a reset: the transport may let
             * go of it
             */

            pnut_messages_delivered_t delivered;

            memset(&delivered, 0, sizeof(delivered));
            delivered.conversation = m->work.write.conversation;
            delivered.message      = m->work.write.message;
            delivered.again        = true;
            pnut_messages_deliver_reply(&m->server, &job->req,
                                        PNUT_STATUS_OK, &delivered);
            return false;
          }

        if (ret == -ENOSPC)
          {
            /* The transport keeps it: the log is all the owner has until
             * Notifications (RFC 0029)
             */

            pnut_log(&m->module, PNUT_LOG_WARNING,
                     "A message from %s refused: the store is full",
                     job->transport);
            m->room = true;
          }

        if (ret < 0)
          {
            break;
          }

        return msg_submit(m, MESSAGES_WORK_WRITE, msg_write_run,
                          msg_written, &m->work.write);

      case MESSAGES_HAND:
        {
          uint64_t c = 0;
          uint64_t id = 0;
          int i;

          /* The first transport that takes, with something queued */

          t = NULL;
          for (i = 0; i < MESSAGES_TRANSPORTS && t == NULL; i++)
            {
              t = &m->transports[i];
              if (!msg_takes(t) ||
                  store_oldest_queued(&m->store, t->about.name, &c, &id) < 0)
                {
                  t = NULL;
                }
            }

          if (t == NULL)
            {
              return false;
            }

          strlcpy(job->transport, t->about.name, sizeof(job->transport));
          job->in.hand.conversation = c;
          job->in.hand.message      = id;
          ret = store_plan_one(&m->store, c, id, &m->work.read);
          if (ret < 0)
            {
              msg_hand_later(m, id, ret);
              return false;
            }

          if (!msg_submit(m, MESSAGES_WORK_READ, msg_read_run,
                          msg_hand_read, &m->work.read))
            {
              msg_hand_later(m, id, -EAGAIN);
              return false;
            }

          return true;
        }

      case MESSAGES_REQUEUE:
        ret = store_plan_status(&m->store, job->in.hand.message,
                                job->in.hand.status,
                                PNUT_MESSAGES_MESSAGE_RECEIPT_NO_RECEIPT,
                                job->in.hand.reason, &m->work.write);

        /* Gone meanwhile, or right already: nothing to put right */

        if (ret == -ENOENT || ret == -EALREADY)
          {
            return false;
          }

        if (ret < 0)
          {
            msg_requeue_later(m, job, ret);
            return false;
          }

        if (!msg_submit(m, MESSAGES_WORK_WRITE, msg_write_run, msg_written,
                        &m->work.write))
          {
            msg_requeue_later(m, job, -EAGAIN);
            return false;
          }

        return true;

      case MESSAGES_UNCONFIRM:
        {
          uint64_t c = 0;
          uint64_t id = 0;

          /* The oldest it had taken, one at a time; none left: done */

          if (store_oldest_status(&m->store, job->transport,
                                  PNUT_MESSAGES_MESSAGE_STATUS_SENDING, &c,
                                  &id) < 0)
            {
              return false;
            }

          ret = store_plan_status(&m->store, id,
                                  PNUT_MESSAGES_MESSAGE_STATUS_UNCONFIRMED,
                                  PNUT_MESSAGES_MESSAGE_RECEIPT_NO_RECEIPT,
                                  "", &m->work.write);
          return msg_upkeep_submit(m, ret);
        }

      case MESSAGES_FAIL:
        {
          uint64_t c = 0;
          uint64_t id = 0;

          /* The one on its way as its transport went quiet, then the
           * oldest queued before that, one at a time; none left: done
           */

          t = msg_named(m, job->transport);
          if (t == NULL)
            {
              return false;
            }

          id = t->fail_also;
          if (id == 0 &&
              (store_oldest_queued(&m->store, job->transport, &c, &id) < 0 ||
               id >= t->fail_below))
            {
              m->hand = true;     /* What came since may go */
              return false;
            }

          ret = store_plan_status(&m->store, id,
                                  PNUT_MESSAGES_MESSAGE_STATUS_FAILED,
                                  PNUT_MESSAGES_MESSAGE_RECEIPT_NO_RECEIPT,
                                  t->fail_reason, &m->work.write);
          if (ret == -ENOENT || ret == -EALREADY)
            {
              /* The one on its way: failed by now, or deleted */

              t->fail_also = 0;
              msg_upkeep_more(m, job);
              return false;
            }

          return msg_upkeep_submit(m, ret);
        }

      case MESSAGES_STRAY:
        {
          uint64_t id;

          /* One queued in a closed conversation: no transport takes it */

          if (store_stray(&m->store, &id) < 0)
            {
              return false;
            }

          ret = store_plan_status(&m->store, id,
                                  PNUT_MESSAGES_MESSAGE_STATUS_FAILED,
                                  PNUT_MESSAGES_MESSAGE_RECEIPT_NO_RECEIPT,
                                  MESSAGES_REMOVED, &m->work.write);
          return msg_upkeep_submit(m, ret);
        }

      case MESSAGES_GONE:

        /* All of its removal on flash: answered, and its place free */

        t = msg_named(m, job->transport);
        if (t != NULL && t->removed)
          {
            t->used = false;
            pnut_messages_remove_transport_reply(&m->server, &t->remove,
                                                 PNUT_STATUS_OK, &reply);
          }

        return false;

      case MESSAGES_CLOSE:
        {
          FAR struct store_conv_s *conv;
          pnut_messages_about_t about;
          bool closed;

          /* A conversation not as its transport is, one at a time */

          t = msg_named(m, job->transport);
          closed = t != NULL && t->removed;
          conv = store_closed(&m->store, job->transport, !closed);
          if (t == NULL || conv == NULL)
            {
              return false;
            }

          about        = conv->about;
          about.closed = closed;
          ret = store_plan_about(&m->store, conv->id, &about,
                                 &m->work.write);
          return msg_upkeep_submit(m, ret);
        }

      case MESSAGES_REPORT:
        {
          FAR struct store_conv_s *conv;
          FAR struct store_msg_s *msg;

          /* Its transport's own message, going out */

          conv = store_find(&m->store, job->in.report.conversation);
          msg  = conv != NULL ? store_msg(conv, job->in.report.message) :
                                NULL;
          if (msg == NULL || (msg->flags & STORE_DELETED) ||
              strcmp(conv->transport, job->transport) != 0 ||
              msg->status < PNUT_MESSAGES_MESSAGE_STATUS_QUEUED)
            {
              ret = -ENOENT;
              break;
            }

          /* A failure of the time before, late: it was sent again since,
           * and still waits to go.  And what was delivered stays so,
           * whatever is told later of another try: its owner would send it
           * once more.
           */

          if ((msg->status == PNUT_MESSAGES_MESSAGE_STATUS_QUEUED &&
               job->in.report.status ==
                 PNUT_MESSAGES_MESSAGE_STATUS_FAILED) ||
              (msg->status == PNUT_MESSAGES_MESSAGE_STATUS_DELIVERED &&
               job->in.report.status !=
                 PNUT_MESSAGES_MESSAGE_STATUS_DELIVERED))
            {
              pnut_messages_report_reply(&m->server, &job->req,
                                         PNUT_STATUS_OK, &reply);
              return false;
            }

          ret = store_plan_status(&m->store, job->in.report.message,
                                  job->in.report.status,
                                  job->in.report.receipt,
                                  job->in.report.reason, &m->work.write);
          if (ret == -EALREADY)
            {
              pnut_messages_report_reply(&m->server, &job->req,
                                         PNUT_STATUS_OK, &reply);
              return false;
            }

          if (ret < 0)
            {
              break;
            }

          return msg_submit(m, MESSAGES_WORK_WRITE, msg_write_run,
                            msg_written, &m->work.write);
        }

      case MESSAGES_ROOM:
        ret = store_plan_room(&m->store, &m->work.rewrite);
        if (ret == -ENOSPC && !m->full)
          {
            pnut_log(&m->module, PNUT_LOG_WARNING,
                     "The store is full: nothing may go to make room");
            m->full = true;
            msg_publish(m, 0);
          }
        else if (ret == -EALREADY && m->full)
          {
            m->full = false;
            msg_publish(m, 0);
          }

        if (ret < 0)
          {
            return false;
          }

        return msg_submit(m, MESSAGES_WORK_REWRITE, msg_rewrite_run,
                          msg_rewritten, &m->work.rewrite);

      case MESSAGES_COMPACT:
        ret = store_plan_compact(&m->store, &m->work.rewrite);
        if (ret < 0)
          {
            return false;
          }

        return msg_submit(m, MESSAGES_WORK_REWRITE, msg_rewrite_run,
                          msg_rewritten, &m->work.rewrite);

      case MESSAGES_LATEST:
        ret = store_plan_latest(&m->store, job->in.conversation,
                                &m->work.read);
        if (ret < 0)
          {
            return false;
          }

        return msg_submit(m, MESSAGES_WORK_READ, msg_read_run,
                          msg_latest_read, &m->work.read);

      case MESSAGES_EMPTY:
        ret = store_plan_remove(&m->store, job->in.conversation,
                                &m->work.remove);
        if (ret < 0)
          {
            return false;
          }

        return msg_submit(m, MESSAGES_WORK_REMOVE, msg_remove_run,
                          msg_removed, &m->work.remove);

      default:
        return false;
    }

  msg_plan_failed(m, ret);
  return false;
}

/****************************************************************************
 * Name: msg_waits
 *
 * Description:
 *   Whether a request about a transport waits its turn.
 *
 ****************************************************************************/

static bool msg_waits(FAR const struct messages_s *m,
                      FAR const char *transport)
{
  uint8_t i;

  for (i = 0; i < m->count; i++)
    {
      if (strcmp(m->queue[(m->head + i) % MESSAGES_QUEUE].transport,
                 transport) == 0)
        {
          return true;
        }
    }

  return false;
}

/****************************************************************************
 * Name: msg_upkeep
 *
 * Description:
 *   The next thing to put right, as the current job: a message queued where
 *   no transport takes it, failed; then about a transport: the messages
 *   queued when it went quiet, failed; what it had taken, not known to be
 *   sent; its conversations closed, or open again; and one removed, once
 *   all of it is on flash and nothing it asked before waits, answered and
 *   its place free.  Each job asks again while more is left.  Nothing,
 *   while one that did not go waits to be tried again.
 *
 * Returned Value:
 *   The job's kind; -1 for none.
 *
 ****************************************************************************/

static int msg_upkeep(FAR struct messages_s *m, bool take)
{
  FAR struct messages_transport_s *t;
  int kind;
  int i;

  if (m->upkeep_held)
    {
      return -1;
    }

  if (m->stray)
    {
      if (take)
        {
          m->stray        = false;
          m->current.kind = MESSAGES_STRAY;
        }

      return MESSAGES_STRAY;
    }

  for (i = 0; i < MESSAGES_TRANSPORTS; i++)
    {
      t = &m->transports[i];
      if (!t->used)
        {
          continue;
        }

      kind = t->failing ? MESSAGES_FAIL :
             t->unconfirm ? MESSAGES_UNCONFIRM :
             t->closing != MESSAGES_CLOSING_NONE ? MESSAGES_CLOSE :
             t->removed && !msg_waits(m, t->about.name) ? MESSAGES_GONE :
             -1;
      if (kind < 0)
        {
          continue;
        }

      if (take)
        {
          t->failing   = t->failing && kind != MESSAGES_FAIL;
          t->unconfirm = t->unconfirm && kind != MESSAGES_UNCONFIRM;
          t->closing   = kind != MESSAGES_CLOSE ? t->closing :
                         MESSAGES_CLOSING_NONE;
          m->current.kind = (uint8_t)kind;
          strlcpy(m->current.transport, t->about.name,
                  sizeof(m->current.transport));
        }

      return kind;
    }

  return -1;
}

/****************************************************************************
 * Name: msg_next
 *
 * Description:
 *   The next job waiting, once the store is read and no worker has one.
 *
 ****************************************************************************/

static void msg_next(FAR struct messages_s *m)
{
  pnut_messages_about_t about;

  while (!m->working && m->loaded && !m->stopped &&
         (m->room || m->compact || m->requeue ||
          (m->hand && !m->pushing) || m->count > 0 ||
          (!m->failed && msg_upkeep(m, false) >= 0)))
    {
      /* Room first, then a compaction, then the queue */

      memset(&m->current, 0, sizeof(m->current));
      if (m->count > 0 && !m->queue[m->head].answer)
        {
          /* Messages' own first: removing an emptied conversation may
           * make the room room-making would
           */

          m->current = m->queue[m->head];
          m->head = (uint8_t)((m->head + 1) % MESSAGES_QUEUE);
          m->count--;
        }
      else if (m->room && !m->failed)
        {
          m->room = false;
          m->current.kind = MESSAGES_ROOM;
        }
      else if (m->compact && !m->failed)
        {
          m->compact = false;
          m->current.kind = MESSAGES_COMPACT;
        }
      else if (m->requeue && !m->failed)
        {
          m->requeue = false;
          m->current.kind           = MESSAGES_REQUEUE;
          m->current.in.hand.message = m->requeue_msg;
          m->current.in.hand.status  = m->requeue_status;
          strlcpy(m->current.in.hand.reason, m->requeue_reason,
                  sizeof(m->current.in.hand.reason));
        }
      else if (!m->failed && msg_upkeep(m, true) >= 0)
        {
          /* The current job is its */
        }
      else if (m->hand && !m->failed && !m->pushing && !m->requeue_held)
        {
          m->hand = false;
          m->current.kind = MESSAGES_HAND;
        }
      else if (m->count > 0)
        {
          m->current = m->queue[m->head];
          m->head = (uint8_t)((m->head + 1) % MESSAGES_QUEUE);
          m->count--;
        }
      else
        {
          m->room    = false;
          m->compact = false;
          m->hand    = m->hand && m->pushing;
          break;
        }

      if (m->failed)
        {
          /* Remembered for when it can be read */

          if (m->current.kind == MESSAGES_DESCRIBE)
            {
              msg_said(&m->current, &about);
              msg_remember(m, m->current.transport,
                           m->current.in.describe.peer, &about);
            }

          if (m->current.answer)
            {
              msg_fail(m, &m->current.req, PNUT_STATUS_INTERNAL,
                       PNUT_MESSAGES_ERROR_CODE_STORE,
                       "the store cannot be read");
            }

          continue;
        }

      msg_start_job(m);
    }
}

/****************************************************************************
 * Name: msg_fail_queued
 *
 * Description:
 *   A transport went quiet, or for good: the messages queued for it now are
 *   to fail, for that reason.  One being stored now is among them, and one
 *   that waits for room on its connection, which never left.
 *
 ****************************************************************************/

static void msg_fail_queued(FAR struct messages_s *m,
                            FAR struct messages_transport_s *t,
                            FAR const char *reason)
{
  t->failing    = true;
  t->fail_below = UINT64_MAX;     /* Until the store is read */
  strlcpy(t->fail_reason, reason, sizeof(t->fail_reason));
  if (m->loaded && !m->failed)
    {
      t->fail_below = m->store.next_msg +
                      (m->working && m->current.kind == MESSAGES_SEND);
    }

  if (m->pushing && strcmp(m->pushing_to, t->about.name) == 0)
    {
      pnut_timer_cancel(m->module.loop, m->push);
      m->push      = NULL;
      m->pushing   = false;
      m->hand      = true;
      t->fail_also = m->handing.message;
    }
}

/****************************************************************************
 * Name: msg_state_told
 *
 * Description:
 *   A transport's state, as it tells it.
 *
 ****************************************************************************/

static void msg_state_told(FAR struct messages_s *m,
                           FAR struct messages_transport_s *t, int state,
                           FAR const char *reason)
{
  t->about.state = (pnut_messages_transport_state_t)state;
  strlcpy(t->about.reason,
          state == PNUT_MESSAGES_TRANSPORT_STATE_READY ? "" : reason,
          sizeof(t->about.reason));
  if (state == PNUT_MESSAGES_TRANSPORT_STATE_QUIET)
    {
      msg_fail_queued(m, t, t->about.reason);
    }

  m->hand = true;
}

/****************************************************************************
 * Name: msg_place
 *
 * Description:
 *   A place for a new transport, cleared: a free one, or one of a transport
 *   whose program is gone, with nothing left to do for it, nor being done;
 *   or NULL.
 *
 ****************************************************************************/

static FAR struct messages_transport_s *msg_place(FAR struct messages_s *m)
{
  FAR struct messages_transport_s *old = NULL;
  FAR struct messages_transport_s *t;
  int i;

  for (i = 0; i < MESSAGES_TRANSPORTS; i++)
    {
      t = &m->transports[i];
      if (!t->used)
        {
          old = t;
          break;
        }

      if (old == NULL && !t->removed && !t->failing && !t->unconfirm &&
          t->closing == MESSAGES_CLOSING_NONE &&
          !pnut_endpoint_open(&t->from) &&
          !(m->working && strcmp(m->current.transport, t->about.name) == 0))
        {
          old = t;
        }
    }

  if (old != NULL)
    {
      msg_forget(m, old);
      memset(old, 0, sizeof(*old));
    }

  return old;
}

/****************************************************************************
 * Name: msg_register, msg_transport
 *
 * Description:
 *   A transport registered on the caller's connection, in place of one
 *   of its name before (its program started again), or described anew; the
 *   transport of that name the caller's connection carries, or the only one
 *   it does when the name is empty, else NULL, the request answered: not
 *   one being removed, nor one removed.
 *
 ****************************************************************************/

static void msg_register(FAR struct messages_s *m,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_messages_transport_t *in,
                         FAR const char *program)
{
  FAR struct messages_transport_s *t = msg_named(m, in->name);
  pnut_messages_reply_t reply;

  if (t == NULL)
    {
      t = msg_place(m);
    }

  if (t == NULL)
    {
      msg_fail(m, req, PNUT_STATUS_BUSY, PNUT_MESSAGES_ERROR_CODE_NONE,
               "too many transports");
      return;
    }

  /* Its program started again: a Take on the old connection is over,
   * and what it had taken not known to be sent (ending it does not call
   * msg_take_closed())
   */

  if (t->used && t->stream.open &&
      (t->stream.to.conn != req->from.conn ||
       t->stream.to.gen != req->from.gen))
    {
      pnut_stream_end(&t->stream, PNUT_STATUS_ENDED);
      t->unconfirm = true;
    }

  if (t->used && t->removed)
    {
      msg_fail(m, &t->remove, PNUT_STATUS_UNAVAILABLE,
               PNUT_MESSAGES_ERROR_CODE_NONE, "registered again since");
    }

  t->used     = true;
  t->removed  = false;
  t->from     = req->from;
  t->messages = m;
  t->about    = *in;
  t->closing  = MESSAGES_OPENING; /* What was closed, if it was removed */
  strlcpy(t->program, program, sizeof(t->program));
  msg_state_told(m, t, in->state, in->reason);
  pnut_log(&m->module, PNUT_LOG_INFO, "Transport %s registered, state %d",
           in->name, (int)in->state);

  memset(&reply, 0, sizeof(reply));
  pnut_messages_register_transport_reply(&m->server, req, PNUT_STATUS_OK,
                                         &reply);
  msg_states(m);
  msg_next(m);                    /* What it had taken, marked now */
}

static FAR struct messages_transport_s *
msg_transport(FAR struct messages_s *m, FAR const struct pnut_request_s *req,
              FAR const char *name)
{
  FAR struct messages_transport_s *found = NULL;
  FAR struct messages_transport_s *t;
  bool several = false;
  bool going = false;
  int i;

  for (i = 0; i < MESSAGES_TRANSPORTS; i++)
    {
      t = &m->transports[i];
      if (t->used && t->from.conn == req->from.conn &&
          t->from.gen == req->from.gen &&
          (name[0] == '\0' || strcmp(t->about.name, name) == 0))
        {
          if (t->removed)
            {
              going = true;
              continue;
            }

          several = found != NULL;
          found   = t;
        }
    }

  if (found == NULL && going)
    {
      msg_fail(m, req, PNUT_STATUS_BUSY,
               PNUT_MESSAGES_ERROR_CODE_UNREGISTERED,
               "this transport is being removed");
    }
  else if (found == NULL)
    {
      msg_fail(m, req, PNUT_STATUS_DENIED,
               PNUT_MESSAGES_ERROR_CODE_UNREGISTERED,
               "no such transport on this connection");
    }
  else if (several)
    {
      msg_fail(m, req, PNUT_STATUS_INVALID,
               PNUT_MESSAGES_ERROR_CODE_INVALID,
               "this connection carries several transports: name one");
      found = NULL;
    }

  return found;
}

/****************************************************************************
 * Name: msg_allowed
 *
 * Description:
 *   A caller allowed, now that Service states said who it is: a program
 *   that sees its own transports' conversations alone, or, with program
 *   empty, one that sees all.  A registration is done at once; another
 *   request waits for the store's files to be read, and for the jobs before
 *   it.
 *
 ****************************************************************************/

static void msg_allowed(FAR struct messages_s *m,
                        FAR const struct pnut_request_s *req, uint8_t kind,
                        FAR const char *program, FAR const void *in,
                        size_t size)
{
  FAR struct messages_job_s *job;

  if (kind == MESSAGES_REGISTER)
    {
      msg_register(m, req, &((FAR const pnut_messages_register_request_t *)
                             in)->transport, program);
      return;
    }

  /* The conversations come from memory: at once, once it holds them */

  if (kind == MESSAGES_LIST && m->loaded && !m->failed)
    {
      msg_list(m, req, program,
               ((FAR const pnut_messages_page_request_t *)in)->after);
      return;
    }

  job = msg_slot(m, false);
  if (job == NULL)
    {
      msg_fail(m, req, PNUT_STATUS_BUSY, PNUT_MESSAGES_ERROR_CODE_NONE,
               "too many requests wait");
      return;
    }

  job->kind   = kind;
  job->answer = true;
  job->req    = *req;
  strlcpy(job->program, program, sizeof(job->program));
  memcpy(&job->in, in, size);
  msg_next(m);
}

/****************************************************************************
 * Name: msg_may
 *
 * Description:
 *   Whether a caller may do what it asks (messages.proto, Who may do what),
 *   and which program it then is, when it is one that sees its own
 *   transports' conversations alone.
 *
 ****************************************************************************/

static bool msg_may(FAR struct messages_s *m,
                    FAR const struct messages_job_s *job,
                    FAR const pnut_services_who_reply_t *who,
                    FAR const char **program)
{
  *program = "";
  if (job->kind == MESSAGES_REGISTER)
    {
      /* The one program the table gives the transport to; no shell's
       * command, which has every permission
       */

      *program = who->name;
      return !who->shell && who->permitted;
    }

  if (messages_caller(who->name, who->shell))
    {
      return true;
    }

  /* Reading everything, or sending over that transport: no permission is
   * asked for anything else
   */

  if (who->permitted)
    {
      return true;
    }

  *program = who->name;
  return who->name[0] != '\0' &&
         msg_carries(m, who->name, job->kind == MESSAGES_SEND ?
                     job->in.send.transport : NULL);
}

/****************************************************************************
 * Name: msg_who
 ****************************************************************************/

static void msg_who(FAR struct pnut_services_client_s *client, int status,
                    FAR const pnut_services_who_reply_t *out,
                    FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct messages_ask_s *ask = arg;
  FAR struct messages_s *m = ask->messages;
  FAR const char *program;

  ask->used = false;
  if (m->stopped)
    {
      return;
    }

  if (status != PNUT_STATUS_OK || out == NULL ||
      !msg_may(m, &ask->job, out, &program))
    {
      bool unknown = status == PNUT_STATUS_UNAVAILABLE ||
                     status == PNUT_STATUS_TIMEOUT;

      msg_fail(m, &ask->job.req, unknown ? PNUT_STATUS_UNAVAILABLE :
               PNUT_STATUS_DENIED, PNUT_MESSAGES_ERROR_CODE_DENIED,
               unknown ? "who calls cannot be told now" :
               ask->job.kind == MESSAGES_REGISTER ?
               "without the permission to carry this transport" :
               "without the permission for this");
    }
  else
    {
      msg_allowed(m, &ask->job.req, ask->job.kind, program, &ask->job.in,
                  sizeof(ask->job.in));
    }
}

/****************************************************************************
 * Name: msg_ask
 *
 * Description:
 *   Ask Service states who sent a request, and whether it has the
 *   permission for it, before and name together; keeping it meanwhile.
 *   Without Service states configured (tests), every caller is let in.
 *
 ****************************************************************************/

static void msg_ask(FAR struct messages_s *m,
                    FAR const struct pnut_request_s *req, uint8_t kind,
                    FAR const char *before, FAR const char *name,
                    FAR const void *in, size_t size)
{
  FAR struct messages_ask_s *ask = NULL;
  pnut_services_who_request_t who;
  int i;
  int ret;

  if (m->config.services == NULL)
    {
      msg_allowed(m, req, kind, "", in, size);
      return;
    }

  for (i = 0; i < MESSAGES_ASKS; i++)
    {
      if (!m->asks[i].used)
        {
          ask = &m->asks[i];
          break;
        }
    }

  if (ask == NULL)
    {
      msg_fail(m, req, PNUT_STATUS_BUSY, PNUT_MESSAGES_ERROR_CODE_NONE,
               "too many requests wait");
      return;
    }

  memset(&ask->job, 0, sizeof(ask->job));
  ask->messages = m;
  ask->job.kind = kind;
  ask->job.req  = *req;
  memcpy(&ask->job.in, in, size);

  memset(&who, 0, sizeof(who));
  who.pid = req->pid;
  snprintf(who.permission, sizeof(who.permission), "%s%s", before, name);
  ret = m->services_open ?
        pnut_services_who(&m->services, &who, 0, msg_who, ask) : -ENOTCONN;
  if (ret < 0)
    {
      msg_fail(m, req, PNUT_STATUS_UNAVAILABLE,
               PNUT_MESSAGES_ERROR_CODE_DENIED,
               "who calls cannot be told now");
      return;
    }

  ask->used = true;
}

/****************************************************************************
 * Name: msg_conversations, msg_read, msg_mark_read, msg_delete, msg_send,
 *       msg_send_again
 ****************************************************************************/

static void msg_conversations(FAR struct pnut_messages_server_s *server,
                              FAR const struct pnut_request_s *req,
                              FAR const pnut_messages_page_request_t *in,
                              FAR void *arg)
{
  msg_ask(arg, req, MESSAGES_LIST, MESSAGES_MAY_READ, "", in, sizeof(*in));
}

static void msg_read(FAR struct pnut_messages_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_messages_read_request_t *in,
                     FAR void *arg)
{
  msg_ask(arg, req, MESSAGES_READ, MESSAGES_MAY_READ, "", in, sizeof(*in));
}

static void msg_mark_read(FAR struct pnut_messages_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_messages_mark_read_request_t *in,
                          FAR void *arg)
{
  msg_ask(arg, req, MESSAGES_MARK_READ, "", "", in, sizeof(*in));
}

static void msg_delete(FAR struct pnut_messages_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_messages_delete_request_t *in,
                       FAR void *arg)
{
  msg_ask(arg, req, MESSAGES_DELETE, "", "", in, sizeof(*in));
}

static void msg_send(FAR struct pnut_messages_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_messages_send_request_t *in,
                     FAR void *arg)
{
  FAR struct messages_s *m = arg;

  if (in->transport[0] == '\0' || in->peer[0] == '\0' ||
      in->text[0] == '\0')
    {
      msg_fail(m, req, PNUT_STATUS_INVALID,
               PNUT_MESSAGES_ERROR_CODE_INVALID,
               "a transport, a peer and a text");
      return;
    }

  if (strlen(in->text) > STORE_TEXT_MAX)
    {
      msg_fail(m, req, PNUT_STATUS_INVALID,
               PNUT_MESSAGES_ERROR_CODE_TOO_LONG, "the text is too long");
      return;
    }

  msg_ask(m, req, MESSAGES_SEND, MESSAGES_MAY_SEND, in->transport, in,
          sizeof(*in));
}

static void msg_send_again(FAR struct pnut_messages_server_s *server,
                           FAR const struct pnut_request_s *req,
                           FAR const pnut_messages_again_request_t *in,
                           FAR void *arg)
{
  msg_ask(arg, req, MESSAGES_AGAIN, "", "", in, sizeof(*in));
}

/****************************************************************************
 * Name: msg_letters
 *
 * Description:
 *   A UTF-8 text's characters.
 *
 ****************************************************************************/

static int msg_letters(FAR const char *text)
{
  int n = 0;

  for (; *text != '\0'; text++)
    {
      n += ((uint8_t)*text & 0xc0) != 0x80;
    }

  return n;
}

/****************************************************************************
 * Name: msg_state_good
 *
 * Description:
 *   Whether a state is one, and a quiet one says why: each message that
 *   fails for it carries the reason.
 *
 ****************************************************************************/

static bool msg_state_good(int state, FAR const char *reason)
{
  return state >= PNUT_MESSAGES_TRANSPORT_STATE_READY &&
         state <= PNUT_MESSAGES_TRANSPORT_STATE_QUIET &&
         (state != PNUT_MESSAGES_TRANSPORT_STATE_QUIET || reason[0] != '\0');
}

/****************************************************************************
 * Name: msg_texts_good
 *
 * Description:
 *   Whether what a transport says of its texts is known: a unit or a
 *   receipt of a later interface is not taken for bytes, or for none.
 *
 ****************************************************************************/

static bool msg_texts_good(bool has, FAR const pnut_messages_texts_t *texts)
{
  return !has ||
         ((int)texts->unit >= PNUT_MESSAGES_TEXTS_UNIT_BYTES &&
          (int)texts->unit <= PNUT_MESSAGES_TEXTS_UNIT_SMS_PARTS &&
          (int)texts->receipt >= PNUT_MESSAGES_MESSAGE_RECEIPT_NO_RECEIPT &&
          (int)texts->receipt <= PNUT_MESSAGES_MESSAGE_RECEIPT_REPEATED);
}

/****************************************************************************
 * Name: msg_register_transport, msg_transports, msg_set_state,
 *       msg_describe, msg_remove_transport, msg_deliver, msg_take,
 *       msg_report
 ****************************************************************************/

static void msg_register_transport(FAR struct pnut_messages_server_s *server,
                                   FAR const struct pnut_request_s *req,
                                   FAR const pnut_messages_register_request_t
                                   *in, FAR void *arg)
{
  FAR const pnut_messages_transport_t *t = &in->transport;
  FAR struct messages_s *m = arg;

  if (!in->has_transport || t->name[0] == '\0' || t->label[0] == '\0' ||
      (!t->has_direct && !t->has_group) ||
      !msg_texts_good(t->has_direct, &t->direct) ||
      !msg_texts_good(t->has_group, &t->group) ||
      msg_letters(t->tag) > MESSAGES_TAG_MAX ||
      !msg_state_good(t->state, t->reason))
    {
      msg_fail(m, req, PNUT_STATUS_INVALID,
               PNUT_MESSAGES_ERROR_CODE_INVALID,
               "a name, a label, a kind of text with a unit and a receipt "
               "of the interface's, a tag of 3 letters at most, a reason "
               "when quiet");
      return;
    }

  msg_ask(m, req, MESSAGES_REGISTER, MESSAGES_MAY_CARRY, t->name, in,
          sizeof(*in));
}

/* For any caller: what the topic says to all, and the limits */

static void msg_transports(FAR struct pnut_messages_server_s *server,
                           FAR const struct pnut_request_s *req,
                           FAR const pnut_messages_transports_request_t *in,
                           FAR void *arg)
{
  FAR struct messages_s *m = arg;
  FAR pnut_messages_transports_t *out = &m->answer.transports;
  FAR const struct messages_transport_s *t;
  int i;

  memset(out, 0, sizeof(*out));
  for (i = 0; i < MESSAGES_TRANSPORTS; i++)
    {
      t = &m->transports[i];
      if (t->used && !t->removed)
        {
          out->transports[out->transports_count] = t->about;
          out->transports[out->transports_count++].state =
            (pnut_messages_transport_state_t)msg_state(t);
        }
    }

  pnut_messages_transports_reply(server, req, PNUT_STATUS_OK, out);
}

static void msg_set_state(FAR struct pnut_messages_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_messages_state_request_t *in,
                          FAR void *arg)
{
  FAR struct messages_s *m = arg;
  FAR struct messages_transport_s *t;
  pnut_messages_reply_t reply;
  bool same;

  t = msg_transport(m, req, in->transport);
  if (t == NULL)
    {
      return;
    }

  if (!msg_state_good(in->state, in->reason))
    {
      msg_fail(m, req, PNUT_STATUS_INVALID,
               PNUT_MESSAGES_ERROR_CODE_INVALID,
               "ready, waiting, or quiet with a reason");
      return;
    }

  same = in->state == t->about.state &&
         (in->state == PNUT_MESSAGES_TRANSPORT_STATE_READY ||
          strcmp(in->reason, t->about.reason) == 0);
  if (!same)
    {
      msg_state_told(m, t, in->state, in->reason);
      pnut_log(&m->module, PNUT_LOG_INFO, "Transport %s: state %d",
               t->about.name, (int)in->state);
    }

  memset(&reply, 0, sizeof(reply));
  pnut_messages_set_state_reply(server, req, PNUT_STATUS_OK, &reply);
  if (!same)
    {
      msg_states(m);
      msg_next(m);
    }
}

static void msg_describe(FAR struct pnut_messages_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_messages_describe_request_t *in,
                         FAR void *arg)
{
  FAR struct messages_s *m = arg;
  FAR struct messages_transport_s *t;
  FAR struct messages_job_s *job;

  t = msg_transport(m, req, in->transport);
  if (t == NULL)
    {
      return;
    }

  if (in->peer[0] == '\0')
    {
      msg_fail(m, req, PNUT_STATUS_INVALID,
               PNUT_MESSAGES_ERROR_CODE_INVALID, "a peer");
      return;
    }

  job = msg_slot(m, false);
  if (job == NULL)
    {
      msg_fail(m, req, PNUT_STATUS_BUSY, PNUT_MESSAGES_ERROR_CODE_NONE,
               "too many requests wait");
      return;
    }

  job->kind        = MESSAGES_DESCRIBE;
  job->answer      = true;
  job->req         = *req;
  job->in.describe = *in;
  strlcpy(job->transport, t->about.name, sizeof(job->transport));
  msg_next(m);
}

static void msg_remove_transport(FAR struct pnut_messages_server_s *server,
                                 FAR const struct pnut_request_s *req,
                                 FAR const pnut_messages_remove_request_t
                                 *in, FAR void *arg)
{
  FAR struct messages_s *m = arg;
  FAR struct messages_transport_s *t;

  t = msg_transport(m, req, in->transport);
  if (t == NULL)
    {
      return;
    }

  if (m->failed)
    {
      msg_fail(m, req, PNUT_STATUS_INTERNAL, PNUT_MESSAGES_ERROR_CODE_STORE,
               "the store cannot be read");
      return;
    }

  /* What it had taken is not known to be sent; the rest fails */

  if (t->stream.open)
    {
      pnut_stream_end(&t->stream, PNUT_STATUS_ENDED);
      t->unconfirm = true;
    }

  /* Answered once all of it is on flash (MESSAGES_GONE) */

  t->removed = true;
  t->remove  = *req;
  t->closing = MESSAGES_CLOSING;
  msg_forget(m, t);
  msg_fail_queued(m, t, MESSAGES_REMOVED);
  pnut_log(&m->module, PNUT_LOG_INFO, "Transport %s removed",
           t->about.name);
  msg_states(m);
  msg_next(m);
}

static void msg_deliver(FAR struct pnut_messages_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_messages_deliver_request_t *in,
                        FAR void *arg)
{
  FAR struct messages_s *m = arg;
  FAR struct messages_transport_s *t;
  FAR struct messages_job_s *job;

  /* The connection the transport registered on vouches for it */

  t = msg_transport(m, req, in->transport);
  if (t == NULL)
    {
      return;
    }

  /* Without a key, a delivery repeated after a reset would be stored
   * twice
   */

  if (in->peer[0] == '\0' || in->key[0] == '\0')
    {
      msg_fail(m, req, PNUT_STATUS_INVALID,
               PNUT_MESSAGES_ERROR_CODE_INVALID, "a peer and a key");
      return;
    }

  job = msg_slot(m, false);
  if (job == NULL)
    {
      msg_fail(m, req, PNUT_STATUS_BUSY, PNUT_MESSAGES_ERROR_CODE_NONE,
               "too many requests wait");
      return;
    }

  job->kind       = MESSAGES_DELIVER;
  job->answer     = true;
  job->req        = *req;
  job->in.deliver = *in;
  strlcpy(job->transport, t->about.name, sizeof(job->transport));
  msg_next(m);
}

static void msg_take_ready(FAR struct pnut_stream_s *stream, FAR void *arg)
{
  FAR struct messages_transport_s *t = arg;

  t->messages->hand = true;
  msg_next(t->messages);
}

static void msg_take_closed(FAR struct pnut_stream_s *stream, int status,
                            FAR void *arg)
{
  FAR struct messages_transport_s *t = arg;

  /* What it had taken is not known to be sent (RFC 0029): its program
   * restarted, or its connection went; a report that comes after still
   * says what became of it
   */

  pnut_log(&t->messages->module, PNUT_LOG_INFO,
           "%s takes no more: %d; any text it had is not known to be sent",
           t->about.name, status);
  t->unconfirm = true;
  if (!t->messages->stopped &&
      t->about.state == PNUT_MESSAGES_TRANSPORT_STATE_READY)
    {
      msg_states(t->messages);    /* Waiting now */
    }

  msg_next(t->messages);
}

static void msg_take(FAR struct pnut_messages_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_messages_take_request_t *in,
                     FAR void *arg)
{
  FAR struct messages_s *m = arg;
  FAR struct messages_transport_s *t;
  int before;
  int ret;

  t = msg_transport(m, req, in->transport);
  if (t == NULL)
    {
      return;
    }

  /* A newer Take replaces it */

  before = msg_state(t);
  pnut_stream_end(&t->stream, PNUT_STATUS_ENDED);
  ret = pnut_messages_take_accept(server, req, &t->stream, msg_take_ready,
                                  msg_take_closed, t);
  if (msg_state(t) != before)
    {
      msg_states(m);
    }

  if (ret < 0)
    {
      pnut_log(&m->module, PNUT_LOG_WARNING, "%s's Take not opened: %d",
               t->about.name, ret);
      return;
    }

  m->hand = true;
  msg_next(m);
}

static void msg_report(FAR struct pnut_messages_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_messages_report_request_t *in,
                       FAR void *arg)
{
  FAR struct messages_s *m = arg;
  FAR struct messages_transport_s *t;
  FAR struct messages_job_s *job;

  t = msg_transport(m, req, in->transport);
  if (t == NULL)
    {
      return;
    }

  if ((in->status != PNUT_MESSAGES_MESSAGE_STATUS_SENT &&
       in->status != PNUT_MESSAGES_MESSAGE_STATUS_DELIVERED &&
       in->status != PNUT_MESSAGES_MESSAGE_STATUS_FAILED) ||
      (in->receipt != PNUT_MESSAGES_MESSAGE_RECEIPT_NO_RECEIPT &&
       in->status != PNUT_MESSAGES_MESSAGE_STATUS_DELIVERED) ||
      in->receipt > PNUT_MESSAGES_MESSAGE_RECEIPT_REPEATED)
    {
      msg_fail(m, req, PNUT_STATUS_INVALID,
               PNUT_MESSAGES_ERROR_CODE_INVALID,
               "sent, delivered, with its receipt, or failed");
      return;
    }

  job = msg_slot(m, false);
  if (job == NULL)
    {
      msg_fail(m, req, PNUT_STATUS_BUSY, PNUT_MESSAGES_ERROR_CODE_NONE,
               "too many requests wait");
      return;
    }

  job->kind      = MESSAGES_REPORT;
  job->answer    = true;
  job->req       = *req;
  job->in.report = *in;
  strlcpy(job->transport, t->about.name, sizeof(job->transport));
  msg_next(m);
}

static const struct pnut_messages_handlers_s g_msg_handlers =
{
  .conversations      = msg_conversations,
  .read               = msg_read,
  .mark_read          = msg_mark_read,
  .delete             = msg_delete,
  .send               = msg_send,
  .register_transport = msg_register_transport,
  .deliver            = msg_deliver,
  .take               = msg_take,
  .report             = msg_report,
  .transports         = msg_transports,
  .set_state          = msg_set_state,
  .describe           = msg_describe,
  .remove_transport   = msg_remove_transport,
  .send_again         = msg_send_again,
};

/****************************************************************************
 * Name: msg_cleanup
 *
 * Description:
 *   What the module started given back: the service, Service states, the
 *   topic, the retry's timer.
 *
 ****************************************************************************/

static void msg_cleanup(FAR struct messages_s *m)
{
  if (m->retry != NULL)
    {
      pnut_timer_cancel(m->module.loop, m->retry);
      m->retry = NULL;
    }

  if (m->push != NULL)
    {
      pnut_timer_cancel(m->module.loop, m->push);
      m->push    = NULL;
      m->pushing = false;
    }

  if (m->hand_later != NULL)
    {
      pnut_timer_cancel(m->module.loop, m->hand_later);
      m->hand_later = NULL;
    }

  if (m->services_open)
    {
      pnut_services_disconnect(&m->services);
      m->services_open = false;
    }

  if (m->notifs_open)
    {
      pnut_notifications_disconnect(&m->notifs);
      m->notifs_open = false;
    }

  if (m->serving)
    {
      pnut_messages_close(&m->server);
      m->serving = false;
    }

  pnut_topic_unadvertise(m->changes);
  m->changes = NULL;
}

/****************************************************************************
 * Name: msg_start
 ****************************************************************************/

static int msg_start(FAR struct pnut_module_s *module,
                     FAR struct pnut_loop_s *loop)
{
  FAR struct messages_s *m = (FAR struct messages_s *)module;
  int ret;

  store_init(&m->store, m->config.dir, m->config.limit, m->config.segmax);

  ret = pnut_messages_change_advertise(loop, &m->changes);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_WARNING, "No messages topic: %d", ret);
      m->changes = NULL;
    }

  ret = pnut_messages_serve(loop, MESSAGES_SERVICE, 0, &g_msg_handlers, m,
                            &m->server);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_ERROR, "Cannot serve: %d", ret);
      msg_cleanup(m);
      return ret;
    }

  m->serving = true;
  if (m->config.services != NULL)
    {
      ret = pnut_services_connect(loop, m->config.services, NULL, NULL,
                                  &m->services);
      if (ret < 0)
        {
          pnut_log(module, PNUT_LOG_WARNING,
                   "No Service states: %d; callers refused", ret);
        }
      else
        {
          m->services_open = true;
        }
    }

  if (m->config.notifications != NULL)
    {
      ret = pnut_notifications_connect(loop, m->config.notifications,
                                       msg_notifs_state, m, &m->notifs);
      if (ret < 0)
        {
          pnut_log(module, PNUT_LOG_WARNING,
                   "No Notifications: %d; none posted", ret);
        }
      else
        {
          m->notifs_open = true;
        }
    }

  /* The store's files, read on a worker; the module is ready once they
   * are, and requests wait meanwhile
   */

  ret = msg_load(m);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_ERROR, "Cannot read the store: %d", ret);
      msg_cleanup(m);
      return ret;
    }

  return OK;
}

/****************************************************************************
 * Name: msg_stop
 ****************************************************************************/

static void msg_stop(FAR struct pnut_module_s *module,
                     FAR struct pnut_loop_s *loop)
{
  FAR struct messages_s *m = (FAR struct messages_s *)module;

  m->stopped = true;
  msg_cleanup(m);

  /* A job a worker has keeps its part of the work until the loop is
   * destroyed, which waits for it: messages_deinit() gives it back
   */

  store_free(&m->store);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void messages_init(FAR struct messages_s *messages,
                   FAR const struct messages_config_s *config)
{
  memset(messages, 0, sizeof(*messages));
  messages->config       = *config;
  messages->module.name  = "messages";
  messages->module.start = msg_start;
  messages->module.stop  = msg_stop;
}

bool messages_caller(FAR const char *name, bool shell)
{
  return shell || strcmp(name, MESSAGES_UI) == 0 ||
         strcmp(name, MESSAGES_APP) == 0;
}

bool messages_over(FAR const pnut_messages_texts_t *texts,
                   FAR const char *text)
{
  struct pnut_sms_count_s count;

  if (texts->max == 0)
    {
      return false;               /* Only what Messages keeps */
    }

  if (texts->unit != PNUT_MESSAGES_TEXTS_UNIT_SMS_PARTS)
    {
      return strlen(text) > texts->max;
    }

  pnut_sms_count(text, &count);
  return count.parts > texts->max;
}

bool messages_clean(FAR const char *text)
{
  FAR const uint8_t *p = (FAR const uint8_t *)text;
  int more;

  while (*p != 0)
    {
      if (*p < 0x80)
        {
          if ((*p < 0x20 && *p != '\n') || *p == 0x7f)
            {
              return false;
            }

          p++;
          continue;
        }

      /* By its first two bytes: one that begins no character, one written
       * longer than it needs, U+0080 to U+009F, half of a pair, one past
       * the last
       */

      if (*p < 0xc2 || *p > 0xf4 || (*p == 0xc2 && p[1] < 0xa0) ||
          (*p == 0xe0 && p[1] < 0xa0) || (*p == 0xed && p[1] > 0x9f) ||
          (*p == 0xf0 && p[1] < 0x90) || (*p == 0xf4 && p[1] > 0x8f))
        {
          return false;
        }

      more = *p < 0xe0 ? 1 : *p < 0xf0 ? 2 : 3;
      for (p++; more > 0; more--, p++)
        {
          if ((*p & 0xc0) != 0x80)
            {
              return false;
            }
        }
    }

  return true;
}

void messages_deinit(FAR struct messages_s *messages)
{
  msg_work_free(messages);
  store_free(&messages->store);
}
