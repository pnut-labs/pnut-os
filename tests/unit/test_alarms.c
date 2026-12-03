/****************************************************************************
 * pnut-os/tests/unit/test_alarms.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Time's alarms' module (alarms.c) on a clock of the test's, which runs
 * as the computer's does from a made-up start and steps when the test
 * says: who may do what, an alarm that rings on its timer with Haptics'
 * alarm effect (a fake Haptics) and is stopped and snoozed, the timer
 * armed again when Time tells of a step, the file across a restart with
 * the late window, and the program's poster told of each event.  The
 * apps and labels are made up.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/timer.h>
#include <pnut/topic.h>

#include "alarms.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Friday 23 October 2026, 12:00 UTC: the test's clock starts there, in
 * UTC
 */

#define T0       1792756800

#define CLOCK    "org.pnut.clock"
#define CAL      "org.pnut.calendar"

#define EVENTS   16

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct alarm_test_s;
typedef CODE bool (*alarm_step_t)(FAR struct alarm_test_s *t);

struct alarm_test_s
{
  FAR struct pnut_loop_s *loop;
  struct alarms_s alarms;
  struct pnut_module_s module;
  struct pnut_alarms_client_s client;
  struct pnut_alarm_event_reader_s reader;
  struct pnut_haptics_server_s haptics;
  bool connected;
  bool waiting;                   /* A call not answered yet */
  char dir[64];
  char path[80];
  uint16_t max;

  /* The clock: the computer's since start, from base, plus offset */

  struct timespec start;
  int64_t base;
  int64_t offset;

  /* Who calls */

  FAR const char *program;        /* NULL: no program */
  int who_ret;
  bool shell;                     /* A task of no program is the shell's */

  /* What came back */

  int status;
  uint32_t code;                  /* The error's detail */
  pnut_alarms_page_t page;
  int nevents;
  pnut_alarm_event_t events[EVENTS];
  int effects;                    /* Haptics' alarm effects asked */
  int stops;                      /* Haptics' alarm stops asked */

  /* What the program's poster was told, and a time for the alarms set */

  int told;
  uint8_t told_what[EVENTS];
  pnut_alarm_t told_alarms[EVENTS];
  int64_t at;

