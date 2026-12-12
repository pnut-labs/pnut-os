/****************************************************************************
 * pnut-os/src/ui/notif.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The system UI's side of Notifications (RFC 0020, Cat-Notify).  The
 * topic says something changed; the newest lines are asked for and the
 * indicator kept: the apps of those Quiet and above, the moon under Do not
 * disturb.  A Normal or Urgent arrival raises a banner in the header,
 * showing the one Notifications names as the last that alerted, arrivals
 * gathered into one banner at most once a window ("N new"), an Urgent one
 * at once with a full refresh, none while the owner types (the banner
 * waits, and Notifications is told so that nothing vibrates), one dropped
 * if its app came on screen meanwhile, or if it is gone; its line not read
 * (List refused), read once more before it is dropped.  The banner has no
 * timeout: once the glass has shown it, it goes with the owner's next key
 * or tap.  The first topic message read, and one after Notifications
 * started again, are a baseline, not arrivals.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>
#include <sys/param.h>
#include <time.h>

#include <pnut/log.h>
#include <pnut/msg.h>

#include "apptpl.h"
#include "icons.h"
#include "manifest.h"
#include "notif.h"
#include "text.h"
#include "ui.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NOTIF_QUIET   PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_QUIET
#define NOTIF_NORMAL  PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_NORMAL
#define NOTIF_URGENT  PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_URGENT

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint64_t notif_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static uint32_t notif_window(FAR struct notif_s *n)
{
  return n->ui->config.notif_gather != 0 ? n->ui->config.notif_gather :
                                           NOTIF_GATHER_MS;
}

/* The indicator: the apps Notifications names (its newest Quiet and
 * louder ones'), then the moon
 */

static void notif_notes(FAR struct notif_s *n)
{
  FAR char *notes = n->view.notes;
  pb_size_t i;

  notes[0] = '\0';
  for (i = 0; n->has_info && i < n->info.noted_count && i < NOTIF_NOTES;
       i++)
    {
      strlcat(notes, notif_icon(n, n->info.noted[i]),
              sizeof(n->view.notes));
    }

  if (n->has_info && n->info.dnd)
    {
      strlcat(notes, UI_ICON_MOON, sizeof(n->view.notes));
    }
}

/* The banner up: the one that alerted last, or how many came */

static void notif_show(FAR struct notif_s *n)
{
  FAR const pnut_notification_line_t *l = &n->alert;
  FAR struct notif_view_s *v = &n->view;
  bool urgent = n->level >= NOTIF_URGENT;

  v->banner = true;
  strlcpy(v->icon, notif_icon(n, l->app), sizeof(v->icon));
  if (n->arrivals > 1)
    {
      v->sender[0] = '\0';
      v->private   = false;
      snprintf(v->text, sizeof(v->text), NG_("%u new", "%u new",
               n->arrivals), n->arrivals);
    }
  else
    {
      /* The app's own words, drawn as the templates draw them: never a
       * control character, nor a glyph of the system's icons (a lock);
       * a private one without a public text says so
       */

      app_text(l->title, v->sender, sizeof(v->sender));
      app_text(l->text, v->text, sizeof(v->text));
      v->private = l->private;
      if (l->private && l->text[0] == '\0')
        {
          strlcpy(v->text, UI_T_NOTIF_PRIVATE, sizeof(v->text));
        }
    }

  n->arrivals = 0;
  n->level    = 0;
  n->shown    = notif_ms();
  n->glass    = 0;
  ui_notes_changed(n->ui, urgent);
}

static void notif_gathered(FAR struct pnut_loop_s *loop,
                           FAR struct pnut_timer_s *timer, FAR void *arg);

/* Arrivals waiting, the line of the one that alerted read: shown now if
 * the window allows, else when it ends; never while the owner types
 */

static void notif_schedule(FAR struct notif_s *n)
{
  uint64_t now = notif_ms();
  uint64_t due;

  if (n->arrivals == 0 || !n->has_alert || n->typing || n->listing)
    {
      return;
    }

  due = n->shown != 0 ? n->shown + notif_window(n) : 0;
  if (n->level >= NOTIF_URGENT || now >= due)
    {
      if (n->gather != NULL)
        {
          pnut_timer_cancel(n->ui->module.loop, n->gather);
          n->gather = NULL;
        }

      notif_show(n);
      return;
    }

  if (n->gather == NULL)
    {
      pnut_timer_start(n->ui->module.loop, (uint32_t)(due - now), 0,
                       notif_gathered, n, &n->gather);
    }
}

