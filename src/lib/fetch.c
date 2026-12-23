/****************************************************************************
 * pnut-os/src/lib/fetch.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The fetch helper (pnut/fetch.h, RFC 0023): one GET on a worker, through
 * the HTTP client kept to the app's hosts, its body into memory or into a
 * file beside the old one, answered on the loop.
 *
 * A fetch is the library's, on the heap, from pnut_fetch_start() to its
 * job's done handler on the loop, which frees it, or to its drop handler
 * when the loop is destroyed first (pnut_job_submit_drop()): the worker
 * may hold it long after the app has had its answer, through a name
 * lookup no cancel ends.  The app's answer comes once, from whichever
 * comes first on the loop: the job's done handler, the deadline's timer
 * (-ETIMEDOUT) or the app's cancel (none).  The lock orders the worker's
 * last steps against the loop's stop: a fetch stopped before the worker
 * commits renames nothing; one the worker has finished or begun to
 * rename is answered by its job's done handler, which follows at once.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include <pnut/fetch.h>
#include <pnut/file.h>
#include <pnut/timer.h>
#include <pnut/worker.h>

#include "pnut_internal.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FETCH_CHUNK  512          /* Bytes read at a time, into a file or
                                   * in pieces */

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct pnut_fetch_s
{
  /* The loop's */

  FAR struct pnut_loop_s *loop;
  pnut_fetch_done_t done;
  FAR void *arg;
  FAR struct pnut_timer_s *timer; /* The deadline; NULL once it ran */
  bool answered;                  /* The app has had its answer, or
                                   * cancelled: none more */

  /* Under lock: the loop's stop, the worker's progress */

  pthread_mutex_t lock;
  bool stopped;                   /* Cancelled, or past its deadline */
  bool committed;                 /* The worker finished, or renames */

  /* The worker's, read on the loop once it is done */

  int ret;
  size_t len;
  size_t limit;                   /* The body's bytes, at most: its
                                   * Content-Length, or else the cap */
  FAR uint8_t *body;              /* Into memory: limit + 1 bytes, taken
                                   * once the headers have come */
  FAR uint8_t *chunk;             /* Into a file, or in pieces:
                                   * FETCH_CHUNK bytes, the same */
  int fd;                         /* The file beside the old one */
  struct pnut_http_s http;

  /* The request, copied */

  size_t max;
  bool file;                      /* Into path, not into memory */
  pnut_fetch_piece_t piece;       /* In pieces to this too, or alone */
  char headers[PNUT_FETCH_HEADERS_MAX];
  FAR const char *hostp[PNUT_FETCH_HOSTS];
  char hosts[PNUT_FETCH_HOSTS][PNUT_FETCH_HOST_MAX];
  char agent[PNUT_FETCH_AGENT_MAX];
  char path[PNUT_FETCH_PATH_MAX];
  char temp[PNUT_FETCH_PATH_MAX];
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint64_t fetch_now(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

/* The worker's own hold on the deadline, for when the loop is not there
 * to stop it (stopping, or destroyed); the client's waits keep to it
 * too (pnut_http_deadline()): -ETIMEDOUT once it has passed
 */

static int fetch_left(FAR struct pnut_fetch_s *f)
{
  return fetch_now() >= f->http.end ? -ETIMEDOUT : OK;
}

/* Whether the loop stopped the fetch; once committed, it no longer can */

static bool fetch_stopped(FAR struct pnut_fetch_s *f)
{
  bool stopped;

  pthread_mutex_lock(&f->lock);
  stopped = f->stopped;
  pthread_mutex_unlock(&f->lock);
  return stopped;
}

/* Commit: false, and nothing renamed, when the loop stopped it first */

static bool fetch_commit(FAR struct pnut_fetch_s *f)
{
  bool ok;

  pthread_mutex_lock(&f->lock);
  ok = !f->stopped;
  f->committed = true;
  pthread_mutex_unlock(&f->lock);
  return ok;
}

/* Stop it, from the loop: true when the worker had not yet committed, so
 * that its answer will be dropped
 */

static bool fetch_stop(FAR struct pnut_fetch_s *f)
{
  bool stopped;

  pthread_mutex_lock(&f->lock);
  stopped = !f->committed;
  if (stopped)
    {
      f->stopped = true;
      pnut_http_cancel(&f->http);
    }

  pthread_mutex_unlock(&f->lock);
  return stopped;
}

/* A piece to the app's handler, or the body's end (none, 0 bytes), unless
 * the loop has stopped the fetch or its deadline has passed: under the
 * lock, so that once a cancel or the deadline's answer returns on the
 * loop, no piece follows
 */

static int fetch_piece(FAR struct pnut_fetch_s *f, FAR const uint8_t *data,
                       size_t len)
{
  int ret;

  pthread_mutex_lock(&f->lock);
  ret = f->stopped ? -ECANCELED : fetch_left(f);
  if (ret == OK)
    {
      ret = f->piece(data, len, f->arg);
      ret = ret < 0 ? ret : OK;
    }

  pthread_mutex_unlock(&f->lock);
  return ret;
}

/* The body, as it comes: into memory, or into the file beside the old
 * one, each piece first to the app's handler, if any, so that one it
 * refuses is not written; -EFBIG at the cap's first byte more, -ENODATA
 * for a body of none.  At its end the handler has its say on the whole,
 * before the file is flushed and renamed.
 */

static int fetch_body(FAR struct pnut_fetch_s *f)
{
  FAR uint8_t *to;
  uint8_t probe;
  size_t room;
  ssize_t n;
  int ret;

  for (; ; )
    {
      room = f->limit - f->len;
      if (room == 0)
        {
          to = &probe;
          room = 1;
        }
      else if (f->body != NULL)
        {
          to = f->body + f->len;
        }
      else
        {
          to = f->chunk;
          room = room < FETCH_CHUNK ? room : FETCH_CHUNK;
        }

      ret = fetch_left(f);
      if (ret < 0)
        {
          return ret;
        }

      n = pnut_http_read(&f->http, to, room);
      if (n < 0)
        {
          return n;
        }

      if (n == 0)
        {
          if (f->len == 0)
            {
              return -ENODATA;
            }

          return f->piece != NULL ? fetch_piece(f, NULL, 0) : OK;
        }

      if (to == &probe)
        {
          return -EFBIG;
        }

      if (f->piece != NULL)
        {
          ret = fetch_piece(f, to, n);
        }

      if (ret == OK && f->file)
        {
          ret = pnut_file_write(f->fd, to, n);
        }

      if (ret < 0)
        {
          return ret;
        }

      f->len += n;
    }
}

/* The file beside the old one: written whole, flushed, then renamed over
 * it unless the loop stopped the fetch first; removed otherwise
 */

static int fetch_file(FAR struct pnut_fetch_s *f)
{
  int ret;

  f->fd = pnut_file_open_new(f->path, f->temp, sizeof(f->temp));
  if (f->fd < 0)
    {
      return f->fd;
    }

  ret = fetch_body(f);
  if (ret == OK)
    {
      ret = pnut_file_close_new(f->fd);
    }
  else
    {
      close(f->fd);
    }

  f->fd = -1;

  /* A flush that ended past the deadline renames nothing, the loop
   * there to stop it or not
   */

  if (ret == OK)
    {
      ret = fetch_left(f);
    }

  if (ret == OK && !fetch_commit(f))
    {
      ret = -ECANCELED;
    }

  if (ret == OK && rename(f->temp, f->path) < 0)
    {
      ret = -errno;
    }

  if (ret < 0)
    {
      unlink(f->temp);
    }

  return ret;
}

/* On the worker */

static void fetch_run(FAR void *arg)
{
  FAR struct pnut_fetch_s *f = arg;
  int ret = -ECANCELED;

  /* Queued past its deadline, or cancelled: nothing done */

  if (!fetch_stopped(f))
    {
      ret = fetch_left(f);
      if (ret == OK)
        {
          ret = pnut_http_get(&f->http, f->http.url);
        }
    }

  if (ret == OK && (f->http.status < 200 || f->http.status > 299))
    {
      ret = -EBADMSG;
    }

  /* A length over the cap fails before the body is read; a chunked
   * body's length, if one is given too, means nothing (RFC 9112)
   */

  if (ret == OK && !f->http.chunked && f->http.length > (int64_t)f->max)
    {
      ret = -EFBIG;
    }

  /* The body's memory taken now, not while the fetch was queued: what
   * its length says, or else the cap
   */

  if (ret == OK)
    {
      f->limit = !f->http.chunked && f->http.length >= 0 ?
                 (size_t)f->http.length : f->max;
      if (f->file || f->piece != NULL)
        {
          f->chunk = malloc(FETCH_CHUNK);
        }
      else
        {
          f->body = malloc(f->limit + 1);
        }

      if (f->chunk == NULL && f->body == NULL)
        {
          ret = -ENOMEM;
        }
    }

  if (ret == OK)
    {
      ret = f->file ? fetch_file(f) : fetch_body(f);
    }

  free(f->chunk);
  f->chunk = NULL;

  f->ret = ret;
  pthread_mutex_lock(&f->lock);
  f->committed = true;
  pthread_mutex_unlock(&f->lock);
}

static void fetch_free(FAR struct pnut_fetch_s *f)
{
  pnut_http_deinit(&f->http);
  pthread_mutex_destroy(&f->lock);
  free(f->body);
  free(f->chunk);
  free(f);
}

static void fetch_answer(FAR struct pnut_fetch_s *f, int ret)
{
  struct pnut_fetch_answer_s answer;

  memset(&answer, 0, sizeof(answer));
  answer.ret = ret;
  answer.type = "";
  if (ret != -ETIMEDOUT)
    {
      answer.status = f->http.status;
      answer.redirects = f->http.redirects;
      answer.type = f->http.type;
      answer.len = f->len;
      if (f->body != NULL && ret == OK)
        {
          f->body[f->len] = '\0';
          answer.body = f->body;
        }
    }

  f->answered = true;
  f->done(f->loop, &answer, f->arg);
}

/* On the loop, once the worker is done: the answer, unless the app had
 * one; then the fetch is freed
 */

static void fetch_done(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct pnut_fetch_s *f = arg;

  if (f->timer != NULL)
    {
      pnut_timer_cancel(loop, f->timer);
      f->timer = NULL;
    }

  if (!f->answered)
    {
      fetch_answer(f, f->ret);
    }

  fetch_free(f);
}

/* The loop destroyed before the fetch's done handler: freed, the app
 * told nothing (pnut_job_submit_drop())
 */

static void fetch_drop(FAR void *arg)
{
  fetch_free(arg);
}

/* The deadline: the app answered now, the worker stopped at its next
 * step; unless the worker is done already, its answer on its way
 */

static void fetch_expired(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct pnut_fetch_s *f = arg;

  f->timer = NULL;
  if (!f->answered && fetch_stop(f))
    {
      fetch_answer(f, -ETIMEDOUT);
    }
}

/* Text with no control character, a tab allowed or not */

static bool fetch_plain(FAR const char *text, bool tab)
{
  for (; *text != '\0'; text++)
    {
      if (((uint8_t)*text < 0x20 && !(tab && *text == '\t')) ||
          *text == 0x7f)
        {
          return false;
        }
    }

  return true;
}

/* The request's own headers, checked, into f->headers: each line with
 * its CR LF; -EINVAL for one refused or too many bytes
 */

static int fetch_headers(FAR struct pnut_fetch_s *f,
                         FAR const struct pnut_fetch_request_s *req)
{
  static const char *const refused[] =
  {
    "host", "user-agent", "connection", "content-length",
    "transfer-encoding", "te", "accept-encoding", "upgrade"
  };

  FAR const char *line;
  FAR const char *colon;
  size_t used = 0;
  size_t name;
  size_t i;
  size_t j;
  int n;

  if (req->nheaders > 0 && req->headers == NULL)
    {
      return -EINVAL;
    }

  for (i = 0; i < req->nheaders; i++)
    {
      line = req->headers[i];
      if (line == NULL)
        {
          return -EINVAL;
        }

      /* A name of a token's characters, a colon, a plain value */

      name = strspn(line, "!#$%&'*+-.^_`|~0123456789"
                          "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                          "abcdefghijklmnopqrstuvwxyz");
      colon = line + name;
      if (name == 0 || *colon != ':' || !fetch_plain(colon + 1, true))
        {
          return -EINVAL;
        }

      for (j = 0; j < sizeof(refused) / sizeof(refused[0]); j++)
        {
          if (strlen(refused[j]) == name &&
              strncasecmp(line, refused[j], name) == 0)
            {
              return -EINVAL;
            }
        }

      n = snprintf(f->headers + used, sizeof(f->headers) - used,
                   "%s\r\n", line);
      if (n < 0 || (size_t)n >= sizeof(f->headers) - used)
        {
          return -EINVAL;
        }

      used += n;
    }

  f->http.headers = used > 0 ? f->headers : NULL;
  return OK;
}

/* The request checked and copied into a fetch */

static int fetch_copy(FAR struct pnut_fetch_s *f,
                      FAR const struct pnut_fetch_request_s *req)
{
  struct pnut_http_url_s parts;
  FAR const char *name;
  size_t i;
  int ret;

  if (req->agent != NULL &&
      (strlcpy(f->agent, req->agent, sizeof(f->agent)) >=
       sizeof(f->agent) || !fetch_plain(req->agent, false)))
    {
      return -EINVAL;
    }

  f->http.agent = req->agent != NULL ? f->agent : NULL;

  if (req->url == NULL || req->method != PNUT_FETCH_GET ||
      req->deadline_ms == 0 || req->max_size == 0 ||
      req->max_size >= SIZE_MAX || req->nhosts > PNUT_FETCH_HOSTS ||
      (req->nhosts > 0 && req->hosts == NULL))
    {
      return -EINVAL;
    }

  ret = fetch_headers(f, req);
  if (ret < 0)
    {
      return ret;
    }

  f->piece = req->piece;

  for (i = 0; i < req->nhosts; i++)
    {
      if (req->hosts[i] == NULL ||
          strlcpy(f->hosts[i], req->hosts[i], sizeof(f->hosts[i])) >=
          sizeof(f->hosts[i]))
        {
          return -EINVAL;
        }

      f->hostp[i] = f->hosts[i];
    }

  ret = pnut_http_parse_url(req->url, &parts);
  if (ret < 0)
    {
      return ret;
    }

  if (!pnut_http_host_allowed(f->hostp, req->nhosts, parts.host))
    {
      return -EPERM;
    }

  strlcpy(f->http.url, req->url, sizeof(f->http.url));
  f->max = req->max_size;

  if (req->path != NULL)
    {
      name = strrchr(req->path, '/');
      name = name != NULL ? name + 1 : req->path;
      if (name[0] == '\0')
        {
          return -EINVAL;
        }

      if (strlen(req->path) + sizeof(PNUT_FILE_NEW) > sizeof(f->path) ||
          strlen(name) + sizeof(PNUT_FILE_NEW) - 1 > NAME_MAX)
        {
          return -ENAMETOOLONG;
        }

      strlcpy(f->path, req->path, sizeof(f->path));
      f->file = true;
    }

  return OK;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int pnut_fetch_start(FAR struct pnut_loop_s *loop,
                     FAR const struct pnut_fetch_request_s *req,
                     pnut_fetch_done_t done, FAR void *arg,
                     FAR struct pnut_fetch_s **fetchp)
{
  FAR struct pnut_fetch_s *f;
  int wait;
  int ret;

  if (loop == NULL || req == NULL || done == NULL ||
      loop->config.stacksize < PNUT_FETCH_STACK)
    {
      return -EINVAL;
    }

  /* Nothing goes out before the owner said yes (RFC 0015) */

  if (!req->allowed)
    {
      return -EACCES;
    }

  f = calloc(1, sizeof(*f));
  if (f == NULL)
    {
      return -ENOMEM;
    }

  f->loop = loop;
  f->done = done;
  f->arg = arg;
  f->fd = -1;
  pthread_mutex_init(&f->lock, NULL);

  /* The client made here, so that a cancel before the worker runs it
   * finds it whole; each of its waits ends by the deadline
   */

  wait = req->deadline_ms > INT_MAX ? INT_MAX : (int)req->deadline_ms;
  ret = pnut_http_init(&f->http, NULL, wait, wait);
  if (ret < 0)
    {
      fetch_free(f);
      return ret;
    }

  pnut_http_deadline(&f->http, req->deadline_ms);

  ret = fetch_copy(f, req);
  if (ret < 0)
    {
      fetch_free(f);
      return ret;
    }

  f->http.hosts = f->hostp;
  f->http.nhosts = req->nhosts;

  ret = pnut_timer_start(loop, req->deadline_ms, 0, fetch_expired, f,
                         &f->timer);
  if (ret < 0)
    {
      fetch_free(f);
      return ret;
    }

  ret = pnut_job_submit_drop(loop, fetch_run, fetch_done, fetch_drop, f);
  if (ret < 0)
    {
      pnut_timer_cancel(loop, f->timer);
      fetch_free(f);
      return ret;
    }

  if (fetchp != NULL)
    {
      *fetchp = f;
    }

  return OK;
}

void pnut_fetch_cancel(FAR struct pnut_fetch_s *fetch)
{
  if (fetch == NULL || fetch->answered)
    {
      return;
    }

  fetch->answered = true;
  if (fetch->timer != NULL)
    {
      pnut_timer_cancel(fetch->loop, fetch->timer);
      fetch->timer = NULL;
    }

  fetch_stop(fetch);
}
