/****************************************************************************
 * pnut-os/src/ui/host.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The system UI's service for apps (RFC 0037): the system UI starts an app
 * through Service states, the app opens this service, is named by Service
 * states' Who from its connection's task, and may show the templates its
 * manifest lists.  Up to HOST_APPS apps at once: the open one, one kept
 * warm, one being opened, one stopping.  An app the system UI did not
 * start (after its own restart, or a second task of one running) has its
 * Open answered with Stop; a program typed in a developer's shell opens as
 * it comes, under an id no app has, and is never given a place or counted
 * crashes.  An app's slot is kept until its task has exited, as Service
 * states' services topic tells, or Stop's deadline passes; the app is
 * started again only once its old task is gone, past the deadline too:
 * the topic, or Service states' Get, says its service stopped.  A tile
 * pressed meanwhile, or with no slot free, waits with the UI's Busy up.
 * Events go down Open's stream as the app's credit allows; an app that
 * leaves HOST_EVENTS of them waiting is taken off.  An app's text is never
 * logged.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pnut/log.h>
#include <pnut/msg.h>

#include "app.h"
#include "apptpl.h"
#include "host.h"
#include "text.h"
#include "ui.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void host_flush(FAR struct host_app_s *app);
static void host_next_due(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg);
static void host_stop_due(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg);
static void host_owe(FAR struct host_app_s *app);
static void host_unowe(FAR struct host_app_s *app);
static void host_got(FAR struct pnut_services_client_s *client, int status,
                     FAR const pnut_service_state_t *out,
                     FAR const pnut_error_t *err, FAR void *arg);
static void host_resume_forget(FAR struct host_s *h, FAR const char *id);
static void host_failed(FAR struct host_s *h,
                        FAR const struct host_app_s *app,
                        FAR const char *id,
                        FAR const struct manifest_s *manifest);

static uint64_t host_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* The app whose connection a request comes from, or NULL */

static FAR struct host_app_s *host_from(FAR struct host_s *h,
                                        FAR const struct pnut_request_s *req)
{
  int i;

  for (i = 0; i < HOST_APPS; i++)
    {
      FAR struct host_app_s *app = &h->slots[i];

      if (app->connected && app->stream.open &&
          req->from.conn == app->stream.to.conn &&
          req->from.gen == app->stream.to.gen)
        {
          return app;
        }
    }

  return NULL;
}

/* The app of an id, or NULL */

static FAR struct host_app_s *host_find(FAR struct host_s *h,
                                        FAR const char *id)
{
  int i;

  for (i = 0; i < HOST_APPS; i++)
    {
      if (h->slots[i].state != HOST_FREE &&
          strcmp(h->slots[i].id, id) == 0)
        {
          return &h->slots[i];
        }
    }

  return NULL;
}

/* The slot of an id in a state, not connected, or NULL */

static FAR struct host_app_s *host_unconnected(FAR struct host_s *h,
                                               FAR const char *id,
                                               uint8_t state)
{
  int i;

  for (i = 0; i < HOST_APPS; i++)
    {
      if (h->slots[i].state == state && !h->slots[i].connected &&
          strcmp(h->slots[i].id, id) == 0)
        {
          return &h->slots[i];
        }
    }

  return NULL;
}

static FAR struct host_app_s *host_free_slot(FAR struct host_s *h)
{
  int i;

  for (i = 0; i < HOST_APPS; i++)
    {
      if (h->slots[i].state == HOST_FREE)
        {
          return &h->slots[i];
        }
    }

  return NULL;
}

/* A notification opened in the app: told how it went (UI_OPENED_) */

static void host_opened(FAR struct host_app_s *app, uint8_t how)
{
  uint32_t id = app->opening;

  if (id != 0)
    {
      app->opening = 0;
      scr_notif_opened(app->host->ui, app->id, id, how);
    }
}

/* An app whose old task may still exit, or NULL */

static FAR struct host_exiting_s *host_exiting(FAR struct host_s *h,
                                               FAR const char *id)
{
  int i;

  for (i = 0; i < HOST_EXITING; i++)
    {
      if (h->exiting[i].id[0] != '\0' &&
          strcmp(h->exiting[i].id, id) == 0)
        {
          return &h->exiting[i];
        }
    }

  return NULL;
}

/* Mark an app whose old task may still exit, in place of the one marked
 * longest ago when the table is full (that app starts at once again)
 */

static void host_exiting_mark(FAR struct host_s *h, FAR const char *id)
{
  FAR struct host_exiting_s *e = host_exiting(h, id);
  int i;

  for (i = 0; e == NULL && i < HOST_EXITING; i++)
    {
      if (h->exiting[i].id[0] == '\0')
        {
          e = &h->exiting[i];
        }
    }

  if (e == NULL)
    {
      e = &h->exiting[0];
      for (i = 1; i < HOST_EXITING; i++)
        {
          if (h->exiting[i].order < e->order)
            {
              e = &h->exiting[i];
            }
        }

      pnut_log(&h->ui->module, PNUT_LOG_INFO,
               "app %s not waited for: no room", e->id);
    }

  strlcpy(e->id, id, sizeof(e->id));
  e->order = ++h->exiting_orders;

  /* Marked anew for the app waiting: Service states is asked again */

  if (strcmp(h->next.id, id) == 0)
    {
      h->getting = false;
    }
}

/* An app waiting to start tries again, from the loop: a slot is free, or
 * a task gone
 */

static void host_kick(FAR struct host_s *h)
{
  if (h->next.state != HOST_FREE && h->kick == NULL &&
      pnut_timer_start(h->loop, 0, 0, host_next_due, h, &h->kick) < 0)
    {
      h->kick = NULL;             /* The next slot freed tries again */
    }
}

/* The text an app's Editor sent up, wiped and gone: the app can no
 * longer read it
 */

static void host_text_drop(FAR struct host_app_s *app)
{
  if (app->text != NULL)
    {
      explicit_bzero(app->text, app->text_len);
      free(app->text);
    }

  app->text = NULL;
  app->text_len = 0;
  app->text_serial = 0;
}

/* The app is gone: its screen off if it was open, its slot free */

static void host_forget(FAR struct host_app_s *app)
{
  FAR struct host_s *h = app->host;
  FAR pnut_ui_event_t *queue = app->queue;
  bool open = app->state == HOST_OPEN;

  host_opened(app, UI_OPENED_FAILED);
  host_text_drop(app);
  pictures_forget(&h->pictures, app->id);

  if (app->busy != NULL)
    {
      pnut_timer_cancel(h->loop, app->busy);
    }

  if (app->due != NULL)
    {
      pnut_timer_cancel(h->loop, app->due);
    }

  if (app->owe != NULL)
    {
      pnut_timer_cancel(h->loop, app->owe);
    }

  if (app->stall != NULL)
    {
      pnut_timer_cancel(h->loop, app->stall);
    }

  if (app->connected && app->stream.open)
    {
      pnut_stream_end(&app->stream, PNUT_STATUS_UNAVAILABLE);
    }

  if (h->ui->perm_open)
    {
      perm_gone(&h->ui->perm, app);
    }

  scr_shake_gone(h->ui, app, h->shaking);
  app_opening_gone(h->ui, app);
  memset(app, 0, sizeof(*app));
  app->host  = h;
  app->queue = queue;
  if (open)
    {
      app_gone(h->ui, true);
    }

  host_kick(h);
}

/* Service states answered a Stop */

static void host_stopped(FAR struct pnut_services_client_s *client,
                         int status, FAR const pnut_services_reply_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct host_s *h = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&h->ui->module, PNUT_LOG_WARNING, "an app not stopped: %d",
               status);
    }
}

/* Service states stops an app's task */

static void host_stop_task(FAR struct host_s *h, FAR const char *id)
{
  pnut_services_name_request_t in;
  int ret;

  memset(&in, 0, sizeof(in));
  strlcpy(in.name, id, sizeof(in.name));
  ret = pnut_services_stop(&h->services, &in, 0, host_stopped, h);
  if (ret < 0)
    {
      pnut_log(&h->ui->module, PNUT_LOG_WARNING, "app %s not stopped: %d",
               id, ret);
    }
}

/* ... an app's, once for its slot */

static void host_stop_slot(FAR struct host_app_s *app)
{
  if (!app->asked)
    {
      app->asked = true;
      host_stop_task(app->host, app->id);
    }
}

/* The app is done with the UI (it left, was taken off, crashed, or never
 * opened): its screen and Busy off, its stream ended.  Its slot is kept,
 * stopping, until its task is gone, as the services topic tells, or Stop's
 * deadline passes: the same app is started again only once its task has
 * exited (NxInit's Start of a task still running starts nothing).  A
 * shell's program's (no service's), one whose task is gone, and every
 * slot without the topic, are free at once.
 */

static void host_end(FAR struct host_app_s *app)
{
  FAR struct host_s *h = app->host;
  bool open = app->state == HOST_OPEN;

  host_opened(app, UI_OPENED_FAILED);
  host_text_drop(app);
  if (app->shell || app->gone || !h->changes_open)
    {
      host_forget(app);
      return;
    }

  if (app->busy != NULL)
    {
      pnut_timer_cancel(h->loop, app->busy);
      app->busy = NULL;
    }

  if (app->owe != NULL)
    {
      pnut_timer_cancel(h->loop, app->owe);
      app->owe = NULL;
    }

  if (app->stall != NULL)
    {
      pnut_timer_cancel(h->loop, app->stall);
      app->stall = NULL;
    }

  if (app->state != HOST_STOPPING || app->due == NULL)
    {
      if (app->due != NULL)
        {
          pnut_timer_cancel(h->loop, app->due);
        }

      if (pnut_timer_start(h->loop, h->ui->config.times.stop, 0,
                           host_stop_due, app, &app->due) < 0)
        {
          app->due = NULL;
          host_forget(app);         /* No deadline: none waited for */
          return;
        }
    }

  if (app->connected && app->stream.open)
    {
      pnut_stream_end(&app->stream, PNUT_STATUS_UNAVAILABLE);
    }

  app->connected = false;
  app->count     = 0;
  app->head      = 0;
  app->wait      = HOST_WAIT_NONE;
  app->shown     = false;
  app->hidden    = false;
  app->state     = HOST_STOPPING;
  scr_shake_gone(h->ui, app, h->shaking);
  app_opening_gone(h->ui, app);
  if (open)
    {
      app_gone(h->ui, true);
    }

  if (h->ui->perm_open)
    {
      perm_gone(&h->ui->perm, app);   /* Its asks with its connection */
    }
}

/* Nothing drawn since the app was started: the UI's Busy */

static void host_busy_due(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct host_app_s *app = arg;

  app->busy = NULL;
  if (!app->drawn && app->wait == HOST_WAIT_NONE &&
      (app->state == HOST_OPENING || app->state == HOST_OPEN))
    {
      app->wait = HOST_WAIT_OPENING;
      app_opening(app->host->ui, app);
    }
}

/* An answer owed for 10 s: "<app> isn't responding", Wait or Close */

static void host_owe_hung(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct host_app_s *app = arg;

  app->owe = NULL;
  if (app->state == HOST_OPEN)
    {
      pnut_log(&app->host->ui->module, PNUT_LOG_WARNING,
               "app %s not responding", app->id);
      app->wait = HOST_WAIT_HUNG;
      app_opening_mode(app->host->ui, app);
    }
}

/* An answer owed for 3 s: "Waiting for <app>…", unless its Opening Busy
 * is up; then the 10 s
 */

