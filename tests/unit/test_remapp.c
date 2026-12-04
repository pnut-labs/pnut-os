/****************************************************************************
 * pnut-os/tests/unit/test_remapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Reminders app (RFC 0037, reminders.md) against a fake system UI and
 * fake Time's alarms: what it shows, keeps and hands to Time for what the
 * owner does.  Made-up reminders only.  The phone's day is Tue 22 Sep
 * 2026, 14:07 in Warsaw, as on the canvas's Rem boards.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/timer.h>

#include "dates.h"
#include "remapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FAKE_UPDATES  24
#define FAKE_ALARMS   40
#define NOW           1790078820  /* 2026-09-22 14:07 in Warsaw */
#define RULE          "CET-1CEST,M3.5.0,M10.5.0/3"
#define SEP22         1790028000  /* 2026-09-22 00:00 in Warsaw */

/* The made-up lists */

#define SHOPPING      2
#define WORK          3
#define HOME          4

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

static char g_dir[] = "/tmp/pnut-remapp-XXXXXX";
static char g_path[64];
static char g_lists[64];
static FAR struct pnut_loop_s *g_loop;
static struct remapp_s *g_app;
static time_t g_now;

/* The fake system UI: what the app sent */

static struct pnut_ui_server_s g_ui;
static struct pnut_stream_s g_stream;
static bool g_streaming;
static int g_reason;
static pnut_ui_welcome_token_t g_token;
static char g_action[33];
static uint32_t g_action_id;
static pnut_ui_show_request_t g_show;     /* The last Show */
static pnut_ui_show_request_t g_screen;   /* ... of a screen, not a sheet */
static int g_shows;
static int g_sheets;
static pnut_ui_update_request_t g_updates[FAKE_UPDATES];
static int g_nupdates;
static pnut_ui_rows_request_t g_rows;
static int g_nrows;
static pnut_ui_resume_request_t g_resume;
static int g_leaves;

/* The fake Time's alarms: the app's, as Time holds them */

static struct pnut_alarms_server_s g_alarms;
static pnut_alarm_t g_held[FAKE_ALARMS];
static int g_nheld;
static int g_sets;
static int g_cancels;
static int g_lists_asked;

/* Each Set answered, and only then held, that late (ms; 0: at once) */

static uint32_t g_set_delay;
static struct pnut_request_s g_set_req;
static pnut_alarm_t g_set_alarm;

/* The loop's finish time (ms; 0: the library's); whether a step, not the
 * app, stopped the loop
 */

static uint32_t g_finish;
static bool g_step_stopped;

/* The time topic */

