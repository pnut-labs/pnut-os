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
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <pb_encode.h>

#include "pictures.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define APP    "org.example.games"
#define OTHER  "org.example.puzzles"
#define THIRD  "org.example.boards"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[] = "/tmp/pnut-pic-XXXXXX";
static struct pictures_cache_s g_cache;
static FAR void *g_watched;       /* How often this was freed */
static int g_freed;
static size_t g_fail;             /* A malloc() of this size fails */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* malloc() and free(), the linker's --wrap */

FAR void *__real_malloc(size_t size);
FAR void *__wrap_malloc(size_t size);
void __real_free(FAR void *mem);
void __wrap_free(FAR void *mem);

FAR void *__wrap_malloc(size_t size)
{
  return g_fail != 0 && size == g_fail ? NULL : __real_malloc(size);
}

void __wrap_free(FAR void *mem)
{
  g_freed += mem != NULL && mem == g_watched;
  __real_free(mem);
}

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

static int listed(FAR const char *app, FAR const char *name)
{
  char apps[64];

  snprintf(apps, sizeof(apps), "%s/apps", g_dir);
  return pictures_listed(&g_cache, apps, app, name);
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
 *   gone.  As many are kept as a manifest names, the one used longest ago
 *   giving way to one more.  A set is its app's: another app's of the same
 *   name is another.
 ****************************************************************************/

static bool kept(FAR const char *app, FAR const char *name)
{
  FAR struct pictures_s *set;
  bool fresh;

  assert_int_equal(get_of(app, name, &set, &fresh), 0);
  assert_string_equal(set->app, app);
  assert_string_equal(set->set.name, name);
  pictures_put(set);
  return !fresh;
}

static void test_pictures_kept(void **state)
{
  FAR struct pictures_s *men;
  FAR struct pictures_s *set;
  char path[256];
  bool fresh;

  assert_int_equal(PICTURES_KEPT, 4);
  assert_int_equal(get_of(APP, "men", &men, &fresh), 0);
  pictures_put(men);
  path_of(path, APP, "draughts.pic");
  assert_int_equal(unlink(path), 0);
  assert_int_equal(get_of(APP, "men", &set, &fresh), 0);
  assert_false(fresh);
  assert_ptr_equal(set, men);
  assert_non_null(set->cells);
  pictures_put(set);

  /* Three more, then the men used again, then a fifth: the oldest of the
   * others gives way
   */

  assert_false(kept(APP, "first"));
  assert_false(kept(OTHER, "first"));
  assert_false(kept(OTHER, "lamps"));
  assert_true(kept(APP, "men"));
  assert_false(kept(THIRD, "first"));
  assert_true(kept(APP, "men"));
  assert_true(kept(OTHER, "lamps"));
  assert_true(kept(OTHER, "first"));
  assert_true(kept(THIRD, "first"));
  assert_false(kept(APP, "first"));
}

/****************************************************************************
 * Name: test_pictures_in_use
 *
 * Description:
 *   A set a Board still draws from when its place is taken, or when its app
 *   goes, is whole until the Board lets it go, and freed then, not before
 *   and not later.  An app's other sets go with it, and nobody else's.
 ****************************************************************************/

static void test_pictures_in_use(void **state)
{
  FAR struct pictures_s *set;
  FAR struct pictures_s *again;
  bool fresh;
  int i;

  for (i = 0; i < 2; i++)
    {
      assert_int_equal(get_of(APP, "men", &set, &fresh), 0);
      g_watched = set->cells;
      g_freed = 0;
      if (i == 0)
        {
          assert_false(kept(OTHER, "first"));
          assert_false(kept(OTHER, "lamps"));
          assert_false(kept(THIRD, "first"));
          assert_false(kept(THIRD, "lamps"));
        }
      else
        {
          pictures_forget(&g_cache, APP);
          assert_true(kept(THIRD, "lamps"));
        }

      assert_int_equal(g_freed, 0);
      assert_int_equal(pictures_pixel(set, 2, 10, 10), PICTURES_INK);
      assert_int_equal(get_of(APP, "men", &again, &fresh), 0);
      assert_true(fresh);
      assert_ptr_not_equal(again, set);
      pictures_put(set);
      assert_int_equal(g_freed, 1);
      pictures_put(again);
    }

  g_watched = again->cells;
  g_freed = 0;
  pictures_forget(&g_cache, OTHER);
  assert_int_equal(g_freed, 0);
  pictures_forget(&g_cache, APP);
  assert_int_equal(g_freed, 1);
}

/****************************************************************************
 * Name: test_pictures_listed
 *
 * Description:
 *   An app's manifest is read at its first question alone, and its sets'
 *   files not for a question: a set it does not list is told so without a
 *   file read, and one it lists is, the manifest gone.  Another app's
 *   question reads that one's.  Forgotten with its app, it is read again.
 ****************************************************************************/

static void test_pictures_listed(void **state)
{
  char path[256];

  assert_int_equal(listed(APP, "kings"), -ENOENT);
  snprintf(path, sizeof(path), "%s/apps/%s.manifest", g_dir, APP);
  assert_int_equal(unlink(path), 0);
  assert_int_equal(listed(APP, "men"), 0);
  assert_int_equal(listed(APP, "kings"), -ENOENT);
  assert_null(g_cache.kept[0]);
  assert_false(kept(APP, "men"));

  assert_int_equal(listed(OTHER, "men"), -ENOENT);
  assert_int_equal(listed(OTHER, "lamps"), 0);
  manifest(APP, "men", "draughts.pic", 22, "wWbB");
  assert_int_equal(listed(APP, "men"), 0);
  assert_int_equal(unlink(path), 0);
  pictures_forget(&g_cache, OTHER);
  assert_int_equal(listed(APP, "men"), 0);
  pictures_forget(&g_cache, APP);
  assert_int_equal(listed(APP, "men"), -ENOENT);
  assert_int_equal(listed("org.example.none", "men"), -ENOENT);
}

/****************************************************************************
 * Name: test_pictures_for_now
 *
 * Description:
 *   No memory, or no descriptor left, is the phone's trouble and passes: it
 *   is told, nothing is kept, and the next question reads what this one
 *   could not, the manifest and the file alike.
 ****************************************************************************/

static void descriptors(rlim_t most)
{
  struct rlimit limit;

  assert_int_equal(getrlimit(RLIMIT_NOFILE, &limit), 0);
  limit.rlim_cur = most != 0 ? most : limit.rlim_max;
  assert_int_equal(setrlimit(RLIMIT_NOFILE, &limit), 0);
}

static void test_pictures_for_now(void **state)
{
  FAR struct pictures_s *set;
  bool fresh;

  descriptors(3);
  assert_int_equal(listed(APP, "men"), -EMFILE);
  assert_int_equal(get_of(APP, "men", &set, &fresh), -EMFILE);
  descriptors(0);
  assert_int_equal(listed(APP, "men"), 0);
  descriptors(3);
  assert_int_equal(get_of(APP, "men", &set, &fresh), -EMFILE);
  descriptors(0);

  g_fail = 4 * 22 * 6;            /* The cells' */
  assert_int_equal(get_of(APP, "men", &set, &fresh), -ENOMEM);
  g_fail = 0;
  assert_null(g_cache.kept[0]);
  assert_int_equal(get_of(APP, "men", &set, &fresh), 0);
  assert_true(fresh);
  assert_int_equal(set->error, 0);
  pictures_put(set);
}

/****************************************************************************
 * Name: test_pictures_damaged
 *
 * Description:
 *   No pictures, and why: a file missing; a byte short, a byte long; a
 *   folder; a pipe, which nobody writes to and is not waited for; another
 *   magic, side or number of pictures than the manifest's, or what is kept
 *   zero not so; a pixel of a kind there is not.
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
  poke(6, 1);
  assert_int_equal(damaged(), -EINVAL);
  poke(6, 0);
  poke(7, 1);
  assert_int_equal(damaged(), -EINVAL);
  poke(7, 0);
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
  assert_int_equal(rmdir(path), 0);
  assert_int_equal(mkfifo(path, 0644), 0);
  alarm(10);                      /* In place of a test that never ends */
  assert_int_equal(damaged(), -EINVAL);
  alarm(0);
}

