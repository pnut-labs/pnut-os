/****************************************************************************
 * pnut-os/tests/unit/test_ui_weather.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Weather app's screens as the system UI draws them: built by the app's
 * own code (weatherapp_build) from a made-up state and forecast
 * (weather_fixture.h), sent by a fake app, drawn, and kept as
 * tests/screens/weather-*.  Each in English, Polish and French, the packs
 * the build makes, and in each every text looked at in pixels: none cut by
 * the end of its line or of its field, none over the softkeys.  And the
 * system's own permission sheets, with what the app's manifest says.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <libintl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include <pnut/language.h>

#include "fake_app.h"

#include "lvgl/src/widgets/label/lv_label_private.h"

#include "app.h"
#include "apptpl.h"
#include "blocks.h"
#include "keymap.h"
#include "perm.h"
#include "text.h"

#include "weather_fixture.h"
#include "weather_rules.h"
#include "weatherapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define PHASE_MS     60
#define SCENES_MAX   64

#define ALLOWED      WEATHERAPP_PERM_ALLOWED
#define DENIED       WEATHERAPP_PERM_DENIED
#define CLOSED       WEATHERAPP_PERM_CLOSED

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A screen: its name, how the state comes to it, keys pressed on it; and
 * whether its picture is kept, in English or in each language.  Every one
 * is looked at in every language.
 */

enum kept_e
{
  LOOKED = 0,
  KEPT,
  EACH
};

