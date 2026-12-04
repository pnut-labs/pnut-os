/****************************************************************************
 * pnut-os/tests/unit/test_calapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Calendar app (RFC 0037, calendar.md) against a fake system UI and
 * fake Time's alarms: what it shows for what the owner does, what it
 * saves and deletes, and which reminders it hands to Time.  Its events
 * and its plan are files in a folder of the test's own.  Made-up events
 * only.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/timer.h>

#include "calapp.h"
#include "dates.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FAKE_SHOWS    48
#define FAKE_SETS     96
#define FAKE_UPDATES  16
#define NOW           1790078820  /* 2026-09-22 14:07 in Warsaw */
#define WARSAW        "CET-1CEST,M3.5.0,M10.5.0/3"
#define SEP22         1790028000  /* 2026-09-22 00:00 in Warsaw */

/* An instant on a day of September 2026 in Warsaw (summer time) */

#define AT(day, h, m) ((int64_t)SEP22 + ((day) - 22) * 86400 + \
                       (h) * 3600 + (m) * 60)

/* The made-up events' ids, as the store gives them */

#define STANDUP       1           /* Weekdays 15:00-15:30, from Mon 14 */
#define BIRTHDAY      2           /* All day, yearly, 22 Sep */
#define LUNCH         3           /* 12:30-13:30 */
#define CLIMBING      4           /* 18:30-20:00 */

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

static char g_dir[] = "/tmp/pnut-calapp-XXXXXX";
static char g_events[64];
static char g_alerts[64];
static FAR struct pnut_loop_s *g_loop;
static FAR struct calapp_s *g_app;
static time_t g_now;

/* The fake system UI: what the app sent */

static struct pnut_ui_server_s g_ui;
static struct pnut_stream_s g_stream;
static bool g_streaming;
static int g_reason;
static pnut_ui_welcome_token_t g_token;
static char g_action[33];
static uint32_t g_action_alarm;
static bool g_action_data;
static pnut_ui_show_request_t g_shows[FAKE_SHOWS];
static int g_nshows;
static pnut_ui_update_request_t g_updates[FAKE_UPDATES];
static int g_nupdates;
static pnut_ui_resume_request_t g_resume;
static int g_resumes;
static int g_leaves;
static bool g_back_on_day;              /* Back as the first Day is shown */

/* The fake Time's alarms: what it was asked; a refusal of Cancel; the
 * ids it holds; each Set answered that late (ms, 0: at once); served
 * only once a step serves it
 */

static struct pnut_alarms_server_s g_alarms;
static pnut_alarm_t g_sets[FAKE_SETS];
static int g_nsets;
static uint32_t g_cancels[FAKE_SETS];
static int g_ncancels;
static int g_cancel_status;
static bool g_holds[CALALERT_SLOTS + 1];
static uint32_t g_set_delay;
static struct pnut_request_s g_set_held;
static bool g_alarms_late;
static bool g_alarms_up;

static FAR struct pnut_publisher_s *g_time;

/* The loop's finish time (ms, 0: the library's); whether the last step,
 * not the app, stopped the loop
 */

static uint32_t g_finish;
static bool g_timed_out;

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void back(uint32_t screen);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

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

  assert_int_equal(in->level, 4);
  assert_int_equal(pnut_ui_open_accept(server, req, &g_stream, ui_ready,
                                       ui_closed, NULL), 0);
  g_streaming = true;
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_WELCOME_TAG;
  ev.kind.welcome.level = 3;
  ev.kind.welcome.reason = g_reason;
  ev.kind.welcome.token = g_token;
  if (g_reason == PNUT_UI_WELCOME_REASON_NOTIFIED)
    {
      strcpy(ev.kind.welcome.action, g_action);
      if (g_action_data)
        {
          memcpy(ev.kind.welcome.action_data.bytes, &g_action_alarm, 4);
          ev.kind.welcome.action_data.size = 4;
        }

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
  assert_true(g_nshows < FAKE_SHOWS);
  g_shows[g_nshows++] = *in;
  ui_ok(req, pnut_ui_show_reply);
  if (g_back_on_day && in->screen == CALAPP_DAY)
    {
      g_back_on_day = false;
      back(CALAPP_DAY);
    }
}

static void ui_update(FAR struct pnut_ui_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_ui_update_request_t *in,
                      FAR void *arg)
{
  if (g_nupdates < FAKE_UPDATES)
    {
      g_updates[g_nupdates++] = *in;
    }

  ui_ok(req, pnut_ui_update_reply);
}

static void ui_rows(FAR struct pnut_ui_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_ui_rows_request_t *in, FAR void *arg)
{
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
  /* As the system UI does: the stream ended, then Leave answered */

  g_leaves++;
  if (g_streaming)
    {
      pnut_stream_end(&g_stream, PNUT_STATUS_ENDED);
      g_streaming = false;
    }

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

/* The fake Time's alarms */

static void alarms_set_late(FAR struct pnut_loop_s *loop,
                            FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_alarms_reply_t out;

  memset(&out, 0, sizeof(out));
  pnut_alarms_set_reply(&g_alarms, &g_set_held, PNUT_STATUS_OK, &out);
}

static void alarms_set(FAR struct pnut_alarms_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_alarm_t *in, FAR void *arg)
{
  pnut_alarms_reply_t out;

  assert_true(g_nsets < FAKE_SETS);
  assert_true(in->id >= 1 && in->id <= CALALERT_SLOTS);
  g_sets[g_nsets++] = *in;
  g_holds[in->id] = true;
  if (g_set_delay > 0)
    {
      g_set_held = *req;              /* The app asks one at a time */
      assert_int_equal(pnut_timer_start(g_loop, g_set_delay, 0,
                                        alarms_set_late, NULL, NULL), 0);
      return;
    }

  memset(&out, 0, sizeof(out));
  pnut_alarms_set_reply(server, req, PNUT_STATUS_OK, &out);
}

static void alarms_cancel(FAR struct pnut_alarms_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_alarms_id_request_t *in,
                          FAR void *arg)
{
  pnut_alarms_reply_t out;

  assert_true(g_ncancels < FAKE_SETS);
  g_cancels[g_ncancels++] = in->id;
  if (g_cancel_status != PNUT_STATUS_OK)
    {
      pnut_alarms_fail(server, req, g_cancel_status, 0, NULL);
      return;
    }

  if (in->id == 0)
    {
      memset(g_holds, 0, sizeof(g_holds));    /* All the app's */
    }
  else if (in->id <= CALALERT_SLOTS)
    {
      g_holds[in->id] = false;
    }

  memset(&out, 0, sizeof(out));
  pnut_alarms_cancel_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_alarms_handlers_s g_alarms_handlers =
{
  .set    = alarms_set,
  .cancel = alarms_cancel,
};

static void serve_alarms(void)
{
  assert_int_equal(pnut_alarms_serve(g_loop, CALAPP_ALARMS, 0,
                                     &g_alarms_handlers, NULL, &g_alarms),
                   0);
  g_alarms_up = true;
}

/* How many alarms the fake Time holds */

static int held(void)
{
  int n = 0;
  int i;

  for (i = 1; i <= CALALERT_SLOTS; i++)
    {
      n += g_holds[i];
    }

  return n;
}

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

static void option(uint32_t screen, uint32_t id)
{
  input(screen, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 0, id);
}

static void back(uint32_t screen)
{
  input(screen, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static void choose(uint32_t item)
{
  input(CALAPP_SHEET, PNUT_UI_INPUT_ACTION_CHOICE_MADE, item, 0);
}

static void date(int year, int month, int day)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = CALAPP_SHEET;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_DATE_CHOSEN;
  ev.kind.input.which_value = PNUT_UI_INPUT_DAY_TAG;
  ev.kind.input.value.day.year = year;
  ev.kind.input.value.day.month = month;
  ev.kind.input.value.day.day = day;
  push(&ev);
}

static void set_time(uint32_t minutes)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = CALAPP_SHEET;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_TIME_SET;
  ev.kind.input.which_value = PNUT_UI_INPUT_MINUTES_TAG;
  ev.kind.input.value.minutes = minutes;
  push(&ev);
}

static void switched(uint32_t row, bool on)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = CALAPP_EDIT;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_VALUE_CHANGED;
  ev.kind.input.row = row;
  ev.kind.input.which_value = PNUT_UI_INPUT_ON_TAG;
  ev.kind.input.value.on = on;
  push(&ev);
}

static void text(uint32_t row, FAR const char *t)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_TEXT_TAG;
  ev.kind.text.screen = CALAPP_EDIT;
  ev.kind.text.row = row;
  strcpy(ev.kind.text.text, t);
  push(&ev);
}

static void notified(FAR const char *action, uint32_t alarm)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_NOTIFIED_TAG;
  strcpy(ev.kind.notified.action, action);
  memcpy(ev.kind.notified.action_data.bytes, &alarm, 4);
  ev.kind.notified.action_data.size = 4;
  ev.kind.notified.notification = 78;
  push(&ev);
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
      g_timed_out = true;
      pnut_loop_stop(loop, 0);
    }
}

static time_t fake_now(void)
{
  return g_now;
}

static void publish_time(void)
{
  pnut_time_change_t msg;

  memset(&msg, 0, sizeof(msg));
  strcpy(msg.zone, "Europe/Warsaw");
  strcpy(msg.rule, WARSAW);
  msg.seq = 1;
  assert_int_equal(pnut_time_change_publish(g_time, &msg), 0);
}