static FAR struct pnut_publisher_s *g_time;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static time_t fake_now(void)
{
  return g_now;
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

static void put32(FAR uint8_t *p, uint32_t v)
{
  int i;

  for (i = 0; i < 4; i++)
    {
      p[i] = (uint8_t)(v >> (8 * i));
    }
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
  strcpy(ev.kind.welcome.region, "PL");
  if (g_reason == PNUT_UI_WELCOME_REASON_NOTIFIED)
    {
      strcpy(ev.kind.welcome.action, g_action);
      put32(ev.kind.welcome.action_data.bytes, g_action_id);
      ev.kind.welcome.action_data.size = 4;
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
  assert_true(g_nupdates < FAKE_UPDATES);
  g_updates[g_nupdates++] = *in;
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
  ui_ok(req, pnut_ui_resume_reply);
}

static void ui_leave(FAR struct pnut_ui_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_ui_leave_request_t *in, FAR void *arg)
{
  /* As the system UI does (host.c): the stream ended, then Leave
   * answered
   */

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
  .resume  = ui_resume
};

/* The fake Time's alarms, as src/system/alarms.c: List by app and id, a
 * page of 12, after the app and id given (none: from the first); Set
 * replaces one of the same id; Cancel removes one
 */

static int held_find(uint32_t id)
{
  int i;

  for (i = 0; i < g_nheld; i++)
    {
      if (g_held[i].id == id)
        {
          return i;
        }
    }

  return -1;
}

static void alarms_hold(FAR const pnut_alarm_t *in)
{
  int i = held_find(in->id);

  if (i < 0)
    {
      assert_true(g_nheld < 32);  /* Time's 32 an app */
      i = g_nheld++;
    }

  g_held[i] = *in;
  strcpy(g_held[i].app, REMAPP_ID);       /* Time's name for the caller */
}

static void alarms_set_late(FAR struct pnut_loop_s *loop,
                            FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_alarms_reply_t out;

  alarms_hold(&g_set_alarm);
  memset(&out, 0, sizeof(out));
  pnut_alarms_set_reply(&g_alarms, &g_set_req, PNUT_STATUS_OK, &out);
}

static void alarms_set(FAR struct pnut_alarms_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_alarm_t *in, FAR void *arg)
{
  pnut_alarms_reply_t out;

  g_sets++;
  if (g_set_delay > 0)
    {
      g_set_req   = *req;         /* The app asks one at a time */
      g_set_alarm = *in;
      assert_int_equal(pnut_timer_start(g_loop, g_set_delay, 0,
                                        alarms_set_late, NULL, NULL), 0);
      return;
    }

  alarms_hold(in);
  memset(&out, 0, sizeof(out));
  pnut_alarms_set_reply(server, req, PNUT_STATUS_OK, &out);
}

static void alarms_cancel(FAR struct pnut_alarms_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_alarms_id_request_t *in,
                          FAR void *arg)
{
  pnut_alarms_reply_t out;
  int i = held_find(in->id);

  g_cancels++;
  assert_int_not_equal(in->id, 0);
  if (i < 0)
    {
      pnut_alarms_fail(server, req, PNUT_STATUS_NOTFOUND, 1, NULL);
      return;
    }

  memmove(&g_held[i], &g_held[i + 1], (g_nheld - i - 1) *
          sizeof(g_held[0]));
  g_nheld--;
  memset(&out, 0, sizeof(out));
  pnut_alarms_cancel_reply(server, req, PNUT_STATUS_OK, &out);
}

static int held_cmp(FAR const void *a, FAR const void *b)
{
  uint32_t x = ((FAR const pnut_alarm_t *)a)->id;
  uint32_t y = ((FAR const pnut_alarm_t *)b)->id;

  return x < y ? -1 : x > y;
}

static void alarms_list(FAR struct pnut_alarms_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_alarms_list_request_t *in,
                        FAR void *arg)
{
  static pnut_alarms_page_t out;
  int i;

  g_lists_asked++;
  qsort(g_held, g_nheld, sizeof(g_held[0]), held_cmp);
  memset(&out, 0, sizeof(out));
  for (i = 0; i < g_nheld; i++)
    {
      if (strcmp(g_held[i].app, in->after_app) < 0 ||
          (strcmp(g_held[i].app, in->after_app) == 0 &&
           g_held[i].id <= in->after_id))
        {
          continue;
        }

      if (out.alarms_count == 12)
        {
          out.more = true;
          break;
        }

      out.alarms[out.alarms_count++] = g_held[i];
    }

  pnut_alarms_list_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_alarms_handlers_s g_alarms_handlers =
{
  .set    = alarms_set,
  .cancel = alarms_cancel,
  .list   = alarms_list
};

/* The made-up reminders and lists, written before the app starts */

static uint64_t add(FAR struct remstore_s *s, FAR const char *title,
                    uint32_t list, uint32_t date, int minute,
                    uint32_t priority)
{
  pnut_reminder_t r;

  memset(&r, 0, sizeof(r));
  strcpy(r.title, title);
  r.list = list;
  r.due_date = date;
  r.has_due_time = minute >= 0;
  r.due_time = minute >= 0 ? minute : 0;
  r.priority = priority;
  assert_int_equal(remstore_save(s, &r), 0);
  return r.id;
}

/* Rem-Today's: ids 1 to 8 */

static void made_up(void)
{
  pnut_reminders_lists_t lists;
  struct remstore_s s;
  pnut_reminder_t r;
  uint32_t id;

  remlists_init(&lists);
  assert_int_equal(remlists_add(&lists, "Shopping", &id), 0);
  assert_int_equal(id, SHOPPING);
  assert_int_equal(remlists_add(&lists, "Work", &id), 0);
  assert_int_equal(remlists_add(&lists, "Home", &id), 0);
  assert_int_equal(remlists_save(&lists, g_lists), 0);

  assert_int_equal(remstore_init(&s, g_path), 0);
  assert_int_equal(remstore_load(&s), 0);
  add(&s, "Pay electricity bill", HOME, 20260921, -1, 1);
  add(&s, "Send Q3 figures to Ada", WORK, 20260922, 16 * 60, 0);
  add(&s, "Buy milk, bread", SHOPPING, 20260922, -1, 0);
  add(&s, "Water the plants", HOME, 20260922, -1, 0);
  r = *remstore_find(&s, 4);
  r.repeat = PNUT_REMINDER_REPEAT_DAILY;
  r.interval = 3;
  assert_int_equal(remstore_save(&s, &r), 0);
  add(&s, "Book train to Example", WORK, 20260923, 18 * 60, 0);
  add(&s, "Return library books", HOME, 20260921, -1, 0);
  assert_int_equal(remstore_done(&s, 6, SEP22 - 3600, 20260921), 0);
  add(&s, "Call the dentist", HOME, 20260922, -1, 0);
  assert_int_equal(remstore_done(&s, 7, NOW - 120, 20260922), 0);
  add(&s, "Renew car insurance", HOME, 0, -1, 9);
  remstore_free(&s);
}

/* Events the fake system UI sends */

static void input_on(uint32_t screen, int action, uint32_t row,
                     uint32_t option, int tag, bool on)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = screen;
  ev.kind.input.action = action;
  ev.kind.input.row = row;
  ev.kind.input.option = option;
  ev.kind.input.which_value = tag;
  ev.kind.input.value.on = on;
  push(&ev);
}

static void input(uint32_t screen, int action, uint32_t row,
                  uint32_t option)
{
  input_on(screen, action, row, option, 0, false);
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

static void page(uint32_t screen, uint32_t first)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_PAGE_TAG;
  ev.kind.page.screen = screen;
  ev.kind.page.first = first;
  push(&ev);
}

static void zone(void)
{
  pnut_time_change_t msg;

  memset(&msg, 0, sizeof(msg));
  strcpy(msg.zone, "Europe/Warsaw");
  strcpy(msg.rule, RULE);
  msg.seq = 1;
  assert_int_equal(pnut_time_change_publish(g_time, &msg), 0);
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
      g_step_stopped = true;
      pnut_loop_stop(loop, 0);
    }
}

static void run(FAR const struct step_s *steps, int nsteps)
{
  static const struct step_s first = {
    5, zone
  };

  struct pnut_loop_config_s config;
  int i;

  pnut_loop_defaults(&config);
  config.rundir = g_dir;
  config.timers = 64;
  if (g_finish > 0)
    {
      config.finish = g_finish;
    }

  g_step_stopped = false;
  assert_int_equal(pnut_loop_create(&config, &g_loop), 0);
  assert_int_equal(pnut_ui_serve(g_loop, REMAPP_UI, 0, &g_ui_handlers,
                                 NULL, &g_ui), 0);
  assert_int_equal(pnut_alarms_serve(g_loop, REMAPP_ALARMS, 0,
                                     &g_alarms_handlers, NULL, &g_alarms),
                   0);
  assert_int_equal(pnut_time_change_advertise(g_loop, &g_time), 0);

  remapp_init(g_app);
  g_app->path = g_path;
  g_app->lists_path = g_lists;
  g_app->now = fake_now;
  assert_int_equal(pnut_module_add(g_loop, &g_app->module), 0);
  assert_int_equal(pnut_timer_start(g_loop, first.at, 0, step_timer,
                                    (FAR void *)&first, NULL), 0);
  for (i = 0; i < nsteps; i++)
    {
      assert_int_equal(pnut_timer_start(g_loop, steps[i].at, 0,
                                        step_timer, (FAR void *)&steps[i],
                                        NULL), 0);
    }

  pnut_loop_run(g_loop);
  pnut_topic_unadvertise(g_time);
  pnut_ui_close(&g_ui);
  pnut_alarms_close(&g_alarms);
  pnut_loop_destroy(g_loop);
}

static int setup(void **state)
{
  strcpy(g_dir, "/tmp/pnut-remapp-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  snprintf(g_path, sizeof(g_path), "%s/reminders", g_dir);
  snprintf(g_lists, sizeof(g_lists), "%s/lists", g_dir);
  g_app = calloc(1, sizeof(*g_app));
  assert_non_null(g_app);
  g_now = NOW;
  g_streaming = false;
  g_reason = PNUT_UI_WELCOME_REASON_OPENED;
  memset(&g_token, 0, sizeof(g_token));
  g_action[0] = '\0';
  g_action_id = 0;
  g_shows = g_sheets = g_nupdates = g_nrows = g_leaves = 0;
  g_nheld = g_sets = g_cancels = g_lists_asked = 0;
  g_set_delay = 0;
  g_finish = 0;
  memset(&g_show, 0, sizeof(g_show));
  memset(&g_screen, 0, sizeof(g_screen));
  made_up();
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

/* The last Update of a kind, or NULL */

static FAR const pnut_ui_update_request_t *updated(int tag, uint32_t id)
{
  int i;

  for (i = g_nupdates - 1; i >= 0; i--)
    {
      if (g_updates[i].which_change == tag &&
          (id == 0 ||
           (tag == PNUT_UI_UPDATE_REQUEST_ROW_TAG &&
            g_updates[i].change.row.id == id) ||
           (tag == PNUT_UI_UPDATE_REQUEST_FORM_ROW_TAG &&
            g_updates[i].change.form_row.id == id)))
        {
          return &g_updates[i];
        }
    }

  return NULL;
}

/* The store as the app left it, read anew */

static void reread(FAR struct remstore_s *s)
{
  assert_int_equal(remstore_init(s, g_path), 0);
  assert_int_equal(remstore_load(s), 0);
}

/* Steps */

static void open_today(void)
{
  input(REMAPP_LISTS, PNUT_UI_INPUT_ACTION_ROW_OPENED, REMAPP_ROW_TODAY,
        0);
}

static void open_scheduled(void)
{
  input(REMAPP_LISTS, PNUT_UI_INPUT_ACTION_ROW_OPENED,
        REMAPP_ROW_SCHEDULED, 0);
}

static void back_view(void)
{
  input(REMAPP_VIEW, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

/****************************************************************************
 * Name: test_remapp_lists
 *
 * Description:
 *   Opened: the lists (R1), Today and Scheduled first with their counts
 *   and a line each, then Inbox and the lists made; its place, the lists;
 *   the due reminders to come handed to Time.
 ****************************************************************************/

static void test_remapp_lists(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, NULL },
  };

  FAR const pnut_ui_row_t *rows;

  run(steps, 1);
  assert_int_equal(g_screen.screen, REMAPP_LISTS);
  assert_string_equal(g_screen.title, "Reminders");
  assert_string_equal(g_screen.middle, "Open");
  assert_int_equal(g_screen.options_count, 4);
  assert_string_equal(g_screen.options[0].label, "New reminder");
  assert_string_equal(g_screen.options[0].letter, "n");
  assert_int_equal(g_screen.content.list.count, 6);
  rows = g_screen.content.list.rows;
  assert_int_equal(rows[0].id, REMAPP_ROW_TODAY);
  assert_string_equal(rows[0].title, "Today");
  assert_string_equal(rows[0].detail, "1 overdue");
  assert_string_equal(rows[0].value.text, "4");
  assert_string_equal(rows[0].lead, "calendar");
  assert_string_equal(rows[1].title, "Scheduled");
  assert_string_equal(rows[1].detail, "Next: Wed 23 Sep");
  assert_string_equal(rows[1].value.text, "1");
  assert_string_equal(rows[2].title, "Inbox");
  assert_string_equal(rows[2].value.text, "0");
  assert_string_equal(rows[3].title, "Shopping");
  assert_string_equal(rows[5].title, "Home");
  assert_string_equal(rows[5].detail, "1 overdue");
  assert_string_equal(rows[5].value.text, "3");
  assert_string_equal(rows[5].lead, "reminders");
  assert_int_equal(g_resume.token.size, 5);
  assert_int_equal(g_resume.token.bytes[0], 0);

  /* Time: today's 16:00, today's three at 09:00 are past, tomorrow's
   * 18:00; done ones and no due date none
   */

  assert_int_equal(g_nheld, 2);
  assert_int_equal(g_held[0].id, 2);
  assert_int_equal(g_held[0].kind, PNUT_ALARM_KIND_NOTIFY);
  assert_int_equal(g_held[0].date, 20260922);
  assert_int_equal(g_held[0].minute, 16 * 60);
  assert_string_equal(g_held[0].label, "Send Q3 figures to Ada");
  assert_string_equal(g_held[0].channel, "due");
  assert_true(g_held[0].on);
  assert_int_equal(g_held[1].id, 5);
}

/****************************************************************************
 * Name: test_remapp_today
 *
 * Description:
 *   Today (R2): overdue first, then by due time, a day's reminders with
 *   no time after its timed ones; each row a box, its due and list, "!!"
 *   for high priority; the repeat; Done today's last, opening Done.
 ****************************************************************************/

static void open_done_today(void)
{
  input(REMAPP_VIEW, PNUT_UI_INPUT_ACTION_ROW_OPENED,
        REMAPP_ROW_DONE_TODAY, 0);
}

static pnut_ui_show_request_t g_kept;

static void keep(void)
{
  g_kept = g_screen;
}

static void test_remapp_today(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_today },
    { 400, keep },
    { 500, open_done_today },
    { 600, NULL },
  };

  FAR const pnut_ui_row_t *rows = g_kept.content.list.rows;

  run(steps, 4);
  assert_int_equal(g_kept.screen, REMAPP_VIEW);
  assert_string_equal(g_kept.title, "Today");
  assert_string_equal(g_kept.middle, "Done");
  assert_int_equal(g_kept.content.list.count, 5);
  assert_string_equal(rows[0].title, "Pay electricity bill");
  assert_string_equal(rows[0].detail,
                      "Overdue \xc2\xb7 Mon 21 \xc2\xb7 Home");
  assert_string_equal(rows[0].value.text, "!!");
  assert_true(rows[0].acts);
  assert_true(rows[0].has_box);
  assert_false(rows[0].box);
  assert_string_equal(rows[1].title, "Send Q3 figures to Ada");
  assert_string_equal(rows[1].detail, "16:00 \xc2\xb7 Work");
  assert_int_equal(rows[1].which_value, 0);
  assert_string_equal(rows[2].detail, "Today \xc2\xb7 Shopping");
  assert_string_equal(rows[3].detail,
                      "Today \xc2\xb7 Home \xc2\xb7 every 3 days");
  assert_int_equal(rows[4].id, REMAPP_ROW_DONE_TODAY);
  assert_string_equal(rows[4].title, "Done today \xc2\xb7 1");
  assert_false(rows[4].acts);
  assert_int_equal(g_kept.views.views_count, 3);
  assert_int_equal(g_kept.views.view, REMAPP_VIEW_TODAY);

  /* Done (R7): newest first, Undo */

  assert_int_equal(g_screen.screen, REMAPP_DONE);
  assert_string_equal(g_screen.middle, "Undo");
  assert_int_equal(g_screen.content.list.count, 2);
  assert_string_equal(g_screen.content.list.rows[0].title,
                      "Call the dentist");
  assert_string_equal(g_screen.content.list.rows[0].detail,
                      "Today 14:05 \xc2\xb7 Home");
  assert_true(g_screen.content.list.rows[0].box);
  assert_string_equal(g_screen.content.list.rows[1].detail,
                      "Mon 21 \xc2\xb7 Home");
}

/****************************************************************************
 * Name: test_remapp_tick
 *
 * Description:
 *   Enter on a row (its box): done, kept, the row "Done just now", in its
 *   place on a page asked again; Done today's count; emptied, not done
 *   again.  Left and opened again, it is gone from Today.
 ****************************************************************************/

static void tick_bread(void)
{
  input_on(REMAPP_VIEW, PNUT_UI_INPUT_ACTION_MIDDLE, 3, 0,
           PNUT_UI_INPUT_ON_TAG, true);
}

static void untick_bread(void)
{
  input_on(REMAPP_VIEW, PNUT_UI_INPUT_ACTION_MIDDLE, 3, 0,
           PNUT_UI_INPUT_ON_TAG, false);
}

static void ask_page(void)
{
  page(REMAPP_VIEW, 0);
}

static bool g_done_then;
static char g_detail_then[64];
static char g_count_then[64];

static void keep_tick(void)
{
  FAR const pnut_ui_update_request_t *u;

  g_done_then = remstore_find(&g_app->store, 3)->completed != 0;
  u = updated(PNUT_UI_UPDATE_REQUEST_ROW_TAG, 3);
  assert_non_null(u);
  assert_true(u->change.row.box);
  strcpy(g_detail_then, u->change.row.detail);
  u = updated(PNUT_UI_UPDATE_REQUEST_ROW_TAG, REMAPP_ROW_DONE_TODAY);
  assert_non_null(u);
  strcpy(g_count_then, u->change.row.title);
}

static void test_remapp_tick(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_today },
    { 400, tick_bread },
    { 500, keep_tick },
    { 600, ask_page },
    { 700, keep },
    { 800, untick_bread },
    { 900, tick_bread },
    { 1000, back_view },
    { 1100, open_today },
    { 1200, NULL },
  };

  struct remstore_s s;

  run(steps, 10);
  assert_true(g_done_then);
  assert_string_equal(g_detail_then, "Done just now \xc2\xb7 Shopping");
  assert_string_equal(g_count_then, "Done today \xc2\xb7 2");
  assert_int_equal(g_rows.rows[2].id, 3);       /* In its place */
  assert_true(g_rows.rows[2].box);
  assert_string_equal(g_rows.rows[4].title, "Done today \xc2\xb7 2");

  /* Opened again: gone from Today, one more done today */

  assert_int_equal(g_screen.content.list.count, 4);
  assert_string_equal(g_screen.content.list.rows[2].title,
                      "Water the plants");
  assert_string_equal(g_screen.content.list.rows[3].title,
                      "Done today \xc2\xb7 2");
  reread(&s);
  assert_int_equal(remstore_find(&s, 3)->completed, NOW);
  remstore_free(&s);
}

