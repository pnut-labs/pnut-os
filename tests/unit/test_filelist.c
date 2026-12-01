/****************************************************************************
 * pnut-os/tests/unit/test_filelist.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Files' listing: folders first, then names, case aside; dot names left
 * out; up to 1,000 names; a page's sizes and dates; what to show for no
 * card, a card it can't read, a folder it can't open, an empty folder;
 * sizes as rows show them; the jobs on a worker.  Made-up files in a
 * folder of their own.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cmocka.h>

#include <pnut/loop.h>

#include "filelist.h"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[64];

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void path_of(FAR char *path, size_t size, FAR const char *name)
{
  snprintf(path, size, "%s/%s", g_dir, name);
}

static void put(FAR const char *name, size_t size, time_t mtime)
{
  char path[FILES_PATH_MAX + 64];
  struct timespec ts[2];
  FILE *f;

  path_of(path, sizeof(path), name);
  f = fopen(path, "w");
  assert_non_null(f);
  while (size-- > 0)
    {
      fputc('x', f);
    }

  fclose(f);
  if (mtime != 0)
    {
      ts[0].tv_sec  = mtime;
      ts[0].tv_nsec = 0;
      ts[1] = ts[0];
      assert_int_equal(utimensat(AT_FDCWD, path, ts, 0), 0);
    }
}

static void folder(FAR const char *name)
{
  char path[FILES_PATH_MAX + 64];

  path_of(path, sizeof(path), name);
  assert_int_equal(mkdir(path, 0700), 0);
}

static void clean(FAR const char *dir)
{
  char path[FILES_PATH_MAX + 300];
  FAR struct dirent *e;
  struct stat st;
  FAR DIR *d;

  d = opendir(dir);
  if (d == NULL)
    {
      return;
    }

  while ((e = readdir(d)) != NULL)
    {
      if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
        {
          continue;
        }

      snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
      if (lstat(path, &st) == 0 && S_ISDIR(st.st_mode))
        {
          clean(path);
        }
      else
        {
          unlink(path);
        }
    }

  closedir(d);
  rmdir(dir);
}

static int setup(void **state)
{
  FAR struct files_s *f;

  strcpy(g_dir, "/tmp/pnut-files-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  f = calloc(1, sizeof(*f));
  assert_non_null(f);
  *state = f;
  return 0;
}

static int teardown(void **state)
{
  clean(g_dir);
  free(*state);
  return 0;
}

/* The card of the canvas's F2, made up */

static void card(void)
{
  folder("tatry");
  folder("Beskidy");
  folder(".Trashes");
  put("zakopane.gpx", 41000, 1790000000);
  put("README.txt", 2048, 1790100000);
  put("track-2026-09-27.gpx", 84000, 1790200000);
  put("alpha.txt", 1, 0);
  put("Beta.txt", 2, 0);
  put(".DS_Store", 6, 0);
}

static void test_files_sort(void **state)
{
  FAR struct files_s *f = *state;

  static const char *const order[] =
  {
    "Beskidy", "tatry", "alpha.txt", "Beta.txt", "README.txt",
    "track-2026-09-27.gpx", "zakopane.gpx",
  };

  int i;

  card();
  assert_int_equal(files_list(f, g_dir), 0);
  assert_string_equal(f->path, g_dir);
  assert_int_equal(f->count, 7);
  assert_false(f->more);
  for (i = 0; i < 7; i++)
    {
      assert_string_equal(files_name(f, i), order[i]);
      assert_int_equal(f->entries[i].kind, i < 2 ? FILES_DIR : FILES_FILE);
    }

  assert_null(files_name(f, 7));
  assert_int_equal(f->npage, 0);
}

