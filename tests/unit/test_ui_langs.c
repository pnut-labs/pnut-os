/****************************************************************************
 * pnut-os/tests/unit/test_ui_langs.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The system UI in the packs' languages (#88), as on the device: the pack
 * in the slot (CONFIG_LIBC_LOCALE_PATH, here a folder of the build), the
 * language file naming it, LANG set as the loop is made, the catalogues
 * read by gettext (fake_gettext.c, as NuttX's reads them).  Its screens
 * drawn, to see that the longer words fit (a call's among them); its
 * plurals and dates.  A pack refused as it is loaded: English.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <libintl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cmocka.h>

#include <pnut/language.h>
#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/timer.h>
#include <pnut/topic.h>

#include "pnut/power.topics.h"
#include "pnut/telephony.topics.h"
#include "pnut/time.topics.h"
#include "pnut/wifi.topics.h"

#include "app.h"
#include "callscr.h"
#include "describe.h"
#include "fake_charts.h"
#include "full.h"
#include "input.h"
#include "keymap.h"
#include "text.h"
#include "ui.h"

#include "chessapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define WIDTH    240
#define HEIGHT   320
#define STRIDE   (WIDTH / 8)

#define LANGS_NOW   1790078820    /* Tue, 22 Sep 2026, 12:07 UTC */
#define LANGS_RULE  "CET-1CEST,M3.5.0,M10.5.0/3"

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct step_s
{
  uint32_t at;
  CODE void (*run)(void);
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static uint8_t g_frame[STRIDE * HEIGHT];
static struct ui_s g_ui;
static struct input_s g_input;
static FAR struct pnut_publisher_s *g_tel;
static FAR struct pnut_publisher_s *g_wifi;
static FAR struct pnut_publisher_s *g_time;
static FAR struct pnut_publisher_s *g_battery;
static FAR const char *g_lang;    /* The language of the run */
static pnut_ui_show_request_t g_show;
static FAR struct chessapp_s *g_chess;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int fake_update(FAR void *arg, int16_t x, int16_t y, int16_t w,
                       int16_t h, bool full)
{
  return 0;
}

static const struct display_ops_s g_ops =
{
  fake_update
};

static time_t fixed_now(void)
{
  return LANGS_NOW;
}

/* The slot holding the pack of lang, chosen; none chosen for NULL */

static void slot(FAR const char *lang)
{
  static FAR const char * const all[] =
  {
    "pl", "fr"
  };

  char path[256];
  char pack[256];
  size_t i;

  mkdir(CONFIG_LIBC_LOCALE_PATH, 0755);
  for (i = 0; i < sizeof(all) / sizeof(all[0]); i++)
    {
      snprintf(path, sizeof(path), "rm -rf %s/%s", CONFIG_LIBC_LOCALE_PATH,
               all[i]);
      assert_int_equal(system(path), 0);  /* A link, or a pack made here */
    }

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

static void publish(void)
{
  pnut_battery_info_t battery;
  pnut_telephony_info_t tel;
  pnut_wifi_info_t wifi;
  pnut_time_change_t time;

  memset(&tel, 0, sizeof(tel));
  tel.modem        = PNUT_TELEPHONY_INFO_MODEM_ON;
  tel.sim          = PNUT_TELEPHONY_INFO_SIM_READY;
  tel.registration = PNUT_TELEPHONY_INFO_REGISTRATION_HOME;
  tel.tech         = PNUT_TELEPHONY_INFO_TECH_LTE;
  tel.bars         = 3;
  assert_int_equal(pnut_telephony_info_publish(g_tel, &tel), 0);

  memset(&wifi, 0, sizeof(wifi));
  wifi.state = PNUT_WIFI_INFO_STATE_JOINED;
  strcpy(wifi.name, "Home");
  assert_int_equal(pnut_wifi_info_publish(g_wifi, &wifi), 0);

  memset(&time, 0, sizeof(time));
  strcpy(time.zone, "Europe/Warsaw");
  strcpy(time.rule, LANGS_RULE);
  assert_int_equal(pnut_time_change_publish(g_time, &time), 0);

  memset(&battery, 0, sizeof(battery));
  battery.level    = 84;
  battery.charging = true;
  assert_int_equal(pnut_battery_info_publish(g_battery, &battery), 0);
}

static void step_timer(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR const struct step_s *step = arg;

  if (step->run != NULL)
    {
      step->run();
    }
  else
    {
      pnut_loop_stop(loop, 0);
    }
}

static void run(FAR const struct step_s *steps, int nsteps)
{
  struct pnut_loop_config_s lconfig;
  struct display_config_s screen;
  struct input_config_s iconfig;
  struct ui_config_s uconfig;
  FAR struct pnut_loop_s *loop;
  char dir[] = "/tmp/pnut-langs-XXXXXX";
  char cmd[64];
  int i;

  assert_non_null(mkdtemp(dir));
  textdomain(UI_DOMAIN);
  pnut_loop_defaults(&lconfig);
  lconfig.rundir = dir;
  assert_int_equal(pnut_loop_create(&lconfig, &loop), 0);

  /* The loop is made: the language is set, as for every program */

  if (g_lang != NULL)
    {
      assert_non_null(getenv("LANG"));
      assert_string_equal(getenv("LANG"), g_lang);
    }
  else
    {
      assert_null(getenv("LANG"));
    }

  assert_int_equal(pnut_telephony_info_advertise(loop, &g_tel), 0);
  assert_int_equal(pnut_wifi_info_advertise(loop, &g_wifi), 0);
  assert_int_equal(pnut_time_change_advertise(loop, &g_time), 0);
  assert_int_equal(pnut_battery_info_advertise(loop, &g_battery), 0);

  memset(g_frame, 0xff, sizeof(g_frame));
  memset(&screen, 0, sizeof(screen));
  screen.frame  = g_frame;
  screen.stride = STRIDE;
  screen.width  = WIDTH;
  screen.height = HEIGHT;
  screen.ops    = &g_ops;

  memset(&iconfig, 0, sizeof(iconfig));
  iconfig.display = &g_ui.display;
  input_init(&g_input, &iconfig);

  memset(&uconfig, 0, sizeof(uconfig));
  uconfig.screen = &screen;
  uconfig.input  = &g_input;
  uconfig.now    = fixed_now;
  ui_init(&g_ui, &uconfig);
  assert_int_equal(pnut_module_add(loop, &g_ui.module), 0);
  assert_int_equal(pnut_module_add(loop, &g_input.module), 0);

  for (i = 0; i < nsteps; i++)
    {
      assert_int_equal(pnut_timer_start(loop, steps[i].at, 0, step_timer,
                                        (FAR void *)&steps[i], NULL), 0);
    }

  assert_int_equal(pnut_loop_run(loop), 0);
  pnut_topic_unadvertise(g_tel);
  pnut_topic_unadvertise(g_wifi);
  pnut_topic_unadvertise(g_time);
  pnut_topic_unadvertise(g_battery);
  pnut_loop_destroy(loop);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
  assert_int_equal(system(cmd), 0);
}

static void key(uint32_t code, bool special)
{
  input_key(&g_input, code, special, true);
  input_key(&g_input, code, special, false);
}

static FAR const char *top(void)
{
  return ui_top(&g_ui)->cls->name;
}

/* The frame as a PBM picture, named for the language */

static void save(FAR const char *name)
{
  char path[128];
  FILE *f;
  size_t i;

  display_draw_now(&g_ui.display);
  mkdir(SCREENS_DIR, 0755);
  snprintf(path, sizeof(path), "%s/%s-%s.pbm", SCREENS_DIR, g_lang, name);
  f = fopen(path, "wb");
  assert_non_null(f);
  fprintf(f, "P4\n%d %d\n", WIDTH, HEIGHT);
  for (i = 0; i < sizeof(g_frame); i++)
    {
      fputc((uint8_t)~g_frame[i], f);
    }

  fclose(f);
}

/* The screens, as test_ui_screens draws them in English */

static void img_home(void)
{
  save("home");
  key(KEYMAP_F2, true);
}

static void img_menu(void)
{
  save("menu-1");
  key(' ', false);
  key('s', false);
  key('s', false);
  key('e', false);
}

static void img_tools(void)
{
  save("folder-tools");
  key(KEYMAP_F3, true);
  key(KEYMAP_F3, true);
  ui_push(&g_ui, &g_scr_settings, NULL);
}

static void img_settings(void)
{
  assert_string_equal(top(), "settings");
  save("settings");
  key('s', false);
  key('s', false);
  key('e', false);
}

static void img_language(void)
{
  assert_string_equal(top(), "language");
  key('e', false);                /* English: not the one in use */
  assert_true(ui_options_open(&g_ui));
  save("language-confirm");
}

static void run_images(void)
{
  static const struct step_s steps[] =
  {
    { 100, publish },
    { 800, img_home },
    { 1500, img_menu },
    { 2200, img_tools },
    { 2900, img_settings },
    { 3600, img_language },
    { 3700, NULL },
  };

  run(steps, 7);
}

/****************************************************************************
 * Name: test_langs_polish
 *
 * Description:
 *   Polski: the screens; three plural forms; the date's short names and
 *   pattern; a string the catalogue lacks is the English; "Open", the
 *   softkey's verb and a network's state, told apart by their context.
 ****************************************************************************/

static void test_langs_polish(void **state)
{
  struct tm tm;
  char buf[48];

  g_lang = "pl";
  slot("pl");
  run_images();

  assert_string_equal(_("Cancel"), "Anuluj");
  assert_string_equal(_("Not in any catalogue"), "Not in any catalogue");
  assert_string_equal(UI_T_OPEN, "Otw\xc3\xb3rz");    /* The softkey */
  assert_string_equal(UI_T_OPEN_NETWORK, "Otwarta");  /* A network */
  assert_string_equal(UI_T_FOLDER_APPS(1), "FOLDER \xc2\xb7 %u APLIKACJA");
  assert_string_equal(UI_T_FOLDER_APPS(3), "FOLDER \xc2\xb7 %u APLIKACJE");
  assert_string_equal(UI_T_FOLDER_APPS(5), "FOLDER \xc2\xb7 %u APLIKACJI");
  assert_string_equal(UI_T_FOLDER_APPS(12), "FOLDER \xc2\xb7 %u APLIKACJI");
  assert_string_equal(UI_T_FOLDER_APPS(22), "FOLDER \xc2\xb7 %u APLIKACJE");

  memset(&tm, 0, sizeof(tm));
  tm.tm_year = 126;
  tm.tm_mon  = 10;
  tm.tm_mday = 17;
  tm.tm_wday = 2;
  describe_date(&tm, buf, sizeof(buf));
  assert_string_equal(buf, "wt., 17 lis");
  tm.tm_mon = 9;
  describe_date(&tm, buf, sizeof(buf));
  assert_string_equal(buf, "wt., 17 pa\xc5\xba");
}

/****************************************************************************
 * Name: test_langs_french
 *
 * Description:
 *   Français: the screens; two forms, 0 and 1 the same; the date without
 *   its comma; the narrow no-break space before a colon.
 ****************************************************************************/

static void test_langs_french(void **state)
{
  struct tm tm;
  char buf[48];

  g_lang = "fr";
  slot("fr");
  run_images();

  assert_string_equal(UI_T_OPEN, "Ouvrir");
  assert_string_equal(UI_T_OPEN_NETWORK, "Ouvert");
  assert_string_equal(UI_T_FOLDER_APPS(0), "DOSSIER \xc2\xb7 %u APPLI");
  assert_string_equal(UI_T_FOLDER_APPS(1), "DOSSIER \xc2\xb7 %u APPLI");
  assert_string_equal(UI_T_FOLDER_APPS(2), "DOSSIER \xc2\xb7 %u APPLIS");
  assert_string_equal(UI_T_TEL_BUSY,
                      "La t\xc3\xa9l\xc3\xa9phonie est occup\xc3\xa9" "e"
                      "\xe2\x80\xaf: r\xc3\xa9" "essayez");

  memset(&tm, 0, sizeof(tm));
  tm.tm_year = 126;
  tm.tm_mon  = 10;
  tm.tm_mday = 17;
  tm.tm_wday = 2;
  describe_date(&tm, buf, sizeof(buf));
  assert_string_equal(buf, "mar. 17 nov.");
}

/****************************************************************************
 * Name: test_langs_ring
 *
 * Description:
 *   An alarm ringing in Polish and in French, its label the owner's
 *   ("Si\xc5\x82ownia", "R\xc3\xa9union"), drawn in capitals, as Time's
 *   List would leave the ringing screen (Time not asked here); the Month's
 *   day in capitals, the languages' short names.
 ****************************************************************************/

static void img_ring(void)
{
  FAR struct ring_s *r = &g_ui.ring;

  memset(r, 0, sizeof(*r));
  r->ui = &g_ui;
  strcpy(r->alarms[0].app, "org.pnut.clock");
  r->alarms[0].id = 1;
  strcpy(r->alarms[0].label, strcmp(g_lang, "pl") == 0 ?
         "Si\xc5\x82ownia" : "R\xc3\xa9union");
  r->alarms[0].at = LANGS_NOW;
  r->alarms[0].snooze = true;
  r->count = 1;
  ring_check(r);
  assert_string_equal(top(), "ring");
  save("ring");

  r->count = 0;
  ring_check(r);
  assert_string_equal(top(), "home");
}

static void test_langs_ring(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, publish },
    { 800, img_ring },
    { 900, NULL },
  };

  static FAR const char * const langs[] =
  {
    "pl", "fr"
  };

  static FAR const char * const days[] =
  {
    "WT. 20 PA\xc5\xb9", "MAR. 20 OCT."
  };

  struct tm tm;
  char text[48];
  char caps[48];
  size_t i;

  for (i = 0; i < 2; i++)
    {
      g_lang = langs[i];
      slot(g_lang);
      run(steps, 3);

      memset(&tm, 0, sizeof(tm));
      tm.tm_year = 126;
      tm.tm_mon  = 9;
      tm.tm_mday = 20;
      tm.tm_wday = 2;
      describe_heading(&tm, text, sizeof(text));
      full_caps(caps, sizeof(caps), text);
      assert_string_equal(caps, days[i]);
    }

  slot(NULL);
}

