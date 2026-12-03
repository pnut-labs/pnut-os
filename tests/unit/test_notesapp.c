/****************************************************************************
 * pnut-os/tests/unit/test_notesapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Notes app (RFC 0037) against a fake system UI, over a store in a
 * folder of the test's: what it shows, pins and deletes for what the
 * owner does.  Made-up notes only.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <dirent.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/timer.h>

#include "notesapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NOW           1790078820  /* 2026-09-22 14:07 in Warsaw */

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

static char g_run[] = "/tmp/pnut-notesapp-XXXXXX";
static char g_dir[sizeof(g_run) + 8];
static FAR struct pnut_loop_s *g_loop;
static struct notesapp_s *g_app;

/* The fake system UI: what the app sent */

static struct pnut_ui_server_s g_ui;
static struct pnut_stream_s g_stream;
static bool g_streaming;
static pnut_ui_show_request_t g_show;     /* The last Show */
static pnut_ui_show_request_t g_screen;   /* ... of a screen */
static int g_shows;
static int g_sheets;
static pnut_ui_show_request_t g_sheet;    /* The last sheet */
static pnut_ui_rows_request_t g_rows;
static int g_nrows;
static int g_leaves;

/* A row id kept by a step, for a later one */

static uint32_t g_kept;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The fake system UI */

static void ui_ready(FAR struct pnut_stream_s *stream, FAR void *arg)
{
}

static void ui_closed(FAR struct pnut_stream_s *stream, int status,
                      FAR void *arg)
{
  g_streaming = false;
}

static void push(FAR const pnut_ui_event_t *ev)
{
  assert_true(g_streaming);
  assert_int_equal(pnut_ui_open_push(&g_ui, &g_stream, ev), 0);
}

static void ui_open(FAR struct pnut_ui_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_ui_open_request_t *in, FAR void *arg)
{
  pnut_ui_event_t ev;

  assert_int_equal(pnut_ui_open_accept(server, req, &g_stream, ui_ready,
                                       ui_closed, NULL), 0);
  g_streaming = true;
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_WELCOME_TAG;
  ev.kind.welcome.level = 3;
  ev.kind.welcome.reason = PNUT_UI_WELCOME_REASON_OPENED;
  push(&ev);
}

static void ui_ok(FAR const struct pnut_request_s *req,
                  CODE int (*reply)(FAR struct pnut_ui_server_s *,
                                    FAR const struct pnut_request_s *, int,
                                    FAR const pnut_ui_reply_t *))
{
  pnut_ui_reply_t out;

  memset(&out, 0, sizeof(out));
  reply(&g_ui, req, PNUT_STATUS_OK, &out);
}

static void ui_show(FAR struct pnut_ui_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_ui_show_request_t *in, FAR void *arg)
{
  if (in->sheet)
    {
      g_sheets++;
      g_sheet = *in;
    }
  else
    {
      g_screen = *in;
    }

  g_show = *in;
  g_shows++;
  ui_ok(req, pnut_ui_show_reply);
}

static void ui_update(FAR struct pnut_ui_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_ui_update_request_t *in,
                      FAR void *arg)
{
  ui_ok(req, pnut_ui_update_reply);
}

static void ui_rows(FAR struct pnut_ui_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_ui_rows_request_t *in, FAR void *arg)
{
  g_rows = *in;
  g_nrows++;
  ui_ok(req, pnut_ui_rows_reply);
}

static void ui_resume(FAR struct pnut_ui_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_ui_resume_request_t *in, FAR void *arg)
{
  ui_ok(req, pnut_ui_resume_reply);
}

static void ui_leave(FAR struct pnut_ui_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_ui_leave_request_t *in, FAR void *arg)
{
  g_leaves++;
  ui_ok(req, pnut_ui_leave_reply);
}

static const struct pnut_ui_handlers_s g_ui_handlers =
{
  .open    = ui_open,
  .show    = ui_show,
  .update  = ui_update,
  .rows    = ui_rows,
  .leave   = ui_leave,
  .resume  = ui_resume,
};

/* Events the fake system UI sends */

