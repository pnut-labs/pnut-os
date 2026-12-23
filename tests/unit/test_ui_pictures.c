/****************************************************************************
 * pnut-os/tests/unit/test_ui_pictures.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* An app's sets of pictures (pictures.c): read from the file its manifest
 * names, as tools/mkpictures.py makes it, and kept; a file that is missing,
 * of another length or damaged, and an entry that names no file of the
 * app's folder, give a set without pictures; a set not listed gives none.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <pb_encode.h>

#include "pictures.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define APP    "org.example.games"
#define OTHER  "org.example.puzzles"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[] = "/tmp/pnut-pic-XXXXXX";
static struct pictures_cache_s g_cache;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void path_of(FAR char *path, FAR const char *app,
                    FAR const char *file)
{
  snprintf(path, 256, "%s/files/%s/%s", g_dir, app, file);
}

/* An app's manifest: the stones, and another set */

static void manifest(FAR const char *app, FAR const char *name,
                     FAR const char *file, uint32_t size,
                     FAR const char *letters)
{
  static pnut_app_manifest_t m;
  uint8_t buf[512];
  pb_ostream_t out = pb_ostream_from_buffer(buf, sizeof(buf));
  char path[256];
  FILE *f;

  memset(&m, 0, sizeof(m));
  strcpy(m.icon, "twofold");
  m.pictures_count = 2;
  strcpy(m.pictures[0].name, "first");
  strcpy(m.pictures[0].file, "reversi.pic");
  strcpy(m.pictures[0].letters, "LD");
  m.pictures[0].size = 20;
  strcpy(m.pictures[1].name, name);
  strcpy(m.pictures[1].file, file);
  strcpy(m.pictures[1].letters, letters);
  m.pictures[1].size = size;
  assert_true(pb_encode(&out, PNUT_APP_MANIFEST_FIELDS, &m));
  snprintf(path, sizeof(path), "%s/apps/%s.manifest", g_dir, app);
  f = fopen(path, "wb");
  assert_non_null(f);
  assert_int_equal(fwrite(buf, 1, out.bytes_written, f), out.bytes_written);
  fclose(f);
}

/* The set, whatever its file; or the error */

static int get_of(FAR const char *app, FAR const char *name,
                  FAR struct pictures_s **set, FAR bool *fresh)
{
  char apps[64];
  char files[64];

  snprintf(apps, sizeof(apps), "%s/apps", g_dir);
  snprintf(files, sizeof(files), "%s/files", g_dir);
  *set = NULL;
  return pictures_get(&g_cache, apps, files, app, name, set, fresh);
}

/* A byte of the men's file changed */

static void poke(long at, int value)
{
  char path[256];
  FILE *f;

  path_of(path, APP, "draughts.pic");
  f = fopen(path, "r+b");
  assert_non_null(f);
  assert_int_equal(fseek(f, at, SEEK_SET), 0);
  assert_int_equal(fputc(value, f), value);
  fclose(f);
}

/* The men read now: 0, or why they give no pictures */

static int damaged(void)
{
  FAR struct pictures_s *set;
  bool fresh;
  int error;

  pictures_forget(&g_cache, NULL);
  assert_int_equal(get_of(APP, "men", &set, &fresh), 0);
  assert_true(fresh);
  error = set->error;
  assert_int_equal(set->cells == NULL, error != 0);
  assert_int_equal(pictures_cell(set, 'w'), error != 0 ? -1 : 0);
  pictures_put(set);
  return error;
}

/****************************************************************************
 * Name: test_pictures_read
 *
 * Description:
 *   A set as its drawing has it: its letters' cells in order, a cell's
 *   pixels ink, paper and clear, the paper edge the tool adds.  A letter it
 *   does not have is no cell.
 ****************************************************************************/

