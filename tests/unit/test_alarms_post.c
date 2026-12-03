/****************************************************************************
 * pnut-os/tests/unit/test_alarms_post.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* An alarm's notifications: Time's real alarms, on a clock of the test's
 * in Warsaw's zone, tell the poster of each event, and it posts to a fake
 * Notifications what Clock's alarms need (Clock 5): "Snoozed until",
 * "Missed alarm", and the snoozed one taken back; and what a notify
 * alarm's app needs (Calendar's reminders, Reminders' due alerts): its
 * notification as it goes off, quietly once more than 15 minutes late,
 * carrying when it was due.  What waits for Notifications keeps room for
 * Clock's, and for each app's share, however many reminders come due at
 * once.  Made-up alarms only.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <inttypes.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cmocka.h>

#include <pb_encode.h>

#include <pnut/loop.h>
#include <pnut/timer.h>

#include "pnut/manifest.pb.h"

#include "alarms.h"
#include "alarms_post.h"
#include "notifications.h"
#include "settings.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Friday 23 October 2026, 12:00 UTC: 14:00 in Warsaw, in summer time */

#define T0        1792756800
#define RULE      "CET-1CEST,M3.5.0,M10.5.0/3"
#define CLOCK     "org.pnut.clock"
#define CALENDAR  "org.pnut.calendar"
#define REMINDERS "org.pnut.reminders"
#define SEEN      48

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct step_s
{
  uint32_t at;
  CODE void (*run)(void);
};

/* What the fake Notifications was asked: a post, or a take-back */

