/****************************************************************************
 * pnut-os/src/apps/netradio/netradio_app.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Radio app (RFC 0037; the note of 2026-12-03, "Radio"),
 * org.pnut.netradio: Audio's remote.  The stream plays in Audio, the media
 * program (the owner's choice, 2026-12-04), so that it goes on whatever
 * app is open: the app asks Audio to PlayStream a station's URL or to Stop
 * it, and to SetMediaVolume as the owner steps Playing's level, and
 * follows the audio topic for how it goes.  Leaving the app, or
 * the system UI stopping it, never stops the stream; started again, the
 * app reads the topic and the station it last asked for, kept in its data
 * folder, and shows what plays.
 *
 * Its stations come from the Radio Browser directory, read on the app's
 * worker (blocking HTTP, never on the loop): the most voted, and a search
 * by name.  Its favourites, 50 at most, are a file in its data folder,
 * written on each change.  It plays over Wi-Fi only: without it, an Empty
 * says so in place of the lists, and no stream is asked for.
 *
 * Nor is anything asked of the internet before the owner allowed it, on
 * the system UI's sheet (appperm.h), asked for at the first list read, the
 * first station played, or a stream found playing, whichever comes first.
 * Without it an Empty says so in place of the lists, Playing in place of
 * the stream, and none plays on; its favourites are there all the same.
 * Each need after that asks again, and the system UI answers whether a
 * sheet comes.
 *
 * This file: the connections, the topics, the events, the worker, playing
 * and stopping; netradio_show.c builds the screens.  Stations' names and
 * URLs are logged at debug only.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/msg.h>
#include <pnut/worker.h>

#include "netradio_app.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define APP_CREDIT        8
#define APP_TIMEOUT       5000
#define APP_LEVEL         3       /* The Form and views: catalogue level 3 */
#define APP_ROWS          20      /* A page of rows */

/* The resume token: its form's version, the view, the screen, the view's
 * row focused (4 bytes, little-endian), the search's words and their NUL
 */

#define APP_TOKEN         1
#define APP_TOKEN_HEAD    7

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int64_t app_now_ms(FAR void *arg)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool app_root(uint8_t screen)
{
  return screen >= NETRADIO_SCR_POPULAR && screen <= NETRADIO_SCR_FAVOURITES;
}

/* The system UI answered a request: a refusal is logged */

static void app_done(FAR struct pnut_ui_client_s *client, int status,
                     FAR const pnut_ui_reply_t *out,
                     FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct netradio_app_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "ui refused: %d, %u", status,
               err != NULL ? (unsigned)err->code : 0);
    }
}

/* A Show answered: one refused is not shown, so that the next one is
 * sent even if it is the same
 */

static void app_shown(FAR struct pnut_ui_client_s *client, int status,
                      FAR const pnut_ui_reply_t *out,
                      FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct netradio_app_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      memset(&d->sent, 0, sizeof(d->sent));
    }

  app_done(client, status, out, err, arg);
}

/* Leave: the app is done; its loop stops once the system UI answers */

static void app_left(FAR struct pnut_ui_client_s *client, int status,
                     FAR const pnut_ui_reply_t *out,
                     FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct netradio_app_s *d = arg;

  pnut_loop_stop(d->module.loop, d->ret);
}

/* The directory's reading cancelled, from the loop: the worker's call
 * returns at once (but for a name's lookup, which NuttX ends by its own
 * timeouts)
 */

static void app_cancel(FAR struct netradio_app_s *d)
{
  if (d->job.running && !d->job.cancelled)
    {
      d->job.cancelled = true;
      netradio_dir_cancel(&d->job.dir);
    }
}

static void app_leave(FAR struct netradio_app_s *d)
{
  pnut_ui_leave_request_t in;

  if (d->leaving)
    {
      return;
    }

  d->leaving = true;
  app_cancel(d);
  memset(&in, 0, sizeof(in));
  if (pnut_ui_leave(&d->ui, &in, APP_TIMEOUT, app_left, d) < 0)
    {
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

/* An item's Update refused: the next change is sent as a Show */

static void app_updated(FAR struct pnut_ui_client_s *client, int status,
                        FAR const pnut_ui_reply_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct netradio_app_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      memset(&d->sent, 0, sizeof(d->sent));
    }

  app_done(client, status, out, err, arg);
}

/* Playing again, nothing changed but its items with an id, each in its
 * place (a dash become a level too): those items replaced in place
 * (Update), so that the owner's focus stays where it is (a Show would
 * move it, the volume's level with it).  False when anything else
 * changed: a Show is due.
 */

static bool app_send_items(FAR struct netradio_app_s *d)
{
  FAR pnut_ui_detail_t *now = &d->show.content.detail;
  FAR pnut_ui_detail_t *was = &d->sent.content.detail;
  FAR pnut_ui_update_request_t *up = &d->update;
  uint32_t changed = 0;
  int i;

  if (d->show.screen != NETRADIO_SCR_PLAYING ||
      d->sent.screen != NETRADIO_SCR_PLAYING ||
      d->show.which_content != PNUT_UI_SHOW_REQUEST_DETAIL_TAG ||
      d->sent.which_content != PNUT_UI_SHOW_REQUEST_DETAIL_TAG ||
      now->items_count != was->items_count)
    {
      return false;
    }

  for (i = 0; i < now->items_count; i++)
    {
      if (memcmp(&now->items[i], &was->items[i],
                 sizeof(now->items[i])) != 0)
        {
          if (now->items[i].id == 0 || now->items[i].id != was->items[i].id)
            {
              return false;
            }

          changed |= 1u << i;
        }
    }

  /* The rest as sent: the Show sent, with these items and this focus
   * (an Update leaves the focus where the owner put it), is this one
   */

  for (i = 0; i < now->items_count; i++)
    {
      if ((changed & (1u << i)) != 0)
        {
          was->items[i] = now->items[i];
        }
    }

  d->sent.focus = d->show.focus;
  if (memcmp(&d->show, &d->sent, sizeof(d->show)) != 0)
    {
      return false;
    }

  for (i = 0; i < now->items_count; i++)
    {
      if ((changed & (1u << i)) == 0)
        {
          continue;
        }

      memset(up, 0, sizeof(*up));
      up->screen = NETRADIO_SCR_PLAYING;
      up->which_change = PNUT_UI_UPDATE_REQUEST_ITEM_TAG;
      up->change.item = now->items[i];
      if (pnut_ui_update(&d->ui, up, APP_TIMEOUT, app_updated, d) < 0)
        {
          pnut_log(&d->module, PNUT_LOG_WARNING, "item not updated");
          memset(&d->sent, 0, sizeof(d->sent));
          break;
        }
    }

  return true;
}

/* d->show sent; unless forced (an answer to Shown), not when it is the
 * same as the last one sent, so that the topics' messages that change
 * nothing shown draw nothing, and Playing's items alone when only their
 * values changed
 */

static void app_send(FAR struct netradio_app_s *d, bool force)
{
  int ret;

  if (!force && memcmp(&d->show, &d->sent, sizeof(d->show)) == 0)
    {
      return;
    }

  if (!force && app_send_items(d))
    {
      return;
    }

  ret = pnut_ui_show(&d->ui, &d->show, APP_TIMEOUT, app_shown, d);
  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "show: %d", ret);
      memset(&d->sent, 0, sizeof(d->sent));
      return;
    }

  d->sent = d->show;
}

