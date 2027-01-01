/****************************************************************************
 * pnut-os/tests/unit/fake_app.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A fake app and a fake Service states, on one loop with the ui module,
 * which draws into a frame in memory (RFC 0037).  The app is the test's
 * own task, so Who is asked about this process's pid.  For one test
 * program: its functions are static, its state global.  A test sets
 * g_who and g_named, writes a manifest, and runs steps at times.
 */

#ifndef __PNUT_OS_TESTS_UNIT_FAKE_APP_H
#define __PNUT_OS_TESTS_UNIT_FAKE_APP_H

/* Each test uses some of the helpers below */

#pragma GCC diagnostic ignored "-Wunused-function"

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include <pb_encode.h>

#include <pnut/loop.h>
#include <pnut/msg.h>
#include <pnut/timer.h>

#include "pnut/manifest.pb.h"
#include "pnut/services.pnut.h"
#include "pnut/services.topics.h"
#include "pnut/telephony.topics.h"
#include "pnut/time.topics.h"
#include "pnut/ui.pnut.h"

#include "pnut_internal.h"

#include "host.h"
#include "input.h"
#include "theme.h"
#include "ui.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FAKE_WIDTH    240
#define FAKE_HEIGHT   320
#define FAKE_STRIDE   (FAKE_WIDTH / 8)
#define FAKE_EVENTS   64
#define FAKE_NOTES    "org.example.notes"

/* The pids the services topic gives the tasks Service states starts: made
 * up, the n-th start's FAKE_PID + n (every fake app is this process)
 */

#define FAKE_PID      1000

/* The time the screens show: 2026-09-22 12:07:00 UTC, 14:07 by FAKE_RULE */

#define FAKE_NOW      1790078820
#define FAKE_RULE     "CET-1CEST,M3.5.0,M10.5.0/3"

/* Where the images go: tests/unit/Makefile names its build directory's
 * screens/
 */

#ifndef SCREENS_DIR
#  define SCREENS_DIR  "screens"
#endif

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct step_s
{
  uint32_t at;
  CODE void (*run)(void);
};

/* What Service states answers Who */

enum who_e
{
  WHO_NAMED,
  WHO_SHELL,
  WHO_NOTFOUND,
  WHO_SILENT
};

/* A fake app's connection, and what it saw */

struct app_s
{
  struct pnut_ui_client_s client;
  bool connecting;                /* Asked to connect, never up yet */
  bool connected;
  bool up;
  uint16_t stream;
  int opened;                     /* Open's status, or -1 before */
  uint32_t code;                  /* The last error's UiError code */
  int ended;                      /* The stream's end status, or -1 */
  pnut_ui_event_t events[FAKE_EVENTS];
  int nevents;
  int replies;
  int status;                     /* The last answer's */
};

/****************************************************************************
 * Public Data
 ****************************************************************************/

static uint8_t g_frame[FAKE_STRIDE * FAKE_HEIGHT];
static struct ui_s g_ui;
static struct input_s g_input;
static FAR struct pnut_loop_s *g_loop;
static struct pnut_services_server_s g_services;
static FAR struct pnut_publisher_s *g_time;
static FAR struct pnut_publisher_s *g_tel;
static FAR struct pnut_publisher_s *g_svc;
static uint32_t g_svc_seq;
static enum who_e g_who;
static char g_named[64];
static int g_whos;

/* Who's answer this many ms late (0: at once), as when the system
 * program is busy
 */

static uint32_t g_who_late;
static struct pnut_request_s g_who_req;
static pnut_services_who_reply_t g_who_out;

/* Service states' Start and Stop, as the system UI asked them: how many,
 * and the last name each
 */

static int g_starts;
static int g_stops;
static char g_started[64];
static char g_stopped[64];

/* The first Start fails after this many ms (0: it succeeds at once), as
 * Service states answers when NxInit does; the name every manifest gives
 */

static int g_start_fail_first;
static struct pnut_request_s g_start_req;
static FAR const char *g_manifest_name;

/* The permissions' file (perm.c), or NULL: kept for the run; how long a
 * question takes no input (0: UI_ARMED_MS)
 */

static FAR const char *g_perms;
static uint32_t g_question_armed;

/* The shake's Skip after so long without movement (0: UI_SHAKE_STILL_MS) */

