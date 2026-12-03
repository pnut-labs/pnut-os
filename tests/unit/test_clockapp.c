/****************************************************************************
 * pnut-os/tests/unit/test_clockapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Clock app (RFC 0037, clock.md) against a fake system UI and Time's
 * real alarms (src/system/alarms.c) on a clock of the test's, in
 * Warsaw's zone: what it shows for the alarms Time keeps, and what it
 * asks of Time for what the owner does.  Made-up alarms and labels only.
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
#include <sys/stat.h>
#include <time.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/timer.h>
#include <pnut/topic.h>

#include "alarms.h"
#include "clockapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Friday 23 October 2026, 12:00 UTC: 14:00 in Warsaw, in summer time */

#define T0        1792756800
#define RULE      "CET-1CEST,M3.5.0,M10.5.0/3"
#define CLOCK     "org.pnut.clock"
#define UPDATES   16

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct step_s
{
  uint32_t at;
  CODE void (*run)(void);
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[] = "/tmp/pnut-clockapp-XXXXXX";
static char g_path[64];
static FAR struct pnut_loop_s *g_loop;
static FAR struct clockapp_s *g_app;
static FAR struct alarms_s *g_alarms;
static bool g_alarms_up;                  /* Its store kept until the end */
static struct pnut_tz_s g_tz;
static int64_t g_offset;                  /* Seconds the clock moved on */
static int64_t g_ms;                      /* ... and milliseconds, the app's
                                           * alone */
static char g_watch[64];                  /* The stopwatch's file */
static char g_timers[64];                 /* The timers' */
static FAR struct pnut_publisher_s *g_time;

/* The fake system UI: what the app sent */

static struct pnut_ui_server_s g_ui;
static struct pnut_stream_s g_stream;
static bool g_streaming;
static int g_reason;
static pnut_ui_welcome_token_t g_token;
static char g_action[33];
static uint32_t g_action_id;
static pnut_ui_show_request_t g_show;     /* The last Show */
static pnut_ui_show_request_t g_screen;   /* The last that was no sheet */
static int g_shows;
static int g_sheets;
static pnut_ui_update_request_t g_updates[UPDATES];
static int g_nupdates;
static pnut_ui_rows_request_t g_rows;
static int g_nrows;
static pnut_ui_resume_request_t g_resume;
static int g_resumes;
static int g_leaves;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The clocks: Time's and the app's, T0 and what the test moved on */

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

static int64_t fake_now_ms(FAR void *arg)
{
  return (T0 + g_offset) * 1000 + g_ms;
}

static int fake_who(FAR void *arg, pid_t pid, FAR const char **programp)
{
  *programp = CLOCK;
  return 0;
}

/* The fake system UI */

static void ui_ready(FAR struct pnut_stream_s *stream, FAR void *arg)
{
}

static void ui_closed(FAR struct pnut_stream_s *stream, int status,
                      FAR void *arg)
{
  g_streaming = false;
}

static void push(FAR const pnut_ui_event_t *ev)
{
  assert_true(g_streaming);
  assert_int_equal(pnut_ui_open_push(&g_ui, &g_stream, ev), 0);
}

static void ui_open(FAR struct pnut_ui_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_ui_open_request_t *in, FAR void *arg)
{
  pnut_ui_event_t ev;

  assert_int_equal(in->level, 3);
  assert_int_equal(pnut_ui_open_accept(server, req, &g_stream, ui_ready,
                                       ui_closed, NULL), 0);
  g_streaming = true;
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_WELCOME_TAG;
  ev.kind.welcome.level = 3;
  ev.kind.welcome.reason = g_reason;
  ev.kind.welcome.token = g_token;
  ev.kind.welcome.clock24 = true;
  if (g_reason == PNUT_UI_WELCOME_REASON_NOTIFIED)
    {
      strcpy(ev.kind.welcome.action, g_action);
      ev.kind.welcome.action_data.bytes[0] = (uint8_t)g_action_id;
      ev.kind.welcome.action_data.size = 4;
      ev.kind.welcome.notification = 77;
    }

  push(&ev);
}

static void ui_ok(FAR const struct pnut_request_s *req,
                  CODE int (*reply)(FAR struct pnut_ui_server_s *,
                                    FAR const struct pnut_request_s *, int,
                                    FAR const pnut_ui_reply_t *))
{
  pnut_ui_reply_t out;

  memset(&out, 0, sizeof(out));
  reply(&g_ui, req, PNUT_STATUS_OK, &out);
}

static void ui_show(FAR struct pnut_ui_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_ui_show_request_t *in, FAR void *arg)
{
  if (in->sheet)
    {
      g_sheets++;
    }
  else
    {
      g_screen = *in;
    }

  g_show = *in;
  g_shows++;
  ui_ok(req, pnut_ui_show_reply);
}

static void ui_update(FAR struct pnut_ui_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_ui_update_request_t *in,
                      FAR void *arg)
{
  if (g_nupdates < UPDATES)
    {
      g_updates[g_nupdates++] = *in;
    }

  ui_ok(req, pnut_ui_update_reply);
}

static void ui_rows(FAR struct pnut_ui_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_ui_rows_request_t *in, FAR void *arg)
{
  g_rows = *in;
  g_nrows++;
  ui_ok(req, pnut_ui_rows_reply);
}

static void ui_resume(FAR struct pnut_ui_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_ui_resume_request_t *in, FAR void *arg)
{
  g_resume = *in;
  g_resumes++;
  ui_ok(req, pnut_ui_resume_reply);
}

static void ui_leave(FAR struct pnut_ui_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_ui_leave_request_t *in, FAR void *arg)
{
  g_leaves++;
  ui_ok(req, pnut_ui_leave_reply);
}

static const struct pnut_ui_handlers_s g_ui_handlers =
{
  .open    = ui_open,
  .show    = ui_show,
  .update  = ui_update,
  .rows    = ui_rows,
  .leave   = ui_leave,
  .resume  = ui_resume,
};

/* Events the fake system UI sends */

static void input(uint32_t screen, int action, uint32_t row,
                  uint32_t option)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = screen;
  ev.kind.input.action = action;
  ev.kind.input.row = row;
  ev.kind.input.option = option;
  push(&ev);
}

static void page(uint32_t screen, uint32_t first)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_PAGE_TAG;
  ev.kind.page.screen = screen;
  ev.kind.page.first = first;
  push(&ev);
}

static void push_kind(int kind)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = kind;
  push(&ev);
}

/* A view chosen in the header's menu (U-V) */

static void input_view(uint32_t screen, uint32_t view)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = screen;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_VIEW_CHOSEN;
  ev.kind.input.view = view;
  push(&ev);
}

/* The header's views of a Show: Alarms, Timer and Stopwatch, the one
 * named marked
 */

static void assert_views(FAR const pnut_ui_show_request_t *in, uint32_t view)
{
  assert_true(in->has_views);
  assert_int_equal(in->views.views_count, 3);
  assert_int_equal(in->views.views[0].id, CLOCKAPP_ALARMS_SCR);
  assert_string_equal(in->views.views[0].label, "Alarms");
  assert_int_equal(in->views.views[1].id, CLOCKAPP_TIMER_SCR);
  assert_string_equal(in->views.views[1].label, "Timer");
  assert_int_equal(in->views.views[2].id, CLOCKAPP_WATCH_SCR);
  assert_string_equal(in->views.views[2].label, "Stopwatch");
  assert_int_equal(in->views.view, view);
}

static void input_minutes(uint32_t screen, uint32_t minutes)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = screen;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_TIME_SET;
  ev.kind.input.which_value = PNUT_UI_INPUT_MINUTES_TAG;
  ev.kind.input.value.minutes = minutes;
  push(&ev);
}

static void input_on(uint32_t screen, uint32_t row, bool on)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = screen;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_VALUE_CHANGED;
  ev.kind.input.row = row;
  ev.kind.input.which_value = PNUT_UI_INPUT_ON_TAG;
  ev.kind.input.value.on = on;
  push(&ev);
}

static void text(uint32_t screen, uint32_t row, FAR const char *t)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_TEXT_TAG;
  ev.kind.text.screen = screen;
  ev.kind.text.row = row;
  strcpy(ev.kind.text.text, t);
  push(&ev);
}

/* Alarms kept in Time's file before it starts, Clock's unless named */

static pnut_alarm_t alarm_of(uint32_t id, unsigned int minute, uint8_t days,
                             bool on, FAR const char *label)
{
  pnut_alarm_t a;

  memset(&a, 0, sizeof(a));
  strcpy(a.app, CLOCK);
  a.id = id;
  a.minute = minute;
  a.days = days;
  a.on = on;
  a.snooze = 10;
  strcpy(a.label, label);
  return a;
}

static void keep(FAR const pnut_alarm_t *alarms, int n)
{
  struct alarms_store_s store;
  uint8_t buf[8192];
  int len;
  int i;

  assert_int_equal(alarms_store_init(&store, 0, NULL, NULL), 0);
  for (i = 0; i < n; i++)
    {
      assert_int_equal(alarms_put(&store, &alarms[i], &g_tz, T0), 0);
    }

  len = alarms_encode(&store, buf, sizeof(buf));
  assert_true(len > 0);
  assert_int_equal(alarms_write(g_path, buf, (size_t)len), 0);
  alarms_store_deinit(&store);
}

/* The steps */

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

static void run(FAR const struct step_s *steps, int nsteps)
{
  struct pnut_loop_config_s config;
  struct alarms_config_s aconfig;
  pnut_time_change_t tc;
  int i;

  pnut_loop_defaults(&config);
  config.rundir = g_dir;
  config.timers = 64;
  config.fds    = 32;
  assert_int_equal(pnut_loop_create(&config, &g_loop), 0);
  assert_int_equal(pnut_ui_serve(g_loop, CLOCKAPP_UI, 0, &g_ui_handlers,
                                 NULL, &g_ui), 0);

  /* Time's zone on its topic, as Time gives it */

  assert_int_equal(pnut_time_change_advertise(g_loop, &g_time), 0);
  memset(&tc, 0, sizeof(tc));
  strcpy(tc.zone, "Europe/Warsaw");
  strcpy(tc.rule, RULE);
  tc.seq = 1;
  assert_int_equal(pnut_time_change_publish(g_time, &tc), 0);

  memset(&aconfig, 0, sizeof(aconfig));
  aconfig.path     = g_path;
  aconfig.who      = fake_who;
  aconfig.gettime  = fake_gettime;
  aconfig.zone     = fake_zone;
  assert_int_equal(alarms_init(g_alarms, &aconfig), 0);
  g_alarms_up = true;
  assert_int_equal(pnut_module_add(g_loop, &g_alarms->module), 0);

  clockapp_init(g_app);
  g_app->now = fake_now_ms;
  g_app->watch_path = g_watch;
  g_app->timers_path = g_timers;
  assert_int_equal(pnut_module_add(g_loop, &g_app->module), 0);
  for (i = 0; i < nsteps; i++)
    {
      assert_int_equal(pnut_timer_start(g_loop, steps[i].at, 0,
                                        step_timer, (FAR void *)&steps[i],
                                        NULL), 0);
    }

  pnut_loop_run(g_loop);
  pnut_topic_unadvertise(g_time);
  pnut_ui_close(&g_ui);
  pnut_loop_destroy(g_loop);
}