static void input(uint32_t screen, int action, uint32_t row,
                  uint32_t option)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = screen;
  ev.kind.input.action = action;
  ev.kind.input.row = row;
  ev.kind.input.option = option;
  push(&ev);
}

static void event(pb_size_t kind)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = kind;
  push(&ev);
}

static void page(uint32_t first)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_PAGE_TAG;
  ev.kind.page.screen = NOTESAPP_LIST;
  ev.kind.page.first = first;
  push(&ev);
}

/* A note in the folder, as the store writes it, written at a time */

static void put(FAR const char *name, FAR const char *text, time_t mtime)
{
  char path[sizeof(g_dir) + NOTES_NAME_MAX + 2];
  struct timespec ts[2];
  FILE *f;

  mkdir(g_dir, 0700);
  snprintf(path, sizeof(path), "%s/%s", g_dir, name);
  f = fopen(path, "w");
  assert_non_null(f);
  fputs(text, f);
  fclose(f);

  ts[0].tv_sec  = mtime;
  ts[0].tv_nsec = 0;
  ts[1] = ts[0];
  assert_int_equal(utimensat(AT_FDCWD, path, ts, 0), 0);
}

static bool there(FAR const char *name)
{
  char path[sizeof(g_dir) + NOTES_NAME_MAX + 2];
  struct stat st;

  snprintf(path, sizeof(path), "%s/%s", g_dir, name);
  return stat(path, &st) == 0;
}

/* Three notes: Packing list pinned, then Q3 figures and Book ideas, the
 * newest first
 */

static void three(void)
{
  put("Packing list.md", "---\npinned: true\n---\n# Packing list\n"
      "Trips, 2 of 5 done\n", NOW - 1620);
  put("Q3 figures, for Tomek.md", "Q3 figures, for Tomek\nRevenue up on "
      "the mesh\n", NOW - 7320);
  put("Book ideas.md", "Book ideas\nA lighthouse keeper who\n",
      NOW - 2 * 86400);
}

static void step_timer(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR const struct step_s *s = arg;

  if (s->run != NULL)
    {
      s->run();
    }
  else
    {
      pnut_loop_stop(loop, 0);
    }
}

static void run(FAR const struct step_s *steps, int nsteps)
{
  struct pnut_loop_config_s config;
  int i;

  pnut_loop_defaults(&config);
  config.rundir = g_run;
  config.timers = 64;
  config.workers = 1;
  config.stacksize = 65536;
  assert_int_equal(pnut_loop_create(&config, &g_loop), 0);
  assert_int_equal(pnut_ui_serve(g_loop, NOTESAPP_UI, 0, &g_ui_handlers,
                                 NULL, &g_ui), 0);

  notesapp_init(g_app, g_dir);
  assert_int_equal(pnut_module_add(g_loop, &g_app->module), 0);
  for (i = 0; i < nsteps; i++)
    {
      assert_int_equal(pnut_timer_start(g_loop, steps[i].at, 0,
                                        step_timer, (FAR void *)&steps[i],
                                        NULL), 0);
    }

  pnut_loop_run(g_loop);
  pnut_ui_close(&g_ui);
  pnut_loop_destroy(g_loop);
}

static int setup(void **state)
{
  strcpy(g_run, "/tmp/pnut-notesapp-XXXXXX");
  assert_non_null(mkdtemp(g_run));
  snprintf(g_dir, sizeof(g_dir), "%s/notes", g_run);
  g_app = calloc(1, sizeof(*g_app));
  assert_non_null(g_app);
  g_streaming = false;
  g_shows = g_sheets = g_nrows = g_leaves = 0;
  g_kept = 0;
  memset(&g_show, 0, sizeof(g_show));
  memset(&g_screen, 0, sizeof(g_screen));
  memset(&g_sheet, 0, sizeof(g_sheet));
  return 0;
}

static int teardown(void **state)
{
  char cmd[128];

  free(g_app);
  snprintf(cmd, sizeof(cmd), "chmod -R u+rwx %s; rm -rf %s", g_run,
           g_run);
  assert_int_equal(system(cmd), 0);
  return 0;
}

/* The listed screen's row at a place */