static uint32_t g_still;

/* A NuttX that mixes no movement into its random numbers: no shake */

static bool g_no_shake;

/* The glass shows a draw after so long, full or not (0: the e-paper's) */

static uint32_t g_glass;

/* A Start answered OK this many ms late (0: at once), its task started at
 * once, as when NxInit is slow to answer
 */

static uint32_t g_start_late;

/* Service states gone for the rest of a run (fake_services_down()): its
 * server closed, so that the UI's calls to it fail
 */

static bool g_services_down;

/* What the services topic tells (Service states' changes, RFC 0006): a
 * task started is STARTING with its pid, unless g_start_quiet; one
 * stopped exits at once (STOPPED), unless g_stop_stays
 */

static bool g_start_quiet;
static bool g_stop_stays;

/* No services topic: none advertised, and its directory a plain file, so
 * that the UI's subscription fails; nothing is published
 */

static bool g_svc_none;

/* What Service states' Get answers: each service's state as the fake
 * last set it, told on the topic or not (a task stopped that stays is
 * STOPPING); none set, not found.  Get asked how many times; never
 * answered when g_get_silent.
 */

#define FAKE_SERVICES 8

struct fake_svc_s
{
  char name[64];
  int state;
  int32_t pid;
};

static struct fake_svc_s g_svc_states[FAKE_SERVICES];
static bool g_get_silent;
static int g_gets;

/* Get answered this many ms late (0: at once), with the state as it was
 * when asked
 */

#define FAKE_GETS     4

struct fake_get_s
{
  struct pnut_request_s req;
  pnut_service_state_t out;
};

static uint32_t g_get_late;
static struct fake_get_s g_get_waiting[FAKE_GETS];

/* A step due waits, and those after it with it, in order, while an
 * app's connection is asked for and not up yet, or while the loop has
 * work of its own ready (a descriptor to read, a timer due other than
 * the steps'): its client connects from the loop, after the steps already
 * due, and on a loaded computer those can be the next ones (its Open,
 * then sent unconnected); and a step sees what came before it handled, as
 * on an idle computer.  Checked each ms; a step held FAKE_HOLD ms runs.
 */

#define FAKE_STEPS    64
#define FAKE_HOLD     2000

static FAR const struct step_s *g_held[FAKE_STEPS];
static int g_nheld;
static uint64_t g_head_at;        /* When the first step held was */
static FAR struct pnut_timer_s *g_holding;

/* Whether the loop runs: a test that fails inside it leaves it running,
 * and its teardown ends the run
 */

static bool g_running;

/* The apps' timings the UI runs with; all 0: the defaults */

static struct ui_times_s g_times;
static char g_dir[] = "/tmp/pnut-app-XXXXXX";
static char g_apps[64];
static struct app_s g_app;
static struct app_s g_app2;
static time_t g_now = FAKE_NOW;

/* A test's own fakes, served on the loop before the UI starts and closed
 * after it ran; the Notifications service the UI reaches (NULL: none)
 */

static CODE void (*g_before)(FAR struct pnut_loop_s *loop);
static CODE void (*g_after)(void);
static FAR const char *g_notifications;

/* Time's alarms' service the UI reaches, the ringing screen's (NULL:
 * none)
 */

static FAR const char *g_alarms;

/* Telephony's service the UI reaches, whose call topic raises the call
 * screen (NULL: none)
 */

static FAR const char *g_call_service;

/* The folder of the built-in apps' own files, a folder in it for each app
 * by its id: their Boards' pictures (NULL: none)
 */

static FAR const char *g_files;

/* The font pack the UI starts in, its id written to the font's file, as
 * Settings › Font writes it (NULL: no file, Pnut Pixel)
 */

static FAR const char *g_pack;
static char g_pack_file[96];

/****************************************************************************
 * Inline Functions
 ****************************************************************************/

/* Updates sent to the screen, and the full ones among them; the rows
 * they covered since updates_mark() (g_upd_top > g_upd_bottom: none)
 */

static int g_updates;
static int g_fulls;
static int16_t g_upd_top = FAKE_HEIGHT;
static int16_t g_upd_bottom = -1;

