/****************************************************************************
 * pnut-os/tests/unit/test_notesapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Notes app (RFC 0037) against a fake system UI, over a store in a
 * folder of the test's: what it shows, pins, deletes and saves for what
 * the owner does, the Editor's texts written down and sent up as the
 * system UI's Text and ReadText carry them.  Made-up notes only.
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
static int g_leaves_at;                   /* ... the step it came in */
static int g_step;

/* The Editor's text written down after its Show (Text), and the text it
 * sent up (Edited) for ReadText, under its serial; the last Update and
 * resume token
 */

static char g_down[NOTES_TEXT_MAX + 1];
static size_t g_down_len;
static uint32_t g_down_size;
static int g_chunks;
static char g_up[NOTES_TEXT_MAX + 1];
static uint32_t g_serial;
static pnut_ui_update_request_t g_update;
static int g_updates;
static pnut_ui_resume_request_t g_place;
static int g_places;

/* The Welcome sent: its reason, and a resume token */

static int g_reason;
static uint8_t g_token[NOTESAPP_PLACE_HEAD + NOTES_NAME_MAX];
static size_t g_token_len;

/* A row id kept by a step, for a later one */

static uint32_t g_kept;

/* ReadText's answers past a text's first chunk that fail (a timeout, the
 * connection's), and the reads asked from a text's start; Edit pressed
 * on the note read as soon as a text is read whole, once, and a text
 * sent up after a pause then, once
 */

static int g_read_fails;
static int g_read_starts;
static bool g_edit_after_read;
static FAR const char *g_pause_after_read;

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void input(uint32_t screen, int action, uint32_t row,
                  uint32_t option);
static void edited(int why, FAR const char *text, bool typed,
                   uint32_t cursor);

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
  ev.kind.welcome.level = 4;
  ev.kind.welcome.reason = g_reason;
  memcpy(ev.kind.welcome.token.bytes, g_token, g_token_len);
  ev.kind.welcome.token.size = g_token_len;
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

  if (in->which_content == PNUT_UI_SHOW_REQUEST_EDITOR_TAG)
    {
      g_down_len  = 0;
      g_down_size = in->content.editor.size;
      g_down[0]   = '\0';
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
  g_update = *in;
  g_updates++;
  ui_ok(req, pnut_ui_update_reply);
}

/* A chunk of the Editor's text written down: in order, up to its size */

static void ui_text(FAR struct pnut_ui_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_ui_text_request_t *in, FAR void *arg)
{
  assert_int_equal(in->screen, g_screen.screen);
  assert_int_equal(in->offset, g_down_len);
  assert_true(g_down_len + in->text.size <= g_down_size);
  memcpy(g_down + g_down_len, in->text.bytes, in->text.size);
  g_down_len += in->text.size;
  g_down[g_down_len] = '\0';
  g_chunks++;
  ui_ok(req, pnut_ui_text_reply);
}

/* The text sent up, read back by its serial: an older one is not found */

