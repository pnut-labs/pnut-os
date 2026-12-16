/****************************************************************************
 * pnut-os/tests/unit/test_ui_input.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Input (RFC 0027, input.c): keys and touches reach LVGL's objects as the
 * system UI's actions, held keys repeat, and keys open the redraw's
 * gathering window.  Keys from the developer shell's virtual keyboard stay
 * marked through holds, repeats and owed presses.  The devices are left
 * out: the tests give the keys.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/timer.h>

#include "display.h"
#include "glue.h"
#include "input.h"
#include "keymap.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define WIDTH   240
#define HEIGHT  320
#define STRIDE  (WIDTH / 8)

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct step_s
{
  uint32_t at;                    /* ms after the start */
  CODE void (*run)(void);
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static uint8_t g_frame[STRIDE * HEIGHT];
static struct display_s g_display;
static struct input_s g_input;
static lv_obj_t *g_target;        /* Has the keys */
static lv_obj_t *g_button;        /* Takes taps */
static lv_obj_t *g_label;
static uint32_t g_keys[64];
static bool g_repeats[64];        /* Each key marked a held key's repeat */
static bool g_injected[64];       /* ... marked the shell's */
static bool g_hands[64];          /* ... a person's own key in hand */
static bool g_click_hand;         /* A tap's handler: by hand */
static bool g_click_injected;     /* A tap's handler saw a mark */
static int g_mixed;               /* A tap's handler queues the shell's key
                                   * and the keyboard's: 1 the shell's
                                   * first, 2 the keyboard's first */
static bool g_softkey;            /* A tap's handler sends a softkey's key
                                   * straight to the target, as a softkey
                                   * tapped does */
static int g_nkeys;
static int g_clicks;
static int g_updates;
static int g_at;                  /* g_updates at a step */
static bool g_reenter;            /* on_key sends a key itself, once */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int fake_update(FAR void *arg, int16_t x, int16_t y, int16_t w,
                       int16_t h, bool full)
{
  g_updates++;
  return 0;
}

static const struct display_ops_s g_ops =
{
  fake_update
};

static void on_key(lv_event_t *e)
{
  assert_true(g_nkeys < 64);
  g_repeats[g_nkeys] = input_repeated(&g_input);
  g_injected[g_nkeys] = input_injected(&g_input);
  g_hands[g_nkeys] = input_by_hand(&g_input);
  g_keys[g_nkeys++] = lv_event_get_key(e);
  if (g_reenter)
    {
      g_reenter = false;
      input_key(&g_input, 's', false, true);
      input_key(&g_input, 's', false, false);
    }

  /* Each key changes the screen */

  lv_label_set_text_fmt(g_label, "%d", g_nkeys);
}

static void on_click(lv_event_t *e)
{
  uint32_t key = UI_KEY(UI_ACT_SOFT_MIDDLE);

  g_clicks++;
  g_click_injected = input_injected(&g_input);
  g_click_hand = input_by_hand(&g_input);
  if (g_reenter)
    {
      g_reenter = false;
      input_key(&g_input, 'w', false, true);
      input_key(&g_input, 'w', false, false);
    }

  if (g_mixed != 0)
    {
      input_key_from(&g_input, 'w', false, true, g_mixed == 1);
      input_key_from(&g_input, 'w', false, false, g_mixed == 1);
      input_key_from(&g_input, 's', false, true, g_mixed == 2);
      input_key_from(&g_input, 's', false, false, g_mixed == 2);
      g_mixed = 0;
    }

  if (g_softkey)
    {
      g_softkey = false;
      lv_obj_send_event(g_target, LV_EVENT_KEY, &key);
    }
}

static int count(uint32_t key)
{
  int n = 0;
  int i;

  for (i = 0; i < g_nkeys; i++)
    {
      n += g_keys[i] == key;
    }

  return n;
}

/* The keys of a code marked repeats */

static int repeats(uint32_t key)
{
  int n = 0;
  int i;

  for (i = 0; i < g_nkeys; i++)
    {
      n += g_keys[i] == key && g_repeats[i];
    }

  return n;
}

static void key(uint32_t code, bool special)
{
  input_key(&g_input, code, special, true);
  input_key(&g_input, code, special, false);
}

/* A key from the shell's virtual keyboard, as input_dev.c gives it */

static void key_injected(uint32_t code, bool special)
{
  input_key_from(&g_input, code, special, true, true);
  input_key_from(&g_input, code, special, false, true);
}

/* Whether the n-th key of a code LVGL handed out (0: the first) was
 * marked the shell's
 */

