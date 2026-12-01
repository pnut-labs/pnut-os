/****************************************************************************
 * pnut-os/tests/unit/test_notestore.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Notes' store: a note's file named after its first line, " 2" when the
 * name is taken, renamed when the line changes; front matter kept out of
 * the text and kept on save; pinning; the list's order and its limits;
 * the jobs on a worker.  Made-up notes in a folder of their own.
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
#include <sys/stat.h>
#include <unistd.h>

#include <cmocka.h>

#include <pnut/loop.h>

#include "notestore.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* How rename() fails, if it does: see rename() below */

#define RENAME_OK     0
#define RENAME_NUTTX  1           /* The name replaced goes, then ENOSPC */
#define RENAME_FAIL   2           /* ENOSPC, nothing changed */

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[64];
static char g_text[NOTES_TEXT_MAX + 2];
static int g_rename;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int setup(void **state)
{
  FAR struct notes_s *n;

  g_rename = RENAME_OK;
  strcpy(g_dir, "/tmp/pnut-notes-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  n = calloc(1, sizeof(*n));
  assert_non_null(n);
  assert_int_equal(notes_init(n, g_dir), 0);
  *state = n;
  return 0;
}

static int teardown(void **state)
{
  char path[sizeof(g_dir) + 1 + sizeof(((struct dirent *)0)->d_name)];
  FAR struct dirent *e;
  FAR DIR *d;

  chmod(g_dir, 0700);             /* A test that failed read only */
  d = opendir(g_dir);
  if (d != NULL)
    {
      while ((e = readdir(d)) != NULL)
        {
          if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0)
            {
              snprintf(path, sizeof(path), "%s/%s", g_dir, e->d_name);
              unlink(path);
            }
        }

      closedir(d);
    }

  rmdir(g_dir);
  free(*state);
  return 0;
}

static void put(FAR const char *name, FAR const char *text, time_t mtime)
{
  char path[NOTES_PATH_MAX + 16];
  struct timespec ts[2];
  FILE *f;

  snprintf(path, sizeof(path), "%s/%s", g_dir, name);
  f = fopen(path, "w");
  assert_non_null(f);
  fputs(text, f);
  fclose(f);

  if (mtime != 0)
    {
      ts[0].tv_sec  = mtime;
      ts[0].tv_nsec = 0;
      ts[1] = ts[0];
      assert_int_equal(utimensat(AT_FDCWD, path, ts, 0), 0);
    }
}

/* A file's content, or NULL when there is none */

static FAR const char *get(FAR const char *name)
{
  static char buf[NOTES_TEXT_MAX + NOTES_FRONT_MAX + 16];
  char path[NOTES_PATH_MAX + 16];
  size_t len;
  FILE *f;

  snprintf(path, sizeof(path), "%s/%s", g_dir, name);
  f = fopen(path, "r");
  if (f == NULL)
    {
      return NULL;
    }

  len = fread(buf, 1, sizeof(buf) - 1, f);
  buf[len] = '\0';
  fclose(f);
  return buf;
}

static time_t mtime_of(FAR const char *name)
{
  char path[NOTES_PATH_MAX + 16];
  struct stat st;

  snprintf(path, sizeof(path), "%s/%s", g_dir, name);
  assert_int_equal(stat(path, &st), 0);
  return st.st_mtime;
}

static int save(FAR struct notes_s *n, FAR const char *name,
                FAR const char *text, FAR char *saved)
{
  return notes_save(n, name, text, strlen(text), saved);
}

static FAR const char *base(FAR const char *text)
{
  static char buf[NOTES_BASE_MAX + 1];

  notes_base(text, strlen(text), buf, NOTES_BASE_MAX);
  return buf;
}

