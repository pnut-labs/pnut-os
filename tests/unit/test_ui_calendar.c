/****************************************************************************
 * pnut-os/tests/unit/test_ui_calendar.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Calendar app's screens as the system UI draws them: each built by
 * the app's own code (calapp_build_*) from made-up events, sent by a fake
 * app, drawn, and kept as tests/screens/calendar-*.  The day is Tue 22
 * Sep 2026, 14:07 in Warsaw, as on the canvas's Cal boards.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include "calapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CALENDAR  "org.pnut.calendar"

/* 2026-09-22 00:00 in Warsaw (summer time), and an instant that day */

#define SEP22     1790028000
#define AT(day, h, m) ((int64_t)SEP22 + ((day) - 22) * 86400 + \
                       (h) * 3600 + (m) * 60)

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* As its manifest lists them */

static const int g_templates[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_DETAIL,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_EMPTY,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_FORM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CHOICE,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_DATE,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_TIME,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_MONTH
};

/* The app's state its screens are built from, made up for each test */

static FAR struct calapp_s *g_d;
static char g_events[96];

/****************************************************************************
 * Private Functions
 ****************************************************************************/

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

static void options(void)
{
  key(KEYMAP_F1, true);
}

/* The made-up events (Cal-Day): Standup on weekdays, a birthday all day,
 * lunch and climbing today; their ids 1 to 4
 */

static void add(FAR pnut_calendar_event_t *ev)
{
  assert_int_equal(calstore_save(&g_d->store, ev, &g_d->tz), 0);
}

static void four_events(void)
{
  pnut_calendar_event_t ev;

  if (calstore_count(&g_d->store) > 0)
    {
      return;                     /* Made already */
    }

  memset(&ev, 0, sizeof(ev));
  strcpy(ev.title, "Standup");
  strcpy(ev.place, "Room 2");
  strcpy(ev.zone, "Europe/Warsaw");
  ev.start = AT(14, 15, 0);
  ev.end   = AT(14, 15, 30);
  ev.repeat = PNUT_CALENDAR_EVENT_REPEAT_WEEKDAYS;
  ev.has_reminder = true;
  ev.reminder = -600;
  add(&ev);

  memset(&ev, 0, sizeof(ev));
  strcpy(ev.title, "Ada's birthday");
  ev.all_day = true;
  ev.start_date = 20260922;
  ev.end_date = 20260923;
  ev.repeat = PNUT_CALENDAR_EVENT_REPEAT_YEARLY;
  ev.has_reminder = true;
  ev.reminder = 9 * 3600;
  add(&ev);

  memset(&ev, 0, sizeof(ev));
  strcpy(ev.title, "Lunch with Ada");
  strcpy(ev.place, "Bistro Example");
  strcpy(ev.zone, "Europe/Warsaw");
  ev.start = AT(22, 12, 30);
  ev.end   = AT(22, 13, 30);
  add(&ev);

  memset(&ev, 0, sizeof(ev));
  strcpy(ev.title, "Climbing");
  strcpy(ev.place, "Wall on Example Street");
  strcpy(ev.zone, "Europe/Warsaw");
  ev.start = AT(22, 18, 30);
  ev.end   = AT(22, 20, 0);
  ev.has_reminder = true;
  ev.reminder = -3600;
  add(&ev);
}

/* Standup's occurrence today, as Day opens it */

static void standup_today(void)
{
  assert_true(calapp_occurrence(g_d, 1, 20260922, &g_d->occ));
}

/* The steps */

static void show_day(void)
{
  four_events();
  g_d->day = 20260922;
  calapp_build_day(g_d);
  send();
}

static void show_day_empty(void)
{
  g_d->day = 20260926;
  calapp_build_day(g_d);
  send();
}

static void show_event(void)
{
  four_events();
  g_d->day = 20260922;
  standup_today();
  calapp_build_event(g_d);
  send();
}

/* Lunch, which does not repeat: Delete asks plainly */

static void show_lunch(void)
{
  four_events();
  g_d->day = 20260922;
  assert_true(calapp_occurrence(g_d, 3, 20260922, &g_d->occ));
  calapp_build_event(g_d);
  send();
}

static void ask_delete(void)
{
  calapp_build_confirm(g_d, CALAPP_ASK_DELETE, "Delete this event?",
                       "\xe2\x80\x9cLunch with Ada\xe2\x80\x9d is removed "
                       "from this phone.", "Delete");
  send();
}

static void ask_which_delete(void)
{
  calapp_build_choice(g_d, CALAPP_ASK_WHICH_DEL);
  send();
}

/* New event (C6): 18:30-20:00 today, every Tuesday, an hour before */

static void show_new(void)
{
  memset(&g_d->edit, 0, sizeof(g_d->edit));
  g_d->edit.start = AT(22, 18, 30);
  g_d->edit.end   = AT(22, 20, 0);
  g_d->edit.repeat = PNUT_CALENDAR_EVENT_REPEAT_WEEKLY;
  g_d->edit.has_reminder = true;
  g_d->edit.reminder = -3600;
  g_d->editing = 0;
  g_d->edit_row = CALAPP_ROW_STARTS;
  calapp_build_edit(g_d);
  send();
}

