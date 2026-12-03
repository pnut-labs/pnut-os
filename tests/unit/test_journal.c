/****************************************************************************
 * pnut-os/tests/unit/test_journal.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The apps' journal: items written, changed and removed, and read back
 * after a restart, the latest record winning; ids never going back; the
 * cap; a cut tail cut back; a file longer or shorter than the items have
 * it; a change of several records; compaction; nothing written unread; a
 * rename cut short; and the dates the apps share.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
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

#include "dates.h"
#include "journal.h"
#include "pnut/reminders.pb.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define J_MAX  5

#define RENAME_OK     0
#define RENAME_NUTTX  1           /* The name replaced goes, then ENOSPC */

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct jt_s
{
  struct journal_s j;
  char dir[64];
  char path[96];
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static int g_rename;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void jt_clean(FAR struct jt_s *t)
{
  char path[160];

  unlink(t->path);
  snprintf(path, sizeof(path), "%s%s", t->path, JOURNAL_TEMP);
  unlink(path);
  rmdir(t->dir);
}

static void jt_open(FAR struct jt_s *t)
{
  assert_int_equal(journal_init(&t->j, t->path, PNUT_REMINDER_FIELDS,
                                sizeof(pnut_reminder_t),
                                offsetof(pnut_reminder_t, id),
                                PNUT_REMINDER_SIZE, J_MAX), 0);
  assert_int_equal(journal_load(&t->j), 0);
}

static FAR struct jt_s *jt_new(void)
{
  FAR struct jt_s *t = calloc(1, sizeof(*t));

  assert_non_null(t);
  g_rename = RENAME_OK;
  snprintf(t->dir, sizeof(t->dir), "/tmp/pnut-journal-%d", getpid());
  snprintf(t->path, sizeof(t->path), "%s/items", t->dir);
  jt_clean(t);
  jt_open(t);
  return t;
}

static void jt_free(FAR struct jt_s *t)
{
  journal_free(&t->j);
  jt_clean(t);
  free(t);
}

/* The journal read again from its file, as after a restart */

static void jt_reload(FAR struct jt_s *t)
{
  struct journal_s fresh;

  assert_int_equal(journal_init(&fresh, t->path, PNUT_REMINDER_FIELDS,
                                sizeof(pnut_reminder_t),
                                offsetof(pnut_reminder_t, id),
                                PNUT_REMINDER_SIZE, J_MAX), 0);
  assert_int_equal(journal_load(&fresh), 0);
  journal_move(&t->j, &fresh);
  journal_free(&fresh);
}

static uint64_t jt_add(FAR struct jt_s *t, FAR const char *title)
{
  pnut_reminder_t r;

  memset(&r, 0, sizeof(r));
  strlcpy(r.title, title, sizeof(r.title));
  assert_int_equal(journal_put(&t->j, &r), 0);
  assert_true(r.id != 0);
  return r.id;
}

static int jt_add_fails(FAR struct jt_s *t, FAR const char *title)
{
  pnut_reminder_t r;

  memset(&r, 0, sizeof(r));
  strlcpy(r.title, title, sizeof(r.title));
  return journal_put(&t->j, &r);
}

static FAR const char *jt_title(FAR struct jt_s *t, uint64_t id)
{
  FAR pnut_reminder_t *r = journal_find(&t->j, id);

  return r != NULL ? r->title : NULL;
}

static off_t jt_size(FAR const char *path)
{
  struct stat st;

  return stat(path, &st) == 0 ? st.st_size : -1;
}

static void jt_append(FAR const char *path, FAR const void *data,
                      size_t len)
{
  int fd = open(path, O_WRONLY | O_APPEND);

  assert_true(fd >= 0);
  assert_int_equal(write(fd, data, len), (ssize_t)len);
  close(fd);
}

static bool jt_drop_done(FAR const void *item, FAR void *arg)
{
  return ((FAR const pnut_reminder_t *)item)->completed != 0;
}

/****************************************************************************
 * Name: test_journal_items
 *
 * Description:
 *   Items added, changed and removed; after a restart the latest record
 *   of each wins, in the order of their ids; the folder made.
 *
 ****************************************************************************/

static void test_journal_items(void **state)
{
  FAR struct jt_s *t = jt_new();
  FAR pnut_reminder_t *r;
  uint64_t a;
  uint64_t b;
  uint64_t c;
  int pass;

  assert_int_equal(t->j.n, 0);
  assert_int_equal(jt_size(t->path), -1);

  a = jt_add(t, "Milk");
  b = jt_add(t, "Bread");
  c = jt_add(t, "Call Ada");
  assert_int_equal(a, 1);
  assert_int_equal(b, 2);
  assert_int_equal(c, 3);
  assert_int_equal(jt_size(t->path), t->j.bytes);

  r = journal_find(&t->j, b);
  assert_non_null(r);
  strlcpy(r->title, "Rye bread", sizeof(r->title));
  r->priority = 1;
  assert_int_equal(journal_put(&t->j, r), 0);
  assert_int_equal(journal_remove(&t->j, a), 0);
  assert_int_equal(journal_remove(&t->j, a), -ENOENT);

  for (pass = 0; pass < 2; pass++)
    {
      assert_int_equal(t->j.n, 2);
      assert_null(journal_find(&t->j, a));
      assert_string_equal(jt_title(t, b), "Rye bread");
      assert_int_equal(((FAR pnut_reminder_t *)
                        journal_find(&t->j, b))->priority, 1);
      assert_string_equal(jt_title(t, c), "Call Ada");
      assert_int_equal(journal_id(&t->j, journal_at(&t->j, 0)), b);
      assert_int_equal(journal_id(&t->j, journal_at(&t->j, 1)), c);
      assert_null(journal_at(&t->j, 2));
      assert_int_equal(t->j.next, 4);
      assert_int_equal(t->j.cut, 0);
      jt_reload(t);
    }

  /* A change to an item that is not there */

  r = calloc(1, sizeof(*r));
  r->id = 99;
  assert_int_equal(journal_put(&t->j, r), -ENOENT);
  free(r);

  jt_free(t);
}

/****************************************************************************
 * Name: test_journal_ids
 *
 * Description:
 *   Ids never go back: the newest removed, the file compacted, the
 *   journal read again, and the next item still takes a new id.
 *
 ****************************************************************************/

static void test_journal_ids(void **state)
{
  FAR struct jt_s *t = jt_new();
  uint64_t a;
  uint64_t b;

  a = jt_add(t, "One");
  b = jt_add(t, "Two");
  assert_int_equal(journal_remove(&t->j, b), 0);
  assert_int_equal(journal_rewrite(&t->j, NULL, NULL), 0);
  assert_int_equal(jt_size(t->path), t->j.bytes);
  jt_reload(t);
  assert_int_equal(t->j.n, 1);
  assert_string_equal(jt_title(t, a), "One");
  assert_int_equal(jt_add(t, "Three"), b + 1);

  /* Every item removed and compacted: the head alone keeps the id */

  assert_int_equal(journal_remove(&t->j, a), 0);
  assert_int_equal(journal_remove(&t->j, b + 1), 0);
  assert_int_equal(journal_rewrite(&t->j, NULL, NULL), 0);
  jt_reload(t);
  assert_int_equal(t->j.n, 0);
  assert_int_equal(jt_add(t, "Four"), b + 2);

  jt_free(t);
}

/****************************************************************************
 * Name: test_journal_cap
 *
 * Description:
 *   At the cap a new item is refused, a change or a removal is not, and
 *   a removal makes room.
 *
 ****************************************************************************/

static void test_journal_cap(void **state)
{
  FAR struct jt_s *t = jt_new();
  pnut_reminder_t r;
  int i;

  for (i = 0; i < J_MAX; i++)
    {
      jt_add(t, "Item");
    }

  memset(&r, 0, sizeof(r));
  strlcpy(r.title, "One too many", sizeof(r.title));
  assert_int_equal(journal_put(&t->j, &r), -ENOSPC);
  assert_int_equal(r.id, 0);
  assert_int_equal(t->j.n, J_MAX);

  memcpy(&r, journal_find(&t->j, 3), sizeof(r));
  strlcpy(r.title, "Changed", sizeof(r.title));
  assert_int_equal(journal_put(&t->j, &r), 0);

  assert_int_equal(journal_remove(&t->j, 1), 0);
  memset(&r, 0, sizeof(r));
  assert_int_equal(journal_put(&t->j, &r), 0);
  assert_int_equal(r.id, J_MAX + 1);

  jt_reload(t);
  assert_int_equal(t->j.n, J_MAX);
  assert_string_equal(jt_title(t, 3), "Changed");

  jt_free(t);
}

/****************************************************************************
 * Name: test_journal_cut
 *
 * Description:
 *   A record cut short at the end, or one that does not check, is cut
 *   back off at load with all after it; the next write goes on from
 *   there.
 *
 ****************************************************************************/

static void test_journal_cut(void **state)
{
  FAR struct jt_s *t = jt_new();
  static const uint8_t half[] =
  {
    0x20, 0x00, 0x22, 0x05
  };

  off_t whole;
  off_t full;
  off_t two;
  int fd;

  jt_add(t, "One");
  two = jt_size(t->path);
  jt_add(t, "Two");
  whole = jt_size(t->path);

  /* A record cut short */

  jt_append(t->path, half, sizeof(half));
  jt_reload(t);
  assert_int_equal(t->j.cut, sizeof(half));
  assert_int_equal(jt_size(t->path), whole);
  assert_int_equal(t->j.n, 2);
  assert_int_equal(jt_add(t, "Three"), 3);
  jt_reload(t);
  assert_int_equal(t->j.n, 3);
  assert_int_equal(t->j.cut, 0);

  /* The second record changed: it and all after it go */

  full = jt_size(t->path);
  fd = open(t->path, O_RDWR);
  assert_true(fd >= 0);
  assert_int_equal(pwrite(fd, "X", 1, two + 4), 1);
  close(fd);
  jt_reload(t);
  assert_int_equal(t->j.n, 1);
  assert_string_equal(jt_title(t, 1), "One");
  assert_int_equal(t->j.cut, full - two);
  assert_int_equal(jt_size(t->path), two);

  /* The ids taken by the records cut off are taken again: they were
   * never committed as far as the file says
   */

  assert_int_equal(jt_add(t, "Four"), 2);

  jt_free(t);
}

/****************************************************************************
 * Name: test_journal_lengths
 *
 * Description:
 *   A file longer than the items have it, from a write not cut back, is
 *   cut back before the next record goes on; one shorter fails the
 *   write, -ESTALE, and the items stay as they were.
 *
 ****************************************************************************/

static void test_journal_lengths(void **state)
{
  FAR struct jt_s *t = jt_new();
  static const uint8_t junk[] =
  {
    1, 2, 3, 4, 5, 6, 7
  };

  pnut_reminder_t r;
  off_t size;

  jt_add(t, "One");
  size = jt_size(t->path);
  jt_append(t->path, junk, sizeof(junk));
  jt_add(t, "Two");
  jt_reload(t);
  assert_int_equal(t->j.cut, 0);
  assert_int_equal(t->j.n, 2);

  size = jt_size(t->path);
  assert_int_equal(truncate(t->path, size - 3), 0);
  memset(&r, 0, sizeof(r));
  assert_int_equal(journal_put(&t->j, &r), -ESTALE);
  assert_int_equal(t->j.n, 2);
  assert_int_equal(t->j.next, 3);
  assert_int_equal(jt_size(t->path), size - 3);

  jt_free(t);
}

/****************************************************************************
 * Name: test_journal_change
 *
 * Description:
 *   A change of several records, written in one go on a "worker": an item
 *   changed, one new and one removed; nothing applied until committed,
 *   nor when the write fails; more than JOURNAL_PUTS items refused.
 *
 ****************************************************************************/

static void test_journal_change(void **state)
{
  FAR struct jt_s *t = jt_new();
  pnut_reminder_t r;
  pnut_reminder_t n;
  off_t size;
  int fd;
  int i;

  jt_add(t, "One");
  jt_add(t, "Two");
  size = jt_size(t->path);

  memcpy(&r, journal_find(&t->j, 1), sizeof(r));
  r.due_date = 20260923;
  memset(&n, 0, sizeof(n));
  strlcpy(n.title, "Three", sizeof(n.title));
  assert_int_equal(journal_plan_put(&t->j, &r), 0);
  assert_int_equal(journal_plan_put(&t->j, &n), 0);
  assert_int_equal(n.id, 3);
  assert_int_equal(journal_plan_remove(&t->j, 2), 0);
  assert_int_equal(journal_plan_put(&t->j, &r), -EINVAL);
  assert_int_equal(journal_plan_remove(&t->j, 7), -ENOENT);

  /* Written, not committed: the items are as they were */

  journal_run(&t->j.change);
  assert_int_equal(t->j.change.ret, 0);
  assert_true(jt_size(t->path) > size);
  assert_int_equal(t->j.n, 2);
  assert_int_equal(((FAR pnut_reminder_t *)
                    journal_find(&t->j, 1))->due_date, 0);

  assert_int_equal(journal_commit(&t->j), 0);
  assert_int_equal(t->j.n, 2);
  assert_int_equal(((FAR pnut_reminder_t *)
                    journal_find(&t->j, 1))->due_date, 20260923);
  assert_null(journal_find(&t->j, 2));
  assert_string_equal(jt_title(t, 3), "Three");
  assert_int_equal(jt_size(t->path), t->j.bytes);

  jt_reload(t);
  assert_int_equal(t->j.n, 2);
  assert_int_equal(((FAR pnut_reminder_t *)
                    journal_find(&t->j, 1))->due_date, 20260923);
  assert_string_equal(jt_title(t, 3), "Three");

  /* Too many items whole for one change */

  for (i = 0; i < JOURNAL_PUTS; i++)
    {
      memcpy(&r, journal_find(&t->j, 1), sizeof(r));
      r.priority = i;
      assert_int_equal(journal_plan_put(&t->j, i % 2 ? &r :
                                        journal_find(&t->j, 3)),
                       i < 2 ? 0 : -EINVAL);
    }

  journal_cancel(&t->j);
  memset(&r, 0, sizeof(r));
  for (i = 0; i < JOURNAL_PUTS; i++)
    {
      r.id = 0;
      assert_int_equal(journal_plan_put(&t->j, &r), i < 3 ? 0 : -ENOSPC);
    }

  journal_cancel(&t->j);
  assert_int_equal(t->j.next, 4);

  /* A write that fails: the file's folder is a file now */

  journal_free(&t->j);
  jt_clean(t);
  jt_open(t);
  fd = open(t->dir, O_WRONLY | O_CREAT, 0600);
  assert_true(fd >= 0);
  close(fd);
  memset(&r, 0, sizeof(r));
  assert_int_equal(journal_put(&t->j, &r), -ENOTDIR);
  assert_int_equal(t->j.n, 0);
  assert_int_equal(t->j.next, 1);
  assert_int_equal(t->j.bytes, 0);
  unlink(t->dir);

  jt_free(t);
}

/****************************************************************************
 * Name: test_journal_batch
 *
 * Description:
 *   More than JOURNAL_PUTS items whole in one change is refused; many
 *   removals are not.
 *
 ****************************************************************************/

static void test_journal_batch(void **state)
{
  FAR struct jt_s *t = jt_new();
  pnut_reminder_t r[JOURNAL_PUTS + 1];
  int i;

  for (i = 0; i < J_MAX; i++)
    {
      jt_add(t, "Item");
    }

  for (i = 0; i <= JOURNAL_PUTS; i++)
    {
      memcpy(&r[i], journal_find(&t->j, i + 1), sizeof(r[i]));
      assert_int_equal(journal_plan_put(&t->j, &r[i]),
                       i < JOURNAL_PUTS ? 0 : -E2BIG);
    }

  journal_cancel(&t->j);
  for (i = 1; i <= J_MAX; i++)
    {
      assert_int_equal(journal_plan_remove(&t->j, i), 0);
    }

  assert_int_equal(journal_write(&t->j), 0);
  assert_int_equal(t->j.n, 0);
  jt_reload(t);
  assert_int_equal(t->j.n, 0);
  assert_int_equal(t->j.next, J_MAX + 1);

  jt_free(t);
}

/****************************************************************************
 * Name: test_journal_compact
 *
 * Description:
 *   Changes make the file stale; once half of it is, a compaction writes
 *   it anew, a head and each item's record, and nothing is lost.  A
 *   rewrite drops the items asked, in one write.  A rewrite's file left
 *   by a reset is removed at load.
 *
 ****************************************************************************/

static void test_journal_compact(void **state)
{
  FAR struct jt_s *t = jt_new();
  FAR pnut_reminder_t *r;
  char temp[160];
  off_t before;
  int i;

  jt_add(t, "One");
  jt_add(t, "Two");
  jt_add(t, "Three");
  assert_false(journal_stale(&t->j));

  for (i = 0; !journal_stale(&t->j); i++)
    {
      r = journal_find(&t->j, 2);
      snprintf(r->title, sizeof(r->title), "Two, version %d", i);
      assert_int_equal(journal_put(&t->j, r), 0);
      assert_true(i < 1000);
    }

  before = jt_size(t->path);
  assert_true(before >= JOURNAL_COMPACT_MIN);
  assert_int_equal(journal_rewrite(&t->j, NULL, NULL), 0);
  assert_true(jt_size(t->path) < before / 2);
  assert_int_equal(jt_size(t->path), t->j.bytes);
  assert_false(journal_stale(&t->j));

  jt_reload(t);
  assert_int_equal(t->j.n, 3);
  assert_int_equal(jt_size(t->path), t->j.bytes);
  snprintf(temp, sizeof(temp), "Two, version %d", i - 1);
  assert_string_equal(jt_title(t, 2), temp);

  /* The done ones dropped in one rewrite */

  r = journal_find(&t->j, 1);
  r->completed = 1000;
  assert_int_equal(journal_put(&t->j, r), 0);
  r = journal_find(&t->j, 3);
  r->completed = 1000;
  assert_int_equal(journal_put(&t->j, r), 0);
  assert_int_equal(journal_rewrite(&t->j, jt_drop_done, NULL), 0);
  assert_int_equal(t->j.n, 1);
  jt_reload(t);
  assert_int_equal(t->j.n, 1);
  assert_non_null(journal_find(&t->j, 2));
  assert_int_equal(t->j.next, 4);

  /* A rewrite's file left behind */

  snprintf(temp, sizeof(temp), "%s%s", t->path, JOURNAL_TEMP);
  i = open(temp, O_WRONLY | O_CREAT, 0600);
  assert_true(i >= 0);
  close(i);
  jt_reload(t);
  assert_int_equal(jt_size(temp), -1);
  assert_int_equal(t->j.n, 1);

  jt_free(t);
}

/****************************************************************************
 * Name: test_journal_rename_fails
 *
 * Description:
 *   A rewrite, or a whole file saved, whose rename fails after NuttX has
 *   removed the old file: the new one is kept, the only copy, and nothing
 *   writes over it or beside it until it is put in place.
 *
 ****************************************************************************/

static void test_journal_rename_fails(void **state)
{
  FAR struct jt_s *t = jt_new();
  char temp[160];
  char list[128];
  char buf[8];
  int fd;

  jt_add(t, "One");
  jt_add(t, "Two");
  jt_add(t, "Three");
  snprintf(temp, sizeof(temp), "%s%s", t->path, JOURNAL_TEMP);

  g_rename = RENAME_NUTTX;
  assert_int_equal(journal_rewrite(&t->j, NULL, NULL), -ENOSPC);
  assert_int_equal(jt_size(t->path), -1);
  assert_true(jt_size(temp) > 0);

  /* Still failing: an append neither makes a file beside it nor writes
   * over it
   */

  assert_true(jt_add_fails(t, "Four") < 0);
  assert_int_equal(jt_size(t->path), -1);
  assert_true(jt_size(temp) > 0);

  /* Room again: read back whole */

  g_rename = RENAME_OK;
  jt_reload(t);
  assert_int_equal(t->j.n, 3);
  assert_string_equal(jt_title(t, 1), "One");
  assert_string_equal(jt_title(t, 3), "Three");
  assert_int_equal(jt_size(temp), -1);

  /* A whole file saved, as the lists are */

  snprintf(list, sizeof(list), "%s/lists", t->dir);
  snprintf(temp, sizeof(temp), "%s%s", list, JOURNAL_TEMP);
  assert_int_equal(journal_save(list, "old", 3), 0);
  g_rename = RENAME_NUTTX;
  assert_int_equal(journal_save(list, "new", 3), -ENOSPC);
  assert_int_equal(jt_size(list), -1);
  assert_int_equal(jt_size(temp), 3);
  assert_int_equal(journal_save(list, "newer", 5), -ENOSPC);
  assert_int_equal(jt_size(temp), 3);

  g_rename = RENAME_OK;
  assert_int_equal(journal_recover(list), 0);
  fd = open(list, O_RDONLY);
  assert_true(fd >= 0);
  assert_int_equal(read(fd, buf, sizeof(buf)), 3);
  close(fd);
  assert_memory_equal(buf, "new", 3);
  unlink(list);

  jt_free(t);
}

/****************************************************************************
 * Name: test_journal_skipped
 *
 * Description:
 *   A record that checks but does not decode is skipped, as stale, and
 *   the rest are read; one past max likewise.
 *
 ****************************************************************************/

static void test_journal_skipped(void **state)
{
  FAR struct jt_s *t = jt_new();
  uint8_t frame[16];
  uint32_t crc;
  int i;
  int k;

  jt_add(t, "One");

  /* A record of one field, 1, as a string: a head's version must be a
   * varint, so it does not decode
   */

  frame[0] = 3;
  frame[1] = 0;
  frame[2] = 0x0a;
  frame[3] = 1;
  frame[4] = 'x';
  crc = 0xffffffff;
  for (i = 0; i < 5; i++)
    {
      crc ^= frame[i];
      for (k = 0; k < 8; k++)
        {
          crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1)));
        }
    }

  crc = ~crc;
  frame[5] = (uint8_t)crc;
  frame[6] = (uint8_t)(crc >> 8);
  frame[7] = (uint8_t)(crc >> 16);
  frame[8] = (uint8_t)(crc >> 24);
  jt_append(t->path, frame, 9);
  jt_reload(t);
  assert_int_equal(t->j.skipped, 1);
  assert_int_equal(t->j.cut, 0);
  assert_int_equal(jt_add(t, "Two"), 2);
  jt_reload(t);
  assert_int_equal(t->j.n, 2);
  assert_string_equal(jt_title(t, 2), "Two");

  jt_free(t);
}