/* The station last asked for, kept */

static void app_save_last(FAR struct netradio_app_s *d)
{
  int ret = netradio_store_write_last(d->last_path, &d->last);

  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "last station not kept: %d",
               ret);
    }
}

static void app_save_favs(FAR struct netradio_app_s *d)
{
  FAR struct netradio_list_s *l =
    netradio_app_list(d, NETRADIO_VIEW_FAVOURITES);
  int ret = netradio_store_write(d->favs_path, l->st, l->count);

  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "favourites not kept: %d",
               ret);
    }
}

/****************************************************************************
 * The internet, as the owner allowed it
 ****************************************************************************/

static bool app_audio_plays(FAR struct netradio_app_s *d);
static void app_permitted(int kind, pnut_ui_answer_t answer, FAR void *arg);
static bool app_stop_send(FAR struct netradio_app_s *d, uint32_t handle);

static bool app_allowed(FAR struct netradio_app_s *d)
{
  return appperm_allowed(&d->perm, APPPERM_INTERNET);
}

/* Asked before a request it is needed for: app_permitted() follows, the
 * sheet coming or not
 */

static void app_ask_internet(FAR struct netradio_app_s *d)
{
  int ret = appperm_ask(&d->perm, APPPERM_INTERNET);

  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "internet not asked for: %d",
               ret);
      app_permitted(APPPERM_INTERNET, PNUT_UI_ANSWER_UI_ANSWER_ASK, d);
    }
}

/* A stream that plays already, asked for before the app started or by
 * another program, needs the internet as one it asks for does: the owner
 * may have said Don't allow while the app was closed.  Refused, it stops
 * (app_permitted()).  Never asked behind another app, where no sheet can
 * come: that would stop it with nothing said.  The stream that played as
 * a station was refused is not asked about: its Stop is sent again, if
 * Audio did not take it.
 */

static void app_ask_stream(FAR struct netradio_app_s *d)
{
  if (d->over != 0 && !d->leaving)
    {
      app_stop_send(d, d->over);
    }

  if (d->welcomed && !d->hidden && !d->leaving && !app_allowed(d) &&
      netradio_app_active(d))
    {
      app_ask_internet(d);
    }
}

/****************************************************************************
 * The directory, on the worker
 ****************************************************************************/

static void app_job_run(FAR void *arg)
{
  FAR struct netradio_job_s *j = arg;
  int ret = OK;

  if (j->dir.server[0] == '\0')
    {
      ret = netradio_dir_server(&j->dir, j->lookup, j->fallback, j->seed);
    }

  if (ret >= 0)
    {
      ret = j->view == NETRADIO_VIEW_SEARCH ?
            netradio_dir_search(&j->dir, j->words, j->out,
                                NETRADIO_STATIONS) :
            netradio_dir_popular(&j->dir, j->out, NETRADIO_STATIONS);
    }

  /* A server that failed: chosen again next time */

  if (ret < 0)
    {
      j->dir.server[0] = '\0';
    }

  j->ret = ret;
}

static void app_job_done(FAR struct pnut_loop_s *loop, FAR void *arg);

static void app_job_start(FAR struct netradio_app_s *d, uint8_t view)
{
  FAR struct netradio_job_s *j = &d->job;
  FAR struct netradio_list_s *l = netradio_app_list(d, view);
  int ret = -ENOMEM;

  if (j->ready)
    {
      j->view = view;
      j->ret  = OK;
      j->seed = (unsigned int)d->now(d->now_arg);
      strlcpy(j->words, d->words, sizeof(j->words));
      strlcpy(j->lookup, d->lookup, sizeof(j->lookup));
      strlcpy(j->fallback, d->fallback, sizeof(j->fallback));
      j->dir.http.local = d->local;
      ret = pnut_job_submit(d->module.loop, app_job_run, app_job_done, j);
    }

  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "directory not asked: %d",
               ret);
      l->state = NETRADIO_LIST_FAILED;
      return;
    }

  j->running = true;
  pnut_log(&d->module, PNUT_LOG_INFO, "directory asked: %s",
           view == NETRADIO_VIEW_SEARCH ? "search" : "popular");
}

/* A view's list read: now, or once the worker is free; or once the owner
 * allows the internet, asked for first.  One list waits: another one
 * waiting, no longer shown, is read once it is shown again, not left
 * loading with no reading of its own
 */

static void app_load(FAR struct netradio_app_s *d, uint8_t view)
{
  netradio_app_list(d, view)->state = NETRADIO_LIST_LOADING;
  if (!app_allowed(d))
    {
      app_ask_internet(d);
      return;
    }

  if (d->job.running)
    {
      if (d->pending != 0 && d->pending != view)
        {
          netradio_app_list(d, d->pending)->state = NETRADIO_LIST_NONE;
        }

      d->pending = view;
      return;
    }

  app_job_start(d, view);
}

static void app_job_done(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct netradio_job_s *j = arg;
  FAR struct netradio_app_s *d = j->owner;
  FAR struct netradio_list_s *l = netradio_app_list(d, j->view);
  uint8_t pending = d->pending;

  j->running = false;
  if (j->cancelled)
    {
      /* A cancelled client answers nothing more: made again */

      netradio_dir_deinit(&j->dir);
      j->cancelled = false;
      j->ready = netradio_dir_init(&j->dir) == OK;
      l->state = app_allowed(d) ? NETRADIO_LIST_NONE : NETRADIO_LIST_DENIED;
    }
  else if (j->view == NETRADIO_VIEW_SEARCH && strcmp(j->words, d->words))
    {
      l->state = NETRADIO_LIST_NONE;      /* Words changed meanwhile */
    }
  else if (j->ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "directory: %d, status %d",
               j->ret, j->dir.status);
      l->state = NETRADIO_LIST_FAILED;
      l->count = 0;
    }
  else
    {
      memcpy(l->st, j->out, j->ret * sizeof(l->st[0]));
      l->count = j->ret;
      l->state = NETRADIO_LIST_LOADED;
      d->focus[j->view] = 0;
      pnut_log(&d->module, PNUT_LOG_INFO, "directory: %d stations, %d left "
               "out", j->ret, j->dir.dropped);
    }

  /* A list waiting: read now; or, without Wi-Fi or leaving, not read, so
   * that it is read once shown again
   */

  d->pending = 0;
  if (pending != 0 && d->wifi && !d->leaving)
    {
      app_load(d, pending);
    }
  else if (pending != 0)
    {
      netradio_app_list(d, pending)->state = NETRADIO_LIST_NONE;
    }

  /* The view on top shows it */

  if (d->screen == j->view && !d->leaving)
    {
      netradio_app_go(d, d->screen);
    }
}