static int setup(void **state)
{
  strcpy(g_dir, "/tmp/pnut-clockapp-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  snprintf(g_path, sizeof(g_path), "%s/kept", g_dir);
  g_app = calloc(1, sizeof(*g_app));
  g_alarms = calloc(1, sizeof(*g_alarms));
  assert_non_null(g_app);
  assert_non_null(g_alarms);
  assert_int_equal(pnut_tz_parse(RULE, &g_tz), 0);
  g_offset = 0;
  g_ms = 0;
  snprintf(g_watch, sizeof(g_watch), "%s/data/stopwatch", g_dir);
  snprintf(g_timers, sizeof(g_timers), "%s/data/timers", g_dir);
  g_streaming = false;
  g_reason = PNUT_UI_WELCOME_REASON_OPENED;
  memset(&g_token, 0, sizeof(g_token));
  g_action[0] = '\0';
  g_action_id = 0;
  g_shows = g_sheets = g_nupdates = g_nrows = 0;
  g_resumes = g_leaves = 0;
  memset(&g_show, 0, sizeof(g_show));
  memset(&g_screen, 0, sizeof(g_screen));
  return 0;
}

static int teardown(void **state)
{
  char cmd[64];

  if (g_alarms_up)
    {
      alarms_deinit(g_alarms);
      g_alarms_up = false;
    }

  free(g_app);
  free(g_alarms);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
  assert_int_equal(system(cmd), 0);
  return 0;
}

/* A row of the last screen, by its id, or NULL */

static FAR const pnut_ui_row_t *row_of(uint32_t id)
{
  int i;

  for (i = 0; i < g_screen.content.list.rows_count; i++)
    {
      if (g_screen.content.list.rows[i].id == id)
        {
          return &g_screen.content.list.rows[i];
        }
    }

  return NULL;
}

/* The last Update of a Form's row, or NULL */

static FAR const pnut_ui_form_row_t *updated_row(void)
{
  if (g_nupdates == 0 ||
      g_updates[g_nupdates - 1].which_change !=
      PNUT_UI_UPDATE_REQUEST_FORM_ROW_TAG)
    {
      return NULL;
    }

  return &g_updates[g_nupdates - 1].change.form_row;
}

/* Clock's alarm in Time, or NULL */

static FAR pnut_alarm_t *kept(uint32_t id)
{
  return alarms_find(&g_alarms->store, CLOCK, id);
}

/* Every alarm in Time */

static int g_store_count(void)
{
  return g_alarms->store.count;
}

/* The three alarms of CL1, a timer of Clock's and another app's */

static void keep_cl1(void)
{
  pnut_alarm_t a[5];

  a[0] = alarm_of(1, 6 * 60 + 30, 0x1f, true, "Work");
  a[1] = alarm_of(2, 8 * 60, 0x60, false, "");
  a[2] = alarm_of(3, 4 * 60 + 45, 0, true, "Mountains");
  a[3] = alarm_of(CLOCKAPP_TIMER_FIRST, 0, 0, true, "Tea");
  a[3].at = T0 + 240;
  a[3].countdown = true;
  a[4] = alarm_of(1, 9 * 60, 0, true, "Not Clock's");
  strcpy(a[4].app, "org.pnut.calendar");
  a[4].kind = PNUT_ALARM_KIND_NOTIFY;
  keep(a, 5);
}

/****************************************************************************
 * Name: test_clock_words
 *
 * Description:
 *   A time of day; the weekdays of a repeat, runs of three or more with a
 *   dash, in the week's order; a text cut at a character's start.
 ****************************************************************************/

static void test_clock_words(void **state)
{
  char buf[64];

  clockapp_hhmm(6 * 60 + 30, buf, sizeof(buf));
  assert_string_equal(buf, "06:30");
  clockapp_hhmm(23 * 60 + 59, buf, sizeof(buf));
  assert_string_equal(buf, "23:59");

  clockapp_days(0x1f, false, buf, sizeof(buf));
  assert_string_equal(buf, "Mon\xe2\x80\x93" "Fri");
  clockapp_days(0x60, false, buf, sizeof(buf));
  assert_string_equal(buf, "Sat, Sun");
  clockapp_days(0x60, true, buf, sizeof(buf));
  assert_string_equal(buf, "Sun, Sat");
  clockapp_days(0x7f, false, buf, sizeof(buf));
  assert_string_equal(buf, "Every day");
  clockapp_days(0x15, false, buf, sizeof(buf));
  assert_string_equal(buf, "Mon, Wed, Fri");
  clockapp_days(0x6f, false, buf, sizeof(buf));
  assert_string_equal(buf, "Mon\xe2\x80\x93Thu, Sat, Sun");
  clockapp_days(0, false, buf, sizeof(buf));
  assert_string_equal(buf, "");

  clockapp_cut("Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87", buf, 4);
  assert_string_equal(buf, "Za");             /* Not half a letter */
  clockapp_cut("Work", buf, sizeof(buf));
  assert_string_equal(buf, "Work");
}

/****************************************************************************
 * Name: test_clock_detail
 *
 * Description:
 *   A row's detail: its repeat, then its label, cut at a character's
 *   start where the row's 49 bytes end.
 ****************************************************************************/

static void test_clock_detail(void **state)
{
  struct clockapp_alarm_s a;
  char buf[sizeof(((FAR pnut_ui_row_t *)0)->detail)];

  clockapp_init(g_app);
  memset(&a, 0, sizeof(a));
  a.id = 1;
  a.on = true;
  a.days = 0x1f;
  strcpy(a.label, "Work");
  clockapp_detail(g_app, &a, T0, buf, sizeof(buf));
  assert_string_equal(buf, "Mon\xe2\x80\x93" "Fri \xc2\xb7 Work");

  /* "Mon-Fri . " is 13 bytes: 35 are left, room for 17 two-byte letters
   * and half of the 18th, which is left out
   */

  strcpy(a.label, "\xc5\xbc\xc5\xbc\xc5\xbc\xc5\xbc\xc5\xbc\xc5\xbc"
                  "\xc5\xbc\xc5\xbc\xc5\xbc\xc5\xbc\xc5\xbc\xc5\xbc"
                  "\xc5\xbc\xc5\xbc\xc5\xbc\xc5\xbc\xc5\xbc\xc5\xbc"
                  "\xc5\xbc\xc5\xbc");
  clockapp_detail(g_app, &a, T0, buf, sizeof(buf));
  assert_int_equal(strlen(buf), 13 + 34);
  assert_int_equal((uint8_t)buf[strlen(buf) - 1], 0xbc);
}

/****************************************************************************
 * Name: test_clock_alarms
 *
 * Description:
 *   Opened: Alarms (CL1), Clock's alarms of Time by their time, each with
 *   its repeat (or Tomorrow only) and label, On or Off; its timer and
 *   another app's left out; Add an alarm last.  Its place given.
 ****************************************************************************/

static void test_clock_alarms(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, NULL },
  };

  FAR const pnut_ui_row_t *r;

  keep_cl1();
  run(steps, 1);
  assert_int_equal(g_shows, 1);
  assert_int_equal(g_show.screen, CLOCKAPP_ALARMS_SCR);
  assert_string_equal(g_show.title, "Alarms");
  assert_string_equal(g_show.middle, "Open");
  assert_int_equal(g_show.options_count, 2);
  assert_string_equal(g_show.options[0].label, "Turn on/off");
  assert_string_equal(g_show.options[1].label, "Delete alarm");
  assert_views(&g_show, CLOCKAPP_ALARMS_SCR);
  assert_int_equal(g_show.which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_int_equal(g_show.content.list.count, 4);
  assert_int_equal(g_show.content.list.rows_count, 4);

  r = &g_show.content.list.rows[0];
  assert_int_equal(r->id, 3);
  assert_string_equal(r->title, "04:45");
  assert_string_equal(r->detail, "Tomorrow only \xc2\xb7 Mountains");
  assert_string_equal(r->value.text, "On");

  r = &g_show.content.list.rows[1];
  assert_int_equal(r->id, 1);
  assert_string_equal(r->title, "06:30");
  assert_string_equal(r->detail, "Mon\xe2\x80\x93" "Fri \xc2\xb7 Work");

  r = &g_show.content.list.rows[2];
  assert_int_equal(r->id, 2);
  assert_string_equal(r->title, "08:00");
  assert_string_equal(r->detail, "Sat, Sun");
  assert_string_equal(r->value.text, "Off");

  r = &g_show.content.list.rows[3];
  assert_int_equal(r->id, CLOCKAPP_ROW_ADD);
  assert_string_equal(r->title, "Add an alarm");
  assert_string_equal(r->detail, "Letter keys type the time");
  assert_int_equal(r->trailer, PNUT_UI_ROW_TRAILER_CHEVRON);

  assert_true(g_resumes >= 1);
  assert_int_equal(g_resume.token.size, 4);
  assert_int_equal(g_leaves, 0);
}

/****************************************************************************
 * Name: test_clock_none
 *
 * Description:
 *   No alarms (no file yet): Add an alarm alone.  Back leaves.
 ****************************************************************************/

static void back(void)
{
  input(CLOCKAPP_ALARMS_SCR, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static void test_clock_none(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, back },
    { 500, NULL },
  };

  run(steps, 2);
  assert_int_equal(g_shows, 1);
  assert_int_equal(g_show.content.list.count, 1);
  assert_int_equal(g_show.content.list.rows[0].id, CLOCKAPP_ROW_ADD);
  assert_int_equal(g_show.options_count, 0);   /* The views alone */
  assert_views(&g_show, CLOCKAPP_ALARMS_SCR);
  assert_int_equal(g_leaves, 1);
}

/****************************************************************************
 * Name: test_clock_full
 *
 * Description:
 *   24 alarms: Time's two pages read; 20 rows shown, the rest a page the
 *   system UI asks; Add an alarm last says no more can be.
 ****************************************************************************/