static void ui_read_text(FAR struct pnut_ui_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_ui_read_text_request_t *in,
                         FAR void *arg)
{
  pnut_ui_text_chunk_t out;
  size_t len = strlen(g_up);
  size_t n;

  if (in->serial != g_serial)
    {
      pnut_ui_read_text_reply(&g_ui, req, PNUT_STATUS_NOTFOUND, NULL);
      return;
    }

  g_read_starts += in->offset == 0;
  if (in->offset > 0 && g_read_fails > 0)
    {
      g_read_fails--;
      pnut_ui_read_text_reply(&g_ui, req, PNUT_STATUS_INTERNAL, NULL);
      return;
    }

  assert_true(in->offset <= len);
  n = len - in->offset;
  n = n < sizeof(out.text.bytes) ? n : sizeof(out.text.bytes);
  memset(&out, 0, sizeof(out));
  memcpy(out.text.bytes, g_up + in->offset, n);
  out.text.size = n;
  out.size = len;
  pnut_ui_read_text_reply(&g_ui, req, PNUT_STATUS_OK, &out);
  if (g_edit_after_read && in->offset + n == len)
    {
      g_edit_after_read = false;
      input(NOTESAPP_READ, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
    }

  if (g_pause_after_read != NULL && in->offset + n == len)
    {
      FAR const char *text = g_pause_after_read;

      g_pause_after_read = NULL;
      edited(PNUT_UI_EDITED_WHY_PAUSE, text, true, 33);
    }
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
  g_place = *in;
  g_places++;
  ui_ok(req, pnut_ui_resume_reply);
}

static void ui_leave(FAR struct pnut_ui_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_ui_leave_request_t *in, FAR void *arg)
{
  g_leaves++;
  g_leaves_at = g_step;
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
  .text    = ui_text,
  .read_text = ui_read_text,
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

/* The Editor sends its text up: why, whether it was typed into since its
 * Show, where typing was
 */

static void edited(int why, FAR const char *text, bool typed,
                   uint32_t cursor)
{
  pnut_ui_event_t ev;

  strlcpy(g_up, text, sizeof(g_up));
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_EDITED_TAG;
  ev.kind.edited.screen = NOTESAPP_NOTE;
  ev.kind.edited.serial = ++g_serial;
  ev.kind.edited.size = strlen(text);
  ev.kind.edited.why = why;
  ev.kind.edited.edited = typed;
  ev.kind.edited.cursor = cursor;
  push(&ev);
}

static void back_from(uint32_t screen, bool typed)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = screen;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_BACK;
  ev.kind.input.edited = typed;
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

/* A note's file, whole, as the store wrote it */

static FAR const char *file(FAR const char *name)
{
  static char buf[NOTES_TEXT_MAX + NOTES_FRONT_MAX + 1];
  char path[sizeof(g_dir) + NOTES_NAME_MAX + 2];
  ssize_t n;
  int fd;

  snprintf(path, sizeof(path), "%s/%s", g_dir, name);
  fd = open(path, O_RDONLY);
  assert_true(fd >= 0);
  n = read(fd, buf, sizeof(buf) - 1);
  close(fd);
  assert_true(n >= 0);
  buf[n] = '\0';
  return buf;
}

static time_t mtime(FAR const char *name)
{
  char path[sizeof(g_dir) + NOTES_NAME_MAX + 2];
  struct stat st;

  snprintf(path, sizeof(path), "%s/%s", g_dir, name);
  assert_int_equal(stat(path, &st), 0);
  return st.st_mtime;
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

  g_step++;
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
  g_leaves_at = g_step = 0;
  g_kept = 0;
  g_read_fails = g_read_starts = 0;
  g_edit_after_read = false;
  g_pause_after_read = NULL;
  g_down_len = g_down_size = 0;
  g_chunks = g_updates = g_places = 0;
  g_serial = 0;
  g_up[0] = '\0';
  g_reason = PNUT_UI_WELCOME_REASON_OPENED;
  g_token_len = 0;
  memset(&g_update, 0, sizeof(g_update));
  memset(&g_place, 0, sizeof(g_place));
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
 *   note in the Editor (N4): "New note", empty, Done off until it holds
 *   text, a placeholder; Back, nothing typed: the list again, nothing
 *   asked; Back: the app leaves.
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
  assert_int_equal(g_kept_show.which_content,
                   PNUT_UI_SHOW_REQUEST_EDITOR_TAG);
  assert_int_equal(g_kept_show.content.editor.size, 0);
  assert_false(g_kept_show.content.editor.read_only);
  assert_true(g_kept_show.content.editor.required);
  assert_false(g_kept_show.content.editor.has_cursor);
  assert_string_equal(g_kept_show.content.editor.placeholder,
                      "Title on the first line");
  assert_int_equal(g_sheets, 0);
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
 *   A note opened: read in the Editor's read-only mode (N3, choice 1B),
 *   its title, middle Edit, its text written down after the Show, as its
 *   file holds it.  Shown again on it: the note again.  Back: the list,
 *   focused on it.  Stop: the app leaves.
 ****************************************************************************/

#define BOOK  "Book ideas\nA lighthouse keeper who\n"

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

static void reading_back(void)
{
  assert_int_equal(g_shows, 1);
  assert_int_equal(g_screen.screen, NOTESAPP_READ);
  assert_string_equal(g_screen.title, "Book ideas");
  assert_int_equal(g_screen.which_content,
                   PNUT_UI_SHOW_REQUEST_EDITOR_TAG);
  assert_true(g_screen.content.editor.read_only);
  assert_string_equal(g_screen.middle, "Edit");
  assert_int_equal(g_screen.content.editor.size, strlen(BOOK));
  assert_string_equal(g_down, BOOK);
  assert_int_equal(g_place.token.size, NOTESAPP_PLACE_HEAD + 13);
  assert_int_equal(g_place.token.bytes[0], NOTESAPP_PLACE_READ);
  assert_memory_equal(g_place.token.bytes + NOTESAPP_PLACE_HEAD,
                      "Book ideas.md", 13);
  input(NOTESAPP_READ, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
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
    { 500, reading_back },
    { 600, stop },
    { 1000, NULL },
  };

  three();
  run(steps, 5);
  assert_int_equal(g_screen.screen, NOTESAPP_LIST);
  assert_int_equal(g_screen.focus, row_at(2)->id);
  assert_int_equal(g_place.token.size, 0);   /* The list: no place */
  assert_int_equal(g_leaves, 1);
}

/****************************************************************************
 * Name: test_notesapp_edit
 *
 * Description:
 *   Edit types the note read (N4): "Editing", Done off while empty, the
 *   text as opened, typing from its end.  Each text sent up after a pause
 *   is saved; a first line changed renames the file; the place follows,
 *   with where typing was.  Done, typed into or saved since: saved, then
 *   read, titled by its first line.  Back: the list read again, focused on
 *   the note under its new name.
 ****************************************************************************/

#define Q3     "Q3 figures, for Tomek\nRevenue up on the mesh\n"
#define Q3_B   "Q3 figures, for Tomek\nRevenue up on the mesh\nCosts down\n"
#define Q4     "Q4 figures\nRevenue up\n"

static void open_q3(void)
{
  input(NOTESAPP_LIST, PNUT_UI_INPUT_ACTION_ROW_OPENED, row_at(1)->id, 0);
}

static void edit(void)
{
  assert_int_equal(g_screen.screen, NOTESAPP_READ);
  input(NOTESAPP_READ, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
}

static void pause_q3(void)
{
  assert_int_equal(g_screen.screen, NOTESAPP_NOTE);
  assert_string_equal(g_screen.title, "Editing");
  assert_false(g_screen.content.editor.read_only);
  assert_true(g_screen.content.editor.required);
  assert_false(g_screen.content.editor.has_cursor);
  assert_string_equal(g_screen.content.editor.placeholder, "");
  assert_string_equal(g_down, Q3);
  assert_int_equal(g_place.token.bytes[0], NOTESAPP_PLACE_EDIT);
  edited(PNUT_UI_EDITED_WHY_PAUSE, Q3_B, true, 40);
}

static void pause_q4(void)
{
  assert_string_equal(file("Q3 figures, for Tomek.md"), Q3_B);
  assert_int_equal(g_place.token.bytes[0], NOTESAPP_PLACE_EDIT);
  assert_int_equal(g_place.token.bytes[1], 40);
  assert_int_equal(g_place.token.bytes[2], 0);
  edited(PNUT_UI_EDITED_WHY_PAUSE, Q4, true, 12);
}

static void done_q4(void)
{
  assert_false(there("Q3 figures, for Tomek.md"));
  assert_string_equal(file("Q4 figures.md"), Q4);
  assert_int_equal(g_place.token.size, NOTESAPP_PLACE_HEAD + 13);
  assert_memory_equal(g_place.token.bytes + NOTESAPP_PLACE_HEAD,
                      "Q4 figures.md", 13);
  g_shows = 0;
  edited(PNUT_UI_EDITED_WHY_DONE, Q4, false, 12);
}

static void read_q4(void)
{
  assert_int_equal(g_shows, 1);
  assert_int_equal(g_screen.screen, NOTESAPP_READ);
  assert_string_equal(g_screen.title, "Q4 figures");
  assert_string_equal(g_down, Q4);
  input(NOTESAPP_READ, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static void test_notesapp_edit(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_q3 },
    { 400, edit },
    { 500, pause_q3 },
    { 700, pause_q4 },
    { 900, done_q4 },
    { 1100, read_q4 },
    { 1400, NULL },
  };

  three();
  run(steps, 7);
  assert_int_equal(g_sheets, 0);
  assert_int_equal(g_screen.screen, NOTESAPP_LIST);
  assert_int_equal(g_screen.content.list.count, 3);
  assert_string_equal(row_at(1)->title, "Q4 figures");
  assert_int_equal(g_screen.focus, row_at(1)->id);
}

/****************************************************************************
 * Name: test_notesapp_done_late
 *
 * Description:
 *   Text typed after Done, while its save ran, sent up as the Editor gave
 *   way to Reading: saved and taken as the note's, Reading shown again
 *   with it, titled by its first line.  Edit types it; Cancel with nothing
 *   typed asks nothing; the next pause keeps it whole.
 ****************************************************************************/

#define Q4_LATE  "Q4 figures, final\nRevenue up\nMore\n"
#define Q4_PLUS  Q4_LATE "Plus\n"

static void done_q4_typed(void)
{
  assert_string_equal(g_down, Q3);
  edited(PNUT_UI_EDITED_WHY_DONE, Q4, true, 12);
}

static void late_q4(void)
{
  assert_int_equal(g_screen.screen, NOTESAPP_READ);
  assert_string_equal(g_down, Q4);
  assert_string_equal(file("Q4 figures.md"), Q4);
  g_shows = 0;
  edited(PNUT_UI_EDITED_WHY_LEAVING, Q4_LATE, true, 33);
}

static void edit_late(void)
{
  assert_int_equal(g_shows, 1);
  assert_int_equal(g_screen.screen, NOTESAPP_READ);
  assert_string_equal(g_screen.title, "Q4 figures, final");
  assert_string_equal(g_down, Q4_LATE);
  assert_false(there("Q4 figures.md"));
  assert_string_equal(file("Q4 figures, final.md"), Q4_LATE);
  input(NOTESAPP_READ, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
}

static void cancel_late(void)
{
  assert_int_equal(g_screen.screen, NOTESAPP_NOTE);
  assert_string_equal(g_down, Q4_LATE);
  back_from(NOTESAPP_NOTE, false);
}

static void edit_plus(void)
{
  assert_int_equal(g_sheets, 0);  /* Nothing changed since it was read */
  assert_int_equal(g_screen.screen, NOTESAPP_READ);
  assert_string_equal(g_down, Q4_LATE);
  input(NOTESAPP_READ, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
}

static void pause_plus(void)
{
  assert_string_equal(g_down, Q4_LATE);
  edited(PNUT_UI_EDITED_WHY_PAUSE, Q4_PLUS, true, 38);
}

static void test_notesapp_done_late(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_q3 },
    { 400, edit },
    { 500, done_q4_typed },
    { 700, late_q4 },
    { 900, edit_late },
    { 1000, cancel_late },
    { 1100, edit_plus },
    { 1200, pause_plus },
    { 1400, NULL },
  };

  three();
  run(steps, 9);
  assert_string_equal(file("Q4 figures, final.md"), Q4_PLUS);
  assert_int_equal(g_screen.screen, NOTESAPP_NOTE);
}

/****************************************************************************
 * Name: test_notesapp_done_late_pause
 *
 * Description:
 *   Text typed after Done sent up after a pause while Done's save runs:
 *   Reading ends on it, titled by its first line, the file holding it;
 *   Edit types it, and Cancel with nothing typed asks nothing.
 ****************************************************************************/

static void done_then_pause(void)
{
  assert_string_equal(g_down, Q3);
  g_pause_after_read = Q4_LATE;
  edited(PNUT_UI_EDITED_WHY_DONE, Q4, true, 12);
}

static void edit_paused(void)
{
  assert_null(g_pause_after_read);
  assert_int_equal(g_screen.screen, NOTESAPP_READ);
  assert_string_equal(g_screen.title, "Q4 figures, final");
  assert_string_equal(g_down, Q4_LATE);
  assert_false(there("Q4 figures.md"));
  assert_string_equal(file("Q4 figures, final.md"), Q4_LATE);
  input(NOTESAPP_READ, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
}

static void test_notesapp_done_late_pause(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_q3 },
    { 400, edit },
    { 500, done_then_pause },
    { 800, edit_paused },
    { 900, cancel_late },
    { 1100, NULL },
  };

  three();
  run(steps, 6);
  assert_int_equal(g_sheets, 0);  /* Nothing changed since it was read */
  assert_int_equal(g_screen.screen, NOTESAPP_READ);
  assert_string_equal(g_down, Q4_LATE);
}

/****************************************************************************
 * Name: test_notesapp_done_late_edit
 *
 * Description:
 *   Edit pressed on Reading as the text typed after Done is read, before
 *   its save is done: the Editor has that text where typing was, not the
 *   note as Done left it; the next pause keeps it whole.
 ****************************************************************************/

static void late_then_edit(void)
{
  assert_int_equal(g_screen.screen, NOTESAPP_READ);
  assert_string_equal(g_down, Q4);
  g_edit_after_read = true;
  edited(PNUT_UI_EDITED_WHY_LEAVING, Q4_LATE, true, 33);
}

static void typing_late(void)
{
  assert_false(g_edit_after_read);
  assert_int_equal(g_screen.screen, NOTESAPP_NOTE);
  assert_string_equal(g_down, Q4_LATE);
  assert_true(g_screen.content.editor.has_cursor);
  assert_int_equal(g_screen.content.editor.cursor, 33);
  assert_string_equal(file("Q4 figures, final.md"), Q4_LATE);
  edited(PNUT_UI_EDITED_WHY_PAUSE, Q4_PLUS, true, 38);
}

static void test_notesapp_done_late_edit(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_q3 },
    { 400, edit },
    { 500, done_q4_typed },
    { 700, late_then_edit },
    { 900, typing_late },
    { 1100, NULL },
  };

  three();
  run(steps, 6);
  assert_string_equal(file("Q4 figures, final.md"), Q4_PLUS);
}

/****************************************************************************
 * Name: test_notesapp_late_not_saved
 *
 * Description:
 *   Text typed after Done that cannot be saved (the folder read only):
 *   Reading keeps the note as saved, and Edit types the text not saved
 *   rather than drop it.
 ****************************************************************************/

static void late_read_only(void)
{
  assert_int_equal(g_screen.screen, NOTESAPP_READ);
  assert_int_equal(chmod(g_dir, 0500), 0);
  edited(PNUT_UI_EDITED_WHY_LEAVING, Q4_LATE, true, 33);
}

static void edit_not_saved(void)
{
  assert_int_equal(chmod(g_dir, 0700), 0);
  assert_int_equal(g_screen.screen, NOTESAPP_READ);
  assert_string_equal(g_down, Q4);
  assert_string_equal(file("Q4 figures.md"), Q4);
  input(NOTESAPP_READ, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
}

static void test_notesapp_late_not_saved(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_q3 },
    { 400, edit },
    { 500, done_q4_typed },
    { 700, late_read_only },
    { 900, edit_not_saved },
    { 1100, NULL },
  };

  three();
  if (geteuid() == 0)
    {
      skip();                     /* Root writes it all the same */
    }

  run(steps, 6);
  chmod(g_dir, 0700);
  assert_int_equal(g_screen.screen, NOTESAPP_NOTE);
  assert_string_equal(g_down, Q4_LATE);
}

