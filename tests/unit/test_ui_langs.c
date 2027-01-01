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
 * drawn, to see that the longer words fit (a call's among them, and those
 * of an app's, from the app's own catalogue); its plurals and dates.  A
 * pack refused as it is loaded: English.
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

/* An app's strings are its own domain's, its _() not the system UI's */

#include "phoneapp.h"
#undef _
#undef NG_

#include "app.h"
#include "blocks.h"
#include "callscr.h"
#include "describe.h"
#include "fake_charts.h"
#include "full.h"
#include "input.h"
#include "keymap.h"
#include "manifest.h"
#include "perm.h"
#include "text.h"
#include "theme.h"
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
static FAR const char *g_apps;    /* The manifests' folder, or NULL */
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
  uconfig.apps   = g_apps;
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

/* The frame as a PBM picture, named for the language, if not English */

static void save(FAR const char *name)
{
  char path[128];
  FILE *f;
  size_t i;

  display_draw_now(&g_ui.display);
  mkdir(SCREENS_DIR, 0755);
  snprintf(path, sizeof(path), "%s/%s%s%s.pbm", SCREENS_DIR,
           g_lang != NULL ? g_lang : "", g_lang != NULL ? "-" : "", name);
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
 * Name: test_langs_perm
 *
 * Description:
 *   The Internet and rough-location sheets in Polish and in French (perm.c),
 *   drawn over Home: the system's sentence from its own catalogue, the
 *   app's reasons from the app's.  The tallest a manifest may ask for is
 *   whole, off the status bar, its answers on one line beside their
 *   letters; so is one with the widest name.  The app, its words and its
 *   hosts are made up.
 ****************************************************************************/

#define PERM_APP  "org.example.notes"

static FAR const char * const g_perm_hosts[PERM_HOSTS] =
{
  "sync.notes.example.com", "share.notes.example.org",
  "tiles.maps.example.net", "files.eu-west.example.com",
  "images.pages.example.org", "videos.pages.example.net",
  "accounts.example.com", "search.example.org"
};

/* The app's words, the English sorted as a catalogue's are */

static FAR const char * const g_perm_en[4] =
{
  "marking where you wrote a note",
  "sharing a note by its link",
  "showing the maps in your notes",
  "syncing your notes"
};

static FAR const char * const g_perm_pl[4] =
{
  "oznaczać, gdzie powstała notatka",
  "udostępniać notatkę przez link",
  "pokazywać mapy w notatkach",
  "synchronizować notatki"
};

static FAR const char * const g_perm_fr[4] =
{
  "noter le lieu où vous écrivez",
  "partager une note par son lien",
  "afficher les cartes de vos notes",
  "synchroniser vos notes"
};

/* The app's own catalogue, in the slot beside the pack's: the slot a
 * folder now, not a link to the pack
 */

static void perm_catalogue(FAR const char * const *words)
{
  static uint8_t mo[1024];
  FAR uint32_t *w = (FAR uint32_t *)mo;
  size_t at = 28 + 2 * 4 * 8;
  char buf[512];
  FILE *f;
  int col;
  int i;

  snprintf(buf, sizeof(buf), "cd %s && rm %s && cp -rs %s/%s %s",
           CONFIG_LIBC_LOCALE_PATH, g_lang, PACKS_DIR, g_lang, g_lang);
  assert_int_equal(system(buf), 0);

  memset(mo, 0, sizeof(mo));
  w[0] = 0x950412de;
  w[2] = 4;
  w[3] = 28;
  w[4] = 28 + 4 * 8;
  for (col = 0; col < 2; col++)
    {
      for (i = 0; i < 4; i++)
        {
          FAR const char *t = col == 0 ? g_perm_en[i] : words[i];

          w[7 + col * 8 + i * 2]     = strlen(t);
          w[7 + col * 8 + i * 2 + 1] = at;
          strcpy((FAR char *)mo + at, t);
          at += strlen(t) + 1;
          assert_true(at < sizeof(mo));
        }
    }

  snprintf(buf, sizeof(buf), "%s/%s/LC_MESSAGES/%s.mo",
           CONFIG_LIBC_LOCALE_PATH, g_lang, PERM_APP);
  f = fopen(buf, "wb");
  assert_non_null(f);
  assert_int_equal(fwrite(mo, 1, at, f), at);
  fclose(f);
}

static void perm_manifest(FAR pnut_app_manifest_t *m, int nreasons,
                          int nhosts)
{
  static const uint8_t order[3] =
  {
    3, 1, 2
  };

  int i;

  memset(m, 0, sizeof(*m));
  strcpy(m->name, "Notes");
  m->has_internet = true;
  m->internet.reasons_count = nreasons;
  for (i = 0; i < nreasons; i++)
    {
      strcpy(m->internet.reasons[i], g_perm_en[order[i]]);
    }

  m->internet.hosts_count = nhosts;
  for (i = 0; i < nhosts; i++)
    {
      strcpy(m->internet.hosts[i], g_perm_hosts[i]);
    }

  m->has_location = true;
  m->location.approximate_count = 1;
  strcpy(m->location.approximate[0], g_perm_en[0]);
}

static void img_sheet(FAR const pnut_app_manifest_t *m, int kind,
                      int nreasons, FAR const char *name)
{
  static struct perm_words_s w;
  struct ui_question_s q;
  FAR const char *answers[2];
  lv_point_t size;
  int i;

  assert_int_equal(perm_words(m, PERM_APP, kind, &w), 0);
  assert_int_equal(w.nreasons, nreasons);

  /* In the app's own words */

  assert_string_equal(w.reasons[0],
                      kind == PERM_LOCATION ?
                      (strcmp(g_lang, "pl") == 0 ? g_perm_pl[0] :
                                                   g_perm_fr[0]) :
                      (strcmp(g_lang, "pl") == 0 ? g_perm_pl[3] :
                                                   g_perm_fr[3]));
  perm_question(&w, 2, &q);
  answers[0] = UI_T_ALLOW;
  answers[1] = UI_T_DONT_ALLOW;
  for (i = 0; i < 2; i++)
    {
      /* The row is 224 px less its frame; the letter takes the last 20 */

      lv_text_get_size(&size, answers[i], &g_ui_text, 0, 0, LV_COORD_MAX,
                       LV_TEXT_FLAG_NONE);
      assert_true(6 + size.x < 220 - 24);
    }

  assert_int_equal(ui_options_asked(ui_top(&g_ui), &q, answers, "yn", 2,
                                    NULL, NULL), 0);
  assert_true(lv_obj_get_y(g_ui.options.box) >= 30);
  if (name != NULL)
    {
      save(name);
    }

  ui_options_shut(&g_ui, ui_top(&g_ui));
}

static void img_perm(void)
{
  static pnut_app_manifest_t m;

  perm_manifest(&m, 1, 2);
  img_sheet(&m, PERM_INTERNET, 1, "perm-internet");
}

static void img_perm_location(void)
{
  static pnut_app_manifest_t m;

  perm_manifest(&m, 1, 2);
  img_sheet(&m, PERM_LOCATION, 1, "perm-location");
}

static void img_perm_many(void)
{
  static pnut_app_manifest_t m;

  perm_manifest(&m, 3, 4);
  img_sheet(&m, PERM_INTERNET, 3, "perm-internet-many");
}

/* Eight hosts: counted, the count and its letter on one line */

static void img_perm_hosts(void)
{
  static pnut_app_manifest_t m;

  perm_manifest(&m, 1, 8);
  img_sheet(&m, PERM_INTERNET, 1, "perm-hosts");
}

/* The longest name a manifest holds, in the widest letters */

static void img_perm_longest(void)
{
  static pnut_app_manifest_t m;

  perm_manifest(&m, 1, 2);
  memset(m.name, 'W', sizeof(m.name) - 1);
  img_sheet(&m, PERM_INTERNET, 1, NULL);
  img_sheet(&m, PERM_LOCATION, 1, NULL);
}

/* The longest name shown as its bytes, one that could pass for a Latin
 * one: the title holds the whole sentence, whether the sheet has room for
 * it or not
 */

static void img_perm_bytes(void)
{
  static struct perm_words_s w;
  static pnut_app_manifest_t m;
  char want[2 * UI_TEXT_MAX];
  char name[UI_TEXT_MAX];
  int i;

  perm_manifest(&m, 1, 2);
  m.has_notifications = true;
  m.notifications.reasons_count = 1;
  strcpy(m.notifications.reasons[0], g_perm_en[1]);
  m.name[0] = '\0';
  for (i = 0; i < (int)(sizeof(m.name) - 1) / 2; i++)
    {
      strcat(m.name, "\xd0\x90");         /* The Cyrillic A */
    }

  describe_name(m.name, name, sizeof(name));
  assert_int_equal(strlen(name), DESCRIBE_NAME_MAX - 1);

  perm_words(&m, PERM_APP, PERM_INTERNET, &w);
  snprintf(want, sizeof(want), UI_T_NET_FOR, name);
  assert_string_equal(w.title, want);
  perm_words(&m, PERM_APP, PERM_LOCATION, &w);
  snprintf(want, sizeof(want), UI_T_LOC_FOR, name);
  assert_string_equal(w.title, want);
  perm_words(&m, PERM_APP, PERM_NOTIFY, &w);
  snprintf(want, sizeof(want), UI_T_NOTIFY_FOR, name);
  assert_string_equal(w.title, want);
}

static void test_langs_perm(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, publish },
    { 800, img_perm },
    { 1600, img_perm_location },
    { 2400, img_perm_many },
    { 3000, img_perm_hosts },
    { 3600, img_perm_longest },
    { 3800, img_perm_bytes },
    { 4000, NULL },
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
      perm_catalogue(i == 0 ? g_perm_pl : g_perm_fr);
      run(steps, 8);
    }

  slot(NULL);
}

