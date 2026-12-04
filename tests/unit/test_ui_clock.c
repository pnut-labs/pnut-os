/****************************************************************************
 * pnut-os/tests/unit/test_ui_clock.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Clock app's screens as the system UI draws them: each built by the
 * app's own code (clockapp_build_*) from made-up alarms, sent by a fake
 * app, drawn, and kept as tests/screens/clock-*.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include "apptpl.h"
#include "clockapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CLOCK  "org.pnut.clock"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_templates[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_EMPTY,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_FORM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CHOICE,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_TIME,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_NUMBER
};

/* The app's state its screens are built from, made up for each test */

static FAR struct clockapp_s *g_d;

/* The options open as the system UI drew them: how many, their letters
 * ('\0': drawn without one); the app's events before a letter chose
 */

static int g_noptions;
static char g_letters[APP_OPTIONS];
static int g_from;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int64_t clock_now_ms(FAR void *arg)
{
  return (int64_t)FAKE_NOW * 1000;
}

static void connect_app(void)
{
  app_connect(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, NULL, 32);
}

static void send(void)
{
  app_send_show(&g_app, &g_d->show);
}

static void add_alarm(uint32_t id, unsigned int minute, uint8_t days,
                      bool on, FAR const char *label, int64_t next)
{
  FAR struct clockapp_alarm_s *a = &g_d->list[g_d->nlist++];

  memset(a, 0, sizeof(*a));
  a->id = id;
  a->minute = minute;
  a->days = days;
  a->on = on;
  a->snooze = 10;
  a->next = next;
  strcpy(a->label, label);
}

/* CL1's alarms, by their time: 04:45 tomorrow only, 06:30 Monday to
 * Friday, 08:00 at the weekend, off
 */

static void cl1(void)
{
  add_alarm(3, 4 * 60 + 45, 0, true, "Mountains", FAKE_NOW + 16 * 3600);
  add_alarm(1, 6 * 60 + 30, 0x1f, true, "Work", FAKE_NOW + 18 * 3600);
  add_alarm(2, 8 * 60, 0x60, false, "", 0);
}

/* The steps */

static void show_alarms(void)
{
  cl1();
  g_d->focus = 1;
  clockapp_build_alarms(g_d);
  send();
}

static void show_none(void)
{
  clockapp_build_alarms(g_d);
  send();
}

static void show_edit(void)
{
  memset(&g_d->edit, 0, sizeof(g_d->edit));
  g_d->edit.a = g_d->list[1];
  g_d->edit.row = CLOCKAPP_ROW_TIME;
  clockapp_build_edit(g_d);
  send();
}

static void show_new(void)
{
  memset(&g_d->edit, 0, sizeof(g_d->edit));
  g_d->edit.isnew = true;
  g_d->edit.a.on = true;
  g_d->edit.a.minute = 7 * 60;
  g_d->edit.a.snooze = CLOCKAPP_SNOOZE_NEW;
  clockapp_build_time(g_d, g_d->edit.a.minute);
  send();
}

static void show_repeat(void)
{
  clockapp_build_repeat(g_d);
  send();
}

static void show_snooze(void)
{
  clockapp_build_snooze(g_d);
  send();
}

static void show_sound(void)
{
  clockapp_build_sound(g_d);
  send();
}

static void ask_delete(void)
{
  clockapp_build_confirm(g_d, "Delete the 06:30 alarm?",
                         "Mon\xe2\x80\x93" "Fri \xc2\xb7 Work", "Delete");
  send();
}

static void ask_discard(void)
{
  clockapp_build_confirm(g_d, "Discard your changes?", "", "Discard");
  send();
}

/* The stopwatch: idle; running 12 minutes, two laps; stopped */

static void show_watch_idle(void)
{
  memset(&g_d->watch, 0, sizeof(g_d->watch));
  clockapp_build_watch(g_d);
  send();
}