static void test_notes_base(void **state)
{
  char buf[NOTES_BASE_MAX + 1];
  char text[80];

  assert_string_equal(base("Packing list\nsocks"), "Packing list");
  assert_string_equal(base("# Packing list"), "Packing list");
  assert_string_equal(base("## Gate codes ##\n"), "Gate codes ##");
  assert_string_equal(base("\n \n  Shopping  \nmilk"), "Shopping");
  assert_string_equal(base("Trip\r\nday 1"), "Trip");
  assert_string_equal(base("a/b:c*d?e\"f<g>h|i\\j"), "a-b-c-d-e-f-g-h-i-j");
  assert_string_equal(base("in\ttab"), "in-tab");
  assert_string_equal(base(".hidden"), "hidden");
  assert_string_equal(base("Trip... "), "Trip");
  assert_string_equal(base(""), "Note");
  assert_string_equal(base("###\n\n"), "Note");
  assert_string_equal(base("..."), "Note");

  /* Cut to 60 bytes, never inside a character */

  memset(text, 'a', 70);
  text[70] = '\0';
  assert_int_equal(strlen(base(text)), NOTES_BASE_MAX);
  memset(text, 'a', 59);
  strcpy(text + 59, "\xc5\xbc" "b");
  assert_int_equal(strlen(base(text)), 59);

  /* Only the text given, and a smaller cut, then the trim again */

  notes_base("Lists\nmore", 3, buf, NOTES_BASE_MAX);
  assert_string_equal(buf, "Lis");
  notes_base("ab cd", 5, buf, 3);
  assert_string_equal(buf, "ab");
}

static void test_notes_save_new(void **state)
{
  FAR struct notes_s *n = *state;
  char saved[NOTES_NAME_MAX + 1];

  assert_int_equal(notes_list(n), 0);
  assert_int_equal(n->count, 0);

  assert_int_equal(save(n, NULL, "Packing list\n\nsocks\n", saved), 0);
  assert_string_equal(saved, "Packing list.md");
  assert_string_equal(get("Packing list.md"), "Packing list\n\nsocks\n");
  assert_null(get(NOTES_TEMP));
  assert_int_equal(n->all, 1);
  assert_int_equal(n->bytes, strlen("Packing list\n\nsocks\n"));

  assert_int_equal(notes_list(n), 0);
  assert_int_equal(n->count, 1);
  assert_string_equal(n->entries[0].name, "Packing list.md");
  assert_string_equal(n->entries[0].title, "Packing list");
  assert_string_equal(n->entries[0].preview, "socks");
  assert_false(n->entries[0].pinned);
  assert_int_equal(n->entries[0].size, strlen("Packing list\n\nsocks\n"));
  assert_true(n->entries[0].modified > 0);
  assert_int_equal(notes_find(n, "Packing list.md"), 0);
  assert_int_equal(notes_find(n, "Other.md"), -1);
}

static void test_notes_clash(void **state)
{
  FAR struct notes_s *n = *state;
  char saved[NOTES_NAME_MAX + 1];
  char text[80];

  assert_int_equal(save(n, NULL, "Packing list\none", saved), 0);
  assert_string_equal(saved, "Packing list.md");
  assert_int_equal(save(n, NULL, "Packing list\ntwo", saved), 0);
  assert_string_equal(saved, "Packing list 2.md");
  assert_int_equal(save(n, NULL, "# Packing list\nthree", saved), 0);
  assert_string_equal(saved, "Packing list 3.md");

  /* A note keeps its own name */

  assert_int_equal(save(n, "Packing list 2.md", "Packing list\nTWO", saved),
                   0);
  assert_string_equal(saved, "Packing list 2.md");
  assert_string_equal(get("Packing list 2.md"), "Packing list\nTWO");
  assert_string_equal(get("Packing list.md"), "Packing list\none");
  assert_int_equal(n->all, 3);

  /* A long first line: 60 bytes, and the number within 64 */

  memset(text, 'x', 70);
  text[70] = '\0';
  assert_int_equal(save(n, NULL, text, saved), 0);
  assert_int_equal(strlen(saved), NOTES_BASE_MAX + 3);
  assert_int_equal(save(n, NULL, text, saved), 0);
  assert_true(strlen(saved) <= NOTES_NAME_MAX);
  assert_string_equal(saved + strlen(saved) - 6, "x 2.md");
}

static void test_notes_rename(void **state)
{
  FAR struct notes_s *n = *state;
  char saved[NOTES_NAME_MAX + 1];

  assert_int_equal(save(n, NULL, "Packing list\nsocks", saved), 0);
  assert_int_equal(save(n, "Packing list.md", "Trip list\nsocks", saved),
                   0);
  assert_string_equal(saved, "Trip list.md");
  assert_null(get("Packing list.md"));
  assert_string_equal(get("Trip list.md"), "Trip list\nsocks");
  assert_int_equal(n->all, 1);
  assert_int_equal(n->bytes, strlen("Trip list\nsocks"));

  /* Gone meanwhile */

  assert_int_equal(save(n, "Packing list.md", "x", saved), -ENOENT);
}