static void host_owe_busy(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct host_app_s *app = arg;
  FAR struct host_s *h = app->host;
  FAR const struct ui_times_s *t = &h->ui->config.times;

  app->owe = NULL;
  if (app->state != HOST_OPEN)
    {
      return;
    }

  if (app->wait == HOST_WAIT_NONE)
    {
      app->wait = HOST_WAIT_WAITING;
      app_unseen(h->ui);
      app_opening_mode(h->ui, app);
    }

  pnut_timer_start(h->loop, t->hung > t->busy ? t->hung - t->busy : 0, 0,
                   host_owe_hung, app, &app->owe);
}

/* The open app owes an answer: the times run from the first one owed */

static void host_owe(FAR struct host_app_s *app)
{
  FAR struct host_s *h = app->host;

  if (app->owe == NULL &&
      pnut_timer_start(h->loop, h->ui->config.times.busy, 0, host_owe_busy,
                       app, &app->owe) < 0)
    {
      app->owe = NULL;            /* No timer: nothing drawn for it */
    }
}

/* Answered, or no longer open: the times stop, the Busy they drew off */

static void host_unowe(FAR struct host_app_s *app)
{
  FAR struct host_s *h = app->host;

  app->back = false;
  app->move = false;
  if (app->owe != NULL)
    {
      pnut_timer_cancel(h->loop, app->owe);
      app->owe = NULL;
    }

  if (app->wait == HOST_WAIT_WAITING || app->wait == HOST_WAIT_HUNG)
    {
      app->wait = HOST_WAIT_NONE;
      app_opening_gone(h->ui, app);
    }
}

/* Another slot of the same app, not stopping, or NULL */

static FAR struct host_app_s *host_twin(FAR struct host_app_s *app)
{
  FAR struct host_s *h = app->host;
  int i;

  for (i = 0; i < HOST_APPS; i++)
    {
      if (&h->slots[i] != app && h->slots[i].state != HOST_FREE &&
          h->slots[i].state != HOST_STOPPING &&
          strcmp(h->slots[i].id, app->id) == 0)
        {
          return &h->slots[i];
        }
    }

  return NULL;
}

/* Stop's deadline passed (RFC 0008: 3 s): Service states stops the task,
 * the app's stream ended, its slot free
 */

static void host_stop_due(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct host_app_s *app = arg;
  FAR struct host_s *h = app->host;

  app->due = NULL;
  if (app->state != HOST_STOPPING)
    {
      return;
    }

  /* Told to stop (Stop sent, or Service states asked), it did not; one
   * that left of itself, or whose connection closed, was never told
   */

  pnut_log(&h->ui->module, PNUT_LOG_WARNING, "app %s %s", app->id,
           app->told || app->asked ? "did not stop" : "still running");

  /* Service states stops the task by its name: never a shell's program,
   * nor a task of a name another slot holds alive.  Its slot is free for
   * other apps; a new start of this one waits until its task is gone (the
   * owner, 2026-11-22), unless nothing would tell (no services topic).
   */

  if (!app->shell && host_twin(app) == NULL)
    {
      host_stop_slot(app);
      if (!app->gone && h->changes_open)
        {
          host_exiting_mark(h, app->id);
        }
    }

  host_forget(app);               /* Its stream ended */
}

/* Tell a connected app to stop: its screen off, Stop sent, its deadline
 * started; its slot is free when its connection closes, it leaves, or the
 * deadline passes
 */

static void host_stop(FAR struct host_app_s *app)
{
  FAR struct host_s *h = app->host;
  pnut_ui_event_t ev;

  host_opened(app, UI_OPENED_FAILED);

  if (app->busy != NULL)
    {
      pnut_timer_cancel(h->loop, app->busy);
      app->busy = NULL;
    }

  if (app->due != NULL)
    {
      pnut_timer_cancel(h->loop, app->due);
      app->due = NULL;
    }

  host_unowe(app);
  app_opening_gone(h->ui, app);
  if (app->state == HOST_OPEN)
    {
      app_editor_out(h->ui, app);   /* What was typed, before Stop */
      app_gone(h->ui, true);
    }

  app->state = HOST_STOPPING;
  app->told  = true;
  scr_shake_gone(h->ui, app, true);
  if (pnut_timer_start(h->loop, h->ui->config.times.stop, 0, host_stop_due,
                       app, &app->due) < 0)
    {
      app->due = NULL;            /* Its connection closing frees it */
    }

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_STOP_TAG;
  host_event_to(app, &ev);
}

/* One app kept warm: the others, open longest ago first, stopped */

static void host_one_warm(FAR struct host_s *h)
{
  FAR struct host_app_s *oldest;
  int warm;
  int i;

  for (; ; )
    {
      oldest = NULL;
      warm = 0;
      for (i = 0; i < HOST_APPS; i++)
        {
          if (h->slots[i].state == HOST_WARM)
            {
              warm++;
              if (oldest == NULL || h->slots[i].order < oldest->order)
                {
                  oldest = &h->slots[i];
                }
            }
        }

      if (warm <= 1)
        {
          return;
        }

      pnut_log(&h->ui->module, PNUT_LOG_INFO, "app %s stopped: another "
               "is warm", oldest->id);
      host_stop(oldest);
    }
}

/* No Open since the app was started: stopped, its Busy off.  Its Start
 * not answered either, it could not be opened, as when that Start's call
 * times out (the owner, L55), whichever of the two comes first.
 */

static void host_open_due(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct host_app_s *app = arg;
  FAR struct host_s *h = app->host;

  app->due = NULL;
  if (app->state == HOST_OPENING && !app->connected)
    {
      pnut_log(&h->ui->module, PNUT_LOG_WARNING, "app %s did not open",
               app->id);
      if (!app->answered)
        {
          host_failed(h, app, app->id, &app->manifest);
        }

      host_stop_slot(app);
      host_end(app);
    }
}

/* Take an app off, ending its stream with a status.  One taken off (not
 * leaving) has its task stopped by Service states, by its name: never a
 * shell's program's, nor a task of a name another slot holds alive.
 */

static void host_drop(FAR struct host_app_s *app, int status)
{
  FAR struct host_s *h = app->host;

  if (app->state == HOST_FREE || !app->connected)
    {
      return;                     /* Its connection went meanwhile */
    }

  pnut_log(&h->ui->module, PNUT_LOG_INFO, "app %s %s", app->id,
           status == PNUT_STATUS_ENDED ? "left" :
           status == PNUT_STATUS_BUSY ? "taken off: events wait" :
           "taken off: an event was not sent");
  if (app->connected && app->stream.open)
    {
      pnut_stream_end(&app->stream, status);
    }

  if (status != PNUT_STATUS_ENDED && !app->shell && host_twin(app) == NULL)
    {
      host_stop_slot(app);
    }

  host_end(app);
}

static void host_retry(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct host_s *h = arg;
  int i;

  h->retry = NULL;
  for (i = 0; i < HOST_APPS; i++)
    {
      host_flush(&h->slots[i]);
    }
}

/* No event read for the times' stall while one waits: the app stopped
 * reading (RFC 0037, Failures; RFC 0004: a client that stays behind is
 * disconnected).  Its stream ended, its task stopped, its screen off.
 */

static void host_stall_due(FAR struct pnut_loop_s *loop,
                           FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct host_app_s *app = arg;

  app->stall = NULL;
  if (app->state == HOST_FREE || app->count == 0)
    {
      return;
    }

  host_drop(app, PNUT_STATUS_BUSY);
}

/* Send what waits, as credit allows */

static void host_flush(FAR struct host_app_s *app)
{
  FAR struct host_s *h = app->host;
  int ret;

  while (app->connected && app->count > 0)
    {
      ret = pnut_ui_open_push(&h->server, &app->stream,
                              &app->queue[app->head]);
      if (ret == -EAGAIN)
        {
          /* No credit: ready comes with it, or the stall's time ends */

          if (app->stall == NULL &&
              pnut_timer_start(h->loop, h->ui->config.times.stall, 0,
                               host_stall_due, app, &app->stall) < 0)
            {
              app->stall = NULL;
            }

          return;
        }

      if (ret == -EBUSY)
        {
          /* The send buffer is full, which nothing announces.  With no
           * timer left, the next credit or event tries again.
           */

          if (h->retry == NULL)
            {
              pnut_timer_start(h->loop, HOST_RETRY_MS, 0, host_retry, h,
                               &h->retry);
            }

          return;
        }

      if (ret < 0)
        {
          /* The stream is over, or the connection failed: closed has
           * been called, or the stream is unlinked, and ending it does
           * nothing; an event that does not encode ends it
           */

          host_drop(app, PNUT_STATUS_INTERNAL);
          return;
        }

      app->head = (app->head + 1) % HOST_EVENTS;
      app->count--;

      /* An event read: the stall's time starts again at the next one
       * that waits
       */

      if (app->stall != NULL)
        {
          pnut_timer_cancel(h->loop, app->stall);
          app->stall = NULL;
        }
    }
}

static void host_ready(FAR struct pnut_stream_s *stream, FAR void *arg)
{
  host_flush(arg);
}

/* An app's crash count, or NULL; made when make is set (in place of one
 * not disabled, when the table is full)
 */

static FAR struct host_crash_s *host_crash(FAR struct host_s *h,
                                           FAR const char *id, bool make)
{
  FAR struct host_crash_s *c = NULL;
  int i;

  for (i = 0; i < HOST_CRASHES; i++)
    {
      if (h->crashes[i].id[0] != '\0' && strcmp(h->crashes[i].id, id) == 0)
        {
          return &h->crashes[i];
        }
    }

  if (!make)
    {
      return NULL;
    }

  /* A free entry, else the one not disabled with the fewest crashes;
   * never a disabled one: with every one disabled, none
   */

  for (i = 0; c == NULL && i < HOST_CRASHES; i++)
    {
      if (h->crashes[i].id[0] == '\0')
        {
          c = &h->crashes[i];
        }
    }

  for (i = 0; i < HOST_CRASHES; i++)
    {
      if (h->crashes[i].count < HOST_CRASHED &&
          (c == NULL || (c->id[0] != '\0' &&
                         h->crashes[i].count < c->count)))
        {
          c = &h->crashes[i];
        }
    }

  if (c == NULL)
    {
      return NULL;
    }

  strlcpy(c->id, id, sizeof(c->id));
  c->count = 0;
  return c;
}

/* The app ended well (it left, or exited after Stop): its count anew */

static void host_crash_clear(FAR struct host_s *h, FAR const char *id)
{
  FAR struct host_crash_s *c = host_crash(h, id, false);

  if (c != NULL)
    {
      memset(c, 0, sizeof(*c));
    }
}

/* The app crashed: counted (HOST_CRASHED in a row disable it), its
 * place forgotten
 */

static void host_crashed(FAR struct host_app_s *app)
{
  FAR struct host_s *h = app->host;
  FAR struct host_crash_s *c;

  c = host_crash(h, app->id, true);
  if (c != NULL)
    {
      c->count++;
    }

  pnut_log(&h->ui->module, PNUT_LOG_WARNING, "app %s crashed (%u)%s",
           app->id, c != NULL ? c->count : 0,
           c != NULL && c->count >= HOST_CRASHED ? ": disabled" : "");
  host_resume_forget(h, app->id);
}

/* The app ended its stream, or its connection went: told to stop, it
 * ended well; otherwise it crashed (a shell's program never counts)
 */