/****************************************************************************
 * Name: test_langs_apps
 *
 * Description:
 *   The built-in apps' permission sheets, from their own manifests: in
 *   English, and in Polish and French from their own catalogues: the
 *   app's name in the system's sentence, and every reason on a line of its
 *   own; the sheet keeps off the status bar.
 ****************************************************************************/

struct app_sheet_s
{
  FAR const char *app;
  int kind;
  FAR const char *image;          /* Its name */
  bool drawn;                     /* In Polish and French too */
  FAR const char *english;        /* The app's name in each language */
  FAR const char *polish;
  FAR const char *french;
};

static void img_apps(void)
{
  static const struct app_sheet_s sheets[] =
  {
    { "org.pnut.calendar", PERM_NOTIFY, "perm-calendar", false,
      "Calendar", "Kalendarz", "Calendrier" },
    { "org.pnut.clock", PERM_NOTIFY, "perm-clock", true,
      "Clock", "Zegar", "Horloge" },
    { "org.pnut.messages", PERM_NOTIFY, "perm-messages", true,
      "Messages", "Wiadomo\xc5\x9b" "ci", "Messages" },
    { "org.pnut.phone", PERM_NOTIFY, "perm-phone", false,
      "Phone", "Telefon", "T\xc3\xa9l\xc3\xa9phone" },
    { "org.pnut.reminders", PERM_NOTIFY, "perm-reminders", false,
      "Reminders", "Przypomnienia", "Rappels" },
    { "org.pnut.netradio", PERM_INTERNET, "perm-radio", true,
      "Radio", "Radio", "Radio" },
  };

  static pnut_app_manifest_t m;
  FAR const struct perm_words_s *w = &g_ui.perm.words;
  FAR const struct app_sheet_s *a;
  FAR char (*reasons)[65];
  char title[PERM_TITLE_MAX];
  size_t i;
  int n;
  int k;

  for (i = 0; i < sizeof(sheets) / sizeof(sheets[0]); i++)
    {
      a = &sheets[i];
      assert_int_equal(manifest_decode(APPS_DIR, a->app, &m), 0);
      reasons = a->kind == PERM_NOTIFY ? m.notifications.reasons :
                                         m.internet.reasons;
      n = a->kind == PERM_NOTIFY ? m.notifications.reasons_count :
                                   m.internet.reasons_count;
      assert_true(n > 0);
      assert_int_equal(perm_sheet(&g_ui.perm, ui_top(&g_ui), a->app,
                                  a->kind, NULL, NULL), 0);
      snprintf(title, sizeof(title), a->kind == PERM_NOTIFY ?
               UI_T_NOTIFY_FOR : UI_T_NET_FOR,
               g_lang == NULL ? a->english :
               strcmp(g_lang, "pl") == 0 ? a->polish : a->french);
      assert_string_equal(w->title, title);
      assert_int_equal(w->nreasons, n);
      for (k = 0; k < n; k++)
        {
          assert_null(strstr(w->reasons[k], "\xe2\x80\xa6"));
          assert_null(strchr(w->reasons[k], '\n'));
          assert_int_equal(strcmp(w->reasons[k], reasons[k]) == 0,
                           g_lang == NULL);
        }

      assert_true(lv_obj_get_y(g_ui.options.box) >= 30);
      if (g_lang == NULL || a->drawn)
        {
          save(a->image);
        }

      ui_options_shut(&g_ui, ui_top(&g_ui));
    }
}