static void notif_gathered(FAR struct pnut_loop_s *loop,
                           FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct notif_s *n = arg;

  n->gather = NULL;
  notif_schedule(n);
}

static void notif_list(FAR struct notif_s *n, uint32_t after);

static void notif_relist_due(FAR struct pnut_loop_s *loop,
                             FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct notif_s *n = arg;

  n->relist = NULL;
  notif_list(n, 0);
}

/* A page read.  The one that alerted last is looked for page by page: it
 * is the newest unless quieter ones came after it.  Gone (taken back,
 * dismissed), nothing is bannered.  A read (of one page or more) that
 * fails while the line is still to be found leaves the arrivals for one
 * more read, at the next change or once the gathering delay is over; that
 * one failing too, they are dropped.  One whose line was read already
 * waits for its window whatever a read does.
 */

static void notif_listed(FAR struct pnut_notifications_client_s *client,
                         int status,
                         FAR const pnut_notifications_page_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct notif_s *n = arg;
  pb_size_t i;

  n->listing = false;
  if (n->again)
    {
      notif_list(n, 0);
      return;
    }

  if (status == PNUT_STATUS_OK && out != NULL)
    {
      for (i = 0; n->arrivals > 0 && i < out->lines_count; i++)
        {
          if (out->lines[i].id == n->alert_id)
            {
              n->alert     = out->lines[i];
              n->has_alert = true;
              strlcpy(n->app, n->alert.app, sizeof(n->app));
              break;
            }
        }

      if (n->arrivals > 0 && i == out->lines_count && out->next != 0)
        {
          notif_list(n, out->next);
          return;
        }

      n->unread = false;          /* Read whole: a failure counts afresh */
      if (n->arrivals > 0 && i == out->lines_count)
        {
          n->has_alert = false;
          n->arrivals  = 0;
          n->level     = 0;
        }
    }
  else if (n->arrivals > 0 && !n->has_alert)
    {
      if (!n->unread)
        {
          n->unread = true;
          if (n->relist == NULL)
            {
              pnut_timer_start(n->ui->module.loop, notif_window(n), 0,
                               notif_relist_due, n, &n->relist);
            }
        }
      else
        {
          pnut_log(&n->ui->module, PNUT_LOG_DEBUG,
                   "Arrivals dropped: not read: %d", status);
          n->unread   = false;
          n->arrivals = 0;
          n->level    = 0;
        }
    }

  notif_notes(n);
  ui_notes_changed(n->ui, false);
  ui_notifs_changed(n->ui);
  notif_schedule(n);
}

static void notif_list(FAR struct notif_s *n, uint32_t after)
{
  pnut_notifications_page_request_t req;
  int ret;

  if (n->listing)
    {
      n->again = true;
      return;
    }

  if (n->relist != NULL)
    {
      pnut_timer_cancel(n->ui->module.loop, n->relist);
      n->relist = NULL;
    }

  memset(&req, 0, sizeof(req));
  req.after  = after;
  n->again   = false;
  ret = pnut_notifications_list(&n->client, &req, 0, notif_listed, n);
  n->listing = ret >= 0;
  if (ret < 0)
    {
      notif_listed(&n->client, PNUT_STATUS_UNAVAILABLE, NULL, NULL, n);
    }
}

static void notif_ask(FAR struct notif_s *n);

/* The topic: an arrival counted, the lines asked for again */

static void notif_info(FAR struct pnut_notifications_info_reader_s *reader,
                       FAR const pnut_notifications_info_t *msg,
                       FAR void *arg)
{
  FAR struct notif_s *n = arg;
  bool baseline = !n->has_info || msg->version < n->info.version;
  uint32_t arrived;

  if (!baseline && msg->version == n->info.version)
    {
      return;
    }

  /* Started again: its held counts from 0, what Back left is forgotten */

  if (n->has_info && msg->version < n->info.version)
    {
      memset(n->declined, 0, sizeof(n->declined));
      n->none_left = false;
    }

  /* Arrivals: the posts that alerted since the last message (a
   * replacement too; never a dismissal, which only moves the newest), the
   * last one named: the banner's, once its line is read
   */

  if (!baseline && msg->arrived > n->info.arrived &&
      msg->arrived_level >= NOTIF_NORMAL)
    {
      arrived = msg->arrived - n->info.arrived;
      n->arrivals = arrived < (uint32_t)(UINT8_MAX - n->arrivals) ?
                    n->arrivals + arrived : UINT8_MAX;
      if (msg->arrived_level > n->level)
        {
          n->level = msg->arrived_level;
        }

      n->alert_id  = msg->arrived_id;
      n->has_alert = false;
      n->app[0]    = '\0';
    }

  n->info     = *msg;
  n->has_info = true;
  notif_list(n, 0);
  notif_ask(n);
}