static bool marked(uint32_t key, int n)
{
  int i;

  for (i = 0; i < g_nkeys; i++)
    {
      if (g_keys[i] == key && n-- == 0)
        {
          return g_injected[i];
        }
    }

  fail_msg("not so many keys of %d", (int)key);
  return false;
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
  struct display_config_s dconfig;
  struct input_config_s iconfig;
  FAR struct pnut_loop_s *loop;
  int i;

  memset(g_frame, 0xff, sizeof(g_frame));
  g_nkeys   = 0;
  g_clicks  = 0;
  g_updates = 0;
  g_reenter = false;
  g_mixed   = 0;
  g_softkey = false;
  g_click_injected = false;

  assert_int_equal(pnut_loop_create(NULL, &loop), 0);
  assert_int_equal(glue_start(loop), 0);

  memset(&dconfig, 0, sizeof(dconfig));
  dconfig.frame  = g_frame;
  dconfig.stride = STRIDE;
  dconfig.width  = WIDTH;
  dconfig.height = HEIGHT;
  dconfig.ops    = &g_ops;
  assert_int_equal(display_open(&g_display, loop, &dconfig), 0);

  memset(&iconfig, 0, sizeof(iconfig));
  iconfig.display = &g_display;
  input_init(&g_input, &iconfig);
  assert_int_equal(pnut_module_add(loop, &g_input.module), 0);

  for (i = 0; i < nsteps; i++)
    {
      assert_int_equal(pnut_timer_start(loop, steps[i].at, 0, step_timer,
                                        (FAR void *)&steps[i], NULL), 0);
    }

  assert_int_equal(pnut_loop_run(loop), 0);
  display_close(&g_display);
  glue_stop();
  pnut_loop_destroy(loop);
}

/* The screen, once Input has started (the first step) */

static void setup(void)
{
  lv_obj_set_style_bg_color(lv_screen_active(), lv_color_white(), 0);
  lv_obj_set_style_bg_opa(lv_screen_active(), LV_OPA_COVER, 0);

  g_label = lv_label_create(lv_screen_active());
  lv_obj_set_style_text_font(g_label, &g_ui_text, 0);
  lv_obj_set_style_text_color(g_label, lv_color_black(), 0);
  lv_label_set_text(g_label, "0");

  g_target = lv_obj_create(lv_screen_active());
  lv_obj_set_size(g_target, 10, 10);
  lv_obj_set_pos(g_target, 200, 200);
  lv_obj_add_event_cb(g_target, on_key, LV_EVENT_KEY, NULL);
  lv_group_add_obj(input_group(&g_input), g_target);
  lv_group_focus_obj(g_target);

  g_button = lv_obj_create(lv_screen_active());
  lv_obj_set_size(g_button, 40, 40);
  lv_obj_set_pos(g_button, 50, 50);
  lv_obj_add_flag(g_button, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(g_button, on_click, LV_EVENT_CLICKED, NULL);
}

/* test_input_keys */

static void keys_press(void)
{
  key('w', false);
  key('q', false);
  key(KEYMAP_F2, true);
  key('x', false);                /* A command letter (RFC 0037) */

  input_key(&g_input, KEYMAP_ALT, true, true);
  key(KEYMAP_ENTER, true);
  input_key(&g_input, KEYMAP_ALT, true, false);
}

static void keys_check(void)
{
  assert_int_equal(g_nkeys, 5);
  assert_int_equal(g_keys[0], UI_KEY(UI_ACT_UP));
  assert_int_equal(g_keys[1], UI_KEY(UI_ACT_BACK));
  assert_int_equal(g_keys[2], UI_KEY(UI_ACT_SOFT_MIDDLE));
  assert_int_equal(g_keys[3], 'x');
  assert_int_equal(g_keys[4], UI_KEY(UI_ACT_OPTIONS));
}

static void test_input_keys(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 50, keys_press },
    { 100, keys_check },
    { 120, NULL },
  };

  run(steps, 4);
}

/* test_input_typing */

static void typing_press(void)
{
  input_typing(&g_input, true);
  key('w', false);
  key(KEYMAP_BACKSPACE, true);
  key('\t', false);               /* A control character: not typed */
  key(0x0105, false);             /* ą */
}

static void typing_check(void)
{
  assert_int_equal(g_nkeys, 3);
  assert_int_equal(g_keys[0], 'w');
  assert_int_equal(g_keys[1], UI_KEY(UI_ACT_DELETE));
  assert_int_equal(g_keys[2], 0x0105);
}

static void test_input_typing(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 50, typing_press },
    { 100, typing_check },
    { 120, NULL },
  };

  run(steps, 4);
}

/* test_input_hold: 'w' held 700 ms repeats at 500, 550, ..., each but
 * the press marked a repeat (input_repeated), never outside a key's
 * handling; 'q' not
 */

static void hold_w(void)
{
  input_key(&g_input, 'w', false, true);
}

static void hold_w_release(void)
{
  input_key(&g_input, 'w', false, false);
  g_at = count(UI_KEY(UI_ACT_UP));
}

static void hold_q(void)
{
  input_key(&g_input, 'q', false, true);
}

static void hold_q_release(void)
{
  input_key(&g_input, 'q', false, false);
}

static void hold_check(void)
{
  /* Pressed, then from 500 ms every 50 ms: about 5 repeats by 750 ms
   * (a slow loop may lose one or two, never gain)
   */

  assert_true(g_at >= 4 && g_at <= 6);
  assert_int_equal(count(UI_KEY(UI_ACT_UP)), g_at);
  assert_int_equal(count(UI_KEY(UI_ACT_BACK)), 1);
  assert_false(g_repeats[0]);
  assert_int_equal(repeats(UI_KEY(UI_ACT_UP)), g_at - 1);
  assert_int_equal(repeats(UI_KEY(UI_ACT_BACK)), 0);
  assert_false(input_repeated(&g_input));
}

