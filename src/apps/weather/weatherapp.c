/****************************************************************************
 * pnut-os/src/apps/weather/weatherapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Weather app (RFC 0037; the note of 2026-12-18), org.pnut.weather: its
 * connections, the topics, the events, and what it asks for.  Its screens
 * are built in weatherapp_show.c and weatherapp_now.c.
 *
 * What a place needs comes one thing after the other (app_refresh()), each
 * asked for just before its first use, and each answer goes on from where
 * it stopped: for Here, the owner's yes to the rough location, then the
 * position; the owner's yes to the internet; a link; then the forecast,
 * when the one kept is older than an hour.  Whatever is missing is said on
 * the screen, and the last good forecast stays there meanwhile.
 *
 * It logs neither a position, a place's name nor a search's words.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/msg.h>
#include <pnut/worker.h>

#include "dates.h"
#include "weather_rules.h"
#include "weather_words.h"
#include "weatherapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define APP_CREDIT      8
#define APP_TIMEOUT     5000      /* A request to the system UI, ms */
#define APP_LEVEL       6         /* The catalogue level it is built for */
#define APP_ICON_SET    1         /* The icon set with the weather's */

/* Location: a position this recent is as good as a new one, and one is
 * waited for this long at most, seconds; its answer has a little more, and
 * its connection this much, ms
 */

#define APP_POSITION_AGE   1800
#define APP_POSITION_WAIT  60
#define APP_POSITION_CALL  ((APP_POSITION_WAIT + 5) * 1000)
#define APP_LOCATION_WAIT  5000

#define APP_AGAIN_MS    1000      /* The loop's jobs all taken, or the
                                   * settings not written: again */
#define APP_TRIES       3         /* The settings', then the change is
                                   * undone */

/* The resume token: its form's version, the place, the screen, whether
 * Next 24 hours is tomorrow's, the later day (4 bytes, little-endian), the
 * search's text and its NUL
 */

#define APP_TOKEN       1
#define APP_TOKEN_HEAD  8

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* The settings' write, a job's own: d the loop's */

struct weatherapp_save_s
{
  FAR struct weatherapp_s *d;
  FAR const char *dir;
  struct weather_prefs_s prefs;
  int ret;
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void app_sync(FAR struct weatherapp_s *d);
static void app_go_on(FAR struct weatherapp_s *d);
static void app_need(FAR struct weatherapp_s *d, bool force, bool by_hand);
static void app_refresh(FAR struct weatherapp_s *d);
static void app_search(FAR struct weatherapp_s *d);
static void app_save_start(FAR struct weatherapp_s *d);
static void app_locate_stop(FAR struct weatherapp_s *d);
static void app_permitted(int kind, pnut_ui_answer_t answer, FAR void *arg);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int64_t app_utc(FAR void *arg)
{
  return (int64_t)time(NULL);
}

/****************************************************************************
 * The glass: the screen as it should be against the one sent
 ****************************************************************************/

/* A Show or an Update answered.  One refused leaves the glass unknown: the
 * next change is a whole Show.
 */

static void app_drawn(FAR struct pnut_ui_client_s *client, int status,
                      FAR const pnut_ui_reply_t *out,
                      FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct weatherapp_s *d = arg;
  bool update = d->update.screen != 0;

  d->sending = false;
  d->update.screen = 0;
  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "ui refused: %d, %u", status,
               err != NULL ? (unsigned)err->code : 0);
      d->drawn = false;
      if (!update)
        {
          return;                 /* Not sent again until something is new */
        }
    }

  app_sync(d);
}

/* Whether what differs can be changed in its place, the owner's focus and
 * page kept: the same screen, with the same options, and in it the same
 * items or rows, by their ids, a headline or none, a chart or none; an item
 * without an id is not replaced
 */

static bool app_same(FAR const pnut_ui_show_request_t *now,
                     FAR const pnut_ui_show_request_t *was)
{
  int i;

  if (now->screen != was->screen ||
      now->which_content != was->which_content ||
      now->has_views != was->has_views ||
      now->options_count != was->options_count ||
      memcmp(now->options, was->options, sizeof(now->options)) != 0)
    {
      return false;
    }

  if (now->which_content == PNUT_UI_SHOW_REQUEST_DETAIL_TAG)
    {
      FAR const pnut_ui_detail_t *a = &now->content.detail;
      FAR const pnut_ui_detail_t *b = &was->content.detail;

      if (a->has_headline != b->has_headline ||
          a->has_chart != b->has_chart)
        {
          return false;
        }

      for (i = 0; i < a->items_count && i < b->items_count; i++)
        {
          if (a->items[i].id != b->items[i].id ||
              (a->items[i].id == 0 &&
               memcmp(&a->items[i], &b->items[i], sizeof(a->items[i])) != 0))
            {
              return false;
            }
        }

      return a->items_count == b->items_count;
    }

  if (now->which_content == PNUT_UI_SHOW_REQUEST_LIST_TAG)
    {
      FAR const pnut_ui_list_t *a = &now->content.list;
      FAR const pnut_ui_list_t *b = &was->content.list;

      for (i = 0; i < a->rows_count && i < b->rows_count; i++)
        {
          if (a->rows[i].id != b->rows[i].id)
            {
              return false;
            }
        }

      return a->rows_count == b->rows_count;
    }

  return now->which_content == PNUT_UI_SHOW_REQUEST_FORM_TAG ||
         memcmp(&now->content, &was->content, sizeof(now->content)) == 0;
}

/* The next change to make on the glass: 0 for none, -1 for a whole Show, 1
 * for one made in its place, which is then in d->update, and in sent as if
 * taken: the title, the views, the header's tag, the middle softkey, the
 * headline, the chart, whose window the owner moved to stays, an item or a
 * row
 */

static int app_differs(FAR struct weatherapp_s *d)
{
  FAR pnut_ui_show_request_t *now = &d->show;
  FAR pnut_ui_show_request_t *was = &d->sent;
  FAR pnut_ui_update_request_t *up = &d->update;
  int i;

  was->focus = now->focus;        /* The owner's since: not a change */
  if (memcmp(now, was, sizeof(*now)) == 0)
    {
      return 0;
    }

  if (!app_same(now, was))
    {
      return -1;
    }

  memset(up, 0, sizeof(*up));
  up->screen = now->screen;
  if (strcmp(now->title, was->title) != 0)
    {
      up->which_change = PNUT_UI_UPDATE_REQUEST_TITLE_TAG;
      strlcpy(up->change.title, now->title, sizeof(up->change.title));
      memcpy(was->title, now->title, sizeof(was->title));
      return 1;
    }

  if (memcmp(&now->views, &was->views, sizeof(now->views)) != 0)
    {
      up->which_change = PNUT_UI_UPDATE_REQUEST_VIEWS_TAG;
      up->change.views = now->views;
      was->views = now->views;
      return 1;
    }

  if (memcmp(&now->tag, &was->tag, sizeof(now->tag)) != 0)
    {
      up->which_change = PNUT_UI_UPDATE_REQUEST_TAG_TAG;
      up->change.tag = now->tag;
      was->has_tag = now->has_tag;
      was->tag = now->tag;
      return 1;
    }

  if (strcmp(now->middle, was->middle) != 0 ||
      now->middle_off != was->middle_off)
    {
      up->which_change = PNUT_UI_UPDATE_REQUEST_MIDDLE_TAG;
      strlcpy(up->change.middle.label, now->middle,
              sizeof(up->change.middle.label));
      up->change.middle.off = now->middle_off;
      memcpy(was->middle, now->middle, sizeof(was->middle));
      was->middle_off = now->middle_off;
      return 1;
    }

  if (now->which_content == PNUT_UI_SHOW_REQUEST_DETAIL_TAG &&
      memcmp(&now->content.detail.headline, &was->content.detail.headline,
             sizeof(now->content.detail.headline)) != 0)
    {
      up->which_change = PNUT_UI_UPDATE_REQUEST_HEADLINE_TAG;
      up->change.headline = now->content.detail.headline;
      was->content.detail.headline = now->content.detail.headline;
      return 1;
    }

  if (now->which_content == PNUT_UI_SHOW_REQUEST_DETAIL_TAG &&
      memcmp(&now->content.detail.chart, &was->content.detail.chart,
             sizeof(now->content.detail.chart)) != 0)
    {
      up->which_change = PNUT_UI_UPDATE_REQUEST_CHART_TAG;
      up->change.chart = now->content.detail.chart;
      was->content.detail.chart = now->content.detail.chart;
      return 1;
    }

  for (i = 0; now->which_content == PNUT_UI_SHOW_REQUEST_DETAIL_TAG &&
              i < now->content.detail.items_count; i++)
    {
      FAR pnut_ui_item_t *a = &now->content.detail.items[i];
      FAR pnut_ui_item_t *b = &was->content.detail.items[i];

      if (memcmp(a, b, sizeof(*a)) != 0)
        {
          up->which_change = PNUT_UI_UPDATE_REQUEST_ITEM_TAG;
          up->change.item  = *a;
          *b = *a;
          return 1;
        }
    }

  for (i = 0; now->which_content == PNUT_UI_SHOW_REQUEST_LIST_TAG &&
              i < now->content.list.rows_count; i++)
    {
      FAR pnut_ui_row_t *a = &now->content.list.rows[i];
      FAR pnut_ui_row_t *b = &was->content.list.rows[i];

      if (memcmp(a, b, sizeof(*a)) != 0)
        {
          up->which_change = PNUT_UI_UPDATE_REQUEST_ROW_TAG;
          up->change.row   = *a;
          *b = *a;
          return 1;
        }
    }

  for (i = 0; now->which_content == PNUT_UI_SHOW_REQUEST_FORM_TAG &&
              i < now->content.form.rows_count; i++)
    {
      FAR pnut_ui_form_row_t *a = &now->content.form.rows[i];
      FAR pnut_ui_form_row_t *b = &was->content.form.rows[i];

      if (memcmp(a, b, sizeof(*a)) != 0)
        {
          up->which_change    = PNUT_UI_UPDATE_REQUEST_FORM_ROW_TAG;
          up->change.form_row = *a;
          *b = *a;
          return 1;
        }
    }

  return -1;
}