struct scene_s
{
  FAR const char *name;
  CODE void (*state)(void);
  CODE void (*keys)(void);
  uint8_t kept;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_templates[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_DETAIL,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_EMPTY,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_BUSY,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_FORM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CHOICE
};

/* What the manifest says to the owner (checked to be its words) */

static const char g_net_reason[] =
  "Gets forecasts, and finds places by name.";
static const char g_loc_reason[] = "Shows the forecast for where you are.";

static FAR struct weatherapp_s *g_d;
static FAR const char *g_lang;    /* NULL: English */
static FAR const struct scene_s *g_scenes;
static int g_nscenes;
static int g_at;
static int g_phase;
static int g_labels;              /* Labels looked at */
static int g_bad;                 /* Texts found not whole */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int64_t clock_now(FAR void *arg)
{
  return g_now;
}

/* The slot holding the pack of lang and its file naming it, as Settings
 * leaves them: the loop takes the language from there as it is made.
 * English for NULL.
 */

static void slot(FAR const char *lang)
{
  char path[256];
  char pack[256];

  mkdir(CONFIG_LIBC_LOCALE_PATH, 0755);
  snprintf(path, sizeof(path), "%s/pl", CONFIG_LIBC_LOCALE_PATH);
  unlink(path);
  snprintf(path, sizeof(path), "%s/fr", CONFIG_LIBC_LOCALE_PATH);
  unlink(path);
  g_lang = lang;
  assert_int_equal(pnut_language_choose(CONFIG_LIBC_LOCALE_PATH, NULL), 0);
  if (lang == NULL)
    {
      return;
    }

  snprintf(path, sizeof(path), "%s/%s", CONFIG_LIBC_LOCALE_PATH, lang);
  snprintf(pack, sizeof(pack), "%s/%s", PACKS_DIR, lang);
  assert_int_equal(symlink(pack, path), 0);
  assert_int_equal(pnut_language_choose(CONFIG_LIBC_LOCALE_PATH, lang), 0);
}

/* The app's state **********************************************************/

static void place(FAR struct weather_place_s *p, uint8_t id,
                  FAR const char *name, FAR const char *region,
                  int16_t height)
{
  memset(p, 0, sizeof(*p));
  p->id     = id;
  p->lat    = FIX_LAT + id;
  p->lon    = FIX_LON;
  p->height = height;
  strcpy(p->name, name);
  strcpy(p->region, region);
}

/* As it is most days: online, all allowed, Here and three places, each
 * with a forecast of 14:05
 */

static void begin(void)
{
  int i;

  weatherapp_init(g_d);
  g_d->now       = clock_now;
  g_d->welcomed  = true;
  g_d->online    = true;
  g_d->icons     = true;
  g_d->zoned     = true;
  g_d->source    = PNUT_TIME_INFO_SOURCE_NTP;
  assert_int_equal(pnut_tz_parse(FAKE_RULE, &g_d->tz), 0);
  g_d->perms[0]  = ALLOWED;
  g_d->perms[1]  = ALLOWED;
  g_d->loc       = WEATHERAPP_LOC_FOUND;
  g_d->here_known = true;
  g_d->here.height = WEATHER_NO_HEIGHT;
  g_d->here.lat  = FIX_LAT;
  g_d->here.lon  = FIX_LON;
  g_d->ndays     = WEATHER_DAYS;
  g_d->prefs.count = 3;
  place(&g_d->prefs.places[0], 1, "Exampleton", "Mock Coast, Testland", 12);
  place(&g_d->prefs.places[1], 2, "Sample Ridge", "Mock Hills, Testland",
        1650);
  place(&g_d->prefs.places[2], 3, "Mockhaven", "Mock Coast, Testland", 3);
  for (i = 0; i <= 3; i++)
    {
      fix_weather(&g_d->spots[i].w);
    }

  /* Told apart: snow on the ridge, sun at the haven */

  for (i = 0; i < WEATHER_HOURS; i++)
    {
      g_d->spots[2].w.hours[i].code = i < 9 ? 73 : 71;
      g_d->spots[3].w.hours[i].code = 0;
    }

  g_d->spots[2].w.now.code = 73;
  g_d->spots[2].w.now.temp = -62;
  g_d->spots[3].w.now.code = 0;
  g_d->spots[3].w.now.temp = 81;
  g_now = FIX_DAY + 14 * 3600 + 7 * 60;
}

static void nothing_kept(void)
{
  begin();
  g_d->prefs.count = 0;
  g_d->here_known  = false;
  weather_clear(&g_d->spots[WEATHER_HERE].w);
}

static void aged(int32_t s)
{
  FAR struct weather_s *w = &g_d->spots[WEATHER_HERE].w;

  w->fetched -= s;
  w->start   -= s;
  w->now.at  -= s;
  w->date     = weather_date(w, w->start);
}

static void st_first(void)
{
  nothing_kept();
  g_d->prefs.here = false;
}

static void st_finding(void)
{
  nothing_kept();
  g_d->loc = WEATHERAPP_LOC_FINDING;
}

static void st_loc_denied(void)
{
  nothing_kept();
  g_d->perms[1] = DENIED;
}

static void st_loc_closed(void)
{
  nothing_kept();
  g_d->perms[1] = CLOSED;
}

static void st_no_signal(void)
{
  nothing_kept();
  g_d->loc = WEATHERAPP_LOC_NO_SIGNAL;
}

static void st_no_receiver(void)
{
  nothing_kept();
  g_d->loc = WEATHERAPP_LOC_NO_RECEIVER;
}

static void st_loc_busy(void)
{
  nothing_kept();
  g_d->loc = WEATHERAPP_LOC_BUSY;
}

static void st_loc_silent(void)
{
  nothing_kept();
  g_d->loc = WEATHERAPP_LOC_NO_ANSWER;
}

static void st_no_time(void)
{
  begin();
  g_d->source = PNUT_TIME_INFO_SOURCE_SAVED;
}

static void st_offline(void)
{
  nothing_kept();
  g_d->here_known = true;
  g_d->online = false;
}

static void st_getting(void)
{
  nothing_kept();
  g_d->here_known = true;
}

static void st_net_denied(void)
{
  st_getting();
  g_d->perms[0] = DENIED;
}

static void st_net_closed(void)
{
  st_getting();
  g_d->perms[0] = CLOSED;
}

static void fails(int fail)
{
  st_getting();
  g_d->tried = true;
  g_d->spots[WEATHER_HERE].fail = fail;
}

#define FAILS(name, fail) \
  static void st_##name(void) \
  { \
    fails(fail); \
  }

FAILS(fail_network, WEATHER_FAIL_NETWORK)
FAILS(fail_timeout, WEATHER_FAIL_TIMEOUT)
FAILS(fail_limit, WEATHER_FAIL_LIMIT)
FAILS(fail_service, WEATHER_FAIL_SERVICE)
FAILS(fail_answer, WEATHER_FAIL_ANSWER)
FAILS(fail_time, WEATHER_FAIL_TIME)
FAILS(fail_https, WEATHER_FAIL_HTTPS)
FAILS(fail_phone, WEATHER_FAIL_PHONE)

static void st_now(void)
{
  begin();
}

static void st_now_ridge(void)
{
  begin();
  g_d->place = 2;
}

static void st_now_old(void)
{
  begin();
  aged(24 * 3600);
  g_d->online = false;
}

static void st_now_days(void)
{
  begin();
  aged(3 * 86400);
  g_d->online = false;
}

static void st_now_failed(void)
{
  begin();
  g_d->spots[WEATHER_HERE].fail   = WEATHER_FAIL_NETWORK;
  g_d->spots[WEATHER_HERE].failed = g_now;
}

static void st_now_updating(void)
{
  begin();
  g_d->force = true;
}

static void st_now_elsewhere(void)
{
  begin();
  g_d->here.lat += 100;
}

static void st_now_no_position(void)
{
  begin();
  g_d->loc = WEATHERAPP_LOC_NO_RECEIVER;
}

static void st_now_not_allowed(void)
{
  begin();
  g_d->perms[1] = DENIED;
}

static void st_now_loc_silent(void)
{
  begin();
  g_d->loc = WEATHERAPP_LOC_NO_ANSWER;
}

static void st_now_no_internet(void)
{
  begin();
  g_d->perms[0] = DENIED;
}

static void st_now_zone(void)
{
  begin();
  g_d->place = 1;
  g_d->spots[1].w.offset  = 5 * 3600 + 45 * 60;
  g_d->spots[1].w.zone[0] = '\0';
}

static void st_hours(void)
{
  begin();
  g_d->screen = WEATHERAPP_HOURS;
}

static void st_hours_old(void)
{
  st_now_old();
  g_d->screen = WEATHERAPP_HOURS;
}

static void st_tomorrow(void)
{
  begin();
  g_d->screen   = WEATHERAPP_HOURS;
  g_d->tomorrow = true;
}

static void st_hours_passed(void)
{
  st_now_days();
  g_d->screen = WEATHERAPP_HOURS;
}

static void st_days(void)
{
  begin();
  g_d->screen = WEATHERAPP_DAYS;
}

static void st_days_old(void)
{
  st_now_days();
  g_d->screen = WEATHERAPP_DAYS;
}

static void st_day(void)
{
  begin();
  g_d->place  = 2;
  g_d->screen = WEATHERAPP_DAY;
  g_d->date   = 20261221;
}

static void st_day_less_sure(void)
{
  begin();
  g_d->screen = WEATHERAPP_DAY;
  g_d->date   = 20261226;
}

static void st_day_gone(void)
{
  begin();
  g_d->screen = WEATHERAPP_DAY;
  g_d->date   = 20261231;
}

static void st_places(void)
{
  begin();
  g_d->screen = WEATHERAPP_PLACES;
  g_d->focus[WEATHERAPP_PLACES] = WEATHERAPP_ROW_PLACE(2);
}

static void st_places_full(void)
{
  begin();
  place(&g_d->prefs.places[3], 4, "Placeholder-under-Specimen",
        "Mock Coast, Testland", 40);
  place(&g_d->prefs.places[4], 5, "Dummyford", "Mock Coast, Testland", 5);
  g_d->prefs.count = 5;
  g_d->screen = WEATHERAPP_PLACES;
}

static void st_places_here_off(void)
{
  begin();
  g_d->prefs.here = false;
  g_d->screen = WEATHERAPP_PLACES;
}

static void st_add(void)
{
  begin();
  g_d->screen = WEATHERAPP_ADD;
}

static void st_busy(void)
{
  st_add();
  strcpy(g_d->draft, "Mockhaven");
  g_d->sheet = WEATHERAPP_BUSY;
}

static void st_found(void)
{
  begin();
  g_d->screen = WEATHERAPP_FOUND;
  g_d->matches.count = 5;
  place(&g_d->matches.places[0], 0, "Mockhaven", "Mock Coast, Testland", 3);
  place(&g_d->matches.places[1], 0, "Mockhaven", "Sample Hills, Testland",
        640);
  place(&g_d->matches.places[2], 0, "Mockhaven East",
        "Sample Hills, Testland", 612);
  place(&g_d->matches.places[3], 0, "Mockhaven-on-Paper", "Nowhere",
        WEATHER_NO_HEIGHT);
  place(&g_d->matches.places[4], 0, "Old Mockhaven", "", 88);
}

static void notes(int note)
{
  st_add();
  strcpy(g_d->draft, "Mockhaven");
  g_d->sheet = WEATHERAPP_NOTE;
  g_d->about = note;
}

#define NOTES(name, note) \
  static void st_##name(void) \
  { \
    notes(note); \
  }

NOTES(note_nothing, WEATHERAPP_NOTE_NOTHING)
NOTES(note_offline, WEATHERAPP_NOTE_OFFLINE)
NOTES(note_short, WEATHERAPP_NOTE_SHORT)
NOTES(note_denied, WEATHERAPP_NOTE_DENIED)
NOTES(note_wait, WEATHERAPP_NOTE_WAIT)
NOTES(note_answer, WEATHERAPP_NOTE_FAIL + WEATHER_FAIL_ANSWER)

static void st_note_full(void)
{
  st_places_full();
  g_d->sheet = WEATHERAPP_NOTE;
  g_d->about = WEATHERAPP_NOTE_FULL;
}

static void st_note_here(void)
{
  st_places();
  g_d->sheet = WEATHERAPP_NOTE;
  g_d->about = WEATHERAPP_NOTE_HERE;
}

static void st_remove(void)
{
  st_places();
  g_d->sheet = WEATHERAPP_REMOVE;
  g_d->about = 2;
}

static void st_settings(void)
{
  begin();
  g_d->screen = WEATHERAPP_SETTINGS;
  g_d->prefs.units[WEATHER_SPEED] = WEATHER_UNIT(PNUT_UNIT_KMH);
}

static void st_unit(void)
{
  st_settings();
  g_d->sheet = WEATHERAPP_UNIT;
  g_d->about = WEATHER_SPEED;
}

static void st_about(void)
{
  begin();
  g_d->screen = WEATHERAPP_ABOUT;
}

/* Keys *********************************************************************/

static void k_options(void)
{
  key(KEYMAP_F1, true);
}

static void k_views(void)
{
  tap(60, 3 + 13 + 13);           /* The title */
}

static void k_page(void)
{
  key(' ', false);
}

static void k_end(void)
{
  int i;

  for (i = 0; i < 12; i++)
    {
      key('s', false);
    }
}

/* The look *****************************************************************/

/* Whether an area is within its ancestors, which clip what is drawn past
 * them; up and down not within one that scrolls
 */

static bool inside(FAR lv_obj_t *obj)
{
  FAR lv_obj_t *up;
  bool scrolls = false;
  lv_area_t a;
  lv_area_t b;

  lv_obj_get_coords(obj, &a);
  if (((FAR lv_label_t *)obj)->long_mode == LV_LABEL_LONG_DOT)
    {
      /* Its text, not the room it has */

      a.x2 = a.x1 - 1 +
             lv_text_get_width(lv_label_get_text(obj),
                               strlen(lv_label_get_text(obj)),
                               lv_obj_get_style_text_font(obj, 0),
                               lv_obj_get_style_text_letter_space(obj, 0));
    }

  for (up = lv_obj_get_parent(obj); up != NULL; up = lv_obj_get_parent(up))
    {
      lv_obj_get_coords(up, &b);
      scrolls = scrolls || (lv_obj_has_flag(up, LV_OBJ_FLAG_SCROLLABLE) &&
                            lv_obj_get_scroll_dir(up) == LV_DIR_VER);
      if (a.x1 < b.x1 || a.x2 > b.x2 ||
          (!scrolls && (a.y1 < b.y1 || a.y2 > b.y2)))
        {
          return false;
        }
    }

  return true;
}

/* A text not whole, told; the test fails at its end, with all of them */

#define bad(fmt, ...) \
  do \
    { \
      g_bad++; \
      print_error("%s, %s: " fmt "\n", name, \
                  g_lang != NULL ? g_lang : "en", __VA_ARGS__); \
    } \
  while (0)

/* A label none of whose text is missing: neither cut by the ellipsis nor
 * clipped by what it is in, nor, but where it scrolls, over the softkeys
 */

static void look_at(FAR lv_obj_t *obj, FAR const char *name)
{
  FAR lv_label_t *label = (FAR lv_label_t *)obj;
  lv_area_t a;
  uint32_t i;

  if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN))
    {
      return;
    }

  if (lv_obj_check_type(obj, &lv_label_class) &&
      lv_label_get_text(obj)[0] != '\0')
    {
      g_labels++;
      lv_obj_get_coords(obj, &a);
      if (label->long_mode == LV_LABEL_LONG_DOT &&
          label->dot_end != UINT32_MAX)
        {
          bad("cut: %s", lv_label_get_text(obj));
        }

      if (!inside(obj))
        {
          bad("clipped: %s, at %d,%d to %d,%d", lv_label_get_text(obj),
              (int)a.x1, (int)a.y1, (int)a.x2, (int)a.y2);
        }
    }

  for (i = 0; i < lv_obj_get_child_count(obj); i++)
    {
      look_at(lv_obj_get_child(obj, i), name);
    }
}