static void test_langs_apps(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, publish },
    { 800, img_apps },
    { 900, NULL },
  };

  static FAR const char * const langs[] =
  {
    NULL, "pl", "fr"
  };

  size_t i;

  g_apps = APPS_DIR;
  for (i = 0; i < sizeof(langs) / sizeof(langs[0]); i++)
    {
      g_lang = langs[i];
      slot(g_lang);
      run(steps, 3);
    }

  g_apps = NULL;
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
 * Name: test_langs_phone
 *
 * Description:
 *   The Phone app's LoRa nodes in Polish and in French, the app's words
 *   from its own catalogue, as it builds them: a contact with a node being
 *   made; a node's page with a key not whole, a whole one, and a link cut
 *   short; a contact with a node alone, its Options open.
 ****************************************************************************/

#define PHONE_KEY \
  "c3d40123456789abcdef0123456789abcdef0123456789abcdef0123456789ab"
#define PHONE_PART \
  "C3D4 0123 4567 89AB CDEF 0123 4567 89AB CDEF 0123 4567 89AB CDEF"

static FAR struct phoneapp_s *g_phone;

/* A screen of the app's shown, built in the app's domain; an Editor's text
 * after it
 */

static void phone_show(CODE void (*build)(FAR struct phoneapp_s *d))
{
  static pnut_ui_text_request_t chunk;
  FAR const char *text = g_phone->node_page.text;

  textdomain(PHONEAPP_ID);
  build(g_phone);
  textdomain(UI_DOMAIN);
  assert_int_equal(app_show(&g_ui, &g_phone->show), 0);
  if (g_phone->show.which_content == PNUT_UI_SHOW_REQUEST_EDITOR_TAG)
    {
      memset(&chunk, 0, sizeof(chunk));
      chunk.screen    = g_phone->show.screen;
      chunk.text.size = strlen(text);
      memcpy(chunk.text.bytes, text, chunk.text.size);
      assert_int_equal(app_text_chunk(&g_ui, &chunk), 0);
    }
}