static void test_notes_front_matter(void **state)
{
  FAR struct notes_s *n = *state;
  char saved[NOTES_NAME_MAX + 1];
  size_t len;

  put("Gate codes.md",
      "---\ntags: home\npinned: true\n---\nGate codes\n\n1234\n", 100);
  assert_int_equal(notes_list(n), 0);
  assert_int_equal(n->count, 1);
  assert_true(n->entries[0].pinned);
  assert_string_equal(n->entries[0].title, "Gate codes");
  assert_string_equal(n->entries[0].preview, "1234");

  assert_int_equal(notes_read(n, "Gate codes.md", g_text, sizeof(g_text),
                              &len), 0);
  assert_string_equal(g_text, "Gate codes\n\n1234\n");
  assert_int_equal(len, strlen(g_text));

  /* Saved: the front matter stays, pinned first */

  assert_int_equal(save(n, "Gate codes.md", "Door codes\n5678\n", saved), 0);
  assert_string_equal(saved, "Door codes.md");
  assert_string_equal(get("Door codes.md"),
                      "---\npinned: true\ntags: home\n---\nDoor codes\n"
                      "5678\n");

  /* Not front matter: no end, or not at the start */

  put("A.md", "---\nno end\n", 0);
  assert_int_equal(notes_read(n, "A.md", g_text, sizeof(g_text), &len), 0);
  assert_string_equal(g_text, "---\nno end\n");
  put("B.md", "Title\n---\npinned: true\n---\n", 0);
  assert_int_equal(notes_read(n, "B.md", g_text, sizeof(g_text), &len), 0);
  assert_string_equal(g_text, "Title\n---\npinned: true\n---\n");

  /* CRLF, and an empty front matter */

  put("C.md", "---\r\npinned: true\r\n---\r\nC\r\n", 0);
  assert_int_equal(notes_read(n, "C.md", g_text, sizeof(g_text), &len), 0);
  assert_string_equal(g_text, "C\r\n");
  put("D.md", "---\n---\nD\n", 0);
  assert_int_equal(notes_read(n, "D.md", g_text, sizeof(g_text), &len), 0);
  assert_string_equal(g_text, "D\n");
  assert_int_equal(notes_list(n), 0);
  assert_true(n->entries[notes_find(n, "C.md")].pinned);
  assert_false(n->entries[notes_find(n, "D.md")].pinned);
}

/* A text that begins as front matter does gets an empty one before it,
 * so that it reads back as it was written
 */

static void test_notes_dashes(void **state)
{
  FAR struct notes_s *n = *state;
  char saved[NOTES_NAME_MAX + 1];
  size_t len;

  assert_int_equal(save(n, NULL, "---\nRule\n---\nbody", saved), 0);
  assert_string_equal(saved, "Rule.md");
  assert_string_equal(get("Rule.md"), "---\n---\n---\nRule\n---\nbody");
  assert_int_equal(notes_read(n, "Rule.md", g_text, sizeof(g_text), &len),
                   0);
  assert_string_equal(g_text, "---\nRule\n---\nbody");

  assert_int_equal(notes_pin(n, "Rule.md", true), 0);
  assert_int_equal(notes_read(n, "Rule.md", g_text, sizeof(g_text), &len),
                   0);
  assert_string_equal(g_text, "---\nRule\n---\nbody");
  assert_int_equal(notes_pin(n, "Rule.md", false), 0);
  assert_string_equal(get("Rule.md"), "---\n---\n---\nRule\n---\nbody");
}

