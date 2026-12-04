/****************************************************************************
 * pnut-os/tests/unit/test_remstore.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Reminders on flash (reminders.md, Data): reminders saved and the same
 * after a restart; the checks; the cap of 400; done and undone, a
 * repeating one moving on; Delete all done in one write; a list's
 * reminders deleted; and the lists file: Inbox always, 16 lists, names,
 * ids never given again.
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
#include <pb_encode.h>

#include "remlists.h"
#include "remstore.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define T_NOW     1790000000      /* 2026-09-21, a Monday */
#define T_TODAY   20260921

#define T_DAILY   PNUT_REMINDER_REPEAT_DAILY
#define T_WEEKLY  PNUT_REMINDER_REPEAT_WEEKLY
#define T_MONTHLY PNUT_REMINDER_REPEAT_MONTHLY
#define T_YEARLY  PNUT_REMINDER_REPEAT_YEARLY

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct rt_s
{
  struct remstore_s s;
  char dir[64];
  char path[96];
  char lists[96];
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void rt_clean(FAR struct rt_s *t)
{
  char path[160];

  unlink(t->path);
  unlink(t->lists);
  snprintf(path, sizeof(path), "%s%s", t->path, JOURNAL_TEMP);
  unlink(path);
  snprintf(path, sizeof(path), "%s%s", t->lists, JOURNAL_TEMP);
  unlink(path);
  rmdir(t->dir);
}

static FAR struct rt_s *rt_new(void)
{
  FAR struct rt_s *t = calloc(1, sizeof(*t));

  assert_non_null(t);
  snprintf(t->dir, sizeof(t->dir), "/tmp/pnut-remstore-%d", getpid());
  snprintf(t->path, sizeof(t->path), "%s/reminders", t->dir);
  snprintf(t->lists, sizeof(t->lists), "%s/lists", t->dir);
  rt_clean(t);
  assert_int_equal(remstore_init(&t->s, t->path), 0);
  assert_int_equal(remstore_load(&t->s), 0);
  return t;
}

static void rt_free(FAR struct rt_s *t)
{
  remstore_free(&t->s);
  rt_clean(t);
  free(t);
}

static void rt_reload(FAR struct rt_s *t)
{
  remstore_free(&t->s);
  assert_int_equal(remstore_init(&t->s, t->path), 0);
  assert_int_equal(remstore_load(&t->s), 0);
}

static uint64_t rt_add(FAR struct rt_s *t, FAR const char *title,
                       uint32_t list, uint32_t due)
{
  pnut_reminder_t r;

  memset(&r, 0, sizeof(r));
  strlcpy(r.title, title, sizeof(r.title));
  r.list     = list;
  r.due_date = due;
  assert_int_equal(remstore_save(&t->s, &r), 0);
  return r.id;
}

static void rt_rule(FAR pnut_reminder_t *r, uint32_t due, int repeat,
                    uint32_t interval)
{
  memset(r, 0, sizeof(*r));
  r->list     = REMLISTS_INBOX;
  r->due_date = due;
  r->repeat   = repeat;
  r->interval = interval;
}

static off_t rt_size(FAR const char *path)
{
  struct stat st;

  return stat(path, &st) == 0 ? st.st_size : -1;
}

/****************************************************************************
 * Name: test_remstore_reminders
 *
 * Description:
 *   Reminders saved, with and without a time, and the same after a
 *   restart; what does not check refused; the cap.
 *
 ****************************************************************************/

static void test_remstore_reminders(void **state)
{
  FAR struct rt_s *t = rt_new();
  FAR const pnut_reminder_t *found;
  pnut_reminder_t r;
  uint64_t a;
  int pass;
  int i;

  memset(&r, 0, sizeof(r));
  strlcpy(r.title, "Call Ada about the boat", sizeof(r.title));
  r.list         = REMLISTS_INBOX;
  r.due_date     = 20260923;
  r.has_due_time = true;
  r.due_time     = 18 * 60;
  r.priority     = REMSTORE_HIGH;
  assert_int_equal(remstore_save(&t->s, &r), 0);
  a = r.id;
  rt_add(t, "Milk", 2, 0);

  for (pass = 0; pass < 2; pass++)
    {
      assert_int_equal(remstore_count(&t->s), 2);
      found = remstore_find(&t->s, a);
      assert_non_null(found);
      assert_string_equal(found->title, "Call Ada about the boat");
      assert_int_equal(found->due_date, 20260923);
      assert_true(found->has_due_time);
      assert_int_equal(found->due_time, 1080);
      assert_int_equal(found->priority, REMSTORE_HIGH);
      assert_int_equal(found->completed, 0);
      assert_int_equal(remstore_at(&t->s, 1)->list, 2);
      assert_false(remstore_at(&t->s, 1)->has_due_time);
      rt_reload(t);
    }

  /* What does not check */

  rt_rule(&r, 0, 0, 0);
  r.list = 0;
  assert_int_equal(remstore_save(&t->s, &r), -EINVAL);
  rt_rule(&r, 20260931, 0, 0);
  assert_int_equal(remstore_save(&t->s, &r), -EINVAL);
  rt_rule(&r, 0, 0, 0);
  r.has_due_time = true;
  assert_int_equal(remstore_save(&t->s, &r), -EINVAL);
  rt_rule(&r, 20260923, 0, 0);
  r.has_due_time = true;
  r.due_time     = 24 * 60;
  assert_int_equal(remstore_save(&t->s, &r), -EINVAL);
  rt_rule(&r, 0, T_DAILY, 0);
  assert_int_equal(remstore_save(&t->s, &r), -EINVAL);
  rt_rule(&r, 20260923, 7, 0);
  assert_int_equal(remstore_save(&t->s, &r), -EINVAL);
  rt_rule(&r, 20260923, 0, 0);
  r.priority = 10;
  assert_int_equal(remstore_save(&t->s, &r), -EINVAL);
  assert_int_equal(remstore_count(&t->s), 2);

  /* 400, done ones included */

  for (i = 2; i < REMSTORE_MAX; i++)
    {
      rt_add(t, "Item", REMLISTS_INBOX, 0);
    }

  assert_int_equal(remstore_done(&t->s, a, T_NOW, T_TODAY), 0);
  rt_rule(&r, 0, 0, 0);
  assert_int_equal(remstore_save(&t->s, &r), -ENOSPC);
  assert_int_equal(remstore_delete(&t->s, a), 0);
  assert_int_equal(remstore_save(&t->s, &r), 0);
  assert_int_equal(remstore_delete(&t->s, a), -ENOENT);

  rt_free(t);
}

/****************************************************************************
 * Name: test_remstore_done
 *
 * Description:
 *   Done: when, and its snooze ended; undone; done twice.  A repeating
 *   one moves to its next due date instead, not done.
 *
 ****************************************************************************/

static void test_remstore_done(void **state)
{
  FAR struct rt_s *t = rt_new();
  FAR const pnut_reminder_t *found;
  pnut_reminder_t r;
  uint64_t a;

  a = rt_add(t, "Milk", REMLISTS_INBOX, 0);
  memcpy(&r, remstore_find(&t->s, a), sizeof(r));
  r.snoozed = T_NOW + 600;
  assert_int_equal(remstore_save(&t->s, &r), 0);

  assert_int_equal(remstore_done(&t->s, a, T_NOW, T_TODAY), 0);
  rt_reload(t);
  found = remstore_find(&t->s, a);
  assert_int_equal(found->completed, T_NOW);
  assert_int_equal(found->snoozed, 0);
  assert_int_equal(remstore_done(&t->s, a, T_NOW, T_TODAY), -EALREADY);
  assert_int_equal(remstore_undone(&t->s, a), 0);
  assert_int_equal(remstore_find(&t->s, a)->completed, 0);
  assert_int_equal(remstore_undone(&t->s, a), -EALREADY);
  assert_int_equal(remstore_done(&t->s, 99, T_NOW, T_TODAY), -ENOENT);

  /* Every week, overdue since last Monday: next Monday */

  rt_rule(&r, 20260914, T_WEEKLY, 0);
  strlcpy(r.title, "Bins out", sizeof(r.title));
  r.has_due_time = true;
  r.due_time     = 7 * 60;
  assert_int_equal(remstore_save(&t->s, &r), 0);
  assert_int_equal(remstore_done(&t->s, r.id, T_NOW, T_TODAY), 1);
  rt_reload(t);
  found = remstore_find(&t->s, r.id);
  assert_int_equal(found->due_date, 20260928);
  assert_int_equal(found->due_time, 7 * 60);
  assert_int_equal(found->completed, 0);

  rt_free(t);
}

/****************************************************************************
 * Name: test_remstore_next
 *
 * Description:
 *   The next due date of a repeating reminder, done: after its due date
 *   and after today; every n days or weeks; monthly on the 31st and
 *   yearly on 29 Feb skipping where there is none.
 *
 ****************************************************************************/

static void test_remstore_next(void **state)
{
  pnut_reminder_t r;

  rt_rule(&r, 20260921, 0, 0);
  assert_int_equal(remstore_next_due(&r, T_TODAY), 0);

  rt_rule(&r, 20260921, T_DAILY, 0);
  assert_int_equal(remstore_next_due(&r, T_TODAY), 20260922);
  rt_rule(&r, 20260916, T_DAILY, 0);
  assert_int_equal(remstore_next_due(&r, T_TODAY), 20260922);
  rt_rule(&r, 20260925, T_DAILY, 0);
  assert_int_equal(remstore_next_due(&r, T_TODAY), 20260926);
  rt_rule(&r, 20260916, T_DAILY, 3);
  assert_int_equal(remstore_next_due(&r, T_TODAY), 20260922);
  rt_rule(&r, 20260915, T_DAILY, 3);
  assert_int_equal(remstore_next_due(&r, T_TODAY), 20260924);

  rt_rule(&r, 20260921, T_WEEKLY, 2);
  assert_int_equal(remstore_next_due(&r, T_TODAY), 20261005);
  rt_rule(&r, 20260801, T_WEEKLY, 0);
  assert_int_equal(remstore_next_due(&r, T_TODAY), 20260926);

  rt_rule(&r, 20260131, T_MONTHLY, 0);
  assert_int_equal(remstore_next_due(&r, 20260131), 20260331);
  assert_int_equal(remstore_next_due(&r, T_TODAY), 20261031);
  rt_rule(&r, 20260131, T_MONTHLY, 3);
  assert_int_equal(remstore_next_due(&r, 20260131), 20260731);

  rt_rule(&r, 20240229, T_YEARLY, 0);
  assert_int_equal(remstore_next_due(&r, T_TODAY), 20280229);
  rt_rule(&r, 20260921, T_YEARLY, 0);
  assert_int_equal(remstore_next_due(&r, T_TODAY), 20270921);
}

/****************************************************************************
 * Name: test_remstore_bulk
 *
 * Description:
 *   Delete all done: a list's done alone, or every list's; the rest
 *   kept, the file written anew, in one write.  A list's reminders
 *   deleted together; Inbox's refused.  Reminders of a list there is no
 *   more go to Inbox.
 *
 ****************************************************************************/

static void test_remstore_bulk(void **state)
{
  FAR struct rt_s *t = rt_new();
  pnut_reminders_lists_t lists;
  uint64_t ids[6];
  off_t before;
  int i;

  for (i = 0; i < 6; i++)
    {
      ids[i] = rt_add(t, "Item", i < 3 ? 2 : REMLISTS_INBOX, 0);
    }

  assert_int_equal(remstore_done(&t->s, ids[0], T_NOW, T_TODAY), 0);
  assert_int_equal(remstore_done(&t->s, ids[1], T_NOW, T_TODAY), 0);
  assert_int_equal(remstore_done(&t->s, ids[4], T_NOW, T_TODAY), 0);
  assert_int_equal(remstore_count_done(&t->s, 0), 3);
  assert_int_equal(remstore_count_done(&t->s, 2), 2);
  assert_int_equal(remstore_count_done(&t->s, REMLISTS_INBOX), 1);

  /* A list's: Inbox's done one stays */

  before = rt_size(t->path);
  assert_int_equal(remstore_delete_done(&t->s, 2), 0);
  assert_true(rt_size(t->path) < before);
  assert_int_equal(rt_size(t->path), t->s.j.bytes);
  rt_reload(t);
  assert_int_equal(remstore_count(&t->s), 4);
  assert_null(remstore_find(&t->s, ids[0]));
  assert_null(remstore_find(&t->s, ids[1]));
  assert_int_not_equal(remstore_find(&t->s, ids[4])->completed, 0);
  assert_int_equal(remstore_delete_done(&t->s, 7), 0);
  assert_int_equal(remstore_count(&t->s), 4);

  /* Every list's */

  ids[1] = rt_add(t, "Item", 2, 0);
  assert_int_equal(remstore_done(&t->s, ids[1], T_NOW, T_TODAY), 0);
  assert_int_equal(remstore_delete_done(&t->s, 0), 0);
  rt_reload(t);
  assert_int_equal(remstore_count(&t->s), 3);
  assert_null(remstore_find(&t->s, ids[1]));
  assert_null(remstore_find(&t->s, ids[4]));
  assert_int_equal(remstore_delete_done(&t->s, 0), 0);

  assert_int_equal(remstore_delete_list(&t->s, REMLISTS_INBOX), -EPERM);
  assert_int_equal(remstore_delete_list(&t->s, 2), 0);
  rt_reload(t);
  assert_int_equal(remstore_count(&t->s), 2);
  assert_non_null(remstore_find(&t->s, ids[3]));
  assert_non_null(remstore_find(&t->s, ids[5]));
  assert_int_equal(remstore_delete_list(&t->s, 7), 0);

  /* A list gone without its reminders */

  ids[0] = rt_add(t, "Orphan", 9, 0);
  remlists_init(&lists);
  assert_int_equal(remstore_adopt(&t->s, &lists), 1);
  assert_int_equal(remstore_find(&t->s, ids[0])->list, REMLISTS_INBOX);
  assert_int_equal(lists.next, 10);         /* 9 never given again */
  assert_int_equal(remstore_adopt(&t->s, &lists), 0);

  rt_free(t);
}

/****************************************************************************
 * Name: test_remstore_lists
 *
 * Description:
 *   The lists: Inbox alone at first, and with no file; lists made,
 *   renamed and removed, Inbox never; 16 at most; a name cut at a whole
 *   character, trimmed, never empty nor another's; ids never given again;
 *   written whole and read back; a file without Inbox gets it back.
 *
 ****************************************************************************/

static void test_remstore_lists(void **state)
{
  FAR struct rt_s *t = rt_new();
  pnut_reminders_lists_t lists;
  pnut_reminders_lists_t back;
  uint32_t shop;
  uint32_t id;
  char temp[160];
  uint8_t buf[PNUT_REMINDERS_LISTS_SIZE];
  pb_ostream_t stream;
  int fd;
  int i;

  assert_int_equal(remlists_load(&lists, t->lists), 0);
  assert_int_equal(lists.lists_count, 1);
  assert_int_equal(lists.lists[0].id, REMLISTS_INBOX);
  assert_string_equal(lists.lists[0].name, "");

  assert_int_equal(remlists_add(&lists, "  Shopping ", &shop), 0);
  assert_int_equal(shop, 2);
  assert_string_equal(remlists_find(&lists, shop)->name, "Shopping");
  assert_int_equal(remlists_add(&lists, "Shopping", &id), -EEXIST);
  assert_int_equal(remlists_add(&lists, "   ", &id), -EINVAL);

  /* 33 bytes, the last letter of two: cut before it */

  assert_int_equal(remlists_add(&lists, "Weekends in Zielona G\xc3\xb3ra, "
                                "Pola\xc5\x84", &id), 0);
  assert_int_equal(strlen(remlists_find(&lists, id)->name), 31);
  assert_string_equal(remlists_find(&lists, id)->name,
                      "Weekends in Zielona G\xc3\xb3ra, Pola");

  assert_int_equal(remlists_rename(&lists, shop, "Groceries"), 0);
  assert_string_equal(remlists_find(&lists, shop)->name, "Groceries");
  assert_int_equal(remlists_rename(&lists, shop, "Groceries"), 0);
  assert_int_equal(remlists_rename(&lists, REMLISTS_INBOX, "Mine"),
                   -EPERM);
  assert_int_equal(remlists_rename(&lists, 99, "None"), -ENOENT);
  assert_int_equal(remlists_remove(&lists, REMLISTS_INBOX), -EPERM);
  assert_int_equal(remlists_remove(&lists, id), 0);
  assert_null(remlists_find(&lists, id));
  assert_int_equal(remlists_remove(&lists, id), -ENOENT);

  for (i = 0; i < REMLISTS_MAX - 2; i++)
    {
      snprintf(temp, sizeof(temp), "List %d", i);
      assert_int_equal(remlists_add(&lists, temp, &id), 0);
      assert_true(id > 3);
    }

  assert_int_equal(lists.lists_count, REMLISTS_MAX);
  assert_int_equal(remlists_add(&lists, "One too many", &id), -ENOSPC);

  /* Written whole and read back */

  assert_int_equal(remlists_save(&lists, t->lists), 0);
  snprintf(temp, sizeof(temp), "%s%s", t->lists, JOURNAL_TEMP);
  assert_int_equal(rt_size(temp), -1);
  assert_int_equal(remlists_load(&back, t->lists), 0);
  assert_int_equal(back.lists_count, REMLISTS_MAX);
  assert_int_equal(back.lists[0].id, REMLISTS_INBOX);
  assert_string_equal(remlists_find(&back, shop)->name, "Groceries");
  assert_int_equal(back.next, lists.next);

  /* A rename cut short by a reset, the old file gone */

  assert_int_equal(rename(t->lists, temp), 0);
  assert_int_equal(remlists_load(&back, t->lists), 0);
  assert_int_equal(back.lists_count, REMLISTS_MAX);
  assert_int_equal(rt_size(temp), -1);

  /* A file without Inbox, and one that does not decode */

  memset(&back, 0, sizeof(back));
  back.lists_count = 1;
  back.lists[0].id = 5;
  strlcpy(back.lists[0].name, "Work", sizeof(back.lists[0].name));
  stream = pb_ostream_from_buffer(buf, sizeof(buf));
  assert_true(pb_encode(&stream, PNUT_REMINDERS_LISTS_FIELDS, &back));
  assert_int_equal(journal_save(t->lists, buf, stream.bytes_written), 0);
  assert_int_equal(remlists_load(&lists, t->lists), 0);
  assert_int_equal(lists.lists_count, 2);
  assert_int_equal(lists.lists[0].id, REMLISTS_INBOX);
  assert_string_equal(lists.lists[1].name, "Work");
  assert_true(lists.next > 5);

  fd = open(t->lists, O_WRONLY | O_TRUNC);
  assert_true(fd >= 0);
  assert_int_equal(write(fd, "\xff\xff\xff", 3), 3);
  close(fd);
  assert_int_equal(remlists_load(&lists, t->lists), -EINVAL);
  assert_int_equal(lists.lists_count, 1);

  /* A first save cut short: its new file alone, part written */

  assert_int_equal(rename(t->lists, temp), 0);
  assert_int_equal(remlists_load(&lists, t->lists), -EINVAL);
  assert_int_equal(lists.lists_count, 1);
  assert_int_equal(lists.lists[0].id, REMLISTS_INBOX);
  assert_int_equal(rt_size(temp), -1);
  assert_int_equal(remlists_save(&lists, t->lists), 0);
  assert_int_equal(remlists_load(&back, t->lists), 0);
  assert_int_equal(back.lists_count, 1);

  rt_free(t);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_remstore_reminders),
    cmocka_unit_test(test_remstore_done),
    cmocka_unit_test(test_remstore_next),
    cmocka_unit_test(test_remstore_bulk),
    cmocka_unit_test(test_remstore_lists),
  };

  return cmocka_run_group_tests_name("remstore", tests, NULL, NULL);
}