/****************************************************************************
 * Name: test_langs_call
 *
 * Description:
 *   A call in Polish and in French, as the call topic would leave the call
 *   screen (Telephony not asked here): ringing here, in a call, its keypad
 *   with tones sent, Call ended for a call never answered, to see that the
 *   longer words fit.  The number and the name are made up.
 ****************************************************************************/

static void img_call(void)
{
  FAR struct callscr_s *cs = &g_ui.calls;
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  memset(cs, 0, sizeof(*cs));
  cs->ui     = &g_ui;
  cs->volume = -1;
  cs->live   = 1;
  cs->call.id           = 1;
  cs->call.incoming     = true;
  cs->call.began        = LANGS_NOW;
  cs->call.number_known = true;
  strcpy(cs->number, "+48600000001");
  strcpy(cs->name, "Ola Nowak");
  cs->call.state = PNUT_TELEPHONY_CALL_STATE_INCOMING;
  callscr_check(cs);
  assert_string_equal(top(), "call");
  save("call-incoming");

  cs->call.state    = PNUT_TELEPHONY_CALL_STATE_ACTIVE;
  cs->call.answered = (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000 -
                      150000;
  callscr_check(cs);
  save("call-active");

  cs->keypad = true;
  strcpy(cs->tones, "21#");
  callscr_check(cs);
  save("call-keypad");

  cs->keypad        = false;
  cs->call.answered = 0;
  cs->call.state    = PNUT_TELEPHONY_CALL_STATE_ENDED;
  cs->call.reason   = PNUT_TELEPHONY_CALL_REASON_NO_ANSWER;
  callscr_check(cs);
  save("call-ended");

  cs->over = 1;                           /* Closed */
  callscr_check(cs);
  assert_string_equal(top(), "home");
}

static void test_langs_call(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, publish },
    { 800, img_call },
    { 900, NULL },
  };

  static FAR const char * const langs[] =
  {
    "pl", "fr"
  };

  size_t i;

  for (i = 0; i < 2; i++)
    {
      g_lang = langs[i];
      slot(g_lang);
      run(steps, 3);
    }

  slot(NULL);
}