/* Two labels in a row apart: the header's title, the views' mark after it
 * and the page; the softkeys
 */

static void look_apart(FAR const char *name)
{
  FAR lv_obj_t *header = ui_top(&g_ui)->header;
  FAR const char *title = block_header_text(header, BLOCK_HEADER_TITLE);
  FAR const char *page = block_header_text(header, BLOCK_HEADER_PAGE);
  int32_t used = lv_text_get_width(title, strlen(title), &g_ui_text_bold,
                                   0) +
                 (page[0] != '\0' ? 6 + lv_text_get_width(page, strlen(page),
                                                 &g_ui_small, 0) : 0) +
                 (block_header_text(header, BLOCK_HEADER_VIEWS)[0] != '\0' ?
                  16 : 0);

  /* 44 is where the title starts, 22 what the battery's meter takes */

  if (used > FAKE_WIDTH - 44 - 22)
    {
      bad("the title has no room by %d: %s",
          (int)(used - (FAKE_WIDTH - 44 - 22)), title);
    }
}

/* Every text the app sent is whole: none fills its field to the end, where
 * the field's length would have cut it.  A row's value may: a day's
 * temperatures are all of it at their longest (test_weather_words).
 */

static void whole(FAR const char *name, FAR const char *text, size_t size)
{
  if (strlen(text) + 1 >= size)
    {
      bad("%zu bytes, all its field: %s", strlen(text), text);
    }
}

