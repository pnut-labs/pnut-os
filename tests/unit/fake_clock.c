/****************************************************************************
 * pnut-os/tests/unit/fake_clock.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The tests' monotonic clock: the computer's, less the time the test was
 * not let run.
 *
 * A test drives the code through steps at set times, each a timer of the
 * loop, and its fakes answer over sockets served by the same loop.  When a
 * busy computer stops running the test for a while, every step and timer
 * that fell due meanwhile runs back to back on waking, ahead of the
 * answers each one waits for, and a test right on an idle computer fails.
 * With this clock such a pause takes none of the test's time: the steps,
 * the timers and the deadlines of the code under test keep the order an
 * idle computer gives them.  Without a pause it is the computer's clock.
 *
 * The Makefile's tests link it (but test_uc8253, which runs no loop), with
 * the linker's --wrap of the calls below (CLOCK_LIBS); the simulator's
 * keep NuttX's clock.  CLOCK_MONOTONIC, as every reader sees it
 * (pnut_now(), the system UI's and LVGL's tick), is the computer's less
 * the pauses found:
 *
 * - on a loop's thread (one that has set a loop's timer, or waited in
 *   epoll_wait()), more than FAKE_PAUSE_NS between two readings of the
 *   clock is a pause: no handler of the tests' works that long without
 *   reading it;
 * - waking from epoll_wait() more than FAKE_PAUSE_NS after the loop's
 *   timer was due, or after the wait's own timeout, is a pause from then;
 * - a sleep the code asks for (poll(), select(), nanosleep() and the like)
 *   is time, not a pause; but waking from it on a loop's thread more than
 *   FAKE_PAUSE_NS after its end is a pause from then.
 *
 * Each pause found is printed, so that a test's output still shows it.
 * Work done on a loop's thread without reading the clock (a step writing
 * large files) counts as one too: the steps after it keep their spacing,
 * but the loop, which reads this clock, does not warn that the handler ran
 * past its budget.  The line printed stands for that warning: on an idle
 * computer it means a handler that slow, or a test's setup.
 *
 * The kernel keeps the computer's clock: a deadline on the monotonic clock
 * handed to it (pthread_cond_timedwait(), clock_nanosleep()) is moved by
 * the pauses, so that it waits as long as the code asked.  A timer
 * descriptor's (TFD_TIMER_ABSTIME) is not, since its clock is not known
 * here; nothing sets one.
 *
 * Only a loop's thread finds a pause.  Another thread that reads the clock
 * after the pause and before the loop's thread found it has been given a
 * time ahead of the tests'; its clock then stands still until the tests'
 * catches up, as long as the pause at most, and its sleeps on a condition
 * variable last that much longer.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

/* ppoll(), pselect() */

#ifndef _GNU_SOURCE
#  define _GNU_SOURCE
#endif

#include <errno.h>
#include <inttypes.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include <sys/epoll.h>
#include <sys/select.h>
#include <sys/timerfd.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Longer than any handler of the tests works without reading the clock (one
 * that reads it as it works never makes a gap).  A shorter pause is not
 * taken out: it is time, as on the computer's clock.
 */

#define FAKE_PAUSE_NS   (100ull * 1000000)

#define FAKE_NS         1000000000ull
#define FAKE_CONDS      32            /* Condition variables on the clock */

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The calls themselves, which the linker names __real_ */

int __real_clock_gettime(clockid_t id, FAR struct timespec *ts);
int __real_epoll_wait(int epfd, FAR struct epoll_event *events, int max,
                      int timeout);
int __real_timerfd_settime(int fd, int flags,
                           FAR const struct itimerspec *value,
                           FAR struct itimerspec *old);
int __real_poll(FAR struct pollfd *fds, nfds_t n, int timeout);
int __real_ppoll(FAR struct pollfd *fds, nfds_t n,
                 FAR const struct timespec *timeout,
                 FAR const sigset_t *mask);
int __real_select(int n, FAR fd_set *r, FAR fd_set *w, FAR fd_set *e,
                  FAR struct timeval *timeout);
int __real_pselect(int n, FAR fd_set *r, FAR fd_set *w, FAR fd_set *e,
                   FAR const struct timespec *timeout,
                   FAR const sigset_t *mask);
int __real_nanosleep(FAR const struct timespec *req,
                     FAR struct timespec *rem);
