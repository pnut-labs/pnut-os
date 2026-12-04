/****************************************************************************
 * pnut-os/tests/unit/test_fileops.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Files' changes to the card: names that can be given, a rename that
 * never replaces another name, a folder deleted with everything in it,
 * a delete stopped; the jobs on a worker.  Made-up files in a folder of
 * their own.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cmocka.h>

#include <pnut/loop.h>

#include "fileops.h"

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

static void put(FAR const char *name, FAR const char *text)
{
  char path[FILES_PATH_MAX + 64];
  FILE *f;

  path_of(path, sizeof(path), name);
  f = fopen(path, "w");
  assert_non_null(f);
  fputs(text, f);
  fclose(f);
}

static void folder(FAR const char *name)
{
  char path[FILES_PATH_MAX + 64];

  path_of(path, sizeof(path), name);
  assert_int_equal(mkdir(path, 0700), 0);
}

static bool there(FAR const char *name)
{
  char path[FILES_PATH_MAX + 64];
  struct stat st;

  path_of(path, sizeof(path), name);
  return stat(path, &st) == 0;
}

static void read_back(FAR const char *name, FAR char *buf, size_t size)
{
  char path[FILES_PATH_MAX + 64];
  size_t n;
  FILE *f;

  path_of(path, sizeof(path), name);
  f = fopen(path, "r");
  assert_non_null(f);
  n = fread(buf, 1, size - 1, f);
  buf[n] = '\0';
  fclose(f);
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
          chmod(path, 0700);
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
  FAR struct files_op_s *o;

  strcpy(g_dir, "/tmp/pnut-fileops-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  o = calloc(1, sizeof(*o));
  assert_non_null(o);
  *state = o;
  return 0;
}

static int teardown(void **state)
{
  chmod(g_dir, 0700);
  clean(g_dir);
  free(*state);
  return 0;
}

/* The canvas's Maps folder, made up: tiles in folders two deep, a
 * hidden name, an empty folder
 */

static void maps(void)
{
  folder("Maps");
  folder("Maps/tatry");
  folder("Maps/tatry/12");
  put("Maps/tatry/12/2271.png", "tile");
  put("Maps/tatry/12/2272.png", "tile");
  folder("Maps/tatry/13");
  put("Maps/tatry/13/4542.png", "tile");
  put("Maps/tatry/index.txt", "index");
  folder("Maps/tatry/empty");
  put("Maps/.DS_Store", "x");
  put("Maps/zakopane.gpx", "<gpx/>");
  folder("Maps/beskidy");
  put("Maps/beskidy/index.txt", "index");
}

/****************************************************************************
 * Name: test_fileops_names
 *
 * Description:
 *   The names a file can be given: none empty, none with / \ : * ? " < >
 *   | or a control, none hidden or starting with a space, none ending
 *   with a dot or a space, none over 64 bytes.
 ****************************************************************************/

static void test_fileops_names(void **state)
{
  char name[FILES_NAME_MAX + 2];

  assert_true(files_name_ok("zakopane.gpx"));
  assert_true(files_name_ok("Track 2026-09-27 (Tatry).gpx"));
  assert_true(files_name_ok("\xc5\xbc\xc3\xb3\xc5\x82w.txt"));
  assert_true(files_name_ok("a"));
  assert_false(files_name_ok(""));
  assert_false(files_name_ok("."));
  assert_false(files_name_ok(".."));
  assert_false(files_name_ok(".hidden"));
  assert_false(files_name_ok(" lead"));
  assert_false(files_name_ok("trail "));
  assert_false(files_name_ok("dot."));
  assert_false(files_name_ok("a/b"));
  assert_false(files_name_ok("a\\b"));
  assert_false(files_name_ok("a:b"));
  assert_false(files_name_ok("a*b"));
  assert_false(files_name_ok("a?b"));
  assert_false(files_name_ok("a\"b"));
  assert_false(files_name_ok("a<b"));
  assert_false(files_name_ok("a>b"));
  assert_false(files_name_ok("a|b"));
  assert_false(files_name_ok("a\tb"));
  assert_false(files_name_ok("a\x7f" "b"));

  memset(name, 'x', FILES_NAME_MAX);
  name[FILES_NAME_MAX] = '\0';
  assert_true(files_name_ok(name));
  name[FILES_NAME_MAX] = 'x';
  name[FILES_NAME_MAX + 1] = '\0';
  assert_false(files_name_ok(name));
}

