/****************************************************************************
 * pnut-os/src/system/alarms.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <inttypes.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/service.h>
#include <pnut/timer.h>
#include <pnut/worker.h>

#include "alarms.h"
#include "programs.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* As the module stops, the longest wait for a write on a worker (as
 * Time's, wallclock.c)
 */

#define ALARMS_STOP_WAIT_MS  500

/* Who calls */

#define ALARMS_UI   0               /* The system UI, or the shell */
#define ALARMS_APP  1               /* Any other program: its own */

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void alarms_set(FAR struct pnut_alarms_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_alarm_t *in, FAR void *arg);
static void alarms_cancel(FAR struct pnut_alarms_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_alarms_id_request_t *in,
                          FAR void *arg);
static void alarms_list(FAR struct pnut_alarms_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_alarms_list_request_t *in,
                        FAR void *arg);
static void alarms_end_ring(FAR struct pnut_alarms_server_s *server,
                            FAR const struct pnut_request_s *req,
                            FAR const pnut_alarms_id_request_t *in,
                            FAR void *arg);
static void alarms_snooze_ring(FAR struct pnut_alarms_server_s *server,
                               FAR const struct pnut_request_s *req,
                               FAR const pnut_alarms_snooze_request_t *in,
                               FAR void *arg);

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct pnut_alarms_handlers_s g_alarms_handlers =
{
  .set    = alarms_set,
  .cancel = alarms_cancel,
  .list   = alarms_list,
  .stop   = alarms_end_ring,
  .snooze = alarms_snooze_ring,
};