static void show_watch_running(void)
{
  memset(&g_d->watch, 0, sizeof(g_d->watch));
  g_d->watch.running = true;
  g_d->watch.start = (int64_t)FAKE_NOW * 1000 - (12 * 60 + 5) * 1000;
  g_d->watch.nlaps = 2;
  g_d->watch.laps[0] = 311900;
  g_d->watch.laps[1] = 311900 + 418400;
  clockapp_build_watch(g_d);
  send();
}

static void show_watch_stopped(void)
{
  g_d->watch.base = clockapp_watch_total(&g_d->watch,
                                         (int64_t)FAKE_NOW * 1000);
  g_d->watch.running = false;
  g_d->watch.start = 0;
  clockapp_build_watch(g_d);
  send();
}

/* The timers (CL4): Tea running, to 14:11; Pasta, 9 min, and Laundry,
 * 1 h 20 min, saved; or Tea paused, Pasta ringing
 */

static void add_timer(int slot, FAR const char *label, unsigned int minutes,
                      uint8_t state)
{
  FAR struct clockapp_timer_s *t = &g_d->timers[slot];

  memset(t, 0, sizeof(*t));
  t->used = true;
  t->minutes = minutes;
  t->state = state;
  strcpy(t->label, label);
  if (state == CLOCKAPP_TIMER_RUNNING || state == CLOCKAPP_TIMER_RINGING)
    {
      t->start = FAKE_NOW;
      t->end = FAKE_NOW + minutes * 60;
    }
  else if (state == CLOCKAPP_TIMER_PAUSED)
    {
      t->left = 170;
    }
}

static void show_timers(void)
{
  add_timer(0, "Pasta", 9, CLOCKAPP_TIMER_IDLE);
  add_timer(1, "Laundry", 80, CLOCKAPP_TIMER_IDLE);
  add_timer(2, "Tea", 4, CLOCKAPP_TIMER_RUNNING);
  g_d->tfocus = CLOCKAPP_TIMER_FIRST + 2;
  clockapp_build_timers(g_d);
  send();
}

static void show_timer_states(void)
{
  add_timer(0, "Pasta", 9, CLOCKAPP_TIMER_RINGING);
  add_timer(1, "", 80, CLOCKAPP_TIMER_IDLE);
  add_timer(2, "Tea", 4, CLOCKAPP_TIMER_PAUSED);
  g_d->tfocus = CLOCKAPP_TIMER_FIRST + 2;
  clockapp_build_timers(g_d);
  send();
}

static void show_timer_edit(void)
{
  memset(&g_d->tedit, 0, sizeof(g_d->tedit));
  g_d->tedit.slot = 0;
  g_d->tedit.minutes = 9;
  g_d->tedit.row = CLOCKAPP_ROW_MINUTES;
  strcpy(g_d->tedit.label, "Pasta");
  clockapp_build_timer(g_d);
  send();
}

static void show_timer_new(void)
{
  g_d->screen = CLOCKAPP_TIMER_SCR;
  clockapp_build_minutes(g_d, CLOCKAPP_TIMER_NEW);
  send();
}

static void ask_timer_delete(void)
{
  clockapp_build_confirm(g_d, "Delete the \xe2\x80\x9cPasta\xe2\x80\x9d "
                         "timer?", "Its minutes and label go from this "
                         "phone.", "Delete");
  send();
}

static void options(void)
{
  key(KEYMAP_F1, true);
}

/* The options open on the app's screen: kept as drawn, the app's events
 * counted from here
 */

static void look_options(void)
{
  FAR struct screen_s *s = ui_top(&g_ui);
  FAR struct app_scr_s *st = s->state;

  g_noptions = -1;
  if (ui_options_open(&g_ui) && strcmp(s->cls->name, "app") == 0)
    {
      g_noptions = st->noptions;
      memcpy(g_letters, st->letters, sizeof(g_letters));
    }

  g_from = g_app.nevents;
}

/* An option's letter, pressed while the options are open */

static void letter_v(void)
{
  key('v', false);
}

static void letter_p(void)
{
  key('p', false);
}

/* The header's view menu, open: its second view focused and chosen */

static void down(void)
{
  key('s', false);
}