/****************************************************************************
 * Name: test_langs_chart
 *
 * Description:
 *   An app's headline and chart in Polish and in French, the app's words
 *   as long as they get: the numbers with a comma, which Welcome gives
 *   the apps too, the days' names, the labels in capitals, their letters
 *   with accents too; what has no room cut on its line.  The system UI's
 *   own words are the pack's; the app's are made up here.
 ****************************************************************************/

static void chart_show_detail(FAR const char *title, FAR const char *tag)
{
  memset(&g_show, 0, sizeof(g_show));
  g_show.screen = 1;
  strcpy(g_show.title, title);
  g_show.has_tag = true;
  strcpy(g_show.tag.text, tag);
  g_show.tag.has_at = true;
  g_show.tag.at = CHARTS_HOUR - 1200;
  g_show.which_content = PNUT_UI_SHOW_REQUEST_DETAIL_TAG;
}

static void img_headline(void)
{
  FAR pnut_ui_detail_t *d = &g_show.content.detail;

  if (strcmp(g_lang, "pl") == 0)
    {
      chart_show_detail("Schronisko na Przyk\xc5\x82" "adowej Prze\xc5\x82"
                        "\xc4\x99" "czy", "prognoza z");
      charts_headline(&d->headline, "wx-freezing",
                      "Marzn\xc4\x85" "ca m\xc5\xbc" "awka od 16:00 do "
                      "p\xc3\xb3\xc5\xba" "nej nocy",
                      "Odczuwalna \xe2\x88\x92" "6\xc2\xb0, wiatr "
                      "zach\xc3\xb3" "d 14 m/s",
                      "Przyk\xc5\x82" "adowe dane", "");
      charts_text(&d->items[0], 1, "Dzi\xc5\x9b w nocy",
                  "\xe2\x88\x92" "4\xc2\xb0 \xc2\xb7 Marzn\xc4\x85" "cy "
                  "deszcz 4 mm, do 22:00", "chevron-right");
      charts_text(&d->items[1], 2, "Jutro, \xc5\x9b" "r. 23",
                  "2\xc2\xb0 \xe2\x88\x92" "3\xc2\xb0 \xc2\xb7 Przelotne "
                  "opady, porywy 14 m/s", "chevron-right");
      charts_text(&d->items[2], 3, "Nast\xc4\x99pne dni",
                  "czw. 24 \xe2\x80\x93 czw. 1 \xc2\xb7 "
                  "\xc5\x9bnieg w niedziel\xc4\x99", "chevron-right");
    }
  else
    {
      chart_show_detail("Refuge du Col de l\xe2\x80\x99" "Exemple",
                        "pr\xc3\xa9vu \xc3\xa0");
      charts_headline(&d->headline, "wx-freezing",
                      "Bruine vergla\xc3\xa7" "ante d\xc3\xa8s 16:00 et "
                      "la nuit",
                      "Ressenti \xe2\x88\x92" "6\xc2\xb0, vent d\xe2\x80"
                      "\x99ouest 14 m/s",
                      "Donn\xc3\xa9" "es d\xe2\x80\x99" "exemple", "");
      charts_text(&d->items[0], 1, "Cette nuit",
                  "\xe2\x88\x92" "4\xc2\xb0 \xc2\xb7 Pluie vergla"
                  "\xc3\xa7" "ante 4 mm, fin 22:00", "chevron-right");
      charts_text(&d->items[1], 2, "Demain, mer. 23",
                  "2\xc2\xb0 \xe2\x88\x92" "3\xc2\xb0 \xc2\xb7 Averses, "
                  "rafales 14 m/s", "chevron-right");
      charts_text(&d->items[2], 3, "Journ\xc3\xa9" "es \xc3\xa0 venir",
                  "jeu. 24 \xe2\x80\x93 jeu. 1 \xc2\xb7 neige dimanche",
                  "chevron-right");
    }

  d->has_headline = true;
  d->headline.which_value = PNUT_UI_HEADLINE_NUMBER_TAG;
  d->headline.value.number.value = -35;
  d->headline.value.number.decimals = 1;
  strcpy(d->headline.value.number.unit, "\xc2\xb0");
  d->items_count = 3;
  assert_int_equal(app_show(&g_ui, &g_show), 0);
  save("headline");
}