static void run(FAR const struct step_s *steps, int nsteps)
{
  struct pnut_loop_config_s config;
  int i;

  pnut_loop_defaults(&config);
  config.rundir = g_dir;
  config.timers = 64;
  if (g_finish != 0)
    {
      config.finish = g_finish;
    }

  assert_int_equal(pnut_loop_create(&config, &g_loop), 0);
  assert_int_equal(pnut_ui_serve(g_loop, CALAPP_UI, 0, &g_ui_handlers,
                                 NULL, &g_ui), 0);
  g_alarms_up = false;
  if (!g_alarms_late)
    {
      serve_alarms();
    }

  assert_int_equal(pnut_time_change_advertise(g_loop, &g_time), 0);
  publish_time();

  calapp_init(g_app);
  g_app->now = fake_now;
  g_app->path = g_events;
  g_app->plan_path = g_alerts;
  assert_int_equal(pnut_module_add(g_loop, &g_app->module), 0);
  for (i = 0; i < nsteps; i++)
    {
      assert_int_equal(pnut_timer_start(g_loop, steps[i].at, 0,
                                        step_timer, (FAR void *)&steps[i],
                                        NULL), 0);
    }

  g_timed_out = false;
  pnut_loop_run(g_loop);
  pnut_topic_unadvertise(g_time);
  pnut_ui_close(&g_ui);
  if (g_alarms_up)
    {
      pnut_alarms_close(&g_alarms);
    }

  pnut_loop_destroy(g_loop);
}

static int setup(void **state)
{
  strcpy(g_dir, "/tmp/pnut-calapp-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  snprintf(g_events, sizeof(g_events), "%s/data/events", g_dir);
  snprintf(g_alerts, sizeof(g_alerts), "%s/data/alerts", g_dir);
  g_app = calloc(1, sizeof(*g_app));
  assert_non_null(g_app);
  g_now = NOW;
  g_streaming = false;
  g_reason = PNUT_UI_WELCOME_REASON_OPENED;
  memset(&g_token, 0, sizeof(g_token));
  g_action[0] = '\0';
  g_action_alarm = 0;
  g_action_data = false;
  g_nshows = g_resumes = g_leaves = 0;
  g_nupdates = 0;
  g_nsets = g_ncancels = 0;
  g_cancel_status = PNUT_STATUS_OK;
  g_back_on_day = false;
  memset(g_holds, 0, sizeof(g_holds));
  g_set_delay = 0;
  g_alarms_late = false;
  g_finish = 0;
  return 0;
}

static int teardown(void **state)
{
  char cmd[64];

  free(g_app);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
  assert_int_equal(system(cmd), 0);
  return 0;
}

/* The phone's zone, parsed */

static void warsaw(FAR struct pnut_tz_s *tz)
{
  assert_int_equal(pnut_tz_parse(WARSAW, tz), 0);
}

/* The made-up events, saved in the test's file: their ids 1 to 4 */

static void four_events(void)
{
  pnut_calendar_event_t ev;
  struct calstore_s s;
  struct pnut_tz_s tz;

  warsaw(&tz);
  assert_int_equal(calstore_init(&s, g_events), 0);
  assert_int_equal(calstore_load(&s), 0);

  memset(&ev, 0, sizeof(ev));
  strcpy(ev.title, "Standup");
  strcpy(ev.place, "Room 2");
  strcpy(ev.zone, "Europe/Warsaw");
  ev.start = AT(14, 15, 0);
  ev.end   = AT(14, 15, 30);
  ev.repeat = PNUT_CALENDAR_EVENT_REPEAT_WEEKDAYS;
  ev.has_reminder = true;
  ev.reminder = -600;
  assert_int_equal(calstore_save(&s, &ev, &tz), 0);
  assert_int_equal(ev.id, STANDUP);

  memset(&ev, 0, sizeof(ev));
  strcpy(ev.title, "Ada's birthday");
  ev.all_day = true;
  ev.start_date = 20260922;
  ev.end_date = 20260923;
  ev.repeat = PNUT_CALENDAR_EVENT_REPEAT_YEARLY;
  ev.has_reminder = true;
  ev.reminder = 9 * 3600;
  assert_int_equal(calstore_save(&s, &ev, &tz), 0);

  memset(&ev, 0, sizeof(ev));
  strcpy(ev.title, "Lunch with Ada");
  strcpy(ev.place, "Bistro Example");
  strcpy(ev.zone, "Europe/Warsaw");
  ev.start = AT(22, 12, 30);
  ev.end   = AT(22, 13, 30);
  assert_int_equal(calstore_save(&s, &ev, &tz), 0);

  memset(&ev, 0, sizeof(ev));
  strcpy(ev.title, "Climbing");
  strcpy(ev.place, "Wall on Example Street");
  strcpy(ev.zone, "Europe/Warsaw");
  ev.start = AT(22, 18, 30);
  ev.end   = AT(22, 20, 0);
  ev.has_reminder = true;
  ev.reminder = -3600;
  assert_int_equal(calstore_save(&s, &ev, &tz), 0);
  assert_int_equal(ev.id, CLIMBING);
  calstore_free(&s);
}

/* The events as the app left them in the file */

static void reload(FAR struct calstore_s *s)
{
  assert_int_equal(calstore_init(s, g_events), 0);
  assert_int_equal(calstore_load(s), 0);
}

/* The last Show of a screen, or NULL */

static FAR const pnut_ui_show_request_t *shown(uint32_t screen)
{
  int i;

  for (i = g_nshows - 1; i >= 0; i--)
    {
      if (g_shows[i].screen == screen)
        {
          return &g_shows[i];
        }
    }

  return NULL;
}

static FAR const pnut_ui_show_request_t *last(void)
{
  assert_true(g_nshows > 0);
  return &g_shows[g_nshows - 1];
}

static FAR const pnut_ui_form_row_t *
form_row(FAR const pnut_ui_show_request_t *s, uint32_t id)
{
  int i;

  for (i = 0; i < s->content.form.rows_count; i++)
    {
      if (s->content.form.rows[i].id == id)
        {
          return &s->content.form.rows[i];
        }
    }

  fail_msg("no row %u", (unsigned)id);
  return NULL;
}

static FAR const char *form_text(uint32_t id)
{
  FAR const pnut_ui_show_request_t *s = shown(CALAPP_EDIT);

  assert_non_null(s);
  return form_row(s, id)->value.text;
}

static bool has_option(FAR const pnut_ui_show_request_t *s, uint32_t id)
{
  int i;

  for (i = 0; i < s->options_count; i++)
    {
      if (s->options[i].id == id)
        {
          return true;
        }
    }

  return false;
}

/* The alarm last set at an instant, or NULL */

static FAR const pnut_alarm_t *set_at(int64_t at)
{
  int i;

  for (i = g_nsets - 1; i >= 0; i--)
    {
      if (g_sets[i].at == at)
        {
          return &g_sets[i];
        }
    }

  return NULL;
}

/* Whether a text is whole UTF-8: no character cut at its end */

static bool utf8_whole(FAR const char *s)
{
  FAR const uint8_t *p = (FAR const uint8_t *)s;
  int more = 0;

  for (; *p != '\0'; p++)
    {
      if (more > 0)
        {
          if ((*p & 0xc0) != 0x80)
            {
              return false;
            }

          more--;
        }
      else if (*p >= 0xf0)
        {
          more = 3;
        }
      else if (*p >= 0xe0)
        {
          more = 2;
        }
      else if (*p >= 0xc0)
        {
          more = 1;
        }
      else if (*p >= 0x80)
        {
          return false;
        }
    }

  return more == 0;
}

/* A plan with Standup's reminder of today in slot 0, gone off at 14:50 */

static void plan_gone_off(void)
{
  struct calalert_plan_s plan;

  memset(&plan, 0, sizeof(plan));
  plan.slots[0].event = STANDUP;
  plan.slots[0].date  = 20260922;
  plan.slots[0].flags = CALALERT_USED;
  plan.slots[0].at    = AT(22, 14, 50);
  plan.slots[0].start = AT(22, 15, 0);
  assert_int_equal(calalert_save(g_alerts, &plan), 0);
}

/* Steps */

static void open_row3(void)
{
  input(CALAPP_DAY, PNUT_UI_INPUT_ACTION_ROW_OPENED, 3, 0);
}

static void open_row2(void)
{
  input(CALAPP_DAY, PNUT_UI_INPUT_ACTION_ROW_OPENED, 2, 0);
}

static void edit_event(void)
{
  input(CALAPP_EVENT, PNUT_UI_INPUT_ACTION_ROW_OPENED, 1, 0);
}

static void new_event(void)
{
  option(CALAPP_DAY, CALAPP_OPT_NEW);
}

static void save(void)
{
  option(CALAPP_EDIT, CALAPP_OPT_SAVE);
}

static void confirm(void)
{
  input(CALAPP_SHEET, PNUT_UI_INPUT_ACTION_CONFIRMED, 0, 0);
}

static void cancel(void)
{
  input(CALAPP_SHEET, PNUT_UI_INPUT_ACTION_CANCELLED, 0, 0);
}

/****************************************************************************
 * Name: test_calapp_day
 *
 * Description:
 *   Today (C1): the all-day event first, then the timed ones by start,
 *   their times and places; the next to start bold; Options as
 *   calendar.md lists them.  Its reminders handed to Time, each titled.
 *
 ****************************************************************************/

static void test_calapp_day(void **state)
{
  static const struct step_s steps[] =
  {
    { 600, NULL },
  };

  FAR const pnut_ui_show_request_t *s;
  FAR const pnut_ui_row_t *r;
  FAR const pnut_alarm_t *a;

  four_events();
  run(steps, 1);

  s = shown(CALAPP_DAY);
  assert_non_null(s);
  assert_string_equal(s->title, "Tue 22 Sep");
  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_int_equal(s->content.list.count, 4);
  r = s->content.list.rows;
  assert_string_equal(r[0].title, "Ada's birthday");
  assert_string_equal(r[0].detail, "All day");
  assert_string_equal(r[1].title, "Lunch with Ada");
  assert_string_equal(r[1].detail,
                      "12:30\xe2\x80\x93" "13:30 \xc2\xb7 Bistro Example");
  assert_string_equal(r[2].title, "Standup");
  assert_string_equal(r[2].detail,
                      "15:00\xe2\x80\x93" "15:30 \xc2\xb7 Room 2");
  assert_true(r[2].unread);                 /* The next to start */
  assert_false(r[1].unread);
  assert_false(r[3].unread);
  assert_int_equal(s->options_count, 5);
  assert_int_equal(s->options[0].id, CALAPP_OPT_NEXT);
  assert_string_equal(s->options[2].label, "Today");
  assert_string_equal(s->options[2].letter, "t");
  assert_string_equal(s->options[3].letter, "g");
  assert_string_equal(s->options[4].letter, "n");
  assert_true(g_resumes > 0);

  /* Its reminders: today's Standup at 14:50, Climbing at 17:30, titled,
   * on the reminders channel
   */

  a = set_at(AT(22, 14, 50));
  assert_non_null(a);
  assert_string_equal(a->label, "Standup");
  assert_int_equal(a->kind, PNUT_ALARM_KIND_NOTIFY);
  assert_string_equal(a->channel, CALAPP_CHANNEL);
  assert_true(a->on);
  a = set_at(AT(22, 17, 30));
  assert_non_null(a);
  assert_string_equal(a->label, "Climbing");
  assert_int_equal(g_nsets, CALALERT_SLOTS);
  assert_int_equal(g_ncancels, 1);          /* All, no plan yet */
  assert_int_equal(g_cancels[0], 0);
}

/****************************************************************************
 * Name: test_calapp_empty
 *
 * Description:
 *   A day with nothing: Empty, its middle New, which opens the Form.
 *
 ****************************************************************************/

static void press_new(void)
{
  assert_int_equal(last()->which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  input(CALAPP_DAY, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
}

static void test_calapp_empty(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, press_new },
    { 600, NULL },
  };

  FAR const pnut_ui_show_request_t *s;

  run(steps, 2);
  s = shown(CALAPP_DAY);
  assert_non_null(s);
  assert_string_equal(s->content.empty.heading, "Nothing on Tue 22 Sep");
  assert_string_equal(s->content.empty.icon, "calendar");
  assert_string_equal(s->middle, "New");
  s = last();
  assert_int_equal(s->screen, CALAPP_EDIT);
  assert_string_equal(s->title, "New event");
  assert_int_equal(g_nsets, 0);
}

/****************************************************************************
 * Name: test_calapp_days
 *
 * Description:
 *   Next day, Previous day, Today, and Go to date's Date sheet.
 *
 ****************************************************************************/

static FAR char g_titles[8][49];
static int g_ntitles;

static void keep_title(void)
{
  strcpy(g_titles[g_ntitles++], last()->title);
}

static void next_day(void)
{
  keep_title();
  option(CALAPP_DAY, CALAPP_OPT_NEXT);
}

static void prev_day(void)
{
  keep_title();
  option(CALAPP_DAY, CALAPP_OPT_PREV);
}

static void today(void)
{
  keep_title();
  option(CALAPP_DAY, CALAPP_OPT_TODAY);
}

static void go_to(void)
{
  keep_title();
  option(CALAPP_DAY, CALAPP_OPT_GOTO);
}

static void go_to_chosen(void)
{
  FAR const pnut_ui_show_request_t *s = last();

  assert_true(s->sheet);
  assert_int_equal(s->screen, CALAPP_SHEET);
  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_DATE_TAG);
  assert_string_equal(s->title, "Go to date");
  assert_int_equal(s->content.date.day.year, 2026);
  assert_int_equal(s->content.date.day.month, 9);
  assert_int_equal(s->content.date.day.day, 22);
  date(2026, 10, 5);
}