static void test_pictures_read(void **state)
{
  FAR struct pictures_s *set;
  bool fresh;

  assert_int_equal(get_of(APP, "men", &set, &fresh), 0);
  assert_true(fresh);
  assert_int_equal(set->error, 0);
  assert_int_equal(set->set.size, 22);
  assert_int_equal(pictures_cell(set, 'w'), 0);
  assert_int_equal(pictures_cell(set, 'B'), 3);
  assert_int_equal(pictures_cell(set, 'q'), -1);
  assert_int_equal(pictures_cell(set, '\0'), -1);
  assert_int_equal(pictures_cell(NULL, 'w'), -1);

  /* The light man: clear at its corner; the edge over its first row, ink
   * in it; paper inside
   */

  assert_int_equal(pictures_pixel(set, 0, 0, 0), PICTURES_CLEAR);
  assert_int_equal(pictures_pixel(set, 0, 10, 1), PICTURES_PAPER);
  assert_int_equal(pictures_pixel(set, 0, 10, 2), PICTURES_INK);
  assert_int_equal(pictures_pixel(set, 0, 10, 10), PICTURES_PAPER);
  assert_int_equal(pictures_pixel(set, 2, 10, 10), PICTURES_INK);
  assert_int_equal(pictures_pixel(set, 3, 21, 21), PICTURES_CLEAR);
  pictures_put(set);
}

/****************************************************************************
 * Name: test_pictures_kept
 *
 * Description:
 *   Read once: a set asked for again is the one kept, though its file has
 *   gone.  Two sets are kept, the one used longest ago giving way to a
 *   third.  An app's go with it, one still in use once let go.
 ****************************************************************************/

static void test_pictures_kept(void **state)
{
  FAR struct pictures_s *men;
  FAR struct pictures_s *set;
  char path[256];
  bool fresh;

  assert_int_equal(get_of(APP, "men", &men, &fresh), 0);
  pictures_put(men);
  path_of(path, APP, "draughts.pic");
  assert_int_equal(unlink(path), 0);
  assert_int_equal(get_of(APP, "men", &set, &fresh), 0);
  assert_false(fresh);
  assert_ptr_equal(set, men);
  assert_non_null(set->cells);
  pictures_put(set);

  /* A second, then the men used again, then a third: the second gives way */

  assert_int_equal(get_of(APP, "first", &set, &fresh), 0);
  pictures_put(set);
  assert_int_equal(get_of(APP, "men", &set, &fresh), 0);
  assert_false(fresh);
  pictures_put(set);
  assert_int_equal(get_of(OTHER, "lamps", &set, &fresh), 0);
  assert_true(fresh);
  pictures_put(set);
  assert_int_equal(get_of(APP, "men", &set, &fresh), 0);
  assert_false(fresh);

  /* In use while its app goes: still whole; asked for again, read again */

  pictures_forget(&g_cache, OTHER);
  assert_ptr_equal(g_cache.kept[0], set);
  pictures_forget(&g_cache, APP);
  assert_null(g_cache.kept[0]);
  assert_int_equal(pictures_pixel(set, 2, 10, 10), PICTURES_INK);
  pictures_put(set);
  assert_int_equal(damaged(), -ENOENT);
}

/****************************************************************************
 * Name: test_pictures_damaged
 *
 * Description:
 *   No pictures, and why: a file missing; a byte short, a byte long; a
 *   folder; another magic, side or number of pictures than the manifest's;
 *   a pixel of a kind there is not.
 ****************************************************************************/

static void test_pictures_damaged(void **state)
{
  char path[256];
  struct stat st;

  path_of(path, APP, "draughts.pic");
  assert_int_equal(stat(path, &st), 0);

  poke(0, 'Q');
  assert_int_equal(damaged(), -EINVAL);
  poke(0, 'P');
  poke(4, 20);
  assert_int_equal(damaged(), -EINVAL);
  poke(4, 22);
  poke(5, 5);
  assert_int_equal(damaged(), -EINVAL);
  poke(5, 4);
  poke(st.st_size - 1, 0x0c);
  assert_int_equal(damaged(), -EINVAL);
  poke(st.st_size - 1, 0);
  assert_int_equal(damaged(), 0);           /* Whole again */
}