/****************************************************************************
 * Name: test_journal_unread
 *
 * Description:
 *   A journal not read, or whose file could not be read, writes nothing,
 *   lest it write over the file.  A rename cut short by a reset, the old
 *   file gone (NuttX removes it first), leaves the new one, which takes
 *   its place; so does a rewrite cut short with no old file, read as far
 *   as its whole records go.
 *
 ****************************************************************************/

static void test_journal_unread(void **state)
{
  FAR struct jt_s *t = jt_new();
  pnut_reminder_t r;
  char temp[160];
  struct stat st;
  off_t size;

  /* Given back, then made anew: not read either way */

  memset(&r, 0, sizeof(r));
  journal_free(&t->j);
  assert_int_equal(journal_put(&t->j, &r), -EIO);
  assert_int_equal(journal_init(&t->j, t->path, PNUT_REMINDER_FIELDS,
                                sizeof(pnut_reminder_t),
                                offsetof(pnut_reminder_t, id),
                                PNUT_REMINDER_SIZE, J_MAX), 0);
  assert_int_equal(journal_put(&t->j, &r), -EIO);
  assert_int_equal(journal_rewrite(&t->j, NULL, NULL), -EIO);

  /* A file that cannot be read: a folder in its place */

  assert_int_equal(mkdir(t->dir, 0700), 0);
  assert_int_equal(mkdir(t->path, 0700), 0);
  assert_true(journal_load(&t->j) < 0);
  assert_int_equal(journal_put(&t->j, &r), -EIO);
  assert_int_equal(stat(t->path, &st), 0);
  assert_true(S_ISDIR(st.st_mode));
  rmdir(t->path);
  journal_free(&t->j);
  jt_open(t);

  /* A rename cut short */

  jt_add(t, "One");
  jt_add(t, "Two");
  assert_int_equal(journal_rewrite(&t->j, NULL, NULL), 0);
  snprintf(temp, sizeof(temp), "%s%s", t->path, JOURNAL_TEMP);
  assert_int_equal(rename(t->path, temp), 0);
  jt_reload(t);
  assert_int_equal(t->j.n, 2);
  assert_int_equal(jt_size(temp), -1);
  assert_int_equal(jt_size(t->path), t->j.bytes);
  assert_int_equal(jt_add(t, "Three"), 3);

  /* A rewrite of a file that was not there, cut short: the new one alone,
   * its last record cut, read as far as it goes
   */

  assert_int_equal(journal_rewrite(&t->j, NULL, NULL), 0);
  size = t->j.bytes;
  assert_int_equal(rename(t->path, temp), 0);
  assert_int_equal(truncate(temp, size - 3), 0);
  jt_reload(t);
  assert_int_equal(t->j.n, 2);
  assert_non_null(jt_title(t, 1));
  assert_null(jt_title(t, 3));
  assert_true(t->j.cut > 0);
  assert_int_equal(jt_size(temp), -1);
  assert_int_equal(jt_size(t->path), t->j.bytes);
  assert_int_equal(jt_add(t, "Four"), 4);

  jt_free(t);
}