static void test_input_hold(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 50, hold_w },
    { 750, hold_w_release },
    { 800, hold_q },
    { 1600, hold_q_release },
    { 1700, hold_check },
    { 1720, NULL },
  };

  run(steps, 7);
}

/* test_input_home: Alt and Backspace held 0.5 s is Home, once; let go
 * sooner, Back; Alt let go first changes nothing
 */

static void home_press(void)
{
  input_key(&g_input, KEYMAP_ALT, true, true);
  input_key(&g_input, KEYMAP_BACKSPACE, true, true);
}

static void home_bs_release(void)
{
  input_key(&g_input, KEYMAP_BACKSPACE, true, false);
}

static void home_release(void)
{
  input_key(&g_input, KEYMAP_BACKSPACE, true, false);
  input_key(&g_input, KEYMAP_ALT, true, false);
}

static void home_alt_release(void)
{
  input_key(&g_input, KEYMAP_ALT, true, false);
}

static void home_none(void)
{
  assert_int_equal(g_nkeys, 0);           /* Nothing until held or let go */
}

static void home_check(void)
{
  assert_int_equal(count(UI_KEY(UI_ACT_HOME)), 2);
  assert_int_equal(count(UI_KEY(UI_ACT_BACK)), 1);
  assert_int_equal(g_nkeys, 3);
  assert_int_equal(repeats(UI_KEY(UI_ACT_HOME)), 0);  /* Held, sent once */
}

static void test_input_home(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 50, home_press },
    { 400, home_none },
    { 1200, home_release },               /* Home at 550, once */
    { 1300, home_press },
    { 1400, home_release },               /* Back */
    { 1500, home_press },
    { 1600, home_alt_release },
    { 2200, home_bs_release },            /* Home at 2000 */
    { 2300, home_check },
    { 2320, NULL },
  };

  run(steps, 11);
}

/* test_input_home_typing: in a text field, Alt and Backspace held 700 ms
 * is Delete at once and repeating, never Home
 */

static void home_typing_check(void)
{
  assert_int_equal(count(UI_KEY(UI_ACT_HOME)), 0);
  assert_int_equal(count(UI_KEY(UI_ACT_BACK)), 0);
  assert_true(count(UI_KEY(UI_ACT_DELETE)) >= 3);
  assert_int_equal(g_keys[0], UI_KEY(UI_ACT_DELETE));
}

static void typing_on(void)
{
  input_typing(&g_input, true);
}

static void test_input_home_typing(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 20, typing_on },
    { 50, home_press },
    { 750, home_release },
    { 800, home_typing_check },
    { 820, NULL },
  };

  run(steps, 6);
}

/* test_input_touch */

static void touch_tap(void)
{
  input_touch(&g_input, 60, 60, true);
  input_touch(&g_input, 60, 60, false);
  input_touch(&g_input, 150, 150, true);   /* Outside the button */
  input_touch(&g_input, 150, 150, false);
}

static void touch_check(void)
{
  assert_int_equal(g_clicks, 1);
}

static void test_input_touch(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 50, touch_tap },
    { 100, touch_check },
    { 120, NULL },
  };

  run(steps, 4);
}

/* test_input_gathers: two keys 100 ms apart, drawn once 500 ms after the
 * first
 */

static void gathers_first(void)
{
  g_at = g_updates;
  key('w', false);
}

static void gathers_second(void)
{
  key('s', false);
}

static void gathers_waiting(void)
{
  assert_int_equal(g_nkeys, 2);
  assert_int_equal(g_updates, g_at);
}

static void gathers_drawn(void)
{
  assert_int_equal(g_updates, g_at + 1);
}

static void test_input_gathers(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 100, gathers_first },
    { 200, gathers_second },
    { 450, gathers_waiting },
    { 800, gathers_drawn },
    { 850, NULL },
  };

  run(steps, 6);
}

/* test_input_no_reader: LVGL not reading the keypad (disabled; a screen
 * loading with an animation) drops the keys, never hangs
 */

static void noread_press(void)
{
  alarm(5);
  lv_indev_enable(g_input.keypad, false);
  key('w', false);
  key('q', false);
  lv_indev_enable(g_input.keypad, true);
  alarm(0);
  key('e', false);
}

static void noread_check(void)
{
  assert_int_equal(g_nkeys, 1);
  assert_int_equal(g_keys[0], UI_KEY(UI_ACT_OPEN));
}

static void test_input_no_reader(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 50, noread_press },
    { 100, noread_check },
    { 120, NULL },
  };

  run(steps, 4);
}

/* test_input_reentrant: a key handler that sends a key: both arrive, in
 * order
 */

static void reenter_press(void)
{
  g_reenter = true;
  key('w', false);
}

static void reenter_check(void)
{
  assert_int_equal(g_nkeys, 2);
  assert_int_equal(g_keys[0], UI_KEY(UI_ACT_UP));
  assert_int_equal(g_keys[1], UI_KEY(UI_ACT_DOWN));
}