/****************************************************************************
 * Playing and stopping
 ****************************************************************************/

/* Whether Audio plays a stream now, or connects one, whoever asked for it */

static bool app_audio_plays(FAR struct netradio_app_s *d)
{
  int state = d->info.stream_state;

  return d->info_known && d->info.stream != 0 &&
         (state == PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_PLAYING ||
          state == PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_CONNECTING ||
          state == PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_BUFFERING);
}

/* Whether the stream that plays is that station's, by its handle */

static bool app_own_plays(FAR struct netradio_app_s *d,
                          FAR const struct netradio_last_s *last)
{
  return app_audio_plays(d) && last->handle == d->info.stream;
}

/* The lists' row marked playing follows the stream: its rows replaced on
 * the list on top, if they are loaded there
 */

static void app_mark_row(FAR struct netradio_app_s *d, FAR const char *url)
{
  FAR struct netradio_list_s *l = netradio_app_list(d, d->screen);
  FAR pnut_ui_update_request_t *up = &d->update;
  int i;

  i = url[0] != '\0' ? netradio_store_find(l->st, l->count, url) : -1;
  if (i < 0)
    {
      return;
    }

  memset(up, 0, sizeof(*up));
  up->screen = d->screen;
  up->which_change = PNUT_UI_UPDATE_REQUEST_ROW_TAG;
  netradio_app_row(d, d->screen, i, &up->change.row);
  if (pnut_ui_update(&d->ui, up, APP_TIMEOUT, app_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "row not marked");
    }
}

static void app_marks(FAR struct netradio_app_s *d)
{
  char was[NETRADIO_URL_MAX];
  FAR const char *now;

  now = netradio_app_active(d) ? d->last.station.url : "";
  if (strcmp(now, d->marked) == 0)
    {
      return;
    }

  strlcpy(was, d->marked, sizeof(was));
  strlcpy(d->marked, now, sizeof(d->marked));
  if (d->hidden || !app_root(d->screen) ||
      d->shown != NETRADIO_SHOWN_LIST)
    {
      return;
    }

  app_mark_row(d, was);
  app_mark_row(d, now);
}

/* Played's minute: Playing shown again as each minute comes */

static void app_tick_due(FAR struct pnut_loop_s *loop,
                         FAR struct pnut_timer_s *timer, FAR void *arg);

static void app_tick_stop(FAR struct netradio_app_s *d)
{
  if (d->tick != NULL)
    {
      pnut_timer_cancel(d->module.loop, d->tick);
      d->tick = NULL;
    }
}

static void app_tick_arm(FAR struct netradio_app_s *d)
{
  uint32_t http;
  uint16_t why;
  int64_t played;
  int state;

  app_tick_stop(d);
  state = netradio_app_state(d, &why, &http);
  if (d->screen != NETRADIO_SCR_PLAYING || d->hidden || !d->welcomed ||
      d->last.asked <= 0 ||
      (state != NETRADIO_PLAY_PLAYING && state != NETRADIO_PLAY_BUFFERING))
    {
      return;
    }

  /* Just past the minute, so that a timer a little early still finds it
   * come
   */

  played = d->now(d->now_arg) - d->last.asked;
  if (played < 0)
    {
      return;
    }

  if (pnut_timer_start(d->module.loop,
                       (uint32_t)(60000 - played % 60000) + 50, 0,
                       app_tick_due, d, &d->tick) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "no minute's timer");
    }
}

static void app_tick_due(FAR struct pnut_loop_s *loop,
                         FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct netradio_app_s *d = arg;

  d->tick = NULL;
  if (d->screen == NETRADIO_SCR_PLAYING && !d->hidden)
    {
      netradio_app_build(d);
      app_send(d, false);
    }

  app_tick_arm(d);
}

/* Something about the stream changed: Playing shown again, if what it
 * says changed; the lists' marks
 */

static void app_changed(FAR struct netradio_app_s *d)
{
  if (!d->welcomed || d->leaving)
    {
      return;
    }

  if (d->screen == NETRADIO_SCR_PLAYING && !d->hidden && d->asking == 0)
    {
      netradio_app_build(d);
      app_send(d, false);
    }

  app_marks(d);
  app_tick_arm(d);
}

static void app_stopped(FAR struct pnut_audio_client_s *client, int status,
                        FAR const pnut_audio_reply_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct netradio_app_s *d = arg;

  /* Not playing already is stopped too */

  if (status != PNUT_STATUS_OK &&
      !(err != NULL && err->code == PNUT_AUDIO_ERROR_CODE_NOT_PLAYING))
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "stop refused: %d", status);
      d->stopping = false;
      app_changed(d);
      return;
    }

  d->over = 0;
}

/* Stop asked of Audio for a stream, by its handle (0: none): whether it
 * was
 */

static bool app_stop_send(FAR struct netradio_app_s *d, uint32_t handle)
{
  pnut_audio_stop_request_t in;
  int ret;

  if (handle == 0)
    {
      return false;
    }

  memset(&in, 0, sizeof(in));
  in.handle = handle;
  ret = pnut_audio_stop(&d->audio, &in, APP_TIMEOUT, app_stopped, d);
  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "stop not sent: %d", ret);
      return false;
    }

  pnut_log(&d->module, PNUT_LOG_INFO, "stop asked");
  return true;
}

static void app_stop_stream(FAR struct netradio_app_s *d)
{
  if (d->play_owed)
    {
      d->play_owed = false;       /* Never asked of Audio */
      d->waiting   = false;
      app_changed(d);
      return;
    }

  if (d->waiting)
    {
      d->stop_owed = true;        /* Once Audio gives its handle */
      d->stopping  = true;
      app_changed(d);
      return;
    }

  if (app_stop_send(d, d->last.handle != 0 ? d->last.handle :
                       d->info_known ? d->info.stream : 0))
    {
      d->stopping = true;
      app_changed(d);
    }
}

/* PlayStream answered: the stream's handle, kept; or why Audio did not
 * take it
 */

static void app_played(FAR struct pnut_audio_client_s *client, int status,
                       FAR const pnut_audio_play_reply_t *out,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct netradio_app_s *d = arg;

  d->waiting = false;
  if (status == PNUT_STATUS_OK && out != NULL)
    {
      d->last.handle = out->handle;
      d->heard = d->info_known && d->info.stream == out->handle;
      app_save_last(d);
      pnut_log(&d->module, PNUT_LOG_INFO, "stream %u asked",
               (unsigned)out->handle);
      if (d->stop_owed)
        {
          d->stop_owed = false;
          app_stop_stream(d);
          return;
        }
    }
  else
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "stream refused: %d, %u",
               status, err != NULL ? (unsigned)err->code : 0);
      d->stop_owed = false;
      d->stopping  = false;
      d->why = status == PNUT_STATUS_TIMEOUT ||
               status == PNUT_STATUS_UNAVAILABLE ? NETRADIO_WHY_NO_AUDIO :
               status == PNUT_STATUS_NOTFOUND ? NETRADIO_WHY_NO_STREAMS :
               err != NULL && err->code == PNUT_AUDIO_ERROR_CODE_BAD_URL ?
               NETRADIO_WHY_BAD_URL : NETRADIO_WHY_REFUSED;
    }

  app_changed(d);
}