static void test_calapp_days(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, next_day },
    { 400, prev_day },
    { 500, prev_day },
    { 600, today },
    { 700, go_to },
    { 800, go_to_chosen },
    { 1000, NULL },
  };

  FAR const pnut_ui_show_request_t *s;

  four_events();
  g_ntitles = 0;
  run(steps, 7);
  assert_int_equal(g_ntitles, 5);
  assert_string_equal(g_titles[0], "Tue 22 Sep");
  assert_string_equal(g_titles[1], "Wed 23 Sep");
  assert_string_equal(g_titles[2], "Tue 22 Sep");
  assert_string_equal(g_titles[3], "Mon 21 Sep");
  assert_string_equal(g_titles[4], "Tue 22 Sep");
  s = last();
  assert_string_equal(s->title, "Mon 5 Oct");
  assert_int_equal(s->content.list.count, 1);
  assert_string_equal(s->content.list.rows[0].title, "Standup");
  assert_false(s->content.list.rows[0].unread);   /* Not today */
}

/****************************************************************************
 * Name: test_calapp_event
 *
 * Description:
 *   An event (C4): When, Where, Calendar, Repeat, Reminder; the middle
 *   Edit; Back to the day, the event focused.
 *
 ****************************************************************************/

static void event_back(void)
{
  back(CALAPP_EVENT);
}

static void test_calapp_event(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_row3 },
    { 400, event_back },
    { 600, NULL },
  };

  FAR const pnut_ui_show_request_t *s;
  FAR const pnut_ui_item_t *it;

  four_events();
  run(steps, 3);
  s = shown(CALAPP_EVENT);
  assert_non_null(s);
  assert_string_equal(s->title, "Standup");
  assert_string_equal(s->middle, "Edit");
  assert_true(has_option(s, CALAPP_OPT_EDIT));
  assert_true(has_option(s, CALAPP_OPT_DELETE));
  assert_int_equal(s->content.detail.items_count, 5);
  it = s->content.detail.items;
  assert_string_equal(it[0].label, "When");
  assert_string_equal(it[0].value.text,
                      "Tue 22 Sep \xc2\xb7 15:00\xe2\x80\x93" "15:30");
  assert_string_equal(it[1].label, "Where");
  assert_string_equal(it[1].value.text, "Room 2");
  assert_string_equal(it[2].value.text, "On this phone");
  assert_string_equal(it[3].value.text, "Every weekday");
  assert_string_equal(it[4].value.text, "10 min before");

  s = last();
  assert_int_equal(s->screen, CALAPP_DAY);
  assert_int_equal(s->focus, 3);

  /* Its place: the event on its day, in the Day view */

  assert_int_equal(g_resume.token.size, 18);
  assert_int_equal(g_resume.token.bytes[17], CALAPP_DAY);
}

/****************************************************************************
 * Name: test_calapp_new
 *
 * Description:
 *   New event (C6): starts at the next whole hour, an hour long, 10
 *   minutes' reminder; titled and saved, it is on the day, focused, and
 *   its reminder handed to Time.
 *
 ****************************************************************************/

static void title_dentist(void)
{
  FAR const pnut_ui_show_request_t *s = last();

  assert_int_equal(s->screen, CALAPP_EDIT);
  assert_int_equal(s->options[0].id, CALAPP_OPT_SAVE);
  assert_false(has_option(s, CALAPP_OPT_DELETE));
  text(CALAPP_ROW_TITLE, "Dentist");
}

static void test_calapp_new(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, new_event },
    { 400, title_dentist },
    { 500, save },
    { 800, NULL },
  };

  FAR const pnut_ui_show_request_t *s;
  FAR const pnut_calendar_event_t *ev;
  FAR const pnut_alarm_t *a;
  struct calstore_s st;

  four_events();
  run(steps, 4);

  s = shown(CALAPP_EDIT);
  assert_non_null(s);
  assert_string_equal(s->title, "New event");
  assert_int_equal(s->content.form.rows_count, 7);
  assert_string_equal(form_text(CALAPP_ROW_STARTS),
                      "Tue 22 Sep \xc2\xb7 15:00");
  assert_string_equal(form_text(CALAPP_ROW_ENDS),
                      "Tue 22 Sep \xc2\xb7 16:00");
  assert_string_equal(form_text(CALAPP_ROW_REPEAT), "Never");
  assert_string_equal(form_text(CALAPP_ROW_REMIND), "10 min before");
  assert_false(form_row(s, CALAPP_ROW_ALL_DAY)->value.on);
  assert_int_equal(form_row(s, CALAPP_ROW_STARTS)->kind,
                   PNUT_UI_FORM_ROW_KIND_CHOICE);

  s = last();
  assert_int_equal(s->screen, CALAPP_DAY);
  assert_int_equal(s->content.list.count, 5);
  assert_int_equal(s->focus, 4);            /* After Standup's 15:00 */
  assert_string_equal(s->content.list.rows[3].title, "Dentist");

  reload(&st);
  assert_int_equal(calstore_count(&st), 5);
  ev = calstore_find(&st, 5);
  assert_non_null(ev);
  assert_string_equal(ev->title, "Dentist");
  assert_int_equal(ev->start, AT(22, 15, 0));
  assert_int_equal(ev->end, AT(22, 16, 0));
  assert_string_equal(ev->zone, "Europe/Warsaw");
  assert_true(ev->has_reminder);
  assert_int_equal(ev->reminder, -600);
  calstore_free(&st);

  a = set_at(AT(22, 14, 50));
  assert_non_null(a);                       /* Standup's or Dentist's */
  assert_int_equal(strcmp(g_sets[g_nsets - 1].label, "Dentist"), 0);
}

/****************************************************************************
 * Name: test_calapp_new_all_day
 *
 * Description:
 *   A new event switched to all day and saved: today's date, no time or
 *   zone, its reminder on the day at 09:00; first on the day.
 *
 ****************************************************************************/

static void all_day_on(void)
{
  switched(CALAPP_ROW_ALL_DAY, true);
}

static void title_trip(void)
{
  text(CALAPP_ROW_TITLE, "Trip");
}

static void test_calapp_new_all_day(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, new_event },
    { 400, all_day_on },
    { 500, title_trip },
    { 600, save },
    { 900, NULL },
  };

  FAR const pnut_calendar_event_t *ev;
  struct calstore_s st;

  four_events();
  run(steps, 5);
  assert_int_equal(last()->screen, CALAPP_DAY);
  assert_int_equal(last()->focus, 2);          /* After the birthday */
  assert_string_equal(last()->content.list.rows[1].title, "Trip");
  reload(&st);
  ev = calstore_find(&st, 5);
  assert_non_null(ev);
  assert_true(ev->all_day);
  assert_int_equal(ev->start_date, 20260922);
  assert_int_equal(ev->end_date, 20260923);
  assert_int_equal(ev->start, 0);
  assert_string_equal(ev->zone, "");
  assert_true(ev->has_reminder);
  assert_int_equal(ev->reminder, 9 * 3600);
  calstore_free(&st);
}