static void reenter_tap(void)
{
  g_reenter = true;
  input_touch(&g_input, 60, 60, true);
  input_touch(&g_input, 60, 60, false);
}

static void reenter_tap_check(void)
{
  assert_int_equal(g_clicks, 1);
  assert_int_equal(g_nkeys, 3);
  assert_int_equal(g_keys[2], UI_KEY(UI_ACT_UP));
}

static void test_input_reentrant(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 50, reenter_press },
    { 100, reenter_check },
    { 150, reenter_tap },
    { 200, reenter_tap_check },
    { 220, NULL },
  };

  run(steps, 6);
}

/* test_input_other_release: another key's release (Shift's) leaves a held
 * key repeating; the repeat is armed when the program stops
 */

static void other_shift(void)
{
  input_key(&g_input, KEYMAP_SHIFT, true, true);
  input_key(&g_input, KEYMAP_SHIFT, true, false);
}

static void other_check(void)
{
  assert_true(count(UI_KEY(UI_ACT_UP)) >= 3);
}

static void test_input_other_release(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 50, hold_w },
    { 300, other_shift },
    { 800, other_check },
    { 820, NULL },
  };

  run(steps, 5);
}

/* test_input_unattached: keys before LVGL's input devices exist (the
 * device's start, before Board answers) are dropped, safely
 */

static void test_input_unattached(void **state)
{
  struct input_config_s config;
  struct input_s in;

  memset(&config, 0, sizeof(config));
  input_init(&in, &config);
  input_key(&in, 'w', false, true);
  input_key(&in, 'w', false, false);
  input_touch(&in, 10, 10, true);
  input_typing(&in, true);
  assert_null(input_group(&in));
}

/* test_input_fingers: the first finger down is followed; others are not;
 * a lift with no position is where the finger last was
 */

static void fingers_tap(void)
{
  input_touch_point(&g_input, 1, true, true, 60, 60);
  input_touch_point(&g_input, 2, true, true, 150, 150);
  input_touch_point(&g_input, 2, false, true, 150, 150);
  input_touch_point(&g_input, 1, false, true, 60, 60);

  /* Finger 3 on the button, finger 4 off it; 3 lifts with no position:
   * where it was
   */

  input_touch_point(&g_input, 3, true, true, 62, 62);
  input_touch_point(&g_input, 4, true, true, 150, 150);
  input_touch_point(&g_input, 4, false, true, 150, 150);
  input_touch_point(&g_input, 3, false, false, 0, 0);
  assert_int_equal(g_input.x, 62);
  assert_int_equal(g_input.y, 62);
  assert_false(g_input.down);
}

static void fingers_check(void)
{
  assert_int_equal(g_clicks, 2);
}

static void test_input_fingers(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 50, fingers_tap },
    { 100, fingers_check },
    { 120, NULL },
  };

  run(steps, 4);
}

/* test_input_hold_waiting: a key let go while the loop was busy, its
 * release still waiting on the keyboard when its hold comes due (choice
 * 2B: a tap on Enter must never be taken as held, and call 112).  The
 * keys waiting are read first (Input's pending): Enter in a Readout's
 * line was tapped, not held; a release and a new press waiting, the new
 * press is held from when it is read; Alt and Backspace tapped there
 * clear, never Home; the middle softkey (F2) tapped there is its own,
 * never held.  Held with nothing waiting: held, once.
 */

static uint32_t g_waiting[4][3];  /* A key's code, special, pressed */
static int g_nwaiting;

static void wait_key(uint32_t code, bool special, bool press)
{
  g_waiting[g_nwaiting][0] = code;
  g_waiting[g_nwaiting][1] = special;
  g_waiting[g_nwaiting][2] = press;
  g_nwaiting++;
}

static void waiting_read(FAR struct input_s *in)
{
  int i;

  for (i = 0; i < g_nwaiting; i++)
    {
      input_key(in, g_waiting[i][0], g_waiting[i][1], g_waiting[i][2]);
    }

  g_nwaiting = 0;
}

static void waiting_line(void)
{
  input_typing(&g_input, true);
  input_line(&g_input, true);
  g_nwaiting = 0;
  g_input.pending = waiting_read;
}

static void waiting_press(void)
{
  input_key(&g_input, KEYMAP_ENTER, true, true);
}

static void waiting_release(void)
{
  wait_key(KEYMAP_ENTER, true, false);    /* Let go, not read yet */
}

static void waiting_tapped(void)
{
  assert_int_equal(count(UI_KEY(UI_ACT_CONFIRM_HELD)), 0);
  assert_int_equal(count(UI_KEY(UI_ACT_CONFIRM)), 1);
}

static void waiting_again(void)
{
  wait_key(KEYMAP_ENTER, true, false);
  wait_key(KEYMAP_ENTER, true, true);
}

static void waiting_moved(void)
{
  assert_int_equal(count(UI_KEY(UI_ACT_CONFIRM_HELD)), 0);
  assert_int_equal(count(UI_KEY(UI_ACT_CONFIRM)), 2);
}

static void waiting_held(void)
{
  assert_int_equal(count(UI_KEY(UI_ACT_CONFIRM_HELD)), 1);
  input_key(&g_input, KEYMAP_ENTER, true, false);
  input_key(&g_input, KEYMAP_ALT, true, true);
  input_key(&g_input, KEYMAP_BACKSPACE, true, true);
}