/****************************************************************************
 * Name: test_notesapp_done_pinned
 *
 * Description:
 *   A pinned note typed and Done: its text saved under its front matter,
 *   which the Editor never sees; read again without it.
 ****************************************************************************/

#define PACKING_B  "# Packing list\nTrips, 3 of 5 done\n"

static void open_packing(void)
{
  input(NOTESAPP_LIST, PNUT_UI_INPUT_ACTION_ROW_OPENED, row_at(0)->id, 0);
}

static void edit_packing(void)
{
  assert_string_equal(g_down, "# Packing list\nTrips, 2 of 5 done\n");
  input(NOTESAPP_READ, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
}

static void done_packing(void)
{
  assert_string_equal(g_down, "# Packing list\nTrips, 2 of 5 done\n");
  edited(PNUT_UI_EDITED_WHY_DONE, PACKING_B, true, 22);
}

static void test_notesapp_done_pinned(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_packing },
    { 400, edit_packing },
    { 500, done_packing },
    { 800, NULL },
  };

  three();
  run(steps, 4);
  assert_string_equal(file("Packing list.md"),
                      "---\npinned: true\n---\n" PACKING_B);
  assert_int_equal(g_screen.screen, NOTESAPP_READ);
  assert_string_equal(g_screen.title, "Packing list");
  assert_string_equal(g_down, PACKING_B);
}