static void host_closed(FAR struct pnut_stream_s *stream, int status,
                        FAR void *arg)
{
  FAR struct host_app_s *app = arg;
  FAR struct host_s *h = app->host;

  if (app->state == HOST_FREE || !app->connected)
    {
      return;
    }

  if (app->state == HOST_STOPPING || app->shell)
    {
      pnut_log(&h->ui->module, PNUT_LOG_INFO, "app %s gone", app->id);
      if (!app->shell)
        {
          host_crash_clear(h, app->id);
        }
    }
  else
    {
      host_crashed(app);
    }

  app->connected = false;         /* Its stream is over */
  host_end(app);
}

static void host_refuse(FAR struct host_s *h, int status, uint32_t code,
                        FAR const char *why)
{
  pnut_ui_fail(&h->server, &h->asked, status, code, why);
}

/* The open app kept warm behind: its screen off, and told so (Hidden)
 * until it is on top again (Shown).  Never the way back from it: another
 * app comes up, whose first screen takes the switch, or Home, which
 * ui_home() switches to.
 */

static void host_hide(FAR struct host_app_s *app)
{
  pnut_ui_event_t ev;
  bool told = app->hidden;        /* Covered already: told once */

  host_opened(app, UI_OPENED_FAILED);   /* Behind before it showed */
  host_unowe(app);
  app_editor_out(app->host->ui, app);   /* What was typed, before Hidden */
  app->state   = HOST_WARM;
  app->shown   = false;
  app->hidden  = true;
  app->pressed = 0;               /* Its next shake: a press after this */
  app_gone(app->host->ui, false);
  if (!told)
    {
      memset(&ev, 0, sizeof(ev));
      ev.which_kind = PNUT_UI_EVENT_HIDDEN_TAG;
      host_event_to(app, &ev);
    }

  scr_shake_gone(app->host->ui, app, true);
}

/* The owner opens an app: from Home, Menu or a notification, started or
 * brought back.  What they closed with Back when it was last open may be
 * asked again (perm.c).
 */

static void host_visit(FAR struct host_s *h, FAR const char *id)
{
  if (h->ui->perm_open)
    {
      perm_opened(&h->ui->perm, id);
    }

  if (h->ui->notif_open)
    {
      notif_opened(&h->ui->notif);
    }
}

/* The app becomes the open one: the one open before is kept warm, its
 * screen off
 */

static void host_bring(FAR struct host_app_s *app)
{
  FAR struct host_s *h = app->host;
  int i;

  for (i = 0; i < HOST_APPS; i++)
    {
      if (&h->slots[i] != app && h->slots[i].state == HOST_OPEN)
        {
          host_hide(&h->slots[i]);
        }
    }

  app->state = HOST_OPEN;
  app->order = ++h->orders;
  app->switching = true;          /* Its first screen: a full refresh */
  host_one_warm(h);
}

/* An app's kept resume token, or NULL */

static FAR struct host_resume_s *host_resume_find(FAR struct host_s *h,
                                                 FAR const char *id)
{
  int i;

  for (i = 0; i < HOST_RESUMES; i++)
    {
      if (h->resumes[i].id[0] != '\0' && strcmp(h->resumes[i].id, id) == 0)
        {
          return &h->resumes[i];
        }
    }

  return NULL;
}

/* An app is done (it left, was closed, or failed): its token forgotten */

static void host_resume_forget(FAR struct host_s *h, FAR const char *id)
{
  FAR struct host_resume_s *r = host_resume_find(h, id);

  if (r != NULL)
    {
      memset(r, 0, sizeof(*r));
    }
}

/* Keep an app's token, in place of the one given longest ago when the
 * table is full
 */

static void host_resume_keep(FAR struct host_s *h, FAR const char *id,
                             FAR const uint8_t *token, uint16_t len)
{
  FAR struct host_resume_s *r = host_resume_find(h, id);
  int i;

  for (i = 0; r == NULL && i < HOST_RESUMES; i++)
    {
      if (h->resumes[i].id[0] == '\0')
        {
          r = &h->resumes[i];
        }
    }

  if (r == NULL)
    {
      r = &h->resumes[0];
      for (i = 1; i < HOST_RESUMES; i++)
        {
          if (h->resumes[i].order < r->order)
            {
              r = &h->resumes[i];
            }
        }
    }

  if (len > sizeof(r->token))
    {
      len = sizeof(r->token);     /* Decoded to that size; kept so */
    }

  strlcpy(r->id, id, sizeof(r->id));
  r->order = ++h->resume_orders;
  r->len = len;
  memcpy(r->token, token, len);
}

static void host_welcome(FAR struct host_app_s *app)
{
  FAR struct host_resume_s *r;
  pnut_ui_event_t ev;

  host_welcome_fill(&ev);

  /* The view its tile named, kept for this Welcome only; a notification
   * names its own place
   */

  if (app->notified.notification == 0)
    {
      strlcpy(ev.kind.welcome.view, app->view,
              sizeof(ev.kind.welcome.view));
    }

  app->view[0] = '\0';

  /* Started for one of its notifications: its action, and the data */

  if (app->notified.notification != 0)
    {
      ev.kind.welcome.reason = PNUT_UI_WELCOME_REASON_NOTIFIED;
      ev.kind.welcome.notification = app->notified.notification;
      strlcpy(ev.kind.welcome.action, app->notified.action,
              sizeof(ev.kind.welcome.action));
      ev.kind.welcome.action_data.size = app->notified.len;
      memcpy(ev.kind.welcome.action_data.bytes, app->notified.data,
             app->notified.len);
      memset(&app->notified, 0, sizeof(app->notified));
      host_event_to(app, &ev);
      return;
    }

  /* Started again after it was stopped behind: its token, kept until it
   * gives another or clears it, leaves of itself, or crashes
   */

  r = app->shell ? NULL : host_resume_find(app->host, app->id);
  if (r != NULL)
    {
      ev.kind.welcome.reason = PNUT_UI_WELCOME_REASON_RESUMED;
      ev.kind.welcome.token.size = r->len;
      memcpy(ev.kind.welcome.token.bytes, r->token, r->len);
    }

  host_event_to(app, &ev);
}

/* Accept the Open asked into an app's slot: its stream open */

static int host_accept(FAR struct host_app_s *app)
{
  FAR struct host_s *h = app->host;
  int ret;

  ret = pnut_ui_open_accept(&h->server, &h->asked, &app->stream,
                            host_ready, host_closed, app);
  if (ret < 0)
    {
      return ret;                 /* It went meanwhile */
    }

  app->connected = true;
  return 0;
}

/* Who answered: the app is named, or refused */

static void host_who(FAR struct pnut_services_client_s *client, int status,
                     FAR const pnut_services_who_reply_t *out,
                     FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct host_s *h = arg;
  FAR struct host_app_s *app;
  struct manifest_s manifest;
  char id[MANIFEST_ID_MAX + 1];
  bool shell = false;
  int ret;

  if (!h->asking)
    {
      return;
    }

  h->asking = false;
  if (status == PNUT_STATUS_NOTFOUND)
    {
      host_refuse(h, PNUT_STATUS_DENIED, PNUT_UI_ERROR_CODE_NOT_AN_APP,
                  "not an app");
      return;
    }

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      host_refuse(h, PNUT_STATUS_UNAVAILABLE, PNUT_UI_ERROR_CODE_NONE,
                  "who it is cannot be told");
      return;
    }

  if (out->name[0] != '\0')
    {
      /* A service's: its name is the app's id, and it has a manifest.  A
       * system service ("ui", "telephony") has neither a reverse-DNS name
       * nor a manifest, and is refused.
       */

      strlcpy(id, out->name, sizeof(id));
      ret = manifest_load(h->apps, id, &manifest);
      if (ret == -ENOENT || ret == -EINVAL)
        {
          host_refuse(h, PNUT_STATUS_DENIED, PNUT_UI_ERROR_CODE_NOT_AN_APP,
                      "not an app");
          return;
        }
      else if (ret < 0)
        {
          host_refuse(h, PNUT_STATUS_UNAVAILABLE, PNUT_UI_ERROR_CODE_NONE,
                      "its manifest cannot be read");
          return;
        }
    }
  else if (out->shell)
    {
      /* Typed in a developer's shell: under the id it gives, with every
       * template; never an app's id, one with a manifest (the owner,
       * 2026-11-22), so that it touches no app's place or crashes
       */

      if (!manifest_good_id(h->claimed))
        {
          host_refuse(h, PNUT_STATUS_INVALID, PNUT_UI_ERROR_CODE_BAD_ID,
                      "not an app's id");
          return;
        }

      strlcpy(id, h->claimed, sizeof(id));
      shell = true;
      ret = manifest_load(h->apps, id, &manifest);
      if (ret == 0 || ret == -EINVAL)
        {
          host_refuse(h, PNUT_STATUS_DENIED, PNUT_UI_ERROR_CODE_BAD_ID,
                      "an app's id");
          return;
        }
      else if (ret != -ENOENT)
        {
          host_refuse(h, PNUT_STATUS_UNAVAILABLE, PNUT_UI_ERROR_CODE_NONE,
                      "its manifest cannot be read");
          return;
        }

      manifest_any(&manifest);
    }
  else
    {
      host_refuse(h, PNUT_STATUS_DENIED, PNUT_UI_ERROR_CODE_NOT_AN_APP,
                  "not an app");
      return;
    }

  /* A native app the system UI started is opening; any other task of a
   * native app is told to stop (RFC 0037: after the system UI's own
   * restart, an app's Open is answered with Stop), in the slot of a task
   * cancelled before it opened if it is that one, never in its place; a
   * shell's program opens as it comes
   */

  if (!shell)
    {
      app = host_unconnected(h, id, HOST_OPENING);
      if (app == NULL)
        {
          app = host_unconnected(h, id, HOST_STOPPING);
          if (app == NULL)
            {
              app = host_free_slot(h);
            }

          if (app == NULL || host_accept(app) < 0)
            {
              host_refuse(h, PNUT_STATUS_BUSY,
                          PNUT_UI_ERROR_CODE_ANOTHER_APP,
                          "no room for another app");
              return;
            }

          strlcpy(app->id, id, sizeof(app->id));
          pnut_log(&h->ui->module, PNUT_LOG_INFO,
                   "app %s not started here: told to stop", id);
          host_stop(app);
          return;
        }
    }
  else
    {
      app = host_find(h, id) != NULL ? NULL : host_free_slot(h);
      if (app == NULL)
        {
          host_refuse(h, PNUT_STATUS_BUSY, PNUT_UI_ERROR_CODE_ANOTHER_APP,
                      "another app is open");
          return;
        }
    }

  if (host_accept(app) < 0)
    {
      if (!shell)
        {
          host_stop_slot(app);
          host_end(app);
        }

      return;
    }

  if (app->due != NULL)
    {
      pnut_timer_cancel(h->loop, app->due);
      app->due = NULL;
    }

  strlcpy(app->id, id, sizeof(app->id));
  app->manifest = manifest;
  app->shell = shell;
  host_bring(app);
  pnut_log(&h->ui->module, PNUT_LOG_INFO, "app %s opened%s", app->id,
           shell ? " from the developer's shell" : "");
  host_welcome(app);
}

static void host_open_app(FAR struct pnut_ui_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_ui_open_request_t *in,
                          FAR void *arg)
{
  FAR struct host_s *h = arg;
  pnut_services_who_request_t who;
  int ret;

  /* One Open named at a time (Who answers within its time) */

  if (h->asking)
    {
      pnut_ui_fail(server, req, PNUT_STATUS_BUSY,
                   PNUT_UI_ERROR_CODE_ANOTHER_APP, "an app is opening");
      return;
    }

  h->asked = *req;
  strlcpy(h->claimed, in->app, sizeof(h->claimed));
  h->asking = true;

  memset(&who, 0, sizeof(who));
  who.pid = req->pid;
  ret = pnut_services_who(&h->services, &who, h->ui->config.times.who,
                          host_who, h);
  if (ret < 0)
    {
      h->asking = false;
      pnut_ui_fail(server, req, PNUT_STATUS_UNAVAILABLE,
                   PNUT_UI_ERROR_CODE_NONE, "who it is cannot be told");
    }
}