static void test_files_details(void **state)
{
  FAR struct files_s *f = *state;
  FAR const struct files_detail_s *d;
  FAR struct files_s *copy;
  char path[FILES_PATH_MAX + 64];

  card();
  assert_int_equal(files_list(f, g_dir), 0);
  assert_null(files_detail(f, 0));
  copy = malloc(sizeof(*copy));
  assert_non_null(copy);
  memcpy(copy, f, sizeof(*f));

  /* A page from the fourth: as many as there are */

  assert_int_equal(files_details(f, 3, FILES_PAGE_MAX), 0);
  assert_int_equal(f->first, 3);
  assert_int_equal(f->npage, 4);
  assert_null(files_detail(f, 2));

  /* The names as they were: the loop may read them meanwhile */

  assert_string_equal(f->path, copy->path);
  assert_int_equal(f->count, copy->count);
  assert_int_equal(f->used, copy->used);
  assert_memory_equal(f->entries, copy->entries, sizeof(f->entries));
  assert_memory_equal(f->names, copy->names, sizeof(f->names));
  free(copy);

  d = files_detail(f, 4);         /* README.txt */
  assert_non_null(d);
  assert_true(d->ok);
  assert_int_equal(d->size, 2048);
  assert_int_equal(d->modified, 1790100000);
  d = files_detail(f, 6);         /* zakopane.gpx */
  assert_int_equal(d->size, 41000);
  assert_int_equal(d->modified, 1790000000);

  /* Gone since the listing: no details */

  path_of(path, sizeof(path), "Beta.txt");
  unlink(path);
  assert_int_equal(files_details(f, 0, 4), 0);
  assert_true(files_detail(f, 0)->ok);
  assert_false(files_detail(f, 3)->ok);

  assert_int_equal(files_details(f, 7, 1), -EINVAL);
  assert_int_equal(files_details(f, 0, FILES_PAGE_MAX + 1), -EINVAL);

  /* A new listing drops the page */

  assert_int_equal(files_list(f, g_dir), 0);
  assert_null(files_detail(f, 0));
}

static void test_files_states(void **state)
{
  FAR struct files_s *f = *state;
  pnut_storage_info_t info;
  char path[FILES_PATH_MAX + 1];

  /* The storage topic */

  memset(&info, 0, sizeof(info));
  assert_int_equal(files_state(&info, FILES_VOLUME), FILES_NOCARD);
  info.volumes_count = 1;
  strcpy(info.volumes[0].name, "sd0");
  strcpy(info.volumes[0].path, "/media/sd0");
  info.volumes[0].state = PNUT_STORAGE_VOLUME_STATE_MOUNTED;
  assert_int_equal(files_state(&info, FILES_VOLUME), FILES_READY);
  info.volumes[0].state = PNUT_STORAGE_VOLUME_STATE_ABSENT;
  assert_int_equal(files_state(&info, FILES_VOLUME), FILES_NOCARD);
  info.volumes[0].state = PNUT_STORAGE_VOLUME_STATE_UNSUPPORTED;
  assert_int_equal(files_state(&info, FILES_VOLUME), FILES_CANTREAD);
  info.volumes[0].state = PNUT_STORAGE_VOLUME_STATE_FAILED;
  assert_int_equal(files_state(&info, FILES_VOLUME), FILES_CANTREAD);
  assert_int_equal(files_state(&info, "sd1"), FILES_NOCARD);

  /* A listing that failed: the card gone; else its root, which can't be
   * read, or a folder in it, which can't be opened and is not the card's
   * fault (FAT without its UTF-8 option looks up no name with an
   * e-ogonek: -EINVAL)
   */

  assert_int_equal(files_failed(-ENOENT, true), FILES_NOCARD);
  assert_int_equal(files_failed(-ENODEV, true), FILES_NOCARD);
  assert_int_equal(files_failed(-EIO, true), FILES_NOCARD);
  assert_int_equal(files_failed(-ENXIO, true), FILES_NOCARD);
  assert_int_equal(files_failed(-ENOTDIR, true), FILES_CANTREAD);
  assert_int_equal(files_failed(-EINVAL, true), FILES_CANTREAD);

  assert_int_equal(files_failed(-ENODEV, false), FILES_NOCARD);
  assert_int_equal(files_failed(-EIO, false), FILES_NOCARD);
  assert_int_equal(files_failed(-ENXIO, false), FILES_NOCARD);
  assert_int_equal(files_failed(-EINVAL, false), FILES_CANTOPEN);
  assert_int_equal(files_failed(-ENOENT, false), FILES_CANTOPEN);
  assert_int_equal(files_failed(-ENOTDIR, false), FILES_CANTOPEN);
  assert_int_equal(files_failed(-ENAMETOOLONG, false), FILES_CANTOPEN);

  /* No folder; a file for one; one too long; empty, or dot names alone */

  path_of(path, sizeof(path), "gone");
  assert_int_equal(files_list(f, path), -ENOENT);
  put("file", 1, 0);
  path_of(path, sizeof(path), "file");
  assert_int_equal(files_list(f, path), -ENOTDIR);
  memset(path, 'p', sizeof(path));
  path[0] = '/';
  path[sizeof(path) - 1] = '\0';
  assert_int_equal(files_list(f, path), -ENAMETOOLONG);

  folder("empty");
  path_of(path, sizeof(path), "empty");
  assert_int_equal(files_list(f, path), 0);
  assert_int_equal(f->count, 0);
  put("empty/.hidden", 1, 0);
  assert_int_equal(files_list(f, path), 0);
  assert_int_equal(f->count, 0);
}

