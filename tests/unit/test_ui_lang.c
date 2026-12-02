/****************************************************************************
 * pnut-os/tests/unit/test_ui_lang.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Settings › Language (RFC 0037, #88): English and the pack in the slot;
 * another chosen, the owner confirms, the choice is written and Power
 * restarts the device; refused or unanswered, the choice is put back.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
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

#include "pnut/power.pnut.h"

#include "display.h"
#include "icons.h"
#include "input.h"
#include "keymap.h"
#include "text.h"
#include "ui.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define WIDTH    240
#define HEIGHT   320
#define STRIDE   (WIDTH / 8)

/* What the fake Power answers Restart with */

#define POWER_OK       0
#define POWER_REFUSED  1
#define POWER_NONE     2          /* Not served at all */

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
static FAR struct pnut_loop_s *g_loop;
static char g_locale[64];

static struct pnut_power_server_s g_server;
static bool g_serving;
static int g_answer;
static int g_restarts;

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
  return 1790078820;
}

static void fake_restart(FAR struct pnut_power_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_power_restart_request_t *in,
                         FAR void *arg)
{
  pnut_power_reply_t out;

  g_restarts++;
  if (g_answer == POWER_REFUSED)
    {
      pnut_power_fail(server, req, PNUT_STATUS_DENIED, 0, NULL);
      return;
    }

  memset(&out, 0, sizeof(out));
  pnut_power_restart_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_power_handlers_s g_handlers =
{
  fake_restart
};

/* A pack in the slot, its name as it gives it */

static void pack(FAR const char *lang, FAR const char *name)
{
  char path[128];
  FILE *f;

  snprintf(path, sizeof(path), "%s/%s", g_locale, lang);
  assert_int_equal(mkdir(path, 0755), 0);
  snprintf(path, sizeof(path), "%s/%s/LC_MESSAGES", g_locale, lang);
  assert_int_equal(mkdir(path, 0755), 0);
  snprintf(path, sizeof(path), "%s/%s/name", g_locale, lang);
  f = fopen(path, "w");
  assert_non_null(f);
  fprintf(f, "%s\n", name);
  fclose(f);
}

/* The language chosen, "" for English */

static FAR const char *chosen(void)
{
  static char lang[PNUT_LANGUAGE_MAX];

  pnut_language_load(g_locale, lang, sizeof(lang));
  return lang;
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

/* Run the steps with the slot holding the pack given (NULL: empty) */

static void run(FAR const struct step_s *steps, int nsteps,
                FAR const char *lang, FAR const char *name)
{
  struct pnut_loop_config_s lconfig;
  struct display_config_s screen;
  struct input_config_s iconfig;
  struct ui_config_s uconfig;
  char dir[] = "/tmp/pnut-uilang-XXXXXX";
  char cmd[64];
  int i;

  assert_non_null(mkdtemp(dir));
  snprintf(g_locale, sizeof(g_locale), "%s/locale", dir);
  assert_int_equal(mkdir(g_locale, 0755), 0);
  if (lang != NULL)
    {
      pack(lang, name);
    }

  pnut_loop_defaults(&lconfig);
  lconfig.rundir = dir;
  lconfig.timers = 48;
  assert_int_equal(pnut_loop_create(&lconfig, &g_loop), 0);

  g_restarts = 0;
  g_serving  = false;
  if (g_answer != POWER_NONE)
    {
      assert_int_equal(pnut_power_serve(g_loop, "power", 4, &g_handlers,
                                        NULL, &g_server), 0);
      g_serving = true;
    }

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
  uconfig.locale = g_locale;
  ui_init(&g_ui, &uconfig);
  assert_int_equal(pnut_module_add(g_loop, &g_ui.module), 0);
  assert_int_equal(pnut_module_add(g_loop, &g_input.module), 0);

  for (i = 0; i < nsteps; i++)
    {
      assert_int_equal(pnut_timer_start(g_loop, steps[i].at, 0, step_timer,
                                        (FAR void *)&steps[i], NULL), 0);
    }

  assert_int_equal(pnut_loop_run(g_loop), 0);
  if (g_serving)
    {
      pnut_power_close(&g_server);
    }

  pnut_loop_destroy(g_loop);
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

/* Whether a label shown under obj has this text */

static bool shown_in(FAR lv_obj_t *obj, FAR const char *text)
{
  uint32_t i;

  if (obj == NULL || lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN))
    {
      return false;
    }

  if (lv_obj_check_type(obj, &lv_label_class) &&
      strcmp(lv_label_get_text(obj), text) == 0)
    {
      return true;
    }

  for (i = 0; i < lv_obj_get_child_count(obj); i++)
    {
      if (shown_in(lv_obj_get_child(obj, i), text))
        {
          return true;
        }
    }

  return false;
}

static bool shows(FAR const char *text)
{
  return shown_in(ui_top(&g_ui)->root, text);
}

static bool offers(FAR const char *text)
{
  return ui_options_open(&g_ui) && shown_in(g_ui.options.box, text);
}

/* The label shown under obj with this text, NULL if none */

static FAR lv_obj_t *label_in(FAR lv_obj_t *obj, FAR const char *text)
{
  FAR lv_obj_t *found;
  uint32_t i;

  if (obj == NULL || lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN))
    {
      return NULL;
    }

  if (lv_obj_check_type(obj, &lv_label_class) &&
      strcmp(lv_label_get_text(obj), text) == 0)
    {
      return obj;
    }

  for (i = 0; i < lv_obj_get_child_count(obj); i++)
    {
      found = label_in(lv_obj_get_child(obj, i), text);
      if (found != NULL)
        {
          return found;
        }
    }

  return NULL;
}

/* Whether the row of this title is the one marked in use: its radio on */

static bool marked(FAR const char *title)
{
  FAR lv_obj_t *obj = label_in(ui_top(&g_ui)->root, title);
  FAR const char *text;
  FAR lv_obj_t *icon;

  assert_non_null(obj);
  for (; obj != NULL; obj = lv_obj_get_parent(obj))
    {
      icon = lv_obj_get_child(obj, 0);
      if (icon == NULL || !lv_obj_check_type(icon, &lv_label_class))
        {
          continue;
        }

      text = lv_label_get_text(icon);
      if (strcmp(text, UI_ICON_RADIO_ON) == 0)
        {
          return true;
        }

      if (strcmp(text, UI_ICON_RADIO) == 0)
        {
          return false;
        }
    }

  fail_msg("No row for %s", title);
  return false;
}

/* The frame as a PBM picture (P4: a set bit black, the panel's white) */

static void save(FAR const char *name)
{
  char path[128];
  FILE *f;
  size_t i;

  display_draw_now(&g_ui.display);
  mkdir(SCREENS_DIR, 0755);
  snprintf(path, sizeof(path), "%s/%s.pbm", SCREENS_DIR, name);
  f = fopen(path, "wb");
  assert_non_null(f);
  fprintf(f, "P4\n%d %d\n", WIDTH, HEIGHT);
  for (i = 0; i < sizeof(g_frame); i++)
    {
      fputc((uint8_t)~g_frame[i], f);
    }

  fclose(f);
}

/* Settings, then its third row, Language */

static void open_settings(void)
{
  ui_push(&g_ui, &g_scr_settings, NULL);
}

static void open_language(void)
{
  assert_string_equal(top(), "settings");
  assert_true(shows(UI_T_LANGUAGE));
  assert_true(shows("English"));
  key('s', false);
  key('s', false);
  key('e', false);
  assert_string_equal(top(), "language");
}

/* test_lang_restart: Polski chosen and confirmed: written, then Power's
 * Restart
 */

static void restart_list(void)
{
  assert_true(shows("English"));
  assert_true(shows("Polski"));
  assert_true(shows(UI_ICON_RADIO_ON));   /* English, in use */
  assert_true(shows(UI_ICON_RADIO));      /* Polski */
  assert_true(shows(UI_T_SELECT));        /* As Cat-Choice */
  assert_false(shows(UI_T_LANG_NONE));
  save("settings-language");

  key('e', false);                /* English, in use: nothing */
  assert_false(ui_options_open(&g_ui));

  key('s', false);
  key('e', false);
  assert_true(offers("Restart in Polski"));
  assert_true(offers(UI_T_CANCEL));
  save("settings-language-confirm");
  assert_string_equal(chosen(), "");
  key('e', false);
}

static void restart_asked(void)
{
  assert_false(ui_options_open(&g_ui));
  assert_string_equal(chosen(), "pl");
  assert_int_equal(g_restarts, 1);
  assert_true(shows(UI_T_RESTARTING));
}

static void test_lang_restart(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, open_settings },
    { 400, open_language },
    { 800, restart_list },
    { 1200, restart_asked },
    { 1300, NULL },
  };

  g_answer = POWER_OK;
  run(steps, 5, "pl", "Polski");
}