/****************************************************************************
 * Name: test_pictures_sides
 *
 * Description:
 *   The least and the most a picture's side may be, 2 and 64 pixels; one
 *   less and one more, and 0, give no pictures, though the file is as the
 *   entry says.
 ****************************************************************************/

struct side_s
{
  int side;
  int error;
};

static void test_pictures_sides(void **state)
{
  static const struct side_s sides[] =
  {
    { 0, -EINVAL },
    { 1, -EINVAL },
    { 2, 0 },
    { 64, 0 },
    { 65, -EINVAL },
  };

  char path[256];
  size_t i;
  int n;
  FILE *f;

  for (i = 0; i < sizeof(sides) / sizeof(sides[0]); i++)
    {
      manifest(APP, "men", "side.pic", sides[i].side, "w");
      path_of(path, APP, "side.pic");
      f = fopen(path, "wb");
      assert_non_null(f);
      fprintf(f, "PIC1%c%c%c%c", sides[i].side, 1, 0, 0);
      for (n = sides[i].side * PICTURES_ROW(sides[i].side); n > 0; n--)
        {
          fputc(0, f);
        }

      assert_int_equal(fclose(f), 0);
      assert_int_equal(damaged(), sides[i].error);
    }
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
  snprintf(cmd, sizeof(cmd), "mkdir -p %s/files/%s && "
           "cp %s/*.pic %s/files/%s/", g_dir, THIRD, PICTURES_DIR, g_dir,
           THIRD);
  assert_int_equal(system(cmd), 0);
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
  manifest(THIRD, "lamps", "lamps.pic", 18, "xX");
  memset(&g_cache, 0, sizeof(g_cache));
  g_watched = NULL;
  g_fail = 0;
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
    cmocka_unit_test_setup_teardown(test_pictures_in_use, setup, teardown),
    cmocka_unit_test_setup_teardown(test_pictures_listed, setup, teardown),
    cmocka_unit_test_setup_teardown(test_pictures_for_now, setup, teardown),
    cmocka_unit_test_setup_teardown(test_pictures_damaged, setup, teardown),
    cmocka_unit_test_setup_teardown(test_pictures_length, setup, teardown),
    cmocka_unit_test_setup_teardown(test_pictures_sides, setup, teardown),
    cmocka_unit_test_setup_teardown(test_pictures_entry, setup, teardown),
  };

  return cmocka_run_group_tests_name("ui_pictures", tests, NULL, NULL);
}