/****************************************************************************
 * Name: test_notesapp_back_clean
 *
 * Description:
 *   Cancel, nothing typed: the note read again, nothing asked, its file
 *   untouched.  Done, nothing typed: read, nothing saved.
 ****************************************************************************/

static void cancel_clean(void)
{
  assert_int_equal(g_screen.screen, NOTESAPP_NOTE);
  g_shows = 0;
  back_from(NOTESAPP_NOTE, false);
}

static void edit_again(void)
{
  assert_int_equal(g_shows, 1);
  assert_int_equal(g_screen.screen, NOTESAPP_READ);
  assert_string_equal(g_down, BOOK);
  input(NOTESAPP_READ, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
}

static void done_clean(void)
{
  assert_int_equal(g_screen.screen, NOTESAPP_NOTE);
  edited(PNUT_UI_EDITED_WHY_DONE, BOOK, false, 0);
}

static void test_notesapp_back_clean(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_book },
    { 400, edit },
    { 500, cancel_clean },
    { 600, edit_again },
    { 700, done_clean },
    { 900, NULL },
  };

  three();
  run(steps, 6);
  assert_int_equal(g_sheets, 0);
  assert_int_equal(g_screen.screen, NOTESAPP_READ);
  assert_string_equal(file("Book ideas.md"), BOOK);
  assert_int_equal(mtime("Book ideas.md"), NOW - 2 * 86400);
}