/****************************************************************************
 * Name: test_calapp_form
 *
 * Description:
 *   The Form's sheets: Starts, its Date then its Time sheet, the event as
 *   long as it was; an end before the start moves the start; All day,
 *   its dates and its reminder; Repeat's and Reminder's Choice.
 *
 ****************************************************************************/

static void open_starts(void)
{
  input(CALAPP_EDIT, PNUT_UI_INPUT_ACTION_ROW_OPENED, CALAPP_ROW_STARTS, 0);
}

static void open_ends(void)
{
  input(CALAPP_EDIT, PNUT_UI_INPUT_ACTION_ROW_OPENED, CALAPP_ROW_ENDS, 0);
}

static void starts_date(void)
{
  FAR const pnut_ui_show_request_t *s = last();

  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_DATE_TAG);
  assert_string_equal(s->title, "Starts");
  assert_int_equal(s->content.date.day.day, 22);
  date(2026, 9, 24);
}

static void starts_time(void)
{
  FAR const pnut_ui_show_request_t *s = last();

  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_TIME_TAG);
  assert_int_equal(s->content.time.minutes, 15 * 60);
  set_time(10 * 60);
}

static void starts_set(void)
{
  assert_string_equal(form_text(CALAPP_ROW_STARTS),
                      "Thu 24 Sep \xc2\xb7 10:00");
  assert_string_equal(form_text(CALAPP_ROW_ENDS),
                      "Thu 24 Sep \xc2\xb7 11:00");
  assert_int_equal(last()->focus, CALAPP_ROW_STARTS);
  open_ends();
}

static void ends_date(void)
{
  assert_string_equal(last()->title, "Ends");
  assert_int_equal(last()->content.date.day.day, 24);
  date(2026, 9, 24);
}

static void ends_time(void)
{
  assert_int_equal(last()->content.time.minutes, 11 * 60);
  set_time(9 * 60);                         /* Before 10:00 */
}

static void ends_set(void)
{
  assert_string_equal(form_text(CALAPP_ROW_STARTS),
                      "Thu 24 Sep \xc2\xb7 08:00");
  assert_string_equal(form_text(CALAPP_ROW_ENDS),
                      "Thu 24 Sep \xc2\xb7 09:00");
  switched(CALAPP_ROW_ALL_DAY, true);
}

static void all_day_set(void)
{
  assert_true(form_row(last(), CALAPP_ROW_ALL_DAY)->value.on);
  assert_string_equal(form_text(CALAPP_ROW_STARTS), "Thu 24 Sep");
  assert_string_equal(form_text(CALAPP_ROW_ENDS), "Thu 24 Sep");
  assert_string_equal(form_text(CALAPP_ROW_REMIND), "On the day, 09:00");
  open_ends();
}

static void all_day_ends(void)
{
  assert_int_equal(last()->which_content, PNUT_UI_SHOW_REQUEST_DATE_TAG);
  date(2026, 9, 26);                        /* No Time sheet */
}

static void open_repeat(void)
{
  assert_string_equal(form_text(CALAPP_ROW_ENDS),
                      "Sat 26 Sep \xc2\xb7 3 days");
  input(CALAPP_EDIT, PNUT_UI_INPUT_ACTION_ROW_OPENED, CALAPP_ROW_REPEAT, 0);
}

static void repeat_weekly(void)
{
  FAR const pnut_ui_show_request_t *s = last();
  FAR const pnut_ui_choice_t *c = &s->content.choice;

  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_CHOICE_TAG);
  assert_int_equal(c->items_count, 6);
  assert_int_equal(c->chosen, 1);
  assert_string_equal(c->items[0].title, "Never");
  assert_string_equal(c->items[1].title, "Every day");
  assert_string_equal(c->items[2].title, "Every weekday");
  assert_string_equal(c->items[3].title, "Every week on Thu");
  assert_string_equal(c->items[4].title, "Every month on the 24th");
  assert_string_equal(c->items[5].title, "Every year on 24 Sep");
  choose(4);
}

static void open_remind(void)
{
  assert_string_equal(form_text(CALAPP_ROW_REPEAT), "Every week on Thu");
  input(CALAPP_EDIT, PNUT_UI_INPUT_ACTION_ROW_OPENED, CALAPP_ROW_REMIND, 0);
}

static void remind_day_before(void)
{
  FAR const pnut_ui_choice_t *c = &last()->content.choice;

  assert_int_equal(c->items_count, 3);
  assert_string_equal(c->items[0].title, "None");
  assert_string_equal(c->items[1].title, "On the day, 09:00");
  assert_string_equal(c->items[2].title, "Day before, 18:00");
  assert_int_equal(c->chosen, 2);
  choose(3);
}

static void form_done(void)
{
  assert_string_equal(form_text(CALAPP_ROW_REMIND), "Day before, 18:00");
  switched(CALAPP_ROW_ALL_DAY, false);
}

static void timed_again(void)
{
  assert_string_equal(form_text(CALAPP_ROW_STARTS),
                      "Thu 24 Sep \xc2\xb7 08:00");
  assert_string_equal(form_text(CALAPP_ROW_REMIND), "10 min before");
  input(CALAPP_EDIT, PNUT_UI_INPUT_ACTION_ROW_OPENED, CALAPP_ROW_REMIND, 0);
}

static void remind_timed(void)
{
  FAR const pnut_ui_choice_t *c = &last()->content.choice;

  assert_int_equal(c->items_count, 8);
  assert_string_equal(c->items[1].title, "At start");
  assert_string_equal(c->items[3].title, "10 min before");
  assert_string_equal(c->items[6].title, "1 h before");
  assert_string_equal(c->items[7].title, "1 day before");
  assert_int_equal(c->chosen, 4);
  cancel();
}

static void test_calapp_form(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, new_event },
    { 400, open_starts },
    { 500, starts_date },
    { 600, starts_time },
    { 700, starts_set },
    { 800, ends_date },
    { 900, ends_time },
    { 1000, ends_set },
    { 1100, all_day_set },
    { 1200, all_day_ends },
    { 1300, open_repeat },
    { 1400, repeat_weekly },
    { 1500, open_remind },
    { 1600, remind_day_before },
    { 1700, form_done },
    { 1800, timed_again },
    { 1900, remind_timed },
    { 2100, NULL },
  };

  run(steps, 18);
  assert_int_equal(last()->which_content, PNUT_UI_SHOW_REQUEST_CHOICE_TAG);
}

/****************************************************************************
 * Name: test_calapp_discard
 *
 * Description:
 *   Back from a changed Form asks "Discard your changes?": Cancel keeps
 *   it; Discard leaves it, nothing saved.  An unchanged Form goes back at
 *   once, to the event it was opened from.
 *
 ****************************************************************************/

static void title_changed(void)
{
  text(CALAPP_ROW_TITLE, "Dentist");
}

static void form_back(void)
{
  back(CALAPP_EDIT);
}

static void asked_discard(void)
{
  FAR const pnut_ui_show_request_t *s = last();

  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_CONFIRM_TAG);
  assert_string_equal(s->content.confirm.question, "Discard your changes?");
  assert_string_equal(s->content.confirm.confirm, "Discard");
  cancel();
}

static void asked_again(void)
{
  assert_int_equal(last()->which_content, PNUT_UI_SHOW_REQUEST_CONFIRM_TAG);
  confirm();
}

static void edit_then_back(void)
{
  assert_int_equal(last()->screen, CALAPP_EVENT);
  edit_event();
}

static void test_calapp_discard(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, new_event },
    { 400, title_changed },
    { 500, form_back },
    { 600, asked_discard },
    { 700, form_back },
    { 800, asked_again },
    { 900, open_row3 },
    { 1000, edit_then_back },
    { 1100, form_back },
    { 1300, NULL },
  };

  struct calstore_s st;
  int i;
  int confirms = 0;

  four_events();
  run(steps, 10);
  for (i = 0; i < g_nshows; i++)
    {
      confirms += g_shows[i].which_content ==
                  PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
    }

  assert_int_equal(confirms, 2);            /* Not for the unchanged */
  assert_int_equal(last()->screen, CALAPP_EVENT);
  assert_string_equal(last()->title, "Standup");
  reload(&st);
  assert_int_equal(calstore_count(&st), 4);
  calstore_free(&st);
}

/****************************************************************************
 * Name: test_calapp_delete
 *
 * Description:
 *   Event › Delete asks first; confirmed, the event is gone.
 *
 ****************************************************************************/

static void delete_event(void)
{
  option(CALAPP_EVENT, CALAPP_OPT_DELETE);
}

static void asked_delete(void)
{
  FAR const pnut_ui_show_request_t *s = last();

  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_CONFIRM_TAG);
  assert_string_equal(s->content.confirm.question, "Delete this event?");
  assert_non_null(strstr(s->content.confirm.detail, "Lunch with Ada"));
  assert_string_equal(s->content.confirm.confirm, "Delete");
  confirm();
}

static void test_calapp_delete(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_row2 },
    { 400, delete_event },
    { 500, asked_delete },
    { 800, NULL },
  };

  struct calstore_s st;

  four_events();
  run(steps, 4);
  assert_int_equal(last()->screen, CALAPP_DAY);
  assert_int_equal(last()->content.list.count, 3);
  reload(&st);
  assert_int_equal(calstore_count(&st), 3);
  assert_null(calstore_find(&st, LUNCH));
  calstore_free(&st);
}

/****************************************************************************
 * Name: test_calapp_delete_one
 *
 * Description:
 *   Deleting a repeating event asks which ones (C14), "Only this one"
 *   first, then asks to confirm: only today's goes, and its reminder.
 *
 ****************************************************************************/