/****************************************************************************
 * Name: test_remapp_tick_repeat
 *
 * Description:
 *   A repeating reminder ticked moves to its next due date (every 3 days:
 *   Fri 25 Sep), not done; emptied again, back to today's.
 ****************************************************************************/

static void tick_plants(void)
{
  input_on(REMAPP_VIEW, PNUT_UI_INPUT_ACTION_MIDDLE, 4, 0,
           PNUT_UI_INPUT_ON_TAG, true);
}

static void untick_plants(void)
{
  input_on(REMAPP_VIEW, PNUT_UI_INPUT_ACTION_MIDDLE, 4, 0,
           PNUT_UI_INPUT_ON_TAG, false);
}

static uint32_t g_moved_to;

static void keep_moved(void)
{
  g_moved_to = remstore_find(&g_app->store, 4)->due_date;
  assert_true(updated(PNUT_UI_UPDATE_REQUEST_ROW_TAG, 4)->change.row.box);
}

static void test_remapp_tick_repeat(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_today },
    { 400, tick_plants },
    { 500, keep_moved },
    { 600, untick_plants },
    { 700, NULL },
  };

  struct remstore_s s;

  run(steps, 5);
  assert_int_equal(g_moved_to, 20260925);
  assert_false(updated(PNUT_UI_UPDATE_REQUEST_ROW_TAG, 4)->change.row.box);
  reread(&s);
  assert_int_equal(remstore_find(&s, 4)->due_date, 20260922);
  assert_int_equal(remstore_find(&s, 4)->completed, 0);
  remstore_free(&s);
}

/****************************************************************************
 * Name: test_remapp_scheduled
 *
 * Description:
 *   Scheduled: due after today, the date in the detail, no Done today's
 *   row.  A list: its own reminders, no list in the detail, no views.
 ****************************************************************************/