/* A change was undone, and there is room to say so: no other sheet, the
 * app's or a permission's
 */

static bool app_tells(FAR const struct weatherapp_s *d)
{
  int i;

  for (i = 0; i < APPPERM_KINDS; i++)
    {
      if (d->perms[i] == WEATHERAPP_PERM_ASKED ||
          d->perms[i] == WEATHERAPP_PERM_AGAIN)
        {
          return false;
        }
    }

  return d->untold && d->sheet == 0;
}

/* The glass brought to what the state says, a request at a time: the
 * screen's changes in place, or all of it; then the sheet over it.  A
 * sheet the app takes back goes with a Show of the screen, which has no
 * other way.
 */

static void app_sync(FAR struct weatherapp_s *d)
{
  int differs = -1;
  int ret;

  if (!d->welcomed || d->hidden || d->leaving || d->sending)
    {
      return;
    }

  if (app_tells(d))
    {
      d->untold = false;
      d->sheet  = WEATHERAPP_NOTE;
      d->about  = WEATHERAPP_NOTE_SAVE;
    }

  weatherapp_build(d);
  if (d->drawn && (d->sheet_up == 0 || d->sheet_up == d->sheet))
    {
      differs = app_differs(d);
    }

  if (differs > 0)
    {
      ret = pnut_ui_update(&d->ui, &d->update, APP_TIMEOUT, app_drawn, d);
    }
  else if (differs < 0)
    {
      d->update.screen = 0;
      ret = pnut_ui_show(&d->ui, &d->show, APP_TIMEOUT, app_drawn, d);
      d->sent     = d->show;
      d->drawn    = true;
      d->sheet_up = 0;
    }
  else if (d->sheet != 0 && d->sheet_up == 0)
    {
      weatherapp_build_sheet(d);
      d->update.screen = 0;
      ret = pnut_ui_show(&d->ui, &d->show, APP_TIMEOUT, app_drawn, d);
      d->sheet_up = d->sheet;
    }
  else
    {
      return;
    }

  d->sending = ret >= 0;
  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "not drawn: %d", ret);
      d->drawn = false;
    }
}

/* Another screen, from its first row but where the owner left it */

static void app_go(FAR struct weatherapp_s *d, uint8_t screen)
{
  d->screen = screen;
  d->sheet  = 0;
  if (screen == WEATHERAPP_DAYS)
    {
      d->ndays = WEATHER_DAYS;    /* As many as there are, from now on */
    }

  app_sync(d);
}

static void app_sheet(FAR struct weatherapp_s *d, uint8_t sheet,
                      uint8_t about)
{
  d->sheet = sheet;
  d->about = about;
  if (d->sheet_up == sheet)
    {
      d->sheet_up = 0;            /* Closed as it was answered */
    }

  app_sync(d);
}

static void app_note(FAR struct weatherapp_s *d, uint8_t note)
{
  app_sheet(d, WEATHERAPP_NOTE, note);
}

/****************************************************************************
 * Timers
 ****************************************************************************/

static void app_cancel_timer(FAR struct weatherapp_s *d,
                             FAR struct pnut_timer_s **timer)
{
  if (*timer != NULL)
    {
      pnut_timer_cancel(d->module.loop, *timer);
      *timer = NULL;
    }
}

/* The forecast's next hour came, or the place's next day: what is said of
 * now, or of tomorrow, has changed
 */

static void app_tick(FAR struct weatherapp_s *d);

static void app_ticked(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct weatherapp_s *d = arg;

  d->tick = NULL;
  app_sync(d);
  app_tick(d);
}

static void app_tick(FAR struct weatherapp_s *d)
{
  FAR const struct weather_s *w = &weatherapp_spot(d)->w;
  int64_t now = weatherapp_clock(d);
  int64_t day;
  int64_t in;

  app_cancel_timer(d, &d->tick);
  if (!d->welcomed || d->hidden || d->leaving ||
      weatherapp_age(d) == WEATHER_AGE_NONE)
    {
      return;
    }

  /* A second past it, so that a timer a little early finds it come */

  in = WEATHER_HOUR - ((now - w->start) % WEATHER_HOUR + WEATHER_HOUR) %
                      WEATHER_HOUR + 1;

  /* A day there may start within an hour of the forecast's: by a quarter,
   * at UTC+5:45
   */

  day = weather_tomorrow(w, now) - now + 1;
  in  = day > 0 && day < in ? day : in;
  if (pnut_timer_start(d->module.loop, (uint32_t)in * 1000, 0, app_ticked,
                       d, &d->tick) < 0)
    {
      d->tick = NULL;
      pnut_log(&d->module, PNUT_LOG_WARNING, "no hour's timer");
    }
}

/* The jobs were all taken, or the settings not written: tried again */

static void app_again_due(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct weatherapp_s *d = arg;

  d->again = NULL;
  app_save_start(d);
  app_refresh(d);
}

static void app_again(FAR struct weatherapp_s *d)
{
  if (d->again == NULL &&
      pnut_timer_start(d->module.loop, APP_AGAIN_MS, 0, app_again_due, d,
                       &d->again) < 0)
    {
      d->again = NULL;
    }
}

/****************************************************************************
 * The places and settings, written by a job
 ****************************************************************************/

/* The fetch under way let go of, for another or for none.  A forecast that
 * is all there, only its file not written yet, is the place's all the same:
 * the file will have it.
 */

static void app_unfetch(FAR struct weatherapp_s *d)
{
  FAR const struct weather_s *w = weather_fetch_whole(&d->fetch);

  if (w != NULL && d->fetching != WEATHERAPP_NO_FETCH)
    {
      d->spots[d->fetching].w    = *w;
      d->spots[d->fetching].fail = WEATHER_OK;
      if (d->fetching == d->place)
        {
          d->tried = true;
          d->force = false;
        }
    }

  weather_fetch_cancel(&d->fetch);
  d->fetching = WEATHERAPP_NO_FETCH;
}

/* What the app has of a place forgotten */

static void app_forget(FAR struct weatherapp_s *d, uint8_t id)
{
  if (d->fetching == id)
    {
      app_unfetch(d);
    }

  memset(&d->spots[id], 0, sizeof(d->spots[id]));
  weather_clear(&d->spots[id].w);
  if (id == WEATHER_HERE)
    {
      app_locate_stop(d);
      d->here_known = false;
      d->locate     = false;
      d->unplaced   = false;
      d->loc        = WEATHERAPP_LOC_NONE;
    }
}