static int fake_update(FAR void *arg, int16_t x, int16_t y, int16_t w,
                       int16_t h, bool full)
{
  g_updates++;
  g_fulls += full ? 1 : 0;
  g_upd_top    = y < g_upd_top ? y : g_upd_top;
  g_upd_bottom = y + h - 1 > g_upd_bottom ? y + h - 1 : g_upd_bottom;
  return 0;
}

static void updates_mark(void)
{
  g_upd_top    = FAKE_HEIGHT;
  g_upd_bottom = -1;
}

static const struct display_ops_s g_fake_ops =
{
  fake_update
};

static time_t fake_now(void)
{
  return g_now;
}

/* Service states' Who, as the test sets it */

static void fake_who_late(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_services_who_reply(&g_services, &g_who_req, PNUT_STATUS_OK,
                          &g_who_out);
}

static void fake_who(FAR struct pnut_services_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_services_who_request_t *in,
                     FAR void *arg)
{
  pnut_services_who_reply_t out;

  g_whos++;
  assert_int_equal(in->pid, getpid());
  memset(&out, 0, sizeof(out));
  switch (g_who)
    {
      case WHO_NAMED:
        strlcpy(out.name, g_named, sizeof(out.name));
        if (g_who_late > 0)
          {
            g_who_req = *req;
            g_who_out = out;
            assert_int_equal(pnut_timer_start(g_loop, g_who_late, 0,
                                              fake_who_late, NULL, NULL),
                             0);
            break;
          }

        pnut_services_who_reply(server, req, PNUT_STATUS_OK, &out);
        break;

      case WHO_SHELL:
        out.shell = true;
        pnut_services_who_reply(server, req, PNUT_STATUS_OK, &out);
        break;

      case WHO_NOTFOUND:
        pnut_services_fail(server, req, PNUT_STATUS_NOTFOUND,
                           PNUT_SERVICES_ERROR_CODE_UNKNOWN_SERVICE,
                           "no such task");
        break;

      default:
        break;                    /* Never answered */
    }
}

/* A service's state, as Get will answer it */

static void fake_state(FAR const char *name, int state, int32_t pid)
{
  FAR struct fake_svc_s *e = NULL;
  int i;

  for (i = 0; i < FAKE_SERVICES; i++)
    {
      if (strcmp(g_svc_states[i].name, name) == 0)
        {
          g_svc_states[i].state = state;
          g_svc_states[i].pid   = pid;
          return;
        }

      if (e == NULL && g_svc_states[i].name[0] == '\0')
        {
          e = &g_svc_states[i];
        }
    }

  assert_non_null(e);
  strlcpy(e->name, name, sizeof(e->name));
  e->state = state;
  e->pid   = pid;
}

/* A service Service states no longer knows: Get answers NOTFOUND */

static void fake_state_forget(FAR const char *name)
{
  int i;

  for (i = 0; i < FAKE_SERVICES; i++)
    {
      if (strcmp(g_svc_states[i].name, name) == 0)
        {
          memset(&g_svc_states[i], 0, sizeof(g_svc_states[i]));
        }
    }
}

/* A service's state as the fake last set it, or -1 for none */

static int fake_state_of(FAR const char *name)
{
  int i;

  for (i = 0; i < FAKE_SERVICES; i++)
    {
      if (g_svc_states[i].name[0] != '\0' &&
          strcmp(g_svc_states[i].name, name) == 0)
        {
          return g_svc_states[i].state;
        }
    }

  return -1;
}

/* A service's change on the services topic */

static void publish_service(FAR const char *name, int state, int32_t pid)
{
  pnut_service_change_t msg;

  fake_state(name, state, pid);
  if (g_svc_none)
    {
      return;
    }

  memset(&msg, 0, sizeof(msg));
  strlcpy(msg.name, name, sizeof(msg.name));
  msg.state = state;
  msg.pid   = pid;
  msg.seq   = ++g_svc_seq;
  assert_int_equal(pnut_service_change_publish(g_svc, &msg), 0);
}

/* An app's task exits: the topic tells it stopped */

static void task_exits(FAR const char *name)
{
  publish_service(name, PNUT_SERVICE_STATE_STATE_STOPPED, 0);
}

/* ... but the topic's message is lost: its number taken, so that the
 * next one shows a gap
 */

static void task_exits_missed(FAR const char *name)
{
  fake_state(name, PNUT_SERVICE_STATE_STATE_STOPPED, 0);
  g_svc_seq++;
}