static void open_home(void)
{
  input(REMAPP_LISTS, PNUT_UI_INPUT_ACTION_ROW_OPENED, HOME, 0);
}

static void test_remapp_scheduled(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_scheduled },
    { 400, keep },
    { 500, back_view },
    { 600, open_home },
    { 700, NULL },
  };

  run(steps, 5);
  assert_string_equal(g_kept.title, "Scheduled");
  assert_int_equal(g_kept.content.list.count, 1);
  assert_string_equal(g_kept.content.list.rows[0].detail,
                      "Wed 23 Sep \xc2\xb7 18:00 \xc2\xb7 Work");
  assert_int_equal(g_kept.views.view, REMAPP_VIEW_SCHEDULED);

  assert_string_equal(g_screen.title, "Home");
  assert_int_equal(g_screen.views.views_count, 0);
  assert_int_equal(g_screen.content.list.count, 4);
  assert_string_equal(g_screen.content.list.rows[0].detail,
                      "Overdue \xc2\xb7 Mon 21");
  assert_string_equal(g_screen.content.list.rows[2].title,
                      "Renew car insurance");
  assert_string_equal(g_screen.content.list.rows[2].detail, "");
  assert_string_equal(g_screen.content.list.rows[3].title,
                      "Done today \xc2\xb7 1");
  assert_int_equal(g_resume.token.bytes[0], REMAPP_LIST);
  assert_int_equal(g_resume.token.bytes[1], HOME);
}

/****************************************************************************
 * Name: test_remapp_done_undo
 *
 * Description:
 *   Done: Enter undoes (the box emptied, the reminder not done); Delete
 *   all done asks first, then the done ones go.
 ****************************************************************************/

static void undo_dentist(void)
{
  input_on(REMAPP_DONE, PNUT_UI_INPUT_ACTION_MIDDLE, 7, 0,
           PNUT_UI_INPUT_ON_TAG, false);
}

static void clear_done(void)
{
  input(REMAPP_DONE, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 6,
        REMAPP_OPT_CLEAR);
}

static pnut_ui_show_request_t g_asked;

static void keep_asked(void)
{
  g_asked = g_show;
}

static void confirm(void)
{
  input(REMAPP_SHEET, PNUT_UI_INPUT_ACTION_CONFIRMED, 0, 0);
}

static void test_remapp_done_undo(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_today },
    { 400, open_done_today },
    { 500, undo_dentist },
    { 600, clear_done },
    { 700, keep_asked },
    { 800, confirm },
    { 900, NULL },
  };

  struct remstore_s s;

  run(steps, 7);
  assert_false(updated(PNUT_UI_UPDATE_REQUEST_ROW_TAG, 7)->change.row.box);
  assert_true(g_asked.sheet);
  assert_string_equal(g_asked.content.confirm.question, "Delete all done?");
  assert_string_equal(g_asked.content.confirm.detail,
                      "1 done reminder is removed from this phone.");
  assert_string_equal(g_screen.title, "Done");
  assert_int_equal(g_screen.which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  reread(&s);
  assert_null(remstore_find(&s, 6));
  assert_non_null(remstore_find(&s, 7));
  assert_int_equal(remstore_find(&s, 7)->completed, 0);
  remstore_free(&s);
}

/****************************************************************************
 * Name: test_remapp_clear_list
 *
 * Description:
 *   A list's Done (its Done today's row): Delete all done counts and
 *   deletes that list's done reminders alone; another list's stay done.
 ****************************************************************************/

static void test_remapp_clear_list(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_home },
    { 400, open_done_today },
    { 500, keep },
    { 600, clear_done },
    { 700, keep_asked },
    { 800, confirm },
    { 900, NULL },
  };

  struct remstore_s s;

  /* Work's 16:00 done too: three done, two of them Home's */

  reread(&s);
  assert_int_equal(remstore_done(&s, 2, NOW - 60, 20260922), 0);
  remstore_free(&s);

  run(steps, 7);
  assert_int_equal(g_kept.screen, REMAPP_DONE);
  assert_int_equal(g_kept.content.list.count, 2);
  assert_string_equal(g_asked.content.confirm.question, "Delete all done?");
  assert_string_equal(g_asked.content.confirm.detail,
                      "2 done reminders are removed from this phone.");
  assert_int_equal(g_screen.screen, REMAPP_DONE);
  assert_int_equal(g_screen.which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  reread(&s);
  assert_null(remstore_find(&s, 6));
  assert_null(remstore_find(&s, 7));
  assert_non_null(remstore_find(&s, 2));
  assert_int_equal(remstore_find(&s, 2)->completed, NOW - 60);
  remstore_free(&s);
}

/****************************************************************************
 * Name: test_remapp_quick_add
 *
 * Description:
 *   New reminder (R5): the line read as it is committed, what was
 *   understood under it; Add: kept in the view's list, handed to Time,
 *   and the view shown again on it.
 ****************************************************************************/

static void new_reminder(void)
{
  input(REMAPP_VIEW, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 0,
        REMAPP_OPT_NEW);
}

static void type_line(void)
{
  text(REMAPP_ADD, REMAPP_ROW_LINE, "Call Mama tomorrow 18:00 !");
}

static pnut_ui_show_request_t g_form;

static void keep_form(void)
{
  g_form = g_screen;
}

static void add_it(void)
{
  input(REMAPP_ADD, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 0, REMAPP_OPT_ADD);
}

static void test_remapp_quick_add(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_home },
    { 400, new_reminder },
    { 500, keep_form },
    { 600, type_line },
    { 700, add_it },
    { 800, NULL },
  };

  FAR const pnut_ui_update_request_t *u;
  FAR const pnut_reminder_t *r;
  struct remstore_s s;

  run(steps, 6);
  assert_int_equal(g_form.screen, REMAPP_ADD);
  assert_string_equal(g_form.title, "New reminder");
  assert_string_equal(g_form.options[0].label, "Add");
  assert_int_equal(g_form.focus, REMAPP_ROW_LINE);
  assert_int_equal(g_form.content.form.rows[0].kind,
                   PNUT_UI_FORM_ROW_KIND_TEXT);
  assert_string_equal(g_form.content.form.rows[4].value.text,
                      "Home \xc2\xb7 change in Options");

  u = updated(PNUT_UI_UPDATE_REQUEST_FORM_ROW_TAG, REMAPP_ROW_TITLE);
  assert_string_equal(u->change.form_row.value.text, "Call Mama");
  u = updated(PNUT_UI_UPDATE_REQUEST_FORM_ROW_TAG, REMAPP_ROW_DUE);
  assert_string_equal(u->change.form_row.value.text,
                      "Wed 23 Sep \xc2\xb7 18:00");
  u = updated(PNUT_UI_UPDATE_REQUEST_FORM_ROW_TAG, REMAPP_ROW_PRIORITY);
  assert_string_equal(u->change.form_row.label,
                      "Priority \xc2\xb7 from \xe2\x80\x9c!\xe2\x80\x9d");
  assert_string_equal(u->change.form_row.value.text, "High");

  /* Added: Home's view again, focused on it; Time has it */

  assert_int_equal(g_screen.screen, REMAPP_VIEW);
  assert_string_equal(g_screen.title, "Home");
  assert_int_equal(g_screen.focus, 9);
  reread(&s);
  r = remstore_find(&s, 9);
  assert_non_null(r);
  assert_string_equal(r->title, "Call Mama");
  assert_int_equal(r->list, HOME);
  assert_int_equal(r->due_date, 20260923);
  assert_int_equal(r->due_time, 18 * 60);
  assert_int_equal(r->priority, REMSTORE_HIGH);
  remstore_free(&s);
  assert_true(held_find(9) >= 0);
}

/****************************************************************************
 * Name: test_remapp_edit
 *
 * Description:
 *   E on a row: its form (R3); Due opens the Date sheet, then the Choice
 *   of a time, then the Time sheet; the Due row said anew; Save keeps it,
 *   Time's alarm moved with it.
 ****************************************************************************/

static void open_bread(void)
{
  input(REMAPP_VIEW, PNUT_UI_INPUT_ACTION_ROW_OPENED, 3, 0);
}