static void waiting_home_release(void)
{
  wait_key(KEYMAP_BACKSPACE, true, false);
  wait_key(KEYMAP_ALT, true, false);
}

static void waiting_f2(void)
{
  assert_int_equal(count(UI_KEY(UI_ACT_HOME)), 0);
  assert_int_equal(count(UI_KEY(UI_ACT_CLEAR)), 1);
  input_key(&g_input, KEYMAP_F2, true, true);
}

static void waiting_f2_release(void)
{
  assert_int_equal(count(UI_KEY(UI_ACT_SOFT_MIDDLE)), 0);  /* Not yet */
  wait_key(KEYMAP_F2, true, false);
}

static void waiting_check(void)
{
  assert_int_equal(count(UI_KEY(UI_ACT_SOFT_MIDDLE)), 1);
  assert_int_equal(count(UI_KEY(UI_ACT_CONFIRM)), 2);
  assert_int_equal(count(UI_KEY(UI_ACT_CONFIRM_HELD)), 1);
  assert_int_equal(g_nkeys, 5);
}

static void test_input_hold_waiting(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 20, waiting_line },
    { 50, waiting_press },                /* Due at 550 */
    { 300, waiting_release },
    { 900, waiting_tapped },
    { 950, waiting_press },               /* Due at 1450 */
    { 1100, waiting_again },              /* Read at 1450: due at 1950 */
    { 1700, waiting_moved },
    { 2300, waiting_held },               /* Due at 2800 */
    { 2500, waiting_home_release },
    { 3100, waiting_f2 },                 /* Due at 3600 */
    { 3200, waiting_f2_release },
    { 3900, waiting_check },
    { 3920, NULL },
  };

  run(steps, 14);
}

/* A Readout's line has the keys: Enter tapped is Confirm, held 0.5 s
 * Confirm held (RFC 0037)
 */

static void line_on(void)
{
  input_typing(&g_input, true);
  input_line(&g_input, true);
}

static void line_off(void)
{
  input_typing(&g_input, false);
}

static void enter_press(void)
{
  input_key(&g_input, KEYMAP_ENTER, true, true);
}

static void enter_release(void)
{
  input_key(&g_input, KEYMAP_ENTER, true, false);
}

static void enter_press_injected(void)
{
  input_key_from(&g_input, KEYMAP_ENTER, true, true, true);
}

static void enter_release_injected(void)
{
  input_key_from(&g_input, KEYMAP_ENTER, true, false, true);
}

/* test_input_injected_press: a key from the shell's virtual keyboard is
 * marked while LVGL hands it out; a key of the keyboard's after it is
 * not; nothing is outside a key's handling
 */

static void injected_press(void)
{
  key_injected('w', false);
  key('s', false);
}

static void injected_press_check(void)
{
  assert_int_equal(g_nkeys, 2);
  assert_int_equal(g_keys[0], UI_KEY(UI_ACT_UP));
  assert_true(g_injected[0]);
  assert_int_equal(g_keys[1], UI_KEY(UI_ACT_DOWN));
  assert_false(g_injected[1]);
  assert_false(input_injected(&g_input));
}

static void test_input_injected_press(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 50, injected_press },
    { 100, injected_press_check },
    { 120, NULL },
  };

  run(steps, 4);
}

/* test_input_injected_hold: Enter from the shell held 0.65 s in a
 * Readout's line: its Confirm held, which Input's timer sends with no key
 * in hand, is marked; the keyboard's Enter held so is not.  A key from the
 * shell held repeats marked, each repeat.
 */

static void injected_hold_w(void)
{
  input_key_from(&g_input, 'w', false, true, true);
}

static void injected_hold_w_release(void)
{
  input_key_from(&g_input, 'w', false, false, true);
}

static void injected_hold_check(void)
{
  int i;

  assert_int_equal(count(UI_KEY(UI_ACT_CONFIRM_HELD)), 2);
  assert_true(marked(UI_KEY(UI_ACT_CONFIRM_HELD), 0));
  assert_false(marked(UI_KEY(UI_ACT_CONFIRM_HELD), 1));
  assert_int_equal(count(UI_KEY(UI_ACT_CONFIRM)), 0);
  assert_true(count(UI_KEY(UI_ACT_UP)) >= 3);
  for (i = 0; i < count(UI_KEY(UI_ACT_UP)); i++)
    {
      assert_true(marked(UI_KEY(UI_ACT_UP), i));
    }
}

static void test_input_injected_hold(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 20, line_on },
    { 50, enter_press_injected },         /* Held at 550 */
    { 700, enter_release_injected },
    { 800, enter_press },                 /* Held at 1300 */
    { 1450, enter_release },
    { 1500, line_off },
    { 1550, injected_hold_w },            /* Repeats from 2050 */
    { 2250, injected_hold_w_release },
    { 2300, injected_hold_check },
    { 2320, NULL },
  };

  run(steps, 11);
}