static void which_ones(void)
{
  FAR const pnut_ui_show_request_t *s = last();
  FAR const pnut_ui_choice_t *c = &s->content.choice;

  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_CHOICE_TAG);
  assert_string_equal(s->title, "Delete a repeating event");
  assert_int_equal(c->items_count, 3);
  assert_int_equal(c->items[0].id, CALAPP_SCOPE_ONE);
  assert_string_equal(c->items[0].title, "Only this one");
  assert_string_equal(c->items[0].detail, "Tue 22 Sep");
  assert_string_equal(c->items[1].detail, "from Tue 22 Sep on");
  assert_string_equal(c->items[2].detail,
                      "Every weekday, past ones too");
  choose(CALAPP_SCOPE_ONE);
}

static void only_this_one(void)
{
  FAR const pnut_ui_show_request_t *s = last();

  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_CONFIRM_TAG);
  assert_string_equal(s->content.confirm.question,
                      "Delete only Tue 22 Sep?");
  g_ncancels = 0;
  confirm();
}

static void test_calapp_delete_one(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_row3 },
    { 400, delete_event },
    { 500, which_ones },
    { 600, only_this_one },
    { 900, NULL },
  };

  FAR const pnut_calendar_event_t *ev;
  struct calrepeat_occ_s occ;
  struct calstore_s st;
  struct pnut_tz_s tz;
  int i;
  bool cancelled = false;

  four_events();
  run(steps, 5);
  assert_int_equal(last()->content.list.count, 3);
  warsaw(&tz);
  reload(&st);
  ev = calstore_find(&st, STANDUP);
  assert_non_null(ev);
  assert_false(calrepeat_on(ev, &tz, 20260922, &occ));
  assert_true(calrepeat_on(ev, &tz, 20260923, &occ));
  calstore_free(&st);

  /* Today's 14:50 reminder taken from Time, or its slot set anew */

  for (i = 0; i < g_ncancels; i++)
    {
      cancelled = cancelled || g_cancels[i] != 0;
    }

  assert_true(cancelled || g_nsets > CALALERT_SLOTS);
}

/****************************************************************************
 * Name: test_calapp_change_following
 *
 * Description:
 *   Edit an occurrence of a repeating event: the Form shows it; a new
 *   time saved asks which ones (two, choice 3b); This and following
 *   splits the event.
 *
 ****************************************************************************/

static void edit_form(void)
{
  FAR const pnut_ui_show_request_t *s = last();

  assert_int_equal(s->screen, CALAPP_EDIT);
  assert_string_equal(s->title, "Edit event");
  assert_true(has_option(s, CALAPP_OPT_DELETE));
  assert_string_equal(form_text(CALAPP_ROW_STARTS),
                      "Tue 22 Sep \xc2\xb7 15:00");
  assert_string_equal(form_text(CALAPP_ROW_TITLE), "Standup");
  open_starts();
}

static void same_date(void)
{
  date(2026, 9, 22);
}

static void at_four(void)
{
  set_time(16 * 60);
}

static void which_save(void)
{
  FAR const pnut_ui_show_request_t *s = last();
  FAR const pnut_ui_choice_t *c = &s->content.choice;

  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_CHOICE_TAG);
  assert_string_equal(s->title, "Change a repeating event");
  assert_int_equal(c->items_count, 2);
  assert_int_equal(c->items[0].id, CALAPP_SCOPE_FOLLOWING);
  assert_int_equal(c->items[1].id, CALAPP_SCOPE_ALL);
  choose(CALAPP_SCOPE_FOLLOWING);
}

static void test_calapp_change_following(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_row3 },
    { 400, edit_event },
    { 500, edit_form },
    { 600, same_date },
    { 700, at_four },
    { 800, save },
    { 900, which_save },
    { 1200, NULL },
  };

  FAR const pnut_calendar_event_t *ev;
  struct calrepeat_occ_s occ;
  struct calstore_s st;
  struct pnut_tz_s tz;

  four_events();
  run(steps, 8);

  /* Back on the event, at its new time */

  assert_int_equal(last()->screen, CALAPP_EVENT);
  assert_string_equal(last()->content.detail.items[0].value.text,
                      "Tue 22 Sep \xc2\xb7 16:00\xe2\x80\x93" "16:30");

  warsaw(&tz);
  reload(&st);
  assert_int_equal(calstore_count(&st), 5);
  ev = calstore_find(&st, STANDUP);
  assert_int_equal(ev->until, 20260921);
  ev = calstore_find(&st, 5);
  assert_non_null(ev);
  assert_string_equal(ev->title, "Standup");
  assert_int_equal(ev->repeat, PNUT_CALENDAR_EVENT_REPEAT_WEEKDAYS);
  assert_true(calrepeat_on(ev, &tz, 20260923, &occ));
  assert_int_equal(occ.start, AT(23, 16, 0));
  calstore_free(&st);
}

/****************************************************************************
 * Name: test_calapp_change_all
 *
 * Description:
 *   All of them: an occurrence moved two days moves every one, and the
 *   Event shows it on its new day; one set to Never is a single event
 *   where the occurrence was.
 *
 ****************************************************************************/

static void to_thursday(void)
{
  date(2026, 9, 24);
}

static void at_three(void)
{
  set_time(15 * 60);
}

static void all_of_them(void)
{
  assert_int_equal(last()->which_content, PNUT_UI_SHOW_REQUEST_CHOICE_TAG);
  choose(CALAPP_SCOPE_ALL);
}

static void open_repeat_never(void)
{
  input(CALAPP_EDIT, PNUT_UI_INPUT_ACTION_ROW_OPENED, CALAPP_ROW_REPEAT, 0);
}

static void choose_never(void)
{
  choose(1);
}

static void test_calapp_change_all(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_row3 },
    { 400, edit_event },
    { 500, open_starts },
    { 600, to_thursday },
    { 700, at_three },
    { 800, save },
    { 900, all_of_them },
    { 1200, NULL },
  };

  FAR const pnut_calendar_event_t *ev;
  struct calstore_s st;

  four_events();
  run(steps, 8);
  assert_int_equal(last()->screen, CALAPP_EVENT);
  assert_string_equal(last()->content.detail.items[0].value.text,
                      "Thu 24 Sep \xc2\xb7 15:00\xe2\x80\x93" "15:30");
  reload(&st);
  assert_int_equal(calstore_count(&st), 4);
  ev = calstore_find(&st, STANDUP);
  assert_int_equal(ev->start, AT(16, 15, 0));     /* Mon 14 + 2 days */
  calstore_free(&st);
}

static void test_calapp_change_never(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_row3 },
    { 400, edit_event },
    { 500, open_repeat_never },
    { 600, choose_never },
    { 700, save },
    { 800, all_of_them },
    { 1100, NULL },
  };

  FAR const pnut_calendar_event_t *ev;
  struct calstore_s st;

  four_events();
  run(steps, 7);
  assert_int_equal(last()->screen, CALAPP_EVENT);
  assert_string_equal(last()->content.detail.items[3].value.text, "Never");
  reload(&st);
  ev = calstore_find(&st, STANDUP);
  assert_int_equal(ev->repeat, PNUT_CALENDAR_EVENT_REPEAT_NEVER);
  assert_int_equal(ev->start, AT(22, 15, 0));
  calstore_free(&st);
}

/****************************************************************************
 * Name: test_calapp_skips_full
 *
 * Description:
 *   Only this one, with 8 dates skipped already: not deleted, and why.
 *
 ****************************************************************************/

static void skips_full(void)
{
  FAR const pnut_ui_show_request_t *s = last();

  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_CONFIRM_TAG);
  assert_string_equal(s->content.confirm.question, "Not deleted");
  assert_non_null(strstr(s->content.confirm.detail, "8 dates"));
  confirm();
}

static void test_calapp_skips_full(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_row3 },
    { 400, delete_event },
    { 500, which_ones },
    { 600, only_this_one },
    { 700, skips_full },
    { 900, NULL },
  };

  pnut_calendar_event_t ev;
  struct calstore_s st;
  struct pnut_tz_s tz;
  int i;

  four_events();
  warsaw(&tz);
  reload(&st);
  ev = *calstore_find(&st, STANDUP);
  for (i = 0; i < 8; i++)
    {
      ev.skipped[i] = dates_add(20261001, i);
    }

  ev.skipped_count = 8;
  assert_int_equal(calstore_save(&st, &ev, &tz), 0);
  calstore_free(&st);

  run(steps, 6);
  assert_int_equal(last()->screen, CALAPP_SHEET);
  reload(&st);
  assert_int_equal(calstore_find(&st, STANDUP)->skipped_count, 8);
  calstore_free(&st);
}

/****************************************************************************
 * Name: test_calapp_reminder
 *
 * Description:
 *   Started for a reminder's notification (its alarm's id): the reminder
 *   (C9), "In 10 minutes", the event, its time and place; Snooze 10 min
 *   sets its alarm again 10 minutes on and shows its day.
 *
 ****************************************************************************/

static void snooze(void)
{
  FAR const pnut_ui_show_request_t *s = last();

  assert_int_equal(s->screen, CALAPP_REMIND);
  option(CALAPP_REMIND, CALAPP_OPT_SNOOZE);
}