/* Service states' Get */

static void fake_get_late(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct fake_get_s *g = arg;

  pnut_services_get_reply(&g_services, &g->req, PNUT_STATUS_OK, &g->out);
}

static void fake_get(FAR struct pnut_services_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_services_name_request_t *in,
                     FAR void *arg)
{
  pnut_service_state_t out;
  int i;

  g_gets++;
  if (g_get_silent)
    {
      return;                     /* Never answered */
    }

  for (i = 0; i < FAKE_SERVICES; i++)
    {
      if (g_svc_states[i].name[0] != '\0' &&
          strcmp(g_svc_states[i].name, in->name) == 0)
        {
          memset(&out, 0, sizeof(out));
          strlcpy(out.name, in->name, sizeof(out.name));
          out.state = g_svc_states[i].state;
          out.pid   = g_svc_states[i].pid;
          if (g_get_late > 0)
            {
              FAR struct fake_get_s *g = &g_get_waiting[g_gets % FAKE_GETS];

              g->req = *req;
              g->out = out;
              assert_int_equal(pnut_timer_start(g_loop, g_get_late, 0,
                                                fake_get_late, g, NULL),
                               0);
              return;
            }

          pnut_services_get_reply(server, req, PNUT_STATUS_OK, &out);
          return;
        }
    }

  pnut_services_fail(server, req, PNUT_STATUS_NOTFOUND,
                     PNUT_SERVICES_ERROR_CODE_UNKNOWN_SERVICE,
                     "no such service");
}

static void fake_start_fail(FAR struct pnut_loop_s *loop,
                            FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_services_fail(&g_services, &g_start_req, PNUT_STATUS_UNAVAILABLE,
                     PNUT_SERVICES_ERROR_CODE_UNKNOWN_SERVICE,
                     "late failure");
}

static void fake_start_ok(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_services_reply_t out;

  memset(&out, 0, sizeof(out));
  pnut_services_start_reply(&g_services, &g_start_req, PNUT_STATUS_OK,
                            &out);
}

static void fake_start(FAR struct pnut_services_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_services_name_request_t *in,
                       FAR void *arg)
{
  pnut_services_reply_t out;

  g_starts++;
  strlcpy(g_started, in->name, sizeof(g_started));
  if (g_start_fail_first > 0 && g_starts == 1)
    {
      g_start_req = *req;
      assert_int_equal(pnut_timer_start(g_loop, g_start_fail_first, 0,
                                        fake_start_fail, NULL, NULL), 0);
      return;
    }

  if (!g_start_quiet)
    {
      publish_service(in->name, PNUT_SERVICE_STATE_STATE_STARTING,
                      FAKE_PID + g_starts);
    }
  else
    {
      fake_state(in->name, PNUT_SERVICE_STATE_STATE_STARTING,
                 FAKE_PID + g_starts);
    }

  if (g_start_late > 0)
    {
      g_start_req = *req;
      assert_int_equal(pnut_timer_start(g_loop, g_start_late, 0,
                                        fake_start_ok, NULL, NULL), 0);
      return;
    }

  memset(&out, 0, sizeof(out));
  pnut_services_start_reply(server, req, PNUT_STATUS_OK, &out);
}

static void fake_stop(FAR struct pnut_services_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_services_name_request_t *in,
                      FAR void *arg)
{
  pnut_services_reply_t out;

  g_stops++;
  strlcpy(g_stopped, in->name, sizeof(g_stopped));
  memset(&out, 0, sizeof(out));
  pnut_services_stop_reply(server, req, PNUT_STATUS_OK, &out);
  if (!g_stop_stays)
    {
      task_exits(in->name);
    }
  else if (fake_state_of(in->name) != PNUT_SERVICE_STATE_STATE_STOPPED)
    {
      fake_state(in->name, PNUT_SERVICE_STATE_STATE_STOPPING, 0);
    }
}

static const struct pnut_services_handlers_s g_fake_services =
{
  .get   = fake_get,
  .start = fake_start,
  .stop  = fake_stop,
  .who   = fake_who
};

static void fake_services_down(void)
{
  pnut_services_close(&g_services);
  g_services_down = true;
}

/* A manifest in the apps' folder */