/* Asking (Proto-Perm-Notif): the first app waiting that the owner did not
 * send away, asked over the top screen; never while typing, nor while an
 * Options menu is open (asked once it closes), nor over a screen of layer
 * 5, the SIM PIN or an alarm ringing, whose keys and taps are its own
 * (asked once it goes)
 */

static void notif_reask_due(FAR struct pnut_loop_s *loop,
                            FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct notif_s *n = arg;

  n->reask = NULL;
  notif_ask(n);
}

/* Asked again a moment later: the sheet closed in the middle of a change
 * of screen, or another app may be waiting
 */

static void notif_ask_later(FAR struct notif_s *n)
{
  if (n->reask == NULL)
    {
      pnut_timer_start(n->ui->module.loop, 1, 0, notif_reask_due, n,
                       &n->reask);
    }
}

static void notif_answered_done(FAR struct pnut_notifications_client_s
                                *client, int status,
                                FAR const pnut_notifications_reply_t *out,
                                FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct notif_s *n = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&n->ui->module, PNUT_LOG_WARNING, "Answer not taken: %d",
               status);
    }

  notif_ask_later(n);
}

static void notif_answered(FAR struct screen_s *s, int index)
{
  FAR struct notif_s *n = &s->ui->notif;
  pnut_notifications_answer_request_t req;

  n->sheet = false;
  memset(&req, 0, sizeof(req));
  strlcpy(req.app, n->ask_app, sizeof(req.app));
  req.answer = index == 0 ?
               PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_ALLOW :
               index == 1 ?
               PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_QUIETLY :
               PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_DENY;
  pnut_log(&n->ui->module, PNUT_LOG_INFO, "app %s answered %d",
           req.app, (int)req.answer);
  if (pnut_notifications_answer(&n->client, &req, 0, notif_answered_done,
                                n) < 0)
    {
      notif_ask_later(n);
    }
}

/* An app sent away with Back: remembered with the topic's held then */

static void notif_decline(FAR struct notif_s *n, FAR const char *app,
                          uint32_t held)
{
  FAR struct notif_declined_s *d = &n->declined[0];
  int i;

  for (i = 0; i < NOTIF_DECLINED; i++)
    {
      if (strcmp(n->declined[i].app, app) == 0)
        {
          d = &n->declined[i];
          break;
        }

      if (n->declined[i].app[0] == '\0' && d->app[0] != '\0')
        {
          d = &n->declined[i];
        }
    }

  strlcpy(d->app, app, sizeof(d->app));
  d->held = held;
}

/* Closed unanswered: by the owner's Back, not asked again until it posts
 * again; by a change of screen, asked again over the new one
 */

static void notif_sheet_closed(FAR struct screen_s *s, bool back)
{
  FAR struct notif_s *n = &s->ui->notif;

  n->sheet = false;
  if (back)
    {
      /* As of the Back: a post while it was asked counts as seen */

      notif_decline(n, n->ask_app, MAX(n->ask_held, n->info.held));
    }

  notif_ask_later(n);
}

/* "About all conversations.": a description in sentence case starts
 * lower inside the sentence
 */

static void notif_about(FAR const char *desc, FAR char *buf, size_t size)
{
  char lower[UI_TEXT_MAX];

  app_text(desc, lower, sizeof(lower));
  if (lower[0] >= 'A' && lower[0] <= 'Z' && lower[1] >= 'a' &&
      lower[1] <= 'z')
    {
      lower[0] = lower[0] - 'A' + 'a';
    }

  snprintf(buf, size, UI_T_PERM_ABOUT, lower);
}

