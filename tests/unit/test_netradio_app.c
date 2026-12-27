/****************************************************************************
 * pnut-os/tests/unit/test_netradio_app.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Radio app (RFC 0037; the note of 2026-12-03, "Radio") against a fake
 * system UI, a fake Audio of the test's own (answering PlayStream and Stop,
 * publishing the audio topic), the network topic, and a directory of the
 * test's own on 127.0.0.1: its views and rows, playing and stopping as
 * Audio's remote, the stream that plays when it starts, Wi-Fi only, the
 * directory unreached, the search, the favourites, its place; the
 * internet asked for once, before the first request or for a stream that
 * plays already, and gone without.
 * Every station is made up; nothing reaches the internet.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <poll.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <netdb.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/timer.h>

#include "applist.h"
#include "fake_server.h"
#include "netradio_app.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FAKE_SHOWS    48
#define FAKE_UPDATES  48
#define FAKE_STREAMS  8
#define FAKE_VOLUMES  8
#define CLOSED        "127.0.0.1:1"   /* Nothing listens: refused at once */
#define STALL_HOST    "stall.example" /* Its first lookup held */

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

static char g_dir[] = "/tmp/pnut-netradio-app-XXXXXX";
static char g_favs[96];
static char g_last[96];
static char g_lookup[32];
static FAR struct pnut_loop_s *g_loop;
static FAR struct netradio_app_s *g_app;
static int64_t g_now;

/* The fake system UI: what it says in Welcome, what the app sent (every
 * Show, and the screen as drawn: the last Show it took, with the items
 * Updates replaced since), the Shows it refused: a List it would not take
 * (the system UI's own rule, applist.c), or the next ones the test asks it
 * to refuse; an item's Update it refuses as the system UI does (no item
 * of that id on the screen drawn)
 */

static struct pnut_ui_server_s g_ui;
static struct pnut_stream_s g_stream;
static bool g_streaming;
static uint32_t g_level;
static int g_reason;
static pnut_ui_welcome_token_t g_token;
static pnut_ui_show_request_t g_shows[FAKE_SHOWS];
static int g_nshows;
static pnut_ui_show_request_t g_show;     /* The screen as drawn */
static int g_refused;
static int g_refuse_shows;
static pnut_ui_update_request_t g_updates[FAKE_UPDATES];
static int g_nupdates;
static pnut_ui_rows_request_t g_rows;
static int g_nrows;
static pnut_ui_resume_request_t g_resume;
static int g_resumes;
static int g_leaves;

/* Ask's status and answer, and whether a sheet follows it; how many asks.
 * Allowed before, unless a test says otherwise.
 */

static int g_ask_status;
static int g_ask_answer;
static bool g_ask_coming;
static int g_asks;

/* The fake Audio: what it was asked, how it answers, its topic */

static struct pnut_audio_server_s g_audio;
static FAR struct pnut_publisher_s *g_info_pub;
static FAR struct pnut_publisher_s *g_net_pub;
static pnut_audio_stream_request_t g_streams[FAKE_STREAMS];
static int g_nstreams;
static uint32_t g_stops[FAKE_STREAMS];
static int g_nstops;
static int g_stop_status;                 /* Stop's status */
static uint32_t g_handle;                 /* The next PlayStream's */
static uint32_t g_given;                  /* The last PlayStream's */
static pnut_audio_info_t g_info0;         /* Published before the app */
static bool g_has_info0;
static int g_refuse;                      /* PlayStream's status */
static bool g_no_audio;                   /* No Audio served at all */
static int g_link;                        /* The network topic's link */

/* Its media volume, on its topic; the volumes SetMediaVolume asked for;
 * its answer held until the test gives it, or refused with a status
 */

static uint32_t g_volume;
static uint32_t g_volumes[FAKE_VOLUMES];
static int g_nvolumes;
static bool g_volume_hold;
static bool g_volume_held;
static struct pnut_request_s g_volume_req;
static int g_volume_refuse;
static pnut_audio_info_t g_info_now;      /* Its topic's last message */

/* The directory's answers */

static FAR struct fake_server_s *g_server;

/* STALL_HOST's first lookup, held until the test writes to the pipe
 * (while the test holds it)
 */

static int g_stall[2];
static bool g_holding;
static bool g_stalled;

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

int __real_getaddrinfo(FAR const char *host, FAR const char *service,
                       FAR const struct addrinfo *hints,
                       FAR struct addrinfo **res);
int __wrap_getaddrinfo(FAR const char *host, FAR const char *service,
                       FAR const struct addrinfo *hints,
                       FAR struct addrinfo **res);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A name's lookup, on the worker: STALL_HOST is 127.0.0.1, its first
 * lookup held until the test lets it go (5 s at most), as a lookup that a
 * cancel does not end; every other name as it is
 */

int __wrap_getaddrinfo(FAR const char *host, FAR const char *service,
                       FAR const struct addrinfo *hints,
                       FAR struct addrinfo **res)
{
  struct pollfd pfd;

  if (host != NULL && strcmp(host, STALL_HOST) == 0)
    {
      if (g_holding && !g_stalled)
        {
          g_stalled = true;
          pfd.fd = g_stall[0];
          pfd.events = POLLIN;
          poll(&pfd, 1, 5000);
        }

      host = "127.0.0.1";
    }

  return __real_getaddrinfo(host, service, hints, res);
}

static int64_t fake_now(FAR void *arg)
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
  ev.kind.welcome.level = 4;
  ev.kind.welcome.reason = g_reason;
  ev.kind.welcome.token = g_token;
  ev.kind.welcome.rows_per_page = 20;
  ev.kind.welcome.languages_count = 1;
  strcpy(ev.kind.welcome.languages[0], "en");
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
  if (g_nshows < FAKE_SHOWS)
    {
      g_shows[g_nshows] = *in;
    }

  g_nshows++;
  if (g_refuse_shows > 0 ||
      (in->which_content == PNUT_UI_SHOW_REQUEST_LIST_TAG &&
       applist_check(in->content.list.count, in->content.list.rows,
                     in->content.list.rows_count, in->focus) < 0))
    {
      g_refuse_shows -= g_refuse_shows > 0;
      g_refused++;
      pnut_ui_fail(server, req, PNUT_STATUS_INVALID,
                   PNUT_UI_ERROR_CODE_MALFORMED, "malformed");
      return;
    }

  g_show = *in;
  ui_ok(req, pnut_ui_show_reply);
}

static void ui_update(FAR struct pnut_ui_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_ui_update_request_t *in,
                      FAR void *arg)
{
  FAR pnut_ui_detail_t *dt = &g_show.content.detail;
  int i;

  assert_true(g_nupdates < FAKE_UPDATES);
  g_updates[g_nupdates++] = *in;
  if (in->which_change != PNUT_UI_UPDATE_REQUEST_ITEM_TAG)
    {
      ui_ok(req, pnut_ui_update_reply);
      return;
    }

  /* A Detail's item: the one of that id on the screen drawn replaced */

  for (i = 0; g_show.screen == in->screen &&
              g_show.which_content == PNUT_UI_SHOW_REQUEST_DETAIL_TAG &&
              in->change.item.id != 0 && i < dt->items_count; i++)
    {
      if (dt->items[i].id == in->change.item.id)
        {
          dt->items[i] = in->change.item;
          ui_ok(req, pnut_ui_update_reply);
          return;
        }
    }

  g_refused++;
  pnut_ui_fail(server, req, PNUT_STATUS_INVALID,
               PNUT_UI_ERROR_CODE_MALFORMED, "no such item");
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

static void ui_ask(FAR struct pnut_ui_server_s *server,
                   FAR const struct pnut_request_s *req,
                   FAR const pnut_ui_ask_request_t *in, FAR void *arg)
{
  pnut_ui_ask_reply_t out;

  assert_int_equal(in->kind,
                   PNUT_UI_PERMISSION_KIND_UI_PERMISSION_INTERNET);
  g_asks++;
  if (g_ask_status != PNUT_STATUS_OK)
    {
      pnut_ui_fail(server, req, g_ask_status, 0, NULL);
      return;
    }

  memset(&out, 0, sizeof(out));
  out.answer = g_ask_answer;
  out.coming = g_ask_coming;
  pnut_ui_ask_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_ui_handlers_s g_ui_handlers =
{
  .ask     = ui_ask,
  .open    = ui_open,
  .show    = ui_show,
  .update  = ui_update,
  .rows    = ui_rows,
  .leave   = ui_leave,
  .resume  = ui_resume,
};

/* The fake Audio */

static void audio_publish(uint32_t stream, int state, int reason,
                          uint32_t http, uint32_t kbps)
{
  FAR pnut_audio_info_t *msg = &g_info_now;

  memset(msg, 0, sizeof(*msg));
  msg->uses          = stream != 0 && state != 4 ? 1 : 0;
  msg->stream        = stream;
  msg->stream_state  = state;
  msg->stream_reason = reason;
  msg->stream_http   = http;
  msg->stream_kbps   = kbps;
  msg->volume_media  = g_volume;
  assert_int_equal(pnut_audio_info_publish(g_info_pub, msg), 0);
}

/* SetMediaVolume answered, as Audio does: the volume set, told on the
 * topic, then answered; or refused
 */

static void audio_volume_answer(FAR const struct pnut_request_s *req,
                                uint32_t volume)
{
  pnut_audio_volume_reply_t out;

  if (g_volume_refuse != PNUT_STATUS_OK)
    {
      pnut_audio_fail(&g_audio, req, g_volume_refuse, 0, "unavailable");
      return;
    }

  g_volume = volume < 10 ? volume : 10;
  g_info_now.volume_media = g_volume;
  assert_int_equal(pnut_audio_info_publish(g_info_pub, &g_info_now), 0);
  memset(&out, 0, sizeof(out));
  out.volume = g_volume;
  pnut_audio_set_media_volume_reply(&g_audio, req, PNUT_STATUS_OK, &out);
}

static void audio_set_volume(FAR struct pnut_audio_server_s *server,
                             FAR const struct pnut_request_s *req,
                             FAR const pnut_audio_volume_request_t *in,
                             FAR void *arg)
{
  assert_true(g_nvolumes < FAKE_VOLUMES);
  g_volumes[g_nvolumes++] = in->volume;
  if (g_volume_hold)
    {
      assert_false(g_volume_held);    /* One at a time */
      g_volume_req  = *req;
      g_volume_held = true;
      return;
    }

  audio_volume_answer(req, in->volume);
}

static void audio_play_stream(FAR struct pnut_audio_server_s *server,
                              FAR const struct pnut_request_s *req,
                              FAR const pnut_audio_stream_request_t *in,
                              FAR void *arg)
{
  pnut_audio_play_reply_t out;

  assert_true(g_nstreams < FAKE_STREAMS);
  g_streams[g_nstreams++] = *in;
  if (g_refuse != PNUT_STATUS_OK)
    {
      pnut_audio_fail(server, req, g_refuse,
                      g_refuse == PNUT_STATUS_INVALID ?
                      PNUT_AUDIO_ERROR_CODE_BAD_URL : 0, "refused");
      return;
    }

  memset(&out, 0, sizeof(out));
  out.handle = g_handle;
  g_given = g_handle++;
  pnut_audio_play_stream_reply(server, req, PNUT_STATUS_OK, &out);
}

static void audio_stop(FAR struct pnut_audio_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_audio_stop_request_t *in,
                       FAR void *arg)
{
  pnut_audio_reply_t out;

  assert_true(g_nstops < FAKE_STREAMS);
  g_stops[g_nstops++] = in->handle;
  if (g_stop_status != PNUT_STATUS_OK)
    {
      pnut_audio_fail(server, req, g_stop_status, 0, "not stopped");
      return;
    }

  memset(&out, 0, sizeof(out));
  pnut_audio_stop_reply(server, req, PNUT_STATUS_OK, &out);
  audio_publish(0, 0, 0, 0, 0);
}

static const struct pnut_audio_handlers_s g_audio_handlers =
{
  .stop             = audio_stop,
  .play_stream      = audio_play_stream,
  .set_media_volume = audio_set_volume,
};

static void publish_link(int link)
{
  pnut_network_info_t msg;

  memset(&msg, 0, sizeof(msg));
  msg.link = link;
  assert_int_equal(pnut_network_info_publish(g_net_pub, &msg), 0);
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

static void view(uint32_t screen, uint32_t id)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = screen;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_VIEW_CHOSEN;
  ev.kind.input.view = id;
  push(&ev);
}

/* The Form's words: submitted (Enter), or committed as the owner left
 * the row (Back, the views' menu)
 */

static void words(FAR const char *t, bool submitted)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_TEXT_TAG;
  ev.kind.text.screen = NETRADIO_SCR_FORM;
  ev.kind.text.row = NETRADIO_ROW_WORDS;
  ev.kind.text.submitted = submitted;
  strlcpy(ev.kind.text.text, t, sizeof(ev.kind.text.text));
  push(&ev);
}

static void text(FAR const char *t)
{
  words(t, true);
}

/* A step of Playing's volume, as the system UI sends it */

static void volume_to(uint32_t v)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = NETRADIO_SCR_PLAYING;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_VALUE_CHANGED;
  ev.kind.input.row = NETRADIO_ITEM_VOLUME;
  ev.kind.input.which_value = PNUT_UI_INPUT_NUMBER_TAG;
  ev.kind.input.value.number = v;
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

static void event(pb_size_t kind)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = kind;
  push(&ev);
}

/* The directory's answers: the servers' list, naming the server itself,
 * then lists of stations
 */

static void answer_servers(int conn)
{
  fake_server_reply(g_server, conn,
                    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                    "\r\n[{\"name\":\"%s\"}]", g_lookup);
}

/* Five stations: Latin, a bitrate not known, Cyrillic, Arabic alone */

static void answer_five(int conn)
{
  fake_server_reply(g_server, conn,
    "HTTP/1.0 200 OK\r\n\r\n["
    "{\"stationuuid\":\"u1\",\"name\":\"Kiwi Jazz Lounge\","
    "\"url_resolved\":\"http://kiwi.example:8000/jazz\","
    "\"tags\":\"jazz,lounge,smooth,late\",\"countrycode\":\"ZZ\","
    "\"codec\":\"MP3\",\"bitrate\":128},"
    "{\"stationuuid\":\"u2\",\"name\":\"Fjord Talk\","
    "\"url_resolved\":\"http://fjord.example/talk\",\"tags\":\"talk\","
    "\"countrycode\":\"YY\",\"codec\":\"MP3\",\"bitrate\":0},"
    "{\"stationuuid\":\"u3\",\"name\":\"\\u0420\\u0430\\u0434\\u0438\\u043e"
    " \\u041a\\u0435\\u0434\\u0440\","
    "\"url_resolved\":\"http://kedr.example/mp3\","
    "\"tags\":\"\\u043d\\u043e\\u0432\\u043e\\u0441\\u0442\\u0438,pop\","
    "\"countrycode\":\"XQ\",\"codec\":\"MP3\",\"bitrate\":96},"
    "{\"stationuuid\":\"u4\",\"name\":\"\\u0625\\u0630\\u0627\\u0639\\u0629"
    " \\u0627\\u0644\\u0646\\u062e\\u064a\\u0644\","
    "\"url_resolved\":\"http://palm.example/live\",\"tags\":\"news,talk\","
    "\"countrycode\":\"XP\",\"codec\":\"MP3\",\"bitrate\":64},"
    "{\"stationuuid\":\"u5\",\"name\":\"No Tags FM\","
    "\"url_resolved\":\"http://notags.example/\",\"codec\":\"MP3\","
    "\"bitrate\":32}]");
}

