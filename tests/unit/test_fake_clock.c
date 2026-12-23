/****************************************************************************
 * pnut-os/tests/unit/test_fake_clock.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The tests' own clock (fake_clock.c): the test frozen at the places a busy
 * computer may stop it, and what its loop, its sleeps and its timers then
 * see.  A freeze is the system call itself, which the clock's --wrap does
 * not see, as it does not see the computer stop.  The clock's lines "not
 * counted" in this test's output are its freezes.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

/* pthread_kill(), syscall() */

#ifndef _GNU_SOURCE
#  define _GNU_SOURCE
#endif

#include <errno.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/syscall.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/timer.h>

#include "pnut_internal.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define STEPS      3
#define STEP_MS    200
#define FREEZE_MS  1000

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct steps_s
{
  int before;                   /* Frozen before the loop runs, ms */
  int inside;                   /* Frozen in the first step, ms */
  uint64_t start;
  uint64_t at[STEPS];           /* When each step ran, from the start */
  int count;
  int ret;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static int g_pair[2];           /* A loop's end, and the answering one */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void freeze(int ms)
{
  struct timespec ts;

  ts.tv_sec  = ms / 1000;
  ts.tv_nsec = (ms % 1000) * 1000000l;
  syscall(SYS_nanosleep, &ts, NULL);
}

static void step(FAR struct pnut_loop_s *loop,
                 FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct steps_s *s = arg;

  s->at[s->count++] = pnut_now() - s->start;
  if (s->count == 1 && s->inside > 0)
    {
      freeze(s->inside);
    }

  if (s->count == STEPS)
    {
      pnut_loop_stop(loop, 0);
    }
}

/* A test's steps, STEP_MS apart, on a thread that ran no loop before.  The
 * test's thread checks what came of them (cmocka's asserts are its own).
 */

static FAR void *steps_thread(FAR void *arg)
{
  FAR struct steps_s *s = arg;
  FAR struct pnut_loop_s *loop;
  int i;

  s->ret = pnut_loop_create(NULL, &loop);
  if (s->ret < 0)
    {
      return NULL;
    }

  s->start = pnut_now();
  for (i = 0; i < STEPS && s->ret == 0; i++)
    {
      s->ret = pnut_timer_start(loop, (i + 1) * STEP_MS, 0, step, s, NULL);
    }

  freeze(s->before);
  if (s->ret == 0)
    {
      s->ret = pnut_loop_run(loop);
    }

  pnut_loop_destroy(loop);
  return NULL;
}

/* The steps keep their spacing: half of it is let go to a pause too short
 * for the clock to take out
 */

static void steps_check(FAR struct steps_s *s)
{
  pthread_t thread;
  int i;

  assert_int_equal(pthread_create(&thread, NULL, steps_thread, s), 0);
  assert_int_equal(pthread_join(thread, NULL), 0);

  assert_int_equal(s->ret, 0);
  assert_int_equal(s->count, STEPS);
  assert_true(s->at[0] >= STEP_MS);
  assert_true(s->at[0] < FREEZE_MS);
  for (i = 1; i < STEPS; i++)
    {
      assert_true(s->at[i] - s->at[i - 1] >= STEP_MS / 2);
    }
}

/* Frozen once the steps are set and before the thread's first loop waits */

static void test_first_loop(void **state)
{
  struct steps_s s;

  memset(&s, 0, sizeof(s));
  s.before = FREEZE_MS;
  steps_check(&s);
}

/* Frozen in a step */

static void test_in_step(void **state)
{
  struct steps_s s;

  memset(&s, 0, sizeof(s));
  s.inside = FREEZE_MS;
  steps_check(&s);
}

static void stop_handler(FAR struct pnut_loop_s *loop,
                         FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_loop_stop(loop, 0);
}

static void never_handler(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  fail();
}

/* A loop on the test's thread, which ends after 10 ms and leaves a timer
 * of 50 ms set
 */

static void loop_left(void)
{
  FAR struct pnut_loop_s *loop;

  assert_int_equal(pnut_loop_create(NULL, &loop), 0);
  assert_int_equal(pnut_timer_start(loop, 10, 0, stop_handler, NULL, NULL),
                   0);
  assert_int_equal(pnut_timer_start(loop, 50, 0, never_handler, NULL, NULL),
                   0);
  assert_int_equal(pnut_loop_run(loop), 0);
  pnut_loop_destroy(loop);
}

/* Asked by a byte, answers with it 300 ms later */

static FAR void *answer_thread(FAR void *arg)
{
  char c;

  if (read(g_pair[1], &c, 1) == 1)
    {
      freeze(300);
      if (write(g_pair[1], &c, 1) < 0)
        {
          perror("test_fake_clock: write");
        }
    }

  return NULL;
}

static void answer_handler(FAR struct pnut_loop_s *loop, int fd,
                           uint32_t events, FAR void *arg)
{
  pnut_loop_stop(loop, 0);
}

/* The wait of a loop with no timer is time, whatever the loop before it
 * left set
 */

static void test_timer_left(void **state)
{
  FAR struct pnut_loop_s *loop;
  pthread_t thread;
  uint64_t start;

  loop_left();

  assert_int_equal(socketpair(AF_UNIX, SOCK_STREAM, 0, g_pair), 0);
  assert_int_equal(pthread_create(&thread, NULL, answer_thread, NULL), 0);
  assert_int_equal(pnut_loop_create(NULL, &loop), 0);
  assert_int_equal(pnut_loop_watch(loop, g_pair[0], EPOLLIN, answer_handler,
                                   NULL), 0);

  start = pnut_now();
  assert_int_equal(write(g_pair[0], "x", 1), 1);
  assert_int_equal(pnut_loop_run(loop), 0);
  assert_true(pnut_now() - start >= 300);

  assert_int_equal(pthread_join(thread, NULL), 0);
  pnut_loop_destroy(loop);
  close(g_pair[0]);
  close(g_pair[1]);
}

/* A signal's handler freezes the thread it is sent to, in its sleep */

static void frozen(int signo)
{
  int err = errno;

  freeze(FREEZE_MS);
  errno = err;
}

static FAR void *signal_thread(FAR void *arg)
{
  freeze(50);
  pthread_kill(*(FAR pthread_t *)arg, SIGUSR1);
  return NULL;
}

/* On a loop's thread a sleep asked for is time, waking late from it not,
 * and what the call returned is kept
 */

static void test_sleep(void **state)
{
  struct sigaction act;
  struct sigaction old;
  struct timespec ts;
  pthread_t thread;
  pthread_t self = pthread_self();
  uint64_t start;
  uint64_t took;
  int err;
  int ret;

  loop_left();

  start = pnut_now();
  usleep(300000);
  assert_true(pnut_now() - start >= 300);

  memset(&act, 0, sizeof(act));
  act.sa_handler = frozen;
  assert_int_equal(sigaction(SIGUSR1, &act, &old), 0);

  ts.tv_sec  = 0;
  ts.tv_nsec = 100000000;
  start = pnut_now();
  assert_int_equal(pthread_create(&thread, NULL, signal_thread, &self), 0);
  ret = nanosleep(&ts, NULL);
  err = errno;
  took = pnut_now() - start;

  assert_int_equal(pthread_join(thread, NULL), 0);
  assert_int_equal(sigaction(SIGUSR1, &old, NULL), 0);
  assert_true(ret == 0 || err == EINTR);
  assert_true(took >= 100);
  assert_true(took < FREEZE_MS / 2);
}

/* A deadline of the tests' clock lasts as long after a pause as before */

static void test_deadline(void **state)
{
  struct timespec ts;
  uint64_t start;

  loop_left();
  freeze(FREEZE_MS / 2);

  start = pnut_now();
  clock_gettime(CLOCK_MONOTONIC, &ts);
  ts.tv_nsec += 200000000;
  if (ts.tv_nsec >= 1000000000)
    {
      ts.tv_sec++;
      ts.tv_nsec -= 1000000000;
    }

  assert_int_equal(clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts,
                                   NULL), 0);
  assert_true(pnut_now() - start >= 200);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_first_loop),
    cmocka_unit_test(test_in_step),
    cmocka_unit_test(test_timer_left),
    cmocka_unit_test(test_sleep),
    cmocka_unit_test(test_deadline),
  };

  return cmocka_run_group_tests_name("fake_clock", tests, NULL, NULL);
}