/****************************************************************************
 * Name: test_fileops_rename
 *
 * Description:
 *   A file and a folder renamed in their folder; a name taken refused,
 *   both left as they were; a name not allowed refused; the same name,
 *   nothing; a name gone, -ENOENT.
 ****************************************************************************/

static void test_fileops_rename(void **state)
{
  FAR struct files_op_s *o = *state;
  char from[FILES_PATH_MAX];
  char buf[32];

  maps();
  path_of(from, sizeof(from), "Maps/zakopane.gpx");
  assert_int_equal(files_rename(o, from, "Zakopane 2026.gpx"), 0);
  assert_false(there("Maps/zakopane.gpx"));
  assert_true(there("Maps/Zakopane 2026.gpx"));

  path_of(from, sizeof(from), "Maps/tatry");
  assert_int_equal(files_rename(o, from, "Tatry"), 0);
  assert_true(there("Maps/Tatry/12/2271.png"));

  /* Taken: by a folder, by a file */

  path_of(from, sizeof(from), "Maps/Zakopane 2026.gpx");
  assert_int_equal(files_rename(o, from, "beskidy"), -EEXIST);
  put("Maps/notes.txt", "notes");
  assert_int_equal(files_rename(o, from, "notes.txt"), -EEXIST);
  read_back("Maps/notes.txt", buf, sizeof(buf));
  assert_string_equal(buf, "notes");
  assert_true(there("Maps/Zakopane 2026.gpx"));

  /* Not allowed; the same; gone */

  assert_int_equal(files_rename(o, from, "a/b"), -EINVAL);
  assert_int_equal(files_rename(o, from, ".hidden"), -EINVAL);
  assert_int_equal(files_rename(o, from, "Zakopane 2026.gpx"), 0);
  assert_true(there("Maps/Zakopane 2026.gpx"));
  path_of(from, sizeof(from), "Maps/gone.gpx");
  assert_int_equal(files_rename(o, from, "back.gpx"), -ENOENT);
  assert_false(there("Maps/back.gpx"));
}

/****************************************************************************
 * Name: test_fileops_rename_case
 *
 * Description:
 *   Two names that differ in case alone, where the computer keeps both:
 *   one never replaces the other.  (On FAT the name's own case changed
 *   finds the file itself, so it is refused as taken.)
 ****************************************************************************/

static void test_fileops_rename_case(void **state)
{
  FAR struct files_op_s *o = *state;
  char from[FILES_PATH_MAX];
  char buf[32];

  put("readme.txt", "lower");
  put("README.txt", "upper");
  path_of(from, sizeof(from), "readme.txt");
  if (!there("README.txt") || !there("readme.txt"))
    {
      skip();                     /* A folder that finds names by case */
    }

  assert_int_equal(files_rename(o, from, "README.txt"), -EEXIST);
  read_back("README.txt", buf, sizeof(buf));
  assert_string_equal(buf, "upper");

  /* Alone, the case changed: renamed */

  path_of(from, sizeof(from), "README.txt");
  assert_int_equal(unlink(from), 0);
  path_of(from, sizeof(from), "readme.txt");
  assert_int_equal(files_rename(o, from, "ReadMe.txt"), 0);
  read_back("ReadMe.txt", buf, sizeof(buf));
  assert_string_equal(buf, "lower");
}

/****************************************************************************
 * Name: test_fileops_remove
 *
 * Description:
 *   A file deleted; a folder with folders two deep, an empty one and a
 *   hidden name, deleted whole, its neighbours kept; a name gone,
 *   -ENOENT.
 ****************************************************************************/