static void ask_rows(void)
{
  page(CLOCKAPP_ALARMS_SCR, 20);
}

static void test_clock_full(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, ask_rows },
    { 600, NULL },
  };

  pnut_alarm_t a[CLOCKAPP_MAX];
  int i;

  for (i = 0; i < CLOCKAPP_MAX; i++)
    {
      a[i] = alarm_of(i + 1, 6 * 60 + i, 0x7f, true, "");
    }

  keep(a, CLOCKAPP_MAX);
  run(steps, 2);
  assert_int_equal(g_show.content.list.count, 25);
  assert_int_equal(g_show.content.list.rows_count, 20);
  assert_string_equal(g_show.content.list.rows[0].title, "06:00");
  assert_string_equal(g_show.content.list.rows[0].detail, "Every day");
  assert_int_equal(g_nrows, 1);
  assert_int_equal(g_rows.first, 20);
  assert_int_equal(g_rows.rows_count, 5);
  assert_string_equal(g_rows.rows[3].title, "06:23");
  assert_int_equal(g_rows.rows[4].id, CLOCKAPP_ROW_ADD);
  assert_string_equal(g_rows.rows[4].detail, "24 alarms at most");
}

/****************************************************************************
 * Name: test_clock_rings
 *
 * Description:
 *   An alarm goes off while Clock is open: Time's alarm topic has the
 *   alarms read again, its row "Ringing".  Shown again after Hidden, they
 *   are read again and shown.
 ****************************************************************************/

static void go_off(void)
{
  g_offset = 14 * 3600 + 45 * 60;         /* Saturday 04:45 in Warsaw */
  alarms_changed(g_alarms, 14 * 3600 + 45 * 60);
}

static int g_shows_rang;

static void hide(void)
{
  g_shows_rang = g_shows;
  push_kind(PNUT_UI_EVENT_HIDDEN_TAG);
}

static void shown(void)
{
  push_kind(PNUT_UI_EVENT_SHOWN_TAG);
}

static void test_clock_rings(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, go_off },
    { 500, hide },
    { 600, shown },
    { 800, NULL },
  };

  keep_cl1();
  run(steps, 4);
  assert_true(g_shows_rang >= 2);
  assert_int_equal(g_shows, g_shows_rang + 1);
  assert_non_null(row_of(3));
  assert_string_equal(row_of(3)->detail, "Ringing \xc2\xb7 Mountains");
}

/****************************************************************************
 * Name: test_clock_add
 *
 * Description:
 *   Add an alarm (Clock 2): its time asked first (Cat-Time, 07:00), then
 *   its Form (CL2): Time, Repeat "Once", Sound "Vibration only", Snooze
 *   "10 min, up to 3 times", Label; Options › Save alone.  Repeat's seven
 *   switches, Monday first; Snooze's Choice; the label typed.  Saved:
 *   set in Time whole, on, as id 1; back on Alarms, focused on it.
 ****************************************************************************/

static FAR const pnut_ui_show_request_t *g_seen[12];
static pnut_ui_show_request_t g_kept[12];
static int g_nseen;

static void see(void)
{
  assert_true(g_nseen < 12);
  g_kept[g_nseen] = g_show;
  g_seen[g_nseen] = &g_kept[g_nseen];
  g_nseen++;
}

static void add(void)
{
  input(CLOCKAPP_ALARMS_SCR, PNUT_UI_INPUT_ACTION_ROW_OPENED,
        CLOCKAPP_ROW_ADD, 0);
}

static void add_time(void)
{
  see();
  input_minutes(CLOCKAPP_TIME_SHEET, 6 * 60 + 30);
}

static void open_repeat(void)
{
  see();
  input(CLOCKAPP_EDIT_SCR, PNUT_UI_INPUT_ACTION_ROW_OPENED,
        CLOCKAPP_ROW_REPEAT, 0);
}

static void weekdays(void)
{
  int i;

  see();
  for (i = 1; i <= 5; i++)
    {
      input_on(CLOCKAPP_REPEAT_SCR, i, true);
    }

  input(CLOCKAPP_REPEAT_SCR, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static void open_snooze(void)
{
  see();
  input(CLOCKAPP_EDIT_SCR, PNUT_UI_INPUT_ACTION_ROW_OPENED,
        CLOCKAPP_ROW_SNOOZE, 0);
}

static void snooze5(void)
{
  see();
  input(CLOCKAPP_SNOOZE_SHEET, PNUT_UI_INPUT_ACTION_CHOICE_MADE, 6, 0);
}

static void label_gym(void)
{
  text(CLOCKAPP_EDIT_SCR, CLOCKAPP_ROW_LABEL, "Gym");
}

static void save(void)
{
  input(CLOCKAPP_EDIT_SCR, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN,
        CLOCKAPP_ROW_LABEL, CLOCKAPP_OPT_SAVE);
}

static void test_clock_add(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, add },
    { 400, add_time },
    { 500, open_repeat },
    { 600, weekdays },
    { 700, open_snooze },
    { 800, snooze5 },
    { 900, label_gym },
    { 1000, save },
    { 1200, NULL },
  };

  FAR const pnut_ui_show_request_t *in;
  FAR const pnut_ui_form_row_t *r;
  FAR pnut_alarm_t *a;

  g_nseen = 0;
  run(steps, 9);

  /* The time first */

  in = g_seen[0];
  assert_true(in->sheet);
  assert_int_equal(in->screen, CLOCKAPP_TIME_SHEET);
  assert_string_equal(in->title, "Alarm time");
  assert_int_equal(in->which_content, PNUT_UI_SHOW_REQUEST_TIME_TAG);
  assert_int_equal(in->content.time.minutes, 7 * 60);

  /* The Form */

  in = g_seen[1];
  assert_false(in->sheet);
  assert_int_equal(in->screen, CLOCKAPP_EDIT_SCR);
  assert_string_equal(in->title, "New alarm");
  assert_int_equal(in->options_count, 1);
  assert_string_equal(in->options[0].label, "Save");
  assert_int_equal(in->content.form.rows_count, 5);
  r = &in->content.form.rows[0];
  assert_int_equal(r->kind, PNUT_UI_FORM_ROW_KIND_TIME);
  assert_int_equal(r->value.minutes, 6 * 60 + 30);
  assert_string_equal(in->content.form.rows[1].value.text, "Once");
  assert_string_equal(in->content.form.rows[2].value.text,
                      "Vibration only");
  assert_string_equal(in->content.form.rows[3].value.text,
                      "10 min, up to 3 times");
  assert_int_equal(in->content.form.rows[4].kind,
                   PNUT_UI_FORM_ROW_KIND_TEXT);

  /* Repeat: Monday to Sunday, all off */

  in = g_seen[2];
  assert_int_equal(in->screen, CLOCKAPP_REPEAT_SCR);
  assert_int_equal(in->content.form.rows_count, 7);
  assert_string_equal(in->content.form.rows[0].label, "Monday");
  assert_string_equal(in->content.form.rows[6].label, "Sunday");
  assert_int_equal(in->content.form.rows[0].kind,
                   PNUT_UI_FORM_ROW_KIND_SWITCH);
  assert_false(in->content.form.rows[0].value.on);

  /* Back from it: the Form, its Repeat row focused and changed */

  in = g_seen[3];
  assert_int_equal(in->screen, CLOCKAPP_EDIT_SCR);
  assert_int_equal(in->focus, CLOCKAPP_ROW_REPEAT);
  assert_string_equal(in->content.form.rows[1].value.text,
                      "Mon\xe2\x80\x93" "Fri");

  /* Snooze's Choice, 10 min chosen; 5 min made: its row replaced */

  in = g_seen[4];
  assert_true(in->sheet);
  assert_int_equal(in->screen, CLOCKAPP_SNOOZE_SHEET);
  assert_int_equal(in->content.choice.items_count, 4);
  assert_string_equal(in->content.choice.items[0].title, "Off");
  assert_string_equal(in->content.choice.items[2].title, "10 min");
  assert_int_equal(in->content.choice.chosen, 11);
  assert_non_null(updated_row());
  assert_int_equal(updated_row()->id, CLOCKAPP_ROW_SNOOZE);
  assert_string_equal(updated_row()->value.text, "5 min, up to 3 times");

  /* Saved, and Alarms again, on it */

  a = kept(1);
  assert_non_null(a);
  assert_true(a->on);
  assert_int_equal(a->kind, PNUT_ALARM_KIND_RING);
  assert_int_equal(a->minute, 6 * 60 + 30);
  assert_int_equal(a->days, 0x1f);
  assert_int_equal(a->snooze, 5);
  assert_string_equal(a->label, "Gym");
  assert_int_equal(g_screen.screen, CLOCKAPP_ALARMS_SCR);
  assert_int_equal(g_screen.focus, 1);
  assert_non_null(row_of(1));
  assert_string_equal(row_of(1)->detail,
                      "Mon\xe2\x80\x93" "Fri \xc2\xb7 Gym");
}

/****************************************************************************
 * Name: test_clock_edit
 *
 * Description:
 *   An alarm opened (Enter): its Form, titled Alarm, Options › Save and
 *   Delete alarm.  Its time changed on Cat-Time: the row replaced.
 *   Hidden and Shown meanwhile: the Form again, the change kept, and an
 *   alarm's event read without Alarms shown over it.  Saved: Time has
 *   the new time, the label kept.
 ****************************************************************************/

static void open1(void)
{
  input(CLOCKAPP_ALARMS_SCR, PNUT_UI_INPUT_ACTION_ROW_OPENED, 1, 0);
}

static void open_time(void)
{
  see();
  input(CLOCKAPP_EDIT_SCR, PNUT_UI_INPUT_ACTION_ROW_OPENED,
        CLOCKAPP_ROW_TIME, 0);
}

static void time_0700(void)
{
  see();
  input_minutes(CLOCKAPP_TIME_SHEET, 7 * 60);
}

static void hide_edit(void)
{
  push_kind(PNUT_UI_EVENT_HIDDEN_TAG);
}

static void other_rings(void)
{
  g_offset = 14 * 3600 + 45 * 60;         /* Saturday 04:45 in Warsaw */
  alarms_changed(g_alarms, 14 * 3600 + 45 * 60);
}

static void shown_edit(void)
{
  push_kind(PNUT_UI_EVENT_SHOWN_TAG);
}

static void after_shown(void)
{
  see();
}

