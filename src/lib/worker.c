/****************************************************************************
 * pnut-os/src/lib/worker.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/eventfd.h>

#include "pnut_internal.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The programs run at NuttX's default priority, and so do the workers */

#if defined(__NuttX__) && \
    (CONFIG_PNUT_LIB_BACKGROUND_PRIORITY <= SCHED_PRIORITY_IDLE || \
     CONFIG_PNUT_LIB_BACKGROUND_PRIORITY >= SCHED_PRIORITY_DEFAULT)
#  error "CONFIG_PNUT_LIB_BACKGROUND_PRIORITY: above idle, below programs"
#endif

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: worker_take
 *
 * Description:
 *   A job from the pool, to be filled in and queued.
 *
 ****************************************************************************/

static int worker_take(FAR struct pnut_loop_s *loop, pnut_job_run_t run,
                       FAR struct pnut_job_s **jobp)
{
  if (run == NULL)
    {
      return -EINVAL;
    }

  if (loop->nthreads == 0)
    {
      return -ENOSYS;
    }

  *jobp = pnut_pool_alloc(&loop->jobs);
  return *jobp != NULL ? OK : -EBUSY;
}

/****************************************************************************
 * Name: worker_queue
 *
 * Description:
 *   Queue a job for the workers, after those queued already.
 *
 ****************************************************************************/

static void worker_queue(FAR struct pnut_loop_s *loop,
                         FAR struct pnut_job_s *job)
{
  pthread_mutex_lock(&loop->lock);
  if (loop->pending_last != NULL)
    {
      loop->pending_last->next = job;
    }
  else
    {
      loop->pending = job;
    }

  loop->pending_last = job;
  pthread_cond_signal(&loop->cond);
  pthread_mutex_unlock(&loop->lock);
}

/****************************************************************************
 * Name: worker_hurried
 *
 * Description:
 *   Whether a background job was hurried since it was submitted.
 *
 ****************************************************************************/

static bool worker_hurried(FAR struct pnut_loop_s *loop,
                           FAR struct pnut_job_s *job)
{
  return __atomic_load_n(&loop->hurries, __ATOMIC_SEQ_CST) != job->hurries;
}

/****************************************************************************
 * Name: worker_background
 *
 * Description:
 *   Run a background job on the calling worker, below every program's
 *   priority unless it was hurried.  The queues' lock is not held while
 *   the priority is low: nothing raises a lock's holder, so the loop, in
 *   need of it, would wait for every busy program.  A priority that was
 *   not set is left in the job, for the loop to log.
 *
 ****************************************************************************/

static void worker_background(FAR struct pnut_loop_s *loop,
                              FAR struct pnut_job_s *job)
{
  int ret;

  if (!worker_hurried(loop, job))
    {
      job->error = -pthread_setschedprio(pthread_self(), loop->background);

      /* pnut_job_hurry() may have raised the worker just before the line
       * above lowered it: it counts first, so that is seen here, once the
       * worker next runs.  That is late if the programs are busy, but the
       * worker's time slice must have ended just between the two lines.
       */

      if (worker_hurried(loop, job))
        {
          pthread_setschedprio(pthread_self(), loop->priority);
        }
    }

  job->run(job->arg);

  ret = -pthread_setschedprio(pthread_self(), loop->priority);
  if (job->error == 0)
    {
      job->error = ret;
    }
}

/****************************************************************************
 * Name: worker_main
 *
 * Description:
 *   A worker: run the jobs queued, and hand each back to the loop.
 *
 ****************************************************************************/