  alarm_step_t steps;
  int step;
  int last;                       /* The step that ends the run */
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int64_t test_now(FAR struct alarm_test_s *t, FAR long *nsec)
{
  struct timespec ts;
  int64_t ns;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  ns = ((int64_t)ts.tv_sec - t->start.tv_sec) * 1000000000 +
       (ts.tv_nsec - t->start.tv_nsec);
  if (nsec != NULL)
    {
      *nsec = (long)(ns % 1000000000);
    }

  return t->base + t->offset + ns / 1000000000;
}

static int test_gettime(FAR void *arg, FAR struct timespec *ts)
{
  FAR struct alarm_test_s *t = arg;
  long nsec;

  ts->tv_sec  = (time_t)test_now(t, &nsec);
  ts->tv_nsec = nsec;
  return 0;
}

static int test_who(FAR void *arg, pid_t pid, FAR const char **programp)
{
  FAR struct alarm_test_s *t = arg;

  if (t->who_ret < 0)
    {
      return t->who_ret;
    }

  if (t->program == NULL)
    {
      return -ESRCH;
    }

  *programp = t->program;
  return 0;
}

static int test_origin(FAR void *arg, pid_t pid, FAR const char **programp)
{
  FAR struct alarm_test_s *t = arg;

  *programp = t->shell ? "nsh" : "ui";
  return 0;
}

/* The answers */

static void test_answer(FAR struct alarm_test_s *t, int status,
                        FAR const pnut_error_t *err)
{
  t->status  = status;
  t->code    = err != NULL ? err->code : 0;
  t->waiting = false;
}

static void test_done(FAR struct pnut_alarms_client_s *client, int status,
                      FAR const pnut_alarms_reply_t *out,
                      FAR const pnut_error_t *err, FAR void *arg)
{
  test_answer(arg, status, err);
}

static void test_listed(FAR struct pnut_alarms_client_s *client,
                        int status, FAR const pnut_alarms_page_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct alarm_test_s *t = arg;

  memset(&t->page, 0, sizeof(t->page));
  if (out != NULL)
    {
      t->page = *out;
    }

  test_answer(t, status, err);
}

static void test_connected(FAR struct pnut_alarms_client_s *client,
                           bool connected, FAR void *arg)
{
  FAR struct alarm_test_s *t = arg;

  t->connected = connected;
}

static void test_event(FAR struct pnut_alarm_event_reader_s *reader,
                       FAR const pnut_alarm_event_t *msg, FAR void *arg)
{
  FAR struct alarm_test_s *t = arg;

  assert_true(t->nevents < EVENTS);
  t->events[t->nevents++] = *msg;
}

/* The program's poster, told of each event as it happens */

static void test_told(FAR void *arg, FAR const pnut_alarm_t *alarm,
                      uint8_t what, int64_t due)
{
  FAR struct alarm_test_s *t = arg;

  assert_true(t->told < EVENTS);
  t->told_what[t->told]   = what;
  t->told_alarms[t->told] = *alarm;
  t->told++;
}

/* The fake Haptics */

static void test_effect(FAR struct pnut_haptics_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_haptics_effect_request_t *in,
                        FAR void *arg)
{
  FAR struct alarm_test_s *t = arg;

  assert_int_equal(in->effect,
                   PNUT_HAPTICS_EFFECT_NAME_HAPTICS_EFFECT_ALARM);
  assert_int_equal(in->use, PNUT_HAPTICS_USE_HAPTICS_USE_ALARM);
  t->effects++;
  pnut_haptics_effect_reply(server, req, PNUT_STATUS_OK, NULL);
}

static void test_stop_effect(FAR struct pnut_haptics_server_s *server,
                             FAR const struct pnut_request_s *req,
                             FAR const pnut_haptics_stop_request_t *in,
                             FAR void *arg)
{
  FAR struct alarm_test_s *t = arg;

  assert_int_equal(in->use, PNUT_HAPTICS_USE_HAPTICS_USE_ALARM);
  t->stops++;
  pnut_haptics_stop_reply(server, req, PNUT_STATUS_OK, NULL);
}

static const struct pnut_haptics_handlers_s g_test_haptics =
{
  .effect = test_effect,
  .stop   = test_stop_effect,
};

/* Calls */

static pnut_alarm_t test_alarm(FAR const char *app, uint32_t id)
{
  pnut_alarm_t a;

  memset(&a, 0, sizeof(a));
  strlcpy(a.app, app, sizeof(a.app));
  strlcpy(a.label, "Gym", sizeof(a.label));
  a.id = id;
  a.on = true;
  return a;
}

static void test_set(FAR struct alarm_test_s *t,
                     FAR const pnut_alarm_t *a)
{
  t->waiting = true;
  assert_int_equal(pnut_alarms_set(&t->client, a, 0, test_done, t), 0);
}

/* A wall-time alarm, minutes from now (whole minutes of the clock) */

static void test_set_in(FAR struct alarm_test_s *t, FAR const char *app,
                        uint32_t id, int minutes)
{
  pnut_alarm_t a = test_alarm(app, id);

  a.minute = (uint32_t)((test_now(t, NULL) / 60 + minutes) % 1440);
  test_set(t, &a);
}

static void test_id_call(FAR struct alarm_test_s *t, int method,
                         FAR const char *app, uint32_t id)
{
  pnut_alarms_id_request_t req;

  memset(&req, 0, sizeof(req));
  strlcpy(req.app, app, sizeof(req.app));
  req.id     = id;
  t->waiting = true;
  assert_int_equal(method == 0 ?
                   pnut_alarms_cancel(&t->client, &req, 0, test_done, t) :
                   pnut_alarms_stop(&t->client, &req, 0, test_done, t), 0);
}

static void test_cancel(FAR struct alarm_test_s *t, FAR const char *app,
                        uint32_t id)
{
  test_id_call(t, 0, app, id);
}

static void test_stop(FAR struct alarm_test_s *t, FAR const char *app,
                      uint32_t id)
{
  test_id_call(t, 1, app, id);
}

static void test_list(FAR struct alarm_test_s *t, FAR const char *app)
{
  pnut_alarms_list_request_t req;

  memset(&req, 0, sizeof(req));
  strlcpy(req.app, app, sizeof(req.app));
  t->waiting = true;
  assert_int_equal(pnut_alarms_list(&t->client, &req, 0, test_listed, t),
                   0);
}

static void test_snooze(FAR struct alarm_test_s *t, FAR const char *app,
                        uint32_t id, uint32_t minutes)
{
  pnut_alarms_snooze_request_t req;

  memset(&req, 0, sizeof(req));
  strlcpy(req.app, app, sizeof(req.app));
  req.id      = id;
  req.minutes = minutes;
  t->waiting  = true;
  assert_int_equal(pnut_alarms_snooze(&t->client, &req, 0, test_done, t),
                   0);
}

/* A notify alarm of the caller's own, at an instant */

static void test_notify(FAR struct alarm_test_s *t, uint32_t id,
                        int64_t at)
{
  pnut_alarm_t a = test_alarm("", id);

  a.kind = PNUT_ALARM_KIND_NOTIFY;
  a.at   = at;
  strlcpy(a.channel, "reminders", sizeof(a.channel));
  test_set(t, &a);
}

/* The last event, if it is what */

static bool test_saw(FAR struct alarm_test_s *t, int what, uint32_t id)
{
  return t->nevents > 0 && t->events[t->nevents - 1].what == what &&
         t->events[t->nevents - 1].id == id;
}

/* The loop: steps every 50 ms while no call waits */

static void test_tick(FAR struct pnut_loop_s *loop,
                      FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct alarm_test_s *t = arg;

  if (!t->connected || t->waiting)
    {
      return;
    }

  if (t->step == t->last)
    {
      pnut_loop_stop(loop, 0);
      return;
    }

  if (t->steps(t))
    {
      t->step++;
    }
}

static void test_timeout(FAR struct pnut_loop_s *loop,
                         FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_loop_stop(loop, 0);
}

static int test_start(FAR struct pnut_module_s *module,
                      FAR struct pnut_loop_s *loop)
{
  FAR struct alarm_test_s *t = (FAR struct alarm_test_s *)
    ((FAR uint8_t *)module - offsetof(struct alarm_test_s, module));

  assert_int_equal(pnut_haptics_serve(loop, "haptics", 0, &g_test_haptics,
                                      t, &t->haptics), 0);
  assert_int_equal(pnut_alarm_event_subscribe(loop, test_event, t,
                                              &t->reader), 0);
  assert_int_equal(pnut_alarms_connect(loop, ALARMS_SERVICE,
                                       test_connected, t, &t->client), 0);
  assert_int_equal(pnut_timer_start(loop, 50, 50, test_tick, t, NULL), 0);
  pnut_module_ready(module);
  return 0;
}

static void test_stop_module(FAR struct pnut_module_s *module,
                             FAR struct pnut_loop_s *loop)
{
  FAR struct alarm_test_s *t = (FAR struct alarm_test_s *)
    ((FAR uint8_t *)module - offsetof(struct alarm_test_s, module));

  pnut_alarms_disconnect(&t->client);
  pnut_alarm_event_unsubscribe(&t->reader);
  pnut_haptics_close(&t->haptics);
}

/* One run: the test's module (Haptics, the topic's reader, the client),
 * then the alarms; up to 10 s
 */

static void test_run(FAR struct alarm_test_s *t, alarm_step_t steps,
                     int last)
{
  struct pnut_loop_config_s config;
  struct alarms_config_s aconfig;

  pnut_loop_defaults(&config);
  config.rundir = t->dir;
  assert_int_equal(pnut_loop_create(&config, &t->loop), 0);

  memset(&t->module, 0, sizeof(t->module));
  t->module.name  = "test";
  t->module.start = test_start;
  t->module.stop  = test_stop_module;
  assert_int_equal(pnut_module_add(t->loop, &t->module), 0);

  memset(&aconfig, 0, sizeof(aconfig));
  aconfig.path     = t->path;
  aconfig.max      = t->max;
  aconfig.haptics  = "haptics";
  aconfig.who      = test_who;
  aconfig.origin   = test_origin;
  aconfig.identity = t;
  aconfig.shells   = "nsh adbd";
  aconfig.gettime  = test_gettime;
  aconfig.clock    = t;
  aconfig.event    = test_told;
  aconfig.event_arg = t;
  assert_int_equal(alarms_init(&t->alarms, &aconfig), 0);
  assert_int_equal(pnut_module_add(t->loop, &t->alarms.module), 0);

  t->steps     = steps;
  t->step      = 0;
  t->last      = last;
  t->connected = false;
  t->waiting   = false;
  pnut_timer_start(t->loop, 10000, 0, test_timeout, NULL, NULL);
  assert_int_equal(pnut_loop_run(t->loop), 0);

  pnut_loop_destroy(t->loop);
  alarms_deinit(&t->alarms);
  assert_int_equal(t->step, last);
}

static FAR struct alarm_test_s *alarm_test_new(void)
{
  FAR struct alarm_test_s *t = calloc(1, sizeof(*t));
  char cmd[96];

  assert_non_null(t);
  snprintf(t->dir, sizeof(t->dir), "/tmp/pnut-alarms-%d", (int)getpid());
  snprintf(t->path, sizeof(t->path), "%s/kept", t->dir);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", t->dir);
  assert_int_equal(system(cmd), 0);
  assert_int_equal(mkdir(t->dir, 0700), 0);
  clock_gettime(CLOCK_MONOTONIC, &t->start);
  t->base    = T0;
  t->program = CLOCK;
  return t;
}

static void alarm_test_free(FAR struct alarm_test_s *t)
{
  char cmd[96];

  snprintf(cmd, sizeof(cmd), "rm -rf %s", t->dir);
  assert_int_equal(system(cmd), 0);
  free(t);
}

/****************************************************************************
 * Tests
 ****************************************************************************/

/* Who may do what: an app its own alarms; the system UI and the shell any
 * app's; nobody when who cannot tell.  The store's limit is FULL.
 */

static bool test_access_steps(FAR struct alarm_test_s *t)
{
  pnut_alarm_t a;

  switch (t->step)
    {
      case 0:
        a = test_alarm("", 1);
        a.minute = 7 * 60;
        a.days   = 0x1f;
        test_set(t, &a);
        return true;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        a = test_alarm(CAL, 1);
        test_set(t, &a);
        return true;

      case 2:
        assert_int_equal(t->status, PNUT_STATUS_DENIED);
        test_list(t, "");
        return true;

      case 3:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->page.alarms_count, 1);
        assert_string_equal(t->page.alarms[0].app, CLOCK);
        assert_int_equal(t->page.alarms[0].next, T0 + 86400 * 3 - 5 * 3600);
        assert_false(t->page.more);
        t->program = CAL;
        test_cancel(t, CLOCK, 1);
        return true;

      case 4:
        assert_int_equal(t->status, PNUT_STATUS_DENIED);
        test_cancel(t, "", 1);
        return true;

      case 5:
        assert_int_equal(t->status, PNUT_STATUS_NOTFOUND);
        assert_int_equal(t->code, PNUT_ALARMS_ERROR_CODE_NOT_FOUND);
        test_snooze(t, CAL, 1, 5);
        return true;

      case 6:
        assert_int_equal(t->status, PNUT_STATUS_DENIED);
        t->who_ret = -EAGAIN;
        test_list(t, "");
        return true;

      case 7:
        assert_int_equal(t->status, PNUT_STATUS_UNAVAILABLE);
        t->who_ret = 0;
        t->program = "ui";
        a = test_alarm(CAL, 2);
        a.at   = T0 + 7200;
        a.kind = PNUT_ALARM_KIND_NOTIFY;
        test_set(t, &a);
        return true;

      case 8:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        a = test_alarm(CAL, 3);
        a.at = T0 + 7200;
        test_set(t, &a);
        return true;

      case 9:
        assert_int_equal(t->status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(t->code, PNUT_ALARMS_ERROR_CODE_FULL);
        a = test_alarm(CAL, 2);
        a.at = T0 - 3600;
        test_set(t, &a);
        return true;

      case 10:
        assert_int_equal(t->status, PNUT_STATUS_INVALID);
        assert_int_equal(t->code, PNUT_ALARMS_ERROR_CODE_PAST);
        test_list(t, "");
        return true;

      case 11:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->page.alarms_count, 2);
        assert_string_equal(t->page.alarms[0].app, CAL);
        assert_string_equal(t->page.alarms[1].app, CLOCK);
        test_snooze(t, CLOCK, 1, 5);
        return true;

      case 12:
        assert_int_equal(t->status, PNUT_STATUS_INVALID);
        assert_int_equal(t->code, PNUT_ALARMS_ERROR_CODE_NOT_RINGING);

        /* A command typed in the developer's shell; then not a shell */

        t->program = NULL;
        t->shell   = true;
        test_cancel(t, CAL, 0);
        return true;

      case 13:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        t->shell = false;
        test_list(t, "");
        return true;

      case 14:
        assert_int_equal(t->status, PNUT_STATUS_DENIED);
        return true;
    }