static void test_fileops_remove(void **state)
{
  FAR struct files_op_s *o = *state;

  maps();
  path_of(o->path, sizeof(o->path), "Maps/zakopane.gpx");
  assert_int_equal(files_remove(o), 0);
  assert_false(there("Maps/zakopane.gpx"));
  assert_int_equal(o->removed, 1);

  o->removed = 0;
  path_of(o->path, sizeof(o->path), "Maps/tatry");
  assert_int_equal(files_remove(o), 0);
  assert_false(there("Maps/tatry"));
  assert_int_equal(o->removed, 8);        /* 4 files, 4 folders */
  assert_true(there("Maps/beskidy/index.txt"));
  assert_true(there("Maps/.DS_Store"));

  o->removed = 0;
  path_of(o->path, sizeof(o->path), "Maps");
  assert_int_equal(files_remove(o), 0);
  assert_false(there("Maps"));
  assert_int_equal(o->removed, 4);

  path_of(o->path, sizeof(o->path), "Maps");
  assert_int_equal(files_remove(o), -ENOENT);
}

/****************************************************************************
 * Name: test_fileops_remove_fails
 *
 * Description:
 *   A folder whose files can't be deleted (read only): the error, the
 *   folder left; stopped before it starts: -ECANCELED, nothing deleted.
 ****************************************************************************/

static void test_fileops_remove_fails(void **state)
{
  FAR struct files_op_s *o = *state;
  char path[FILES_PATH_MAX];

  maps();
  o->cancel = true;
  path_of(o->path, sizeof(o->path), "Maps");
  assert_int_equal(files_remove(o), -ECANCELED);
  assert_true(there("Maps/zakopane.gpx"));
  o->cancel = false;

  if (geteuid() == 0)
    {
      skip();                     /* Root deletes it all the same */
    }

  path_of(path, sizeof(path), "Maps/beskidy");
  assert_int_equal(chmod(path, 0500), 0);
  path_of(o->path, sizeof(o->path), "Maps/beskidy");
  assert_int_equal(files_remove(o), -EACCES);
  assert_true(there("Maps/beskidy/index.txt"));
  assert_int_equal(chmod(path, 0700), 0);
}

/****************************************************************************
 * Name: test_fileops_jobs
 *
 * Description:
 *   A rename and a delete on the loop's worker, done on the loop: one at
 *   a time; a name not allowed refused before it starts.
 ****************************************************************************/

struct jobs_s
{
  pthread_t thread;
  FAR struct pnut_loop_s *loop;
  int step;
  int rets[2];
};

static void jobs_done(FAR struct files_op_s *o, int ret, FAR void *arg)
{
  FAR struct jobs_s *j = arg;
  char path[FILES_PATH_MAX];

  assert_true(pthread_equal(pthread_self(), j->thread));
  assert_false(o->busy);
  j->rets[j->step++] = ret;
  if (j->step == 1)
    {
      path_of(path, sizeof(path), "Maps/Tatry");
      assert_string_equal(o->to, path);
      assert_int_equal(files_start_remove(j->loop, o, path, jobs_done, j),
                       0);
    }
  else
    {
      pnut_loop_stop(j->loop, 0);
    }
}

static void test_fileops_jobs(void **state)
{
  FAR struct files_op_s *o = *state;
  char from[FILES_PATH_MAX];
  struct jobs_s j;

  maps();
  memset(&j, 0, sizeof(j));
  j.thread = pthread_self();
  assert_int_equal(pnut_loop_create(NULL, &j.loop), 0);

  path_of(from, sizeof(from), "Maps/tatry");
  assert_int_equal(files_start_rename(j.loop, o, from, "a/b", jobs_done,
                                      &j), -EINVAL);
  assert_false(o->busy);
  assert_int_equal(files_start_rename(j.loop, o, from, "Tatry", jobs_done,
                                      &j), 0);
  assert_true(o->busy);
  assert_int_equal(files_start_remove(j.loop, o, from, jobs_done, &j),
                   -EBUSY);
  assert_int_equal(pnut_loop_run(j.loop), 0);
  pnut_loop_destroy(j.loop);

  assert_int_equal(j.step, 2);
  assert_int_equal(j.rets[0], 0);
  assert_int_equal(j.rets[1], 0);
  assert_false(there("Maps/tatry"));
  assert_false(there("Maps/Tatry"));
  assert_true(there("Maps/zakopane.gpx"));
}