int __real_clock_nanosleep(clockid_t id, int flags,
                           FAR const struct timespec *req,
                           FAR struct timespec *rem);
int __real_usleep(useconds_t us);
unsigned int __real_sleep(unsigned int s);
int __real_pthread_cond_init(FAR pthread_cond_t *cond,
                             FAR const pthread_condattr_t *attr);
int __real_pthread_cond_destroy(FAR pthread_cond_t *cond);
int __real_pthread_cond_timedwait(FAR pthread_cond_t *cond,
                                  FAR pthread_mutex_t *mutex,
                                  FAR const struct timespec *abstime);

/****************************************************************************
 * Private Data
 ****************************************************************************/

static uint64_t g_paused;                /* ns of pauses found */

/* The condition variables on the monotonic clock */

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static FAR pthread_cond_t *g_conds[FAKE_CONDS];

/* Each thread's: whether it is a loop's, the computer's time of its last
 * reading (or of its last wake, a sleep), its loop's timer descriptor (-1:
 * none), and the latest time it was given
 */

static __thread bool t_loop;
static __thread uint64_t t_read;
static __thread int t_timer = -1;
static __thread uint64_t t_given;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint64_t fake_ns(FAR const struct timespec *ts)
{
  return (uint64_t)ts->tv_sec * FAKE_NS + (uint64_t)ts->tv_nsec;
}

/* The computer's monotonic clock, ns */

static uint64_t fake_real(void)
{
  struct timespec ts;

  __real_clock_gettime(CLOCK_MONOTONIC, &ts);
  return fake_ns(&ts);
}

/* A pause found, taken out of the tests' time and printed.  The callers'
 * errno is kept: the loop reads epoll_wait()'s after it.
 */

static void fake_pause(uint64_t ns)
{
  int err = errno;

  __atomic_add_fetch(&g_paused, ns, __ATOMIC_SEQ_CST);
  printf("fake clock: %" PRIu64 " ms not counted: the test was not run, or "
         "a handler worked that long without reading the clock (the loop's "
         "budget warning is then not printed)\n", ns / 1000000);
  fflush(stdout);
  errno = err;
}

/* A gap since this loop's thread last read the clock, at real: a pause
 * when longer than any handler works
 */

static void fake_gap(uint64_t real)
{
  if (t_loop && t_read != 0 && real > t_read &&
      real - t_read > FAKE_PAUSE_NS)
    {
      fake_pause(real - t_read);
    }
}

/* The tests' time at the computer's real, never before a time this
 * thread was given: another thread that read the clock across a pause,
 * before a loop's thread found it, waits for the tests' time to catch up.
 * Per thread, so that a loop's own time is never pulled forward by it.
 */

static uint64_t fake_time(uint64_t real)
{
  uint64_t t = real - __atomic_load_n(&g_paused, __ATOMIC_SEQ_CST);

  if (t < t_given)
    {
      return t_given;
    }

  t_given = t;
  return t;
}

/* A deadline of the tests' time on the computer's clock, which the kernel
 * keeps: moved by the pauses; returned in ns too
 */

static uint64_t fake_moved(FAR const struct timespec *at,
                           FAR struct timespec *moved)
{
  uint64_t t = fake_ns(at) + __atomic_load_n(&g_paused, __ATOMIC_SEQ_CST);

  moved->tv_sec  = t / FAKE_NS;
  moved->tv_nsec = t % FAKE_NS;
  return t;
}

/* Woken at real from a wait that was to end by due (0: no end known): a
 * pause from then when later than FAKE_PAUSE_NS
 */

static void fake_late(uint64_t due, uint64_t real)
{
  if (t_loop && due != 0 && real > due && real - due > FAKE_PAUSE_NS)
    {
      fake_pause(real - due);
    }

  t_read = real;
}

/* Around a sleep asked for: a gap before it is checked, and the sleep
 * itself is time, until due (0: no end known)
 */

static uint64_t fake_sleeping(void)
{
  uint64_t real = fake_real();

  fake_gap(real);
  t_read = real;
  return real;
}

static void fake_woken(uint64_t due)
{
  fake_late(due, fake_real());
}

/* When this thread's loop's timer is due, on the computer's clock, a wait
 * beginning at enter; 0 when none is set.  The kernel is asked, not what
 * was set remembered: the loop that set it may be gone, its timer still
 * running then, and its descriptor closed or another loop's now.
 */

