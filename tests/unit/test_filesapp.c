/****************************************************************************
 * pnut-os/tests/unit/test_filesapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Files app (RFC 0037) against a fake system UI, over a card in a
 * folder of the test's, its state on a storage topic of the test's: what
 * it shows, renames and deletes for what the owner does.  Made-up files
 * only.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <dirent.h>
#include <errno.h>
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
#include <pnut/worker.h>

#include "filesapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NOW           1790078820  /* 2026-09-22 14:07 in Warsaw */
#define WARSAW        "CET-1CEST,M3.5.0,M10.5.0/3"
#define CARD_MB       61035       /* A 64 GB card */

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

static char g_run[] = "/tmp/pnut-filesapp-XXXXXX";
static char g_card[sizeof(g_run) + 8];
static FAR struct pnut_loop_s *g_loop;
static struct filesapp_s *g_app;

/* The topics the test gives: the card's state, the owner's zone */

static FAR struct pnut_publisher_s *g_storage;
static FAR struct pnut_publisher_s *g_time;
static int g_volume_state;
static bool g_publish;

/* The fake system UI: what the app sent */

static struct pnut_ui_server_s g_ui;
static struct pnut_stream_s g_stream;
static bool g_streaming;
static pnut_ui_show_request_t g_show;     /* The last Show */
static pnut_ui_show_request_t g_screen;   /* ... of a screen */
static int g_shows;
static int g_sheets;
static pnut_ui_show_request_t g_sheet;    /* The last sheet */
static int g_busy_sheets;
static int g_busy_screens;
static pnut_ui_rows_request_t g_rows;
static int g_nrows;
static int g_leaves;

/* The Editor's text written down after its Show (Text) */

static char g_down[FILES_TEXT_MAX + 1];
static size_t g_down_len;
static uint32_t g_down_size;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static time_t fake_now(FAR time_t *t)
{
  return NOW;
}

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

  assert_int_equal(in->level, 4);
  assert_int_equal(pnut_ui_open_accept(server, req, &g_stream, ui_ready,
                                       ui_closed, NULL), 0);
  g_streaming = true;
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_WELCOME_TAG;
  ev.kind.welcome.level = 4;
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
  bool busy = in->which_content == PNUT_UI_SHOW_REQUEST_BUSY_TAG;

  if (in->sheet)
    {
      g_sheets++;
      g_busy_sheets += busy ? 1 : 0;
      g_sheet = *in;
    }
  else
    {
      g_busy_screens += busy ? 1 : 0;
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
  ui_ok(req, pnut_ui_text_reply);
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
  .text    = ui_text,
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
  ev.kind.page.screen = FILESAPP_FOLDER;
  ev.kind.page.first = first;
  push(&ev);
}

static void text(FAR const char *t)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_TEXT_TAG;
  ev.kind.text.screen = FILESAPP_RENAME;
  ev.kind.text.row = FILESAPP_NAME_ROW;
  strlcpy(ev.kind.text.text, t, sizeof(ev.kind.text.text));
  push(&ev);
}

/* The card's state, on the storage topic */

static void publish_card(int state)
{
  pnut_storage_info_t info;

  memset(&info, 0, sizeof(info));
  info.volumes_count = 1;
  strlcpy(info.volumes[0].name, FILES_VOLUME,
          sizeof(info.volumes[0].name));
  strlcpy(info.volumes[0].path, FILES_ROOT, sizeof(info.volumes[0].path));
  info.volumes[0].state = state;
  info.volumes[0].size_mb = state == PNUT_STORAGE_VOLUME_STATE_MOUNTED ?
                            CARD_MB : 0;
  assert_int_equal(pnut_storage_info_publish(g_storage, &info), 0);
}

/* The card's files, as a computer would write them, at a time: the
 * time on the card, its wall time, as NuttX's FAT reads it (as if UTC)
 */

static void put(FAR const char *name, size_t size, time_t mtime)
{
  char path[sizeof(g_card) + FILES_PATH_MAX];
  struct timespec ts[2];
  FILE *f;

  snprintf(path, sizeof(path), "%s/%s", g_card, name);
  f = fopen(path, "w");
  assert_non_null(f);
  while (size-- > 0)
    {
      fputc('x', f);
    }

  fclose(f);
  ts[0].tv_sec  = mtime;
  ts[0].tv_nsec = 0;
  ts[1] = ts[0];
  assert_int_equal(utimensat(AT_FDCWD, path, ts, 0), 0);
}

/* A text file on the card */

static void put_text(FAR const char *name, FAR const char *text)
{
  char path[sizeof(g_card) + FILES_PATH_MAX];
  FILE *f;

  snprintf(path, sizeof(path), "%s/%s", g_card, name);
  f = fopen(path, "w");
  assert_non_null(f);
  fputs(text, f);
  fclose(f);
}

static void folder(FAR const char *name)
{
  char path[sizeof(g_card) + FILES_PATH_MAX];

  snprintf(path, sizeof(path), "%s/%s", g_card, name);
  assert_int_equal(mkdir(path, 0700), 0);
}

static bool there(FAR const char *name)
{
  char path[sizeof(g_card) + FILES_PATH_MAX];
  struct stat st;

  snprintf(path, sizeof(path), "%s/%s", g_card, name);
  return stat(path, &st) == 0;
}

/* F2's Maps, at the card's root: two folders, three files, one of them
 * from last year, a hidden name
 */