static void up(void)
{
  key('w', false);
}

static void enter(void)
{
  key(KEYMAP_ENTER, true);
}

static void img_alarms(void)
{
  save("clock-alarms");
}

static void img_options(void)
{
  save("clock-alarms-options");
}

static void img_none(void)
{
  save("clock-alarms-none");
}

static void img_edit(void)
{
  save("clock-alarm");
}

static void img_edit_options(void)
{
  save("clock-alarm-options");
}

static void img_time(void)
{
  save("clock-alarm-time");
}

static void img_repeat(void)
{
  save("clock-repeat");
}

static void img_snooze(void)
{
  save("clock-snooze");
}

static void img_sound(void)
{
  save("clock-sound");
}

static void img_delete(void)
{
  save("clock-delete");
}

static void img_discard(void)
{
  save("clock-discard");
}

static void img_watch_idle(void)
{
  save("clock-watch");
}

static void img_watch_running(void)
{
  save("clock-watch-running");
}

static void img_watch_options(void)
{
  save("clock-watch-options");
}

static void img_watch_stopped(void)
{
  save("clock-watch-stopped");
}

static void img_views(void)
{
  save("clock-views");
}

static void img_timers(void)
{
  save("clock-timer");
}

static void img_timers_options(void)
{
  save("clock-timer-options");
}

static void img_timer_states(void)
{
  save("clock-timer-states");
}

static void img_timer_edit(void)
{
  save("clock-timer-edit");
}

static void img_timer_new(void)
{
  save("clock-timer-new");
}

static void img_timer_delete(void)
{
  save("clock-timer-delete");
}

static void letter_c(void)
{
  key('c', false);
}

/* Each option drawn with the letter the app gave, none of them a
 * steering one (W A S D Q E) that the system UI leaves off; the letter
 * pressed chose the option named
 */

static void assert_letters(FAR const char *letters, uint32_t option)
{
  FAR const pnut_ui_input_t *in;
  int i;

  assert_int_equal(g_noptions, strlen(letters));
  for (i = 0; i < g_noptions; i++)
    {
      assert_int_equal(g_letters[i], letters[i]);
    }

  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, &in), 1);
  assert_int_equal(in->option, option);
}

/* The app's options drawn with their letters, none of them V, which the
 * view menu's own, Options › View, took: no option of the app's chosen,
 * the view named chosen in the menu
 */

static void assert_view_letters(FAR const char *letters, uint32_t view)
{
  FAR const pnut_ui_input_t *in;
  int i;

  assert_int_equal(g_noptions, strlen(letters));
  for (i = 0; i < g_noptions; i++)
    {
      assert_int_equal(g_letters[i], letters[i]);
    }

  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, &in), 0);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_VIEW_CHOSEN, &in), 1);
  assert_int_equal(in->view, view);
}

static int setup(void **state)
{
  fake_setup(state);
  strcpy(g_named, CLOCK);
  g_manifest_name = "Clock";
  write_manifest(CLOCK, "clock",
                 sizeof(g_templates) / sizeof(g_templates[0]), g_templates);
  g_d = calloc(1, sizeof(*g_d));
  assert_non_null(g_d);
  clockapp_init(g_d);
  g_d->now = clock_now_ms;
  assert_int_equal(pnut_tz_parse(FAKE_RULE, &g_d->tz), 0);
  return 0;
}

static int teardown(void **state)
{
  free(g_d);
  return fake_teardown(state);
}

/****************************************************************************
 * Name: test_clock_alarms
 *
 * Description:
 *   Alarms (CL1): each alarm's time, repeat and label, On or Off; Add an
 *   alarm last; the title marked ▾ for the header's views (U-V); Options:
 *   Turn on/off (O), Delete alarm (X), each with its letter, then the
 *   system UI's View (V), which opens the views' menu (Cat-List-View):
 *   Stopwatch chosen in it.  None: Add alone.
 ****************************************************************************/

