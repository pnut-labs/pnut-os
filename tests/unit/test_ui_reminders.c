/****************************************************************************
 * pnut-os/tests/unit/test_ui_reminders.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Reminders app's screens as the system UI draws them: each built by
 * the app's own code (remapp_build_*) from made-up reminders, sent by a
 * fake app, drawn, and kept as tests/screens/reminders-*.  The day is Tue
 * 22 Sep 2026, 14:07 in Warsaw, as on the canvas's Rem boards.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include "remapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define REMINDERS  "org.pnut.reminders"
#define SEP22      1790028000     /* 2026-09-22 00:00 in Warsaw */

#define SHOPPING   2
#define WORK       3
#define HOME       4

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
  PNUT_UI_TEMPLATE_UI_TEMPLATE_TIME
};

/* The app's state its screens are built from, made up for each test */

static FAR struct remapp_s *g_d;
static char g_path[96];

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

static void down(void)
{
  key('s', false);
}

static void add(FAR const char *title, uint32_t list, uint32_t date,
                int minute, uint32_t priority)
{
  pnut_reminder_t r;

  memset(&r, 0, sizeof(r));
  strcpy(r.title, title);
  r.list = list;
  r.due_date = date;
  r.has_due_time = minute >= 0;
  r.due_time = minute >= 0 ? minute : 0;
  r.priority = priority;
  assert_int_equal(remstore_save(&g_d->store, &r), 0);
}

/* Rem-Today's reminders: ids 1 to 9 */

static void made_up(void)
{
  pnut_reminder_t r;
  uint32_t id;

  if (remstore_count(&g_d->store) > 0)
    {
      return;
    }

  assert_int_equal(remlists_add(&g_d->lists, "Shopping", &id), 0);
  assert_int_equal(remlists_add(&g_d->lists, "Work", &id), 0);
  assert_int_equal(remlists_add(&g_d->lists, "Home", &id), 0);
  add("Pay electricity bill", HOME, 20260921, -1, 1);
  add("Send Q3 figures to Ada", WORK, 20260922, 16 * 60, 0);
  add("Buy milk, bread", SHOPPING, 20260922, -1, 0);
  add("Water the plants", HOME, 20260922, -1, 0);
  r = *remstore_find(&g_d->store, 4);
  r.repeat = PNUT_REMINDER_REPEAT_DAILY;
  r.interval = 3;
  assert_int_equal(remstore_save(&g_d->store, &r), 0);
  add("Book train to Example", WORK, 20260923, 18 * 60, 0);
  add("Return library books", HOME, 20260921, -1, 0);
  assert_int_equal(remstore_done(&g_d->store, 6, SEP22 - 3600, 20260921),
                   0);
  add("Call the dentist", HOME, 20260922, -1, 0);
  assert_int_equal(remstore_done(&g_d->store, 7, FAKE_NOW - 120,
                                 20260922), 0);
  add("Renew car insurance", HOME, 0, -1, 9);
  add("Reply to Ada Example", WORK, 20260924, 9 * 60, 0);
}

/* The steps */

static void show_lists(void)
{
  made_up();
  g_d->screen = REMAPP_LISTS;
  g_d->focus = REMAPP_ROW_TODAY;
  remapp_build_lists(g_d);
  send();
}

static void show_today(void)
{
  made_up();
  g_d->screen = REMAPP_VIEW;
  g_d->what = REMAPP_TODAY;
  g_d->list = 0;
  g_d->focus = 2;
  remapp_build_view(g_d, true);
  send();
}

/* Today with milk and bread ticked just now */

static void show_today_ticked(void)
{
  show_today();
  assert_int_equal(remstore_done(&g_d->store, 3, FAKE_NOW, 20260922), 0);
  g_d->rows[2].tick = REMAPP_TICK_DONE;
  g_d->done_today = 2;
  remapp_build_view(g_d, false);
  send();
}

static void show_scheduled(void)
{
  made_up();
  g_d->screen = REMAPP_VIEW;
  g_d->what = REMAPP_SCHEDULED;
  g_d->focus = 0;
  remapp_build_view(g_d, true);
  send();
}

static void show_home(void)
{
  made_up();
  g_d->screen = REMAPP_VIEW;
  g_d->what = REMAPP_LIST;
  g_d->list = HOME;
  g_d->focus = 0;
  remapp_build_view(g_d, true);
  send();
}

static void show_inbox(void)
{
  made_up();
  g_d->screen = REMAPP_VIEW;
  g_d->what = REMAPP_LIST;
  g_d->list = REMLISTS_INBOX;
  remapp_build_view(g_d, true);
  send();
}

static void show_done(void)
{
  made_up();
  g_d->screen = REMAPP_DONE;
  g_d->done_list = 0;
  remapp_build_done(g_d, true);
  send();
}

/* The form (R3): milk and bread */