static void write_manifest(FAR const char *id, FAR const char *icon,
                           int ntemplates, FAR const int *templates)
{
  pnut_app_manifest_t m;
  uint8_t buf[256];
  pb_ostream_t out = pb_ostream_from_buffer(buf, sizeof(buf));
  char path[160];
  FILE *f;
  int i;

  memset(&m, 0, sizeof(m));
  strlcpy(m.icon, icon, sizeof(m.icon));
  strlcpy(m.name, g_manifest_name, sizeof(m.name));
  m.templates_count = ntemplates;
  for (i = 0; i < ntemplates; i++)
    {
      m.templates[i] = templates[i];
    }

  assert_true(pb_encode(&out, PNUT_APP_MANIFEST_FIELDS, &m));
  snprintf(path, sizeof(path), "%s/%s.manifest", g_apps, id);
  f = fopen(path, "wb");
  assert_non_null(f);
  assert_int_equal(fwrite(buf, 1, out.bytes_written, f),
                   out.bytes_written);
  fclose(f);
}

/* The fake app */

static void app_state_changed(FAR struct pnut_ui_client_s *client,
                              bool connected, FAR void *arg)
{
  FAR struct app_s *app = arg;

  app->connected = connected;
  if (connected)
    {
      app->connecting = false;
    }
}

static void app_opened(FAR struct pnut_ui_client_s *client, int status,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct app_s *app = arg;

  app->opened = status;
  app->code = err != NULL ? err->code : 0;
  app->up = status == PNUT_STATUS_OK;
}

static void app_item(FAR struct pnut_ui_client_s *client, int status,
                     FAR const pnut_ui_event_t *item, FAR void *arg)
{
  FAR struct app_s *app = arg;

  if (item == NULL)
    {
      app->ended = status;
      app->up = false;
      return;
    }

  assert_true(app->nevents < FAKE_EVENTS);
  app->events[app->nevents++] = *item;
}

static void app_done(FAR struct pnut_ui_client_s *client, int status,
                     FAR const pnut_ui_reply_t *out,
                     FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct app_s *app = arg;

  app->replies++;
  app->status = status;
  app->code = err != NULL ? err->code : 0;
}

/* An app connected, as its task would be once started: one Service
 * states names is started first, as Menu starts it
 */

static void app_connect_unstarted(FAR struct app_s *app)
{
  memset(app, 0, sizeof(*app));
  app->opened = -1;
  app->ended  = -1;
  app->connecting = true;
  assert_int_equal(pnut_ui_connect(g_loop, HOST_SERVICE, app_state_changed,
                                   app, &app->client), 0);
}

static void app_connect(FAR struct app_s *app)
{
  if (g_who == WHO_NAMED)
    {
      host_start(&g_ui.host, g_named);
    }

  app_connect_unstarted(app);
}

static void app_open(FAR struct app_s *app, FAR const char *id,
                     uint16_t credit)
{
  pnut_ui_open_request_t in;

  memset(&in, 0, sizeof(in));
  if (id != NULL)
    {
      strlcpy(in.app, id, sizeof(in.app));
    }

  in.level = 1;
  assert_int_equal(pnut_ui_open(&app->client, &in, credit, 3000,
                                app_opened, app_item, app, &app->stream),
                   0);
}

static void app_send_show(FAR struct app_s *app,
                          FAR const pnut_ui_show_request_t *in)
{
  assert_int_equal(pnut_ui_show(&app->client, in, 3000, app_done, app), 0);
}

static void app_send_update(FAR struct app_s *app,
                            FAR const pnut_ui_update_request_t *in)
{
  assert_int_equal(pnut_ui_update(&app->client, in, 3000, app_done, app),
                   0);
}

static void app_send_rows(FAR struct app_s *app,
                          FAR const pnut_ui_rows_request_t *in)
{
  assert_int_equal(pnut_ui_rows(&app->client, in, 3000, app_done, app), 0);
}

static void app_send_bubbles(FAR struct app_s *app,
                             FAR const pnut_ui_bubbles_request_t *in)
{
  assert_int_equal(pnut_ui_bubbles(&app->client, in, 3000, app_done, app),
                   0);
}

/* How many of the app's events are of a kind */

static int app_events_of(FAR const struct app_s *app, pb_size_t kind)
{
  int n = 0;
  int i;

  for (i = 0; i < app->nevents; i++)
    {
      n += app->events[i].which_kind == kind;
    }

  return n;
}