struct seen_s
{
  bool cancel;
  pnut_notifications_post_request_t post;
  pnut_notifications_cancel_request_t take;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[] = "/tmp/pnut-alarmspost-XXXXXX";
static char g_path[64];
static FAR struct pnut_loop_s *g_loop;
static FAR struct alarms_s *g_alarms;
static FAR struct alarms_post_s *g_post;
static struct pnut_tz_s g_tz;
static int64_t g_offset;
static struct pnut_notifications_server_s g_notifs;
static bool g_serving;
static FAR struct seen_s *g_seen;
static int g_nseen;
static int g_answer;                      /* The fake's answer to each */

/* The standard error, where the library logs on the computer, caught in a
 * file while a test needs its lines
 */

static FAR FILE *g_catch;
static int g_saved = -1;
static char g_out[16 * 1024];

/* The real Notifications, its Settings, and a client of the system UI's:
 * who calls is not known for the first asks, then g_program
 */

static const struct settings_limits_s g_limits =
{
  .owners    = 4,
  .per_owner = 256,
  .secrets   = 1,
};

static FAR struct settings_s *g_settings;
static FAR struct notifications_s *g_notifications;
static struct pnut_module_s g_test;
static struct pnut_notifications_client_s g_ui;
static FAR const char *g_program;
static int g_unknown;
static int g_status;
static pnut_notifications_page_t g_page;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int fake_gettime(FAR void *arg, FAR struct timespec *ts)
{
  ts->tv_sec  = (time_t)(T0 + g_offset);
  ts->tv_nsec = 0;
  return 0;
}

static FAR const struct pnut_tz_s *fake_zone(FAR void *arg)
{
  return &g_tz;
}

static void fake_post(FAR struct pnut_notifications_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_notifications_post_request_t *in,
                      FAR void *arg)
{
  pnut_notifications_post_reply_t out;

  if (g_nseen < SEEN)
    {
      memset(&g_seen[g_nseen], 0, sizeof(g_seen[0]));
      g_seen[g_nseen++].post = *in;
    }

  if (g_answer != PNUT_STATUS_OK)
    {
      pnut_notifications_fail(server, req, g_answer,
                              PNUT_NOTIFICATIONS_ERROR_CODE_NOT_FOUND, NULL);
      return;
    }

  memset(&out, 0, sizeof(out));
  out.id = (uint32_t)g_nseen;
  pnut_notifications_post_reply(server, req, PNUT_STATUS_OK, &out);
}

static void fake_cancel(FAR struct pnut_notifications_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_notifications_cancel_request_t *in,
                        FAR void *arg)
{
  pnut_notifications_reply_t out;

  if (g_nseen < SEEN)
    {
      memset(&g_seen[g_nseen], 0, sizeof(g_seen[0]));
      g_seen[g_nseen].cancel = true;
      g_seen[g_nseen++].take = *in;
    }

  if (g_answer != PNUT_STATUS_OK)
    {
      pnut_notifications_fail(server, req, g_answer,
                              PNUT_NOTIFICATIONS_ERROR_CODE_NOT_FOUND, NULL);
      return;
    }

  memset(&out, 0, sizeof(out));
  pnut_notifications_cancel_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_notifications_handlers_s g_handlers =
{
  .post   = fake_post,
  .cancel = fake_cancel,
};

static void catch_start(void)
{
  fflush(stderr);
  g_catch = tmpfile();
  assert_non_null(g_catch);
  g_saved = dup(STDERR_FILENO);
  assert_true(g_saved >= 0);
  assert_true(dup2(fileno(g_catch), STDERR_FILENO) >= 0);
}

/* The lines caught, in g_out, and shown all the same; the standard error
 * as it was (by the teardown too, after a failed check)
 */

static FAR const char *catch_end(void)
{
  size_t n = 0;

  if (g_catch != NULL)
    {
      fflush(stderr);
      dup2(g_saved, STDERR_FILENO);
      close(g_saved);
      rewind(g_catch);
      n = fread(g_out, 1, sizeof(g_out) - 1, g_catch);
      fclose(g_catch);
      g_catch = NULL;
      g_saved = -1;
    }

  g_out[n] = '\0';
  fputs(g_out, stderr);
  return g_out;
}

static int count_of(FAR const char *s, FAR const char *what)
{
  int n = 0;

  while ((s = strstr(s, what)) != NULL)
    {
      n++;
      s += strlen(what);
    }

  return n;
}

static void serve(void)
{
  assert_int_equal(pnut_notifications_serve(g_loop, "notifications", 0,
                                            &g_handlers, NULL, &g_notifs),
                   0);
  g_serving = true;
}

/* Alarms kept in Time's file before it starts */

static pnut_alarm_t alarm_of(uint32_t id, unsigned int minute, uint8_t days,
                             FAR const char *label)
{
  pnut_alarm_t a;

  memset(&a, 0, sizeof(a));
  strcpy(a.app, CLOCK);
  a.id = id;
  a.minute = minute;
  a.days = days;
  a.on = true;
  a.snooze = 10;
  strcpy(a.label, label);
  return a;
}

/* A notify alarm of an app's, once at a wall time, on its channel
 * (Calendar's "reminders", Reminders' "due")
 */

static pnut_alarm_t notify_of(FAR const char *app, uint32_t id,
                              unsigned int minute, FAR const char *label,
                              FAR const char *channel)
{
  pnut_alarm_t a = alarm_of(id, minute, 0, label);

  strcpy(a.app, app);
  strcpy(a.channel, channel);
  a.kind   = PNUT_ALARM_KIND_NOTIFY;
  a.snooze = 0;
  return a;
}

static void keep(FAR const pnut_alarm_t *alarms, int n, int64_t at)
{
  struct alarms_store_s store;
  uint8_t buf[8192];
  int len;
  int i;

  assert_int_equal(alarms_store_init(&store, 0, NULL, NULL), 0);
  for (i = 0; i < n; i++)
    {
      assert_int_equal(alarms_put(&store, &alarms[i], &g_tz, at), 0);
    }

  len = alarms_encode(&store, buf, sizeof(buf));
  assert_true(len > 0);
  assert_int_equal(alarms_write(g_path, buf, (size_t)len), 0);
  alarms_store_deinit(&store);
}

static void step_timer(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR const struct step_s *s = arg;

  if (s->run != NULL)
    {
      s->run();
    }
  else
    {
      pnut_loop_stop(loop, 0);
    }
}

/* Time's alarms and the poster on a loop; Notifications served at once,
 * or by a step
 */

static void run(FAR const struct step_s *steps, int nsteps, bool now)
{
  struct pnut_loop_config_s config;
  struct alarms_config_s aconfig;
  struct alarms_post_config_s pconfig;
  int i;

  pnut_loop_defaults(&config);
  config.rundir = g_dir;
  config.timers = 32;
  config.fds    = 16;
  assert_int_equal(pnut_loop_create(&config, &g_loop), 0);
  if (now)
    {
      serve();
    }

  memset(&pconfig, 0, sizeof(pconfig));
  pconfig.notifications = "notifications";
  pconfig.zone          = fake_zone;
  alarms_post_init(g_post, &pconfig);

  memset(&aconfig, 0, sizeof(aconfig));
  aconfig.path      = g_path;
  aconfig.gettime   = fake_gettime;
  aconfig.zone      = fake_zone;
  aconfig.event     = alarms_post_event;
  aconfig.event_arg = g_post;
  assert_int_equal(alarms_init(g_alarms, &aconfig), 0);
  assert_int_equal(pnut_module_add(g_loop, &g_alarms->module), 0);
  assert_int_equal(pnut_module_add(g_loop, &g_post->module), 0);
  for (i = 0; i < nsteps; i++)
    {
      assert_int_equal(pnut_timer_start(g_loop, steps[i].at, 0,
                                        step_timer, (FAR void *)&steps[i],
                                        NULL), 0);
    }

  pnut_loop_run(g_loop);
  if (g_serving)
    {
      pnut_notifications_close(&g_notifs);
      g_serving = false;
    }

  pnut_loop_destroy(g_loop);
  alarms_deinit(g_alarms);
}

static int setup(void **state)
{
  strcpy(g_dir, "/tmp/pnut-alarmspost-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  snprintf(g_path, sizeof(g_path), "%s/kept", g_dir);
  g_alarms = calloc(1, sizeof(*g_alarms));
  g_post = calloc(1, sizeof(*g_post));
  g_seen = calloc(SEEN, sizeof(*g_seen));
  assert_non_null(g_alarms);
  assert_non_null(g_post);
  assert_non_null(g_seen);
  assert_int_equal(pnut_tz_parse(RULE, &g_tz), 0);
  g_offset = 0;
  g_nseen = 0;
  g_answer = PNUT_STATUS_OK;
  g_serving = false;
  return 0;
}

static int teardown(void **state)
{
  char cmd[64];

  if (g_catch != NULL)
    {
      catch_end();
    }

  free(g_alarms);
  free(g_post);
  free(g_seen);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
  assert_int_equal(system(cmd), 0);
  return 0;
}

static uint32_t data_id(FAR const pnut_notification_action_t *a)
{
  assert_int_equal(a->data.size, 4);
  return a->data.bytes[0] | (uint32_t)a->data.bytes[1] << 8 |
         (uint32_t)a->data.bytes[2] << 16 | (uint32_t)a->data.bytes[3] << 24;
}

/* A notify alarm's notification, as its app expects it: on its channel,
 * a group of its own, titled, no text, opened with the action "alarm"
 * and its id, no button, not ongoing; quiet or not
 */

static void seen_notify(FAR const struct seen_s *s, FAR const char *app,
                        FAR const char *channel, uint32_t id,
                        FAR const char *title, bool quiet)
{
  FAR const pnut_notification_t *n = &s->post.notification;
  char group[24];

  assert_false(s->cancel);
  assert_true(s->post.has_notification);
  assert_string_equal(n->app, app);
  assert_string_equal(n->channel, channel);
  snprintf(group, sizeof(group), "alarm-%" PRIu32, id);
  assert_string_equal(n->group, group);
  assert_string_equal(n->title, title);
  assert_string_equal(n->text, "");
  assert_true(n->has_main);
  assert_string_equal(n->main.name, "alarm");
  assert_string_equal(n->main.label, "");
  assert_int_equal(data_id(&n->main), id);
  assert_false(n->has_extra);
  assert_false(n->ongoing);
  assert_int_equal(s->post.quiet, quiet);
}

/****************************************************************************
 * Name: test_post_missed
 *
 * Description:
 *   Two alarms missed while the phone was off, told as Time's alarms
 *   start, before Notifications is reached: kept, then each one's snoozed
 *   notification taken back and "Missed alarm" posted, its time and
 *   label, on "missed", opening the alarm.  A missed timer posts nothing;
 *   another app's notify alarm, missed too, its own notification, quietly
 *   (Calendar's, first: the alarms go by app).
 ****************************************************************************/

static void test_post_missed(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, serve },
    { 1500, NULL },
  };

  FAR const pnut_notification_t *n;
  pnut_alarm_t a[4];

  /* 14:05 and 14:10, Friday; started at 14:40 */

  a[0] = alarm_of(1, 14 * 60 + 5, 0, "Work");
  a[1] = alarm_of(2, 14 * 60 + 10, 0x1f, "");
  a[2] = alarm_of(101, 0, 0, "Tea");
  a[2].at = T0 + 600;
  a[2].countdown = true;
  a[3] = notify_of(CALENDAR, 7, 14 * 60 + 5, "Ola's birthday",
                   "reminders");
  keep(a, 4, T0);
  g_offset = 40 * 60;
  run(steps, 2, false);

  assert_int_equal(g_nseen, 5);
  seen_notify(&g_seen[0], CALENDAR, "reminders", 7, "Ola's birthday",
              true);

  assert_true(g_seen[1].cancel);
  assert_string_equal(g_seen[1].take.app, CLOCK);
  assert_string_equal(g_seen[1].take.group, "snoozed-1");
  assert_int_equal(g_seen[1].take.id, 0);

  assert_false(g_seen[2].cancel);
  n = &g_seen[2].post.notification;
  assert_string_equal(n->app, CLOCK);
  assert_string_equal(n->channel, "missed");
  assert_string_equal(n->group, "missed-1");
  assert_string_equal(n->title, "Missed alarm");
  assert_string_equal(n->text, "14:05 \xc2\xb7 Work");
  assert_false(n->ongoing);
  assert_false(g_seen[2].post.quiet);
  assert_true(n->has_main);
  assert_string_equal(n->main.name, "open");
  assert_int_equal(data_id(&n->main), 1);
  assert_false(n->has_extra);

  assert_true(g_seen[3].cancel);
  assert_string_equal(g_seen[3].take.group, "snoozed-2");
  n = &g_seen[4].post.notification;
  assert_string_equal(n->text, "14:10");
  assert_int_equal(data_id(&n->main), 2);
}

/****************************************************************************
 * Name: test_post_snoozed
 *
 * Description:
 *   An alarm rings (its snoozed one taken back) and is snoozed: "Snoozed
 *   until 14:15", titled with its label, ongoing, quiet, on "snoozed",
 *   with a Stop button; one without a label is titled "Alarm".  Stopped:
 *   taken back.
 ****************************************************************************/

static void ring(void)
{
  g_offset = 5 * 60;                      /* 14:05 */
  alarms_changed(g_alarms, 5 * 60);
}

static void snooze(void)
{
  assert_int_equal(alarms_snooze(&g_alarms->store, CLOCK, 1, 0,
                                 T0 + g_offset), 0);
  assert_int_equal(alarms_snooze(&g_alarms->store, CLOCK, 2, 0,
                                 T0 + g_offset), 0);
}

static void stop(void)
{
  assert_int_equal(alarms_stop(&g_alarms->store, CLOCK, 1), 1);
}

static void test_post_snoozed(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, ring },
    { 500, snooze },
    { 700, stop },
    { 900, NULL },
  };

  FAR const pnut_notification_t *n;
  pnut_alarm_t a[2];

  a[0] = alarm_of(1, 14 * 60 + 5, 0x1f, "Work");
  a[1] = alarm_of(2, 14 * 60 + 5, 0, "");
  keep(a, 2, T0);
  run(steps, 4, true);

  assert_int_equal(g_nseen, 5);
  assert_true(g_seen[0].cancel);           /* Due: none snoozed yet */
  assert_true(g_seen[1].cancel);

  n = &g_seen[2].post.notification;
  assert_string_equal(n->app, CLOCK);
  assert_string_equal(n->channel, "snoozed");
  assert_string_equal(n->group, "snoozed-1");
  assert_string_equal(n->title, "Work");
  assert_string_equal(n->text, "Snoozed until 14:15");
  assert_true(n->ongoing);
  assert_true(g_seen[2].post.quiet);
  assert_string_equal(n->main.name, "open");
  assert_int_equal(data_id(&n->main), 1);
  assert_true(n->has_extra);
  assert_string_equal(n->extra.name, "stop");
  assert_string_equal(n->extra.label, "Stop");
  assert_int_equal(data_id(&n->extra), 1);

  n = &g_seen[3].post.notification;
  assert_string_equal(n->title, "Alarm");
  assert_string_equal(n->group, "snoozed-2");

  assert_true(g_seen[4].cancel);
  assert_string_equal(g_seen[4].take.group, "snoozed-1");
}