static void show_edit(void)
{
  made_up();
  g_d->screen = REMAPP_EDIT;
  g_d->edit = *remstore_find(&g_d->store, 3);
  g_d->orig = g_d->edit;
  remapp_build_edit(g_d);
  send();
}

/* Quick add (R5): "Call Mama tomorrow 18:00 !", read */

static void show_add(void)
{
  made_up();
  g_d->screen = REMAPP_ADD;
  memset(&g_d->edit, 0, sizeof(g_d->edit));
  g_d->edit.list = REMLISTS_INBOX;
  strcpy(g_d->line, "Call Mama tomorrow 18:00 !");
  strcpy(g_d->edit.title, "Call Mama");
  g_d->edit.due_date = 20260923;
  g_d->edit.has_due_time = true;
  g_d->edit.due_time = 18 * 60;
  g_d->edit.priority = REMSTORE_HIGH;
  g_d->read = 0x07;
  remapp_build_add(g_d);
  send();
}

static void show_name(void)
{
  made_up();
  g_d->screen = REMAPP_NAME;
  g_d->naming = 0;
  strcpy(g_d->name, "Garden");
  remapp_build_name(g_d);
  send();
}

/* Due now (R6): the Q3 figures at 16:00 */

static void show_due(void)
{
  made_up();
  g_d->screen = REMAPP_DUE;
  g_d->due = 2;
  remapp_build_due(g_d);
  send();
}

/* The reminders not read (a flash error) */

static void show_unread(void)
{
  g_d->screen = REMAPP_UNREAD;
  g_d->unread = true;
  remapp_build_unread(g_d);
  send();
}

static void ask_repeat(void)
{
  g_d->screen = REMAPP_EDIT;
  remapp_build_choice(g_d, REMAPP_ASK_REPEAT);
  send();
}

static void ask_kind(void)
{
  g_d->screen = REMAPP_EDIT;
  remapp_build_choice(g_d, REMAPP_ASK_TIME_KIND);
  send();
}

static void ask_priority(void)
{
  g_d->screen = REMAPP_EDIT;
  remapp_build_choice(g_d, REMAPP_ASK_PRIORITY);
  send();
}

static void ask_list(void)
{
  g_d->screen = REMAPP_EDIT;
  remapp_build_choice(g_d, REMAPP_ASK_LIST);
  send();
}

static void ask_date(void)
{
  remapp_build_date(g_d, 20260922);
  send();
}

static void ask_delete_list(void)
{
  remapp_build_confirm(g_d, REMAPP_ASK_DELETE_LIST,
                       "Delete Home and its 5 reminders?",
                       "They are removed from this phone.", "Delete");
  send();
}

static void ask_clear(void)
{
  remapp_build_confirm(g_d, REMAPP_ASK_CLEAR, "Delete all done?",
                       "2 done reminders are removed from this phone.",
                       "Delete");
  send();
}

static void ask_discard(void)
{
  remapp_build_confirm(g_d, REMAPP_ASK_DISCARD, "Discard your changes?",
                       "", "Discard");
  send();
}

static void img(FAR const char *name)
{
  save(name);
}

static void img_lists(void)
{
  img("reminders-lists");
}

static void img_lists_options(void)
{
  img("reminders-lists-options");
}

static void img_today(void)
{
  img("reminders-today");
}

static void img_today_ticked(void)
{
  img("reminders-today-ticked");
}

static void img_today_done_row(void)
{
  img("reminders-today-done-row");
}

static void img_scheduled(void)
{
  img("reminders-scheduled");
}

static void img_home(void)
{
  img("reminders-list");
}

static void img_inbox(void)
{
  img("reminders-list-empty");
}

static void img_done(void)
{
  img("reminders-done");
}

static void img_clear(void)
{
  img("reminders-clear");
}

static void img_edit(void)
{
  img("reminders-edit");
}

static void img_edit_options(void)
{
  img("reminders-edit-options");
}

static void img_repeat(void)
{
  img("reminders-repeat");
}

static void img_kind(void)
{
  img("reminders-time-kind");
}

static void img_priority(void)
{
  img("reminders-priority");
}

static void img_list(void)
{
  img("reminders-list-choice");
}

static void img_date(void)
{
  img("reminders-date");
}

static void img_discard(void)
{
  img("reminders-discard");
}

static void img_add(void)
{
  img("reminders-add");
}

static void img_add_options(void)
{
  img("reminders-add-options");
}

static void img_name(void)
{
  img("reminders-new-list");
}

static void img_delete_list(void)
{
  img("reminders-delete-list");
}

static void img_due(void)
{
  img("reminders-due");
}

static void img_due_options(void)
{
  img("reminders-due-options");
}

static void img_unread(void)
{
  img("reminders-unread");
}