static FAR const char * const g_alarms_whats[] =
{
  "due", "snoozed", "stopped", "missed"
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: alarms_now, alarms_zone
 ****************************************************************************/

static int alarms_now(FAR struct alarms_s *alarms, FAR struct timespec *ts)
{
  if (alarms->config.gettime != NULL)
    {
      return alarms->config.gettime(alarms->config.clock, ts);
    }

  return clock_gettime(CLOCK_REALTIME, ts) < 0 ? -errno : OK;
}

static FAR const struct pnut_tz_s *alarms_zone(FAR struct alarms_s *alarms)
{
  FAR const struct pnut_tz_s *tz = NULL;

  if (alarms->config.zone != NULL)
    {
      tz = alarms->config.zone(alarms->config.clock);
    }

  return tz != NULL ? tz : &alarms->utc;
}

/****************************************************************************
 * Name: alarms_event
 *
 * Description:
 *   The store's word: to the program's poster, then on the alarm topic.
 *   Names and ids only in the log; the label, the owner's text, at debug.
 *
 ****************************************************************************/

static void alarms_event(FAR void *arg, FAR const pnut_alarm_t *alarm,
                         uint8_t what, int64_t due)
{
  FAR struct alarms_s *alarms = arg;
  pnut_alarm_event_t msg;
  int ret;

  pnut_log(&alarms->module, PNUT_LOG_INFO, "%s %" PRIu32 ": %s",
           alarm->app, alarm->id,
           what < sizeof(g_alarms_whats) / sizeof(g_alarms_whats[0]) ?
           g_alarms_whats[what] : "?");
  pnut_log(&alarms->module, PNUT_LOG_DEBUG, "%s %" PRIu32 ": \"%s\"",
           alarm->app, alarm->id, alarm->label);

  if (alarms->config.event != NULL)
    {
      alarms->config.event(alarms->config.event_arg, alarm, what, due);
    }

  if (alarms->events == NULL)
    {
      return;
    }

  memset(&msg, 0, sizeof(msg));
  msg.what  = (pnut_alarm_event_what_t)what;
  msg.id    = alarm->id;
  msg.kind  = alarm->kind;
  msg.due   = due;
  msg.until = alarm->until;
  msg.seq   = ++alarms->seq;
  strlcpy(msg.app, alarm->app, sizeof(msg.app));
  strlcpy(msg.label, alarm->label, sizeof(msg.label));

  ret = pnut_alarm_event_publish(alarms->events, &msg);
  if (ret < 0)
    {
      pnut_log(&alarms->module, PNUT_LOG_WARNING, "Cannot publish: %d",
               ret);
    }
}

/****************************************************************************
 * Name: alarms_save
 *
 * Description:
 *   Write the file on a worker after a change: the content encoded on the
 *   loop, the write and its rename on the worker.  One asked for while one
 *   runs is written after it.
 *
 ****************************************************************************/

static void alarms_save(FAR struct alarms_s *alarms);

static void alarms_save_run(FAR void *arg)
{
  FAR struct alarms_save_s *save = arg;

  save->ret = alarms_write(save->path, save->buf, (size_t)save->len);
  __atomic_store_n(&save->finished, true, __ATOMIC_RELEASE);
}

static void alarms_save_done(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct alarms_s *alarms =
    (FAR struct alarms_s *)((FAR char *)arg -
                            offsetof(struct alarms_s, save));

  alarms->save_running = false;
  free(alarms->save.buf);
  alarms->save.buf = NULL;
  if (alarms->save.ret < 0)
    {
      /* Kept until a restart; written with the next change */

      pnut_log(&alarms->module, PNUT_LOG_WARNING, "Cannot write %s: %d",
               alarms->save.path, alarms->save.ret);
      alarms->store.changed = true;
    }

  if (alarms->save_again)
    {
      alarms->save_again = false;
      alarms_save(alarms);
    }
}

static void alarms_save(FAR struct alarms_s *alarms)
{
  FAR struct alarms_save_s *save = &alarms->save;
  size_t size;
  int ret;

  if (alarms->config.path == NULL || !alarms->store.changed)
    {
      return;
    }

  if (alarms->save_running)
    {
      alarms->save_again = true;
      return;
    }

  size = alarms_file_max(&alarms->store);
  save->buf = malloc(size);
  if (save->buf == NULL)
    {
      pnut_log(&alarms->module, PNUT_LOG_WARNING, "No memory to write");
      return;
    }

  save->len  = alarms_encode(&alarms->store, save->buf, size);
  save->path = alarms->config.path;
  save->ret  = OK;
  __atomic_store_n(&save->finished, false, __ATOMIC_RELAXED);
  ret = save->len < 0 ? save->len :
        pnut_job_submit(alarms->module.loop, alarms_save_run,
                        alarms_save_done, save);
  if (ret < 0)
    {
      pnut_log(&alarms->module, PNUT_LOG_WARNING, "Not written now: %d",
               ret);
      free(save->buf);
      save->buf = NULL;
      return;
    }

  alarms->store.changed = false;
  alarms->save_running  = true;
}

/****************************************************************************
 * Name: alarms_save_now
 *
 * Description:
 *   The file written as the module stops, on the loop, after a write still
 *   on a worker; none if that one has not ended in a while.
 *
 ****************************************************************************/

static void alarms_save_now(FAR struct alarms_s *alarms)
{
  FAR uint8_t *buf;
  size_t size;
  int waited;
  int len;
  int ret;

  for (waited = 0;
       alarms->save_running && waited < ALARMS_STOP_WAIT_MS &&
       !__atomic_load_n(&alarms->save.finished, __ATOMIC_ACQUIRE);
       waited += 10)
    {
      usleep(10000);
    }

  if (alarms->save_running &&
      !__atomic_load_n(&alarms->save.finished, __ATOMIC_ACQUIRE))
    {
      pnut_log(&alarms->module, PNUT_LOG_ERROR,
               "A write still waits: not written as the alarms stop");
      return;
    }

  /* A write that ended: its done handler will not run any more */

  if (alarms->save_running)
    {
      if (alarms->save.ret < 0)
        {
          alarms->store.changed = true;
        }

      free(alarms->save.buf);
      alarms->save.buf     = NULL;
      alarms->save_running = false;
    }

  if (alarms->config.path == NULL || !alarms->store.changed)
    {
      return;
    }

  size = alarms_file_max(&alarms->store);
  buf  = malloc(size);
  if (buf == NULL)
    {
      return;
    }

  len = alarms_encode(&alarms->store, buf, size);
  ret = len < 0 ? len : alarms_write(alarms->config.path, buf, len);
  free(buf);
  if (ret < 0)
    {
      pnut_log(&alarms->module, PNUT_LOG_WARNING, "Cannot write %s: %d",
               alarms->config.path, ret);
      return;
    }

  alarms->store.changed = false;
}

/****************************************************************************
 * Name: alarms_load
 ****************************************************************************/

static void alarms_load(FAR struct alarms_s *alarms)
{
  FAR uint8_t *buf;
  size_t size;
  int n;

  if (alarms->config.path == NULL)
    {
      return;
    }

  size = alarms_file_max(&alarms->store);
  buf  = malloc(size);
  if (buf == NULL)
    {
      pnut_log(&alarms->module, PNUT_LOG_ERROR, "No memory to read");
      return;
    }

  n = alarms_read(alarms->config.path, buf, size);
  if (n >= 0)
    {
      n = alarms_decode(&alarms->store, buf, (size_t)n);
    }

  free(buf);
  if (n == -ENOENT)
    {
      return;
    }

  if (n < 0)
    {
      pnut_log(&alarms->module, PNUT_LOG_WARNING, "Cannot read %s: %d",
               alarms->config.path, n);
      return;
    }

  pnut_log(&alarms->module, PNUT_LOG_INFO, "%d alarms", n);
}

/****************************************************************************
 * Name: alarms_buzz
 *
 * Description:
 *   Haptics' alarm effect while one rings, which repeats until stopped
 *   (RFC 0033); stopped when none rings.
 *
 ****************************************************************************/

static void alarms_buzzed(FAR struct pnut_haptics_client_s *client,
                          int status, FAR const pnut_haptics_reply_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct alarms_s *alarms = arg;

  if (status == PNUT_STATUS_OK)
    {
      return;
    }

  alarms->buzzing = false;
  if (err != NULL && err->code == PNUT_HAPTICS_ERROR_CODE_NO_MOTOR)
    {
      if (!alarms->no_motor)
        {
          pnut_log(&alarms->module, PNUT_LOG_WARNING,
                   "No motor to vibrate");
        }

      alarms->no_motor = true;
      return;
    }

  pnut_log(&alarms->module, PNUT_LOG_WARNING, "Haptics: status %d",
           status);
}

static void alarms_stilled(FAR struct pnut_haptics_client_s *client,
                           int status, FAR const pnut_haptics_reply_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
}

static void alarms_buzz(FAR struct alarms_s *alarms)
{
  pnut_haptics_effect_request_t effect;
  pnut_haptics_stop_request_t stop;
  bool ringing = alarms_ringing(&alarms->store);
  int ret;

  if (!alarms->haptics_open || ringing == alarms->buzzing)
    {
      return;
    }

  if (ringing)
    {
      memset(&effect, 0, sizeof(effect));
      effect.effect = PNUT_HAPTICS_EFFECT_NAME_HAPTICS_EFFECT_ALARM;
      effect.use    = PNUT_HAPTICS_USE_HAPTICS_USE_ALARM;
      ret = pnut_haptics_effect(&alarms->haptics, &effect, 0,
                                alarms_buzzed, alarms);
    }
  else
    {
      memset(&stop, 0, sizeof(stop));
      stop.use = PNUT_HAPTICS_USE_HAPTICS_USE_ALARM;
      ret = pnut_haptics_stop(&alarms->haptics, &stop, 0, alarms_stilled,
                              alarms);
    }

  /* Not connected: asked once Haptics is there */

  if (ret >= 0)
    {
      alarms->buzzing = ringing;
    }
  else if (ret != -ENOTCONN)
    {
      pnut_log(&alarms->module, PNUT_LOG_WARNING, "Cannot ask Haptics: %d",
               ret);
    }
}

static void alarms_haptics(FAR struct pnut_haptics_client_s *client,
                           bool connected, FAR void *arg)
{
  FAR struct alarms_s *alarms = arg;

  /* Haptics started again, or for the first time: what it plays is
   * unknown, so asked afresh
   */

  alarms->buzzing = false;
  if (connected)
    {
      alarms_buzz(alarms);
    }
}

/****************************************************************************
 * Name: alarms_arm, alarms_run
 *
 * Description:
 *   One timer, for the store's next look; the alarms due by now go off,
 *   the file is written, the motor follows, and the timer is armed again.
 *
 ****************************************************************************/

static void alarms_run(FAR struct alarms_s *alarms);

static void alarms_timer(FAR struct pnut_loop_s *loop,
                         FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct alarms_s *alarms = arg;

  alarms->timer = NULL;
  alarms_run(alarms);
}

static void alarms_arm(FAR struct alarms_s *alarms)
{
  struct timespec ts;
  uint32_t delay;
  int64_t wake;
  int ret;

  if (alarms->timer != NULL)
    {
      pnut_timer_cancel(alarms->module.loop, alarms->timer);
      alarms->timer = NULL;
    }

  wake = alarms_wake(&alarms->store);
  if (wake == 0 || alarms_now(alarms, &ts) < 0)
    {
      return;
    }

  delay = alarms_delay(wake, (int64_t)ts.tv_sec, ts.tv_nsec);
  ret = pnut_timer_start(alarms->module.loop, delay, 0, alarms_timer,
                         alarms, &alarms->timer);
  if (ret < 0)
    {
      pnut_log(&alarms->module, PNUT_LOG_ERROR, "No timer: %d", ret);
      alarms->timer = NULL;
    }
}

static void alarms_after(FAR struct alarms_s *alarms)
{
  alarms_save(alarms);
  alarms_buzz(alarms);
  alarms_arm(alarms);
}

static void alarms_run(FAR struct alarms_s *alarms)
{
  struct timespec ts;

  if (alarms_now(alarms, &ts) == OK)
    {
      alarms_due(&alarms->store, alarms_zone(alarms), (int64_t)ts.tv_sec);
    }

  alarms_after(alarms);
}

/****************************************************************************
 * Name: alarms_caller
 *
 * Description:
 *   Who calls: the system UI (or a command typed in a shell of shells,
 *   RFC 0012), or another program, which reaches its own alarms;
 *   -EAGAIN when it cannot be told now, -EPERM for a task of no program.
 *
 ****************************************************************************/

static int alarms_caller(FAR struct alarms_s *alarms,
                         FAR const struct pnut_request_s *req,
                         FAR const char **programp)
{
  FAR const struct alarms_config_s *config = &alarms->config;
  FAR const char *program = NULL;
  int ret;

  *programp = "";
  if (config->who == NULL)
    {
      return ALARMS_UI;
    }

  ret = config->who(config->identity, req->pid, &program);
  if (ret == -EAGAIN)
    {
      return -EAGAIN;
    }

  if (ret == -ESRCH && config->origin != NULL && config->shells != NULL &&
      config->shells[0] != '\0' &&
      config->origin(config->identity, req->pid, &program) == OK &&
      program != NULL && programs_listed(config->shells, program))
    {
      return ALARMS_UI;
    }

  if (ret < 0 || program == NULL)
    {
      return -EPERM;
    }

  *programp = program;
  return strcmp(program, "ui") == 0 ? ALARMS_UI : ALARMS_APP;
}

/* The app a call is for: an app's own (named or not), any for the system
 * UI (empty if it names none)
 */

static int alarms_target(FAR struct alarms_s *alarms,
                         FAR const struct pnut_request_s *req,
                         FAR const char *app, FAR const char **targetp)
{
  FAR const char *program;
  int caller;

  caller = alarms_caller(alarms, req, &program);
  if (caller < 0)
    {
      return caller;
    }

  if (caller == ALARMS_APP)
    {
      if (app[0] != '\0' && strcmp(app, program) != 0)
        {
          return -EPERM;
        }

      app = program;
    }

  *targetp = app;
  return caller;
}

/* An error answer: the status and the detail for what the store said */

static void alarms_fail(FAR struct pnut_alarms_server_s *server,
                        FAR const struct pnut_request_s *req, int ret)
{
  int status = PNUT_STATUS_INTERNAL;
  uint32_t code = 0;

  switch (ret)
    {
      case -EAGAIN:
        status = PNUT_STATUS_UNAVAILABLE;
        break;

      case -EPERM:
        status = PNUT_STATUS_DENIED;
        break;

      case -EINVAL:
        status = PNUT_STATUS_INVALID;
        break;

      case -ERANGE:
        status = PNUT_STATUS_INVALID;
        code   = PNUT_ALARMS_ERROR_CODE_PAST;
        break;

      case -ENOSPC:
      case -ENOMEM:
        status = PNUT_STATUS_UNAVAILABLE;
        code   = PNUT_ALARMS_ERROR_CODE_FULL;
        break;

      case -ENOENT:
        status = PNUT_STATUS_NOTFOUND;
        code   = PNUT_ALARMS_ERROR_CODE_NOT_FOUND;
        break;

      case -EALREADY:
        status = PNUT_STATUS_INVALID;
        code   = PNUT_ALARMS_ERROR_CODE_NOT_RINGING;
        break;

      case -EBUSY:
        status = PNUT_STATUS_INVALID;
        code   = PNUT_ALARMS_ERROR_CODE_NO_SNOOZE;
        break;

      default:
        break;
    }

  pnut_alarms_fail(server, req, status, code, NULL);
}

/****************************************************************************
 * Name: alarms_set
 ****************************************************************************/

static void alarms_set(FAR struct pnut_alarms_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_alarm_t *in, FAR void *arg)
{
  FAR struct alarms_s *alarms = arg;
  FAR const char *app;
  struct timespec ts;
  pnut_alarm_t alarm;
  int ret;

  ret = alarms_target(alarms, req, in->app, &app);
  if (ret >= 0)
    {
      ret = alarms_now(alarms, &ts);
    }

  if (ret >= 0)
    {
      alarm = *in;
      strlcpy(alarm.app, app, sizeof(alarm.app));
      ret = alarms_put(&alarms->store, &alarm, alarms_zone(alarms),
                       (int64_t)ts.tv_sec);
    }

  if (ret < 0)
    {
      alarms_fail(server, req, ret);
      return;
    }

  pnut_log(&alarms->module, PNUT_LOG_DEBUG, "%s %" PRIu32 " set", app,
           in->id);
  pnut_alarms_set_reply(server, req, PNUT_STATUS_OK, NULL);

  /* One set a little late goes off now */

  alarms_run(alarms);
}

/****************************************************************************
 * Name: alarms_cancel
 ****************************************************************************/

static void alarms_cancel(FAR struct pnut_alarms_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_alarms_id_request_t *in,
                          FAR void *arg)
{
  FAR struct alarms_s *alarms = arg;
  FAR const char *app;
  int ret;

  ret = alarms_target(alarms, req, in->app, &app);
  if (ret >= 0)
    {
      ret = app[0] == '\0' ? -EINVAL :
            alarms_remove(&alarms->store, app, in->id);
    }

  if (ret < 0)
    {
      alarms_fail(server, req, ret);
      return;
    }

  pnut_log(&alarms->module, PNUT_LOG_DEBUG, "%s %" PRIu32 " removed", app,
           in->id);
  pnut_alarms_cancel_reply(server, req, PNUT_STATUS_OK, NULL);
  alarms_after(alarms);
}

/****************************************************************************
 * Name: alarms_list
 *
 * Description:
 *   A page of the alarms after the cursor (app, id), of an app or every
 *   app's.
 *
 ****************************************************************************/

static void alarms_list(FAR struct pnut_alarms_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_alarms_list_request_t *in,
                        FAR void *arg)
{
  FAR struct alarms_s *alarms = arg;
  FAR pnut_alarms_page_t *page = &alarms->page;
  FAR const pnut_alarm_t *alarm;
  FAR const char *app;
  uint16_t i;
  int ret;

  ret = alarms_target(alarms, req, in->app, &app);
  if (ret < 0)
    {
      alarms_fail(server, req, ret);
      return;
    }

  memset(page, 0, sizeof(*page));
  for (i = 0; i < alarms->store.count; i++)
    {
      alarm = &alarms->store.alarms[i];
      if ((app[0] != '\0' && strcmp(alarm->app, app) != 0) ||
          strcmp(alarm->app, in->after_app) < 0 ||
          (strcmp(alarm->app, in->after_app) == 0 &&
           alarm->id <= in->after_id))
        {
          continue;
        }

      if (page->alarms_count == sizeof(page->alarms) /
                                sizeof(page->alarms[0]))
        {
          page->more = true;
          break;
        }

      page->alarms[page->alarms_count++] = *alarm;
    }

  pnut_alarms_list_reply(server, req, PNUT_STATUS_OK, page);
}

/****************************************************************************
 * Name: alarms_end_ring
 *
 * Description:
 *   Stop: the system UI's, or the alarm's app's.  The system UI naming no
 *   app stops every one that rings or is snoozed.
 *
 ****************************************************************************/

static void alarms_end_ring(FAR struct pnut_alarms_server_s *server,
                            FAR const struct pnut_request_s *req,
                            FAR const pnut_alarms_id_request_t *in,
                            FAR void *arg)
{
  FAR struct alarms_s *alarms = arg;
  FAR const char *app;
  int ret;

  ret = alarms_target(alarms, req, in->app, &app);
  if (ret >= 0)
    {
      ret = app[0] == '\0' && in->id != 0 ? -EINVAL :
            alarms_stop(&alarms->store, app[0] != '\0' ? app : NULL,
                        in->id);
      ret = ret == 0 ? -EALREADY : ret;
    }

  if (ret < 0)
    {
      alarms_fail(server, req, ret);
      return;
    }

  pnut_alarms_stop_reply(server, req, PNUT_STATUS_OK, NULL);
  alarms_after(alarms);
}

/****************************************************************************
 * Name: alarms_snooze_ring
 *
 * Description:
 *   Snooze: the system UI's.
 *
 ****************************************************************************/

static void alarms_snooze_ring(FAR struct pnut_alarms_server_s *server,
                               FAR const struct pnut_request_s *req,
                               FAR const pnut_alarms_snooze_request_t *in,
                               FAR void *arg)
{
  FAR struct alarms_s *alarms = arg;
  FAR const char *app;
  struct timespec ts;
  int ret;

  ret = alarms_target(alarms, req, in->app, &app);
  if (ret == ALARMS_APP)
    {
      ret = -EPERM;
    }
  else if (ret >= 0)
    {
      ret = app[0] == '\0' || in->minutes > 60 ? -EINVAL :
            alarms_now(alarms, &ts);
    }

  if (ret >= 0)
    {
      ret = alarms_snooze(&alarms->store, app, in->id, in->minutes,
                          (int64_t)ts.tv_sec);

      /* The store's -EPERM is no snooze left, not the caller's */

      ret = ret == -EPERM ? -EBUSY : ret;
    }

  if (ret < 0)
    {
      alarms_fail(server, req, ret);
      return;
    }

  pnut_alarms_snooze_reply(server, req, PNUT_STATUS_OK, NULL);
  alarms_after(alarms);
}

/****************************************************************************
 * Name: alarms_start
 ****************************************************************************/

static void alarms_stop_module(FAR struct pnut_module_s *module,
                               FAR struct pnut_loop_s *loop);

static int alarms_start(FAR struct pnut_module_s *module,
                        FAR struct pnut_loop_s *loop)
{
  FAR struct alarms_s *alarms = (FAR struct alarms_s *)module;
  int ret;

  alarms_load(alarms);

  ret = pnut_alarm_event_advertise(loop, &alarms->events);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_WARNING, "No alarm topic: %d", ret);
      alarms->events = NULL;
    }

  if (alarms->config.haptics != NULL)
    {
      ret = pnut_haptics_connect(loop, alarms->config.haptics,
                                 alarms_haptics, alarms,
                                 &alarms->haptics);
      if (ret < 0)
        {
          pnut_log(module, PNUT_LOG_WARNING, "No Haptics: %d", ret);
        }
      else
        {
          alarms->haptics_open = true;
        }
    }

  ret = pnut_alarms_serve(loop, ALARMS_SERVICE, 0, &g_alarms_handlers,
                          alarms, &alarms->server);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_ERROR, "Cannot serve: %d", ret);
      alarms_stop_module(module, loop);
      return ret;
    }

  alarms->serving = true;
  alarms->started = true;

  /* What came due while the program was not running: up to 15 minutes
   * late it goes off, older is missed
   */

  alarms_run(alarms);
  pnut_module_ready(module);
  return OK;
}