#define WHOLE(field) whole(name, field, sizeof(field))

static void look_sent(FAR const char *name,
                      FAR const pnut_ui_show_request_t *in)
{
  static const char dots[] = "\xe2\x80\xa6";
  int i;

  WHOLE(in->title);
  WHOLE(in->middle);
  for (i = 0; i < in->options_count; i++)
    {
      WHOLE(in->options[i].label);
    }

  for (i = 0; in->has_views && i < in->views.views_count; i++)
    {
      if (strstr(in->views.views[i].label, dots) == NULL)
        {
          WHOLE(in->views.views[i].label);
        }
    }

  switch (in->which_content)
    {
      case PNUT_UI_SHOW_REQUEST_DETAIL_TAG:
        for (i = 0; i < in->content.detail.items_count; i++)
          {
            WHOLE(in->content.detail.items[i].label);
            WHOLE(in->content.detail.items[i].value.text);
          }

        break;

      case PNUT_UI_SHOW_REQUEST_LIST_TAG:
        for (i = 0; i < in->content.list.rows_count; i++)
          {
            WHOLE(in->content.list.rows[i].title);
            WHOLE(in->content.list.rows[i].detail);
          }

        break;

      case PNUT_UI_SHOW_REQUEST_EMPTY_TAG:
        WHOLE(in->content.empty.heading);
        WHOLE(in->content.empty.text);
        break;

      case PNUT_UI_SHOW_REQUEST_CONFIRM_TAG:
        WHOLE(in->content.confirm.question);
        WHOLE(in->content.confirm.detail);
        WHOLE(in->content.confirm.confirm);
        break;

      case PNUT_UI_SHOW_REQUEST_FORM_TAG:
        for (i = 0; i < in->content.form.rows_count; i++)
          {
            WHOLE(in->content.form.rows[i].label);
            if (in->content.form.rows[i].which_value ==
                PNUT_UI_FORM_ROW_TEXT_TAG)
              {
                WHOLE(in->content.form.rows[i].value.text);
              }
          }

        break;

      case PNUT_UI_SHOW_REQUEST_CHOICE_TAG:
        WHOLE(in->content.choice.note);
        for (i = 0; i < in->content.choice.items_count; i++)
          {
            WHOLE(in->content.choice.items[i].title);
            WHOLE(in->content.choice.items[i].detail);
          }

        break;

      default:
        break;
    }
}