/* The station last asked for, asked of Audio, which fetches its stream:
 * only once the owner allowed the app the internet
 */

static void app_play_stream(FAR struct netradio_app_s *d)
{
  FAR const struct netradio_station_s *st = &d->last.station;
  pnut_audio_stream_request_t in;
  int ret;

  pnut_log(&d->module, PNUT_LOG_DEBUG, "play %s: %s", st->name, st->url);
  memset(&in, 0, sizeof(in));
  strlcpy(in.url, st->url, sizeof(in.url));
  in.use = PNUT_AUDIO_USE_AUDIO_USE_MEDIA;
  ret = pnut_audio_play_stream(&d->audio, &in, APP_TIMEOUT, app_played, d);
  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "stream not asked: %d", ret);
      d->waiting = false;
      d->why     = NETRADIO_WHY_NO_AUDIO;
    }
}

/* A station played, and Playing shown; over Wi-Fi only */

static void app_play(FAR struct netradio_app_s *d,
                     FAR const struct netradio_station_s *st)
{
  struct netradio_station_s copy;

  if (!d->wifi || st->url[0] == '\0')
    {
      return;
    }

  copy = *st;                     /* It may be d->last's own */
  if (app_own_plays(d, &d->last))
    {
      d->before = d->last;
    }

  d->unheard = false;
  memset(&d->last, 0, sizeof(d->last));
  d->last.station = copy;
  d->last.asked   = d->now(d->now_arg);
  d->asked     = true;
  d->waiting   = true;
  d->stopping  = false;
  d->stop_owed = false;
  d->heard     = false;
  d->why       = 0;
  app_save_last(d);
  d->play_owed = !app_allowed(d);
  if (d->play_owed)
    {
      app_ask_internet(d);
    }
  else
    {
      app_play_stream(d);
    }

  netradio_app_go(d, NETRADIO_SCR_PLAYING);
}

/* Enter on Playing: stop what plays, or play it again */

static void app_toggle(FAR struct netradio_app_s *d)
{
  if (netradio_app_active(d))
    {
      app_stop_stream(d);
    }
  else if (d->wifi && d->last.station.url[0] != '\0')
    {
      app_play(d, &d->last.station);
    }
}

/* The owner's answer about the internet, to an ask or changed in Settings.
 * Allowed: what waited for it is done, the station played, the list on top
 * read.  Not allowed, or not answered: the lists and Playing say so, a
 * reading under way ends, and so does a stream that plays, the one before
 * the station that waited too, but not for a system UI that did not
 * answer: the owner took nothing back, and Playing goes back to the
 * station that plays on.
 */

static void app_permitted(int kind, pnut_ui_answer_t answer, FAR void *arg)
{
  FAR struct netradio_app_s *d = arg;
  FAR struct netradio_list_s *l;
  bool allowed = app_allowed(d);
  bool owed = d->play_owed;
  int view;

  if (d->leaving)
    {
      return;
    }

  pnut_log(&d->module, PNUT_LOG_INFO, "internet %s",
           allowed ? "allowed" : "not allowed");
  d->play_owed = false;
  if (allowed)
    {
      d->over = 0;
    }
  else
    {
      d->pending = 0;
      app_cancel(d);
    }

  /* A list being read keeps its state until its job is done */

  for (view = NETRADIO_VIEW_POPULAR; view <= NETRADIO_VIEW_SEARCH; view++)
    {
      l = netradio_app_list(d, view);
      if (l->state == NETRADIO_LIST_DENIED ||
          (l->state == NETRADIO_LIST_LOADING && d->pending != view &&
           !(d->job.running && d->job.view == view)))
        {
          l->state = allowed ? NETRADIO_LIST_NONE : NETRADIO_LIST_DENIED;
        }
    }

  /* Over Wi-Fi only: it may have gone while the sheet was up */

  if (owed && allowed && d->wifi)
    {
      app_play_stream(d);
    }
  else if (owed && !allowed && d->perm.failed &&
           app_own_plays(d, &d->before))
    {
      d->last    = d->before;
      d->waiting = false;
      d->heard   = true;
      app_save_last(d);
    }
  else if (owed)
    {
      d->waiting = false;
      d->why     = allowed ? 0 : NETRADIO_WHY_DENIED;

      /* What played before that station was asked for, known by Audio's
       * topic alone (it may be another program's): Playing goes on saying
       * why the station does not play
       */

      if (!allowed && !d->perm.failed && app_audio_plays(d))
        {
          d->over = d->info.stream;
          app_stop_send(d, d->over);
        }
    }
  else if (!allowed && !d->perm.failed && netradio_app_active(d))
    {
      app_stop_stream(d);
    }

  app_changed(d);
  if (!app_root(d->screen) || d->hidden || !d->welcomed || d->asking != 0)
    {
      return;
    }

  if (allowed)
    {
      netradio_app_go(d, d->screen);
    }
  else
    {
      netradio_app_build(d);      /* Shown, not gone to: that would ask */
      app_send(d, false);
    }
}

/****************************************************************************
 * The volume
 ****************************************************************************/

/* The volume Playing shows, if it changed: its item updated */

static void app_volume_show(FAR struct netradio_app_s *d, uint32_t volume)
{
  if (volume > NETRADIO_VOLUME_MAX)
    {
      volume = NETRADIO_VOLUME_MAX;
    }

  if (volume != d->volume)
    {
      d->volume = volume;
      app_changed(d);
    }
}

static void app_volume_send(FAR struct netradio_app_s *d);

/* SetMediaVolume answered: a step made meanwhile asked for now; else the
 * volume in effect shown, as Audio answered (refused: as its topic says)
 */

static void app_volume_set(FAR struct pnut_audio_client_s *client,
                           int status,
                           FAR const pnut_audio_volume_reply_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct netradio_app_s *d = arg;

  d->volume_busy = false;
  if (d->volume != d->volume_asked)
    {
      app_volume_send(d);
      return;
    }

  if (status == PNUT_STATUS_OK && out != NULL)
    {
      app_volume_show(d, out->volume);
      return;
    }

  pnut_log(&d->module, PNUT_LOG_WARNING, "volume refused: %d", status);
  if (d->info_known)
    {
      app_volume_show(d, d->info.volume_media);
    }
}

/* The volume Playing shows asked of Audio, without waiting (its answer
 * comes to the loop); one request at a time
 */