static void test_notes_pin(void **state)
{
  FAR struct notes_s *n = *state;
  size_t len;

  put("Book ideas.md", "Book ideas\nA lighthouse keeper\n", 200);
  put("Old.md", "Old\n", 100);
  assert_int_equal(notes_list(n), 0);
  assert_string_equal(n->entries[0].name, "Book ideas.md");

  assert_int_equal(notes_pin(n, "Old.md", true), 0);
  assert_string_equal(get("Old.md"), "---\npinned: true\n---\nOld\n");
  assert_int_equal(mtime_of("Old.md"), 100);
  assert_int_equal(n->bytes, strlen("Book ideas\nA lighthouse keeper\n") +
                             strlen("---\npinned: true\n---\nOld\n"));

  assert_int_equal(notes_list(n), 0);
  assert_string_equal(n->entries[0].name, "Old.md");
  assert_true(n->entries[0].pinned);
  assert_string_equal(n->entries[1].name, "Book ideas.md");

  /* Again: nothing to do; then off, and the front matter goes */

  assert_int_equal(notes_pin(n, "Old.md", true), 0);
  assert_int_equal(notes_pin(n, "Old.md", false), 0);
  assert_string_equal(get("Old.md"), "Old\n");
  assert_int_equal(mtime_of("Old.md"), 100);
  assert_int_equal(notes_read(n, "Old.md", g_text, sizeof(g_text), &len),
                   0);
  assert_string_equal(g_text, "Old\n");

  /* Other lines keep the front matter */

  put("Tagged.md", "---\ntags: x\n---\nTagged\n", 50);
  assert_int_equal(notes_pin(n, "Tagged.md", true), 0);
  assert_string_equal(get("Tagged.md"),
                      "---\npinned: true\ntags: x\n---\nTagged\n");
  assert_int_equal(notes_pin(n, "Tagged.md", false), 0);
  assert_string_equal(get("Tagged.md"), "---\ntags: x\n---\nTagged\n");

  assert_int_equal(notes_pin(n, "Gone.md", true), -ENOENT);
}

static void test_notes_order(void **state)
{
  FAR struct notes_s *n = *state;

  put("One.md", "One\n", 100);
  put("Three.md", "Three\n", 300);
  put("Two.md", "Two\n", 200);
  put("Pinned.md", "---\npinned: true\n---\nPinned\n", 50);
  put("Also.md", "Also\n", 200);

  /* Not notes: other files, hidden ones, folders; a save's leftover */

  put("readme.txt", "x", 0);
  put(".hidden.md", "x", 0);
  put(NOTES_TEMP, " \n\n", 0);
  assert_int_equal(mkdir(strcat(strcpy((char *)g_text, g_dir), "/sub.md"),
                         0700), 0);

  assert_int_equal(notes_list(n), 0);
  assert_int_equal(n->count, 5);
  assert_int_equal(n->all, 5);
  assert_string_equal(n->entries[0].name, "Pinned.md");
  assert_string_equal(n->entries[1].name, "Three.md");
  assert_string_equal(n->entries[2].name, "Also.md");
  assert_string_equal(n->entries[3].name, "Two.md");
  assert_string_equal(n->entries[4].name, "One.md");
  assert_null(get(NOTES_TEMP));
  rmdir(g_text);
}

/* A save's file left by a restart: on NuttX, a rename removes the old
 * note first, so it may be the only copy; it is put in place under a
 * name of its own, unless there is nothing in it
 */

static void test_notes_recover(void **state)
{
  FAR struct notes_s *n = *state;

  put(NOTES_TEMP, "Draft\nhalf", 0);
  assert_int_equal(notes_list(n), 0);
  assert_null(get(NOTES_TEMP));
  assert_string_equal(get("Draft.md"), "Draft\nhalf");
  assert_int_equal(n->count, 1);
  assert_int_equal(n->all, 1);

  /* Its name taken: beside it */

  put(NOTES_TEMP, "---\npinned: true\n---\nDraft\nnewer", 0);
  assert_int_equal(notes_list(n), 0);
  assert_string_equal(get("Draft.md"), "Draft\nhalf");
  assert_string_equal(get("Draft 2.md"),
                      "---\npinned: true\n---\nDraft\nnewer");
  assert_int_equal(n->count, 2);
  assert_true(n->entries[0].pinned);

  /* Nothing in it: gone */

  put(NOTES_TEMP, "---\npinned: true\n---\n \n", 0);
  assert_int_equal(notes_list(n), 0);
  assert_null(get(NOTES_TEMP));
  assert_int_equal(n->count, 2);
}