/****************************************************************************
 * Name: test_journal_dates
 *
 * Description:
 *   Dates to days and back, weekdays, months' days, invalid dates.
 *
 ****************************************************************************/

static void test_journal_dates(void **state)
{
  int32_t d;

  assert_int_equal(dates_days(19700101), 0);
  assert_int_equal(dates_date(0), 19700101);
  assert_int_equal(dates_days(20260922), 20718);
  assert_int_equal(dates_date(20718), 20260922);
  assert_int_equal(dates_date(-1), 19691231);
  assert_int_equal(dates_wday(dates_days(20260922)), 2);   /* Tuesday */
  assert_int_equal(dates_wday(dates_days(19691228)), 0);   /* Sunday */
  assert_int_equal(dates_mdays(2024, 2), 29);
  assert_int_equal(dates_mdays(2100, 2), 28);
  assert_int_equal(dates_mdays(2000, 2), 29);
  assert_int_equal(dates_mdays(2026, 13), 0);
  assert_int_equal(dates_make(2026, 9, 31), 0);
  assert_int_equal(dates_make(2026, 2, 29), 0);
  assert_int_equal(dates_make(2028, 2, 29), 20280229);
  assert_true(dates_valid(20280229));
  assert_false(dates_valid(20260229));
  assert_false(dates_valid(20261301));
  assert_false(dates_valid(0));
  assert_int_equal(dates_add(20261231, 1), 20270101);
  assert_int_equal(dates_add(20240301, -1), 20240229);

  assert_int_equal(dates_date(dates_days(10101) - 1), 0);
  assert_int_equal(dates_date(dates_days(99991231) + 1), 0);
  for (d = dates_days(10101); d <= dates_days(99991231); d += 97)
    {
      assert_int_equal(dates_days(dates_date(d)), d);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* rename() as the journal calls it, which g_rename makes fail: on NuttX
 * the name a rename replaces is removed first, then the file system
 * renames (fs/vfs/fs_rename.c), which a full flash can fail
 */

int rename(FAR const char *from, FAR const char *to)
{
  if (g_rename == RENAME_NUTTX)
    {
      unlink(to);
      errno = ENOSPC;
      return -1;
    }

  return renameat(AT_FDCWD, from, AT_FDCWD, to);
}

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_journal_items),
    cmocka_unit_test(test_journal_ids),
    cmocka_unit_test(test_journal_cap),
    cmocka_unit_test(test_journal_cut),
    cmocka_unit_test(test_journal_lengths),
    cmocka_unit_test(test_journal_change),
    cmocka_unit_test(test_journal_batch),
    cmocka_unit_test(test_journal_compact),
    cmocka_unit_test(test_journal_rename_fails),
    cmocka_unit_test(test_journal_skipped),
    cmocka_unit_test(test_journal_unread),
    cmocka_unit_test(test_journal_dates),
  };

  return cmocka_run_group_tests_name("journal", tests, NULL, NULL);
}
