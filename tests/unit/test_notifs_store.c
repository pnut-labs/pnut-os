/****************************************************************************
 * pnut-os/tests/unit/test_notifs_store.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Notifications' store (RFC 0020): posting, replacing by group, the limit,
 * the history and its age, levels, ids and files across restarts.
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
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include <cmocka.h>

#include "notifs_store.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define DAY     (24 * 3600)
#define NOW     1795000000        /* 2026-11 */

#define SILENT  PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_SILENT
#define QUIET   PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_QUIET
#define NORMAL  PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_NORMAL
#define URGENT  PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_URGENT
#define ALLOW   PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_ALLOW
#define QUIETLY PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_QUIETLY

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[64];

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The store's directory gone, whatever a test left in it (a directory or
 * a link where a file goes)
 */

static void wipe(FAR const char *dir)
{
  char cmd[160];

  snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
  assert_int_equal(system(cmd), 0);
}

static int setup(void **state)
{
  snprintf(g_dir, sizeof(g_dir), "/tmp/pnut-notifs-%d", (int)getpid());
  wipe(g_dir);
  return 0;
}

static int teardown(void **state)
{
  wipe(g_dir);
  return 0;
}

static pnut_notification_t note(FAR const char *app, FAR const char *group,
                                FAR const char *title, int level)
{
  pnut_notification_t n;

  memset(&n, 0, sizeof(n));
  strcpy(n.app, app);
  strcpy(n.channel, "new");
  strcpy(n.group, group);
  strcpy(n.title, title);
  strcpy(n.text, "text");
  n.level = level;
  return n;
}

static uint32_t post_app(FAR struct notifs_store_s *s, FAR const char *app,
                         FAR const char *group, FAR const char *title,
                         int level, int64_t now, bool quiet)
{
  pnut_notification_t n = note(app, group, title, level);
  uint32_t id = 0;

  assert_int_equal(notifs_post(s, &n, level, now, quiet, &id), 0);
  assert_true(id != 0);
  return id;
}

static uint32_t post(FAR struct notifs_store_s *s, FAR const char *group,
                     FAR const char *title, int level, int64_t now)
{
  return post_app(s, "org.example.a", group, title, level, now, false);
}

static int count_app(FAR struct notifs_store_s *s, FAR const char *app)
{
  int count = 0;
  int i;

  for (i = 0; i < s->nnow; i++)
    {
      count += strcmp(s->now[i].app, app) == 0;
    }

  return count;
}

/* The same group: one entry, its id kept, the new text, the newest */

static void test_store_replace_group(void **state)
{
  struct notifs_store_s s;
  uint32_t a;
  uint32_t b;

  assert_int_equal(notifs_open(&s, g_dir), 0);
  a = post(&s, "7", "first", NORMAL,
           NOW);
  b = post(&s, "8", "other", NORMAL,
           NOW + 1);
  assert_int_equal(post(&s, "7", "second", NORMAL, NOW + 2), a);
  assert_int_equal(s.nnow, 2);
  assert_int_equal(s.now[0].id, b);
  assert_int_equal(s.now[1].id, a);
  assert_string_equal(notifs_find(&s, a)->title, "second");
  assert_int_equal(notifs_find(&s, a)->time, NOW + 2);

  /* No group: never replaced */

  post(&s, "", "x", NORMAL,
       NOW + 3);
  post(&s, "", "x", NORMAL,
       NOW + 4);
  assert_int_equal(s.nnow, 4);
  notifs_close(&s);
}

/* A quiet replacement keeps its time, place and level, after a restart
 * too; a loud one is the newest, with the new time (D1)
 */

static void test_store_replace_quiet(void **state)
{
  struct notifs_store_s s;
  FAR const pnut_notification_t *p;
  uint32_t a;
  uint32_t b;

  assert_int_equal(notifs_open(&s, g_dir), 0);
  a = post(&s, "7", "first", NORMAL, NOW);
  b = post(&s, "8", "other", NORMAL, NOW + 1);
  assert_int_equal(post_app(&s, "org.example.a", "7", "again", SILENT,
                            NOW + 2, true), a);
  assert_int_equal(s.nnow, 2);
  assert_int_equal(s.now[0].id, a);
  assert_int_equal(s.now[1].id, b);
  p = notifs_find(&s, a);
  assert_string_equal(p->title, "again");
  assert_int_equal(p->time, NOW);
  assert_int_equal(p->level, NORMAL);
  notifs_close(&s);

  assert_int_equal(notifs_open(&s, g_dir), 0);
  assert_int_equal(s.nnow, 2);
  assert_int_equal(s.now[0].id, a);
  assert_string_equal(s.now[0].title, "again");
  assert_int_equal(s.now[0].time, NOW);
  notifs_close(&s);
}

/* A quiet post carrying when what it tells happened (D11, R6: Messages'
 * re-post, its conversation's newest message's time): stamped with it,
 * new or a replacement, never later than now, and placed among the
 * others by it, as a reload places them; quiet with no time keeps the
 * replaced one's time and place (D1); a loud one is the newest, with the
 * service's time
 */