static void open_due(void)
{
  input(REMAPP_EDIT, PNUT_UI_INPUT_ACTION_ROW_OPENED, REMAPP_ROW_DUE, 0);
}

static void choose_day(void)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = REMAPP_SHEET;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_DATE_CHOSEN;
  ev.kind.input.which_value = PNUT_UI_INPUT_DAY_TAG;
  ev.kind.input.value.day.year = 2026;
  ev.kind.input.value.day.month = 9;
  ev.kind.input.value.day.day = 24;
  push(&ev);
}

static pnut_ui_show_request_t g_kind;

static void keep_kind(void)
{
  g_kind = g_show;
}

static void choose_time(void)
{
  input(REMAPP_SHEET, PNUT_UI_INPUT_ACTION_CHOICE_MADE, REMAPP_KIND_TIME,
        0);
}

static void set_time(void)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = REMAPP_SHEET;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_TIME_SET;
  ev.kind.input.which_value = PNUT_UI_INPUT_MINUTES_TAG;
  ev.kind.input.value.minutes = 7 * 60 + 30;
  push(&ev);
}

static void save(void)
{
  input(REMAPP_EDIT, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 0,
        REMAPP_OPT_SAVE);
}

static void test_remapp_edit(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_today },
    { 400, open_bread },
    { 500, keep_form },
    { 600, open_due },
    { 700, choose_day },
    { 800, keep_kind },
    { 900, choose_time },
    { 1000, set_time },
    { 1100, save },
    { 1200, NULL },
  };

  FAR const pnut_ui_update_request_t *u;
  struct remstore_s s;
  int i;

  run(steps, 10);
  assert_int_equal(g_form.screen, REMAPP_EDIT);
  assert_string_equal(g_form.title, "Reminder");
  assert_string_equal(g_form.options[0].label, "Save");
  assert_int_equal(g_form.content.form.rows_count, 5);
  assert_string_equal(g_form.content.form.rows[0].value.text,
                      "Buy milk, bread");
  assert_string_equal(g_form.content.form.rows[1].value.text,
                      "Today \xc2\xb7 no time");
  assert_string_equal(g_form.content.form.rows[2].value.text, "Never");
  assert_string_equal(g_form.content.form.rows[3].value.text, "Normal");
  assert_string_equal(g_form.content.form.rows[4].value.text, "Shopping");

  assert_int_equal(g_kind.which_content, PNUT_UI_SHOW_REQUEST_CHOICE_TAG);
  assert_string_equal(g_kind.content.choice.items[0].title, "No time");
  assert_int_equal(g_kind.content.choice.chosen, REMAPP_KIND_NONE);
  u = updated(PNUT_UI_UPDATE_REQUEST_FORM_ROW_TAG, REMAPP_ROW_DUE);
  assert_string_equal(u->change.form_row.value.text,
                      "Thu 24 Sep \xc2\xb7 07:30");

  /* Saved: Today again; gone from it (Thursday's) */

  assert_int_equal(g_screen.screen, REMAPP_VIEW);
  for (i = 0; i < g_screen.content.list.rows_count; i++)
    {
      assert_int_not_equal(g_screen.content.list.rows[i].id, 3);
    }

  reread(&s);
  assert_int_equal(remstore_find(&s, 3)->due_date, 20260924);
  assert_int_equal(remstore_find(&s, 3)->due_time, 7 * 60 + 30);
  remstore_free(&s);
  i = held_find(3);
  assert_true(i >= 0);
  assert_int_equal(g_held[i].date, 20260924);
  assert_int_equal(g_held[i].minute, 7 * 60 + 30);
}

/****************************************************************************
 * Name: test_remapp_edit_snoozed
 *
 * Description:
 *   A snoozed reminder: its title changed, the snooze stays; its due
 *   changed, the snooze ends, and Time's alarm is the new due's.
 ****************************************************************************/

static void retitle_bread(void)
{
  text(REMAPP_EDIT, REMAPP_ROW_TITLE, "Buy oat milk, bread");
}

static void test_remapp_edit_snoozed(void **state)
{
  static const struct step_s retitled[] =
  {
    { 300, open_today },
    { 400, open_bread },
    { 500, retitle_bread },
    { 600, save },
    { 700, NULL },
  };

  static const struct step_s moved[] =
  {
    { 300, open_today },
    { 400, open_bread },
    { 600, open_due },
    { 700, choose_day },
    { 900, choose_time },
    { 1000, set_time },
    { 1100, save },
    { 1200, NULL },
  };

  struct remstore_s s;
  pnut_reminder_t r;
  int i;

  /* Buy milk, bread: snoozed to 14:17 */

  reread(&s);
  r = *remstore_find(&s, 3);
  r.snoozed = NOW + 600;
  assert_int_equal(remstore_save(&s, &r), 0);
  remstore_free(&s);

  run(retitled, 5);
  reread(&s);
  assert_string_equal(remstore_find(&s, 3)->title, "Buy oat milk, bread");
  assert_int_equal(remstore_find(&s, 3)->snoozed, NOW + 600);
  remstore_free(&s);
  i = held_find(3);
  assert_true(i >= 0);
  assert_int_equal(g_held[i].at, NOW + 600);

  run(moved, 8);
  reread(&s);
  assert_int_equal(remstore_find(&s, 3)->due_date, 20260924);
  assert_int_equal(remstore_find(&s, 3)->snoozed, 0);
  remstore_free(&s);
  i = held_find(3);
  assert_true(i >= 0);
  assert_int_equal(g_held[i].at, 0);
  assert_int_equal(g_held[i].date, 20260924);
  assert_int_equal(g_held[i].minute, 7 * 60 + 30);
}

/****************************************************************************
 * Name: test_remapp_tick_snoozed
 *
 * Description:
 *   A snoozed reminder ticked by mistake and emptied again: not done, its
 *   snooze back, and Time's alarm with it.
 ****************************************************************************/

static void test_remapp_tick_snoozed(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_today },
    { 400, tick_bread },
    { 500, untick_bread },
    { 600, NULL },
  };

  struct remstore_s s;
  pnut_reminder_t r;
  int i;

  reread(&s);
  r = *remstore_find(&s, 3);
  r.snoozed = NOW + 600;
  assert_int_equal(remstore_save(&s, &r), 0);
  remstore_free(&s);

  run(steps, 4);
  assert_false(updated(PNUT_UI_UPDATE_REQUEST_ROW_TAG, 3)->change.row.box);
  reread(&s);
  assert_int_equal(remstore_find(&s, 3)->completed, 0);
  assert_int_equal(remstore_find(&s, 3)->snoozed, NOW + 600);
  remstore_free(&s);
  i = held_find(3);
  assert_true(i >= 0);
  assert_int_equal(g_held[i].at, NOW + 600);
}

/****************************************************************************
 * Name: test_remapp_discard
 *
 * Description:
 *   Back from a changed form asks "Discard your changes?"; Discard goes
 *   back unchanged.  Back from an unchanged one goes straight back.
 ****************************************************************************/

static void retitle(void)
{
  text(REMAPP_EDIT, REMAPP_ROW_TITLE, "Buy oat milk");
}

static void back_form(void)
{
  input(REMAPP_EDIT, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static void test_remapp_discard(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_today },
    { 400, open_bread },
    { 500, retitle },
    { 600, back_form },
    { 700, keep_asked },
    { 800, confirm },
    { 900, NULL },
  };

  struct remstore_s s;

  run(steps, 7);
  assert_true(g_asked.sheet);
  assert_string_equal(g_asked.content.confirm.question,
                      "Discard your changes?");
  assert_string_equal(g_asked.content.confirm.confirm, "Discard");
  assert_int_equal(g_screen.screen, REMAPP_VIEW);
  reread(&s);
  assert_string_equal(remstore_find(&s, 3)->title, "Buy milk, bread");
  remstore_free(&s);
}

/* An alarm as the app would have set it, held by Time at index i */