/* The last text event from the index from on, and how many: submitted or
 * live
 */

static int app_texts(FAR const struct app_s *app, int from, bool live,
                     FAR const pnut_ui_text_t **last)
{
  int n = 0;
  int i;

  *last = NULL;
  for (i = from; i < app->nevents; i++)
    {
      if (app->events[i].which_kind == PNUT_UI_EVENT_TEXT_TAG &&
          app->events[i].kind.text.live == live)
        {
          *last = &app->events[i].kind.text;
          n++;
        }
    }

  return n;
}

static void app_resume(FAR struct app_s *app, FAR const char *token)
{
  pnut_ui_resume_request_t in;

  memset(&in, 0, sizeof(in));
  assert_true(strlen(token) <= sizeof(in.token.bytes));
  in.token.size = strlen(token);
  memcpy(in.token.bytes, token, in.token.size);
  assert_int_equal(pnut_ui_resume(&app->client, &in, 3000, app_done, app),
                   0);
}

static void app_leave(FAR struct app_s *app)
{
  pnut_ui_leave_request_t in;

  memset(&in, 0, sizeof(in));
  assert_int_equal(pnut_ui_leave(&app->client, &in, 3000, app_done, app),
                   0);
}

/* The events the app saw since index from, of an input's action: how
 * many, and the last one's
 */

static int app_inputs(FAR const struct app_s *app, int from, int action,
                      FAR const pnut_ui_input_t **last)
{
  int n = 0;
  int i;

  *last = NULL;
  for (i = from; i < app->nevents; i++)
    {
      if (app->events[i].which_kind == PNUT_UI_EVENT_INPUT_TAG &&
          app->events[i].kind.input.action == action)
        {
          *last = &app->events[i].kind.input;
          n++;
        }
    }

  return n;
}

/* Keys and taps, as Input gives them */

static void key(uint32_t code, bool special)
{
  input_key(&g_input, code, special, true);
  input_key(&g_input, code, special, false);
}

/* A key from the developer shell's virtual keyboard (RFC 0027), marked as
 * Input marks those
 */

static void key_injected(uint32_t code, bool special)
{
  input_key_from(&g_input, code, special, true, true);
  input_key_from(&g_input, code, special, false, true);
}

static void tap(int16_t x, int16_t y)
{
  input_touch(&g_input, x, y, true);
  input_touch(&g_input, x, y, false);
}

/* The frame as a PBM picture (P4: a set bit black, the panel's white) */

static void save(FAR const char *name)
{
  char path[256];                 /* A long clone's path, and a long name */
  FILE *f;
  size_t i;

  display_draw_now(&g_ui.display);
  mkdir(SCREENS_DIR, 0755);
  snprintf(path, sizeof(path), "%s/%s.pbm", SCREENS_DIR, name);
  f = fopen(path, "wb");
  assert_non_null(f);
  fprintf(f, "P4\n%d %d\n", FAKE_WIDTH, FAKE_HEIGHT);
  for (i = 0; i < sizeof(g_frame); i++)
    {
      fputc((uint8_t)~g_frame[i], f);
    }

  fclose(f);
}

static void step_timer(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg);
static void steps_release(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg);

/* Whether the steps due wait: an app's connection asked for and not up
 * yet, or the loop's own work ready
 */

static bool steps_wait(void)
{
  FAR struct pnut_timer_s *t;
  FAR struct pnut_watch_s *w;
  struct epoll_event ev[2];
  uint64_t now = pnut_now();
  int n;
  int i;

  if (g_app.connecting || g_app2.connecting)
    {
      return true;
    }

  for (t = g_loop->armed; t != NULL && t->deadline <= now; t = t->next)
    {
      if (t->handler != step_timer && t->handler != steps_release)
        {
          return true;
        }
    }

  /* Its own timer's descriptor aside: a timer started in a handler sets
   * it again
   */

  n = epoll_wait(g_loop->epfd, ev, 2, 0);
  for (i = 0; i < n; i++)
    {
      w = ev[i].data.ptr;
      if (w->fd >= 0 && !w->dead && w->fd != g_loop->timerfd)
        {
          return true;
        }
    }

  return false;
}