static uint32_t post_at(FAR struct notifs_store_s *s, FAR const char *group,
                        int64_t time, int64_t now, bool quiet)
{
  pnut_notification_t n = note("org.example.a", group, "t", NORMAL);
  uint32_t id = 0;

  n.time = time;
  assert_int_equal(notifs_post(s, &n, NORMAL, now, quiet, &id), 0);
  return id;
}

/* The ids posted, oldest first, as given */

static void assert_order(FAR struct notifs_store_s *s, int count, ...)
{
  va_list ap;
  int i;

  assert_int_equal(s->nnow, count);
  va_start(ap, count);
  for (i = 0; i < count; i++)
    {
      assert_int_equal(s->now[i].id, va_arg(ap, uint32_t));
    }

  va_end(ap);
}

static void test_store_quiet_time(void **state)
{
  struct notifs_store_s s;
  uint32_t a;
  uint32_t b;
  uint32_t c;

  assert_int_equal(notifs_open(&s, g_dir), 0);
  a = post(&s, "7", "first", NORMAL, NOW);
  c = post(&s, "9", "third", NORMAL, NOW + 5);
  b = post_at(&s, "8", NOW - 3600, NOW + 10, true);
  assert_int_equal(notifs_find(&s, b)->time, NOW - 3600);
  assert_order(&s, 3, b, a, c);

  /* A replacement carrying a time: placed by it, among the others */

  assert_int_equal(post_at(&s, "8", NOW + 2, NOW + 20, true), b);
  assert_int_equal(notifs_find(&s, b)->time, NOW + 2);
  assert_order(&s, 3, a, b, c);

  /* Never later than now */

  assert_int_equal(post_at(&s, "7", NOW + 999, NOW + 30, true), a);
  assert_int_equal(notifs_find(&s, a)->time, NOW + 30);
  assert_order(&s, 3, b, c, a);

  /* With no time: its time and place kept */

  assert_int_equal(post_at(&s, "8", 0, NOW + 35, true), b);
  assert_int_equal(notifs_find(&s, b)->time, NOW + 2);
  assert_order(&s, 3, b, c, a);

  /* Loud: the newest, with the service's time, not the one carried */

  assert_int_equal(post_at(&s, "8", NOW - 60, NOW + 40, false), b);
  assert_int_equal(notifs_find(&s, b)->time, NOW + 40);
  assert_order(&s, 3, c, a, b);
  notifs_close(&s);

  assert_int_equal(notifs_open(&s, g_dir), 0);
  assert_order(&s, 3, c, a, b);
  assert_int_equal(notifs_find(&s, a)->time, NOW + 30);
  notifs_close(&s);
}

/* A quiet post carrying the same time as another (R6): of the two, the
 * one with the lower id first, as a reload orders them; a new one after
 * the other, a replacement (its id kept) before a newer one
 */

static void test_store_quiet_same_time(void **state)
{
  struct notifs_store_s s;
  uint32_t a;
  uint32_t b;
  uint32_t c;

  assert_int_equal(notifs_open(&s, g_dir), 0);
  a = post(&s, "7", "first", NORMAL, NOW);
  c = post(&s, "9", "third", NORMAL, NOW + 5);
  b = post_at(&s, "8", NOW, NOW + 10, true);
  assert_true(a < c && c < b);
  assert_order(&s, 3, a, b, c);
  notifs_close(&s);

  assert_int_equal(notifs_open(&s, g_dir), 0);
  assert_order(&s, 3, a, b, c);

  /* The oldest id, replaced with the newer one's time: before it */

  assert_int_equal(post_at(&s, "7", NOW + 5, NOW + 20, true), a);
  assert_order(&s, 3, b, a, c);
  notifs_close(&s);

  assert_int_equal(notifs_open(&s, g_dir), 0);
  assert_order(&s, 3, b, a, c);
  notifs_close(&s);
}

/* One app keeps 16 at most: past them, its own oldest goes to the
 * history, never another app's (D8); a replacement is no new one
 */

static void test_store_app_cap(void **state)
{
  struct notifs_store_s s;
  uint32_t other;
  uint32_t first;
  int i;

  assert_int_equal(notifs_open(&s, g_dir), 0);
  other = post_app(&s, "org.example.b", "", "b", SILENT, NOW, false);
  first = post_app(&s, "org.example.a", "g", "a0", NORMAL, NOW + 1, false);
  for (i = 1; i < NOTIFS_APP_MAX; i++)
    {
      post_app(&s, "org.example.a", "", "a", NORMAL, NOW + 1 + i, false);
    }

  assert_int_equal(s.nnow, NOTIFS_APP_MAX + 1);
  post_app(&s, "org.example.a", "g", "a0 again", NORMAL, NOW + 30, true);
  assert_int_equal(s.nnow, NOTIFS_APP_MAX + 1);
  assert_int_equal(s.nhistory, 0);

  post_app(&s, "org.example.a", "", "a16", NORMAL, NOW + 31, false);
  assert_null(notifs_find(&s, first));
  assert_non_null(notifs_find(&s, other));
  assert_int_equal(count_app(&s, "org.example.a"), NOTIFS_APP_MAX);
  assert_int_equal(s.nnow, NOTIFS_APP_MAX + 1);
  assert_int_equal(s.nhistory, 1);
  assert_int_equal(s.history[0].line.id, first);
  notifs_close(&s);
}