static void test_clock_edit(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open1 },
    { 400, open_time },
    { 500, time_0700 },
    { 600, hide_edit },
    { 700, other_rings },
    { 800, shown_edit },
    { 900, after_shown },
    { 1000, save },
    { 1200, NULL },
  };

  FAR const pnut_ui_show_request_t *in;
  FAR pnut_alarm_t *a;

  keep_cl1();
  g_nseen = 0;
  run(steps, 9);

  in = g_seen[0];
  assert_int_equal(in->screen, CLOCKAPP_EDIT_SCR);
  assert_string_equal(in->title, "Alarm");
  assert_int_equal(in->options_count, 2);
  assert_int_equal(in->options[1].id, CLOCKAPP_OPT_DELETE);
  assert_int_equal(in->content.form.rows[0].value.minutes, 6 * 60 + 30);
  assert_string_equal(in->content.form.rows[4].value.text, "Work");

  in = g_seen[1];
  assert_int_equal(in->screen, CLOCKAPP_TIME_SHEET);
  assert_int_equal(in->content.time.minutes, 6 * 60 + 30);
  assert_non_null(updated_row());
  assert_int_equal(updated_row()->id, CLOCKAPP_ROW_TIME);
  assert_int_equal(updated_row()->value.minutes, 7 * 60);

  /* Shown: the Form, the time as changed; never Alarms over it */

  in = g_seen[2];
  assert_int_equal(in->screen, CLOCKAPP_EDIT_SCR);
  assert_int_equal(in->content.form.rows[0].value.minutes, 7 * 60);

  a = kept(1);
  assert_non_null(a);
  assert_int_equal(a->minute, 7 * 60);
  assert_int_equal(a->days, 0x1f);
  assert_string_equal(a->label, "Work");
  assert_int_equal(g_screen.screen, CLOCKAPP_ALARMS_SCR);
}

/****************************************************************************
 * Name: test_clock_toggle
 *
 * Description:
 *   Options › Turn on/off flips the focused alarm in Time: 08:00 on, then
 *   06:30 off; the rows read again say so.  On Add an alarm it does
 *   nothing.
 ****************************************************************************/

static void toggle2(void)
{
  input(CLOCKAPP_ALARMS_SCR, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 2,
        CLOCKAPP_OPT_TOGGLE);
}

static void toggle1(void)
{
  input(CLOCKAPP_ALARMS_SCR, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 1,
        CLOCKAPP_OPT_TOGGLE);
}

static void toggle_add(void)
{
  input(CLOCKAPP_ALARMS_SCR, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN,
        CLOCKAPP_ROW_ADD, CLOCKAPP_OPT_TOGGLE);
  input(CLOCKAPP_ALARMS_SCR, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN,
        CLOCKAPP_ROW_ADD, CLOCKAPP_OPT_DELETE);
}

static void test_clock_toggle(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, toggle2 },
    { 400, toggle1 },
    { 500, toggle_add },
    { 700, NULL },
  };

  keep_cl1();
  run(steps, 4);
  assert_true(kept(2)->on);
  assert_int_not_equal(kept(2)->next, 0);
  assert_false(kept(1)->on);
  assert_true(kept(3)->on);
  assert_string_equal(row_of(2)->value.text, "On");
  assert_string_equal(row_of(1)->value.text, "Off");
  assert_int_equal(g_sheets, 0);
  assert_int_equal(g_store_count(), 5);
}

/****************************************************************************
 * Name: test_clock_delete
 *
 * Description:
 *   Options › Delete alarm asks first, naming it ("Delete the 06:30
 *   alarm?", its repeat and label); Cancel keeps it, Delete removes that
 *   one from Time, the others kept.  From an alarm's Form too, back to
 *   Alarms.
 ****************************************************************************/

static void delete1(void)
{
  input(CLOCKAPP_ALARMS_SCR, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 1,
        CLOCKAPP_OPT_DELETE);
}

static void cancel_ask(void)
{
  see();
  input(CLOCKAPP_ASK_SHEET, PNUT_UI_INPUT_ACTION_CANCELLED, 0, 0);
}

static void confirm_ask(void)
{
  input(CLOCKAPP_ASK_SHEET, PNUT_UI_INPUT_ACTION_CONFIRMED, 0, 0);
}

static void open3(void)
{
  input(CLOCKAPP_ALARMS_SCR, PNUT_UI_INPUT_ACTION_ROW_OPENED, 3, 0);
}

static void delete_from_form(void)
{
  input(CLOCKAPP_EDIT_SCR, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN,
        CLOCKAPP_ROW_TIME, CLOCKAPP_OPT_DELETE);
}

static void test_clock_delete(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, delete1 },
    { 400, cancel_ask },
    { 500, delete1 },
    { 600, confirm_ask },
    { 700, open3 },
    { 800, delete_from_form },
    { 900, confirm_ask },
    { 1100, NULL },
  };

  FAR const pnut_ui_show_request_t *in;

  keep_cl1();
  g_nseen = 0;
  run(steps, 8);

  in = g_seen[0];
  assert_true(in->sheet);
  assert_int_equal(in->which_content, PNUT_UI_SHOW_REQUEST_CONFIRM_TAG);
  assert_string_equal(in->content.confirm.question,
                      "Delete the 06:30 alarm?");
  assert_string_equal(in->content.confirm.detail,
                      "Mon\xe2\x80\x93" "Fri \xc2\xb7 Work");
  assert_string_equal(in->content.confirm.confirm, "Delete");

  assert_null(kept(1));
  assert_null(kept(3));
  assert_non_null(kept(2));
  assert_non_null(kept(CLOCKAPP_TIMER_FIRST));
  assert_int_equal(g_store_count(), 3);
  assert_int_equal(g_screen.screen, CLOCKAPP_ALARMS_SCR);
  assert_int_equal(g_screen.content.list.count, 2);
}

/****************************************************************************
 * Name: test_clock_discard
 *
 * Description:
 *   Back from an alarm unchanged: Alarms at once.  Changed (its label
 *   typed): "Discard your changes?" first; Cancel stays on it, Discard
 *   goes back with Time's alarm as it was.  Add an alarm's time
 *   cancelled adds none.
 ****************************************************************************/

static void back_form(void)
{
  input(CLOCKAPP_EDIT_SCR, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static void label_nap(void)
{
  text(CLOCKAPP_EDIT_SCR, CLOCKAPP_ROW_LABEL, "Nap");
}

static void back_seen(void)
{
  see();
  back_form();
}

static void cancel_time(void)
{
  input(CLOCKAPP_TIME_SHEET, PNUT_UI_INPUT_ACTION_CANCELLED, 0, 0);
}

static int g_sheets_at;

static void count_sheets(void)
{
  g_sheets_at = g_sheets;
}

static void test_clock_discard(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open1 },
    { 400, back_form },
    { 500, count_sheets },
    { 600, open1 },
    { 700, label_nap },
    { 800, back_form },
    { 900, cancel_ask },
    { 1000, back_seen },
    { 1100, confirm_ask },
    { 1200, add },
    { 1300, cancel_time },
    { 1500, NULL },
  };

  FAR const pnut_ui_show_request_t *in;

  keep_cl1();
  g_nseen = 0;
  run(steps, 12);
  assert_int_equal(g_sheets_at, 0);

  in = g_seen[0];
  assert_int_equal(in->screen, CLOCKAPP_ASK_SHEET);
  assert_string_equal(in->content.confirm.question,
                      "Discard your changes?");
  assert_string_equal(in->content.confirm.confirm, "Discard");

  assert_string_equal(kept(1)->label, "Work");
  assert_int_equal(g_store_count(), 5);
  assert_int_equal(g_screen.screen, CLOCKAPP_ALARMS_SCR);
  assert_int_equal(g_screen.focus, 1);
}

/****************************************************************************
 * Name: test_clock_add_full
 *
 * Description:
 *   With 24 alarms, Add an alarm asks no time.
 ****************************************************************************/

static void test_clock_add_full(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, add },
    { 500, NULL },
  };

  pnut_alarm_t a[CLOCKAPP_MAX];
  int i;

  for (i = 0; i < CLOCKAPP_MAX; i++)
    {
      a[i] = alarm_of(i + 1, 6 * 60 + i, 0x7f, true, "");
    }

  keep(a, CLOCKAPP_MAX);
  run(steps, 2);
  assert_int_equal(g_sheets, 0);
  assert_int_equal(g_screen.screen, CLOCKAPP_ALARMS_SCR);
}

/****************************************************************************
 * Name: test_clock_watch_words
 *
 * Description:
 *   A stopwatch's exact time, to 0.1 s, hours shown from the first; its
 *   minutes while it runs.
 ****************************************************************************/

static void test_clock_watch_words(void **state)
{
  char buf[32];

  clockapp_exact(0, buf, sizeof(buf));
  assert_string_equal(buf, "0:00.0");
  clockapp_exact(418400, buf, sizeof(buf));
  assert_string_equal(buf, "6:58.4");
  clockapp_exact(3723456, buf, sizeof(buf));
  assert_string_equal(buf, "1:02:03.4");
  clockapp_exact(-5, buf, sizeof(buf));
  assert_string_equal(buf, "0:00.0");
  clockapp_minutes(59999, buf, sizeof(buf));
  assert_string_equal(buf, "0 min");
  clockapp_minutes(12 * 60000 + 5000, buf, sizeof(buf));
  assert_string_equal(buf, "12 min");
  clockapp_minutes(80 * 60000, buf, sizeof(buf));
  assert_string_equal(buf, "1 h 20 min");
}

/****************************************************************************
 * Name: test_clock_watch
 *
 * Description:
 *   Alarms › Options › Stopwatch (until U-V): "0:00.0", middle Start,
 *   Options › Alarms.  Started: minutes, "Running since 14:00:00", middle
 *   Lap, Options › Stop; its row updated as the minute comes.  Two laps,
 *   the newest first, each its own exact time; Stop: the exact total,
 *   "Stopped", middle Resume, Options › Reset.  Each kept in its file,
 *   as another start of the app reads it.
 ****************************************************************************/

static void to_watch(void)
{
  input_view(CLOCKAPP_ALARMS_SCR, CLOCKAPP_WATCH_SCR);
}

static void watch_middle(void)
{
  see();
  input(CLOCKAPP_WATCH_SCR, PNUT_UI_INPUT_ACTION_ROW_OPENED,
        CLOCKAPP_ROW_TOTAL, 0);
}

static void near_minute(void)
{
  see();
  g_ms = 59900;                           /* The minute 0.1 s away */
  input(CLOCKAPP_WATCH_SCR, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN,
        CLOCKAPP_ROW_TOTAL, 0);           /* Nothing: no such option */
  push_kind(PNUT_UI_EVENT_HIDDEN_TAG);
  push_kind(PNUT_UI_EVENT_SHOWN_TAG);     /* Its timer armed again */
}

