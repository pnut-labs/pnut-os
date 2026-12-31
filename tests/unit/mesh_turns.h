/****************************************************************************
 * pnut-os/tests/unit/mesh_turns.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A loop on a thread of its own that runs only while the test waits for it:
 * a timer stops it every few ms, and the test looks at everything then, and
 * calls what is called on the loop.  So a test reads from top to bottom.
 *
 * Each thread waits for the other in poll(), which the tests' clock
 * (fake_clock.c) knows for waiting: in a semaphore, both would take a slow
 * moment of the computer out of the time, and it would stand still.
 */

#ifndef __PNUT_OS_TESTS_MESH_TURNS_H
#define __PNUT_OS_TESTS_MESH_TURNS_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <dirent.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/timer.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define TURNS_MS        2         /* The loop runs so long between looks */

/* A wait that takes longer has failed, in ms */

#ifndef TURNS_PATIENCE
#  define TURNS_PATIENCE  15000
#endif

/* Wait until something is so, the loop running meanwhile; said is what to
 * show where it never is
 */

#define TURNS_UNTIL(t, so, said) \
  do \
    { \
      uint64_t until_ = turns_now() + TURNS_PATIENCE; \
      while (!(so)) \
        { \
          if (turns_now() > until_) \
            { \
              fail_msg("line %d: never %s; said \"%s\"", __LINE__, #so, \
                       said); \
            } \
          turns_go(t); \
        } \
    } \
  while (0)

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct turns_s
{
  FAR struct pnut_loop_s *loop;
  pthread_t thread;
  int go[2];                      /* Pipes: the loop may run; it stopped */
  int stopped[2];
  bool ending;
};

/****************************************************************************
 * Inline Functions
 ****************************************************************************/

static inline uint64_t turns_now(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static inline void turns_wake(int fd)
{
  while (write(fd, "", 1) < 0 && errno == EINTR)
    {
    }
}

static inline void turns_wait(int fd)
{
  struct pollfd pfd;
  char c;

  pfd.fd     = fd;
  pfd.events = POLLIN;
  while (poll(&pfd, 1, -1) < 0 && errno == EINTR)
    {
    }

  while (read(fd, &c, 1) < 0 && errno == EINTR)
    {
    }
}

/* The loop let run for a moment; for a time */

static inline void turns_go(FAR struct turns_s *t)
{
  turns_wake(t->go[1]);
  turns_wait(t->stopped[0]);
}

static inline void turns_pass(FAR struct turns_s *t, uint32_t ms)
{
  uint64_t end = turns_now() + ms;

  while (turns_now() < end)
    {
      turns_go(t);
    }
}

static inline void turns_tick(FAR struct pnut_loop_s *loop,
                              FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct turns_s *t = arg;

  if (!t->ending)
    {
      turns_wake(t->stopped[1]);
      turns_wait(t->go[0]);
    }
}

static inline FAR void *turns_run(FAR void *arg)
{
  FAR struct turns_s *t = arg;

  pnut_loop_run(t->loop);
  return NULL;
}

/* A loop with its sockets in a folder, stopped; and its end */

static inline void turns_open(FAR struct turns_s *t, FAR const char *dir)
{
  struct pnut_loop_config_s config;

  memset(t, 0, sizeof(*t));
  assert_int_equal(pipe(t->go), 0);
  assert_int_equal(pipe(t->stopped), 0);
  pnut_loop_defaults(&config);
  config.rundir = dir;
  config.fds    = 64;
  config.timers = 64;
  assert_int_equal(pnut_loop_create(&config, &t->loop), 0);
  assert_int_equal(pnut_timer_start(t->loop, TURNS_MS, TURNS_MS, turns_tick,
                                    t, NULL), 0);
  assert_int_equal(pthread_create(&t->thread, NULL, turns_run, t), 0);
  turns_wait(t->stopped[0]);
}

static inline void turns_close(FAR struct turns_s *t)
{
  int i;

  t->ending = true;
  pnut_loop_stop(t->loop, 0);
  turns_wake(t->go[1]);
  pthread_join(t->thread, NULL);
  pnut_loop_destroy(t->loop);
  for (i = 0; i < 2; i++)
    {
      close(t->go[i]);
      close(t->stopped[i]);
    }
}

/* A folder and all in it, gone */

static inline void turns_clean(FAR const char *path)
{
  char below[600];
  struct dirent *de;
  DIR *d = opendir(path);

  while (d != NULL && (de = readdir(d)) != NULL)
    {
      if (strcmp(de->d_name, ".") != 0 && strcmp(de->d_name, "..") != 0 &&
          snprintf(below, sizeof(below), "%s/%s", path,
                   de->d_name) < (int)sizeof(below) && unlink(below) < 0)
        {
          turns_clean(below);
        }
    }

  if (d != NULL)
    {
      closedir(d);
    }

  rmdir(path);
}

#endif /* __PNUT_OS_TESTS_MESH_TURNS_H */