/****************************************************************************
 * Name: test_post_rang_out
 *
 * Description:
 *   An alarm left to ring out: unanswered, snoozed by itself 3 times (its
 *   own 10 minutes), each ringing again 10 minutes later; after the last
 *   ring it is missed, at 15:15.  "Missed alarm" tells its own time,
 *   14:05, not 15:05, when it last rang.
 ****************************************************************************/

static void later(void)
{
  g_offset += 10 * 60;                    /* 10 minutes on */
  alarms_changed(g_alarms, 0);
}

static void test_post_rang_out(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, ring },                        /* 14:05 */
    { 500, later },                       /* Snoozed until 14:25 */
    { 700, later },                       /* Rings again */
    { 900, later },                       /* Snoozed until 14:45 */
    { 1100, later },
    { 1300, later },                      /* Snoozed until 15:05 */
    { 1500, later },
    { 1700, later },                      /* 15:15: missed */
    { 1900, NULL },
  };

  FAR const pnut_notification_t *n;
  pnut_alarm_t a;

  a = alarm_of(1, 14 * 60 + 5, 0, "Work");
  keep(&a, 1, T0);
  run(steps, 9, true);

  /* Each time: the snoozed one taken back as it rings, then posted */

  assert_int_equal(g_nseen, 9);
  assert_string_equal(g_seen[5].post.notification.text,
                      "Snoozed until 15:05");
  assert_true(g_seen[6].cancel);
  assert_true(g_seen[7].cancel);
  assert_string_equal(g_seen[7].take.group, "snoozed-1");

  assert_false(g_seen[8].cancel);
  n = &g_seen[8].post.notification;
  assert_string_equal(n->channel, "missed");
  assert_string_equal(n->title, "Missed alarm");
  assert_string_equal(n->text, "14:05 \xc2\xb7 Work");
}

/****************************************************************************
 * Name: test_post_missed_snoozed
 *
 * Description:
 *   An alarm unanswered at 14:05, snoozed by itself, rings again at 14:25
 *   and is snoozed again until 14:45; the phone is off until 15:10, more
 *   than 15 minutes past the snooze: missed.  "Missed alarm" tells its
 *   own time, 14:05, not 14:25, when it last rang.
 ****************************************************************************/

static void away(void)
{
  g_offset = 70 * 60;                     /* 15:10 */
  alarms_changed(g_alarms, 0);
}