static void card(void)
{
  folder("tatry");
  put("tatry/zakopane-2.gpx", 1200, 1790000000);
  folder("Beskidy");
  put("zakopane.gpx", 41000, 1790000000);       /* Mon 21 Sep 14:13 */
  put("README.txt", 2048, 1758800000);          /* 25 Sep 2025 */
  put("track-2026-09-27.gpx", 84000, 1790200000);
  put(".DS_Store", 6, 1790000000);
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
  pnut_time_change_t tc;
  int i;

  pnut_loop_defaults(&config);
  config.rundir = g_run;
  config.timers = 64;
  config.workers = 1;
  config.jobs = 4;
  config.stacksize = 65536;
  assert_int_equal(pnut_loop_create(&config, &g_loop), 0);
  assert_int_equal(pnut_ui_serve(g_loop, FILESAPP_UI, 0, &g_ui_handlers,
                                 NULL, &g_ui), 0);
  assert_int_equal(pnut_storage_info_advertise(g_loop, &g_storage), 0);
  assert_int_equal(pnut_time_change_advertise(g_loop, &g_time), 0);
  memset(&tc, 0, sizeof(tc));
  strlcpy(tc.zone, "Europe/Warsaw", sizeof(tc.zone));
  strlcpy(tc.rule, WARSAW, sizeof(tc.rule));
  tc.seq = 1;
  assert_int_equal(pnut_time_change_publish(g_time, &tc), 0);
  if (g_publish)
    {
      publish_card(g_volume_state);
    }

  filesapp_init(g_app, g_card);
  g_app->now = fake_now;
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
  strcpy(g_run, "/tmp/pnut-filesapp-XXXXXX");
  assert_non_null(mkdtemp(g_run));
  snprintf(g_card, sizeof(g_card), "%s/sd0", g_run);
  assert_int_equal(mkdir(g_card, 0700), 0);
  g_app = calloc(1, sizeof(*g_app));
  assert_non_null(g_app);

  /* A test that failed left its stream open: a fresh one for the next */

  memset(&g_stream, 0, sizeof(g_stream));
  g_streaming = false;
  g_shows = g_sheets = g_nrows = g_leaves = 0;
  g_busy_sheets = g_busy_screens = 0;
  g_volume_state = PNUT_STORAGE_VOLUME_STATE_MOUNTED;
  g_publish = true;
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

/* The screen's row at a place */

static FAR const pnut_ui_row_t *row_at(int n)
{
  assert_int_equal(g_screen.which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_true(n < g_screen.content.list.rows_count);
  return &g_screen.content.list.rows[n];
}

static void open_row(int n)
{
  input(g_screen.screen, PNUT_UI_INPUT_ACTION_ROW_OPENED, row_at(n)->id,
        0);
}

static void choose(int n, uint32_t option)
{
  input(FILESAPP_FOLDER, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, row_at(n)->id,
        option);
}

static void back(void)
{
  input(g_screen.screen, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static void open_card(void)
{
  assert_int_equal(g_screen.screen, FILESAPP_VOLUMES);
  open_row(0);
}

static void confirmed(void)
{
  input(FILESAPP_SHEET, PNUT_UI_INPUT_ACTION_CONFIRMED, 0, 0);
}

static void cancelled(void)
{
  input(FILESAPP_SHEET, PNUT_UI_INPUT_ACTION_CANCELLED, 0, 0);
}

static void stop(void)
{
  event(PNUT_UI_EVENT_STOP_TAG);
}

static FAR const char *item(int n)
{
  assert_int_equal(g_screen.which_content,
                   PNUT_UI_SHOW_REQUEST_DETAIL_TAG);
  assert_true(n < g_screen.content.detail.items_count);
  return g_screen.content.detail.items[n].value.text;
}

/****************************************************************************
 * Name: test_filesapp_volumes
 *
 * Description:
 *   Opened: Files (F1, choice 3A), the SD card's one row.  Before the
 *   storage topic says anything, "Not in"; mounted, its size, and it
 *   opens; Back: the app leaves.
 ****************************************************************************/

static void before_card(void)
{
  assert_int_equal(g_screen.screen, FILESAPP_VOLUMES);
  assert_string_equal(g_screen.title, "Files");
  assert_int_equal(g_screen.content.list.count, 1);
  assert_string_equal(row_at(0)->title, "SD card");
  assert_string_equal(row_at(0)->lead, "sd-card");
  assert_string_equal(row_at(0)->detail, "Not in");
  assert_int_equal(row_at(0)->trailer, PNUT_UI_ROW_TRAILER_NONE);
  publish_card(PNUT_STORAGE_VOLUME_STATE_MOUNTED);
}

static void mounted(void)
{
  assert_string_equal(row_at(0)->detail, "64 GB");
  assert_int_equal(row_at(0)->trailer, PNUT_UI_ROW_TRAILER_CHEVRON);
  back();
}

static void test_filesapp_volumes(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, before_card },
    { 500, mounted },
    { 800, NULL },
  };

  g_publish = false;
  run(steps, 3);
  assert_int_equal(g_leaves, 1);
}

/****************************************************************************
 * Name: test_filesapp_folder
 *
 * Description:
 *   The card's root (F2): folders first, then files by name, letters'
 *   case aside, a hidden name left out; a folder says Folder, a file its
 *   day (this year's with its weekday, last year's with its year) and
 *   its size; Options Rename, Details, Delete.
 ****************************************************************************/

static void test_filesapp_folder(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_card },
    { 700, NULL },
  };

  card();
  run(steps, 2);
  assert_int_equal(g_screen.screen, FILESAPP_FOLDER);
  assert_string_equal(g_screen.title, "SD card");
  assert_int_equal(g_screen.content.list.count, 5);
  assert_int_equal(g_screen.content.list.rows_count, 5);
  assert_string_equal(row_at(0)->title, "Beskidy");
  assert_string_equal(row_at(0)->lead, "files");
  assert_string_equal(row_at(0)->detail, "Folder");
  assert_int_equal(row_at(0)->which_value, 0);
  assert_string_equal(row_at(1)->title, "tatry");
  assert_string_equal(row_at(2)->title, "README.txt");
  assert_string_equal(row_at(2)->lead, "file");
  assert_string_equal(row_at(2)->detail, "25 Sep 2025");
  assert_string_equal(row_at(2)->value.text, "2 kB");
  assert_string_equal(row_at(3)->title, "track-2026-09-27.gpx");
  assert_string_equal(row_at(3)->detail, "Wed 23 Sep");
  assert_string_equal(row_at(4)->title, "zakopane.gpx");
  assert_string_equal(row_at(4)->detail, "Mon 21 Sep");
  assert_string_equal(row_at(4)->value.text, "41 kB");
  assert_int_equal(g_screen.options_count, 3);
  assert_string_equal(g_screen.options[0].label, "Rename");
  assert_string_equal(g_screen.options[0].letter, "r");
  assert_string_equal(g_screen.options[1].label, "Details");
  assert_string_equal(g_screen.options[1].letter, "i");
  assert_string_equal(g_screen.options[2].label, "Delete");
  assert_string_equal(g_screen.options[2].letter, "x");
}