static void img_chart(void)
{
  FAR pnut_ui_detail_t *d = &g_show.content.detail;

  if (strcmp(g_lang, "pl") == 0)
    {
      chart_show_detail("Najbli\xc5\xbcsze 24 godziny", "z");
      charts_forecast(&d->chart, 9);
      strcpy(d->chart.source, "Przyk\xc5\x82" "adowe dane pogodowe");
      charts_note(&d->chart, 0, 2, "Wilgotno\xc5\x9b\xc4\x87 i \xc5\x9bnieg",
                  "05:00\xe2\x80\x93" "08:00 \xc2\xb7 1 mm, najwi\xc4\x99"
                  "cej o 07:00 rano");
    }
  else
    {
      chart_show_detail("Prochaines 24 heures", "\xc3\xa0");
      charts_forecast(&d->chart, 9);
      strcpy(d->chart.source, "Donn\xc3\xa9" "es m\xc3\xa9t\xc3\xa9o "
                              "d\xe2\x80\x99" "exemple");
      charts_note(&d->chart, 0, 2, "Pr\xc3\xa9" "cipitations \xc3\xa0 "
                  "l\xe2\x80\x99" "aube",
                  "05:00\xe2\x80\x93" "08:00 \xc2\xb7 1 mm, surtout "
                  "vers 07:00 du matin");
    }

  d->has_chart = true;
  d->chart.shown = 2;
  strcpy(d->chart.bars.unit, " mm");
  assert_int_equal(app_show(&g_ui, &g_show), 0);
  save("chart");
}