  return false;
}

static void test_alarms_access(FAR void **state)
{
  FAR struct alarm_test_s *t = alarm_test_new();

  t->max = 2;
  test_run(t, test_access_steps, 15);
  alarm_test_free(t);
}

/* A timer rings on time, with Haptics' alarm effect; stopped, it is gone
 * and the motor stops.  A wall time an hour away: the clock steps to a
 * second before it, and Time says so: it rings; snoozed by the system
 * UI; the snooze's end comes with a change of the zone; stopped.
 */

static bool test_ring_steps(FAR struct alarm_test_s *t)
{
  pnut_alarm_t a;
  int64_t now;

  switch (t->step)
    {
      case 0:
        a = test_alarm("", 1);
        strlcpy(a.label, "Eggs", sizeof(a.label));
        a.at        = test_now(t, NULL) + 1;
        a.countdown = true;
        test_set(t, &a);
        return true;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        return true;

      case 2:
        if (!test_saw(t, PNUT_ALARM_EVENT_WHAT_DUE, 1))
          {
            return false;
          }

        assert_string_equal(t->events[t->nevents - 1].app, CLOCK);
        assert_string_equal(t->events[t->nevents - 1].label, "Eggs");
        assert_int_equal(t->events[t->nevents - 1].kind,
                         PNUT_ALARM_KIND_RING);
        test_list(t, "");
        return true;

      case 3:
        assert_int_equal(t->page.alarms_count, 1);
        assert_true(t->page.alarms[0].ringing);
        if (t->effects != 1)
          {
            return false;
          }

        test_stop(t, "", 1);
        return true;

      case 4:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        if (!test_saw(t, PNUT_ALARM_EVENT_WHAT_STOPPED, 1) || t->stops != 1)
          {
            return false;
          }

        test_list(t, "");
        return true;

      case 5:
        assert_int_equal(t->page.alarms_count, 0);
        a = test_alarm("", 2);
        a.snooze = 5;
        a.minute = (uint32_t)((test_now(t, NULL) / 60 + 60) % 1440);
        test_set(t, &a);
        return true;

      case 6:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        test_list(t, "");
        return true;

      case 7:
        assert_int_equal(t->page.alarms_count, 1);
        now = test_now(t, NULL);
        t->offset += t->page.alarms[0].next - now - 1;
        alarms_changed(&t->alarms, t->page.alarms[0].next - now - 1);
        return true;

      case 8:
        if (!test_saw(t, PNUT_ALARM_EVENT_WHAT_DUE, 2) || t->effects != 2)
          {
            return false;
          }

        t->program = "ui";
        test_snooze(t, CLOCK, 2, 1);
        return true;

      case 9:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        if (!test_saw(t, PNUT_ALARM_EVENT_WHAT_SNOOZED, 2) || t->stops != 2)
          {
            return false;
          }

        now = test_now(t, NULL);
        assert_in_range(t->events[t->nevents - 1].until, now + 59,
                        now + 60);
        t->offset += 59;
        alarms_changed(&t->alarms, 0);
        return true;

      case 10:
        if (!test_saw(t, PNUT_ALARM_EVENT_WHAT_DUE, 2) || t->effects != 3)
          {
            return false;
          }

        test_stop(t, "", 0);
        return true;

      case 11:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        if (!test_saw(t, PNUT_ALARM_EVENT_WHAT_STOPPED, 2) || t->stops != 3)
          {
            return false;
          }

        test_stop(t, "", 0);
        return true;

      case 12:
        assert_int_equal(t->status, PNUT_STATUS_INVALID);
        assert_int_equal(t->code, PNUT_ALARMS_ERROR_CODE_NOT_RINGING);
        return true;
    }

  return false;
}