static void held_as(int i, uint64_t id, FAR const char *title,
                    uint32_t date, int minute)
{
  pnut_reminder_t r;

  memset(&r, 0, sizeof(r));
  r.id = id;
  strcpy(r.title, title);
  r.due_date = date;
  r.has_due_time = minute >= 0;
  r.due_time = minute >= 0 ? minute : 0;
  remalert_alarm(&r, NOW, &g_held[i]);
  strcpy(g_held[i].app, REMAPP_ID);
}

/****************************************************************************
 * Name: test_remapp_sync
 *
 * Description:
 *   At start, what Time holds made what the reminders want: one no
 *   longer wanted cancelled, one changed set again, one as wanted left;
 *   of 40 due ones, the nearest 32, earliest first.
 ****************************************************************************/

static void test_remapp_sync(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, NULL },
  };

  struct remstore_s s;
  char title[16];
  int i;

  reread(&s);
  for (i = 0; i < 40; i++)
    {
      snprintf(title, sizeof(title), "Made up %d", i);
      add(&s, title, REMLISTS_INBOX, dates_add(20260923, 40 - i), 600, 0);
    }

  remstore_free(&s);

  /* Held: 5 as wanted, 2 changed, 1 gone (done 6) */

  memset(g_held, 0, sizeof(g_held));
  held_as(0, 5, "Book train to Example", 20260923, 18 * 60);
  held_as(1, 2, "Old title", 20260922, 16 * 60);
  held_as(2, 6, "Return library books", 20260930, -1);
  g_nheld = 3;

  run(steps, 1);
  assert_int_equal(g_nheld, 32);
  assert_int_equal(g_cancels, 1);
  assert_true(held_find(6) < 0);
  assert_string_equal(g_held[held_find(2)].label,
                      "Send Q3 figures to Ada");
  assert_true(held_find(5) >= 0);

  /* The nearest: 2 and 5, then the 30 made up soonest (ids 48 to 19) */

  assert_true(held_find(48) >= 0);
  assert_true(held_find(19) >= 0);
  assert_true(held_find(18) < 0);
  assert_int_equal(g_sets, 31);           /* 5 left as it was */
}

/****************************************************************************
 * Name: test_remapp_due_now
 *
 * Description:
 *   Opened for a due reminder's notification (action "alarm"): Due now
 *   (R6), the title, its list; the middle Done marks it done and the app
 *   leaves.
 ****************************************************************************/

static void due_done(void)
{
  input(REMAPP_DUE, PNUT_UI_INPUT_ACTION_ROW_OPENED, REMAPP_ITEM_TITLE, 0);
}

static void test_remapp_due_now(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, keep },
    { 400, due_done },
    { 500, NULL },
  };

  struct remstore_s s;

  g_reason = PNUT_UI_WELCOME_REASON_NOTIFIED;
  strcpy(g_action, "alarm");
  g_action_id = 2;
  g_now = SEP22 + 16 * 3600;
  run(steps, 3);
  assert_int_equal(g_kept.screen, REMAPP_DUE);
  assert_string_equal(g_kept.title, "Reminder");
  assert_string_equal(g_kept.middle, "Done");
  assert_int_equal(g_kept.focus, REMAPP_ITEM_TITLE);
  assert_string_equal(g_kept.content.detail.items[0].label,
                      "Due now \xc2\xb7 16:00");
  assert_string_equal(g_kept.content.detail.items[0].value.text,
                      "Send Q3 figures to Ada");
  assert_string_equal(g_kept.content.detail.items[1].value.text, "Work");
  assert_int_equal(g_kept.options_count, 4);
  assert_int_equal(g_leaves, 1);
  reread(&s);
  assert_int_not_equal(remstore_find(&s, 2)->completed, 0);
  remstore_free(&s);
}

/****************************************************************************
 * Name: test_remapp_snooze
 *
 * Description:
 *   Due now's Snooze 10 minutes: snoozed, Time's alarm set again at the
 *   instant; Snooze until tomorrow: 09:00 tomorrow in the zone.
 ****************************************************************************/

static void snooze_10(void)
{
  input(REMAPP_DUE, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, REMAPP_ITEM_TITLE,
        REMAPP_OPT_SNOOZE_10);
}

static void test_remapp_snooze(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, snooze_10 },
    { 500, NULL },
  };

  struct remstore_s s;
  int i;

  g_reason = PNUT_UI_WELCOME_REASON_NOTIFIED;
  strcpy(g_action, "alarm");
  g_action_id = 2;
  g_now = SEP22 + 16 * 3600 + 60;
  run(steps, 2);
  reread(&s);
  assert_int_equal(remstore_find(&s, 2)->snoozed, g_now + 600);
  assert_int_equal(remstore_find(&s, 2)->completed, 0);
  remstore_free(&s);
  i = held_find(2);
  assert_true(i >= 0);
  assert_int_equal(g_held[i].at, g_now + 600);
  assert_int_equal(g_held[i].date, 0);
  assert_int_equal(g_leaves, 1);
}

static void snooze_day(void)
{
  input(REMAPP_DUE, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, REMAPP_ITEM_TITLE,
        REMAPP_OPT_SNOOZE_DAY);
}

static void test_remapp_snooze_tomorrow(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, snooze_day },
    { 500, NULL },
  };

  struct remstore_s s;

  g_reason = PNUT_UI_WELCOME_REASON_NOTIFIED;
  strcpy(g_action, "alarm");
  g_action_id = 2;
  g_now = SEP22 + 16 * 3600 + 60;
  run(steps, 2);
  reread(&s);
  assert_int_equal(remstore_find(&s, 2)->snoozed, SEP22 + 86400 + 9 * 3600);
  remstore_free(&s);
}

/****************************************************************************
 * Name: test_remapp_snooze_leave
 *
 * Description:
 *   Snoozed from Due now, the app leaves at once, and the system UI ends
 *   its stream before it answers Leave; Time answers each Set late (once
 *   the start's are held): the app stays until Time holds the snoozed
 *   alarm, then stops of itself.
 ****************************************************************************/

static void time_late(void)
{
  g_set_delay = 100;
}

static void time_slow(void)
{
  g_set_delay = 2000;
}

static void test_remapp_snooze_leave(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, time_late },
    { 300, snooze_10 },
    { 1500, NULL },
  };

  int i;

  g_reason = PNUT_UI_WELCOME_REASON_NOTIFIED;
  strcpy(g_action, "alarm");
  g_action_id = 2;
  g_now = SEP22 + 16 * 3600 + 60;
  run(steps, 3);
  assert_int_equal(g_leaves, 1);
  assert_false(g_step_stopped);           /* It stopped of itself */
  i = held_find(2);
  assert_true(i >= 0);
  assert_int_equal(g_held[i].at, g_now + 600);
  assert_int_equal(g_held[i].date, 0);
}

/****************************************************************************
 * Name: test_remapp_leave_time_slow
 *
 * Description:
 *   Time slower than the loop's finish time: the app that left stops when
 *   that time is up, its snooze kept in its store; Time is handed the
 *   snoozed alarm at the next start.
 ****************************************************************************/

static void test_remapp_leave_time_slow(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, time_slow },
    { 300, snooze_10 },
    { 3000, NULL },
  };

  static const struct step_s again[] =
  {
    { 400, NULL },
  };

  struct remstore_s s;
  time_t snoozed;
  int i;

  g_reason = PNUT_UI_WELCOME_REASON_NOTIFIED;
  strcpy(g_action, "alarm");
  g_action_id = 2;
  g_now = SEP22 + 16 * 3600 + 60;
  snoozed = g_now + 600;
  g_finish = 200;
  run(steps, 3);
  assert_int_equal(g_leaves, 1);
  assert_false(g_step_stopped);           /* The finish time was up */
  assert_true(held_find(2) < 0);          /* Its 16:00 went: none yet */
  reread(&s);
  assert_int_equal(remstore_find(&s, 2)->snoozed, snoozed);
  remstore_free(&s);

  /* Opened again: the snooze handed to Time */

  g_reason = PNUT_UI_WELCOME_REASON_OPENED;
  g_set_delay = 0;
  g_finish = 0;
  run(again, 1);
  i = held_find(2);
  assert_true(i >= 0);
  assert_int_equal(g_held[i].at, snoozed);
}