/* The template a Show names, or UI_TEMPLATE_NONE */

static int host_template(FAR const pnut_ui_show_request_t *in)
{
  switch (in->which_content)
    {
      case PNUT_UI_SHOW_REQUEST_LIST_TAG:
        return PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST;

      case PNUT_UI_SHOW_REQUEST_DETAIL_TAG:
        return PNUT_UI_TEMPLATE_UI_TEMPLATE_DETAIL;

      case PNUT_UI_SHOW_REQUEST_CONFIRM_TAG:
        return PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM;

      case PNUT_UI_SHOW_REQUEST_EMPTY_TAG:
        return PNUT_UI_TEMPLATE_UI_TEMPLATE_EMPTY;

      case PNUT_UI_SHOW_REQUEST_BUSY_TAG:
        return PNUT_UI_TEMPLATE_UI_TEMPLATE_BUSY;

      case PNUT_UI_SHOW_REQUEST_CONVERSATION_TAG:
        return PNUT_UI_TEMPLATE_UI_TEMPLATE_CONVERSATION;

      case PNUT_UI_SHOW_REQUEST_FORM_TAG:
        return PNUT_UI_TEMPLATE_UI_TEMPLATE_FORM;

      case PNUT_UI_SHOW_REQUEST_CHOICE_TAG:
        return PNUT_UI_TEMPLATE_UI_TEMPLATE_CHOICE;

      case PNUT_UI_SHOW_REQUEST_DATE_TAG:
        return PNUT_UI_TEMPLATE_UI_TEMPLATE_DATE;

      case PNUT_UI_SHOW_REQUEST_TIME_TAG:
        return PNUT_UI_TEMPLATE_UI_TEMPLATE_TIME;

      case PNUT_UI_SHOW_REQUEST_NUMBER_TAG:
        return PNUT_UI_TEMPLATE_UI_TEMPLATE_NUMBER;

      case PNUT_UI_SHOW_REQUEST_EDITOR_TAG:
        return PNUT_UI_TEMPLATE_UI_TEMPLATE_EDITOR;
      case PNUT_UI_SHOW_REQUEST_READOUT_TAG:
        return PNUT_UI_TEMPLATE_UI_TEMPLATE_READOUT;
      case PNUT_UI_SHOW_REQUEST_MONTH_TAG:
        return PNUT_UI_TEMPLATE_UI_TEMPLATE_MONTH;
      case PNUT_UI_SHOW_REQUEST_GRID_TAG:
        return PNUT_UI_TEMPLATE_UI_TEMPLATE_GRID;
      case PNUT_UI_SHOW_REQUEST_BOARD_TAG:
        return PNUT_UI_TEMPLATE_UI_TEMPLATE_BOARD;

      default:
        return PNUT_UI_TEMPLATE_UI_TEMPLATE_NONE;
    }
}

/* Answer a request from the app with its method's reply: OK, or invalid
 * for -EINVAL
 */

typedef CODE int (*host_reply_t)(FAR struct pnut_ui_server_s *server,
                                 FAR const struct pnut_request_s *req,
                                 int status, FAR const pnut_ui_reply_t *out);

static void host_answer(FAR struct pnut_ui_server_s *server,
                        FAR const struct pnut_request_s *req,
                        host_reply_t reply, int ret)
{
  pnut_ui_reply_t out;

  if (ret == -EINVAL)
    {
      pnut_ui_fail(server, req, PNUT_STATUS_INVALID,
                   PNUT_UI_ERROR_CODE_MALFORMED, "does not hold together");
    }
  else if (ret < 0)
    {
      pnut_ui_fail(server, req, PNUT_STATUS_INTERNAL,
                   PNUT_UI_ERROR_CODE_NONE, "not drawn");
    }
  else
    {
      memset(&out, 0, sizeof(out));
      reply(server, req, PNUT_STATUS_OK, &out);
    }
}

/* How an app's change is drawn on e-paper (RFC 0037): an answer owed (to
 * a key, Shown, its first screen) at once, so a late one costs one more
 * redraw, not a gathering; otherwise as it asks: at once, quietly, or
 * gathered.  In a key's window it joins that redraw (redraw.c).
 */

static void host_draw_begin(FAR struct host_app_s *app, bool now, bool quiet)
{
  FAR struct ui_s *ui = app->host->ui;
  int how;

  how = app->owe != NULL || app->wait != HOST_WAIT_NONE || now ?
        REDRAW_APP_NOW : quiet ? REDRAW_APP_QUIET : REDRAW_APP_GATHER;
  display_app(&ui->display, how, ui->config.times.gather,
              ui->config.times.spacing);
}

static void host_draw_end(FAR struct host_app_s *app)
{
  display_app_end(&app->host->ui->display);
}

/* The open app's, a request that draws; another's is refused */

static FAR struct host_app_s *
host_open_from(FAR struct pnut_ui_server_s *server,
               FAR const struct pnut_request_s *req, FAR struct host_s *h)
{
  FAR struct host_app_s *app = host_from(h, req);

  if (app == NULL || app->state != HOST_OPEN)
    {
      pnut_ui_fail(server, req, PNUT_STATUS_DENIED,
                   PNUT_UI_ERROR_CODE_NOT_OPEN, "not the open app");
      return NULL;
    }

  return app;
}

/* Whether the open app may draw a Board with these pictures: none, or a
 * set its manifest lists; if not, it is refused.  The set itself is read
 * once the board is found to hold together, by the template.
 */

static bool host_pictured(FAR struct pnut_ui_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const struct host_app_s *app,
                          FAR const pnut_ui_board_t *board)
{
  FAR struct host_s *h = app->host;

  if (board->pictures[0] != '\0' &&
      pictures_listed(&h->pictures, h->apps, app->id,
                      board->pictures) == -ENOENT)
    {
      pnut_ui_fail(server, req, PNUT_STATUS_DENIED,
                   PNUT_UI_ERROR_CODE_NOT_LISTED,
                   "pictures its manifest does not list");
      return false;
    }

  return true;
}

static void host_show(FAR struct pnut_ui_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_ui_show_request_t *in, FAR void *arg)
{
  FAR struct host_s *h = arg;
  FAR struct host_app_s *app = host_open_from(server, req, h);
  int tmpl;
  int ret;

  if (app == NULL)
    {
      return;
    }

  /* A Show refused here answers nothing owed: the app may send another,
   * in an older template
   */

  tmpl = host_template(in);
  if (tmpl == PNUT_UI_TEMPLATE_UI_TEMPLATE_NONE)
    {
      pnut_ui_fail(server, req, PNUT_STATUS_INVALID,
                   PNUT_UI_ERROR_CODE_UNKNOWN_TEMPLATE, "no template");
      return;
    }

  if (!manifest_allows(&app->manifest, tmpl))
    {
      pnut_ui_fail(server, req, PNUT_STATUS_DENIED,
                   PNUT_UI_ERROR_CODE_NOT_LISTED,
                   "a template its manifest does not list");
      return;
    }

  if (in->which_content == PNUT_UI_SHOW_REQUEST_BOARD_TAG &&
      !host_pictured(server, req, app, &in->content.board))
    {
      return;
    }

  /* Only a Show drawn answers what is owed: one refused leaves the times
   * running.  A page its new list asks, and the next square of a Board
   * shown again, are owed afresh (the owner, L56).
   * An Editor's text comes after its Show: the screen is drawn once all of
   * it came, as the Show would have been, never its empty frame alone.
   */

  if (!in->sheet && in->which_content == PNUT_UI_SHOW_REQUEST_EDITOR_TAG &&
      in->content.editor.size > 0)
    {
      app->text_now = app->owe != NULL || app->wait != HOST_WAIT_NONE ||
                      in->now;
      display_app(&h->ui->display, REDRAW_APP_QUIET,
                  h->ui->config.times.gather, h->ui->config.times.spacing);
    }
  else
    {
      host_draw_begin(app, in->now, in->quiet);
    }

  app->afresh = false;
  ret = app_show(h->ui, in);
  if (ret == 0)
    {
      host_unowe(app);            /* Answered */
      if (app->afresh && app->state == HOST_OPEN)
        {
          host_owe(app);
        }
    }

  host_draw_end(app);
  if (ret == 0 && !in->sheet)
    {
      if (app->switching)
        {
          display_switch(&h->ui->display);  /* Switching apps */
          app->switching = false;
        }

      app->drawn = true;
      app->shown = true;
      app->wait  = HOST_WAIT_NONE;  /* Its Busy replaced */
      if (app->busy != NULL)
        {
          pnut_timer_cancel(h->loop, app->busy);
          app->busy = NULL;
        }

      host_opened(app, UI_OPENED_SHOWN);

      /* Its screen up: a permission it asked is asked now, and
       * notifications', if the owner sent that away before they opened it
       */

      ui_ask_waiting(h->ui);
    }

  host_answer(server, req, pnut_ui_show_reply, ret);
}

static void host_update(FAR struct pnut_ui_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_ui_update_request_t *in,
                        FAR void *arg)
{
  FAR struct host_s *h = arg;
  FAR struct host_app_s *app = host_open_from(server, req, h);
  int ret;

  if (app != NULL &&
      (in->which_change != PNUT_UI_UPDATE_REQUEST_BOARD_TAG ||
       host_pictured(server, req, app, &in->change.board)))
    {
      host_draw_begin(app, in->now, in->quiet);
      ret = app_update(h->ui, in);
      host_draw_end(app);
      host_answer(server, req, pnut_ui_update_reply, ret);
    }
}

static void host_rows(FAR struct pnut_ui_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_ui_rows_request_t *in, FAR void *arg)
{
  FAR struct host_s *h = arg;
  FAR struct host_app_s *app = host_open_from(server, req, h);
  int ret;

  if (app != NULL)
    {
      /* Only a page taken answers the page owed (the owner, 2026-11-22,
       * as for Show): one dropped leaves the times running.  The next
       * page the list then asks is owed afresh (L56).
       */

      host_draw_begin(app, false, false);
      app->afresh = false;
      ret = app_rows(h->ui, in);
      if (ret > 0)
        {
          host_unowe(app);        /* Answered */
          if (app->afresh && app->state == HOST_OPEN)
            {
              host_owe(app);
            }
        }

      host_draw_end(app);
      host_answer(server, req, pnut_ui_rows_reply, ret);
    }
}

static void host_bubbles(FAR struct pnut_ui_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_ui_bubbles_request_t *in,
                         FAR void *arg)
{
  FAR struct host_s *h = arg;
  FAR struct host_app_s *app = host_open_from(server, req, h);
  int ret;

  if (app != NULL)
    {
      host_draw_begin(app, false, false);
      host_unowe(app);            /* Answered */
      ret = app_bubbles(h->ui, in);
      host_draw_end(app);
      host_answer(server, req, pnut_ui_bubbles_reply, ret);
    }
}

/* Any app connected may leave: the open one's screen goes with it */