static void test_langs_chart(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, publish },
    { 800, img_headline },
    { 1500, img_chart },
    { 1600, NULL },
  };

  static FAR const char * const langs[] =
  {
    "pl", "fr"
  };

  static FAR const char * const days[] =
  {
    "\xc5\x9br. 23 \xe2\x80\x93 czw. 24", "mer. 23 \xe2\x80\x93 jeu. 24"
  };

  static pnut_ui_event_t welcome;
  struct tm from;
  struct tm to;
  char text[48];
  size_t i;

  for (i = 0; i < 2; i++)
    {
      g_lang = langs[i];
      slot(g_lang);
      run(steps, 4);
      describe_number(-1050, 2, " mm", text, sizeof(text));
      assert_string_equal(text, "\xe2\x88\x92" "10,50 mm");

      /* An app writes its own the same way: Welcome gives it the comma */

      host_welcome_fill(&welcome);
      assert_string_equal(welcome.kind.welcome.decimal_sign, ",");

      memset(&from, 0, sizeof(from));
      from.tm_mday = 23;
      from.tm_wday = 3;
      to = from;
      to.tm_mday = 24;
      to.tm_wday = 4;
      to.tm_yday = 1;
      describe_days(&from, &to, false, text, sizeof(text));
      assert_string_equal(text, days[i]);
    }

  slot(NULL);
}

/****************************************************************************
 * Name: test_langs_board
 *
 * Description:
 *   A Board that takes typed moves, one being typed: the right softkey's
 *   Clear fits its place in Polish and in French; the app's words, made up
 *   here, beside what is typed.
 ****************************************************************************/

static void img_board(void)
{
  FAR pnut_ui_board_t *b = &g_show.content.board;
  bool polish = strcmp(g_lang, "pl") == 0;

  memset(&g_show, 0, sizeof(g_show));
  g_show.screen = 1;
  strcpy(g_show.title, polish ? "Ty i Jarz\xc4\x99" "bina" :
                                "Vous et Sorbier");
  strcpy(g_show.middle, polish ? "Zagraj" : "Jouer");
  g_show.which_content = PNUT_UI_SHOW_REQUEST_BOARD_TAG;
  b->rows    = 8;
  b->columns = 8;
  b->shade   = PNUT_UI_BOARD_SHADE_SHADED;
  strcpy(b->row_labels, "87654321");
  strcpy(b->column_labels, "abcdefgh");
  strcpy(b->accept, "abcdefgh12345678");
  b->has_line = true;
  strcpy(b->line.left, polish ? "c3 czy e3? Wpisz c lub e" :
                                "c3 ou e3 ? Tapez c ou e");
  strcpy(b->line.right, polish ? "tw\xc3\xb3j ruch" : "\xc3\xa0 vous");
  b->marks.size = 64;
  b->marks.bytes[42] = PNUT_UI_BOARD_MARK_DASHED;
  b->marks.bytes[44] = PNUT_UI_BOARD_MARK_DASHED;
  b->marks.bytes[35] = PNUT_UI_BOARD_MARK_BOX;
  assert_int_equal(app_show(&g_ui, &g_show), 0);
  key('d', false);
  key('4', false);
  save("board-typed");
}