/* Past the limit: the oldest Silent goes, then Quiet, then the oldest */

static void test_store_cap(void **state)
{
  static FAR const char * const apps[] =
  {
    "org.example.a", "org.example.b", "org.example.c", "org.example.d"
  };

  struct notifs_store_s s;
  uint32_t silent;
  uint32_t quiet;
  uint32_t first;
  int i;

  /* Four apps of 16 each (D8) fill the 64 */

  assert_int_equal(notifs_open(&s, g_dir), 0);
  first  = post_app(&s, apps[0], "", "n0", NORMAL, NOW, false);
  quiet  = post_app(&s, apps[1], "", "q", QUIET, NOW + 1, false);
  silent = post_app(&s, apps[2], "", "s", SILENT, NOW + 2, false);
  for (i = 3; i < NOTIFS_NOW_MAX; i++)
    {
      post_app(&s, apps[i % 4], "", "n", NORMAL, NOW + i, false);
    }

  assert_int_equal(s.nnow, NOTIFS_NOW_MAX);
  post_app(&s, "org.example.e", "", "over", NORMAL, NOW + 100, false);
  assert_null(notifs_find(&s, silent));
  assert_non_null(notifs_find(&s, quiet));
  assert_int_equal(s.nhistory, 1);
  assert_int_equal(s.history[0].line.id, silent);

  post_app(&s, "org.example.e", "", "over", NORMAL, NOW + 101, false);
  assert_null(notifs_find(&s, quiet));
  post_app(&s, "org.example.e", "", "over", NORMAL, NOW + 102, false);
  assert_null(notifs_find(&s, first));
  assert_int_equal(s.nnow, NOTIFS_NOW_MAX);
  assert_int_equal(s.nhistory, 3);
  notifs_close(&s);
}

/* Posted as given: its level, quiet or not, a time carried (0: none),
 * ongoing or not; the store's answer
 */

static int post_try(FAR struct notifs_store_s *s, FAR const char *app,
                    FAR const char *group, int level, int64_t now,
                    int64_t time, bool ongoing, FAR uint32_t *id)
{
  pnut_notification_t n = note(app, group, "x", level);

  n.time    = time;
  n.ongoing = ongoing;
  *id       = 0;
  return notifs_post(s, &n, level, now, time != 0, id);
}

static uint32_t post_as(FAR struct notifs_store_s *s, FAR const char *app,
                        FAR const char *group, int level, int64_t now,
                        int64_t time, bool ongoing)
{
  uint32_t id;

  assert_int_equal(post_try(s, app, group, level, now, time, ongoing, &id),
                   0);
  assert_true(id != 0);
  return id;
}

/* The ids posted, oldest first, kept to compare after a reload */

static void order_of(FAR struct notifs_store_s *s, FAR uint32_t *ids)
{
  int i;

  for (i = 0; i < s->nnow; i++)
    {
      ids[i] = s->now[i].id;
    }
}

static void assert_same_order(FAR struct notifs_store_s *s,
                              FAR const uint32_t *ids, int count)
{
  int i;

  assert_int_equal(s->nnow, count);
  for (i = 0; i < count; i++)
    {
      assert_int_equal(s->now[i].id, ids[i]);
    }
}

/* Ongoing ones are spared (R4): past the app's 16, its oldest that is not
 * ongoing goes; past the 64, the oldest Silent, then Quiet, then any one
 * that is not ongoing.  A quiet post carrying an older time is older
 * (R6), the same after a reload.  With none that can go, a new post is
 * refused (-ENOSPC), no id taken; a replacement still goes in.
 */