static void step_do(FAR const struct step_s *step)
{
  if (step->run != NULL)
    {
      step->run();
    }
  else
    {
      pnut_loop_stop(g_loop, 0);
    }
}

/* The steps held, run in order once they may; one that asks for a
 * connection, or makes work, holds those after it
 */

static void steps_release(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR const struct step_s *step;
  bool late;

  while (g_nheld > 0)
    {
      late = pnut_now() - g_head_at >= FAKE_HOLD;
      if (!late && steps_wait())
        {
          return;
        }

      step = g_held[0];
      g_nheld--;
      memmove(&g_held[0], &g_held[1], g_nheld * sizeof(g_held[0]));
      g_head_at = pnut_now();
      if (late)
        {
          printf("fake: the step at %" PRIu32 " held %d ms, run\n",
                 step->at, FAKE_HOLD);
        }

      step_do(step);
    }

  pnut_timer_cancel(loop, g_holding);
  g_holding = NULL;
}

static void step_timer(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  if (g_nheld == 0 && !steps_wait())
    {
      step_do(arg);
      return;
    }

  assert_true(g_nheld < FAKE_STEPS);
  if (g_nheld == 0)
    {
      g_head_at = pnut_now();
      assert_int_equal(pnut_timer_start(loop, 1, 1, steps_release, NULL,
                                        &g_holding), 0);
    }

  g_held[g_nheld++] = arg;
}

/* Warsaw's time, for the header */

static void publish_time(void)
{
  pnut_time_change_t time;

  memset(&time, 0, sizeof(time));
  strcpy(time.zone, "Europe/Warsaw");
  strcpy(time.rule, FAKE_RULE);
  assert_int_equal(pnut_time_change_publish(g_time, &time), 0);
}

/* The modem on, and the SIM in a state (a PIN wanted raises the SIM PIN
 * screen)
 */

static void publish_sim(int sim)
{
  pnut_telephony_info_t tel;

  memset(&tel, 0, sizeof(tel));
  tel.modem = PNUT_TELEPHONY_INFO_MODEM_ON;
  tel.sim   = sim;
  tel.tries = 3;
  assert_int_equal(pnut_telephony_info_publish(g_tel, &tel), 0);
}

/* The end of a run: the apps' connections, Service states' fake and the
 * topics closed, the loop gone.  A run left from inside the loop, as
 * cmocka leaves it when a test fails, stops its modules here, as the loop
 * would have: else the next test's UI could not start (its LVGL glue
 * takes one loop at a time).
 */

static void run_end(void)
{
  if (g_loop == NULL)
    {
      return;
    }

  if (g_running)
    {
      g_running = false;
      pnut_module_stopall(g_loop);
    }

  pnut_ui_disconnect(&g_app.client);
  pnut_ui_disconnect(&g_app2.client);
  if (g_after != NULL)
    {
      g_after();
    }

  if (!g_services_down)
    {
      pnut_services_close(&g_services);
    }

  pnut_topic_unadvertise(g_time);
  pnut_topic_unadvertise(g_tel);
  pnut_topic_unadvertise(g_svc);
  pnut_loop_destroy(g_loop);
  g_loop = NULL;
}

/* Run the steps with the ui module, Service states' fake and the apps'
 * folder, Who answering as set
 */