static void test_calapp_reminder(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, snooze },
    { 700, NULL },
  };

  FAR const pnut_ui_show_request_t *s;
  FAR const pnut_ui_item_t *it;
  FAR const pnut_alarm_t *a;

  four_events();
  plan_gone_off();
  g_now = AT(22, 14, 50) + 10;
  g_reason = PNUT_UI_WELCOME_REASON_NOTIFIED;
  strcpy(g_action, CALAPP_ACTION);
  g_action_alarm = 1;
  g_action_data = true;
  run(steps, 2);

  s = shown(CALAPP_REMIND);
  assert_non_null(s);
  assert_string_equal(s->title, "Reminder");
  assert_string_equal(s->middle, "Open");
  assert_int_equal(s->options[0].id, CALAPP_OPT_SNOOZE);
  assert_string_equal(s->options[0].label, "Snooze 10 min");
  assert_int_equal(s->options[1].id, CALAPP_OPT_DISMISS);
  it = s->content.detail.items;
  assert_int_equal(s->content.detail.items_count, 3);
  assert_string_equal(it[0].label, "In 10 minutes");
  assert_string_equal(it[0].value.text, "Standup");
  assert_string_equal(it[1].value.text, "15:00\xe2\x80\x93" "15:30");
  assert_string_equal(it[2].value.text, "Room 2");

  a = set_at(g_now + CALAPP_SNOOZE);
  assert_non_null(a);
  assert_string_equal(a->label, "Standup");
  s = last();
  assert_int_equal(s->screen, CALAPP_DAY);
  assert_string_equal(s->title, "Tue 22 Sep");
  assert_int_equal(s->focus, 3);
}

/****************************************************************************
 * Name: test_calapp_reminder_any
 *
 * Description:
 *   A notification with no alarm's id opens the reminder that went off
 *   last; Open shows its event.
 *
 ****************************************************************************/

static void open_reminder(void)
{
  assert_int_equal(last()->screen, CALAPP_REMIND);
  input(CALAPP_REMIND, PNUT_UI_INPUT_ACTION_ROW_OPENED, 1, 0);
}

static void test_calapp_reminder_any(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_reminder },
    { 500, NULL },
  };

  four_events();
  plan_gone_off();
  g_now = AT(22, 14, 50) + 10;
  g_reason = PNUT_UI_WELCOME_REASON_NOTIFIED;
  strcpy(g_action, "open");
  run(steps, 2);
  assert_int_equal(last()->screen, CALAPP_EVENT);
  assert_string_equal(last()->title, "Standup");
}

/****************************************************************************
 * Name: test_calapp_notified_later
 *
 * Description:
 *   A reminder went off before the app started; its notification opened
 *   later, after the app planned its reminders again: its slot was kept
 *   for it, and names it still.
 *
 ****************************************************************************/

static void notified_later(void)
{
  assert_int_equal(last()->screen, CALAPP_DAY);
  notified(CALAPP_ACTION, 1);
}

static void test_calapp_notified_later(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, notified_later },
    { 600, NULL },
  };

  four_events();
  plan_gone_off();
  g_now = AT(22, 14, 50) + 10;
  run(steps, 2);
  assert_true(g_nsets >= CALALERT_SLOTS - 1);   /* Planned again */
  assert_int_equal(last()->screen, CALAPP_REMIND);
  assert_string_equal(last()->content.detail.items[0].value.text,
                      "Standup");
}

/****************************************************************************
 * Name: test_calapp_new_after_gone_off
 *
 * Description:
 *   Standup's reminder went off a quarter of an hour ago; its slot kept
 *   for its notification, the app plans the other 31.  An event saved for
 *   16:00 has the soonest reminder: Time is handed it, in the slot of the
 *   latest, and the slot that went off still names Standup's.
 *
 ****************************************************************************/

static void test_calapp_new_after_gone_off(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, new_event },
    { 400, title_dentist },
    { 500, save },
    { 800, NULL },
  };

  struct calalert_plan_s plan;
  FAR const pnut_alarm_t *a;

  four_events();
  plan_gone_off();
  g_now = AT(22, 15, 5);
  run(steps, 4);
  assert_string_equal(form_text(CALAPP_ROW_STARTS),
                      "Tue 22 Sep \xc2\xb7 16:00");

  a = set_at(AT(22, 15, 50));
  assert_non_null(a);
  assert_string_equal(a->label, "Dentist");
  assert_int_equal(held(), CALALERT_SLOTS - 1);
  assert_int_equal(calalert_load(g_alerts, &plan), 0);
  assert_int_equal(plan.slots[0].event, STANDUP);
  assert_int_equal(plan.slots[0].date, 20260922);
  assert_int_equal(plan.slots[a->id - 1].at, AT(22, 15, 50));
}

/****************************************************************************
 * Name: test_calapp_notified_form
 *
 * Description:
 *   A reminder goes off while the app runs, and its notification is
 *   opened over a changed Form: the changes are not dropped unasked.
 *   Discarded, the reminder shows.
 *
 ****************************************************************************/

static void edit_standup(void)
{
  assert_int_equal(last()->screen, CALAPP_EVENT);
  assert_string_equal(last()->title, "Standup");
  option(CALAPP_EVENT, CALAPP_OPT_EDIT);
}

static void changed_form(void)
{
  text(CALAPP_ROW_PLACE, "Room 3");
}

static void notified_now(void)
{
  g_now = AT(22, 14, 50) + 10;              /* It went off meanwhile */
  notified(CALAPP_ACTION, 1);
}

static void notified_discard(void)
{
  FAR const pnut_ui_show_request_t *s = last();

  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_CONFIRM_TAG);
  assert_string_equal(s->content.confirm.question, "Discard your changes?");
  confirm();
}

static void test_calapp_notified_form(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_row3 },
    { 400, edit_standup },
    { 500, changed_form },
    { 600, notified_now },
    { 700, notified_discard },
    { 900, NULL },
  };

  four_events();
  plan_gone_off();                          /* Slot 0 at 14:50, to come */
  run(steps, 6);
  assert_int_equal(last()->screen, CALAPP_REMIND);
  assert_string_equal(last()->content.detail.items[0].value.text,
                      "Standup");
}

/****************************************************************************
 * Name: test_calapp_unclean
 *
 * Description:
 *   A removal Time refuses leaves the plan unsynced: the next start
 *   removes all the app's alarms first, then sets its slots.
 *
 ****************************************************************************/

static void test_calapp_unclean(void **state)
{
  static const struct step_s steps[] =
  {
    { 600, NULL },
  };

  struct calalert_plan_s plan;

  /* A plan holding a reminder of an event that is no more */

  memset(&plan, 0, sizeof(plan));
  plan.slots[5].event = 99;
  plan.slots[5].date  = 20260930;
  plan.slots[5].flags = CALALERT_USED;
  plan.slots[5].at    = AT(30, 9, 0);
  plan.slots[5].start = AT(30, 9, 10);
  assert_int_equal(calalert_save(g_alerts, &plan), 0);

  g_cancel_status = PNUT_STATUS_INTERNAL;
  run(steps, 1);
  assert_int_equal(g_ncancels, 1);
  assert_int_equal(g_cancels[0], 6);
  assert_int_equal(calalert_load(g_alerts, &plan), 0);
  assert_true(plan.unsynced);

  /* Started again: all removed first */

  g_cancel_status = PNUT_STATUS_OK;
  g_ncancels = 0;
  g_nshows = 0;
  run(steps, 1);
  assert_int_equal(g_ncancels, 1);
  assert_int_equal(g_cancels[0], 0);
  assert_int_equal(calalert_load(g_alerts, &plan), 0);
  assert_false(plan.unsynced);
}

/* Its plan as the app left it: how many slots hold a reminder */

static int plan_used(FAR const struct calalert_plan_s *plan)
{
  int used = 0;
  int j;

  for (j = 0; j < CALALERT_SLOTS; j++)
    {
      used += (plan->slots[j].flags & CALALERT_USED) != 0;
    }

  return used;
}

/* The plan left unsynced, as by a sync cut short: its slots in use */

static int unsync_plan(void)
{
  struct calalert_plan_s plan;

  assert_int_equal(calalert_load(g_alerts, &plan), 0);
  assert_false(plan.unsynced);
  plan.unsynced = true;
  assert_int_equal(calalert_save(g_alerts, &plan), 0);
  return plan_used(&plan);
}

/****************************************************************************
 * Name: test_calapp_save_leave
 *
 * Description:
 *   A new daily event saved and Back pressed at once: the app, its screen
 *   gone, stays until Time holds all 32 of the event's reminders, then
 *   stops of itself; its plan synced.
 *
 ****************************************************************************/

static void open_repeat_daily(void)
{
  input(CALAPP_EDIT, PNUT_UI_INPUT_ACTION_ROW_OPENED, CALAPP_ROW_REPEAT, 0);
}

static void choose_daily(void)
{
  assert_string_equal(last()->content.choice.items[1].title, "Every day");
  choose(2);
}

static void save_and_back(void)
{
  save();
  back(CALAPP_DAY);
}

static void test_calapp_save_leave(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, new_event },
    { 400, title_dentist },
    { 500, open_repeat_daily },
    { 600, choose_daily },
    { 700, save_and_back },
    { 3000, NULL },
  };

  struct calalert_plan_s plan;

  run(steps, 6);
  assert_false(g_timed_out);
  assert_int_equal(g_leaves, 1);
  assert_int_equal(g_nsets, CALALERT_SLOTS);
  assert_int_equal(held(), CALALERT_SLOTS);
  assert_string_equal(g_sets[g_nsets - 1].label, "Dentist");
  assert_int_equal(calalert_load(g_alerts, &plan), 0);
  assert_false(plan.unsynced);
  assert_int_equal(plan_used(&plan), CALALERT_SLOTS);
}

/****************************************************************************
 * Name: test_calapp_reset_leave
 *
 * Description:
 *   Started with its plan unsynced (all removed, then set again) and left
 *   as its first day is shown: it stays until Time holds every reminder
 *   it held before.
 *
 ****************************************************************************/

static void test_calapp_reset_leave(void **state)
{
  static const struct step_s steps[] =
  {
    { 600, NULL },
  };

  static const struct step_s again[] =
  {
    { 3000, NULL },
  };

  int used;

  four_events();
  run(steps, 1);
  used = unsync_plan();
  assert_true(used > 1);
  assert_int_equal(held(), used);

  g_nsets = g_ncancels = 0;
  g_back_on_day = true;
  run(again, 1);
  assert_false(g_timed_out);
  assert_int_equal(g_leaves, 1);
  assert_int_equal(g_nsets, used);
  assert_int_equal(held(), used);
}