static void app_volume_send(FAR struct netradio_app_s *d)
{
  pnut_audio_volume_request_t in;
  int ret;

  if (d->volume_busy)
    {
      return;                     /* Asked for once Audio answers */
    }

  memset(&in, 0, sizeof(in));
  in.volume = d->volume;
  ret = pnut_audio_set_media_volume(&d->audio, &in, APP_TIMEOUT,
                                    app_volume_set, d);
  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "volume not asked: %d", ret);
      if (d->info_known)
        {
          app_volume_show(d, d->info.volume_media);
        }

      return;
    }

  pnut_log(&d->module, PNUT_LOG_DEBUG, "volume %u asked",
           (unsigned int)in.volume);
  d->volume_busy  = true;
  d->volume_asked = d->volume;
}

/* The owner stepped the volume: the system UI drew it, so it is kept as
 * Playing shows it (and as the Show sent has it, so that it is not sent
 * back), then asked of Audio
 */

static void app_volume_stepped(FAR struct netradio_app_s *d,
                               uint32_t volume)
{
  FAR pnut_ui_detail_t *was = &d->sent.content.detail;
  int i;

  d->volume = volume < NETRADIO_VOLUME_MAX ? volume : NETRADIO_VOLUME_MAX;
  if (d->sent.screen == NETRADIO_SCR_PLAYING &&
      d->sent.which_content == PNUT_UI_SHOW_REQUEST_DETAIL_TAG)
    {
      for (i = 0; i < was->items_count; i++)
        {
          if (was->items[i].id == NETRADIO_ITEM_VOLUME &&
              was->items[i].which_value == PNUT_UI_ITEM_LEVEL_TAG)
            {
              was->items[i].value.level.value = d->volume;
            }
        }
    }

  app_volume_send(d);
}

/****************************************************************************
 * Favourites
 ****************************************************************************/

/* A station added to the favourites: whether it was (not if it was one
 * already, or they are full: a sheet says so)
 */

static bool app_add(FAR struct netradio_app_s *d,
                    FAR const struct netradio_station_s *st)
{
  FAR struct netradio_list_s *l =
    netradio_app_list(d, NETRADIO_VIEW_FAVOURITES);

  if (st->url[0] == '\0' ||
      netradio_store_find(l->st, l->count, st->url) >= 0)
    {
      return false;
    }

  if (l->count >= NETRADIO_FAVOURITES)
    {
      netradio_app_build_full(d);
      d->asking = NETRADIO_SCR_SHEET;
      if (pnut_ui_show(&d->ui, &d->show, APP_TIMEOUT, app_done, d) < 0)
        {
          d->asking = 0;
        }

      return false;
    }

  l->st[l->count++] = *st;
  app_save_favs(d);
  return true;
}

/* The favourites' count in the views of the list on top, without showing
 * the list again (which would lose the owner's place in it)
 */

static void app_count(FAR struct netradio_app_s *d)
{
  FAR pnut_ui_update_request_t *up = &d->update;

  memset(up, 0, sizeof(*up));
  up->screen = d->screen;
  up->which_change = PNUT_UI_UPDATE_REQUEST_VIEWS_TAG;
  netradio_app_views(d, &up->change.views);
  if (pnut_ui_update(&d->ui, up, APP_TIMEOUT, app_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "count not shown");
      memset(&d->sent, 0, sizeof(d->sent));
      return;
    }

  d->sent.views = up->change.views;   /* The Show as it now stands */
}

static void app_remove(FAR struct netradio_app_s *d, FAR const char *url)
{
  FAR struct netradio_list_s *l =
    netradio_app_list(d, NETRADIO_VIEW_FAVOURITES);
  int i = netradio_store_find(l->st, l->count, url);

  if (i < 0)
    {
      return;
    }

  memmove(&l->st[i], &l->st[i + 1], (l->count - i - 1) * sizeof(l->st[0]));
  l->count--;
  app_save_favs(d);
}

/****************************************************************************
 * The owner's place
 ****************************************************************************/

static void app_put32(FAR uint8_t *p, uint32_t v)
{
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16);
  p[3] = (uint8_t)(v >> 24);
}

static uint32_t app_get32(FAR const uint8_t *p)
{
  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
         (uint32_t)p[3] << 24;
}

/* Its place, for the system UI to give back if the app is stopped behind:
 * the view, the screen, the row focused, the search's words
 */

static void app_place(FAR struct netradio_app_s *d)
{
  FAR pnut_ui_resume_request_t *in = &d->resume;
  FAR uint8_t *p = in->token.bytes;
  size_t len = strlen(d->words);

  if (!d->welcomed)
    {
      return;
    }

  memset(in, 0, sizeof(*in));
  p[0] = APP_TOKEN;
  p[1] = d->view;
  p[2] = d->screen;
  app_put32(p + 3, d->focus[d->view]);
  memcpy(p + APP_TOKEN_HEAD, d->words, len + 1);
  in->token.size = APP_TOKEN_HEAD + len + 1;
  if (pnut_ui_resume(&d->ui, in, APP_TIMEOUT, app_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "place not kept");
    }
}

/* The place from the resume token: false for one that does not hold */

static bool app_unplace(FAR struct netradio_app_s *d,
                        FAR const pnut_ui_welcome_token_t *t)
{
  FAR const char *words = (FAR const char *)t->bytes + APP_TOKEN_HEAD;
  size_t len;

  if (t->size <= APP_TOKEN_HEAD || t->bytes[0] != APP_TOKEN ||
      t->bytes[1] < 1 || t->bytes[1] > NETRADIO_VIEWS ||
      t->bytes[2] < 1 || t->bytes[2] > NETRADIO_SCR_PLAYING)
    {
      return false;
    }

  len = strnlen(words, t->size - APP_TOKEN_HEAD);
  if (len == t->size - APP_TOKEN_HEAD || len >= sizeof(d->words))
    {
      return false;
    }

  d->view   = t->bytes[1];
  d->screen = t->bytes[2];
  d->focus[d->view] = app_get32(t->bytes + 3);
  memcpy(d->words, words, len + 1);
  strlcpy(d->draft, d->words, sizeof(d->draft));
  return true;
}

/****************************************************************************
 * The events
 ****************************************************************************/

/* Whether Audio's stream plays now, for the first screen and Now playing:
 * one of another handle than the one asked for is shown as playing too,
 * its station not known, what came of the request before forgotten
 * (asked before the app kept its handle, it is that one; unless Audio
 * refused that request)
 */

static bool app_playing_now(FAR struct netradio_app_s *d)
{
  if (!app_audio_plays(d))
    {
      return false;
    }

  if (!d->asked || d->why != 0 ||
      (d->last.handle != 0 && d->last.handle != d->info.stream))
    {
      memset(&d->last, 0, sizeof(d->last));
      d->why       = 0;
      d->stopping  = false;
      d->stop_owed = false;
      d->over      = 0;
    }

  d->last.handle = d->info.stream;
  d->asked = true;
  d->heard = true;
  return true;
}

/* Welcome: the place it was in, or a stream that plays, or the first
 * view: Favourites when it holds any, else Popular.  A stream it takes for
 * its own needs the internet: asked for.
 */