static void host_leave(FAR struct pnut_ui_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_ui_leave_request_t *in,
                       FAR void *arg)
{
  FAR struct host_s *h = arg;
  FAR struct host_app_s *app = host_from(h, req);

  if (app == NULL)
    {
      pnut_ui_fail(server, req, PNUT_STATUS_DENIED,
                   PNUT_UI_ERROR_CODE_NOT_OPEN, "not an app's");
      return;
    }

  /* Leaving of itself, the app is done; told to stop, it will be back.  A
   * shell's program has neither a place kept nor crashes counted.
   */

  if (!app->shell)
    {
      if (app->state != HOST_STOPPING)
        {
          host_resume_forget(h, app->id);
        }

      host_crash_clear(h, app->id);
    }

  host_drop(app, PNUT_STATUS_ENDED);
  host_answer(server, req, pnut_ui_leave_reply, 0);
}

/* The app's place: kept, or forgotten when empty; from any app connected,
 * one told to stop too (Stop is when it saves), unless the owner closed
 * it.  A shell's program's is answered, never kept.
 */

static void host_resume(FAR struct pnut_ui_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_ui_resume_request_t *in,
                        FAR void *arg)
{
  FAR struct host_s *h = arg;
  FAR struct host_app_s *app = host_from(h, req);

  if (app == NULL)
    {
      pnut_ui_fail(server, req, PNUT_STATUS_DENIED,
                   PNUT_UI_ERROR_CODE_NOT_OPEN, "not an app's");
      return;
    }

  if (app->closed || app->shell)
    {
      host_answer(server, req, pnut_ui_resume_reply, 0);
      return;                     /* Done with: nothing to come back to */
    }

  if (in->token.size == 0)
    {
      host_resume_forget(h, app->id);
    }
  else
    {
      host_resume_keep(h, app->id, in->token.bytes, in->token.size);
    }

  host_answer(server, req, pnut_ui_resume_reply, 0);
}

/* A chunk of the open app's Editor's text, on its way down */

static void host_text(FAR struct pnut_ui_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_ui_text_request_t *in, FAR void *arg)
{
  FAR struct host_s *h = arg;
  FAR struct host_app_s *app = host_open_from(server, req, h);
  int ret;

  if (app != NULL)
    {
      host_draw_begin(app, app->text_now, false);   /* As its Show */
      ret = app_text_chunk(h->ui, in);
      host_draw_end(app);
      host_answer(server, req, pnut_ui_text_reply, ret);
    }
}

/* A chunk of the text an app's Editor sent up: for any app connected,
 * one hidden or told to stop too, from its own text alone
 */

static void host_read_text(FAR struct pnut_ui_server_s *server,
                           FAR const struct pnut_request_s *req,
                           FAR const pnut_ui_read_text_request_t *in,
                           FAR void *arg)
{
  FAR struct host_s *h = arg;
  FAR struct host_app_s *app = host_from(h, req);
  FAR pnut_ui_text_chunk_t *out = &h->chunk;
  uint32_t n;

  if (app == NULL)
    {
      pnut_ui_fail(server, req, PNUT_STATUS_DENIED,
                   PNUT_UI_ERROR_CODE_NOT_OPEN, "not an app's");
      return;
    }

  if (app->text_serial == 0 || in->serial != app->text_serial)
    {
      pnut_ui_fail(server, req, PNUT_STATUS_NOTFOUND,
                   PNUT_UI_ERROR_CODE_NONE, "not the text kept");
      return;
    }

  if (in->offset > app->text_len)
    {
      pnut_ui_fail(server, req, PNUT_STATUS_INVALID,
                   PNUT_UI_ERROR_CODE_MALFORMED, "past the text");
      return;
    }

  n = app->text_len - in->offset;
  n = n < sizeof(out->text.bytes) ? n : sizeof(out->text.bytes);
  memset(out, 0, sizeof(*out));
  out->size = app->text_len;
  out->text.size = n;
  memcpy(out->text.bytes, app->text + in->offset, n);
  pnut_ui_read_text_reply(server, req, PNUT_STATUS_OK, out);
  explicit_bzero(out->text.bytes, n);
}

/* A permission its manifest names (perm.c): the answer kept, or ASK and
 * the sheet to come over its screen, the open app's only, and not again
 * in the visit in which the owner sent it away
 */

static void host_ask(FAR struct pnut_ui_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_ui_ask_request_t *in, FAR void *arg)
{
  FAR struct host_s *h = arg;
  FAR struct host_app_s *app = host_from(h, req);
  pnut_ui_ask_reply_t out;
  int ret;

  if (app == NULL || !h->ui->perm_open)
    {
      pnut_ui_fail(server, req, PNUT_STATUS_DENIED,
                   PNUT_UI_ERROR_CODE_NOT_OPEN, "not an app's");
      return;
    }

  if (in->kind != PERM_INTERNET && in->kind != PERM_LOCATION)
    {
      pnut_ui_fail(server, req, PNUT_STATUS_INVALID,
                   PNUT_UI_ERROR_CODE_MALFORMED, "no such permission");
      return;
    }

  ret = app->shell ? -ENOENT :
                     perm_ask(&h->ui->perm, app, in->kind, &out);
  if (ret == -ENOMEM)
    {
      pnut_ui_fail(server, req, PNUT_STATUS_UNAVAILABLE,
                   PNUT_UI_ERROR_CODE_NONE, NULL);
      return;
    }

  if (ret < 0)
    {
      pnut_ui_fail(server, req, PNUT_STATUS_DENIED,
                   PNUT_UI_ERROR_CODE_NOT_LISTED,
                   "a permission its manifest does not name");
      return;
    }

  pnut_ui_ask_reply(server, req, PNUT_STATUS_OK, &out);
}

/* The shake an app asked for (scr_shake.c): its screen comes, or how it
 * ended.  The first is Shake's answer; the end after the screen came is
 * Shaken.  Over, it used up the press that brought it, and any the app was
 * told of meanwhile (while Motion was asked).
 */

static void host_shaken(FAR struct ui_s *ui, FAR void *arg, bool coming,
                        uint8_t end)
{
  FAR struct host_app_s *app = arg;
  FAR struct host_s *h = app->host;
  pnut_ui_shake_reply_t out;
  pnut_ui_event_t ev;

  pnut_log(&ui->module, PNUT_LOG_INFO, "app %s: the shake %s", app->id,
           coming ? "asked of the owner" :
           end == PNUT_UI_SHAKE_END_UI_SHAKE_DONE ? "done" :
           end == PNUT_UI_SHAKE_END_UI_SHAKE_SKIPPED ? "skipped" :
           end == PNUT_UI_SHAKE_END_UI_SHAKE_NOT_SHOWN ? "not shown" :
                                                         "cancelled");

  /* The system's screen comes: the app answered what it owed, and Shown is
   * owed anew once the screen went
   */

  if (coming)
    {
      host_unowe(app);
    }
  else
    {
      app->pressed = 0;
    }

  if (h->shaking)
    {
      h->shaking = false;
      memset(&out, 0, sizeof(out));
      out.coming = coming;
      out.end    = coming ? 0 : end;
      pnut_ui_shake_reply(&h->server, &h->shake, PNUT_STATUS_OK, &out);
      return;
    }

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_SHAKEN_TAG;
  ev.kind.shaken.end = end;
  host_event_to(app, &ev);
}

/* The open app asks that the owner shake the phone for a new key: only on a
 * person's own key or tap, as it may send only then (RFC 0037), and soon
 * after it; one press, one shake.  What the app is told is host_event_to()'s
 * to mark.  While there is a shake another is BUSY, whenever its press was.
 */

static void host_shake(FAR struct pnut_ui_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_ui_shake_request_t *in, FAR void *arg)
{
  FAR struct host_s *h = arg;
  FAR struct host_app_s *app = host_open_from(server, req, h);
  FAR const char *why;
  uint64_t until;
  int ret;

  if (app == NULL)
    {
      return;
    }

  if (!scr_shake_known(in->key))
    {
      pnut_ui_fail(server, req, PNUT_STATUS_INVALID,
                   PNUT_UI_ERROR_CODE_MALFORMED, "no such key");
      return;
    }

  until = app->pressed + (h->ui->config.times.press != 0 ?
                          h->ui->config.times.press : UI_TIME_PRESS);
  if (h->ui->shake.state == UI_SHAKE_NONE &&
      (app->pressed == 0 || host_ms() > until))
    {
      why = app->pressed == 0 ? "not by hand" : "a press too long ago";
      pnut_log(&h->ui->module, PNUT_LOG_INFO,
               "app %s: a shake refused: %s", app->id, why);
      pnut_ui_fail(server, req, PNUT_STATUS_DENIED,
                   PNUT_UI_ERROR_CODE_NOT_BY_HAND, why);
      return;
    }

  ret = scr_shake(h->ui, in->key, 0, until, host_shaken, app);
  if (ret < 0)
    {
      pnut_ui_fail(server, req, ret == -EBUSY ? PNUT_STATUS_BUSY :
                                                PNUT_STATUS_INTERNAL,
                   PNUT_UI_ERROR_CODE_NONE,
                   ret == -EBUSY ? "a shake already" : "not asked");
      return;
    }

  h->shake   = *req;
  h->shaking = true;
}

static const struct pnut_ui_handlers_s g_host_handlers =
{
  .ask     = host_ask,
  .open    = host_open_app,
  .show    = host_show,
  .update  = host_update,
  .rows    = host_rows,
  .leave   = host_leave,
  .resume  = host_resume,
  .bubbles = host_bubbles,
  .text    = host_text,
  .read_text = host_read_text,
  .shake   = host_shake
};

/* A tile's start failed: "Couldn't open <app>" in place of its Busy (the
 * owner, L52), with its manifest's name, or its id.  An app opened for a
 * notification has it said by the centre's line instead (D3, R14), its
 * Busy simply gone.
 */

static void host_failed(FAR struct host_s *h,
                        FAR const struct host_app_s *app,
                        FAR const char *id,
                        FAR const struct manifest_s *manifest)
{
  char name[UI_TEXT_MAX];

  if (app != NULL && app->opening != 0)
    {
      return;                     /* The centre says it */
    }

  app_failed(h->ui, app, app_icon(manifest->icon),
             app_name(id, manifest->name, name, sizeof(name)));
}

/* Service states answered a Start, which may be late (it answers when
 * NxInit does), for the app it started, found by its Start's number.  A
 * failure, if the app is still opening and not connected, says it could
 * not be opened.  Not answered by the Open's deadline, its task may run,
 * never to open: it is stopped as at that deadline, its slot kept until
 * the task is gone (the owner, L55).  Any other failure (refused, or the
 * call lost with the connection) frees its slot at once: no task is known
 * to run.
 */

static void host_started(FAR struct pnut_services_client_s *client,
                         int status, FAR const pnut_services_reply_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct host_s *h = (FAR struct host_s *)
    ((FAR char *)client - offsetof(struct host_s, services));
  uint32_t start = (uint32_t)(uintptr_t)arg;
  FAR struct host_app_s *app;
  int i;

  if (status == PNUT_STATUS_OK)
    {
      for (i = 0; i < HOST_APPS; i++)
        {
          if (h->slots[i].start == start &&
              h->slots[i].state != HOST_FREE)
            {
              h->slots[i].answered = true;
            }
        }

      return;
    }

  for (i = 0; i < HOST_APPS; i++)
    {
      app = &h->slots[i];
      if (app->start == start && app->state == HOST_OPENING &&
          !app->connected)
        {
          pnut_log(&h->ui->module, PNUT_LOG_WARNING,
                   "app %s not started: %d", app->id, status);
          host_failed(h, app, app->id, &app->manifest);
          if (status == PNUT_STATUS_TIMEOUT)
            {
              host_stop_slot(app);
              host_end(app);
            }
          else
            {
              host_forget(app);
            }

          return;
        }
    }
}