/****************************************************************************
 * Name: test_filesapp_browse
 *
 * Description:
 *   A folder opened: its place as the title; Back: the folder above,
 *   focused on the one left; Back: the volumes; Back: the app leaves.
 ****************************************************************************/

static void open_tatry(void)
{
  open_row(1);
}

static void in_tatry(void)
{
  assert_string_equal(g_screen.title, "SD card \xc2\xbb tatry");
  assert_string_equal(row_at(0)->title, "zakopane-2.gpx");
  back();
}

static void at_root(void)
{
  assert_string_equal(g_screen.title, "SD card");
  assert_int_equal(g_screen.focus, row_at(1)->id);
  back();
}

static void at_volumes(void)
{
  assert_int_equal(g_screen.screen, FILESAPP_VOLUMES);
  back();
}

static void test_filesapp_browse(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_card },
    { 500, open_tatry },
    { 700, in_tatry },
    { 900, at_root },
    { 1100, at_volumes },
    { 1300, NULL },
  };

  card();
  run(steps, 6);
  assert_int_equal(g_leaves, 1);
}

/****************************************************************************
 * Name: test_filesapp_pages
 *
 * Description:
 *   25 files: 20 rows, the other 5 a page the system UI asks for, with
 *   their sizes.
 ****************************************************************************/

static void ask_page(void)
{
  assert_int_equal(g_screen.content.list.count, 25);
  assert_int_equal(g_screen.content.list.rows_count, 20);
  page(20);
}

static void test_filesapp_pages(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_card },
    { 600, ask_page },
    { 900, NULL },
  };

  char name[32];
  int i;

  for (i = 0; i < 25; i++)
    {
      snprintf(name, sizeof(name), "track-%02d.gpx", i);
      put(name, 1000 + i, NOW - i * 60);
    }

  run(steps, 3);
  assert_int_equal(g_nrows, 1);
  assert_int_equal(g_rows.screen, FILESAPP_FOLDER);
  assert_int_equal(g_rows.first, 20);
  assert_int_equal(g_rows.rows_count, 5);
  assert_string_equal(g_rows.rows[4].title, "track-24.gpx");
  assert_string_equal(g_rows.rows[4].value.text, "1 kB");
  assert_string_equal(g_rows.rows[4].detail, "Tue 22 Sep");
}

/****************************************************************************
 * Name: test_filesapp_states
 *
 * Description:
 *   No card: F1 says "Not in", and opened, "No SD card"; Back: F1.  A
 *   card it can't read: "Can't read", then "Can't read this card".  A
 *   card mounted whose root is gone: "No SD card", and F1 says so after.
 ****************************************************************************/

static void no_card(void)
{
  assert_string_equal(row_at(0)->detail, "Not in");
  open_row(0);
}

static void no_card_opened(void)
{
  assert_int_equal(g_screen.screen, FILESAPP_FOLDER);
  assert_int_equal(g_screen.which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  assert_string_equal(g_screen.content.empty.heading, "No SD card");
  assert_string_equal(g_screen.content.empty.text,
                      "Put a card in and restart the phone. It looks for "
                      "a card only as it starts.");
  assert_string_equal(g_screen.content.empty.icon, "sd-card");
  assert_true(g_screen.middle_off);
  assert_int_equal(g_screen.options_count, 0);
  back();
}

static void test_filesapp_no_card(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, no_card },
    { 500, no_card_opened },
    { 700, NULL },
  };

  g_volume_state = PNUT_STORAGE_VOLUME_STATE_ABSENT;
  run(steps, 3);
  assert_int_equal(g_screen.screen, FILESAPP_VOLUMES);
}

static void cant_read(void)
{
  assert_string_equal(row_at(0)->detail, "Can\xe2\x80\x99t read");
  open_row(0);
}

static void test_filesapp_cant_read(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, cant_read },
    { 600, NULL },
  };

  g_volume_state = PNUT_STORAGE_VOLUME_STATE_UNSUPPORTED;
  run(steps, 2);
  assert_string_equal(g_screen.content.empty.heading,
                      "Can\xe2\x80\x99t read this card");
  assert_string_equal(g_screen.content.empty.text,
                      "It isn\xe2\x80\x99t FAT, or it failed. Files never "
                      "formats a card.");
}

static void card_gone(void)
{
  assert_string_equal(g_screen.content.empty.heading, "No SD card");
  back();
}

static void test_filesapp_card_gone(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_card },
    { 600, card_gone },
    { 800, NULL },
  };

  assert_int_equal(rmdir(g_card), 0);
  run(steps, 3);
  assert_int_equal(g_screen.screen, FILESAPP_VOLUMES);
  assert_string_equal(row_at(0)->detail, "Not in");
}

/****************************************************************************
 * Name: test_filesapp_empty
 *
 * Description:
 *   An empty folder: "Empty folder".  A folder gone between its listing
 *   and its opening: "Can't open this folder"; Back: the folder above.
 ****************************************************************************/

static void open_beskidy(void)
{
  open_row(0);
}