/* The place shown is none of the owner's any more: another is, from its Now
 * where the screen is one of a forecast's.  Whether it is so.
 */

static bool app_replace(FAR struct weatherapp_s *d)
{
  if (weather_prefs_has(&d->prefs, d->place) ||
      (d->place == WEATHER_HERE && d->prefs.count == 0))
    {
      return false;
    }

  d->place = d->prefs.here || d->prefs.count == 0 ?
             WEATHER_HERE : d->prefs.places[0].id;
  if (d->screen <= WEATHERAPP_DAY)
    {
      d->screen = WEATHERAPP_NOW;
      d->drawn  = false;
      d->focus[WEATHERAPP_NOW] = 0;
    }

  app_need(d, false, false);
  return true;
}

/* The file written, on the worker or after the loop; then the forecasts of
 * no place in it removed, whichever they are: a place's goes only once the
 * place is gone for good, and one left by a change undone, or by the power
 * lost here, goes with the next
 */

static int app_write(FAR const char *dir,
                     FAR const struct weather_prefs_s *prefs)
{
  int ret = weather_store_write_prefs(dir, prefs);
  int id;

  for (id = 0; ret == OK && id <= WEATHER_PLACES; id++)
    {
      if (!weather_prefs_has(prefs, id))
        {
          weather_store_remove(dir, id);
        }
    }

  return ret;
}

static void app_save_run(FAR void *arg)
{
  FAR struct weatherapp_save_s *save = arg;

  save->ret = app_write(save->dir, &save->prefs);
}

/* The file could not be written, time after time: everything is as the file
 * has it, so that the owner sees what the next start would show, and they
 * are told
 */

static void app_undo(FAR struct weatherapp_s *d)
{
  bool here = d->prefs.here;
  bool other = d->place == WEATHER_HERE && !here;
  FAR const struct weather_place_s *now;
  FAR const struct weather_place_s *was;
  int id;

  /* A place that is not saved after all, or had another's id: the one shown
   * is then that other one, which has no forecast here
   */

  for (id = 1; id <= WEATHER_PLACES; id++)
    {
      now = weather_prefs_find(&d->prefs, id);
      was = weather_prefs_find(&d->kept, id);
      if (now != NULL &&
          (was == NULL || now->lat != was->lat || now->lon != was->lon))
        {
          app_forget(d, id);
          other = other || id == d->place;
        }
    }

  if (here && !d->kept.here)
    {
      app_forget(d, WEATHER_HERE);
    }

  if (!here && d->kept.here)
    {
      d->held = true;             /* Their last word was no */
    }

  d->prefs   = d->kept;
  d->unsaved = false;
  d->tries   = 0;
  d->untold  = true;
  if (!app_replace(d) && other)
    {
      app_need(d, false, false);  /* Another place, or Here on again */
    }

  app_go_on(d);
}

static void app_save_done(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct weatherapp_save_s *save = arg;
  FAR struct weatherapp_s *d = save->d;
  int ret = save->ret;
  int id;

  d->saving = false;
  if (ret == OK)
    {
      d->kept  = save->prefs;
      d->tries = 0;
    }

  free(save);
  if (ret == OK)
    {
      for (id = 0; id <= WEATHER_PLACES; id++)
        {
          if (!weather_prefs_has(&d->kept, id) &&
              !weather_prefs_has(&d->prefs, id))
            {
              app_forget(d, id);
            }
        }

      app_save_start(d);
      return;
    }

  pnut_log(&d->module, PNUT_LOG_WARNING, "settings not saved: %d", ret);
  d->unsaved = true;
  if (d->leaving)
    {
      return;                     /* weatherapp_finish() tries once more */
    }

  if (++d->tries < APP_TRIES)
    {
      app_again(d);
    }
  else
    {
      app_undo(d);
    }
}

static void app_save_start(FAR struct weatherapp_s *d)
{
  FAR struct weatherapp_save_s *save;

  if (d->saving || !d->unsaved)
    {
      return;
    }

  save = calloc(1, sizeof(*save));
  if (save != NULL)
    {
      save->d     = d;
      save->dir   = d->dir;
      save->prefs = d->prefs;
      if (pnut_job_submit_drop(d->module.loop, app_save_run, app_save_done,
                               free, save) >= 0)
        {
          d->saving  = true;
          d->unsaved = false;
          return;
        }

      free(save);
    }

  app_again(d);
}

static void app_save(FAR struct weatherapp_s *d)
{
  d->unsaved = true;
  app_save_start(d);
}

/****************************************************************************
 * Permissions
 ****************************************************************************/

static void app_set_perm(FAR struct weatherapp_s *d, int kind, uint8_t perm)
{
  d->perms[kind - APPPERM_INTERNET] = perm;
}

/* What the owner did not answer may be asked again at the next need: they
 * came back to the app, or did by hand what needs it.  In the visit in
 * which they closed the sheet the system UI brings none, and says so at
 * once (RFC 0037).
 */

static void app_ask_again(FAR struct weatherapp_s *d)
{
  int i;

  for (i = 0; i < APPPERM_KINDS; i++)
    {
      if (d->perms[i] == WEATHERAPP_PERM_CLOSED)
        {
          d->perms[i] = WEATHERAPP_PERM_DUE;
        }
    }
}

/* What the place shown needs is not allowed: an update waits for it no
 * longer.  The owner is told why the one they asked for does not come, on a
 * sheet over the forecast there is, unless they said so themselves just now
 * or are at something else already; with no forecast, the screen itself says
 * it.  Whether a sheet says it.
 */

static bool app_without(FAR struct weatherapp_s *d, int kind)
{
  bool tell;

  if (weatherapp_off(d) != kind)
    {
      return false;
    }

  tell = d->force && d->answering != kind && d->sheet == 0 &&
         d->screen <= WEATHERAPP_DAY &&
         weatherapp_age(d) != WEATHER_AGE_NONE;
  d->force = false;
  if (tell)
    {
      app_note(d, kind == APPPERM_INTERNET ? WEATHERAPP_NOTE_INTERNET :
                                             WEATHERAPP_NOTE_POSITION);
    }

  return tell;
}

/* A permission asked, if it can be now: not again while its answer is to
 * come, nor what the owner has refused, or closed the sheet of
 */

static void app_ask(FAR struct weatherapp_s *d, int kind)
{
  uint8_t perm = weatherapp_perm(d, kind);
  int ret;

  if (perm == WEATHERAPP_PERM_DENIED || perm == WEATHERAPP_PERM_CLOSED)
    {
      app_without(d, kind);
      return;
    }

  if (perm != WEATHERAPP_PERM_UNKNOWN && perm != WEATHERAPP_PERM_DUE)
    {
      return;
    }

  /* The screen as it is now first: a new one would close the sheet, which
   * the system UI would then draw once more
   */

  app_set_perm(d, kind, perm == WEATHERAPP_PERM_DUE ?
                        WEATHERAPP_PERM_AGAIN : WEATHERAPP_PERM_ASKED);
  app_sync(d);
  ret = appperm_ask(&d->perm, kind);
  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "permission %d not asked: %d",
               kind, ret);
      app_permitted(kind, PNUT_UI_ANSWER_UI_ANSWER_ASK, d);
    }
}

/* The internet, not allowed so far: asked for again if it may be, but not
 * with no link, when nothing needs it yet
 */

static void app_ask_internet(FAR struct weatherapp_s *d)
{
  if (d->online)
    {
      app_ask(d, APPPERM_INTERNET);
    }
  else
    {
      app_without(d, APPPERM_INTERNET);
    }
}

/* The owner's answer, on the sheet or in Settings: what waited for it goes
 * on, or says why it does not
 */