/****************************************************************************
 * Name: test_calapp_leave_late
 *
 * Description:
 *   Time slow to answer: the app that left waits for its reminders no
 *   longer than its loop's finish time; its plan left unsynced, for the
 *   next start to hand them over again.
 *
 ****************************************************************************/

static void test_calapp_leave_late(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, new_event },
    { 400, title_dentist },
    { 500, open_repeat_daily },
    { 600, choose_daily },
    { 700, save_and_back },
    { 2000, NULL },
  };

  struct calalert_plan_s plan;

  g_set_delay = 100;
  g_finish = 300;
  run(steps, 6);
  assert_false(g_timed_out);
  assert_int_equal(g_leaves, 1);
  assert_true(g_nsets >= 2);                /* Handed while it waited */
  assert_true(g_nsets < CALALERT_SLOTS);
  assert_int_equal(calalert_load(g_alerts, &plan), 0);
  assert_true(plan.unsynced);
}

/****************************************************************************
 * Name: test_calapp_leave_unconnected
 *
 * Description:
 *   Its plan unsynced, left before Time's alarms connect: once they do,
 *   while it waits, its reminders are set again but not all removed first
 *   (it may not stay to set them); its plan left unsynced, so the next
 *   start removes them all.
 *
 ****************************************************************************/

static void back_day(void)
{
  back(CALAPP_DAY);
}

static void test_calapp_leave_unconnected(void **state)
{
  static const struct step_s steps[] =
  {
    { 600, NULL },
  };

  static const struct step_s again[] =
  {
    { 300, back_day },
    { 350, serve_alarms },
    { 3000, NULL },
  };

  struct calalert_plan_s plan;
  int used;
  int i;

  four_events();
  run(steps, 1);
  used = unsync_plan();
  assert_true(used > 1);

  g_nsets = g_ncancels = 0;
  g_alarms_late = true;
  run(again, 3);
  assert_false(g_timed_out);
  assert_int_equal(g_leaves, 1);
  for (i = 0; i < g_ncancels; i++)
    {
      assert_int_not_equal(g_cancels[i], 0);
    }

  assert_int_equal(g_nsets, used);
  assert_int_equal(held(), used);
  assert_int_equal(calalert_load(g_alerts, &plan), 0);
  assert_true(plan.unsynced);
}

/****************************************************************************
 * Name: test_calapp_resumed
 *
 * Description:
 *   Started again behind: the event it was stopped on, from its token.
 *
 ****************************************************************************/

static void keep_token(void)
{
  g_token.size = g_resume.token.size;
  memcpy(g_token.bytes, g_resume.token.bytes, g_resume.token.size);
}

static void test_calapp_resumed(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_row3 },
    { 400, keep_token },
    { 600, NULL },
  };

  static const struct step_s again[] =
  {
    { 400, NULL },
  };

  four_events();
  run(steps, 3);
  g_reason = PNUT_UI_WELCOME_REASON_RESUMED;
  g_nshows = 0;
  run(again, 1);
  assert_int_equal(g_nshows, 1);
  assert_int_equal(last()->screen, CALAPP_EVENT);
  assert_string_equal(last()->title, "Standup");
}

/****************************************************************************
 * Name: test_calapp_cut
 *
 * Description:
 *   A long title in Polish is cut to the row's and the title's room, never
 *   inside a character.
 *
 ****************************************************************************/

static void long_title(void)
{
  text(CALAPP_ROW_TITLE,
       "\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 \xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 "
       "\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 \xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 "
       "\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 \xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 "
       "\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 \xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 "
       "\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87");
}

static void open_saved(void)
{
  input(CALAPP_DAY, PNUT_UI_INPUT_ACTION_ROW_OPENED, last()->focus, 0);
}

static void test_calapp_cut(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, new_event },
    { 400, long_title },
    { 500, save },
    { 700, open_saved },
    { 900, NULL },
  };

  FAR const pnut_ui_show_request_t *s;
  FAR const pnut_ui_row_t *r;
  struct calstore_s st;

  run(steps, 5);
  reload(&st);
  assert_int_equal(calstore_count(&st), 1);
  assert_true(strlen(calstore_at(&st, 0)->title) <= 64);
  assert_true(utf8_whole(calstore_at(&st, 0)->title));
  calstore_free(&st);

  s = shown(CALAPP_DAY);
  r = &s->content.list.rows[0];
  assert_true(strlen(r->title) <= 48);
  assert_true(strlen(r->title) >= 46);
  assert_true(utf8_whole(r->title));
  s = last();
  assert_int_equal(s->screen, CALAPP_EVENT);
  assert_true(strlen(s->title) <= 48);
  assert_true(utf8_whole(s->title));
}

/****************************************************************************
 * Name: test_calapp_month
 *
 * Description:
 *   The Month view (C3), from the header's menu (U-V): September focused
 *   on today, the Day's and the Month's views, the middle Day, Options
 *   Today (T), Go to date (G), New event (N); under each day a dot per
 *   timed event, a bar under all-day and multi-day ones (one across Ada
 *   away's three days, and the night train's two); today's four events.
 *   A move of the grid answered with that day's events ("2 / 3" for the
 *   second of three days); an event opened, and Back to the Month on its
 *   day; a move to October; the day chosen shown in the Day view.
 *
 ****************************************************************************/

/* Ada away, all day 23 to 25 September; the night train, 28 September
 * 22:00 to 06:00 the day after
 */

static void more_events(void)
{
  pnut_calendar_event_t ev;
  struct calstore_s s;
  struct pnut_tz_s tz;

  warsaw(&tz);
  assert_int_equal(calstore_init(&s, g_events), 0);
  assert_int_equal(calstore_load(&s), 0);

  memset(&ev, 0, sizeof(ev));
  strcpy(ev.title, "Ada away");
  ev.all_day = true;
  ev.start_date = 20260923;
  ev.end_date = 20260926;
  assert_int_equal(calstore_save(&s, &ev, &tz), 0);

  memset(&ev, 0, sizeof(ev));
  strcpy(ev.title, "Night train");
  strcpy(ev.place, "Example Central");
  strcpy(ev.zone, "Europe/Warsaw");
  ev.start = AT(28, 22, 0);
  ev.end   = AT(29, 6, 0);
  assert_int_equal(calstore_save(&s, &ev, &tz), 0);
  calstore_free(&s);
}

static void view(uint32_t screen, uint32_t which)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = screen;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_VIEW_CHOSEN;
  ev.kind.input.view = which;
  push(&ev);
}

static void on_day(int action, int year, int month, int day)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = CALAPP_MONTH;
  ev.kind.input.action = action;
  ev.kind.input.which_value = PNUT_UI_INPUT_DAY_TAG;
  ev.kind.input.value.day.year = year;
  ev.kind.input.value.day.month = month;
  ev.kind.input.value.day.day = day;
  push(&ev);
}

static FAR const pnut_ui_month_day_t *marks_of(FAR const pnut_ui_month_t *m,
                                              uint32_t day)
{
  int i;

  for (i = 0; i < m->days_count; i++)
    {
      if (m->days[i].day == day)
        {
          return &m->days[i];
        }
    }

  return NULL;
}

static void assert_cal_views(FAR const pnut_ui_show_request_t *s,
                             uint32_t shown)
{
  assert_true(s->has_views);
  assert_int_equal(s->views.views_count, 2);
  assert_int_equal(s->views.views[0].id, CALAPP_DAY);
  assert_string_equal(s->views.views[0].label, "Day");
  assert_int_equal(s->views.views[1].id, CALAPP_MONTH);
  assert_string_equal(s->views.views[1].label, "Month");
  assert_int_equal(s->views.view, shown);
}

static pnut_ui_month_t g_month_29;
static uint8_t g_token_month[2];

static void to_month(void)
{
  view(CALAPP_DAY, CALAPP_MONTH);
}

static void focus_24(void)
{
  g_token_month[0] = g_resume.token.bytes[0];
  g_token_month[1] = g_resume.token.bytes[17];
  calapp_month_of(g_app, 20260929, &g_month_29);
  on_day(PNUT_UI_INPUT_ACTION_DAY_FOCUSED, 2026, 9, 24);
}

static void open_standup(void)
{
  input(CALAPP_MONTH, PNUT_UI_INPUT_ACTION_ROW_OPENED, 2, 0);
}

static void focus_oct(void)
{
  on_day(PNUT_UI_INPUT_ACTION_DAY_FOCUSED, 2026, 10, 1);
}

static void choose_oct(void)
{
  on_day(PNUT_UI_INPUT_ACTION_DATE_CHOSEN, 2026, 10, 1);
}