/****************************************************************************
 * Name: test_notesapp_discard
 *
 * Description:
 *   Cancel, typed into: Discard asked (the note's own words); Cancel
 *   keeps typing.  Cancel again, nothing typed since the Editor's Show but
 *   the note saved since it was opened: asked again.  Discard: the note
 *   put back as it was opened, under its own name again (a first line
 *   changed had renamed it), and read.
 ****************************************************************************/

static void pause_novel(void)
{
  edited(PNUT_UI_EDITED_WHY_PAUSE, "Novel ideas\nA cat who reads\n", true,
         20);
}

static void cancel_typed(void)
{
  assert_false(there("Book ideas.md"));
  assert_string_equal(file("Novel ideas.md"),
                      "Novel ideas\nA cat who reads\n");
  edited(PNUT_UI_EDITED_WHY_LEAVING, "Novel ideas\nA cat who reads\n",
         true, 20);
  back_from(NOTESAPP_NOTE, true);
}

static void keep_typing(void)
{
  assert_int_equal(g_sheets, 1);
  assert_int_equal(g_sheet.screen, NOTESAPP_SHEET);
  assert_string_equal(g_sheet.content.confirm.question,
                      "Discard your changes?");
  assert_string_equal(g_sheet.content.confirm.detail,
                      "The note goes back to how it was when you opened "
                      "it.");
  assert_string_equal(g_sheet.content.confirm.confirm, "Discard");
  g_shows = 0;
  input(NOTESAPP_SHEET, PNUT_UI_INPUT_ACTION_CANCELLED, 0, 0);
}

static void cancel_again(void)
{
  assert_int_equal(g_shows, 0);   /* Still typing */
  back_from(NOTESAPP_NOTE, false);
}

static void discard(void)
{
  assert_int_equal(g_sheets, 2);
  input(NOTESAPP_SHEET, PNUT_UI_INPUT_ACTION_CONFIRMED, 0, 0);
}

static void test_notesapp_discard(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_book },
    { 400, edit },
    { 500, pause_novel },
    { 700, cancel_typed },
    { 900, keep_typing },
    { 1000, cancel_again },
    { 1100, discard },
    { 1400, NULL },
  };

  three();
  run(steps, 8);
  assert_false(there("Novel ideas.md"));
  assert_string_equal(file("Book ideas.md"), BOOK);
  assert_int_equal(g_screen.screen, NOTESAPP_READ);
  assert_string_equal(g_screen.title, "Book ideas");
  assert_string_equal(g_down, BOOK);
}

/****************************************************************************
 * Name: test_notesapp_discard_late, test_notesapp_discard_late_read
 *
 * Description:
 *   A text the Editor sends up after Discard is confirmed (a key typed as
 *   the Confirm closed, sent as Reading replaces the Editor; or one it
 *   could not send at Cancel): dropped, whether it comes before Reading is
 *   shown or after.  The note stays put back as it was opened, Reading
 *   shows it.
 ****************************************************************************/

#define NOVEL    "Novel ideas\nA cat who reads\n"

static void discard_then_late(void)
{
  assert_int_equal(g_sheets, 1);
  input(NOTESAPP_SHEET, PNUT_UI_INPUT_ACTION_CONFIRMED, 0, 0);
  edited(PNUT_UI_EDITED_WHY_LEAVING, NOVEL "x", true, 21);
}

static void discard_now(void)
{
  assert_int_equal(g_sheets, 1);
  input(NOTESAPP_SHEET, PNUT_UI_INPUT_ACTION_CONFIRMED, 0, 0);
}

static void late_on_reading(void)
{
  assert_int_equal(g_screen.screen, NOTESAPP_READ);
  assert_string_equal(g_down, BOOK);
  assert_string_equal(file("Book ideas.md"), BOOK);
  g_shows = 0;
  edited(PNUT_UI_EDITED_WHY_LEAVING, NOVEL "x", true, 21);
}

static void discard_late_kept(void)
{
  assert_false(there("Novel ideas.md"));
  assert_string_equal(file("Book ideas.md"), BOOK);
  assert_int_equal(g_screen.screen, NOTESAPP_READ);
  assert_string_equal(g_screen.title, "Book ideas");
  assert_string_equal(g_down, BOOK);
}

static void test_notesapp_discard_late(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_book },
    { 400, edit },
    { 500, pause_novel },
    { 700, cancel_typed },
    { 900, discard_then_late },
    { 1200, NULL },
  };

  three();
  run(steps, 6);
  discard_late_kept();
}

/* ... and Edit after it: the Editor's texts saved again */

static void edit_after_late(void)
{
  assert_int_equal(g_shows, 0);   /* Reading not shown again */
  discard_late_kept();
  input(NOTESAPP_READ, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
}

static void pause_after_late(void)
{
  assert_int_equal(g_screen.screen, NOTESAPP_NOTE);
  assert_string_equal(g_down, BOOK);
  edited(PNUT_UI_EDITED_WHY_PAUSE, BOOK "More\n", true, 40);
}

static void test_notesapp_discard_late_read(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_book },
    { 400, edit },
    { 500, pause_novel },
    { 700, cancel_typed },
    { 900, discard_now },
    { 1200, late_on_reading },
    { 1500, edit_after_late },
    { 1600, pause_after_late },
    { 1900, NULL },
  };

  three();
  run(steps, 9);
  assert_false(there("Novel ideas.md"));
  assert_string_equal(file("Book ideas.md"), BOOK "More\n");
  assert_int_equal(g_screen.screen, NOTESAPP_NOTE);
}

/****************************************************************************
 * Name: test_notesapp_back_late
 *
 * Description:
 *   Cancel with nothing typed, then a text the Editor sends up as Reading
 *   replaces it (a key typed after Cancel): dropped, the note's file
 *   untouched.
 ****************************************************************************/

