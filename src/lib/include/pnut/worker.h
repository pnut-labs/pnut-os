/****************************************************************************
 * pnut-os/src/lib/include/pnut/worker.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_LIB_PNUT_WORKER_H
#define __PNUT_OS_LIB_PNUT_WORKER_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <pnut/compiler.h>
#include <pnut/loop.h>

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A job runs on a worker thread, away from the loop, and its result comes
 * back to the loop (RFC 0023).  It gets copies of its input through arg,
 * never a module's state; it calls none of the library's functions, and
 * it must finish in bounded time (see pnut_loop_destroy()).
 */

typedef CODE void (*pnut_job_run_t)(FAR void *arg);

/* Called on the loop once the job has run */

typedef CODE void (*pnut_job_done_t)(FAR struct pnut_loop_s *loop,
                                     FAR void *arg);

/* Called by pnut_loop_destroy(), on its thread, once the workers have
 * stopped, for a job whose done handler will never be called: one still
 * queued, which never ran, or one that ran with its done handler not yet
 * called.  It frees what arg holds, nothing more: the loop is going, and
 * none of the library's functions may be called.
 */

typedef CODE void (*pnut_job_drop_t)(FAR void *arg);

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: pnut_job_submit_background
 *
 * Description:
 *   Queue a background job: long work, such as a game's search for a move,
 *   which a worker runs below every program's priority, so that keys and
 *   the screen never wait for it (RFC 0023).
 *
 *   The app must tell the job to stop: the library does not see the system
 *   UI's Stop.  When it comes, the app, in this order:
 *
 *   1. sets the job's cancel flag, a C11 atomic_bool of the app's own,
 *      which the job reads every few milliseconds of its work (the loop
 *      sets it while the worker reads it: volatile is not enough);
 *   2. calls pnut_job_hurry();
 *   3. queues its last save, and stops its loop once that has run.
 *
 *   Without the first two the save waits behind the job, and is lost when
 *   the program is killed.  The app also sets the flag:
 *
 *   - when the work is no longer wanted; it then calls pnut_job_hurry();
 *   - in both its module's finish handler and its stop handler (module.h),
 *     as a SIGTERM reaches no other part of the app.  The library hurries
 *     the job after each.  Set by the stop handler alone, it comes too late
 *     for another module that saves in its finish handler: that save waits
 *     behind the job until the finish time is up.
 *
 *   A SIGTERM ends the loop at once when no module has a finish handler,
 *   and a save still queued is dropped with it.  So an app that saves in a
 *   job has one: it returns -EINPROGRESS, and once the last save has run,
 *   the app calls pnut_module_finished() (module.h).
 *
 *   pnut_loop_destroy() waits for the job to end, however long it takes:
 *   one that was not told keeps the program past the 3 s an app has to
 *   stop (RFC 0037), until it is killed.
 *
 *   Otherwise it is a job as pnut_job_submit()'s, in the same queue: with
 *   one worker, those after it wait until it ends.  The worker is back at
 *   the normal priority before done is called, and for the other jobs.
 *
 *   The job runs only while every program waits, and NuttX never raises
 *   one that has waited long: a program that is always busy keeps it from
 *   running at all, until it is hurried.  So work with a deadline does not
 *   go in one.
 *
 *   What the job holds, every program may wait for.  NuttX does not raise
 *   the holder of a lock here (CONFIG_PRIORITY_INHERITANCE is off), so a
 *   lock taken by the job stays taken for as long as any program has work.
 *   So the job computes, in memory the loop gave it:
 *
 *   - it does not call malloc() or free(): the programs share one heap,
 *     with one lock;
 *   - it takes no lock that the loop takes, those of pnut_log() and
 *     printf() among them;
 *   - it reads and writes files in short pieces, if at all: each holds the
 *     file system's lock, and may hold a bus the screen needs.
 *
 *   The phone does not sleep while the job runs, so it costs battery.
 *
 * Input Parameters:
 *   As pnut_job_submit().
 *
 * Returned Value:
 *   As pnut_job_submit().
 *
 ****************************************************************************/

int pnut_job_submit_background(FAR struct pnut_loop_s *loop,
                               pnut_job_run_t run, pnut_job_done_t done,
                               FAR void *arg);

/****************************************************************************
 * Name: pnut_job_hurry
 *
 * Description:
 *   Raise the loop's background jobs, the one running and those queued, to
 *   the normal priority until they end, so that one told to stop reaches
 *   its next look at its cancel flag soon.  Set the flag first.  It does
 *   not wait for them, and those submitted after it run in the background
 *   again.  Call it from the loop.
 *
 ****************************************************************************/

void pnut_job_hurry(FAR struct pnut_loop_s *loop);

/****************************************************************************
 * Name: pnut_job_submit
 *
 * Description:
 *   Queue a job for the workers.  Call it from the loop.
 *
 * Input Parameters:
 *   loop - The loop.
 *   run  - Runs on a worker.
 *   done - Called on the loop after run returns, or NULL.
 *   arg  - Passed to both.
 *
 * Returned Value:
 *   Zero (OK) on success; -EINVAL when run is NULL; -EBUSY when the queue
 *   is full; -ENOSYS when the loop has no workers.
 *
 ****************************************************************************/

int pnut_job_submit(FAR struct pnut_loop_s *loop, pnut_job_run_t run,
                    pnut_job_done_t done, FAR void *arg);

/****************************************************************************
 * Name: pnut_job_submit_drop
 *
 * Description:
 *   Queue a job, as pnut_job_submit(), for one whose arg is the job's
 *   own, freed by its done handler: drop frees it instead when the loop
 *   is destroyed before the done handler is called, so that nothing is
 *   lost when a program stops with the job queued or under way.  Exactly
 *   one of done and drop is called, once the job is accepted.
 *
 * Input Parameters:
 *   loop - The loop.
 *   run  - Runs on a worker.
 *   done - Called on the loop after run returns, or NULL.
 *   drop - Called by pnut_loop_destroy() instead of done (above), or NULL.
 *   arg  - Passed to all three.
 *
 * Returned Value:
 *   As pnut_job_submit(); on failure, neither done nor drop is called.
 *
 ****************************************************************************/

int pnut_job_submit_drop(FAR struct pnut_loop_s *loop, pnut_job_run_t run,
                         pnut_job_done_t done, pnut_job_drop_t drop,
                         FAR void *arg);

#endif /* __PNUT_OS_LIB_PNUT_WORKER_H */
