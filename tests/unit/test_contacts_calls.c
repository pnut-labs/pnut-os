/****************************************************************************
 * pnut-os/tests/unit/test_contacts_calls.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The call history (RFC 0038) without the service: calls recorded, paged
 * newest first, one forgotten, all forgotten, the same after a restart;
 * one number's calls and the hidden ones; 90 days kept once the clock
 * is set, every call while it is not; the limit; a record cut short.
 * Only made-up numbers.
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

#include "contacts_calls.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CCT_DAY   86400
#define CCT_NOW   1796083200      /* 2026-12-01 00:00 UTC */

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[64];

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void cct_clean(void)
{
  char cmd[96];

  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
  assert_int_equal(system(cmd), 0);
}

static int cct_setup(void **state)
{
  static int n;

  snprintf(g_dir, sizeof(g_dir), "/tmp/pnut-ccalls-%d-%d", (int)getpid(),
           n++);
  cct_clean();
  assert_int_equal(mkdir(g_dir, 0700), 0);
  return 0;
}

static int cct_teardown(void **state)
{
  cct_clean();
  return 0;
}

static void cct_open(FAR struct ccalls_s *c, uint32_t max, int64_t cutoff)
{
  ccalls_init(c, g_dir, max);
  assert_int_equal(ccalls_load(c, cutoff), 0);
}

/* A call recorded, as the service does it: planned, run, committed */

static uint32_t cct_call(FAR struct ccalls_s *c, FAR const char *number,
                         int result, int64_t began, int64_t cutoff)
{
  static struct ccalls_add_s add;
  pnut_contacts_call_t call;

  memset(&call, 0, sizeof(call));
  strlcpy(call.number, number, sizeof(call.number));
  call.direction = result == PNUT_CONTACTS_CALL_RESULT_UNANSWERED ?
                   PNUT_CONTACTS_CALL_DIRECTION_OUT :
                   PNUT_CONTACTS_CALL_DIRECTION_IN;
  call.result    = result;
  call.began     = began;
  call.seconds   = result == PNUT_CONTACTS_CALL_RESULT_ANSWERED ? 60 : 0;
  call.contact   = 7;
  assert_int_equal(ccalls_plan_call(c, &call, cutoff, &add), 0);
  ccalls_add_run(&add);
  assert_int_equal(add.ret, 0);
  ccalls_call_commit(c, &add);
  return add.rec.kind.call.id;
}

/* A page of every call */

static void cct_page(FAR const struct ccalls_s *c, uint32_t after,
                     int64_t cutoff, FAR pnut_contacts_calls_t *out)
{
  pnut_contacts_calls_request_t in;

  memset(&in, 0, sizeof(in));
  in.after = after;
  assert_int_equal(ccalls_page(c, &in, "", cutoff, out), 0);
}

static int cct_forget(FAR struct ccalls_s *c, uint32_t id)
{
  static struct ccalls_add_s add;
  int ret;

  ret = ccalls_plan_forget(c, id, &add);
  if (ret < 0)
    {
      return ret;
    }

  ccalls_add_run(&add);
  if (add.ret == OK)
    {
      ccalls_forget_commit(c, id);
    }

  return add.ret;
}

static void cct_clear(FAR struct ccalls_s *c, bool all, int64_t cutoff)
{
  struct ccalls_clear_s clear;

  ccalls_plan_clear(c, all, cutoff, &clear);
  ccalls_clear_run(&clear);
  assert_int_equal(clear.ret, 0);
  ccalls_clear_commit(c, &clear);
}

static bool cct_exists(uint32_t month)
{
  char path[128];

  snprintf(path, sizeof(path), "%s/calls/%06u", g_dir, (unsigned)month);
  return access(path, F_OK) == 0;
}

/****************************************************************************
 * Name: test_ccalls_life
 *
 * Description:
 *   Three calls recorded and read newest first, whole; one forgotten; the
 *   same after a restart, and ids going on from the last.
 *
 ****************************************************************************/