static void minute_comes(void)
{
  g_ms = 60000;                           /* As the timer is due */
}

static void lap1(void)
{
  g_ms = 61500;
  watch_middle();
}

static void lap2(void)
{
  g_ms = 125300;
  watch_middle();
}

static void watch_stop(void)
{
  see();
  g_ms = 130000;
  input(CLOCKAPP_WATCH_SCR, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN,
        CLOCKAPP_ROW_LAP + 2, CLOCKAPP_OPT_STOP);
}

static void watch_seen(void)
{
  see();
}

static void test_clock_watch(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, to_watch },
    { 400, watch_middle },
    { 500, near_minute },
    { 560, minute_comes },
    { 900, lap1 },
    { 1000, lap2 },
    { 1100, watch_stop },
    { 1200, watch_seen },
    { 1300, NULL },
  };

  FAR const pnut_ui_show_request_t *in;
  FAR const pnut_ui_list_t *l;
  struct clockapp_s *again;
  int i;

  g_nseen = 0;
  run(steps, 9);

  /* Idle */

  in = g_seen[0];
  assert_int_equal(in->screen, CLOCKAPP_WATCH_SCR);
  assert_string_equal(in->title, "Stopwatch");
  assert_string_equal(in->middle, "Start");
  assert_int_equal(in->options_count, 0);
  assert_views(in, CLOCKAPP_WATCH_SCR);
  assert_int_equal(in->content.list.count, 1);
  assert_string_equal(in->content.list.rows[0].title, "0:00.0");

  /* Running */

  in = g_seen[1];
  assert_string_equal(in->middle, "Lap");
  assert_int_equal(in->options[0].id, CLOCKAPP_OPT_STOP);
  assert_string_equal(in->content.list.rows[0].title, "0 min");
  assert_string_equal(in->content.list.rows[0].detail,
                      "Running since 14:00:00");

  /* The minute, as an Update of the total's row */

  for (i = 0; i < g_nupdates; i++)
    {
      if (g_updates[i].which_change == PNUT_UI_UPDATE_REQUEST_ROW_TAG)
        {
          break;
        }
    }

  assert_true(i < g_nupdates);
  assert_int_equal(g_updates[i].screen, CLOCKAPP_WATCH_SCR);
  assert_int_equal(g_updates[i].change.row.id, CLOCKAPP_ROW_TOTAL);
  assert_string_equal(g_updates[i].change.row.title, "1 min");

  /* Two laps, the newest first */

  in = g_seen[4];
  l = &in->content.list;
  assert_int_equal(l->count, 3);
  assert_string_equal(l->rows[1].title, "Lap 2");
  assert_int_equal(l->rows[1].id, CLOCKAPP_ROW_LAP + 2);
  assert_string_equal(l->rows[1].value.text, "1:03.8");
  assert_string_equal(l->rows[2].title, "Lap 1");
  assert_string_equal(l->rows[2].value.text, "1:01.5");

  /* Stopped */

  in = g_seen[5];
  assert_string_equal(in->middle, "Resume");
  assert_int_equal(in->options[0].id, CLOCKAPP_OPT_RESET);
  assert_string_equal(in->content.list.rows[0].title, "2:10.0");
  assert_string_equal(in->content.list.rows[0].detail, "Stopped");

  /* Kept */

  again = calloc(1, sizeof(*again));
  assert_non_null(again);
  clockapp_init(again);
  again->watch_path = g_watch;
  assert_int_equal(clockapp_watch_load(again), 0);
  assert_false(again->watch.running);
  assert_int_equal(again->watch.base, 130000);
  assert_int_equal(again->watch.nlaps, 2);
  assert_int_equal(again->watch.laps[0], 61500);
  assert_int_equal(again->watch.laps[1], 125300);
  free(again);
}

/****************************************************************************
 * Name: test_clock_watch_kept
 *
 * Description:
 *   A stopwatch left running (Back, a restart) runs on: started again
 *   with its place, Clock opens on it, the minutes counted from its
 *   start.  Resumed, then Reset: back to "0:00.0", the file so.  A file
 *   that does not hold together is a reset stopwatch.
 ****************************************************************************/

static void resume_watch(void)
{
  see();
  input(CLOCKAPP_WATCH_SCR, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN,
        CLOCKAPP_ROW_TOTAL, CLOCKAPP_OPT_STOP);
}

static void reset_watch(void)
{
  see();
  input(CLOCKAPP_WATCH_SCR, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN,
        CLOCKAPP_ROW_TOTAL, CLOCKAPP_OPT_RESET);
}

static void test_clock_watch_kept(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, resume_watch },
    { 400, reset_watch },
    { 500, watch_seen },
    { 600, NULL },
  };

  FAR const pnut_ui_show_request_t *in;
  struct clockapp_s *was;
  FILE *f;

  /* Started 25 minutes before, a lap at 3 minutes */

  was = calloc(1, sizeof(*was));
  assert_non_null(was);
  clockapp_init(was);
  was->watch_path = g_watch;
  was->watch.running = true;
  was->watch.start = (T0 - 25 * 60) * (int64_t)1000;
  was->watch.nlaps = 1;
  was->watch.laps[0] = 180000;
  assert_int_equal(clockapp_watch_save(was), 0);
  free(was);

  g_reason = PNUT_UI_WELCOME_REASON_RESUMED;
  g_token.bytes[0] = 'c';
  g_token.bytes[1] = CLOCKAPP_WATCH_SCR;
  g_token.size = 4;
  g_nseen = 0;
  run(steps, 4);

  in = g_seen[0];
  assert_int_equal(in->screen, CLOCKAPP_WATCH_SCR);
  assert_string_equal(in->content.list.rows[0].title, "25 min");
  assert_string_equal(in->content.list.rows[1].title, "Lap 1");
  assert_string_equal(in->content.list.rows[1].value.text, "3:00.0");

  in = g_seen[1];
  assert_string_equal(in->content.list.rows[0].title, "25:00.0");

  in = g_seen[2];
  assert_string_equal(in->middle, "Start");
  assert_int_equal(in->content.list.count, 1);
  assert_string_equal(in->content.list.rows[0].title, "0:00.0");

  was = calloc(1, sizeof(*was));
  assert_non_null(was);
  clockapp_init(was);
  was->watch_path = g_watch;
  assert_int_equal(clockapp_watch_load(was), 0);
  assert_false(was->watch.running);
  assert_int_equal(was->watch.base, 0);
  assert_int_equal(was->watch.nlaps, 0);

  /* Garbage: refused, reset */

  f = fopen(g_watch, "wb");
  assert_non_null(f);
  fputs("pstw\x01\x01\x63 not a stopwatch", f);
  fclose(f);
  assert_int_equal(clockapp_watch_load(was), -EINVAL);
  assert_int_equal(was->watch.nlaps, 0);
  free(was);
}

/****************************************************************************
 * Name: test_clock_watch_laps
 *
 * Description:
 *   20 laps at most: then Lap is off; the 21 rows come in two pages.
 ****************************************************************************/

static void three_laps(void)
{
  int i;

  for (i = 0; i < 3; i++)                 /* As the calls in flight allow */
    {
      g_ms += 1000;
      input(CLOCKAPP_WATCH_SCR, PNUT_UI_INPUT_ACTION_ROW_OPENED,
            CLOCKAPP_ROW_TOTAL, 0);
    }
}

static void watch_page(void)
{
  page(CLOCKAPP_WATCH_SCR, 20);
}

static void test_clock_watch_laps(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, to_watch },
    { 400, watch_middle },
    { 500, three_laps },
    { 550, three_laps },
    { 600, three_laps },
    { 650, three_laps },
    { 700, three_laps },
    { 750, three_laps },
    { 800, three_laps },
    { 900, watch_page },
    { 1000, NULL },
  };

  g_nseen = 0;
  run(steps, 11);
  assert_int_equal(g_show.screen, CLOCKAPP_WATCH_SCR);
  assert_true(g_show.middle_off);
  assert_int_equal(g_show.content.list.count, 21);
  assert_int_equal(g_show.content.list.rows_count, 20);
  assert_string_equal(g_show.content.list.rows[1].title, "Lap 20");
  assert_int_equal(g_rows.screen, CLOCKAPP_WATCH_SCR);
  assert_int_equal(g_rows.first, 20);
  assert_int_equal(g_rows.rows_count, 1);
  assert_string_equal(g_rows.rows[0].title, "Lap 1");
  assert_string_equal(g_rows.rows[0].value.text, "0:03.0");  /* 3 a step */
}

/****************************************************************************
 * Name: test_clock_notified
 *
 * Description:
 *   Started for its "Missed alarm" notification (Welcome, open): Alarms,
 *   focused on that alarm.  An action not Clock's, or naming no alarm, is
 *   left alone.
 ****************************************************************************/

static void test_clock_notified(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, NULL },
  };

  keep_cl1();
  g_reason = PNUT_UI_WELCOME_REASON_NOTIFIED;
  strcpy(g_action, "open");
  g_action_id = 2;
  run(steps, 1);
  assert_int_equal(g_screen.screen, CLOCKAPP_ALARMS_SCR);
  assert_int_equal(g_screen.focus, 2);

  assert_int_equal(clockapp_notified(g_app, "open",
                                     (FAR const uint8_t *)"\0\0\0\0", 4),
                   -EINVAL);
  assert_int_equal(clockapp_notified(g_app, "dial",
                                     (FAR const uint8_t *)"\1\0\0\0", 4),
                   -EINVAL);
  assert_int_equal(clockapp_notified(g_app, "stop",
                                     (FAR const uint8_t *)"\1\0\0", 3),
                   -EINVAL);
}

/****************************************************************************
 * Name: test_clock_notified_stop
 *
 * Description:
 *   An alarm snoozed, its "Snoozed until" notification's Stop pressed
 *   while Clock is open (Notified, stop): Time stops that alarm's snooze,
 *   and Alarms shows it, focused, no longer snoozed.  The other alarms
 *   are left as they were.
 ****************************************************************************/

static void snooze3(void)
{
  assert_int_equal(alarms_snooze(&g_alarms->store, CLOCK, 3, 0,
                                 T0 + g_offset), 0);
}

static void notified_stop(void)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_NOTIFIED_TAG;
  strcpy(ev.kind.notified.action, "stop");
  ev.kind.notified.action_data.bytes[0] = 3;
  ev.kind.notified.action_data.size = 4;
  ev.kind.notified.notification = 12;
  push(&ev);
}