static void test_store_spares_ongoing(void **state)
{
  static FAR const char * const apps[] =
  {
    "org.example.c", "org.example.d", "org.example.e", "org.example.f"
  };

  struct notifs_store_s s;
  uint32_t ids[NOTIFS_NOW_MAX];
  uint32_t ongoing;
  uint32_t older;
  uint32_t first;
  uint32_t silent;
  uint32_t quiet;
  uint32_t normal;
  uint32_t next;
  uint32_t id;
  char group[16];
  int a;
  int i;

  /* One app's 16: ongoing first, a quiet one carrying an older time */

  assert_int_equal(notifs_open(&s, g_dir), 0);
  ongoing = post_as(&s, "org.example.a", "o", NORMAL, NOW, 0, true);
  first   = post_as(&s, "org.example.a", "1", NORMAL, NOW + 1, 0, false);
  for (i = 2; i < NOTIFS_APP_MAX; i++)
    {
      snprintf(group, sizeof(group), "%d", i);
      post_as(&s, "org.example.a", group, NORMAL, NOW + i, 0, false);
    }

  older = post_as(&s, "org.example.a", "q", QUIET, NOW + 20, NOW - 100,
                  false);
  assert_int_equal(s.nnow, NOTIFS_APP_MAX);
  assert_int_equal(s.nhistory, 1);
  assert_int_equal(s.history[0].line.id, first);
  assert_int_equal(s.now[0].id, older);
  assert_int_equal(s.now[1].id, ongoing);
  order_of(&s, ids);
  notifs_close(&s);

  assert_int_equal(notifs_open(&s, g_dir), 0);
  assert_same_order(&s, ids, NOTIFS_APP_MAX);
  post_as(&s, "org.example.a", "21", NORMAL, NOW + 21, 0, false);
  assert_null(notifs_find(&s, older));
  post_as(&s, "org.example.a", "22", NORMAL, NOW + 22, 0, false);
  assert_non_null(notifs_find(&s, ongoing));
  assert_int_equal(count_app(&s, "org.example.a"), NOTIFS_APP_MAX);
  notifs_close(&s);
  wipe(g_dir);

  /* An app's 16 all ongoing: refused, no id taken; replaced, it goes in */

  assert_int_equal(notifs_open(&s, g_dir), 0);
  for (i = 0; i < NOTIFS_APP_MAX; i++)
    {
      snprintf(group, sizeof(group), "%d", i);
      post_as(&s, "org.example.b", group, QUIET, NOW + i, 0, true);
    }

  next = s.next;
  assert_int_equal(post_try(&s, "org.example.b", "x", NORMAL, NOW + 30, 0,
                            false, &id), -ENOSPC);
  assert_int_equal(s.nnow, NOTIFS_APP_MAX);
  assert_int_equal(s.nhistory, 0);
  assert_int_equal(s.next, next);
  assert_int_equal(post_try(&s, "org.example.b", "3", NORMAL, NOW + 31, 0,
                            false, &id), 0);
  assert_int_equal(s.nnow, NOTIFS_APP_MAX);
  notifs_close(&s);
  wipe(g_dir);

  /* The 64: each tier passes over ongoing ones, after a reload too */

  assert_int_equal(notifs_open(&s, g_dir), 0);
  post_as(&s, apps[0], "s1", SILENT, NOW, 0, true);
  post_as(&s, apps[0], "q1", QUIET, NOW + 1, 0, true);
  post_as(&s, apps[0], "n1", NORMAL, NOW + 2, 0, true);
  normal = post_as(&s, apps[0], "n2", NORMAL, NOW + 3, 0, false);
  silent = post_as(&s, apps[0], "s2", SILENT, NOW + 4, 0, false);
  for (i = 0, a = 0; s.nnow < NOTIFS_NOW_MAX - 1; i++)
    {
      while (count_app(&s, apps[a]) == NOTIFS_APP_MAX - (a == 1))
        {
          a++;
        }

      snprintf(group, sizeof(group), "%d", i);
      post_as(&s, apps[a], group, NORMAL, NOW + 10 + i, 0, false);
    }

  quiet = post_as(&s, apps[1], "q2", QUIET, NOW + 100, NOW + 5, false);
  assert_int_equal(s.nnow, NOTIFS_NOW_MAX);
  assert_int_equal(s.now[5].id, quiet);
  order_of(&s, ids);
  notifs_close(&s);

  assert_int_equal(notifs_open(&s, g_dir), 0);
  assert_same_order(&s, ids, NOTIFS_NOW_MAX);
  post_as(&s, "org.example.g", "1", NORMAL, NOW + 101, 0, false);
  assert_null(notifs_find(&s, silent));
  post_as(&s, "org.example.g", "2", NORMAL, NOW + 102, 0, false);
  assert_null(notifs_find(&s, quiet));
  post_as(&s, "org.example.g", "3", NORMAL, NOW + 103, 0, false);
  assert_null(notifs_find(&s, normal));
  assert_int_equal(s.nnow, NOTIFS_NOW_MAX);
  assert_int_equal(s.now[0].level, SILENT);
  assert_true(s.now[0].ongoing && s.now[1].ongoing && s.now[2].ongoing);
  notifs_close(&s);
  wipe(g_dir);

  /* All 64 ongoing: refused */

  assert_int_equal(notifs_open(&s, g_dir), 0);
  for (i = 0; i < NOTIFS_NOW_MAX; i++)
    {
      snprintf(group, sizeof(group), "%d", i);
      post_as(&s, apps[i % 4], group, QUIET, NOW + i, 0, true);
    }

  assert_int_equal(post_try(&s, "org.example.g", "1", NORMAL, NOW + 100, 0,
                            false, &id), -ENOSPC);
  assert_int_equal(s.nnow, NOTIFS_NOW_MAX);
  assert_int_equal(s.nhistory, 0);
  notifs_close(&s);
}

/* The level: the channel's, capped by the answer and Do not disturb
 * (typing keeps it, R13: test_notif_typing_no_alert)
 */