/* The leftover is put in place before the first save or pin, which write
 * a save's file of their own, even with no list before them
 */

static void test_notes_recover_first(void **state)
{
  FAR struct notes_s *n = *state;
  char saved[NOTES_NAME_MAX + 1];

  put(NOTES_TEMP, "Draft\nhalf", 0);
  assert_int_equal(save(n, NULL, "Shopping\nmilk", saved), 0);
  assert_string_equal(saved, "Shopping.md");
  assert_string_equal(get("Draft.md"), "Draft\nhalf");
  assert_null(get(NOTES_TEMP));
  assert_int_equal(n->all, 2);

  /* After a restart: a pin first */

  put(NOTES_TEMP, "Later\nmore", 0);
  assert_int_equal(notes_init(n, g_dir), 0);
  assert_int_equal(notes_pin(n, "Shopping.md", true), 0);
  assert_string_equal(get("Later.md"), "Later\nmore");
  assert_string_equal(get("Shopping.md"),
                      "---\npinned: true\n---\nShopping\nmilk");
  assert_null(get(NOTES_TEMP));

  /* One that can't be put in place (a folder it can't be renamed in,
   * where a save's file could still be written over) stops a save, not
   * the list; once it can be, it is counted
   */

  if (geteuid() == 0)
    {
      return;                     /* Root renames in any folder */
    }

  put(NOTES_TEMP, "Later\nagain", 0);
  assert_int_equal(notes_init(n, g_dir), 0);
  assert_int_equal(chmod(g_dir, 0500), 0);
  assert_true(save(n, NULL, "Other\ntext", saved) < 0);
  assert_int_equal(notes_list(n), 0);
  assert_int_equal(n->all, 3);
  assert_int_equal(chmod(g_dir, 0700), 0);
  assert_string_equal(get(NOTES_TEMP), "Later\nagain");

  assert_int_equal(save(n, NULL, "Other\ntext", saved), 0);
  assert_string_equal(get("Later 2.md"), "Later\nagain");
  assert_string_equal(get("Other.md"), "Other\ntext");
  assert_null(get(NOTES_TEMP));
  assert_int_equal(n->all, 5);
}

/* A rename that fails: on NuttX the note it replaces is gone by then,
 * as on a full flash, and the save's file is its only copy; it is kept,
 * and nothing writes over it until it is put in place.  Where the note
 * is still there, or the name was a new one, the save's file goes: the
 * text is still the caller's, and a retry leaves one note.
 */

static void test_notes_rename_fails(void **state)
{
  FAR struct notes_s *n = *state;
  char saved[NOTES_NAME_MAX + 1];

  assert_int_equal(save(n, NULL, "Trip\nold text", saved), 0);
  assert_int_equal(n->all, 1);

  g_rename = RENAME_NUTTX;
  assert_int_equal(save(n, "Trip.md", "Trip\nnew text", saved), -ENOSPC);
  assert_null(get("Trip.md"));
  assert_string_equal(get(NOTES_TEMP), "Trip\nnew text");

  /* Still failing: the save's file is not written over */

  assert_int_equal(save(n, "Trip.md", "Trip\nnewer", saved), -ENOSPC);
  assert_string_equal(get(NOTES_TEMP), "Trip\nnew text");
  assert_int_equal(notes_pin(n, "Trip.md", true), -ENOSPC);
  assert_string_equal(get(NOTES_TEMP), "Trip\nnew text");

  /* Room again: put in place, then saved, one note */

  g_rename = RENAME_OK;
  assert_int_equal(save(n, "Trip.md", "Trip\nnewer", saved), 0);
  assert_string_equal(saved, "Trip.md");
  assert_string_equal(get("Trip.md"), "Trip\nnewer");
  assert_null(get(NOTES_TEMP));
  assert_null(get("Trip 2.md"));
  assert_int_equal(n->all, 1);
  assert_int_equal(n->bytes, strlen("Trip\nnewer"));

  /* The note still there: the save's file goes, no second note */

  g_rename = RENAME_FAIL;
  assert_int_equal(save(n, "Trip.md", "Trip\nlast", saved), -ENOSPC);
  assert_string_equal(get("Trip.md"), "Trip\nnewer");
  assert_null(get(NOTES_TEMP));

  /* A new name: a new note, a changed first line; the old file stays */

  g_rename = RENAME_NUTTX;
  assert_int_equal(save(n, NULL, "Plan\nx", saved), -ENOSPC);
  assert_null(get("Plan.md"));
  assert_null(get(NOTES_TEMP));
  assert_int_equal(save(n, "Trip.md", "Tour\ny", saved), -ENOSPC);
  assert_string_equal(get("Trip.md"), "Trip\nnewer");
  assert_null(get("Tour.md"));
  assert_null(get(NOTES_TEMP));

  g_rename = RENAME_OK;
  assert_int_equal(save(n, NULL, "Plan\nx", saved), 0);
  assert_int_equal(save(n, "Trip.md", "Tour\ny", saved), 0);
  assert_string_equal(saved, "Tour.md");
  assert_null(get("Trip.md"));
  assert_int_equal(notes_list(n), 0);
  assert_int_equal(n->count, 2);
  assert_int_equal(n->all, 2);

  /* A pin: the note, pinned, comes back with the next list */

  g_rename = RENAME_NUTTX;
  assert_int_equal(notes_pin(n, "Tour.md", true), -ENOSPC);
  assert_null(get("Tour.md"));
  assert_string_equal(get(NOTES_TEMP), "---\npinned: true\n---\nTour\ny");

  g_rename = RENAME_OK;
  assert_int_equal(notes_list(n), 0);
  assert_null(get(NOTES_TEMP));
  assert_int_equal(n->count, 2);
  assert_int_equal(n->all, 2);
  assert_true(n->entries[0].pinned);
  assert_string_equal(n->entries[0].title, "Tour");
  assert_string_equal(get(n->entries[0].name),
                      "---\npinned: true\n---\nTour\ny");
}