static void test_clock_notified_stop(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, go_off },
    { 400, snooze3 },
    { 500, open1 },
    { 600, notified_stop },
    { 800, NULL },
  };

  keep_cl1();
  run(steps, 5);
  assert_non_null(kept(3));
  assert_int_equal(kept(3)->until, 0);
  assert_false(kept(3)->ringing);
  assert_int_equal(g_screen.screen, CLOCKAPP_ALARMS_SCR);
  assert_int_equal(g_screen.focus, 3);
  assert_string_equal(row_of(3)->detail, "Once \xc2\xb7 Mountains");
  assert_string_equal(row_of(3)->value.text, "Off");
  assert_true(kept(1)->on);
}

/****************************************************************************
 * Name: test_clock_notified_closed
 *
 * Description:
 *   Clock closed, an alarm snoozed: its notification's Stop starts Clock
 *   (Welcome, stop), which stops the snooze in Time once Time's alarms
 *   are reached, and shows it on Alarms, focused.
 ****************************************************************************/

static void test_clock_notified_closed(void **state)
{
  static const struct step_s steps[] =
  {
    { 500, NULL },
  };

  struct alarms_store_s store;
  pnut_alarm_t a[2];
  FAR pnut_alarm_t *s;
  uint8_t buf[4096];
  int len;

  /* 06:30's alarm rang at 13:55 and was snoozed until 14:05 */

  a[0] = alarm_of(1, 6 * 60 + 30, 0x1f, true, "Work");
  a[1] = alarm_of(2, 8 * 60, 0x60, true, "");
  assert_int_equal(alarms_store_init(&store, 0, NULL, NULL), 0);
  assert_int_equal(alarms_put(&store, &a[0], &g_tz, T0), 0);
  assert_int_equal(alarms_put(&store, &a[1], &g_tz, T0), 0);
  s = alarms_find(&store, CLOCK, 1);
  assert_non_null(s);
  s->rang    = T0 - 300;
  s->due     = T0 - 300;
  s->until   = T0 + 300;
  s->snoozed = 1;
  len = alarms_encode(&store, buf, sizeof(buf));
  assert_true(len > 0);
  assert_int_equal(alarms_write(g_path, buf, (size_t)len), 0);
  alarms_store_deinit(&store);

  g_reason = PNUT_UI_WELCOME_REASON_NOTIFIED;
  strcpy(g_action, "stop");
  g_action_id = 1;
  run(steps, 1);
  assert_int_equal(kept(1)->until, 0);
  assert_false(kept(1)->ringing);
  assert_true(kept(1)->on);               /* It repeats: on as it was */
  assert_true(kept(2)->on);
  assert_int_equal(g_screen.screen, CLOCKAPP_ALARMS_SCR);
  assert_int_equal(g_screen.focus, 1);
  assert_string_equal(row_of(1)->detail,
                      "Mon\xe2\x80\x93" "Fri \xc2\xb7 Work");
}

/****************************************************************************
 * Name: test_clock_notified_kept
 *
 * Description:
 *   An alarm open with changes not saved: a notification's Stop stops the
 *   snooze, but the alarm stays open, as it was.
 ****************************************************************************/

static void label_kept(void)
{
  text(CLOCKAPP_EDIT_SCR, CLOCKAPP_ROW_LABEL, "Gym");
}

static void edit_seen(void)
{
  see();
}

static void test_clock_notified_kept(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, go_off },
    { 400, snooze3 },
    { 500, open1 },
    { 550, label_kept },
    { 600, notified_stop },
    { 800, edit_seen },
    { 900, NULL },
  };

  keep_cl1();
  g_nseen = 0;
  run(steps, 7);
  assert_int_equal(kept(3)->until, 0);
  assert_int_equal(g_screen.screen, CLOCKAPP_EDIT_SCR);
  assert_int_equal(g_seen[0]->screen, CLOCKAPP_EDIT_SCR);
  assert_string_equal(g_app->edit.a.label, "Gym");
  assert_true(g_app->edit.changed);
}

/****************************************************************************
 * Name: test_clock_views
 *
 * Description:
 *   The header's views (U-V): Alarms first, both views named, Alarms
 *   marked; Stopwatch chosen: its screen, marked, its place kept; Alarms
 *   chosen again: read again and shown.  A view not Clock's, or chosen on
 *   a screen gone meanwhile, changes nothing.
 ****************************************************************************/

static void views_seen(void)
{
  see();
}

static void choose_watch(void)
{
  see();
  input_view(CLOCKAPP_ALARMS_SCR, CLOCKAPP_WATCH_SCR);
}

static void choose_stale(void)
{
  see();
  input_view(CLOCKAPP_ALARMS_SCR, CLOCKAPP_ALARMS_SCR);  /* Gone: none */
  input_view(CLOCKAPP_WATCH_SCR, 99);                    /* Not Clock's */
}

static void choose_alarms(void)
{
  see();
  input_view(CLOCKAPP_WATCH_SCR, CLOCKAPP_ALARMS_SCR);
}

static void test_clock_views(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, choose_watch },
    { 400, choose_stale },
    { 500, choose_alarms },
    { 700, views_seen },
    { 800, NULL },
  };

  keep_cl1();
  g_nseen = 0;
  run(steps, 5);
  assert_int_equal(g_nseen, 4);

  assert_int_equal(g_seen[0]->screen, CLOCKAPP_ALARMS_SCR);
  assert_views(g_seen[0], CLOCKAPP_ALARMS_SCR);
  assert_int_equal(g_seen[0]->options_count, 2);
  assert_int_equal(g_seen[0]->options[0].id, CLOCKAPP_OPT_TOGGLE);
  assert_int_equal(g_seen[0]->options[1].id, CLOCKAPP_OPT_DELETE);

  assert_int_equal(g_seen[1]->screen, CLOCKAPP_WATCH_SCR);
  assert_views(g_seen[1], CLOCKAPP_WATCH_SCR);

  /* Nothing for the stale or the stranger's: the Stopwatch still */

  assert_int_equal(g_seen[2]->screen, CLOCKAPP_WATCH_SCR);

  assert_int_equal(g_seen[3]->screen, CLOCKAPP_ALARMS_SCR);
  assert_views(g_seen[3], CLOCKAPP_ALARMS_SCR);
  assert_int_equal(g_seen[3]->content.list.count, 4);
  assert_int_equal(g_resume.token.bytes[1], CLOCKAPP_ALARMS_SCR);
  assert_null(g_app->tick);
  assert_int_equal(g_shows, 3);
}

/****************************************************************************
 * Name: test_clock_timer_start
 *
 * Description:
 *   The Timer view (CL4, clock.md's Clock 3), from the header's menu:
 *   none yet, New timer alone, its middle Start.  New timer asks its
 *   minutes (the Number sheet, 5, 1 to 1440); 6 set: kept in its file,
 *   started at once, handed to Time as an alarm counting down to 14:06,
 *   named "6 min"; its row says when it ends and how long is left, bold,
 *   its own action Pause.  As a minute goes, its row alone is updated.
 *   Paused: gone from Time, the seconds left kept; resumed: in Time
 *   again, as long as was left.  The file read back holds it.
 ****************************************************************************/

static void to_timer(void)
{
  see();
  input_view(CLOCKAPP_ALARMS_SCR, CLOCKAPP_TIMER_SCR);
}

static void timer_none(void)
{
  see();
  input(CLOCKAPP_TIMER_SCR, PNUT_UI_INPUT_ACTION_ROW_OPENED,
        CLOCKAPP_ROW_ADD, 0);
}

static void input_number(uint32_t screen, int64_t number)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = screen;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_VALUE_SET;
  ev.kind.input.which_value = PNUT_UI_INPUT_NUMBER_TAG;
  ev.kind.input.value.number = number;
  push(&ev);
}

static void six_minutes(void)
{
  see();                                  /* The sheet */
  input_number(CLOCKAPP_MINUTES_SHEET, 6);
}

static void near_timer_minute(void)
{
  see();                                  /* Started */
  g_ms = 59990;                           /* 5 min 0.01 s to go */
  g_nupdates = 0;
  push_kind(PNUT_UI_EVENT_HIDDEN_TAG);
  push_kind(PNUT_UI_EVENT_SHOWN_TAG);     /* Its timer armed again */
}

static void timer_minute_comes(void)
{
  g_ms = 60050;                           /* As the timer is due */
}

static void timer_pause(void)
{
  g_ms = 0;
  g_offset = 90;                          /* 4 min 30 s to go */
  input(CLOCKAPP_TIMER_SCR, PNUT_UI_INPUT_ACTION_MIDDLE,
        CLOCKAPP_TIMER_FIRST, 0);
}

static bool g_paused_gone;

static void timer_resume(void)
{
  see();                                  /* Paused */
  g_paused_gone = kept(CLOCKAPP_TIMER_FIRST) == NULL;
  g_offset = 600;
  input(CLOCKAPP_TIMER_SCR, PNUT_UI_INPUT_ACTION_MIDDLE,
        CLOCKAPP_TIMER_FIRST, 0);
}

static void timer_seen(void)
{
  see();
}