static FAR const pnut_ui_row_t *row_at(int n)
{
  assert_int_equal(g_screen.which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_true(n < g_screen.content.list.rows_count);
  return &g_screen.content.list.rows[n];
}

static void choose(int n, uint32_t option)
{
  input(NOTESAPP_LIST, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, row_at(n)->id,
        option);
}

/****************************************************************************
 * Name: test_notesapp_list
 *
 * Description:
 *   Opened: the notes, pinned first, then the newest (N1): a pin for a
 *   pinned one, the notes icon for the others, the first line, the next,
 *   when it was written; Options New note, Pin, Delete.
 ****************************************************************************/

static void test_notesapp_list(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, NULL },
  };

  three();
  run(steps, 1);
  assert_int_equal(g_shows, 1);
  assert_int_equal(g_screen.screen, NOTESAPP_LIST);
  assert_string_equal(g_screen.title, "Notes");
  assert_int_equal(g_screen.content.list.count, 3);
  assert_int_equal(g_screen.content.list.rows_count, 3);
  assert_string_equal(row_at(0)->title, "Packing list");
  assert_string_equal(row_at(0)->lead, "pin");
  assert_string_equal(row_at(0)->detail, "Trips, 2 of 5 done");
  assert_int_equal(row_at(0)->which_value, PNUT_UI_ROW_AT_TAG);
  assert_int_equal(row_at(0)->value.at, NOW - 1620);
  assert_string_equal(row_at(1)->title, "Q3 figures, for Tomek");
  assert_string_equal(row_at(1)->lead, "notes");
  assert_string_equal(row_at(2)->title, "Book ideas");
  assert_int_equal(g_screen.options_count, 3);
  assert_string_equal(g_screen.options[0].label, "New note");
  assert_string_equal(g_screen.options[1].label, "Pin");
  assert_string_equal(g_screen.options[2].label, "Delete");
  assert_string_equal(g_screen.options[2].letter, "x");
  assert_int_equal(g_leaves, 0);
}

/****************************************************************************
 * Name: test_notesapp_empty
 *
 * Description:
 *   No notes (no folder yet): Empty, its middle New, which opens a new
 *   note (the editor still to come); Back: the list again; Back: the app
 *   leaves.
 ****************************************************************************/

static pnut_ui_show_request_t g_kept_show;