/* New all-day event (C15): Sat 26 and Sun 27 Sep, the day before */

static void show_new_all_day(void)
{
  memset(&g_d->edit, 0, sizeof(g_d->edit));
  g_d->edit.all_day = true;
  g_d->edit.start_date = 20260926;
  g_d->edit.end_date = 20260928;
  g_d->edit.has_reminder = true;
  g_d->edit.reminder = -6 * 3600;
  g_d->editing = 0;
  g_d->edit_row = CALAPP_ROW_ALL_DAY;
  calapp_build_edit(g_d);
  send();
}

/* Edit event: Standup today, from its Event */

static void show_edit(void)
{
  four_events();
  g_d->day = 20260922;
  standup_today();
  g_d->edit = *calstore_find(&g_d->store, 1);
  g_d->edit.start = g_d->occ.start;
  g_d->edit.end   = g_d->occ.end;
  g_d->editing = 1;
  g_d->edit_repeats = true;
  g_d->edit_row = 0;
  calapp_build_edit(g_d);
  send();
}

static void ask_repeat(void)
{
  calapp_build_choice(g_d, CALAPP_ASK_REPEAT);
  send();
}

static void ask_remind(void)
{
  calapp_build_choice(g_d, CALAPP_ASK_REMIND);
  send();
}

static void ask_date(void)
{
  calapp_build_date(g_d, CALAPP_ASK_START_DATE, "Starts", 20260922);
  send();
}

static void ask_time(void)
{
  calapp_build_time(g_d, CALAPP_ASK_START_TIME, "Starts", 18 * 60 + 30);
  send();
}

static void ask_which_save(void)
{
  calapp_build_choice(g_d, CALAPP_ASK_WHICH_SAVE);
  send();
}

static void ask_discard(void)
{
  calapp_build_confirm(g_d, CALAPP_ASK_DISCARD, "Discard your changes?",
                       "", "Discard");
  send();
}

static void ask_full(void)
{
  calapp_build_confirm(g_d, CALAPP_ASK_FAILED, "The calendar is full",
                       "It holds 300 events. Delete some to make room.",
                       "OK");
  send();
}

/* The reminder (C9): Standup's, 10 minutes before it */

static void show_reminder(void)
{
  four_events();
  memset(&g_d->remind, 0, sizeof(g_d->remind));
  g_d->remind.event = 1;
  g_d->remind.date  = 20260922;
  g_d->remind.flags = CALALERT_USED;
  g_d->remind.at    = AT(22, 14, 50);
  g_d->remind.start = AT(22, 15, 0);
  calapp_build_remind(g_d, AT(22, 14, 50));
  send();
}

/* The Month (C3), on Thu 24 Sep as Cal-Month draws it: Ada away all day
 * from the 23rd to the 25th, and meeting Ada at the station at 18:00
 */

static void show_month(void)
{
  pnut_calendar_event_t ev;

  four_events();
  memset(&ev, 0, sizeof(ev));
  strcpy(ev.title, "Ada away");
  ev.all_day = true;
  ev.start_date = 20260923;
  ev.end_date = 20260926;
  add(&ev);

  memset(&ev, 0, sizeof(ev));
  strcpy(ev.title, "Meet Ada");
  strcpy(ev.place, "The station");
  strcpy(ev.zone, "Europe/Warsaw");
  ev.start = AT(24, 18, 0);
  ev.end   = AT(24, 19, 0);
  add(&ev);

  g_d->day = 20260924;
  calapp_build_month(g_d);
  send();
}

/* The title tapped: the views' menu (Cat-List-View) */

static void tap_title(void)
{
  tap(60, 3 + 13 + 13);
}

static void img(FAR const char *name)
{
  save(name);
}

static void img_month(void)
{
  img("calendar-month");
}

static void img_month_options(void)
{
  img("calendar-month-options");
}

static void img_views(void)
{
  img("calendar-views");
}

static void img_day(void)
{
  img("calendar-day");
}

static void img_day_options(void)
{
  img("calendar-day-options");
}

static void img_day_empty(void)
{
  img("calendar-day-empty");
}

static void img_event(void)
{
  img("calendar-event");
}

static void img_event_options(void)
{
  img("calendar-event-options");
}

static void img_delete(void)
{
  img("calendar-delete");
}

static void img_which_delete(void)
{
  img("calendar-which-delete");
}

static void img_new(void)
{
  img("calendar-new");
}

static void img_new_options(void)
{
  img("calendar-new-options");
}

static void img_new_all_day(void)
{
  img("calendar-new-all-day");
}

static void img_edit(void)
{
  img("calendar-edit");
}

static void img_repeat(void)
{
  img("calendar-repeat");
}

static void img_remind(void)
{
  img("calendar-reminder-choice");
}

static void img_remind_all_day(void)
{
  img("calendar-reminder-choice-all-day");
}

static void img_date(void)
{
  img("calendar-date");
}

static void img_time(void)
{
  img("calendar-time");
}

static void img_which_save(void)
{
  img("calendar-which-save");
}

static void img_discard(void)
{
  img("calendar-discard");
}