/* test_lang_refused: Power refuses, or is not there: the choice put back,
 * the owner told
 */

static void refused_choose(void)
{
  key('s', false);
  key('e', false);
  assert_true(offers("Restart in Polski"));
  key('e', false);
}

static void refused_back(void)
{
  assert_string_equal(top(), "language");
  assert_string_equal(chosen(), "");
  assert_true(shows(UI_T_RESTART_FAILED));
  assert_false(shows(UI_T_RESTARTING));
}

static void test_lang_refused(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, open_settings },
    { 400, open_language },
    { 800, refused_choose },
    { 1200, refused_back },
    { 1300, NULL },
  };

  g_answer = POWER_REFUSED;
  run(steps, 5, "pl", "Polski");
  assert_int_equal(g_restarts, 1);

  g_answer = POWER_NONE;
  run(steps, 5, "pl", "Polski");
}

/* test_lang_cancel: Cancel changes nothing; back in Polski, English is
 * the one offered
 */

static void cancel_choose(void)
{
  key('s', false);
  key('e', false);
  key('s', false);                /* Cancel */
  key('e', false);
}

static void cancel_nothing(void)
{
  assert_false(ui_options_open(&g_ui));
  assert_string_equal(chosen(), "");
  assert_int_equal(g_restarts, 0);
  assert_false(shows(UI_T_RESTARTING));
}