static void new_middle(void)
{
  assert_int_equal(g_screen.which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  input(NOTESAPP_LIST, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
}

static void keep_and_back(void)
{
  g_kept_show = g_screen;
  input(NOTESAPP_NOTE, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static void back_list(void)
{
  assert_int_equal(g_screen.screen, NOTESAPP_LIST);
  input(NOTESAPP_LIST, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static void test_notesapp_empty(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, new_middle },
    { 400, keep_and_back },
    { 500, back_list },
    { 700, NULL },
  };

  run(steps, 4);
  assert_int_equal(g_kept_show.screen, NOTESAPP_NOTE);
  assert_string_equal(g_kept_show.title, "New note");
  assert_true(g_kept_show.middle_off);
  assert_int_equal(g_screen.which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  assert_string_equal(g_screen.content.empty.heading, "No notes");
  assert_string_equal(g_screen.middle, "New");
  assert_false(g_screen.middle_off);
  assert_int_equal(g_leaves, 1);
}

/****************************************************************************
 * Name: test_notesapp_unreadable
 *
 * Description:
 *   The folder cannot be read: said so, not "No notes", and nothing to do
 *   from there; read again once the owner comes back to it.
 ****************************************************************************/

static void unreadable_then_readable(void)
{
  assert_int_equal(g_screen.which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  assert_string_equal(g_screen.content.empty.heading,
                      "Couldn\xe2\x80\x99t read notes");
  assert_true(g_screen.middle_off);
  assert_int_equal(g_screen.options_count, 0);

  /* Shown again: read, listed */

  assert_int_equal(chmod(g_dir, 0700), 0);
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

static void test_notesapp_unreadable(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, unreadable_then_readable },
    { 600, NULL },
  };

  three();
  assert_int_equal(chmod(g_dir, 0), 0);
  if (access(g_dir, R_OK) == 0)
    {
      skip();                     /* Root reads it all the same */
    }

  run(steps, 2);
  assert_int_equal(g_screen.which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_int_equal(g_screen.content.list.count, 3);
}

/****************************************************************************
 * Name: test_notesapp_pages
 *
 * Description:
 *   25 notes: 20 rows shown, the other 5 a page the system UI asks for.
 ****************************************************************************/

static void ask_page(void)
{
  page(20);
}

static void test_notesapp_pages(void **state)
{
  static const struct step_s steps[] =
  {
    { 500, ask_page },
    { 700, NULL },
  };

  char name[32];
  char text[32];
  int i;

  for (i = 0; i < 25; i++)
    {
      snprintf(name, sizeof(name), "Note %02d.md", i);
      snprintf(text, sizeof(text), "Note %02d\n", i);
      put(name, text, NOW - i * 60);
    }

  run(steps, 2);
  assert_int_equal(g_screen.content.list.count, 25);
  assert_int_equal(g_screen.content.list.rows_count, 20);
  assert_string_equal(row_at(0)->title, "Note 00");
  assert_int_equal(g_nrows, 1);
  assert_int_equal(g_rows.screen, NOTESAPP_LIST);
  assert_int_equal(g_rows.first, 20);
  assert_int_equal(g_rows.rows_count, 5);
  assert_string_equal(g_rows.rows[4].title, "Note 24");
}

/****************************************************************************
 * Name: test_notesapp_pin
 *
 * Description:
 *   Pin on a note not pinned: pinned, listed again among the
 *   pinned ones by its time, focused; on a pinned one: unpinned, among
 *   the others by its time.  A key pressed on a row of the older listing
 *   finds no note.
 ****************************************************************************/

static void pin_book(void)
{
  g_kept = row_at(2)->id;
  choose(2, NOTESAPP_OPT_PIN);
}

static void unpin_packing(void)
{
  /* Both pinned: the newest first, as the others */

  assert_string_equal(row_at(0)->title, "Packing list");
  assert_string_equal(row_at(1)->title, "Book ideas");
  assert_string_equal(row_at(1)->lead, "pin");
  assert_int_equal(g_screen.focus, row_at(1)->id);
  choose(0, NOTESAPP_OPT_PIN);
}

static void stale_delete(void)
{
  g_sheets = 0;
  input(NOTESAPP_LIST, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, g_kept,
        NOTESAPP_OPT_DELETE);
}

static void test_notesapp_pin(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, pin_book },
    { 600, unpin_packing },
    { 900, stale_delete },
    { 1100, NULL },
  };

  three();
  run(steps, 4);
  assert_int_equal(g_sheets, 0);          /* The stale row: nothing */
  assert_string_equal(row_at(0)->title, "Book ideas");
  assert_string_equal(row_at(1)->title, "Packing list");
  assert_string_equal(row_at(1)->lead, "notes");
  assert_int_equal(row_at(1)->value.at, NOW - 1620);  /* Its time kept */
  assert_string_equal(row_at(2)->title, "Q3 figures, for Tomek");
  assert_int_equal(g_screen.focus, row_at(1)->id);
  assert_true(there("Packing list.md"));
}

/****************************************************************************
 * Name: test_notesapp_delete
 *
 * Description:
 *   Delete asks first, naming the note; Cancel keeps it; Delete removes
 *   its file, and the list comes back focused on the note after it.
 ****************************************************************************/

static void ask_q3(void)
{
  choose(1, NOTESAPP_OPT_DELETE);
}

static void cancel(void)
{
  assert_int_equal(g_sheets, 1);
  assert_true(g_sheet.sheet);
  assert_int_equal(g_sheet.screen, NOTESAPP_SHEET);
  assert_string_equal(g_sheet.content.confirm.question,
                      "Delete Q3 figures, for Tomek?");
  assert_string_equal(g_sheet.content.confirm.detail,
                      "The note is removed from this phone. This "
                      "can\xe2\x80\x99t be undone.");
  assert_string_equal(g_sheet.content.confirm.confirm, "Delete");
  input(NOTESAPP_SHEET, PNUT_UI_INPUT_ACTION_CANCELLED, 0, 0);
}

static void confirm_q3(void)
{
  assert_true(there("Q3 figures, for Tomek.md"));
  choose(1, NOTESAPP_OPT_DELETE);
}

static void confirmed(void)
{
  input(NOTESAPP_SHEET, PNUT_UI_INPUT_ACTION_CONFIRMED, 0, 0);
}

static void test_notesapp_delete(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, ask_q3 },
    { 400, cancel },
    { 500, confirm_q3 },
    { 600, confirmed },
    { 900, NULL },
  };

  three();
  run(steps, 5);
  assert_false(there("Q3 figures, for Tomek.md"));
  assert_int_equal(g_screen.content.list.count, 2);
  assert_string_equal(row_at(1)->title, "Book ideas");
  assert_int_equal(g_screen.focus, row_at(1)->id);
}

/****************************************************************************
 * Name: test_notesapp_delete_last
 *
 * Description:
 *   The last note deleted: Empty.
 ****************************************************************************/

static void ask_only(void)
{
  choose(0, NOTESAPP_OPT_DELETE);
}

static void test_notesapp_delete_last(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, ask_only },
    { 400, confirmed },
    { 700, NULL },
  };

  put("Book ideas.md", "Book ideas\n", NOW);
  run(steps, 3);
  assert_false(there("Book ideas.md"));
  assert_int_equal(g_screen.which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  assert_string_equal(g_screen.content.empty.heading, "No notes");
}

/****************************************************************************
 * Name: test_notesapp_pin_fails
 *
 * Description:
 *   A pin that cannot be written (the folder read only): said, over the
 *   list read again; nothing changed.
 ****************************************************************************/

static void pin_read_only(void)
{
  assert_int_equal(chmod(g_dir, 0500), 0);
  choose(1, NOTESAPP_OPT_PIN);
}

static void test_notesapp_pin_fails(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, pin_read_only },
    { 700, NULL },
  };

  three();
  if (geteuid() == 0)
    {
      skip();                     /* Root writes it all the same */
    }

  run(steps, 2);
  chmod(g_dir, 0700);
  assert_int_equal(g_sheets, 1);
  assert_string_equal(g_sheet.content.confirm.question,
                      "Couldn\xe2\x80\x99t pin the note");
  assert_string_equal(g_sheet.content.confirm.confirm, "OK");
  assert_int_equal(g_screen.content.list.count, 3);
  assert_string_equal(row_at(1)->lead, "notes");
}