static void test_clock_alarms(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_alarms },
    { 900, img_alarms },
    { 950, options },
    { 1900, img_options },
    { 1910, look_options },
    { 1950, letter_v },
    { 2900, img_views },
    { 2950, down },
    { 3000, up },
    { 3050, down },
    { 3060, down },
    { 3100, enter },
    { 3300, NULL },
  };

  run(steps, 15);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_view_letters("ox", CLOCKAPP_WATCH_SCR);
}

static void test_clock_none(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_none },
    { 900, img_none },
    { 950, NULL },
  };

  run(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_clock_edit
 *
 * Description:
 *   An alarm (CL2): Time, Repeat, Sound, Snooze, Label; Options › Save
 *   (V), Delete alarm (X), V choosing Save; Delete's and Discard's
 *   Confirms over it.
 ****************************************************************************/

static void test_clock_edit(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_alarms },
    { 300, show_edit },
    { 900, img_edit },
    { 950, options },
    { 1900, img_edit_options },
    { 1910, look_options },
    { 1950, letter_v },
    { 2000, ask_delete },
    { 2900, img_delete },
    { 2950, show_edit },
    { 3000, ask_discard },
    { 3900, img_discard },
    { 3950, NULL },
  };

  run(steps, 15);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_letters("vx", CLOCKAPP_OPT_SAVE);
}

/****************************************************************************
 * Name: test_clock_sheets
 *
 * Description:
 *   Add an alarm's time (Cat-Time, 07:00); Repeat (Monday to Sunday, the
 *   weekdays on); Snooze's and Sound's Choices.
 ****************************************************************************/

static void test_clock_sheets(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_alarms },
    { 300, show_new },
    { 900, img_time },
    { 950, show_edit },
    { 1000, show_repeat },
    { 1900, img_repeat },
    { 1950, show_edit },
    { 2000, show_snooze },
    { 2900, img_snooze },
    { 2950, show_sound },
    { 3900, img_sound },
    { 3950, NULL },
  };

  run(steps, 14);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_clock_watch
 *
 * Description:
 *   The stopwatch (CL5, as clock.md has it): idle "0:00.0", middle Start;
 *   running: minutes, since when, the laps newest first, middle Lap,
 *   Options › Stop (P) and the system UI's View, P choosing Stop;
 *   stopped: the exact total, middle Resume.
 ****************************************************************************/

static void test_clock_watch(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_watch_idle },
    { 900, img_watch_idle },
    { 950, show_watch_running },
    { 1900, img_watch_running },
    { 1950, options },
    { 2900, img_watch_options },
    { 2910, look_options },
    { 2950, letter_p },
    { 3000, show_watch_stopped },
    { 3900, img_watch_stopped },
    { 3950, NULL },
  };

  run(steps, 13);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_letters("p", CLOCKAPP_OPT_STOP);
}

/****************************************************************************
 * Name: test_clock_timers
 *
 * Description:
 *   The timers (CL4 on the List): Tea running first, bold, when it ends
 *   and about how long is left; Pasta and Laundry not started, so the
 *   middle Go/Stop, true of each; New timer last; Options › Cancel
 *   timer (C), Delete timer (X), View.  Pasta ringing, Tea paused, a
 *   timer with no label named by its length; New timer's Number sheet; a
 *   timer's Form; Delete's Confirm.
 ****************************************************************************/

static void test_clock_timers(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_timers },
    { 900, img_timers },
    { 950, options },
    { 1900, img_timers_options },
    { 1910, look_options },
    { 1950, letter_c },
    { 2000, show_timer_states },
    { 2900, img_timer_states },
    { 2950, show_timer_new },
    { 3900, img_timer_new },
    { 3950, show_timer_edit },
    { 4900, img_timer_edit },
    { 4950, ask_timer_delete },
    { 5900, img_timer_delete },
    { 5950, NULL },
  };

  run(steps, 17);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_letters("cx", CLOCKAPP_OPT_CANCEL);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_clock_alarms, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_none, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_edit, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_sheets, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_watch, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_timers, setup, teardown),
  };

  return cmocka_run_group_tests_name("ui_clock", tests, NULL, NULL);
}