static void test_post_missed_snoozed(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, ring },                        /* 14:05 */
    { 500, later },                       /* Snoozed until 14:25 */
    { 700, later },                       /* Rings again */
    { 900, later },                       /* Snoozed until 14:45 */
    { 1100, away },
    { 1300, NULL },
  };

  FAR const pnut_notification_t *n;
  pnut_alarm_t a;

  a = alarm_of(2, 14 * 60 + 5, 0, "");
  keep(&a, 1, T0);
  run(steps, 6, true);

  assert_int_equal(g_nseen, 6);
  assert_string_equal(g_seen[3].post.notification.text,
                      "Snoozed until 14:45");
  assert_true(g_seen[4].cancel);
  n = &g_seen[5].post.notification;
  assert_string_equal(n->group, "missed-2");
  assert_string_equal(n->text, "14:05");
}

/****************************************************************************
 * Name: test_post_queue
 *
 * Description:
 *   More than the queue holds while Notifications is not reached, Clock's
 *   alone: the oldest go, the newest 40 are sent.  24 alarms missed (the
 *   queue holds 40: 20 alarms' take-back and "Missed alarm" fit), 48
 *   asked; the first 8, alarms 1 to 4's, go.
 ****************************************************************************/

static void test_post_queue(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, serve },
    { 1500, NULL },
  };

  pnut_alarm_t a[24];
  int i;

  /* 14:01 to 14:24; started at 15:00, each over 15 minutes late */

  for (i = 0; i < 24; i++)
    {
      a[i] = alarm_of(i + 1, 14 * 60 + 1 + i, 0, "");
    }

  keep(a, 24, T0);
  g_offset = 60 * 60;
  run(steps, 2, false);

  assert_int_equal(g_nseen, ALARMS_POST_QUEUE);
  assert_true(g_seen[0].cancel);
  assert_string_equal(g_seen[0].take.group, "snoozed-5");
  assert_string_equal(g_seen[ALARMS_POST_QUEUE - 1].post.notification.group,
                      "missed-24");
}

/****************************************************************************
 * Name: test_post_queue_reminders
 *
 * Description:
 *   After a restart, 20 of Calendar's reminders overdue and one of
 *   Clock's alarms missed, told before Notifications is reached
 *   (Calendar's first: the alarms go by app).  Calendar's first 16 wait,
 *   the rest go, the newest, counted; Clock's take-back and "Missed
 *   alarm" still find room, and are sent after them.  The count logged
 *   once Notifications is reached, never a label.
 ****************************************************************************/

static void queued_18(void)
{
  assert_int_equal(g_post->count, 18);
  assert_int_equal(g_post->dropped, 4);
}

static void test_post_queue_reminders(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, queued_18 },
    { 300, serve },
    { 1200, NULL },
  };

  FAR const pnut_notification_t *n;
  FAR const char *out;
  char label[16];
  pnut_alarm_t a[21];
  int i;

  /* 14:01 to 14:20, and Clock's at 14:05; started at 14:40, each over
   * 15 minutes late
   */

  for (i = 0; i < 20; i++)
    {
      snprintf(label, sizeof(label), "Secret %d", 101 + i);
      a[i] = notify_of(CALENDAR, 101 + i, 14 * 60 + 1 + i, label,
                       "reminders");
    }

  a[20] = alarm_of(1, 14 * 60 + 5, 0, "Work");
  keep(a, 21, T0);
  g_offset = 40 * 60;
  catch_start();
  run(steps, 3, false);
  out = catch_end();

  assert_int_equal(g_nseen, 18);
  for (i = 0; i < 16; i++)
    {
      snprintf(label, sizeof(label), "Secret %d", 101 + i);
      seen_notify(&g_seen[i], CALENDAR, "reminders", 101 + i, label, true);
    }

  assert_true(g_seen[16].cancel);
  assert_string_equal(g_seen[16].take.app, CLOCK);
  assert_string_equal(g_seen[16].take.group, "snoozed-1");
  assert_false(g_seen[17].cancel);
  n = &g_seen[17].post.notification;
  assert_string_equal(n->app, CLOCK);
  assert_string_equal(n->group, "missed-1");
  assert_string_equal(n->title, "Missed alarm");
  assert_string_equal(n->text, "14:05 \xc2\xb7 Work");

  assert_int_equal(count_of(out, "alarms-post: 4 notifications of alarms "
                                 "dropped"), 1);
  assert_int_equal(count_of(out, "Secret"), 0);
}

/****************************************************************************
 * Name: test_post_queue_apps
 *
 * Description:
 *   Told at once, before Notifications is reached: 20 of Calendar's
 *   reminders due, 18 of Reminders', then two of Clock's alarms missed.
 *   Each app has its share, 16 (the queue's 40 less the 8 kept for ring
 *   alarms, halved), the rest going, counted: Calendar's flood leaves
 *   Reminders its 16.  Clock's take-backs and "Missed alarm" still fit.
 ****************************************************************************/

/* As Time's alarms tell them: n notify alarms of an app's, or n of
 * Clock's alarms missed, ids from first on, due at 14:05
 */

static void tell_due(FAR const char *app, FAR const char *channel,
                     uint32_t first, int n)
{
  pnut_alarm_t a;
  int i;

  for (i = 0; i < n; i++)
    {
      a = notify_of(app, first + i, 14 * 60 + 5, "", channel);
      alarms_post_event(g_post, &a, PNUT_ALARM_EVENT_WHAT_DUE,
                        T0 + 5 * 60);
    }
}

static void tell_missed(uint32_t first, int n)
{
  pnut_alarm_t a;
  int i;

  for (i = 0; i < n; i++)
    {
      a = alarm_of(first + i, 14 * 60 + 5, 0, "");
      a.due = T0 + 5 * 60;
      alarms_post_event(g_post, &a, PNUT_ALARM_EVENT_WHAT_MISSED, a.due);
    }
}

static void flood_apps(void)
{
  tell_due(CALENDAR, "reminders", 101, 20);
  tell_due(REMINDERS, "due", 201, 18);
  tell_missed(1, 2);
  assert_int_equal(g_post->count, 36);
  assert_int_equal(g_post->dropped, 6);
}

/* Clock's take-back and "Missed alarm" of its alarms from first on */

static void seen_missed(int from, uint32_t first, int n)
{
  char group[24];
  int i;

  for (i = 0; i < n; i++)
    {
      assert_true(g_seen[from + 2 * i].cancel);
      assert_string_equal(g_seen[from + 2 * i].take.app, CLOCK);
      snprintf(group, sizeof(group), "snoozed-%" PRIu32, first + i);
      assert_string_equal(g_seen[from + 2 * i].take.group, group);
      assert_false(g_seen[from + 2 * i + 1].cancel);
      snprintf(group, sizeof(group), "missed-%" PRIu32, first + i);
      assert_string_equal(g_seen[from + 2 * i + 1].post.notification.group,
                          group);
      assert_string_equal(g_seen[from + 2 * i + 1].post.notification.title,
                          "Missed alarm");
    }
}