static void test_clock_timer_start(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, to_timer },
    { 400, timer_none },
    { 500, six_minutes },
    { 600, near_timer_minute },
    { 630, timer_minute_comes },
    { 800, timer_pause },
    { 900, timer_resume },
    { 1000, timer_seen },
    { 1100, NULL },
  };

  FAR const pnut_ui_show_request_t *in;
  FAR const pnut_ui_row_t *r;
  FAR pnut_alarm_t *a;
  struct clockapp_s *again;
  int i;

  g_nseen = 0;
  run(steps, 9);
  assert_int_equal(g_nseen, 6);

  /* None yet */

  in = g_seen[1];
  assert_int_equal(in->screen, CLOCKAPP_TIMER_SCR);
  assert_string_equal(in->title, "Timer");
  assert_views(in, CLOCKAPP_TIMER_SCR);
  assert_int_equal(in->options_count, 0);
  assert_string_equal(in->middle, "Start");
  assert_int_equal(in->content.list.count, 1);
  r = &in->content.list.rows[0];
  assert_int_equal(r->id, CLOCKAPP_ROW_ADD);
  assert_string_equal(r->title, "New timer");
  assert_string_equal(r->detail, "Letter keys type minutes");
  assert_false(r->acts);

  /* Its minutes asked */

  in = g_seen[2];
  assert_true(in->sheet);
  assert_int_equal(in->screen, CLOCKAPP_MINUTES_SHEET);
  assert_string_equal(in->title, "New timer");
  assert_int_equal(in->which_content, PNUT_UI_SHOW_REQUEST_NUMBER_TAG);
  assert_int_equal(in->content.number.value, 5);
  assert_int_equal(in->content.number.min, 1);
  assert_int_equal(in->content.number.max, 1440);
  assert_string_equal(in->content.number.unit, "min");

  /* Started: 6 min to 14:06 */

  in = g_seen[3];
  assert_int_equal(in->screen, CLOCKAPP_TIMER_SCR);
  assert_int_equal(in->content.list.count, 2);
  assert_int_equal(in->focus, CLOCKAPP_TIMER_FIRST);
  assert_string_equal(in->middle, "Pause");
  assert_int_equal(in->options_count, 2);
  assert_int_equal(in->options[0].id, CLOCKAPP_OPT_CANCEL);
  assert_string_equal(in->options[0].letter, "c");
  assert_int_equal(in->options[1].id, CLOCKAPP_OPT_DEL_TIMER);
  assert_string_equal(in->options[1].letter, "x");
  r = &in->content.list.rows[0];
  assert_int_equal(r->id, CLOCKAPP_TIMER_FIRST);
  assert_string_equal(r->title, "6 min");
  assert_string_equal(r->detail,
                      "Ends 14:06 \xc2\xb7 about 6 min left");
  assert_true(r->unread);
  assert_true(r->acts);

  /* A minute gone: its row alone */

  for (i = 0; i < g_nupdates; i++)
    {
      if (g_updates[i].which_change == PNUT_UI_UPDATE_REQUEST_ROW_TAG)
        {
          break;
        }
    }

  assert_true(i < g_nupdates);
  assert_int_equal(g_updates[i].screen, CLOCKAPP_TIMER_SCR);
  assert_int_equal(g_updates[i].change.row.id, CLOCKAPP_TIMER_FIRST);
  assert_string_equal(g_updates[i].change.row.detail,
                      "Ends 14:06 \xc2\xb7 about 5 min left");

  /* Paused, 4 min 30 s left; gone from Time */

  assert_true(g_paused_gone);
  in = g_seen[4];
  assert_string_equal(in->middle, "Resume");
  assert_string_equal(in->content.list.rows[0].detail,
                      "Paused \xc2\xb7 about 5 min left");
  assert_false(in->content.list.rows[0].unread);

  /* Resumed at 14:10: in Time to 14:14:30 */

  a = kept(CLOCKAPP_TIMER_FIRST);
  assert_non_null(a);
  assert_true(a->countdown);
  assert_int_equal(a->kind, PNUT_ALARM_KIND_RING);
  assert_int_equal(a->at, T0 + 600 + 270);
  assert_string_equal(a->label, "6 min");
  in = g_seen[5];
  assert_string_equal(in->middle, "Pause");
  assert_string_equal(in->content.list.rows[0].detail,
                      "Ends 14:14 \xc2\xb7 about 5 min left");

  /* Kept */

  again = calloc(1, sizeof(*again));
  assert_non_null(again);
  clockapp_init(again);
  again->timers_path = g_timers;
  assert_int_equal(clockapp_timers_load(again), 0);
  assert_true(again->timers[0].used);
  assert_int_equal(again->timers[0].minutes, 6);
  assert_int_equal(again->timers[0].state, CLOCKAPP_TIMER_RUNNING);
  assert_int_equal(again->timers[0].end, T0 + 600 + 270);
  assert_false(again->timers[1].used);
  free(again);
}

/****************************************************************************
 * Name: test_clock_timer_rings
 *
 * Description:
 *   A timer Time holds that Clock's file lost (Tea, 4 min) is taken in.
 *   It goes off: its row "Ringing", the middle Stop; +1 min on the
 *   ringing screen (Time's snooze of a minute): running again to 14:05,
 *   its last minute counted in seconds;
 *   it goes off again, Stop: Time removes it, and it is "4 min · not
 *   started", ready to start again.
 ****************************************************************************/

static void timer_view_tea(void)
{
  see();
  input_view(CLOCKAPP_ALARMS_SCR, CLOCKAPP_TIMER_SCR);
}

static void tea_goes_off(void)
{
  see();
  g_offset = 240;
  alarms_due(&g_alarms->store, &g_tz, T0 + g_offset);
}

static void tea_plus_minute(void)
{
  see();                                  /* Ringing */
  assert_int_equal(alarms_snooze(&g_alarms->store, CLOCK,
                                 CLOCKAPP_TIMER_FIRST, 1, T0 + g_offset),
                   0);
}

static void tea_again(void)
{
  see();                                  /* +1 min */
  g_offset = 300;
  alarms_due(&g_alarms->store, &g_tz, T0 + g_offset);
}

static void tea_stop(void)
{
  see();                                  /* Ringing again */
  input(CLOCKAPP_TIMER_SCR, PNUT_UI_INPUT_ACTION_MIDDLE,
        CLOCKAPP_TIMER_FIRST, 0);
}

static void test_clock_timer_rings(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, timer_view_tea },
    { 400, tea_goes_off },
    { 500, tea_plus_minute },
    { 600, tea_again },
    { 700, tea_stop },
    { 800, timer_seen },
    { 900, NULL },
  };

  FAR const pnut_ui_row_t *r;

  keep_cl1();
  g_nseen = 0;
  run(steps, 7);
  assert_int_equal(g_nseen, 6);

  r = &g_seen[1]->content.list.rows[0];
  assert_int_equal(r->id, CLOCKAPP_TIMER_FIRST);
  assert_string_equal(r->title, "Tea");
  assert_string_equal(r->detail, "Ends 14:04 \xc2\xb7 about 4 min left");

  assert_string_equal(g_seen[2]->content.list.rows[0].detail, "Ringing");
  assert_string_equal(g_seen[2]->middle, "Stop");

  assert_string_equal(g_seen[3]->content.list.rows[0].detail,
                      "Ends 14:05 \xc2\xb7 60 s left");
  assert_string_equal(g_seen[3]->middle, "Pause");

  assert_string_equal(g_seen[4]->content.list.rows[0].detail, "Ringing");

  assert_null(kept(CLOCKAPP_TIMER_FIRST));
  r = &g_seen[5]->content.list.rows[0];
  assert_string_equal(r->title, "Tea");
  assert_string_equal(r->detail, "4 min \xc2\xb7 not started");
  assert_false(r->unread);
  assert_string_equal(g_seen[5]->middle, "Start");
  assert_int_equal(g_seen[5]->options_count, 1);   /* Delete timer */
}

/****************************************************************************
 * Name: test_clock_timer_form
 *
 * Description:
 *   Saved timers (Pasta, 9 min; one of 1 h 20 min unnamed): their rows,
 *   "9 min · not started", "Not started".  E opens a timer's Form
 *   (Minutes, Label; Options › Save (V), Delete timer (X)); its Minutes
 *   the Number sheet, 12 set: the row updated; its label typed; Saved:
 *   kept, the list again.  Back with changes asks first.  Delete timer
 *   asks first; cancelled, kept; confirmed, gone.  Started, Cancel timer
 *   takes it from Time, back to its minutes.
 ****************************************************************************/

static void keep_timers(int n)
{
  struct clockapp_s *was;
  int i;

  was = calloc(1, sizeof(*was));
  assert_non_null(was);
  clockapp_init(was);
  was->timers_path = g_timers;
  for (i = 0; i < n; i++)
    {
      was->timers[i].used = true;
      was->timers[i].minutes = 9 + i;
    }

  strcpy(was->timers[0].label, "Pasta");
  if (n > 1)
    {
      was->timers[1].minutes = 80;
    }

  assert_int_equal(clockapp_timers_save(was), 0);
  free(was);
}

static void open_pasta(void)
{
  see();
  input(CLOCKAPP_TIMER_SCR, PNUT_UI_INPUT_ACTION_ROW_OPENED,
        CLOCKAPP_TIMER_FIRST, 0);
}

static void pasta_minutes(void)
{
  see();                                  /* The Form */
  input(CLOCKAPP_TIMER_EDIT, PNUT_UI_INPUT_ACTION_ROW_OPENED,
        CLOCKAPP_ROW_MINUTES, 0);
}

static void pasta_twelve(void)
{
  see();                                  /* The sheet */
  g_nupdates = 0;
  input_number(CLOCKAPP_MINUTES_SHEET, 12);
}

static void pasta_label(void)
{
  text(CLOCKAPP_TIMER_EDIT, CLOCKAPP_ROW_TLABEL, "Pasta al dente");
  input(CLOCKAPP_TIMER_EDIT, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN,
        CLOCKAPP_ROW_TLABEL, CLOCKAPP_OPT_SAVE);
}

static void open_again_back(void)
{
  see();                                  /* Saved: the list */
  input(CLOCKAPP_TIMER_SCR, PNUT_UI_INPUT_ACTION_ROW_OPENED,
        CLOCKAPP_TIMER_FIRST + 1, 0);
}

