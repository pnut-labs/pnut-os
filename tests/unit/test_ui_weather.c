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
 * the end of its line or of its field, none over the softkeys.  Now and
 * Next 24 hours in both their ways: with the headline and the chart, and as
 * text, for a system UI without them.  And the system's own permission
 * sheets, with what the app's manifest says.
 * Last, the app itself beside the system UI, by the owner's keys: the
 * sheets as they come over it, what it says without, and what it changes in
 * place.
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
#include "dates.h"
#include "describe.h"
#include "full.h"
#include "keymap.h"
#include "perm.h"
#include "text.h"

#include "weather_fixture.h"
#include "weather_rules.h"
#include "weather_store.h"
#include "weather_words.h"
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
 * is looked at in every language; in one that is CUT, kept in English, a
 * row's name is too long for its line, and the system's dots are right; in
 * one that is NAMED, kept in each, a place's name is too long for the
 * header beside its tag, and is what gives way there (the design note):
 * Places has it whole.
 */

enum kept_e
{
  LOOKED = 0,
  KEPT,
  EACH,
  CUT,
  NAMED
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

static FAR struct weatherapp_s *g_d;
static FAR const char *g_lang;    /* NULL: English */
static uint32_t g_level;          /* The catalogue level Welcome gave */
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

/* The app's own manifest, as on the device, in place of the test's */

static void own_manifest(void)
{
  char cmd[256];

  snprintf(cmd, sizeof(cmd), "cp %s/%s.manifest %s/", APPS_DIR,
           WEATHER_APP_ID, g_apps);
  assert_int_equal(system(cmd), 0);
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
  g_d->level     = g_level;
  g_d->phone.decimal = UI_T_DECIMAL[0];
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

/* The ridge far below zero, all of it colder by as much as its now is */

static void st_now_ridge(void)
{
  FAR struct weather_s *w = &g_d->spots[2].w;
  int i;

  begin();
  g_d->place = 2;
  for (i = 0; i < WEATHER_HOURS; i++)
    {
      w->hours[i].temp  -= 104;
      w->hours[i].feels -= 104;
    }

  for (i = 0; i < WEATHER_DAYS; i++)
    {
      w->days[i].high -= 104;
      w->days[i].low  -= 104;
    }

  w->now.feels = -113;
}

/* The haven without a drop, its days too */

static void st_now_dry(void)
{
  FAR struct weather_s *w = &g_d->spots[3].w;
  int i;

  begin();
  g_d->place = 3;
  for (i = 0; i < WEATHER_HOURS; i++)
    {
      w->hours[i].temp  += 39;
      w->hours[i].rain   = 0;
      w->hours[i].chance = 5;
    }

  for (i = 0; i < WEATHER_DAYS; i++)
    {
      w->days[i].code = 1;
      w->days[i].rain = 0;
      w->days[i].snow = 0;
    }
}

/* In the other units, as the owner may set them for Weather alone */

static void other_units(void)
{
  weather_prefs_unit(&g_d->prefs, WEATHER_TEMPERATURE,
                     WEATHER_UNIT(PNUT_UNIT_F));
  weather_prefs_unit(&g_d->prefs, WEATHER_SPEED,
                     WEATHER_UNIT(PNUT_UNIT_KMH));
  weather_prefs_unit(&g_d->prefs, WEATHER_LENGTH,
                     WEATHER_UNIT(PNUT_UNIT_IN));
}

static void st_now_units(void)
{
  begin();
  other_units();
}

/* A name as long as the title takes one */

static void st_now_long(void)
{
  begin();
  g_d->place = 1;
  strcpy(g_d->prefs.places[0].name, "Exampleton Mockville");
}

static void st_now_long_old(void)
{
  st_now_long();
  aged(24 * 3600);
  g_d->spots[1].w = g_d->spots[WEATHER_HERE].w;
  g_d->online = false;
}

/* The haven with neither feels-like nor wind given */

static void st_now_calm(void)
{
  st_now_dry();
  g_d->spots[3].w.now.feels = WEATHER_NO_TEMP;
  g_d->spots[3].w.now.wind  = WEATHER_NO_WIND;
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

/* ... and so of yesterday, which is all there is until it is allowed */

static void st_now_no_internet_old(void)
{
  st_now_old();
  g_d->online   = true;
  g_d->perms[0] = CLOSED;
}

static void st_now_not_allowed_old(void)
{
  st_now_old();
  g_d->perms[1] = DENIED;
}

static void st_now_no_internet_days(void)
{
  st_now_days();
  g_d->perms[0] = DENIED;
}

static void st_now_no_internet_note(void)
{
  st_now_no_internet();
  g_d->sheet = WEATHERAPP_NOTE;
  g_d->about = WEATHERAPP_NOTE_INTERNET;
}

static void st_now_not_allowed_note(void)
{
  st_now_not_allowed();
  g_d->sheet = WEATHERAPP_NOTE;
  g_d->about = WEATHERAPP_NOTE_POSITION;
}

static void st_now_zone(void)
{
  begin();
  g_d->place = 1;
  g_d->spots[1].w.offset  = 5 * 3600 + 45 * 60;
  g_d->spots[1].w.zone[0] = '\0';
}

/* ... with how it stands to say too: more lines than the headline has */

static void st_now_zone_old(void)
{
  st_now_zone();
  g_d->spots[1].w.fetched -= 14 * 3600;
  g_d->online = false;
}

/* A place at UTC+5:45, its zone one the phone knows */

static void st_hours_zone(void)
{
  st_now_zone();
  strcpy(g_d->spots[1].w.zone, "Asia/Kathmandu");
  g_d->screen = WEATHERAPP_HOURS;
}

static void st_hours_zone_failed(void)
{
  st_hours_zone();
  g_d->spots[1].fail   = WEATHER_FAIL_NETWORK;
  g_d->spots[1].failed = g_now;
}

static void st_tomorrow_zone(void)
{
  st_hours_zone();
  g_d->tomorrow = true;
}

/* ... and one it does not, its forecast 14 hours old, offline */

static void st_hours_zone_old(void)
{
  st_now_zone_old();
  g_d->screen = WEATHERAPP_HOURS;
}

/* ... or two days */

static void st_text_zone(void)
{
  st_now_zone();
  g_d->place = WEATHER_HERE;
  aged(40 * 3600);
  g_d->spots[WEATHER_HERE].w.offset  = 5 * 3600 + 45 * 60;
  g_d->spots[WEATHER_HERE].w.zone[0] = '\0';
  g_d->online = false;
  g_d->screen = WEATHERAPP_HOURS;
}

static void st_day_zone(void)
{
  st_text_zone();
  g_d->screen = WEATHERAPP_DAY;
  g_d->date   = 20261221;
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

/* Ten hours old: the second window has a part of its hours */

static void st_hours_part(void)
{
  begin();
  aged(10 * 3600);
  g_d->screen = WEATHERAPP_HOURS;
}

static void st_hours_no_internet(void)
{
  st_now_no_internet_old();
  g_d->screen = WEATHERAPP_HOURS;
}

static void st_hours_failed(void)
{
  st_now_failed();
  g_d->screen = WEATHERAPP_HOURS;
}

static void st_hours_updating(void)
{
  st_now_updating();
  g_d->screen = WEATHERAPP_HOURS;
}

static void st_hours_elsewhere(void)
{
  st_now_elsewhere();
  g_d->screen = WEATHERAPP_HOURS;
}

static void st_hours_ridge(void)
{
  st_now_ridge();
  g_d->screen = WEATHERAPP_HOURS;
}

static void st_hours_dry(void)
{
  st_now_dry();
  g_d->screen = WEATHERAPP_HOURS;
}

static void st_hours_units(void)
{
  st_now_units();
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

static void st_days_no_internet(void)
{
  st_now_no_internet_days();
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

static void st_places_long(void)
{
  begin();
  place(&g_d->prefs.places[0], 1,
        "Placeholder-under-Specimen-on-the-Paper", "Mock Coast, Testland",
        12);
  g_d->screen = WEATHERAPP_PLACES;
}

static void st_places_named(void)
{
  st_now_long();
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
NOTES(note_internet, WEATHERAPP_NOTE_INTERNET)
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

static void st_not_saved(void)
{
  st_settings();
  g_d->sheet = WEATHERAPP_NOTE;
  g_d->about = WEATHERAPP_NOTE_SAVE;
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

static void k_window(void)
{
  key('d', false);                /* The chart's second window */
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
          label->dot_end != UINT32_MAX && g_scenes[g_at].kept != CUT)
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
 * and the page, before which the app's tag is whole; where a place's name
 * is to give way to it, that it does.  44 is where the title starts, 22
 * what the battery's meter takes.
 */

#define HEAD_ROOM    (FAKE_WIDTH - 44 - 22)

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

  if (g_scenes[g_at].kept == NAMED)
    {
      assert_true(used > HEAD_ROOM);
    }
  else if (used > HEAD_ROOM)
    {
      bad("the title has no room by %d: %s", (int)(used - HEAD_ROOM), title);
    }

  if (strncmp(page, g_d->show.tag.text, strlen(g_d->show.tag.text)) != 0)
    {
      bad("the tag is cut: %s", page);
    }
}

static int32_t wide(FAR const char *text, FAR const lv_font_t *font)
{
  return lv_text_get_width(text, strlen(text), font, 0);
}

/* Every line of a headline and of a chart's notes whole in the room it has,
 * where the system UI would cut it with dots, and the chart's words at its
 * right, beside the days, whichever window is shown.  The rooms are as
 * measured on the screen (k_measure_now(), k_measure_hours()).
 */

static int32_t g_head_room;
static int32_t g_item_plain;

static void look_line(FAR const char *name, FAR const char *text,
                      FAR const lv_font_t *font, int32_t room)
{
  if (room > 0 && wide(text, font) > room)
    {
      bad("%d px of %d: %s", (int)wide(text, font), (int)room, text);
    }
}

/* A label's, in the capitals it is drawn in */

static void look_caps(FAR const char *name, FAR const char *text,
                      int32_t room)
{
  char caps[128];
  int32_t w;

  full_caps(caps, sizeof(caps), text);
  w = lv_text_get_width(caps, strlen(caps), &g_ui_small, THEME_CAPS_SPACE);
  if (room > 0 && w > room)
    {
      bad("%d px of %d: %s", (int)w, (int)room, caps);
    }
}

static void look_blocks(FAR const char *name,
                        FAR const pnut_ui_detail_t *dt)
{
  int i;
  int k;

  if (dt->has_headline)
    {
      look_line(name, dt->headline.bold, &g_ui_text_bold, g_head_room);
      for (i = 0; i < dt->headline.lines_count; i++)
        {
          assert_true(dt->headline.lines[i][0] != '\0');
          look_line(name, dt->headline.lines[i], &g_ui_text, g_head_room);
        }
    }

  for (k = 0; dt->has_chart && k < dt->chart.notes_count; k++)
    {
      for (i = 0; i < dt->chart.notes[k].notes_count; i++)
        {
          look_line(name, dt->chart.notes[k].notes[i].value, &g_ui_text,
                    g_item_plain);
          look_caps(name, dt->chart.notes[k].notes[i].label, g_item_plain);
        }
    }
}

/* The app's words at a chart's right, beside its days: 12 px between them,
 * as chart.c draws the two
 */

static void look_source(FAR const char *name, FAR const char *days,
                        FAR const char *source)
{
  char caps[64];

  full_caps(caps, sizeof(caps), days);
  look_line(name, source, &g_ui_small, FAKE_WIDTH - 2 * 8 - 12 -
            lv_text_get_width(caps, strlen(caps), &g_ui_small,
                              THEME_CAPS_SPACE));
}

/* The same of a chart's header as it was sent: its title, the tag and the
 * window's number, all three whole
 */

static void look_head(FAR const char *name)
{
  FAR const pnut_ui_show_request_t *in = &g_d->show;
  FAR const pnut_ui_chart_t *c = &in->content.detail.chart;
  bool pages = c->line.values_count > c->window;
  char right[40];

  snprintf(right, sizeof(right), "%s%s%s", in->tag.text,
           pages && in->tag.text[0] != '\0' ? UI_DOT : "",
           pages ? "1/2" : "");
  look_line(name, right, &g_ui_small,
            HEAD_ROOM - 6 - wide(in->title, &g_ui_text_bold));
}

static void look_chart(FAR const char *name)
{
  FAR struct app_scr_s *st = ui_top(&g_ui)->state;

  if (st->tpl == &g_tpl_detail && st->t.detail.chart.block != NULL)
    {
      look_source(name, st->t.detail.chart.days, st->t.detail.chart.source);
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

static void look_sent_blocks(FAR const char *name,
                             FAR const pnut_ui_detail_t *dt)
{
  int i;
  int k;

  WHOLE(dt->headline.bold);
  WHOLE(dt->chart.source);
  WHOLE(dt->chart.line.unit);
  WHOLE(dt->chart.bars.unit);
  for (i = 0; i < dt->headline.lines_count; i++)
    {
      WHOLE(dt->headline.lines[i]);
    }

  for (k = 0; k < dt->chart.notes_count; k++)
    {
      for (i = 0; i < dt->chart.notes[k].notes_count; i++)
        {
          WHOLE(dt->chart.notes[k].notes[i].label);
          WHOLE(dt->chart.notes[k].notes[i].value);
        }
    }
}

static void look_sent(FAR const char *name,
                      FAR const pnut_ui_show_request_t *in)
{
  static const char dots[] = "\xe2\x80\xa6";
  int i;

  WHOLE(in->title);
  WHOLE(in->middle);
  WHOLE(in->tag.text);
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

        look_sent_blocks(name, &in->content.detail);
        look_blocks(name, &in->content.detail);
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
        if (scene->kept == EACH || scene->kept == NAMED ||
            (scene->kept != LOOKED && g_lang == NULL))
          {
            save(name);
          }

        look_at(ui_top(&g_ui)->root, scene->name);
        look_apart(scene->name);
        look_chart(scene->name);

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
  g_level = WEATHERAPP_LEVEL_BLOCKS;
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
 *   days alone left, as text; each line that says how it stands; what is
 *   not allowed, and in its last item, and on the sheet that opens, where
 *   to allow it; a place whose clocks are its own, with that to say too;
 *   snow, far below zero; no rain, and less to say of the air; a place's
 *   name as long as the title takes, new and old; other units.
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
    { "now-failed", st_now_failed, NULL, KEPT },
    { "now-updating", st_now_updating, NULL, KEPT },
    { "now-elsewhere", st_now_elsewhere, NULL, LOOKED },
    { "now-no-position", st_now_no_position, NULL, LOOKED },
    { "now-not-allowed", st_now_not_allowed, NULL, KEPT },
    { "now-loc-silent", st_now_loc_silent, NULL, LOOKED },
    { "now-no-internet", st_now_no_internet, NULL, KEPT },
    { "now-no-internet-end", st_now_no_internet, k_end, EACH },
    { "now-no-internet-old", st_now_no_internet_old, NULL, EACH },
    { "now-no-internet-days", st_now_no_internet_days, k_end, LOOKED },
    { "now-no-internet-note", st_now_no_internet_note, NULL, EACH },
    { "now-not-allowed-end", st_now_not_allowed, k_end, LOOKED },
    { "now-not-allowed-old", st_now_not_allowed_old, NULL, LOOKED },
    { "now-not-allowed-note", st_now_not_allowed_note, NULL, LOOKED },
    { "now-zone", st_now_zone, NULL, KEPT },
    { "now-zone-old", st_now_zone_old, NULL, KEPT },
    { "now-snow", st_now_ridge, NULL, KEPT },
    { "now-dry", st_now_dry, NULL, LOOKED },
    { "now-calm", st_now_calm, NULL, KEPT },
    { "now-long", st_now_long, NULL, NAMED },
    { "now-long-old", st_now_long_old, NULL, NAMED },
    { "now-units", st_now_units, NULL, LOOKED }
  };

  DRAW(scenes);
}

/****************************************************************************
 * Name: test_weather_hours
 *
 * Description:
 *   Next 24 hours: its chart, both windows, the second with a part of its
 *   hours too; what is under it; from an old forecast, one window; being
 *   updated, not updated, and for another area, which the header says;
 *   snow, far below zero; no rain; other units; a place in another zone,
 *   in its own time, new, not updated and old; all of tomorrow, there too;
 *   no hour left.
 ****************************************************************************/

static void test_weather_hours(void **state)
{
  static const struct scene_s scenes[] =
  {
    { "hours", st_hours, NULL, EACH },
    { "hours-2", st_hours, k_window, EACH },
    { "hours-end", st_hours, k_end, KEPT },
    { "hours-part", st_hours_part, k_window, KEPT },
    { "hours-old", st_hours_old, NULL, EACH },
    { "hours-old-end", st_hours_old, k_end, LOOKED },
    { "hours-updating", st_hours_updating, NULL, KEPT },
    { "hours-failed", st_hours_failed, NULL, EACH },
    { "hours-failed-end", st_hours_failed, k_end, KEPT },
    { "hours-no-internet", st_hours_no_internet, NULL, LOOKED },
    { "hours-no-internet-end", st_hours_no_internet, k_end, LOOKED },
    { "hours-elsewhere", st_hours_elsewhere, NULL, KEPT },
    { "hours-snow", st_hours_ridge, NULL, KEPT },
    { "hours-dry", st_hours_dry, NULL, KEPT },
    { "hours-units", st_hours_units, NULL, KEPT },
    { "hours-zone", st_hours_zone, NULL, EACH },
    { "hours-zone-2", st_hours_zone, k_window, LOOKED },
    { "hours-zone-end", st_hours_zone, k_end, KEPT },
    { "hours-zone-failed", st_hours_zone_failed, NULL, LOOKED },
    { "hours-zone-old", st_hours_zone_old, NULL, EACH },
    { "tomorrow", st_tomorrow, NULL, KEPT },
    { "tomorrow-end", st_tomorrow, k_end, LOOKED },
    { "tomorrow-zone", st_tomorrow_zone, NULL, KEPT },
    { "hours-passed", st_hours_passed, NULL, KEPT }
  };

  DRAW(scenes);
}

/****************************************************************************
 * Name: test_weather_text
 *
 * Description:
 *   Now and Next 24 hours as text alone, for a system UI below catalogue
 *   level 6: as they were before it.
 ****************************************************************************/

static void test_weather_text(void **state)
{
  static const struct scene_s scenes[] =
  {
    { "text-now", st_now, NULL, KEPT },
    { "text-now-old", st_now_old, NULL, LOOKED },
    { "text-now-failed", st_now_failed, NULL, LOOKED },
    { "text-now-updating", st_now_updating, NULL, LOOKED },
    { "text-now-elsewhere", st_now_elsewhere, NULL, LOOKED },
    { "text-now-no-position", st_now_no_position, NULL, LOOKED },
    { "text-now-not-allowed", st_now_not_allowed, NULL, LOOKED },
    { "text-now-loc-silent", st_now_loc_silent, NULL, LOOKED },
    { "text-now-no-internet", st_now_no_internet, NULL, LOOKED },
    { "text-now-no-internet-end", st_now_no_internet_old, k_end, KEPT },
    { "text-now-zone", st_now_zone, NULL, LOOKED },
    { "text-now-snow", st_now_ridge, NULL, LOOKED },
    { "text-hours", st_hours, NULL, KEPT },
    { "text-hours-end", st_hours, k_end, LOOKED },
    { "text-hours-old", st_hours_old, NULL, LOOKED },
    { "text-hours-zone", st_text_zone, NULL, KEPT },
    { "text-hours-zone-end", st_text_zone, k_end, LOOKED },
    { "text-tomorrow", st_tomorrow, NULL, LOOKED },
    { "text-tomorrow-end", st_tomorrow, k_end, LOOKED }
  };

  g_level = WEATHERAPP_LEVEL_BLOCKS - 1;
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
    { "days-no-internet", st_days_no_internet, NULL, LOOKED },
    { "day", st_day, NULL, EACH },
    { "day-less-sure", st_day_less_sure, NULL, KEPT },
    { "day-zone", st_day_zone, NULL, LOOKED },
    { "day-gone", st_day_gone, NULL, LOOKED }
  };

  DRAW(scenes);
}

/****************************************************************************
 * Name: test_weather_places
 *
 * Description:
 *   Places, its Options, as many as there may be, a name longer than its
 *   row, and one whole that Now's header cuts; Here off; a place removed;
 *   the search's Form, its sheet, what it found, each way it does not.
 ****************************************************************************/

static void test_weather_places(void **state)
{
  static const struct scene_s scenes[] =
  {
    { "places", st_places, NULL, EACH },
    { "places-options", st_places, k_options, KEPT },
    { "places-long", st_places_long, NULL, CUT },
    { "places-named", st_places_named, NULL, LOOKED },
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
    { "search-no-internet", st_note_internet, NULL, LOOKED },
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
    { "internet-denied", st_net_denied, NULL, EACH },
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
 *   Settings, a measure's units over it; a change not saved; About.
 ****************************************************************************/

static void test_weather_settings(void **state)
{
  static const struct scene_s scenes[] =
  {
    { "settings", st_settings, NULL, EACH },
    { "unit", st_unit, NULL, KEPT },
    { "not-saved", st_not_saved, NULL, KEPT },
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
 *   of 200 km/h), in each language, in both kinds of units, with the
 *   headline and the chart and as text; and every line that says how the
 *   forecast stands: each as wide as its line on the screen at most, as
 *   measured there.
 ****************************************************************************/

/* What a line has on the screen: an item's value, with an icon; a row's
 * title and detail and its value together; and, above, a headline's line
 * and an item's or a note's value without an icon
 */

static int32_t g_item_icon;
static int32_t g_row_all;

static int32_t child_width(FAR lv_obj_t *row, int i)
{
  return lv_obj_get_width(lv_obj_get_child(row, i));
}

static void k_measure_now(void)
{
  FAR struct app_scr_s *st = ui_top(&g_ui)->state;

  g_item_icon = child_width(lv_obj_get_child(st->t.detail.list.box, 1), 0);
  g_head_room = child_width(lv_obj_get_child(st->t.detail.list.box, 0), 0);
}

static void k_measure_hours(void)
{
  FAR struct app_scr_s *st = ui_top(&g_ui)->state;

  g_item_plain = child_width(st->t.detail.chart.notes[1], 0);
}

static void k_measure_days(void)
{
  FAR struct app_scr_s *st = ui_top(&g_ui)->state;

  g_row_all = child_width(st->t.list.rows[0], 1) +
              child_width(st->t.list.rows[0], 2);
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

/* Now's line of the later days, in every week and with each of them the
 * one that is named
 */

static void widest_weeks(void)
{
  FAR struct weather_s *w = &g_d->spots[1].w;
  FAR const char *name = "weeks";
  static const uint8_t codes[] =
  {
    53, 81, 63, 73, 66, 95
  };

  char text[WEATHER_TEXT_MAX];
  size_t c;
  int from;
  int day;
  int i;

  textdomain(WEATHER_APP_ID);
  for (from = 0; from < 7; from++)
    {
      w->date = dates_add(20261218, from);
      for (day = 2; day < WEATHER_DAYS; day++)
        {
          for (c = 0; c < sizeof(codes); c++)
            {
              for (i = 0; i < WEATHER_DAYS; i++)
                {
                  w->days[i].code = i == day ? codes[c] : 0;
                }

              weather_days_text(w, 2, text, sizeof(text));
              whole(name, text, sizeof(text));
              if (wide(text, &g_ui_text) > g_item_icon)
                {
                  bad("%d px of %d: %s", (int)wide(text, &g_ui_text),
                      (int)g_item_icon, text);
                }
            }
        }
    }

  textdomain(UI_DOMAIN);
}

/* All there is to say of how the forecast stands, in the headline, with a
 * place's zone too, the longest a zone is; in the header over the chart, on
 * each day tomorrow may be, and in another zone, which the chart's first
 * note then says, of snow or rain; and that it is old, on the chart beside
 * its days, in every week
 */

static void widest_states(void)
{
  static CODE void (* const states[])(void) =
  {
    st_now, st_now_updating, st_now_failed, st_now_old, st_now_elsewhere,
    st_now_no_position, st_now_not_allowed, st_now_loc_silent,
    st_now_no_internet, st_now_no_internet_old, st_now_not_allowed_old
  };

  static const int32_t zones[] =
  {
    0, 12 * 3600 + 45 * 60, -(9 * 3600 + 30 * 60)
  };

  FAR struct weather_s *w = &g_d->spots[WEATHER_HERE].w;
  struct tm from;
  struct tm to;
  char days[48];
  time_t at;
  size_t i;
  size_t z;
  int busy;

  for (i = 0; i < sizeof(states) / sizeof(states[0]); i++)
    {
      for (z = 0; z < sizeof(zones) / sizeof(zones[0]); z++)
        {
          for (busy = 0; busy < 2; busy++)
            {
              states[i]();
              if (states[i] == st_now_no_position && busy)
                {
                  g_d->loc = WEATHERAPP_LOC_BUSY;
                }
              else if (states[i] == st_now_loc_silent && busy)
                {
                  g_d->loc = WEATHERAPP_LOC_NO_SIGNAL;
                }
              else if (states[i] == st_now_old && busy)
                {
                  g_d->online = true;       /* ... and the service fails */
                  g_d->spots[WEATHER_HERE].fail = WEATHER_FAIL_SERVICE;
                }

              if (zones[z] != 0)
                {
                  w->offset  = zones[z];
                  w->zone[0] = '\0';
                }

              widest_look("states");
              assert_true(g_d->show.content.detail.has_headline);
            }
        }
    }

  for (i = 0; i < sizeof(states) / sizeof(states[0]); i++)
    {
      for (z = 0; z < 14; z++)
        {
          states[i]();
          g_now += z / 2 * 86400;
          aged(-(int32_t)(z / 2 * 86400));
          g_d->screen   = WEATHERAPP_HOURS;
          g_d->tomorrow = z % 2 == 1;
          widest_look("chart");
          assert_true(g_d->show.content.detail.has_chart);
          look_head("chart");
          for (busy = 0; busy < 4; busy++)
            {
              w->offset  = zones[1 + busy % 2];
              w->zone[0] = '\0';
              if (busy == 2)
                {
                  w->hours[WEATHER_HOURS - 24].code = 73;       /* Snow */
                }

              widest_look("chart, another zone");
              assert_int_not_equal(g_d->show.content.detail.chart
                                   .which_clock, 0);
              look_head("chart, another zone");
            }
        }
    }

  st_hours_old();
  widest_look("hours, old");
  assert_true(g_d->show.content.detail.has_chart);
  for (i = 0; i < 7; i++)
    {
      at = FIX_DAY + (2 + i) * 86400;       /* From Sun 20 on */
      gmtime_r(&at, &from);
      at += 86400;
      gmtime_r(&at, &to);
      describe_days(&from, &to, false, days, sizeof(days));
      look_source("hours, old", days, g_d->show.content.detail.chart.source);
    }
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
  assert_int_equal(g_head_room, FAKE_WIDTH - 62 - 8);
  for (i = 0; i < sizeof(langs) / sizeof(langs[0]); i++)
    {
      slot(langs[i]);
      pnut_language_apply(CONFIG_LIBC_LOCALE_PATH);     /* As the loop */
      assert_true((getenv("LANG") != NULL) == (langs[i] != NULL));
      begin();
      widest_weeks();
      widest_states();
      for (units = 0; units < 4; units++)
        {
          g_level = units < 2 ? WEATHERAPP_LEVEL_BLOCKS :
                                WEATHERAPP_LEVEL_BLOCKS - 1;
          for (code = 0; code < 100; code++)
            {
              if (strcmp(weather_icon(code, true), "wx-unknown") == 0 &&
                  code != 99 && code != 4)
                {
                  continue;       /* One not known is as any other */
                }

              begin();
              if (units % 2 == 1)
                {
                  other_units();
                }

              widest(code);
            }
        }

      g_level = WEATHERAPP_LEVEL_BLOCKS;
    }

  assert_int_equal(g_bad, 0);
}

/****************************************************************************
 * Name: test_weather_sheets
 *
 * Description:
 *   The system's permission sheets as they come over Weather, with its
 *   name, its manifest's reasons and the service's hosts: whole, in each
 *   language.
 ****************************************************************************/

static void sheet_asked(int kind, FAR const char *const *reasons, int n)
{
  FAR const struct perm_words_s *w = &g_ui.perm.words;
  FAR const char *name = g_lang == NULL ? "Weather " :
                         strcmp(g_lang, "pl") == 0 ? "Aplikacja Pogoda " :
                         "M\xc3\xa9t\xc3\xa9o ";
  size_t i;

  own_manifest();
  assert_int_equal(perm_sheet(&g_ui.perm, ui_top(&g_ui), WEATHER_APP_ID,
                              kind, NULL, NULL), 0);
  assert_int_equal(strncmp(w->title, name, strlen(name)), 0);

  /* Nothing of it given up for want of room, every reason in the language:
   * the hosts are the service's, no more and no fewer
   */

  assert_int_equal(w->nreasons, n);
  for (i = 0; i < (size_t)n; i++)
    {
      assert_null(strstr(w->reasons[i], "\xe2\x80\xa6"));
      assert_int_equal(strcmp(w->reasons[i], reasons[i]) == 0,
                       g_lang == NULL);
    }

  assert_int_equal(w->more[0], '\0');
  assert_int_equal(w->nhosts, kind == PERM_INTERNET ?
                              weather_source()->nhosts : 0);
  for (i = 0; i < w->nhosts; i++)
    {
      assert_non_null(strstr(w->text, weather_source()->hosts[i]));
    }
}

static void sheet_internet(void)
{
  static FAR const char * const reasons[] =
  {
    "fetching the forecast", "finding a place by name"
  };

  sheet_asked(PERM_INTERNET, reasons, 2);
}

static void sheet_location(void)
{
  static FAR const char * const reasons[] =
  {
    "the forecast where you are"
  };

  sheet_asked(PERM_LOCATION, reasons, 1);
}

static void test_weather_sheets(void **state)
{
  static const struct scene_s scenes[] =
  {
    { "ask-location", st_finding, sheet_location, EACH },
    { "ask-internet", st_getting, sheet_internet, EACH }
  };

  DRAW(scenes);
}

/* The app itself beside the system UI, on one loop: its module, its files,
 * a fake Location, the topics; the owner's keys.  Nothing is asked of the
 * service: there is no link, or the owner does not allow it.
 */

static CODE int (*g_start)(FAR struct pnut_module_s *module,
                           FAR struct pnut_loop_s *loop);
static struct pnut_location_server_s g_location;
static FAR struct pnut_publisher_s *g_net;
static int g_locates;
static char g_data[96];
static char g_perm_file[96];

static void here_is(FAR struct pnut_location_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_location_current_request_t *in,
                    FAR void *arg)
{
  pnut_location_current_reply_t out;

  g_locates++;
  memset(&out, 0, sizeof(out));
  out.fresh = true;
  out.has_position = true;
  out.position.lat = FIX_LAT * 100000;
  out.position.lon = FIX_LON * 100000;
  out.position.approximate = true;
  pnut_location_current_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_location_handlers_s g_here =
{
  .current = here_is
};

static void link_is(int link)
{
  pnut_network_info_t msg;

  memset(&msg, 0, sizeof(msg));
  msg.link = link;
  assert_int_equal(pnut_network_info_publish(g_net, &msg), 0);
}

static void time_told(void)
{
  pnut_time_change_t msg;

  memset(&msg, 0, sizeof(msg));
  strcpy(msg.zone, "Example/Zone");
  strcpy(msg.rule, FAKE_RULE);
  msg.source = PNUT_TIME_INFO_SOURCE_NTP;
  assert_int_equal(pnut_time_change_publish(g_time, &msg), 0);
}

/* Started once the system UI has asked for it, as from its tile in Menu */

static int start_later(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  pnut_module_ready(module);
  return 0;
}

static void played_before(FAR struct pnut_loop_s *loop)
{
  /* As the app's own loop is made; no fetch goes as far as a worker here */

  loop->config.stacksize = PNUT_FETCH_STACK;
  assert_int_equal(pnut_location_serve(loop, WEATHERAPP_LOCATION, 0, &g_here,
                                       NULL, &g_location), 0);
  assert_int_equal(pnut_network_info_advertise(loop, &g_net), 0);
  link_is(PNUT_NETWORK_INFO_LINK_NO_LINK);
  time_told();
  weatherapp_init(g_d);
  g_d->dir = g_data;
  g_d->now = clock_now;
  g_start  = g_d->module.start;
  g_d->module.start = start_later;
  assert_int_equal(pnut_module_add(loop, &g_d->module), 0);
}

static void played_after(void)
{
  pnut_location_close(&g_location);
  pnut_topic_unadvertise(g_net);
}

static void play_start(void)
{
  input_set_layout(&g_input, "blackberry-q20");
  host_start(&g_ui.host, WEATHER_APP_ID);
  assert_int_equal(g_start(&g_d->module, g_loop), 0);
}

static void played(FAR const struct step_s *steps, int n)
{
  own_manifest();
  snprintf(g_perm_file, sizeof(g_perm_file), "%s/permissions", g_dir);
  g_perms          = g_perm_file;
  g_question_armed = 20;
  g_before         = played_before;
  g_after          = played_after;
  g_locates        = 0;
  run(steps, n);
  assert_int_equal(weatherapp_finish(g_d), 0);
}

/* ... with one place saved, Exampleton, and its forecast of ten hours ago,
 * not old yet, whose hours start now
 */

static void played_kept(FAR const struct step_s *steps, int n)
{
  static struct weather_prefs_s prefs;
  static struct weather_s w;

  snprintf(g_data, sizeof(g_data), "%s/data", g_dir);
  weather_prefs_default(&prefs);
  prefs.here  = false;
  prefs.count = 1;
  fix_place(&prefs.places[0]);
  fix_weather(&w);
  w.fetched -= 10 * 3600;
  assert_int_equal(weather_store_write_prefs(g_data, &prefs), 0);
  assert_int_equal(weather_store_write(g_data, 1, &w), 0);
  played(steps, n);
}

/* Whether a text is on the glass, whole or a part of a label's */

static bool shows_in(FAR lv_obj_t *obj, FAR const char *part)
{
  uint32_t i;

  if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN))
    {
      return false;
    }

  if (lv_obj_check_type(obj, &lv_label_class) &&
      strstr(lv_label_get_text(obj), part) != NULL)
    {
      return true;
    }

  for (i = 0; i < lv_obj_get_child_count(obj); i++)
    {
      if (shows_in(lv_obj_get_child(obj, i), part))
        {
          return true;
        }
    }

  return false;
}

static bool shows(FAR const char *part)
{
  return shows_in(ui_top(&g_ui)->root, part);
}

/****************************************************************************
 * Name: test_weather_asks
 *
 * Description:
 *   Opened for the first time and My area chosen, by the keys: the
 *   system's sheet for the rough location over the app's screen; Allow,
 *   and Location is asked; with a link, the sheet for the internet, which
 *   Back closes: the screen says that Weather can't use it and where to
 *   allow it, and Update does not bring the sheet back.  Home, then the app
 *   opened again: it comes.  Don't allow: the screen says the same, and the
 *   sheet comes no more, however often the app is opened.
 ****************************************************************************/

static void asks_first(void)
{
  assert_true(shows("No place yet"));
  assert_false(ui_options_open(&g_ui));
  key(KEYMAP_F2, true);
}

/* A sheet takes no key before the glass has shown it for a moment: its
 * key comes more than two seconds after it (test_ui_perm)
 */

static void press_y(void)
{
  key('y', false);
}

static void press_n(void)
{
  key('n', false);
}

static void press_back(void)
{
  key(KEYMAP_BACKSPACE, true);
}

static void press_update(void)
{
  key(KEYMAP_F1, true);
  key('u', false);
}

/* Opened with a link up */

static void play_online(void)
{
  play_start();
  link_is(PNUT_NETWORK_INFO_LINK_WIFI);
}

static void press_home(void)
{
  ui_home(&g_ui);
}

/* From its tile in Menu, kept warm since */

static void open_again(void)
{
  assert_int_equal(host_start(&g_ui.host, WEATHER_APP_ID), 0);
}

static bool asks(FAR const char *what)
{
  char title[64];

  snprintf(title, sizeof(title), "Weather wants to use %s for:", what);
  return ui_options_open(&g_ui) && strcmp(g_ui.perm.words.title, title) == 0;
}

static void asks_location(void)
{
  assert_true(asks("your rough location"));
  assert_true(shows("Finding your area"));
  assert_int_equal(g_locates, 0);
}

static void asks_link(void)
{
  assert_false(ui_options_open(&g_ui));
  assert_int_equal(g_locates, 1);
  assert_true(shows("It comes when the phone is online."));
  link_is(PNUT_NETWORK_INFO_LINK_WIFI);
}

static void asks_internet(void)
{
  assert_true(asks("the internet"));
  assert_true(shows("Getting the forecast"));
}

static void asks_none(void)
{
  assert_false(ui_options_open(&g_ui));
  assert_true(shows("Weather can\xe2\x80\x99t use the internet"));
  assert_true(shows("Allow it in Settings: Notifications, then Weather."));
}

/* Over the screen as it was: what it said is so until they answer */

static void asks_anew(void)
{
  assert_true(asks("the internet"));
  assert_true(shows("Weather can\xe2\x80\x99t use the internet"));
}

static void test_weather_asks(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, play_start },
    { 400, asks_first },
    { 700, asks_location },
    { 3100, press_y },
    { 3400, asks_link },
    { 3700, asks_internet },
    { 6100, press_back },
    { 6400, asks_none },
    { 6450, press_update },
    { 6750, asks_none },
    { 6800, press_home },
    { 7000, open_again },
    { 7400, asks_anew },
    { 9800, press_n },
    { 10100, asks_none },
    { 10150, press_update },
    { 10450, asks_none },
    { 10500, press_home },
    { 10700, open_again },
    { 11100, asks_none },
    { 11150, NULL }
  };

  snprintf(g_data, sizeof(g_data), "%s/data", g_dir);
  played(steps, sizeof(steps) / sizeof(steps[0]));
}

/****************************************************************************
 * Name: test_weather_search_asks
 *
 * Description:
 *   A place's name typed and submitted before anything else: the text field
 *   lets go of the keys, and the internet's sheet comes over the Form.
 *   Back: a sheet of the app's says what it goes without; the name stays.
 ****************************************************************************/

static void search_form(void)
{
  assert_true(shows("No place yet"));
  key(KEYMAP_F1, true);
  key('n', false);
}

static void search_type(void)
{
  key(KEYMAP_ENTER, true);        /* The field given the keys */
  key('m', false);
  key('o', false);
  key('c', false);
  key('k', false);
  key(KEYMAP_ENTER, true);
}

static void search_asked(void)
{
  assert_true(asks("the internet"));
  assert_true(shows("ock"));
}

static void search_without(void)
{
  assert_false(ui_options_open(&g_ui));
  assert_true(shows("Weather can\xe2\x80\x99t use the internet"));
  assert_true(shows("Allow it in Settings: Notifications, then Weather."));
  key(KEYMAP_ENTER, true);
}

static void search_kept(void)
{
  assert_false(shows("Weather can\xe2\x80\x99t use the internet"));
  assert_true(shows("ock"));
}

static void test_weather_search_asks(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, play_online },
    { 400, search_form },
    { 700, search_type },
    { 1100, search_asked },
    { 3500, press_back },
    { 3800, search_without },
    { 4100, search_kept },
    { 4150, NULL }
  };

  snprintf(g_data, sizeof(g_data), "%s/data", g_dir);
  played(steps, sizeof(steps) / sizeof(steps[0]));
}

/****************************************************************************
 * Name: test_weather_without
 *
 * Description:
 *   A forecast of ten hours ago, and a link: the internet's sheet over it.
 *   Back: the forecast stays, says that the internet is not allowed, and
 *   its last item says where to allow it; opened, a sheet says all of it,
 *   as Update does.
 ****************************************************************************/

static void without_asked(void)
{
  assert_true(asks("the internet"));
  assert_true(shows("as of 04:05"));
}

static void without_said(void)
{
  assert_false(ui_options_open(&g_ui));
  assert_true(shows("as of 04:05"));
  assert_true(shows("Internet not allowed"));
  assert_true(shows("ALLOW THE INTERNET IN SETTINGS"));
  assert_true(shows("Notifications, then Weather"));
  k_end();
  key(KEYMAP_ENTER, true);
}

static void without_note(void)
{
  assert_int_equal(ui_top(&g_ui)->focus, 4);
  assert_false(ui_options_open(&g_ui));
  assert_true(shows("Weather can\xe2\x80\x99t use the internet"));
  assert_true(shows("Allow it in Settings: Notifications, then Weather."));
  key(KEYMAP_ENTER, true);
}

static void without_update(void)
{
  assert_false(shows("Weather can\xe2\x80\x99t use the internet"));
  press_update();
}

static void test_weather_without(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, play_online },
    { 700, without_asked },
    { 3100, press_back },
    { 3400, without_said },
    { 3700, without_note },
    { 4000, without_update },
    { 4300, without_note },
    { 4600, NULL }
  };

  played_kept(steps, sizeof(steps) / sizeof(steps[0]));
}

/****************************************************************************
 * Name: test_weather_in_place
 *
 * Description:
 *   What the app changes on the screen the owner is on, as the system UI
 *   takes it: on the second page of Next days, further down, the forecast
 *   grown old; on Now, its Options open, an hour whose weather is other;
 *   in Settings, a unit chosen on its sheet.  The texts change; the screen,
 *   its page, the menu and the focus are the same.  On Now, whose hours
 *   have passed after three days, the headline goes, with a new screen.
 ****************************************************************************/

static FAR lv_obj_t *g_root;      /* The screen's: another once it is new */

static FAR struct app_scr_s *app_scr(void)
{
  return ui_top(&g_ui)->state;
}

static void place_days(void)
{
  assert_true(shows("Exampleton"));
  assert_true(shows("as of 04:05"));
  key(KEYMAP_F1, true);
  key('y', false);
}

static void place_page(void)
{
  assert_true(shows("Open-Meteo.com"));
  key(' ', false);
  key('s', false);
}

static void place_old(void)
{
  assert_int_equal(app_scr()->t.list.list.focus, 7);
  assert_true(shows("2/2"));
  assert_true(shows("~ is less sure"));
  g_root = ui_top(&g_ui)->root;
  g_now += 3 * 3600;
  time_told();
}

static void place_kept(void)
{
  assert_true(shows("Old forecast"));
  assert_ptr_equal(ui_top(&g_ui)->root, g_root);
  assert_int_equal(app_scr()->t.list.list.focus, 7);
  assert_true(shows("2/2"));
  key(KEYMAP_BACKSPACE, true);
}

static void place_now(void)
{
  assert_true(shows("TONIGHT"));
  key('s', false);
  key('s', false);
}

/* Options open over Now, and the hour the rain ends in comes */

static void place_menu(void)
{
  assert_int_equal(ui_top(&g_ui)->focus, 3);
  assert_true(shows("Rain until 22:00"));
  g_root = ui_top(&g_ui)->root;
  key(KEYMAP_F1, true);
  assert_true(ui_options_open(&g_ui));
  g_now += 5 * 3600;
  time_told();
}

static void place_menu_kept(void)
{
  assert_true(ui_options_open(&g_ui));
  assert_true(shows("Showers from 11:00"));
  assert_false(shows("Rain until 22:00"));
  assert_ptr_equal(ui_top(&g_ui)->root, g_root);
  key(KEYMAP_BACKSPACE, true);
}

static void place_later(void)
{
  assert_false(ui_options_open(&g_ui));
  assert_int_equal(ui_top(&g_ui)->focus, 3);
  assert_ptr_equal(ui_top(&g_ui)->root, g_root);
  g_now += 3 * 86400;
  time_told();
}

static void place_passed(void)
{
  assert_true(shows("3 DAYS OLD"));
  assert_false(shows("as of"));
  assert_ptr_not_equal(ui_top(&g_ui)->root, g_root);
  key(KEYMAP_F1, true);
  key('g', false);
}

static void place_settings(void)
{
  assert_true(shows("Here uses my location"));
  key('s', false);
  key(KEYMAP_ENTER, true);
}

static void place_unit(void)
{
  assert_true(shows("As the phone\xe2\x80\x99s"));
  g_root = ui_top(&g_ui)->root;
  key('s', false);
  key('s', false);
  key(KEYMAP_ENTER, true);
}

static void place_chosen(void)
{
  assert_false(shows("As the phone\xe2\x80\x99s"));
  assert_true(shows("\xc2\xb0" "F"));
  assert_ptr_equal(ui_top(&g_ui)->root, g_root);
  assert_int_equal(ui_top(&g_ui)->focus, 2);
  assert_int_equal(g_d->prefs.units[WEATHER_TEMPERATURE],
                   WEATHER_UNIT(PNUT_UNIT_F));
}

static void test_weather_in_place(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, play_start },
    { 400, place_days },
    { 700, place_page },
    { 900, place_old },
    { 1200, place_kept },
    { 1500, place_now },
    { 1800, place_menu },
    { 2200, place_menu_kept },
    { 2500, place_later },
    { 2900, place_passed },
    { 3200, place_settings },
    { 3500, place_unit },
    { 3800, place_chosen },
    { 3850, NULL }
  };

  played_kept(steps, sizeof(steps) / sizeof(steps[0]));
}

/****************************************************************************
 * Name: test_weather_window
 *
 * Description:
 *   Next 24 hours under the owner's keys: D shows the chart's second
 *   window; the next hour comes, and the chart is of the hours from it on,
 *   the window, the focus and the screen the same; so with what is under
 *   the chart focused; Enter there, as on the chart, is Days.
 ****************************************************************************/

static FAR struct tpl_detail_s *window_detail(void)
{
  assert_ptr_equal(app_scr()->tpl, &g_tpl_detail);
  return &app_scr()->t.detail;
}

static void window_open(void)
{
  assert_true(shows("as of 04:05"));
  key(KEYMAP_F1, true);
  key('h', false);
}

static void window_move(void)
{
  assert_true(shows("1/2"));
  assert_true(shows("16:00\xe2\x80\x93" "13:00, on and off"));
  assert_int_equal(ui_top(&g_ui)->focus, TPL_DETAIL_CHART + 1);
  key('d', false);
}

static void window_hour(void)
{
  assert_true(shows("2/2"));
  assert_false(shows("on and off"));
  assert_int_equal(g_d->window, 2);
  assert_int_equal(window_detail()->chart.in.start, FIX_START);
  g_root = ui_top(&g_ui)->root;
  g_now += 3600;
  time_told();
}

static void window_kept(void)
{
  assert_int_equal(window_detail()->chart.in.start, FIX_START + 3600);
  assert_int_equal(window_detail()->chart.window, 1);
  assert_true(shows("2/2"));
  assert_int_equal(ui_top(&g_ui)->focus, TPL_DETAIL_CHART + 1);
  assert_ptr_equal(ui_top(&g_ui)->root, g_root);
  key('s', false);
}

static void window_under(void)
{
  assert_int_equal(ui_top(&g_ui)->focus, 1);
  g_now += 3600;
  time_told();
}

static void window_enter(void)
{
  assert_int_equal(window_detail()->chart.in.start, FIX_START + 2 * 3600);
  assert_true(shows("2/2"));
  assert_int_equal(ui_top(&g_ui)->focus, 1);
  assert_ptr_equal(ui_top(&g_ui)->root, g_root);
  key('w', false);
  key(KEYMAP_ENTER, true);
}

static void window_days(void)
{
  assert_true(shows("Today"));
  assert_ptr_equal(app_scr()->tpl, &g_tpl_list);
}

static void test_weather_window(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, play_start },
    { 400, window_open },
    { 700, window_move },
    { 900, window_hour },
    { 1300, window_kept },
    { 1500, window_under },
    { 1900, window_enter },
    { 2300, window_days },
    { 2350, NULL }
  };

  played_kept(steps, sizeof(steps) / sizeof(steps[0]));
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
    cmocka_unit_test_setup_teardown(test_weather_text, setup, teardown),
    cmocka_unit_test_setup_teardown(test_weather_days, setup, teardown),
    cmocka_unit_test_setup_teardown(test_weather_places, setup, teardown),
    cmocka_unit_test_setup_teardown(test_weather_none, setup, teardown),
    cmocka_unit_test_setup_teardown(test_weather_settings, setup, teardown),
    cmocka_unit_test_setup_teardown(test_weather_widest, setup, teardown),
    cmocka_unit_test_setup_teardown(test_weather_sheets, setup, teardown),
    cmocka_unit_test_setup_teardown(test_weather_asks, setup, teardown),
    cmocka_unit_test_setup_teardown(test_weather_search_asks, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_weather_without, setup, teardown),
    cmocka_unit_test_setup_teardown(test_weather_in_place, setup, teardown),
    cmocka_unit_test_setup_teardown(test_weather_window, setup, teardown)
  };

  return cmocka_run_group_tests_name("ui_weather", tests, NULL, NULL);
}