static void beskidy_empty(void)
{
  assert_string_equal(g_screen.title, "SD card \xc2\xbb Beskidy");
  assert_int_equal(g_screen.which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  assert_string_equal(g_screen.content.empty.heading, "Empty folder");
  assert_string_equal(g_screen.content.empty.text,
                      "Copy files here from a computer.");
  assert_string_equal(g_screen.content.empty.icon, "files");
  back();
}

static void tatry_gone(void)
{
  char cmd[128];

  assert_string_equal(g_screen.title, "SD card");
  snprintf(cmd, sizeof(cmd), "rm -rf %s/tatry", g_card);
  assert_int_equal(system(cmd), 0);
  open_row(1);
}

static void tatry_cant_open(void)
{
  assert_string_equal(g_screen.content.empty.heading,
                      "Can\xe2\x80\x99t open this folder");
  assert_string_equal(g_screen.content.empty.text,
                      "It may have been removed. Go back and try again.");
  back();
}

static void test_filesapp_empty(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_card },
    { 500, open_beskidy },
    { 700, beskidy_empty },
    { 900, tatry_gone },
    { 1100, tatry_cant_open },
    { 1300, NULL },
  };

  card();
  run(steps, 6);
  assert_string_equal(g_screen.title, "SD card");
  assert_int_equal(g_screen.content.list.count, 4);
}

/****************************************************************************
 * Name: test_filesapp_details
 *
 * Description:
 *   Details of a file, from Options and by opening it (choice 2A): Kind,
 *   Size, Modified as the card says it, Where; Options Rename, Delete;
 *   Back: the folder, focused on it.  A folder's: no Size.
 ****************************************************************************/

static void details_zakopane(void)
{
  choose(4, FILESAPP_OPT_DETAILS);
}

static void zakopane_details(void)
{
  assert_int_equal(g_screen.screen, FILESAPP_DETAILS);
  assert_string_equal(g_screen.title, "zakopane.gpx");
  assert_int_equal(g_screen.content.detail.items_count, 4);
  assert_string_equal(g_screen.content.detail.items[0].label, "Kind");
  assert_string_equal(item(0), "File");
  assert_string_equal(item(1), "41 kB");
  assert_string_equal(item(2), "Mon 21 Sep 2026, 14:13");
  assert_string_equal(g_screen.content.detail.items[3].label, "Where");
  assert_string_equal(item(3), "SD card");
  assert_int_equal(g_screen.options_count, 2);
  assert_string_equal(g_screen.options[0].label, "Rename");
  assert_string_equal(g_screen.options[1].label, "Delete");
  assert_true(g_screen.middle_off);
  back();
}

static void open_readme(void)
{
  assert_int_equal(g_screen.focus, row_at(4)->id);
  open_row(2);
}

/* A text file: read in the Editor (choice 2B) */

static void readme_details(void)
{
  assert_int_equal(g_screen.screen, FILESAPP_TEXT);
  assert_string_equal(g_screen.title, "README.txt");
  assert_int_equal(g_screen.which_content, PNUT_UI_SHOW_REQUEST_EDITOR_TAG);
  assert_true(g_screen.content.editor.read_only);
  assert_int_equal(g_screen.content.editor.size, 2048);
  assert_int_equal(g_down_len, 2048);
  back();
}

static void details_tatry(void)
{
  choose(1, FILESAPP_OPT_DETAILS);
}

static void test_filesapp_details(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_card },
    { 500, details_zakopane },
    { 700, zakopane_details },
    { 900, open_readme },
    { 1100, readme_details },
    { 1300, details_tatry },
    { 1500, NULL },
  };

  card();
  run(steps, 7);
  assert_string_equal(g_screen.title, "tatry");
  assert_int_equal(g_screen.content.detail.items_count, 3);
  assert_string_equal(item(0), "Folder");
  assert_string_equal(g_screen.content.detail.items[1].label, "Modified");
}

/****************************************************************************
 * Name: test_filesapp_text
 *
 * Description:
 *   A text file opened (choice 2B: .txt, .md, .csv, .log, letters' case
 *   aside): read whole, then shown in the Editor's read-only mode, titled
 *   by its name, no primary action, its text written down as the card
 *   holds it but for its lines' ends ("\r\n" made "\n"); Shown: shown
 *   again; Back: the folder, focused on it.  One over 32 KB: its Details.
 ****************************************************************************/

#define TRIP     "# Trip\r\nDay one: Morskie Oko\r\n- [x] map\r\n"
#define TRIP_LF  "# Trip\nDay one: Morskie Oko\n- [x] map\n"

static void open_trip(void)
{
  assert_string_equal(row_at(4)->title, "trip.MD");
  open_row(4);
}

static void trip_shown(void)
{
  assert_int_equal(g_screen.screen, FILESAPP_TEXT);
  assert_string_equal(g_screen.title, "trip.MD");
  assert_true(g_screen.content.editor.read_only);
  assert_string_equal(g_screen.middle, "");
  assert_int_equal(g_screen.options_count, 0);
  assert_string_equal(g_down, TRIP_LF);
  g_shows = 0;
  g_down[0] = '\0';
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

static void trip_back(void)
{
  assert_int_equal(g_shows, 1);
  assert_int_equal(g_screen.screen, FILESAPP_TEXT);
  assert_string_equal(g_down, TRIP_LF);
  back();
}

static void open_big(void)
{
  assert_int_equal(g_screen.screen, FILESAPP_FOLDER);
  assert_int_equal(g_screen.focus, row_at(4)->id);
  assert_string_equal(row_at(0)->title, "big.log");
  open_row(0);
}

static void big_details(void)
{
  assert_int_equal(g_screen.screen, FILESAPP_DETAILS);
  assert_string_equal(g_screen.title, "big.log");
  assert_string_equal(item(1), "40 kB");
  back();
}

static void open_csv(void)
{
  assert_string_equal(row_at(1)->title, "data.CSV");
  open_row(1);
}

static void test_filesapp_text(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_card },
    { 500, open_trip },
    { 700, trip_shown },
    { 800, trip_back },
    { 1000, open_big },
    { 1200, big_details },
    { 1400, open_csv },
    { 1600, NULL },
  };

  put("big.log", 40000, NOW);
  put_text("data.CSV", "when,where\n2026-09-21,Zakopane\n");
  put_text("trip.MD", TRIP);
  put("route.gpx", 100, NOW);
  put_text("tatry.txt", "");
  run(steps, 8);
  assert_int_equal(g_screen.screen, FILESAPP_TEXT);
  assert_string_equal(g_screen.title, "data.CSV");
  assert_string_equal(g_down, "when,where\n2026-09-21,Zakopane\n");
}