static int setup(void **state)
{
  fake_setup(state);
  strcpy(g_named, REMINDERS);
  g_manifest_name = "Reminders";
  write_manifest(REMINDERS, "reminders",
                 sizeof(g_templates) / sizeof(g_templates[0]),
                 g_templates);
  g_now = FAKE_NOW;
  g_d = calloc(1, sizeof(*g_d));
  assert_non_null(g_d);
  remapp_init(g_d);
  g_d->now = fake_now;
  assert_int_equal(pnut_tz_parse(FAKE_RULE, &g_d->tz), 0);
  snprintf(g_path, sizeof(g_path), "%s/reminders", g_dir);
  assert_int_equal(remstore_init(&g_d->store, g_path), 0);
  assert_int_equal(remstore_load(&g_d->store), 0);
  g_d->loaded = true;
  return 0;
}

static int teardown(void **state)
{
  remstore_free(&g_d->store);
  free(g_d);
  return fake_teardown(state);
}

/****************************************************************************
 * Name: test_reminders_lists
 *
 * Description:
 *   The lists (R1): Today and Scheduled with their counts and lines, then
 *   Inbox and the lists made; Options.  Delete list asks first.
 *
 ****************************************************************************/

static void test_reminders_lists(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_lists },
    { 900, img_lists },
    { 950, options },
    { 1900, img_lists_options },
    { 1950, options },
    { 2000, ask_delete_list },
    { 2900, img_delete_list },
    { 3000, show_name },
    { 3900, img_name },
    { 3950, NULL },
  };

  run(steps, 12);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_reminders_views
 *
 * Description:
 *   Today (R2): boxes, due and list, "!!", the repeat; one ticked just
 *   now; Done today's row last; Scheduled; a list; an empty list.
 *
 ****************************************************************************/

static void test_reminders_views(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_today },
    { 900, img_today },
    { 1000, show_today_ticked },
    { 1900, img_today_ticked },
    { 1950, down },
    { 2000, down },
    { 2050, down },
    { 2900, img_today_done_row },
    { 3000, show_scheduled },
    { 3900, img_scheduled },
    { 4000, show_home },
    { 4900, img_home },
    { 5000, show_inbox },
    { 5900, img_inbox },
    { 5950, NULL },
  };

  run(steps, 17);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_reminders_done
 *
 * Description:
 *   Done (R7), newest first, Undo; Delete all done asks first.
 *
 ****************************************************************************/

static void test_reminders_done(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_done },
    { 900, img_done },
    { 1000, ask_clear },
    { 1900, img_clear },
    { 1950, NULL },
  };

  run(steps, 7);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_reminders_form
 *
 * Description:
 *   A reminder (R3) and its Options, Save first; the Due row's Date sheet
 *   and its Choice of a time; Repeat, Priority and List; Discard.
 *
 ****************************************************************************/

static void test_reminders_form(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_edit },
    { 900, img_edit },
    { 950, options },
    { 1900, img_edit_options },
    { 1950, options },
    { 2000, ask_date },
    { 2900, img_date },
    { 3000, show_edit },
    { 3100, ask_kind },
    { 3900, img_kind },
    { 4000, show_edit },
    { 4100, ask_repeat },
    { 4900, img_repeat },
    { 5000, show_edit },
    { 5100, ask_priority },
    { 5900, img_priority },
    { 6000, show_edit },
    { 6100, ask_list },
    { 6900, img_list },
    { 7000, show_edit },
    { 7100, ask_discard },
    { 7900, img_discard },
    { 7950, NULL },
  };

  run(steps, 25);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_reminders_add
 *
 * Description:
 *   Quick add (R5): the line, then what was read; Add first in Options.
 *
 ****************************************************************************/

static void test_reminders_add(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_add },
    { 900, img_add },
    { 950, options },
    { 1900, img_add_options },
    { 1950, NULL },
  };

  run(steps, 7);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_reminders_due
 *
 * Description:
 *   Due now (R6): "Due now · 16:00", the title, its list; the middle Done;
 *   the snoozes in Options.
 *
 ****************************************************************************/

static void test_reminders_due(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_due },
    { 900, img_due },
    { 950, options },
    { 1900, img_due_options },
    { 1950, NULL },
  };

  g_now = SEP22 + 16 * 3600;
  run(steps, 7);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_reminders_unread
 *
 * Description:
 *   The reminders not read: "Couldn't read reminders", nothing on the
 *   middle softkey, no Options.
 *
 ****************************************************************************/

static void test_reminders_unread(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_unread },
    { 900, img_unread },
    { 950, NULL },
  };

  run(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_reminders_lists, setup, teardown),
    cmocka_unit_test_setup_teardown(test_reminders_views, setup, teardown),
    cmocka_unit_test_setup_teardown(test_reminders_done, setup, teardown),
    cmocka_unit_test_setup_teardown(test_reminders_form, setup, teardown),
    cmocka_unit_test_setup_teardown(test_reminders_add, setup, teardown),
    cmocka_unit_test_setup_teardown(test_reminders_due, setup, teardown),
    cmocka_unit_test_setup_teardown(test_reminders_unread, setup,
                                    teardown),
  };

  return cmocka_run_group_tests_name("ui_reminders", tests, NULL, NULL);
}