/* Only a list writes the list: the other calls leave it as it was, so
 * that the loop may answer rows from it while they run
 */

static void test_notes_list_kept(void **state)
{
  FAR struct notes_s *n = *state;
  FAR struct notes_s *copy;
  char saved[NOTES_NAME_MAX + 1];
  char text[64];
  size_t len;

  put("Shopping.md", "Shopping\nmilk", 1790000000);
  put("Packing list.md", "Packing list\nsocks", 1790100000);
  assert_int_equal(notes_list(n), 0);
  copy = malloc(sizeof(*copy));
  assert_non_null(copy);
  memcpy(copy, n, sizeof(*n));

  assert_int_equal(save(n, "Shopping.md", "Groceries\nmilk", saved), 0);
  assert_int_equal(save(n, NULL, "Ideas", saved), 0);
  assert_int_equal(notes_pin(n, "Packing list.md", true), 0);
  assert_int_equal(notes_read(n, "Packing list.md", text, sizeof(text),
                              &len), 0);
  assert_int_equal(notes_delete(n, "Ideas.md"), 0);

  assert_int_equal(n->count, copy->count);
  assert_memory_equal(n->entries, copy->entries, sizeof(n->entries));
  free(copy);
}

static void test_notes_limits(void **state)
{
  FAR struct notes_s *n = *state;
  char saved[NOTES_NAME_MAX + 1];
  char name[NOTES_NAME_MAX + 8];
  int i;

  /* A note: 32 KB */

  memset(g_text, 'a', NOTES_TEXT_MAX + 1);
  assert_int_equal(notes_save(n, NULL, g_text, NOTES_TEXT_MAX + 1, saved),
                   -EFBIG);
  assert_int_equal(notes_save(n, NULL, g_text, NOTES_TEXT_MAX, saved), 0);
  assert_int_equal(n->bytes, NOTES_TEXT_MAX);

  /* Nothing in it: not saved */

  assert_int_equal(save(n, NULL, " \n\t\n", saved), -ENODATA);
  assert_int_equal(n->all, 1);

  /* All notes: 256 KB */

  for (i = 1; i < 8; i++)
    {
      g_text[0] = 'b' + i;
      assert_int_equal(notes_save(n, NULL, g_text, NOTES_TEXT_MAX, saved),
                       0);
    }

  assert_int_equal(n->bytes, NOTES_ALL_MAX);
  assert_int_equal(save(n, NULL, "One more", saved), -ENOSPC);
  assert_int_equal(n->all, 8);

  /* A smaller text fits again */

  g_text[0] = 'c';
  snprintf(name, sizeof(name), "c%.59s.md", g_text + 1);
  assert_int_equal(notes_save(n, name, g_text, 10, saved), 0);
  assert_int_equal(save(n, NULL, "One more", saved), 0);

  /* Counted afresh by a new store, as at start */

  assert_int_equal(notes_init(n, g_dir), 0);
  assert_int_equal(save(n, NULL, "Another\n", saved), 0);
  assert_int_equal(n->all, 10);
  assert_int_equal(n->bytes, 7 * NOTES_TEXT_MAX + 10 + 8 + 8);
}