/* The scenes, one after the other: the state and its Show, the keys, the
 * look
 */

static void send_scene(FAR const struct scene_s *scene)
{
  scene->state();
  textdomain(WEATHER_APP_ID);     /* The app's words, then the UI's */
  weatherapp_build(g_d);
  look_sent(scene->name, &g_d->show);
  app_send_show(&g_app, &g_d->show);
  if (g_d->sheet != 0)
    {
      weatherapp_build_sheet(g_d);
      look_sent(scene->name, &g_d->show);
      app_send_show(&g_app, &g_d->show);
    }

  textdomain(UI_DOMAIN);
}

static void scenes_tick(FAR struct pnut_loop_s *loop,
                        FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR const struct scene_s *scene = &g_scenes[g_at];
  char name[64];

  switch (g_phase)
    {
      case 0:
        send_scene(scene);
        break;

      case 1:
        assert_int_equal(g_app.status, PNUT_STATUS_OK);
        if (scene->keys != NULL)
          {
            scene->keys();
          }

        break;

      default:
        snprintf(name, sizeof(name), "%s%sweather-%s",
                 g_lang != NULL ? g_lang : "", g_lang != NULL ? "-" : "",
                 scene->name);
        display_draw_now(&g_ui.display);
        if (scene->kept == EACH || (scene->kept == KEPT && g_lang == NULL))
          {
            save(name);
          }

        look_at(ui_top(&g_ui)->root, scene->name);
        look_apart(scene->name);

        /* The options, or the views' menu, closed before the next */

        if (scene->keys == k_options || scene->keys == k_views)
          {
            key(KEYMAP_BACKSPACE, true);
          }

        g_at++;
        if (g_at == g_nscenes)
          {
            pnut_loop_stop(loop, 0);
            return;
          }

        break;
    }

  g_phase = (g_phase + 1) % 3;
}

static void scenes_begin(void)
{
  g_at    = 0;
  g_phase = 0;
  assert_int_equal(pnut_timer_start(g_loop, PHASE_MS, PHASE_MS, scenes_tick,
                                    NULL, NULL), 0);
}

static void connect_app(void)
{
  input_set_layout(&g_input, "blackberry-q20");
  app_connect(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, NULL, 32);
}

static void draw(FAR const struct scene_s *scenes, int n)
{
  static const char * const langs[] =
  {
    NULL, "pl", "fr"
  };

  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, scenes_begin },
  };

  size_t i;

  g_bad     = 0;
  g_scenes  = scenes;
  g_nscenes = n;
  for (i = 0; i < sizeof(langs) / sizeof(langs[0]); i++)
    {
      slot(langs[i]);
      g_labels = 0;
      run(steps, 3);
      assert_true(g_lang == NULL ? getenv("LANG") == NULL :
                  getenv("LANG") != NULL &&
                  strcmp(getenv("LANG"), g_lang) == 0);
      assert_int_equal(g_at, n);
      assert_true(g_labels > 5 * n);
    }

  assert_int_equal(g_bad, 0);
}

#define DRAW(scenes) draw(scenes, sizeof(scenes) / sizeof(scenes[0]))

static int setup(void **state)
{
  fake_setup(state);
  strcpy(g_named, WEATHER_APP_ID);
  g_manifest_name = "Weather";
  write_manifest(WEATHER_APP_ID, "weather",
                 sizeof(g_templates) / sizeof(g_templates[0]), g_templates);
  g_d = calloc(1, sizeof(*g_d));
  assert_non_null(g_d);
  g_now = FIX_DAY + 14 * 3600 + 7 * 60;
  textdomain(UI_DOMAIN);
  return 0;
}

static int teardown(void **state)
{
  free(g_d);
  slot(NULL);
  g_now = FAKE_NOW;
  return fake_teardown(state);
}

/****************************************************************************
 * Name: test_weather_now
 *
 * Description:
 *   Now: as it is most days, its Options, its places; old and offline; its
 *   days alone left; each line that says how it stands; a place whose
 *   clocks are its own.
 ****************************************************************************/