static void app_permitted(int kind, pnut_ui_answer_t answer, FAR void *arg)
{
  FAR struct weatherapp_s *d = arg;
  uint8_t perm = answer == PNUT_UI_ANSWER_UI_ANSWER_ALLOWED ?
                 WEATHERAPP_PERM_ALLOWED :
                 answer == PNUT_UI_ANSWER_UI_ANSWER_DENIED ?
                 WEATHERAPP_PERM_DENIED : WEATHERAPP_PERM_CLOSED;

  app_set_perm(d, kind, perm);
  if (perm == WEATHERAPP_PERM_ALLOWED)
    {
      d->tried = false;
      if (kind == APPPERM_INTERNET && d->find == WEATHERAPP_FIND_ASKING)
        {
          app_search(d);
        }

      app_refresh(d);
      app_sync(d);
      return;
    }

  /* What is under way ends: a position looked for, of no use without
   * either; a forecast; and for the internet a search
   */

  app_locate_stop(d);

  if (d->fetching != WEATHERAPP_NO_FETCH &&
      (kind == APPPERM_INTERNET || d->fetching == WEATHER_HERE))
    {
      app_unfetch(d);
    }

  if (kind == APPPERM_INTERNET && d->find != WEATHERAPP_FIND_NONE)
    {
      weather_fetch_cancel(&d->fetch);
      d->find  = WEATHERAPP_FIND_NONE;
      d->force = false;
      app_note(d, WEATHERAPP_NOTE_INTERNET);
    }
  else if (!app_without(d, kind))
    {
      app_sync(d);
    }
}

/****************************************************************************
 * Here
 ****************************************************************************/

/* Location let go of: its receiver goes off with the connection */

static void app_locate_stop(FAR struct weatherapp_s *d)
{
  app_cancel_timer(d, &d->wait);
  if (d->location_open)
    {
      d->location_open = false;
      pnut_location_disconnect(&d->location);
    }

  if (d->loc == WEATHERAPP_LOC_FINDING)
    {
      d->loc = WEATHERAPP_LOC_NONE;
    }
}

/* The position came, or why not */

static void app_located(FAR struct weatherapp_s *d, uint8_t loc)
{
  app_locate_stop(d);
  d->loc      = loc;
  d->locate   = false;
  d->unplaced = false;
  pnut_log(&d->module, PNUT_LOG_INFO, "position: %s",
           loc == WEATHERAPP_LOC_FOUND ? "found" :
           loc == WEATHERAPP_LOC_NO_SIGNAL ? "no signal" :
           loc == WEATHERAPP_LOC_NO_RECEIVER ? "no receiver" :
           loc == WEATHERAPP_LOC_BUSY ? "busy" : "no answer");
  if (loc != WEATHERAPP_LOC_FOUND && !d->here_known)
    {
      d->force = false;           /* Nothing to update for */
    }

  app_refresh(d);
  app_sync(d);
}

static void app_position(FAR struct pnut_location_client_s *client,
                         int status,
                         FAR const pnut_location_current_reply_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct weatherapp_s *d = arg;
  struct weather_place_s here;
  uint32_t code = err != NULL ? err->code : 0;

  if (status == PNUT_STATUS_OK && out != NULL && out->has_position)
    {
      weather_place_here(&here, out->position.lat, out->position.lon);
      if (!d->here_known || here.lat != d->here.lat ||
          here.lon != d->here.lon)
        {
          d->tried = false;       /* A forecast for there */
        }

      d->here = here;
      d->here_known = true;
      app_located(d, WEATHERAPP_LOC_FOUND);
      return;
    }

  app_located(d, code == PNUT_LOCATION_ERROR_CODE_NO_RECEIVER ?
                 WEATHERAPP_LOC_NO_RECEIVER :
                 code == PNUT_LOCATION_ERROR_CODE_NO_POSITION ||
                 status == PNUT_STATUS_TIMEOUT ? WEATHERAPP_LOC_NO_SIGNAL :
                 code == PNUT_LOCATION_ERROR_CODE_BUSY ||
                 status == PNUT_STATUS_BUSY ? WEATHERAPP_LOC_BUSY :
                 WEATHERAPP_LOC_NO_ANSWER);
}

static void app_location_state(FAR struct pnut_location_client_s *client,
                               bool connected, FAR void *arg)
{
  FAR struct weatherapp_s *d = arg;
  pnut_location_current_request_t in;

  if (!connected || d->loc != WEATHERAPP_LOC_FINDING)
    {
      return;                     /* Lost: the call says so */
    }

  app_cancel_timer(d, &d->wait);
  memset(&in, 0, sizeof(in));
  in.max_age_s = APP_POSITION_AGE;
  in.timeout_s = APP_POSITION_WAIT;
  if (pnut_location_current(client, &in, APP_POSITION_CALL, app_position,
                            d) < 0)
    {
      app_located(d, WEATHERAPP_LOC_NO_ANSWER);
    }
}

static void app_unreached(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct weatherapp_s *d = arg;

  d->wait = NULL;
  app_located(d, WEATHERAPP_LOC_NO_ANSWER);
}

static void app_locate(FAR struct weatherapp_s *d)
{
  if (d->loc == WEATHERAPP_LOC_FINDING)
    {
      return;
    }

  /* Location's client tries for as long as it is open: not reached in a
   * while, it is given up
   */

  if (pnut_location_connect(d->module.loop, WEATHERAPP_LOCATION,
                            app_location_state, d, &d->location) < 0)
    {
      d->loc    = WEATHERAPP_LOC_NO_ANSWER;
      d->locate = false;
      return;
    }

  d->location_open = true;
  d->unplaced = true;
  d->loc = WEATHERAPP_LOC_FINDING;
  if (pnut_timer_start(d->module.loop, APP_LOCATION_WAIT, 0, app_unreached,
                       d, &d->wait) < 0)
    {
      d->wait = NULL;
    }
}

/****************************************************************************
 * The forecast
 ****************************************************************************/

/* The next step to a forecast of the place shown, if one is due and
 * nothing is waited for: called again as each answer comes.  Nothing is
 * asked while the app is not on the screen.
 */

static void app_refresh(FAR struct weatherapp_s *d)
{
  FAR struct weatherapp_spot_s *spot = weatherapp_spot(d);
  FAR const struct weather_place_s *place = weatherapp_place(d);
  int64_t now = weatherapp_clock(d);
  bool here = d->place == WEATHER_HERE;
  bool moved;
  int ret;

  if (!d->welcomed || d->hidden || d->leaving || !weatherapp_placed(d) ||
      now == 0)
    {
      return;
    }

  if (here && d->held)
    {
      return;
    }

  if (here && d->locate)
    {
      app_ask(d, APPPERM_LOCATION);
      if (appperm_allowed(&d->perm, APPPERM_LOCATION))
        {
          /* The receiver stays off once the internet was refused, or its
           * sheet closed: no forecast would come of the position.  Not asked
           * for yet, it is with the position, when a forecast needs it.
           */

          if (weatherapp_off(d) == APPPERM_INTERNET)
            {
              app_ask_internet(d);
              return;
            }

          app_locate(d);
        }
    }

  /* Here's area is the owner's position, the one kept too: not sent
   * without their yes
   */

  if (here && (!d->here_known ||
               !appperm_allowed(&d->perm, APPPERM_LOCATION)))
    {
      return;
    }

  moved = here && (spot->w.lat != place->lat || spot->w.lon != place->lon);
  if (d->tried || !(d->force || moved || weather_due(&spot->w, now)) ||
      d->find == WEATHERAPP_FIND_UNDER_WAY)
    {
      return;
    }

  if (!d->online)
    {
      if (weatherapp_off(d) == APPPERM_INTERNET)
        {
          app_ask_internet(d);
        }
      else if (d->force)
        {
          spot->fail   = WEATHER_FAIL_NETWORK;
          spot->failed = now;
          d->force     = false;
        }

      return;                     /* Again once there is a link */
    }

  /* One for another place, or for where Here was, is not waited for */

  if (d->fetching == d->place &&
      (!here || (d->fetch.w.lat == place->lat &&
                 d->fetch.w.lon == place->lon)))
    {
      return;
    }

  app_unfetch(d);
  d->tried = false;
  ret = weather_fetch_forecast(&d->fetch, place, now);
  if (ret == OK)
    {
      pnut_log(&d->module, PNUT_LOG_INFO, "forecast asked, place %u",
               d->place);
      d->fetching = d->place;
    }
  else if (ret == -EACCES)
    {
      app_ask(d, APPPERM_INTERNET);
    }
  else if (ret == -EBUSY)
    {
      app_again(d);
    }
  else
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "forecast not asked: %d", ret);
      spot->fail   = WEATHER_FAIL_PHONE;
      spot->failed = now;
      d->tried     = true;
      d->force     = false;
    }
}