static void test_ccalls_life(void **state)
{
  static pnut_contacts_calls_t out;
  struct ccalls_s c;
  uint32_t a;
  uint32_t b;
  uint32_t d;

  cct_open(&c, CCALLS_MAX, CCALLS_ALL);
  a = cct_call(&c, "+48 600 000 001", PNUT_CONTACTS_CALL_RESULT_MISSED,
               CCT_NOW - 40 * CCT_DAY, CCALLS_ALL);
  b = cct_call(&c, "600000002", PNUT_CONTACTS_CALL_RESULT_UNANSWERED,
               CCT_NOW - 2 * CCT_DAY, CCALLS_ALL);
  d = cct_call(&c, "", PNUT_CONTACTS_CALL_RESULT_ANSWERED, CCT_NOW,
               CCALLS_ALL);
  assert_true(a < b && b < d);

  cct_page(&c, 0, CCALLS_ALL, &out);
  assert_int_equal(out.calls_count, 3);
  assert_false(out.more);
  assert_int_equal(out.calls[0].id, d);
  assert_int_equal(out.calls[0].seconds, 60);
  assert_string_equal(out.calls[0].number, "");
  assert_int_equal(out.calls[1].id, b);
  assert_int_equal(out.calls[1].direction, PNUT_CONTACTS_CALL_DIRECTION_OUT);
  assert_int_equal(out.calls[1].result,
                   PNUT_CONTACTS_CALL_RESULT_UNANSWERED);
  assert_int_equal(out.calls[2].id, a);
  assert_string_equal(out.calls[2].number, "+48 600 000 001");
  assert_int_equal(out.calls[2].contact, 7);
  assert_int_equal(out.calls[2].began, CCT_NOW - 40 * CCT_DAY);

  assert_int_equal(cct_forget(&c, b), 0);
  assert_int_equal(cct_forget(&c, b), -ENOENT);
  assert_int_equal(cct_forget(&c, a), 0);
  ccalls_free(&c);

  cct_open(&c, CCALLS_MAX, CCALLS_ALL);
  cct_page(&c, 0, CCALLS_ALL, &out);
  assert_int_equal(out.calls_count, 1);
  assert_int_equal(out.calls[0].id, d);
  assert_int_equal(cct_call(&c, "600000003",
                            PNUT_CONTACTS_CALL_RESULT_DECLINED, CCT_NOW,
                            CCALLS_ALL), d + 1);
  ccalls_free(&c);
}

/****************************************************************************
 * Name: test_ccalls_pages
 *
 * Description:
 *   Twenty calls in pages of 8, newest first, none skipped or repeated.
 *
 ****************************************************************************/

static void test_ccalls_pages(void **state)
{
  static pnut_contacts_calls_t out;
  struct ccalls_s c;
  uint32_t expect = 20;
  uint32_t seen = 0;
  uint32_t after = 0;
  pb_size_t i;

  cct_open(&c, CCALLS_MAX, CCALLS_ALL);
  for (i = 0; i < 20; i++)
    {
      cct_call(&c, "600000001", PNUT_CONTACTS_CALL_RESULT_ANSWERED,
               CCT_NOW + i, CCALLS_ALL);
    }

  do
    {
      cct_page(&c, after, CCALLS_ALL, &out);
      for (i = 0; i < out.calls_count; i++)
        {
          assert_int_equal(out.calls[i].id, expect--);
        }

      seen += out.calls_count;
      after = out.calls[out.calls_count - 1].id;
    }
  while (out.more);

  assert_int_equal(seen, 20);
  ccalls_free(&c);
}

/****************************************************************************
 * Name: test_ccalls_only
 *
 * Description:
 *   A number's screen: one number's calls, however the number came, by
 *   its last 9 digits, in pages of 8 and no more once only others' are
 *   left; the hidden numbers' calls; the cutoff kept; a number of no
 *   digit, or a number with the hidden ones, refused.
 *
 ****************************************************************************/