static void cancel_in_polish(void)
{
  /* As after a restart into Polski: Settings and Language open afresh */

  assert_int_equal(pnut_language_choose(g_locale, "pl"), 0);
  ui_push(&g_ui, &g_scr_settings, NULL);
  assert_true(shows("Polski"));
  key('s', false);
  key('s', false);
  key('e', false);
  assert_string_equal(top(), "language");
  key('s', false);                /* Polski, in use: nothing */
  key('e', false);
  assert_false(ui_options_open(&g_ui));
  key('w', false);                /* English */
  key('e', false);
  assert_true(offers("Restart in English"));
}

static void test_lang_cancel(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, open_settings },
    { 400, open_language },
    { 800, cancel_choose },
    { 1000, cancel_nothing },
    { 1200, cancel_in_polish },
    { 1300, NULL },
  };

  g_answer = POWER_OK;
  run(steps, 6, "pl", "Polski");
}

/* test_lang_empty: an empty slot: English alone, and why */

static void empty_list(void)
{
  assert_true(shows("English"));
  assert_true(shows(UI_T_LANG_NONE));
  key('s', false);
  key('e', false);
  assert_false(ui_options_open(&g_ui));
  save("settings-language-empty");
}

static void test_lang_empty(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, open_settings },
    { 400, open_language },
    { 800, empty_list },
    { 900, NULL },
  };

  g_answer = POWER_OK;
  run(steps, 4, NULL, NULL);
  assert_int_equal(g_restarts, 0);
}

/* test_lang_two: two packs in the slot, put there by hand: each offered,
 * by its own name, in the order of their codes; the one chosen marked and
 * named in Settings; English and the other offered, whichever is chosen
 */

