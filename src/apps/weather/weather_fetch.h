/****************************************************************************
 * pnut-os/src/apps/weather/weather_fetch.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_WEATHER_WEATHER_FETCH_H
#define __PNUT_OS_APPS_WEATHER_WEATHER_FETCH_H

/* Weather's fetches: a place's forecast, or a search for places, asked of
 * the source (weather_source.h) through the library's fetch helper
 * (pnut/fetch.h), read as it comes and checked on the worker, the answer
 * given on the loop.  A forecast that is whole is written as the place's
 * last good one before it is given; one that is not, a login page or half
 * a reply, touches nothing: neither its file nor the record on screen.
 *
 * One at a time for each struct weather_fetch_s.  Every function here runs
 * on the loop's thread and returns at once.  It logs nothing: what it asks
 * carries a position or the owner's words.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/fetch.h>
#include <pnut/http.h>
#include <pnut/loop.h>

#include "appperm.h"
#include "weather.h"
#include "weather_source.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The phone's name to the service; a search says its language too, and
 * neither says anything else about it
 */

#define WEATHER_AGENT        "pnut-os/0.1"

/* A whole fetch's time, and the bytes of an answer read at most: a
 * forecast is some 4.6 KB, five matches 2 to 10, by their postcodes
 */

#define WEATHER_DEADLINE_MS  20000
#define WEATHER_REPLY_MAX    32768

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* How a fetch went, for the owner (weather_fail_text()) */

enum weather_fail_e
{
  WEATHER_OK = 0,
  WEATHER_FAIL_NETWORK,           /* The service not reached, or its answer
                                   * cut short on the way */
  WEATHER_FAIL_TIMEOUT,           /* Not all there by the deadline */
  WEATHER_FAIL_LIMIT,             /* Too many requests (429) */
  WEATHER_FAIL_SERVICE,           /* Another status than 200 */
  WEATHER_FAIL_ANSWER,            /* Not the service's answer, or not a
                                   * whole one: a login page, for one */
  WEATHER_FAIL_TIME,              /* A forecast of another time than the
                                   * phone's */
  WEATHER_FAIL_HTTPS,             /* The service moved to https:// */
  WEATHER_FAIL_PHONE              /* No memory */
};

struct weather_answer_s
{
  uint8_t fail;                   /* WEATHER_OK, or why there is none */
  int ret;                        /* For the log: a negated errno value */
  int status;                     /* ... the HTTP status, 0 for none */

  /* A forecast, whole, and its file's write: zero, or why the old file is
   * still there (the forecast is good all the same, until the app ends)
   */

  FAR const struct weather_s *forecast;
  int kept;

  /* Or a search's places, none of them no failure */

  FAR const struct weather_matches_s *matches;
};

struct weather_fetch_s;

/* The answer, once, on the loop, unless the fetch was cancelled.  What it
 * points to is the fetch's: copied before the next one starts.  Another
 * may be started from here.
 */

typedef CODE void (*weather_fetched_t)(FAR struct weather_fetch_s *f,
                                       FAR const struct weather_answer_s *a,
                                       FAR void *arg);

struct weather_save_s;

struct weather_fetch_s
{
  FAR struct pnut_loop_s *loop;
  FAR const struct appperm_s *perm;
  FAR const struct weather_source_s *source;
  FAR const char *dir;            /* The app's data folder */
  uint32_t deadline_ms;           /* WEATHER_DEADLINE_MS, or a test's */
  weather_fetched_t done;
  FAR void *arg;

  /* The one under way: its fetch, then its file's job */

  FAR struct pnut_fetch_s *fetch;
  FAR struct weather_save_s *save;
  bool search;
  uint8_t id;
  int64_t clock;
  char url[PNUT_HTTP_URL_MAX];    /* Too large for the loop's stack */

  /* The worker's until the fetch is done or cancelled */

  FAR void *reader;
  struct weather_s w;
  struct weather_matches_s matches;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: weather_fetch_init
 *
 * Description:
 *   Make a fetcher, before the loop runs or on it: about 2.5 KB, and the
 *   source's reader, 1 KB more of heap.
 *
 * Input Parameters:
 *   loop - The loop: one worker of PNUT_FETCH_STACK bytes of stack, and
 *          two jobs or more.
 *   perm - The app's permissions: each fetch takes the owner's answer for
 *          the internet from here.
 *   dir  - WEATHER_DATA, or a test's; not copied.
 *   done - Called with each answer.
 *   arg  - Passed to done.
 *
 * Returned Value:
 *   Zero (OK) or -ENOMEM.
 *
 ****************************************************************************/

int weather_fetch_init(FAR struct weather_fetch_s *f,
                       FAR struct pnut_loop_s *loop,
                       FAR const struct appperm_s *perm,
                       FAR const char *dir, weather_fetched_t done,
                       FAR void *arg);

/* Cancel what is under way and free the reader: before the loop is
 * destroyed, or after a weather_fetch_init() that failed
 */

void weather_fetch_deinit(FAR struct weather_fetch_s *f);

/****************************************************************************
 * Name: weather_fetch_forecast, weather_fetch_search
 *
 * Description:
 *   Ask for a place's forecast, kept as its last good one once it is
 *   whole; or for the places that words name, which are trimmed first.
 *   Their names are asked for in the phone's language, if it is Polish or
 *   French, else in English: what a search says of the phone is its words
 *   and that.
 *
 * Input Parameters:
 *   place - The place, copied.
 *   clock - The phone's clock, UTC; 0 while it is not set
 *           (weather_clock_set()): nothing is fetched, as no forecast
 *           could be told from an old one, nor its age be known.
 *   words - What the owner typed.
 *
 * Returned Value:
 *   Zero (OK): done will be called, unless the fetch is cancelled.
 *   Otherwise a negated errno value, and it will not be:
 *     -EACCES  the owner has not allowed the internet: ask (appperm_ask()),
 *              then call again
 *     -EAGAIN  the clock is not set
 *     -EBUSY   one is under way, or the loop's jobs are all taken
 *     -EINVAL  words of fewer than two letters, which find nothing, or of
 *              more than WEATHER_WORDS_MAX bytes
 *     -ENOMEM, or pnut_fetch_start()'s others
 *
 ****************************************************************************/

int weather_fetch_forecast(FAR struct weather_fetch_s *f,
                           FAR const struct weather_place_s *place,
                           int64_t clock);
int weather_fetch_search(FAR struct weather_fetch_s *f,
                         FAR const char *words);

/* Whether one is under way */

bool weather_fetch_busy(FAR const struct weather_fetch_s *f);

/* The forecast under way once it is whole, while only its file is waited
 * for, or NULL: to be taken before it is cancelled, as its file has it.
 * The fetch's own, as an answer's.
 */

FAR const struct weather_s *
weather_fetch_whole(FAR const struct weather_fetch_s *f);

/* Cancel the one under way, if any: its answer is not given.  A forecast
 * already whole is still written, which harms nothing: a place's file is
 * removed by a job, behind it (weather_store_remove()).
 */

void weather_fetch_cancel(FAR struct weather_fetch_s *f);

/* Whether the phone's clock is set, by the source the time topic gives
 * (pnut.TimeInfo's): not at the kernel's start date, nor at the time saved
 * before the power went, which is behind by nobody knows how much
 */

bool weather_clock_set(int source);

#endif /* __PNUT_OS_APPS_WEATHER_WEATHER_FETCH_H */