static void test_store_levels(void **state)
{
  assert_int_equal(notifs_level(URGENT, ALLOW, false), URGENT);
  assert_int_equal(notifs_level(NORMAL, ALLOW, false), NORMAL);
  assert_int_equal(notifs_level(SILENT, ALLOW, false), SILENT);
  assert_int_equal(notifs_level(URGENT, QUIETLY, false), QUIET);
  assert_int_equal(notifs_level(SILENT, QUIETLY, false), SILENT);
  assert_int_equal(notifs_level(URGENT, ALLOW, true), SILENT);
}

/* Ids never repeat, across restarts too */

static void test_store_ids_survive(void **state)
{
  struct notifs_store_s s;
  uint32_t last = 0;
  uint32_t id;
  int round;
  int i;

  for (round = 0; round < 3; round++)
    {
      assert_int_equal(notifs_open(&s, g_dir), 0);
      for (i = 0; i < 5; i++)
        {
          id = post(&s, "", "x", NORMAL, NOW + i);
          assert_true(id > last);
          last = id;
          assert_true(notifs_dismiss(&s, id, NOW + i));
        }

      notifs_close(&s);
    }
}

/* Posted, closed and opened again: the same list, ids and order; a
 * dismissed one not back, but in the history
 */

static void test_store_survives_restart(void **state)
{
  struct notifs_store_s s;
  uint32_t a;
  uint32_t b;
  uint32_t c;

  assert_int_equal(notifs_open(&s, g_dir), 0);
  a = post(&s, "1", "one", NORMAL,
           NOW);
  b = post(&s, "2", "two", QUIET,
           NOW + 1);
  c = post(&s, "3", "three",
           NORMAL, NOW + 2);
  assert_true(notifs_dismiss(&s, b, NOW + 3));
  notifs_close(&s);

  assert_int_equal(notifs_open(&s, g_dir), 0);
  assert_int_equal(s.nnow, 2);
  assert_int_equal(s.now[0].id, a);
  assert_int_equal(s.now[1].id, c);
  assert_string_equal(s.now[1].title, "three");
  assert_null(notifs_find(&s, b));
  assert_int_equal(s.nhistory, 1);
  assert_int_equal(s.history[0].line.id, b);
  assert_string_equal(s.history[0].line.title, "two");

  /* Cancelled: gone, not to the history */

  assert_int_equal(notifs_cancel(&s, "org.example.a", 0, "1", false), 1);
  assert_int_equal(notifs_cancel(&s, "org.example.other", c, "", false), 0);
  notifs_close(&s);

  assert_int_equal(notifs_open(&s, g_dir), 0);
  assert_int_equal(s.nnow, 1);
  assert_int_equal(s.now[0].id, c);
  assert_int_equal(s.nhistory, 1);
  notifs_close(&s);
}

/* An app's every one forgotten (Don't allow): ongoing ones too, not to
 * the history; another app's stay
 */

static void test_store_forget(void **state)
{
  struct notifs_store_s s;
  pnut_notification_t n;
  uint32_t other;
  uint32_t id = 0;

  assert_int_equal(notifs_open(&s, g_dir), 0);
  post(&s, "1", "one", NORMAL, NOW);
  n = note("org.example.a", "2", "sending", QUIET);
  n.ongoing = true;
  assert_int_equal(notifs_post(&s, &n, QUIET, NOW + 1, false, &id), 0);
  other = post_app(&s, "org.example.b", "", "b", NORMAL, NOW + 2, false);

  assert_int_equal(notifs_forget(&s, "org.example.a"), 2);
  assert_int_equal(s.nnow, 1);
  assert_int_equal(s.now[0].id, other);
  assert_int_equal(s.nhistory, 0);
  notifs_close(&s);

  assert_int_equal(notifs_open(&s, g_dir), 0);
  assert_int_equal(s.nnow, 1);
  notifs_close(&s);
}

/* A group taken back by its app leaves the history as it is; taken back
 * for good (forget), its lines go too, after a restart too (D9, R2): that
 * app's, not another's of the same group.  One taken back by its id
 * leaves the history as it is, forget or not.  The history's file is
 * written anew only when a line went.
 */

static ino_t history_inode(void)
{
  char path[160];
  struct stat st;

  snprintf(path, sizeof(path), "%s/history", g_dir);
  assert_int_equal(stat(path, &st), 0);
  return st.st_ino;
}