/****************************************************************************
 * Name: test_remapp_notified_done
 *
 * Description:
 *   The notification's Done button (action "done"): the reminder marked
 *   done, Today shown without it.
 ****************************************************************************/

static void test_remapp_notified_done(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, NULL },
  };

  struct remstore_s s;
  int i;

  g_reason = PNUT_UI_WELCOME_REASON_NOTIFIED;
  strcpy(g_action, "done");
  g_action_id = 2;
  run(steps, 1);
  assert_int_equal(g_screen.screen, REMAPP_VIEW);
  assert_string_equal(g_screen.title, "Today");
  for (i = 0; i < g_screen.content.list.rows_count; i++)
    {
      assert_int_not_equal(g_screen.content.list.rows[i].id, 2);
    }

  reread(&s);
  assert_int_equal(remstore_find(&s, 2)->completed, NOW);
  remstore_free(&s);
  assert_true(held_find(2) < 0);
}

/****************************************************************************
 * Name: test_remapp_lists_change
 *
 * Description:
 *   New list (a one-row Form, Save in Options), a name taken said so;
 *   Delete list asks first, naming its reminders, then the list and its
 *   reminders go; Inbox stays.
 ****************************************************************************/

static void new_list(void)
{
  input(REMAPP_LISTS, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, REMAPP_ROW_TODAY,
        REMAPP_OPT_NEW_LIST);
}

static void name_taken(void)
{
  text(REMAPP_NAME, REMAPP_ROW_NAME, "Work");
}

static void save_name(void)
{
  input(REMAPP_NAME, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 0,
        REMAPP_OPT_SAVE);
}

static pnut_ui_show_request_t g_said;

static void keep_said(void)
{
  g_said = g_show;
}

static void name_new(void)
{
  text(REMAPP_NAME, REMAPP_ROW_NAME, "Garden");
}

static void delete_home(void)
{
  input(REMAPP_LISTS, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, HOME,
        REMAPP_OPT_DELETE_LIST);
}

static void delete_inbox(void)
{
  input(REMAPP_LISTS, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, REMLISTS_INBOX,
        REMAPP_OPT_DELETE_LIST);
}

static void test_remapp_lists_change(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, new_list },
    { 400, keep_form },
    { 500, name_taken },
    { 600, save_name },
    { 700, keep_said },
    { 800, name_new },
    { 900, save_name },
    { 1000, keep },
    { 1100, delete_home },
    { 1200, keep_asked },
    { 1300, confirm },
    { 1400, delete_inbox },
    { 1500, NULL },
  };

  pnut_reminders_lists_t lists;
  struct remstore_s s;

  run(steps, 13);
  assert_string_equal(g_form.title, "New list");
  assert_string_equal(g_form.content.form.rows[0].label, "Name");
  assert_string_equal(g_said.content.confirm.question, "Name taken");
  assert_string_equal(g_said.content.confirm.detail,
                      "A list named Work is already here.");
  assert_int_equal(g_kept.screen, REMAPP_LISTS);
  assert_int_equal(g_kept.content.list.count, 7);
  assert_string_equal(g_kept.content.list.rows[6].title, "Garden");
  assert_int_equal(g_kept.focus, 5);
  assert_string_equal(g_asked.content.confirm.question,
                      "Delete Home and its 5 reminders?");
  assert_string_equal(g_asked.content.confirm.confirm, "Delete");
  assert_string_equal(g_show.content.confirm.question, "Inbox stays");

  remlists_init(&lists);
  assert_int_equal(remlists_load(&lists, g_lists), 0);
  assert_null(remlists_find(&lists, HOME));
  assert_non_null(remlists_find(&lists, 5));
  reread(&s);
  assert_null(remstore_find(&s, 1));
  assert_null(remstore_find(&s, 8));
  assert_non_null(remstore_find(&s, 2));
  remstore_free(&s);
}

/****************************************************************************
 * Name: test_remapp_delete
 *
 * Description:
 *   A view's Delete reminder asks first, naming it; confirmed, it goes,
 *   and so does its alarm.
 ****************************************************************************/

static void delete_q3(void)
{
  input(REMAPP_VIEW, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 2,
        REMAPP_OPT_DELETE);
}

static void test_remapp_delete(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_today },
    { 400, delete_q3 },
    { 500, keep_asked },
    { 600, confirm },
    { 700, NULL },
  };

  struct remstore_s s;

  run(steps, 5);
  assert_string_equal(g_asked.content.confirm.question,
                      "Delete \xe2\x80\x9cSend Q3 figures to "
                      "Ada\xe2\x80\x9d?");
  assert_int_equal(g_screen.screen, REMAPP_VIEW);
  assert_int_equal(g_screen.content.list.count, 4);
  reread(&s);
  assert_null(remstore_find(&s, 2));
  remstore_free(&s);
  assert_true(held_find(2) < 0);
}

/****************************************************************************
 * Name: test_remapp_resumed
 *
 * Description:
 *   Stopped behind in a list and started again: that list.
 ****************************************************************************/

static void test_remapp_resumed(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, NULL },
  };

  g_reason = PNUT_UI_WELCOME_REASON_RESUMED;
  g_token.size = 5;
  g_token.bytes[0] = REMAPP_LIST;
  g_token.bytes[1] = SHOPPING;
  run(steps, 1);
  assert_int_equal(g_screen.screen, REMAPP_VIEW);
  assert_string_equal(g_screen.title, "Shopping");
}

/****************************************************************************
 * Name: test_remapp_empty
 *
 * Description:
 *   A list with nothing: Empty, "No reminders in Inbox", its middle New
 *   opening quick add into it.
 ****************************************************************************/

static void open_inbox(void)
{
  input(REMAPP_LISTS, PNUT_UI_INPUT_ACTION_ROW_OPENED, REMLISTS_INBOX, 0);
}

static void middle_new(void)
{
  input(REMAPP_VIEW, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
}

static void test_remapp_empty(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, open_inbox },
    { 400, keep },
    { 500, middle_new },
    { 600, NULL },
  };

  run(steps, 4);
  assert_int_equal(g_kept.which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  assert_string_equal(g_kept.content.empty.heading,
                      "No reminders in Inbox");
  assert_string_equal(g_kept.middle, "New");
  assert_int_equal(g_screen.screen, REMAPP_ADD);
  assert_string_equal(g_screen.content.form.rows[4].value.text,
                      "Inbox \xc2\xb7 change in Options");
}

/****************************************************************************
 * Name: test_remapp_sync_paged
 *
 * Description:
 *   Time holding 16 of the app's alarms, each as wanted: read over two
 *   pages (the second after the first's last app and id), nothing set
 *   or cancelled.
 ****************************************************************************/

static void test_remapp_sync_paged(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, NULL },
  };

  struct pnut_tz_s tz;
  struct remstore_s s;
  char title[16];
  int i;

  reread(&s);
  for (i = 0; i < 14; i++)
    {
      snprintf(title, sizeof(title), "Made up %d", i);
      add(&s, title, REMLISTS_INBOX, dates_add(20260923, i + 1), 600, 0);
    }

  /* As the app plans them: today's 16:00, tomorrow's, the 14 */

  assert_int_equal(pnut_tz_parse(RULE, &tz), 0);
  g_nheld = remalert_plan(&s, &tz, NOW, g_held, REMALERT_SLOTS);
  for (i = 0; i < g_nheld; i++)
    {
      strcpy(g_held[i].app, REMAPP_ID);
    }

  remstore_free(&s);
  assert_int_equal(g_nheld, 16);
  run(steps, 1);
  assert_int_equal(g_lists_asked, 2);
  assert_int_equal(g_sets, 0);
  assert_int_equal(g_cancels, 0);
  assert_int_equal(g_nheld, 16);
}

/****************************************************************************
 * Name: test_remapp_add_from_lists
 *
 * Description:
 *   Lists > Options > New reminder on Shopping: quick add into Shopping;
 *   added, the lists again, Shopping focused, its count one more.
 ****************************************************************************/

static void new_from_shopping(void)
{
  input(REMAPP_LISTS, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, SHOPPING,
        REMAPP_OPT_NEW);
}