/* Start an app in a free slot: Service states' Start, the UI's Busy at
 * the times' opening unless it is up already, the Open's deadline.  The
 * Start waits as long as the Open (the owner, L53): Service states answers
 * when NxInit does, and an answer given up on would forget the slot of an
 * app still to open.  Started for a notification (notified not NULL), its
 * Welcome carries the action.
 */

static int host_launch(FAR struct host_app_s *app, FAR const char *id,
                       FAR const struct manifest_s *manifest,
                       FAR const struct host_notified_s *notified,
                       FAR const char *view)
{
  FAR struct host_s *h = app->host;
  pnut_services_name_request_t in;
  int ret = 0;

  app->state    = HOST_OPENING;
  app->manifest = *manifest;
  app->start    = ++h->starts;
  app->answered = false;
  strlcpy(app->id, id, sizeof(app->id));
  strlcpy(app->view, view != NULL ? view : "", sizeof(app->view));
  memset(&app->notified, 0, sizeof(app->notified));
  if (notified != NULL)
    {
      app->notified = *notified;
    }

  memset(&in, 0, sizeof(in));
  strlcpy(in.name, id, sizeof(in.name));
  ret = pnut_services_start(&h->services, &in, h->ui->config.times.open,
                            host_started, (FAR void *)(uintptr_t)app->start);
  if (ret >= 0 && app->wait == HOST_WAIT_NONE)
    {
      ret = pnut_timer_start(h->loop, h->ui->config.times.opening, 0,
                             host_busy_due, app, &app->busy);
    }

  if (ret >= 0)
    {
      ret = pnut_timer_start(h->loop, h->ui->config.times.open, 0,
                             host_open_due, app, &app->due);
    }

  if (ret < 0)
    {
      pnut_log(&h->ui->module, PNUT_LOG_WARNING, "app %s not started: %d",
               id, ret);
      host_stop_task(h, id);
      host_forget(app);
      return ret;
    }

  pnut_log(&h->ui->module, PNUT_LOG_INFO, "app %s starting", id);
  return 0;
}

/* No app waiting to start: the next wait asks Service states' Get
 * afresh, as the topic may have missed its old task's STOPPED since
 */

static void host_next_clear(FAR struct host_s *h)
{
  memset(&h->next, 0, sizeof(h->next));
  h->next.host = h;
  h->getting = false;
}

/* The app waiting to start forgotten, its Busy off; a notification it
 * waited with told it could not be opened, unless given up before
 */

static void host_next_drop(FAR struct host_s *h)
{
  host_opened(&h->next, UI_OPENED_FAILED);
  app_opening_gone(h->ui, &h->next);
  host_next_clear(h);
}

/* Service states answered Get about the old task of the app waiting: one
 * stopped or restarting (as on the topic), or a service it does not know,
 * and still marked as when asked (by its order), is gone (the owner, L31),
 * and the app may start.  Its answer may be older than the topic's news:
 * it only takes a mark off.  No answer: the app waits for the topic.
 * Either way the next Get may go, if one was wanted meanwhile.
 */

static void host_got(FAR struct pnut_services_client_s *client, int status,
                     FAR const pnut_service_state_t *out,
                     FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct host_s *h = (FAR struct host_s *)
    ((FAR char *)client - offsetof(struct host_s, services));
  uint32_t order = (uint32_t)(uintptr_t)arg;
  FAR struct host_exiting_s *e = NULL;
  bool gone = false;
  int i;

  h->get_out = false;
  for (i = 0; i < HOST_EXITING; i++)
    {
      if (h->exiting[i].id[0] != '\0' && h->exiting[i].order == order)
        {
          e = &h->exiting[i];
        }
    }

  if (status == PNUT_STATUS_NOTFOUND)
    {
      gone = true;
    }
  else if (status != PNUT_STATUS_OK || out == NULL)
    {
      pnut_log(&h->ui->module, PNUT_LOG_WARNING,
               "an app's state not told: %d", status);
    }
  else
    {
      gone = out->state == PNUT_SERVICE_STATE_STATE_STOPPED ||
             out->state == PNUT_SERVICE_STATE_STATE_RESTARTING;
    }

  if (e != NULL && gone)
    {
      pnut_log(&h->ui->module, PNUT_LOG_INFO, "app %s gone (Get): %d",
               e->id, status);
      memset(e, 0, sizeof(*e));
    }

  host_kick(h);
}

/* The app waiting to start, started once no task of its id is left and a
 * slot is free: in that slot, its Busy (up since the tile) moved with it;
 * a start that fails says it could not be opened.
 * Its old task last seen exiting, past its slot's deadline: the topic
 * tells when it stops, and Service states' Get is asked once for the wait
 * (again at a gap in the topic, or a tap), as the topic may have missed
 * it; one Get at a time, so that the services' calls stay free for
 * starts.
 */

static void host_next_due(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct host_s *h = arg;
  FAR struct host_app_s *n = &h->next;
  FAR struct host_exiting_s *e;
  FAR struct host_app_s *app;
  pnut_services_name_request_t in;
  struct host_notified_s notified;
  struct manifest_s manifest;
  char id[MANIFEST_ID_MAX + 1];
  char view[sizeof(n->view)];
  uint32_t opening;
  int ret;

  h->kick = NULL;
  if (n->state == HOST_FREE || host_find(h, n->id) != NULL)
    {
      return;                     /* None, or its task still exits */
    }

  e = host_exiting(h, n->id);
  if (e != NULL)
    {
      if (!h->getting && !h->get_out)
        {
          memset(&in, 0, sizeof(in));
          strlcpy(in.name, n->id, sizeof(in.name));
          ret = pnut_services_get(&h->services, &in,
                                  h->ui->config.times.who, host_got,
                                  (FAR void *)(uintptr_t)e->order);
          if (ret < 0)
            {
              pnut_log(&h->ui->module, PNUT_LOG_WARNING,
                       "app %s: its state not asked: %d", n->id, ret);
            }

          h->getting = ret >= 0;
          h->get_out = ret >= 0;
        }

      return;                     /* Its old task not seen gone */
    }

  app = host_free_slot(h);
  if (app == NULL)
    {
      return;                     /* No room yet */
    }

  strlcpy(id, n->id, sizeof(id));
  strlcpy(view, n->view, sizeof(view));
  manifest = n->manifest;
  notified = n->notified;
  opening  = n->opening;
  app->wait = HOST_WAIT_OPENING;
  app_opening_move(h->ui, n, app);
  host_next_clear(h);
  app->opening = opening;         /* Told as the slot's from now on */
  if (host_launch(app, id, &manifest,
                  notified.notification != 0 ? &notified : NULL,
                  view) < 0 &&
      opening == 0)
    {
      host_failed(h, NULL, id, &manifest);   /* Its Busy gone with it */
    }
}

/* A change of a service's state, on Service states' services topic.  An
 * app's task seen starting or ready since its start is that start's; seen
 * gone before the app opened, the app crashed (the owner, 2026-11-22: its
 * Busy off at once); seen gone after, its slot is free once the app is
 * done with the UI.  A gone task of a start not seen running is an older
 * task's end, and changes nothing but the mark of an app whose old task
 * outlived its slot.  Changes missed (the sequence's gap): an app waiting
 * for its old task asks Service states' Get again; otherwise the Open's
 * and Stop's deadlines stand in.
 */