static void test_files_many(void **state)
{
  FAR struct files_s *f = *state;
  char name[FILES_NAME_MAX + 8];
  int i;

  /* 1,005 names: 1,000 read, in order */

  for (i = 0; i < FILES_NAMES_MAX + 5; i++)
    {
      snprintf(name, sizeof(name), "%s%04d", i % 3 ? "f" : "F", i);
      if (i % 100 == 0)
        {
          folder(name);
        }
      else
        {
          put(name, 0, 0);
        }
    }

  assert_int_equal(files_list(f, g_dir), 0);
  assert_int_equal(f->count, FILES_NAMES_MAX);
  assert_true(f->more);
  for (i = 1; i < f->count; i++)
    {
      FAR const struct files_entry_s *a = &f->entries[i - 1];
      FAR const struct files_entry_s *b = &f->entries[i];

      assert_true(a->kind >= b->kind);
      if (a->kind == b->kind)
        {
          assert_true(strcasecmp(files_name(f, i - 1),
                                 files_name(f, i)) < 0);
        }
    }

  assert_int_equal(f->entries[0].kind, FILES_DIR);
}

static void test_files_long_names(void **state)
{
  FAR struct files_s *f = *state;
  char name[FILES_NAME_MAX + 8];
  char row[FILES_ROW_NAME + 1];
  int i;

  /* 64 bytes: kept; 65: not a name the phone can have, left out */

  memset(name, 'a', FILES_NAME_MAX + 1);
  name[FILES_NAME_MAX + 1] = '\0';
  put(name, 0, 0);
  name[FILES_NAME_MAX] = '\0';
  put(name, 0, 0);
  assert_int_equal(files_list(f, g_dir), 0);
  assert_int_equal(f->count, 1);
  assert_int_equal(strlen(files_name(f, 0)), FILES_NAME_MAX);

  /* A row: 48 bytes, not inside a character */

  files_row_name(f, 0, row);
  assert_int_equal(strlen(row), FILES_ROW_NAME);
  memset(name, 'b', 47);
  strcpy(name + 47, "\xc5\xbc" "c");
  put(name, 0, 0);
  assert_int_equal(files_list(f, g_dir), 0);
  files_row_name(f, 1, row);
  assert_int_equal(strlen(row), 47);

  /* Bytes that start no character, and controls, as FAT gives names
   * without its UTF-8 option (each letter's low byte: e-ogonek 0x19):
   * each a '?', never a step past the end
   */

  clean(g_dir);
  assert_int_equal(mkdir(g_dir, 0700), 0);
  put("caf\xe9", 0, 0);
  put("del\x7f", 0, 0);
  put("x\xf0", 0, 0);
  put("Zdj\x19" "cia", 0, 0);
  put("\xc5\xbc", 0, 0);
  assert_int_equal(files_list(f, g_dir), 0);
  assert_int_equal(f->count, 5);
  files_row_name(f, 0, row);
  assert_string_equal(row, "caf?");
  files_row_name(f, 1, row);
  assert_string_equal(row, "del?");
  files_row_name(f, 2, row);
  assert_string_equal(row, "x?");
  files_row_name(f, 3, row);
  assert_string_equal(row, "Zdj?cia");
  files_row_name(f, 4, row);
  assert_string_equal(row, "\xc5\xbc");

  /* Names fill the pool before 1,000 */

  for (i = 0; i < 600; i++)
    {
      memset(name, 'n', FILES_NAME_MAX);
      snprintf(name + FILES_NAME_MAX - 4, 5, "%04d", i);
      put(name, 0, 0);
    }

  assert_int_equal(files_list(f, g_dir), 0);
  assert_true(f->more);
  assert_true(f->count < 600);
  assert_true(f->used <= FILES_POOL);
}

