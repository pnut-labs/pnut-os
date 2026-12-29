/****************************************************************************
 * pnut-os/src/apps/weather/weather_fetch.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Weather's fetches (weather_fetch.h).  The library's helper hands the
 * body over in pieces on the worker: the source reads them into this
 * struct's record, and the last call checks it whole.  No file is given to
 * the helper, which would keep the service's JSON: the record goes into
 * its own small file after, from a job that has a copy, so that a cancel
 * waits for neither.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <pnut/worker.h>

#include "pnut/time.pb.h"

#include "weather_fetch.h"
#include "weather_store.h"

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A forecast's file being written: the job's own, on the heap */

struct weather_save_s
{
  FAR struct weather_fetch_s *f;  /* The loop's: NULL once cancelled */
  FAR const char *dir;
  uint8_t id;
  int ret;
  struct weather_s w;
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Why there is no answer, as the owner is told.  -EACCES and -EPERM here
 * are the HTTP client's: the service's name led to a local address, or
 * its answer to another host, as a network's login does; the owner's own
 * refusal never gets this far.
 */

static uint8_t fetch_fail(int ret, int status)
{
  switch (ret)
    {
      case OK:
        return WEATHER_OK;

      case -ETIMEDOUT:
        return WEATHER_FAIL_TIMEOUT;

      case -EPROTONOSUPPORT:
        return WEATHER_FAIL_HTTPS;

      case -ESTALE:
        return WEATHER_FAIL_TIME;

      case -ENOMEM:
        return WEATHER_FAIL_PHONE;

      case -EACCES:
      case -EPERM:
      case -ELOOP:
      case -EPROTO:
      case -E2BIG:
      case -EFBIG:
      case -ENODATA:
        return WEATHER_FAIL_ANSWER;

      case -EBADMSG:

        /* 511: a network's, that wants its login first (RFC 6585) */

        return status == 429 ? WEATHER_FAIL_LIMIT :
               (status >= 200 && status < 300) || status == 511 ?
               WEATHER_FAIL_ANSWER : WEATHER_FAIL_SERVICE;

      default:
        return WEATHER_FAIL_NETWORK;
    }
}

/* The body's pieces, on the worker; at its end, the check */

static int fetch_piece(FAR const uint8_t *data, size_t len, FAR void *arg)
{
  FAR struct weather_fetch_s *f = arg;
  int ret;

  if (len > 0)
    {
      return f->source->feed(f->reader, data, len);
    }

  ret = f->source->end(f->reader);
  return ret < 0 || f->search ? ret : weather_check(&f->w, f->clock);
}

/* The file's job: written on the worker, answered on the loop */

static void save_run(FAR void *arg)
{
  FAR struct weather_save_s *save = arg;

  save->ret = weather_store_write(save->dir, save->id, &save->w);
}

static void save_done(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct weather_save_s *save = arg;
  FAR struct weather_fetch_s *f = save->f;
  struct weather_answer_s answer;

  memset(&answer, 0, sizeof(answer));
  answer.kept = save->ret;
  free(save);
  if (f != NULL)
    {
      f->save = NULL;
      answer.status = 200;
      answer.forecast = &f->w;
      f->done(f, &answer, f->arg);
    }
}

/* A copy of the forecast to its file: zero (OK) when save_done() will give
 * the answer
 */

static int fetch_save(FAR struct weather_fetch_s *f)
{
  FAR struct weather_save_s *save;
  int ret;

  save = malloc(sizeof(*save));
  if (save == NULL)
    {
      return -ENOMEM;
    }

  save->f   = f;
  save->dir = f->dir;
  save->id  = f->id;
  save->ret = OK;
  save->w   = f->w;
  ret = pnut_job_submit_drop(f->loop, save_run, save_done, free, save);
  if (ret < 0)
    {
      free(save);
      return ret;
    }

  f->save = save;
  return OK;
}

static void fetch_done(FAR struct pnut_loop_s *loop,
                       FAR const struct pnut_fetch_answer_s *in,
                       FAR void *arg)
{
  FAR struct weather_fetch_s *f = arg;
  struct weather_answer_s answer;

  f->fetch = NULL;
  memset(&answer, 0, sizeof(answer));
  answer.ret    = in->ret;
  answer.status = in->status;
  answer.fail   = fetch_fail(in->ret, in->status);
  if (in->ret == OK && f->search)
    {
      answer.matches = &f->matches;
    }
  else if (in->ret == OK)
    {
      answer.kept = fetch_save(f);
      if (answer.kept == OK)
        {
          return;
        }

      answer.forecast = &f->w;
    }

  f->done(f, &answer, f->arg);
}

/* The language a search's names are asked for in: the phone's, which the
 * loop took as it was made (pnut_language_apply()), if it is one of its
 * packs' (po/languages); else English, and never what else LANG may hold
 */

static FAR const char *fetch_lang(void)
{
  static FAR const char * const langs[] =
  {
    "pl", "fr"
  };

  FAR const char *lang = getenv("LANG");
  size_t i;

  for (i = 0; lang != NULL && i < sizeof(langs) / sizeof(langs[0]); i++)
    {
      if (strcmp(lang, langs[i]) == 0)
        {
          return langs[i];
        }
    }

  return "en";
}

/* Start one, the reader begun */

static int fetch_start(FAR struct weather_fetch_s *f)
{
  struct pnut_fetch_request_s req;

  memset(&req, 0, sizeof(req));
  req.method      = PNUT_FETCH_GET;
  req.url         = f->url;
  req.agent       = WEATHER_AGENT;
  req.hosts       = f->source->hosts;
  req.nhosts      = f->source->nhosts;
  req.allowed     = appperm_allowed(f->perm, APPPERM_INTERNET);
  req.deadline_ms = f->deadline_ms;
  req.max_size    = WEATHER_REPLY_MAX;
  req.piece       = fetch_piece;
  return pnut_fetch_start(f->loop, &req, fetch_done, f, &f->fetch);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int weather_fetch_init(FAR struct weather_fetch_s *f,
                       FAR struct pnut_loop_s *loop,
                       FAR const struct appperm_s *perm,
                       FAR const char *dir, weather_fetched_t done,
                       FAR void *arg)
{
  memset(f, 0, sizeof(*f));
  f->loop        = loop;
  f->perm        = perm;
  f->source      = weather_source();
  f->dir         = dir;
  f->deadline_ms = WEATHER_DEADLINE_MS;
  f->done        = done;
  f->arg         = arg;
  f->reader      = malloc(f->source->reader_size);
  return f->reader != NULL ? OK : -ENOMEM;
}

void weather_fetch_deinit(FAR struct weather_fetch_s *f)
{
  weather_fetch_cancel(f);
  free(f->reader);
  f->reader = NULL;
}

int weather_fetch_forecast(FAR struct weather_fetch_s *f,
                           FAR const struct weather_place_s *place,
                           int64_t clock)
{
  int ret;

  if (weather_fetch_busy(f))
    {
      return -EBUSY;
    }

  if (clock <= 0)
    {
      return -EAGAIN;
    }

  ret = f->source->forecast_url(place, f->url, sizeof(f->url));
  if (ret < 0)
    {
      return ret;
    }

  f->search = false;
  f->id     = place->id;
  f->clock  = clock;
  f->source->forecast_begin(f->reader, &f->w);
  f->w.fetched = clock;
  f->w.lat     = place->lat;
  f->w.lon     = place->lon;
  f->w.height  = place->height;
  f->w.source  = f->source->id;
  return fetch_start(f);
}

int weather_fetch_search(FAR struct weather_fetch_s *f,
                         FAR const char *words)
{
  char trimmed[WEATHER_WORDS_MAX + 1];
  size_t letters = 0;
  size_t len;
  size_t i;
  int ret;

  if (weather_fetch_busy(f))
    {
      return -EBUSY;
    }

  while (*words == ' ')
    {
      words++;
    }

  len = strlen(words);
  while (len > 0 && words[len - 1] == ' ')
    {
      len--;
    }

  if (len > WEATHER_WORDS_MAX)
    {
      return -EINVAL;
    }

  for (i = 0; i < len; i++)
    {
      letters += ((uint8_t)words[i] & 0xc0) != 0x80;
    }

  if (letters < WEATHER_WORDS_MIN)
    {
      return -EINVAL;
    }

  memcpy(trimmed, words, len);
  trimmed[len] = '\0';
  ret = f->source->search_url(trimmed, fetch_lang(), f->url,
                              sizeof(f->url));
  if (ret < 0)
    {
      return ret;
    }

  f->search = true;
  f->source->search_begin(f->reader, &f->matches);
  return fetch_start(f);
}

bool weather_fetch_busy(FAR const struct weather_fetch_s *f)
{
  return f->fetch != NULL || f->save != NULL;
}

FAR const struct weather_s *
weather_fetch_whole(FAR const struct weather_fetch_s *f)
{
  return f->save != NULL ? &f->w : NULL;
}

void weather_fetch_cancel(FAR struct weather_fetch_s *f)
{
  if (f->fetch != NULL)
    {
      pnut_fetch_cancel(f->fetch);
      f->fetch = NULL;
    }

  if (f->save != NULL)
    {
      f->save->f = NULL;
      f->save    = NULL;
    }
}

bool weather_clock_set(int source)
{
  return source >= PNUT_TIME_INFO_SOURCE_OWNER;
}