/* test_input_injected_owed: Enter from the shell tapped in a Readout's
 * line: its Confirm, owed until it is let go, is marked, and the
 * keyboard's key after it is not.  Enter pressed and not let go, then
 * another key of the same source: the Enter's Confirm goes first, then
 * the key, marked as their source is, either source.
 */

static void owed_tap(void)
{
  key_injected(KEYMAP_ENTER, true);
  key('1', false);
}

static void owed_flush_shell(void)
{
  enter_press_injected();
  key_injected('2', false);
  enter_release_injected();
}

static void owed_flush_keyboard(void)
{
  enter_press();
  key('3', false);
  enter_release();
}

static void owed_check(void)
{
  assert_int_equal(g_nkeys, 6);
  assert_int_equal(g_keys[0], UI_KEY(UI_ACT_CONFIRM));
  assert_true(g_injected[0]);
  assert_int_equal(g_keys[1], '1');
  assert_false(g_injected[1]);
  assert_int_equal(g_keys[2], UI_KEY(UI_ACT_CONFIRM));
  assert_true(g_injected[2]);
  assert_int_equal(g_keys[3], '2');
  assert_true(g_injected[3]);
  assert_int_equal(g_keys[4], UI_KEY(UI_ACT_CONFIRM));
  assert_false(g_injected[4]);
  assert_int_equal(g_keys[5], '3');
  assert_false(g_injected[5]);
  assert_int_equal(count(UI_KEY(UI_ACT_CONFIRM_HELD)), 0);
}

static void test_input_injected_owed(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 20, line_on },
    { 50, owed_tap },
    { 100, owed_flush_shell },
    { 200, owed_flush_keyboard },
    { 900, owed_check },
    { 920, NULL },
  };

  run(steps, 7);
}

/* test_input_hold_mixed_release: a hold is its source's alone.  Enter
 * from the shell let go by the keyboard's Enter is still held: its
 * Confirm held comes, marked; the keyboard's Enter let go by the shell's,
 * likewise, not marked.  Neither turns into a tap.
 */

static void mixed_check(void)
{
  assert_int_equal(g_nkeys, 2);
  assert_int_equal(g_keys[0], UI_KEY(UI_ACT_CONFIRM_HELD));
  assert_true(g_injected[0]);
  assert_int_equal(g_keys[1], UI_KEY(UI_ACT_CONFIRM_HELD));
  assert_false(g_injected[1]);
  assert_int_equal(count(UI_KEY(UI_ACT_CONFIRM)), 0);
}

static void test_input_hold_mixed_release(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 20, line_on },
    { 50, enter_press_injected },         /* Held at 550 */
    { 200, enter_release },               /* Not its source's */
    { 700, enter_release_injected },
    { 800, enter_press },                 /* Held at 1300 */
    { 950, enter_release_injected },
    { 1400, enter_release },
    { 1500, mixed_check },
    { 1520, NULL },
  };

  run(steps, 10);
}

/* test_input_hold_apart: a key from the shell while the owner holds Enter
 * in a Readout's line neither ends the hold nor turns it into a tap: the
 * owner's Confirm held comes, by hand.  The owner's key ends what the
 * shell holds, sending nothing for it: an Enter (no Confirm, held or
 * not), and a Space left repeating.
 */

static void apart_shell_key(void)
{
  key_injected('1', false);
}

static void apart_owner_key(void)
{
  key('2', false);
}

static void apart_space(void)
{
  input_key_from(&g_input, ' ', false, true, true);
}

static void apart_owner_ends(void)
{
  g_at = count(' ');
  key('3', false);
}

static void apart_check(void)
{
  int i;

  assert_int_equal(g_keys[0], '1');
  assert_true(g_injected[0]);
  assert_int_equal(g_keys[1], UI_KEY(UI_ACT_CONFIRM_HELD));
  assert_false(g_injected[1]);
  assert_int_equal(g_keys[2], '2');
  assert_false(g_injected[2]);
  assert_int_equal(count(UI_KEY(UI_ACT_CONFIRM_HELD)), 1);
  assert_int_equal(count(UI_KEY(UI_ACT_CONFIRM)), 0);

  /* The Space pressed and repeating (from 1900) until the owner's key at
   * 2010, none after it
   */

  assert_true(g_at >= 2);
  assert_int_equal(count(' '), g_at);
  for (i = 0; i < count(' '); i++)
    {
      assert_true(marked(' ', i));
    }

  assert_int_equal(g_keys[g_nkeys - 1], '3');
  assert_false(g_injected[g_nkeys - 1]);
}

static void test_input_hold_apart(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 20, line_on },
    { 50, enter_press },                  /* Held at 550 */
    { 200, apart_shell_key },
    { 700, enter_release },
    { 800, enter_press_injected },        /* Would be held at 1300 */
    { 900, apart_owner_key },
    { 1000, enter_release_injected },
    { 1400, apart_space },                /* Repeats from 1900 */
    { 2010, apart_owner_ends },
    { 2400, apart_check },
    { 2420, NULL },
  };

  run(steps, 12);
}

/* test_input_owner_modifier_ends: the owner's Shift alone, which sends
 * nothing, ends a Space the shell left repeating, as any key of the
 * owner's does
 */

static void modifier_ends(void)
{
  g_at = count(' ');
  input_key(&g_input, KEYMAP_SHIFT, true, true);
}