static void answer_many(int conn, int n)
{
  char *buf = malloc(FAKE_REPLY_MAX);
  size_t len = 0;
  int i;

  assert_non_null(buf);
  len += snprintf(buf + len, FAKE_REPLY_MAX - len,
                  "HTTP/1.0 200 OK\r\n\r\n[");
  for (i = 0; i < n; i++)
    {
      len += snprintf(buf + len, FAKE_REPLY_MAX - len,
                      "%s{\"name\":\"Station %02d\",\"url_resolved\":"
                      "\"http://s%d.example/\",\"codec\":\"MP3\","
                      "\"bitrate\":%d}", i > 0 ? "," : "", i, i, 64 + i);
    }

  len += snprintf(buf + len, FAKE_REPLY_MAX - len, "]");
  assert_true(len < FAKE_REPLY_MAX);
  fake_server_reply(g_server, conn, "%s", buf);
  free(buf);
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

static void run(FAR const struct step_s *steps, int nsteps)
{
  struct pnut_loop_config_s config;
  int i;

  pnut_loop_defaults(&config);
  config.rundir  = g_dir;
  config.timers  = 64;
  config.workers = 1;
  config.jobs    = 1;
  assert_int_equal(pnut_loop_create(&config, &g_loop), 0);
  assert_int_equal(pnut_ui_serve(g_loop, NETRADIO_APP_UI, 0, &g_ui_handlers,
                                 NULL, &g_ui), 0);
  if (!g_no_audio)
    {
      assert_int_equal(pnut_audio_serve(g_loop, NETRADIO_APP_AUDIO, 0,
                                        &g_audio_handlers, NULL, &g_audio),
                       0);
    }

  assert_int_equal(pnut_audio_info_advertise(g_loop, &g_info_pub), 0);
  assert_int_equal(pnut_network_info_advertise(g_loop, &g_net_pub), 0);
  publish_link(g_link);
  if (g_has_info0)
    {
      assert_int_equal(pnut_audio_info_publish(g_info_pub, &g_info0), 0);
    }

  /* The app as made, but its files, its directory (on 127.0.0.1, local
   * addresses allowed) and its clock the test's
   */

  g_app->favs_path = g_favs;
  g_app->last_path = g_last;
  g_app->lookup    = g_lookup;
  g_app->fallback  = CLOSED;
  g_app->local     = true;
  g_app->now       = fake_now;
  assert_int_equal(pnut_module_add(g_loop, &g_app->module), 0);
  for (i = 0; i < nsteps; i++)
    {
      assert_int_equal(pnut_timer_start(g_loop, steps[i].at, 0,
                                        step_timer, (FAR void *)&steps[i],
                                        NULL), 0);
    }

  pnut_loop_run(g_loop);
  pnut_topic_unadvertise(g_info_pub);
  pnut_topic_unadvertise(g_net_pub);
  if (!g_no_audio)
    {
      pnut_audio_close(&g_audio);
    }

  pnut_ui_close(&g_ui);
  pnut_loop_destroy(g_loop);
  if (g_server != NULL)
    {
      fake_server_end(g_server);
    }
}

/* The directory of the tests: its servers' list, then each answer */

static void directory(int conns)
{
  g_server = fake_server_new(conns);
  snprintf(g_lookup, sizeof(g_lookup), "127.0.0.1:%u", g_server->port);
  answer_servers(0);
}

static int setup(void **state)
{
  strcpy(g_dir, "/tmp/pnut-netradio-app-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  snprintf(g_favs, sizeof(g_favs), "%s/data/favourites", g_dir);
  snprintf(g_last, sizeof(g_last), "%s/data/last", g_dir);
  strcpy(g_lookup, CLOSED);
  g_app = calloc(1, sizeof(*g_app));
  assert_non_null(g_app);
  netradio_app_init(g_app);
  g_now = 1000000;
  g_streaming = false;
  g_level = 0;
  g_reason = PNUT_UI_WELCOME_REASON_OPENED;
  memset(&g_token, 0, sizeof(g_token));
  g_nshows = g_nupdates = g_nrows = g_resumes = g_leaves = 0;
  g_refused = g_refuse_shows = 0;
  g_ask_status = PNUT_STATUS_OK;
  g_ask_answer = PNUT_UI_ANSWER_UI_ANSWER_ALLOWED;
  g_ask_coming = false;
  g_asks = 0;
  g_nstreams = g_nstops = 0;
  g_stop_status = PNUT_STATUS_OK;
  g_handle = 7;
  g_given = 0;
  g_has_info0 = false;
  g_refuse = PNUT_STATUS_OK;
  g_no_audio = false;
  g_link = PNUT_NETWORK_INFO_LINK_WIFI;
  g_server = NULL;
  memset(&g_show, 0, sizeof(g_show));
  g_volume = 6;
  g_nvolumes = 0;
  g_volume_hold = g_volume_held = false;
  g_volume_refuse = PNUT_STATUS_OK;
  memset(&g_info_now, 0, sizeof(g_info_now));
  return 0;
}

static int teardown(void **state)
{
  int refused = g_refused;
  char cmd[64];

  free(g_app);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
  assert_int_equal(system(cmd), 0);

  /* Every Show taken, unless the test made the fake refuse it (and set
   * g_refused back once it checked)
   */

  assert_int_equal(refused, 0);
  return 0;
}

/* The latest Show of a screen, from the end */

static FAR const pnut_ui_show_request_t *last_of(uint32_t screen)
{
  int i;

  for (i = (g_nshows < FAKE_SHOWS ? g_nshows : FAKE_SHOWS) - 1; i >= 0;
       i--)
    {
      if (g_shows[i].screen == screen)
        {
          return &g_shows[i];
        }
    }

  fail_msg("no Show of screen %u", (unsigned)screen);
  return NULL;
}

/* How many Shows of a screen were sent */

static int shows_of(uint32_t screen)
{
  int n = 0;
  int i;

  for (i = 0; i < g_nshows && i < FAKE_SHOWS; i++)
    {
      n += g_shows[i].screen == screen;
    }

  return n;
}

/* A Detail's item by its label, or NULL */

static FAR const pnut_ui_item_t *item_of(FAR const pnut_ui_show_request_t
                                         *in, FAR const char *label)
{
  int i;

  assert_int_equal(in->which_content, PNUT_UI_SHOW_REQUEST_DETAIL_TAG);
  for (i = 0; i < in->content.detail.items_count; i++)
    {
      if (strcmp(in->content.detail.items[i].label, label) == 0)
        {
          return &in->content.detail.items[i];
        }
    }

  return NULL;
}

/* A text item's text, by its label, or NULL */

static FAR const char *item(FAR const pnut_ui_show_request_t *in,
                            FAR const char *label)
{
  FAR const pnut_ui_item_t *it = item_of(in, label);

  if (it == NULL)
    {
      return NULL;
    }

  assert_int_equal(it->which_value, PNUT_UI_ITEM_TEXT_TAG);
  return it->value.text;
}

/* The Volume item's level (of 10, its id Playing's), or -1 for none */

static int volume_of(FAR const pnut_ui_show_request_t *in)
{
  FAR const pnut_ui_item_t *it = item_of(in, "Volume");

  if (it == NULL)
    {
      return -1;
    }

  assert_int_equal(it->id, NETRADIO_ITEM_VOLUME);
  assert_int_equal(it->which_value, PNUT_UI_ITEM_LEVEL_TAG);
  assert_int_equal(it->value.level.max, 10);
  return it->value.level.value;
}

/* How many item Updates of Playing were sent from index from, and the
 * last one's item of that id (NULL: none)
 */

static int item_updates(int from, uint32_t id,
                        FAR const pnut_ui_item_t **last)
{
  int n = 0;
  int i;

  *last = NULL;
  for (i = from; i < g_nupdates; i++)
    {
      if (g_updates[i].which_change == PNUT_UI_UPDATE_REQUEST_ITEM_TAG)
        {
          assert_int_equal(g_updates[i].screen, NETRADIO_SCR_PLAYING);
          n++;
          if (g_updates[i].change.item.id == id)
            {
              *last = &g_updates[i].change.item;
            }
        }
    }

  return n;
}

static bool has_option(FAR const pnut_ui_show_request_t *in, uint32_t id)
{
  int i;

  for (i = 0; i < in->options_count; i++)
    {
      if (in->options[i].id == id)
        {
          return true;
        }
    }

  return false;
}

static void write_text(FAR const char *path, FAR const char *body)
{
  char cmd[160];
  FAR FILE *f;

  snprintf(cmd, sizeof(cmd), "mkdir -p %s/data", g_dir);
  assert_int_equal(system(cmd), 0);
  f = fopen(path, "w");
  assert_non_null(f);
  fputs(body, f);
  fclose(f);
}

/* Steps */

static void press_back(void)
{
  input(g_show.screen, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static void open_first(void)
{
  input(NETRADIO_SCR_POPULAR, PNUT_UI_INPUT_ACTION_ROW_OPENED, 1, 0);
}

static void enter_playing(void)
{
  input(NETRADIO_SCR_PLAYING, PNUT_UI_INPUT_ACTION_ROW_OPENED,
        NETRADIO_ITEM_STATE, 0);
}

static void topic_connecting(void)
{
  audio_publish(g_given, PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_CONNECTING, 0,
                0, 0);
}

static void topic_playing(void)
{
  audio_publish(g_given, PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_PLAYING, 0, 0,
                128);
}

static void topic_buffering(void)
{
  audio_publish(g_given, PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_BUFFERING, 0,
                0, 128);
}

static void minutes_later(void)
{
  g_now += 125000;                /* 2 min 5 s */
}

static void stop_event(void)
{
  event(PNUT_UI_EVENT_STOP_TAG);
}

/****************************************************************************
 * Name: test_app_popular
 *
 * Description:
 *   Opened with Wi-Fi and no favourites: Popular, Busy while the
 *   directory answers (on the worker), then its List: the views Popular,
 *   Search, Favourites (0); a row's name and its tags and bitrate ("jazz,
 *   lounge, smooth · 128 kbps"), a bitrate not known left out, Cyrillic
 *   spelled, a name in Arabic alone told by its country and tags.  The
 *   requests: the directory's client name alone.  Back leaves.
 ****************************************************************************/

static void test_app_popular(void **state)
{
  static const struct step_s steps[] =
  {
    { 1500, press_back },
    { 1800, NULL },
  };

  FAR const pnut_ui_show_request_t *busy;
  FAR const pnut_ui_show_request_t *list;
  FAR const pnut_ui_row_t *rows;

  directory(2);
  answer_five(1);
  fake_server_go(g_server);
  run(steps, 2);

  assert_int_equal(g_level, 3);
  assert_true(g_nshows >= 2);
  busy = &g_shows[0];
  assert_int_equal(busy->screen, NETRADIO_SCR_POPULAR);
  assert_int_equal(busy->which_content, PNUT_UI_SHOW_REQUEST_BUSY_TAG);
  assert_string_equal(busy->content.busy.heading,
                      "Finding stations\xe2\x80\xa6");
  assert_true(busy->content.busy.cancel);
  assert_true(busy->has_views);

  list = last_of(NETRADIO_SCR_POPULAR);
  assert_int_equal(list->which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_string_equal(list->title, "Popular");
  assert_string_equal(list->middle, "Play");
  assert_int_equal(list->views.views_count, 3);
  assert_int_equal(list->views.view, NETRADIO_VIEW_POPULAR);
  assert_string_equal(list->views.views[0].label, "Popular");
  assert_string_equal(list->views.views[1].label, "Search");
  assert_string_equal(list->views.views[2].label, "Favourites");
  assert_true(list->views.views[2].has_count);
  assert_int_equal(list->views.views[2].count, 0);
  assert_true(has_option(list, NETRADIO_OPT_ADD));
  assert_true(has_option(list, NETRADIO_OPT_REFRESH));
  assert_false(has_option(list, NETRADIO_OPT_NOW));   /* Nothing asked */

  assert_int_equal(list->content.list.count, 5);
  assert_int_equal(list->content.list.rows_count, 5);
  rows = list->content.list.rows;
  assert_int_equal(rows[0].id, 1);
  assert_string_equal(rows[0].title, "Kiwi Jazz Lounge");
  assert_string_equal(rows[0].detail,
                      "jazz, lounge, smooth \xc2\xb7 128 kbps");
  assert_string_equal(rows[1].title, "Fjord Talk");
  assert_string_equal(rows[1].detail, "talk");
  assert_string_equal(rows[2].title, "Radio Kedr");
  assert_string_equal(rows[2].detail, "novosti, pop \xc2\xb7 96 kbps");
  assert_string_equal(rows[3].title, "XP \xc2\xb7 news, talk");
  assert_string_equal(rows[3].detail, "64 kbps");
  assert_string_equal(rows[4].title, "No Tags FM");
  assert_string_equal(rows[4].detail, "32 kbps");
  assert_int_equal(rows[0].which_value, 0);

  assert_int_equal(g_asks, 1);            /* Allowed before: at once */
  assert_int_equal(g_leaves, 1);
  assert_memory_equal(g_server->request[0], "GET /json/servers ", 18);
  assert_non_null(strstr(g_server->request[1], "GET /json/stations/search?"
                         "codec=MP3&is_https=false"));
  assert_non_null(strstr(g_server->request[1],
                         "\r\nUser-Agent: pnut-radio/0.1\r\n"));
  assert_int_equal(g_nstreams, 0);
}

/****************************************************************************
 * Name: test_app_play
 *
 * Description:
 *   A row opened: Audio asked to PlayStream its URL as media, Playing
 *   shown at once (Connecting..., the volume, the bitrate and the time
 *   played a dash each), then as the audio topic says: Playing, the
 *   volume, the bitrate as decoded, the time played by the minute,
 *   Buffering... (each changed by its item's Update, no Show); the list's
 *   row marked playing.  Enter stops it (Stop with Audio's handle):
 *   Stopped, the bitrate and the time played gone; Enter again plays it
 *   again.  The station asked for is kept in its file.  Leaving the app
 *   never stops the stream.
 ****************************************************************************/

static pnut_ui_show_request_t g_seen[8];   /* Playing as drawn */
static int g_seen_shows[8];                /* Shows of Playing by then */

static void see(int i)
{
  assert_int_equal(g_show.screen, NETRADIO_SCR_PLAYING);
  g_seen[i] = g_show;
  g_seen_shows[i] = shows_of(NETRADIO_SCR_PLAYING);
}

static void see_connecting(void)
{
  see(0);
}

static void see_playing(void)
{
  see(1);
}

static void see_later(void)
{
  see(2);
}

static void see_buffering(void)
{
  see(3);
}

static void see_stopped(void)
{
  see(4);
}

static void topic_ended(void)
{
  audio_publish(g_given, PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_FAILED,
                PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_ENDED, 0, 0);
}

static void back_to_list(void)
{
  input(NETRADIO_SCR_PLAYING, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static void test_app_play(void **state)
{
  static const struct step_s steps[] =
  {
    { 1200, open_first },
    { 1400, see_connecting },
    { 1500, topic_connecting },
    { 1700, topic_playing },
    { 1900, see_playing },
    { 2000, minutes_later },
    { 2100, topic_buffering },
    { 2300, see_buffering },
    { 2400, topic_playing },
    { 2600, see_later },
    { 2700, back_to_list },
    { 2800, topic_ended },        /* Its row's mark taken off */
    { 2900, enter_playing },      /* About a screen it left: nothing */
    { 3000, open_first },
    { 3300, topic_playing },
    { 3500, enter_playing },
    { 3800, see_stopped },
    { 3900, enter_playing },
    { 4200, stop_event },
    { 4600, NULL },
  };

  FAR const pnut_ui_update_request_t *up = NULL;
  FAR const pnut_ui_show_request_t *in;
  struct netradio_last_s last;
  int nrows = 0;
  int i;

  directory(2);
  answer_five(1);
  fake_server_go(g_server);
  run(steps, sizeof(steps) / sizeof(steps[0]));

  /* Asked of Audio: its URL, as media */

  assert_int_equal(g_nstreams, 3);
  assert_string_equal(g_streams[0].url, "http://kiwi.example:8000/jazz");
  assert_int_equal(g_streams[0].use, PNUT_AUDIO_USE_AUDIO_USE_MEDIA);

  in = &g_seen[0];
  assert_string_equal(in->title, "Kiwi Jazz Lounge");
  assert_int_equal(in->focus, NETRADIO_ITEM_STATE);
  assert_int_equal(in->content.detail.items[0].id, NETRADIO_ITEM_STATE);
  assert_string_equal(item(in, "Now"), "Connecting\xe2\x80\xa6");
  assert_string_equal(in->middle, "Stop");
  assert_true(has_option(in, NETRADIO_OPT_ADD));
  assert_true(has_option(in, NETRADIO_OPT_STOP));
  assert_string_equal(item(in, "Tags"), "jazz, lounge, smooth");

  /* Audio's topic not heard yet: the volume, the bitrate and the time
   * played there already, a dash each
   */

  assert_string_equal(item(in, "Volume"), "\xe2\x80\x94");
  assert_int_equal(item_of(in, "Volume")->id, NETRADIO_ITEM_VOLUME);
  assert_string_equal(item(in, "Bitrate"), "\xe2\x80\x94");
  assert_int_equal(item_of(in, "Bitrate")->id, NETRADIO_ITEM_BITRATE);
  assert_string_equal(item(in, "Played"), "\xe2\x80\x94");
  assert_int_equal(item_of(in, "Played")->id, NETRADIO_ITEM_PLAYED);
  assert_int_equal(in->content.detail.items_count, 5);

  /* Playing: the volume under Now, as the topic says, then the bitrate
   * and the time played, their items replaced in place: no Show since
   * Connecting's
   */

  in = &g_seen[1];
  assert_string_equal(item(in, "Now"), "Playing");
  assert_int_equal(volume_of(in), 6);
  assert_string_equal(in->content.detail.items[1].label, "Volume");
  assert_string_equal(item(in, "Bitrate"), "128 kbps");
  assert_int_equal(item_of(in, "Bitrate")->id, NETRADIO_ITEM_BITRATE);
  assert_string_equal(item(in, "Played"), "0 min");
  assert_int_equal(item_of(in, "Played")->id, NETRADIO_ITEM_PLAYED);
  assert_int_equal(g_seen_shows[0], 1);
  assert_int_equal(g_seen_shows[1], 1);

  /* Buffering..., Playing again two minutes on: no Show, their items
   * updated
   */

  in = &g_seen[3];
  assert_string_equal(item(in, "Now"), "Buffering\xe2\x80\xa6");
  assert_string_equal(item(in, "Played"), "2 min");

  in = &g_seen[2];
  assert_string_equal(item(in, "Now"), "Playing");
  assert_string_equal(item(in, "Played"), "2 min");
  assert_int_equal(g_seen_shows[2], g_seen_shows[1]);

  /* Back on the list, its first row marked playing */

  in = last_of(NETRADIO_SCR_POPULAR);
  assert_int_equal(in->which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_int_equal(in->content.list.rows[0].which_value,
                   PNUT_UI_ROW_TEXT_TAG);
  assert_string_equal(in->content.list.rows[0].value.text, "Playing");
  assert_int_equal(in->focus, 1);

  /* The stream ended while the list was on top: its row replaced, the
   * mark off (the one row's Update)
   */

  for (i = 0; i < g_nupdates; i++)
    {
      if (g_updates[i].which_change != PNUT_UI_UPDATE_REQUEST_ITEM_TAG)
        {
          up = &g_updates[i];
          nrows++;
        }
    }

  assert_int_equal(nrows, 1);
  assert_int_equal(up->screen, NETRADIO_SCR_POPULAR);
  assert_int_equal(up->which_change, PNUT_UI_UPDATE_REQUEST_ROW_TAG);
  assert_int_equal(up->change.row.id, 1);
  assert_int_equal(up->change.row.which_value, 0);
  assert_string_equal(up->change.row.detail,
                      "jazz, lounge, smooth \xc2\xb7 128 kbps");

  /* Enter stopped it, by Audio's handle (the second stream's); Enter
   * played it again
   */

  assert_int_equal(g_nstops, 1);
  assert_int_equal(g_stops[0], 8);
  in = &g_seen[4];
  assert_string_equal(item(in, "Now"), "Stopped");
  assert_string_equal(in->middle, "Play");
  assert_false(has_option(in, NETRADIO_OPT_STOP));
  assert_null(item(in, "Played"));
  assert_null(item(in, "Bitrate"));
  assert_int_equal(volume_of(in), 6);
  assert_string_equal(g_streams[2].url, "http://kiwi.example:8000/jazz");

  /* Leaving stopped nothing; what it asked for last is kept */

  assert_int_equal(g_leaves, 1);
  assert_int_equal(netradio_store_read_last(g_last, &last), 0);
  assert_string_equal(last.station.name, "Kiwi Jazz Lounge");
  assert_string_equal(last.station.url, "http://kiwi.example:8000/jazz");
  assert_int_equal(last.handle, 9);

  for (i = 0; i < g_nshows && i < FAKE_SHOWS; i++)
    {
      assert_int_not_equal(g_shows[i].screen, 0);
    }
}

/****************************************************************************
 * Name: test_app_quiet
 *
 * Description:
 *   A message of the audio topic that changes nothing Playing shows (here
 *   its uses; on the device, the stream's buffer, told once a second) is
 *   kept, but Playing is not built again: the clock two minutes on, no
 *   Show nor Update says so.  One whose state changed shows it, the
 *   minutes with it (#193), by the two items' Updates.
 ****************************************************************************/

static int g_quiet;
static int g_quiet_updates;

static void topic_uses(void)
{
  pnut_audio_info_t msg;

  memset(&msg, 0, sizeof(msg));
  msg.uses         = 3;
  msg.stream       = g_given;
  msg.stream_state = PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_PLAYING;
  msg.stream_kbps  = 128;
  msg.volume_media = g_volume;
  assert_int_equal(pnut_audio_info_publish(g_info_pub, &msg), 0);
}

static void count_quiet(void)
{
  FAR const pnut_ui_show_request_t *in = &g_show;   /* As drawn */

  assert_int_equal(in->screen, NETRADIO_SCR_PLAYING);
  assert_string_equal(item(in, "Now"), "Playing");
  assert_string_equal(item(in, "Played"), "0 min");
  g_quiet = shows_of(NETRADIO_SCR_PLAYING);
  g_quiet_updates = g_nupdates;
}

static void see_quiet(void)
{
  assert_int_equal(g_app->info.uses, 3);
  assert_int_equal(shows_of(NETRADIO_SCR_PLAYING), g_quiet);
  assert_int_equal(g_nupdates, g_quiet_updates);
}

static void test_app_quiet(void **state)
{
  static const struct step_s steps[] =
  {
    { 1200, open_first },
    { 1500, topic_playing },
    { 1700, count_quiet },
    { 1800, minutes_later },
    { 1900, topic_uses },
    { 2100, see_quiet },
    { 2200, topic_buffering },
    { 2400, NULL },
  };

  FAR const pnut_ui_item_t *it;

  directory(2);
  answer_five(1);
  fake_server_go(g_server);
  run(steps, sizeof(steps) / sizeof(steps[0]));

  assert_int_equal(shows_of(NETRADIO_SCR_PLAYING), g_quiet);
  assert_int_equal(item_updates(g_quiet_updates, NETRADIO_ITEM_STATE, &it),
                   2);
  assert_string_equal(it->value.text, "Buffering\xe2\x80\xa6");
  item_updates(g_quiet_updates, NETRADIO_ITEM_PLAYED, &it);
  assert_non_null(it);
  assert_string_equal(it->value.text, "2 min");
  assert_string_equal(item(&g_show, "Now"), "Buffering\xe2\x80\xa6");
  assert_string_equal(item(&g_show, "Played"), "2 min");
}

/****************************************************************************
 * Name: test_app_reasons
 *
 * Description:
 *   Can't play this station, with why in plain words: no answer, the
 *   station answered 404, not MP3, https, ended, the speaker; and the
 *   app's own, when Audio does not take it: Audio plays no streams yet
 *   (a PlayStream not served), or is not there at all.
 ****************************************************************************/

/* Audio's reasons, 1 to 6, the HTTP status with 2, and their words */

static const uint32_t g_reason_http[] =
{
  0, 404, 0, 0, 0, 0
};

static FAR const char *const g_reason_words[] =
{
  "The station didn\xe2\x80\x99t answer",
  "The station answered 404",
  "It doesn\xe2\x80\x99t send MP3",
  "It needs https: not yet",
  "The station ended the stream",
  "The speaker isn\xe2\x80\x99t working",
};

static char g_whys[6][65];
static int g_nwhys;

static void fail_next(void)
{
  audio_publish(g_given, PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_FAILED,
                g_nwhys + 1, g_reason_http[g_nwhys], 0);
}

static void see_why(void)
{
  FAR const pnut_ui_show_request_t *in = last_of(NETRADIO_SCR_PLAYING);

  assert_string_equal(item(in, "Now"),
                      "Can\xe2\x80\x99t play this station");
  assert_string_equal(in->middle, "Play");
  strlcpy(g_whys[g_nwhys++], item(in, "Why"), sizeof(g_whys[0]));
}

static void test_app_reasons(void **state)
{
  static const struct step_s steps[] =
  {
    { 1200, open_first },
    { 1400, fail_next },
    { 1600, see_why },
    { 1700, fail_next },
    { 1900, see_why },
    { 2000, fail_next },
    { 2200, see_why },
    { 2300, fail_next },
    { 2500, see_why },
    { 2600, fail_next },
    { 2800, see_why },
    { 2900, fail_next },
    { 3100, see_why },
    { 3200, NULL },
  };

  int i;

  directory(2);
  answer_five(1);
  fake_server_go(g_server);
  g_nwhys = 0;
  run(steps, sizeof(steps) / sizeof(steps[0]));
  assert_int_equal(g_nwhys, 6);
  for (i = 0; i < 6; i++)
    {
      assert_string_equal(g_whys[i], g_reason_words[i]);
    }
}

static void see_refused(void)
{
  FAR const pnut_ui_show_request_t *in = last_of(NETRADIO_SCR_PLAYING);

  assert_string_equal(item(in, "Now"),
                      "Can\xe2\x80\x99t play this station");
  strlcpy(g_whys[g_nwhys++], item(in, "Why"), sizeof(g_whys[0]));
}

static void test_app_refused(void **state)
{
  static const struct step_s steps[] =
  {
    { 1200, open_first },
    { 1500, see_refused },
    { 1600, NULL },
  };

  directory(2);
  answer_five(1);
  fake_server_go(g_server);
  g_nwhys  = 0;
  g_refuse = PNUT_STATUS_NOTFOUND;
  run(steps, sizeof(steps) / sizeof(steps[0]));
  assert_string_equal(g_whys[0], "Audio can\xe2\x80\x99t play streams yet");
}

static void test_app_no_audio(void **state)
{
  static const struct step_s steps[] =
  {
    { 1200, open_first },
    { 1500, see_refused },
    { 1600, NULL },
  };

  directory(2);
  answer_five(1);
  fake_server_go(g_server);
  g_nwhys    = 0;
  g_no_audio = true;
  run(steps, sizeof(steps) / sizeof(steps[0]));
  assert_int_equal(g_nstreams, 0);
  assert_string_equal(g_whys[0], "Audio isn\xe2\x80\x99t answering");
}

/****************************************************************************
 * Name: test_app_remote
 *
 * Description:
 *   Started while a stream plays: the station it asked for read from its
 *   file, and Playing shown at once with its name, as the topic says;
 *   Stop by that handle.  A stream of another handle is shown as a
 *   station not known (the time it played not known: a dash), and Stop
 *   stops it.  Stopped by the system UI, the app leaves and the stream
 *   plays on.
 ****************************************************************************/

static void test_app_remote(void **state)
{
  static const struct step_s steps[] =
  {
    { 600, enter_playing },
    { 900, NULL },
  };

  FAR const pnut_ui_show_request_t *in;

  write_text(g_last, "pnut-radio last 1\n9\t999000\n"
             "128\tZZ\tu1\thttp://kiwi.example:8000/jazz\tjazz\t"
             "Kiwi Jazz Lounge\n");
  g_has_info0 = true;
  memset(&g_info0, 0, sizeof(g_info0));
  g_info0.stream = 9;
  g_info0.stream_state = PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_PLAYING;
  g_info0.stream_kbps = 128;
  run(steps, sizeof(steps) / sizeof(steps[0]));

  in = &g_shows[0];
  assert_int_equal(in->screen, NETRADIO_SCR_PLAYING);
  assert_string_equal(in->title, "Kiwi Jazz Lounge");
  assert_string_equal(item(in, "Now"), "Playing");
  assert_string_equal(item(in, "Bitrate"), "128 kbps");
  assert_string_equal(item(in, "Played"), "0 min");
  assert_true(has_option(in, NETRADIO_OPT_ADD));
  assert_int_equal(g_nstops, 1);
  assert_int_equal(g_stops[0], 9);
  assert_int_equal(g_app->lists[0].state, NETRADIO_LIST_NONE);
}

static void test_app_foreign(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, enter_playing },
    { 700, stop_event },
    { 1000, NULL },
  };

  FAR const pnut_ui_show_request_t *in;

  write_text(g_last, "pnut-radio last 1\n9\t999000\n"
             "128\tZZ\tu1\thttp://kiwi.example:8000/jazz\tjazz\t"
             "Kiwi Jazz Lounge\n");
  g_has_info0 = true;
  memset(&g_info0, 0, sizeof(g_info0));
  g_info0.stream = 12;
  g_info0.stream_state = PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_BUFFERING;
  g_link = PNUT_NETWORK_INFO_LINK_NO_LINK;
  run(steps, sizeof(steps) / sizeof(steps[0]));

  in = &g_shows[0];
  assert_int_equal(in->screen, NETRADIO_SCR_PLAYING);
  assert_string_equal(in->title, "Station");
  assert_string_equal(item(in, "Now"), "Buffering\xe2\x80\xa6");
  assert_string_equal(item(in, "Played"), "\xe2\x80\x94");  /* Not known */
  assert_false(has_option(in, NETRADIO_OPT_ADD));
  assert_string_equal(in->middle, "Stop");
  assert_int_equal(g_nstops, 1);
  assert_int_equal(g_stops[0], 12);
  assert_int_equal(g_leaves, 1);
}

/****************************************************************************
 * Name: test_app_wifi
 *
 * Description:
 *   Without Wi-Fi (mobile data is none), the Empty that says so in place
 *   of the list, the directory not asked; Wi-Fi up, Popular read and
 *   shown.  On Playing without Wi-Fi, Play off.
 ****************************************************************************/

static void wifi_up(void)
{
  publish_link(PNUT_NETWORK_INFO_LINK_WIFI);
}

static void wifi_down(void)
{
  publish_link(PNUT_NETWORK_INFO_LINK_NO_LINK);
}

static void stop_playing(void)
{
  input(NETRADIO_SCR_PLAYING, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 0,
        NETRADIO_OPT_STOP);
}

static void test_app_wifi(void **state)
{
  static const struct step_s steps[] =
  {
    { 500, wifi_up },
    { 1500, open_first },
    { 1700, stop_playing },
    { 1900, wifi_down },
    { 2100, enter_playing },      /* No Wi-Fi: not played again */
    { 2300, NULL },
  };

  FAR const pnut_ui_show_request_t *in;

  directory(2);
  answer_five(1);
  fake_server_go(g_server);
  g_link = PNUT_NETWORK_INFO_LINK_MOBILE;
  run(steps, sizeof(steps) / sizeof(steps[0]));

  in = &g_shows[0];
  assert_int_equal(in->screen, NETRADIO_SCR_POPULAR);
  assert_int_equal(in->which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  assert_string_equal(in->content.empty.heading,
                      "Connect to Wi-Fi to play radio");
  assert_true(in->middle_off);
  assert_true(in->has_views);

  in = last_of(NETRADIO_SCR_POPULAR);
  assert_int_equal(in->which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);

  in = last_of(NETRADIO_SCR_PLAYING);
  assert_string_equal(item(in, "Now"), "Stopped");
  assert_string_equal(item(in, "Wi-Fi"), "Connect to Wi-Fi to play radio");
  assert_true(in->middle_off);
  assert_int_equal(g_nstreams, 1);
}

/****************************************************************************
 * Name: test_app_unreachable
 *
 * Description:
 *   The directory not reached (its servers' list and the server asked
 *   both refuse): "Can't reach the station directory" with Try again,
 *   which reads it again.
 ****************************************************************************/

static char g_good[32];

static void try_again(void)
{
  g_app->lookup = g_good;
  input(NETRADIO_SCR_POPULAR, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
}

static FAR const pnut_ui_show_request_t *g_failed;

static void see_failed(void)
{
  static pnut_ui_show_request_t copy;

  copy = *last_of(NETRADIO_SCR_POPULAR);
  g_failed = &copy;
}

static void test_app_unreachable(void **state)
{
  static const struct step_s steps[] =
  {
    { 1500, see_failed },
    { 1600, try_again },
    { 2800, NULL },
  };

  FAR const pnut_ui_show_request_t *in;

  g_server = fake_server_new(2);
  snprintf(g_good, sizeof(g_good), "127.0.0.1:%u", g_server->port);
  fake_server_reply(g_server, 0, "HTTP/1.1 200 OK\r\n\r\n"
                    "[{\"name\":\"%s\"}]", g_good);
  answer_five(1);
  fake_server_go(g_server);
  run(steps, sizeof(steps) / sizeof(steps[0]));

  in = g_failed;
  assert_int_equal(in->which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  assert_string_equal(in->content.empty.heading,
                      "Can\xe2\x80\x99t reach the station directory");
  assert_string_equal(in->middle, "Try again");
  assert_true(in->has_views);

  in = last_of(NETRADIO_SCR_POPULAR);
  assert_int_equal(in->which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_int_equal(in->content.list.count, 5);
}

/****************************************************************************
 * Name: test_app_search
 *
 * Description:
 *   The Search view: its Form, one text field, Station name; the words
 *   submitted, Busy (Searching...), the results as the Search view, the
 *   words in the request; New search, the Form with the words, Back to the
 *   results; words that find nothing, "No stations found".
 ****************************************************************************/

static void choose_search(void)
{
  view(NETRADIO_SCR_POPULAR, NETRADIO_VIEW_SEARCH);
}

static void type_kiwi(void)
{
  text("  Kiwi Jazz ");
}

static void new_search(void)
{
  input(NETRADIO_SCR_SEARCH, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 1,
        NETRADIO_OPT_SEARCH);
}

static void type_nothing(void)
{
  text("Zzyzx");
}

static void test_app_search(void **state)
{
  static const struct step_s steps[] =
  {
    { 1200, choose_search },
    { 1400, type_kiwi },
    { 2400, new_search },
    { 2600, press_back },         /* The Form: to the results */
    { 2800, new_search },
    { 3000, type_nothing },
    { 4000, NULL },
  };

  FAR const pnut_ui_show_request_t *in;
  int i;
  int form = -1;
  int busy = -1;
  int list = -1;

  directory(4);
  answer_five(1);
  fake_server_reply(g_server, 2, "HTTP/1.0 200 OK\r\n\r\n["
                    "{\"name\":\"Kiwi Jazz Lounge\",\"url_resolved\":"
                    "\"http://kiwi.example:8000/jazz\",\"codec\":\"MP3\","
                    "\"bitrate\":128}]");
  fake_server_reply(g_server, 3, "HTTP/1.0 200 OK\r\n\r\n[]");
  fake_server_go(g_server);
  run(steps, sizeof(steps) / sizeof(steps[0]));

  for (i = 0; i < g_nshows && i < FAKE_SHOWS; i++)
    {
      if (g_shows[i].screen == NETRADIO_SCR_FORM && form < 0)
        {
          form = i;
        }

      if (g_shows[i].screen == NETRADIO_SCR_SEARCH &&
          g_shows[i].which_content == PNUT_UI_SHOW_REQUEST_BUSY_TAG &&
          busy < 0)
        {
          busy = i;
        }

      if (g_shows[i].screen == NETRADIO_SCR_SEARCH &&
          g_shows[i].which_content == PNUT_UI_SHOW_REQUEST_LIST_TAG &&
          list < 0)
        {
          list = i;
        }
    }

  assert_true(form >= 0 && busy > form && list > busy);
  in = &g_shows[form];
  assert_string_equal(in->title, "Search");
  assert_int_equal(in->which_content, PNUT_UI_SHOW_REQUEST_FORM_TAG);
  assert_int_equal(in->content.form.rows_count, 1);
  assert_int_equal(in->content.form.rows[0].kind,
                   PNUT_UI_FORM_ROW_KIND_TEXT);
  assert_string_equal(in->content.form.rows[0].label, "Station name");
  assert_int_equal(in->views.view, NETRADIO_VIEW_SEARCH);

  assert_string_equal(g_shows[busy].content.busy.heading,
                      "Searching\xe2\x80\xa6");
  in = &g_shows[list];
  assert_int_equal(in->content.list.count, 1);
  assert_int_equal(in->views.view, NETRADIO_VIEW_SEARCH);
  assert_true(has_option(in, NETRADIO_OPT_SEARCH));
  assert_non_null(strstr(g_server->request[2], "&name=Kiwi%20Jazz "));

  /* New search: the Form with the words; Back to the results */

  assert_string_equal(g_shows[list + 1].content.form.rows[0].value.text,
                      "Kiwi Jazz");
  assert_int_equal(g_shows[list + 2].screen, NETRADIO_SCR_SEARCH);
  assert_int_equal(g_shows[list + 2].which_content,
                   PNUT_UI_SHOW_REQUEST_LIST_TAG);

  in = last_of(NETRADIO_SCR_SEARCH);
  assert_int_equal(in->which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  assert_string_equal(in->content.empty.heading, "No stations found");
  assert_string_equal(in->middle, "New search");
}

/****************************************************************************
 * Name: test_app_favourites
 *
 * Description:
 *   No favourites: Favourites' Empty, its action Popular.  A row added
 *   from Popular (Options, with the row): written to its file, counted in
 *   the views; Favourites lists it; Remove from favourites takes it off.
 *   Started with favourites, the app opens on them.  Fifty: full, a
 *   sheet says so.
 ****************************************************************************/

static void choose_favourites(void)
{
  view(g_show.screen, NETRADIO_VIEW_FAVOURITES);
}

static void choose_popular(void)
{
  input(NETRADIO_SCR_FAVOURITES, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
}

static void add_third(void)
{
  input(NETRADIO_SCR_POPULAR, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 3,
        NETRADIO_OPT_ADD);
}

static void remove_first(void)
{
  input(NETRADIO_SCR_FAVOURITES, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 1,
        NETRADIO_OPT_REMOVE);
}

static FAR pnut_ui_show_request_t g_favlist;

static void see_favourites(void)
{
  g_favlist = *last_of(NETRADIO_SCR_FAVOURITES);
}

static void test_app_favourites(void **state)
{
  static const struct step_s steps[] =
  {
    { 1200, choose_favourites },
    { 1400, choose_popular },
    { 1600, add_third },
    { 1800, choose_favourites },
    { 2000, see_favourites },
    { 2100, remove_first },
    { 2300, NULL },
  };

  struct netradio_station_s got[2];
  FAR const pnut_ui_show_request_t *in;
  int i;

  directory(2);
  answer_five(1);
  fake_server_go(g_server);
  run(steps, sizeof(steps) / sizeof(steps[0]));

  for (i = 0; i < g_nshows; i++)
    {
      if (g_shows[i].screen == NETRADIO_SCR_FAVOURITES)
        {
          break;
        }
    }

  in = &g_shows[i];
  assert_int_equal(in->which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  assert_string_equal(in->content.empty.heading, "No favourites yet");
  assert_string_equal(in->middle, "Popular");

  in = &g_favlist;
  assert_int_equal(in->which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_int_equal(in->content.list.count, 1);
  assert_string_equal(in->content.list.rows[0].title, "Radio Kedr");
  assert_int_equal(in->views.views[2].count, 1);
  assert_true(has_option(in, NETRADIO_OPT_REMOVE));

  in = last_of(NETRADIO_SCR_FAVOURITES);
  assert_int_equal(in->which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  assert_int_equal(netradio_store_read(g_favs, got, 2), 0);
}

static void test_app_favourites_kept(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, NULL },
  };

  write_text(g_favs, "pnut-radio favourites 1\n"
             "128\tZZ\tu1\thttp://kiwi.example:8000/jazz\tjazz\t"
             "Kiwi Jazz Lounge\n");
  run(steps, 1);
  assert_int_equal(g_shows[0].screen, NETRADIO_SCR_FAVOURITES);
  assert_int_equal(g_shows[0].which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_string_equal(g_shows[0].content.list.rows[0].title,
                      "Kiwi Jazz Lounge");
}

/* Fifty favourites kept: they are full */

static void full_favourites(void)
{
  char line[96];
  char *body = malloc(8192);
  int i;

  assert_non_null(body);
  strcpy(body, "pnut-radio favourites 1\n");
  for (i = 0; i < NETRADIO_FAVOURITES; i++)
    {
      snprintf(line, sizeof(line), "64\tZZ\t\thttp://f%d.example/\t\t"
               "Favourite %d\n", i, i);
      strcat(body, line);
    }

  write_text(g_favs, body);
  free(body);
}

static void add_first(void)
{
  input(NETRADIO_SCR_POPULAR, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 1,
        NETRADIO_OPT_ADD);
}

static void popular_from_favourites(void)
{
  view(NETRADIO_SCR_FAVOURITES, NETRADIO_VIEW_POPULAR);
}

static void test_app_favourites_full(void **state)
{
  static const struct step_s steps[] =
  {
    { 600, popular_from_favourites },
    { 1600, add_first },
    { 1900, NULL },
  };

  full_favourites();
  directory(2);
  answer_five(1);
  fake_server_go(g_server);
  run(steps, sizeof(steps) / sizeof(steps[0]));

  assert_int_equal(g_show.screen, NETRADIO_SCR_SHEET);
  assert_true(g_show.sheet);
  assert_string_equal(g_show.content.confirm.question,
                      "Favourites are full");
}

/****************************************************************************
 * Name: test_app_full_sheet
 *
 * Description:
 *   Add on Playing with the favourites full: the sheet says so.  The
 *   stream fails while it is up: Playing is not built under it.  Its OK:
 *   Playing shown again as it is now, for the system UI sends no Shown
 *   when an app's own sheet goes (#193).  A sheet closed with nothing
 *   changed sends no Show.
 ****************************************************************************/

static int g_before;

static void add_playing(void)
{
  g_before = shows_of(NETRADIO_SCR_PLAYING);
  input(NETRADIO_SCR_PLAYING, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 0,
        NETRADIO_OPT_ADD);
}

static void see_sheet(void)
{
  assert_int_equal(g_show.screen, NETRADIO_SCR_SHEET);
  assert_string_equal(g_show.content.confirm.question,
                      "Favourites are full");
  assert_int_equal(shows_of(NETRADIO_SCR_PLAYING), g_before);
}

static void sheet_ok(void)
{
  input(NETRADIO_SCR_SHEET, PNUT_UI_INPUT_ACTION_CONFIRMED, 0, 0);
}

static void see_sheet_gone(void)
{
  assert_int_equal(shows_of(NETRADIO_SCR_PLAYING), g_before + 1);
  assert_string_equal(item(last_of(NETRADIO_SCR_PLAYING), "Now"),
                      "Can\xe2\x80\x99t play this station");
}

static void test_app_full_sheet(void **state)
{
  static const struct step_s steps[] =
  {
    { 600, popular_from_favourites },
    { 1600, open_first },
    { 1900, topic_playing },
    { 2100, add_playing },
    { 2300, see_sheet },
    { 2400, topic_ended },
    { 2600, see_sheet },
    { 2700, sheet_ok },
    { 2900, see_sheet_gone },
    { 3000, add_playing },
    { 3200, see_sheet },
    { 3300, sheet_ok },
    { 3500, NULL },
  };

  full_favourites();
  directory(2);
  answer_five(1);
  fake_server_go(g_server);
  run(steps, sizeof(steps) / sizeof(steps[0]));

  assert_int_equal(shows_of(NETRADIO_SCR_PLAYING), g_before);
}

/****************************************************************************
 * Name: test_app_pages
 *
 * Description:
 *   Fifty stations: the first twenty in the Show, the others asked by
 *   page.
 ****************************************************************************/

static void page_two(void)
{
  page(NETRADIO_SCR_POPULAR, 20);
}

static void page_three(void)
{
  page(NETRADIO_SCR_POPULAR, 40);
}

static void test_app_pages(void **state)
{
  static const struct step_s steps[] =
  {
    { 1500, page_two },
    { 1700, page_three },
    { 1900, NULL },
  };

  FAR const pnut_ui_show_request_t *in;

  directory(2);
  answer_many(1, 50);
  fake_server_go(g_server);
  run(steps, sizeof(steps) / sizeof(steps[0]));

  in = last_of(NETRADIO_SCR_POPULAR);
  assert_int_equal(in->content.list.count, 50);
  assert_int_equal(in->content.list.rows_count, 20);
  assert_int_equal(g_nrows, 2);
  assert_int_equal(g_rows.first, 40);
  assert_int_equal(g_rows.rows_count, 10);
  assert_int_equal(g_rows.rows[0].id, 41);
  assert_string_equal(g_rows.rows[9].title, "Station 49");
  assert_string_equal(g_rows.rows[9].detail, "113 kbps");
}

/****************************************************************************
 * Name: test_app_now
 *
 * Description:
 *   Back to Playing from the lists, without asking Audio again: Enter on
 *   the row marked playing opens Playing; once a station was asked for,
 *   the views' screens (a list, an Empty) offer Now playing (P), which
 *   opens it.
 ****************************************************************************/

static uint32_t g_tops[2];
static pnut_ui_show_request_t g_seen_list;
static pnut_ui_show_request_t g_seen_empty;

static void see_list(void)
{
  g_seen_list = *last_of(NETRADIO_SCR_POPULAR);
}

static void see_top0(void)
{
  g_tops[0] = g_show.screen;
}

static void see_top1(void)
{
  g_tops[1] = g_show.screen;
}

static void see_empty(void)
{
  g_seen_empty = *last_of(NETRADIO_SCR_FAVOURITES);
}

static void now_on_favourites(void)
{
  input(NETRADIO_SCR_FAVOURITES, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 0,
        NETRADIO_OPT_NOW);
}

static FAR const pnut_ui_option_t *option(FAR const pnut_ui_show_request_t
                                          *in, uint32_t id)
{
  int i;

  for (i = 0; i < in->options_count; i++)
    {
      if (in->options[i].id == id)
        {
          return &in->options[i];
        }
    }

  return NULL;
}

static void test_app_now(void **state)
{
  static const struct step_s steps[] =
  {
    { 1200, open_first },
    { 1400, topic_playing },
    { 1500, back_to_list },
    { 1700, see_list },
    { 1800, open_first },         /* The row marked playing */
    { 2000, see_top0 },
    { 2100, back_to_list },
    { 2300, choose_favourites },
    { 2500, see_empty },
    { 2600, now_on_favourites },
    { 2800, see_top1 },
    { 2900, NULL },
  };

  FAR const pnut_ui_option_t *o;

  directory(2);
  answer_five(1);
  fake_server_go(g_server);
  run(steps, sizeof(steps) / sizeof(steps[0]));

  /* Asked of Audio once */

  assert_int_equal(g_nstreams, 1);
  assert_int_equal(g_nstops, 0);

  /* The list: its first row marked, Now playing offered */

  assert_int_equal(g_seen_list.which_content,
                   PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_string_equal(g_seen_list.content.list.rows[0].value.text,
                      "Playing");
  o = option(&g_seen_list, NETRADIO_OPT_NOW);
  assert_non_null(o);
  assert_string_equal(o->label, "Now playing");
  assert_string_equal(o->letter, "p");

  /* Enter on that row: Playing */

  assert_int_equal(g_tops[0], NETRADIO_SCR_PLAYING);

  /* Favourites' Empty offers it too, and it opens Playing */

  assert_int_equal(g_seen_empty.which_content,
                   PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  assert_true(has_option(&g_seen_empty, NETRADIO_OPT_NOW));
  assert_int_equal(g_tops[1], NETRADIO_SCR_PLAYING);
  assert_string_equal(item(&g_show, "Now"), "Playing");
  assert_string_equal(g_show.middle, "Stop");
}

/****************************************************************************
 * Name: test_app_now_resumed
 *
 * Description:
 *   Resumed into Favourites while a stream plays that Audio started for
 *   another handle than the one the app kept: Now playing opens Playing
 *   for it (a station not known), and Enter stops it by the topic's
 *   handle.
 ****************************************************************************/

static void now_resumed(void)
{
  input(NETRADIO_SCR_FAVOURITES, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 1,
        NETRADIO_OPT_NOW);
}

static void test_app_now_resumed(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, now_resumed },
    { 600, enter_playing },
    { 900, NULL },
  };

  static const uint8_t token[] =
  {
    1, NETRADIO_VIEW_FAVOURITES, NETRADIO_SCR_FAVOURITES, 0, 0, 0, 0, 0
  };

  FAR const pnut_ui_show_request_t *in;

  write_text(g_favs, "pnut-radio favourites 1\n"
             "128\tZZ\tu1\thttp://kiwi.example:8000/jazz\tjazz\t"
             "Kiwi Jazz Lounge\n");
  write_text(g_last, "pnut-radio last 1\n9\t999000\n"
             "128\tZZ\tu1\thttp://kiwi.example:8000/jazz\tjazz\t"
             "Kiwi Jazz Lounge\n");
  g_has_info0 = true;
  memset(&g_info0, 0, sizeof(g_info0));
  g_info0.stream = 12;
  g_info0.stream_state = PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_PLAYING;
  g_reason = PNUT_UI_WELCOME_REASON_RESUMED;
  memcpy(g_token.bytes, token, sizeof(token));
  g_token.size = sizeof(token);
  run(steps, sizeof(steps) / sizeof(steps[0]));

  in = &g_shows[0];
  assert_int_equal(in->screen, NETRADIO_SCR_FAVOURITES);
  assert_int_equal(in->which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_true(has_option(in, NETRADIO_OPT_NOW));

  in = last_of(NETRADIO_SCR_PLAYING);
  assert_string_equal(in->title, "Station");
  assert_int_equal(g_nstreams, 0);
  assert_int_equal(g_nstops, 1);
  assert_int_equal(g_stops[0], 12);
}

/****************************************************************************
 * Name: test_app_now_asked
 *
 * Description:
 *   Now playing just after another station was asked for, Audio's answer
 *   come but its topic still telling of the one before: Playing for the
 *   station asked for (Connecting...), not the one before taken for a
 *   station not known.
 ****************************************************************************/

static void open_second(void)
{
  input(NETRADIO_SCR_POPULAR, PNUT_UI_INPUT_ACTION_ROW_OPENED, 2, 0);
}

static void now_on_popular(void)
{
  input(NETRADIO_SCR_POPULAR, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 0,
        NETRADIO_OPT_NOW);
}

static void test_app_now_asked(void **state)
{
  static const struct step_s steps[] =
  {
    { 1200, open_first },
    { 1400, topic_playing },      /* Stream 7 */
    { 1500, back_to_list },
    { 1700, open_second },        /* Stream 8, the topic still on 7 */
    { 1900, back_to_list },
    { 2100, now_on_popular },
    { 2400, NULL },
  };

  directory(2);
  answer_five(1);
  fake_server_go(g_server);
  run(steps, sizeof(steps) / sizeof(steps[0]));

  assert_int_equal(g_nstreams, 2);
  assert_int_equal(g_show.screen, NETRADIO_SCR_PLAYING);
  assert_string_equal(g_show.title, "Fjord Talk");
  assert_string_equal(item(&g_show, "Now"), "Connecting\xe2\x80\xa6");
  assert_int_equal(g_app->last.handle, 8);
}

/****************************************************************************
 * Name: test_app_now_other
 *
 * Description:
 *   The station asked for refused by Audio, then a stream of another
 *   handle playing: Now playing shows that one playing (a station not
 *   known), not the refusal of the one before.
 ****************************************************************************/

static void refuse_streams(void)
{
  g_refuse = PNUT_STATUS_UNAVAILABLE;
}

static void topic_other(void)
{
  audio_publish(12, PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_PLAYING, 0, 0,
                128);
}

static void test_app_now_other(void **state)
{
  static const struct step_s steps[] =
  {
    { 1100, refuse_streams },
    { 1200, open_first },
    { 1400, back_to_list },
    { 1500, topic_other },
    { 1700, now_on_popular },
    { 2000, enter_playing },
    { 2300, NULL },
  };

  FAR const pnut_ui_show_request_t *in = NULL;
  int i;

  directory(2);
  answer_five(1);
  fake_server_go(g_server);
  run(steps, sizeof(steps) / sizeof(steps[0]));

  /* Playing for the stream that plays, the first Show after Now playing
   * (Enter stopped it after)
   */

  for (i = g_nshows - 1; i >= 0 && g_shows[i].screen ==
       NETRADIO_SCR_PLAYING; i--)
    {
      in = &g_shows[i];
    }

  assert_non_null(in);
  assert_string_equal(in->title, "Station");
  assert_string_equal(item(in, "Now"), "Playing");
  assert_string_equal(in->middle, "Stop");
  assert_int_equal(g_nstops, 1);
  assert_int_equal(g_stops[0], 12);
}

/****************************************************************************
 * Name: test_app_far_row
 *
 * Description:
 *   Fifty stations, the twenty-fifth opened (past the twenty rows a Show
 *   carries), then Back: the list shown again is one the system UI takes,
 *   its focus on a row it carries (the first), so that the keys go on
 *   reaching the app (Back leaves).  Before, its focus was the row opened,
 *   the system UI refused the list, and Playing stayed, its keys dropped.
 *   Added to favourites from that row: the views' count updated, the list
 *   not shown again, its focus where the owner left it.
 ****************************************************************************/

static int g_lists_before;

static void open_far(void)
{
  input(NETRADIO_SCR_POPULAR, PNUT_UI_INPUT_ACTION_ROW_OPENED, 25, 0);
}

static void count_lists(void)
{
  g_lists_before = shows_of(NETRADIO_SCR_POPULAR);
}

static void add_far(void)
{
  input(NETRADIO_SCR_POPULAR, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 25,
        NETRADIO_OPT_ADD);
}

static void test_app_far_row(void **state)
{
  static const struct step_s steps[] =
  {
    { 1500, open_far },
    { 1700, back_to_list },
    { 1900, count_lists },
    { 2000, add_far },
    { 2200, press_back },
    { 2500, NULL },
  };

  FAR const pnut_ui_show_request_t *in;
  FAR const pnut_ui_update_request_t *up = NULL;
  struct netradio_station_s got[2];
  int i;

  directory(2);
  answer_many(1, 50);
  fake_server_go(g_server);
  run(steps, sizeof(steps) / sizeof(steps[0]));

  assert_int_equal(g_nstreams, 1);
  assert_string_equal(g_streams[0].url, "http://s24.example/");

  /* Back on the list, taken: its focus the first row */

  assert_int_equal(g_refused, 0);
  in = last_of(NETRADIO_SCR_POPULAR);
  assert_int_equal(in->which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_int_equal(in->content.list.rows_count, 20);
  assert_int_equal(in->focus, 0);

  /* Added: the views' count, no Show */

  assert_int_equal(shows_of(NETRADIO_SCR_POPULAR), g_lists_before);
  for (i = 0; i < g_nupdates; i++)
    {
      if (g_updates[i].which_change == PNUT_UI_UPDATE_REQUEST_VIEWS_TAG)
        {
          up = &g_updates[i];
        }
    }

  assert_non_null(up);
  assert_int_equal(up->screen, NETRADIO_SCR_POPULAR);
  assert_int_equal(up->change.views.views_count, 3);
  assert_int_equal(up->change.views.view, NETRADIO_VIEW_POPULAR);
  assert_int_equal(up->change.views.views[2].count, 1);
  assert_int_equal(netradio_store_read(g_favs, got, 2), 1);
  assert_string_equal(got[0].name, "Station 24");

  /* The keys reach it: Back left */

  assert_int_equal(g_leaves, 1);
}

/****************************************************************************
 * Name: test_app_show_again
 *
 * Description:
 *   A Show the system UI refused is not taken for shown: the same screen,
 *   built again, is sent again.  (Audio's topic is known from the start,
 *   so that Playing's volume is there in each.)
 ****************************************************************************/

static void refuse_next(void)
{
  g_refuse_shows = 1;
}

static void test_app_show_again(void **state)
{
  static const struct step_s steps[] =
  {
    { 1100, refuse_next },
    { 1200, open_first },
    { 1500, topic_connecting },
    { 1800, NULL },
  };

  directory(2);
  answer_five(1);
  fake_server_go(g_server);
  g_has_info0 = true;
  memset(&g_info0, 0, sizeof(g_info0));
  g_info0.volume_media = 6;
  run(steps, sizeof(steps) / sizeof(steps[0]));

  assert_int_equal(g_refused, 1);
  g_refused = 0;
  assert_int_equal(shows_of(NETRADIO_SCR_PLAYING), 2);
  assert_int_equal(volume_of(&g_show), 6);
  assert_int_equal(g_show.screen, NETRADIO_SCR_PLAYING);
  assert_string_equal(item(&g_show, "Now"), "Connecting\xe2\x80\xa6");
}

/****************************************************************************
 * Name: test_app_place
 *
 * Description:
 *   Hidden: its place given (the view, the screen, the words); started
 *   again with it, the search read again and its results shown.
 ****************************************************************************/

static void hide(void)
{
  event(PNUT_UI_EVENT_HIDDEN_TAG);
}

static void test_app_place(void **state)
{
  static const struct step_s steps[] =
  {
    { 1200, choose_search },
    { 1400, type_kiwi },
    { 2400, hide },
    { 2600, NULL },
  };

  static const struct step_s again[] =
  {
    { 1500, NULL },
  };

  FAR const pnut_ui_show_request_t *in;

  directory(4);
  answer_five(1);
  answer_five(2);
  answer_five(3);
  fake_server_go(g_server);
  run(steps, sizeof(steps) / sizeof(steps[0]));
  assert_true(g_resumes >= 1);

  directory(2);
  answer_five(1);
  fake_server_go(g_server);
  g_reason = PNUT_UI_WELCOME_REASON_RESUMED;
  memcpy(g_token.bytes, g_resume.token.bytes, g_resume.token.size);
  g_token.size = g_resume.token.size;
  netradio_app_init(g_app);
  g_nshows = 0;
  run(again, 1);

  in = last_of(NETRADIO_SCR_SEARCH);
  assert_int_equal(in->which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_int_equal(in->views.view, NETRADIO_VIEW_SEARCH);
  assert_non_null(strstr(g_server->request[1], "&name=Kiwi%20Jazz "));
}

/****************************************************************************
 * Name: test_app_volume
 *
 * Description:
 *   Playing's Volume, a level of 10 under Now, as the audio topic says,
 *   in place of Connecting's dash (its item's Update: Playing shown once).
 *   A step (VALUE_CHANGED, as the system UI sends it once drawn) asks
 *   Audio to SetMediaVolume, and nothing goes back to the system UI: no
 *   Update, no Show.  The volume set elsewhere (the topic): its item
 *   updated, no Show.  Now and Played changed: their items updated, no
 *   Show, so that the focus stays where the owner put it.  Enter on the
 *   Volume (the middle softkey there) stops the stream and plays it
 *   again, Playing shown again focused on it.
 ****************************************************************************/

static int g_mark_shows;
static int g_mark_updates;

static void mark(void)
{
  g_mark_shows   = shows_of(NETRADIO_SCR_PLAYING);
  g_mark_updates = g_nupdates;
}

static void see_unsent(void)
{
  assert_int_equal(shows_of(NETRADIO_SCR_PLAYING), g_mark_shows);
  assert_int_equal(g_nupdates, g_mark_updates);
}

static void see_volume(void)
{
  FAR const pnut_ui_item_t *it;

  assert_int_equal(shows_of(NETRADIO_SCR_PLAYING), 1);
  item_updates(0, NETRADIO_ITEM_VOLUME, &it);
  assert_non_null(it);
  assert_int_equal(it->which_value, PNUT_UI_ITEM_LEVEL_TAG);
  assert_int_equal(it->value.level.value, 4);
  assert_int_equal(volume_of(&g_show), 4);
  assert_int_equal(g_show.focus, NETRADIO_ITEM_STATE);
  mark();
}

static void step_up(void)
{
  volume_to(5);
}

static void see_stepped(void)
{
  assert_int_equal(g_nvolumes, 1);
  assert_int_equal(g_volumes[0], 5);
  assert_int_equal(g_volume, 5);
  assert_int_equal(g_app->volume, 5);
  see_unsent();
}

static void set_elsewhere(void)
{
  g_volume = 2;
  topic_playing();
}

static void see_elsewhere(void)
{
  FAR const pnut_ui_item_t *it;

  assert_int_equal(item_updates(g_mark_updates, NETRADIO_ITEM_VOLUME, &it),
                   1);
  assert_non_null(it);
  assert_int_equal(it->which_value, PNUT_UI_ITEM_LEVEL_TAG);
  assert_int_equal(it->value.level.value, 2);
  assert_int_equal(it->value.level.max, 10);
  assert_int_equal(volume_of(&g_show), 2);
  assert_int_equal(shows_of(NETRADIO_SCR_PLAYING), g_mark_shows);
  mark();
}

static void see_items(void)
{
  FAR const pnut_ui_item_t *it;

  assert_int_equal(shows_of(NETRADIO_SCR_PLAYING), g_mark_shows);
  assert_int_equal(item_updates(g_mark_updates, NETRADIO_ITEM_STATE, &it),
                   2);
  assert_non_null(it);
  assert_string_equal(it->value.text, "Buffering\xe2\x80\xa6");
  item_updates(g_mark_updates, NETRADIO_ITEM_PLAYED, &it);
  assert_non_null(it);
  assert_string_equal(it->value.text, "2 min");
  assert_int_equal(volume_of(&g_show), 2);
  mark();
}

static void enter_volume(void)
{
  input(NETRADIO_SCR_PLAYING, PNUT_UI_INPUT_ACTION_ROW_OPENED,
        NETRADIO_ITEM_VOLUME, 0);
}

static void see_stopped_on_volume(void)
{
  assert_int_equal(g_nstops, 1);
  assert_true(shows_of(NETRADIO_SCR_PLAYING) > g_mark_shows);
  assert_string_equal(item(&g_show, "Now"), "Stopped");
  assert_string_equal(g_show.middle, "Play");
  assert_int_equal(g_show.focus, NETRADIO_ITEM_VOLUME);
  assert_int_equal(volume_of(&g_show), 2);
}

static void test_app_volume(void **state)
{
  static const struct step_s steps[] =
  {
    { 1200, open_first },
    { 1400, topic_playing },
    { 1600, see_volume },
    { 1700, step_up },
    { 1900, see_stepped },
    { 2000, set_elsewhere },
    { 2200, see_elsewhere },
    { 2300, minutes_later },
    { 2400, topic_buffering },
    { 2600, see_items },
    { 2700, enter_volume },
    { 2900, see_stopped_on_volume },
    { 3000, enter_volume },
    { 3300, NULL },
  };

  directory(2);
  answer_five(1);
  fake_server_go(g_server);
  g_volume = 4;
  run(steps, sizeof(steps) / sizeof(steps[0]));

  /* Enter on it again: played again, Playing still focused on it */

  assert_int_equal(g_nstreams, 2);
  assert_int_equal(g_nvolumes, 1);
  assert_int_equal(g_show.screen, NETRADIO_SCR_PLAYING);
  assert_string_equal(item(&g_show, "Now"), "Connecting\xe2\x80\xa6");
  assert_int_equal(g_show.focus, NETRADIO_ITEM_VOLUME);
}

/****************************************************************************
 * Name: test_app_volume_steps
 *
 * Description:
 *   Steps faster than Audio answers: one SetMediaVolume at a time, the
 *   last step asked for once the one before is answered (5, then 7: the
 *   6 between never asked).  Audio's topic and answer for the older step,
 *   come while the newer one is on its way, do not set the level back:
 *   nothing goes to the system UI.  Refused (Settings out of reach): the
 *   level set back to the volume the topic says, by its item's Update.
 ****************************************************************************/

static void hold_volume(void)
{
  g_volume_hold = true;
  mark();
}

static void step_5(void)
{
  volume_to(5);
}

static void step_6(void)
{
  volume_to(6);
}

static void step_7(void)
{
  volume_to(7);
}

static void step_9(void)
{
  volume_to(9);
}

static void answer_held(void)
{
  assert_true(g_volume_held);
  g_volume_held = false;
  audio_volume_answer(&g_volume_req, g_volumes[g_nvolumes - 1]);
}

static void see_one_held(void)
{
  assert_int_equal(g_nvolumes, 1);
  assert_int_equal(g_volumes[0], 5);
  see_unsent();
}

static void see_next_asked(void)
{
  assert_int_equal(g_nvolumes, 2);
  assert_int_equal(g_volumes[1], 7);
  assert_int_equal(g_volume, 5);              /* The older one's topic */
  assert_int_equal(g_app->volume, 7);
  see_unsent();
}

static void refuse_volume(void)
{
  g_volume_hold   = false;
  g_volume_refuse = PNUT_STATUS_UNAVAILABLE;
}

static void test_app_volume_steps(void **state)
{
  static const struct step_s steps[] =
  {
    { 1200, open_first },
    { 1400, topic_playing },
    { 1600, hold_volume },
    { 1700, step_5 },
    { 1720, step_6 },
    { 1740, step_7 },
    { 1900, see_one_held },
    { 2000, answer_held },
    { 2200, see_next_asked },
    { 2300, answer_held },
    { 2500, see_unsent },
    { 2600, refuse_volume },
    { 2700, step_9 },
    { 3000, NULL },
  };

  FAR const pnut_ui_item_t *it;

  directory(2);
  answer_five(1);
  fake_server_go(g_server);
  g_volume = 4;
  run(steps, sizeof(steps) / sizeof(steps[0]));

  /* 5, 7, then 9 refused: the level back to 7, as the topic says */

  assert_int_equal(g_nvolumes, 3);
  assert_int_equal(g_volumes[2], 9);
  assert_int_equal(g_volume, 7);
  assert_int_equal(shows_of(NETRADIO_SCR_PLAYING), g_mark_shows);
  assert_int_equal(item_updates(g_mark_updates, NETRADIO_ITEM_VOLUME, &it),
                   1);
  assert_non_null(it);
  assert_int_equal(it->value.level.value, 7);
  assert_int_equal(g_app->volume, 7);
  assert_int_equal(volume_of(&g_show), 7);
}

/****************************************************************************
 * Name: test_app_focus_kept
 *
 * Description:
 *   Playing's focus, where the owner put it, kept: the system UI does not
 *   tell the app of a focus moved (S to the Volume), so nothing the stream
 *   does while it connects and plays shows Playing again: the volume
 *   heard, Playing, the bitrate known go as their items' Updates.  An
 *   option chosen on the Volume (Add to favourites): the Show it leads to
 *   focused on the Volume.  Options' Stop on the Bitrate: Stopped, the
 *   Bitrate gone, the focus on Now, where it stays as the stream plays
 *   again and the Bitrate comes back.
 ****************************************************************************/

static void see_shape(void)
{
  assert_int_equal(shows_of(NETRADIO_SCR_PLAYING), 1);
  assert_string_equal(item(&g_show, "Now"), "Playing");
  assert_int_equal(volume_of(&g_show), 4);
  assert_string_equal(item(&g_show, "Bitrate"), "128 kbps");
  assert_string_equal(item(&g_show, "Played"), "0 min");
}

static void add_on_volume(void)
{
  input(NETRADIO_SCR_PLAYING, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN,
        NETRADIO_ITEM_VOLUME, NETRADIO_OPT_ADD);
}

static void see_added(void)
{
  assert_int_equal(shows_of(NETRADIO_SCR_PLAYING), 2);
  assert_true(has_option(&g_show, NETRADIO_OPT_REMOVE));
  assert_int_equal(g_show.focus, NETRADIO_ITEM_VOLUME);
}

static void stop_on_bitrate(void)
{
  input(NETRADIO_SCR_PLAYING, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN,
        NETRADIO_ITEM_BITRATE, NETRADIO_OPT_STOP);
}

static void see_stopped_on_now(void)
{
  assert_int_equal(g_nstops, 1);
  assert_string_equal(item(&g_show, "Now"), "Stopped");
  assert_null(item(&g_show, "Bitrate"));
  assert_int_equal(g_show.focus, NETRADIO_ITEM_STATE);
}

static void test_app_focus_kept(void **state)
{
  static const struct step_s steps[] =
  {
    { 1200, open_first },
    { 1400, topic_playing },
    { 1600, see_shape },
    { 1700, add_on_volume },
    { 1900, see_added },
    { 2000, stop_on_bitrate },
    { 2200, see_stopped_on_now },
    { 2300, enter_playing },
    { 2500, topic_playing },
    { 2700, NULL },
  };

  directory(2);
  answer_five(1);
  fake_server_go(g_server);
  g_volume = 4;
  run(steps, sizeof(steps) / sizeof(steps[0]));

  /* Played again: Connecting's Show focused on Now, the Bitrate back in
   * place, by its Update, the focus left there
   */

  assert_int_equal(g_nstreams, 2);
  assert_int_equal(shows_of(NETRADIO_SCR_PLAYING), 4);
  assert_string_equal(item(&g_show, "Now"), "Playing");
  assert_string_equal(item(&g_show, "Bitrate"), "128 kbps");
  assert_int_equal(g_show.focus, NETRADIO_ITEM_STATE);
  assert_int_equal(g_app->item, NETRADIO_ITEM_STATE);
}

/****************************************************************************
 * Name: test_app_search_enter
 *
 * Description:
 *   The search's words searched on Enter alone.  Left otherwise (the
 *   views' menu, Back), they are kept, the Form shows them next, but the
 *   directory is not asked; Enter searches them.  Back from the Form
 *   with other words typed after a search: the results of the words
 *   searched, the others not searched.
 ****************************************************************************/

static pnut_ui_show_request_t g_form_again;
static int g_form_shows;

static void type_left(void)
{
  words("Kiwi Jazz", false);
}

static void leave_for_popular(void)
{
  view(NETRADIO_SCR_FORM, NETRADIO_VIEW_POPULAR);
}

static void see_form_again(void)
{
  g_form_again = *last_of(NETRADIO_SCR_FORM);
  g_form_shows = g_nshows;
  assert_int_equal(shows_of(NETRADIO_SCR_SEARCH), 0);
  assert_string_equal(g_app->words, "");
}

static void type_entered(void)
{
  words("Kiwi Jazz", true);
}

static void type_other_left(void)
{
  words("Zzyzx", false);
}

static void test_app_search_enter(void **state)
{
  static const struct step_s steps[] =
  {
    { 1200, choose_search },
    { 1400, type_left },
    { 1500, leave_for_popular },
    { 1700, choose_search },
    { 1900, see_form_again },
    { 2000, type_entered },
    { 3000, new_search },
    { 3200, type_other_left },
    { 3300, press_back },
    { 3600, NULL },
  };

  FAR const pnut_ui_show_request_t *in;

  directory(4);
  answer_five(1);
  fake_server_reply(g_server, 2, "HTTP/1.0 200 OK\r\n\r\n["
                    "{\"name\":\"Kiwi Jazz Lounge\",\"url_resolved\":"
                    "\"http://kiwi.example:8000/jazz\",\"codec\":\"MP3\","
                    "\"bitrate\":128}]");
  fake_server_go(g_server);
  run(steps, sizeof(steps) / sizeof(steps[0]));

  /* Left, the words kept for the Form, nothing searched */

  assert_int_equal(g_form_again.which_content,
                   PNUT_UI_SHOW_REQUEST_FORM_TAG);
  assert_string_equal(g_form_again.content.form.rows[0].value.text,
                      "Kiwi Jazz");

  /* Enter: searched, once; the other words left on the Form, Back: the
   * results of those searched
   */

  assert_non_null(strstr(g_server->request[2], "&name=Kiwi%20Jazz "));
  assert_int_equal(g_server->request[3][0], '\0');
  in = last_of(NETRADIO_SCR_SEARCH);
  assert_int_equal(g_show.screen, NETRADIO_SCR_SEARCH);
  assert_int_equal(in->which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_int_equal(in->content.list.count, 1);
  assert_string_equal(g_app->words, "Kiwi Jazz");
  assert_string_equal(g_app->draft, "Zzyzx");
  assert_int_equal(g_leaves, 0);
}

/****************************************************************************
 * Name: test_app_pending_replaced
 *
 * Description:
 *   One list waits while the worker reads another; a second one asked
 *   for meanwhile takes its place, and the first, no longer waiting, is
 *   read once shown again, not left on Busy.  A search held in the
 *   directory's lookup, which its cancel (Back) does not end; Popular
 *   asked for meanwhile, then the search again; the lookup let go: the
 *   search is read, and Popular, shown again, too.
 ****************************************************************************/

static void search_from_favourites(void)
{
  view(NETRADIO_SCR_FAVOURITES, NETRADIO_VIEW_SEARCH);
}

static void search_kiwi(void)
{
  text("Kiwi");
}

static void popular_again(void)
{
  view(g_show.screen, NETRADIO_VIEW_POPULAR);
}

static void search_again(void)
{
  view(g_show.screen, NETRADIO_VIEW_SEARCH);
}

static void let_lookup_go(void)
{
  assert_int_equal(write(g_stall[1], "", 1), 1);
}

static void test_app_pending_replaced(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, search_from_favourites },
    { 600, search_kiwi },
    { 800, press_back },          /* Busy's: cancelled, still looked up */
    { 1000, popular_again },
    { 1200, search_again },
    { 1400, let_lookup_go },
    { 2000, popular_again },
    { 2800, NULL },
  };

  FAR const pnut_ui_show_request_t *in;

  /* Opened on a favourite, Popular not read; the directory looked up by
   * a name whose first lookup is held
   */

  write_text(g_favs, "pnut-radio favourites 1\n"
             "128\tZZ\tu1\thttp://kiwi.example:8000/jazz\tjazz\t"
             "Kiwi Jazz Lounge\n");
  directory(3);
  snprintf(g_lookup, sizeof(g_lookup), STALL_HOST ":%u", g_server->port);
  fake_server_reply(g_server, 1, "HTTP/1.0 200 OK\r\n\r\n["
                    "{\"name\":\"Kiwi Jazz Lounge\",\"url_resolved\":"
                    "\"http://kiwi.example:8000/jazz\",\"codec\":\"MP3\","
                    "\"bitrate\":128}]");
  answer_five(2);
  fake_server_go(g_server);
  assert_int_equal(pipe(g_stall), 0);
  g_holding = true;
  g_stalled = false;
  run(steps, sizeof(steps) / sizeof(steps[0]));
  g_holding = false;
  close(g_stall[0]);
  close(g_stall[1]);

  assert_true(g_stalled);
  assert_memory_equal(g_server->request[0], "GET /json/servers ", 18);
  assert_non_null(strstr(g_server->request[1], "&name=Kiwi "));
  assert_non_null(strstr(g_server->request[2],
                         "GET /json/stations/search?"));
  assert_null(strstr(g_server->request[2], "&name="));

  in = last_of(NETRADIO_SCR_SEARCH);
  assert_int_equal(in->which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_int_equal(in->content.list.count, 1);
  in = last_of(NETRADIO_SCR_POPULAR);
  assert_int_equal(in->which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_int_equal(in->content.list.count, 5);
  assert_int_equal(g_app->pending, 0);
  assert_int_equal(g_leaves, 0);
}

/****************************************************************************
 * Name: test_app_internet_once
 *
 * Description:
 *   The internet not answered yet: the app asks as it opens on Popular,
 *   its first need, and shows it Busy under the sheet; no request goes out
 *   meanwhile.  Allowed: the directory is read, and a station played, as
 *   ever, with no other ask.
 ****************************************************************************/

static void ask_sheet(void)
{
  g_ask_answer = PNUT_UI_ANSWER_UI_ANSWER_ASK;
  g_ask_coming = true;
}

static void permission(int answer)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_PERMISSION_TAG;
  ev.kind.permission.kind = PNUT_UI_PERMISSION_KIND_UI_PERMISSION_INTERNET;
  ev.kind.permission.answer = answer;
  push(&ev);
}

static void once_waits(void)
{
  assert_int_equal(g_asks, 1);
  assert_int_equal(g_nshows, 1);
  assert_int_equal(g_show.which_content, PNUT_UI_SHOW_REQUEST_BUSY_TAG);
  assert_false(g_app->job.running);
  assert_int_equal(g_server->request[0][0], '\0');
}

static void allow(void)
{
  permission(PNUT_UI_ANSWER_UI_ANSWER_ALLOWED);
}

static void once_listed(void)
{
  assert_int_equal(g_show.which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_int_equal(g_show.content.list.count, 5);
  open_first();
}

static void test_app_internet_once(void **state)
{
  static const struct step_s steps[] =
  {
    { 500, once_waits },
    { 600, allow },
    { 1500, once_listed },
    { 1800, topic_playing },
    { 2000, NULL },
  };

  ask_sheet();
  directory(2);
  answer_five(1);
  fake_server_go(g_server);
  run(steps, sizeof(steps) / sizeof(steps[0]));
  assert_int_equal(g_asks, 1);
  assert_int_equal(g_nstreams, 1);
  assert_string_equal(item(&g_show, "Now"), "Playing");
}

/****************************************************************************
 * Name: test_app_internet_back
 *
 * Description:
 *   Closed with Back: an Empty says that Radio can't use the internet, and
 *   where to allow it.  Search says so too, its words kept, and Popular
 *   again: each need asks, the system UI answers that no sheet comes, and
 *   nothing is asked over and over.  Favourites work all the same.  On top
 *   again after the owner opened it anew, it asks, the same Empty under
 *   the sheet; allowed, the directory is read.
 ****************************************************************************/

static int g_asks_seen;

static void back_on_sheet(void)
{
  g_ask_coming = false;           /* No sheet more in this visit */
  permission(PNUT_UI_ANSWER_UI_ANSWER_ASK);
}

static void see_denied(void)
{
  assert_int_equal(g_show.which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  assert_string_equal(g_show.content.empty.heading,
                      "Radio can\xe2\x80\x99t use the internet");
  assert_string_equal(g_show.content.empty.text,
                      "Allow it in Settings: Notifications, then Radio.");
  assert_true(g_show.middle_off);
}

static void denied_popular(void)
{
  see_denied();
  assert_int_equal(g_asks, 1);
  view(NETRADIO_SCR_POPULAR, NETRADIO_VIEW_SEARCH);
}

static void denied_words(void)
{
  text("jazz");
}

static void denied_search(void)
{
  see_denied();
  assert_int_equal(g_show.screen, NETRADIO_SCR_SEARCH);
  assert_int_equal(g_asks, 2);
  view(NETRADIO_SCR_SEARCH, NETRADIO_VIEW_FAVOURITES);
}

static void denied_favourites(void)
{
  assert_int_equal(g_show.screen, NETRADIO_SCR_FAVOURITES);
  assert_string_equal(g_show.content.empty.heading, "No favourites yet");
  assert_int_equal(g_asks, 2);
  view(NETRADIO_SCR_FAVOURITES, NETRADIO_VIEW_POPULAR);
}

static void denied_again(void)
{
  see_denied();
  assert_int_equal(g_asks, 3);
  event(PNUT_UI_EVENT_HIDDEN_TAG);
}

static void opened_anew(void)
{
  ask_sheet();
  g_asks_seen = g_nshows;
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

static void asked_anew(void)
{
  see_denied();
  assert_int_equal(g_asks, 4);
  assert_int_equal(g_nshows, g_asks_seen + 1);
  assert_false(g_app->job.running);
  assert_int_equal(g_server->request[0][0], '\0');
  allow();
}

static void test_app_internet_back(void **state)
{
  static const struct step_s steps[] =
  {
    { 500, back_on_sheet },
    { 700, denied_popular },
    { 900, denied_words },
    { 1100, denied_search },
    { 1300, denied_favourites },
    { 1500, denied_again },
    { 1700, opened_anew },
    { 1900, asked_anew },
    { 2800, NULL },
  };

  ask_sheet();
  directory(2);
  answer_five(1);
  fake_server_go(g_server);
  run(steps, sizeof(steps) / sizeof(steps[0]));
  assert_int_equal(g_asks, 4);
  assert_int_equal(g_show.screen, NETRADIO_SCR_POPULAR);
  assert_int_equal(g_show.which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
}

/****************************************************************************
 * Name: test_app_internet_play
 *
 * Description:
 *   A favourite played is the first need, the app opened on Favourites,
 *   which needs nothing: asked then, Playing under the sheet, nothing
 *   asked of Audio before Allow, and once after it.  Refused: Playing says
 *   why, and Play again asks again, for nothing.  Allowed in Settings
 *   while it plays nothing, Play plays.  Wi-Fi gone while the sheet was
 *   up: allowed, nothing is played, never over mobile data.
 ****************************************************************************/

static void one_favourite(void)
{
  write_text(g_favs, "pnut-radio favourites 1\n"
             "128\tZZ\tu1\thttp://kiwi.example:8000/jazz\tjazz\t"
             "Kiwi Jazz Lounge\n");
}

static void play_favourite(void)
{
  assert_int_equal(g_asks, 0);
  assert_int_equal(g_show.screen, NETRADIO_SCR_FAVOURITES);
  input(NETRADIO_SCR_FAVOURITES, PNUT_UI_INPUT_ACTION_ROW_OPENED, 1, 0);
}

static void play_waits(void)
{
  assert_int_equal(g_asks, 1);
  assert_int_equal(g_nstreams, 0);
  assert_int_equal(g_show.screen, NETRADIO_SCR_PLAYING);
  assert_string_equal(item(&g_show, "Now"), "Connecting\xe2\x80\xa6");
}

static void play_allow(void)
{
  play_waits();
  allow();
}

static void refuse(void)
{
  play_waits();
  g_ask_answer = PNUT_UI_ANSWER_UI_ANSWER_DENIED;
  g_ask_coming = false;
  permission(PNUT_UI_ANSWER_UI_ANSWER_DENIED);
}

static void see_not_allowed(void)
{
  assert_int_equal(g_nstreams, 0);
  assert_string_equal(item(&g_show, "Now"),
                      "Can\xe2\x80\x99t play this station");
  assert_string_equal(item(&g_show, "Why"),
                      "Radio can\xe2\x80\x99t use the internet");
}

static void play_again(void)
{
  see_not_allowed();
  enter_playing();
}

static void settings_allow(void)
{
  see_not_allowed();
  assert_int_equal(g_asks, 2);
  allow();
}

static void wifi_goes(void)
{
  play_waits();
  publish_link(PNUT_NETWORK_INFO_LINK_MOBILE);
}

static void settings_allowed(void)
{
  assert_int_equal(g_nstreams, 0);
  enter_playing();
}

static void test_app_internet_play(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, play_favourite },
    { 600, play_allow },
    { 900, topic_playing },
    { 1100, NULL },
  };

  static const struct step_s mobile[] =
  {
    { 400, play_favourite },
    { 600, wifi_goes },
    { 800, allow },
    { 1100, NULL },
  };

  static const struct step_s refused[] =
  {
    { 400, play_favourite },
    { 600, refuse },
    { 800, play_again },
    { 1000, settings_allow },
    { 1200, settings_allowed },
    { 1500, topic_playing },
    { 1700, NULL },
  };

  ask_sheet();
  one_favourite();
  run(steps, sizeof(steps) / sizeof(steps[0]));
  assert_int_equal(g_asks, 1);
  assert_int_equal(g_nstreams, 1);
  assert_string_equal(g_streams[0].url, "http://kiwi.example:8000/jazz");
  assert_string_equal(item(&g_show, "Now"), "Playing");

  /* Again, from the start */

  assert_int_equal(teardown(state), 0);
  assert_int_equal(setup(state), 0);
  ask_sheet();
  one_favourite();
  run(refused, sizeof(refused) / sizeof(refused[0]));
  assert_int_equal(g_asks, 2);
  assert_int_equal(g_nstreams, 1);
  assert_string_equal(item(&g_show, "Now"), "Playing");

  assert_int_equal(teardown(state), 0);
  assert_int_equal(setup(state), 0);
  ask_sheet();
  one_favourite();
  run(mobile, sizeof(mobile) / sizeof(mobile[0]));
  assert_int_equal(g_nstreams, 0);
  assert_string_equal(item(&g_show, "Now"), "Stopped");
  assert_string_equal(item(&g_show, "Wi-Fi"),
                      "Connect to Wi-Fi to play radio");
}

/****************************************************************************
 * Name: test_app_internet_revoked
 *
 * Description:
 *   Don't allow chosen in Settings while a station plays: its stream is
 *   stopped, and none is asked for again.  Started while a stream plays,
 *   and its asks not answered by the system UI: the stream plays on, until
 *   the owner says otherwise.
 ****************************************************************************/

static void stream_plays(uint32_t handle)
{
  g_has_info0 = true;
  memset(&g_info0, 0, sizeof(g_info0));
  g_info0.stream = handle;
  g_info0.stream_state = PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_PLAYING;
  g_info0.stream_kbps = 128;
}

static void revoke_now(void)
{
  assert_string_equal(item(&g_show, "Now"), "Playing");
  assert_int_equal(g_nstops, 0);
  g_ask_answer = PNUT_UI_ANSWER_UI_ANSWER_DENIED;
  permission(PNUT_UI_ANSWER_UI_ANSWER_DENIED);
}

static void see_revoked(void)
{
  assert_int_equal(g_nstops, 1);
  assert_int_equal(g_stops[0], g_given);
  assert_string_equal(item(&g_show, "Now"), "Stopped");
  enter_playing();
}

static void see_unanswered(void)
{
  see_denied();
  assert_int_equal(g_asks, 2);            /* The stream's, the list's */
  assert_int_equal(g_nstops, 0);
  permission(PNUT_UI_ANSWER_UI_ANSWER_ASK);
}

static void test_app_internet_revoked(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, play_favourite },
    { 700, topic_playing },
    { 900, revoke_now },
    { 1200, see_revoked },
    { 1500, NULL },
  };

  static const struct step_s unanswered[] =
  {
    { 600, back_to_list },
    { 900, see_unanswered },
    { 1200, NULL },
  };

  one_favourite();
  run(steps, sizeof(steps) / sizeof(steps[0]));
  assert_int_equal(g_nstreams, 1);
  assert_string_equal(item(&g_show, "Why"),
                      "Radio can\xe2\x80\x99t use the internet");

  assert_int_equal(teardown(state), 0);
  assert_int_equal(setup(state), 0);
  g_ask_status = PNUT_STATUS_UNAVAILABLE;
  stream_plays(9);
  run(unanswered, sizeof(unanswered) / sizeof(unanswered[0]));
  assert_int_equal(g_nstops, 1);
  assert_int_equal(g_stops[0], 9);
}

/****************************************************************************
 * Name: test_app_internet_taken
 *
 * Description:
 *   A stream that plays already, its station the last one asked for: the
 *   internet asked for as the app takes it over.  Don't allow said while
 *   the app was closed: stopped at once.  Not asked yet: it plays on under
 *   the sheet, and Back stops it.  The same when Audio's topic tells of it
 *   only after Welcome, and when Audio itself is reached only after the
 *   answer.  Behind another app nothing is asked, and it plays on until
 *   the app is on top again.
 *
 *   A stream of another handle told of only after Welcome is taken over as
 *   one told of before it is, and stopped; but not by an app resumed where
 *   the owner was, nor by one they picked a station in since, which goes
 *   on showing that station.
 ****************************************************************************/

static void one_last(void)
{
  write_text(g_last, "pnut-radio last 1\n9\t999000\n"
             "128\tZZ\tu1\thttp://kiwi.example:8000/jazz\tjazz\t"
             "Kiwi Jazz Lounge\n");
}

static void ask_denied(void)
{
  g_ask_answer = PNUT_UI_ANSWER_UI_ANSWER_DENIED;
  g_ask_coming = false;
}

static void taken_waits(void)
{
  assert_int_equal(g_asks, 1);
  assert_int_equal(g_nstops, 0);
  assert_int_equal(g_show.screen, NETRADIO_SCR_PLAYING);
  assert_string_equal(g_show.title, "Kiwi Jazz Lounge");
  assert_string_equal(item(&g_show, "Now"), "Playing");
  back_on_sheet();
}

static void taken_heard(void)
{
  assert_int_equal(g_asks, 0);
  assert_int_equal(g_show.screen, NETRADIO_SCR_FAVOURITES);
  audio_publish(9, PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_PLAYING, 0, 0, 128);
}

static void taken_other(void)
{
  assert_int_equal(g_asks, 0);
  assert_int_equal(g_show.screen, NETRADIO_SCR_FAVOURITES);
  audio_publish(12, PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_PLAYING, 0, 0,
                128);
}

static void favourite_picked(void)
{
  g_refuse = PNUT_STATUS_UNAVAILABLE;
  input(NETRADIO_SCR_FAVOURITES, PNUT_UI_INPUT_ACTION_ROW_OPENED, 1, 0);
}

static void picked_other(void)
{
  assert_int_equal(g_show.screen, NETRADIO_SCR_PLAYING);
  audio_publish(12, PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_PLAYING, 0, 0,
                128);
}

static void taken_no_audio(void)
{
  assert_int_equal(g_asks, 1);
  assert_string_equal(item(&g_show, "Now"), "Playing");
  assert_int_equal(pnut_audio_serve(g_loop, NETRADIO_APP_AUDIO, 0,
                                    &g_audio_handlers, NULL, &g_audio), 0);
  g_no_audio = false;
}

static void taken_behind(void)
{
  assert_int_equal(g_asks, 0);
  assert_int_equal(g_nstops, 0);
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

static void test_app_internet_taken(void **state)
{
  static const struct step_s denied[] =
  {
    { 400, NULL },
  };

  static const struct step_s sheet[] =
  {
    { 400, taken_waits },
    { 700, NULL },
  };

  static const struct step_s heard[] =
  {
    { 400, taken_heard },
    { 700, NULL },
  };

  static const struct step_s other[] =
  {
    { 400, taken_other },
    { 700, NULL },
  };

  static const struct step_s picked[] =
  {
    { 400, favourite_picked },
    { 600, picked_other },
    { 900, NULL },
  };

  static const uint8_t token[] =
  {
    1, NETRADIO_VIEW_FAVOURITES, NETRADIO_SCR_FAVOURITES, 0, 0, 0, 0, 0
  };

  static const struct step_s reached[] =
  {
    { 400, taken_no_audio },
    { 3000, NULL },
  };

  static const struct step_s behind[] =
  {
    { 300, hide },
    { 400, taken_heard },
    { 700, taken_behind },
    { 1000, NULL },
  };

  one_last();
  ask_denied();
  stream_plays(9);
  run(denied, sizeof(denied) / sizeof(denied[0]));
  assert_int_equal(g_asks, 1);
  assert_int_equal(g_nstops, 1);
  assert_int_equal(g_stops[0], 9);
  assert_int_equal(g_show.screen, NETRADIO_SCR_PLAYING);
  assert_string_equal(item(&g_show, "Now"), "Stopped");
  assert_int_equal(g_leaves, 0);

  assert_int_equal(teardown(state), 0);
  assert_int_equal(setup(state), 0);
  one_last();
  ask_sheet();
  stream_plays(9);
  run(sheet, sizeof(sheet) / sizeof(sheet[0]));
  assert_int_equal(g_asks, 1);
  assert_int_equal(g_nstops, 1);
  assert_int_equal(g_stops[0], 9);
  assert_string_equal(item(&g_show, "Now"), "Stopped");

  assert_int_equal(teardown(state), 0);
  assert_int_equal(setup(state), 0);
  one_favourite();
  one_last();
  ask_denied();
  run(heard, sizeof(heard) / sizeof(heard[0]));
  assert_int_equal(g_asks, 1);
  assert_int_equal(g_nstops, 1);
  assert_int_equal(g_stops[0], 9);

  assert_int_equal(teardown(state), 0);
  assert_int_equal(setup(state), 0);
  one_last();
  ask_denied();
  stream_plays(9);
  g_no_audio = true;
  run(reached, sizeof(reached) / sizeof(reached[0]));
  assert_int_equal(g_asks, 2);
  assert_int_equal(g_nstops, 1);
  assert_int_equal(g_stops[0], 9);
  assert_string_equal(item(&g_show, "Now"), "Stopped");

  assert_int_equal(teardown(state), 0);
  assert_int_equal(setup(state), 0);
  one_favourite();
  one_last();
  ask_denied();
  run(behind, sizeof(behind) / sizeof(behind[0]));
  assert_int_equal(g_asks, 1);
  assert_int_equal(g_nstops, 1);
  assert_int_equal(g_stops[0], 9);

  assert_int_equal(teardown(state), 0);
  assert_int_equal(setup(state), 0);
  one_favourite();
  one_last();
  ask_denied();
  run(other, sizeof(other) / sizeof(other[0]));
  assert_int_equal(g_asks, 1);
  assert_int_equal(g_nstops, 1);
  assert_int_equal(g_stops[0], 12);
  assert_int_equal(g_show.screen, NETRADIO_SCR_FAVOURITES);

  assert_int_equal(teardown(state), 0);
  assert_int_equal(setup(state), 0);
  one_favourite();
  one_last();
  ask_denied();
  g_reason = PNUT_UI_WELCOME_REASON_RESUMED;
  memcpy(g_token.bytes, token, sizeof(token));
  g_token.size = sizeof(token);
  run(other, sizeof(other) / sizeof(other[0]));
  assert_int_equal(g_asks, 0);
  assert_int_equal(g_nstops, 0);

  assert_int_equal(teardown(state), 0);
  assert_int_equal(setup(state), 0);
  one_favourite();
  run(picked, sizeof(picked) / sizeof(picked[0]));
  assert_int_equal(g_nstreams, 1);
  assert_string_equal(g_show.title, "Kiwi Jazz Lounge");
  assert_string_equal(item(&g_show, "Why"),
                      "Audio isn\xe2\x80\x99t answering");
}

/****************************************************************************
 * Name: test_app_internet_now
 *
 * Description:
 *   Now playing takes over a stream another program asked Audio for, with
 *   Don't allow said before: asked then, and the stream stopped.
 ****************************************************************************/

static void now_unasked(void)
{
  assert_int_equal(g_asks, 0);
  assert_int_equal(g_nstops, 0);
  now_resumed();
}

static void test_app_internet_now(void **state)
{
  static const struct step_s steps[] =
  {
    { 400, now_unasked },
    { 700, NULL },
  };

  static const uint8_t token[] =
  {
    1, NETRADIO_VIEW_FAVOURITES, NETRADIO_SCR_FAVOURITES, 0, 0, 0, 0, 0
  };

  one_favourite();
  one_last();
  ask_denied();
  stream_plays(12);
  g_reason = PNUT_UI_WELCOME_REASON_RESUMED;
  memcpy(g_token.bytes, token, sizeof(token));
  g_token.size = sizeof(token);
  run(steps, sizeof(steps) / sizeof(steps[0]));
  assert_int_equal(g_asks, 1);
  assert_int_equal(g_nstops, 1);
  assert_int_equal(g_stops[0], 12);
  assert_int_equal(g_show.screen, NETRADIO_SCR_PLAYING);
  assert_string_equal(item(&g_show, "Now"), "Stopped");
}

/****************************************************************************
 * Name: test_app_internet_over
 *
 * Description:
 *   A station picked while another plays (taken over, its ask not answered
 *   by the system UI), then refused on the sheet: the one that played is
 *   stopped, by the handle Audio's topic names, and Playing says why the
 *   station picked does not play.
 *
 *   Audio not reached as it is refused: that Stop is sent once it is, but
 *   not if the owner allowed the internet meanwhile.  Audio failing the
 *   Stop: sent again as the app is on top again, until Audio takes it, and
 *   not after; or Now playing takes the stream over, and it is asked about
 *   and stopped as any other, once.
 ****************************************************************************/

static void over_pick(void)
{
  assert_int_equal(g_show.screen, NETRADIO_SCR_PLAYING);
  assert_int_equal(g_asks, 1);
  assert_int_equal(g_nstops, 0);
  back_to_list();
}

static void over_play(void)
{
  assert_int_equal(g_show.screen, NETRADIO_SCR_FAVOURITES);
  input(NETRADIO_SCR_FAVOURITES, PNUT_UI_INPUT_ACTION_ROW_OPENED, 1, 0);
}

static void over_sheet(void)
{
  g_ask_status = PNUT_STATUS_OK;
  ask_sheet();
  over_play();
}

static void over_refused(void)
{
  assert_int_equal(g_asks, 2);
  assert_int_equal(g_nstops, 0);
  assert_string_equal(item(&g_show, "Now"), "Connecting\xe2\x80\xa6");
  ask_denied();
  permission(PNUT_UI_ANSWER_UI_ANSWER_DENIED);
}

static void over_audio_gone(void)
{
  pnut_audio_close(&g_audio);
}

static void over_audio_back(void)
{
  assert_int_equal(g_nstops, 0);
  assert_int_equal(pnut_audio_serve(g_loop, NETRADIO_APP_AUDIO, 0,
                                    &g_audio_handlers, NULL, &g_audio), 0);
}

static void over_failed(void)
{
  assert_int_equal(g_nstops, 1);
  assert_int_equal(g_stops[0], 12);
  see_not_allowed();
  g_stop_status = PNUT_STATUS_OK;
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

static void over_stopped(void)
{
  assert_int_equal(g_nstops, 2);
  assert_int_equal(g_stops[1], 12);
  see_not_allowed();
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

static void over_now(void)
{
  assert_int_equal(g_nstops, 1);
  g_stop_status = PNUT_STATUS_OK;
  now_on_favourites();
}

static void test_app_internet_over(void **state)
{
  static const struct step_s refused[] =
  {
    { 400, over_pick },
    { 600, over_sheet },
    { 800, over_refused },
    { 1100, NULL },
  };

  static const struct step_s unreached[] =
  {
    { 400, over_pick },
    { 600, over_sheet },
    { 700, over_audio_gone },
    { 800, over_refused },
    { 1000, over_audio_back },
    { 3500, NULL },
  };

  static const struct step_s allowed[] =
  {
    { 400, over_pick },
    { 600, over_sheet },
    { 700, over_audio_gone },
    { 800, over_refused },
    { 900, allow },
    { 1000, over_audio_back },
    { 3500, NULL },
  };

  static const struct step_s failing[] =
  {
    { 400, over_pick },
    { 600, over_sheet },
    { 800, over_refused },
    { 1000, over_failed },
    { 1200, over_stopped },
    { 1400, NULL },
  };

  static const struct step_s taken[] =
  {
    { 400, over_pick },
    { 600, over_sheet },
    { 800, over_refused },
    { 1000, back_to_list },
    { 1200, over_now },
    { 1500, NULL },
  };

  one_favourite();
  g_ask_status = PNUT_STATUS_UNAVAILABLE;
  stream_plays(12);
  run(refused, sizeof(refused) / sizeof(refused[0]));
  assert_int_equal(g_nstops, 1);
  assert_int_equal(g_stops[0], 12);
  assert_string_equal(g_show.title, "Kiwi Jazz Lounge");
  see_not_allowed();

  assert_int_equal(teardown(state), 0);
  assert_int_equal(setup(state), 0);
  one_favourite();
  g_ask_status = PNUT_STATUS_UNAVAILABLE;
  stream_plays(12);
  run(unreached, sizeof(unreached) / sizeof(unreached[0]));
  assert_int_equal(g_nstops, 1);
  assert_int_equal(g_stops[0], 12);
  see_not_allowed();

  assert_int_equal(teardown(state), 0);
  assert_int_equal(setup(state), 0);
  one_favourite();
  g_ask_status = PNUT_STATUS_UNAVAILABLE;
  stream_plays(12);
  run(allowed, sizeof(allowed) / sizeof(allowed[0]));
  assert_int_equal(g_nstops, 0);

  assert_int_equal(teardown(state), 0);
  assert_int_equal(setup(state), 0);
  one_favourite();
  g_ask_status = PNUT_STATUS_UNAVAILABLE;
  g_stop_status = PNUT_STATUS_UNAVAILABLE;
  stream_plays(12);
  run(failing, sizeof(failing) / sizeof(failing[0]));
  assert_int_equal(g_nstops, 2);
  see_not_allowed();

  assert_int_equal(teardown(state), 0);
  assert_int_equal(setup(state), 0);
  one_favourite();
  g_ask_status = PNUT_STATUS_UNAVAILABLE;
  g_stop_status = PNUT_STATUS_UNAVAILABLE;
  stream_plays(12);
  run(taken, sizeof(taken) / sizeof(taken[0]));
  assert_int_equal(g_asks, 3);
  assert_int_equal(g_nstops, 2);
  assert_int_equal(g_stops[1], 12);
  assert_string_equal(item(&g_show, "Now"), "Stopped");
}

/****************************************************************************
 * Name: test_app_internet_silent
 *
 * Description:
 *   A station picked while another of the app's plays, and the system UI
 *   does not answer: nothing was refused, so the one that plays goes on,
 *   and Playing shows it again, where Stop stops it; it is the station
 *   kept in the app's file too.  Nothing playing: Playing says why the
 *   station picked does not play.
 ****************************************************************************/

static void silent_play(void)
{
  assert_int_equal(g_show.screen, NETRADIO_SCR_FAVOURITES);
  input(NETRADIO_SCR_FAVOURITES, PNUT_UI_INPUT_ACTION_ROW_OPENED, 2, 0);
}

static void silent_playing(void)
{
  struct netradio_last_s last;

  assert_int_equal(g_asks, 2);
  assert_int_equal(g_nstops, 0);
  assert_int_equal(g_show.screen, NETRADIO_SCR_PLAYING);
  assert_string_equal(g_show.title, "Kiwi Jazz Lounge");
  assert_string_equal(item(&g_show, "Now"), "Playing");
  assert_null(item(&g_show, "Why"));
  assert_string_equal(g_show.middle, "Stop");
  assert_int_equal(netradio_store_read_last(g_last, &last), 0);
  assert_int_equal(last.handle, 9);
  assert_string_equal(last.station.name, "Kiwi Jazz Lounge");
  enter_playing();
}

static void test_app_internet_silent(void **state)
{
  static const struct step_s plays[] =
  {
    { 400, over_pick },
    { 600, silent_play },
    { 900, silent_playing },
    { 1200, NULL },
  };

  static const struct step_s nothing[] =
  {
    { 400, over_play },
    { 700, NULL },
  };

  write_text(g_favs, "pnut-radio favourites 1\n"
             "128\tZZ\tu1\thttp://kiwi.example:8000/jazz\tjazz\t"
             "Kiwi Jazz Lounge\n"
             "64\tYY\tu2\thttp://fjord.example/talk\ttalk\t"
             "Fjord Talk\n");
  one_last();
  g_ask_status = PNUT_STATUS_UNAVAILABLE;
  stream_plays(9);
  run(plays, sizeof(plays) / sizeof(plays[0]));
  assert_int_equal(g_nstreams, 0);
  assert_int_equal(g_nstops, 1);
  assert_int_equal(g_stops[0], 9);
  assert_string_equal(item(&g_show, "Now"), "Stopped");

  assert_int_equal(teardown(state), 0);
  assert_int_equal(setup(state), 0);
  one_favourite();
  g_ask_status = PNUT_STATUS_UNAVAILABLE;
  run(nothing, sizeof(nothing) / sizeof(nothing[0]));
  assert_int_equal(g_asks, 1);
  see_not_allowed();
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_app_popular, setup, teardown),
    cmocka_unit_test_setup_teardown(test_app_play, setup, teardown),
    cmocka_unit_test_setup_teardown(test_app_quiet, setup, teardown),
    cmocka_unit_test_setup_teardown(test_app_reasons, setup, teardown),
    cmocka_unit_test_setup_teardown(test_app_refused, setup, teardown),
    cmocka_unit_test_setup_teardown(test_app_no_audio, setup, teardown),
    cmocka_unit_test_setup_teardown(test_app_remote, setup, teardown),
    cmocka_unit_test_setup_teardown(test_app_foreign, setup, teardown),
    cmocka_unit_test_setup_teardown(test_app_wifi, setup, teardown),
    cmocka_unit_test_setup_teardown(test_app_unreachable, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_app_search, setup, teardown),
    cmocka_unit_test_setup_teardown(test_app_favourites, setup, teardown),
    cmocka_unit_test_setup_teardown(test_app_favourites_kept, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_app_favourites_full, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_app_full_sheet, setup, teardown),
    cmocka_unit_test_setup_teardown(test_app_pages, setup, teardown),
    cmocka_unit_test_setup_teardown(test_app_now, setup, teardown),
    cmocka_unit_test_setup_teardown(test_app_now_resumed, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_app_now_asked, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_app_now_other, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_app_far_row, setup, teardown),
    cmocka_unit_test_setup_teardown(test_app_show_again, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_app_place, setup, teardown),
    cmocka_unit_test_setup_teardown(test_app_volume, setup, teardown),
    cmocka_unit_test_setup_teardown(test_app_volume_steps, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_app_focus_kept, setup, teardown),
    cmocka_unit_test_setup_teardown(test_app_search_enter, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_app_pending_replaced, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_app_internet_once, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_app_internet_back, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_app_internet_play, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_app_internet_revoked, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_app_internet_taken, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_app_internet_now, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_app_internet_over, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_app_internet_silent, setup,
                                    teardown),
  };

  return cmocka_run_group_tests_name("netradio_app", tests, NULL, NULL);
}