static uint64_t fake_due(uint64_t enter)
{
  struct itimerspec left;
  struct pollfd pfd;
  uint64_t ns;

  if (t_timer < 0)
    {
      return 0;
    }

  if (timerfd_gettime(t_timer, &left) < 0)
    {
      t_timer = -1;
      return 0;
    }

  ns = fake_ns(&left.it_value);
  if (ns != 0)
    {
      return enter + ns;
    }

  /* None left: not set, or expired and not read yet, which ends the wait
   * at once
   */

  pfd.fd      = t_timer;
  pfd.events  = POLLIN;
  pfd.revents = 0;
  return __real_poll(&pfd, 1, 0) > 0 ? enter : 0;
}

/* The slot of a condition variable on the monotonic clock, or -1; the
 * lock held
 */

static int fake_cond_slot(FAR pthread_cond_t *cond)
{
  int i;

  for (i = 0; i < FAKE_CONDS; i++)
    {
      if (g_conds[i] == cond)
        {
          return i;
        }
    }

  return -1;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int __wrap_clock_gettime(clockid_t id, FAR struct timespec *ts)
{
  uint64_t real;
  uint64_t t;

  if (id != CLOCK_MONOTONIC)
    {
      return __real_clock_gettime(id, ts);
    }

  /* Noted on every thread: one that starts its timers is a loop's from
   * the first of them, before the loop first waits
   */

  real = fake_real();
  fake_gap(real);
  t_read = real;

  t = fake_time(real);
  ts->tv_sec  = t / FAKE_NS;
  ts->tv_nsec = t % FAKE_NS;
  return 0;
}

/* A loop's wait.  A wait of 0 only looks at what is ready (fake_app.h's
 * steps): no loop sleeps in it.
 */

int __wrap_epoll_wait(int epfd, FAR struct epoll_event *events, int max,
                      int timeout)
{
  uint64_t enter;
  uint64_t due;
  int ret;

  if (timeout == 0)
    {
      return __real_epoll_wait(epfd, events, max, timeout);
    }

  t_loop = true;
  enter = fake_real();
  fake_gap(enter);

  /* Due at the loop's timer or at the wait's own timeout, the sooner */

  due = fake_due(enter);
  if (timeout > 0 &&
      (due == 0 || enter + (uint64_t)timeout * 1000000 < due))
    {
      due = enter + (uint64_t)timeout * 1000000;
    }

  ret = __real_epoll_wait(epfd, events, max, timeout);
  fake_late(due, fake_real());
  return ret;
}

/* The loop's timer set: its thread is a loop's, and its wait asks the
 * descriptor when it is due.  A loop sets its own for one time; one that
 * repeats is somebody else's (the simulated radio's, sim_radio.c).
 */

int __wrap_timerfd_settime(int fd, int flags,
                           FAR const struct itimerspec *value,
                           FAR struct itimerspec *old)
{
  if (fake_ns(&value->it_interval) == 0)
    {
      t_loop  = true;
      t_timer = fd;
    }

  return __real_timerfd_settime(fd, flags, value, old);
}

/* The sleeps asked for */

int __wrap_poll(FAR struct pollfd *fds, nfds_t n, int timeout)
{
  uint64_t due = fake_sleeping();
  int ret;

  due = timeout < 0 ? 0 : due + (uint64_t)timeout * 1000000;
  ret = __real_poll(fds, n, timeout);
  fake_woken(due);
  return ret;
}

int __wrap_ppoll(FAR struct pollfd *fds, nfds_t n,
                 FAR const struct timespec *timeout,
                 FAR const sigset_t *mask)
{
  uint64_t due = fake_sleeping();
  int ret;

  due = timeout == NULL ? 0 : due + fake_ns(timeout);
  ret = __real_ppoll(fds, n, timeout, mask);
  fake_woken(due);
  return ret;
}

int __wrap_select(int n, FAR fd_set *r, FAR fd_set *w, FAR fd_set *e,
                  FAR struct timeval *timeout)
{
  uint64_t due = fake_sleeping();
  int ret;

  due = timeout == NULL ? 0 :
        due + (uint64_t)timeout->tv_sec * FAKE_NS +
        (uint64_t)timeout->tv_usec * 1000;
  ret = __real_select(n, r, w, e, timeout);
  fake_woken(due);
  return ret;
}

int __wrap_pselect(int n, FAR fd_set *r, FAR fd_set *w, FAR fd_set *e,
                   FAR const struct timespec *timeout,
                   FAR const sigset_t *mask)
{
  uint64_t due = fake_sleeping();
  int ret;

  due = timeout == NULL ? 0 : due + fake_ns(timeout);
  ret = __real_pselect(n, r, w, e, timeout, mask);
  fake_woken(due);
  return ret;
}

int __wrap_nanosleep(FAR const struct timespec *req,
                     FAR struct timespec *rem)
{
  uint64_t due = fake_sleeping();
  int ret;

  due += fake_ns(req);
  ret = __real_nanosleep(req, rem);
  fake_woken(due);
  return ret;
}

int __wrap_clock_nanosleep(clockid_t id, int flags,
                           FAR const struct timespec *req,
                           FAR struct timespec *rem)
{
  uint64_t due = fake_sleeping();
  struct timespec moved;
  int ret;

  if ((flags & TIMER_ABSTIME) == 0)
    {
      due += fake_ns(req);
    }
  else if (id == CLOCK_MONOTONIC)
    {
      /* A deadline taken from the tests' clock, on the computer's; one
       * gone by ends the sleep at once, not before it began
       */

      uint64_t end = fake_moved(req, &moved);

      due = end > due ? end : due;
      req = &moved;
    }
  else
    {
      due = 0;
    }

  ret = __real_clock_nanosleep(id, flags, req, rem);
  fake_woken(due);
  return ret;
}

int __wrap_usleep(useconds_t us)
{
  uint64_t due = fake_sleeping();
  int ret;

  due += (uint64_t)us * 1000;
  ret = __real_usleep(us);
  fake_woken(due);
  return ret;
}

unsigned int __wrap_sleep(unsigned int s)
{
  uint64_t due = fake_sleeping();
  unsigned int ret;

  due += (uint64_t)s * FAKE_NS;
  ret = __real_sleep(s);
  fake_woken(due);
  return ret;
}

/* Condition variables: those on the monotonic clock are noted, and their
 * deadlines, taken from the tests' clock, moved by the pauses for the
 * kernel, which keeps the computer's.  A test that fails may leave without
 * destroying its own (cmocka's longjmp()), whose slot then stays taken: a
 * test program that failed already, so more than FAKE_CONDS of them only
 * print the line below.
 */

int __wrap_pthread_cond_init(FAR pthread_cond_t *cond,
                             FAR const pthread_condattr_t *attr)
{
  clockid_t id = CLOCK_REALTIME;
  int ret;
  int i;

  ret = __real_pthread_cond_init(cond, attr);
  if (attr != NULL)
    {
      pthread_condattr_getclock(attr, &id);
    }

  pthread_mutex_lock(&g_lock);
  i = fake_cond_slot(cond);
  if (i >= 0)
    {
      g_conds[i] = NULL;
    }

  if (ret == 0 && id == CLOCK_MONOTONIC)
    {
      i = fake_cond_slot(NULL);
      if (i >= 0)
        {
          g_conds[i] = cond;
        }
      else
        {
          printf("fake clock: more than %d condition variables on the "
                 "monotonic clock; their deadlines not moved\n",
                 FAKE_CONDS);
        }
    }

  pthread_mutex_unlock(&g_lock);
  return ret;
}

int __wrap_pthread_cond_destroy(FAR pthread_cond_t *cond)
{
  int i;

  pthread_mutex_lock(&g_lock);
  i = fake_cond_slot(cond);
  if (i >= 0)
    {
      g_conds[i] = NULL;
    }

  pthread_mutex_unlock(&g_lock);
  return __real_pthread_cond_destroy(cond);
}

int __wrap_pthread_cond_timedwait(FAR pthread_cond_t *cond,
                                  FAR pthread_mutex_t *mutex,
                                  FAR const struct timespec *abstime)
{
  struct timespec moved;
  bool mono;

  pthread_mutex_lock(&g_lock);
  mono = fake_cond_slot(cond) >= 0;
  pthread_mutex_unlock(&g_lock);

  if (!mono)
    {
      return __real_pthread_cond_timedwait(cond, mutex, abstime);
    }

  fake_moved(abstime, &moved);
  return __real_pthread_cond_timedwait(cond, mutex, &moved);
}