/* The owner came to the place shown, or asked for more of it: what
 * app_go_on() then asks for.  By hand, a permission they did not answer is
 * asked for again; force, a forecast is asked for however new the last is.
 */

static void app_need(FAR struct weatherapp_s *d, bool force, bool by_hand)
{
  int64_t now = weatherapp_clock(d);

  if (by_hand)
    {
      app_ask_again(d);
    }

  if (by_hand && d->place == WEATHER_HERE)
    {
      d->held = false;
    }

  d->tried  = false;
  d->force  = force && weatherapp_placed(d) && now != 0;
  d->locate = d->place == WEATHER_HERE &&
              (force || !d->here_known || d->unplaced ||
               weather_due(&weatherapp_spot(d)->w, now));
}

/* The next step for the place shown, then the screen as it is with it.  A
 * screen that is new is sent before this: a permission's sheet comes over
 * the screen there is, and goes with it.
 */

static void app_go_on(FAR struct weatherapp_s *d)
{
  app_refresh(d);
  app_tick(d);
  app_sync(d);
}

/* A place shown, from its Now */

static void app_show_place(FAR struct weatherapp_s *d, uint8_t id)
{
  app_locate_stop(d);
  d->place = id;
  d->drawn = false;               /* Another place's: a screen of its own */
  d->focus[WEATHERAPP_NOW] = 0;
  app_need(d, false, true);
  app_go(d, WEATHERAPP_NOW);
  app_go_on(d);
}

/****************************************************************************
 * A search for a place
 ****************************************************************************/

/* The words of the Form looked up: first the owner's yes to the internet,
 * if it is not given; a sheet says how it goes, with Cancel, and the app
 * goes on meanwhile
 */

static void app_search(FAR struct weatherapp_s *d)
{
  int ret;

  d->find = WEATHERAPP_FIND_NONE;
  if (!d->online)
    {
      app_note(d, WEATHERAPP_NOTE_OFFLINE);
      return;
    }

  /* A forecast on its way gives it the worker; it is asked for again */

  if (d->fetching != WEATHERAPP_NO_FETCH)
    {
      app_unfetch(d);
    }

  ret = weather_fetch_search(&d->fetch, d->draft);
  if (ret == OK)
    {
      pnut_log(&d->module, PNUT_LOG_INFO, "search asked");
      d->find = WEATHERAPP_FIND_UNDER_WAY;
      app_sheet(d, WEATHERAPP_BUSY, 0);
      return;
    }

  if (ret == -EACCES)
    {
      if (weatherapp_perm(d, APPPERM_INTERNET) == WEATHERAPP_PERM_DENIED)
        {
          app_note(d, WEATHERAPP_NOTE_INTERNET);
          return;
        }

      app_ask_again(d);
      d->find = WEATHERAPP_FIND_ASKING;
      app_ask(d, APPPERM_INTERNET);
      return;
    }

  app_note(d, ret == -EINVAL ? WEATHERAPP_NOTE_SHORT :
              ret == -EBUSY ? WEATHERAPP_NOTE_WAIT :
              WEATHERAPP_NOTE_FAIL + WEATHER_FAIL_PHONE);
}

/* A search given up, by Cancel or by leaving its Form: its answer is not
 * given, and the forecast it kept waiting goes on
 */

static void app_search_end(FAR struct weatherapp_s *d)
{
  if (d->find == WEATHERAPP_FIND_UNDER_WAY)
    {
      weather_fetch_cancel(&d->fetch);
    }

  d->find = WEATHERAPP_FIND_NONE;
}

static void app_searched(FAR struct weatherapp_s *d,
                         FAR const struct weather_answer_s *a)
{
  d->find  = WEATHERAPP_FIND_NONE;
  d->sheet = 0;
  if (a->fail != WEATHER_OK || a->matches == NULL)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "search: %d, status %d",
               a->ret, a->status);
      app_note(d, WEATHERAPP_NOTE_FAIL + a->fail);
    }
  else if (a->matches->count == 0)
    {
      app_note(d, WEATHERAPP_NOTE_NOTHING);
    }
  else
    {
      d->matches = *a->matches;
      d->focus[WEATHERAPP_FOUND] = 0;
      app_go(d, WEATHERAPP_FOUND);
    }
}

/* A place found chosen: saved, or the one saved already, and shown */

static void app_add(FAR struct weatherapp_s *d,
                    FAR const struct weather_place_s *place)
{
  int id = weather_prefs_add(&d->prefs, place);
  int i;

  if (id == -ENOSPC)
    {
      app_note(d, WEATHERAPP_NOTE_FULL);
      return;
    }

  if (id >= 0)
    {
      app_forget(d, id);          /* A removed place's, whose id it was */
      app_save(d);
    }
  else
    {
      for (i = 0; i < d->prefs.count; i++)
        {
          if (d->prefs.places[i].lat == place->lat &&
              d->prefs.places[i].lon == place->lon)
            {
              id = d->prefs.places[i].id;
            }
        }
    }

  if (id >= 0)
    {
      d->draft[0] = '\0';
      app_show_place(d, id);
    }
}

/****************************************************************************
 * The fetches' answers
 ****************************************************************************/

static void app_fetched(FAR struct weather_fetch_s *f,
                        FAR const struct weather_answer_s *a, FAR void *arg)
{
  FAR struct weatherapp_s *d = arg;
  FAR struct weatherapp_spot_s *spot;

  if (d->find == WEATHERAPP_FIND_UNDER_WAY)
    {
      app_searched(d, a);
      app_refresh(d);             /* The forecast that waited for it */
      return;
    }

  if (d->fetching == WEATHERAPP_NO_FETCH)
    {
      return;
    }

  spot = &d->spots[d->fetching];
  spot->fail = a->fail;
  if (a->forecast != NULL)
    {
      spot->w = *a->forecast;
      if (a->kept < 0)
        {
          pnut_log(&d->module, PNUT_LOG_WARNING, "forecast not kept: %d",
                   a->kept);
        }
    }
  else
    {
      spot->failed = weatherapp_clock(d);
      pnut_log(&d->module, PNUT_LOG_WARNING, "forecast: %d, status %d",
               a->ret, a->status);
    }

  if (d->fetching == d->place)
    {
      d->tried = true;
      d->force = false;
    }

  d->fetching = WEATHERAPP_NO_FETCH;
  app_go_on(d);
}

/****************************************************************************
 * The owner's place, for the system UI to give back
 ****************************************************************************/

static void app_done(FAR struct pnut_ui_client_s *client, int status,
                     FAR const pnut_ui_reply_t *out,
                     FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct weatherapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "ui refused: %d", status);
    }
}

static void app_token(FAR struct weatherapp_s *d)
{
  FAR pnut_ui_resume_request_t *in = &d->resume;
  FAR uint8_t *p = in->token.bytes;
  size_t len = strlen(d->draft);
  int i;

  if (!d->welcomed)
    {
      return;
    }

  memset(in, 0, sizeof(*in));
  p[0] = APP_TOKEN;
  p[1] = d->place;
  p[2] = d->screen;
  p[3] = d->tomorrow;
  for (i = 0; i < 4; i++)
    {
      p[4 + i] = (uint8_t)(d->date >> (8 * i));
    }

  memcpy(p + APP_TOKEN_HEAD, d->draft, len + 1);
  in->token.size = APP_TOKEN_HEAD + len + 1;
  if (pnut_ui_resume(&d->ui, in, APP_TIMEOUT, app_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "place not kept");
    }
}

/* The place a token gives: false for one that does not hold, or names a
 * place removed since.  The places a search found are not in it: its Form
 * is shown again.
 */