/****************************************************************************
 * Name: test_fileops_text
 *
 * Description:
 *   A text file is known by its name's end, letters' case aside, after a
 *   name; read whole up to the buffer's size less its NUL, a byte more
 *   refused, a folder too; its line ends made "\n"; read on the worker.
 ****************************************************************************/

static void text_done(FAR struct files_text_s *t, int ret, FAR void *arg)
{
  FAR struct pnut_loop_s *loop = arg;

  assert_int_equal(ret, 0);
  pnut_loop_stop(loop, 0);
}

static void test_fileops_text(void **state)
{
  static char buf[FILES_TEXT_MAX + 1];
  static char big[FILES_TEXT_MAX + 2];
  FAR struct pnut_loop_s *loop;
  struct files_text_s t;
  char path[FILES_PATH_MAX];
  size_t len;

  assert_true(files_is_text("notes.txt"));
  assert_true(files_is_text("README.TXT"));
  assert_true(files_is_text("Trip.md"));
  assert_true(files_is_text("data.Csv"));
  assert_true(files_is_text("boot.log"));
  assert_false(files_is_text(".txt"));
  assert_false(files_is_text("zakopane.gpx"));
  assert_false(files_is_text("md"));
  assert_false(files_is_text("notes.txt.gz"));

  put("Trip.md", "# Trip\r\nDay one\r\n");
  path_of(path, sizeof(path), "Trip.md");
  assert_int_equal(files_read_text(path, buf, sizeof(buf), &len), 0);
  assert_int_equal(len, 17);
  assert_string_equal(buf, "# Trip\r\nDay one\r\n");

  memset(big, 'x', FILES_TEXT_MAX);
  put("full.txt", big);
  path_of(path, sizeof(path), "full.txt");
  assert_int_equal(files_read_text(path, buf, sizeof(buf), &len), 0);
  assert_int_equal(len, FILES_TEXT_MAX);
  assert_int_equal(strlen(buf), FILES_TEXT_MAX);

  big[FILES_TEXT_MAX] = 'x';
  put("over.txt", big);
  path_of(path, sizeof(path), "over.txt");
  assert_int_equal(files_read_text(path, buf, sizeof(buf), &len), -EFBIG);
  assert_int_equal(len, 0);

  folder("dir.txt");
  path_of(path, sizeof(path), "dir.txt");
  assert_int_equal(files_read_text(path, buf, sizeof(buf), &len),
                   -EISDIR);
  path_of(path, sizeof(path), "gone.txt");
  assert_int_equal(files_read_text(path, buf, sizeof(buf), &len),
                   -ENOENT);

  strcpy(buf, "a\r\nb\rc\n\r\r\nd\r");
  assert_int_equal(files_text_lines(buf, strlen(buf)), 10);
  assert_string_equal(buf, "a\nb\nc\n\n\nd\n");

  memset(&t, 0, sizeof(t));
  assert_int_equal(pnut_loop_create(NULL, &loop), 0);
  path_of(path, sizeof(path), "Trip.md");
  assert_int_equal(files_start_read_text(loop, &t, path, buf, sizeof(buf),
                                         text_done, loop), 0);
  assert_true(t.busy);
  assert_int_equal(files_start_read_text(loop, &t, path, buf, sizeof(buf),
                                         text_done, loop), -EBUSY);
  assert_int_equal(pnut_loop_run(loop), 0);
  pnut_loop_destroy(loop);
  assert_false(t.busy);
  assert_int_equal(t.len, 17);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_fileops_names),
    cmocka_unit_test_setup_teardown(test_fileops_rename, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fileops_rename_case, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_fileops_remove, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fileops_remove_fails, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_fileops_jobs, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fileops_text, setup, teardown),
  };

  return cmocka_run_group_tests_name("fileops", tests, NULL, NULL);
}