static void notif_questions(FAR struct pnut_notifications_client_s *client,
                            int status,
                            FAR const pnut_notifications_questions_t *out,
                            FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct notif_s *n = arg;
  FAR const pnut_notification_question_t *q = NULL;
  FAR struct screen_s *s = ui_top(n->ui);
  FAR const char *items[3];
  struct manifest_s m;
  char name[UI_TEXT_MAX];
  char chan[64];
  char desc[UI_TEXT_MAX];
  char about[UI_TEXT_MAX];
  pb_size_t i;
  int j;

  n->questioning = false;
  if (status != PNUT_STATUS_OK || out == NULL || s == NULL || n->typing ||
      n->sheet || ui_options_open(n->ui) || ui_over(n->ui))
    {
      return;                     /* Once the menu, or layer 5, goes */
    }

  /* One sent away is forgotten once it waits no more, or has posted
   * since the Back (asked again); the first of the others is asked
   */

  for (j = 0; j < NOTIF_DECLINED; j++)
    {
      for (i = 0; n->declined[j].app[0] != '\0' &&
                  i < out->questions_count; i++)
        {
          if (strcmp(out->questions[i].app, n->declined[j].app) == 0)
            {
              break;
            }
        }

      if (n->declined[j].app[0] != '\0' &&
          (i == out->questions_count ||
           out->questions[i].held > n->declined[j].held))
        {
          n->declined[j].app[0] = '\0';
        }
    }

  for (i = 0; i < out->questions_count && q == NULL; i++)
    {
      for (j = 0; j < NOTIF_DECLINED; j++)
        {
          if (strcmp(out->questions[i].app, n->declined[j].app) == 0)
            {
              break;
            }
        }

      if (j == NOTIF_DECLINED)
        {
          q = &out->questions[i];
        }
    }

  /* None to ask, as things were when Questions went out; if the topic
   * moved since (an app posted again), asked again
   */

  n->none_left = q == NULL;
  if (q == NULL)
    {
      n->none_held   = n->asked_held;
      n->none_asking = n->asked_asking;
      if (n->info.held != n->asked_held ||
          n->info.asking != n->asked_asking)
        {
          notif_ask_later(n);
        }

      return;
    }

  /* "<App> wants to notify you", about its channel's kind */

  if (n->ui->config.apps != NULL &&
      manifest_load(n->ui->config.apps, q->app, &m) == 0)
    {
      app_name(m.name, name, sizeof(name));
    }
  else
    {
      app_name(q->app, name, sizeof(name));
    }

  about[0] = '\0';
  if (n->ui->config.apps != NULL &&
      manifest_channel(n->ui->config.apps, q->app, q->channel, chan,
                       sizeof(chan), desc, sizeof(desc)) == 0)
    {
      notif_about(desc[0] != '\0' ? desc : chan, about, sizeof(about));
    }

  snprintf(n->ask_title, sizeof(n->ask_title), UI_T_PERM_WANTS, name);
  snprintf(n->ask_text, sizeof(n->ask_text), "%s%s%s", about,
           about[0] != '\0' ? " " : "", UI_T_PERM_LATER);
  strlcpy(n->ask_app, q->app, sizeof(n->ask_app));
  n->ask_held = q->held;

  /* Y, U and N: never a steering letter (RFC 0037), Q being Back */

  items[0] = UI_T_ALLOW;
  items[1] = UI_T_ALLOW_QUIETLY;
  items[2] = UI_T_DONT_ALLOW;
  if (ui_options_asked(s, UI_T_PERMISSION_HEAD, n->ask_title, n->ask_text,
                       items, "yun", 3, notif_answered,
                       notif_sheet_closed) == 0)
    {
      n->sheet = true;
      pnut_log(&n->ui->module, PNUT_LOG_INFO, "app %s asked", q->app);
    }
}

static void notif_ask(FAR struct notif_s *n)
{
  pnut_notifications_questions_request_t req;

  if (!n->open || !n->has_info || n->typing || n->sheet ||
      n->questioning || ui_options_open(n->ui) || ui_over(n->ui))
    {
      return;
    }

  /* Every app waiting sent away, and none has posted since: nothing to
   * ask
   */

  if (n->info.asking == 0 ||
      (n->none_left && n->info.held == n->none_held &&
       n->info.asking == n->none_asking))
    {
      return;
    }

  memset(&req, 0, sizeof(req));
  n->asked_held   = n->info.held;
  n->asked_asking = n->info.asking;
  n->questioning  = pnut_notifications_questions(&n->client, &req, 0,
                                                 notif_questions, n) >= 0;
}

static void notif_typed(FAR struct pnut_notifications_client_s *client,
                        int status,
                        FAR const pnut_notifications_reply_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
}