static FAR void *worker_main(FAR void *arg)
{
  FAR struct pnut_loop_s *loop = arg;
  FAR struct pnut_job_s *job;

  for (; ; )
    {
      pthread_mutex_lock(&loop->lock);
      while (loop->pending == NULL && !loop->quit)
        {
          pthread_cond_wait(&loop->cond, &loop->lock);
        }

      if (loop->quit)
        {
          pthread_mutex_unlock(&loop->lock);
          break;
        }

      job = loop->pending;
      loop->pending = job->next;
      if (loop->pending == NULL)
        {
          loop->pending_last = NULL;
        }

      pthread_mutex_unlock(&loop->lock);

      if (job->background)
        {
          worker_background(loop, job);
        }
      else
        {
          job->run(job->arg);
        }

      pthread_mutex_lock(&loop->lock);
      job->next = NULL;
      if (loop->done_last != NULL)
        {
          loop->done_last->next = job;
        }
      else
        {
          loop->done = job;
        }

      loop->done_last = job;
      pthread_mutex_unlock(&loop->lock);

      eventfd_write(loop->eventfd, 1);
    }

  return NULL;
}

/****************************************************************************
 * Name: worker_done
 *
 * Description:
 *   Jobs have run: call their done handlers on the loop.
 *
 ****************************************************************************/

static void worker_done(FAR struct pnut_loop_s *loop, int fd,
                        uint32_t events, FAR void *arg)
{
  FAR struct pnut_job_s *job;
  FAR struct pnut_job_s *next;
  pnut_job_done_t done;
  FAR void *jobarg;
  eventfd_t value;
  uint64_t start;
  int error;

  eventfd_read(fd, &value);

  pthread_mutex_lock(&loop->lock);
  job = loop->done;
  loop->done = NULL;
  loop->done_last = NULL;
  pthread_mutex_unlock(&loop->lock);

  for (; job != NULL; job = next)
    {
      /* Free the job first, so that its done handler can queue another */

      next   = job->next;
      done   = job->done;
      jobarg = job->arg;
      error  = job->error;
      pnut_pool_free(&loop->jobs, job);

      if (error < 0)
        {
          pnut_loop_log(loop, PNUT_LOG_WARNING,
                        "A background job's priority was not set: %d",
                        error);
        }

      if (done != NULL)
        {
          start = pnut_now();
          done(loop, jobarg);
          pnut_loop_budget(loop, start, "job's done");
        }
    }
}

/****************************************************************************
 * Name: worker_drop
 *
 * Description:
 *   The loop is going: a list of jobs whose done handlers will never be
 *   called, their drop handlers called instead.
 *
 ****************************************************************************/

