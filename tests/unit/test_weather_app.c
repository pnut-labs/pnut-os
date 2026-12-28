/****************************************************************************
 * pnut-os/tests/unit/test_weather_app.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Weather app (weatherapp.c; RFC 0037, the note of 2026-12-18) on a
 * real loop, against a fake system UI that keeps the glass as the app's
 * Shows and Updates make it, the focus on it with it; a fake Location; the
 * network and time topics; and a server of the test's own on 127.0.0.1 in
 * the service's place, so that nothing leaves the computer.  What is asked
 * of whom, when, and what is not; how it goes on when any of it fails or
 * is refused.  Every place, position and forecast is made up
 * (weather_fixture.h).
 *
 * The fake system UI is of catalogue level 5 in most tests, which read Now
 * and Next 24 hours as text; the ones after test_other_zone() have the
 * headline, the chart and the header's tag of level 6.
 *
 * A test is written as it goes, one thing after the other: its body runs
 * beside the loop on a stack of its own (AWAIT), and nothing of it runs
 * while the loop does.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/msg.h>
#include <pnut/timer.h>
#include <pnut/worker.h>

#include "applist.h"
#include "dates.h"
#include "fake_server.h"
#include "pnut_internal.h"
#include "weather_fixture.h"
#include "weather_rules.h"
#include "weather_store.h"
#include "weatherapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define PUBLIC_ADDR  0xcb007107   /* 203.0.113.7, TEST-NET-3 */
#define RULE         "CET-1CEST,M3.5.0,M10.5.0/3"

#define NOW          WEATHERAPP_NOW
#define HOURS        WEATHERAPP_HOURS
#define DAYS         WEATHERAPP_DAYS
#define DAY          WEATHERAPP_DAY
#define PLACES       WEATHERAPP_PLACES
#define ADD          WEATHERAPP_ADD
#define FOUND        WEATHERAPP_FOUND
#define SETTINGS     WEATHERAPP_SETTINGS
#define ABOUT        WEATHERAPP_ABOUT

#define ASK          PNUT_UI_ANSWER_UI_ANSWER_ASK
#define ALLOWED      PNUT_UI_ANSWER_UI_ANSWER_ALLOWED
#define DENIED       PNUT_UI_ANSWER_UI_ANSWER_DENIED

#define DOT          " \xc2\xb7 "
#define DEG          "\xc2\xb0"
#define DASH         "\xe2\x80\x93"
#define UPDATING     "updating\xe2\x80\xa6"

/* What the app says goes without, and where to allow it */

#define NO_INTERNET  "Weather can\xe2\x80\x99t use the internet"
#define NO_POSITION  "Weather can\xe2\x80\x99t use your location"
#define ALLOW_IT     "Allow it in Settings: Notifications, then Weather."
#define ALLOW_NET    "Allow the internet in Settings"
#define ALLOW_LOC    "Allow location in Settings"
#define ALLOW_PAGE   "Notifications, then Weather"

/* Here, in the open ocean: a point of Location's rough grid, and another
 * far from it
 */

#define HERE_LAT     (-120500000)
#define HERE_LON     (-1110000000)
#define FAR_LAT      (-110500000)

#define STACK        (512 * 1024)

/* Wait for something to come true, the loop running meanwhile */