static void host_service_change(FAR struct pnut_service_change_reader_s
                                *reader,
                                FAR const pnut_service_change_t *msg,
                                FAR void *arg)
{
  FAR struct host_s *h = arg;
  FAR struct host_exiting_s *e;
  FAR struct host_app_s *app;
  bool gone = msg->state == PNUT_SERVICE_STATE_STATE_STOPPED ||
              msg->state == PNUT_SERVICE_STATE_STATE_RESTARTING;
  int i;

  if (h->seq != 0 && msg->seq != h->seq + 1)
    {
      pnut_log(&h->ui->module, PNUT_LOG_INFO,
               "services' changes missed: %" PRIu32 " to %" PRIu32,
               h->seq, msg->seq);
      h->getting = false;
      host_kick(h);
    }

  h->seq = msg->seq;
  e = gone ? host_exiting(h, msg->name) : NULL;
  if (e != NULL)
    {
      memset(e, 0, sizeof(*e));   /* Its old task gone */
      host_kick(h);
    }

  for (i = 0; i < HOST_APPS; i++)
    {
      app = &h->slots[i];
      if (app->state == HOST_FREE || app->shell ||
          strcmp(app->id, msg->name) != 0)
        {
          continue;
        }

      if (!gone)
        {
          /* Starting or ready: this start's task.  Stopping is an older
           * one's, still exiting.
           */

          if (app->state == HOST_OPENING && msg->pid != 0 &&
              (msg->state == PNUT_SERVICE_STATE_STATE_STARTING ||
               msg->state == PNUT_SERVICE_STATE_STATE_READY))
            {
              app->pid = msg->pid;
            }

          continue;
        }

      if (app->state == HOST_OPENING && !app->connected)
        {
          if (app->pid != 0)
            {
              pnut_log(&h->ui->module, PNUT_LOG_WARNING,
                       "app %s exited before it opened", app->id);
              host_crashed(app);
              host_forget(app);
            }
        }
      else if (app->connected)
        {
          app->gone = true;         /* Free once its connection closes */
        }
      else
        {
          host_forget(app);         /* Done with, its task gone */
        }
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void host_welcome_fill(FAR pnut_ui_event_t *ev)
{
  memset(ev, 0, sizeof(*ev));
  ev->which_kind = PNUT_UI_EVENT_WELCOME_TAG;
  ev->kind.welcome.level = HOST_LEVEL;
  ev->kind.welcome.icon_set = HOST_ICON_SET;
  ev->kind.welcome.display = PNUT_UI_WELCOME_DISPLAY_EPAPER;
  ev->kind.welcome.rows_per_page = HOST_ROWS_PAGE;
  ev->kind.welcome.rows_kept = HOST_ROWS_KEPT;

  /* The owner's language and region come with Languages (#88) */

  ev->kind.welcome.languages_count = 1;
  strlcpy(ev->kind.welcome.languages[0], "en",
          sizeof(ev->kind.welcome.languages[0]));
  ev->kind.welcome.clock24 = true;

  /* The region's units, metric until one is chosen (RFC 0017); the
   * decimal sign of the language in use
   */

  ev->kind.welcome.has_units = true;
  ev->kind.welcome.units.temperature =
    PNUT_UI_UNITS_TEMPERATURE_CELSIUS;
  ev->kind.welcome.units.speed = PNUT_UI_UNITS_SPEED_METRES_PER_SECOND;
  ev->kind.welcome.units.length = PNUT_UI_UNITS_LENGTH_METRIC;
  ev->kind.welcome.units.pressure = PNUT_UI_UNITS_PRESSURE_HECTOPASCALS;
  strlcpy(ev->kind.welcome.decimal_sign, UI_T_DECIMAL,
          sizeof(ev->kind.welcome.decimal_sign));
  ev->kind.welcome.reason = PNUT_UI_WELCOME_REASON_OPENED;
}

int host_open(FAR struct host_s *h, FAR struct ui_s *ui,
              FAR struct pnut_loop_s *loop, FAR const char *apps,
              FAR const char *services)
{
  int ret;
  int i;

  memset(h, 0, sizeof(*h));
  h->ui   = ui;
  h->loop = loop;
  h->apps = apps;
  h->next.host = h;
  for (i = 0; i < HOST_APPS; i++)
    {
      h->slots[i].host  = h;
      h->slots[i].queue = h->queues[i];
    }

  ret = pnut_services_connect(loop, services, NULL, NULL, &h->services);
  if (ret < 0)
    {
      return ret;
    }

  h->services_open = true;

  /* Without the services topic, apps' slots are free as they are done
   * with, and the deadlines stand in for what it would tell
   */

  ret = pnut_service_change_subscribe(loop, host_service_change, h,
                                      &h->changes);
  if (ret < 0)
    {
      pnut_log(&ui->module, PNUT_LOG_WARNING, "No services topic: %d", ret);
    }

  h->changes_open = ret >= 0;
  ret = pnut_ui_serve(loop, HOST_SERVICE, 0, &g_host_handlers, h,
                      &h->server);
  if (ret < 0)
    {
      pnut_services_disconnect(&h->services);
      h->services_open = false;
      return ret;
    }

  h->serving = true;
  return 0;
}

void host_close(FAR struct host_s *h)
{
  int i;

  if (h->retry != NULL)
    {
      pnut_timer_cancel(h->loop, h->retry);
      h->retry = NULL;
    }

  if (h->kick != NULL)
    {
      pnut_timer_cancel(h->loop, h->kick);
      h->kick = NULL;
    }

  host_next_clear(h);
  if (h->changes_open)
    {
      pnut_service_change_unsubscribe(&h->changes);
      h->changes_open = false;
    }

  for (i = 0; i < HOST_APPS; i++)
    {
      FAR struct host_app_s *app = &h->slots[i];

      if (app->connected && app->stream.open)
        {
          pnut_stream_end(&app->stream, PNUT_STATUS_UNAVAILABLE);
        }

      app->opening = 0;           /* Closing: nothing to tell */
      if (app->state != HOST_FREE)
        {
          host_forget(app);
        }
    }

  h->asking = false;
  if (h->serving)
    {
      pnut_ui_close(&h->server);
      h->serving = false;
    }

  if (h->services_open)
    {
      pnut_services_disconnect(&h->services);
      h->services_open = false;
    }
}

/* host_start(), host_start_notified() and host_start_view(): an app
 * started, brought back or waiting, with a notification's action or a
 * tile's view (each NULL for none)
 */

static int host_start_any(FAR struct host_s *h, FAR const char *id,
                          FAR const struct host_notified_s *notified,
                          FAR const char *view)
{
  FAR struct host_app_s *found = NULL;
  FAR struct host_app_s *n = &h->next;
  FAR struct host_app_s *app;
  FAR struct host_crash_s *c;
  struct manifest_s manifest;
  pnut_ui_event_t ev;
  bool stopping = false;
  bool warm;
  int ret;
  int i;

  if (!h->serving)
    {
      return -ENODEV;             /* No apps served: no service */
    }

  /* Its waiting notification's banner is dropped: the owner sees it */

  if (h->ui->notif_open)
    {
      notif_seen_app(&h->ui->notif, id);
    }

  if (!manifest_good_id(id))
    {
      return -EINVAL;
    }

  for (i = 0; i < HOST_APPS; i++)
    {
      app = &h->slots[i];
      if (app->state != HOST_FREE && strcmp(app->id, id) == 0)
        {
          if (app->state == HOST_STOPPING)
            {
              stopping = true;
            }
          else
            {
              found = app;
            }
        }
    }

  if (found != NULL && found->state == HOST_OPENING)
    {
      if (notified == NULL)
        {
          if (view != NULL && !found->connected)
            {
              strlcpy(found->view, view, sizeof(found->view));
            }

          return 0;               /* Opening */
        }

      if (!found->connected)
        {
          found->notified = *notified;    /* Its Welcome is still to come */
        }

      found->opening = notified->notification;
      return HOST_LATER;
    }

  if (found != NULL && found->state != HOST_WARM && notified == NULL)
    {
      return 0;                   /* Open already */
    }

  if (found == NULL)
    {
      if (n->state != HOST_FREE && strcmp(n->id, id) == 0)
        {
          /* Waiting to start already: tapped again, Service states is
           * asked again about an old task last seen exiting.  Opened for
           * a notification, it waits with that one's action.
           */

          h->getting = false;
          host_kick(h);
          if (notified == NULL)
            {
              if (view != NULL)
                {
                  strlcpy(n->view, view, sizeof(n->view));
                }

              return 0;
            }

          n->notified = *notified;
          n->opening  = notified->notification;
          return HOST_LATER;
        }

      c = host_crash(h, id, false);
      if (c != NULL && c->count >= HOST_CRASHED)
        {
          return -EACCES;         /* The owner turns it on again */
        }

      /* -EACCES says the app is disabled: a manifest not read for want
       * of permission is -EIO, its tile "Couldn't open" (the owner, L58)
       */

      ret = manifest_load(h->apps, id, &manifest);
      if (ret < 0)
        {
          pnut_log(&h->ui->module, PNUT_LOG_WARNING,
                   "app %s: no manifest: %d", id, ret);
          return ret == -EACCES ? -EIO : ret;
        }

      host_visit(h, id);
    }

  /* The newer tap wins: an app still opening, nothing drawn since its
   * start, is cancelled; so is one waiting to start.  A tap is the owner's
   * choice: an app opening for a notification is given up at once,
   * whether it is cancelled here or sent behind once the app tapped
   * opens, and no failure is said (R55).
   */

  for (i = 0; i < HOST_APPS; i++)
    {
      app = &h->slots[i];
      if (app != found && notified == NULL)
        {
          host_opened(app, UI_OPENED_STOPPED);
        }

      if (app != found && !app->shell && !app->drawn &&
          (app->state == HOST_OPENING || app->state == HOST_OPEN))
        {
          host_cancel(app);
        }
    }

  if (n->state != HOST_FREE)
    {
      if (notified == NULL)
        {
          host_opened(n, UI_OPENED_STOPPED);
        }

      host_cancel(n);
    }

  /* A warm app is brought back: Shown, which it answers with Show of its
   * current screen; then, for a notification, Notified with its action,
   * which the app open has alone.  The open app under the centre, opened
   * from it, is on top again as the centre goes: Shown first too (R36).
   */

  if (found != NULL)
    {
      warm = found->state == HOST_WARM;
      if (warm || (notified != NULL && found->state == HOST_OPEN &&
                   found->hidden))
        {
          if (warm)
            {
              host_bring(found);
            }

          host_visit(h, id);

          /* A tile's view: Welcome again, with it, before Shown */

          if (warm && notified == NULL && view != NULL && view[0] != '\0')
            {
              host_welcome_fill(&ev);
              strlcpy(ev.kind.welcome.view, view,
                      sizeof(ev.kind.welcome.view));
              host_event_to(found, &ev);
              if (found->state == HOST_FREE)
                {
                  return -ENOTCONN;     /* Taken off: its events waited */
                }
            }

          pnut_log(&h->ui->module, PNUT_LOG_INFO, "app %s shown", id);
          found->hidden = false;
          memset(&ev, 0, sizeof(ev));
          ev.which_kind = PNUT_UI_EVENT_SHOWN_TAG;
          host_event_to(found, &ev);
        }

      if (notified == NULL)
        {
          return 0;
        }

      memset(&ev, 0, sizeof(ev));
      ev.which_kind = PNUT_UI_EVENT_NOTIFIED_TAG;
      ev.kind.notified.notification = notified->notification;
      strlcpy(ev.kind.notified.action, notified->action,
              sizeof(ev.kind.notified.action));
      ev.kind.notified.action_data.size = notified->len;
      memcpy(ev.kind.notified.action_data.bytes, notified->data,
             notified->len);
      host_event_to(found, &ev);
      if (found->state == HOST_FREE)
        {
          return -ENOTCONN;       /* Taken off: its events waited */
        }

      /* Open with its screen up: done.  Brought back (now, or by its tile
       * with no Show since), or open with no screen yet: done once it
       * shows one.
       */

      if (found->shown)
        {
          return 0;
        }

      found->opening = notified->notification;
      return HOST_LATER;
    }

  /* A task of the app still exits (NxInit would start nothing), in a
   * slot or past its deadline, or no slot is free: "Opening" at once, and
   * the app started as soon as it can (the owner, 2026-11-22)
   */

  app = host_free_slot(h);
  if (stopping || app == NULL || host_exiting(h, id) != NULL)
    {
      host_next_clear(h);
      n->state    = HOST_OPENING;
      n->wait     = HOST_WAIT_OPENING;
      n->manifest = manifest;
      strlcpy(n->id, id, sizeof(n->id));
      strlcpy(n->view, view != NULL ? view : "", sizeof(n->view));
      pnut_log(&h->ui->module, PNUT_LOG_INFO, "app %s waits to start", id);
      app_opening(h->ui, n);
      host_kick(h);
      if (notified == NULL)
        {
          return 0;
        }

      n->notified = *notified;    /* For its Welcome, once it starts */
      n->opening  = notified->notification;
      return HOST_LATER;
    }

  ret = host_launch(app, id, &manifest, notified, view);
  if (ret < 0 || notified == NULL)
    {
      return ret;
    }

  app->opening = notified->notification;
  return HOST_LATER;
}

int host_start(FAR struct host_s *h, FAR const char *id)
{
  return host_start_any(h, id, NULL, NULL);
}

int host_start_notified(FAR struct host_s *h, FAR const char *id,
                        FAR const struct host_notified_s *notified)
{
  return host_start_any(h, id, notified, NULL);
}

int host_start_view(FAR struct host_s *h, FAR const char *id,
                    FAR const char *view)
{
  return host_start_any(h, id, NULL, view);
}

void host_cancel(FAR struct host_app_s *app)
{
  FAR struct host_s *h = app->host;

  if (app->state == HOST_FREE || app->state == HOST_STOPPING)
    {
      return;
    }

  pnut_log(&h->ui->module, PNUT_LOG_INFO, "app %s cancelled", app->id);
  if (app == &h->next)
    {
      host_next_drop(h);          /* Never started */
      return;
    }

  if (!app->connected)
    {
      host_stop_slot(app);
      host_end(app);              /* Its task exits */
      return;
    }

  host_stop(app);                 /* It has opened */
}

void host_wait(FAR struct host_app_s *app)
{
  FAR struct host_s *h = app->host;

  if (app->state != HOST_OPEN || app->wait != HOST_WAIT_HUNG)
    {
      return;
    }

  if (app->owe != NULL)
    {
      pnut_timer_cancel(h->loop, app->owe);
    }

  app->wait = HOST_WAIT_WAITING;
  app_opening_mode(h->ui, app);
  if (pnut_timer_start(h->loop, h->ui->config.times.hung, 0, host_owe_hung,
                       app, &app->owe) < 0)
    {
      app->owe = NULL;
    }
}

void host_enable(FAR struct host_s *h, FAR const char *id)
{
  pnut_log(&h->ui->module, PNUT_LOG_INFO, "app %s on again", id);
  host_crash_clear(h, id);
}

void host_given_up(FAR struct host_app_s *app)
{
  host_opened(app, UI_OPENED_STOPPED);
}

void host_close_app(FAR struct host_app_s *app)
{
  app->closed = true;
  if (!app->shell)
    {
      host_resume_forget(app->host, app->id);
    }

  host_cancel(app);
}

FAR const struct host_resume_s *host_token(FAR struct host_s *h,
                                           FAR const char *id)
{
  return host_resume_find(h, id);
}

void host_home(FAR struct host_s *h)
{
  FAR struct host_app_s *app;
  int i;

  for (i = 0; i < HOST_APPS; i++)
    {
      app = &h->slots[i];
      host_opened(app, UI_OPENED_STOPPED);  /* The owner's: no failure */
      if (app->state == HOST_OPEN && (app->drawn || app->shell))
        {
          pnut_log(&h->ui->module, PNUT_LOG_INFO, "app %s warm", app->id);
          host_hide(app);
        }
      else if (app->state == HOST_OPENING || app->state == HOST_OPEN)
        {
          host_cancel(app);
        }
    }

  host_opened(&h->next, UI_OPENED_STOPPED);
  host_cancel(&h->next);
  host_one_warm(h);
}

void host_top(FAR struct host_s *h)
{
  FAR struct host_app_s *app = host_app(h);
  pnut_ui_event_t ev;
  int covered;

  if (app == NULL || !app->connected || !app->stream.open)
    {
      return;
    }

  covered = app_covered(h->ui, app);
  if (covered < 0 || (covered > 0) == app->hidden)
    {
      return;                     /* No screen of it, or told already */
    }

  app->hidden = covered > 0;
  if (app->hidden)
    {
      app_editor_out(h->ui, app);   /* What was typed, before Hidden */
      app_unseen(h->ui);
    }

  pnut_log(&h->ui->module, PNUT_LOG_INFO, "app %s %s", app->id,
           app->hidden ? "covered" : "shown");
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = app->hidden ? PNUT_UI_EVENT_HIDDEN_TAG :
                                PNUT_UI_EVENT_SHOWN_TAG;
  host_event_to(app, &ev);
  if (!app->hidden && h->ui->perm_open)
    {
      perm_later(&h->ui->perm);
    }
}

/* Whether an event is an action of the owner's, whose answer may bring a
 * full refresh due (RFC 0019, Clearing ghosts on e-paper): a move, an
 * option, the primary action, a cell or a date chosen, a value submitted.
 * Never a step, pressed several times in a row (a day focused, a level or
 * a switch changed), nor Back, nor a sheet cancelled, nor an echo.  An
 * input the catalogue gains is none until it is named here.
 *
 * Nor a Board's square chosen or move, or its line submitted, though most
 * are: only the app's answer tells a piece placed from one picked up, so
 * the template judges it as it comes (tpl_board.c, display_judge()).  Its
 * cursor's move is a step.
 *
 * Only the open app is told these (host_event()).  One may be told as a
 * request of the app's is handled (a Grid's waiting move): it is the
 * owner's all the same, though by_hand is false then, so that is not asked.
 */

static bool host_action(FAR const pnut_ui_event_t *ev)
{
  if (ev->which_kind == PNUT_UI_EVENT_TEXT_TAG)
    {
      return ev->kind.text.submitted && ev->kind.text.serial == 0;
    }

  if (ev->which_kind != PNUT_UI_EVENT_INPUT_TAG)
    {
      return false;
    }

  switch (ev->kind.input.action)
    {
      case PNUT_UI_INPUT_ACTION_MOVE:
      case PNUT_UI_INPUT_ACTION_CELL_CHOSEN:
      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
      case PNUT_UI_INPUT_ACTION_VIEW_CHOSEN:
      case PNUT_UI_INPUT_ACTION_MIDDLE:
      case PNUT_UI_INPUT_ACTION_ROW_OPENED:
      case PNUT_UI_INPUT_ACTION_CONFIRMED:
      case PNUT_UI_INPUT_ACTION_ANSWER_CHOSEN:
      case PNUT_UI_INPUT_ACTION_CHOICE_MADE:
      case PNUT_UI_INPUT_ACTION_DATE_CHOSEN:
      case PNUT_UI_INPUT_ACTION_TIME_SET:
      case PNUT_UI_INPUT_ACTION_VALUE_SET:
        return true;

      default:
        return false;
    }
}

/* Whether an event is an input of an action */

static bool host_input(FAR const pnut_ui_event_t *ev, int action)
{
  return ev->which_kind == PNUT_UI_EVENT_INPUT_TAG &&
         ev->kind.input.action == action;
}

/* A Board's cursor's place not sent yet gives way to its next (RFC 0037):
 * a key held moves it 20 times a second, which an app that does not keep
 * up would be taken off for.  One waits at most, so one is all to look for.
 */

static void host_cursor(FAR struct host_app_s *app)
{
  int i;

  for (i = 0; i < app->count; i++)
    {
      if (host_input(&app->queue[(app->head + i) % HOST_EVENTS],
                     PNUT_UI_INPUT_ACTION_CURSOR_MOVED))
        {
          break;
        }
    }

  if (i < app->count)
    {
      for (; i + 1 < app->count; i++)
        {
          app->queue[(app->head + i) % HOST_EVENTS] =
            app->queue[(app->head + i + 1) % HOST_EVENTS];
        }

      app->count--;
    }
}

int host_event_to(FAR struct host_app_s *app, FAR const pnut_ui_event_t *ev)
{
  FAR pnut_ui_event_t *q;
  uint64_t pressed;
  bool move;
  bool by_hand;

  if (!app->connected)
    {
      return -ENOTCONN;
    }

  if (host_input(ev, PNUT_UI_INPUT_ACTION_CURSOR_MOVED))
    {
      host_cursor(app);
    }

  if (app->count == HOST_EVENTS)
    {
      host_drop(app, PNUT_STATUS_BUSY);
      return -ENOSPC;
    }

  /* Every event to an app passes here: whether a person's own key or tap
   * made it is the system UI's to say (RFC 0037), never the sender's, and
   * with nothing in hand it is not
   */

  q  = &app->queue[(app->head + app->count) % HOST_EVENTS];
  *q = *ev;
  by_hand = app->host->ui != NULL && ui_by_hand(app->host->ui);
  pressed = by_hand ? host_ms() : 0;
  if (q->which_kind == PNUT_UI_EVENT_INPUT_TAG)
    {
      q->kind.input.by_hand = by_hand;
      app->pressed = pressed;
    }
  else if (q->which_kind == PNUT_UI_EVENT_TEXT_TAG)
    {
      q->kind.text.by_hand = by_hand;
      if (q->kind.text.submitted)
        {
          app->pressed = pressed; /* Not an echo's, sent from a timer */
        }
    }

  app->count++;
  if (host_action(q))
    {
      display_action(&app->host->ui->display);
    }

  /* An answer owed to what the open app is sent; a Grid's move is, and what
   * a Board tells when it names a serial
   */

  move = host_input(ev, PNUT_UI_INPUT_ACTION_MOVE) ||
         host_input(ev, PNUT_UI_INPUT_ACTION_SQUARE_CHOSEN) ||
         host_input(ev, PNUT_UI_INPUT_ACTION_PIECE_MOVED) ||
         (ev->which_kind == PNUT_UI_EVENT_TEXT_TAG &&
          ev->kind.text.serial != 0);
  if (app->state == HOST_OPEN &&
      (ev->which_kind == PNUT_UI_EVENT_WELCOME_TAG ||
       ev->which_kind == PNUT_UI_EVENT_SHOWN_TAG ||
       ev->which_kind == PNUT_UI_EVENT_PAGE_TAG || move ||
       host_input(ev, PNUT_UI_INPUT_ACTION_BACK)))
    {
      host_owe(app);
      app->afresh |= ev->which_kind == PNUT_UI_EVENT_PAGE_TAG || move;
      app->back   |= host_input(ev, PNUT_UI_INPUT_ACTION_BACK);
      app->move   |= move;
    }

  host_flush(app);
  return 0;
}

int host_event(FAR struct host_s *h, FAR const pnut_ui_event_t *ev)
{
  FAR struct host_app_s *app = host_app(h);

  return app != NULL ? host_event_to(app, ev) : -ENOTCONN;
}

int host_edited(FAR struct host_app_s *app, FAR const pnut_ui_edited_t *ev,
                FAR const char *text)
{
  FAR struct host_s *h = app->host;
  pnut_ui_event_t out;
  FAR char *copy;

  /* Never the event that takes the app off (host_event_to()): sent only
   * with room for it and the one that follows (Hidden, Stop, Back), the
   * text kept as typed otherwise
   */

  if (!app->connected || app->count + 2 > HOST_EVENTS)
    {
      pnut_log(&h->ui->module, PNUT_LOG_WARNING,
               "app %s: an Editor's text not sent up: events wait",
               app->id);
      return -ENOSPC;
    }

  copy = malloc(ev->size + 1);
  if (copy == NULL)
    {
      pnut_log(&h->ui->module, PNUT_LOG_WARNING,
               "app %s: an Editor's %u bytes not kept", app->id,
               (unsigned int)ev->size);
      return -ENOMEM;
    }

  memcpy(copy, text, ev->size);
  copy[ev->size] = '\0';
  host_text_drop(app);
  app->text = copy;
  app->text_len = ev->size;
  app->text_serial = ++h->text_serials != 0 ? h->text_serials :
                     ++h->text_serials;

  memset(&out, 0, sizeof(out));
  out.which_kind = PNUT_UI_EVENT_EDITED_TAG;
  out.kind.edited = *ev;
  out.kind.edited.serial = app->text_serial;
  return host_event_to(app, &out);
}

int host_permitted(FAR struct host_s *h, FAR const char *id, int kind,
                   int answer)
{
  pnut_ui_event_t ev;
  int i;

  /* Never a task told to stop, a second one of the app's among them, in a
   * slot of its own
   */

  for (i = 0; i < HOST_APPS; i++)
    {
      if ((h->slots[i].state == HOST_OPEN ||
           h->slots[i].state == HOST_WARM) && h->slots[i].connected &&
          strcmp(h->slots[i].id, id) == 0)
        {
          memset(&ev, 0, sizeof(ev));
          ev.which_kind = PNUT_UI_EVENT_PERMISSION_TAG;
          ev.kind.permission.kind = kind;
          ev.kind.permission.answer = answer;
          return host_event_to(&h->slots[i], &ev);
        }
    }

  return -ENOTCONN;
}

FAR struct host_app_s *host_app(FAR struct host_s *h)
{
  int i;

  for (i = 0; i < HOST_APPS; i++)
    {
      if (h->slots[i].state == HOST_OPEN)
        {
          return &h->slots[i];
        }
    }

  return NULL;
}

uint32_t host_serial(FAR struct host_s *h)
{
  h->board_serials++;
  if (h->board_serials == 0)
    {
      h->board_serials = 1;
    }

  return h->board_serials;
}

void host_answered(FAR struct host_s *h, bool back)
{
  FAR struct host_app_s *app = host_app(h);
  bool other;

  if (app == NULL || (back && !app->back))
    {
      return;
    }

  other = back ? app->move : app->back;
  host_unowe(app);
  if (other)
    {
      app->back = !back;
      app->move = back;
      host_owe(app);
    }
}

int host_pictures(FAR struct host_s *h, FAR const char *name,
                  FAR struct pictures_s **set)
{
  FAR struct host_app_s *app = host_app(h);
  bool fresh;
  int ret;

  if (app == NULL)
    {
      return -ENOENT;
    }

  ret = pictures_get(&h->pictures, h->apps, h->ui->config.files, app->id,
                     name, set, &fresh);
  if (ret < 0)
    {
      pnut_log(&h->ui->module, PNUT_LOG_WARNING,
               "app %s: pictures of %s not read for now: %d", app->id, name,
               ret);
    }
  else if (fresh && (*set)->error != 0)
    {
      pnut_log(&h->ui->module, PNUT_LOG_WARNING,
               "app %s: no pictures of %s: %s: %d", app->id, name,
               (*set)->set.file, (*set)->error);
    }

  return ret;
}