static void modifier_ends_check(void)
{
  int i;

  assert_true(g_at >= 2);
  assert_int_equal(count(' '), g_at);
  assert_int_equal(g_nkeys, g_at);
  for (i = 0; i < g_nkeys; i++)
    {
      assert_true(g_injected[i]);
    }

  input_key(&g_input, KEYMAP_SHIFT, true, false);
}

static void test_input_owner_modifier_ends(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 20, line_on },                      /* Space is a character */
    { 400, apart_space },                 /* Repeats from 900 */
    { 1010, modifier_ends },
    { 1400, modifier_ends_check },
    { 1420, NULL },
  };

  run(steps, 6);
}

/* test_input_modifiers_apart: each source's Shift, Alt and Find are its
 * own.  Find left held by the shell: the owner's E types an e in a field
 * (never the primary action, Find and E), the shell's E is the primary
 * action.  The owner's Shift held: the shell's Space is the next page,
 * the owner's the page before.  Alt left held by the shell: the owner's
 * Enter is Enter, the shell's Options.
 */

static void apart_find(void)
{
  input_typing(&g_input, true);
  input_key_from(&g_input, KEYMAP_FIND, true, true, true);
  key('e', false);
  key_injected('e', false);
  input_key_from(&g_input, KEYMAP_FIND, true, false, true);
  input_typing(&g_input, false);
}

static void apart_shift(void)
{
  input_key(&g_input, KEYMAP_SHIFT, true, true);
  key_injected(' ', false);
  key(' ', false);
  input_key(&g_input, KEYMAP_SHIFT, true, false);
}

static void apart_alt(void)
{
  input_key_from(&g_input, KEYMAP_ALT, true, true, true);
  key(KEYMAP_ENTER, true);
  key_injected(KEYMAP_ENTER, true);
  input_key_from(&g_input, KEYMAP_ALT, true, false, true);
}

static void modifiers_check(void)
{
  assert_int_equal(g_nkeys, 6);
  assert_int_equal(g_keys[0], 'e');
  assert_false(g_injected[0]);
  assert_int_equal(g_keys[1], UI_KEY(UI_ACT_OPEN));
  assert_true(g_injected[1]);
  assert_int_equal(g_keys[2], UI_KEY(UI_ACT_PAGE_NEXT));
  assert_true(g_injected[2]);
  assert_int_equal(g_keys[3], UI_KEY(UI_ACT_PAGE_PREV));
  assert_false(g_injected[3]);
  assert_int_equal(g_keys[4], UI_KEY(UI_ACT_ENTER));
  assert_false(g_injected[4]);
  assert_int_equal(g_keys[5], UI_KEY(UI_ACT_OPTIONS));
  assert_true(g_injected[5]);
}

static void test_input_modifiers_apart(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 50, apart_find },
    { 100, apart_shift },
    { 150, apart_alt },
    { 200, modifiers_check },
    { 220, NULL },
  };

  run(steps, 6);
}

/* test_input_past_unicode: a code past Unicode, from the shell's virtual
 * keyboard or another, reaches no screen, in a field or not: as a
 * character it would read as one of the UI's actions
 */

static void past_unicode(void)
{
  input_typing(&g_input, true);
  key_injected(UI_KEY(UI_ACT_OPEN), false);
  key(UI_KEY(UI_ACT_OPEN), false);
  input_typing(&g_input, false);
  key_injected(UI_KEY(UI_ACT_HOME), false);
  key('w', false);
}

static void past_unicode_check(void)
{
  assert_int_equal(g_nkeys, 1);
  assert_int_equal(g_keys[0], UI_KEY(UI_ACT_UP));
}

static void test_input_past_unicode(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 50, past_unicode },
    { 100, past_unicode_check },
    { 120, NULL },
  };

  run(steps, 4);
}

/* test_input_queue_mixed: keys of both kinds queued in one tap's handler
 * keep their own marks, either way round
 */

static void mixed_shell_first(void)
{
  g_mixed = 1;
  input_touch(&g_input, 60, 60, true);
  input_touch(&g_input, 60, 60, false);
}

static void mixed_keyboard_first(void)
{
  g_mixed = 2;
  input_touch(&g_input, 60, 60, true);
  input_touch(&g_input, 60, 60, false);
}

static void queue_mixed_check(void)
{
  assert_int_equal(g_clicks, 2);
  assert_int_equal(g_nkeys, 4);
  assert_int_equal(g_keys[0], UI_KEY(UI_ACT_UP));
  assert_true(g_injected[0]);
  assert_int_equal(g_keys[1], UI_KEY(UI_ACT_DOWN));
  assert_false(g_injected[1]);
  assert_int_equal(g_keys[2], UI_KEY(UI_ACT_UP));
  assert_false(g_injected[2]);
  assert_int_equal(g_keys[3], UI_KEY(UI_ACT_DOWN));
  assert_true(g_injected[3]);
  assert_false(input_injected(&g_input));
}

static void test_input_queue_mixed(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 50, mixed_shell_first },
    { 100, mixed_keyboard_first },
    { 150, queue_mixed_check },
    { 170, NULL },
  };

  run(steps, 5);
}