static void img_full(void)
{
  img("calendar-full");
}

static void img_reminder(void)
{
  img("calendar-reminder");
}

static void img_reminder_options(void)
{
  img("calendar-reminder-options");
}

static int setup(void **state)
{
  fake_setup(state);
  strcpy(g_named, CALENDAR);
  g_manifest_name = "Calendar";
  write_manifest(CALENDAR, "calendar",
                 sizeof(g_templates) / sizeof(g_templates[0]),
                 g_templates);
  g_now = FAKE_NOW;
  g_d = calloc(1, sizeof(*g_d));
  assert_non_null(g_d);
  calapp_init(g_d);
  g_d->now = fake_now;
  assert_int_equal(pnut_tz_parse(FAKE_RULE, &g_d->tz), 0);
  strcpy(g_d->zone, "Europe/Warsaw");
  snprintf(g_events, sizeof(g_events), "%s/events", g_dir);
  assert_int_equal(calstore_init(&g_d->store, g_events), 0);
  assert_int_equal(calstore_load(&g_d->store), 0);
  g_d->loaded = true;
  return 0;
}

static int teardown(void **state)
{
  calstore_free(&g_d->store);
  free(g_d);
  return fake_teardown(state);
}

/****************************************************************************
 * Name: test_calendar_day
 *
 * Description:
 *   A day (C1): the birthday all day first, then lunch, standup (the next
 *   to start, bold) and climbing; Options; a day with nothing: Empty.
 *
 ****************************************************************************/

static void test_calendar_day(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_day },
    { 900, img_day },
    { 950, options },
    { 1900, img_day_options },
    { 1950, options },
    { 2000, show_day_empty },
    { 2900, img_day_empty },
    { 2950, NULL },
  };

  run(steps, 10);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_calendar_event
 *
 * Description:
 *   An event (C4), its Options; Delete asks first; a repeating one asks
 *   which ones (C14).
 *
 ****************************************************************************/

static void test_calendar_event(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_event },
    { 900, img_event },
    { 950, options },
    { 1900, img_event_options },
    { 1950, options },
    { 2000, show_lunch },
    { 2100, ask_delete },
    { 2900, img_delete },
    { 3000, show_event },
    { 3100, ask_which_delete },
    { 3900, img_which_delete },
    { 3950, NULL },
  };

  g_now = AT(22, 14, 7);
  run(steps, 14);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_calendar_form
 *
 * Description:
 *   New event (C6) and its Options, Save first; all day (C15); Edit
 *   event; the Repeat, Reminder, Date and Time sheets; which ones to
 *   change; Discard's Confirm; the calendar full.
 *
 ****************************************************************************/

static void test_calendar_form(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_new },
    { 900, img_new },
    { 950, options },
    { 1900, img_new_options },
    { 1950, options },
    { 2000, ask_repeat },
    { 2900, img_repeat },
    { 3000, show_new },
    { 3100, ask_remind },
    { 3900, img_remind },
    { 4000, show_new },
    { 4100, ask_date },
    { 4900, img_date },
    { 5000, show_new },
    { 5100, ask_time },
    { 5900, img_time },
    { 6000, show_new },
    { 6100, ask_discard },
    { 6900, img_discard },
    { 7000, show_new },
    { 7100, ask_full },
    { 7900, img_full },
    { 7950, NULL },
  };

  run(steps, 25);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

static void test_calendar_form_all_day(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_new_all_day },
    { 900, img_new_all_day },
    { 1000, ask_remind },
    { 1900, img_remind_all_day },
    { 2000, show_edit },
    { 2900, img_edit },
    { 3000, ask_which_save },
    { 3900, img_which_save },
    { 3950, NULL },
  };

  run(steps, 11);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_calendar_reminder
 *
 * Description:
 *   A reminder (C9): "In 10 minutes", Standup, its time and room; the
 *   middle Open; Options Snooze 10 min and Dismiss.
 *
 ****************************************************************************/

static void test_calendar_reminder(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_reminder },
    { 900, img_reminder },
    { 950, options },
    { 1900, img_reminder_options },
    { 1950, NULL },
  };

  g_now = AT(22, 14, 50);
  run(steps, 7);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_calendar_month
 *
 * Description:
 *   The Month (C3): September, its year at the right, the title marked
 *   for the header's views; under the days the dots of timed events and
 *   the bars of all-day and multi-day ones; Thu 24 Sep focused, its
 *   events under the grid, those that do not fit counted; the middle
 *   Day; Options Today, Go to date, New event, View; the views' menu,
 *   Day and Month, from a tap on the title.
 *
 ****************************************************************************/

static void test_calendar_month(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_month },
    { 900, img_month },
    { 950, options },
    { 1900, img_month_options },
    { 1950, options },
    { 2000, tap_title },
    { 2900, img_views },
    { 2950, NULL },
  };

  run(steps, 10);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_calendar_day, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calendar_event, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calendar_form, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calendar_form_all_day, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_calendar_reminder, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_calendar_month, setup, teardown),
  };

  return cmocka_run_group_tests_name("ui_calendar", tests, NULL, NULL);
}