static void test_alarms_ring(FAR void **state)
{
  FAR struct alarm_test_s *t = alarm_test_new();

  test_run(t, test_ring_steps, 13);
  alarm_test_free(t);
}

/* The file across a restart: what was set comes back; while the device
 * was off one went 10 minutes late and rings, another 20 and is missed
 */

static bool test_before_steps(FAR struct alarm_test_s *t)
{
  switch (t->step)
    {
      case 0:
        test_set_in(t, "", 1, 10);
        return true;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_OK);

        /* 12:00 has come: tomorrow's */

        test_set_in(t, "", 2, 0);
        return true;

      case 2:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        t->program = CAL;
        test_set_in(t, "", 3, 20);
        return true;

      case 3:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        return true;
    }

  return false;
}

static bool test_after_steps(FAR struct alarm_test_s *t)
{
  switch (t->step)
    {
      case 0:
        t->program = "ui";
        test_list(t, "");
        return true;

      case 1:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->page.alarms_count, 3);
        assert_string_equal(t->page.alarms[0].app, CAL);
        assert_int_equal(t->page.alarms[0].id, 3);
        assert_true(t->page.alarms[0].ringing);
        assert_string_equal(t->page.alarms[1].app, CLOCK);
        assert_int_equal(t->page.alarms[1].id, 1);
        assert_false(t->page.alarms[1].ringing);
        assert_false(t->page.alarms[1].on);
        assert_in_range(t->page.alarms[1].rang, T0 + 1800, T0 + 1805);
        assert_string_equal(t->page.alarms[2].label, "Gym");
        assert_int_equal(t->page.alarms[2].next, T0 + 86400);
        if (t->effects != 1)
          {
            return false;
          }

        /* As Time started: the one 10 minutes late rings, the one 20
         * minutes late is missed
         */

        assert_int_equal(t->nevents, 2);
        assert_int_equal(t->events[0].what, PNUT_ALARM_EVENT_WHAT_DUE);
        assert_int_equal(t->events[0].id, 3);
        assert_int_equal(t->events[0].due, T0 + 1200);
        assert_true(test_saw(t, PNUT_ALARM_EVENT_WHAT_MISSED, 1));
        assert_int_equal(t->events[1].due, T0 + 600);
        return true;
    }

  return false;
}