/* test_input_tap_by_hand: after a key from the shell, a tap, and the
 * softkey's key its handler sends straight to the screen (no queue), are
 * not marked
 */

static void tap_after_shell(void)
{
  key_injected('w', false);
  g_softkey = true;
  input_touch(&g_input, 60, 60, true);
  input_touch(&g_input, 60, 60, false);
}

static void tap_by_hand_check(void)
{
  assert_int_equal(g_clicks, 1);
  assert_false(g_click_injected);
  assert_int_equal(g_nkeys, 2);
  assert_true(g_injected[0]);
  assert_int_equal(g_keys[1], UI_KEY(UI_ACT_SOFT_MIDDLE));
  assert_false(g_injected[1]);
}

static void test_input_tap_by_hand(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 50, tap_after_shell },
    { 100, tap_by_hand_check },
    { 120, NULL },
  };

  run(steps, 4);
}

/* test_input_by_hand: a person's own key or touch in hand: a key of the
 * keyboard's, a tap, a key sent straight to the screen while a finger is
 * on the glass (a touch held); not a key of the shell's, even with a
 * finger on the glass, nor a key sent straight with nothing in hand, nor
 * outside a key's handling with no finger down
 */

static bool g_free[4];            /* Outside a key's handling, in turn */

static void send_straight(void)
{
  uint32_t key = UI_KEY(UI_ACT_SOFT_MIDDLE);

  lv_obj_send_event(g_target, LV_EVENT_KEY, &key);
}

static void by_hand_keys(void)
{
  key('w', false);
  key_injected('s', false);
  send_straight();
  g_free[0] = input_by_hand(&g_input);
  input_touch(&g_input, 60, 60, true);
  input_touch(&g_input, 60, 60, false);
}

static void by_hand_finger(void)
{
  input_touch(&g_input, 150, 150, true);    /* Off the button, held */
  g_free[1] = input_by_hand(&g_input);
  key_injected('a', false);
  key('d', false);
  send_straight();
  input_touch(&g_input, 150, 150, false);
  g_free[2] = input_by_hand(&g_input);
  send_straight();
  g_free[3] = input_by_hand(&g_input);
}

static void by_hand_check(void)
{
  assert_int_equal(g_nkeys, 7);
  assert_int_equal(g_keys[0], UI_KEY(UI_ACT_UP));
  assert_true(g_hands[0]);
  assert_int_equal(g_keys[1], UI_KEY(UI_ACT_DOWN));
  assert_false(g_hands[1]);
  assert_int_equal(g_keys[2], UI_KEY(UI_ACT_SOFT_MIDDLE));
  assert_false(g_hands[2]);                 /* Nothing in hand */
  assert_false(g_free[0]);
  assert_int_equal(g_clicks, 1);
  assert_true(g_click_hand);
  assert_true(g_free[1]);                   /* A finger down */
  assert_int_equal(g_keys[3], UI_KEY(UI_ACT_LEFT));
  assert_false(g_hands[3]);                 /* The shell's, all the same */
  assert_int_equal(g_keys[4], UI_KEY(UI_ACT_RIGHT));
  assert_true(g_hands[4]);
  assert_int_equal(g_keys[5], UI_KEY(UI_ACT_SOFT_MIDDLE));
  assert_true(g_hands[5]);                  /* A touch held */
  assert_false(g_free[2]);
  assert_int_equal(g_keys[6], UI_KEY(UI_ACT_SOFT_MIDDLE));
  assert_false(g_hands[6]);
  assert_false(g_free[3]);
}

static void test_input_by_hand(void **state)
{
  static const struct step_s steps[] =
  {
    { 10, setup },
    { 50, by_hand_keys },
    { 100, by_hand_finger },
    { 150, by_hand_check },
    { 170, NULL },
  };

  run(steps, 5);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_input_keys),
    cmocka_unit_test(test_input_typing),
    cmocka_unit_test(test_input_hold),
    cmocka_unit_test(test_input_home),
    cmocka_unit_test(test_input_home_typing),
    cmocka_unit_test(test_input_touch),
    cmocka_unit_test(test_input_gathers),
    cmocka_unit_test(test_input_no_reader),
    cmocka_unit_test(test_input_reentrant),
    cmocka_unit_test(test_input_other_release),
    cmocka_unit_test(test_input_unattached),
    cmocka_unit_test(test_input_fingers),
    cmocka_unit_test(test_input_hold_waiting),
    cmocka_unit_test(test_input_injected_press),
    cmocka_unit_test(test_input_injected_hold),
    cmocka_unit_test(test_input_injected_owed),
    cmocka_unit_test(test_input_hold_mixed_release),
    cmocka_unit_test(test_input_hold_apart),
    cmocka_unit_test(test_input_owner_modifier_ends),
    cmocka_unit_test(test_input_modifiers_apart),
    cmocka_unit_test(test_input_past_unicode),
    cmocka_unit_test(test_input_by_hand),
    cmocka_unit_test(test_input_queue_mixed),
    cmocka_unit_test(test_input_tap_by_hand),
  };

  return cmocka_run_group_tests_name("ui_input", tests, NULL, NULL);
}