static void test_weather_now(void **state)
{
  static const struct scene_s scenes[] =
  {
    { "now", st_now, NULL, EACH },
    { "now-options", st_now, k_options, EACH },
    { "now-views", st_now, k_views, KEPT },
    { "now-old", st_now_old, NULL, EACH },
    { "now-days-left", st_now_days, NULL, KEPT },
    { "now-failed", st_now_failed, NULL, LOOKED },
    { "now-updating", st_now_updating, NULL, LOOKED },
    { "now-elsewhere", st_now_elsewhere, NULL, LOOKED },
    { "now-no-position", st_now_no_position, NULL, LOOKED },
    { "now-not-allowed", st_now_not_allowed, NULL, KEPT },
    { "now-loc-silent", st_now_loc_silent, NULL, LOOKED },
    { "now-no-internet", st_now_no_internet, NULL, LOOKED },
    { "now-zone", st_now_zone, NULL, KEPT },
    { "now-snow", st_now_ridge, NULL, LOOKED }
  };

  DRAW(scenes);
}

/****************************************************************************
 * Name: test_weather_hours
 *
 * Description:
 *   Next 24 hours, its first rows and its last; from an old forecast; all
 *   of tomorrow; no hour left.
 ****************************************************************************/

static void test_weather_hours(void **state)
{
  static const struct scene_s scenes[] =
  {
    { "hours", st_hours, NULL, EACH },
    { "hours-end", st_hours, k_end, KEPT },
    { "hours-old", st_hours_old, NULL, LOOKED },
    { "tomorrow", st_tomorrow, NULL, KEPT },
    { "tomorrow-end", st_tomorrow, k_end, LOOKED },
    { "hours-passed", st_hours_passed, NULL, KEPT }
  };

  DRAW(scenes);
}

/****************************************************************************
 * Name: test_weather_days
 *
 * Description:
 *   Next days, both pages, and the days an old forecast has left; a later
 *   day's own figures, sure and less sure, and one no forecast has.
 ****************************************************************************/

static void test_weather_days(void **state)
{
  static const struct scene_s scenes[] =
  {
    { "days", st_days, NULL, EACH },
    { "days-2", st_days, k_page, EACH },
    { "days-left", st_days_old, NULL, KEPT },
    { "day", st_day, NULL, EACH },
    { "day-less-sure", st_day_less_sure, NULL, KEPT },
    { "day-gone", st_day_gone, NULL, LOOKED }
  };

  DRAW(scenes);
}

/****************************************************************************
 * Name: test_weather_places
 *
 * Description:
 *   Places, its Options, as many as there may be; Here off; a place
 *   removed; the search's Form, its sheet, what it found, each way it does
 *   not.
 ****************************************************************************/

static void test_weather_places(void **state)
{
  static const struct scene_s scenes[] =
  {
    { "places", st_places, NULL, EACH },
    { "places-options", st_places, k_options, KEPT },
    { "places-here-off", st_places_here_off, NULL, KEPT },
    { "remove", st_remove, NULL, KEPT },
    { "full", st_note_full, NULL, KEPT },
    { "here-stays", st_note_here, NULL, LOOKED },
    { "add", st_add, NULL, KEPT },
    { "looking-up", st_busy, NULL, KEPT },
    { "found", st_found, NULL, EACH },
    { "found-end", st_found, k_end, LOOKED },
    { "none-found", st_note_nothing, NULL, KEPT },
    { "search-offline", st_note_offline, NULL, LOOKED },
    { "search-short", st_note_short, NULL, LOOKED },
    { "search-denied", st_note_denied, NULL, LOOKED },
    { "search-wait", st_note_wait, NULL, LOOKED },
    { "search-failed", st_note_answer, NULL, LOOKED }
  };

  DRAW(scenes);
}

/****************************************************************************
 * Name: test_weather_none
 *
 * Description:
 *   What stands in a forecast's place: no place yet, each reason there is
 *   no position, no time, no link, no permission, each way the service
 *   fails.
 ****************************************************************************/

static void test_weather_none(void **state)
{
  static const struct scene_s scenes[] =
  {
    { "first", st_first, NULL, EACH },
    { "finding", st_finding, NULL, KEPT },
    { "position-denied", st_loc_denied, NULL, EACH },
    { "position-closed", st_loc_closed, NULL, LOOKED },
    { "no-signal", st_no_signal, NULL, KEPT },
    { "no-receiver", st_no_receiver, NULL, LOOKED },
    { "position-busy", st_loc_busy, NULL, LOOKED },
    { "position-silent", st_loc_silent, NULL, LOOKED },
    { "no-time", st_no_time, NULL, KEPT },
    { "offline", st_offline, NULL, KEPT },
    { "getting", st_getting, NULL, KEPT },
    { "internet-denied", st_net_denied, NULL, LOOKED },
    { "internet-closed", st_net_closed, NULL, LOOKED },
    { "fail-network", st_fail_network, NULL, LOOKED },
    { "fail-timeout", st_fail_timeout, NULL, LOOKED },
    { "fail-limit", st_fail_limit, NULL, LOOKED },
    { "fail-service", st_fail_service, NULL, LOOKED },
    { "fail-answer", st_fail_answer, NULL, KEPT },
    { "fail-time", st_fail_time, NULL, LOOKED },
    { "fail-https", st_fail_https, NULL, LOOKED },
    { "fail-phone", st_fail_phone, NULL, LOOKED }
  };

  DRAW(scenes);
}

/****************************************************************************
 * Name: test_weather_settings
 *
 * Description:
 *   Settings, a measure's units over it; About.
 ****************************************************************************/

