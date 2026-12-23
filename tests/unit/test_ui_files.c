/****************************************************************************
 * pnut-os/tests/unit/test_ui_files.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Files app's screens as the system UI draws them: each built by the
 * app's own code (filesapp_build_*) from a made-up card, a folder of the
 * test's listed by Files' listing, sent by a fake app (a text file's text
 * written down after the Editor's Show, as the app's edtext.c does),
 * drawn, and kept as tests/screens/files-*.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <fcntl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include "filesapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FILES  "org.pnut.files"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_templates[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_DETAIL,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_EMPTY,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_BUSY,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_FORM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_EDITOR
};

/* The app's state its screens are built from, made up for each test; a
 * text file's text written down
 */

static FAR struct filesapp_s *g_d;
static char g_card[96];
static struct edtext_s g_ed;
static int g_written;

/* A trip's log, as a computer wrote it: lines ended "\r\n", two pages */

#define TRIP_LOG \
  "# Tatry, 21-27 Sep\r\n" \
  "\r\n" \
  "Mon: Zakopane to Morskie Oko, 9 km, 3 h.\r\n" \
  "Tue: Rysy from the Polish side, turned back at the chains, ice.\r\n" \
  "Wed: rest day, maps and the LoRa node charged.\r\n" \
  "Thu: Kasprowy Wierch, Czerwone Wierchy, down by Kondratowa.\r\n" \
  "Fri: rain, the museum.\r\n" \
  "Sat: Dolina Pi\xc4\x99" "ciu Staw\xc3\xb3" "w, 14 km.\r\n" \
  "Sun: bus home at 06:40.\r\n" \
  "\r\n" \
  "Kit to fix: head torch, the tent's poles, power bank.\r\n" \
  "Ask Ada Example for the hut's number, +10005550100.\r\n"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static time_t files_now(FAR time_t *t)
{
  return FAKE_NOW;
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

static void written(FAR struct edtext_s *ed, int status)
{
  g_written = status;
}

/* A file of a size and a day.  Only those are read of it: it is a hole,
 * which takes no time to write and no space in /tmp.
 */

static void put(FAR const char *name, size_t size, time_t mtime)
{
  char path[sizeof(g_card) + FILES_PATH_MAX];
  struct timespec ts[2];
  FILE *f;

  snprintf(path, sizeof(path), "%s/%s", g_card, name);
  f = fopen(path, "w");
  assert_non_null(f);
  assert_int_equal(ftruncate(fileno(f), size), 0);
  fclose(f);
  ts[0].tv_sec  = mtime;
  ts[0].tv_nsec = 0;
  ts[1] = ts[0];
  assert_int_equal(utimensat(AT_FDCWD, path, ts, 0), 0);
}

static void folder(FAR const char *name)
{
  char path[sizeof(g_card) + FILES_PATH_MAX];

  snprintf(path, sizeof(path), "%s/%s", g_card, name);
  assert_int_equal(mkdir(path, 0700), 0);
}

/* F2's Maps folder, made up: its two folders and four files */

static void maps(void)
{
  folder("Maps");
  folder("Maps/tatry");
  folder("Maps/beskidy");
  put("Maps/krakow-centre.tiles", 320000, FAKE_NOW - 86400 - 3600);
  put("Maps/README.txt", 2048, FAKE_NOW - 2 * 86400);
  put("Maps/track-2026-09-27.gpx", 84000, FAKE_NOW - 3 * 86400);
  put("Maps/zakopane.gpx", 41000, FAKE_NOW - 4 * 86400);
  put("Maps/old-route.gpx", 9300, FAKE_NOW - 400 * 86400);
}

/* A folder of more than a page */

static void podcasts(void)
{
  char name[48];
  int i;

  folder("Podcasts");
  for (i = 0; i < 25; i++)
    {
      snprintf(name, sizeof(name), "Podcasts/episode-%02d.mp3", i + 1);
      put(name, 28000000 + i * 100000, FAKE_NOW - i * 86400);
    }
}

/* The state as the app has it once Maps is listed and its page read */

static void listed(void)
{
  char path[sizeof(g_card) + 8];

  maps();
  snprintf(path, sizeof(path), "%s/Maps", g_card);
  strlcpy(g_d->path, path, sizeof(g_d->path));
  assert_int_equal(files_list(&g_d->list, path), 0);
  assert_int_equal(files_details(&g_d->list, 0, g_d->list.count), 0);
  g_d->listed = true;
  g_d->state = FILES_READY;
  g_d->gen = 1;
}

static void card_info(int state)
{
  g_d->info.volumes_count = 1;
  strcpy(g_d->info.volumes[0].name, FILES_VOLUME);
  g_d->info.volumes[0].state = state;
  g_d->info.volumes[0].size_mb = 61035;
}

/* The steps */

static void show_volumes(void)
{
  card_info(PNUT_STORAGE_VOLUME_STATE_MOUNTED);
  filesapp_build_volumes(g_d);
  send();
}

static void show_volumes_none(void)
{
  card_info(PNUT_STORAGE_VOLUME_STATE_ABSENT);
  filesapp_build_volumes(g_d);
  send();
}

static void show_folder(void)
{
  listed();
  filesapp_build_folder(g_d);
  send();
}

/* The folder of more than a page (podcasts(), before the steps), its name
 * as long as a title holds beside the page's number
 */

static void show_paged(void)
{
  char path[sizeof(g_card) + 16];

  snprintf(path, sizeof(path), "%s/Podcasts", g_card);
  strlcpy(g_d->path, path, sizeof(g_d->path));
  assert_int_equal(files_list(&g_d->list, path), 0);
  assert_int_equal(files_details(&g_d->list, 0, FILESAPP_ROWS), 0);
  g_d->listed = true;
  g_d->state = FILES_READY;
  g_d->gen = 1;
  filesapp_build_folder(g_d);
  send();
}

static void show_state(int state)
{
  strlcpy(g_d->path, g_card, sizeof(g_d->path));
  g_d->state = state;
  filesapp_build_folder(g_d);
  send();
}

static void show_no_card(void)
{
  show_state(FILES_NOCARD);
}

static void show_cant_read(void)
{
  show_state(FILES_CANTREAD);
}

static void show_empty(void)
{
  char path[sizeof(g_card) + 16];

  show_state(FILES_EMPTY);
  snprintf(path, sizeof(path), "%s/Maps/beskidy", g_card);
  strlcpy(g_d->path, path, sizeof(g_d->path));
  filesapp_build_folder(g_d);
  send();
}

static void show_cant_open(void)
{
  char path[sizeof(g_card) + 16];

  g_d->state = FILES_CANTOPEN;
  snprintf(path, sizeof(path), "%s/Maps/tatry", g_card);
  strlcpy(g_d->path, path, sizeof(g_d->path));
  filesapp_build_folder(g_d);
  send();
}

static void show_reading(void)
{
  char path[sizeof(g_card) + 8];

  snprintf(path, sizeof(path), "%s/Maps", g_card);
  strlcpy(g_d->path, path, sizeof(g_d->path));
  filesapp_build_reading(g_d);
  send();
}

static void show_details(void)
{
  listed();
  strcpy(g_d->subject, "zakopane.gpx");
  strlcpy(g_d->subject_dir, g_d->path, sizeof(g_d->subject_dir));
  g_d->subject_kind = FILES_FILE;
  g_d->subject_detail.ok = true;
  g_d->subject_detail.size = 41000;
  g_d->subject_detail.modified = FAKE_NOW - 4 * 86400;
  filesapp_build_details(g_d);
  send();
}

static void show_rename(void)
{
  filesapp_build_rename(g_d);
  send();
}

static void ask_delete_folder(void)
{
  filesapp_build_confirm(g_d, FILESAPP_OPT_DELETE,
                         "Delete the folder tatry and everything in it?",
                         "It is removed from the SD card. This "
                         "can\xe2\x80\x99t be undone.", "Delete");
  send();
}

static void show_deleting(void)
{
  strcpy(g_d->subject, "tatry");
  filesapp_build_deleting(g_d);
  send();
}

static void say_taken(void)
{
  filesapp_build_confirm(g_d, FILESAPP_OPT_SAID, "Name taken",
                         "A file named README.txt is already here.",
                         "OK");
  send();
}

static void options(void)
{
  key(KEYMAP_F1, true);
}

static void img_volumes(void)
{
  save("files-volumes");
}

static void img_volumes_none(void)
{
  save("files-volumes-none");
}

static void img_folder(void)
{
  save("files-folder");
}

static void img_paged(void)
{
  save("files-folder-paged");
}

static void img_options(void)
{
  save("files-options");
}

static void img_delete(void)
{
  save("files-delete");
}

static void img_deleting(void)
{
  save("files-deleting");
}

static void img_no_card(void)
{
  save("files-no-card");
}

static void img_cant_read(void)
{
  save("files-cant-read");
}

static void img_empty(void)
{
  save("files-empty");
}

static void img_cant_open(void)
{
  save("files-cant-open");
}

static void img_reading(void)
{
  save("files-reading");
}

static void img_details(void)
{
  save("files-details");
}

static void img_rename(void)
{
  save("files-rename");
}

static void img_taken(void)
{
  save("files-taken");
}

/* A text file read (choice 2B): its first page, then its second */

static void show_text(void)
{
  strcpy(g_d->subject, "tatry-2026-09.log");
  strlcpy(g_d->subject_dir, g_d->path, sizeof(g_d->subject_dir));
  g_d->subject_kind = FILES_FILE;
  strcpy(g_d->text, TRIP_LOG);
  g_d->text_len = files_text_lines(g_d->text, strlen(TRIP_LOG));
  filesapp_build_text(g_d);
  edtext_init(&g_ed, &g_app.client, NULL, 0, written, NULL, NULL);
  assert_int_equal(edtext_show(&g_ed, &g_d->show, g_d->text,
                               g_d->text_len), 0);
}

static void page_on(void)
{
  key(' ', false);
}

static void img_text(void)
{
  save("files-text");
}

static void img_text_2(void)
{
  save("files-text-2");
}

static int setup(void **state)
{
  fake_setup(state);
  strcpy(g_named, FILES);
  g_manifest_name = "Files";
  write_manifest(FILES, "files", 7, g_templates);
  snprintf(g_card, sizeof(g_card), "%s/sd0", g_dir);
  assert_int_equal(mkdir(g_card, 0700), 0);
  g_d = calloc(1, sizeof(*g_d));
  assert_non_null(g_d);
  filesapp_init(g_d, g_card);
  g_d->now = files_now;
  assert_int_equal(pnut_tz_parse(FAKE_RULE, &g_d->tz), 0);
  return 0;
}

static int teardown(void **state)
{
  free(g_d);
  return fake_teardown(state);
}

/****************************************************************************
 * Name: test_files_volumes
 *
 * Description:
 *   Files (F1, choice 3A): the SD card and its size; without one, "Not
 *   in" (F4, changed), and opened, "No SD card"; one it can't read.
 ****************************************************************************/

static void test_files_volumes(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_volumes },
    { 900, img_volumes },
    { 950, show_volumes_none },
    { 1900, img_volumes_none },
    { 1950, show_no_card },
    { 2900, img_no_card },
    { 2950, show_cant_read },
    { 3900, img_cant_read },
    { 3950, NULL },
  };

  run(steps, 11);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_files_folder
 *
 * Description:
 *   A folder (F2): folders first, then files with their day and size;
 *   Options (F3); a folder's Delete asks first, then Busy; a folder
 *   being read; an empty one; one it can't open.
 ****************************************************************************/