static bool app_resume(FAR struct weatherapp_s *d,
                       FAR const pnut_ui_welcome_token_t *t)
{
  FAR const char *text = (FAR const char *)t->bytes + APP_TOKEN_HEAD;
  int i;

  if (t->size <= APP_TOKEN_HEAD ||
      t->size - APP_TOKEN_HEAD > sizeof(d->draft) ||
      t->bytes[t->size - 1] != '\0' || t->bytes[0] != APP_TOKEN ||
      t->bytes[1] > WEATHER_PLACES ||
      (t->bytes[1] != WEATHER_HERE &&
       weather_prefs_find(&d->prefs, t->bytes[1]) == NULL) ||
      t->bytes[2] < 1 || t->bytes[2] > WEATHERAPP_SCREENS)
    {
      return false;
    }

  d->place    = t->bytes[1];
  d->screen   = t->bytes[2] == WEATHERAPP_FOUND ? WEATHERAPP_ADD :
                                                  t->bytes[2];
  d->tomorrow = t->bytes[3] != 0;
  d->date     = 0;
  for (i = 0; i < 4; i++)
    {
      d->date |= (uint32_t)t->bytes[4 + i] << (8 * i);
    }

  strlcpy(d->draft, text, sizeof(d->draft));
  return true;
}

/****************************************************************************
 * The events
 ****************************************************************************/

/* Leave: the app is done; its loop stops once the system UI answers */

static void app_left(FAR struct pnut_ui_client_s *client, int status,
                     FAR const pnut_ui_reply_t *out,
                     FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct weatherapp_s *d = arg;

  pnut_loop_stop(d->module.loop, d->ret);
}

/* What is asked of others let go of: the app is going, or out of sight */

static void app_quiet(FAR struct weatherapp_s *d)
{
  app_locate_stop(d);
  app_cancel_timer(d, &d->tick);
}