static void cancel_then_late(void)
{
  assert_int_equal(g_screen.screen, NOTESAPP_NOTE);
  back_from(NOTESAPP_NOTE, false);
  edited(PNUT_UI_EDITED_WHY_LEAVING, BOOK "x", true, 36);
}

static void test_notesapp_back_late(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_book },
    { 400, edit },
    { 500, cancel_then_late },
    { 800, NULL },
  };

  three();
  run(steps, 4);
  assert_int_equal(g_sheets, 0);
  assert_int_equal(g_screen.screen, NOTESAPP_READ);
  assert_string_equal(g_down, BOOK);
  assert_string_equal(file("Book ideas.md"), BOOK);
  assert_int_equal(mtime("Book ideas.md"), NOW - 2 * 86400);
}

/****************************************************************************
 * Name: test_notesapp_new_discard
 *
 * Description:
 *   Options > New note: typed, saved at a pause as a note of its own;
 *   Cancel asks with a new note's words; Discard deletes its file, and the
 *   list comes back as it was.
 ****************************************************************************/

static void new_option(void)
{
  choose(0, NOTESAPP_OPT_NEW);
}

static void pause_shopping(void)
{
  assert_int_equal(g_screen.screen, NOTESAPP_NOTE);
  assert_string_equal(g_screen.title, "New note");
  assert_int_equal(g_place.token.size, NOTESAPP_PLACE_HEAD);
  assert_int_equal(g_place.token.bytes[0], NOTESAPP_PLACE_NEW);
  edited(PNUT_UI_EDITED_WHY_PAUSE, "Shopping\nmilk\n", true, 14);
}

static void cancel_new(void)
{
  assert_string_equal(file("Shopping.md"), "Shopping\nmilk\n");
  assert_int_equal(g_place.token.bytes[0], NOTESAPP_PLACE_EDIT);
  back_from(NOTESAPP_NOTE, true);
}

static void discard_new(void)
{
  assert_int_equal(g_sheets, 1);
  assert_string_equal(g_sheet.content.confirm.question,
                      "Discard this note?");
  assert_string_equal(g_sheet.content.confirm.detail,
                      "What you wrote isn\xe2\x80\x99t kept.");
  input(NOTESAPP_SHEET, PNUT_UI_INPUT_ACTION_CONFIRMED, 0, 0);
}

static void test_notesapp_new_discard(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, new_option },
    { 400, pause_shopping },
    { 600, cancel_new },
    { 700, discard_new },
    { 1000, NULL },
  };

  three();
  run(steps, 5);
  assert_false(there("Shopping.md"));
  assert_int_equal(g_screen.screen, NOTESAPP_LIST);
  assert_int_equal(g_screen.content.list.count, 3);
  assert_string_equal(row_at(1)->title, "Q3 figures, for Tomek");
}

/****************************************************************************
 * Name: test_notesapp_new_done
 *
 * Description:
 *   A new note, Done: saved, then read under its first line; Back: the
 *   list with it, the newest after the pinned one, focused.
 ****************************************************************************/

static void done_shopping(void)
{
  edited(PNUT_UI_EDITED_WHY_DONE, "Shopping\nmilk\n", true, 14);
}

static void back_shopping(void)
{
  assert_int_equal(g_screen.screen, NOTESAPP_READ);
  assert_string_equal(g_screen.title, "Shopping");
  assert_string_equal(g_down, "Shopping\nmilk\n");
  input(NOTESAPP_READ, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static void test_notesapp_new_done(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, new_option },
    { 400, done_shopping },
    { 600, back_shopping },
    { 900, NULL },
  };

  three();
  run(steps, 4);
  assert_string_equal(file("Shopping.md"), "Shopping\nmilk\n");
  assert_int_equal(g_screen.screen, NOTESAPP_LIST);
  assert_int_equal(g_screen.content.list.count, 4);
  assert_string_equal(row_at(1)->title, "Shopping");
  assert_int_equal(g_screen.focus, row_at(1)->id);
}

/****************************************************************************
 * Name: test_notesapp_new_blank
 *
 * Description:
 *   A new note of spaces alone, Done: nothing kept, the list again.
 ****************************************************************************/

static void done_blank(void)
{
  edited(PNUT_UI_EDITED_WHY_DONE, "  \n ", true, 4);
}

static void test_notesapp_new_blank(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, new_option },
    { 400, done_blank },
    { 700, NULL },
  };

  DIR *dir;
  struct dirent *de;
  int n = 0;

  three();
  run(steps, 3);
  assert_int_equal(g_screen.screen, NOTESAPP_LIST);
  assert_int_equal(g_screen.content.list.count, 3);
  dir = opendir(g_dir);
  assert_non_null(dir);
  while ((de = readdir(dir)) != NULL)
    {
      n += de->d_name[0] != '.';
    }

  closedir(dir);
  assert_int_equal(n, 3);
}

/****************************************************************************
 * Name: test_notesapp_stop_saves
 *
 * Description:
 *   The text sent up as the app is stopped (the Editor's before Stop):
 *   read and saved before the app leaves.
 ****************************************************************************/

static void stop_typing(void)
{
  edited(PNUT_UI_EDITED_WHY_LEAVING, "Book ideas\nA dog who sings\n", true,
         5);
  event(PNUT_UI_EVENT_STOP_TAG);
}