static void test_weather_settings(void **state)
{
  static const struct scene_s scenes[] =
  {
    { "settings", st_settings, NULL, EACH },
    { "unit", st_unit, NULL, KEPT },
    { "about", st_about, NULL, KEPT }
  };

  DRAW(scenes);
}

/****************************************************************************
 * Name: test_weather_widest
 *
 * Description:
 *   Every line made of values, with every weather there is and values as
 *   wide as they come (46 degrees below zero, 99 mm or cm in a day, a wind
 *   of 200 km/h), in each language and in both kinds of units: each as
 *   wide as its line on the screen at most, as measured there.
 ****************************************************************************/

/* What a line has on the screen: an item's value, with an icon and
 * without; a row's title and detail and its value together
 */

static int32_t g_item_icon;
static int32_t g_item_plain;
static int32_t g_row_all;

static int32_t child_width(FAR lv_obj_t *row, int i)
{
  return lv_obj_get_width(lv_obj_get_child(row, i));
}

static void k_measure_now(void)
{
  FAR struct app_scr_s *st = ui_top(&g_ui)->state;

  g_item_icon = child_width(lv_obj_get_child(st->t.detail.list.box, 1), 0);
}

static void k_measure_hours(void)
{
  FAR struct app_scr_s *st = ui_top(&g_ui)->state;

  g_item_plain = child_width(lv_obj_get_child(st->t.detail.list.box, 1), 0);
}

static void k_measure_days(void)
{
  FAR struct app_scr_s *st = ui_top(&g_ui)->state;

  g_row_all = child_width(st->t.list.rows[0], 1) +
              child_width(st->t.list.rows[0], 2);
}

static int32_t wide(FAR const char *text, FAR const lv_font_t *font)
{
  return lv_text_get_width(text, strlen(text), font, 0);
}

static void widest_look(FAR const char *name)
{
  FAR const pnut_ui_detail_t *dt = &g_d->show.content.detail;
  FAR const pnut_ui_list_t *l = &g_d->show.content.list;
  FAR const pnut_ui_row_t *row;
  int32_t room;
  int i;

  textdomain(WEATHER_APP_ID);
  weatherapp_build(g_d);
  textdomain(UI_DOMAIN);
  look_sent(name, &g_d->show);
  for (i = 0; g_d->show.which_content == PNUT_UI_SHOW_REQUEST_DETAIL_TAG &&
              i < dt->items_count; i++)
    {
      room = dt->items[i].icon[0] != '\0' ? g_item_icon : g_item_plain;
      if (wide(dt->items[i].value.text, &g_ui_text) > room)
        {
          bad("%d px of %d: %s", (int)wide(dt->items[i].value.text,
                                           &g_ui_text), (int)room,
              dt->items[i].value.text);
        }
    }

  for (i = 0; g_d->show.which_content == PNUT_UI_SHOW_REQUEST_LIST_TAG &&
              i < l->rows_count; i++)
    {
      row  = &l->rows[i];
      room = g_row_all - (row->which_value == PNUT_UI_ROW_TEXT_TAG ?
                          wide(row->value.text, &g_ui_small) : 0);
      if (row->lead[0] != '\0' && wide(row->detail, &g_ui_text) > room)
        {
          bad("%d px of %d: %s", (int)wide(row->detail, &g_ui_text),
              (int)room, row->detail);
        }
    }
}

static void widest(int code)
{
  FAR struct weather_s *w = &g_d->spots[1].w;
  int i;

  g_d->place = 1;
  for (i = 0; i < WEATHER_HOURS; i++)
    {
      w->hours[i].temp  = -456;
      w->hours[i].feels = -456;
      w->hours[i].wind  = 555;
      w->hours[i].gust  = 555;
      w->hours[i].dir   = 225;
      w->hours[i].code  = i < 2 || i > 8 ? 3 : code;
      w->hours[i].rain  = i < 2 || i > 8 ? 0 : 140;
    }

  w->now.temp  = -456;
  w->now.feels = -456;
  w->now.wind  = 555;
  w->now.dir   = 225;
  w->now.code  = code;
  for (i = 0; i < WEATHER_DAYS; i++)
    {
      w->days[i].high = -444;
      w->days[i].low  = -456;
      w->days[i].code = code;
      w->days[i].rain = 990;
      w->days[i].snow = 990;
      w->days[i].gust = 555;
      w->days[i].wind = 555;
      w->days[i].dir  = 225;
      w->days[i].chance = 100;
    }

  g_d->screen = WEATHERAPP_NOW;
  widest_look("now");
  for (i = 2; i < WEATHER_HOURS; i++)
    {
      w->hours[i].code = code;    /* All night, and all day */
      w->hours[i].rain = 20;
    }

  widest_look("now, long");
  g_d->screen = WEATHERAPP_HOURS;
  widest_look("hours");
  for (i = 0; i < WEATHER_HOURS; i += 2)
    {
      w->hours[i].code = 3;       /* On and off */
      w->hours[i].rain = 0;
    }

  widest_look("hours, broken");
  g_d->screen = WEATHERAPP_DAYS;
  widest_look("days");
  g_d->screen = WEATHERAPP_DAY;
  g_d->date   = 20261223;
  widest_look("day");
  g_d->screen = WEATHERAPP_PLACES;
  widest_look("places");

  /* Dry, but a gale on its days */

  g_d->screen = WEATHERAPP_NOW;
  for (i = 0; i < WEATHER_DAYS; i++)
    {
      w->days[i].gust = 0;
    }

  widest_look("now, calm");
}