static void test_pictures_length(void **state)
{
  char path[256];
  struct stat st;

  path_of(path, APP, "draughts.pic");
  assert_int_equal(stat(path, &st), 0);
  assert_int_equal(truncate(path, st.st_size - 1), 0);
  assert_int_equal(damaged(), -EINVAL);
  assert_int_equal(truncate(path, st.st_size + 1), 0);
  assert_int_equal(damaged(), -EINVAL);
  assert_int_equal(truncate(path, 0), 0);
  assert_int_equal(damaged(), -EINVAL);
  assert_int_equal(unlink(path), 0);
  assert_int_equal(damaged(), -ENOENT);
  assert_int_equal(mkdir(path, 0755), 0);
  assert_int_equal(damaged(), -EINVAL);
}

/****************************************************************************
 * Name: test_pictures_entry
 *
 * Description:
 *   A set the manifest does not list, and an app with none, are told so.
 *   An entry that names a file outside the app's folder, a hidden one, no
 *   side, one too large, no letters, a letter twice or none that is one,
 *   gives no pictures, though a file is there.
 ****************************************************************************/

static void test_pictures_entry(void **state)
{
  FAR struct pictures_s *set;
  bool fresh;

  assert_int_equal(get_of(APP, "kings", &set, &fresh), -ENOENT);
  assert_int_equal(get_of("org.example.none", "men", &set, &fresh),
                   -ENOENT);

  manifest(APP, "men", "men/men.pic", 22, "wWbB");
  assert_int_equal(damaged(), -EINVAL);
  manifest(APP, "men", "../men.pic", 22, "wWbB");
  assert_int_equal(damaged(), -EINVAL);
  manifest(APP, "men", ".pic", 22, "wWbB");
  assert_int_equal(damaged(), -EINVAL);
  manifest(APP, "men", "", 22, "wWbB");
  assert_int_equal(damaged(), -EINVAL);
  manifest(APP, "men", "draughts.pic", 0, "wWbB");
  assert_int_equal(damaged(), -EINVAL);
  manifest(APP, "men", "draughts.pic", 65, "wWbB");
  assert_int_equal(damaged(), -EINVAL);
  manifest(APP, "men", "draughts.pic", 22, "");
  assert_int_equal(damaged(), -EINVAL);
  manifest(APP, "men", "draughts.pic", 22, "wWbw");
  assert_int_equal(damaged(), -EINVAL);
  manifest(APP, "men", "draughts.pic", 22, "wW.B");
  assert_int_equal(damaged(), -EINVAL);
}

static int setup(void **state)
{
  char cmd[1024];

  strcpy(g_dir, "/tmp/pnut-pic-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  snprintf(cmd, sizeof(cmd), "mkdir -p %s/apps %s/files/%s %s/files/%s && "
           "cp %s/*.pic %s/files/%s/ && cp %s/*.pic %s/files/%s/ && "
           "cp %s/draughts.pic %s/files/men.pic && mkdir %s/files/%s/men "
           "&& cp %s/draughts.pic %s/files/%s/men/men.pic", g_dir, g_dir,
           APP, g_dir, OTHER, PICTURES_DIR, g_dir, APP, PICTURES_DIR,
           g_dir, OTHER, PICTURES_DIR, g_dir, g_dir, APP, PICTURES_DIR,
           g_dir, APP);
  assert_int_equal(system(cmd), 0);
  manifest(APP, "men", "draughts.pic", 22, "wWbB");
  manifest(OTHER, "lamps", "lamps.pic", 18, "xX");
  memset(&g_cache, 0, sizeof(g_cache));
  return 0;
}

static int teardown(void **state)
{
  char cmd[64];

  pictures_forget(&g_cache, NULL);
  snprintf(cmd, sizeof(cmd), "rm -r %s", g_dir);
  return system(cmd);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_pictures_read, setup, teardown),
    cmocka_unit_test_setup_teardown(test_pictures_kept, setup, teardown),
    cmocka_unit_test_setup_teardown(test_pictures_damaged, setup, teardown),
    cmocka_unit_test_setup_teardown(test_pictures_length, setup, teardown),
    cmocka_unit_test_setup_teardown(test_pictures_entry, setup, teardown),
  };

  return cmocka_run_group_tests_name("ui_pictures", tests, NULL, NULL);
}