static void test_store_cancel_history(void **state)
{
  struct notifs_store_s s;
  ino_t ino;
  uint32_t again;
  uint32_t id;

  assert_int_equal(notifs_open(&s, g_dir), 0);
  id = post(&s, "1", "one", NORMAL, NOW);
  assert_true(notifs_dismiss(&s, id, NOW));
  id = post(&s, "2", "two", NORMAL, NOW + 1);
  assert_true(notifs_dismiss(&s, id, NOW + 1));
  id = post_app(&s, "org.example.b", "1", "b", NORMAL, NOW + 2, false);
  assert_true(notifs_dismiss(&s, id, NOW + 2));
  again = post(&s, "1", "one again", NORMAL, NOW + 3);
  assert_int_equal(s.nhistory, 3);
  assert_string_equal(s.history[0].line.group, "1");

  /* By its id, naming its group too, with forget: that one taken back,
   * the group's lines kept (R2: only a group's cancel, id 0, forgets)
   */

  ino = history_inode();
  assert_int_equal(notifs_cancel(&s, "org.example.a", id, "", true), 0);
  assert_int_equal(notifs_cancel(&s, "org.example.a", again, "1", true), 1);
  assert_int_equal(s.nhistory, 3);
  assert_true(history_inode() == ino);

  post(&s, "1", "one again", NORMAL, NOW + 4);
  assert_int_equal(notifs_cancel(&s, "org.example.a", 0, "1", false), 1);
  assert_int_equal(s.nnow, 0);
  assert_int_equal(s.nhistory, 3);
  assert_true(history_inode() == ino);

  /* For good: a group with no line in the history leaves its file as it
   * is; one with lines takes them out
   */

  assert_int_equal(notifs_cancel(&s, "org.example.a", 0, "9", true), 0);
  assert_true(history_inode() == ino);
  assert_int_equal(notifs_cancel(&s, "org.example.a", 0, "1", true), 0);
  assert_int_equal(s.nhistory, 2);
  assert_string_equal(s.history[0].line.title, "two");
  assert_string_equal(s.history[1].line.title, "b");
  notifs_close(&s);

  assert_int_equal(notifs_open(&s, g_dir), 0);
  assert_int_equal(s.nhistory, 2);
  assert_string_equal(s.history[0].line.title, "two");
  notifs_close(&s);
}

/* The history cleared by the owner: empty, after a restart too (D9) */

static void test_store_clear_history(void **state)
{
  struct notifs_store_s s;
  uint32_t id;

  assert_int_equal(notifs_open(&s, g_dir), 0);
  id = post(&s, "1", "one", NORMAL, NOW);
  assert_true(notifs_dismiss(&s, id, NOW));
  post(&s, "2", "two", NORMAL, NOW + 1);
  notifs_clear_history(&s);
  assert_int_equal(s.nhistory, 0);
  assert_int_equal(s.nnow, 1);
  notifs_close(&s);

  assert_int_equal(notifs_open(&s, g_dir), 0);
  assert_int_equal(s.nhistory, 0);
  assert_int_equal(s.nnow, 1);
  notifs_close(&s);
}

/* The history: 7 days, once the clock is set; 200 at most, across a
 * restart too
 */

static void test_store_history_age(void **state)
{
  struct notifs_store_s s;
  uint32_t id;
  int i;

  assert_int_equal(notifs_open(&s, g_dir), 0);
  id = post(&s, "", "old", NORMAL,
            NOW - 8 * DAY);
  assert_true(notifs_dismiss(&s, id, NOW - 8 * DAY));
  id = post(&s, "", "new", NORMAL,
            NOW - DAY);
  assert_true(notifs_dismiss(&s, id, NOW - DAY));

  /* Dismissed while the clock was not set (a time before 2024): its age
   * is not known, so it never goes for it (Review Focus 4)
   */

  id = post(&s, "", "unset", NORMAL, 1000);
  assert_true(notifs_dismiss(&s, id, 1000));

  notifs_expire(&s, NOW, false);
  assert_int_equal(s.nhistory, 3);
  notifs_expire(&s, NOW, true);
  assert_int_equal(s.nhistory, 2);
  assert_string_equal(s.history[0].line.title, "new");
  assert_string_equal(s.history[1].line.title, "unset");

  for (i = 0; i < NOTIFS_HISTORY_MAX + 60; i++)
    {
      id = post(&s, "", "x",
                NORMAL, NOW + i);
      assert_true(notifs_dismiss(&s, id, NOW + i));
    }

  assert_int_equal(s.nhistory, NOTIFS_HISTORY_MAX);
  assert_true(s.history_records <= NOTIFS_HISTORY_FILE);
  assert_int_equal(s.history[NOTIFS_HISTORY_MAX - 1].line.id, id);
  notifs_close(&s);

  assert_int_equal(notifs_open(&s, g_dir), 0);
  assert_int_equal(s.nhistory, NOTIFS_HISTORY_MAX);
  assert_int_equal(s.history[NOTIFS_HISTORY_MAX - 1].line.id, id);
  notifs_close(&s);
}

/* The store's files made unwritable, and writable again: the posted ones'
 * (a plain file where their directory goes), the next ids' and the
 * history's rewrite (a directory where the file written beside goes)
 */

static void unwritable(FAR const char *name, bool on)
{
  char path[160];
  int fd;

  snprintf(path, sizeof(path), "%s/%s", g_dir, name);
  if (strcmp(name, "now") == 0)
    {
      if (on)
        {
          assert_int_equal(rmdir(path), 0);
          fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
          assert_true(fd >= 0);
          close(fd);
        }
      else
        {
          assert_int_equal(unlink(path), 0);
          assert_int_equal(mkdir(path, 0700), 0);
        }
    }
  else
    {
      assert_int_equal(on ? mkdir(path, 0700) : rmdir(path), 0);
    }
}