static void app_welcome(FAR struct netradio_app_s *d,
                        FAR const pnut_ui_welcome_t *w)
{
  if (d->welcomed)
    {
      return;
    }

  d->welcomed = true;
  if (w->reason == PNUT_UI_WELCOME_REASON_RESUMED &&
      app_unplace(d, &w->token) &&
      (d->screen != NETRADIO_SCR_PLAYING || d->asked))
    {
      netradio_app_go(d, d->screen);
    }
  else
    {
      d->view = netradio_app_list(d, NETRADIO_VIEW_FAVOURITES)->count > 0 ?
                NETRADIO_VIEW_FAVOURITES : NETRADIO_VIEW_POPULAR;
      d->unheard = !d->info_known;
      netradio_app_go(d, app_playing_now(d) ? NETRADIO_SCR_PLAYING :
                                              d->view);
    }

  app_ask_stream(d);
}

/* Now playing: Playing shown for the station last asked for while its
 * stream plays or connects (Audio's answer may come before its topic
 * tells of it); else for the stream Audio plays now if it plays one
 * (taken as when the app starts: one of another handle is a station not
 * known, and asked about); else for the station last asked for, stopped
 */

static void app_now(FAR struct netradio_app_s *d)
{
  if (!netradio_app_active(d))
    {
      app_playing_now(d);
    }

  if (d->asked)
    {
      netradio_app_go(d, NETRADIO_SCR_PLAYING);
    }

  app_ask_stream(d);
}

/* Back: Playing to its view; the Form to the results, if any; a view's
 * screen leaves (a search being read back to the Form)
 */

static void app_back(FAR struct netradio_app_s *d)
{
  FAR struct netradio_list_s *results =
    netradio_app_list(d, NETRADIO_VIEW_SEARCH);

  switch (d->screen)
    {
      case NETRADIO_SCR_PLAYING:
        netradio_app_go(d, d->view);
        break;

      case NETRADIO_SCR_FORM:
        if (results->state == NETRADIO_LIST_LOADED && d->words[0] != '\0')
          {
            netradio_app_go(d, NETRADIO_SCR_SEARCH);
          }
        else
          {
            app_leave(d);
          }

        break;

      case NETRADIO_SCR_SEARCH:
        if (d->shown == NETRADIO_SHOWN_BUSY)
          {
            app_cancel(d);
            results->state = NETRADIO_LIST_NONE;
            netradio_app_go(d, NETRADIO_SCR_FORM);
            break;
          }

        app_leave(d);
        break;

      default:
        app_leave(d);
        break;
    }
}

/* The search's words, submitted: read at once */

static void app_search(FAR struct netradio_app_s *d, FAR const char *text)
{
  FAR struct netradio_list_s *l = netradio_app_list(d, NETRADIO_VIEW_SEARCH);
  size_t len;

  while (*text == ' ')
    {
      text++;
    }

  netradio_name_cut(text, d->words, sizeof(d->words));
  len = strlen(d->words);
  while (len > 0 && d->words[len - 1] == ' ')
    {
      d->words[--len] = '\0';
    }

  strlcpy(d->draft, d->words, sizeof(d->draft));
  if (len == 0)
    {
      netradio_app_go(d, NETRADIO_SCR_FORM);
      return;
    }

  l->state = NETRADIO_LIST_NONE;
  l->count = 0;
  d->view  = NETRADIO_VIEW_SEARCH;
  d->focus[NETRADIO_VIEW_SEARCH] = 0;
  netradio_app_go(d, NETRADIO_SCR_SEARCH);
}

/* A view's screen: its list's rows and options, or its Empty's action */

static void app_view_input(FAR struct netradio_app_s *d,
                           FAR const pnut_ui_input_t *in)
{
  FAR struct netradio_list_s *l = netradio_app_list(d, d->screen);
  int i = (int)in->row - 1;

  if (d->shown == NETRADIO_SHOWN_LIST)
    {
      if (in->row != 0 && (i < 0 || i >= l->count))
        {
          return;
        }

      if (in->row != 0)
        {
          d->focus[d->screen] = in->row;
        }

      switch (in->action)
        {
          case PNUT_UI_INPUT_ACTION_ROW_OPENED:

            /* The row marked playing: Playing, not asked again */

            if (in->row != 0 && netradio_app_active(d) &&
                strcmp(l->st[i].url, d->last.station.url) == 0)
              {
                netradio_app_go(d, NETRADIO_SCR_PLAYING);
              }
            else if (in->row != 0)
              {
                app_play(d, &l->st[i]);
              }

            return;

          case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
            if (in->option == NETRADIO_OPT_NOW)
              {
                app_now(d);
                return;
              }
            else if (in->option == NETRADIO_OPT_ADD && in->row != 0)
              {
                if (app_add(d, &l->st[i]))
                  {
                    app_count(d);
                  }

                return;
              }
            else if (in->option == NETRADIO_OPT_REMOVE && in->row != 0)
              {
                app_remove(d, l->st[i].url);
                if (d->focus[d->screen] > (uint32_t)l->count)
                  {
                    d->focus[d->screen] = l->count;
                  }
              }
            else if (in->option == NETRADIO_OPT_REFRESH)
              {
                l->state = NETRADIO_LIST_NONE;
              }
            else if (in->option == NETRADIO_OPT_SEARCH)
              {
                netradio_app_go(d, NETRADIO_SCR_FORM);
                return;
              }

            if (d->asking == 0)
              {
                netradio_app_go(d, d->screen);
              }

            return;

          default:
            return;
        }
    }

  if (in->action == PNUT_UI_INPUT_ACTION_OPTION_CHOSEN &&
      in->option == NETRADIO_OPT_NOW && d->shown != NETRADIO_SHOWN_BUSY)
    {
      app_now(d);
      return;
    }

  if (in->action != PNUT_UI_INPUT_ACTION_MIDDLE)
    {
      return;
    }

  switch (d->shown)
    {
      case NETRADIO_SHOWN_FAILED:
        l->state = NETRADIO_LIST_NONE;
        netradio_app_go(d, d->screen);
        break;

      case NETRADIO_SHOWN_NONE:
        if (d->screen == NETRADIO_SCR_FAVOURITES)
          {
            d->view = NETRADIO_VIEW_POPULAR;
            netradio_app_go(d, NETRADIO_SCR_POPULAR);
          }
        else if (d->screen == NETRADIO_SCR_SEARCH)
          {
            netradio_app_go(d, NETRADIO_SCR_FORM);
          }
        else
          {
            l->state = NETRADIO_LIST_NONE;
            netradio_app_go(d, d->screen);
          }

        break;

      default:
        break;
    }
}