/****************************************************************************
 * Name: alarms_stop_module
 ****************************************************************************/

static void alarms_stop_module(FAR struct pnut_module_s *module,
                               FAR struct pnut_loop_s *loop)
{
  FAR struct alarms_s *alarms = (FAR struct alarms_s *)module;
  pnut_haptics_stop_request_t stop;

  alarms->started = false;
  if (alarms->timer != NULL)
    {
      pnut_timer_cancel(loop, alarms->timer);
      alarms->timer = NULL;
    }

  alarms_save_now(alarms);

  if (alarms->serving)
    {
      pnut_alarms_close(&alarms->server);
      alarms->serving = false;
    }

  /* The motor stops with the program; a ring kept rings again at its
   * start
   */

  if (alarms->haptics_open)
    {
      if (alarms->buzzing)
        {
          memset(&stop, 0, sizeof(stop));
          stop.use = PNUT_HAPTICS_USE_HAPTICS_USE_ALARM;
          pnut_haptics_stop(&alarms->haptics, &stop, 0, alarms_stilled,
                            alarms);
          alarms->buzzing = false;
        }

      pnut_haptics_disconnect(&alarms->haptics);
      alarms->haptics_open = false;
    }

  pnut_topic_unadvertise(alarms->events);
  alarms->events = NULL;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: alarms_init, alarms_deinit
 ****************************************************************************/

int alarms_init(FAR struct alarms_s *alarms,
                FAR const struct alarms_config_s *config)
{
  memset(alarms, 0, sizeof(*alarms));
  alarms->config       = *config;
  alarms->module.name  = "alarms";
  alarms->module.start = alarms_start;
  alarms->module.stop  = alarms_stop_module;
  pnut_tz_parse("UTC0", &alarms->utc);
  return alarms_store_init(&alarms->store, config->max, alarms_event,
                           alarms);
}

void alarms_deinit(FAR struct alarms_s *alarms)
{
  alarms_store_deinit(&alarms->store);
}

/****************************************************************************
 * Name: alarms_changed
 ****************************************************************************/

void alarms_changed(FAR struct alarms_s *alarms, int64_t step)
{
  struct timespec ts;

  if (!alarms->started || alarms_now(alarms, &ts) < 0)
    {
      return;
    }

  alarms_clock(&alarms->store, step, alarms_zone(alarms),
               (int64_t)ts.tv_sec);
  alarms_run(alarms);
}