static void test_post_queue_apps(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, flood_apps },
    { 300, serve },
    { 1500, NULL },
  };

  int i;

  keep(NULL, 0, T0);
  run(steps, 3, false);

  assert_int_equal(g_nseen, 36);
  for (i = 0; i < 16; i++)
    {
      seen_notify(&g_seen[i], CALENDAR, "reminders", 101 + i, "14:05",
                  false);
      seen_notify(&g_seen[16 + i], REMINDERS, "due", 201 + i, "14:05",
                  false);
    }

  seen_missed(32, 1, 2);
}

/****************************************************************************
 * Name: test_post_queue_full
 *
 * Description:
 *   With Notifications reached, at once: one of Clock's alarms missed
 *   (its take-back sent, waiting for its answer; its "Missed alarm"
 *   waiting), then 16 reminders of Calendar's and 16 of Reminders' due,
 *   the last 2 of Reminders' going (32 wait: the 8 places left are kept
 *   for ring alarms), then 5 more of Clock's missed, 10 to send.  8 take
 *   the places kept; for the 2 more, the oldest notify alarms' go,
 *   Calendar's 101 and 102, not Clock's older "Missed alarm", nor the
 *   take-back sent.  Each sent, in order.
 ****************************************************************************/

static void flood_full(void)
{
  tell_missed(1, 1);
  assert_true(g_post->inflight);
  tell_due(CALENDAR, "reminders", 101, 16);
  tell_due(REMINDERS, "due", 201, 16);
  assert_int_equal(g_post->count, 32);
  assert_int_equal(g_post->dropped, 2);
  tell_missed(2, 5);
  assert_true(g_post->inflight);
  assert_int_equal(g_post->count, ALARMS_POST_QUEUE);
  assert_int_equal(g_post->dropped, 4);
}

static void test_post_queue_full(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, flood_full },
    { 1500, NULL },
  };

  int i;

  keep(NULL, 0, T0);
  run(steps, 2, true);

  assert_int_equal(g_nseen, ALARMS_POST_QUEUE);
  seen_missed(0, 1, 1);
  for (i = 0; i < 14; i++)
    {
      seen_notify(&g_seen[2 + i], CALENDAR, "reminders", 103 + i, "14:05",
                  false);
      seen_notify(&g_seen[16 + i], REMINDERS, "due", 201 + i, "14:05",
                  false);
    }

  seen_missed(30, 2, 5);
  assert_int_equal(g_post->count, 0);
}

/****************************************************************************
 * Name: test_post_notify_due
 *
 * Description:
 *   Two notify alarms go off on time, 14:05: Calendar's, once at a wall
 *   time, and Reminders', at an instant.  Each one's notification posted
 *   for its app, on its channel ("reminders", "due"), a group of its own
 *   ("alarm-<id>"), titled with its label, no text, not quiet; opened,
 *   the app with the action "alarm", its data the alarm's id, 4 bytes,
 *   least significant first.  No button, not ongoing.
 ****************************************************************************/

static void at_1405(void)
{
  g_offset = 5 * 60;
  alarms_changed(g_alarms, 0);
}

static void test_post_notify_due(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, at_1405 },
    { 600, NULL },
  };

  FAR const pnut_notification_t *n;
  pnut_alarm_t a[2];

  a[0] = notify_of(CALENDAR, 0x0a0b0c0d, 14 * 60 + 5, "Ola's birthday",
                   "reminders");
  a[1] = notify_of(REMINDERS, 42, 0, "Buy milk", "due");
  a[1].at = T0 + 5 * 60;
  keep(a, 2, T0);
  run(steps, 2, true);

  assert_int_equal(g_nseen, 2);
  seen_notify(&g_seen[0], CALENDAR, "reminders", 0x0a0b0c0d,
              "Ola's birthday", false);
  n = &g_seen[0].post.notification;
  assert_int_equal(n->main.data.bytes[0], 0x0d);
  assert_int_equal(n->main.data.bytes[1], 0x0c);
  assert_int_equal(n->main.data.bytes[2], 0x0b);
  assert_int_equal(n->main.data.bytes[3], 0x0a);
  seen_notify(&g_seen[1], REMINDERS, "due", 42, "Buy milk", false);
}

/****************************************************************************
 * Name: test_post_notify_late
 *
 * Description:
 *   Two of Calendar's notify alarms come due while the phone is off,
 *   told as Time's alarms start at 14:40, before Notifications is
 *   reached: kept, then posted.  The one 10 minutes late still alerts,
 *   not quiet; the one 35 minutes late, missed, is posted quietly
 *   (calendar.md, choice 1a).
 ****************************************************************************/

static void test_post_notify_late(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, serve },
    { 900, NULL },
  };

  pnut_alarm_t a[2];

  a[0] = notify_of(CALENDAR, 7, 14 * 60 + 5, "Ola's birthday",
                   "reminders");
  a[1] = notify_of(CALENDAR, 8, 14 * 60 + 30, "Dentist", "reminders");
  keep(a, 2, T0);
  g_offset = 40 * 60;
  run(steps, 2, false);

  assert_int_equal(g_nseen, 2);
  seen_notify(&g_seen[0], CALENDAR, "reminders", 7, "Ola's birthday",
              true);
  seen_notify(&g_seen[1], CALENDAR, "reminders", 8, "Dentist", false);
}

/****************************************************************************
 * Name: test_post_notify_no_label
 *
 * Description:
 *   Notify alarms without a label, both going off at 14:10: titled with
 *   the time each was due, in the phone's zone, as Clock's notifications
 *   tell a time: Calendar's 14:05 (5 minutes late), and a counted-down
 *   one's, 14:10.
 ****************************************************************************/

static void at_1410(void)
{
  g_offset = 10 * 60;
  alarms_changed(g_alarms, 0);
}

static void test_post_notify_no_label(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, at_1410 },
    { 600, NULL },
  };

  pnut_alarm_t a[2];

  a[0] = notify_of(CALENDAR, 3, 14 * 60 + 5, "", "reminders");
  a[1] = notify_of(REMINDERS, 9, 0, "", "due");
  a[1].at        = T0 + 10 * 60;
  a[1].countdown = true;
  keep(a, 2, T0);
  run(steps, 2, true);

  assert_int_equal(g_nseen, 2);
  seen_notify(&g_seen[0], CALENDAR, "reminders", 3, "14:05", false);
  seen_notify(&g_seen[1], REMINDERS, "due", 9, "14:10", false);
}