static void test_calapp_month(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, to_month },
    { 400, focus_24 },
    { 500, open_standup },
    { 600, event_back },
    { 700, focus_oct },
    { 800, choose_oct },
    { 1000, NULL },
  };

  FAR const pnut_ui_show_request_t *s;
  FAR const pnut_ui_month_t *m;
  FAR const pnut_ui_month_day_t *md;

  four_events();
  more_events();
  run(steps, 7);

  /* September, focused on today */

  s = shown(CALAPP_MONTH);
  assert_non_null(s);
  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_MONTH_TAG);
  assert_string_equal(s->middle, "Day");
  assert_int_equal(s->options_count, 3);
  assert_int_equal(s->options[0].id, CALAPP_OPT_TODAY);
  assert_string_equal(s->options[0].letter, "t");
  assert_int_equal(s->options[1].id, CALAPP_OPT_GOTO);
  assert_string_equal(s->options[1].letter, "g");
  assert_int_equal(s->options[2].id, CALAPP_OPT_NEW);
  assert_string_equal(s->options[2].letter, "n");
  assert_cal_views(s, CALAPP_MONTH);
  assert_cal_views(&g_shows[0], CALAPP_DAY);
  assert_int_equal(g_token_month[0], 3);
  assert_int_equal(g_token_month[1], CALAPP_MONTH);

  m = &g_shows[1].content.month;
  assert_int_equal(g_shows[1].screen, CALAPP_MONTH);
  assert_true(m->has_focus);
  assert_int_equal(m->focus.year, 2026);
  assert_int_equal(m->focus.month, 9);
  assert_int_equal(m->focus.day, 22);

  /* The standup's weekdays from the 14th, a dot each; the 22nd's three
   * timed ones and the birthday's bar; Ada away across three days; the
   * night train across two
   */

  assert_null(marks_of(m, 11));
  assert_null(marks_of(m, 13));
  md = marks_of(m, 14);
  assert_non_null(md);
  assert_int_equal(md->dots, 1);
  assert_int_equal(md->bar, PNUT_UI_MONTH_DAY_BAR_NONE);
  assert_null(marks_of(m, 19));
  md = marks_of(m, 22);
  assert_int_equal(md->dots, 3);
  assert_int_equal(md->bar, PNUT_UI_MONTH_DAY_BAR_ONE);
  assert_int_equal(marks_of(m, 23)->bar, PNUT_UI_MONTH_DAY_BAR_FIRST);
  assert_int_equal(marks_of(m, 24)->bar, PNUT_UI_MONTH_DAY_BAR_MIDDLE);
  assert_int_equal(marks_of(m, 24)->dots, 1);
  assert_int_equal(marks_of(m, 25)->bar, PNUT_UI_MONTH_DAY_BAR_LAST);
  assert_null(marks_of(m, 26));
  assert_int_equal(marks_of(m, 28)->bar, PNUT_UI_MONTH_DAY_BAR_FIRST);
  assert_int_equal(marks_of(m, 28)->dots, 1);
  assert_int_equal(marks_of(m, 29)->bar, PNUT_UI_MONTH_DAY_BAR_LAST);
  assert_int_equal(marks_of(m, 30)->bar, PNUT_UI_MONTH_DAY_BAR_NONE);

  /* Today's: the birthday all day, then the timed ones */

  assert_int_equal(m->events_count, 4);
  assert_int_equal(m->more, 0);
  assert_true(m->events[0].all_day);
  assert_string_equal(m->events[0].title, "Ada's birthday");
  assert_string_equal(m->events[0].value, "");
  assert_false(m->events[1].all_day);
  assert_string_equal(m->events[1].title, "Lunch with Ada");
  assert_string_equal(m->events[1].detail, "Bistro Example");
  assert_int_equal(m->events[1].start, 12 * 60 + 30);
  assert_true(m->events[1].has_end);
  assert_int_equal(m->events[1].end, 13 * 60 + 30);
  assert_int_equal(m->events[3].id, 4);

  /* The night train's second day: from midnight, to 06:00, "2 / 2" */

  assert_int_equal(g_month_29.events_count, 2);
  assert_string_equal(g_month_29.events[0].title, "Night train");
  assert_false(g_month_29.events[0].all_day);
  assert_int_equal(g_month_29.events[0].start, 0);
  assert_true(g_month_29.events[0].has_end);
  assert_int_equal(g_month_29.events[0].end, 6 * 60);
  assert_string_equal(g_month_29.events[0].value, "2 / 2");

  /* The 24th, as an Update: Ada away's second day, the standup */

  assert_true(g_nupdates >= 2);
  assert_int_equal(g_updates[0].screen, CALAPP_MONTH);
  assert_int_equal(g_updates[0].which_change,
                   PNUT_UI_UPDATE_REQUEST_MONTH_TAG);
  m = &g_updates[0].change.month;
  assert_int_equal(m->focus.day, 24);
  assert_int_equal(m->events_count, 2);
  assert_true(m->events[0].all_day);
  assert_string_equal(m->events[0].title, "Ada away");
  assert_string_equal(m->events[0].value, "2 / 3");
  assert_string_equal(m->events[1].title, "Standup");
  assert_int_equal(m->events[1].start, 15 * 60);
  assert_int_equal(marks_of(m, 24)->bar, PNUT_UI_MONTH_DAY_BAR_MIDDLE);

  /* The standup opened on the 24th; Back to the Month, on the 24th */

  s = shown(CALAPP_EVENT);
  assert_non_null(s);
  assert_string_equal(s->title, "Standup");
  assert_string_equal(s->content.detail.items[0].value.text,
                      "Thu 24 Sep \xc2\xb7 15:00\xe2\x80\x93" "15:30");
  assert_int_equal(g_shows[3].screen, CALAPP_MONTH);
  assert_int_equal(g_shows[3].content.month.focus.day, 24);

  /* October, by the grid: no Ada, the standup's weekdays */

  m = &g_updates[1].change.month;
  assert_int_equal(m->focus.month, 10);
  assert_int_equal(m->focus.day, 1);
  assert_null(marks_of(m, 3));
  assert_int_equal(marks_of(m, 1)->dots, 1);
  assert_int_equal(marks_of(m, 1)->bar, PNUT_UI_MONTH_DAY_BAR_NONE);

  /* 1 October chosen: its Day */

  s = last();
  assert_int_equal(s->screen, CALAPP_DAY);
  assert_string_equal(s->title, "Thu 1 Oct");
  assert_cal_views(s, CALAPP_DAY);
  assert_int_equal(g_resume.token.bytes[17], CALAPP_DAY);
}

/****************************************************************************
 * Name: test_calapp_month_more
 *
 * Description:
 *   On the Month: Today and Go to date move its focus with a Show of
 *   their own; New event's Form, saved, comes back to the Month on its
 *   day; started again behind, the Month it was on.  A day with more
 *   events than the Month takes counts the others.
 *
 ****************************************************************************/

static void month_go_to(void)
{
  option(CALAPP_MONTH, CALAPP_OPT_GOTO);
}

static void month_go_to_chosen(void)
{
  assert_true(last()->sheet);
  date(2026, 11, 3);
}

static void month_today(void)
{
  option(CALAPP_MONTH, CALAPP_OPT_TODAY);
}

static void month_new(void)
{
  on_day(PNUT_UI_INPUT_ACTION_DAY_FOCUSED, 2026, 9, 30);
  option(CALAPP_MONTH, CALAPP_OPT_NEW);
}

static void month_title(void)
{
  text(CALAPP_ROW_TITLE, "Dentist");
}

static void month_save(void)
{
  option(CALAPP_EDIT, CALAPP_OPT_SAVE);
}

static void month_keep_token(void)
{
  keep_token();
}

static void test_calapp_month_more(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, to_month },
    { 400, month_go_to },
    { 500, month_go_to_chosen },
    { 600, month_today },
    { 700, month_new },
    { 800, month_title },
    { 900, month_save },
    { 1000, month_keep_token },
    { 1200, NULL },
  };

  static const struct step_s again[] =
  {
    { 400, NULL },
  };

  FAR const pnut_ui_show_request_t *s;
  pnut_calendar_event_t ev;
  struct calstore_s st;
  struct pnut_tz_s tz;
  int i;

  /* Six more on the 30th: the Month takes four, two counted */

  four_events();
  warsaw(&tz);
  assert_int_equal(calstore_init(&st, g_events), 0);
  assert_int_equal(calstore_load(&st), 0);
  for (i = 0; i < 6; i++)
    {
      memset(&ev, 0, sizeof(ev));
      snprintf(ev.title, sizeof(ev.title), "Call %d", i + 1);
      strcpy(ev.zone, "Europe/Warsaw");
      ev.start = AT(30, 8 + i, 0);
      ev.end   = AT(30, 8 + i, 30);
      assert_int_equal(calstore_save(&st, &ev, &tz), 0);
    }

  calstore_free(&st);
  run(steps, 9);

  /* Go to date: 3 November, a Show of the Month there */

  for (i = 0; i < g_nshows; i++)
    {
      if (g_shows[i].screen == CALAPP_MONTH &&
          g_shows[i].content.month.focus.month == 11)
        {
          break;
        }
    }

  assert_true(i < g_nshows);
  assert_int_equal(g_shows[i].content.month.focus.day, 3);

  /* Today: back to the 22nd, a Show */

  assert_int_equal(g_shows[i + 1].screen, CALAPP_MONTH);
  assert_int_equal(g_shows[i + 1].content.month.focus.month, 9);
  assert_int_equal(g_shows[i + 1].content.month.focus.day, 22);

  /* The 30th's ten events: four, six counted (its standup among them) */

  assert_int_equal(g_updates[0].change.month.focus.day, 30);
  assert_int_equal(g_updates[0].change.month.events_count, 4);
  assert_int_equal(g_updates[0].change.month.more, 3);
  assert_int_equal(marks_of(&g_updates[0].change.month, 30)->dots, 7);

  /* Saved: the Month, on the 30th, with one more */

  s = last();
  assert_int_equal(s->screen, CALAPP_MONTH);
  assert_int_equal(s->content.month.focus.day, 30);
  assert_int_equal(s->content.month.more, 4);
  assert_int_equal(g_token.bytes[17], CALAPP_MONTH);

  /* Started again behind: the Month it was on */

  g_reason = PNUT_UI_WELCOME_REASON_RESUMED;
  g_nshows = 0;
  run(again, 1);
  assert_int_equal(g_nshows, 1);
  assert_int_equal(last()->screen, CALAPP_MONTH);
  assert_int_equal(last()->content.month.focus.day, 30);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_calapp_day, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calapp_empty, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calapp_days, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calapp_event, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calapp_new, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calapp_new_all_day, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_calapp_form, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calapp_discard, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calapp_delete, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calapp_delete_one, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_calapp_change_following, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_calapp_change_all, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_calapp_change_never, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_calapp_skips_full, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_calapp_reminder, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calapp_reminder_any, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_calapp_notified_later, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_calapp_new_after_gone_off, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_calapp_notified_form, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_calapp_unclean, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calapp_save_leave, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_calapp_reset_leave, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_calapp_leave_late, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_calapp_leave_unconnected, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_calapp_resumed, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calapp_cut, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calapp_month, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calapp_month_more, setup,
                                    teardown),
  };

  return cmocka_run_group_tests_name("calapp", tests, NULL, NULL);
}