static void app_playing_input(FAR struct netradio_app_s *d,
                              FAR const pnut_ui_input_t *in)
{
  switch (in->action)
    {
      /* Enter, or the middle softkey, on any of its items (the volume's
       * too): the screen's action, Stop or Play
       */

      case PNUT_UI_INPUT_ACTION_ROW_OPENED:
        if (in->row != 0)
          {
            d->item = in->row;
            app_toggle(d);
          }

        break;

      /* A step of the volume, drawn already: not shown again */

      case PNUT_UI_INPUT_ACTION_VALUE_CHANGED:
        if (in->row == NETRADIO_ITEM_VOLUME &&
            in->which_value == PNUT_UI_INPUT_NUMBER_TAG)
          {
            d->item = in->row;
            app_volume_stepped(d, in->value.number);
          }

        break;

      /* An option, with the item focused (the system UI's row): the
       * Show it leads to focused there
       */

      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
        if (in->row != 0)
          {
            d->item = in->row;
          }

        if (in->option == NETRADIO_OPT_ADD)
          {
            app_add(d, &d->last.station);
          }
        else if (in->option == NETRADIO_OPT_REMOVE)
          {
            app_remove(d, d->last.station.url);
          }
        else if (in->option == NETRADIO_OPT_STOP)
          {
            app_stop_stream(d);
          }

        if (d->asking == 0)
          {
            netradio_app_build(d);
            app_send(d, false);
          }

        break;

      default:
        break;
    }
}

static void app_input(FAR struct netradio_app_s *d,
                      FAR const pnut_ui_input_t *in)
{
  if (in->screen == NETRADIO_SCR_SHEET)
    {
      /* Its OK, or Back: the sheet is gone.  Playing is shown as it is
       * now, if the stream changed under it: the system UI sends no
       * Shown for an app's own sheet
       */

      d->asking = 0;
      app_changed(d);
      return;
    }

  if (in->screen != d->screen)
    {
      return;                     /* About a screen it has left */
    }

  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_VIEW_CHOSEN:
        if (in->view >= 1 && in->view <= NETRADIO_VIEWS)
          {
            d->view = in->view;
            netradio_app_go(d, in->view);
          }

        return;

      case PNUT_UI_INPUT_ACTION_BACK:
        app_back(d);
        return;

      case PNUT_UI_INPUT_ACTION_CANCELLED:
        if (d->shown == NETRADIO_SHOWN_BUSY)
          {
            app_back(d);          /* Busy's Cancel */
          }

        return;

      default:
        break;
    }

  if (d->screen == NETRADIO_SCR_PLAYING)
    {
      app_playing_input(d, in);
    }
  else if (app_root(d->screen))
    {
      app_view_input(d, in);
    }
}

/* A page of a list's rows, always answered */

static void app_page(FAR struct netradio_app_s *d,
                     FAR const pnut_ui_page_needed_t *p)
{
  FAR pnut_ui_rows_request_t *in = &d->rows;
  FAR struct netradio_list_s *l;
  uint32_t i;

  memset(in, 0, sizeof(*in));
  in->screen = p->screen;
  in->first  = p->first;
  if (app_root(p->screen))
    {
      l = netradio_app_list(d, p->screen);
      for (i = p->first; i < (uint32_t)l->count && in->rows_count < APP_ROWS;
           i++)
        {
          netradio_app_row(d, p->screen, i, &in->rows[in->rows_count++]);
        }
    }

  if (pnut_ui_rows(&d->ui, in, APP_TIMEOUT, app_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "rows not sent");
    }
}

static void app_event(FAR struct pnut_ui_client_s *client, int status,
                      FAR const pnut_ui_event_t *ev, FAR void *arg)
{
  FAR struct netradio_app_s *d = arg;

  if (ev == NULL)
    {
      pnut_log(&d->module, PNUT_LOG_INFO, "the system UI ended it: %d",
               status);
      d->ui_open = false;
      d->leaving = true;
      app_cancel(d);
      pnut_loop_stop(d->module.loop, d->ret);
      return;
    }

  pnut_ui_open_credit(client, d->stream, 1);
  appperm_event(&d->perm, ev);
  switch (ev->which_kind)
    {
      case PNUT_UI_EVENT_WELCOME_TAG:
        app_welcome(d, &ev->kind.welcome);
        break;

      case PNUT_UI_EVENT_INPUT_TAG:
        app_input(d, &ev->kind.input);
        break;

      case PNUT_UI_EVENT_PAGE_TAG:
        app_page(d, &ev->kind.page);
        break;

      case PNUT_UI_EVENT_TEXT_TAG:
        if (ev->kind.text.screen == NETRADIO_SCR_FORM &&
            d->screen == NETRADIO_SCR_FORM && !ev->kind.text.live &&
            ev->kind.text.row == NETRADIO_ROW_WORDS)
          {
            /* Enter searches; the row left unsubmitted (Back, the views'
             * menu, Options) only keeps the words, which the Form shows
             * next
             */

            if (ev->kind.text.submitted)
              {
                app_search(d, ev->kind.text.text);
              }
            else
              {
                netradio_name_cut(ev->kind.text.text, d->draft,
                                  sizeof(d->draft));
              }
          }

        break;

      case PNUT_UI_EVENT_SHOWN_TAG:

        /* On top again: its screen shown, as it is now (a sheet over it
         * is gone)
         */

        d->hidden = false;
        d->asking = 0;
        if (d->welcomed)
          {
            memset(&d->sent, 0, sizeof(d->sent));
            netradio_app_go(d, d->screen);
            app_ask_stream(d);
          }

        break;

      case PNUT_UI_EVENT_HIDDEN_TAG:
        d->hidden = true;
        app_tick_stop(d);
        app_place(d);
        break;

      case PNUT_UI_EVENT_STOP_TAG:

        /* Its place given, then it leaves; the stream plays on */

        app_place(d);
        app_leave(d);
        break;

      default:
        break;
    }
}