static void test_langs_board(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, publish },
    { 800, img_board },
    { 1000, NULL },
  };

  g_lang = "pl";
  slot(g_lang);
  run(steps, 3);
  g_lang = "fr";
  slot(g_lang);
  run(steps, 3);
  slot(NULL);
}

/****************************************************************************
 * Name: test_langs_answers
 *
 * Description:
 *   A Confirm with answers, of two made-up apps in their own languages, its
 *   texts long: a question of two lines and a detail of four have room over
 *   three answers, and the app's words after its name in the heading.
 ****************************************************************************/

static void answers_begin(FAR const char *app, FAR const char *heading)
{
  FAR struct host_app_s *host = &g_ui.host.slots[0];

  host->state = HOST_OPEN;        /* The app, for its name alone */
  strcpy(host->manifest.name, app);
  memset(&g_show, 0, sizeof(g_show));
  g_show.screen = 2;
  g_show.sheet  = true;
  g_show.which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  strcpy(g_show.content.confirm.heading, heading);
}

static void answers_add(FAR pnut_ui_confirm_t *c, FAR const char *label,
                        FAR const char *letter)
{
  FAR pnut_ui_option_t *a = &c->answers[c->answers_count++];

  a->id = c->answers_count;
  strcpy(a->label, label);
  strcpy(a->letter, letter);
}

static void img_answers_three(void)
{
  FAR pnut_ui_confirm_t *c = &g_show.content.confirm;

  memset(&g_show, 0, sizeof(g_show));
  g_show.screen = 1;
  g_show.which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
  assert_int_equal(app_show(&g_ui, &g_show), 0);
  if (strcmp(g_lang, "pl") == 0)
    {
      answers_begin("Warcaby", "Przez LoRa \xc2\xb7 2 skoki");
      strcpy(c->question, "Schronisko na Przyk\xc5\x82" "adowej "
                          "Prze\xc5\x82\xc4\x99" "czy zaprasza Ci\xc4\x99 "
                          "do gry");
      strcpy(c->detail, "Grasz czarnymi, bez limitu czasu. Zaproszenie "
                        "czeka jeszcze 6 dni, potem wyga\xc5\x9bnie, a "
                        "druga strona zobaczy \xe2\x80\x9e" "bez "
                        "odpowiedzi\xe2\x80\x9d.");
      answers_add(c, "Przyjmij", "p");
      answers_add(c, "Odrzu\xc4\x87", "o");
      answers_add(c, "Zdecyduj p\xc3\xb3\xc5\xbaniej", "z");
    }
  else
    {
      answers_begin("Dames", "Par LoRa \xc2\xb7 2 relais");
      strcpy(c->question, "Le refuge du Col de l\xe2\x80\x99" "Exemple "
                          "vous invite \xc3\xa0 une partie");
      strcpy(c->detail, "Vous jouez les noirs, sans limite de temps. "
                        "L\xe2\x80\x99invitation reste encore 6 jours, "
                        "puis elle expire, et l\xe2\x80\x99" "autre verra "
                        "\xc2\xab pas de r\xc3\xa9ponse \xc2\xbb.");
      answers_add(c, "Accepter", "y");
      answers_add(c, "Refuser", "n");
      answers_add(c, "D\xc3\xa9" "cider plus tard", "l");
    }

  assert_int_equal(app_show(&g_ui, &g_show), 0);
  save("answers-three");
}

static void img_answers_one(void)
{
  FAR pnut_ui_confirm_t *c = &g_show.content.confirm;

  if (strcmp(g_lang, "pl") == 0)
    {
      answers_begin("Spotkania", "pt. 25 wrz");
      strcpy(c->question, "Pr\xc3\xb3" "ba ch\xc3\xb3ru jest "
                          "odwo\xc5\x82" "ana");
      strcpy(c->detail, "\xc5\x9awietlica jest w pi\xc4\x85tek "
                        "zamkni\xc4\x99ta. Nast\xc4\x99pna pr\xc3\xb3" "ba "
                        "odb\xc4\x99" "dzie si\xc4\x99 w "
                        "\xc5\x9brod\xc4\x99 o 18:00, w tej samej sali.");
      answers_add(c, "Usu\xc5\x84 z kalendarza", "u");
    }
  else
    {
      answers_begin("R\xc3\xa9unions", "ven. 25 sept.");
      strcpy(c->question, "La r\xc3\xa9p\xc3\xa9tition de la chorale est "
                          "annul\xc3\xa9" "e");
      strcpy(c->detail, "La salle des f\xc3\xaates est ferm\xc3\xa9" "e "
                        "vendredi. La prochaine r\xc3\xa9p\xc3\xa9tition "
                        "aura lieu mercredi \xc3\xa0 18:00, au m\xc3\xaame "
                        "endroit.");
      answers_add(c, "Retirer du calendrier", "r");
    }

  assert_int_equal(app_show(&g_ui, &g_show), 0);
  save("answers-one");
  g_ui.host.slots[0].state = HOST_FREE;
}

static void test_langs_answers(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, publish },
    { 800, img_answers_three },
    { 1500, img_answers_one },
    { 1600, NULL },
  };

  g_lang = "pl";
  slot(g_lang);
  run(steps, 4);
  g_lang = "fr";
  slot(g_lang);
  run(steps, 4);
  slot(NULL);
}