/* A post whose file cannot be written is posted for this run (R1): kept,
 * its id given from memory when the next ids cannot be reserved either;
 * a file's failure told once while it fails, again once it was written;
 * gone after a restart.  Ids never repeat for posts that were written.
 */

static void test_store_unwritten(void **state)
{
  struct notifs_store_s s;
  uint32_t a;
  uint32_t b;
  uint32_t c;

  assert_int_equal(notifs_open(&s, g_dir), 0);
  unwritable("now", true);
  unwritable("next.new", true);
  a = post(&s, "1", "one", NORMAL, NOW);
  assert_non_null(notifs_find(&s, a));
  assert_true(notifs_failure(&s) < 0);
  assert_int_equal(notifs_failure(&s), 0);
  b = post(&s, "2", "two", NORMAL, NOW + 1);
  assert_true(b != a);
  assert_int_equal(s.nnow, 2);
  assert_int_equal(notifs_failure(&s), 0);
  notifs_close(&s);
  unwritable("now", false);
  unwritable("next.new", false);

  assert_int_equal(notifs_open(&s, g_dir), 0);
  assert_int_equal(s.nnow, 0);
  post(&s, "3", "three", NORMAL, NOW + 2);
  assert_int_equal(notifs_failure(&s), 0);
  notifs_close(&s);

  /* Only the next ids unwritable: posted and kept on flash, told once;
   * another file failing meanwhile is told too
   */

  unwritable("next.new", true);
  assert_int_equal(notifs_open(&s, g_dir), 0);
  a = post(&s, "4", "four", NORMAL, NOW + 3);
  assert_true(notifs_failure(&s) < 0);
  b = post(&s, "5", "five", NORMAL, NOW + 4);
  assert_int_equal(notifs_failure(&s), 0);
  unwritable("history.new", true);
  notifs_clear_history(&s);
  assert_true(notifs_failure(&s) < 0);
  notifs_close(&s);
  unwritable("history.new", false);
  unwritable("next.new", false);

  assert_int_equal(notifs_open(&s, g_dir), 0);
  assert_int_equal(s.nnow, 3);
  assert_non_null(notifs_find(&s, a));
  assert_non_null(notifs_find(&s, b));
  c = post(&s, "6", "six", NORMAL, NOW + 5);
  assert_true(c > b);
  notifs_close(&s);
}

/* A history write that fails is done for this run (R23): the history as
 * asked in memory, the failure told; the next history write that is made
 * writes it whole, as it is (never an append to the file left behind).
 * So for a forget cancel, Clear history and an append that failed.
 */

static void dismissed(FAR struct notifs_store_s *s, FAR const char *group,
                      FAR const char *title, int64_t now)
{
  assert_true(notifs_dismiss(s, post(s, group, title, NORMAL, now), now));
}

static void test_store_history_unwritten(void **state)
{
  struct notifs_store_s s;
  char path[160];

  assert_int_equal(notifs_open(&s, g_dir), 0);
  dismissed(&s, "1", "one", NOW);
  dismissed(&s, "2", "two", NOW + 1);
  unwritable("history.new", true);
  assert_int_equal(notifs_cancel(&s, "org.example.a", 0, "1", true), 0);
  assert_int_equal(s.nhistory, 1);
  assert_true(notifs_failure(&s) < 0);
  unwritable("history.new", false);
  dismissed(&s, "3", "three", NOW + 2);
  assert_int_equal(notifs_failure(&s), 0);
  notifs_close(&s);

  assert_int_equal(notifs_open(&s, g_dir), 0);
  assert_int_equal(s.nhistory, 2);
  assert_string_equal(s.history[0].line.title, "two");
  assert_string_equal(s.history[1].line.title, "three");

  unwritable("history.new", true);
  notifs_clear_history(&s);
  assert_int_equal(s.nhistory, 0);
  assert_true(notifs_failure(&s) < 0);
  unwritable("history.new", false);
  dismissed(&s, "4", "four", NOW + 3);
  notifs_close(&s);

  assert_int_equal(notifs_open(&s, g_dir), 0);
  assert_int_equal(s.nhistory, 1);
  assert_string_equal(s.history[0].line.title, "four");

  /* An append that fails (the file a link to itself): the next write
   * rewrites the file whole, over the link
   */

  snprintf(path, sizeof(path), "%s/history", g_dir);
  assert_int_equal(unlink(path), 0);
  assert_int_equal(symlink("history", path), 0);
  dismissed(&s, "5", "five", NOW + 4);
  assert_true(notifs_failure(&s) < 0);
  dismissed(&s, "6", "six", NOW + 5);
  assert_int_equal(s.nhistory, 3);
  notifs_close(&s);

  assert_int_equal(notifs_open(&s, g_dir), 0);
  assert_int_equal(s.nhistory, 3);
  assert_string_equal(s.history[1].line.title, "five");
  assert_string_equal(s.history[2].line.title, "six");
  notifs_close(&s);
}