static void app_leave(FAR struct weatherapp_s *d)
{
  pnut_ui_leave_request_t in;

  if (d->leaving)
    {
      return;
    }

  d->leaving = true;
  app_quiet(d);
  weather_fetch_cancel(&d->fetch);
  memset(&in, 0, sizeof(in));
  if (pnut_ui_leave(&d->ui, &in, APP_TIMEOUT, app_left, d) < 0)
    {
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

/* Welcome: the place it was in; else Here, or the first place saved while
 * Here is off
 */

static void app_welcome(FAR struct weatherapp_s *d,
                        FAR const pnut_ui_welcome_t *w)
{
  if (d->welcomed)
    {
      return;
    }

  d->welcomed = true;
  d->icons = w->icon_set >= APP_ICON_SET;
  d->level = w->level;
  if (w->decimal_sign[0] != '\0')
    {
      d->phone.decimal = w->decimal_sign[0];  /* Its units are metric */
    }

  if (w->reason != PNUT_UI_WELCOME_REASON_RESUMED ||
      !app_resume(d, &w->token))
    {
      d->screen = WEATHERAPP_NOW;
      d->place  = WEATHER_HERE;
    }

  if (!app_replace(d))
    {
      app_need(d, false, false);
    }

  app_go(d, d->screen);
  app_go_on(d);
}

/* Here chosen: its rough location may be asked for from now on */

static void app_use_here(FAR struct weatherapp_s *d)
{
  if (!d->prefs.here)
    {
      d->prefs.here = true;
      app_save(d);
    }

  app_show_place(d, WEATHER_HERE);
}

/* Here turned off: its position is not asked for nor its forecast from now
 * on, and what there is of them goes once this is saved
 */

static void app_drop_here(FAR struct weatherapp_s *d)
{
  d->prefs.here = false;
  app_locate_stop(d);
  if (d->fetching == WEATHER_HERE)
    {
      app_unfetch(d);
    }

  app_save(d);
  if (app_replace(d))
    {
      app_go_on(d);
    }
}

/* Next 24 hours from now, or from tomorrow's start; the days, which are
 * all that is left, when it has none of those hours
 */

static void app_hours(FAR struct weatherapp_s *d, bool tomorrow)
{
  if (!weatherapp_hours(d, tomorrow) &&
      weatherapp_age(d) != WEATHER_AGE_NONE)
    {
      app_go(d, WEATHERAPP_DAYS);
      return;
    }

  d->tomorrow   = tomorrow;
  d->window     = 0;
  d->hours_from = d->screen;
  d->focus[WEATHERAPP_HOURS] = 0;
  app_go(d, WEATHERAPP_HOURS);
}

static void app_days(FAR struct weatherapp_s *d)
{
  d->focus[WEATHERAPP_DAYS] = 0;
  app_go(d, WEATHERAPP_DAYS);
}

static void app_about(FAR struct weatherapp_s *d)
{
  d->about_from = d->screen;
  app_go(d, WEATHERAPP_ABOUT);
}

static void app_form(FAR struct weatherapp_s *d)
{
  if (d->prefs.count >= WEATHER_PLACES)
    {
      app_note(d, WEATHERAPP_NOTE_FULL);
      return;
    }

  app_go(d, WEATHERAPP_ADD);
}

/* Back: every screen has one above it, Now has none */

static void app_back(FAR struct weatherapp_s *d)
{
  switch (d->screen)
    {
      case WEATHERAPP_NOW:
        app_leave(d);
        break;

      case WEATHERAPP_HOURS:
        app_go(d, d->hours_from == WEATHERAPP_DAYS ? WEATHERAPP_DAYS :
                                                     WEATHERAPP_NOW);
        break;

      case WEATHERAPP_DAY:
        app_go(d, WEATHERAPP_DAYS);
        break;

      case WEATHERAPP_ABOUT:
        app_go(d, d->about_from == WEATHERAPP_DAYS ? WEATHERAPP_DAYS :
                                                     WEATHERAPP_NOW);
        break;

      case WEATHERAPP_ADD:
        app_search_end(d);
        app_go(d, weatherapp_placed(d) ? WEATHERAPP_PLACES :
                                         WEATHERAPP_NOW);
        app_refresh(d);
        break;

      case WEATHERAPP_FOUND:
        app_go(d, WEATHERAPP_ADD);
        break;

      default:
        app_go(d, WEATHERAPP_NOW);
        break;
    }
}

static void app_option(FAR struct weatherapp_s *d, uint32_t option,
                       uint32_t row)
{
  uint8_t id = row - WEATHERAPP_ROW_PLACE(0);
  int i;

  switch (option)
    {
      case WEATHERAPP_OPT_HOURS:
        app_hours(d, false);
        return;

      case WEATHERAPP_OPT_DAYS:
        app_days(d);
        return;

      case WEATHERAPP_OPT_PLACES:
        d->focus[WEATHERAPP_PLACES] = WEATHERAPP_ROW_PLACE(d->place);
        app_go(d, WEATHERAPP_PLACES);
        return;

      case WEATHERAPP_OPT_UPDATE:
        app_need(d, true, true);
        app_go_on(d);
        return;

      case WEATHERAPP_OPT_SETTINGS:
        app_go(d, WEATHERAPP_SETTINGS);
        return;

      case WEATHERAPP_OPT_ABOUT:
        app_about(d);
        return;

      case WEATHERAPP_OPT_ADD:
        app_form(d);
        return;

      default:
        break;
    }

  /* Move to top, Remove: a saved place's row */

  if (d->screen != WEATHERAPP_PLACES || row == WEATHERAPP_ROW_ADD)
    {
      return;
    }

  if (row == WEATHERAPP_ROW_PLACE(WEATHER_HERE))
    {
      if (option == WEATHERAPP_OPT_REMOVE)
        {
          app_note(d, WEATHERAPP_NOTE_HERE);
        }

      return;
    }

  for (i = 0; i < d->prefs.count && d->prefs.places[i].id != id; i++)
    {
    }

  if (i == d->prefs.count)
    {
      return;
    }

  if (option == WEATHERAPP_OPT_REMOVE)
    {
      app_sheet(d, WEATHERAPP_REMOVE, id);
    }
  else if (i > 0)
    {
      weather_prefs_top(&d->prefs, i);
      app_save(d);
      app_sync(d);
    }
}

/* The place the sheet asked about, removed; its forecast too, once this is
 * saved
 */

static void app_remove(FAR struct weatherapp_s *d, uint8_t id)
{
  int i;

  for (i = 0; i < d->prefs.count; i++)
    {
      if (d->prefs.places[i].id == id)
        {
          weather_prefs_remove(&d->prefs, i);
          if (d->fetching == id)
            {
              app_unfetch(d);
            }

          app_save(d);
          break;
        }
    }

  app_replace(d);
  d->focus[WEATHERAPP_PLACES] =
    i < d->prefs.count ? WEATHERAPP_ROW_PLACE(d->prefs.places[i].id) :
                         WEATHERAPP_ROW_ADD;
  app_go_on(d);
}

/* A sheet answered, by its own keys: it closed as it was */

static void app_sheet_input(FAR struct weatherapp_s *d,
                            FAR const pnut_ui_input_t *in)
{
  uint8_t sheet = in->screen;

  d->sheet_up = 0;
  if (sheet != d->sheet)
    {
      app_sync(d);                /* Taken back already */
      return;
    }

  d->sheet = 0;
  if (sheet == WEATHERAPP_BUSY)
    {
      app_search_end(d);
      app_refresh(d);
    }
  else if (sheet == WEATHERAPP_REMOVE &&
           in->action == PNUT_UI_INPUT_ACTION_CONFIRMED)
    {
      app_remove(d, d->about);
    }
  else if (sheet == WEATHERAPP_UNIT && in->row > 0 &&
           in->action == PNUT_UI_INPUT_ACTION_CHOICE_MADE)
    {
      if (weather_prefs_unit(&d->prefs, d->about, in->row - 1) >= 0)
        {
          app_save(d);
        }
    }

  app_sync(d);
}

/* A row or an item opened, or its own action taken */

static void app_open_row(FAR struct weatherapp_s *d, uint32_t row)
{
  int today;

  switch (d->screen)
    {
      case WEATHERAPP_NOW:
        if (row == WEATHERAPP_ITEM_DAYS)
          {
            app_days(d);
          }
        else if (row == WEATHERAPP_ITEM_DATA)
          {
            app_about(d);
          }
        else if (row == WEATHERAPP_ITEM_ALLOW)
          {
            /* Allowed just now, it is about to go: nothing to tell */

            if (weatherapp_off(d) != 0)
              {
                app_note(d, weatherapp_off(d) == APPPERM_LOCATION ?
                            WEATHERAPP_NOTE_POSITION :
                            WEATHERAPP_NOTE_INTERNET);
              }
          }
        else
          {
            app_hours(d, row == WEATHERAPP_ITEM_TOMORROW);
          }

        break;

      case WEATHERAPP_HOURS:

        /* The softkey says Days, on the chart and whichever item */

        if (d->hours_from != WEATHERAPP_DAYS)
          {
            d->focus[WEATHERAPP_DAYS] = 0;
          }

        app_go(d, WEATHERAPP_DAYS);
        break;

      case WEATHERAPP_DAYS:
        today = weather_today(&weatherapp_spot(d)->w, weatherapp_clock(d));
        if (row >= WEATHERAPP_ROW_CREDIT)
          {
            app_about(d);
          }
        else if (row <= 2 && weatherapp_hours(d, row == 2))
          {
            app_hours(d, row == 2);
          }
        else if (today >= 0)
          {
            d->date = dates_add(weatherapp_spot(d)->w.date,
                                today + (int32_t)row - 1);
            app_go(d, WEATHERAPP_DAY);
          }

        break;

      case WEATHERAPP_PLACES:
        if (row == WEATHERAPP_ROW_ADD)
          {
            app_form(d);
          }
        else if (row == WEATHERAPP_ROW_PLACE(WEATHER_HERE))
          {
            app_use_here(d);
          }
        else if (weather_prefs_find(&d->prefs,
                                    row - WEATHERAPP_ROW_PLACE(0)) != NULL)
          {
            app_show_place(d, row - WEATHERAPP_ROW_PLACE(0));
          }

        break;

      case WEATHERAPP_SETTINGS:
        if (row >= WEATHERAPP_ROW_UNIT(0) &&
            row < WEATHERAPP_ROW_UNIT(WEATHER_MEASURES))
          {
            app_sheet(d, WEATHERAPP_UNIT, row - WEATHERAPP_ROW_UNIT(0));
          }

        break;

      default:
        break;
    }
}

/* The middle softkey where an Empty stands in the screen's place */

static void app_middle(FAR struct weatherapp_s *d)
{
  switch (d->middle)
    {
      case WEATHERAPP_MIDDLE_AREA:
        app_use_here(d);
        break;

      case WEATHERAPP_MIDDLE_AGAIN:
        app_need(d, true, true);
        app_go_on(d);
        break;

      case WEATHERAPP_MIDDLE_PLACES:
        app_go(d, WEATHERAPP_PLACES);
        break;

      case WEATHERAPP_MIDDLE_DAYS:
        app_go(d, WEATHERAPP_DAYS);
        break;

      default:
        break;
    }
}

static void app_input(FAR struct weatherapp_s *d,
                      FAR const pnut_ui_input_t *in)
{
  if (in->screen >= WEATHERAPP_BUSY)
    {
      if (in->screen == d->sheet_up)
        {
          app_sheet_input(d, in);
        }

      return;
    }

  if (in->screen != d->screen)
    {
      return;                     /* About a screen it has left */
    }

  if (in->row != 0)
    {
      d->focus[d->screen] = in->row;
    }

  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_BACK:
        app_back(d);
        break;

      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
        app_option(d, in->option, in->row);
        break;

      case PNUT_UI_INPUT_ACTION_ROW_OPENED:
        app_open_row(d, in->row);
        break;

      case PNUT_UI_INPUT_ACTION_MIDDLE:
        if (in->row != 0)
          {
            app_open_row(d, in->row);
          }
        else
          {
            app_middle(d);
          }

        break;

      case PNUT_UI_INPUT_ACTION_VIEW_CHOSEN:
        if (in->view > 0 && in->view <= WEATHER_PLACES + 1 &&
            weather_prefs_has(&d->prefs, in->view - 1))
          {
            app_show_place(d, in->view - 1);
          }

        break;

      case PNUT_UI_INPUT_ACTION_CHOICE_MADE:
        if (d->screen == WEATHERAPP_FOUND && in->row >= 1 &&
            in->row <= (uint32_t)d->matches.count)
          {
            app_add(d, &d->matches.places[in->row - 1]);
          }

        break;

      case PNUT_UI_INPUT_ACTION_VALUE_CHANGED:
        if (d->screen == WEATHERAPP_SETTINGS &&
            in->row == WEATHERAPP_ROW_HERE &&
            in->which_value == PNUT_UI_INPUT_ON_TAG)
          {
            /* The switch is drawn already: the Show sent has it now */

            if (d->sent.screen == WEATHERAPP_SETTINGS)
              {
                d->sent.content.form.rows[0].value.on = in->value.on;
              }

            if (!in->value.on)
              {
                app_drop_here(d);
              }
            else if (!d->prefs.here)
              {
                d->held = false;
                d->prefs.here = true;
                app_save(d);
                if (d->place == WEATHER_HERE)
                  {
                    app_need(d, false, true);
                    app_go_on(d);
                  }
              }

            app_sync(d);
          }
        else if (d->screen == WEATHERAPP_HOURS &&
                 in->row == WEATHERAPP_ITEM_CHART &&
                 in->which_value == PNUT_UI_INPUT_NUMBER_TAG)
          {
            /* The window is drawn already: the Show sent has it now */

            d->window = (uint32_t)in->value.number;
            if (d->sent.screen == WEATHERAPP_HOURS &&
                d->sent.which_content == PNUT_UI_SHOW_REQUEST_DETAIL_TAG &&
                d->sent.content.detail.has_chart)
              {
                d->sent.content.detail.chart.shown = d->window;
              }
          }

        break;

      default:
        break;
    }
}

/* The Form's text: looked up once it is submitted, kept when it is only
 * left
 */

static void app_text(FAR struct weatherapp_s *d,
                     FAR const pnut_ui_text_t *in)
{
  if (in->screen != WEATHERAPP_ADD || d->screen != WEATHERAPP_ADD ||
      in->row != WEATHERAPP_ROW_WORDS || in->live)
    {
      return;
    }

  /* More than a search takes is no place's name: cut where it still is
   * whole characters
   */

  strlcpy(d->draft, in->text, sizeof(d->draft));
  if (strlen(in->text) >= sizeof(d->draft))
    {
      size_t len = strlen(d->draft);

      while (len > 0 && ((uint8_t)in->text[len] & 0xc0) == 0x80)
        {
          len--;
        }

      d->draft[len] = '\0';
    }

  /* The Form shows it already: the Show sent has it now */

  if (d->sent.screen == WEATHERAPP_ADD)
    {
      FAR pnut_ui_form_row_t *row = &d->sent.content.form.rows[0];

      memset(row->value.text, 0, sizeof(row->value.text));
      strlcpy(row->value.text, in->text, sizeof(row->value.text));
    }

  if (in->submitted && d->find == WEATHERAPP_FIND_NONE)
    {
      app_search(d);
    }
}

static void app_event(FAR struct pnut_ui_client_s *client, int status,
                      FAR const pnut_ui_event_t *ev, FAR void *arg)
{
  FAR struct weatherapp_s *d = arg;

  if (ev == NULL)
    {
      pnut_log(&d->module, PNUT_LOG_INFO, "the system UI ended it: %d",
               status);
      d->ui_open = false;
      d->leaving = true;
      appperm_lost(&d->perm);
      app_quiet(d);
      weather_fetch_cancel(&d->fetch);
      pnut_loop_stop(d->module.loop, d->ret);
      return;
    }

  pnut_ui_open_credit(client, d->stream, 1);
  d->answering = ev->which_kind == PNUT_UI_EVENT_PERMISSION_TAG ?
                 ev->kind.permission.kind : 0;
  appperm_event(&d->perm, ev);
  d->answering = 0;
  switch (ev->which_kind)
    {
      case PNUT_UI_EVENT_WELCOME_TAG:
        app_welcome(d, &ev->kind.welcome);
        break;

      case PNUT_UI_EVENT_INPUT_TAG:
        app_input(d, &ev->kind.input);
        break;

      case PNUT_UI_EVENT_TEXT_TAG:
        app_text(d, &ev->kind.text);
        break;

      case PNUT_UI_EVENT_SHOWN_TAG:

        /* On top again: its screen, as it is now; a search still under way
         * has its sheet again.  The owner may have opened it anew: what they
         * did not answer is asked again.
         */

        d->hidden   = false;
        d->drawn    = false;
        d->sheet_up = 0;
        app_ask_again(d);
        app_need(d, false, false);
        app_sync(d);              /* The screen, then what it asks */
        app_go_on(d);
        break;

      case PNUT_UI_EVENT_HIDDEN_TAG:
        d->hidden = true;
        d->sheet  = d->sheet == WEATHERAPP_BUSY ? d->sheet : 0;
        app_quiet(d);
        app_token(d);
        break;

      case PNUT_UI_EVENT_STOP_TAG:
        app_token(d);
        app_leave(d);
        break;

      default:
        break;
    }
}

static void app_opened(FAR struct pnut_ui_client_s *client, int status,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct weatherapp_s *d = arg;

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
  FAR struct weatherapp_s *d = arg;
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
  in.level = APP_LEVEL;
  if (pnut_ui_open(client, &in, APP_CREDIT, APP_TIMEOUT, app_opened,
                   app_event, d, &d->stream) < 0)
    {
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

/* The network topic: a link, or none.  One come up is what a forecast due
 * waited for; none is asked for on account of Weather.
 */

static void app_network(FAR struct pnut_network_info_reader_s *reader,
                        FAR const pnut_network_info_t *msg, FAR void *arg)
{
  FAR struct weatherapp_s *d = arg;
  bool online = msg->link != PNUT_NETWORK_INFO_LINK_NO_LINK;

  if (online == d->online)
    {
      return;
    }

  d->online = online;
  if (online)
    {
      d->tried = false;
      app_refresh(d);
    }

  app_sync(d);
}

/* The time topic: whether the clock is set, and the phone's zone */

static void app_timed(FAR struct pnut_time_change_reader_s *reader,
                      FAR const pnut_time_change_t *msg, FAR void *arg)
{
  FAR struct weatherapp_s *d = arg;
  bool known = weatherapp_clock(d) != 0;
  struct pnut_tz_s tz;

  if (pnut_tz_parse(msg->rule, &tz) == OK)
    {
      d->tz    = tz;
      d->zoned = true;
    }

  d->source = msg->source;
  if (!known && weatherapp_clock(d) != 0)
    {
      app_need(d, false, false);
    }

  app_go_on(d);
}

/* What the app kept: the places and settings, each one's last forecast, and
 * from Here's its area
 */

static void app_read(FAR struct weatherapp_s *d)
{
  struct weather_place_s place;
  int ret;
  int i;

  ret = weather_store_read_prefs(d->dir, &d->prefs);
  if (ret < 0 && ret != -ENOENT)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "settings not read: %d", ret);
    }

  memset(&place, 0, sizeof(place));
  place.id     = WEATHER_HERE;
  place.height = WEATHER_NO_HEIGHT;
  d->here      = place;
  if (d->prefs.here &&
      weather_store_read(d->dir, &place, &d->spots[WEATHER_HERE].w) == OK)
    {
      d->here.lat   = d->spots[WEATHER_HERE].w.lat;
      d->here.lon   = d->spots[WEATHER_HERE].w.lon;
      d->here_known = true;
    }

  /* Nothing kept yet: Here is not used until the owner chooses it */

  if (ret < 0 && !d->here_known)
    {
      d->prefs.here = false;
    }

  for (i = 0; i < d->prefs.count; i++)
    {
      weather_store_read(d->dir, &d->prefs.places[i],
                         &d->spots[d->prefs.places[i].id].w);
    }

  d->kept = d->prefs;
}

static int app_start(FAR struct pnut_module_s *module,
                     FAR struct pnut_loop_s *loop)
{
  FAR struct weatherapp_s *d = (FAR struct weatherapp_s *)module;
  int ret;

  app_read(d);
  appperm_init(&d->perm, &d->ui, app_permitted, d);
  ret = weather_fetch_init(&d->fetch, loop, &d->perm, d->dir, app_fetched,
                           d);
  if (ret < 0)
    {
      return ret;
    }

  d->fetch_open = true;
  ret = pnut_ui_connect(loop, WEATHERAPP_UI, app_ui_state, d, &d->ui);
  if (ret < 0)
    {
      weather_fetch_deinit(&d->fetch);
      d->fetch_open = false;
      return ret;
    }

  /* Without the topics: offline, and the time not known */

  if (pnut_network_info_subscribe(loop, app_network, d, &d->network) >= 0)
    {
      d->network_open = true;
    }

  if (pnut_time_change_subscribe(loop, app_timed, d, &d->time) >= 0)
    {
      d->time_open = true;
    }

  pnut_module_ready(module);
  return 0;
}

static void app_stop(FAR struct pnut_module_s *module,
                     FAR struct pnut_loop_s *loop)
{
  FAR struct weatherapp_s *d = (FAR struct weatherapp_s *)module;

  d->leaving = true;
  app_quiet(d);
  app_cancel_timer(d, &d->again);
  if (d->network_open)
    {
      pnut_network_info_unsubscribe(&d->network);
      d->network_open = false;
    }

  if (d->time_open)
    {
      pnut_time_change_unsubscribe(&d->time);
      d->time_open = false;
    }

  pnut_ui_disconnect(&d->ui);
  if (d->fetch_open)
    {
      weather_fetch_deinit(&d->fetch);
      d->fetch_open = false;
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int weatherapp_finish(FAR struct weatherapp_s *d)
{
  int ret;

  /* A job done tells the loop: with the loop gone, it is as one that never
   * ran, and is done again
   */

  if (!d->saving && !d->unsaved)
    {
      return OK;
    }

  ret = app_write(d->dir, &d->prefs);
  d->saving  = false;
  d->unsaved = false;
  return ret;
}

void weatherapp_init(FAR struct weatherapp_s *d)
{
  int i;

  memset(d, 0, sizeof(*d));
  d->module.name  = "weather-app";
  d->module.start = app_start;
  d->module.stop  = app_stop;
  d->dir      = WEATHER_DATA;
  d->now      = app_utc;
  d->screen   = WEATHERAPP_NOW;
  d->fetching = WEATHERAPP_NO_FETCH;
  pnut_units_metric(&d->phone);
  weather_prefs_default(&d->prefs);
  for (i = 0; i <= WEATHER_PLACES; i++)
    {
      weather_clear(&d->spots[i].w);
    }
}