/****************************************************************************
 * Name: test_langs_chess
 *
 * Description:
 *   The Chess app's screens in Polish and in French, built by its own code
 *   in its own catalogues, with its pieces: the games, New game, the board's
 *   line at its longest (the cursor's words, two moves typed alike, the
 *   phone thinking, a draw), the options, what a pawn becomes, a game to be
 *   deleted, one of a later version of Chess's.  In English: test_ui_chess.
 ****************************************************************************/

/* A game to show, its moves as typed */

static void chess_game(int level, int colour, FAR const char *fen,
                       FAR const char *moves)
{
  FAR struct chess_game_s *g = &g_chess->game;
  char one[16];
  size_t n;

  chessapp_init(g_chess);
  if (fen != NULL)
    {
      assert_int_equal(chess_game_new_fen(g, fen), 0);
    }

  g->meta.level  = level;
  g->meta.colour = colour;
  g->meta.last   = LANGS_NOW - 1800;
  for (; *moves != '\0'; moves += n + (moves[n] == ' '))
    {
      n = strcspn(moves, " ");
      memcpy(one, moves, n);
      one[n] = '\0';
      assert_int_equal(chess_game_play(g, chess_parse(&g->pos, one)), 0);
    }

  chessapp_last(g_chess);
}

static void chess_list(int i, int level, int colour, FAR const char *moves)
{
  struct chessstore_game_s e;
  int n;

  chess_game(level, colour, NULL, moves);
  chessstore_of(&e, i + 1, &g_chess->game);
  e.last -= i * 86400;
  n = i;
  memcpy(&g_chess->games[n], &e, sizeof(e));
}

/* A screen built in the app's words, shown in the system UI's */

static void chess_show(CODE void (*build)(FAR struct chessapp_s *),
                       FAR const char *name)
{
  textdomain(CHESSAPP_ID);
  build(g_chess);
  textdomain(UI_DOMAIN);
  assert_int_equal(app_show(&g_ui, &g_chess->show), 0);
  if (name != NULL)
    {
      save(name);
    }
}

static void img_chess_lists(void)
{
  FAR struct host_app_s *host = &g_ui.host.slots[0];
  struct chessstore_game_s games[4];

  /* The app open, for its name, its icon and its pieces */

  host->state = HOST_OPEN;
  strcpy(host->id, CHESSAPP_ID);
  assert_int_equal(manifest_load(APPS_DIR, CHESSAPP_ID, &host->manifest), 0);
  g_ui.host.ui      = &g_ui;
  g_ui.host.apps    = APPS_DIR;
  g_ui.config.files = APPS_DIR;

  chess_list(0, 3, CHESS_WHITE,
             "e4 e5 Nf3 Nc6 Bc4 Bc5 c3 Nf6 d3 d6 O-O O-O");
  games[0] = g_chess->games[0];
  chess_list(1, 5, CHESS_BLACK, "e4 e5 Nf3");
  games[1] = g_chess->games[1];
  chess_list(2, 8, CHESS_BLACK, "f3 e5");
  games[2] = g_chess->games[2];
  chess_list(3, 1, CHESS_WHITE, "f3 e5 g4 Qh4");
  games[3] = g_chess->games[3];
  memcpy(g_chess->games, games, sizeof(games));
  g_chess->ngames = 4;
  g_chess->games[3].last  -= 40 * 86400;
  g_chess->games[3].moves  = 22;
  g_chess->listed = true;
  chess_show(chessapp_build_games, "chess-games");

  g_chess->subject = 2;
  g_chess->ask     = CHESSAPP_ASK_DELETE;
  chess_show(chessapp_build_ask, "chess-delete");

  memset(&g_chess->games[1], 0, sizeof(g_chess->games[1]));
  g_chess->games[1].number = 2;
  g_chess->games[1].unread = CHESSSTORE_NEWER;
  g_chess->ngames = 2;
  g_chess->focus  = 2;
  chess_show(chessapp_build_games, NULL);
  g_chess->ask = CHESSAPP_ASK_NEWER;
  chess_show(chessapp_build_ask, "chess-newer");
  chess_show(chessapp_build_new, "chess-new");
}

static void img_chess_board(void)
{
  chess_game(3, CHESS_WHITE, NULL,
             "e4 e5 Nf3 Nc6 Bc4 Bc5 c3 Nf6 d3 d6 O-O O-O");
  g_chess->picked = 21;           /* f3 */
  g_chess->cursor = 30;           /* g5 */
  textdomain(CHESSAPP_ID);
  chessapp_build_board(g_chess);
  textdomain(UI_DOMAIN);
  g_chess->show.focus = 31;
  assert_int_equal(app_show(&g_ui, &g_chess->show), 0);
  key(' ', false);
  save("chess-cursor");
  key(' ', false);

  g_chess->picked = CHESSAPP_NOWHERE;
  g_chess->cursor = CHESSAPP_NOWHERE;
  strcpy(g_chess->typed, "Nd2");
  chess_show(chessapp_build_board, NULL);
  key('N', false);
  key('d', false);
  key('2', false);
  save("chess-typed");
}