/****************************************************************************
 * Name: test_post_notify_events
 *
 * Description:
 *   A notify alarm told snoozed, then stopped (Time neither snoozes nor
 *   stops one; Reminders keeps a snooze of its own, as an alarm of its
 *   own): nothing posted or taken back.  Then due: its notification, the
 *   only one.
 ****************************************************************************/

static void told(void)
{
  pnut_alarm_t a;

  a = notify_of(CALENDAR, 7, 14 * 60 + 5, "Ola's birthday", "reminders");
  a.rang  = T0 + 5 * 60;
  a.due   = T0 + 5 * 60;
  a.until = T0 + 15 * 60;
  alarms_post_event(g_post, &a, PNUT_ALARM_EVENT_WHAT_SNOOZED, a.due);
  a.until = 0;
  alarms_post_event(g_post, &a, PNUT_ALARM_EVENT_WHAT_STOPPED, a.due);
  alarms_post_event(g_post, &a, PNUT_ALARM_EVENT_WHAT_DUE, a.due);
}

static void test_post_notify_events(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, told },
    { 600, NULL },
  };

  keep(NULL, 0, T0);
  run(steps, 2, true);

  assert_int_equal(g_nseen, 1);
  seen_notify(&g_seen[0], CALENDAR, "reminders", 7, "Ola's birthday",
              false);
}

/****************************************************************************
 * Name: test_post_notify_long_label
 *
 * Description:
 *   A notify alarm's label as long as Time keeps one, 64 bytes, each
 *   character 2 of them: the title the whole label.  A title holds 400
 *   bytes, so a label always fits: cut on a character's start only if it
 *   did not.
 ****************************************************************************/

static void test_post_notify_long_label(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, at_1405 },
    { 600, NULL },
  };

  char label[sizeof(((FAR pnut_alarm_t *)0)->label)];
  pnut_alarm_t a;
  int i;

  label[0] = '\0';
  for (i = 0; i < 32; i++)
    {
      strcat(label, "\xc5\xbc");                /* U+017C, z with a dot */
    }

  assert_int_equal(strlen(label), sizeof(label) - 1);
  a = notify_of(CALENDAR, 7, 14 * 60 + 5, label, "reminders");
  keep(&a, 1, T0);
  run(steps, 2, true);

  assert_int_equal(g_nseen, 1);
  seen_notify(&g_seen[0], CALENDAR, "reminders", 7, label, false);
}

/****************************************************************************
 * Name: test_post_not_found
 *
 * Description:
 *   Notifications answers not found (the app has no manifest, or the
 *   channel is not in it; a take-back with nothing to take back): each
 *   done with, not sent again.  A post's is logged, a warning with the
 *   app's id, the status and code alone, never a label; a take-back's is
 *   not.
 ****************************************************************************/

static void told_not_found(void)
{
  pnut_alarm_t a;

  a = alarm_of(1, 14 * 60 + 5, 0, "Wake Ola");
  a.due = T0 + 5 * 60;
  alarms_post_event(g_post, &a, PNUT_ALARM_EVENT_WHAT_MISSED, a.due);
  a = notify_of(REMINDERS, 42, 14 * 60 + 5, "Buy milk", "due");
  alarms_post_event(g_post, &a, PNUT_ALARM_EVENT_WHAT_DUE, T0 + 5 * 60);
}

static void test_post_not_found(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, told_not_found },
    { 800, NULL },
  };

  FAR const char *out;
  char line[96];

  keep(NULL, 0, T0);
  g_answer = PNUT_STATUS_NOTFOUND;
  catch_start();
  run(steps, 2, true);
  out = catch_end();

  assert_int_equal(g_nseen, 3);
  assert_true(g_seen[0].cancel);
  assert_string_equal(g_seen[1].post.notification.group, "missed-1");
  assert_string_equal(g_seen[2].post.notification.group, "alarm-42");
  assert_int_equal(g_post->count, 0);
  assert_int_equal(g_post->tries, 0);

  assert_int_equal(count_of(out, "alarms-post: "), 2);
  snprintf(line, sizeof(line), "alarms-post: Not posted for %s: %d, %d\n",
           CLOCK, PNUT_STATUS_NOTFOUND,
           PNUT_NOTIFICATIONS_ERROR_CODE_NOT_FOUND);
  assert_int_equal(count_of(out, line), 1);
  snprintf(line, sizeof(line), "alarms-post: Not posted for %s: %d, %d\n",
           REMINDERS, PNUT_STATUS_NOTFOUND,
           PNUT_NOTIFICATIONS_ERROR_CODE_NOT_FOUND);
  assert_int_equal(count_of(out, line), 1);
  assert_int_equal(count_of(out, "Wake Ola"), 0);
  assert_int_equal(count_of(out, "Buy milk"), 0);
}

/****************************************************************************
 * Name: test_post_real
 *
 * Description:
 *   With the real Notifications, in the same program: the poster's caller
 *   not known yet at the start (not now), its take-back of an empty group
 *   sent again and harmless; "Missed alarm" and the quiet, ongoing
 *   "Snoozed until" with its Stop button taken, held for the owner's
 *   answer, and posted once Clock is allowed.
 ****************************************************************************/

static int real_who(FAR void *arg, pid_t pid, FAR const char **programp)
{
  if (g_unknown > 0)
    {
      g_unknown--;
      return -EAGAIN;
    }

  *programp = g_program;
  return OK;
}

static int64_t real_now(FAR void *arg)
{
  return T0 + g_offset;
}

static bool real_clock_set(FAR void *arg)
{
  return true;
}

static void real_write(FAR const char *dir, FAR const char *app,
                       FAR const pnut_app_manifest_t *m)
{
  uint8_t buf[PNUT_APP_MANIFEST_SIZE];
  pb_ostream_t stream = pb_ostream_from_buffer(buf, sizeof(buf));
  char path[160];
  FILE *f;

  assert_true(pb_encode(&stream, PNUT_APP_MANIFEST_FIELDS, m));
  snprintf(path, sizeof(path), "%s/%s.manifest", dir, app);
  f = fopen(path, "wb");
  assert_non_null(f);
  fwrite(buf, 1, stream.bytes_written, f);
  fclose(f);
}

/* Clock's manifest, and Calendar's */