static void run(FAR const struct step_s *steps, int nsteps)
{
  struct pnut_loop_config_s lconfig;
  struct display_config_s screen;
  struct input_config_s iconfig;
  struct ui_config_s uconfig;
  char path[128];
  FILE *f;
  int ret;
  int i;

  memset(g_svc_states, 0, sizeof(g_svc_states));
  g_services_down = false;
  g_app.connecting = false;
  g_app2.connecting = false;
  g_nheld = 0;
  g_holding = NULL;
  pnut_loop_defaults(&lconfig);
  lconfig.rundir = g_dir;
  lconfig.timers = 64;            /* Each step is one, beside the UI's */
  lconfig.fds    = 32;            /* The UI's (main.c), the fakes' */
  assert_int_equal(pnut_loop_create(&lconfig, &g_loop), 0);
  assert_int_equal(pnut_time_change_advertise(g_loop, &g_time), 0);
  assert_int_equal(pnut_telephony_info_advertise(g_loop, &g_tel), 0);
  if (g_svc_none)
    {
      snprintf(path, sizeof(path), "%s/topic.%s", g_dir,
               g_pnut_service_change_topic.name);
      f = fopen(path, "w");
      assert_non_null(f);
      fclose(f);
      g_svc = NULL;
    }
  else
    {
      assert_int_equal(pnut_service_change_advertise(g_loop, &g_svc), 0);
    }

  publish_time();
  assert_int_equal(pnut_services_serve(g_loop, "services", 0,
                                       &g_fake_services, NULL,
                                       &g_services), 0);
  if (g_before != NULL)
    {
      g_before(g_loop);
    }

  memset(g_frame, 0xff, sizeof(g_frame));
  memset(&screen, 0, sizeof(screen));
  screen.frame  = g_frame;
  screen.stride = FAKE_STRIDE;
  screen.width  = FAKE_WIDTH;
  screen.height = FAKE_HEIGHT;
  screen.ops    = &g_fake_ops;

  memset(&iconfig, 0, sizeof(iconfig));
  iconfig.display = &g_ui.display;
  input_init(&g_input, &iconfig);

  memset(&uconfig, 0, sizeof(uconfig));
  uconfig.screen   = &screen;
  uconfig.input    = &g_input;
  uconfig.now      = fake_now;
  uconfig.apps     = g_apps;
  uconfig.services = "services";
  uconfig.files    = g_files;
  uconfig.times    = g_times;
  uconfig.notifications = g_notifications;
  uconfig.alarms   = g_alarms;
  uconfig.calls    = g_call_service;
  uconfig.perms    = g_perms;
  uconfig.armed    = g_question_armed;
  uconfig.still    = g_still;
  uconfig.shake    = !g_no_shake;
  uconfig.glass    = g_glass;
  uconfig.glass_full = g_glass;
  if (g_pack != NULL)
    {
      snprintf(g_pack_file, sizeof(g_pack_file), "%s/font", g_dir);
      assert_int_equal(theme_pack_save(g_pack_file, g_pack), 0);
      uconfig.font = g_pack_file;
    }

  ui_init(&g_ui, &uconfig);
  assert_int_equal(pnut_module_add(g_loop, &g_ui.module), 0);
  assert_int_equal(pnut_module_add(g_loop, &g_input.module), 0);

  for (i = 0; i < nsteps; i++)
    {
      assert_int_equal(pnut_timer_start(g_loop, steps[i].at, 0,
                                        step_timer, (FAR void *)&steps[i],
                                        NULL), 0);
    }

  g_running = true;
  ret = pnut_loop_run(g_loop);
  g_running = false;
  assert_int_equal(ret, 0);
  run_end();
}

static int fake_setup(void **state)
{
  strcpy(g_dir, "/tmp/pnut-app-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  snprintf(g_apps, sizeof(g_apps), "%s/apps", g_dir);
  assert_int_equal(mkdir(g_apps, 0755), 0);
  g_who = WHO_NAMED;
  strcpy(g_named, FAKE_NOTES);
  g_whos = 0;
  g_who_late = 0;
  g_starts = 0;
  g_stops = 0;
  g_started[0] = '\0';
  g_stopped[0] = '\0';
  memset(&g_times, 0, sizeof(g_times));
  g_start_fail_first = 0;
  g_start_late = 0;
  g_start_quiet = false;
  g_stop_stays = false;
  g_svc_none = false;
  g_get_silent = false;
  g_get_late = 0;
  g_gets = 0;
  g_svc_seq = 0;
  g_updates = 0;
  g_fulls = 0;
  g_manifest_name = "Notes";
  memset(&g_app, 0, sizeof(g_app));
  memset(&g_app2, 0, sizeof(g_app2));
  g_before = NULL;
  g_after = NULL;
  g_notifications = NULL;
  g_alarms = NULL;
  g_call_service = NULL;
  g_files = NULL;
  g_pack = NULL;
  g_perms = NULL;
  g_question_armed = 0;
  g_still = 0;
  g_no_shake = false;
  g_glass = 0;
  return 0;
}

static int fake_teardown(void **state)
{
  char cmd[64];

  run_end();                      /* A test failed inside the loop */
  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
  assert_int_equal(system(cmd), 0);
  return 0;
}

#endif /* __PNUT_OS_TESTS_UNIT_FAKE_APP_H */