/* Cut at a character's start, never inside one (Review Focus 3) */

static void test_store_cut_utf8(void **state)
{
  pnut_notification_t n;
  pnut_notification_line_t line;
  char dst[8];
  int i;

  assert_int_equal(notifs_cut(dst, "abc", sizeof(dst)), 3);
  assert_string_equal(dst, "abc");

  /* "aaaaaa" and a two-byte letter: 8 bytes, 7 fit, cut before it */

  assert_int_equal(notifs_cut(dst, "aaaaaa\xc5\xbc", sizeof(dst)), 6);
  assert_string_equal(dst, "aaaaaa");

  /* A line's title cut at 128 bytes, at a character's start; a private
   * one's public text instead of its text
   */

  memset(&n, 0, sizeof(n));
  for (i = 0; i < 127; i++)
    {
      n.title[i] = 'a';
    }

  strcpy(n.title + 127, "\xc5\xbc");
  strcpy(n.text, "the secret");
  strcpy(n.public_text, "New code");
  n.private = true;
  notifs_line(&n, &line);
  assert_int_equal(strlen(line.title), 127);
  assert_string_equal(line.text, "New code");
  assert_true(line.private);
}

/* Posted with its last character cut (a poster that cut at a byte): the
 * title, text, public text and lead kept up to the character before, a
 * whole one kept (Review Focus 3, finding 38)
 */

static void test_store_post_whole(void **state)
{
  struct notifs_store_s s;
  FAR const pnut_notification_t *p;
  pnut_notification_t n;
  uint32_t id = 0;

  n = note("org.example.a", "", "", NORMAL);
  memset(n.title, 'a', 398);
  memcpy(n.title + 398, "\xe2\x82", 3);         /* A euro sign's start */
  memset(n.text, 'b', 1023);
  n.text[1023] = '\xc5';
  n.text[1024] = '\0';
  strcpy(n.public_text, "ok \xf0\x9f\x98");
  strcpy(n.lead, "\xc5\xbb");                    /* Whole: kept */

  assert_int_equal(notifs_open(&s, g_dir), 0);
  assert_int_equal(notifs_post(&s, &n, NORMAL, NOW, false, &id), 0);
  p = notifs_find(&s, id);
  assert_non_null(p);
  assert_int_equal(strlen(p->title), 398);
  assert_int_equal(strlen(p->text), 1023);
  assert_string_equal(p->public_text, "ok ");
  assert_string_equal(p->lead, "\xc5\xbb");

  /* A lead cut: an initial and three bytes of a four-byte sign */

  strcpy(n.lead, "a\xf0\x9f\x98");
  assert_int_equal(notifs_post(&s, &n, NORMAL, NOW + 1, false, &id), 0);
  assert_string_equal(notifs_find(&s, id)->lead, "a");
  notifs_close(&s);
}

/* A damaged file is passed over, the rest read */

static void test_store_bad_files(void **state)
{
  struct notifs_store_s s;
  char path[160];
  uint32_t a;
  int fd;

  assert_int_equal(notifs_open(&s, g_dir), 0);
  a = post(&s, "1", "kept", NORMAL,
           NOW);
  notifs_close(&s);

  snprintf(path, sizeof(path), "%s/now/999.pb", g_dir);
  fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  assert_true(fd >= 0);
  assert_int_equal(write(fd, "\xff\xff\xff", 3), 3);
  close(fd);
  snprintf(path, sizeof(path), "%s/history", g_dir);
  fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  assert_true(fd >= 0);
  assert_int_equal(write(fd, "garbage!garbage!", 16), 16);
  close(fd);

  assert_int_equal(notifs_open(&s, g_dir), 0);
  assert_int_equal(s.nnow, 1);
  assert_int_equal(s.now[0].id, a);
  assert_int_equal(s.nhistory, 0);
  notifs_close(&s);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_store_replace_group, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_store_replace_quiet, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_store_quiet_time, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_store_quiet_same_time, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_store_app_cap, setup, teardown),
    cmocka_unit_test_setup_teardown(test_store_cap, setup, teardown),
    cmocka_unit_test_setup_teardown(test_store_spares_ongoing, setup,
                                    teardown),
    cmocka_unit_test(test_store_levels),
    cmocka_unit_test_setup_teardown(test_store_ids_survive, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_store_survives_restart, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_store_forget, setup, teardown),
    cmocka_unit_test_setup_teardown(test_store_cancel_history, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_store_clear_history, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_store_history_age, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_store_unwritten, setup, teardown),
    cmocka_unit_test_setup_teardown(test_store_history_unwritten, setup,
                                    teardown),
    cmocka_unit_test(test_store_cut_utf8),
    cmocka_unit_test_setup_teardown(test_store_post_whole, setup, teardown),
    cmocka_unit_test_setup_teardown(test_store_bad_files, setup, teardown),
  };

  return cmocka_run_group_tests_name("notifs_store", tests, NULL, NULL);
}