static void real_manifest(FAR const char *dir)
{
  pnut_app_manifest_t m;

  memset(&m, 0, sizeof(m));
  strcpy(m.icon, "clock");
  strcpy(m.name, "Clock");
  strcpy(m.channels[0].id, "snoozed");
  strcpy(m.channels[0].name, "Snoozed alarms");
  m.channels[0].level = PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_QUIET;
  strcpy(m.channels[1].id, "missed");
  strcpy(m.channels[1].name, "Missed alarms");
  m.channels[1].level = PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_NORMAL;
  m.channels_count = 2;
  real_write(dir, CLOCK, &m);

  memset(&m, 0, sizeof(m));
  strcpy(m.icon, "calendar");
  strcpy(m.name, "Calendar");
  strcpy(m.channels[0].id, "reminders");
  strcpy(m.channels[0].name, "Reminders");
  m.channels[0].level = PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_NORMAL;
  m.channels_count = 1;
  real_write(dir, CALENDAR, &m);
}

static void ui_replied(FAR struct pnut_notifications_client_s *client,
                       int status, FAR const pnut_notifications_reply_t *out,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  g_status = status;
}

static void ui_paged(FAR struct pnut_notifications_client_s *client,
                     int status, FAR const pnut_notifications_page_t *out,
                     FAR const pnut_error_t *err, FAR void *arg)
{
  g_status = status;
  if (out != NULL)
    {
      g_page = *out;
    }
}

static int real_test_start(FAR struct pnut_module_s *module,
                           FAR struct pnut_loop_s *loop)
{
  assert_int_equal(pnut_notifications_connect(loop, "notifications", NULL,
                                              NULL, &g_ui), 0);
  pnut_module_ready(module);
  return 0;
}

static void real_test_stop(FAR struct pnut_module_s *module,
                           FAR struct pnut_loop_s *loop)
{
  pnut_notifications_disconnect(&g_ui);
}

static void real_ring(void)
{
  g_offset = 30 * 60;                     /* 14:30 */
  alarms_changed(g_alarms, 0);
}

static void real_snooze(void)
{
  assert_int_equal(alarms_snooze(&g_alarms->store, CLOCK, 2, 0,
                                 T0 + g_offset), 0);
}

static void real_allow(void)
{
  pnut_notifications_answer_request_t in;

  assert_int_equal(g_post->count, 0);     /* Each sent and taken */
  g_program = "ui";
  memset(&in, 0, sizeof(in));
  strcpy(in.app, CLOCK);
  in.answer = PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_ALLOW;
  assert_int_equal(pnut_notifications_answer(&g_ui, &in, 0, ui_replied,
                                             NULL), 0);
}

static void real_list(void)
{
  pnut_notifications_page_request_t in;

  memset(&in, 0, sizeof(in));
  assert_int_equal(pnut_notifications_list(&g_ui, &in, 0, ui_paged, NULL),
                   0);
}

/* The real Notifications, its Settings, Time's alarms, the poster and a
 * client of the system UI's on a loop, run through the steps
 */

static void real_run(FAR const struct step_s *steps, int nsteps)
{
  struct pnut_loop_config_s lconfig;
  struct settings_config_s sconfig;
  struct notifications_config_s nconfig;
  struct alarms_config_s aconfig;
  struct alarms_post_config_s pconfig;
  char apps[96];
  char store[96];
  int i;

  snprintf(apps, sizeof(apps), "%s/apps", g_dir);
  snprintf(store, sizeof(store), "%s/store", g_dir);
  assert_int_equal(mkdir(apps, 0700), 0);
  real_manifest(apps);
  g_settings = calloc(1, sizeof(*g_settings));
  g_notifications = calloc(1, sizeof(*g_notifications));
  assert_non_null(g_settings);
  assert_non_null(g_notifications);

  pnut_loop_defaults(&lconfig);
  lconfig.rundir = g_dir;
  lconfig.timers = 64;
  lconfig.fds    = 48;
  assert_int_equal(pnut_loop_create(&lconfig, &g_loop), 0);

  memset(&sconfig, 0, sizeof(sconfig));
  sconfig.dir    = g_dir;
  sconfig.limits = g_limits;
  sconfig.delay  = 20;
  settings_init(g_settings, &sconfig);
  assert_int_equal(pnut_module_add(g_loop, &g_settings->module), 0);

  memset(&nconfig, 0, sizeof(nconfig));
  nconfig.dir       = store;
  nconfig.apps      = apps;
  nconfig.who       = real_who;
  nconfig.now       = real_now;
  nconfig.clock_set = real_clock_set;
  notifications_init(g_notifications, &nconfig);
  assert_int_equal(pnut_module_add(g_loop, &g_notifications->module), 0);

  memset(&pconfig, 0, sizeof(pconfig));
  pconfig.notifications = "notifications";
  pconfig.zone          = fake_zone;
  alarms_post_init(g_post, &pconfig);
  memset(&aconfig, 0, sizeof(aconfig));
  aconfig.path      = g_path;
  aconfig.gettime   = fake_gettime;
  aconfig.zone      = fake_zone;
  aconfig.event     = alarms_post_event;
  aconfig.event_arg = g_post;
  assert_int_equal(alarms_init(g_alarms, &aconfig), 0);
  assert_int_equal(pnut_module_add(g_loop, &g_alarms->module), 0);
  assert_int_equal(pnut_module_add(g_loop, &g_post->module), 0);

  memset(&g_test, 0, sizeof(g_test));
  g_test.name  = "test";
  g_test.start = real_test_start;
  g_test.stop  = real_test_stop;
  assert_int_equal(pnut_module_add(g_loop, &g_test), 0);
  for (i = 0; i < nsteps; i++)
    {
      assert_int_equal(pnut_timer_start(g_loop, steps[i].at, 0,
                                        step_timer, (FAR void *)&steps[i],
                                        NULL), 0);
    }

  memset(&g_page, 0, sizeof(g_page));
  assert_int_equal(pnut_loop_run(g_loop), 0);
  pnut_loop_destroy(g_loop);
  alarms_deinit(g_alarms);
  settings_deinit(g_settings);
  free(g_settings);
  free(g_notifications);
}