static void app_opened(FAR struct pnut_ui_client_s *client, int status,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct netradio_app_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_ERROR, "open: %d", status);
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static void app_ui_state(FAR struct pnut_ui_client_s *client,
                         bool connected, FAR void *arg)
{
  FAR struct netradio_app_s *d = arg;
  pnut_ui_open_request_t in;

  if (!connected)
    {
      appperm_lost(&d->perm);
      if (d->ui_open)
        {
          pnut_log(&d->module, PNUT_LOG_INFO, "the system UI went");
          pnut_loop_stop(d->module.loop, 0);
        }

      return;
    }

  d->ui_open = true;
  memset(&in, 0, sizeof(in));
  in.level = APP_LEVEL;
  if (pnut_ui_open(client, &in, APP_CREDIT, APP_TIMEOUT, app_opened,
                   app_event, d, &d->stream) < 0)
    {
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

/* Audio reached (again): a stream refused before a Stop could be sent is
 * stopped now, one taken over asked about anew first
 */

static void app_audio_state(FAR struct pnut_audio_client_s *client,
                            bool connected, FAR void *arg)
{
  if (connected)
    {
      app_ask_stream(arg);
    }
}

/* The audio topic: how the stream goes, and the media volume.  Each
 * message is kept, but Playing and the lists' marks show only the
 * stream, its state, reason, HTTP status and bitrate (and whether the
 * handle asked for was heard of), and the volume: a message that changes
 * none of them, as Audio's once a second about the stream's buffer,
 * builds nothing again (#193).  The volume is taken unless the owner's
 * step is on its way to Audio, whose answer then says it.
 */

static void app_info(FAR struct pnut_audio_info_reader_s *reader,
                     FAR const pnut_audio_info_t *msg, FAR void *arg)
{
  FAR struct netradio_app_s *d = arg;
  uint32_t volume = msg->volume_media < NETRADIO_VOLUME_MAX ?
                    msg->volume_media : NETRADIO_VOLUME_MAX;
  bool heard = d->heard;
  bool first = !d->info_known;
  bool same;

  same = d->info_known &&
         msg->stream == d->info.stream &&
         msg->stream_state == d->info.stream_state &&
         msg->stream_reason == d->info.stream_reason &&
         msg->stream_http == d->info.stream_http &&
         msg->stream_kbps == d->info.stream_kbps;

  if (!d->volume_busy && volume != d->volume)
    {
      d->volume = volume;
      same = false;
    }

  d->info = *msg;
  d->info_known = true;
  if (d->unheard)
    {
      d->unheard = false;
      app_playing_now(d);         /* The screen stays where the owner is */
    }

  if (d->last.handle != 0 && msg->stream == d->last.handle)
    {
      d->heard = true;
    }

  if (!same || d->heard != heard)
    {
      app_changed(d);
    }

  /* A stream of the app's, first heard of after Welcome */

  if (first)
    {
      app_ask_stream(d);
    }
}

/* The network topic: whether Wi-Fi carries traffic; mobile data is no
 * Wi-Fi (the note's veto item 6)
 */

static void app_network(FAR struct pnut_network_info_reader_s *reader,
                        FAR const pnut_network_info_t *msg, FAR void *arg)
{
  FAR struct netradio_app_s *d = arg;
  bool wifi = msg->link == PNUT_NETWORK_INFO_LINK_WIFI;

  if (wifi == d->wifi)
    {
      return;
    }

  d->wifi = wifi;
  pnut_log(&d->module, PNUT_LOG_INFO, "wifi %s", wifi ? "up" : "down");
  if (d->welcomed && !d->hidden && !d->leaving && d->asking == 0)
    {
      netradio_app_go(d, d->screen);
    }
}

static int app_start(FAR struct pnut_module_s *module,
                     FAR struct pnut_loop_s *loop)
{
  FAR struct netradio_app_s *d = (FAR struct netradio_app_s *)module;
  FAR struct netradio_list_s *favs =
    netradio_app_list(d, NETRADIO_VIEW_FAVOURITES);
  int ret;

  /* Its files: the favourites, the station last asked for */

  ret = netradio_store_read(d->favs_path, favs->st, NETRADIO_FAVOURITES);
  if (ret < 0 && ret != -ENOENT)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "favourites not read: %d",
               ret);
    }

  favs->count = ret > 0 ? ret : 0;
  favs->state = NETRADIO_LIST_LOADED;
  d->asked = netradio_store_read_last(d->last_path, &d->last) == OK;
  d->heard = true;                /* Asked before: as the topic says */

  d->job.owner = d;
  d->job.ready = netradio_dir_init(&d->job.dir) == OK;

  ret = pnut_ui_connect(loop, NETRADIO_APP_UI, app_ui_state, d, &d->ui);
  if (ret < 0)
    {
      return ret;
    }

  ret = pnut_audio_connect(loop, NETRADIO_APP_AUDIO, app_audio_state, d,
                           &d->audio);
  if (ret < 0)
    {
      pnut_ui_disconnect(&d->ui);
      return ret;
    }

  if (pnut_audio_info_subscribe(loop, app_info, d, &d->info_reader) >= 0)
    {
      d->info_open = true;
    }

  if (pnut_network_info_subscribe(loop, app_network, d,
                                  &d->net_reader) >= 0)
    {
      d->net_open = true;
    }

  pnut_module_ready(module);
  return 0;
}

static void app_stop(FAR struct pnut_module_s *module,
                     FAR struct pnut_loop_s *loop)
{
  FAR struct netradio_app_s *d = (FAR struct netradio_app_s *)module;

  app_tick_stop(d);
  app_cancel(d);
  if (d->info_open)
    {
      pnut_audio_info_unsubscribe(&d->info_reader);
      d->info_open = false;
    }

  if (d->net_open)
    {
      pnut_network_info_unsubscribe(&d->net_reader);
      d->net_open = false;
    }

  pnut_audio_disconnect(&d->audio);
  pnut_ui_disconnect(&d->ui);

  /* A reading still running keeps its client: the loop's destroy waits
   * for it, and the program's end frees what is left
   */

  if (d->job.ready && !d->job.running)
    {
      netradio_dir_deinit(&d->job.dir);
      d->job.ready = false;
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void netradio_app_go(FAR struct netradio_app_s *d, uint8_t screen)
{
  FAR struct netradio_list_s *l;

  /* Search without words is its Form */

  if (screen == NETRADIO_SCR_SEARCH && d->words[0] == '\0')
    {
      screen = NETRADIO_SCR_FORM;
    }

  /* Playing from another screen: its focus on the state */

  if (screen == NETRADIO_SCR_PLAYING && d->screen != NETRADIO_SCR_PLAYING)
    {
      d->item = 0;
    }

  d->screen = screen;
  d->asking = 0;

  /* A view's list read when it is shown and not read yet */

  if (app_root(screen) && screen != NETRADIO_SCR_FAVOURITES && d->wifi &&
      !d->leaving)
    {
      l = netradio_app_list(d, screen);
      if (l->state == NETRADIO_LIST_NONE)
        {
          app_load(d, screen);
        }
      else if (l->state == NETRADIO_LIST_DENIED)
        {
          app_ask_internet(d);    /* What it says stays till then */
        }
    }

  app_tick_arm(d);
  if (!d->welcomed || d->hidden || d->leaving)
    {
      return;
    }

  netradio_app_build(d);
  app_send(d, false);
}

void netradio_app_init(FAR struct netradio_app_s *d)
{
  int i;

  memset(d, 0, sizeof(*d));
  d->module.name  = "netradio-app";
  d->module.start = app_start;
  d->module.stop  = app_stop;
  appperm_init(&d->perm, &d->ui, app_permitted, d);
  d->view         = NETRADIO_VIEW_POPULAR;
  d->screen       = NETRADIO_SCR_POPULAR;
  d->favs_path    = NETRADIO_FAVS_PATH;
  d->last_path    = NETRADIO_LAST_PATH;
  d->lookup       = NETRADIO_LOOKUP;
  d->fallback     = NETRADIO_FALLBACK;
  d->now          = app_now_ms;
  for (i = 0; i < NETRADIO_VIEWS; i++)
    {
      d->lists[i].state = NETRADIO_LIST_NONE;
    }
}