/****************************************************************************
 * Name: test_filesapp_rename
 *
 * Description:
 *   Rename: a Form with the name; a name taken by a folder, said, nothing
 *   changed; one not allowed, said; a new one: renamed, the folder read
 *   again focused on it.  The same name: nothing.
 ****************************************************************************/

static void rename_zakopane(void)
{
  choose(4, FILESAPP_OPT_RENAME);
}

static void rename_form(void)
{
  assert_int_equal(g_screen.screen, FILESAPP_RENAME);
  assert_string_equal(g_screen.title, "Rename");
  assert_int_equal(g_screen.which_content, PNUT_UI_SHOW_REQUEST_FORM_TAG);
  assert_int_equal(g_screen.content.form.rows_count, 1);
  assert_int_equal(g_screen.content.form.rows[0].id, FILESAPP_NAME_ROW);
  assert_int_equal(g_screen.content.form.rows[0].kind,
                   PNUT_UI_FORM_ROW_KIND_TEXT);
  assert_string_equal(g_screen.content.form.rows[0].label, "Name");
  assert_string_equal(g_screen.content.form.rows[0].value.text,
                      "zakopane.gpx");
  g_sheets = 0;
  text("zakopane.gpx");
  text("tatry");
}

static void taken(void)
{
  assert_int_equal(g_sheets, 1);
  assert_string_equal(g_sheet.content.confirm.question, "Name taken");
  assert_string_equal(g_sheet.content.confirm.detail,
                      "A folder named tatry is already here.");
  assert_string_equal(g_sheet.content.confirm.confirm, "OK");
  assert_true(there("zakopane.gpx"));
  confirmed();
  text("a/b.gpx");
}

static void not_allowed(void)
{
  assert_int_equal(g_sheets, 2);
  assert_string_equal(g_sheet.content.confirm.question,
                      "Can\xe2\x80\x99t use this name");
  confirmed();
  text("Zakopane 2026.gpx");
}

static void test_filesapp_rename(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_card },
    { 500, rename_zakopane },
    { 700, rename_form },
    { 900, taken },
    { 1100, not_allowed },
    { 1400, NULL },
  };

  card();
  run(steps, 6);
  assert_false(there("zakopane.gpx"));
  assert_true(there("Zakopane 2026.gpx"));
  assert_int_equal(g_screen.screen, FILESAPP_FOLDER);
  assert_string_equal(row_at(4)->title, "Zakopane 2026.gpx");
  assert_int_equal(g_screen.focus, row_at(4)->id);
}

/****************************************************************************
 * Name: test_filesapp_delete
 *
 * Description:
 *   Delete asks first, naming the file; Cancel keeps it; Delete removes
 *   it, and the folder comes back focused on the name after it.
 ****************************************************************************/

static void ask_readme(void)
{
  g_sheets = 0;
  choose(2, FILESAPP_OPT_DELETE);
}

static void readme_cancel(void)
{
  assert_int_equal(g_sheets, 1);
  assert_true(g_sheet.sheet);
  assert_int_equal(g_sheet.screen, FILESAPP_SHEET);
  assert_string_equal(g_sheet.content.confirm.question,
                      "Delete README.txt?");
  assert_string_equal(g_sheet.content.confirm.detail,
                      "It is removed from the SD card. This "
                      "can\xe2\x80\x99t be undone.");
  assert_string_equal(g_sheet.content.confirm.confirm, "Delete");
  cancelled();
}

static void ask_readme_again(void)
{
  assert_true(there("README.txt"));
  choose(2, FILESAPP_OPT_DELETE);
}

static void test_filesapp_delete(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_card },
    { 500, ask_readme },
    { 600, readme_cancel },
    { 700, ask_readme_again },
    { 800, confirmed },
    { 1100, NULL },
  };

  card();
  run(steps, 6);
  assert_false(there("README.txt"));
  assert_int_equal(g_busy_sheets, 0);
  assert_int_equal(g_screen.content.list.count, 4);
  assert_string_equal(row_at(2)->title, "track-2026-09-27.gpx");
  assert_int_equal(g_screen.focus, row_at(2)->id);
}

/****************************************************************************
 * Name: test_filesapp_delete_folder
 *
 * Description:
 *   A folder: asked about with everything in it; deleted under Busy,
 *   which the owner may cancel; gone, its neighbours kept.
 ****************************************************************************/

static void ask_tatry(void)
{
  choose(1, FILESAPP_OPT_DELETE);
}

static void tatry_question(void)
{
  assert_string_equal(g_sheet.content.confirm.question,
                      "Delete the folder tatry and everything in it?");
  confirmed();
}

static void test_filesapp_delete_folder(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_card },
    { 500, ask_tatry },
    { 600, tatry_question },
    { 900, NULL },
  };

  card();
  run(steps, 4);
  assert_false(there("tatry"));
  assert_true(there("Beskidy"));
  assert_int_equal(g_busy_sheets, 1);
  assert_string_equal(g_sheet.content.busy.heading, "Deleting");
  assert_true(g_sheet.content.busy.cancel);
  assert_int_equal(g_screen.content.list.count, 4);
  assert_string_equal(row_at(1)->title, "README.txt");
}

