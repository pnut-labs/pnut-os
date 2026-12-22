/****************************************************************************
 * pnut-os/tests/unit/test_background.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Background jobs (pnut/worker.h): the priority they run at, hurried or
 * not, and a program's stop.  In the simulator the priorities are NuttX's.
 * On the computer threads have none that a program may raise, so the test
 * keeps them itself: the library's two calls come here (the linker's
 * --wrap, in the Makefile), which also puts a hurry between two of the
 * worker's steps.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/timer.h>
#include <pnut/worker.h>

#include "pnut_internal.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define LOW     CONFIG_PNUT_LIB_BACKGROUND_PRIORITY
#define NORMAL  100               /* Every program's, and its workers' */
#define GIVEUP  2000              /* A job never told ends, in ms */
#define THREADS 8

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A job that works until it is told to stop */

struct work_s
{
  atomic_bool cancel;
  bool hurry;                     /* Told, it also waits to be hurried */
  bool stops;                     /* Its done handler stops the loop */
  sem_t started;
  pthread_t thread;
  int first;                      /* Its priority as it starts */
  int last;                       /* And as it ends */
  int done;                       /* The worker's, seen by its done */
  bool gaveup;
  atomic_bool ended;
};

/* A program: a module that tells its job to stop, and may save */

struct program_s
{
  struct pnut_module_s module;
  struct work_s work;
  bool saved;                     /* Its save has run */
  bool told;                      /* Its stop handler was called */
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

#ifndef __NuttX__
/* The threads' priorities, as the test keeps them */

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_threads[THREADS];
static int g_priorities[THREADS];
static int g_nthreads;
static int g_created = NORMAL;    /* What a thread is made with */

static FAR struct pnut_loop_s *g_loop;
static bool g_race;               /* Hurry as the worker lowers itself */
static bool g_held;               /* The queues' lock held at a change */
static uint32_t g_hurries;        /* The loop's, as a hurry raises */
#endif

/****************************************************************************
 * Private Functions
 ****************************************************************************/

#ifndef __NuttX__
/* A thread's entry, under g_lock */

static FAR int *priority_slot(pthread_t thread)
{
  int i;

  for (i = 0; i < g_nthreads; i++)
    {
      if (pthread_equal(g_threads[i], thread))
        {
          return &g_priorities[i];
        }
    }

  if (g_nthreads == THREADS)
    {
      abort();
    }

  g_threads[g_nthreads] = thread;
  g_priorities[g_nthreads] = g_created;
  return &g_priorities[g_nthreads++];
}

int __wrap_pthread_getschedparam(pthread_t thread, FAR int *policy,
                                 FAR struct sched_param *param)
{
  pthread_mutex_lock(&g_lock);
  *policy = SCHED_RR;
  param->sched_priority = *priority_slot(thread);
  pthread_mutex_unlock(&g_lock);
  return 0;
}

int __wrap_pthread_setschedprio(pthread_t thread, int priority)
{
  bool self = pthread_equal(thread, pthread_self());
  bool lowers;

  pthread_mutex_lock(&g_lock);
  lowers = priority < *priority_slot(thread);
  pthread_mutex_unlock(&g_lock);

  if (self && g_loop != NULL)
    {
      /* The worker's own changes: made without the queues' lock, which the
       * loop does not take meanwhile in the tests that look
       */

      if (pthread_mutex_trylock(&g_loop->lock) == 0)
        {
          pthread_mutex_unlock(&g_loop->lock);
        }
      else
        {
          g_held = true;
        }

      if (lowers && g_race)
        {
          g_race = false;
          pnut_job_hurry(g_loop);
        }

      /* A result handed back before this is seen by its done handler */

      if (!lowers)
        {
          usleep(20 * 1000);
        }
    }
  else if (g_loop != NULL)
    {
      g_hurries = g_loop->hurries;
    }

  pthread_mutex_lock(&g_lock);
  *priority_slot(thread) = priority;
  pthread_mutex_unlock(&g_lock);
  return 0;
}
#endif

static int priority_of(pthread_t thread)
{
  struct sched_param param;
  int policy;

  return pthread_getschedparam(thread, &policy, &param) == 0 ?
         param.sched_priority : -1;
}

static int setup(FAR void **state)
{
#ifndef __NuttX__
  g_nthreads = 0;
  g_created = NORMAL;
  g_loop = NULL;
  g_race = false;
  g_held = false;
  g_hurries = 0;
#endif
  return 0;
}

static void loop_create(FAR struct pnut_loop_config_s *config,
                        FAR struct pnut_loop_s **loopp)
{
  assert_int_equal(pnut_loop_create(config, loopp), 0);
#ifndef __NuttX__
  g_loop = *loopp;
#endif
}

static void work_init(FAR struct work_s *work)
{
  memset(work, 0, sizeof(*work));
  sem_init(&work->started, 0, 0);
}

static void work_run(FAR void *arg)
{
  FAR struct work_s *work = arg;
  uint64_t end = pnut_now() + GIVEUP;

  work->thread = pthread_self();
  work->first = priority_of(work->thread);
  sem_post(&work->started);

  while (!atomic_load(&work->cancel) ||
         (work->hurry && priority_of(work->thread) != NORMAL))
    {
      if (pnut_now() > end)
        {
          work->gaveup = true;
          break;
        }
    }

  work->last = priority_of(work->thread);
  atomic_store(&work->ended, true);
}

static void work_done(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct work_s *work = arg;

  work->done = priority_of(work->thread);
  if (work->stops)
    {
      pnut_loop_stop(loop, 0);
    }
}

/* It runs below the programs, which wake on time meanwhile; the worker is
 * back at their priority when its result comes, and for the next job
 */

static void test_background_below_programs(void **state)
{
  FAR struct pnut_loop_s *loop;
  struct work_s work;
  struct work_s next;
  int i;

  work_init(&work);
  work_init(&next);
  next.stops = true;
  atomic_store(&next.cancel, true);

  loop_create(NULL, &loop);
  assert_int_equal(pnut_job_submit_background(loop, work_run, work_done,
                                              &work), 0);
  sem_wait(&work.started);
  assert_int_equal(work.first, LOW);

  /* In the simulator, a thread at one priority runs until it waits: at
   * this one's, the job would not let it wake until it gave up
   */

  for (i = 0; i < 5; i++)
    {
      usleep(10 * 1000);
      assert_false(atomic_load(&work.ended));
    }

  assert_int_equal(pnut_job_submit(loop, work_run, work_done, &next), 0);
  atomic_store(&work.cancel, true);
  assert_int_equal(pnut_loop_run(loop), 0);

  assert_false(work.gaveup);
  assert_int_equal(work.last, LOW);
  assert_int_equal(work.done, NORMAL);
  assert_int_equal(next.first, NORMAL);
  assert_int_equal(next.last, NORMAL);
#ifndef __NuttX__
  assert_false(g_held);
#endif

  pnut_loop_destroy(loop);
}

/* Hurried as it runs, it goes on at the normal priority; one submitted
 * after that runs in the background again
 */

static void test_background_hurried(void **state)
{
  FAR struct pnut_loop_s *loop;
  struct work_s work;
  struct work_s next;

  work_init(&work);
  work_init(&next);
  next.stops = true;
  atomic_store(&next.cancel, true);

  loop_create(NULL, &loop);
  assert_int_equal(pnut_job_submit_background(loop, work_run, work_done,
                                              &work), 0);
  sem_wait(&work.started);
  assert_int_equal(priority_of(work.thread), LOW);

  pnut_job_hurry(loop);
  assert_int_equal(priority_of(work.thread), NORMAL);
#ifndef __NuttX__
  /* Counted before it raised: a worker lowering itself meanwhile sees it */

  assert_int_equal(g_hurries, 1);
#endif
  assert_int_equal(pnut_job_submit_background(loop, work_run, work_done,
                                              &next), 0);
  atomic_store(&work.cancel, true);
  assert_int_equal(pnut_loop_run(loop), 0);

  assert_false(work.gaveup);
  assert_int_equal(work.last, NORMAL);
  assert_int_equal(next.first, LOW);
  assert_int_equal(next.done, NORMAL);
  pnut_loop_destroy(loop);
}

/* Hurried in the queue, behind another job, it runs at the normal
 * priority from its start; one queued after the hurry does not
 */

static void test_background_hurried_queued(void **state)
{
  FAR struct pnut_loop_s *loop;
  struct work_s ahead;
  struct work_s work;
  struct work_s next;

  work_init(&ahead);
  work_init(&work);
  work_init(&next);
  next.stops = true;
  atomic_store(&work.cancel, true);
  atomic_store(&next.cancel, true);

  loop_create(NULL, &loop);
  assert_int_equal(pnut_job_submit_background(loop, work_run, work_done,
                                              &ahead), 0);
  sem_wait(&ahead.started);
  assert_int_equal(pnut_job_submit_background(loop, work_run, work_done,
                                              &work), 0);
  pnut_job_hurry(loop);
  assert_int_equal(pnut_job_submit_background(loop, work_run, work_done,
                                              &next), 0);
  atomic_store(&ahead.cancel, true);
  assert_int_equal(pnut_loop_run(loop), 0);

  assert_int_equal(work.first, NORMAL);
  assert_int_equal(next.first, LOW);
  pnut_loop_destroy(loop);
}

#ifndef __NuttX__
/* Hurried just as the worker goes below the programs: the raise comes
 * first, and is not lost
 */

static void test_background_hurried_as_it_starts(void **state)
{
  FAR struct pnut_loop_s *loop;
  struct work_s work;

  work_init(&work);
  work.stops = true;
  atomic_store(&work.cancel, true);

  loop_create(NULL, &loop);
  g_race = true;
  assert_int_equal(pnut_job_submit_background(loop, work_run, work_done,
                                              &work), 0);
  assert_int_equal(pnut_loop_run(loop), 0);
  assert_false(g_race);
  assert_int_equal(work.first, NORMAL);
  pnut_loop_destroy(loop);
}

/* Workers at a priority under the background's stay there: such a job
 * never runs above its program's others
 */

static void test_background_never_raises(void **state)
{
  FAR struct pnut_loop_s *loop;
  struct work_s work;

  work_init(&work);
  work.stops = true;
  atomic_store(&work.cancel, true);

  g_created = LOW - 1;
  loop_create(NULL, &loop);
  assert_int_equal(pnut_job_submit_background(loop, work_run, work_done,
                                              &work), 0);
  assert_int_equal(pnut_loop_run(loop), 0);
  assert_int_equal(work.first, LOW - 1);
  assert_int_equal(work.done, LOW - 1);
  pnut_loop_destroy(loop);
}
#endif

/* What it refuses is what pnut_job_submit() does */

static void test_background_refused(void **state)
{
  struct pnut_loop_config_s config;
  FAR struct pnut_loop_s *loop;
  struct work_s work;
  struct work_s more;

  pnut_loop_defaults(&config);
  config.workers = 0;
  loop_create(&config, &loop);
  assert_int_equal(pnut_job_submit_background(loop, work_run, NULL, &work),
                   -ENOSYS);
  pnut_job_hurry(loop);
  pnut_loop_destroy(loop);

  work_init(&work);
  work_init(&more);
  config.workers = 1;
  config.jobs = 1;
  loop_create(&config, &loop);
  assert_int_equal(pnut_job_submit_background(loop, NULL, NULL, &work),
                   -EINVAL);
  assert_int_equal(pnut_job_submit_background(loop, work_run, NULL, &work),
                   0);
  assert_int_equal(pnut_job_submit_background(loop, work_run, NULL, &more),
                   -EBUSY);

  /* A loop destroyed with no module to stop hurries the job as well */

  sem_wait(&work.started);
  work.hurry = true;
  atomic_store(&work.cancel, true);
  pnut_loop_destroy(loop);
  assert_true(atomic_load(&work.ended));
  assert_false(work.gaveup);
}

static void send_sigterm(FAR struct pnut_loop_s *loop,
                         FAR struct pnut_timer_s *timer, FAR void *arg)
{
  kill(getpid(), SIGTERM);
}

static int program_start(FAR struct pnut_module_s *module,
                         FAR struct pnut_loop_s *loop)
{
  FAR struct program_s *program = (FAR struct program_s *)module;

  pnut_module_ready(module);
  assert_int_equal(pnut_job_submit_background(loop, work_run, NULL,
                                              &program->work), 0);
  return pnut_timer_start(loop, 50, 0, send_sigterm, NULL, NULL);
}

static void program_stop(FAR struct pnut_module_s *module,
                         FAR struct pnut_loop_s *loop)
{
  FAR struct program_s *program = (FAR struct program_s *)module;

  program->told = true;
  atomic_store(&program->work.cancel, true);
}

static void save_run(FAR void *arg)
{
  FAR struct program_s *program = arg;

  program->saved = true;
}

static void save_done(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct program_s *program = arg;

  pnut_module_finished(&program->module);
}

static int program_finish(FAR struct pnut_module_s *module,
                          FAR struct pnut_loop_s *loop)
{
  FAR struct program_s *program = (FAR struct program_s *)module;

  atomic_store(&program->work.cancel, true);
  assert_int_equal(pnut_job_submit(loop, save_run, save_done, program), 0);
  return -EINPROGRESS;
}

static void program_init(FAR struct program_s *program)
{
  memset(program, 0, sizeof(*program));
  work_init(&program->work);
  program->work.hurry = true;     /* Told, it needs the hurry too */
  program->module.name  = "program";
  program->module.start = program_start;
  program->module.stop  = program_stop;
}

/* SIGTERM: the job is told by the module's stop handler, hurried, and only
 * then waited for, so the program is gone well before the 3 s it has
 */

static void test_background_stop(void **state)
{
  FAR struct pnut_loop_s *loop;
  struct program_s program;
  uint64_t start = pnut_now();

  program_init(&program);
  loop_create(NULL, &loop);
  assert_int_equal(pnut_module_add(loop, &program.module), 0);
  assert_int_equal(pnut_loop_run(loop), 0);
  assert_true(program.told);
  assert_int_equal(program.work.first, LOW);

  pnut_loop_destroy(loop);
  assert_true(atomic_load(&program.work.ended));
  assert_false(program.work.gaveup);
  assert_int_equal(program.work.last, NORMAL);
  assert_true(pnut_now() - start < GIVEUP);
}

/* A module that saves as it finishes: the save waits behind the job, told
 * and hurried, and runs within the finish time
 */

static void test_background_finish(void **state)
{
  struct pnut_loop_config_s config;
  FAR struct pnut_loop_s *loop;
  struct program_s program;

  program_init(&program);
  program.module.finish = program_finish;

  pnut_loop_defaults(&config);
  config.finish = GIVEUP / 2;
  loop_create(&config, &loop);
  assert_int_equal(pnut_module_add(loop, &program.module), 0);
  assert_int_equal(pnut_loop_run(loop), 0);
  assert_true(program.saved);
  assert_false(program.work.gaveup);
  assert_int_equal(program.work.last, NORMAL);
  pnut_loop_destroy(loop);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup(test_background_below_programs, setup),
    cmocka_unit_test_setup(test_background_hurried, setup),
    cmocka_unit_test_setup(test_background_hurried_queued, setup),
#ifndef __NuttX__
    cmocka_unit_test_setup(test_background_hurried_as_it_starts, setup),
    cmocka_unit_test_setup(test_background_never_raises, setup),
#endif
    cmocka_unit_test_setup(test_background_refused, setup),
    cmocka_unit_test_setup(test_background_stop, setup),
    cmocka_unit_test_setup(test_background_finish, setup),
  };

  return cmocka_run_group_tests_name("background", tests, NULL, NULL);
}