static void test_notes_many(void **state)
{
  FAR struct notes_s *n = *state;
  char saved[NOTES_NAME_MAX + 1];
  char name[32];
  char text[32];
  int i;

  /* 205 notes: the 200 newest listed, the pinned old one among them */

  for (i = 0; i < NOTES_MAX + 5; i++)
    {
      snprintf(name, sizeof(name), "n%03d.md", i);
      snprintf(text, sizeof(text), "%sn%03d\n",
               i == 0 ? "---\npinned: true\n---\n" : "", i);
      put(name, text, 1000 + i);
    }

  assert_int_equal(notes_list(n), 0);
  assert_int_equal(n->count, NOTES_MAX);
  assert_int_equal(n->all, NOTES_MAX + 5);
  assert_string_equal(n->entries[0].name, "n000.md");
  assert_string_equal(n->entries[1].name, "n204.md");
  assert_string_equal(n->entries[NOTES_MAX - 1].name, "n006.md");

  /* No 206th; an edit still saves */

  assert_int_equal(save(n, NULL, "New\n", saved), -ENOSPC);
  assert_int_equal(save(n, "n100.md", "n100\nmore\n", saved), 0);
  assert_string_equal(saved, "n100.md");

  /* A delete makes room */

  for (i = 0; i < 6; i++)
    {
      snprintf(name, sizeof(name), "n%03d.md", 199 + i);
      assert_int_equal(notes_delete(n, name), 0);
    }

  assert_int_equal(n->all, NOTES_MAX - 1);
  assert_int_equal(save(n, NULL, "New\n", saved), 0);
}

static void test_notes_read_delete(void **state)
{
  FAR struct notes_s *n = *state;
  char saved[NOTES_NAME_MAX + 1];
  char small[8];
  size_t len;

  assert_int_equal(save(n, NULL, "Shopping\nmilk\n", saved), 0);
  assert_int_equal(notes_read(n, saved, small, sizeof(small), &len),
                   -EFBIG);
  assert_int_equal(notes_read(n, "Gone.md", small, sizeof(small), &len),
                   -ENOENT);

  assert_int_equal(notes_delete(n, saved), 0);
  assert_null(get(saved));
  assert_int_equal(n->all, 0);
  assert_int_equal(n->bytes, 0);
  assert_int_equal(notes_delete(n, saved), -ENOENT);

  /* Names that are not a note's */

  assert_int_equal(notes_delete(n, "../x.md"), -EINVAL);
  assert_int_equal(notes_delete(n, NOTES_TEMP), -EINVAL);
  assert_int_equal(notes_read(n, "a/b.md", small, sizeof(small), &len),
                   -EINVAL);
}

static void test_notes_no_folder(void **state)
{
  FAR struct notes_s *n = *state;
  char saved[NOTES_NAME_MAX + 1];
  char dir[NOTES_DIR_MAX + 8];

  /* None yet: no notes; the first save makes it */

  snprintf(dir, sizeof(dir), "%s/a/b", g_dir);
  assert_int_equal(notes_init(n, dir), 0);
  assert_int_equal(notes_list(n), 0);
  assert_int_equal(n->count, 0);
  assert_int_equal(save(n, NULL, "First\n", saved), 0);
  assert_int_equal(notes_list(n), 0);
  assert_int_equal(n->count, 1);
  assert_int_equal(notes_delete(n, saved), 0);
  rmdir(dir);
  dir[strlen(dir) - 2] = '\0';
  rmdir(dir);

  memset(dir, 'd', sizeof(dir) - 1);
  dir[sizeof(dir) - 1] = '\0';
  assert_int_equal(notes_init(n, dir), -ENAMETOOLONG);
}