static void test_ccalls_only(void **state)
{
  static pnut_contacts_calls_t out;
  pnut_contacts_calls_request_t in;
  struct ccalls_s c;
  uint32_t i;

  cct_open(&c, CCALLS_MAX, CCALLS_ALL);
  for (i = 0; i < 30; i++)
    {
      cct_call(&c, i % 3 == 2 ? (i % 2 ? "+48 600 000 011" : "600000011") :
               i % 3 == 1 ? "" : "600000022",
               PNUT_CONTACTS_CALL_RESULT_MISSED, CCT_NOW + i, CCALLS_ALL);
    }

  memset(&in, 0, sizeof(in));
  strlcpy(in.number, "0048600000011", sizeof(in.number));
  assert_int_equal(ccalls_page(&c, &in, "48", CCALLS_ALL, &out), 0);
  assert_int_equal(out.calls_count, 8);
  assert_true(out.more);
  assert_int_equal(out.calls[0].id, 30);
  assert_string_equal(out.calls[0].number, "+48 600 000 011");
  assert_string_equal(out.calls[1].number, "600000011");
  assert_int_equal(out.calls[7].id, 9);

  in.after = out.calls[7].id;
  assert_int_equal(ccalls_page(&c, &in, "48", CCALLS_ALL, &out), 0);
  assert_int_equal(out.calls_count, 2);
  assert_false(out.more);
  assert_int_equal(out.calls[0].id, 6);
  assert_int_equal(out.calls[1].id, 3);

  memset(&in, 0, sizeof(in));
  in.hidden = true;
  assert_int_equal(ccalls_page(&c, &in, "48", CCALLS_ALL, &out), 0);
  assert_int_equal(out.calls_count, 8);
  assert_true(out.more);
  assert_int_equal(out.calls[0].id, 29);
  assert_string_equal(out.calls[0].number, "");

  memset(&in, 0, sizeof(in));
  strlcpy(in.number, "600 000 022", sizeof(in.number));
  assert_int_equal(ccalls_page(&c, &in, "48", CCT_NOW + 15, &out), 0);
  assert_int_equal(out.calls_count, 5);
  assert_false(out.more);
  assert_int_equal(out.calls[4].id, 16);

  strlcpy(in.number, "abc", sizeof(in.number));
  assert_int_equal(ccalls_page(&c, &in, "48", CCALLS_ALL, &out),
                   -EINVAL);
  strlcpy(in.number, "600000011", sizeof(in.number));
  in.hidden = true;
  assert_int_equal(ccalls_page(&c, &in, "48", CCALLS_ALL, &out),
                   -EINVAL);
  ccalls_free(&c);
}

/****************************************************************************
 * Name: test_ccalls_days
 *
 * Description:
 *   Calls 100, 91, 70 and 10 days old: all kept while the clock is not
 *   set; once it is, the 70 and 10 days old, the month wholly older than
 *   90 days removed, the 91-day-old call's month kept and its call passed
 *   over.
 *
 ****************************************************************************/

static void test_ccalls_days(void **state)
{
  static pnut_contacts_calls_t out;
  int64_t cutoff = ccalls_cutoff(CCT_NOW, true);
  struct ccalls_s c;
  uint32_t newest;

  assert_int_equal(ccalls_cutoff(CCT_NOW, false), CCALLS_ALL);
  assert_int_equal(cutoff, CCT_NOW - 90 * CCT_DAY);

  cct_open(&c, CCALLS_MAX, CCALLS_ALL);
  cct_call(&c, "600000001", PNUT_CONTACTS_CALL_RESULT_MISSED,
           CCT_NOW - 100 * CCT_DAY, CCALLS_ALL);   /* 2026-08-23 */
  cct_call(&c, "600000002", PNUT_CONTACTS_CALL_RESULT_MISSED,
           CCT_NOW - 91 * CCT_DAY, CCALLS_ALL);    /* 2026-09-01 */
  cct_call(&c, "600000003", PNUT_CONTACTS_CALL_RESULT_MISSED,
           CCT_NOW - 70 * CCT_DAY, CCALLS_ALL);    /* 2026-09-22 */
  newest = cct_call(&c, "600000004", PNUT_CONTACTS_CALL_RESULT_MISSED,
                    CCT_NOW - 10 * CCT_DAY, CCALLS_ALL);
  ccalls_free(&c);
  assert_true(cct_exists(202608));

  /* The clock not set: nothing goes */

  cct_open(&c, CCALLS_MAX, CCALLS_ALL);
  assert_int_equal(c.count, 4);
  ccalls_free(&c);

  /* Set: 2026-09-02 is the cutoff; August goes whole */

  cct_open(&c, CCALLS_MAX, cutoff);
  assert_int_equal(c.count, 2);
  assert_false(cct_exists(202608));
  assert_true(cct_exists(202609));
  cct_page(&c, 0, cutoff, &out);
  assert_int_equal(out.calls_count, 2);
  assert_int_equal(out.calls[0].id, newest);

  /* Later, a call recorded passes September over, and removes it at
   * November's cutoff
   */

  cutoff = ccalls_cutoff(CCT_NOW + 60 * CCT_DAY, true);
  cct_call(&c, "600000005", PNUT_CONTACTS_CALL_RESULT_MISSED,
           CCT_NOW + 60 * CCT_DAY, cutoff);
  assert_false(cct_exists(202609));
  assert_int_equal(c.count, 2);
  cct_page(&c, 0, cutoff, &out);
  assert_int_equal(out.calls_count, 2);
  assert_int_equal(out.calls[1].id, newest);

  /* Expiry alone, as when the clock is set */

  cct_clear(&c, false, ccalls_cutoff(CCT_NOW + 200 * CCT_DAY, true));
  assert_int_equal(c.count, 0);
  ccalls_free(&c);
}