static void worker_drop(FAR struct pnut_job_s *job)
{
  for (; job != NULL; job = job->next)
    {
      if (job->drop != NULL)
        {
          job->drop(job->arg);
        }
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int pnut_worker_init(FAR struct pnut_loop_s *loop)
{
  struct sched_param param;
  pthread_attr_t attr;
  size_t stacksize;
  uint8_t i;
  int policy;
  int ret;

  ret = pnut_pool_init(&loop->jobs, sizeof(struct pnut_job_s),
                       loop->config.jobs);
  if (ret < 0)
    {
      return ret;
    }

  loop->eventfd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  if (loop->eventfd < 0)
    {
      return -errno;
    }

  ret = pnut_loop_watch(loop, loop->eventfd, EPOLLIN, worker_done, NULL);
  if (ret < 0)
    {
      return ret;
    }

  pthread_mutex_init(&loop->lock, NULL);
  pthread_cond_init(&loop->cond, NULL);
  loop->sync = true;

  if (loop->config.workers == 0)
    {
      return OK;
    }

  loop->threads = calloc(loop->config.workers, sizeof(pthread_t));
  if (loop->threads == NULL)
    {
      return -ENOMEM;
    }

  stacksize = loop->config.stacksize;
#ifdef PTHREAD_STACK_MIN
  if (stacksize < PTHREAD_STACK_MIN)
    {
      stacksize = PTHREAD_STACK_MIN;
    }
#endif

  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, stacksize);

  for (i = 0; i < loop->config.workers; i++)
    {
      ret = pthread_create(&loop->threads[i], &attr, worker_main, loop);
      if (ret != 0)
        {
          pthread_attr_destroy(&attr);
          return -ret;
        }

      loop->nthreads++;
    }

  pthread_attr_destroy(&attr);

  /* A background job never runs above the workers' own priority: on the
   * computer threads have none (0), where another would be refused, and it
   * runs as any other
   */

  ret = pthread_getschedparam(loop->threads[0], &policy, &param);
  if (ret != 0)
    {
      return -ret;
    }

  loop->priority   = param.sched_priority;
  loop->background = CONFIG_PNUT_LIB_BACKGROUND_PRIORITY;
  if (loop->background > loop->priority)
    {
      loop->background = loop->priority;
    }

  return OK;
}

void pnut_worker_deinit(FAR struct pnut_loop_s *loop)
{
  uint8_t i;

  if (loop->sync)
    {
      /* The modules have stopped, and told their jobs to stop: hurried,
       * the background ones see it soon, and the wait below is short
       */

      pnut_job_hurry(loop);

      pthread_mutex_lock(&loop->lock);
      loop->quit = true;
      pthread_cond_broadcast(&loop->cond);
      pthread_mutex_unlock(&loop->lock);

      for (i = 0; i < loop->nthreads; i++)
        {
          pthread_join(loop->threads[i], NULL);
        }

      pthread_cond_destroy(&loop->cond);
      pthread_mutex_destroy(&loop->lock);
      loop->sync = false;
    }

  /* The workers gone: jobs never to be handed back are dropped, those
   * still queued and those run whose done handlers were not called
   */

  worker_drop(loop->pending);
  worker_drop(loop->done);
  loop->pending = NULL;
  loop->pending_last = NULL;
  loop->done = NULL;
  loop->done_last = NULL;

  free(loop->threads);
  loop->threads = NULL;
  loop->nthreads = 0;

  if (loop->eventfd >= 0)
    {
      close(loop->eventfd);
      loop->eventfd = -1;
    }

  pnut_pool_deinit(&loop->jobs);
}

int pnut_job_submit(FAR struct pnut_loop_s *loop, pnut_job_run_t run,
                    pnut_job_done_t done, FAR void *arg)
{
  return pnut_job_submit_drop(loop, run, done, NULL, arg);
}

int pnut_job_submit_drop(FAR struct pnut_loop_s *loop, pnut_job_run_t run,
                         pnut_job_done_t done, pnut_job_drop_t drop,
                         FAR void *arg)
{
  FAR struct pnut_job_s *job;
  int ret;

  ret = worker_take(loop, run, &job);
  if (ret < 0)
    {
      return ret;
    }

  job->run  = run;
  job->done = done;
  job->drop = drop;
  job->arg  = arg;

  worker_queue(loop, job);
  return OK;
}

int pnut_job_submit_background(FAR struct pnut_loop_s *loop,
                               pnut_job_run_t run, pnut_job_done_t done,
                               FAR void *arg)
{
  FAR struct pnut_job_s *job;
  int ret;

  ret = worker_take(loop, run, &job);
  if (ret < 0)
    {
      return ret;
    }

  job->run        = run;
  job->done       = done;
  job->arg        = arg;
  job->background = true;
  job->hurries    = __atomic_load_n(&loop->hurries, __ATOMIC_SEQ_CST);

  worker_queue(loop, job);
  return OK;
}

void pnut_job_hurry(FAR struct pnut_loop_s *loop)
{
  uint8_t i;

  /* Counted first, then raised: worker_background() says why.  A worker
   * with no background job has that priority already.
   */

  __atomic_add_fetch(&loop->hurries, 1, __ATOMIC_SEQ_CST);

  /* The priority is not known (0) when the loop's start failed: there is
   * no job then
   */

  if (loop->priority == 0)
    {
      return;
    }

  for (i = 0; i < loop->nthreads; i++)
    {
      pthread_setschedprio(loop->threads[i], loop->priority);
    }
}