/****************************************************************************
 * Name: test_filesapp_busy
 *
 * Description:
 *   A listing that waits longer than busy_ms (the worker held by another
 *   job): Busy, "Reading the card", then the folder.
 ****************************************************************************/

static void hold(FAR void *arg)
{
  usleep(600 * 1000);
}

static void held_open(void)
{
  g_app->busy_ms = 100;
  assert_int_equal(pnut_job_submit(g_loop, hold, NULL, NULL), 0);
  open_card();
}

static void reading(void)
{
  assert_int_equal(g_busy_screens, 1);
  assert_int_equal(g_screen.screen, FILESAPP_FOLDER);
  assert_string_equal(g_screen.title, "SD card");
  assert_string_equal(g_screen.content.busy.heading, "Reading the card");
  assert_false(g_screen.content.busy.cancel);
}

static void test_filesapp_busy(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, held_open },
    { 650, reading },
    { 1300, NULL },
  };

  card();
  run(steps, 3);
  assert_int_equal(g_busy_screens, 1);
  assert_int_equal(g_screen.which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_int_equal(g_screen.content.list.count, 5);
}

/****************************************************************************
 * Name: test_filesapp_shown
 *
 * Description:
 *   Shown again on a folder: read again (a file added meanwhile shows).
 *   A row of the older listing finds nothing.  Stop: the app leaves.
 ****************************************************************************/

static uint32_t g_kept;

static void add_and_show(void)
{
  g_kept = row_at(4)->id;
  put("added.txt", 10, NOW);
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

static void stale(void)
{
  assert_int_equal(g_screen.content.list.count, 6);
  g_sheets = 0;
  input(FILESAPP_FOLDER, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, g_kept,
        FILESAPP_OPT_DELETE);
}

static void test_filesapp_shown(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_card },
    { 500, add_and_show },
    { 700, stale },
    { 800, stop },
    { 1100, NULL },
  };

  card();
  run(steps, 5);
  assert_int_equal(g_sheets, 0);
  assert_int_equal(g_leaves, 1);
}

/****************************************************************************
 * Name: test_filesapp_delete_shown
 *
 * Description:
 *   Shown again while a folder is deleted (the worker held by another
 *   job, so the delete waits): the folder, and Busy over it again; then
 *   the folder read again without it.
 ****************************************************************************/

static void held_delete(void)
{
  assert_string_equal(g_sheet.content.confirm.question,
                      "Delete the folder tatry and everything in it?");
  assert_int_equal(pnut_job_submit(g_loop, hold, NULL, NULL), 0);
  confirmed();
}

static void shown_deleting(void)
{
  assert_int_equal(g_busy_sheets, 1);
  assert_true(there("tatry"));
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

static void deleting_again(void)
{
  assert_int_equal(g_busy_sheets, 2);
  assert_int_equal(g_screen.screen, FILESAPP_FOLDER);
  assert_int_equal(g_screen.content.list.count, 5);
}

static void test_filesapp_delete_shown(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_card },
    { 500, ask_tatry },
    { 600, held_delete },
    { 700, shown_deleting },
    { 800, deleting_again },
    { 1500, NULL },
  };

  card();
  run(steps, 6);
  assert_false(there("tatry"));
  assert_int_equal(g_screen.content.list.count, 4);
}

/****************************************************************************
 * Name: test_filesapp_left_delete
 *
 * Description:
 *   Back pressed while a page's sizes are read (the worker held by
 *   another job): the folder left still shows, and its rows act on
 *   nothing, as while a folder is listed.  Delete on one asks nothing,
 *   so nothing is deleted once the folder above is shown, though a name
 *   there is alike (x.txt in both).
 ****************************************************************************/

static void sub_card(void)
{
  folder("sub");
  put("sub/x.txt", 10, NOW);
  put("x.txt", 20, NOW);
}

static void open_sub(void)
{
  assert_string_equal(row_at(0)->title, "sub");
  open_row(0);
}

static void leave_sub(void)
{
  assert_string_equal(g_screen.title, "SD card \xc2\xbb sub");
  assert_string_equal(row_at(0)->title, "x.txt");
  g_kept = row_at(0)->id;
  g_sheets = 0;
  assert_int_equal(pnut_job_submit(g_loop, hold, NULL, NULL), 0);
  page(0);
  back();
}

static void choose_kept(uint32_t option)
{
  input(FILESAPP_FOLDER, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, g_kept,
        option);
}

static void left_delete(void)
{
  assert_int_equal(g_app->job, FILES_DETAILS);    /* Still being left */
  assert_true(g_app->want_set);
  choose_kept(FILESAPP_OPT_DELETE);
}

static void left_shown(void)
{
  assert_int_equal(g_screen.screen, FILESAPP_FOLDER);
  assert_string_equal(g_screen.title, "SD card");
  assert_int_equal(g_screen.focus, row_at(0)->id);
  confirmed();
}

static void test_filesapp_left_delete(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_card },
    { 500, open_sub },
    { 700, leave_sub },
    { 800, left_delete },
    { 1600, left_shown },
    { 1900, NULL },
  };

  sub_card();
  run(steps, 6);
  assert_int_equal(g_sheets, 0);
  assert_true(there("x.txt"));
  assert_true(there("sub/x.txt"));
}

/****************************************************************************
 * Name: test_filesapp_left_details
 *
 * Description:
 *   The same for Details and Rename: on a row of the folder being left,
 *   they open nothing, then or once the folder above is shown.
 ****************************************************************************/

static void left_details(void)
{
  assert_int_equal(g_app->job, FILES_DETAILS);
  assert_true(g_app->want_set);
  choose_kept(FILESAPP_OPT_DETAILS);
  choose_kept(FILESAPP_OPT_RENAME);
}

static void left_nothing(void)
{
  assert_int_equal(g_screen.screen, FILESAPP_FOLDER);
  assert_string_equal(g_screen.title, "SD card \xc2\xbb sub");
}