static void test_alarms_restart(FAR void **state)
{
  FAR struct alarm_test_s *t = alarm_test_new();
  struct stat st;

  test_run(t, test_before_steps, 4);
  assert_int_equal(t->effects, 0);
  assert_int_equal(stat(t->path, &st), 0);

  /* Off for half an hour */

  t->offset  += 1800;
  t->nevents  = 0;
  t->program  = CLOCK;
  test_run(t, test_after_steps, 2);
  alarm_test_free(t);
}

/* Six notify alarms due at once: the program's poster is told of each,
 * with its channel, as it goes off, though the topic keeps four; gone
 * off, they are not in List.  After a restart, those that came due while
 * the program was not running are told as it starts.
 */

static bool test_told_steps(FAR struct alarm_test_s *t)
{
  int i;

  if (t->step > 0 && t->step != 6)
    {
      assert_int_equal(t->status, PNUT_STATUS_OK);
    }

  if (t->step < 6)
    {
      if (t->step == 0)
        {
          t->at = test_now(t, NULL) + 3;
        }

      test_notify(t, t->step + 1, t->at);
      return true;
    }

  switch (t->step)
    {
      case 6:
        assert_int_equal(t->status, PNUT_STATUS_OK);
        if (t->told < 6)
          {
            return false;
          }

        assert_int_equal(t->told, 6);
        for (i = 0; i < 6; i++)
          {
            assert_int_equal(t->told_what[i], PNUT_ALARM_EVENT_WHAT_DUE);
            assert_int_equal(t->told_alarms[i].id, i + 1);
            assert_string_equal(t->told_alarms[i].app, CAL);
            assert_int_equal(t->told_alarms[i].kind,
                             PNUT_ALARM_KIND_NOTIFY);
            assert_string_equal(t->told_alarms[i].channel, "reminders");
            assert_int_equal(t->told_alarms[i].due, t->at);
          }

        test_list(t, "");
        return true;

      case 7:
        assert_int_equal(t->page.alarms_count, 0);

        /* Two more, in ten minutes */

        t->at = test_now(t, NULL) + 600;
        test_notify(t, 7, t->at);
        return true;

      case 8:
        test_notify(t, 8, t->at);
        return true;

      case 9:
        return true;
    }

  return false;
}

static bool test_told_after_steps(FAR struct alarm_test_s *t)
{
  if (t->told < 2)
    {
      return false;
    }

  assert_int_equal(t->told, 2);
  assert_int_equal(t->told_what[0], PNUT_ALARM_EVENT_WHAT_DUE);
  assert_int_equal(t->told_alarms[0].id, 7);
  assert_int_equal(t->told_what[1], PNUT_ALARM_EVENT_WHAT_DUE);
  assert_int_equal(t->told_alarms[1].id, 8);
  assert_int_equal(t->told_alarms[1].due, t->at);
  return true;
}

static void test_alarms_told(FAR void **state)
{
  FAR struct alarm_test_s *t = alarm_test_new();

  t->program = CAL;
  test_run(t, test_told_steps, 10);

  /* Off for eleven minutes */

  t->offset += 660;
  t->told    = 0;
  test_run(t, test_told_after_steps, 1);
  alarm_test_free(t);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_alarms_access),
    cmocka_unit_test(test_alarms_ring),
    cmocka_unit_test(test_alarms_restart),
    cmocka_unit_test(test_alarms_told),
  };

  return cmocka_run_group_tests_name("alarms", tests, NULL, NULL);
}