static void test_notesapp_stop_saves(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_book },
    { 400, edit },
    { 500, stop_typing },
    { 900, NULL },
  };

  three();
  run(steps, 4);
  assert_int_equal(g_leaves, 1);
  assert_string_equal(file("Book ideas.md"),
                      "Book ideas\nA dog who sings\n");
  assert_int_equal(g_place.token.bytes[0], NOTESAPP_PLACE_EDIT);
  assert_int_equal(g_place.token.bytes[1], 5);
}

/****************************************************************************
 * Name: test_notesapp_edited_twice
 *
 * Description:
 *   A second text sent up while the first is read: the newest is saved,
 *   last.
 ****************************************************************************/

static void twice(void)
{
  edited(PNUT_UI_EDITED_WHY_PAUSE, "Book ideas\nOne\n", true, 3);
  edited(PNUT_UI_EDITED_WHY_PAUSE, "Book ideas\nOne, two\n", true, 8);
}

static void test_notesapp_edited_twice(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_book },
    { 400, edit },
    { 500, twice },
    { 800, NULL },
  };

  three();
  run(steps, 4);
  assert_string_equal(file("Book ideas.md"), "Book ideas\nOne, two\n");
  assert_int_equal(g_place.token.bytes[1], 8);
}

/****************************************************************************
 * Name: test_notesapp_read_retry
 *
 * Description:
 *   A text past one chunk, sent up after a pause, whose reading back fails
 *   after its first chunk (a timeout, say): read once more from its start,
 *   and saved.
 ****************************************************************************/

static char g_long_a[5012];
static char g_long_b[5012];

static void longs(void)
{
  memset(g_long_a, 'a', sizeof(g_long_a) - 1);
  memcpy(g_long_a, "Book ideas\n", 11);
  memset(g_long_b, 'b', sizeof(g_long_b) - 1);
  memcpy(g_long_b, "Book ideas\n", 11);
  assert_true(strlen(g_long_b) > EDTEXT_CHUNK);
}

static void pause_long_a(void)
{
  edited(PNUT_UI_EDITED_WHY_PAUSE, g_long_a, true, 20);
}

static void pause_long_b(int fails)
{
  assert_string_equal(file("Book ideas.md"), g_long_a);
  g_read_starts = 0;
  g_read_fails = fails;
  edited(PNUT_UI_EDITED_WHY_PAUSE, g_long_b, true, 30);
}

static void pause_long_b_fails_once(void)
{
  pause_long_b(1);
}

static void test_notesapp_read_retry(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_book },
    { 400, edit },
    { 500, pause_long_a },
    { 700, pause_long_b_fails_once },
    { 900, NULL },
  };

  three();
  longs();
  run(steps, 5);
  assert_int_equal(g_read_fails, 0);
  assert_int_equal(g_read_starts, 2);
  assert_string_equal(file("Book ideas.md"), g_long_b);
  assert_int_equal(g_place.token.bytes[1], 30);
}

/****************************************************************************
 * Name: test_notesapp_read_fails
 *
 * Description:
 *   The same text failing again: read once more only.  What was read
 *   before is kept whole: shown again, the Editor has the text last read
 *   and saved, not a part of the other over it; the file is untouched,
 *   and Stop leaves.
 ****************************************************************************/

static void pause_long_b_fails(void)
{
  pause_long_b(99);
}

static void hide_show(void)
{
  g_shows = 0;
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

static void shown_long_a(void)
{
  assert_int_equal(g_shows, 1);
  assert_int_equal(g_screen.screen, NOTESAPP_NOTE);
  assert_int_equal(g_screen.content.editor.size, strlen(g_long_a));
  assert_string_equal(g_down, g_long_a);
  assert_true(g_screen.content.editor.has_cursor);
  assert_int_equal(g_screen.content.editor.cursor, 20);
  event(PNUT_UI_EVENT_STOP_TAG);
}

static void test_notesapp_read_fails(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_book },
    { 400, edit },
    { 500, pause_long_a },
    { 700, pause_long_b_fails },
    { 900, hide_show },
    { 1100, shown_long_a },
    { 1300, NULL },
  };

  three();
  longs();
  run(steps, 7);
  assert_int_equal(g_read_starts, 2);
  assert_string_equal(file("Book ideas.md"), g_long_a);
  assert_int_equal(g_leaves, 1);
}

/****************************************************************************
 * Name: test_notesapp_shown_editing
 *
 * Description:
 *   Hidden while typed (its text sent up first), then Shown: the Editor
 *   again with that text, typing where it was.  Cancel, nothing typed
 *   since: Discard asked all the same, the note saved since it was opened.
 ****************************************************************************/

static void hide_typing(void)
{
  edited(PNUT_UI_EDITED_WHY_LEAVING, "Book ideas\nA fox\n", true, 9);
  event(PNUT_UI_EVENT_HIDDEN_TAG);
}

static void show_typing(void)
{
  g_shows = 0;
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

static void cancel_shown(void)
{
  assert_int_equal(g_shows, 1);
  assert_int_equal(g_screen.screen, NOTESAPP_NOTE);
  assert_string_equal(g_down, "Book ideas\nA fox\n");
  assert_true(g_screen.content.editor.has_cursor);
  assert_int_equal(g_screen.content.editor.cursor, 9);
  back_from(NOTESAPP_NOTE, false);
}

static void test_notesapp_shown_editing(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_book },
    { 400, edit },
    { 500, hide_typing },
    { 700, show_typing },
    { 900, cancel_shown },
    { 1100, NULL },
  };

  three();
  run(steps, 6);
  assert_int_equal(g_sheets, 1);
  assert_string_equal(g_sheet.content.confirm.question,
                      "Discard your changes?");
}

/****************************************************************************
 * Name: test_notesapp_resume_*
 *
 * Description:
 *   Started again with its place: the note typed, where typing was; the
 *   note read; a note gone since: the list.
 ****************************************************************************/