static void test_filesapp_left_details(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_card },
    { 500, open_sub },
    { 700, leave_sub },
    { 800, left_details },
    { 900, left_nothing },
    { 1600, NULL },
  };

  sub_card();
  run(steps, 6);
  assert_int_equal(g_screen.screen, FILESAPP_FOLDER);
  assert_int_equal(g_screen.which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_string_equal(g_screen.title, "SD card");
}

/****************************************************************************
 * Name: test_filesapp_subject_kept
 *
 * Description:
 *   The app gone to another folder before the answer (Back sent under
 *   the question, and under Rename's Form): Delete's Confirm deletes
 *   nothing, the question was about the folder left; Rename renames the
 *   name in the folder it was listed in, sub's y.txt, not the y.txt
 *   above.
 ****************************************************************************/

static void ask_sub_x(void)
{
  assert_string_equal(g_screen.title, "SD card \xc2\xbb sub");
  g_sheets = 0;
  choose(0, FILESAPP_OPT_DELETE);
}

static void back_then_delete(void)
{
  assert_int_equal(g_sheets, 1);
  assert_string_equal(g_sheet.content.confirm.question, "Delete x.txt?");
  input(FILESAPP_FOLDER, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
  confirmed();
}

static void nothing_deleted(void)
{
  assert_true(there("sub/x.txt"));
  assert_true(there("x.txt"));
  assert_int_equal(g_sheets, 1);
  assert_string_equal(g_screen.title, "SD card");
  open_row(0);
}

static void rename_sub_y(void)
{
  assert_string_equal(g_screen.title, "SD card \xc2\xbb sub");
  assert_string_equal(row_at(1)->title, "y.txt");
  choose(1, FILESAPP_OPT_RENAME);
}

static void back_then_rename(void)
{
  assert_int_equal(g_screen.screen, FILESAPP_RENAME);
  input(FILESAPP_FOLDER, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
  text("z.txt");
}

static void test_filesapp_subject_kept(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_card },
    { 500, open_sub },
    { 700, ask_sub_x },
    { 800, back_then_delete },
    { 1100, nothing_deleted },
    { 1300, rename_sub_y },
    { 1500, back_then_rename },
    { 1800, NULL },
  };

  sub_card();
  put("sub/y.txt", 10, NOW);
  put("y.txt", 20, NOW);
  run(steps, 8);
  assert_true(there("sub/z.txt"));
  assert_false(there("sub/y.txt"));
  assert_true(there("y.txt"));
  assert_false(there("z.txt"));
}

/****************************************************************************
 * Name: test_filesapp_details_left
 *
 * Description:
 *   Details asked while the worker is held by another job, then Rename
 *   on another name before the size is read: Rename's Form stays, never
 *   replaced by Details pairing the renamed name with the other's size.
 *   Details asked again for another name meanwhile: that name's, with
 *   its own size.
 ****************************************************************************/

static void held_details(void)
{
  assert_string_equal(row_at(2)->title, "README.txt");
  assert_int_equal(pnut_job_submit(g_loop, hold, NULL, NULL), 0);
  choose(2, FILESAPP_OPT_DETAILS);
  choose(4, FILESAPP_OPT_RENAME);
}

static void still_renaming(void)
{
  assert_int_equal(g_screen.screen, FILESAPP_RENAME);
  assert_string_equal(g_screen.content.form.rows[0].value.text,
                      "zakopane.gpx");
}

static void test_filesapp_details_left(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_card },
    { 500, held_details },
    { 1300, still_renaming },
    { 1400, NULL },
  };

  card();
  run(steps, 4);
  assert_int_equal(g_screen.screen, FILESAPP_RENAME);
}

static void held_details_twice(void)
{
  assert_int_equal(pnut_job_submit(g_loop, hold, NULL, NULL), 0);
  choose(2, FILESAPP_OPT_DETAILS);
  choose(4, FILESAPP_OPT_DETAILS);
}

static void test_filesapp_details_twice(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_card },
    { 500, held_details_twice },
    { 1400, NULL },
  };

  card();
  run(steps, 3);
  assert_int_equal(g_screen.screen, FILESAPP_DETAILS);
  assert_string_equal(g_screen.title, "zakopane.gpx");
  assert_string_equal(item(1), "41 kB");
}

/****************************************************************************
 * Name: test_filesapp_delete_named
 *
 * Description:
 *   Delete asked about README.txt, then another name chosen before the
 *   answer (keys typed ahead while the sheet is drawn: zakopane.gpx's
 *   Details, or zakopane.gpx opened): the Confirm deletes nothing, never
 *   the name chosen since, which it did not name; that name's Details
 *   come.  The same name chosen again keeps the question: Delete then
 *   deletes the name it named.
 ****************************************************************************/

static void delete_then_details(void)
{
  assert_string_equal(row_at(2)->title, "README.txt");
  assert_string_equal(row_at(4)->title, "zakopane.gpx");
  g_sheets = 0;
  choose(2, FILESAPP_OPT_DELETE);
  choose(4, FILESAPP_OPT_DETAILS);
  confirmed();
}

static void delete_then_open(void)
{
  g_sheets = 0;
  choose(2, FILESAPP_OPT_DELETE);
  open_row(4);
  confirmed();
}

static void delete_then_same(void)
{
  g_sheets = 0;
  choose(2, FILESAPP_OPT_DELETE);
  choose(2, FILESAPP_OPT_DETAILS);
  confirmed();
}

static void named_kept(void)
{
  assert_true(there("README.txt"));
  assert_true(there("zakopane.gpx"));
  assert_int_equal(g_sheets, 1);
  assert_string_equal(g_sheet.content.confirm.question,
                      "Delete README.txt?");
  assert_int_equal(g_screen.screen, FILESAPP_DETAILS);
  assert_string_equal(g_screen.title, "zakopane.gpx");
}

static void test_filesapp_delete_named(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_card },
    { 500, delete_then_details },
    { 800, NULL },
  };

  card();
  run(steps, 3);
  named_kept();
}