static void test_files_join(void **state)
{
  FAR struct files_s *f = *state;
  char path[FILES_PATH_MAX];
  char expect[FILES_PATH_MAX];

  card();
  assert_int_equal(files_list(f, g_dir), 0);
  assert_int_equal(files_join(f, 1, path), 0);
  path_of(expect, sizeof(expect), "tatry");
  assert_string_equal(path, expect);

  /* The card's root as "/media/sd0/": no slash twice */

  snprintf(expect, sizeof(expect), "%s/", g_dir);
  assert_int_equal(files_list(f, expect), 0);
  assert_int_equal(files_join(f, 1, path), 0);
  path_of(expect, sizeof(expect), "tatry");
  assert_string_equal(path, expect);

  /* Too long for a path */

  memset(f->path, 'p', FILES_PATH_MAX - 4);
  f->path[FILES_PATH_MAX - 4] = '\0';
  assert_int_equal(files_join(f, 1, path), -ENAMETOOLONG);
}

static void test_files_size_text(void **state)
{
  char buf[16];

  files_size_text(0, ',', buf, sizeof(buf));
  assert_string_equal(buf, "0 B");
  files_size_text(999, ',', buf, sizeof(buf));
  assert_string_equal(buf, "999 B");
  files_size_text(1000, ',', buf, sizeof(buf));
  assert_string_equal(buf, "1 kB");
  files_size_text(1500, ',', buf, sizeof(buf));
  assert_string_equal(buf, "1,5 kB");
  files_size_text(2048, '.', buf, sizeof(buf));
  assert_string_equal(buf, "2 kB");
  files_size_text(84000, ',', buf, sizeof(buf));
  assert_string_equal(buf, "84 kB");
  files_size_text(999999, ',', buf, sizeof(buf));
  assert_string_equal(buf, "1 MB");
  files_size_text(320000000, ',', buf, sizeof(buf));
  assert_string_equal(buf, "320 MB");
  files_size_text(1400000000, '.', buf, sizeof(buf));
  assert_string_equal(buf, "1.4 GB");
  files_size_text(64000000000ull, ',', buf, sizeof(buf));
  assert_string_equal(buf, "64 GB");
  files_size_text(UINT64_MAX, ',', buf, sizeof(buf));
  assert_string_equal(buf, "18446744 TB");
}

/* The jobs: on a worker, done on the loop, one at a time */

struct jobs_s
{
  pthread_t thread;
  FAR struct pnut_loop_s *loop;
  int step;
  int rets[2];
};

static void jobs_done(FAR struct files_s *f, int ret, FAR void *arg)
{
  FAR struct jobs_s *j = arg;

  assert_true(pthread_equal(pthread_self(), j->thread));
  assert_false(f->busy);
  j->rets[j->step++] = ret;
  if (j->step == 1)
    {
      assert_int_equal(f->count, 7);
      assert_int_equal(files_start_details(j->loop, f, 0, 7, jobs_done,
                                           j), 0);
    }
  else
    {
      pnut_loop_stop(j->loop, 0);
    }
}

static void test_files_jobs(void **state)
{
  FAR struct files_s *f = *state;
  struct jobs_s j;

  card();
  memset(&j, 0, sizeof(j));
  j.thread = pthread_self();
  assert_int_equal(pnut_loop_create(NULL, &j.loop), 0);

  assert_int_equal(files_start_list(j.loop, f, g_dir, jobs_done, &j), 0);
  assert_true(f->busy);
  assert_int_equal(files_start_details(j.loop, f, 0, 1, jobs_done, &j),
                   -EBUSY);
  assert_int_equal(pnut_loop_run(j.loop), 0);
  pnut_loop_destroy(j.loop);

  assert_int_equal(j.step, 2);
  assert_int_equal(j.rets[0], 0);
  assert_int_equal(j.rets[1], 0);
  assert_int_equal(f->npage, 7);
  assert_int_equal(files_detail(f, 6)->size, 41000);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_files_sort, setup, teardown),
    cmocka_unit_test_setup_teardown(test_files_details, setup, teardown),
    cmocka_unit_test_setup_teardown(test_files_states, setup, teardown),
    cmocka_unit_test_setup_teardown(test_files_many, setup, teardown),
    cmocka_unit_test_setup_teardown(test_files_long_names, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_files_join, setup, teardown),
    cmocka_unit_test(test_files_size_text),
    cmocka_unit_test_setup_teardown(test_files_jobs, setup, teardown),
  };

  return cmocka_run_group_tests_name("filelist", tests, NULL, NULL);
}