static void token(uint8_t mode, uint32_t cursor, FAR const char *name)
{
  g_reason = PNUT_UI_WELCOME_REASON_RESUMED;
  g_token[0] = mode;
  g_token[1] = (uint8_t)cursor;
  g_token[2] = (uint8_t)(cursor >> 8);
  g_token[3] = (uint8_t)(cursor >> 16);
  g_token[4] = (uint8_t)(cursor >> 24);
  memcpy(g_token + NOTESAPP_PLACE_HEAD, name, strlen(name));
  g_token_len = NOTESAPP_PLACE_HEAD + strlen(name);
}

static void test_notesapp_resume_edit(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, NULL },
  };

  three();
  token(NOTESAPP_PLACE_EDIT, 7, "Book ideas.md");
  run(steps, 1);
  assert_int_equal(g_shows, 1);
  assert_int_equal(g_screen.screen, NOTESAPP_NOTE);
  assert_string_equal(g_screen.title, "Editing");
  assert_true(g_screen.content.editor.has_cursor);
  assert_int_equal(g_screen.content.editor.cursor, 7);
  assert_string_equal(g_down, BOOK);
}

static void test_notesapp_resume_read(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, NULL },
  };

  three();
  token(NOTESAPP_PLACE_READ, UINT32_MAX, "Book ideas.md");
  run(steps, 1);
  assert_int_equal(g_shows, 1);
  assert_int_equal(g_screen.screen, NOTESAPP_READ);
  assert_string_equal(g_screen.title, "Book ideas");
  assert_string_equal(g_down, BOOK);
}

static void test_notesapp_resume_gone(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, NULL },
  };

  three();
  token(NOTESAPP_PLACE_EDIT, 7, "Gone since.md");
  run(steps, 1);
  assert_int_equal(g_sheets, 0);
  assert_int_equal(g_screen.screen, NOTESAPP_LIST);
  assert_int_equal(g_screen.content.list.count, 3);
}

/****************************************************************************
 * Name: test_notesapp_no_room
 *
 * Description:
 *   A text that would pass all notes' 256 KB: not saved, said under the
 *   Editor; Done then stays in it.  A save that fits again clears the
 *   line.
 ****************************************************************************/

static char g_big[13000];

static void pause_big(void)
{
  edited(PNUT_UI_EDITED_WHY_PAUSE, g_big, true, 3);
}

static void done_big(void)
{
  assert_int_equal(g_updates, 1);
  assert_int_equal(g_update.screen, NOTESAPP_NOTE);
  assert_int_equal(g_update.which_change, PNUT_UI_UPDATE_REQUEST_LINE_TAG);
  assert_string_equal(g_update.change.line, "Not saved: no room");
  g_shows = 0;
  edited(PNUT_UI_EDITED_WHY_DONE, g_big, true, 3);
}

static void pause_small(void)
{
  assert_int_equal(g_shows, 0);   /* Still in the Editor */
  assert_int_equal(g_updates, 2);
  edited(PNUT_UI_EDITED_WHY_PAUSE, "Book ideas\nShort again\n", true, 3);
}

static void test_notesapp_no_room(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_book },
    { 400, edit },
    { 500, pause_big },
    { 700, done_big },
    { 900, pause_small },
    { 1100, NULL },
  };

  static char filler[36001];
  char name[32];
  int i;

  three();
  memset(filler, 'x', sizeof(filler) - 1);
  for (i = 0; i < 7; i++)
    {
      snprintf(name, sizeof(name), "Filler %d.md", i);
      filler[0] = 'A' + i;
      put(name, filler, NOW - 3 * 86400 - i);
    }

  memset(g_big, 'y', sizeof(g_big) - 1);
  memcpy(g_big, "Book ideas\n", 11);
  run(steps, 6);
  assert_string_equal(file("Book ideas.md"), "Book ideas\nShort again\n");
  assert_int_equal(g_updates, 3);
  assert_string_equal(g_update.change.line, "");
  assert_int_equal(g_screen.screen, NOTESAPP_NOTE);
}

/****************************************************************************
 * Name: test_notesapp_too_big
 *
 * Description:
 *   A note over the Editor's 32 KB (written elsewhere): not opened, said
 *   over the list.
 ****************************************************************************/

static void open_first(void)
{
  input(NOTESAPP_LIST, PNUT_UI_INPUT_ACTION_ROW_OPENED, row_at(0)->id, 0);
}

static void test_notesapp_too_big(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_first },
    { 700, NULL },
  };

  static char text[40001];

  memset(text, 'z', sizeof(text) - 1);
  memcpy(text, "Huge\n", 5);
  put("Huge.md", text, NOW);
  run(steps, 2);
  assert_int_equal(g_sheets, 1);
  assert_string_equal(g_sheet.content.confirm.question,
                      "Couldn\xe2\x80\x99t open the note");
  assert_string_equal(g_sheet.content.confirm.detail,
                      "A note holds 32 KB at most.");
  assert_int_equal(g_screen.screen, NOTESAPP_LIST);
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
    cmocka_unit_test_setup_teardown(test_notesapp_edit, setup, teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_done_late, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_done_late_pause, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_done_late_edit, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_late_not_saved, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_done_pinned, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_back_clean, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_discard, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_discard_late, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_discard_late_read, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_back_late, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_new_discard, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_new_done, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_new_blank, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_stop_saves, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_edited_twice, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_read_retry, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_read_fails, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_shown_editing, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_resume_edit, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_resume_read, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_resume_gone, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_no_room, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notesapp_too_big, setup,
                                    teardown),
  };

  return cmocka_run_group_tests_name("notesapp", tests, NULL, NULL);
}