static void test_files_folder(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_folder },
    { 900, img_folder },
    { 950, options },
    { 1900, img_options },
    { 1950, options },
    { 2000, ask_delete_folder },
    { 2900, img_delete },
    { 2950, show_deleting },
    { 3900, img_deleting },
    { 3950, show_reading },
    { 4900, img_reading },
    { 4950, show_empty },
    { 5900, img_empty },
    { 5950, show_cant_open },
    { 6900, img_cant_open },
    { 6950, show_paged },
    { 7900, img_paged },
    { 7950, NULL },
  };

  podcasts();
  run(steps, 20);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_files_details
 *
 * Description:
 *   A file's Details; Rename's Form; a name taken.
 ****************************************************************************/

static void test_files_details(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_details },
    { 900, img_details },
    { 950, show_rename },
    { 1900, img_rename },
    { 1950, say_taken },
    { 2900, img_taken },
    { 2950, NULL },
  };

  run(steps, 9);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_files_text
 *
 * Description:
 *   A text file read in the Editor (choice 2B): its name the title, its
 *   lines (ended "\r\n" by a computer, made "\n" as the app reads it)
 *   in pages, the page in the header; Space turns it.
 ****************************************************************************/

static void test_files_text(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_text },
    { 900, img_text },
    { 950, page_on },
    { 1900, img_text_2 },
    { 1950, NULL },
  };

  g_written = -1;
  run(steps, 7);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_int_equal(g_written, PNUT_STATUS_OK);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_files_volumes, setup, teardown),
    cmocka_unit_test_setup_teardown(test_files_folder, setup, teardown),
    cmocka_unit_test_setup_teardown(test_files_details, setup, teardown),
    cmocka_unit_test_setup_teardown(test_files_text, setup, teardown),
  };

  return cmocka_run_group_tests_name("ui_files", tests, NULL, NULL);
}