static void test_post_real(void **state)
{
  static const struct step_s steps[] =
  {
    { 2600, real_ring },
    { 2700, real_snooze },
    { 3000, real_allow },
    { 3300, real_list },
    { 3500, NULL },
  };

  FAR const pnut_notification_line_t *l;
  pnut_alarm_t a[2];

  /* 14:05, missed by 14:25; 14:30, to ring and be snoozed */

  a[0] = alarm_of(1, 14 * 60 + 5, 0, "Work");
  a[1] = alarm_of(2, 14 * 60 + 30, 0, "");
  keep(a, 2, T0);
  g_offset  = 25 * 60;
  g_program = "system";
  g_unknown = 1;
  real_run(steps, 5);

  /* The take-back sent again once the caller was known, and each of the
   * rest taken at once
   */

  assert_int_equal(g_unknown, 0);
  assert_int_equal(g_post->count, 0);
  assert_int_equal(g_post->tries, 0);

  /* Allowed: both posted, the newest first */

  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_page.lines_count, 2);
  l = &g_page.lines[0];
  assert_string_equal(l->app, CLOCK);
  assert_string_equal(l->channel, "snoozed");
  assert_string_equal(l->title, "Alarm");
  assert_string_equal(l->text, "Snoozed until 14:40");
  assert_true(l->ongoing);
  assert_string_equal(l->extra, "Stop");
  l = &g_page.lines[1];
  assert_string_equal(l->channel, "missed");
  assert_string_equal(l->title, "Missed alarm");
  assert_string_equal(l->text, "14:05 \xc2\xb7 Work");
  assert_false(l->ongoing);
}

/****************************************************************************
 * Name: test_post_notify_real
 *
 * Description:
 *   With the real Notifications, Calendar allowed: a notify alarm of
 *   Calendar's, every day at 14:05, goes off, and again a day later.  Its
 *   notification taken without a text, on Calendar's "reminders", and the
 *   second replacing the first: one line, the newer.
 ****************************************************************************/

static void real_allow_calendar(void)
{
  pnut_notifications_answer_request_t in;

  g_program = "ui";
  memset(&in, 0, sizeof(in));
  strcpy(in.app, CALENDAR);
  in.answer = PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_ALLOW;
  assert_int_equal(pnut_notifications_answer(&g_ui, &in, 0, ui_replied,
                                             NULL), 0);
}

static void real_due(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  g_program = "system";
  at_1405();
}

static void real_next_day(void)
{
  g_offset += 24 * 60 * 60;
  alarms_changed(g_alarms, 0);
}

static void real_list_ui(void)
{
  g_program = "ui";
  real_list();
}

static void test_post_notify_real(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, real_allow_calendar },
    { 500, real_due },
    { 800, real_next_day },
    { 1100, real_list_ui },
    { 1300, NULL },
  };

  FAR const pnut_notification_line_t *l;
  pnut_alarm_t a;

  a = notify_of(CALENDAR, 7, 14 * 60 + 5, "Dentist", "reminders");
  a.days = 0x7f;
  keep(&a, 1, T0);
  g_status  = -1;
  g_program = "system";
  g_unknown = 0;
  real_run(steps, 5);

  assert_int_equal(g_post->count, 0);
  assert_int_equal(g_post->tries, 0);
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_page.lines_count, 1);
  l = &g_page.lines[0];
  assert_string_equal(l->app, CALENDAR);
  assert_string_equal(l->channel, "reminders");
  assert_string_equal(l->group, "alarm-7");
  assert_string_equal(l->title, "Dentist");
  assert_string_equal(l->text, "");
  assert_string_equal(l->extra, "");
  assert_false(l->ongoing);
  assert_int_equal(l->time, T0 + 24 * 60 * 60 + 5 * 60);
}

/****************************************************************************
 * Name: test_post_notify_missed_real
 *
 * Description:
 *   With the real Notifications: two of Calendar's reminders missed while
 *   the phone was off, told as it starts at 14:40, held until Calendar is
 *   allowed, and listed at the times they were due, 14:05 and 14:10, not
 *   when they were posted.  The next day the daily one is missed again:
 *   its notification replaced, at its new due time, now the newest, not
 *   keeping the earlier one's.
 ****************************************************************************/

static void real_listed_due(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_page.lines_count, 2);
  assert_string_equal(g_page.lines[0].group, "alarm-8");
  assert_int_equal(g_page.lines[0].time, T0 + 10 * 60);
  assert_string_equal(g_page.lines[1].group, "alarm-7");
  assert_int_equal(g_page.lines[1].time, T0 + 5 * 60);
}

static void real_away_day(void)
{
  g_program = "system";
  g_offset += 24 * 60 * 60;               /* The next day, 14:40 */
  alarms_changed(g_alarms, 0);
}

static void test_post_notify_missed_real(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, real_allow_calendar },
    { 600, real_list_ui },
    { 800, real_listed_due },
    { 900, real_away_day },
    { 1200, real_list_ui },
    { 1400, NULL },
  };

  FAR const pnut_notification_line_t *l;
  pnut_alarm_t a[2];

  /* 14:05 every day, and once at 14:10; started at 14:40 */

  a[0] = notify_of(CALENDAR, 7, 14 * 60 + 5, "Dentist", "reminders");
  a[0].days = 0x7f;
  a[1] = notify_of(CALENDAR, 8, 14 * 60 + 10, "Gym", "reminders");
  keep(a, 2, T0);
  g_offset  = 40 * 60;
  g_status  = -1;
  g_program = "system";
  g_unknown = 0;
  real_run(steps, 6);

  assert_int_equal(g_post->count, 0);
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_page.lines_count, 2);
  l = &g_page.lines[0];
  assert_string_equal(l->group, "alarm-7");
  assert_string_equal(l->title, "Dentist");
  assert_int_equal(l->time, T0 + 24 * 60 * 60 + 5 * 60);
  l = &g_page.lines[1];
  assert_string_equal(l->group, "alarm-8");
  assert_string_equal(l->title, "Gym");
  assert_int_equal(l->time, T0 + 10 * 60);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_post_missed, setup, teardown),
    cmocka_unit_test_setup_teardown(test_post_snoozed, setup, teardown),
    cmocka_unit_test_setup_teardown(test_post_rang_out, setup, teardown),
    cmocka_unit_test_setup_teardown(test_post_missed_snoozed, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_post_queue, setup, teardown),
    cmocka_unit_test_setup_teardown(test_post_queue_reminders, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_post_queue_apps, setup, teardown),
    cmocka_unit_test_setup_teardown(test_post_queue_full, setup, teardown),
    cmocka_unit_test_setup_teardown(test_post_notify_due, setup, teardown),
    cmocka_unit_test_setup_teardown(test_post_notify_late, setup, teardown),
    cmocka_unit_test_setup_teardown(test_post_notify_no_label, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_post_notify_events, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_post_notify_long_label, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_post_not_found, setup, teardown),
    cmocka_unit_test_setup_teardown(test_post_real, setup, teardown),
    cmocka_unit_test_setup_teardown(test_post_notify_real, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_post_notify_missed_real, setup,
                                    teardown),
  };

  return cmocka_run_group_tests_name("alarms_post", tests, NULL, NULL);
}