static void img_chess_options(void)
{
  key(KEYMAP_F3, true);           /* Clear */
  chess_game(3, CHESS_WHITE, NULL,
             "e4 e5 Nf3 Nc6 Bc4 Bc5 c3 Nf6 d3 d6 O-O O-O Ng5");
  chess_show(chessapp_build_board, "chess-thinking");
  key(KEYMAP_F1, true);
  save("chess-options");
  key(KEYMAP_F3, true);
}

static void img_chess_ends(void)
{
  chess_game(3, CHESS_WHITE, "8/1P6/8/8/8/6k1/8/K7 w - - 0 61", "");
  chess_show(chessapp_build_board, NULL);
  g_chess->ask = CHESSAPP_ASK_PROMOTE;
  chess_show(chessapp_build_ask, "chess-promotion");
  g_chess->ask = CHESSAPP_ASK_NONE;

  chess_game(3, CHESS_WHITE, "7k/6r1/8/8/8/8/8/K5R1 w - - 0 61",
             "Rxg7 Kxg7");
  chess_show(chessapp_build_board, "chess-draw");
}

static void test_langs_chess(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, publish },
    { 800, img_chess_lists },
    { 1500, img_chess_board },
    { 2200, img_chess_options },
    { 2900, img_chess_ends },
    { 3000, NULL },
  };

  g_chess = calloc(1, sizeof(*g_chess));
  assert_non_null(g_chess);
  g_lang = "pl";
  slot(g_lang);
  run(steps, 6);
  g_lang = "fr";
  slot(g_lang);
  run(steps, 6);
  slot(NULL);
  free(g_chess);
}

/****************************************************************************
 * Name: test_langs_none
 *
 * Description:
 *   The slot emptied: English again, LANG unset.
 ****************************************************************************/

static void test_langs_none(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, NULL },
  };

  g_lang = NULL;
  slot(NULL);
  run(steps, 1);
  assert_string_equal(_("Cancel"), "Cancel");
}

/****************************************************************************
 * Name: test_langs_refused
 *
 * Description:
 *   A pack refused as it is loaded, here for a catalogue of no strings
 *   (which gettext would search forever): the loop is made in English,
 *   LANG unset, and says so in the log.
 ****************************************************************************/

static void test_langs_refused(void **state)
{
  static const uint32_t none[7] =
  {
    0x950412de, 0, 0, 28, 28, 0, 28
  };

  struct pnut_loop_config_s lconfig;
  FAR struct pnut_loop_s *loop;
  char dir[] = "/tmp/pnut-langs-XXXXXX";
  char path[256];
  char line[256];
  bool said = false;
  FILE *log;
  FILE *f;
  int saved;

  g_lang = NULL;
  slot(NULL);
  snprintf(path, sizeof(path), "%s/pl", CONFIG_LIBC_LOCALE_PATH);
  assert_int_equal(mkdir(path, 0755), 0);
  snprintf(path, sizeof(path), "%s/pl/LC_MESSAGES",
           CONFIG_LIBC_LOCALE_PATH);
  assert_int_equal(mkdir(path, 0755), 0);
  snprintf(path, sizeof(path), "%s/pl/LC_MESSAGES/%s.mo",
           CONFIG_LIBC_LOCALE_PATH, UI_DOMAIN);
  f = fopen(path, "wb");
  assert_non_null(f);
  assert_int_equal(fwrite(none, sizeof(none), 1, f), 1);
  fclose(f);
  assert_int_equal(pnut_language_choose(CONFIG_LIBC_LOCALE_PATH, "pl"), 0);

  /* The loop made, its log kept */

  log = tmpfile();
  assert_non_null(log);
  fflush(stderr);
  saved = dup(STDERR_FILENO);
  assert_true(dup2(fileno(log), STDERR_FILENO) >= 0);

  setenv("LANG", "pl", 1);
  assert_non_null(mkdtemp(dir));
  textdomain(UI_DOMAIN);
  pnut_loop_defaults(&lconfig);
  lconfig.rundir = dir;
  assert_int_equal(pnut_loop_create(&lconfig, &loop), 0);

  fflush(stderr);
  dup2(saved, STDERR_FILENO);
  close(saved);

  assert_null(getenv("LANG"));
  assert_string_equal(_("Cancel"), "Cancel");
  rewind(log);
  while (fgets(line, sizeof(line), log) != NULL)
    {
      said = said || strstr(line, "refused") != NULL;
    }

  fclose(log);
  assert_true(said);

  pnut_loop_destroy(loop);
  rmdir(dir);
  slot(NULL);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_langs_polish),
    cmocka_unit_test(test_langs_french),
    cmocka_unit_test(test_langs_ring),
    cmocka_unit_test(test_langs_call),
    cmocka_unit_test(test_langs_chart),
    cmocka_unit_test(test_langs_board),
    cmocka_unit_test(test_langs_answers),
    cmocka_unit_test(test_langs_chess),
    cmocka_unit_test(test_langs_none),
    cmocka_unit_test(test_langs_refused),
  };

  return cmocka_run_group_tests_name("ui_langs", tests, NULL, NULL);
}
