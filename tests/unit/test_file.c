/****************************************************************************
 * pnut-os/tests/unit/test_file.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* libpnut's safe file writes (pnut/file.h), in a folder of the test's
 * own under /tmp; fsync() is the test's (__wrap_fsync()), to fail as a
 * full or failing disk does.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include <cmocka.h>

#include <pnut/file.h>

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[] = "/tmp/pnut-file-XXXXXX";
static int g_fsync_err;           /* fsync() fails with it; 0: it works */

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

int __real_fsync(int fd);
int __wrap_fsync(int fd);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

int __wrap_fsync(int fd)
{
  if (g_fsync_err != 0)
    {
      errno = g_fsync_err;
      return -1;
    }

  return __real_fsync(fd);
}

static void read_file(FAR const char *path, FAR char *buf, size_t size)
{
  ssize_t n;
  int fd;

  fd = open(path, O_RDONLY);
  assert_true(fd >= 0);
  n = read(fd, buf, size - 1);
  assert_true(n >= 0);
  buf[n] = '\0';
  close(fd);
}

static bool exists(FAR const char *path)
{
  struct stat st;

  return stat(path, &st) == 0;
}

static int setup(void **state)
{
  strcpy(g_dir, "/tmp/pnut-file-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  g_fsync_err = 0;
  return 0;
}

static int teardown(void **state)
{
  char cmd[64];

  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
  assert_int_equal(system(cmd), 0);
  return 0;
}

/* A file written whole, its folders made, then replaced; nothing left
 * beside it
 */

static void test_file_replace(void **state)
{
  char path[96];
  char temp[104];
  char buf[64];
  struct stat st;

  snprintf(path, sizeof(path), "%s/data/places/place-1", g_dir);
  snprintf(temp, sizeof(temp), "%s" PNUT_FILE_NEW, path);

  assert_int_equal(pnut_file_replace(path, "first", 5), 0);
  read_file(path, buf, sizeof(buf));
  assert_string_equal(buf, "first");
  assert_int_equal(stat(path, &st), 0);
  assert_int_equal(st.st_mode & 0777, 0600);
  snprintf(buf, sizeof(buf), "%s/data", g_dir);
  assert_int_equal(stat(buf, &st), 0);
  assert_int_equal(st.st_mode & 0777, 0700);

  assert_int_equal(pnut_file_replace(path, "second", 6), 0);
  read_file(path, buf, sizeof(buf));
  assert_string_equal(buf, "second");
  assert_false(exists(temp));

  assert_int_equal(pnut_file_replace(path, "", 0), 0);
  read_file(path, buf, sizeof(buf));
  assert_string_equal(buf, "");
}

/* A flush that fails keeps the last good file, and removes the one
 * beside it; a file system without fsync() is written all the same
 */

static void test_file_kept(void **state)
{
  char path[96];
  char temp[104];
  char buf[64];

  snprintf(path, sizeof(path), "%s/place-1", g_dir);
  snprintf(temp, sizeof(temp), "%s" PNUT_FILE_NEW, path);
  assert_int_equal(pnut_file_replace(path, "good", 4), 0);

  g_fsync_err = EIO;
  assert_int_equal(pnut_file_replace(path, "half", 4), -EIO);
  read_file(path, buf, sizeof(buf));
  assert_string_equal(buf, "good");
  assert_false(exists(temp));

  g_fsync_err = ENOSPC;
  assert_int_equal(pnut_file_replace(path, "full", 4), -ENOSPC);
  read_file(path, buf, sizeof(buf));
  assert_string_equal(buf, "good");

  g_fsync_err = EINVAL;
  assert_int_equal(pnut_file_replace(path, "anew", 4), 0);
  read_file(path, buf, sizeof(buf));
  assert_string_equal(buf, "anew");
  assert_false(exists(temp));
}

/* The steps, and what they refuse: a folder in the way, a name too long
 * with ".new", a temp's buffer too small, a path of no name
 */

static void test_file_steps(void **state)
{
  char name[NAME_MAX + 2];
  char path[NAME_MAX + 96];
  char temp[NAME_MAX + 104];
  char buf[64];
  int fd;

  snprintf(path, sizeof(path), "%s/notes", g_dir);
  fd = pnut_file_open_new(path, temp, sizeof(temp));
  assert_true(fd >= 0);
  assert_int_equal(pnut_file_write(fd, "a note", 6), 0);
  assert_int_equal(pnut_file_close_new(fd), 0);
  assert_int_equal(rename(temp, path), 0);
  read_file(path, buf, sizeof(buf));
  assert_string_equal(buf, "a note");

  /* A file where a folder would be */

  snprintf(path, sizeof(path), "%s/notes/inside", g_dir);
  assert_int_equal(pnut_file_replace(path, "x", 1), -ENOTDIR);

  /* Its name with ".new" past NAME_MAX; just within it */

  memset(name, 'n', sizeof(name) - 1);
  name[NAME_MAX - 3] = '\0';
  snprintf(path, sizeof(path), "%s/%s", g_dir, name);
  assert_int_equal(pnut_file_open_new(path, temp, sizeof(temp)),
                   -ENAMETOOLONG);
  name[NAME_MAX - 4] = '\0';
  snprintf(path, sizeof(path), "%s/%s", g_dir, name);
  assert_int_equal(pnut_file_replace(path, "x", 1), 0);

  snprintf(path, sizeof(path), "%s/notes", g_dir);
  assert_int_equal(pnut_file_open_new(path, temp, strlen(path) + 4),
                   -ENAMETOOLONG);
  snprintf(path, sizeof(path), "%s/", g_dir);
  assert_int_equal(pnut_file_replace(path, "x", 1), -EINVAL);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_file_replace, setup, teardown),
    cmocka_unit_test_setup_teardown(test_file_kept, setup, teardown),
    cmocka_unit_test_setup_teardown(test_file_steps, setup, teardown),
  };

  return cmocka_run_group_tests_name("file", tests, NULL, NULL);
}