/****************************************************************************
 * Name: test_notesapp_open
 *
 * Description:
 *   A note opened: its title, the editor still to come; Back: the list,
 *   focused on it.  Shown again on the note: the note again.  Stop: the
 *   app leaves.
 ****************************************************************************/

static void open_book(void)
{
  input(NOTESAPP_LIST, PNUT_UI_INPUT_ACTION_ROW_OPENED, row_at(2)->id, 0);
}

static void shown(void)
{
  g_shows = 0;
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

static void note_back(void)
{
  assert_int_equal(g_shows, 1);
  assert_int_equal(g_screen.screen, NOTESAPP_NOTE);
  assert_string_equal(g_screen.title, "Book ideas");
  assert_string_equal(g_screen.content.empty.heading, "Book ideas");
  input(NOTESAPP_NOTE, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static void stop(void)
{
  event(PNUT_UI_EVENT_STOP_TAG);
}

static void test_notesapp_open(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_book },
    { 400, shown },
    { 500, note_back },
    { 600, stop },
    { 1000, NULL },
  };

  three();
  run(steps, 5);
  assert_int_equal(g_screen.screen, NOTESAPP_LIST);
  assert_int_equal(g_screen.focus, row_at(2)->id);
  assert_int_equal(g_leaves, 1);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_notesapp_list, setup, teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_empty, setup, teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_unreadable, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_pages, setup, teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_pin, setup, teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_delete, setup, teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_delete_last, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_pin_fails, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_open, setup, teardown),
  };

  return cmocka_run_group_tests_name("notesapp", tests, NULL, NULL);
}