static FAR const char *g_two;     /* The pack chosen: "pl" or "fr" */

static void two_slot(void)
{
  pack("fr", "Fran\xc3\xa7" "ais");
  assert_int_equal(pnut_language_choose(g_locale, g_two), 0);
  ui_push(&g_ui, &g_scr_settings, NULL);
}

static void two_settings(void)
{
  FAR const char *name = strcmp(g_two, "pl") == 0 ? "Polski" :
                                                    "Fran\xc3\xa7" "ais";

  assert_string_equal(top(), "settings");
  assert_true(shows(name));
  assert_false(shows("English"));
  key('s', false);
  key('s', false);
  key('e', false);
  assert_string_equal(top(), "language");
}

static void two_list(void)
{
  bool pl = strcmp(g_two, "pl") == 0;

  assert_true(shows("English"));
  assert_true(shows("Fran\xc3\xa7" "ais"));
  assert_true(shows("Polski"));
  assert_false(shows(UI_T_LANG_NONE));
  assert_false(marked("English"));
  assert_true(marked("Fran\xc3\xa7" "ais") == !pl);
  assert_true(marked("Polski") == pl);

  key('e', false);                /* English, not in use: offered */
  assert_true(offers("Restart in English"));
  key('s', false);                /* Cancel */
  key('e', false);
  assert_false(ui_options_open(&g_ui));

  key('s', false);                /* Français, then Polski */
  key('e', false);
  if (pl)
    {
      assert_true(offers("Restart in Fran\xc3\xa7" "ais"));
    }
  else
    {
      assert_false(ui_options_open(&g_ui));     /* In use */
      key('s', false);
      key('e', false);
      assert_true(offers("Restart in Polski"));
    }

  assert_string_equal(chosen(), g_two);
  key('e', false);
}

static void two_asked(void)
{
  assert_string_equal(chosen(), strcmp(g_two, "pl") == 0 ? "fr" : "pl");
  assert_int_equal(g_restarts, 1);
}

static void test_lang_two(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, two_slot },
    { 400, two_settings },
    { 800, two_list },
    { 1200, two_asked },
    { 1300, NULL },
  };

  g_answer = POWER_OK;
  g_two = "pl";
  run(steps, 5, "pl", "Polski");
  g_two = "fr";
  run(steps, 5, "pl", "Polski");
}

/* test_lang_many: more packs than the screen lists: the one in use is
 * still offered, marked, in place of the last
 */

static void many_slot(void)
{
  char code[4];
  char name[16];
  int i;

  for (i = 0; i < 9; i++)
    {
      snprintf(code, sizeof(code), "b%c", 'a' + i);
      snprintf(name, sizeof(name), "Lang %s", code);
      pack(code, name);
    }

  assert_int_equal(pnut_language_choose(g_locale, "bi"), 0);
  ui_push(&g_ui, &g_scr_settings, NULL);
}

static void many_settings(void)
{
  assert_true(shows("Lang bi"));
  key('s', false);
  key('s', false);
  key('e', false);
  assert_string_equal(top(), "language");
}

static void many_list(void)
{
  assert_true(shows("Lang ba"));
  assert_true(shows("Lang bg"));
  assert_false(shows("Lang bh"));
  assert_true(shows("Lang bi"));
  assert_true(marked("Lang bi"));
  assert_false(marked("English"));
}

static void test_lang_many(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, many_slot },
    { 400, many_settings },
    { 800, many_list },
    { 900, NULL },
  };

  g_answer = POWER_OK;
  run(steps, 4, NULL, NULL);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_lang_restart),
    cmocka_unit_test(test_lang_refused),
    cmocka_unit_test(test_lang_cancel),
    cmocka_unit_test(test_lang_empty),
    cmocka_unit_test(test_lang_two),
    cmocka_unit_test(test_lang_many),
  };

  return cmocka_run_group_tests_name("ui_lang", tests, NULL, NULL);
}