/****************************************************************************
 * Name: test_ccalls_limit
 *
 * Description:
 *   Past the limit, the oldest go, even within 90 days; the same after a
 *   restart.
 *
 ****************************************************************************/

static void test_ccalls_limit(void **state)
{
  static pnut_contacts_calls_t out;
  struct ccalls_s c;
  int i;

  cct_open(&c, 5, CCALLS_ALL);
  for (i = 0; i < 7; i++)
    {
      cct_call(&c, "600000001", PNUT_CONTACTS_CALL_RESULT_ANSWERED,
               CCT_NOW + i, CCALLS_ALL);
    }

  assert_int_equal(c.count, 5);
  assert_int_equal(c.calls[0].id, 3);
  ccalls_free(&c);

  cct_open(&c, 5, CCALLS_ALL);
  assert_int_equal(c.count, 5);
  cct_page(&c, 0, CCALLS_ALL, &out);
  assert_int_equal(out.calls[0].id, 7);
  assert_int_equal(out.calls[4].id, 3);
  ccalls_free(&c);
}

/****************************************************************************
 * Name: test_ccalls_clear
 *
 * Description:
 *   Every call forgotten: none after a restart either, and no id given
 *   again.
 *
 ****************************************************************************/

static void test_ccalls_clear(void **state)
{
  struct ccalls_s c;
  uint32_t last;

  cct_open(&c, CCALLS_MAX, CCALLS_ALL);
  cct_call(&c, "600000001", PNUT_CONTACTS_CALL_RESULT_MISSED,
           CCT_NOW - 40 * CCT_DAY, CCALLS_ALL);
  last = cct_call(&c, "600000002", PNUT_CONTACTS_CALL_RESULT_MISSED,
                  CCT_NOW, CCALLS_ALL);
  cct_clear(&c, true, CCALLS_ALL);
  assert_int_equal(c.count, 0);
  ccalls_free(&c);

  cct_open(&c, CCALLS_MAX, CCALLS_ALL);
  assert_int_equal(c.count, 0);
  assert_int_equal(cct_call(&c, "600000003",
                            PNUT_CONTACTS_CALL_RESULT_MISSED, CCT_NOW,
                            CCALLS_ALL), last + 1);
  ccalls_free(&c);
}

/****************************************************************************
 * Name: test_ccalls_torn
 *
 * Description:
 *   A record cut short at the end of a month: the calls before it read,
 *   the file cut back, and a call appended after it read too.
 *
 ****************************************************************************/

static void test_ccalls_torn(void **state)
{
  struct ccalls_s c;
  char path[128];
  int fd;

  cct_open(&c, CCALLS_MAX, CCALLS_ALL);
  cct_call(&c, "600000001", PNUT_CONTACTS_CALL_RESULT_MISSED, CCT_NOW,
           CCALLS_ALL);
  ccalls_free(&c);

  snprintf(path, sizeof(path), "%s/calls/202612", g_dir);
  fd = open(path, O_WRONLY | O_APPEND);
  assert_true(fd >= 0);
  assert_int_equal(write(fd, "\x40\x00\x0a\x03", 4), 4);
  close(fd);

  cct_open(&c, CCALLS_MAX, CCALLS_ALL);
  assert_int_equal(c.count, 1);
  assert_int_equal(c.bad, 1);
  cct_call(&c, "600000002", PNUT_CONTACTS_CALL_RESULT_MISSED, CCT_NOW + 1,
           CCALLS_ALL);
  ccalls_free(&c);

  cct_open(&c, CCALLS_MAX, CCALLS_ALL);
  assert_int_equal(c.count, 2);
  assert_int_equal(c.bad, 0);
  ccalls_free(&c);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_ccalls_life, cct_setup,
                                    cct_teardown),
    cmocka_unit_test_setup_teardown(test_ccalls_pages, cct_setup,
                                    cct_teardown),
    cmocka_unit_test_setup_teardown(test_ccalls_only, cct_setup,
                                    cct_teardown),
    cmocka_unit_test_setup_teardown(test_ccalls_days, cct_setup,
                                    cct_teardown),
    cmocka_unit_test_setup_teardown(test_ccalls_limit, cct_setup,
                                    cct_teardown),
    cmocka_unit_test_setup_teardown(test_ccalls_clear, cct_setup,
                                    cct_teardown),
    cmocka_unit_test_setup_teardown(test_ccalls_torn, cct_setup,
                                    cct_teardown),
  };

  return cmocka_run_group_tests_name("contacts_calls", tests, NULL, NULL);
}
