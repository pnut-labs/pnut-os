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
 * job's done handler on the loop, which frees it: the worker may hold it
 * long after the app has had its answer, through a name lookup no cancel
 * ends.  The app's answer comes once, from whichever comes first on the
 * loop: the job's done handler, the deadline's timer (-ETIMEDOUT) or the
 * app's cancel (none).  The lock orders the worker's last steps against
 * the loop's stop: a fetch stopped before the worker commits renames
 * nothing; one the worker has finished or begun to rename is answered by
 * its job's done handler, which follows at once.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#include <pnut/fetch.h>
#include <pnut/timer.h>
#include <pnut/worker.h>

#include "pnut_internal.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FETCH_TEMP   ".new"       /* The file written beside the old one */
#define FETCH_CHUNK  512          /* Bytes read at a time into a file */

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
  int fd;                         /* The file beside the old one */
  struct pnut_http_s http;

  /* The request, copied */

  size_t max;
  FAR uint8_t *body;              /* Into memory: max + 1 bytes */
  FAR const char *hostp[PNUT_FETCH_HOSTS];
  char hosts[PNUT_FETCH_HOSTS][PNUT_FETCH_HOST_MAX];
  char agent[PNUT_FETCH_AGENT_MAX];
  char url[PNUT_HTTP_URL_MAX];
  char path[PNUT_FETCH_PATH_MAX];
  char temp[PNUT_FETCH_PATH_MAX];
  uint8_t chunk[FETCH_CHUNK];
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

/* The folders above a file, made as needed */

static int fetch_mkdirs(FAR const char *path)
{
  char dir[PNUT_FETCH_PATH_MAX];
  FAR char *p;

  strlcpy(dir, path, sizeof(dir));
  for (p = dir + 1; (p = strchr(p, '/')) != NULL; p++)
    {
      *p = '\0';
      if (mkdir(dir, 0700) < 0 && errno != EEXIST)
        {
          return -errno;
        }

      *p = '/';
    }

  return OK;
}

static int fetch_write(int fd, FAR const uint8_t *data, size_t len)
{
  ssize_t n;

  while (len > 0)
    {
      n = write(fd, data, len);
      if (n < 0 && errno == EINTR)
        {
          continue;
        }

      if (n < 0)
        {
          return -errno;
        }

      data += n;
      len  -= n;
    }

  return OK;
}

/* The body, as it comes: into memory, or into the file beside the old
 * one; -EFBIG at the cap's first byte more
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
      room = f->max - f->len;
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
          room = room < sizeof(f->chunk) ? room : sizeof(f->chunk);
        }

      ret = fetch_left(f);
      if (ret < 0)
        {
          return ret;
        }

      n = pnut_http_read(&f->http, to, room);
      if (n <= 0)
        {
          return n;
        }

      if (to == &probe)
        {
          return -EFBIG;
        }

      if (f->body == NULL)
        {
          ret = fetch_write(f->fd, to, n);
          if (ret < 0)
            {
              return ret;
            }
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

  ret = fetch_mkdirs(f->path);
  if (ret < 0)
    {
      return ret;
    }

  f->fd = open(f->temp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (f->fd < 0)
    {
      return -errno;
    }

  ret = fetch_body(f);

  /* A file system without sync has nothing to flush */

  if (ret == OK && fsync(f->fd) < 0 && errno != EINVAL && errno != ENOSYS)
    {
      ret = -errno;
    }

  close(f->fd);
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
          ret = pnut_http_get(&f->http, f->url);
        }
    }

  if (ret == OK && (f->http.status < 200 || f->http.status > 299))
    {
      ret = -EBADMSG;
    }

  if (ret == OK && f->http.length > (int64_t)f->max)
    {
      ret = -EFBIG;
    }

  if (ret == OK)
    {
      ret = f->body != NULL ? fetch_body(f) : fetch_file(f);
    }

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

/* The request checked and copied into a fetch */

static int fetch_copy(FAR struct pnut_fetch_s *f,
                      FAR const struct pnut_fetch_request_s *req)
{
  struct pnut_http_url_s parts;
  FAR const char *name;
  size_t i;
  int ret;

  if (req->agent != NULL &&
      strlcpy(f->agent, req->agent, sizeof(f->agent)) >= sizeof(f->agent))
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

  strlcpy(f->url, req->url, sizeof(f->url));
  f->max = req->max_size;

  if (req->path != NULL)
    {
      name = strrchr(req->path, '/');
      name = name != NULL ? name + 1 : req->path;
      if (name[0] == '\0')
        {
          return -EINVAL;
        }

      if (strlen(req->path) + sizeof(FETCH_TEMP) > sizeof(f->path) ||
          strlen(name) + sizeof(FETCH_TEMP) - 1 > NAME_MAX)
        {
          return -ENAMETOOLONG;
        }

      strlcpy(f->path, req->path, sizeof(f->path));
      strlcpy(f->temp, req->path, sizeof(f->temp));
      strlcat(f->temp, FETCH_TEMP, sizeof(f->temp));
    }
  else
    {
      f->body = malloc(f->max + 1);
      if (f->body == NULL)
        {
          return -ENOMEM;
        }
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