#define AWAIT(expr) \
  do \
    { \
      uint64_t end_ = ms_now() + 8000; \
      while (!(expr)) \
        { \
          if (ms_now() > end_) \
            { \
              fail_msg("line %d: never came: %s", __LINE__, #expr); \
            } \
          pause_test(); \
        } \
    } \
  while (0)

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* What the fake Location answers */

enum where_e
{
  WHERE_OK = 0,
  WHERE_SILENT,                   /* No answer: it looks for one */
  WHERE_NO_RECEIVER,
  WHERE_NO_POSITION,
  WHERE_BUSY
};

/* A way it fails, and what the screen says of it */

struct fails_s
{
  enum where_e where;
  FAR const char *says;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static FAR struct pnut_loop_s *g_loop;
static FAR struct weatherapp_s *g_app;
static int64_t g_now;
static char g_top[32];
static char g_dir[64];

/* The test's body, beside the loop */

static ucontext_t g_loop_ctx;
static ucontext_t g_test_ctx;
static CODE void (*g_body)(void);
static bool g_over;
static bool g_running;
static FAR char *g_stack;

/* The fake system UI: Welcome's words; the glass (its screen, the sheet
 * over it, the row or item focused; the chart's window, and whether the
 * owner moved it); how many Shows and Updates made it;
 * the permissions, the one whose sheet is up, and those whose sheet the
 * owner closed with Back since they last opened the app; when it was last
 * asked anything
 */

static struct pnut_ui_server_s g_ui;
static struct pnut_stream_s g_stream;
static bool g_streaming;
static uint32_t g_level;
static int g_reason;
static uint32_t g_icon_set;
static uint32_t g_ui_level;
static FAR const char *g_decimal;
static pnut_ui_welcome_token_t g_token;
static pnut_ui_show_request_t g_glass;
static pnut_ui_show_request_t g_sheet;
static uint32_t g_focus;
static uint32_t g_window;
static bool g_moved;
static int g_shows;
static int g_updates;
static int g_sheets;
static int g_updating;            /* Times it said Updating... */
static int g_refuse;              /* So many next Shows, Updates or Asks */
static int g_answers[APPPERM_KINDS + 1];
static int g_asks[APPPERM_KINDS + 1];
static int g_asking;
static bool g_away[APPPERM_KINDS + 1];
static uint32_t g_ask_screen;     /* The screen it was asked over */
static int g_leaves;
static uint64_t g_last_ms;

/* The fake Location */

static struct pnut_location_server_s g_location;
static bool g_no_location;
static enum where_e g_where;
static int32_t g_lat;
static int g_locates;
static pnut_location_current_request_t g_located;
static struct pnut_request_s g_location_req;

/* The topics */

static FAR struct pnut_publisher_s *g_net_pub;
static FAR struct pnut_publisher_s *g_time_pub;
static int g_link;
static int g_source;

/* The service: its port, 0 for no way to it; the connections made; a
 * name's lookup held until the pipe is written
 */

static FAR struct fake_server_s *g_server;
static uint16_t g_port;
static int g_connects;
static int g_hold[2];
static bool g_holding;
static int g_held;
static struct addrinfo g_ai;
static struct sockaddr_in g_sa;
static int g_submit_fails;        /* So many next jobs refused */
static bool g_block;              /* The worker held before the next job */
static bool g_unkept;             /* The run's last write is to fail */
static int g_ask_fails;           /* So many next Asks not even sent */

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

int __real_connect(int fd, FAR const struct sockaddr *addr, socklen_t len);
int __wrap_connect(int fd, FAR const struct sockaddr *addr, socklen_t len);
int __wrap_getaddrinfo(FAR const char *host, FAR const char *service,
                       FAR const struct addrinfo *hints,
                       FAR struct addrinfo **res);
void __wrap_freeaddrinfo(FAR struct addrinfo *res);
int __real_pnut_job_submit_drop(FAR struct pnut_loop_s *loop,
                                pnut_job_run_t run, pnut_job_done_t done,
                                pnut_job_drop_t drop, FAR void *arg);
int __wrap_pnut_job_submit_drop(FAR struct pnut_loop_s *loop,
                                pnut_job_run_t run, pnut_job_done_t done,
                                pnut_job_drop_t drop, FAR void *arg);
int __real_pnut_ui_ask(FAR struct pnut_ui_client_s *client,
                       FAR const pnut_ui_ask_request_t *in,
                       uint32_t timeout_ms, pnut_ui_ask_done_t done,
                       FAR void *arg);
int __wrap_pnut_ui_ask(FAR struct pnut_ui_client_s *client,
                       FAR const pnut_ui_ask_request_t *in,
                       uint32_t timeout_ms, pnut_ui_ask_done_t done,
                       FAR void *arg);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint64_t ms_now(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void pause_test(void)
{
  assert_int_equal(swapcontext(&g_test_ctx, &g_loop_ctx), 0);
}

/* The service's names are at PUBLIC_ADDR, which is the server's */

int __wrap_getaddrinfo(FAR const char *host, FAR const char *service,
                       FAR const struct addrinfo *hints,
                       FAR struct addrinfo **res)
{
  struct pollfd pfd;

  if (__atomic_load_n(&g_holding, __ATOMIC_SEQ_CST))
    {
      __atomic_add_fetch(&g_held, 1, __ATOMIC_SEQ_CST);
      pfd.fd = g_hold[0];
      pfd.events = POLLIN;
      poll(&pfd, 1, 8000);
    }

  memset(&g_ai, 0, sizeof(g_ai));
  memset(&g_sa, 0, sizeof(g_sa));
  g_sa.sin_family = AF_INET;
  g_sa.sin_port = htons(atoi(service));
  g_sa.sin_addr.s_addr = htonl(PUBLIC_ADDR);
  g_ai.ai_family = AF_INET;
  g_ai.ai_socktype = SOCK_STREAM;
  g_ai.ai_addr = (FAR struct sockaddr *)&g_sa;
  g_ai.ai_addrlen = sizeof(g_sa);
  *res = &g_ai;
  return 0;
}

void __wrap_freeaddrinfo(FAR struct addrinfo *res)
{
}

int __wrap_connect(int fd, FAR const struct sockaddr *addr, socklen_t len)
{
  struct sockaddr_in in;

  if (addr->sa_family != AF_INET)
    {
      return __real_connect(fd, addr, len);   /* A service's socket */
    }

  memcpy(&in, addr, sizeof(in));
  __atomic_add_fetch(&g_connects, 1, __ATOMIC_SEQ_CST);
  if (g_port != 0 && ntohl(in.sin_addr.s_addr) == PUBLIC_ADDR)
    {
      in.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      in.sin_port = htons(g_port);
      return __real_connect(fd, (FAR struct sockaddr *)&in, sizeof(in));
    }

  errno = ENETUNREACH;
  return -1;
}

/* The worker's until the test writes to the pipe */

static void hold_worker(FAR void *arg)
{
  struct pollfd pfd;
  char c;

  pfd.fd = g_hold[0];
  pfd.events = POLLIN;
  if (poll(&pfd, 1, 8000) > 0)
    {
      assert_int_equal(read(g_hold[0], &c, 1), 1);
    }
}

int __wrap_pnut_ui_ask(FAR struct pnut_ui_client_s *client,
                       FAR const pnut_ui_ask_request_t *in,
                       uint32_t timeout_ms, pnut_ui_ask_done_t done,
                       FAR void *arg)
{
  if (g_ask_fails > 0)
    {
      g_ask_fails--;
      return -ENOMEM;
    }

  return __real_pnut_ui_ask(client, in, timeout_ms, done, arg);
}

int __wrap_pnut_job_submit_drop(FAR struct pnut_loop_s *loop,
                                pnut_job_run_t run, pnut_job_done_t done,
                                pnut_job_drop_t drop, FAR void *arg)
{
  if (g_block)
    {
      g_block = false;
      assert_int_equal(pnut_job_submit(loop, hold_worker, NULL, NULL), 0);
    }

  if (g_submit_fails > 0)
    {
      g_submit_fails--;
      return -EBUSY;
    }

  return __real_pnut_job_submit_drop(loop, run, done, drop, arg);
}

static int connects(void)
{
  return __atomic_load_n(&g_connects, __ATOMIC_SEQ_CST);
}

static int64_t clock_now(FAR void *arg)
{
  return g_now;
}

/****************************************************************************
 * The fake system UI
 ****************************************************************************/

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

  g_level = in->level;
  assert_int_equal(pnut_ui_open_accept(server, req, &g_stream, ui_ready,
                                       ui_closed, NULL), 0);
  g_streaming = true;
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_WELCOME_TAG;
  ev.kind.welcome.level = g_ui_level;
  ev.kind.welcome.icon_set = g_icon_set;
  strcpy(ev.kind.welcome.decimal_sign, g_decimal);
  ev.kind.welcome.reason = g_reason;
  ev.kind.welcome.token = g_token;
  push(&ev);
}

/* The clock of a chart, as the system UI takes one: none, a zone it knows,
 * or an offset that zones have
 */

static bool clock_ok(FAR const pnut_ui_chart_t *c)
{
  int32_t offset = c->clock.utc_offset;

  return c->which_clock == 0 ||
         (c->which_clock == PNUT_UI_CHART_ZONE_TAG &&
          pnut_tz_find(c->clock.zone) != NULL) ||
         (c->which_clock == PNUT_UI_CHART_UTC_OFFSET_TAG &&
          offset >= -43200 && offset <= 50400 && offset % 900 == 0);
}

/* The windows of a chart that holds together, as the system UI has it
 * (chart_ok()); 0 for one that does not
 */

static uint32_t windows(FAR const pnut_ui_chart_t *c)
{
  uint32_t count = c->line.values_count > c->bars.values_count ?
                   c->line.values_count : c->bars.values_count;
  uint32_t per = c->window != 0 ? c->window : count;
  uint32_t n = per != 0 ? (count + per - 1) / per : 0;
  int i;

  for (i = 0; i < c->notes_count; i++)
    {
      if (c->notes[i].window != (uint32_t)i + 1 || c->notes[i].window > n)
        {
          return 0;
        }
    }

  return c->id == 0 || c->step == 0 || c->start <= 0 || per > 48 ||
         c->shown > n || !clock_ok(c) ? 0 : n;
}

/* Whether a Show holds together, as the system UI has it: a List its own
 * check; a Detail's and a Form's ids apart, its chart's too, the focus
 * among them; options each with a letter of its own that steers nothing, 7
 * beside views; nothing of a newer catalogue level than its own
 */

static bool show_ok(FAR const pnut_ui_show_request_t *in)
{
  FAR const pnut_ui_detail_t *dt = &in->content.detail;
  FAR const pnut_ui_form_t *f = &in->content.form;
  bool found = in->focus == 0;
  int i;
  int j;

  for (i = 0; i < in->options_count; i++)
    {
      if (strlen(in->options[i].letter) != 1 ||
          strchr("wasdqe", in->options[i].letter[0]) != NULL)
        {
          return false;
        }

      for (j = 0; j < i; j++)
        {
          if (in->options[i].letter[0] == in->options[j].letter[0])
            {
              return false;
            }
        }
    }

  if (in->has_views && in->options_count > 7)
    {
      return false;
    }

  if (g_ui_level < 6 &&
      (in->has_tag ||
       (in->which_content == PNUT_UI_SHOW_REQUEST_DETAIL_TAG &&
        (dt->has_headline || dt->has_chart))))
    {
      return false;
    }

  switch (in->which_content)
    {
      case PNUT_UI_SHOW_REQUEST_LIST_TAG:
        return applist_check(in->content.list.count, in->content.list.rows,
                             in->content.list.rows_count, in->focus) == 0;

      case PNUT_UI_SHOW_REQUEST_DETAIL_TAG:
        if (dt->has_chart && windows(&dt->chart) == 0)
          {
            return false;
          }

        found = found || (dt->has_chart && dt->chart.id == in->focus);
        for (i = 0; i < dt->items_count; i++)
          {
            if (dt->has_chart && dt->items[i].id == dt->chart.id)
              {
                return false;
              }

            found = found || dt->items[i].id == in->focus;
            for (j = 0; dt->items[i].id != 0 && j < i; j++)
              {
                if (dt->items[i].id == dt->items[j].id)
                  {
                    return false;
                  }
              }
          }

        return found;

      case PNUT_UI_SHOW_REQUEST_FORM_TAG:
        for (i = 0; i < f->rows_count; i++)
          {
            found = found || f->rows[i].id == in->focus;
          }

        return found && f->rows_count > 0;

      default:
        return true;
    }
}

static uint32_t first_focus(FAR const pnut_ui_show_request_t *in)
{
  int i;

  if (in->focus != 0)
    {
      return in->focus;
    }

  if (in->which_content == PNUT_UI_SHOW_REQUEST_LIST_TAG &&
      in->content.list.rows_count > 0)
    {
      return in->content.list.rows[0].id;
    }

  if (in->which_content == PNUT_UI_SHOW_REQUEST_DETAIL_TAG &&
      in->content.detail.has_chart)
    {
      return in->content.detail.chart.id;
    }

  for (i = 0; in->which_content == PNUT_UI_SHOW_REQUEST_DETAIL_TAG &&
              i < in->content.detail.items_count; i++)
    {
      if (in->content.detail.items[i].id != 0)
        {
          return in->content.detail.items[i].id;
        }
    }

  return in->which_content == PNUT_UI_SHOW_REQUEST_FORM_TAG ?
         in->content.form.rows[0].id : 0;
}

/* Whether Now's headline has this line, its i-th */

static bool line(int i, FAR const char *text)
{
  return g_glass.screen == NOW && g_glass.which_content ==
                                  PNUT_UI_SHOW_REQUEST_DETAIL_TAG &&
         g_glass.content.detail.has_headline &&
         i < g_glass.content.detail.headline.lines_count &&
         strcmp(g_glass.content.detail.headline.lines[i], text) == 0;
}

static bool refused(FAR const struct pnut_request_s *req)
{
  g_last_ms = ms_now();
  if (g_refuse > 0)
    {
      g_refuse--;
      pnut_ui_fail(&g_ui, req, PNUT_STATUS_INVALID,
                   PNUT_UI_ERROR_CODE_MALFORMED, "refused");
      return true;
    }

  return false;
}

static void ui_show(FAR struct pnut_ui_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_ui_show_request_t *in, FAR void *arg)
{
  pnut_ui_reply_t out;

  if (refused(req))
    {
      return;
    }

  assert_true(show_ok(in));
  memset(&out, 0, sizeof(out));
  if (in->sheet)
    {
      assert_int_not_equal(in->screen, g_glass.screen);
      g_sheet = *in;
      g_sheets++;
    }
  else
    {
      g_glass = *in;
      g_focus = first_focus(in);
      g_window = in->content.detail.chart.shown;
      g_moved = false;
      g_updating += strcmp(in->tag.text, UPDATING) == 0;
      g_shows++;
      memset(&g_sheet, 0, sizeof(g_sheet));     /* It goes with it */
    }

  pnut_ui_show_reply(server, req, PNUT_STATUS_OK, &out);
}

/* A change in its place on the glass, the focus kept: one that finds none
 * is refused, and the test fails
 */

static void ui_update(FAR struct pnut_ui_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_ui_update_request_t *in,
                      FAR void *arg)
{
  FAR pnut_ui_detail_t *dt = &g_glass.content.detail;
  FAR pnut_ui_list_t *l = &g_glass.content.list;
  FAR pnut_ui_form_t *f = &g_glass.content.form;
  pnut_ui_reply_t out;
  bool found = false;
  int i;

  if (refused(req))
    {
      return;
    }

  g_updates++;
  assert_int_equal(in->screen, g_glass.screen);
  switch (in->which_change)
    {
      case PNUT_UI_UPDATE_REQUEST_TITLE_TAG:
        strcpy(g_glass.title, in->change.title);
        found = true;
        break;

      case PNUT_UI_UPDATE_REQUEST_VIEWS_TAG:
        g_glass.views = in->change.views;
        found = true;
        break;

      case PNUT_UI_UPDATE_REQUEST_MIDDLE_TAG:
        strcpy(g_glass.middle, in->change.middle.label);
        g_glass.middle_off = in->change.middle.off;
        found = true;
        break;

      case PNUT_UI_UPDATE_REQUEST_TAG_TAG:
        g_glass.tag = in->change.tag;
        found = g_ui_level >= 6;
        g_updating += strcmp(in->change.tag.text, UPDATING) == 0;
        break;

      case PNUT_UI_UPDATE_REQUEST_HEADLINE_TAG:
        found = g_ui_level >= 6 && dt->has_headline &&
                g_glass.which_content == PNUT_UI_SHOW_REQUEST_DETAIL_TAG;
        dt->headline = in->change.headline;
        break;

      case PNUT_UI_UPDATE_REQUEST_CHART_TAG:
        found = g_ui_level >= 6 && dt->has_chart &&
                g_glass.which_content == PNUT_UI_SHOW_REQUEST_DETAIL_TAG &&
                dt->chart.id == in->change.chart.id &&
                windows(&in->change.chart) != 0;
        dt->chart = in->change.chart;
        if (!g_moved || g_window > windows(&dt->chart))
          {
            g_window = g_moved ? windows(&dt->chart) : dt->chart.shown;
          }

        break;

      case PNUT_UI_UPDATE_REQUEST_ITEM_TAG:
        for (i = 0; g_glass.which_content ==
                    PNUT_UI_SHOW_REQUEST_DETAIL_TAG && i < dt->items_count;
             i++)
          {
            if (in->change.item.id != 0 &&
                dt->items[i].id == in->change.item.id)
              {
                dt->items[i] = in->change.item;
                found = true;
                g_updating += strcmp(in->change.item.label,
                                     "Updating\xe2\x80\xa6") == 0;
              }
          }

        break;

      case PNUT_UI_UPDATE_REQUEST_ROW_TAG:
        for (i = 0; g_glass.which_content == PNUT_UI_SHOW_REQUEST_LIST_TAG &&
                    i < l->rows_count; i++)
          {
            if (l->rows[i].id == in->change.row.id)
              {
                l->rows[i] = in->change.row;
                found = true;
              }
          }

        break;

      case PNUT_UI_UPDATE_REQUEST_FORM_ROW_TAG:
        for (i = 0; g_glass.which_content == PNUT_UI_SHOW_REQUEST_FORM_TAG &&
                    i < f->rows_count; i++)
          {
            if (f->rows[i].id == in->change.form_row.id)
              {
                f->rows[i] = in->change.form_row;
                found = true;
              }
          }

        break;

      default:
        break;
    }

  assert_true(found);
  memset(&out, 0, sizeof(out));
  pnut_ui_update_reply(server, req, PNUT_STATUS_OK, &out);
}

/* As the system UI: an answer given stands; else the sheet, but not in the
 * visit in which the owner closed it
 */

static void ui_ask(FAR struct pnut_ui_server_s *server,
                   FAR const struct pnut_request_s *req,
                   FAR const pnut_ui_ask_request_t *in, FAR void *arg)
{
  pnut_ui_ask_reply_t out;

  if (refused(req))
    {
      return;
    }

  assert_int_equal(g_asking, 0);  /* One at a time */
  g_asks[in->kind]++;
  g_ask_screen = g_glass.screen;
  memset(&out, 0, sizeof(out));
  out.answer = g_answers[in->kind];
  if (out.answer == ASK && !g_away[in->kind])
    {
      out.coming = true;
      g_asking = in->kind;
    }

  pnut_ui_ask_reply(server, req, PNUT_STATUS_OK, &out);
}

static void ui_resume(FAR struct pnut_ui_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_ui_resume_request_t *in, FAR void *arg)
{
  pnut_ui_reply_t out;

  g_token.size = in->token.size;
  memcpy(g_token.bytes, in->token.bytes, in->token.size);
  memset(&out, 0, sizeof(out));
  pnut_ui_resume_reply(server, req, PNUT_STATUS_OK, &out);
}

static void ui_leave(FAR struct pnut_ui_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_ui_leave_request_t *in, FAR void *arg)
{
  pnut_ui_reply_t out;

  g_leaves++;
  memset(&out, 0, sizeof(out));
  pnut_ui_leave_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_ui_handlers_s g_ui_handlers =
{
  .open   = ui_open,
  .show   = ui_show,
  .update = ui_update,
  .ask    = ui_ask,
  .resume = ui_resume,
  .leave  = ui_leave
};

/****************************************************************************
 * The fake Location, and the topics
 ****************************************************************************/

static void location_answer(FAR const struct pnut_request_s *req)
{
  pnut_location_current_reply_t out;

  switch (g_where)
    {
      case WHERE_OK:
        memset(&out, 0, sizeof(out));
        out.fresh = true;
        out.has_position = true;
        out.position.lat = g_lat;
        out.position.lon = HERE_LON;
        out.position.approximate = true;
        pnut_location_current_reply(&g_location, req, PNUT_STATUS_OK, &out);
        break;

      case WHERE_NO_RECEIVER:
        pnut_location_fail(&g_location, req, PNUT_STATUS_UNAVAILABLE,
                           PNUT_LOCATION_ERROR_CODE_NO_RECEIVER, "none");
        break;

      case WHERE_NO_POSITION:
        pnut_location_fail(&g_location, req, PNUT_STATUS_TIMEOUT,
                           PNUT_LOCATION_ERROR_CODE_NO_POSITION, "none");
        break;

      case WHERE_BUSY:
        pnut_location_fail(&g_location, req, PNUT_STATUS_BUSY,
                           PNUT_LOCATION_ERROR_CODE_BUSY, "busy");
        break;

      default:
        break;
    }
}

static void location_current(FAR struct pnut_location_server_s *server,
                             FAR const struct pnut_request_s *req,
                             FAR const pnut_location_current_request_t *in,
                             FAR void *arg)
{
  g_locates++;
  g_located = *in;
  g_location_req = *req;
  location_answer(req);
}

static const struct pnut_location_handlers_s g_location_handlers =
{
  .current = location_current
};

static void link_is(int link)
{
  pnut_network_info_t msg;

  g_link = link;
  memset(&msg, 0, sizeof(msg));
  msg.link = link;
  assert_int_equal(pnut_network_info_publish(g_net_pub, &msg), 0);
}

static void time_is(int source)
{
  pnut_time_change_t msg;

  g_source = source;
  memset(&msg, 0, sizeof(msg));
  strcpy(msg.zone, "Example/Zone");
  strcpy(msg.rule, RULE);
  msg.source = source;
  assert_int_equal(pnut_time_change_publish(g_time_pub, &msg), 0);
}

/****************************************************************************
 * The owner
 ****************************************************************************/

static void act(uint32_t screen, int action, uint32_t row, uint32_t option)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = screen;
  ev.kind.input.action = action;
  ev.kind.input.row = row;
  ev.kind.input.option = option;
  ev.kind.input.by_hand = true;
  push(&ev);
}

/* Keys on the glass as it is: E or a tap on a row, Enter on one that acts,
 * an option by its letter, Back
 */

static void open_row(uint32_t row)
{
  g_focus = row;
  act(g_glass.screen, PNUT_UI_INPUT_ACTION_ROW_OPENED, row, 0);
}

static void middle(uint32_t row)
{
  assert_false(g_glass.middle_off);
  g_focus = row != 0 ? row : g_focus;
  act(g_glass.screen, PNUT_UI_INPUT_ACTION_MIDDLE, row, 0);
}

static void back(void)
{
  act(g_glass.screen, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static bool has_option(char letter)
{
  int i;

  for (i = 0; i < g_glass.options_count; i++)
    {
      if (g_glass.options[i].letter[0] == letter)
        {
          return true;
        }
    }

  return false;
}

static void option(char letter)
{
  uint32_t row = g_glass.which_content == PNUT_UI_SHOW_REQUEST_EMPTY_TAG ?
                 0 : g_focus;
  int i;

  for (i = 0; i < g_glass.options_count; i++)
    {
      if (g_glass.options[i].letter[0] == letter)
        {
          act(g_glass.screen, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, row,
              g_glass.options[i].id);
          return;
        }
    }

  fail_msg("no option %c on screen %u", letter, (unsigned)g_glass.screen);
}

static void view(uint32_t id)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = g_glass.screen;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_VIEW_CHOSEN;
  ev.kind.input.view = id;
  push(&ev);
}

static void switched(uint32_t row, bool on)
{
  pnut_ui_event_t ev;
  int i;

  for (i = 0; i < g_glass.content.form.rows_count; i++)
    {
      if (g_glass.content.form.rows[i].id == row)
        {
          g_glass.content.form.rows[i].value.on = on;
        }
    }

  g_focus = row;
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = g_glass.screen;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_VALUE_CHANGED;
  ev.kind.input.row = row;
  ev.kind.input.which_value = PNUT_UI_INPUT_ON_TAG;
  ev.kind.input.value.on = on;
  push(&ev);
}

/* The chart's window moved, by A or D on it */

static void move_window(uint32_t window)
{
  pnut_ui_event_t ev;

  assert_in_range(window, 1, windows(&g_glass.content.detail.chart));
  g_focus = g_glass.content.detail.chart.id;
  g_window = window;
  g_moved = true;
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = g_glass.screen;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_VALUE_CHANGED;
  ev.kind.input.row = g_focus;
  ev.kind.input.which_value = PNUT_UI_INPUT_NUMBER_TAG;
  ev.kind.input.value.number = window;
  push(&ev);
}

/* The sheet answered by its own keys: it closes */

static void answer(int action, uint32_t row)
{
  uint32_t screen = g_sheet.screen;

  assert_int_not_equal(screen, 0);
  memset(&g_sheet, 0, sizeof(g_sheet));
  act(screen, action, row, 0);
}

static void type(FAR const char *text, bool submitted)
{
  pnut_ui_event_t ev;

  strcpy(g_glass.content.form.rows[0].value.text, text);
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_TEXT_TAG;
  ev.kind.text.screen = g_glass.screen;
  ev.kind.text.row = WEATHERAPP_ROW_WORDS;
  ev.kind.text.submitted = submitted;
  ev.kind.text.by_hand = true;
  strcpy(ev.kind.text.text, text);
  push(&ev);
}

/* The permission's sheet answered (ASK: closed with Back), or one changed
 * in Settings
 */

static void permit(int kind, int a)
{
  pnut_ui_event_t ev;

  g_answers[kind] = a;
  g_away[kind] = a == ASK;
  g_asking = g_asking == kind ? 0 : g_asking;
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_PERMISSION_TAG;
  ev.kind.permission.kind = kind;
  ev.kind.permission.answer = a;
  push(&ev);
}

static void event(pb_size_t kind)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = kind;
  push(&ev);
}

/* The app, kept warm, opened again by the owner */

static void opened(void)
{
  memset(g_away, 0, sizeof(g_away));
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

/****************************************************************************
 * The glass
 ****************************************************************************/

static bool on(uint32_t screen)
{
  return g_glass.screen == screen;
}

static bool detail(uint32_t screen)
{
  return on(screen) &&
         g_glass.which_content == PNUT_UI_SHOW_REQUEST_DETAIL_TAG;
}

/* An Empty in a screen's place, its heading this */

static bool empty(FAR const char *heading)
{
  return g_glass.which_content == PNUT_UI_SHOW_REQUEST_EMPTY_TAG &&
         strcmp(g_glass.content.empty.heading, heading) == 0;
}

static bool empty_says(FAR const char *part)
{
  return g_glass.which_content == PNUT_UI_SHOW_REQUEST_EMPTY_TAG &&
         strstr(g_glass.content.empty.text, part) != NULL;
}

static FAR const pnut_ui_item_t *item(uint32_t id)
{
  static const pnut_ui_item_t none;
  int i;

  for (i = 0; g_glass.which_content == PNUT_UI_SHOW_REQUEST_DETAIL_TAG &&
              i < g_glass.content.detail.items_count; i++)
    {
      if (g_glass.content.detail.items[i].id == id)
        {
          return &g_glass.content.detail.items[i];
        }
    }

  return &none;
}

static bool label(uint32_t id, FAR const char *text)
{
  return strcmp(item(id)->label, text) == 0;
}

static bool value(uint32_t id, FAR const char *text)
{
  return strcmp(item(id)->value.text, text) == 0;
}

static FAR const pnut_ui_row_t *row(uint32_t id)
{
  static const pnut_ui_row_t none;
  int i;

  for (i = 0; g_glass.which_content == PNUT_UI_SHOW_REQUEST_LIST_TAG &&
              i < g_glass.content.list.rows_count; i++)
    {
      if (g_glass.content.list.rows[i].id == id)
        {
          return &g_glass.content.list.rows[i];
        }
    }

  return &none;
}

static FAR const pnut_ui_headline_t *headline(void)
{
  assert_true(detail(NOW) && g_glass.content.detail.has_headline);
  return &g_glass.content.detail.headline;
}

static FAR const pnut_ui_chart_t *chart(void)
{
  assert_true(detail(HOURS) && g_glass.content.detail.has_chart);
  return &g_glass.content.detail.chart;
}

/* A window's note, by its label */

static FAR const char *chart_note(uint32_t window, FAR const char *name)
{
  FAR const pnut_ui_chart_notes_t *n = &chart()->notes[window - 1];
  int i;

  assert_in_range(window, 1, chart()->notes_count);
  for (i = 0; i < n->notes_count; i++)
    {
      if (strcmp(n->notes[i].label, name) == 0)
        {
          return n->notes[i].value;
        }
    }

  return "";
}

static bool sheet(uint32_t id)
{
  return g_sheet.screen == id;
}

static bool note(FAR const char *question)
{
  return sheet(WEATHERAPP_NOTE) &&
         strcmp(g_sheet.content.confirm.question, question) == 0;
}

/* The one that says what the app goes without: and where to allow it */

static bool note_off(FAR const char *question)
{
  return note(question) &&
         strcmp(g_sheet.content.confirm.detail, ALLOW_IT) == 0;
}

/* Nothing asked of the system UI for a while: the app has nothing more to
 * say or do for now
 */

static void settle(void)
{
  g_last_ms = ms_now();
  AWAIT(ms_now() - g_last_ms > 80 && !weather_fetch_busy(&g_app->fetch) &&
        !g_app->saving);
}

/* ... with a fetch the test holds */

static void settle_held(void)
{
  g_last_ms = ms_now();
  AWAIT(ms_now() - g_last_ms > 80);
  assert_true(weather_fetch_busy(&g_app->fetch));
}

/****************************************************************************
 * The files
 ****************************************************************************/

static bool exists(FAR const char *what)
{
  char path[128];
  struct stat st;

  snprintf(path, sizeof(path), "%s/%s", g_dir, what);
  return stat(path, &st) == 0;
}

/* The places and settings cannot be written, as on a full disk, or can
 * again: a folder stands where their file is written first
 */

static void disk_full(bool full)
{
  char path[128];

  snprintf(path, sizeof(path), "%s/places.new", g_dir);
  assert_int_equal(full ? mkdir(path, 0700) : rmdir(path), 0);
}

static void saved_place(FAR struct weather_place_s *place, uint8_t id,
                        FAR const char *name, int lat)
{
  fix_place(place);
  place->id  = id;
  place->lat = lat;
  strcpy(place->name, name);
}

/* Kept before the app starts: Here on, and so many places, "Exampleton 1"
 * on, 1 degree apart
 */

static void keep_places(bool here, int n)
{
  static struct weather_prefs_s prefs;
  char name[24];
  int i;

  weather_prefs_default(&prefs);
  prefs.here = here;
  for (i = 0; i < n; i++)
    {
      snprintf(name, sizeof(name), "Exampleton %d", i + 1);
      saved_place(&prefs.places[i], i + 1, name, FIX_LAT + 100 * i);
    }

  prefs.count = n;
  assert_int_equal(weather_store_write_prefs(g_dir, &prefs), 0);
}

/* ... and a forecast of a place, fetched so many seconds before now */

static void keep_forecast(uint8_t id, int lat, int32_t age)
{
  static struct weather_s w;

  fix_weather(&w);
  w.fetched -= age;
  w.start   -= age / 3600 * 3600;
  w.now.at  -= age;
  if (id == WEATHER_HERE)
    {
      w.lat = -1205;
      w.lon = -11100;
      w.height = WEATHER_NO_HEIGHT;
    }

  w.lat = lat;
  w.now.temp = 123;               /* Told from a new one */
  w.date = weather_date(&w, w.start);
  assert_int_equal(weather_store_write(g_dir, id, &w), 0);
}

/* The service's answers, each connection's in turn */

static void serve(int conns)
{
  g_server = fake_server_new(conns);
}

static void serve_forecast(int conn)
{
  static char json[FIX_JSON_MAX];
  size_t len = fix_json(json, NULL, 0);

  fake_server_reply(g_server, conn, "HTTP/1.1 200 OK\r\n"
                    "Content-Length: %zu\r\n\r\n%s", len, json);
}

static void serve_places(int conn, int n)
{
  char json[2048] = "{\"results\":[";
  int i;

  for (i = 0; i < n; i++)
    {
      snprintf(json + strlen(json), sizeof(json) - strlen(json),
               "%s{\"id\":%d,\"name\":\"Mockhaven\",\"latitude\":-2%d.5,"
               "\"longitude\":-110.25,\"elevation\":%d.0,"
               "\"admin1\":\"Sample %d\",\"country\":\"Testland\"}",
               i > 0 ? "," : "", i + 1, i, 120 * i, i);
    }

  strcat(json, n > 0 ? "]}" : "");
  fake_server_reply(g_server, conn, "HTTP/1.1 200 OK\r\n\r\n%s",
                    n > 0 ? json : "{\"generationtime_ms\":0.5}");
}

static void serving(void)
{
  fake_server_go(g_server);
  g_port = g_server->port;
}

/****************************************************************************
 * The runs
 ****************************************************************************/

static void body(void)
{
  g_body();
  g_over = true;
  pnut_loop_stop(g_loop, 0);
  pause_test();
}

static void resume_test(FAR struct pnut_loop_s *loop,
                        FAR struct pnut_timer_s *timer, FAR void *arg)
{
  if (!g_over)
    {
      assert_int_equal(swapcontext(&g_loop_ctx, &g_test_ctx), 0);
    }
}

/* The end of a run.  One left from inside the loop, as cmocka leaves it
 * when a test fails, stops its modules here, as the loop would have.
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

  pnut_topic_unadvertise(g_net_pub);
  pnut_topic_unadvertise(g_time_pub);
  if (!g_no_location)
    {
      pnut_location_close(&g_location);
    }

  pnut_ui_close(&g_ui);
  if (g_server != NULL)
    {
      fake_server_end(g_server);
      g_server = NULL;
    }

  pnut_loop_destroy(g_loop);
  g_loop = NULL;
  assert_int_equal(weatherapp_finish(g_app) < 0, g_unkept);
  free(g_app);
  free(g_stack);
}

/* The app from its start to its end, or to the body's: the body beside it */

static void run(CODE void (*fn)(void))
{
  struct pnut_loop_config_s config;

  g_body  = fn;
  g_over  = false;
  g_stack = malloc(STACK);
  assert_non_null(g_stack);
  assert_int_equal(getcontext(&g_test_ctx), 0);
  g_test_ctx.uc_stack.ss_sp   = g_stack;
  g_test_ctx.uc_stack.ss_size = STACK;
  g_test_ctx.uc_link = &g_loop_ctx;
  makecontext(&g_test_ctx, body, 0);

  g_app = calloc(1, sizeof(*g_app));
  assert_non_null(g_app);
  weatherapp_init(g_app);
  g_app->dir = g_dir;
  g_app->now = clock_now;

  /* Nothing on the glass, nor said, by the run before */

  memset(&g_glass, 0, sizeof(g_glass));
  memset(&g_sheet, 0, sizeof(g_sheet));
  g_streaming = false;

  /* The phone in English, whatever the computer's language */

  unsetenv("LANG");
  pnut_loop_defaults(&config);
  config.rundir    = g_top;
  config.timers    = 32;
  config.workers   = 1;
  config.jobs      = WEATHERAPP_JOBS;
  config.stacksize = 131072;
  assert_int_equal(pnut_loop_create(&config, &g_loop), 0);
  assert_int_equal(pnut_ui_serve(g_loop, WEATHERAPP_UI, 0, &g_ui_handlers,
                                 NULL, &g_ui), 0);
  if (!g_no_location)
    {
      assert_int_equal(pnut_location_serve(g_loop, WEATHERAPP_LOCATION, 0,
                                           &g_location_handlers, NULL,
                                           &g_location), 0);
    }

  assert_int_equal(pnut_network_info_advertise(g_loop, &g_net_pub), 0);
  assert_int_equal(pnut_time_change_advertise(g_loop, &g_time_pub), 0);
  link_is(g_link);
  time_is(g_source);
  assert_int_equal(pnut_module_add(g_loop, &g_app->module), 0);
  assert_int_equal(pnut_timer_start(g_loop, 2, 2, resume_test, NULL, NULL),
                   0);
  g_running = true;
  pnut_loop_run(g_loop);
  g_running = false;
  run_end();

  /* Not the app gone before its time */

  assert_true(g_over || g_leaves > 0);
}

static int setup(void **state)
{
  strcpy(g_top, "/tmp/pnut-wapp-XXXXXX");
  assert_non_null(mkdtemp(g_top));
  snprintf(g_dir, sizeof(g_dir), "%s/data", g_top);
  g_now = FIX_NOW;
  g_streaming = false;
  g_level = 0;
  g_ui_level = 5;
  g_decimal = ".";
  g_window = 0;
  g_moved = false;
  g_reason = PNUT_UI_WELCOME_REASON_OPENED;
  g_icon_set = 1;
  memset(&g_token, 0, sizeof(g_token));
  memset(&g_glass, 0, sizeof(g_glass));
  memset(&g_sheet, 0, sizeof(g_sheet));
  memset(g_answers, 0, sizeof(g_answers));
  memset(g_asks, 0, sizeof(g_asks));
  memset(g_away, 0, sizeof(g_away));
  g_updating = 0;
  g_shows = g_updates = g_sheets = g_refuse = g_asking = g_leaves = 0;
  g_no_location = false;
  g_where = WHERE_OK;
  g_lat = HERE_LAT;
  g_locates = 0;
  g_link = PNUT_NETWORK_INFO_LINK_WIFI;
  g_source = PNUT_TIME_INFO_SOURCE_NTP;
  g_server = NULL;
  g_port = 0;
  g_connects = 0;
  g_held = 0;
  g_holding = false;
  g_submit_fails = 0;
  g_block = false;
  g_unkept = false;
  g_ask_fails = 0;
  assert_int_equal(pipe(g_hold), 0);
  return 0;
}

static int teardown(void **state)
{
  char cmd[64];

  run_end();                      /* A test failed inside the loop */
  close(g_hold[0]);
  close(g_hold[1]);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_top);
  assert_int_equal(system(cmd), 0);
  return 0;
}

static void allowed(void)
{
  g_answers[APPPERM_INTERNET] = ALLOWED;
  g_answers[APPPERM_LOCATION] = ALLOWED;
}

/****************************************************************************
 * Name: test_first_open
 *
 * Description:
 *   Opened for the first time: No place yet, and nothing asked of anyone.
 *   Use my area asks for the rough location, once the screen is there;
 *   allowed, Location is asked for a rough position, 60 s at most; with
 *   it, the internet's permission; allowed, one request, which says the
 *   area and no height; then Now, with the forecast, its time and its
 *   credit, kept for the next time.
 ****************************************************************************/

static void first_open(void)
{
  AWAIT(empty("No place yet"));
  settle();
  assert_int_equal(g_level, 6);
  assert_int_equal(g_asks[APPPERM_LOCATION] + g_asks[APPPERM_INTERNET], 0);
  assert_int_equal(g_locates, 0);
  assert_string_equal(g_glass.middle, "My area");
  assert_true(has_option('n') && has_option('g') && has_option('i'));
  assert_false(has_option('u') || has_option('h') || has_option('m'));
  assert_false(exists("forecast-0") || exists("places"));

  middle(0);
  AWAIT(g_asking == APPPERM_LOCATION);
  assert_true(empty("Finding your area\xe2\x80\xa6"));
  settle();
  assert_int_equal(g_locates, 0);
  assert_int_equal(g_asks[APPPERM_INTERNET], 0);

  g_where = WHERE_SILENT;
  permit(APPPERM_LOCATION, ALLOWED);
  AWAIT(g_locates == 1);
  assert_false(g_located.precise);
  assert_int_equal(g_located.timeout_s, 60);
  assert_int_equal(g_located.max_age_s, 1800);
  settle();
  assert_int_equal(g_asks[APPPERM_INTERNET], 0);

  g_where = WHERE_OK;
  location_answer(&g_location_req);
  AWAIT(g_asking == APPPERM_INTERNET);
  AWAIT(empty("Getting the forecast\xe2\x80\xa6"));
  settle();
  assert_int_equal(connects(), 0);

  permit(APPPERM_INTERNET, ALLOWED);
  AWAIT(detail(NOW));
  settle();
  assert_int_equal(connects(), 1);
  assert_non_null(strstr(g_server->request[0], "latitude=-12.05&"));
  assert_non_null(strstr(g_server->request[0], "longitude=-111.00"));
  assert_null(strstr(g_server->request[0], "elevation"));
  assert_string_equal(g_glass.title, "Here");
  assert_false(g_glass.has_views);
  assert_true(label(WEATHERAPP_ITEM_NOW, "Now"));
  assert_true(value(WEATHERAPP_ITEM_NOW, "4" DEG DOT "Rain from 16:00"));
  assert_string_equal(item(WEATHERAPP_ITEM_NOW)->icon, "wx-cloudy");
  assert_true(label(WEATHERAPP_ITEM_AIR, "As of 14:05"));
  assert_true(value(WEATHERAPP_ITEM_AIR, "Feels 1" DEG DOT "wind 5 m/s W"));
  assert_true(label(WEATHERAPP_ITEM_TOMORROW, "Tomorrow, Sat 19"));
  assert_true(value(WEATHERAPP_ITEM_DATA, "Open-Meteo.com"));
  assert_int_equal(g_locates, 1);
  assert_true(exists("forecast-0") && exists("places"));
}

static void test_first_open(void **state)
{
  serve(1);
  serve_forecast(0);
  serving();
  run(first_open);
}

/****************************************************************************
 * Name: test_opened_again
 *
 * Description:
 *   A forecast of the last hour: shown at once, and nothing asked, neither
 *   a permission, nor a position, nor the service.  Update asks for all of
 *   it, the permissions answered at once this time, and says so meanwhile.
 ****************************************************************************/

static void opened_again(void)
{
  AWAIT(detail(NOW));
  settle();
  assert_int_equal(g_shows, 1);
  assert_int_equal(g_updates, 0);
  assert_int_equal(g_asks[APPPERM_LOCATION] + g_asks[APPPERM_INTERNET], 0);
  assert_int_equal(g_locates + connects(), 0);
  assert_true(value(WEATHERAPP_ITEM_NOW, "12" DEG DOT "Rain from 16:00"));
  assert_true(label(WEATHERAPP_ITEM_AIR, "As of 13:15"));

  allowed();
  g_focus = WEATHERAPP_ITEM_DAYS;
  option('u');
  AWAIT(g_updating == 1);
  AWAIT(label(WEATHERAPP_ITEM_NOW, "Now"));
  settle();
  assert_true(value(WEATHERAPP_ITEM_NOW, "4" DEG DOT "Rain from 16:00"));
  assert_true(label(WEATHERAPP_ITEM_AIR, "As of 14:05"));
  assert_int_equal(connects(), 1);
  assert_int_equal(g_locates, 1);

  /* Every change in its place: the owner's focus where it was */

  assert_int_equal(g_shows, 1);
  assert_int_equal(g_focus, WEATHERAPP_ITEM_DAYS);
}

static void test_opened_again(void **state)
{
  keep_places(true, 0);
  keep_forecast(WEATHER_HERE, -1205, 3000);
  serve(1);
  serve_forecast(0);
  serving();
  run(opened_again);
}

/****************************************************************************
 * Name: test_focus_kept
 *
 * Description:
 *   A new forecast while the owner is on Next days, and on Next 24 hours,
 *   further down: the rows and items change in their places, no screen is
 *   shown again, though the new one has a day more.
 ****************************************************************************/

static void focus_days(void)
{
  AWAIT(detail(NOW));
  option('y');
  AWAIT(on(DAYS));
  settle_held();
  assert_int_equal(g_glass.content.list.rows_count, 11);
  assert_string_equal(row(1)->title, "Today");
  assert_string_equal(row(WEATHERAPP_ROW_CREDIT)->detail,
                      "Old forecast");
  g_focus = 7;
  g_shows = 0;
  g_updates = 0;
  fake_server_open(g_server);
  AWAIT(strcmp(row(WEATHERAPP_ROW_CREDIT)->detail, "As of 14:05") == 0);
  settle();
  assert_int_equal(g_shows, 0);
  assert_true(g_updates > 5);
  assert_int_equal(g_focus, 7);
  assert_int_equal(g_glass.content.list.rows_count, 11);
  assert_string_equal(row(1)->detail, "Rain 4 mm");
  assert_string_equal(row(WEATHERAPP_ROW_CREDIT + 1)->detail,
                      "~ is less sure");

  /* Opened again, all ten */

  back();
  AWAIT(on(NOW));
  option('y');
  AWAIT(on(DAYS));
  assert_int_equal(g_glass.content.list.rows_count, 12);
}

static void focus_hours(void)
{
  AWAIT(detail(NOW));
  option('h');
  AWAIT(detail(HOURS));
  settle_held();
  assert_int_equal(g_glass.content.detail.items_count, 12);
  g_focus = WEATHERAPP_ITEM_STEP + 6;
  g_shows = 0;
  fake_server_open(g_server);
  AWAIT(label(WEATHERAPP_ITEM_SOURCE, "As of 14:05"));
  settle();
  assert_int_equal(g_shows, 0);
  assert_int_equal(g_focus, WEATHERAPP_ITEM_STEP + 6);
}

/* A forecast whose last byte waits until the test opens the gate */

/* The first connection's answer a forecast, held at its end */

static void gated_forecast(int conns)
{
  static char json[FIX_JSON_MAX];
  size_t len = fix_json(json, NULL, 0);

  serve(conns);
  fake_server_reply(g_server, 0, "HTTP/1.1 200 OK\r\n"
                    "Content-Length: %zu\r\n\r\n%s", len + 2, json);
  fake_server_body(g_server, 0, " ", 1, 2, 1);
}

static void test_focus_kept(void **state)
{
  allowed();
  keep_places(true, 0);
  keep_forecast(WEATHER_HERE, -1205, 86400);
  gated_forecast(1);
  serving();
  run(focus_days);
}

static void test_focus_hours(void **state)
{
  allowed();
  keep_places(true, 0);
  keep_forecast(WEATHER_HERE, -1205, 86400);
  gated_forecast(1);
  serving();
  run(focus_hours);
}

/****************************************************************************
 * Name: test_location_refused
 *
 * Description:
 *   The rough location refused: Here says so and where to allow it, and
 *   nothing is asked of Location or the service; the saved places work.
 *   Its sheet closed with Back: the same, and it comes no more in this
 *   visit, whatever the owner does; the app opened again, it does.  Allowed
 *   later in Settings: it goes on at once.  Refused there while Here is
 *   shown: its forecast stays, says why it is not renewed and where to
 *   allow it, as Update does, which asks for nothing.
 ****************************************************************************/

static void location_refused(void)
{
  int shows;

  AWAIT(empty("No place yet"));
  middle(0);
  AWAIT(g_asking == APPPERM_LOCATION);
  permit(APPPERM_LOCATION, ASK);
  AWAIT(empty(NO_POSITION));
  settle();
  assert_true(empty_says(ALLOW_IT));
  assert_string_equal(g_glass.middle, "Places");
  assert_int_equal(g_asks[APPPERM_LOCATION], 1);

  /* The same visit: no sheet, and nothing is drawn for it */

  shows = g_shows;
  g_updates = 0;
  option('u');
  AWAIT(g_asks[APPPERM_LOCATION] == 2);
  settle();
  assert_int_equal(g_asking, 0);
  assert_int_equal(g_shows, shows);
  assert_int_equal(g_updates + g_sheets, 0);

  /* ... nor once something that covered it is gone */

  event(PNUT_UI_EVENT_HIDDEN_TAG);
  settle();
  event(PNUT_UI_EVENT_SHOWN_TAG);
  AWAIT(g_asks[APPPERM_LOCATION] == 3);
  settle();
  assert_int_equal(g_asking, 0);
  assert_int_equal(g_shows, shows + 1);
  assert_int_equal(g_updates + g_sheets, 0);
  assert_true(empty(NO_POSITION));

  /* Opened again: asked again, over the screen as it was */

  event(PNUT_UI_EVENT_HIDDEN_TAG);
  settle();
  opened();
  AWAIT(g_asking == APPPERM_LOCATION);
  settle();
  assert_int_equal(g_asks[APPPERM_LOCATION], 4);
  assert_int_equal(g_shows, shows + 2);
  assert_true(empty(NO_POSITION));

  permit(APPPERM_LOCATION, DENIED);
  settle();
  assert_true(empty(NO_POSITION) && empty_says(ALLOW_IT));
  assert_string_equal(g_glass.middle, "Places");
  option('u');
  settle();
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  settle();
  opened();
  settle();
  assert_int_equal(g_asks[APPPERM_LOCATION], 4);
  assert_int_equal(g_locates + connects(), 0);
  assert_int_equal(g_asks[APPPERM_INTERNET], 0);

  /* The places are there; one saved would work without it */

  middle(0);
  AWAIT(on(PLACES));
  back();
  AWAIT(on(NOW));

  g_answers[APPPERM_INTERNET] = ALLOWED;
  permit(APPPERM_LOCATION, ALLOWED);
  AWAIT(detail(NOW));
  settle();
  assert_int_equal(g_locates, 1);
  assert_int_equal(connects(), 1);
  assert_int_equal(item(WEATHERAPP_ITEM_ALLOW)->id, 0);

  permit(APPPERM_LOCATION, DENIED);
  AWAIT(label(WEATHERAPP_ITEM_NOW, "No position" DOT "not allowed"));
  assert_true(detail(NOW));
  assert_true(label(WEATHERAPP_ITEM_ALLOW, ALLOW_LOC));
  assert_true(value(WEATHERAPP_ITEM_ALLOW, ALLOW_PAGE));
  settle();
  assert_int_equal(g_sheets, 0);
  g_updating = 0;
  option('u');
  AWAIT(note_off(NO_POSITION));
  answer(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
  settle();
  assert_true(label(WEATHERAPP_ITEM_NOW, "No position" DOT "not allowed"));
  assert_int_equal(g_updating, 0);
  assert_int_equal(g_locates, 1);
  assert_int_equal(connects(), 1);

  /* Old after 13 hours, and says why it gets no newer */

  g_now += 13 * 3600;
  time_is(g_source);
  AWAIT(label(WEATHERAPP_ITEM_NOW, "Old" DOT "position not allowed"));
}

static void test_location_refused(void **state)
{
  serve(1);
  serve_forecast(0);
  serving();
  run(location_refused);
}

/* Refused in Settings with a position looked for: Location is let go of at
 * once, which turns the receiver off, and what it finds is not taken
 */

static void location_withdrawn(void)
{
  AWAIT(empty("No place yet"));
  middle(0);
  AWAIT(g_locates == 1);
  AWAIT(empty("Finding your area\xe2\x80\xa6"));
  assert_true(pnut_endpoint_open(&g_location_req.from));
  permit(APPPERM_LOCATION, DENIED);
  AWAIT(!pnut_endpoint_open(&g_location_req.from));
  AWAIT(empty(NO_POSITION));
  settle();
  assert_false(g_app->here_known);
  assert_int_equal(g_locates, 1);
  assert_int_equal(g_asks[APPPERM_INTERNET] + connects(), 0);
}

static void test_location_withdrawn(void **state)
{
  allowed();
  g_where = WHERE_SILENT;
  run(location_withdrawn);
}

/* The internet refused meanwhile, in Settings or on the sheet of a search:
 * let go of too, as no forecast would come of the position.  Allowed again,
 * it is looked for anew.
 */

static void location_useless(void)
{
  AWAIT(empty("No place yet"));
  middle(0);
  AWAIT(g_locates == 1);
  AWAIT(empty("Finding your area\xe2\x80\xa6"));
  assert_true(pnut_endpoint_open(&g_location_req.from));
  permit(APPPERM_INTERNET, DENIED);
  AWAIT(!pnut_endpoint_open(&g_location_req.from));
  AWAIT(empty(NO_INTERNET));
  settle();
  assert_false(g_app->here_known);
  assert_int_equal(g_locates, 1);

  g_where = WHERE_OK;
  permit(APPPERM_INTERNET, ALLOWED);
  AWAIT(label(WEATHERAPP_ITEM_AIR, "As of 14:05"));
  assert_int_equal(g_locates, 2);
  assert_int_equal(connects(), 1);
}

static void test_location_useless(void **state)
{
  allowed();
  g_where = WHERE_SILENT;
  serve(1);
  serve_forecast(0);
  serving();
  run(location_useless);
}

/* The area kept from the last time is the owner's position too: with the
 * rough location refused since, it is not sent.  A saved place goes without
 * nothing: it says nothing of it, and is updated.
 */

static void area_not_sent(void)
{
  AWAIT(label(WEATHERAPP_ITEM_NOW, "No position" DOT "not allowed"));
  settle();
  assert_true(label(WEATHERAPP_ITEM_AIR, "As of 12:05"));
  assert_int_equal(g_asks[APPPERM_LOCATION], 1);
  assert_int_equal(g_locates + connects(), 0);
  assert_true(label(WEATHERAPP_ITEM_ALLOW, ALLOW_LOC));

  view(2);
  AWAIT(label(WEATHERAPP_ITEM_AIR, "As of 13:55"));
  settle();
  assert_true(label(WEATHERAPP_ITEM_NOW, "Now"));
  assert_int_equal(item(WEATHERAPP_ITEM_ALLOW)->id, 0);
  option('u');
  AWAIT(label(WEATHERAPP_ITEM_AIR, "As of 14:05"));
  assert_int_equal(connects(), 1);
  assert_int_equal(g_locates + g_sheets, 0);
}

static void test_area_not_sent(void **state)
{
  g_answers[APPPERM_LOCATION] = DENIED;
  g_answers[APPPERM_INTERNET] = ALLOWED;
  keep_places(true, 1);
  keep_forecast(WEATHER_HERE, -1205, 7200);
  keep_forecast(1, FIX_LAT, 600);
  serve(1);
  serve_forecast(0);
  serving();
  run(area_not_sent);
}

/****************************************************************************
 * Name: test_internet_refused
 *
 * Description:
 *   The internet refused, or its sheet closed with Back: no connection is
 *   made, the screen says so and where to allow it; a search says so too.
 *   Closed, the sheet comes no more in this visit, not for Update nor a
 *   search; the app opened again, it does.  Refused in Settings with a
 *   forecast on its way: it ends there, and the one kept stays.
 ****************************************************************************/

static void internet_refused(void)
{
  int shows;

  AWAIT(g_asking == APPPERM_INTERNET);
  permit(APPPERM_INTERNET, ASK);
  AWAIT(empty(NO_INTERNET));
  settle();
  assert_true(empty_says(ALLOW_IT));
  assert_int_equal(g_asks[APPPERM_INTERNET], 1);
  assert_string_equal(g_glass.middle, "Places");

  shows = g_shows;
  g_updates = 0;
  option('u');
  AWAIT(g_asks[APPPERM_INTERNET] == 2);
  settle();
  assert_int_equal(g_asking, 0);
  assert_int_equal(g_shows, shows);
  assert_int_equal(g_updates + g_sheets, 0);

  /* A search in the same visit: asked for, and said to go without */

  option('p');
  AWAIT(on(PLACES));
  option('n');
  AWAIT(on(ADD));
  type("Mockhaven", true);
  AWAIT(note_off(NO_INTERNET));
  assert_int_equal(g_asks[APPPERM_INTERNET], 3);
  assert_int_equal(g_asking, 0);
  answer(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
  settle();
  assert_true(on(ADD));

  /* Opened again: the sheet comes, here for the forecast */

  event(PNUT_UI_EVENT_HIDDEN_TAG);
  settle();
  opened();
  AWAIT(g_asking == APPPERM_INTERNET);
  assert_int_equal(g_asks[APPPERM_INTERNET], 4);
  permit(APPPERM_INTERNET, DENIED);
  settle();
  type("Mockhaven", true);
  AWAIT(note_off(NO_INTERNET));
  answer(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
  settle();
  assert_true(on(ADD));
  assert_string_equal(g_glass.content.form.rows[0].value.text, "Mockhaven");
  back();
  AWAIT(on(PLACES));
  back();
  AWAIT(empty(NO_INTERNET));
  assert_string_equal(g_glass.middle, "Places");
  settle();
  assert_int_equal(connects(), 0);
  assert_int_equal(g_asks[APPPERM_INTERNET], 4);
}

static void test_internet_refused(void **state)
{
  keep_places(false, 1);
  run(internet_refused);
}

static void internet_withdrawn(void)
{
  AWAIT(detail(NOW));
  AWAIT(weather_fetch_busy(&g_app->fetch) && connects() == 1);
  permit(APPPERM_INTERNET, DENIED);
  AWAIT(!weather_fetch_busy(&g_app->fetch));
  AWAIT(label(WEATHERAPP_ITEM_NOW, "Internet not allowed"));
  fake_server_open(g_server);
  settle();
  assert_true(label(WEATHERAPP_ITEM_AIR, "As of 12:05"));
  assert_int_equal(connects(), 1);
  assert_int_equal(g_sheets, 0);

  /* Its last item says where to allow it, and all of it once opened */

  assert_true(label(WEATHERAPP_ITEM_ALLOW, ALLOW_NET));
  assert_true(value(WEATHERAPP_ITEM_ALLOW, ALLOW_PAGE));
  assert_int_equal(g_glass.content.detail.items[
                   g_glass.content.detail.items_count - 1].id,
                   WEATHERAPP_ITEM_ALLOW);
  open_row(WEATHERAPP_ITEM_ALLOW);
  AWAIT(note_off(NO_INTERNET));
  answer(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
  settle();
  assert_true(detail(NOW));
}

static void test_internet_withdrawn(void **state)
{
  allowed();
  keep_places(false, 1);
  keep_forecast(1, FIX_LAT, 7200);
  gated_forecast(1);
  serving();
  run(internet_withdrawn);
}

/****************************************************************************
 * Name: test_closed_kept
 *
 * Description:
 *   The internet's sheet closed with Back over the last forecast: that
 *   stays, says that the internet is not allowed and where to allow it.
 *   Update asks again, and is told at once: no sheet comes, it never says
 *   that it is updating, and a note says why; so it does when the system UI
 *   does not answer.  Opened again, the sheet comes; allowed, the forecast
 *   does.  Refused later, that grows old saying so, with a link or none,
 *   and so does Update.
 ****************************************************************************/

static void closed_kept(void)
{
  AWAIT(g_asking == APPPERM_INTERNET);
  assert_true(detail(NOW));
  settle();
  assert_int_equal(g_shows, 1);
  permit(APPPERM_INTERNET, ASK);
  AWAIT(line(0, "Internet not allowed"));
  settle();
  assert_true(label(WEATHERAPP_ITEM_ALLOW, ALLOW_NET));
  assert_true(value(WEATHERAPP_ITEM_ALLOW, ALLOW_PAGE));
  assert_string_equal(g_glass.tag.text, "as of");
  assert_int_equal(g_sheets, 0);

  g_updating = 0;
  option('u');
  AWAIT(note_off(NO_INTERNET));
  assert_int_equal(g_asks[APPPERM_INTERNET], 2);
  assert_int_equal(g_asking, 0);
  answer(PNUT_UI_INPUT_ACTION_CANCELLED, 0);
  settle();
  assert_int_equal(g_updating, 0);
  assert_int_equal(g_sheets, 1);
  assert_true(line(0, "Internet not allowed"));

  /* From another screen; and with no answer from the system UI */

  option('h');
  AWAIT(detail(HOURS));
  assert_string_equal(g_glass.tag.text, "not updated");
  g_refuse = 1;
  option('u');
  AWAIT(note_off(NO_INTERNET));
  assert_int_equal(g_refuse, 0);
  answer(PNUT_UI_INPUT_ACTION_CANCELLED, 0);
  back();
  AWAIT(detail(NOW));
  settle();
  assert_int_equal(connects(), 0);

  /* Not even asked, as with no memory for it: the same, and the next
   * Update asks again
   */

  g_ask_fails = 1;
  option('u');
  AWAIT(note_off(NO_INTERNET));
  assert_int_equal(g_ask_fails, 0);
  assert_int_equal(g_asks[APPPERM_INTERNET], 2);
  answer(PNUT_UI_INPUT_ACTION_CANCELLED, 0);
  settle();
  option('u');
  AWAIT(g_asks[APPPERM_INTERNET] == 3);
  AWAIT(note_off(NO_INTERNET));
  answer(PNUT_UI_INPUT_ACTION_CANCELLED, 0);
  settle();
  assert_int_equal(g_sheets, 4);

  event(PNUT_UI_EVENT_HIDDEN_TAG);
  settle();
  opened();
  AWAIT(g_asking == APPPERM_INTERNET);
  assert_true(line(0, "Internet not allowed"));
  permit(APPPERM_INTERNET, ALLOWED);
  AWAIT(g_glass.tag.at == FIX_NOW);
  settle();
  assert_int_equal(connects(), 1);
  assert_int_equal(g_glass.content.detail.headline.lines_count, 2);
  assert_int_equal(item(WEATHERAPP_ITEM_ALLOW)->id, 0);

  /* Refused in Settings, and old after 13 hours, with a link or none */

  permit(APPPERM_INTERNET, DENIED);
  AWAIT(line(0, "Internet not allowed"));
  g_now += 13 * 3600;
  time_is(g_source);
  AWAIT(line(0, "Old" DOT "internet not allowed"));
  link_is(PNUT_NETWORK_INFO_LINK_NO_LINK);
  settle();
  assert_true(line(0, "Old" DOT "internet not allowed"));
  option('u');
  AWAIT(note_off(NO_INTERNET));
  answer(PNUT_UI_INPUT_ACTION_CANCELLED, 0);
  settle();
  option('h');
  AWAIT(detail(HOURS));
  assert_string_equal(g_glass.tag.text, "not updated");
  assert_true(label(WEATHERAPP_ITEM_SOURCE,
                    "Old" DOT "internet not allowed"));
  link_is(PNUT_NETWORK_INFO_LINK_WIFI);
  settle();
  assert_string_equal(g_glass.tag.text, "not updated");
  assert_int_equal(connects(), 1);
}

static void test_closed_kept(void **state)
{
  g_ui_level = 6;
  keep_places(false, 1);
  keep_forecast(1, FIX_LAT, 7200);
  serve(1);
  serve_forecast(0);
  serving();
  run(closed_kept);
}

/****************************************************************************
 * Name: test_closed_here
 *
 * Description:
 *   The same for Here, whose location is allowed: once the internet is
 *   refused or its sheet closed, no position is looked for, as no forecast
 *   would come of it.  Before that, one is, and the internet asked for with
 *   it.  Update says so at once, offline too.  Opened again, the internet
 *   is asked for first; allowed, the position is looked for, then the
 *   forecast.
 ****************************************************************************/

static void closed_here(void)
{
  AWAIT(g_asking == APPPERM_INTERNET);
  assert_int_equal(g_locates, 1);
  permit(APPPERM_INTERNET, ASK);
  AWAIT(line(0, "Internet not allowed"));
  settle();

  g_where = WHERE_SILENT;
  option('u');
  AWAIT(note_off(NO_INTERNET));
  assert_int_equal(g_asks[APPPERM_INTERNET], 2);
  answer(PNUT_UI_INPUT_ACTION_CANCELLED, 0);
  settle();

  link_is(PNUT_NETWORK_INFO_LINK_NO_LINK);
  AWAIT(!g_app->online);
  option('u');
  AWAIT(note_off(NO_INTERNET));
  assert_int_equal(g_asks[APPPERM_INTERNET], 2);
  answer(PNUT_UI_INPUT_ACTION_CANCELLED, 0);
  settle();
  link_is(PNUT_NETWORK_INFO_LINK_WIFI);
  settle();
  assert_int_equal(g_sheets, 2);
  assert_int_equal(g_locates, 1);

  event(PNUT_UI_EVENT_HIDDEN_TAG);
  settle();
  opened();
  AWAIT(g_asking == APPPERM_INTERNET);
  settle();
  assert_int_equal(g_locates, 1);
  assert_int_equal(connects(), 0);
  g_where = WHERE_OK;
  permit(APPPERM_INTERNET, ALLOWED);
  AWAIT(g_glass.tag.at == FIX_NOW);
  settle();
  assert_int_equal(g_locates, 2);
  assert_int_equal(connects(), 1);
  assert_int_equal(item(WEATHERAPP_ITEM_ALLOW)->id, 0);
}

static void test_closed_here(void **state)
{
  g_ui_level = 6;
  g_answers[APPPERM_LOCATION] = ALLOWED;
  keep_places(true, 0);
  keep_forecast(WEATHER_HERE, -1205, 7200);
  serve(1);
  serve_forecast(0);
  serving();
  run(closed_here);
}

/****************************************************************************
 * Name: test_closed_fresh
 *
 * Description:
 *   A forecast of the last hour, and Update by hand: the internet's sheet,
 *   closed with Back.  No note after it, which would tell the owner what
 *   they just did: the screen says that the internet is not allowed.  The
 *   app opened again needs nothing yet, and asks for nothing (RFC 0019);
 *   the next Update brings the sheet.  Don't allow: no note after that
 *   either, but the next Update, which no sheet answers, has one.
 ****************************************************************************/

static void closed_fresh(void)
{
  AWAIT(detail(NOW));
  settle();
  assert_int_equal(g_asks[APPPERM_INTERNET], 0);
  assert_int_equal(g_glass.content.detail.headline.lines_count, 2);
  option('u');
  AWAIT(g_asking == APPPERM_INTERNET);
  permit(APPPERM_INTERNET, ASK);
  AWAIT(line(0, "Internet not allowed"));
  settle();
  assert_true(label(WEATHERAPP_ITEM_ALLOW, ALLOW_NET));
  assert_int_equal(g_sheets, 0);

  event(PNUT_UI_EVENT_HIDDEN_TAG);
  settle();
  opened();
  settle();
  assert_int_equal(g_asks[APPPERM_INTERNET], 1);
  assert_true(line(0, "Internet not allowed"));

  option('u');
  AWAIT(g_asking == APPPERM_INTERNET);
  permit(APPPERM_INTERNET, DENIED);
  settle();
  assert_true(line(0, "Internet not allowed"));
  assert_int_equal(g_sheets, 0);
  option('u');
  AWAIT(note_off(NO_INTERNET));
  settle();
  assert_int_equal(g_asks[APPPERM_INTERNET], 2);
  assert_int_equal(g_sheets, 1);
  assert_int_equal(connects(), 0);
}

/* Refused in an earlier run: Update asks, no sheet comes, and a note says
 * why
 */

static void closed_before(void)
{
  AWAIT(detail(NOW));
  settle();
  option('u');
  AWAIT(note_off(NO_INTERNET));
  settle();
  assert_int_equal(g_asks[APPPERM_INTERNET], 1);
  assert_int_equal(g_sheets, 1);
}

static void test_closed_fresh(void **state)
{
  g_ui_level = 6;
  keep_places(false, 1);
  keep_forecast(1, FIX_LAT, 600);
  run(closed_fresh);

  g_answers[APPPERM_INTERNET] = DENIED;
  g_asks[APPPERM_INTERNET] = 0;
  g_sheets = 0;
  run(closed_before);
}

/* The internet refused in Settings, then Update for Here: the location's
 * sheet, and Allow.  That is no answer about the internet: a note says why
 * no forecast comes, and no position is looked for.
 */

static void closed_other(void)
{
  AWAIT(detail(NOW));
  settle();
  permit(APPPERM_INTERNET, DENIED);
  AWAIT(line(0, "Internet not allowed"));
  option('u');
  AWAIT(g_asking == APPPERM_LOCATION);
  settle();
  assert_int_equal(g_sheets, 0);
  permit(APPPERM_LOCATION, ALLOWED);
  AWAIT(note_off(NO_INTERNET));
  settle();
  assert_int_equal(g_sheets, 1);
  assert_int_equal(g_asks[APPPERM_INTERNET] + g_locates, 0);
}

static void test_closed_other(void **state)
{
  g_ui_level = 6;
  keep_places(true, 0);
  keep_forecast(WEATHER_HERE, -1205, 600);
  run(closed_other);
}

/****************************************************************************
 * Name: test_closed_meanwhile
 *
 * Description:
 *   What the owner did before the app had its answer.  Update, and at once
 *   the item that says where to allow the internet: its note comes once.
 *   Update, and at once Places: no note over them.  The sheet allowed, and
 *   at once that item, which is not gone yet: no note, as it would not be
 *   true any more.
 ****************************************************************************/

static void closed_meanwhile(void)
{
  AWAIT(g_asking == APPPERM_INTERNET);
  permit(APPPERM_INTERNET, ASK);
  AWAIT(label(WEATHERAPP_ITEM_ALLOW, ALLOW_NET));
  settle();
  option('u');
  open_row(WEATHERAPP_ITEM_ALLOW);
  AWAIT(g_asks[APPPERM_INTERNET] == 2);
  AWAIT(note_off(NO_INTERNET));
  settle();
  assert_int_equal(g_sheets, 1);
  answer(PNUT_UI_INPUT_ACTION_CANCELLED, 0);
  settle();

  option('u');
  option('p');
  AWAIT(g_asks[APPPERM_INTERNET] == 3);
  AWAIT(on(PLACES));
  settle();
  assert_int_equal(g_sheets, 1);
  back();
  AWAIT(detail(NOW));
  settle();
  assert_int_equal(g_sheets, 1);

  event(PNUT_UI_EVENT_HIDDEN_TAG);
  settle();
  opened();
  AWAIT(g_asking == APPPERM_INTERNET);
  settle();
  permit(APPPERM_INTERNET, ALLOWED);
  open_row(WEATHERAPP_ITEM_ALLOW);
  AWAIT(label(WEATHERAPP_ITEM_AIR, "As of 14:05"));
  settle();
  assert_int_equal(g_sheets, 1);
  assert_int_equal(item(WEATHERAPP_ITEM_ALLOW)->id, 0);
}

static void test_closed_meanwhile(void **state)
{
  keep_places(false, 1);
  keep_forecast(1, FIX_LAT, 7200);
  serve(1);
  serve_forecast(0);
  serving();
  run(closed_meanwhile);
}

/****************************************************************************
 * Name: test_withdrawn_busy
 *
 * Description:
 *   The internet refused in Settings with an Update by hand under way, and
 *   the owner at a question of the app's by then: that stays, no note takes
 *   its place, nor comes over Places.  Now says it, once they are there.
 ****************************************************************************/

static void withdrawn_busy(void)
{
  AWAIT(detail(NOW));
  option('u');
  AWAIT(weather_fetch_busy(&g_app->fetch) && connects() == 1);
  option('p');
  AWAIT(on(PLACES));
  g_focus = WEATHERAPP_ROW_PLACE(1);
  option('x');
  AWAIT(sheet(WEATHERAPP_REMOVE));
  permit(APPPERM_INTERNET, DENIED);
  AWAIT(!weather_fetch_busy(&g_app->fetch));
  settle();
  assert_true(sheet(WEATHERAPP_REMOVE));
  assert_int_equal(g_sheets, 1);
  answer(PNUT_UI_INPUT_ACTION_CANCELLED, 0);
  settle();
  assert_int_equal(g_sheets, 1);
  back();
  AWAIT(detail(NOW));
  assert_true(label(WEATHERAPP_ITEM_ALLOW, ALLOW_NET));
  fake_server_open(g_server);
}

static void test_withdrawn_busy(void **state)
{
  allowed();
  keep_places(false, 1);
  keep_forecast(1, FIX_LAT, 600);
  gated_forecast(1);
  serving();
  run(withdrawn_busy);
}

/****************************************************************************
 * Name: test_no_position
 *
 * Description:
 *   Each way Location fails says its own reason, and nothing is sent; Try
 *   again asks it once more.  Not there at all, it is given up.  With the
 *   area of the last time known, the forecast is for that, and says that
 *   it is.
 ****************************************************************************/

static void no_position(void)
{
  static const struct fails_s fails[] =
  {
    { WHERE_NO_POSITION, "No satellites heard" },
    { WHERE_NO_RECEIVER, "receiver isn\xe2\x80\x99t working" },
    { WHERE_BUSY, "Other apps" }
  };

  size_t i;

  for (i = 0; i < sizeof(fails) / sizeof(fails[0]); i++)
    {
      AWAIT(empty("No position") && empty_says(fails[i].says));
      settle();
      assert_int_equal(g_locates, i + 1);
      assert_int_equal(g_asks[APPPERM_INTERNET] + connects(), 0);
      assert_string_equal(g_glass.middle, "Try again");
      if (i + 1 < sizeof(fails) / sizeof(fails[0]))
        {
          g_where = fails[i + 1].where;
        }
      else
        {
          g_where = WHERE_OK;
        }

      middle(0);
    }

  AWAIT(g_asks[APPPERM_INTERNET] == 1);
  assert_int_equal(g_locates, 4);
}

static void test_no_position(void **state)
{
  g_answers[APPPERM_LOCATION] = ALLOWED;
  g_where = WHERE_NO_POSITION;
  keep_places(true, 0);
  run(no_position);
}

static void location_gone(void)
{
  uint64_t start = ms_now();

  AWAIT(empty("Finding your area\xe2\x80\xa6"));
  AWAIT(empty("No position") && empty_says("isn\xe2\x80\x99t answering"));
  assert_true(ms_now() - start < 6500);
  option('p');
  AWAIT(on(PLACES));
  middle(WEATHERAPP_ROW_PLACE(1));
  AWAIT(detail(NOW));
  assert_string_equal(g_glass.title, "Exampleton 1");
}

static void test_location_gone(void **state)
{
  allowed();
  g_no_location = true;
  keep_places(true, 1);
  keep_forecast(1, FIX_LAT, 0);
  run(location_gone);
}

static void last_area(void)
{
  AWAIT(label(WEATHERAPP_ITEM_NOW, "No position" DOT "no signal") &&
        label(WEATHERAPP_ITEM_AIR, "As of 14:05"));
  settle();
  assert_int_equal(connects(), 1);
  assert_non_null(strstr(g_server->request[0], "latitude=-12.05&"));
}

static void test_last_area(void **state)
{
  allowed();
  g_where = WHERE_NO_POSITION;
  keep_places(true, 0);
  keep_forecast(WEATHER_HERE, -1205, 7200);
  serve(1);
  serve_forecast(0);
  serving();
  run(last_area);
}

/****************************************************************************
 * Name: test_on_screen
 *
 * Description:
 *   Location is asked only while the app is on the screen: behind, its
 *   connection closes, and the receiver goes off; on top again, it is
 *   asked again.  Another place shown lets go of it too.
 ****************************************************************************/

static void on_screen(void)
{
  AWAIT(g_locates == 1);
  assert_true(pnut_endpoint_open(&g_location_req.from));
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  AWAIT(!pnut_endpoint_open(&g_location_req.from));
  settle();
  assert_int_equal(g_locates, 1);

  event(PNUT_UI_EVENT_SHOWN_TAG);
  AWAIT(g_locates == 2);
  option('p');
  AWAIT(on(PLACES));
  middle(WEATHERAPP_ROW_PLACE(1));
  AWAIT(!pnut_endpoint_open(&g_location_req.from));
  AWAIT(detail(NOW));
  settle();
  assert_int_equal(g_locates, 2);

  back();
  AWAIT(g_leaves == 1);
}

static void test_on_screen(void **state)
{
  allowed();
  g_where = WHERE_SILENT;
  keep_places(true, 1);
  keep_forecast(1, FIX_LAT, 0);
  run(on_screen);
}

/****************************************************************************
 * Name: test_moved
 *
 * Description:
 *   Here is somewhere else than its last forecast: the one for the area
 *   known is asked for at once, then another for the new one.  Without a
 *   link, the kept one says that it is for where the phone last was; an
 *   area near it does not.
 ****************************************************************************/

static void moved(void)
{
  AWAIT(g_locates == 1 && connects() == 1);
  settle_held();
  g_where = WHERE_OK;
  location_answer(&g_location_req);
  AWAIT(connects() == 2);
  AWAIT(label(WEATHERAPP_ITEM_AIR, "As of 14:05"));
  settle();
  assert_int_equal(connects(), 2);
  assert_non_null(strstr(g_server->request[0], "latitude=-12.05&"));
  assert_non_null(strstr(g_server->request[1], "latitude=-11.05&"));
  assert_true(label(WEATHERAPP_ITEM_NOW, "Now"));
  assert_int_equal(g_app->spots[WEATHER_HERE].w.lat, -1105);
}

static void test_moved(void **state)
{
  allowed();
  g_where = WHERE_SILENT;
  g_lat = FAR_LAT;
  keep_places(true, 0);
  keep_forecast(WEATHER_HERE, -1205, 7200);
  serve(2);
  fake_server_reply(g_server, 0, "HTTP/1.1 200 OK\r\n\r\n{");
  g_server->stall[0] = false;
  fake_server_body(g_server, 0, " ", 1, 2, 1);
  serve_forecast(1);
  serving();
  run(moved);
}

/* The forecast of the last area came before the position did, and the app
 * went behind: back again, it still looks for where it is
 */

static void moved_behind(void)
{
  AWAIT(label(WEATHERAPP_ITEM_AIR, "As of 14:05"));
  settle();
  assert_int_equal(g_locates, 1);
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  AWAIT(!pnut_endpoint_open(&g_location_req.from));
  g_where = WHERE_OK;
  event(PNUT_UI_EVENT_SHOWN_TAG);
  AWAIT(connects() == 2);
  settle();
  assert_int_equal(g_locates, 2);
  assert_non_null(strstr(g_server->request[1], "latitude=-11.05&"));
}

static void test_moved_behind(void **state)
{
  allowed();
  g_where = WHERE_SILENT;
  g_lat = FAR_LAT;
  keep_places(true, 0);
  keep_forecast(WEATHER_HERE, -1205, 7200);
  serve(2);
  serve_forecast(0);
  serve_forecast(1);
  serving();
  run(moved_behind);
}

static void moved_offline(void)
{
  AWAIT(label(WEATHERAPP_ITEM_NOW, "For where you last were"));
  settle();
  assert_true(label(WEATHERAPP_ITEM_AIR, "As of 12:05"));
  assert_int_equal(connects(), 0);

  g_lat = HERE_LAT + 500000;      /* The next square: near enough */
  g_now += 1801;
  option('u');
  AWAIT(g_locates == 2);
  AWAIT(label(WEATHERAPP_ITEM_NOW, "Couldn\xe2\x80\x99t update at 14:35"));
}

static void test_moved_offline(void **state)
{
  allowed();
  g_link = PNUT_NETWORK_INFO_LINK_NO_LINK;
  g_lat = FAR_LAT;
  keep_places(true, 0);
  keep_forecast(WEATHER_HERE, -1205, 7200);
  run(moved_offline);
}

/****************************************************************************
 * Name: test_behind
 *
 * Description:
 *   Behind another app nothing is asked of anyone: neither the time come
 *   nor a link has it look for the position, ask for a permission or fetch
 *   the forecast that is due.  On top again, it does all of it.
 ****************************************************************************/

static void behind(void)
{
  AWAIT(empty("Waiting for the time"));
  settle();
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  settle();
  time_is(PNUT_TIME_INFO_SOURCE_NTP);
  settle();
  link_is(PNUT_NETWORK_INFO_LINK_WIFI);
  settle();
  time_is(PNUT_TIME_INFO_SOURCE_NETWORK);
  settle();
  assert_int_equal(g_locates, 0);
  assert_int_equal(connects(), 0);
  assert_int_equal(g_asks[APPPERM_LOCATION] + g_asks[APPPERM_INTERNET], 0);

  event(PNUT_UI_EVENT_SHOWN_TAG);
  AWAIT(detail(NOW) && label(WEATHERAPP_ITEM_AIR, "As of 14:05"));
  settle();
  assert_int_equal(g_locates, 1);
  assert_int_equal(connects(), 1);
}

static void test_behind(void **state)
{
  allowed();
  g_source = PNUT_TIME_INFO_SOURCE_NONE;
  g_link = PNUT_NETWORK_INFO_LINK_NO_LINK;
  keep_places(true, 0);
  keep_forecast(WEATHER_HERE, -1205, 7200);
  serve(1);
  serve_forecast(0);
  serving();
  run(behind);
}

/****************************************************************************
 * Name: test_offline
 *
 * Description:
 *   No link and nothing kept: it comes when the phone is online, and the
 *   internet's permission is not asked before there is one; a link up, it
 *   goes on by itself.  Mobile data is a link too.
 ****************************************************************************/

static void offline(void)
{
  AWAIT(empty("No forecast yet"));
  settle();
  assert_true(empty_says("when the phone is online"));
  assert_true(has_option('u'));
  assert_true(g_glass.middle_off);
  assert_int_equal(g_asks[APPPERM_INTERNET] + connects(), 0);
  link_is(PNUT_NETWORK_INFO_LINK_MOBILE);
  AWAIT(g_asking == APPPERM_INTERNET);
  permit(APPPERM_INTERNET, ALLOWED);
  AWAIT(detail(NOW));
}

static void test_offline(void **state)
{
  g_link = PNUT_NETWORK_INFO_LINK_NO_LINK;
  keep_places(false, 1);
  serve(1);
  serve_forecast(0);
  serving();
  run(offline);
}

/****************************************************************************
 * Name: test_no_time
 *
 * Description:
 *   The clock not set, or put at the time saved before the power went:
 *   nothing is asked, and no forecast is shown whose age is not known; the
 *   time come, it goes on.
 ****************************************************************************/

static void no_time(void)
{
  AWAIT(empty("Waiting for the time"));
  settle();
  option('u');
  settle();
  time_is(PNUT_TIME_INFO_SOURCE_SAVED);
  settle();
  assert_true(empty("Waiting for the time"));
  assert_int_equal(g_locates + connects(), 0);
  assert_int_equal(g_asks[APPPERM_LOCATION], 0);
  time_is(PNUT_TIME_INFO_SOURCE_NETWORK);
  AWAIT(detail(NOW) && label(WEATHERAPP_ITEM_AIR, "As of 14:05"));
  settle();
  assert_int_equal(connects(), 1);
}

static void test_no_time(void **state)
{
  allowed();
  g_source = PNUT_TIME_INFO_SOURCE_NONE;
  keep_places(true, 0);
  keep_forecast(WEATHER_HERE, -1205, 7200);
  serve(1);
  serve_forecast(0);
  serving();
  run(no_time);
}

/****************************************************************************
 * Name: test_service_fails
 *
 * Description:
 *   The service answers badly: with nothing kept, the screen says what is
 *   wrong and Try again asks once more, by hand alone; with a forecast
 *   kept, it stays, with the time the update failed.
 ****************************************************************************/

static void service_fails(void)
{
  AWAIT(empty_says("The weather service has a problem"));
  settle();
  assert_int_equal(connects(), 1);
  assert_string_equal(g_glass.middle, "Try again");
  middle(0);
  AWAIT(empty_says("needs https"));
  settle();
  middle(0);
  AWAIT(detail(NOW));
  settle();
  assert_int_equal(connects(), 3);

  option('u');
  AWAIT(label(WEATHERAPP_ITEM_NOW, "Couldn\xe2\x80\x99t update at 14:05"));
  settle();
  assert_int_equal(connects(), 4);
  assert_true(value(WEATHERAPP_ITEM_NOW, "4" DEG DOT "Rain from 16:00"));
  assert_int_equal(g_sheets, 0);
}

static void test_service_fails(void **state)
{
  allowed();
  keep_places(false, 1);
  serve(4);
  fake_server_reply(g_server, 0, "HTTP/1.1 503 Down\r\n\r\nx");
  fake_server_reply(g_server, 1, "HTTP/1.1 301 Moved\r\n"
                    "Location: https://api.open-meteo.com/\r\n\r\n");
  serve_forecast(2);
  fake_server_reply(g_server, 3, "HTTP/1.1 200 OK\r\n\r\n<html>Sign in");
  serving();
  run(service_fails);
}

/****************************************************************************
 * Name: test_old
 *
 * Description:
 *   A forecast over 12 hours old says so on every screen; over 48 hours,
 *   only its days are left, everywhere, and lead to them; past its last
 *   day there is none.  Time passes while the app is on the screen.
 ****************************************************************************/

static void old(void)
{
  AWAIT(label(WEATHERAPP_ITEM_NOW, "Old forecast" DOT "offline"));
  assert_true(label(WEATHERAPP_ITEM_AIR, "As of 17 Dec 14:05"));
  assert_true(value(WEATHERAPP_ITEM_TONIGHT, "3" DEG DOT "Partly cloudy") ||
              item(WEATHERAPP_ITEM_TONIGHT)->value.text[0] != '\0');
  option('h');
  AWAIT(detail(HOURS));
  assert_true(label(WEATHERAPP_ITEM_SOURCE, "Old forecast" DOT "offline"));
  assert_true(value(WEATHERAPP_ITEM_SOURCE,
                    "Open-Meteo.com" DOT "17 Dec 14:05"));
  option('y');
  AWAIT(on(DAYS));
  assert_string_equal(row(WEATHERAPP_ROW_CREDIT)->detail,
                      "Old forecast" DOT "offline");
  assert_string_equal(row(WEATHERAPP_ROW_CREDIT + 1)->detail,
                      "Old forecast" DOT "offline");
  open_row(3);
  AWAIT(detail(DAY));
  assert_string_equal(g_glass.content.detail.items[5].label,
                      "Old forecast" DOT "offline");
  back();
  AWAIT(on(DAYS));
  back();
  AWAIT(on(NOW));
  option('p');
  AWAIT(on(PLACES));
  assert_string_equal(row(WEATHERAPP_ROW_PLACE(1))->detail,
                      "Old forecast" DOT "offline");
  back();
  AWAIT(on(NOW));

  /* Three days old: no hours */

  g_now += 2 * 86400;
  time_is(PNUT_TIME_INFO_SOURCE_NTP);
  AWAIT(label(WEATHERAPP_ITEM_NOW, "3 days old" DOT "offline"));
  settle();                       /* The items change one after another */
  assert_true(value(WEATHERAPP_ITEM_TONIGHT, DASH));
  assert_null(strstr(item(WEATHERAPP_ITEM_NOW)->value.text, "12" DEG));
  assert_null(strstr(item(WEATHERAPP_ITEM_TOMORROW)->value.text, DASH));
  open_row(WEATHERAPP_ITEM_TONIGHT);
  AWAIT(on(DAYS));
  assert_string_equal(g_glass.middle, "");
  assert_false(row(1)->acts);
  assert_int_equal(g_glass.content.list.rows_count, 9);
  open_row(1);
  AWAIT(on(DAY));
  back();
  AWAIT(on(DAYS));
  back();
  AWAIT(on(NOW));

  /* Its last day over */

  g_now += 7 * 86400;
  time_is(PNUT_TIME_INFO_SOURCE_NTP);
  AWAIT(empty("No forecast yet"));
}

static void test_old(void **state)
{
  g_link = PNUT_NETWORK_INFO_LINK_NO_LINK;
  keep_places(false, 1);
  keep_forecast(1, FIX_LAT, 86400);
  run(old);
}

static void hours_passed(void)
{
  AWAIT(detail(NOW));
  option('h');
  AWAIT(detail(HOURS));
  g_now += 2 * 86400;
  time_is(PNUT_TIME_INFO_SOURCE_NTP);
  AWAIT(empty("Its hours have passed"));
  assert_string_equal(g_glass.middle, "Days");
  middle(0);
  AWAIT(on(DAYS));
}

static void test_hours_passed(void **state)
{
  g_link = PNUT_NETWORK_INFO_LINK_NO_LINK;
  keep_places(false, 1);
  keep_forecast(1, FIX_LAT, 0);
  run(hours_passed);
}

/****************************************************************************
 * Name: test_next_hour
 *
 * Description:
 *   On the screen as the forecast's next hour comes: what is said of now
 *   follows, in its place.
 ****************************************************************************/

static void next_hour(void)
{
  AWAIT(value(WEATHERAPP_ITEM_NOW, "4" DEG DOT "Rain from 16:00"));
  settle();
  g_shows = 0;
  g_now = FIX_START + 2 * 3600 + 1;
  AWAIT(value(WEATHERAPP_ITEM_NOW, "4" DEG DOT "Rain until 22:00"));
  assert_int_equal(g_shows, 0);
}

static void test_next_hour(void **state)
{
  static struct weather_s w;

  g_link = PNUT_NETWORK_INFO_LINK_NO_LINK;
  g_now = FIX_START + 2 * 3600 - 1;
  keep_places(false, 1);
  fix_weather(&w);
  assert_int_equal(weather_store_write(g_dir, 1, &w), 0);
  run(next_hour);
}

/* A place an uneven part of an hour from the forecast's hours: its day
 * begins at a quarter past one of them
 */

static void next_day(void)
{
  AWAIT(label(WEATHERAPP_ITEM_TOMORROW, "Tomorrow, Sat 19"));
  settle();
  g_shows = 0;
  g_now += 2;
  AWAIT(label(WEATHERAPP_ITEM_TOMORROW, "Tomorrow, Sun 20"));
  assert_int_equal(g_shows, 0);
}

static void test_next_day(void **state)
{
  static struct weather_s w;

  g_link = PNUT_NETWORK_INFO_LINK_NO_LINK;
  keep_places(false, 1);
  fix_weather(&w);
  w.offset  = 5 * 3600 + 45 * 60;
  w.zone[0] = '\0';
  assert_int_equal(weather_store_write(g_dir, 1, &w), 0);
  g_now = weather_tomorrow(&w, FIX_NOW) - 1;
  assert_int_not_equal((g_now + 1 - w.start) % 3600, 0);
  run(next_day);
}

/****************************************************************************
 * Name: test_screens
 *
 * Description:
 *   From screen to screen and back: Now's items and options, the middle
 *   softkey on each, today and tomorrow to their hours, a later day to its
 *   own figures; Back from Now leaves.  The options are the note's, and
 *   nothing of what is not built yet.
 ****************************************************************************/

static void screens(void)
{
  FAR const char *letters = "hypugi";
  int i;

  AWAIT(detail(NOW));
  assert_int_equal(g_glass.options_count, 6);
  for (i = 0; i < 6; i++)
    {
      assert_int_equal(g_glass.options[i].letter[0], letters[i]);
    }

  assert_string_equal(g_glass.middle, "");        /* The Detail's: Open */

  /* Tonight: the hours from now; Days there, and back to Now */

  open_row(WEATHERAPP_ITEM_TONIGHT);
  AWAIT(detail(HOURS));
  assert_string_equal(g_glass.title, "Next 24 hours");
  assert_string_equal(g_glass.middle, "Days");
  assert_int_equal(g_focus, WEATHERAPP_ITEM_RAIN);
  assert_true(has_option('y') && has_option('p') && has_option('u'));
  assert_true(label(WEATHERAPP_ITEM_SOURCE, "As of 14:05"));
  assert_true(value(WEATHERAPP_ITEM_SOURCE, "Open-Meteo.com"));
  assert_true(value(WEATHERAPP_ITEM_RAIN,
                    "16:00" DASH "13:00, on and off" DOT "6 mm"));
  assert_true(label(WEATHERAPP_ITEM_STEP, "14:00"));
  assert_true(label(WEATHERAPP_ITEM_STEP + 1, "17:00"));
  assert_true(value(WEATHERAPP_ITEM_STEP + 1, "3" DEG DOT "Rain 3 mm"));
  assert_string_equal(item(WEATHERAPP_ITEM_STEP + 1)->icon, "wx-rain");
  assert_true(label(WEATHERAPP_ITEM_STEP + 7, "Sat 11:00"));
  back();
  AWAIT(on(NOW));
  assert_int_equal(g_focus, WEATHERAPP_ITEM_TONIGHT);

  /* Tomorrow: all of it */

  open_row(WEATHERAPP_ITEM_TOMORROW);
  AWAIT(detail(HOURS));
  assert_string_equal(g_glass.title, "Tomorrow, Sat 19");
  assert_true(label(WEATHERAPP_ITEM_STEP, "Sat 00:00"));
  assert_true(label(WEATHERAPP_ITEM_STEP + 7, "Sat 21:00"));
  open_row(WEATHERAPP_ITEM_STEP);
  AWAIT(on(DAYS));

  /* The days: hours for the first two, their own figures for the rest */

  assert_string_equal(g_glass.title, "Exampleton 1");
  assert_string_equal(g_glass.middle, "Hours");
  assert_true(has_option('h') && has_option('p') && has_option('u'));
  assert_int_equal(g_glass.content.list.rows_count, 12);
  assert_true(row(1)->acts && row(2)->acts);
  assert_false(row(3)->acts || row(WEATHERAPP_ROW_CREDIT)->acts);
  assert_string_equal(row(2)->title, "Sat 19");
  assert_string_equal(row(2)->lead, "wx-showers-day");
  assert_string_equal(row(4)->detail, "Light snow 2 cm");
  assert_string_equal(row(6)->value.text, "~3" DEG " \xe2\x88\x92" "2" DEG);
  assert_int_equal(g_glass.content.list.rows[5].id, WEATHERAPP_ROW_CREDIT);
  assert_int_equal(g_glass.content.list.rows[11].id,
                   WEATHERAPP_ROW_CREDIT + 1);
  assert_string_equal(row(WEATHERAPP_ROW_CREDIT)->title, "Open-Meteo.com");
  middle(2);
  AWAIT(detail(HOURS));
  assert_string_equal(g_glass.title, "Tomorrow, Sat 19");
  back();
  AWAIT(on(DAYS));
  assert_int_equal(g_focus, 2);

  open_row(4);
  AWAIT(detail(DAY));
  assert_string_equal(g_glass.title, "Mon 21" DOT "Exampleton 1");
  assert_true(g_glass.middle_off);
  assert_int_equal(g_glass.content.detail.items_count, 6);
  assert_string_equal(g_glass.content.detail.items[0].value.text,
                      "2" DEG ", \xe2\x88\x92" "2" DEG);
  assert_string_equal(g_glass.content.detail.items[2].label, "Snow");
  assert_string_equal(g_glass.content.detail.items[5].value.text,
                      "Open-Meteo.com");
  back();
  AWAIT(on(DAYS));
  assert_int_equal(g_focus, 4);
  open_row(7);
  AWAIT(detail(DAY));
  assert_non_null(strstr(g_glass.content.detail.items[0].value.text,
                         "less sure"));
  back();
  AWAIT(on(DAYS));
  open_row(WEATHERAPP_ROW_CREDIT);
  AWAIT(detail(ABOUT));
  assert_string_equal(g_glass.content.detail.items[0].value.text,
                      "Open-Meteo.com");
  assert_string_equal(g_glass.content.detail.items[1].value.text,
                      "CC BY 4.0");
  assert_string_equal(g_glass.content.detail.items[2].label, "Places");
  assert_string_equal(g_glass.content.detail.items[2].value.text,
                      "GeoNames");
  back();
  AWAIT(on(DAYS));
  back();
  AWAIT(on(NOW));
  option('i');
  AWAIT(on(ABOUT));
  back();
  AWAIT(on(NOW));
  open_row(WEATHERAPP_ITEM_DATA);
  AWAIT(on(ABOUT));
  back();
  AWAIT(on(NOW));
  settle();
  back();
  AWAIT(g_leaves == 1);
}

static void test_screens(void **state)
{
  allowed();
  keep_places(false, 1);
  serve(1);
  serve_forecast(0);
  serving();
  run(screens);
}

/****************************************************************************
 * Name: test_search
 *
 * Description:
 *   A place searched for by name: the sheet while it is looked up; the
 *   ones found, told apart by region and height; the one chosen saved,
 *   shown, its forecast asked for with its height.  Found again, in
 *   another language by another name, it is not saved twice, and keeps the
 *   name it was saved with.  None found, too few letters: a sheet says so,
 *   over the Form, its text as it was.
 ****************************************************************************/

static void search(void)
{
  FAR const pnut_ui_choice_t *c = &g_glass.content.choice;

  AWAIT(empty("No place yet"));
  option('n');
  AWAIT(on(ADD));
  type("m", true);
  AWAIT(note("Type more of the name"));
  answer(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);

  type(" Mockhaven ", true);
  AWAIT(g_asking == APPPERM_INTERNET);
  assert_int_equal(g_ask_screen, ADD);
  assert_int_equal(connects(), 0);
  permit(APPPERM_INTERNET, ALLOWED);
  AWAIT(on(FOUND));
  assert_int_equal(g_sheets, 2);      /* The note, then Looking up */
  assert_non_null(strstr(g_server->request[0],
                         "&language=en&name=Mockhaven HTTP"));
  assert_non_null(strstr(g_server->request[0],
                         "Host: geocoding-api.open-meteo.com"));
  assert_int_equal(c->items_count, 3);
  assert_string_equal(c->items[1].title, "Mockhaven");
  assert_string_equal(c->items[1].detail, "Sample 1, Testland" DOT "120 m");
  assert_string_equal(c->note, "Places: GeoNames");

  act(FOUND, PNUT_UI_INPUT_ACTION_CHOICE_MADE, 2, 0);
  AWAIT(detail(NOW));
  settle();
  assert_string_equal(g_glass.title, "Mockhaven");
  assert_non_null(strstr(g_server->request[1], "latitude=-21.50&"));
  assert_non_null(strstr(g_server->request[1], "elevation=120"));
  assert_int_equal(g_app->prefs.count, 1);
  assert_int_equal(g_asks[APPPERM_LOCATION], 0);
  assert_true(exists("places") && exists("forecast-1"));

  /* The same again, the phone in another language since; Here was not
   * chosen, so Places offers it
   */

  assert_int_equal(setenv("LANG", "pl", 1), 0);
  option('p');
  AWAIT(on(PLACES));
  assert_string_equal(row(WEATHERAPP_ROW_PLACE(0))->detail, "Use my area");
  option('n');
  AWAIT(on(ADD));
  type("Mockhaven", true);
  AWAIT(on(FOUND));
  back();
  AWAIT(on(ADD));
  assert_string_equal(g_glass.content.form.rows[0].value.text, "Mockhaven");
  type("Mockhaven", true);
  AWAIT(on(FOUND));
  assert_non_null(strstr(g_server->request[3], "&language=pl&"));
  assert_string_equal(c->items[0].title, "Port Pr\xc3\xb3" "bny");
  act(FOUND, PNUT_UI_INPUT_ACTION_CHOICE_MADE, 1, 0);
  AWAIT(on(NOW));
  assert_int_equal(g_app->prefs.count, 1);
  assert_string_equal(g_glass.title, "Mockhaven");

  option('p');
  AWAIT(on(PLACES));
  open_row(WEATHERAPP_ROW_ADD);
  AWAIT(on(ADD));
  assert_string_equal(g_glass.content.form.rows[0].value.text, "");
  back();
  AWAIT(on(PLACES));
}

static void test_search(void **state)
{
  serve(4);
  serve_places(0, 3);
  serve_forecast(1);
  fake_server_reply(g_server, 2, "HTTP/1.1 200 OK\r\n\r\n%s",
                    "{\"results\":[{\"name\":\"Port Pr\xc3\xb3" "bny\","
                    "\"latitude\":-21.5,\"longitude\":-110.25,"
                    "\"elevation\":120.0,\"country\":\"Testland\"}]}");
  fake_server_reply(g_server, 3, "%s", g_server->reply[2]);
  serving();
  run(search);
}

static void search_fails(void)
{
  AWAIT(detail(NOW));
  option('p');
  AWAIT(on(PLACES));
  option('n');
  AWAIT(on(ADD));
  type("Zzyzx", true);
  AWAIT(note("No place found"));
  answer(PNUT_UI_INPUT_ACTION_CANCELLED, 0);
  settle();
  assert_true(on(ADD) && sheet(0));
  type("Mockhaven", true);
  AWAIT(note("The search failed"));
  assert_non_null(strstr(g_sheet.content.confirm.detail,
                         "too many requests"));
  answer(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
  link_is(PNUT_NETWORK_INFO_LINK_NO_LINK);
  settle();
  type("Mockhaven", true);
  AWAIT(note("Search needs a connection"));
  assert_int_equal(connects(), 2);
}

static void test_search_fails(void **state)
{
  allowed();
  keep_places(false, 1);
  keep_forecast(1, FIX_LAT, 0);
  serve(2);
  serve_places(0, 0);
  fake_server_reply(g_server, 1, "HTTP/1.1 429 Slow down\r\n\r\nx");
  serving();
  run(search_fails);
}

/****************************************************************************
 * Name: test_search_cancelled
 *
 * Description:
 *   A search whose name's lookup does not end: the sheet is there at once,
 *   Cancel gives the Form back at once, and the app goes on, though its
 *   worker is held; its answer, once it comes, is nobody's.  Another one
 *   meanwhile waits its turn.  Behind and back during a search, its sheet
 *   is there again; answered behind, what it found is.
 ****************************************************************************/

static void search_cancelled(void)
{
  uint64_t start;

  AWAIT(detail(NOW));
  option('p');
  AWAIT(on(PLACES));
  option('n');
  AWAIT(on(ADD));
  __atomic_store_n(&g_holding, true, __ATOMIC_SEQ_CST);
  start = ms_now();
  type("Mockhaven", true);
  AWAIT(sheet(WEATHERAPP_BUSY));
  assert_true(ms_now() - start < 200);
  assert_true(g_sheet.content.busy.cancel);
  AWAIT(__atomic_load_n(&g_held, __ATOMIC_SEQ_CST) == 1);

  start = ms_now();
  answer(PNUT_UI_INPUT_ACTION_CANCELLED, 0);
  AWAIT(!weather_fetch_busy(&g_app->fetch));
  back();
  AWAIT(on(PLACES));
  back();
  AWAIT(on(NOW));
  option('y');
  AWAIT(on(DAYS));
  assert_true(ms_now() - start < 200);

  /* The lookup ends: no answer is given to a screen that is gone */

  assert_int_equal(write(g_hold[1], "x", 1), 1);
  __atomic_store_n(&g_holding, false, __ATOMIC_SEQ_CST);
  settle();
  assert_true(on(DAYS) && sheet(0));
  assert_int_equal(connects(), 0);

  back();
  AWAIT(on(NOW));
  option('p');
  AWAIT(on(PLACES));
  option('n');
  AWAIT(on(ADD));
  assert_string_equal(g_glass.content.form.rows[0].value.text, "Mockhaven");
  type("Mockhaven", true);
  AWAIT(sheet(WEATHERAPP_BUSY) && connects() == 1);
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  settle_held();
  memset(&g_sheet, 0, sizeof(g_sheet));
  event(PNUT_UI_EVENT_SHOWN_TAG);
  AWAIT(on(ADD) && sheet(WEATHERAPP_BUSY));
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  settle_held();
  g_shows = 0;
  fake_server_open(g_server);
  AWAIT(!weather_fetch_busy(&g_app->fetch));
  settle();
  assert_int_equal(g_shows, 0);       /* Nothing drawn from behind */
  event(PNUT_UI_EVENT_SHOWN_TAG);
  AWAIT(on(FOUND) && sheet(0));
}

static void test_search_cancelled(void **state)
{
  allowed();
  keep_places(false, 1);
  keep_forecast(1, FIX_LAT, 0);
  serve(1);
  serve_places(0, 2);
  fake_server_body(g_server, 0, " ", 1, 2, 1);
  serving();
  run(search_cancelled);
}

/****************************************************************************
 * Name: test_search_first
 *
 * Description:
 *   A search while a forecast is on its way: the search goes first, and
 *   the forecast is asked for again after it.
 ****************************************************************************/

static void search_first(void)
{
  AWAIT(connects() == 1);
  settle_held();
  option('p');
  AWAIT(on(PLACES));
  option('n');
  AWAIT(on(ADD));
  type("Zzyzx", true);
  AWAIT(note("No place found"));
  AWAIT(connects() == 3);
  answer(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
  back();
  AWAIT(on(PLACES));
  back();
  AWAIT(detail(NOW));
  settle();
  assert_non_null(strstr(g_server->request[1], "name=Zzyzx"));
  assert_non_null(strstr(g_server->request[2], "/v1/forecast?"));
}

static void test_search_first(void **state)
{
  allowed();
  keep_places(false, 1);
  serve(3);
  fake_server_reply(g_server, 0, "HTTP/1.1 200 OK\r\n\r\n{");
  fake_server_body(g_server, 0, " ", 1, 2, 1);
  serve_places(1, 0);
  serve_forecast(2);
  serving();
  run(search_first);
}

/****************************************************************************
 * Name: test_let_go
 *
 * Description:
 *   A forecast all there, its file not written yet, as the owner goes to
 *   another place or searches for one, asked for by hand too: it is the
 *   place's all the same, and is not fetched a second time.
 ****************************************************************************/

static void let_go_first(void)
{
  AWAIT(connects() == 1);
  settle_held();
  g_block = true;
  fake_server_open(g_server);
  AWAIT(g_app->fetch.save != NULL);
}

static void let_go_place(void)
{
  let_go_first();
  view(3);
  AWAIT(strcmp(g_glass.title, "Exampleton 2") == 0);
  AWAIT(g_app->fetching == 2);
  assert_int_equal(write(g_hold[1], "x", 1), 1);
  AWAIT(connects() == 2);
  settle();
  view(2);
  AWAIT(strcmp(g_glass.title, "Exampleton 1") == 0);
  settle();
  assert_true(label(WEATHERAPP_ITEM_AIR, "As of 14:05"));
  assert_int_equal(connects(), 2);
}

static void let_go_search(void)
{
  AWAIT(detail(NOW));
  settle();
  option('u');
  let_go_first();
  option('p');
  AWAIT(on(PLACES));
  option('n');
  AWAIT(on(ADD));
  type("Zzyzx", true);
  AWAIT(sheet(WEATHERAPP_BUSY));
  assert_int_equal(write(g_hold[1], "x", 1), 1);
  AWAIT(note("No place found"));
  assert_int_equal(connects(), 2);
  answer(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
  back();
  AWAIT(on(PLACES));
  back();
  AWAIT(on(NOW));
  settle();
  assert_true(label(WEATHERAPP_ITEM_AIR, "As of 14:05"));
  assert_int_equal(connects(), 2);
}

static void test_let_go(void **state)
{
  allowed();
  keep_places(false, 2);
  keep_forecast(1, FIX_LAT, 7200);
  keep_forecast(2, FIX_LAT + 100, 7200);
  gated_forecast(2);
  serve_forecast(1);
  serving();
  run(let_go_place);

  g_connects = 0;
  keep_forecast(1, FIX_LAT, 0);
  gated_forecast(2);
  serve_places(1, 0);
  serving();
  run(let_go_search);
}

/****************************************************************************
 * Name: test_places
 *
 * Description:
 *   Places: each with its weather by its last forecast, nothing asked for
 *   the list; Show on them and Open on Add a place; moved to the top;
 *   removed, once asked, with its forecast's file; five at most; Here not
 *   removed; the header's views to switch between them.
 ****************************************************************************/

static void places(void)
{
  AWAIT(detail(NOW));
  assert_true(g_glass.has_views);
  assert_int_equal(g_glass.views.views_count, 6);
  assert_int_equal(g_glass.views.view, 1);
  assert_string_equal(g_glass.views.views[0].label, "Here");
  assert_string_equal(g_glass.views.views[2].label, "Exampleton 2");
  view(3);
  AWAIT(strcmp(g_glass.title, "Exampleton 2") == 0);
  assert_int_equal(g_glass.views.view, 3);
  settle();
  assert_int_equal(connects(), 0);

  option('p');
  AWAIT(on(PLACES));
  settle();
  assert_string_equal(g_glass.title, "Places" DOT "Open-Meteo.com");
  assert_string_equal(g_glass.middle, "Show");
  assert_int_equal(g_glass.content.list.rows_count, 7);
  assert_int_equal(g_focus, WEATHERAPP_ROW_PLACE(2));
  assert_string_equal(row(1)->title, "Here");
  assert_string_equal(row(1)->lead, "pin");
  assert_string_equal(row(1)->detail, "Your area" DOT "a few km");
  assert_string_equal(row(1)->value.text, "12" DEG);
  assert_string_equal(row(3)->lead, "wx-cloudy");
  assert_string_equal(row(3)->detail, "Rain from 16:00");
  assert_string_equal(row(3)->value.text, "12" DEG);
  assert_string_equal(row(4)->detail, "Mock Coast, Testland");
  assert_string_equal(row(4)->value.text, "");
  assert_true(row(3)->acts);
  assert_false(row(WEATHERAPP_ROW_ADD)->acts);

  /* No room for a sixth */

  option('n');
  AWAIT(note("5 places at most. Remove one first."));
  answer(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
  settle();

  g_focus = WEATHERAPP_ROW_PLACE(3);
  option('t');
  AWAIT(g_glass.content.list.rows[1].id == WEATHERAPP_ROW_PLACE(3));
  assert_int_equal(g_focus, WEATHERAPP_ROW_PLACE(3));

  g_focus = WEATHERAPP_ROW_PLACE(0);
  option('x');
  AWAIT(note("Here isn\xe2\x80\x99t a saved place"));
  answer(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
  settle();
  g_focus = WEATHERAPP_ROW_ADD;
  option('x');
  settle();
  assert_true(sheet(0));

  /* The one shown removed: refused first, then for good */

  g_focus = WEATHERAPP_ROW_PLACE(2);
  option('x');
  AWAIT(sheet(WEATHERAPP_REMOVE));
  assert_string_equal(g_sheet.content.confirm.question,
                      "Remove Exampleton 2?");
  answer(PNUT_UI_INPUT_ACTION_CANCELLED, 0);
  settle();
  assert_int_equal(g_app->prefs.count, 5);
  option('x');
  AWAIT(sheet(WEATHERAPP_REMOVE));
  answer(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
  AWAIT(g_glass.content.list.rows_count == 6);
  settle();
  assert_false(exists("forecast-2"));
  back();
  AWAIT(on(NOW));
  assert_string_equal(g_glass.title, "Here");
  assert_int_equal(g_glass.views.views_count, 5);
}

static void test_places(void **state)
{
  allowed();
  keep_places(true, 5);
  keep_forecast(WEATHER_HERE, -1205, 0);
  keep_forecast(1, FIX_LAT, 0);
  keep_forecast(2, FIX_LAT + 100, 0);
  run(places);
}

/* ... as another run finds them */

static void places_kept(void)
{
  AWAIT(detail(NOW));
  assert_int_equal(g_app->prefs.count, 1);
  option('p');
  AWAIT(on(PLACES));
  g_focus = WEATHERAPP_ROW_PLACE(1);
  option('x');
  AWAIT(sheet(WEATHERAPP_REMOVE));

  /* The worker held, and the app stopped: the removal is not lost */

  g_submit_fails = 1000;
  answer(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
  AWAIT(g_glass.content.list.rows_count == 2);
  event(PNUT_UI_EVENT_STOP_TAG);
  AWAIT(g_leaves == 1);
}

static void test_places_kept(void **state)
{
  struct weather_prefs_s prefs;

  allowed();
  keep_places(true, 1);
  keep_forecast(WEATHER_HERE, -1205, 0);
  keep_forecast(1, FIX_LAT, 0);
  run(places_kept);
  assert_int_equal(weather_store_read_prefs(g_dir, &prefs), 0);
  assert_int_equal(prefs.count, 0);
  assert_true(prefs.here);
  assert_false(exists("forecast-1"));
}

/****************************************************************************
 * Name: test_view_off
 *
 * Description:
 *   A view that is no longer one, Here turned off since the header gave
 *   it: the place shown stays.
 ****************************************************************************/

static void view_off(void)
{
  AWAIT(detail(NOW));
  assert_int_equal(g_glass.views.views_count, 2);
  view(WEATHER_HERE + 1);
  view(5);
  settle();
  assert_string_equal(g_glass.title, "Exampleton 1");
  assert_true(detail(NOW));
}

static void test_view_off(void **state)
{
  keep_places(false, 2);
  keep_forecast(1, FIX_LAT, 0);
  run(view_off);
}

/****************************************************************************
 * Name: test_settings
 *
 * Description:
 *   Here turned off: its area and its forecast's file go, the first saved
 *   place is shown; on again, it is asked for.  A unit of Weather's own:
 *   its screens follow at once, the phone's again as it was.
 ****************************************************************************/

static void settings(void)
{
  AWAIT(detail(NOW));
  option('g');
  AWAIT(on(SETTINGS));
  assert_int_equal(g_glass.content.form.rows_count, 4);
  assert_true(g_glass.content.form.rows[0].value.on);
  assert_string_equal(g_glass.content.form.rows[1].value.text,
                      "The phone\xe2\x80\x99s" DOT DEG "C");
  settle();
  g_shows = 0;

  open_row(WEATHERAPP_ROW_UNIT(WEATHER_TEMPERATURE));
  AWAIT(sheet(WEATHERAPP_UNIT));
  assert_int_equal(g_sheet.content.choice.items_count, 3);
  assert_int_equal(g_sheet.content.choice.chosen, 1);
  assert_string_equal(g_sheet.content.choice.items[2].title, DEG "F");
  answer(PNUT_UI_INPUT_ACTION_CHOICE_MADE,
         g_sheet.content.choice.items[2].id);
  AWAIT(strcmp(g_glass.content.form.rows[1].value.text, DEG "F") == 0);
  settle();
  assert_int_equal(g_shows, 0);
  assert_int_equal(g_focus, WEATHERAPP_ROW_UNIT(WEATHER_TEMPERATURE));
  open_row(WEATHERAPP_ROW_UNIT(WEATHER_SPEED));
  AWAIT(sheet(WEATHERAPP_UNIT));
  assert_int_equal(g_sheet.content.choice.items_count, 5);
  answer(PNUT_UI_INPUT_ACTION_CANCELLED, 0);
  back();
  AWAIT(detail(NOW));
  assert_true(value(WEATHERAPP_ITEM_NOW, "54" DEG DOT "Rain from 16:00"));

  option('g');
  AWAIT(on(SETTINGS));
  switched(WEATHERAPP_ROW_HERE, false);
  settle();
  assert_false(exists("forecast-0"));
  assert_int_equal(g_focus, WEATHERAPP_ROW_HERE);
  back();
  AWAIT(on(NOW));
  assert_string_equal(g_glass.title, "Exampleton 1");
  assert_false(g_glass.has_views);
  assert_int_equal(g_locates, 0);

  option('p');
  AWAIT(on(PLACES));
  assert_string_equal(row(1)->detail, "Use my area");
  assert_string_equal(row(1)->value.text, "");
  g_where = WHERE_SILENT;
  middle(1);
  AWAIT(empty("Finding your area\xe2\x80\xa6"));
  AWAIT(g_locates == 1);
  assert_true(g_app->prefs.here);
}

static void test_settings(void **state)
{
  allowed();
  keep_places(true, 1);
  keep_forecast(WEATHER_HERE, -1205, 0);
  keep_forecast(1, FIX_LAT, 0);
  run(settings);
}

static void here_off_alone(void)
{
  AWAIT(detail(NOW));
  option('g');
  AWAIT(on(SETTINGS));
  switched(WEATHERAPP_ROW_HERE, false);
  settle();
  back();
  AWAIT(empty("No place yet"));
  option('g');
  AWAIT(on(SETTINGS));
  switched(WEATHERAPP_ROW_HERE, true);
  AWAIT(g_asks[APPPERM_LOCATION] == 1);
}

static void test_here_off_alone(void **state)
{
  keep_places(true, 0);
  keep_forecast(WEATHER_HERE, -1205, 0);
  run(here_off_alone);
}

/****************************************************************************
 * Name: test_not_saved
 *
 * Description:
 *   A change the phone's storage does not take: tried again by itself for
 *   a moment, then all is as the file has it, and a sheet says so.  Here
 *   turned off is on again, with its forecast and its file; it asks for
 *   nothing the owner thinks they turned off without telling them.  Once
 *   it is taken, it is off for good, in the next run too.
 ****************************************************************************/

static void not_saved(void)
{
  AWAIT(detail(NOW));
  option('g');
  AWAIT(on(SETTINGS));
  disk_full(true);
  switched(WEATHERAPP_ROW_HERE, false);
  AWAIT(note("Not saved"));
  assert_true(g_glass.content.form.rows[0].value.on);
  assert_true(exists("forecast-0"));
  assert_int_equal(g_sheets, 1);
  answer(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
  settle();
  assert_true(sheet(0));
  back();
  AWAIT(detail(NOW));
  assert_string_equal(g_glass.title, "Here");
  assert_true(label(WEATHERAPP_ITEM_AIR, "As of 14:05"));

  option('g');
  AWAIT(on(SETTINGS));
  disk_full(false);
  switched(WEATHERAPP_ROW_HERE, false);
  settle();
  assert_false(g_glass.content.form.rows[0].value.on);
  assert_false(exists("forecast-0"));
  back();
  AWAIT(empty("No place yet"));
  assert_int_equal(g_sheets, 1);
}

/* ... and what it had asked for goes at once, not with the file */

static void not_saved_fetch(void)
{
  AWAIT(connects() == 1);
  settle_held();
  option('g');
  AWAIT(on(SETTINGS));
  disk_full(true);
  switched(WEATHERAPP_ROW_HERE, false);
  AWAIT(!weather_fetch_busy(&g_app->fetch));
  assert_int_equal(g_sheets, 0);
  assert_true(g_app->tries < 2);
  disk_full(false);
  AWAIT(!exists("forecast-0"));
}

static void still_off(void)
{
  AWAIT(empty("No place yet"));
  settle();
}

static void test_not_saved(void **state)
{
  keep_places(true, 0);
  keep_forecast(WEATHER_HERE, -1205, 0);
  run(not_saved);
  run(still_off);
  assert_int_equal(g_asks[APPPERM_LOCATION] + g_locates, 0);

  allowed();
  keep_places(true, 0);
  keep_forecast(WEATHER_HERE, -1205, 7200);
  gated_forecast(1);
  serving();
  g_sheets = 0;
  run(not_saved_fetch);
}

/* It is taken at the second try: nothing is said */

static void saved_late(void)
{
  uint64_t start;

  AWAIT(detail(NOW));
  option('g');
  AWAIT(on(SETTINGS));
  disk_full(true);
  switched(WEATHERAPP_ROW_HERE, false);
  start = ms_now();
  AWAIT(ms_now() - start > 300);
  assert_true(exists("forecast-0"));
  disk_full(false);
  AWAIT(!exists("forecast-0"));
  settle();
  assert_int_equal(g_sheets, 0);
  assert_false(g_glass.content.form.rows[0].value.on);
}

static void test_saved_late(void **state)
{
  keep_places(true, 0);
  keep_forecast(WEATHER_HERE, -1205, 0);
  run(saved_late);
  run(still_off);
}

/* A place found, shown and fetched, is no place of the owner's after all;
 * one removed is there again with its forecast; a unit is the old one
 */

static void places_not_saved(void)
{
  AWAIT(detail(NOW));
  option('p');
  AWAIT(on(PLACES));
  option('n');
  AWAIT(on(ADD));
  type("Mockhaven", true);
  AWAIT(on(FOUND));
  disk_full(true);
  act(FOUND, PNUT_UI_INPUT_ACTION_CHOICE_MADE, 1, 0);
  AWAIT(detail(NOW) && strcmp(g_glass.title, "Mockhaven") == 0);
  option('y');
  AWAIT(on(DAYS));
  AWAIT(note("Not saved"));
  assert_true(detail(NOW));
  assert_string_equal(g_glass.title, "Exampleton 1");
  assert_int_equal(g_glass.views.views_count, 0);
  answer(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);

  option('p');
  AWAIT(on(PLACES));
  assert_int_equal(g_glass.content.list.rows_count, 3);
  g_focus = WEATHERAPP_ROW_PLACE(1);
  option('x');
  AWAIT(sheet(WEATHERAPP_REMOVE));
  answer(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
  AWAIT(g_glass.content.list.rows_count == 2);
  AWAIT(note("Not saved"));
  assert_int_equal(g_glass.content.list.rows_count, 3);
  assert_string_equal(row(WEATHERAPP_ROW_PLACE(1))->value.text, "12" DEG);
  assert_true(exists("forecast-1"));
  answer(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);

  /* What the place that was not kept left goes with the next change */

  back();
  AWAIT(detail(NOW));
  assert_string_equal(g_glass.title, "Exampleton 1");
  assert_true(exists("forecast-2"));
  disk_full(false);
  option('g');
  AWAIT(on(SETTINGS));
  open_row(WEATHERAPP_ROW_UNIT(WEATHER_TEMPERATURE));
  AWAIT(sheet(WEATHERAPP_UNIT));
  answer(PNUT_UI_INPUT_ACTION_CHOICE_MADE,
         g_sheet.content.choice.items[2].id);
  AWAIT(!exists("forecast-2"));
  settle();
  assert_true(exists("forecast-1"));
  assert_string_equal(g_glass.content.form.rows[1].value.text, DEG "F");
}

static void test_places_not_saved(void **state)
{
  allowed();
  keep_places(false, 1);
  keep_forecast(1, FIX_LAT, 0);
  serve(2);
  serve_places(0, 1);
  serve_forecast(1);
  serving();
  run(places_not_saved);
}

/* A place removed and another added in its stead, by its id: the first is
 * there again, and shows nothing of the other's
 */

static void id_not_saved(void)
{
  AWAIT(detail(NOW));
  assert_true(value(WEATHERAPP_ITEM_NOW, "12" DEG DOT "Rain from 16:00"));
  option('p');
  AWAIT(on(PLACES));
  disk_full(true);
  g_focus = WEATHERAPP_ROW_PLACE(1);
  option('x');
  AWAIT(sheet(WEATHERAPP_REMOVE));
  answer(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
  AWAIT(g_glass.content.list.rows_count == 2);
  option('n');
  AWAIT(on(ADD));
  type("Mockhaven", true);
  AWAIT(on(FOUND));
  act(FOUND, PNUT_UI_INPUT_ACTION_CHOICE_MADE, 1, 0);
  AWAIT(detail(NOW) && strcmp(g_glass.title, "Mockhaven") == 0);
  assert_int_equal(g_app->place, 1);
  AWAIT(note("Not saved"));
  AWAIT(strcmp(g_glass.title, "Exampleton 1") == 0);
  AWAIT(connects() == 3);
  AWAIT(detail(NOW));
  assert_non_null(strstr(g_server->request[2], "latitude=-12.34&"));
}

static void test_id_not_saved(void **state)
{
  allowed();
  keep_places(false, 1);
  keep_forecast(1, FIX_LAT, 0);
  serve(3);
  serve_places(0, 1);
  serve_forecast(1);
  serve_forecast(2);
  serving();
  run(id_not_saved);
}

/* Here is on again though the owner had turned it off: its forecast is due
 * and the location allowed, but nothing is asked for it, on this screen,
 * once the sheet is read, with the time or back from behind, until the
 * owner asks for it
 */

static void not_saved_due(void)
{
  AWAIT(connects() == 1 && !weather_fetch_busy(&g_app->fetch));
  settle();
  assert_int_equal(g_locates, 1);
  option('g');
  AWAIT(on(SETTINGS));
  disk_full(true);
  switched(WEATHERAPP_ROW_HERE, false);
  g_now += 7200;
  AWAIT(note("Not saved"));
  assert_true(g_glass.content.form.rows[0].value.on);
  settle();
  answer(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
  settle();
  back();
  AWAIT(detail(NOW));
  assert_string_equal(g_glass.title, "Here");
  settle();
  g_now += 3600;
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  settle();
  event(PNUT_UI_EVENT_SHOWN_TAG);
  settle();
  assert_int_equal(g_locates, 1);
  assert_int_equal(connects(), 1);

  option('u');
  AWAIT(g_locates == 2 && connects() == 2);
}

static void test_not_saved_due(void **state)
{
  allowed();
  keep_places(true, 0);
  keep_forecast(WEATHER_HERE, -1205, 7200);
  serve(2);
  serve_forecast(0);
  serve_forecast(1);
  serving();
  run(not_saved_due);
}

/* ... and with no area known yet, the screen says what it needs */

static void not_saved_unknown(void)
{
  AWAIT(g_locates == 1);
  option('g');
  AWAIT(on(SETTINGS));
  disk_full(true);
  switched(WEATHERAPP_ROW_HERE, false);
  AWAIT(note("Not saved"));
  answer(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
  back();
  AWAIT(empty("No position"));
  settle();
  assert_int_equal(g_locates, 1);
  assert_int_equal(connects(), 0);
  middle(0);
  AWAIT(empty("Finding your area\xe2\x80\xa6"));
  AWAIT(g_locates == 2);
}

static void test_not_saved_unknown(void **state)
{
  allowed();
  keep_places(true, 0);
  g_where = WHERE_SILENT;
  run(not_saved_unknown);
}

/* A change not taken while the owner is asked again, the app opened anew:
 * told after their answer, as a sheet of the app's would close theirs
 */

static void not_saved_again(void)
{
  uint64_t start;

  AWAIT(empty("No place yet"));
  middle(0);
  AWAIT(g_asking == APPPERM_LOCATION);
  permit(APPPERM_LOCATION, ASK);
  AWAIT(empty(NO_POSITION));
  settle();
  option('p');
  AWAIT(on(PLACES));
  back();
  AWAIT(on(NOW));
  option('g');
  AWAIT(on(SETTINGS));
  disk_full(true);
  open_row(WEATHERAPP_ROW_UNIT(WEATHER_SPEED));
  AWAIT(sheet(WEATHERAPP_UNIT));
  g_sheets = 0;
  answer(PNUT_UI_INPUT_ACTION_CHOICE_MADE, 1 + WEATHER_UNIT(PNUT_UNIT_KN));
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  opened();
  AWAIT(g_asking == APPPERM_LOCATION);
  start = ms_now();
  AWAIT(ms_now() - start > 2500);
  assert_int_equal(g_sheets, 0);
  assert_int_equal(g_asking, APPPERM_LOCATION);
  permit(APPPERM_LOCATION, DENIED);
  AWAIT(note("Not saved"));
}

static void test_not_saved_again(void **state)
{
  run(not_saved_again);
}

/* Chosen, and not taken while the owner is asked for the location: told
 * after their answer, and the location is not used.  Behind when it is
 * not taken: told once the app is back.
 */

static void not_saved_asking(void)
{
  uint64_t start;

  AWAIT(empty("No place yet"));
  settle();
  disk_full(true);
  middle(0);
  AWAIT(g_asking == APPPERM_LOCATION);
  start = ms_now();
  AWAIT(ms_now() - start > 2500);
  assert_int_equal(g_sheets, 0);
  permit(APPPERM_LOCATION, ALLOWED);
  AWAIT(note("Not saved"));
  assert_true(empty("No place yet"));
  answer(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
  settle();
  assert_int_equal(g_locates, 0);

  option('g');
  AWAIT(on(SETTINGS));
  switched(WEATHERAPP_ROW_HERE, true);
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  start = ms_now();
  AWAIT(ms_now() - start > 2500);
  assert_int_equal(g_sheets, 1);
  event(PNUT_UI_EVENT_SHOWN_TAG);
  AWAIT(note("Not saved"));
  assert_false(g_glass.content.form.rows[0].value.on);
  answer(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);

  /* Looked for meanwhile: no longer once it is undone */

  back();
  AWAIT(empty("No place yet"));
  g_where = WHERE_SILENT;
  middle(0);
  AWAIT(g_locates == 1);
  assert_true(pnut_endpoint_open(&g_location_req.from));
  AWAIT(note("Not saved"));
  AWAIT(!pnut_endpoint_open(&g_location_req.from));
}

static void test_not_saved_asking(void **state)
{
  keep_places(false, 0);
  run(not_saved_asking);
}

/* Left at once: tried a last time as it ends, which says that it failed */

static void not_saved_left(void)
{
  AWAIT(detail(NOW));
  option('g');
  AWAIT(on(SETTINGS));
  disk_full(true);
  switched(WEATHERAPP_ROW_HERE, false);
  back();
  AWAIT(on(NOW));
  back();
  AWAIT(g_leaves == 1);
}

static void test_not_saved_left(void **state)
{
  g_unkept = true;
  keep_places(true, 0);
  keep_forecast(WEATHER_HERE, -1205, 0);
  run(not_saved_left);
  assert_true(exists("forecast-0"));
}

/****************************************************************************
 * Name: test_resumed
 *
 * Description:
 *   Stopped behind, the app is back where it was: the place, the day, the
 *   search's text; a token that does not hold, or a place gone since,
 *   opens it as ever.
 ****************************************************************************/

static void resumed_leave(void)
{
  AWAIT(detail(NOW));
  view(3);
  AWAIT(strcmp(g_glass.title, "Exampleton 2") == 0);
  option('y');
  AWAIT(on(DAYS));
  open_row(4);
  AWAIT(on(DAY));
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  settle();
  event(PNUT_UI_EVENT_STOP_TAG);
  AWAIT(g_leaves == 1);
}

static void resumed_day(void)
{
  AWAIT(detail(DAY));
  assert_string_equal(g_glass.title, "Mon 21" DOT "Exampleton 2");
  back();
  AWAIT(on(DAYS));
}

static void resumed_form(void)
{
  AWAIT(on(ADD));
  assert_string_equal(g_glass.content.form.rows[0].value.text, "Mock");
}

static void resumed_now(void)
{
  AWAIT(detail(NOW));
  assert_string_equal(g_glass.title, "Here");
}

static void test_resumed(void **state)
{
  static const uint8_t form[] =
  {
    1, 0, FOUND, 0, 0, 0, 0, 0, 'M', 'o', 'c', 'k', '\0'
  };

  size_t i;

  keep_places(true, 2);
  keep_forecast(WEATHER_HERE, -1205, 0);
  keep_forecast(2, FIX_LAT + 100, 0);
  run(resumed_leave);
  g_reason = PNUT_UI_WELCOME_REASON_RESUMED;
  run(resumed_day);

  memcpy(g_token.bytes, form, sizeof(form));
  g_token.size = sizeof(form);
  run(resumed_form);

  /* Each a token of another version, place, screen or length */

  for (i = 0; i < 5; i++)
    {
      memcpy(g_token.bytes, form, sizeof(form));
      g_token.size = i == 3 ? 5 : i == 4 ? sizeof(form) - 1 : sizeof(form);
      if (i < 3)
        {
          g_token.bytes[i] = i == 1 ? 4 : 99;
        }

      run(resumed_now);
    }
}

/****************************************************************************
 * Name: test_refused_show
 *
 * Description:
 *   A screen or a change the system UI does not take: the next one is the
 *   whole screen, and the app does not ask over and over.  The loop's
 *   jobs all taken: what was to be asked is, a little later.
 ****************************************************************************/

static void refused_show(void)
{
  AWAIT(g_refuse == 0);
  settle();
  assert_int_equal(g_shows, 0);
  time_is(PNUT_TIME_INFO_SOURCE_NTP);
  AWAIT(detail(NOW));
  settle();
  g_shows = 0;
  g_refuse = 1;
  g_submit_fails = 2;
  option('u');
  AWAIT(g_updating == 0 && label(WEATHERAPP_ITEM_NOW,
                                 "Updating\xe2\x80\xa6"));
  assert_int_equal(g_shows, 1);
  AWAIT(label(WEATHERAPP_ITEM_NOW, "Now"));
  assert_int_equal(g_submit_fails, 0);
}

static void test_refused_show(void **state)
{
  allowed();
  g_refuse = 1;
  keep_places(false, 1);
  keep_forecast(1, FIX_LAT, 0);
  serve(1);
  serve_forecast(0);
  serving();
  run(refused_show);
}

/****************************************************************************
 * Name: test_old_icons
 *
 * Description:
 *   A system UI whose icons do not know the weather: none is named.
 ****************************************************************************/

static void old_icons(void)
{
  AWAIT(detail(NOW));
  assert_string_equal(item(WEATHERAPP_ITEM_NOW)->icon, "chevron-right");
  option('y');
  AWAIT(on(DAYS));
  assert_string_equal(row(1)->lead, "");
  back();
  AWAIT(on(NOW));
  option('p');
  AWAIT(on(PLACES));
  assert_string_equal(row(WEATHERAPP_ROW_PLACE(1))->lead, "weather");
}

static void test_old_icons(void **state)
{
  g_icon_set = 0;
  keep_places(false, 1);
  keep_forecast(1, FIX_LAT, 0);
  run(old_icons);
}

/****************************************************************************
 * Name: test_other_zone
 *
 * Description:
 *   A place whose clocks are not the phone's: the credit's line says whose
 *   the times are; the forecast's own time is the phone's.  On the screens
 *   with hours, that time is there however the forecast stands: with
 *   nothing to say, old, or not updated, which Now says.
 ****************************************************************************/

static void zone_says(FAR const char *what)
{
  FAR const pnut_ui_detail_t *dt = &g_glass.content.detail;

  option('h');
  AWAIT(detail(HOURS) && label(WEATHERAPP_ITEM_SOURCE, what));
  assert_true(value(WEATHERAPP_ITEM_SOURCE,
                    "Open-Meteo.com" DOT "Times in UTC+4"));
  option('y');
  AWAIT(on(DAYS));
  open_row(4);
  AWAIT(detail(DAY));
  assert_string_equal(dt->items[dt->items_count - 1].label, what);
  assert_string_equal(dt->items[dt->items_count - 1].value.text,
                      "Open-Meteo.com" DOT "Times in UTC+4");
  back();
  AWAIT(on(DAYS));
  back();
  AWAIT(on(NOW));
}

static void other_zone(void)
{
  AWAIT(detail(NOW));
  assert_true(value(WEATHERAPP_ITEM_DATA,
                    "Open-Meteo.com" DOT "Times in UTC+4"));
  assert_true(value(WEATHERAPP_ITEM_NOW, "4" DEG DOT "Rain from 19:00"));
  assert_true(label(WEATHERAPP_ITEM_AIR, "As of 14:05"));
  zone_says("As of 14:05");
  option('u');
  AWAIT(label(WEATHERAPP_ITEM_NOW, "Couldn\xe2\x80\x99t update at 14:05"));
  zone_says("As of 14:05");
  link_is(PNUT_NETWORK_INFO_LINK_NO_LINK);
  g_now += 86400;
  time_is(PNUT_TIME_INFO_SOURCE_NTP);
  AWAIT(label(WEATHERAPP_ITEM_NOW, "Old forecast" DOT "offline"));
  zone_says("Old" DOT "18 Dec 14:05");
}

static void test_other_zone(void **state)
{
  static struct weather_s w;

  allowed();
  keep_places(false, 1);
  serve(1);
  fake_server_reply(g_server, 0, "HTTP/1.1 503 Down\r\n\r\nx");
  serving();
  fix_weather(&w);
  w.offset = 4 * 3600;
  w.zone[0] = '\0';
  assert_int_equal(weather_store_write(g_dir, 1, &w), 0);
  run(other_zone);
}

/****************************************************************************
 * Name: test_headline
 *
 * Description:
 *   Now with the headline and the header's tag: the temperature a number
 *   for the system UI to write, the forecast's time too; nothing the text
 *   said is left out, and the items it was in are gone.  All of it changes
 *   in its place, by Updates, never by a new Show, which would close the
 *   owner's menu and move their focus: as a new forecast comes, by Update
 *   or by itself, with other weather or the same; as the next hour comes;
 *   as an update fails.  An Update the owner chose, the tag says while it is
 *   under way.
 ****************************************************************************/

static void headline_shown(void)
{
  FAR const pnut_ui_detail_t *dt = &g_glass.content.detail;
  FAR const char *letters = "hypugi";
  int i;

  AWAIT(detail(NOW));
  settle();
  assert_int_equal(g_shows, 1);
  assert_int_equal(g_updates, 0);
  assert_string_equal(g_glass.title, "Here");
  assert_string_equal(g_glass.middle, "");
  assert_string_equal(headline()->icon, "wx-cloudy");
  assert_int_equal(headline()->which_value, PNUT_UI_HEADLINE_NUMBER_TAG);
  assert_int_equal(headline()->value.number.value, 12);
  assert_int_equal(headline()->value.number.decimals, 0);
  assert_string_equal(headline()->value.number.unit, DEG);
  assert_string_equal(headline()->bold, "Rain from 16:00");
  assert_int_equal(headline()->lines_count, 2);
  assert_true(line(0, "Feels 1" DEG DOT "wind 5 m/s W"));
  assert_true(line(1, "Open-Meteo.com"));
  assert_string_equal(g_glass.tag.text, "as of");
  assert_true(g_glass.has_tag && g_glass.tag.has_at);
  assert_int_equal(g_glass.tag.at, FIX_NOW - 3000);
  assert_false(dt->has_chart);
  assert_int_equal(dt->items_count, 3);
  assert_int_equal(dt->items[0].id, WEATHERAPP_ITEM_TONIGHT);
  assert_int_equal(dt->items[1].id, WEATHERAPP_ITEM_TOMORROW);
  assert_int_equal(dt->items[2].id, WEATHERAPP_ITEM_DAYS);
  assert_int_equal(g_focus, WEATHERAPP_ITEM_TONIGHT);
  assert_int_equal(g_glass.options_count, 6);
  for (i = 0; i < 6; i++)
    {
      assert_int_equal(g_glass.options[i].letter[0], letters[i]);
    }

  /* Update, from Next days: it says so, then the new one, the tag and the
   * temperature; the owner's S meanwhile, the app is not told
   */

  g_focus = WEATHERAPP_ITEM_DAYS;
  option('u');
  AWAIT(g_updating == 1);
  settle_held();
  g_focus = WEATHERAPP_ITEM_TOMORROW;
  fake_server_open(g_server);
  AWAIT(headline()->value.number.value == 4);
  settle();
  assert_int_equal(headline()->lines_count, 2);
  assert_string_equal(headline()->bold, "Rain from 16:00");
  assert_string_equal(g_glass.tag.text, "as of");
  assert_int_equal(g_glass.tag.at, FIX_NOW);
  assert_int_equal(g_shows, 1);
  assert_int_equal(g_updates, 3);
  assert_int_equal(g_focus, WEATHERAPP_ITEM_TOMORROW);

  /* The rows open what they did */

  open_row(WEATHERAPP_ITEM_DAYS);
  AWAIT(on(DAYS));
  back();
  AWAIT(on(NOW));
  assert_int_equal(g_focus, WEATHERAPP_ITEM_DAYS);
  open_row(WEATHERAPP_ITEM_TONIGHT);
  AWAIT(on(HOURS));
  back();
  AWAIT(on(NOW));
}

static void headline_tag(void)
{
  AWAIT(detail(NOW));
  settle_held();
  assert_int_equal(g_glass.tag.at, FIX_NOW - 7200);
  g_focus = WEATHERAPP_ITEM_DAYS;           /* By S: the app is not told */
  g_shows = 0;
  g_updates = 0;
  fake_server_open(g_server);
  AWAIT(g_glass.tag.at == FIX_NOW);
  settle();
  assert_int_equal(g_shows, 0);
  assert_int_equal(g_updates, 1);
  assert_int_equal(g_focus, WEATHERAPP_ITEM_DAYS);
}

static void headline_update(void)
{
  AWAIT(detail(NOW));
  settle();
  assert_int_equal(g_updates, 0);
  option('u');
  AWAIT(g_updating == 1);
  settle_held();
  assert_string_equal(g_glass.tag.text, UPDATING);
  assert_false(g_glass.tag.has_at);
  assert_int_equal(headline()->lines_count, 2);
  assert_true(line(0, "Feels 1" DEG DOT "wind 5 m/s W"));
  g_focus = WEATHERAPP_ITEM_TOMORROW;       /* By S: the app is not told */
  fake_server_open(g_server);
  AWAIT(g_glass.tag.has_at);
  settle();
  assert_string_equal(g_glass.tag.text, "as of");
  assert_int_equal(g_glass.tag.at, FIX_NOW);
  assert_int_equal(g_shows, 1);
  assert_int_equal(g_updates, 2);
  assert_int_equal(g_focus, WEATHERAPP_ITEM_TOMORROW);
}

/* The next hour, then an update that fails, the owner on Next days */

static void headline_hour(void)
{
  AWAIT(detail(NOW));
  settle();
  assert_string_equal(headline()->bold, "Rain from 16:00");
  assert_int_equal(headline()->lines_count, 2);
  g_focus = WEATHERAPP_ITEM_DAYS;           /* By S: the app is not told */
  g_shows = 0;
  g_now = FIX_START + 2 * 3600 + 1;
  AWAIT(strcmp(headline()->bold, "Rain until 22:00") == 0);
  settle();
  assert_string_equal(headline()->icon, "wx-rain");
  assert_int_equal(headline()->lines_count, 2);

  link_is(PNUT_NETWORK_INFO_LINK_WIFI);
  AWAIT(line(0, "Couldn\xe2\x80\x99t update at 16:00"));
  settle();
  assert_int_equal(headline()->lines_count, 3);
  assert_true(line(2, "Open-Meteo.com"));
  assert_int_equal(g_shows, 0);
  assert_int_equal(g_focus, WEATHERAPP_ITEM_DAYS);
}

static void test_headline(void **state)
{
  static struct weather_s w;

  g_ui_level = 6;
  allowed();
  keep_places(true, 0);
  keep_forecast(WEATHER_HERE, -1205, 3000);
  gated_forecast(1);
  serving();
  run(headline_shown);

  /* The same forecast again, two hours later */

  teardown(state);
  setup(state);
  g_ui_level = 6;
  allowed();
  keep_places(false, 1);
  fix_weather(&w);
  w.fetched -= 7200;
  assert_int_equal(weather_store_write(g_dir, 1, &w), 0);
  gated_forecast(1);
  serving();
  run(headline_tag);

  /* ... and within its hour, by Update */

  teardown(state);
  setup(state);
  g_ui_level = 6;
  allowed();
  keep_places(false, 1);
  fix_weather(&w);
  w.fetched -= 3000;
  assert_int_equal(weather_store_write(g_dir, 1, &w), 0);
  gated_forecast(1);
  serving();
  run(headline_update);

  /* ... offline as the hour passes, then online, the service not well */

  teardown(state);
  setup(state);
  g_ui_level = 6;
  allowed();
  g_link = PNUT_NETWORK_INFO_LINK_NO_LINK;
  g_now  = FIX_START + 2 * 3600 - 1;
  keep_places(false, 1);
  fix_weather(&w);
  assert_int_equal(weather_store_write(g_dir, 1, &w), 0);
  serve(1);
  fake_server_reply(g_server, 0, "HTTP/1.1 503 Down\r\n\r\nx");
  serving();
  run(headline_hour);
}

/****************************************************************************
 * Name: test_headline_states
 *
 * Description:
 *   How the forecast stands, in the headline: the first of its lines, that
 *   it is old before anything; a place with clocks of its own named last,
 *   or beside the credit when there is no line left.  Of its days alone
 *   there is no headline, nor a tag: they are text, as ever.
 ****************************************************************************/

static void headline_states(void)
{
  AWAIT(detail(NOW));
  assert_int_equal(headline()->lines_count, 3);
  assert_string_equal(headline()->bold, "Rain from 19:00");
  assert_true(line(1, "Open-Meteo.com"));
  assert_true(line(2, "Times in UTC+4"));
  option('u');
  AWAIT(line(0, "Couldn\xe2\x80\x99t update at 14:05"));
  assert_int_equal(headline()->lines_count, 3);
  assert_true(line(1, "Feels 1" DEG DOT "wind 5 m/s W"));
  assert_true(line(2, "Open-Meteo.com" DOT "UTC+4"));
  settle();
  link_is(PNUT_NETWORK_INFO_LINK_NO_LINK);
  g_now += 86400;
  time_is(PNUT_TIME_INFO_SOURCE_NTP);
  AWAIT(line(0, "Old forecast" DOT "offline"));
  assert_true(line(2, "Open-Meteo.com" DOT "UTC+4"));
  assert_int_equal(g_glass.tag.at, FIX_NOW);
  open_row(WEATHERAPP_ITEM_DAYS);
  AWAIT(on(DAYS));
  assert_false(g_glass.has_tag);
  back();
  AWAIT(on(NOW));

  g_now += 2 * 86400;
  time_is(PNUT_TIME_INFO_SOURCE_NTP);
  AWAIT(label(WEATHERAPP_ITEM_NOW, "3 days old" DOT "offline"));
  assert_false(g_glass.content.detail.has_headline || g_glass.has_tag);
  assert_true(label(WEATHERAPP_ITEM_AIR, "As of 18 Dec 14:05"));
  assert_true(value(WEATHERAPP_ITEM_DATA,
                    "Open-Meteo.com" DOT "Times in UTC+4"));
  assert_int_equal(g_focus, WEATHERAPP_ITEM_DAYS);
}

static void test_headline_states(void **state)
{
  static struct weather_s w;

  g_ui_level = 6;
  allowed();
  keep_places(false, 1);
  serve(1);
  fake_server_reply(g_server, 0, "HTTP/1.1 503 Down\r\n\r\nx");
  serving();
  fix_weather(&w);
  w.offset = 4 * 3600;
  w.zone[0] = '\0';
  assert_int_equal(weather_store_write(g_dir, 1, &w), 0);
  run(headline_states);
}

/****************************************************************************
 * Name: test_chart
 *
 * Description:
 *   Next 24 hours as a chart: the forecast's hours from now, two windows of
 *   a day, each with its notes in the words the text has.  The owner's
 *   window asks nothing of the app.  New hours come in its place: the
 *   window and the focus stay, no screen is shown again; back from behind,
 *   the screen starts at that window.  Enter on it, and on what is under
 *   it, opens the days, as the softkey says.  Opened again, from its start.
 ****************************************************************************/

static void chart_shown(void)
{
  int i;

  AWAIT(detail(NOW));
  option('h');
  AWAIT(detail(HOURS));
  settle_held();
  assert_string_equal(g_glass.title, "Next 24 h");
  assert_string_equal(g_glass.middle, "Days");
  assert_true(has_option('y') && has_option('p') && has_option('u'));
  assert_false(g_glass.has_tag);
  assert_int_equal(g_glass.focus, 0);
  assert_int_equal(g_focus, WEATHERAPP_ITEM_CHART);
  assert_int_equal(chart()->start, FIX_START);
  assert_int_equal(chart()->step, 3600);
  assert_int_equal(chart()->window, 24);
  assert_int_equal(chart()->label_every, 3);
  assert_string_equal(chart()->source, "Open-Meteo.com");

  /* Ten of its 48 hours have passed */

  assert_int_equal(chart()->line.values_count, 38);
  assert_int_equal(chart()->bars.values_count, 38);
  assert_int_equal(chart()->line.values[0], 1);
  assert_int_equal(chart()->line.values[4], 0);
  assert_int_equal(chart()->line.decimals, 0);
  assert_string_equal(chart()->line.unit, DEG);
  assert_int_equal(chart()->bars.values[11], 9);
  assert_int_equal(chart()->bars.values[12], 11);
  assert_int_equal(chart()->bars.decimals, 1);
  assert_string_equal(chart()->bars.unit, " mm");
  assert_int_equal(chart()->notes_count, 2);
  assert_string_equal(chart_note(1, "Rain"),
                      "01:00" DASH "03:00" DOT "2 mm, most at 02:00");
  assert_string_equal(chart_note(1, "Wind"),
                      "SW 8 m/s" DOT "gusts 14 m/s at 02:00");
  assert_string_equal(chart_note(2, "Rain"), "None");
  assert_int_equal(g_glass.content.detail.items_count, 1);
  assert_true(label(WEATHERAPP_ITEM_SOURCE, "As of 04:05"));
  assert_true(value(WEATHERAPP_ITEM_SOURCE, "Open-Meteo.com"));

  g_shows = 0;
  g_updates = 0;
  move_window(2);
  settle_held();
  time_is(PNUT_TIME_INFO_SOURCE_NTP);       /* The app looks again */
  settle_held();
  assert_int_equal(g_shows + g_updates, 0);

  g_focus = WEATHERAPP_ITEM_SOURCE;         /* By S: the app is not told */
  fake_server_open(g_server);
  AWAIT(label(WEATHERAPP_ITEM_SOURCE, "As of 14:05"));
  settle();
  assert_int_equal(g_shows, 0);
  assert_int_equal(g_updates, 2);
  assert_int_equal(chart()->line.values_count, 48);
  assert_int_equal(chart()->line.values[0], 4);
  assert_string_equal(chart_note(1, "Rain"),
                      "16:00" DASH "13:00, on and off" DOT "6 mm");
  assert_int_equal(g_window, 2);
  assert_int_equal(g_focus, WEATHERAPP_ITEM_SOURCE);

  event(PNUT_UI_EVENT_HIDDEN_TAG);
  settle();
  memset(&g_glass, 0, sizeof(g_glass));
  event(PNUT_UI_EVENT_SHOWN_TAG);
  AWAIT(detail(HOURS));
  assert_int_equal(chart()->shown, 2);
  assert_int_equal(g_focus, WEATHERAPP_ITEM_CHART);
  settle();

  for (i = 0; i < 2; i++)
    {
      open_row(i == 0 ? WEATHERAPP_ITEM_CHART : WEATHERAPP_ITEM_SOURCE);
      AWAIT(on(DAYS));
      option('h');
      AWAIT(detail(HOURS));
      assert_int_equal(chart()->shown, 0);
      settle();
    }

  back();
  AWAIT(on(DAYS));
}

/* An update that fails: the header says so at once, in its place */

static void chart_update(void)
{
  AWAIT(detail(NOW));
  option('h');
  AWAIT(detail(HOURS));
  settle();
  move_window(2);
  settle();
  assert_string_equal(g_glass.tag.text, "");
  g_shows = 0;
  option('u');
  AWAIT(strcmp(g_glass.tag.text, "not updated") == 0);
  settle();
  assert_int_equal(g_updating, 2);          /* There, and under the chart */
  assert_true(label(WEATHERAPP_ITEM_SOURCE,
                    "Couldn\xe2\x80\x99t update at 14:05"));
  assert_int_equal(g_shows, 0);
  assert_int_equal(g_window, 2);
  assert_int_equal(g_focus, WEATHERAPP_ITEM_CHART);
}

static void test_chart(void **state)
{
  static struct weather_s w;

  g_ui_level = 6;
  allowed();
  keep_places(false, 1);
  fix_weather(&w);
  w.fetched -= 10 * 3600;
  w.start   -= 10 * 3600;
  w.now.at  -= 10 * 3600;
  assert_int_equal(weather_store_write(g_dir, 1, &w), 0);
  gated_forecast(1);
  serving();
  run(chart_shown);

  teardown(state);
  setup(state);
  g_ui_level = 6;
  allowed();
  keep_places(false, 1);
  fix_weather(&w);
  assert_int_equal(weather_store_write(g_dir, 1, &w), 0);
  serve(1);
  fake_server_reply(g_server, 0, "HTTP/1.1 503 Down\r\n\r\nx");
  serving();
  run(chart_update);
}

/****************************************************************************
 * Name: test_chart_time
 *
 * Description:
 *   The chart as time passes on it: from the next hour on as that comes,
 *   in its place; once a day's hours or fewer are left, one window, and the
 *   chart says that it is old.  All of tomorrow, and the next day's once it
 *   is that.
 ****************************************************************************/

static void chart_time(void)
{
  AWAIT(detail(NOW));
  option('h');
  AWAIT(detail(HOURS));
  settle();
  assert_int_equal(chart()->start, FIX_START + 3600);
  assert_int_equal(chart()->line.values_count, 47);
  move_window(2);
  settle();
  g_shows = 0;
  g_now += 2;
  AWAIT(chart()->start == FIX_START + 2 * 3600);
  assert_int_equal(chart()->line.values_count, 46);
  assert_int_equal(g_window, 2);

  g_now = FIX_START + 30 * 3600;
  time_is(PNUT_TIME_INFO_SOURCE_NTP);
  AWAIT(chart()->start == FIX_START + 30 * 3600);
  settle();
  assert_int_equal(chart()->line.values_count, 18);
  assert_int_equal(chart()->notes_count, 1);
  assert_int_equal(g_window, 1);
  assert_int_equal(g_shows, 0);
  assert_string_equal(chart()->source, "Old" DOT "Open-Meteo.com");
  assert_true(label(WEATHERAPP_ITEM_SOURCE, "Old forecast" DOT "offline"));
  assert_true(value(WEATHERAPP_ITEM_SOURCE,
                    "Open-Meteo.com" DOT "18 Dec 14:05"));

  /* That window is the owner's from then on, on the glass and here */

  g_now = FIX_START + 2 * 3600;
  time_is(PNUT_TIME_INFO_SOURCE_NTP);
  AWAIT(chart()->line.values_count == 46);
  assert_int_equal(g_window, 1);
  assert_int_equal(chart()->shown, 1);
}

static void chart_tomorrow(void)
{
  AWAIT(detail(NOW));
  open_row(WEATHERAPP_ITEM_TOMORROW);
  AWAIT(detail(HOURS));
  settle();
  assert_string_equal(g_glass.title, "Tomorrow, Sat 19");
  assert_int_equal(chart()->start, FIX_DAY + 86400);
  assert_int_equal(chart()->line.values_count, 24);
  assert_int_equal(chart()->window, 24);
  assert_int_equal(chart()->notes_count, 1);
  assert_string_equal(chart_note(1, "Rain"),
                      "11:00" DASH "13:00" DOT "2 mm, most at 12:00");
  assert_string_equal(chart_note(1, "Sun"),
                      "Rises 08:08" DOT "sets 15:54");
  g_shows = 0;
  g_now = FIX_DAY + 86400 + 60;
  time_is(PNUT_TIME_INFO_SOURCE_NTP);
  AWAIT(strcmp(g_glass.title, "Tomorrow, Sun 20") == 0);
  AWAIT(chart()->start == FIX_DAY + 2 * 86400);
  assert_int_equal(chart()->line.values_count, 14);
  assert_int_equal(g_shows, 0);
  back();
  AWAIT(on(NOW));
  assert_int_equal(g_focus, WEATHERAPP_ITEM_TOMORROW);
}

static void test_chart_time(void **state)
{
  static struct weather_s w;

  g_ui_level = 6;
  g_link = PNUT_NETWORK_INFO_LINK_NO_LINK;
  keep_places(false, 1);
  fix_weather(&w);
  assert_int_equal(weather_store_write(g_dir, 1, &w), 0);
  g_now = FIX_START + 2 * 3600 - 1;
  run(chart_time);
  g_now = FIX_NOW;
  run(chart_tomorrow);
}

/****************************************************************************
 * Name: test_chart_clock
 *
 * Description:
 *   The chart's times are in the owner's clock while the place's is the
 *   same, now and in every hour the chart has room for.  A place that is
 *   apart, by a quarter of an hour or as one of the two clocks changes in
 *   the last hour shown, has its chart in its own time: by its zone's name,
 *   if the phone knows it and it agrees with the forecast, or else by the
 *   forecast's offset.  Whose time it is, the first note of each window
 *   says, right under the hours, and nothing else: of that window's hours
 *   alone, and where the clocks part in it, the time from then on.  Hours
 *   that come to be apart as time passes: the chart changes in its place,
 *   the owner's window kept.  Below catalogue level 6, text.
 ****************************************************************************/

#define CREDIT  "Open-Meteo.com"
#define SPRING  1806195600        /* 28 Mar 2027, 01:00 UTC: the phone's
                                   * clock goes from UTC+1 to UTC+2 */
#define AUTUMN  1824944400        /* 31 Oct 2027, 01:00 UTC: and back */

static FAR const pnut_ui_detail_t *hours_from(int64_t start, int32_t offset,
                                              bool tomorrow)
{
  FAR struct weatherapp_s *d = g_app;
  FAR struct weather_s *w = &d->spots[1].w;

  weatherapp_init(d);
  assert_int_equal(pnut_tz_parse(RULE, &d->tz), 0);
  d->now    = clock_now;
  d->level  = 6;
  d->zoned  = true;
  d->online = true;
  d->source = PNUT_TIME_INFO_SOURCE_NTP;
  d->prefs.count = 1;
  fix_place(&d->prefs.places[0]);
  d->place  = 1;
  d->screen = HOURS;
  d->tomorrow = tomorrow;
  fix_weather(w);
  w->offset  = offset;
  w->zone[0] = '\0';
  w->start   = start;
  w->now.at  = start + 300;
  w->fetched = start + 300;
  w->date    = weather_date(w, start);
  g_now      = start + 300;
  weatherapp_build(d);
  assert_int_equal(d->show.which_content, PNUT_UI_SHOW_REQUEST_DETAIL_TAG);
  assert_true(d->show.content.detail.has_chart);
  assert_int_equal(d->show.content.detail.items_count, 1);
  return &d->show.content.detail;
}

/* The chart of hours_from()'s last, its place in a zone now: "" for none */

static FAR const pnut_ui_chart_t *in_zone(FAR const char *zone)
{
  strcpy(g_app->spots[1].w.zone, zone);
  weatherapp_build(g_app);
  assert_true(g_app->show.content.detail.has_chart);
  assert_int_equal(windows(&g_app->show.content.detail.chart),
                   g_app->tomorrow ? 1 : 2);
  return &g_app->show.content.detail.chart;
}

/* Whose times the first window's note says, and each later one's, "" for
 * the phone's; what is at the chart's right; and the credit under it, which
 * does not say whose
 */

static bool noted(FAR const pnut_ui_chart_t *c, FAR const char *source,
                  FAR const char *credit, FAR const char *first,
                  FAR const char *then)
{
  FAR const char *zone;
  char label[48];
  int i;

  for (i = 0; i < c->notes_count; i++)
    {
      zone = i == 0 ? first : then;
      snprintf(label, sizeof(label), "Rain%s%s",
               zone[0] != '\0' ? DOT "Times in " : "", zone);
      if (strcmp(c->notes[i].notes[0].label, label) != 0 ||
          strcmp(c->notes[i].notes[1].label, "Wind") != 0 ||
          strcmp(c->notes[i].notes[2].label, "Sun") != 0)
        {
          return false;
        }
    }

  return c->notes_count > 0 && strcmp(c->source, source) == 0 &&
         strcmp(g_app->show.content.detail.items[0].value.text,
                credit) == 0;
}

static bool by_phone(FAR const pnut_ui_chart_t *c)
{
  return c->which_clock == 0 && noted(c, CREDIT, CREDIT, "", "");
}

/* ... in the time of its zone, by name, or by its offset */

static bool by_clock(FAR const pnut_ui_chart_t *c, FAR const char *zone,
                     int32_t offset)
{
  return zone != NULL ? c->which_clock == PNUT_UI_CHART_ZONE_TAG &&
                        strcmp(c->clock.zone, zone) == 0 :
                        c->which_clock == PNUT_UI_CHART_UTC_OFFSET_TAG &&
                        c->clock.utc_offset == offset;
}

/* ... said as says in each window */

static bool by_place(FAR const pnut_ui_chart_t *c, FAR const char *zone,
                     int32_t offset, FAR const char *says)
{
  return by_clock(c, zone, offset) && noted(c, CREDIT, CREDIT, says, says);
}

static bool by_offset(int64_t start, int32_t offset, bool tomorrow,
                      FAR const char *says)
{
  return by_place(&hours_from(start, offset, tomorrow)->chart, NULL, offset,
                  says);
}

static void chart_apart(void)
{
  AWAIT(detail(NOW));
  option('h');
  AWAIT(detail(HOURS));
  settle();
  assert_int_equal(chart()->which_clock, 0);
  move_window(2);
  settle();
  g_shows = 0;
  g_now += 2;
  AWAIT(chart()->which_clock != 0);
  settle();
  assert_int_equal(chart()->which_clock, PNUT_UI_CHART_UTC_OFFSET_TAG);
  assert_int_equal(chart()->clock.utc_offset, 3600);
  assert_string_equal(chart()->notes[1].notes[0].label,
                      "Rain" DOT "Times in UTC+1");
  assert_string_equal(chart()->notes[0].notes[0].label, "Rain");
  assert_true(value(WEATHERAPP_ITEM_SOURCE, "Open-Meteo.com"));
  assert_int_equal(g_window, 2);
  assert_int_equal(g_shows, 0);
}

static void test_chart_clock(void **state)
{
  static struct weather_s w;
  FAR const pnut_ui_detail_t *dt;
  FAR const pnut_ui_chart_t *c;

  g_app = calloc(1, sizeof(*g_app));
  assert_non_null(g_app);
  assert_true(by_phone(&hours_from(FIX_START, 3600, false)->chart));
  assert_true(by_phone(in_zone("Africa/Lagos")));
  assert_true(by_offset(FIX_START, 3600 + 900, false, "UTC+1:15"));
  assert_true(by_offset(FIX_START, 0, false, "UTC"));

  /* By a zone the phone knows, unless it is not what the forecast says */

  assert_true(by_offset(FIX_START, 20700, false, "UTC+5:45"));
  assert_true(by_place(in_zone("Asia/Kathmandu"), "Asia/Kathmandu", 0,
                       "UTC+5:45"));
  assert_non_null(strstr(g_app->show.content.detail.chart.notes[0].notes[0]
                         .value, "20:45" DASH));
  assert_true(by_place(in_zone("Made/Up"), NULL, 20700, "UTC+5:45"));
  assert_true(by_place(in_zone("Africa/Lagos"), NULL, 20700, "UTC+5:45"));

  /* The phone's clock goes on, the place's does not */

  assert_true(by_phone(&hours_from(SPRING - 48 * 3600, 3600,
                                   false)->chart));
  c = &hours_from(SPRING - 47 * 3600, 3600, false)->chart;
  assert_true(by_clock(c, NULL, 3600) &&
              noted(c, CREDIT, CREDIT, "", "UTC+1"));
  c = in_zone("Africa/Lagos");
  assert_true(by_clock(c, "Africa/Lagos", 0) &&
              noted(c, CREDIT, CREDIT, "", "UTC+1"));
  assert_true(by_offset(SPRING - 3600, 3600, false, "UTC+1"));

  /* Tomorrow's: its own hours alone, whatever now is */

  assert_true(by_phone(&hours_from(SPRING - 47 * 3600, 3600, true)->chart));
  assert_true(by_offset(SPRING - 20 * 3600, 3600, true, "UTC+1"));
  assert_true(by_phone(&hours_from(SPRING - 2 * 3600, 7200, true)->chart));

  /* The place's goes on, the phone's does not: its time from then on, in
   * the first window or only in the second
   */

  hours_from(SPRING - 20 * 3600, 3600, false);
  assert_int_equal(pnut_tz_parse("EXM-1", &g_app->tz), 0);
  assert_true(by_phone(in_zone("")));
  assert_true(by_place(in_zone("Africa/Ceuta"), "Africa/Ceuta", 0,
                       "UTC+2"));
  hours_from(SPRING - 30 * 3600, 3600, false);
  assert_int_equal(pnut_tz_parse("EXM-1", &g_app->tz), 0);
  c = in_zone("Africa/Ceuta");
  assert_true(by_clock(c, "Africa/Ceuta", 0) &&
              noted(c, CREDIT, CREDIT, "", "UTC+2"));

  /* It goes back: each window says its own; tomorrow it is the phone's */

  hours_from(AUTUMN - 20 * 3600, 7200, false);
  assert_int_equal(pnut_tz_parse("EXM-5", &g_app->tz), 0);
  c = in_zone("Africa/Ceuta");
  assert_true(by_clock(c, "Africa/Ceuta", 0) &&
              noted(c, CREDIT, CREDIT, "UTC+2", "UTC+1"));
  hours_from(AUTUMN - 3 * 3600, 7200, true);
  assert_int_equal(pnut_tz_parse("EXM-1", &g_app->tz), 0);
  assert_true(by_phone(in_zone("Africa/Ceuta")));

  /* As text for an older system UI */

  hours_from(FIX_START, 20700, false);
  g_app->level = 5;
  weatherapp_build(g_app);
  dt = &g_app->show.content.detail;
  assert_false(dt->has_chart || g_app->show.has_tag);
  assert_int_equal(dt->items_count, 4 + WEATHERAPP_STEPS);
  assert_string_equal(dt->items[0].value.text,
                      "Open-Meteo.com" DOT "Times in UTC+5:45");
  hours_from(SPRING - 20 * 3600, 3600, false);
  g_app->level = 5;
  weatherapp_build(g_app);
  assert_string_equal(dt->items[0].value.text,
                      "Open-Meteo.com" DOT "Times in UTC+1");
  hours_from(SPRING - 2 * 3600, 7200, true);
  g_app->level = 5;
  weatherapp_build(g_app);
  assert_string_equal(dt->items[0].value.text, "Open-Meteo.com");
  free(g_app);

  /* The next hour comes, whose last one shown is the first apart */

  g_ui_level = 6;
  g_link = PNUT_NETWORK_INFO_LINK_NO_LINK;
  keep_places(false, 1);
  fix_weather(&w);
  w.start   = SPRING - 48 * 3600;
  w.now.at  = w.start;
  w.fetched = w.start;
  w.zone[0] = '\0';
  w.date    = weather_date(&w, w.start);
  assert_int_equal(weather_store_write(g_dir, 1, &w), 0);
  g_now = w.start + 3600 - 1;
  run(chart_apart);
}

/****************************************************************************
 * Name: test_chart_units
 *
 * Description:
 *   The chart in the units the owner chose, its bars and its line: 25.4 mm
 *   is an inch, 10 degrees are 50 in Fahrenheit; the least rain is not none.
 ****************************************************************************/

static void test_chart_units(void **state)
{
  FAR const pnut_ui_chart_t *c;

  g_app = calloc(1, sizeof(*g_app));
  assert_non_null(g_app);
  c = &hours_from(FIX_START, 3600, false)->chart;
  g_app->spots[1].w.hours[0].rain = 254;
  g_app->spots[1].w.hours[1].rain = 1;
  g_app->spots[1].w.hours[2].rain = 0;
  g_app->spots[1].w.hours[0].temp = 100;
  weatherapp_build(g_app);
  assert_int_equal(c->bars.values[0], 254);
  assert_int_equal(c->bars.decimals, 1);
  assert_int_equal(c->line.values[0], 10);

  weather_prefs_unit(&g_app->prefs, WEATHER_LENGTH,
                     WEATHER_UNIT(PNUT_UNIT_IN));
  weather_prefs_unit(&g_app->prefs, WEATHER_TEMPERATURE,
                     WEATHER_UNIT(PNUT_UNIT_F));
  weatherapp_build(g_app);
  assert_int_equal(c->bars.values[0], 100);
  assert_int_equal(c->bars.values[1], 1);
  assert_int_equal(c->bars.values[2], 0);
  assert_int_equal(c->bars.decimals, 2);
  assert_string_equal(c->bars.unit, " in");
  assert_int_equal(c->line.values[0], 50);
  free(g_app);
}

/****************************************************************************
 * Name: test_chart_tag
 *
 * Description:
 *   How the forecast stands, in a word in the header over the chart, which
 *   has the whole of it only below the screen's end: updating, not updated,
 *   of the last area known; an old one whose update is on its way says no
 *   more than the chart does.  In another place's time all the same.  Over
 *   the headline, which says it, the tag is the forecast's time.
 ****************************************************************************/

static bool tagged(FAR const char *text)
{
  FAR const pnut_ui_tag_t *tag = &g_app->show.tag;

  weatherapp_build(g_app);
  assert_true(g_app->show.content.detail.has_chart);
  assert_int_equal(g_app->show.has_tag, text[0] != '\0');
  return strcmp(tag->text, text) == 0 && !tag->has_at;
}

static bool under(FAR const char *text)
{
  return strcmp(g_app->show.content.detail.items[0].label, text) == 0;
}

static void test_chart_tag(void **state)
{
  FAR struct weatherapp_s *d;

  d = g_app = calloc(1, sizeof(*g_app));
  assert_non_null(g_app);
  hours_from(FIX_START, 3600, false);
  assert_true(tagged("") && under("As of 14:05"));
  d->force = true;
  assert_true(tagged(UPDATING) && under("Updating\xe2\x80\xa6"));
  d->force = false;
  d->spots[1].fail   = WEATHER_FAIL_SERVICE;
  d->spots[1].failed = g_now;
  assert_true(tagged("not updated") &&
              under("Couldn\xe2\x80\x99t update at 14:05"));
  d->tomorrow = true;
  assert_true(tagged("not updated"));
  d->tomorrow = false;
  d->screen = NOW;
  weatherapp_build(d);
  assert_string_equal(d->show.tag.text, "as of");
  assert_int_equal(d->show.tag.at, FIX_NOW);
  d->screen = HOURS;
  d->spots[1].fail = WEATHER_OK;
  d->perms[APPPERM_INTERNET - 1] = WEATHERAPP_PERM_DENIED;
  assert_true(tagged("not updated") && under("Internet not allowed"));
  d->perms[APPPERM_INTERNET - 1] = WEATHERAPP_PERM_ALLOWED;

  /* Old */

  g_now += 20 * 3600;
  assert_true(tagged("") && under("Old forecast"));
  d->online = false;
  assert_true(tagged("not updated") && under("Old forecast" DOT "offline"));
  d->online = true;
  d->spots[1].fail = WEATHER_FAIL_SERVICE;
  assert_true(tagged("not updated") &&
              under("Old forecast" DOT "no answer"));

  /* ... in another place's time: the same, the forecast's time too */

  d->spots[1].w.offset = 4 * 3600;
  assert_true(tagged("not updated") &&
              under("Old forecast" DOT "no answer"));
  assert_true(noted(&d->show.content.detail.chart, "Old" DOT CREDIT,
                    CREDIT DOT "18 Dec 14:05", "UTC+4", "UTC+4"));
  g_now -= 20 * 3600;
  assert_true(tagged("not updated") &&
              under("Couldn\xe2\x80\x99t update at 14:05"));
  assert_true(noted(&d->show.content.detail.chart, CREDIT,
                    CREDIT DOT "14:05", "UTC+4", "UTC+4"));
  d->force = true;
  assert_true(tagged(UPDATING) && under("Updating\xe2\x80\xa6"));
  d->force = false;
  d->spots[1].fail = WEATHER_OK;
  assert_true(tagged("") && under("As of 14:05"));
  d->spots[1].w.offset = 3600;

  /* Here's, of where the phone was */

  d->place = WEATHER_HERE;
  d->prefs.here = true;
  d->spots[WEATHER_HERE].w = d->spots[1].w;
  d->here_known = true;
  d->here.lat = d->spots[1].w.lat;
  d->here.lon = d->spots[1].w.lon;
  assert_true(tagged(""));
  d->here.lat += 100;
  assert_true(tagged("last area") && under("For where you last were"));

  /* ... which counts for more than an update that failed, for less than
   * that it is old
   */

  d->spots[WEATHER_HERE].fail   = WEATHER_FAIL_SERVICE;
  d->spots[WEATHER_HERE].failed = g_now;
  assert_true(tagged("last area") && under("For where you last were"));
  g_now += 20 * 3600;
  assert_true(tagged("not updated") &&
              under("Old forecast" DOT "no answer"));
  g_now -= 20 * 3600;
  d->spots[WEATHER_HERE].fail = WEATHER_OK;
  d->here.lat -= 100;
  d->loc = WEATHERAPP_LOC_NO_SIGNAL;
  assert_true(tagged("last area") &&
              under("No position" DOT "no signal"));
  d->loc = WEATHERAPP_LOC_FOUND;
  d->perms[APPPERM_LOCATION - 1] = WEATHERAPP_PERM_DENIED;
  assert_true(tagged("last area") &&
              under("No position" DOT "not allowed"));
  free(g_app);
}

/****************************************************************************
 * Name: test_headline_air
 *
 * Description:
 *   A forecast without feels-like and wind: the weather's word is in their
 *   place, but not under itself where the bold line is that word already.
 ****************************************************************************/

static void test_headline_air(void **state)
{
  FAR const pnut_ui_headline_t *h;
  FAR struct weatherapp_s *d;
  FAR struct weather_s *w;
  int i;

  d = g_app = calloc(1, sizeof(*g_app));
  assert_non_null(g_app);
  h = &hours_from(FIX_START, 3600, false)->headline;
  w = &d->spots[1].w;
  w->now.feels = WEATHER_NO_TEMP;
  w->now.wind  = WEATHER_NO_WIND;
  d->screen = NOW;
  weatherapp_build(d);
  assert_string_equal(h->bold, "Rain from 16:00");
  assert_int_equal(h->lines_count, 2);
  assert_string_equal(h->lines[0], "Cloudy");
  assert_string_equal(h->lines[1], "Open-Meteo.com");

  w->now.code = 0;
  for (i = 0; i < WEATHER_HOURS; i++)
    {
      w->hours[i].code = 0;
      w->hours[i].rain = 0;
    }

  weatherapp_build(d);
  assert_string_equal(h->bold, "Sunny");
  assert_int_equal(h->lines_count, 1);
  assert_string_equal(h->lines[0], "Open-Meteo.com");

  /* The state and the zone each have a line then */

  w->offset = 4 * 3600;
  d->spots[1].fail   = WEATHER_FAIL_SERVICE;
  d->spots[1].failed = g_now;
  weatherapp_build(d);
  assert_int_equal(h->lines_count, 3);
  assert_string_equal(h->lines[0], "Couldn\xe2\x80\x99t update at 14:05");
  assert_string_equal(h->lines[1], "Open-Meteo.com");
  assert_string_equal(h->lines[2], "Times in UTC+4");
  free(g_app);
}

/****************************************************************************
 * Name: test_decimal_sign
 *
 * Description:
 *   A number in the app's own text has the owner's decimal sign, as the
 *   system UI writes the chart's.
 ****************************************************************************/

static void decimal_sign(void)
{
  AWAIT(detail(NOW));
  option('h');
  AWAIT(detail(HOURS));
  assert_true(value(WEATHERAPP_ITEM_STEP, "4" DEG DOT "Rain 0,2 mm"));
}

static void test_decimal_sign(void **state)
{
  static struct weather_s w;

  g_link = PNUT_NETWORK_INFO_LINK_NO_LINK;
  g_decimal = ",";
  keep_places(false, 1);
  fix_weather(&w);
  assert_int_equal(weather_store_write(g_dir, 1, &w), 0);
  run(decimal_sign);
}

/****************************************************************************
 * Name: test_log
 *
 * Description:
 *   Nothing the app logs at the level of a phone in use names a place, a
 *   position, the service's address or a search's words.
 ****************************************************************************/

static void test_log(void **state)
{
  static const char * const never[] =
  {
    "Mockhaven", "Exampleton", "12.05", "1205", "111", "open-meteo",
    "21.5", "2150", "110.25", "11025", "Sample"
  };

  static CODE void (* const runs[])(void **) =
  {
    test_search, test_service_fails, test_last_area
  };

  static char log[65536];
  FAR FILE *f = tmpfile();
  ssize_t len;
  size_t i;
  int out;

  assert_non_null(f);
  fflush(stderr);
  out = dup(STDERR_FILENO);
  assert_true(dup2(fileno(f), STDERR_FILENO) >= 0);
  for (i = 0; i < sizeof(runs) / sizeof(runs[0]); i++)
    {
      runs[i](state);
      teardown(state);
      setup(state);
    }

  fflush(stderr);
  assert_true(dup2(out, STDERR_FILENO) >= 0);
  close(out);
  rewind(f);
  len = fread(log, 1, sizeof(log) - 1, f);
  fclose(f);
  assert_true(len > 0);
  log[len] = '\0';
  assert_non_null(strstr(log, "forecast asked, place 1"));
  for (i = 0; i < sizeof(never) / sizeof(never[0]); i++)
    {
      if (strstr(log, never[i]) != NULL)
        {
          fail_msg("the log says \"%s\"", never[i]);
        }
    }
}

/****************************************************************************
 * Name: test_manifest
 *
 * Description:
 *   The manifest's hosts are the source's, no more and no fewer: what the
 *   permission's sheet names is what the app reaches; rough location
 *   alone.
 ****************************************************************************/

static void test_manifest(void **state)
{
  static char toml[4096];
  FAR const struct weather_source_s *s = weather_source();
  char host[80];
  FAR char *hosts;
  FAR char *end;
  FILE *f;
  size_t n = 0;
  size_t i;

  f = fopen(ETC_DIR "/../src/apps/weather/manifest.toml", "r");
  assert_non_null(f);
  toml[fread(toml, 1, sizeof(toml) - 1, f)] = '\0';
  fclose(f);
  hosts = strstr(toml, "\nhosts = [");
  assert_non_null(hosts);
  end = strchr(hosts + 1, '\n');
  assert_non_null(end);
  *end = '\0';
  for (i = 0; i < s->nhosts; i++)
    {
      snprintf(host, sizeof(host), "\"%s\"", s->hosts[i]);
      assert_non_null(strstr(hosts, host));
    }

  for (i = 0; hosts[i] != '\0'; i++)
    {
      n += hosts[i] == '"';
    }

  assert_int_equal(n, 2 * s->nhosts);
  *end = '\n';
  assert_non_null(strstr(toml, "id = \"" WEATHER_APP_ID "\""));
  assert_non_null(strstr(toml, "\napproximate = "));
  assert_null(strstr(toml, "\nprecise"));
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_first_open, setup, teardown),
    cmocka_unit_test_setup_teardown(test_opened_again, setup, teardown),
    cmocka_unit_test_setup_teardown(test_focus_kept, setup, teardown),
    cmocka_unit_test_setup_teardown(test_focus_hours, setup, teardown),
    cmocka_unit_test_setup_teardown(test_location_refused, setup, teardown),
    cmocka_unit_test_setup_teardown(test_location_useless, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_location_withdrawn, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_area_not_sent, setup, teardown),
    cmocka_unit_test_setup_teardown(test_internet_refused, setup, teardown),
    cmocka_unit_test_setup_teardown(test_internet_withdrawn, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_closed_kept, setup, teardown),
    cmocka_unit_test_setup_teardown(test_closed_here, setup, teardown),
    cmocka_unit_test_setup_teardown(test_closed_fresh, setup, teardown),
    cmocka_unit_test_setup_teardown(test_closed_other, setup, teardown),
    cmocka_unit_test_setup_teardown(test_closed_meanwhile, setup, teardown),
    cmocka_unit_test_setup_teardown(test_withdrawn_busy, setup, teardown),
    cmocka_unit_test_setup_teardown(test_no_position, setup, teardown),
    cmocka_unit_test_setup_teardown(test_location_gone, setup, teardown),
    cmocka_unit_test_setup_teardown(test_last_area, setup, teardown),
    cmocka_unit_test_setup_teardown(test_on_screen, setup, teardown),
    cmocka_unit_test_setup_teardown(test_moved, setup, teardown),
    cmocka_unit_test_setup_teardown(test_moved_behind, setup, teardown),
    cmocka_unit_test_setup_teardown(test_moved_offline, setup, teardown),
    cmocka_unit_test_setup_teardown(test_behind, setup, teardown),
    cmocka_unit_test_setup_teardown(test_offline, setup, teardown),
    cmocka_unit_test_setup_teardown(test_no_time, setup, teardown),
    cmocka_unit_test_setup_teardown(test_service_fails, setup, teardown),
    cmocka_unit_test_setup_teardown(test_old, setup, teardown),
    cmocka_unit_test_setup_teardown(test_hours_passed, setup, teardown),
    cmocka_unit_test_setup_teardown(test_next_hour, setup, teardown),
    cmocka_unit_test_setup_teardown(test_next_day, setup, teardown),
    cmocka_unit_test_setup_teardown(test_screens, setup, teardown),
    cmocka_unit_test_setup_teardown(test_search, setup, teardown),
    cmocka_unit_test_setup_teardown(test_search_fails, setup, teardown),
    cmocka_unit_test_setup_teardown(test_search_cancelled, setup, teardown),
    cmocka_unit_test_setup_teardown(test_search_first, setup, teardown),
    cmocka_unit_test_setup_teardown(test_let_go, setup, teardown),
    cmocka_unit_test_setup_teardown(test_places, setup, teardown),
    cmocka_unit_test_setup_teardown(test_view_off, setup, teardown),
    cmocka_unit_test_setup_teardown(test_places_kept, setup, teardown),
    cmocka_unit_test_setup_teardown(test_settings, setup, teardown),
    cmocka_unit_test_setup_teardown(test_here_off_alone, setup, teardown),
    cmocka_unit_test_setup_teardown(test_not_saved, setup, teardown),
    cmocka_unit_test_setup_teardown(test_saved_late, setup, teardown),
    cmocka_unit_test_setup_teardown(test_places_not_saved, setup, teardown),
    cmocka_unit_test_setup_teardown(test_id_not_saved, setup, teardown),
    cmocka_unit_test_setup_teardown(test_not_saved_due, setup, teardown),
    cmocka_unit_test_setup_teardown(test_not_saved_unknown, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_not_saved_asking, setup, teardown),
    cmocka_unit_test_setup_teardown(test_not_saved_again, setup, teardown),
    cmocka_unit_test_setup_teardown(test_not_saved_left, setup, teardown),
    cmocka_unit_test_setup_teardown(test_resumed, setup, teardown),
    cmocka_unit_test_setup_teardown(test_refused_show, setup, teardown),
    cmocka_unit_test_setup_teardown(test_old_icons, setup, teardown),
    cmocka_unit_test_setup_teardown(test_other_zone, setup, teardown),
    cmocka_unit_test_setup_teardown(test_headline, setup, teardown),
    cmocka_unit_test_setup_teardown(test_headline_states, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chart, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chart_time, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chart_clock, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chart_units, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chart_tag, setup, teardown),
    cmocka_unit_test_setup_teardown(test_headline_air, setup, teardown),
    cmocka_unit_test_setup_teardown(test_decimal_sign, setup, teardown),
    cmocka_unit_test_setup_teardown(test_log, setup, teardown),
    cmocka_unit_test_setup_teardown(test_manifest, setup, teardown)
  };

  return cmocka_run_group_tests_name("weather_app", tests, NULL, NULL);
}