static void notif_state(FAR struct pnut_notifications_client_s *client,
                        bool connected, FAR void *arg)
{
  FAR struct notif_s *n = arg;
  pnut_notifications_typing_request_t req;

  if (!connected)
    {
      n->listing = false;
      n->questioning = false;
      return;
    }

  /* Reached (again): told whether the owner types, the lines read */

  memset(&req, 0, sizeof(req));
  req.typing = n->typing;
  pnut_notifications_typing(&n->client, &req, 0, notif_typed, n);
  notif_list(n, 0);
}

/* An app's icon and name: kept, or read from its manifest once */

static FAR const struct notif_app_s *notif_app(FAR struct notif_s *n,
                                               FAR const char *app)
{
  FAR struct notif_app_s *a;
  FAR const char *glyph = NULL;
  struct manifest_s m;
  int i;

  for (i = 0; i < NOTIF_APPS_KEPT; i++)
    {
      if (n->apps[i].app[0] != '\0' && strcmp(n->apps[i].app, app) == 0)
        {
          return &n->apps[i];
        }
    }

  a = &n->apps[n->apps_next];
  n->apps_next = (n->apps_next + 1) % NOTIF_APPS_KEPT;
  memset(a, 0, sizeof(*a));
  strlcpy(a->app, app, sizeof(a->app));
  strlcpy(a->name, app, sizeof(a->name));
  if (n->ui->config.apps != NULL &&
      manifest_load(n->ui->config.apps, app, &m) == 0)
    {
      glyph = app_icon(m.icon);
      strlcpy(a->name, m.name, sizeof(a->name));
    }

  strlcpy(a->icon, glyph != NULL ? glyph : UI_ICON_ALERT, sizeof(a->icon));
  return a;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int notif_start(FAR struct notif_s *n, FAR struct ui_s *ui,
                FAR const char *service)
{
  int ret;

  memset(n, 0, sizeof(*n));
  n->ui = ui;
  ret = pnut_notifications_connect(ui->module.loop, service, notif_state, n,
                                   &n->client);
  if (ret < 0)
    {
      return ret;
    }

  n->open = true;
  ret = pnut_notifications_info_subscribe(ui->module.loop, notif_info, n,
                                          &n->reader);
  n->reading = ret >= 0;
  return OK;
}

void notif_stop(FAR struct notif_s *n)
{
  if (n->gather != NULL)
    {
      pnut_timer_cancel(n->ui->module.loop, n->gather);
      n->gather = NULL;
    }

  if (n->relist != NULL)
    {
      pnut_timer_cancel(n->ui->module.loop, n->relist);
      n->relist = NULL;
    }

  if (n->reask != NULL)
    {
      pnut_timer_cancel(n->ui->module.loop, n->reask);
      n->reask = NULL;
    }

  if (n->reading)
    {
      pnut_notifications_info_unsubscribe(&n->reader);
      n->reading = false;
    }

  if (n->open)
    {
      pnut_notifications_disconnect(&n->client);
      n->open = false;
    }
}

void notif_typing(FAR struct notif_s *n, bool typing)
{
  pnut_notifications_typing_request_t req;

  if (!n->open || n->typing == typing)
    {
      return;
    }

  n->typing = typing;
  memset(&req, 0, sizeof(req));
  req.typing = typing;
  pnut_notifications_typing(&n->client, &req, 0, notif_typed, n);
  if (!typing)
    {
      notif_schedule(n);
      notif_ask(n);
    }
}

void notif_drawn(FAR struct notif_s *n, uint64_t glass)
{
  if (n->view.banner && n->glass == 0)
    {
      n->glass = glass;
    }
}

void notif_key(FAR struct notif_s *n)
{
  if (n->view.banner && n->glass != 0 && notif_ms() >= n->glass)
    {
      n->view.banner = false;
      ui_notes_changed(n->ui, false);
    }
}

void notif_options_closed(FAR struct notif_s *n)
{
  if (n->open && !n->sheet)
    {
      notif_ask_later(n);
    }
}

void notif_seen_app(FAR struct notif_s *n, FAR const char *app)
{
  if (n->arrivals > 0 && strcmp(n->app, app) == 0)
    {
      n->arrivals = 0;
      n->level    = 0;
    }
}

FAR const char *notif_icon(FAR struct notif_s *n, FAR const char *app)
{
  return notif_app(n, app)->icon;
}

void notif_app_name(FAR struct notif_s *n, FAR const char *app,
                    FAR char *buf, size_t size)
{
  app_name(notif_app(n, app)->name, buf, size);
}