static void phone_node(FAR const char *typed)
{
  g_phone->node = g_phone->edit.nodes_count;
  strcpy(g_phone->node_page.text, typed);
  g_phone->node_page.cursor = strlen(typed);
  phone_show(phoneapp_build_node);
}

static void img_phone_edit(void)
{
  FAR pnut_contacts_contact_t *c = &g_phone->edit;

  strcpy(c->nodes[0].mesh, PNUT_NODE_MESHCORE);
  strcpy(c->nodes[0].id, PHONE_KEY);
  c->nodes_count = 1;
  g_phone->edit_focus = PHONEAPP_ROW_ADD_NODE;
  phone_show(phoneapp_build_edit);
  save("phone-new-node");
}

static void img_phone_node(void)
{
  phone_node(PHONE_PART);
  save("phone-node");
}

static void img_phone_whole(void)
{
  phone_node(PHONE_PART " 0123 4567 89AB");
  save("phone-node-whole");
}

static void img_phone_link(void)
{
  phone_node("meshcore://contact/add?name=Rowan&public_key="
             "c3d40123456789abcdef0123456789ab");
  save("phone-node-link");
}

static void phone_contact(void)
{
  g_phone->contact = g_phone->edit;
  strcpy(g_phone->contact.show_as, "Rowan");
  phone_show(phoneapp_build_contact);
}

static void phone_options(void)
{
  key(KEYMAP_F1, true);
}

static void img_phone_options(void)
{
  save("phone-contact-node-options");
}

static void test_langs_phone(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, publish },
    { 700, img_phone_edit },
    { 800, img_phone_node },
    { 900, img_phone_whole },
    { 1000, img_phone_link },
    { 1100, phone_contact },
    { 1700, phone_options },
    { 2700, img_phone_options },
    { 2800, NULL },
  };

  static FAR const char * const langs[] =
  {
    "pl", "fr"
  };

  static FAR const char * const labels[] =
  {
    "W\xc4\x99ze\xc5\x82 MeshCore", "Noeud MeshCore"
  };

  size_t i;

  for (i = 0; i < 2; i++)
    {
      g_phone = calloc(1, sizeof(*g_phone));
      assert_non_null(g_phone);
      phoneapp_init(g_phone);
      g_lang = langs[i];
      slot(g_lang);
      run(steps, 9);
      assert_string_equal(g_phone->show.content.detail.items[0].label,
                          labels[i]);
      free(g_phone);
    }

  slot(NULL);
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
    cmocka_unit_test(test_langs_perm),
    cmocka_unit_test(test_langs_apps),
    cmocka_unit_test(test_langs_chart),
    cmocka_unit_test(test_langs_chess),
    cmocka_unit_test(test_langs_board),
    cmocka_unit_test(test_langs_answers),
    cmocka_unit_test(test_langs_phone),
    cmocka_unit_test(test_langs_none),
    cmocka_unit_test(test_langs_refused),
  };

  return cmocka_run_group_tests_name("ui_langs", tests, NULL, NULL);
}