static void test_weather_widest(void **state)
{
  static const struct scene_s scenes[] =
  {
    { "now", st_now, k_measure_now, LOOKED },
    { "hours", st_hours, k_measure_hours, LOOKED },
    { "days", st_days, k_measure_days, LOOKED }
  };

  static const char * const langs[] =
  {
    NULL, "pl", "fr"
  };

  size_t i;
  int units;
  int code;

  DRAW(scenes);
  assert_true(g_item_icon > 150 && g_item_plain > g_item_icon);
  assert_true(g_row_all > 150);
  for (i = 0; i < sizeof(langs) / sizeof(langs[0]); i++)
    {
      slot(langs[i]);
      pnut_language_apply(CONFIG_LIBC_LOCALE_PATH);     /* As the loop */
      assert_true((getenv("LANG") != NULL) == (langs[i] != NULL));
      for (units = 0; units < 2; units++)
        {
          for (code = 0; code < 100; code++)
            {
              if (strcmp(weather_icon(code, true), "wx-unknown") == 0 &&
                  code != 99 && code != 4)
                {
                  continue;       /* One not known is as any other */
                }

              begin();
              if (units == 1)
                {
                  weather_prefs_unit(&g_d->prefs, WEATHER_TEMPERATURE,
                                     WEATHER_UNIT(PNUT_UNIT_F));
                  weather_prefs_unit(&g_d->prefs, WEATHER_SPEED,
                                     WEATHER_UNIT(PNUT_UNIT_KMH));
                  weather_prefs_unit(&g_d->prefs, WEATHER_LENGTH,
                                     WEATHER_UNIT(PNUT_UNIT_IN));
                }

              widest(code);
            }
        }
    }

  assert_int_equal(g_bad, 0);
}

/****************************************************************************
 * Name: test_weather_sheets
 *
 * Description:
 *   The system's permission sheets as they come over Weather, with its
 *   manifest's reasons and the service's hosts: whole, in each language.
 ****************************************************************************/

static void sheet_text(int kind, FAR const char *reason)
{
  static pnut_app_manifest_t m;
  char title[UI_TEXT_MAX];
  char text[PERM_TEXT_MAX];
  size_t i;

  memset(&m, 0, sizeof(m));
  strcpy(m.name, "Weather");
  m.has_internet = true;
  strcpy(m.internet.reason, g_net_reason);
  m.internet.hosts_count = weather_source()->nhosts;
  for (i = 0; i < weather_source()->nhosts; i++)
    {
      strcpy(m.internet.hosts[i], weather_source()->hosts[i]);
    }

  m.has_location = true;
  strcpy(m.location.approximate, g_loc_reason);
  assert_int_equal(perm_sheet_text(&m, kind, title, sizeof(title), text,
                                   sizeof(text)), 0);

  /* Nothing of it given up for want of room */

  assert_non_null(strstr(text, reason));
  for (i = 0; kind == PERM_INTERNET && i < weather_source()->nhosts; i++)
    {
      assert_non_null(strstr(text, weather_source()->hosts[i]));
    }

  assert_int_equal(ui_options_asked(ui_top(&g_ui), UI_T_PERMISSION_HEAD,
                                    title, text, (FAR const char *[])
                                    {
                                      UI_T_ALLOW, UI_T_DONT_ALLOW
                                    }, "yn", 2, NULL, NULL), 0);
}

static void sheet_internet(void)
{
  sheet_text(PERM_INTERNET, g_net_reason);
}

static void sheet_location(void)
{
  sheet_text(PERM_LOCATION, g_loc_reason);
}

static void test_weather_sheets(void **state)
{
  static const struct scene_s scenes[] =
  {
    { "ask-location", st_finding, sheet_location, KEPT },
    { "ask-internet", st_getting, sheet_internet, KEPT }
  };

  static char toml[4096];
  FILE *f = fopen(ETC_DIR "/../src/apps/weather/manifest.toml", "r");

  assert_non_null(f);
  toml[fread(toml, 1, sizeof(toml) - 1, f)] = '\0';
  fclose(f);
  assert_non_null(strstr(toml, g_net_reason));
  assert_non_null(strstr(toml, g_loc_reason));
  DRAW(scenes);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_weather_now, setup, teardown),
    cmocka_unit_test_setup_teardown(test_weather_hours, setup, teardown),
    cmocka_unit_test_setup_teardown(test_weather_days, setup, teardown),
    cmocka_unit_test_setup_teardown(test_weather_places, setup, teardown),
    cmocka_unit_test_setup_teardown(test_weather_none, setup, teardown),
    cmocka_unit_test_setup_teardown(test_weather_settings, setup, teardown),
    cmocka_unit_test_setup_teardown(test_weather_widest, setup, teardown),
    cmocka_unit_test_setup_teardown(test_weather_sheets, setup, teardown)
  };

  return cmocka_run_group_tests_name("ui_weather", tests, NULL, NULL);
}