static void changed_back(void)
{
  text(CLOCKAPP_TIMER_EDIT, CLOCKAPP_ROW_TLABEL, "Laundry");
  input(CLOCKAPP_TIMER_EDIT, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static void discard_back(void)
{
  see();                                  /* Discard? */
  input(CLOCKAPP_ASK_SHEET, PNUT_UI_INPUT_ACTION_CONFIRMED, 0, 0);
}

static void ask_delete_second(void)
{
  see();                                  /* The list, unchanged */
  input(CLOCKAPP_TIMER_SCR, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN,
        CLOCKAPP_TIMER_FIRST + 1, CLOCKAPP_OPT_DEL_TIMER);
}

static void delete_cancelled(void)
{
  see();                                  /* Delete? */
  input(CLOCKAPP_ASK_SHEET, PNUT_UI_INPUT_ACTION_CANCELLED, 0, 0);
  input(CLOCKAPP_TIMER_SCR, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN,
        CLOCKAPP_TIMER_FIRST + 1, CLOCKAPP_OPT_DEL_TIMER);
}

static void delete_confirmed(void)
{
  input(CLOCKAPP_ASK_SHEET, PNUT_UI_INPUT_ACTION_CONFIRMED, 0, 0);
}

static void start_pasta(void)
{
  see();                                  /* One left */
  input(CLOCKAPP_TIMER_SCR, PNUT_UI_INPUT_ACTION_MIDDLE,
        CLOCKAPP_TIMER_FIRST, 0);
}

static bool g_pasta_ran;

static void cancel_pasta(void)
{
  g_pasta_ran = kept(CLOCKAPP_TIMER_FIRST) != NULL;
  input(CLOCKAPP_TIMER_SCR, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN,
        CLOCKAPP_TIMER_FIRST, CLOCKAPP_OPT_CANCEL);
}

static void test_clock_timer_form(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, to_timer },
    { 400, open_pasta },
    { 500, pasta_minutes },
    { 600, pasta_twelve },
    { 700, pasta_label },
    { 800, open_again_back },
    { 900, changed_back },
    { 1000, discard_back },
    { 1100, ask_delete_second },
    { 1200, delete_cancelled },
    { 1300, delete_confirmed },
    { 1400, start_pasta },
    { 1500, cancel_pasta },
    { 1600, timer_seen },
    { 1700, NULL },
  };

  FAR const pnut_ui_show_request_t *in;
  FAR const pnut_ui_form_row_t *f;
  int sheets;

  keep_timers(2);
  g_nseen = 0;
  run(steps, 15);

  /* The two saved */

  in = g_seen[1];
  assert_int_equal(in->content.list.count, 3);
  assert_string_equal(in->middle, "Start");
  assert_int_equal(in->options_count, 1);
  assert_string_equal(in->content.list.rows[0].title, "Pasta");
  assert_string_equal(in->content.list.rows[0].detail,
                      "9 min \xc2\xb7 not started");
  assert_string_equal(in->content.list.rows[1].title, "1 h 20 min");
  assert_string_equal(in->content.list.rows[1].detail, "Not started");

  /* Its Form */

  in = g_seen[2];
  assert_int_equal(in->screen, CLOCKAPP_TIMER_EDIT);
  assert_string_equal(in->title, "Timer");
  assert_int_equal(in->options_count, 2);
  assert_int_equal(in->options[0].id, CLOCKAPP_OPT_SAVE);
  assert_string_equal(in->options[0].letter, "v");
  assert_int_equal(in->options[1].id, CLOCKAPP_OPT_DEL_TIMER);
  f = &in->content.form.rows[0];
  assert_int_equal(f->kind, PNUT_UI_FORM_ROW_KIND_VALUE);
  assert_string_equal(f->label, "Minutes");
  assert_string_equal(f->value.text, "9 min");
  f = &in->content.form.rows[1];
  assert_int_equal(f->kind, PNUT_UI_FORM_ROW_KIND_TEXT);
  assert_string_equal(f->value.text, "Pasta");

  in = g_seen[3];
  assert_true(in->sheet);
  assert_string_equal(in->title, "Minutes");
  assert_int_equal(in->content.number.value, 9);

  f = updated_row();
  assert_non_null(f);
  assert_string_equal(f->value.text, "12 min");

  /* Saved */

  in = g_seen[4];
  assert_int_equal(in->screen, CLOCKAPP_TIMER_SCR);
  assert_string_equal(in->content.list.rows[0].title, "Pasta al dente");
  assert_string_equal(in->content.list.rows[0].detail,
                      "12 min \xc2\xb7 not started");
  assert_int_equal(g_seen[5]->screen, CLOCKAPP_ASK_SHEET);
  assert_string_equal(g_seen[5]->content.confirm.question,
                      "Discard your changes?");

  /* Back from the second unchanged; Delete asked, then confirmed */

  in = g_seen[6];
  assert_int_equal(in->screen, CLOCKAPP_TIMER_SCR);
  assert_string_equal(in->content.list.rows[1].title, "1 h 20 min");
  in = g_seen[7];
  assert_string_equal(in->content.confirm.question,
                      "Delete the \xe2\x80\x9c" "1 h 20 min\xe2\x80\x9d "
                      "timer?");
  in = g_seen[8];
  assert_int_equal(in->content.list.count, 2);
  assert_string_equal(in->content.list.rows[1].title, "New timer");

  /* Started, then cancelled: back to its minutes, gone from Time */

  assert_true(g_pasta_ran);
  assert_null(kept(CLOCKAPP_TIMER_FIRST));
  in = g_seen[9];
  assert_string_equal(in->content.list.rows[0].detail,
                      "12 min \xc2\xb7 not started");
  sheets = g_sheets;
  assert_int_equal(sheets, 4);
}

/****************************************************************************
 * Name: test_clock_timer_full
 *
 * Description:
 *   Eight timers saved: New timer says so, and opens nothing.  A file
 *   that does not hold together is refused; a record of one, dropped.
 ****************************************************************************/

static void new_full(void)
{
  see();
  input(CLOCKAPP_TIMER_SCR, PNUT_UI_INPUT_ACTION_ROW_OPENED,
        CLOCKAPP_ROW_ADD, 0);
}

static void test_clock_timer_full(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, to_timer },
    { 400, new_full },
    { 600, NULL },
  };

  struct clockapp_s *was;
  uint8_t buf[1024];
  FILE *f;
  size_t n;

  keep_timers(CLOCKAPP_TIMERS);
  g_nseen = 0;
  run(steps, 3);
  assert_int_equal(g_seen[1]->content.list.count, 9);
  assert_string_equal(g_seen[1]->content.list.rows[8].detail,
                      "8 timers at most");
  assert_int_equal(g_sheets, 0);
  assert_int_equal(g_screen.screen, CLOCKAPP_TIMER_SCR);

  /* One record of 2000 minutes: that one dropped */

  f = fopen(g_timers, "rb");
  assert_non_null(f);
  n = fread(buf, 1, sizeof(buf), f);
  fclose(f);
  buf[8 + 2] = 0xd0;
  buf[8 + 3] = 0x07;
  f = fopen(g_timers, "wb");
  assert_non_null(f);
  assert_int_equal(fwrite(buf, 1, n, f), n);
  fclose(f);

  was = calloc(1, sizeof(*was));
  assert_non_null(was);
  clockapp_init(was);
  was->timers_path = g_timers;
  assert_int_equal(clockapp_timers_load(was), 0);
  assert_false(was->timers[0].used);
  assert_true(was->timers[1].used);

  /* Garbage: refused, none */

  f = fopen(g_timers, "wb");
  assert_non_null(f);
  fputs("pstm\x01\x08 not timers", f);
  fclose(f);
  assert_int_equal(clockapp_timers_load(was), -EINVAL);
  assert_false(was->timers[1].used);
  free(was);
}

/****************************************************************************
 * Name: test_clock_timer_middle
 *
 * Description:
 *   The Timer list's middle softkey is set once a Show, and the List runs
 *   it on whichever row is focused at the press: its label is true of
 *   every timer.  All alike: what each of them does, Start, Pause, Resume
 *   or Stop.  Unlike (Tea paused, Pasta ringing, one not started; CL4's
 *   Tea running beside two not started): Go/Stop, whichever row has the
 *   focus.  None: New timer's Start.
 ****************************************************************************/

static void timer_in(int slot, FAR const char *label, uint8_t state)
{
  FAR struct clockapp_timer_s *t = &g_app->timers[slot];

  memset(t, 0, sizeof(*t));
  t->used    = true;
  t->minutes = 9;
  t->state   = state;
  strcpy(t->label, label);
  if (state == CLOCKAPP_TIMER_RUNNING || state == CLOCKAPP_TIMER_RINGING)
    {
      t->start = T0;
      t->end   = T0 + 9 * 60;
    }
  else if (state == CLOCKAPP_TIMER_PAUSED)
    {
      t->left = 170;
    }
}

static FAR const char *timer_middle(uint32_t focus)
{
  g_app->tfocus = focus;
  clockapp_build_timers(g_app);
  return g_app->show.middle;
}

static void test_clock_timer_middle(void **state)
{
  clockapp_init(g_app);
  g_app->now = fake_now_ms;

  /* None: New timer alone */

  assert_string_equal(timer_middle(CLOCKAPP_ROW_ADD), "Start");

  /* All alike */

  timer_in(0, "Pasta", CLOCKAPP_TIMER_IDLE);
  timer_in(1, "Tea", CLOCKAPP_TIMER_IDLE);
  assert_string_equal(timer_middle(CLOCKAPP_TIMER_FIRST + 1), "Start");
  timer_in(0, "Pasta", CLOCKAPP_TIMER_RUNNING);
  timer_in(1, "Tea", CLOCKAPP_TIMER_RUNNING);
  assert_string_equal(timer_middle(CLOCKAPP_TIMER_FIRST), "Pause");
  timer_in(0, "Pasta", CLOCKAPP_TIMER_PAUSED);
  timer_in(1, "Tea", CLOCKAPP_TIMER_PAUSED);
  assert_string_equal(timer_middle(CLOCKAPP_TIMER_FIRST), "Resume");
  timer_in(0, "Pasta", CLOCKAPP_TIMER_RINGING);
  timer_in(1, "Tea", CLOCKAPP_TIMER_RINGING);
  assert_string_equal(timer_middle(CLOCKAPP_TIMER_FIRST), "Stop");

  /* Unlike: the same label whichever row the focus is on, New timer's
   * too (the List says Open on it)
   */

  timer_in(0, "Pasta", CLOCKAPP_TIMER_RINGING);
  timer_in(1, "", CLOCKAPP_TIMER_IDLE);
  timer_in(2, "Tea", CLOCKAPP_TIMER_PAUSED);
  assert_string_equal(timer_middle(CLOCKAPP_TIMER_FIRST + 2), "Go/Stop");
  assert_string_equal(timer_middle(CLOCKAPP_TIMER_FIRST), "Go/Stop");
  assert_string_equal(timer_middle(CLOCKAPP_TIMER_FIRST + 1), "Go/Stop");
  assert_string_equal(timer_middle(CLOCKAPP_ROW_ADD), "Go/Stop");

  /* CL4's: Tea running beside two not started */

  timer_in(0, "Pasta", CLOCKAPP_TIMER_IDLE);
  timer_in(1, "Laundry", CLOCKAPP_TIMER_IDLE);
  timer_in(2, "Tea", CLOCKAPP_TIMER_RUNNING);
  assert_string_equal(timer_middle(CLOCKAPP_TIMER_FIRST + 2), "Go/Stop");
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_clock_words),
    cmocka_unit_test_setup_teardown(test_clock_detail, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_alarms, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_none, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_full, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_rings, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_add, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_edit, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_toggle, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_delete, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_discard, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_add_full, setup, teardown),
    cmocka_unit_test(test_clock_watch_words),
    cmocka_unit_test_setup_teardown(test_clock_watch, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_watch_kept, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_clock_watch_laps, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_clock_notified, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_notified_stop, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_clock_notified_closed, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_clock_notified_kept, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_clock_views, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_timer_start, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_clock_timer_rings, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_clock_timer_form, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_clock_timer_full, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_clock_timer_middle, setup,
                                    teardown),
  };

  return cmocka_run_group_tests_name("clockapp", tests, NULL, NULL);
}
