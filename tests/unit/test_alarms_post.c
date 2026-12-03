/****************************************************************************
 * pnut-os/tests/unit/test_alarms_post.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A ring alarm's notifications (Clock 5): Time's real alarms, on a clock
 * of the test's in Warsaw's zone, tell the poster of each event, and it
 * posts to a fake Notifications what Clock's alarms need: "Snoozed until",
 * "Missed alarm", and the snoozed one taken back.  Made-up alarms only.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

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
#define SEEN      24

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

  memset(&out, 0, sizeof(out));
  pnut_notifications_cancel_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_notifications_handlers_s g_handlers =
{
  .post   = fake_post,
  .cancel = fake_cancel,
};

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
  g_serving = false;
  return 0;
}

static int teardown(void **state)
{
  char cmd[64];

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

/****************************************************************************
 * Name: test_post_missed
 *
 * Description:
 *   Two alarms missed while the phone was off, told as Time's alarms
 *   start, before Notifications is reached: kept, then each one's snoozed
 *   notification taken back and "Missed alarm" posted, its time and
 *   label, on "missed", opening the alarm.  A missed timer and another
 *   app's notify alarm post nothing.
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
  a[3] = alarm_of(7, 14 * 60 + 5, 0, "Ola's birthday");
  strcpy(a[3].app, "org.pnut.calendar");
  a[3].kind = PNUT_ALARM_KIND_NOTIFY;
  keep(a, 4, T0);
  g_offset = 40 * 60;
  run(steps, 2, false);

  assert_int_equal(g_nseen, 4);
  assert_true(g_seen[0].cancel);
  assert_string_equal(g_seen[0].take.app, CLOCK);
  assert_string_equal(g_seen[0].take.group, "snoozed-1");
  assert_int_equal(g_seen[0].take.id, 0);

  assert_false(g_seen[1].cancel);
  n = &g_seen[1].post.notification;
  assert_string_equal(n->app, CLOCK);
  assert_string_equal(n->channel, "missed");
  assert_string_equal(n->group, "missed-1");
  assert_string_equal(n->title, "Missed alarm");
  assert_string_equal(n->text, "14:05 \xc2\xb7 Work");
  assert_false(n->ongoing);
  assert_false(g_seen[1].post.quiet);
  assert_true(n->has_main);
  assert_string_equal(n->main.name, "open");
  assert_int_equal(data_id(&n->main), 1);
  assert_false(n->has_extra);

  assert_true(g_seen[2].cancel);
  assert_string_equal(g_seen[2].take.group, "snoozed-2");
  n = &g_seen[3].post.notification;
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
 *   More than the queue holds while Notifications is not reached: the
 *   oldest go, the newest 12 are sent.
 ****************************************************************************/

static void test_post_queue(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, serve },
    { 1500, NULL },
  };

  pnut_alarm_t a[8];
  int i;

  for (i = 0; i < 8; i++)
    {
      a[i] = alarm_of(i + 1, 14 * 60 + 1 + i, 0, "");
    }

  keep(a, 8, T0);
  g_offset = 40 * 60;
  run(steps, 2, false);

  /* 8 missed: 16 asked, the first 4 dropped; 4 to 8's sent */

  assert_int_equal(g_nseen, ALARMS_POST_QUEUE);
  assert_true(g_seen[0].cancel);
  assert_string_equal(g_seen[0].take.group, "snoozed-3");
  assert_string_equal(g_seen[ALARMS_POST_QUEUE - 1].post.notification.group,
                      "missed-8");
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

static void real_manifest(FAR const char *dir)
{
  pnut_app_manifest_t m;
  uint8_t buf[PNUT_APP_MANIFEST_SIZE];
  pb_ostream_t stream = pb_ostream_from_buffer(buf, sizeof(buf));
  char path[160];
  FILE *f;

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
  assert_true(pb_encode(&stream, PNUT_APP_MANIFEST_FIELDS, &m));
  snprintf(path, sizeof(path), "%s/%s.manifest", dir, CLOCK);
  f = fopen(path, "wb");
  assert_non_null(f);
  fwrite(buf, 1, stream.bytes_written, f);
  fclose(f);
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

  struct pnut_loop_config_s lconfig;
  struct settings_config_s sconfig;
  struct notifications_config_s nconfig;
  struct alarms_config_s aconfig;
  struct alarms_post_config_s pconfig;
  FAR const pnut_notification_line_t *l;
  char apps[96];
  char store[96];
  pnut_alarm_t a[2];
  int i;

  /* 14:05, missed by 14:25; 14:30, to ring and be snoozed */

  a[0] = alarm_of(1, 14 * 60 + 5, 0, "Work");
  a[1] = alarm_of(2, 14 * 60 + 30, 0, "");
  keep(a, 2, T0);
  g_offset = 25 * 60;

  snprintf(apps, sizeof(apps), "%s/apps", g_dir);
  snprintf(store, sizeof(store), "%s/store", g_dir);
  assert_int_equal(mkdir(apps, 0700), 0);
  real_manifest(apps);
  g_settings = calloc(1, sizeof(*g_settings));
  g_notifications = calloc(1, sizeof(*g_notifications));
  assert_non_null(g_settings);
  assert_non_null(g_notifications);
  g_program = "system";
  g_unknown = 1;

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
  for (i = 0; i < 5; i++)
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
    cmocka_unit_test_setup_teardown(test_post_real, setup, teardown),
  };

  return cmocka_run_group_tests_name("alarms_post", tests, NULL, NULL);
}