static void test_filesapp_delete_opened(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_card },
    { 500, delete_then_open },
    { 800, NULL },
  };

  card();
  run(steps, 3);
  named_kept();
}

static void test_filesapp_delete_same(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_card },
    { 500, delete_then_same },
    { 800, NULL },
  };

  card();
  run(steps, 3);
  assert_false(there("README.txt"));
  assert_true(there("zakopane.gpx"));
  assert_int_equal(g_sheets, 1);
}

/****************************************************************************
 * Name: test_filesapp_rename_named
 *
 * Description:
 *   The same for Rename: its Form opened on zakopane.gpx, then README's
 *   Details chosen (typed ahead), read while the worker is held, and a
 *   name committed in the Form meanwhile: nothing renamed, never
 *   README.txt, which the Form did not name; README's Details come.
 ****************************************************************************/

static void rename_then_details(void)
{
  assert_string_equal(row_at(2)->title, "README.txt");
  assert_string_equal(row_at(4)->title, "zakopane.gpx");
  assert_int_equal(pnut_job_submit(g_loop, hold, NULL, NULL), 0);
  choose(4, FILESAPP_OPT_RENAME);
  choose(2, FILESAPP_OPT_DETAILS);
}

static void name_committed(void)
{
  assert_int_equal(g_screen.screen, FILESAPP_RENAME);
  assert_string_equal(g_screen.content.form.rows[0].value.text,
                      "zakopane.gpx");
  text("Ada Example.gpx");
}

static void test_filesapp_rename_named(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_card },
    { 500, rename_then_details },
    { 700, name_committed },
    { 1600, NULL },
  };

  card();
  run(steps, 4);
  assert_true(there("README.txt"));
  assert_true(there("zakopane.gpx"));
  assert_false(there("Ada Example.gpx"));
  assert_int_equal(g_screen.screen, FILESAPP_DETAILS);
  assert_string_equal(g_screen.title, "README.txt");
}

/****************************************************************************
 * Name: test_filesapp_where
 *
 * Description:
 *   A place as titles and Details say it: the card, then each folder;
 *   too long, its last folder after an ellipsis, cut on a character's
 *   edge.  Days: this year's with the weekday, others' with the year;
 *   the card's time as it holds it, its wall time (a computer writes
 *   its own), the owner's zone only for which year it is now.
 ****************************************************************************/

static void test_filesapp_where(void **state)
{
  char path[FILES_PATH_MAX];
  char buf[25];

  filesapp_init(g_app, g_card);
  filesapp_where(g_app, g_card, buf, sizeof(buf));
  assert_string_equal(buf, "SD card");
  snprintf(path, sizeof(path), "%s/Maps", g_card);
  filesapp_where(g_app, path, buf, sizeof(buf));
  assert_string_equal(buf, "SD card \xc2\xbb Maps");
  snprintf(path, sizeof(path), "%s/Maps/tatry/zakopane", g_card);
  filesapp_where(g_app, path, buf, sizeof(buf));
  assert_string_equal(buf, "\xe2\x80\xa6 \xc2\xbb zakopane");

  /* A last folder longer than the room: cut, never inside a letter */

  snprintf(path, sizeof(path), "%s/Maps/\xc5\xbc\xc5\xbc\xc5\xbc"
           "\xc5\xbc\xc5\xbc\xc5\xbc\xc5\xbc\xc5\xbc\xc5\xbc"
           "\xc5\xbc", g_card);
  filesapp_where(g_app, path, buf, sizeof(buf));
  assert_string_equal(buf, "\xe2\x80\xa6 \xc2\xbb \xc5\xbc\xc5\xbc"
                      "\xc5\xbc\xc5\xbc\xc5\xbc\xc5\xbc\xc5\xbc"
                      "\xc5\xbc");

  assert_int_equal(pnut_tz_parse(WARSAW, &g_app->tz), 0);
  filesapp_day(g_app, 1790000000, NOW, buf, sizeof(buf));
  assert_string_equal(buf, "Mon 21 Sep");
  filesapp_day(g_app, 1758800000, NOW, buf, sizeof(buf));
  assert_string_equal(buf, "25 Sep 2025");
  filesapp_when(g_app, 1790000000, path, sizeof(path));
  assert_string_equal(path, "Mon 21 Sep 2026, 14:13");

  /* Sun 20 Sep, 23:30 on the card: that day, not the next in Warsaw */

  filesapp_day(g_app, 1789947000, NOW, buf, sizeof(buf));
  assert_string_equal(buf, "Sun 20 Sep");
  filesapp_when(g_app, 1789947000, path, sizeof(path));
  assert_string_equal(path, "Sun 20 Sep 2026, 23:30");

  /* 31 Dec, 23:30 on the card, seen at 23:45 in Warsaw: this year's */

  filesapp_day(g_app, 1798759800, 1798757100, buf, sizeof(buf));
  assert_string_equal(buf, "Thu 31 Dec");

  /* 31 Dec, 22:00 on the card, seen at 00:10 on 1 Jan in Warsaw (still
   * 31 Dec in UTC): last year's
   */

  filesapp_day(g_app, 1798754400, 1798758600, buf, sizeof(buf));
  assert_string_equal(buf, "31 Dec 2026");
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_filesapp_volumes, setup, teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_folder, setup, teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_browse, setup, teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_pages, setup, teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_no_card, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_cant_read, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_card_gone, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_empty, setup, teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_details, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_text, setup, teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_rename, setup, teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_delete, setup, teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_delete_folder, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_busy, setup, teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_shown, setup, teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_delete_shown, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_left_delete, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_left_details, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_subject_kept, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_details_left, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_details_twice, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_delete_named, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_delete_opened, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_delete_same, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_rename_named, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_filesapp_where, setup, teardown),
  };

  return cmocka_run_group_tests_name("filesapp", tests, NULL, NULL);
}