/* The jobs: on a worker, done on the loop, one at a time */

struct jobs_s
{
  pthread_t thread;
  FAR struct pnut_loop_s *loop;
  int step;
  int rets[4];
};

static void jobs_done(FAR struct notes_s *n, int ret, FAR void *arg)
{
  FAR struct jobs_s *j = arg;
  FAR struct pnut_loop_s *loop = j->loop;

  assert_true(pthread_equal(pthread_self(), j->thread));
  assert_false(n->busy);
  j->rets[j->step++] = ret;
  switch (j->step)
    {
      case 1:
        assert_string_equal(n->job.name, "Packing list.md");
        assert_int_equal(notes_start_list(loop, n, jobs_done, j), 0);
        break;

      case 2:
        assert_int_equal(n->count, 1);
        assert_int_equal(notes_start_read(loop, n, "Packing list.md",
                                          g_text, sizeof(g_text),
                                          jobs_done, j), 0);
        break;

      case 3:
        assert_int_equal(n->job.len, strlen("Packing list\nsocks\n"));
        assert_string_equal(g_text, "Packing list\nsocks\n");
        assert_int_equal(notes_start_pin(loop, n, "Packing list.md", true,
                                         jobs_done, j), 0);
        break;

      default:
        pnut_loop_stop(loop, 0);
        break;
    }
}

static void test_notes_jobs(void **state)
{
  FAR struct notes_s *n = *state;
  struct jobs_s j;

  static const char text[] = "Packing list\nsocks\n";

  memset(&j, 0, sizeof(j));
  j.thread = pthread_self();
  assert_int_equal(pnut_loop_create(NULL, &j.loop), 0);

  assert_int_equal(notes_start_save(j.loop, n, NULL, text, strlen(text),
                                    jobs_done, &j), 0);
  assert_true(n->busy);
  assert_int_equal(notes_start_list(j.loop, n, jobs_done, &j), -EBUSY);
  assert_int_equal(pnut_loop_run(j.loop), 0);
  pnut_loop_destroy(j.loop);

  assert_int_equal(j.step, 4);
  assert_int_equal(j.rets[0], 0);
  assert_int_equal(j.rets[1], 0);
  assert_int_equal(j.rets[2], 0);
  assert_int_equal(j.rets[3], 0);
  assert_string_equal(get("Packing list.md"),
                      "---\npinned: true\n---\nPacking list\nsocks\n");
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* rename() as the store calls it, which g_rename makes fail: on NuttX the
 * name a rename replaces is removed first, then the file system renames
 * (fs/vfs/fs_rename.c), which a full flash can fail
 */

int rename(FAR const char *from, FAR const char *to)
{
  if (g_rename == RENAME_NUTTX)
    {
      unlink(to);
    }

  if (g_rename != RENAME_OK)
    {
      errno = ENOSPC;
      return -1;
    }

  return renameat(AT_FDCWD, from, AT_FDCWD, to);
}

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_notes_base),
    cmocka_unit_test_setup_teardown(test_notes_save_new, setup, teardown),
    cmocka_unit_test_setup_teardown(test_notes_clash, setup, teardown),
    cmocka_unit_test_setup_teardown(test_notes_rename, setup, teardown),
    cmocka_unit_test_setup_teardown(test_notes_front_matter, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notes_dashes, setup, teardown),
    cmocka_unit_test_setup_teardown(test_notes_pin, setup, teardown),
    cmocka_unit_test_setup_teardown(test_notes_order, setup, teardown),
    cmocka_unit_test_setup_teardown(test_notes_recover, setup, teardown),
    cmocka_unit_test_setup_teardown(test_notes_recover_first, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notes_rename_fails, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notes_list_kept, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notes_limits, setup, teardown),
    cmocka_unit_test_setup_teardown(test_notes_many, setup, teardown),
    cmocka_unit_test_setup_teardown(test_notes_read_delete, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_notes_no_folder, setup, teardown),
    cmocka_unit_test_setup_teardown(test_notes_jobs, setup, teardown),
  };

  return cmocka_run_group_tests_name("notestore", tests, NULL, NULL);
}