static void type_eggs(void)
{
  text(REMAPP_ADD, REMAPP_ROW_LINE, "Eggs");
}

static void test_remapp_add_from_lists(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, new_from_shopping },
    { 400, type_eggs },
    { 500, add_it },
    { 600, NULL },
  };

  struct remstore_s s;

  run(steps, 4);
  assert_int_equal(g_screen.screen, REMAPP_LISTS);
  assert_int_equal(g_screen.focus, SHOPPING);
  assert_string_equal(g_screen.content.list.rows[3].value.text, "2");
  reread(&s);
  assert_int_equal(remstore_find(&s, 9)->list, SHOPPING);
  assert_int_equal(remstore_find(&s, 9)->due_date, 0);
  remstore_free(&s);
}

/****************************************************************************
 * Name: test_remapp_fresh
 *
 * Description:
 *   A phone with no folder for the app yet: the lists Inbox alone, and a
 *   new list kept, its folder made.
 ****************************************************************************/

static void name_garden(void)
{
  text(REMAPP_NAME, REMAPP_ROW_NAME, "Garden");
}

static void test_remapp_fresh(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, keep },
    { 400, new_list },
    { 500, name_garden },
    { 600, save_name },
    { 700, NULL },
  };

  pnut_reminders_lists_t lists;

  snprintf(g_path, sizeof(g_path), "%s/a/b/reminders", g_dir);
  snprintf(g_lists, sizeof(g_lists), "%s/a/b/lists", g_dir);
  run(steps, 5);
  assert_int_equal(g_kept.content.list.count, 3);
  assert_string_equal(g_kept.content.list.rows[2].title, "Inbox");
  assert_int_equal(g_screen.screen, REMAPP_LISTS);
  assert_int_equal(g_screen.content.list.count, 4);
  remlists_init(&lists);
  assert_int_equal(remlists_load(&lists, g_lists), 0);
  assert_int_equal(lists.lists_count, 2);
  assert_string_equal(lists.lists[1].name, "Garden");
}

/****************************************************************************
 * Name: test_remapp_lists_unread
 *
 * Description:
 *   The lists file there, but not read (a flash error; here a link to
 *   itself): "Couldn't read reminders", Back leaving; the lists not shown,
 *   so not written over by a list made.
 ****************************************************************************/

static void back_unread(void)
{
  input(REMAPP_UNREAD, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static void test_remapp_lists_unread(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, keep },
    { 400, new_list },
    { 500, name_garden },
    { 600, save_name },
    { 700, keep_form },
    { 800, back_unread },
    { 1500, NULL },
  };

  pnut_reminders_lists_t lists;
  struct stat st;

  assert_int_equal(unlink(g_lists), 0);
  assert_int_equal(symlink(g_lists, g_lists), 0);
  assert_true(remlists_load(&lists, g_lists) < 0);
  assert_int_not_equal(remlists_load(&lists, g_lists), -EINVAL);

  run(steps, 7);
  assert_int_equal(g_kept.screen, REMAPP_UNREAD);
  assert_string_equal(g_kept.title, "Reminders");
  assert_int_equal(g_kept.which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  assert_string_equal(g_kept.content.empty.heading,
                      "Couldn\xe2\x80\x99t read reminders");
  assert_true(g_kept.middle_off);
  assert_int_equal(g_kept.options_count, 0);
  assert_int_equal(g_kept.views.views_count, 0);
  assert_int_equal(g_form.screen, REMAPP_UNREAD);   /* Never the lists */
  assert_int_equal(g_leaves, 1);
  assert_false(g_step_stopped);
  assert_int_equal(lstat(g_lists, &st), 0);
  assert_true(S_ISLNK(st.st_mode));
  assert_int_equal(g_nheld, 0);                     /* Nothing handed */
}

/****************************************************************************
 * Name: test_remapp_store_unread
 *
 * Description:
 *   The reminders not read: Time's alarms for them left as they are, not
 *   cancelled as if there were none; a notification's Done does nothing
 *   but say so.
 ****************************************************************************/

static void test_remapp_store_unread(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, NULL },
  };

  struct remstore_s s;

  assert_int_equal(unlink(g_path), 0);
  assert_int_equal(symlink(g_path, g_path), 0);
  assert_int_equal(remstore_init(&s, g_path), 0);
  assert_true(remstore_load(&s) < 0);
  remstore_free(&s);

  memset(g_held, 0, sizeof(g_held));
  held_as(0, 2, "Send Q3 figures to Ada", 20260922, 16 * 60);
  held_as(1, 5, "Book train to Example", 20260923, 18 * 60);
  g_nheld = 2;

  g_reason = PNUT_UI_WELCOME_REASON_NOTIFIED;
  strcpy(g_action, "done");
  g_action_id = 2;
  run(steps, 1);
  assert_int_equal(g_screen.screen, REMAPP_UNREAD);
  assert_string_equal(g_screen.content.empty.heading,
                      "Couldn\xe2\x80\x99t read reminders");
  assert_int_equal(g_cancels, 0);
  assert_int_equal(g_sets, 0);
  assert_int_equal(g_nheld, 2);
  assert_true(held_find(2) >= 0);
  assert_true(held_find(5) >= 0);
}

/****************************************************************************
 * Name: test_remapp_lists_undecoded
 *
 * Description:
 *   A lists file that does not decode: Inbox alone, every reminder in it;
 *   a list made then takes an id none of them had, so that it does not
 *   take another list's reminders at the next start.
 ****************************************************************************/

static void test_remapp_lists_undecoded(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, keep },
    { 400, new_list },
    { 500, name_garden },
    { 600, save_name },
    { 700, NULL },
  };

  pnut_reminders_lists_t lists;
  int fd;

  fd = open(g_lists, O_WRONLY | O_TRUNC);
  assert_true(fd >= 0);
  assert_int_equal(write(fd, "\xff", 1), 1);
  close(fd);
  assert_int_equal(remlists_load(&lists, g_lists), -EINVAL);

  run(steps, 5);
  assert_int_equal(g_kept.screen, REMAPP_LISTS);
  assert_int_equal(g_kept.content.list.count, 3);
  assert_string_equal(g_kept.content.list.rows[2].title, "Inbox");
  assert_string_equal(g_kept.content.list.rows[2].value.text, "6");
  assert_int_equal(remlists_load(&lists, g_lists), 0);
  assert_int_equal(lists.lists_count, 2);
  assert_string_equal(lists.lists[1].name, "Garden");
  assert_int_equal(lists.lists[1].id, HOME + 1);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_remapp_lists, setup, teardown),
    cmocka_unit_test_setup_teardown(test_remapp_today, setup, teardown),
    cmocka_unit_test_setup_teardown(test_remapp_tick, setup, teardown),
    cmocka_unit_test_setup_teardown(test_remapp_tick_repeat, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_remapp_scheduled, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_remapp_done_undo, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_remapp_clear_list, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_remapp_quick_add, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_remapp_edit, setup, teardown),
    cmocka_unit_test_setup_teardown(test_remapp_edit_snoozed, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_remapp_tick_snoozed, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_remapp_discard, setup, teardown),
    cmocka_unit_test_setup_teardown(test_remapp_sync, setup, teardown),
    cmocka_unit_test_setup_teardown(test_remapp_due_now, setup, teardown),
    cmocka_unit_test_setup_teardown(test_remapp_snooze, setup, teardown),
    cmocka_unit_test_setup_teardown(test_remapp_snooze_tomorrow, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_remapp_snooze_leave, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_remapp_leave_time_slow, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_remapp_notified_done, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_remapp_lists_change, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_remapp_delete, setup, teardown),
    cmocka_unit_test_setup_teardown(test_remapp_resumed, setup, teardown),
    cmocka_unit_test_setup_teardown(test_remapp_empty, setup, teardown),
    cmocka_unit_test_setup_teardown(test_remapp_sync_paged, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_remapp_add_from_lists, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_remapp_fresh, setup, teardown),
    cmocka_unit_test_setup_teardown(test_remapp_lists_unread, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_remapp_store_unread, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_remapp_lists_undecoded, setup,
                                    teardown),
  };

  return cmocka_run_group_tests_name("remapp", tests, NULL, NULL);
}
