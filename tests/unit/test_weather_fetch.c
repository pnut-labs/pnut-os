/****************************************************************************
 * pnut-os/tests/unit/test_weather_fetch.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Weather's fetches (weather_fetch.c) on a real loop with one worker,
 * against a server of the test's own on 127.0.0.1: nothing leaves the
 * computer.  The source's hosts are looked up by the test
 * (__wrap_getaddrinfo()), each at a documentation address that connect()
 * takes to the server (__wrap_connect()), whatever the port.  What is
 * tested most is what must never happen: the last good forecast replaced
 * by a login page, an empty reply or half a forecast.  Every place and
 * position is made up (weather_fixture.h).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <dirent.h>
#include <errno.h>
#include <netdb.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/timer.h>
#include <pnut/worker.h>

#include "fake_server.h"
#include "pnut/time.pb.h"
#include "weather_fetch.h"
#include "weather_fixture.h"
#include "weather_store.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define PUBLIC_ADDR  0xcb007107   /* 203.0.113.7, TEST-NET-3 */

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A reply that is not a whole forecast: its status line and headers, its
 * body (NULL: the forecast's), how much of the body goes, and what the
 * owner is told
 */

struct bad_s
{
  FAR const char *what;
  FAR const char *head;
  FAR const char *body;
  int part;                       /* Percent of the body sent */
  int fail;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static FAR struct pnut_loop_s *g_loop;
static struct weather_fetch_s g_f;
static struct appperm_s g_perm;
static struct weather_place_s g_place;
static struct weather_s g_got;
static struct weather_s g_want;
static struct weather_matches_s g_matches;
static struct weather_answer_s g_answer;
static int g_answers;
static int g_expect;
static uint16_t g_again;          /* Another started from the answer, the
                                   * network there: the server's port */

static char g_json[FIX_JSON_MAX];
static char g_top[32];
static char g_dir[64];

static int g_connects;
static uint16_t g_port;
static int g_fsync_ms;
static int g_submit_fails;        /* This submit from now fails */
static struct addrinfo g_ai;
static struct sockaddr_in g_sa;

static const struct bad_s g_bad[] =
{
  { "a login page", "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n",
    "<!DOCTYPE html><html><body>Sign in to Mock Cafe</body></html>", 100,
    WEATHER_FAIL_ANSWER },
  { "a login page elsewhere", "HTTP/1.1 302 Found\r\n"
    "Location: http://portal.example/login\r\n", "", 100,
    WEATHER_FAIL_ANSWER },
  { "a login first", "HTTP/1.1 511 Network Authentication Required\r\n",
    "<html></html>", 100, WEATHER_FAIL_ANSWER },
  { "an empty reply", "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n", "", 100,
    WEATHER_FAIL_ANSWER },
  { "no content", "HTTP/1.1 204 No Content\r\n", "", 100,
    WEATHER_FAIL_ANSWER },
  { "half a forecast", "HTTP/1.1 200 OK\r\n", NULL, 50,
    WEATHER_FAIL_ANSWER },
  { "all but its end", "HTTP/1.1 200 OK\r\n", NULL, 99,
    WEATHER_FAIL_ANSWER },
  { "a forecast cut short of its length",
    "HTTP/1.1 200 OK\r\nContent-Length: 9999\r\n", NULL, 100,
    WEATHER_FAIL_NETWORK },
  { "JSON of another service", "HTTP/1.1 200 OK\r\n",
    "{\"status\":\"login\"}", 100, WEATHER_FAIL_ANSWER },
  { "an error of the service's", "HTTP/1.1 400 Bad Request\r\n",
    "{\"error\":true,\"reason\":\"No\"}", 100, WEATHER_FAIL_SERVICE },
  { "too many requests", "HTTP/1.1 429 Too Many Requests\r\n",
    "{\"error\":true}", 100, WEATHER_FAIL_LIMIT },
  { "the service down", "HTTP/1.1 503 Service Unavailable\r\n", "down", 100,
    WEATHER_FAIL_SERVICE },
  { "the service moved to https", "HTTP/1.1 301 Moved Permanently\r\n"
    "Location: https://api.open-meteo.com/v1/forecast\r\n", "", 100,
    WEATHER_FAIL_HTTPS },
  { "no HTTP at all", "Welcome to Mock Cafe\r\n", "", 100,
    WEATHER_FAIL_ANSWER }
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

int __real_connect(int fd, FAR const struct sockaddr *addr, socklen_t len);
int __wrap_connect(int fd, FAR const struct sockaddr *addr, socklen_t len);
int __wrap_getaddrinfo(FAR const char *host, FAR const char *service,
                       FAR const struct addrinfo *hints,
                       FAR struct addrinfo **res);
void __wrap_freeaddrinfo(FAR struct addrinfo *res);
int __real_fsync(int fd);
int __wrap_fsync(int fd);
int __real_pnut_job_submit_drop(FAR struct pnut_loop_s *loop,
                                pnut_job_run_t run, pnut_job_done_t done,
                                pnut_job_drop_t drop, FAR void *arg);
int __wrap_pnut_job_submit_drop(FAR struct pnut_loop_s *loop,
                                pnut_job_run_t run, pnut_job_done_t done,
                                pnut_job_drop_t drop, FAR void *arg);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Every name is at PUBLIC_ADDR, and PUBLIC_ADDR's every port the
 * server's, on 127.0.0.1; nothing else is reached
 */

int __wrap_getaddrinfo(FAR const char *host, FAR const char *service,
                       FAR const struct addrinfo *hints,
                       FAR struct addrinfo **res)
{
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

  memcpy(&in, addr, sizeof(in));
  if (g_port != 0 && ntohl(in.sin_addr.s_addr) == PUBLIC_ADDR)
    {
      __atomic_add_fetch(&g_connects, 1, __ATOMIC_SEQ_CST);
      in.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      in.sin_port = htons(g_port);
      return __real_connect(fd, (FAR struct sockaddr *)&in, sizeof(in));
    }

  errno = ENETUNREACH;
  return -1;
}

int __wrap_fsync(int fd)
{
  struct timespec ts;
  int ms = __atomic_load_n(&g_fsync_ms, __ATOMIC_SEQ_CST);

  ts.tv_sec = 0;
  ts.tv_nsec = ms * 1000000L;
  nanosleep(&ts, NULL);
  return __real_fsync(fd);
}

int __wrap_pnut_job_submit_drop(FAR struct pnut_loop_s *loop,
                                pnut_job_run_t run, pnut_job_done_t done,
                                pnut_job_drop_t drop, FAR void *arg)
{
  if (g_submit_fails > 0 && --g_submit_fails == 0)
    {
      return -EBUSY;
    }

  return __real_pnut_job_submit_drop(loop, run, done, drop, arg);
}

static void on_answer(FAR struct weather_fetch_s *f,
                      FAR const struct weather_answer_s *a, FAR void *arg)
{
  assert_ptr_equal(f, &g_f);
  assert_ptr_equal(arg, &g_place);
  assert_false(weather_fetch_busy(f));
  g_answer = *a;
  if (a->forecast != NULL)
    {
      g_got = *a->forecast;
    }

  if (a->matches != NULL)
    {
      g_matches = *a->matches;
    }

  if (g_again != 0)
    {
      g_port = g_again;
      g_again = 0;
      assert_int_equal(weather_fetch_forecast(f, &g_place, FIX_NOW), 0);
    }

  if (++g_answers == g_expect)
    {
      pnut_loop_stop(g_loop, 0);
    }
}

static void on_stop(FAR struct pnut_loop_s *loop,
                    FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_loop_stop(loop, 0);
}

/* Run the loop until so many answers have come in all, or ms pass */

static void run(int expect, uint32_t ms)
{
  FAR struct pnut_timer_s *timer;

  g_expect = expect;
  assert_int_equal(pnut_timer_start(g_loop, ms, 0, on_stop, NULL, &timer),
                   0);
  assert_int_equal(pnut_loop_run(g_loop), 0);
  if (g_answers >= expect)
    {
      pnut_timer_cancel(g_loop, timer);
    }

  g_expect = 0;
}

static void told(int kind, pnut_ui_answer_t answer, FAR void *arg)
{
}

/* The owner's answer, as the system UI sends it */

static void permit(int answer)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_PERMISSION_TAG;
  ev.kind.permission.kind = APPPERM_INTERNET;
  ev.kind.permission.answer = answer;
  appperm_event(&g_perm, &ev);
}

static int setup(void **state)
{
  struct pnut_loop_config_s config;

  strcpy(g_top, "/tmp/pnut-weather-XXXXXX");
  assert_non_null(mkdtemp(g_top));
  snprintf(g_dir, sizeof(g_dir), "%s/data", g_top);

  pnut_loop_defaults(&config);
  config.name = "test";
  config.workers = 1;
  config.jobs = 2;
  config.stacksize = 131072;
  assert_int_equal(pnut_loop_create(&config, &g_loop), 0);
  unsetenv("LANG");               /* English, whatever the computer's */

  appperm_init(&g_perm, NULL, told, NULL);
  permit(PNUT_UI_ANSWER_UI_ANSWER_ALLOWED);
  fix_place(&g_place);
  assert_int_equal(weather_fetch_init(&g_f, g_loop, &g_perm, g_dir,
                                      on_answer, &g_place), 0);
  memset(&g_answer, 0, sizeof(g_answer));
  g_answers = 0;
  g_again = 0;
  g_connects = 0;
  g_port = 0;
  g_submit_fails = 0;
  __atomic_store_n(&g_fsync_ms, 0, __ATOMIC_SEQ_CST);
  return 0;
}

static int teardown(void **state)
{
  char cmd[64];

  weather_fetch_deinit(&g_f);
  pnut_loop_destroy(g_loop);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_top);
  assert_int_equal(system(cmd), 0);
  return 0;
}

/* A server that answers one request with a whole forecast */

static FAR struct fake_server_s *serve(void)
{
  FAR struct fake_server_s *s = fake_server_new(1);
  size_t len = fix_json(g_json, NULL, 0);

  fake_server_reply(s, 0, "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\n"
                    "Content-Type: application/json; charset=utf-8\r\n\r\n"
                    "%s", len, g_json);
  s->piece = 700;
  fake_server_go(s);
  g_port = s->port;
  return s;
}

static int files(void)
{
  FAR struct dirent *entry;
  FAR DIR *dir = opendir(g_dir);
  int n = 0;

  if (dir == NULL)
    {
      return 0;
    }

  while ((entry = readdir(dir)) != NULL)
    {
      n += entry->d_name[0] != '.';
    }

  closedir(dir);
  return n;
}

/* The last good forecast, there before a fetch that fails, and after it
 * the same, the only file
 */

static void good_before(void)
{
  fix_weather(&g_want);
  g_want.now.temp = 123;
  assert_int_equal(weather_store_write(g_dir, g_place.id, &g_want), 0);
}

static void good_after(FAR const char *what)
{
  struct weather_s kept;

  if (weather_store_read(g_dir, &g_place, &kept) != 0 ||
      memcmp(&kept, &g_want, sizeof(kept)) != 0 || files() != 1)
    {
      fail_msg("%s: the last good forecast is gone", what);
    }
}

/****************************************************************************
 * Name: test_fetch_forecast
 *
 * Description:
 *   A place's forecast asked for, read and given, for the place and the
 *   time it was asked; its file the record, alone in the folder.  The
 *   request says what the owner was told it would, and nothing more.
 ****************************************************************************/

static void test_fetch_forecast(void **state)
{
  FAR struct fake_server_s *s = serve();
  struct weather_s kept;

  assert_false(weather_fetch_busy(&g_f));
  assert_int_equal(weather_fetch_forecast(&g_f, &g_place, FIX_NOW), 0);
  assert_true(weather_fetch_busy(&g_f));
  assert_int_equal(weather_fetch_forecast(&g_f, &g_place, FIX_NOW),
                   -EBUSY);
  assert_int_equal(weather_fetch_search(&g_f, "Exampleton"), -EBUSY);
  run(1, 3000);
  fake_server_end(s);

  assert_int_equal(g_answers, 1);
  assert_int_equal(g_answer.fail, WEATHER_OK);
  assert_int_equal(g_answer.ret, 0);
  assert_int_equal(g_answer.kept, 0);
  assert_non_null(g_answer.forecast);
  assert_null(g_answer.matches);
  fix_weather(&g_want);
  assert_memory_equal(&g_got, &g_want, sizeof(g_got));
  assert_int_equal(weather_store_read(g_dir, &g_place, &kept), 0);
  assert_memory_equal(&kept, &g_want, sizeof(kept));
  assert_int_equal(files(), 1);

  assert_int_equal(g_connects, 1);
  assert_memory_equal(s->request[0],
                      "GET /v1/forecast?latitude=-12.34&longitude=-111.11"
                      "&elevation=321&current=", 72);
  assert_non_null(strstr(s->request[0],
                         "&wind_speed_unit=ms HTTP/1.1\r\n"));
  assert_non_null(strstr(s->request[0],
                         "\r\nHost: api.open-meteo.com\r\n"));
  assert_non_null(strstr(s->request[0], "\r\nUser-Agent: pnut-os/0.1\r\n"));
  assert_null(strstr(s->request[0], "Exampleton"));
}

/****************************************************************************
 * Name: test_fetch_bad
 *
 * Description:
 *   Each reply that is not a whole forecast: the owner told why, nothing
 *   given, and the last good forecast's file as it was.
 ****************************************************************************/

static void test_fetch_bad(void **state)
{
  FAR struct fake_server_s *s;
  FAR const char *body;
  size_t len;
  size_t i;

  good_before();
  for (i = 0; i < sizeof(g_bad) / sizeof(g_bad[0]); i++)
    {
      body = g_bad[i].body;
      if (body == NULL)
        {
          fix_json(g_json, NULL, 0);
          body = g_json;
        }

      len = strlen(body) * g_bad[i].part / 100;
      s = fake_server_new(1);
      fake_server_reply(s, 0, "%s\r\n%.*s", g_bad[i].head, (int)len, body);
      fake_server_go(s);
      g_port = s->port;
      assert_int_equal(weather_fetch_forecast(&g_f, &g_place, FIX_NOW), 0);
      run(i + 1, 3000);
      fake_server_end(s);

      assert_int_equal(g_answers, i + 1);
      assert_null(g_answer.forecast);
      if (g_answer.fail != g_bad[i].fail)
        {
          fail_msg("%s: %d (%d, %d)", g_bad[i].what, g_answer.fail,
                   g_answer.ret, g_answer.status);
        }

      good_after(g_bad[i].what);
      assert_int_equal(g_connects, i + 1);
    }

  assert_int_equal(g_answer.status, 0);

  /* One hour's rain null, and a whole forecast of the day before */

  for (i = 0; i < 2; i++)
    {
      static const struct fix_patch_s patch =
      {
        "hourly/precipitation/30", "null"
      };

      fix_json(g_json, &patch, i == 0 ? 1 : 0);
      s = fake_server_new(1);
      fake_server_reply(s, 0, "HTTP/1.1 200 OK\r\n\r\n%s", g_json);
      fake_server_go(s);
      g_port = s->port;
      g_answers = 0;
      assert_int_equal(weather_fetch_forecast(&g_f, &g_place,
                                              FIX_NOW + i * 86400), 0);
      run(1, 3000);
      fake_server_end(s);
      assert_int_equal(g_answer.fail, i == 0 ? WEATHER_FAIL_ANSWER :
                                               WEATHER_FAIL_TIME);
      assert_int_equal(g_answer.status, 200);
      good_after("not whole, or old");
    }

  /* A login page whose server keeps the connection: refused by its first
   * bytes, long before the deadline
   */

  s = fake_server_new(1);
  fake_server_reply(s, 0, "HTTP/1.1 200 OK\r\n\r\n<!DOCTYPE html>");
  s->stall[0] = true;
  fake_server_go(s);
  g_port = s->port;
  g_answers = 0;
  assert_int_equal(weather_fetch_forecast(&g_f, &g_place, FIX_NOW), 0);
  run(1, 2000);
  fake_server_end(s);
  assert_int_equal(g_answers, 1);
  assert_int_equal(g_answer.fail, WEATHER_FAIL_ANSWER);
  good_after("a login page held open");

  /* A reply that does not end: read no further than the cap */

  s = fake_server_new(1);
  fake_server_reply(s, 0, "HTTP/1.1 200 OK\r\n\r\n");
  fake_server_body(s, 0, "    ", 4, WEATHER_REPLY_MAX, 0);
  fake_server_go(s);
  g_port = s->port;
  g_answers = 0;
  assert_int_equal(weather_fetch_forecast(&g_f, &g_place, FIX_NOW), 0);
  run(1, 3000);
  fake_server_end(s);
  assert_int_equal(g_answer.ret, -EFBIG);
  assert_int_equal(g_answer.fail, WEATHER_FAIL_ANSWER);
  good_after("a reply without end");
}

/****************************************************************************
 * Name: test_fetch_unreached
 *
 * Description:
 *   No network; the service silent past the deadline: said as such, the
 *   last good forecast kept, and the next fetch, started from the answer,
 *   whole.
 ****************************************************************************/

static void test_fetch_unreached(void **state)
{
  FAR struct fake_server_s *s;
  struct weather_s kept;

  good_before();
  assert_int_equal(weather_fetch_forecast(&g_f, &g_place, FIX_NOW), 0);
  run(1, 3000);
  assert_int_equal(g_answers, 1);
  assert_int_equal(g_answer.ret, -ENETUNREACH);
  assert_int_equal(g_answer.fail, WEATHER_FAIL_NETWORK);
  assert_null(g_answer.forecast);
  good_after("no network");

  s = fake_server_new(1);
  s->silent[0] = true;
  fake_server_go(s);
  g_port = s->port;
  g_f.deadline_ms = 300;
  assert_int_equal(weather_fetch_forecast(&g_f, &g_place, FIX_NOW), 0);
  run(2, 3000);
  fake_server_end(s);
  assert_int_equal(g_answers, 2);
  assert_int_equal(g_answer.ret, -ETIMEDOUT);
  assert_int_equal(g_answer.fail, WEATHER_FAIL_TIMEOUT);
  good_after("a silent service");

  /* No network, then one: the second fetch, from the first's answer */

  g_port = 0;
  g_f.deadline_ms = WEATHER_DEADLINE_MS;
  s = fake_server_new(1);
  fix_json(g_json, NULL, 0);
  fake_server_reply(s, 0, "HTTP/1.1 200 OK\r\n\r\n%s", g_json);
  fake_server_go(s);
  g_again = s->port;
  assert_int_equal(weather_fetch_forecast(&g_f, &g_place, FIX_NOW), 0);
  run(4, 3000);
  fake_server_end(s);
  assert_int_equal(g_answers, 4);
  assert_int_equal(g_answer.fail, WEATHER_OK);
  assert_int_equal(weather_store_read(g_dir, &g_place, &kept), 0);
  assert_int_equal(kept.now.temp, 41);
}

/****************************************************************************
 * Name: test_fetch_allowed
 *
 * Description:
 *   Nothing is asked of anybody before the owner allows the internet, nor
 *   once they no longer do, nor while the clock is not set.
 ****************************************************************************/

static void test_fetch_allowed(void **state)
{
  FAR struct fake_server_s *s = serve();

  permit(PNUT_UI_ANSWER_UI_ANSWER_ASK);
  assert_int_equal(weather_fetch_forecast(&g_f, &g_place, FIX_NOW),
                   -EACCES);
  assert_int_equal(weather_fetch_search(&g_f, "Exampleton"), -EACCES);
  permit(PNUT_UI_ANSWER_UI_ANSWER_DENIED);
  assert_int_equal(weather_fetch_forecast(&g_f, &g_place, FIX_NOW),
                   -EACCES);
  permit(PNUT_UI_ANSWER_UI_ANSWER_ALLOWED);
  appperm_lost(&g_perm);
  assert_int_equal(weather_fetch_forecast(&g_f, &g_place, FIX_NOW),
                   -EACCES);

  permit(PNUT_UI_ANSWER_UI_ANSWER_ALLOWED);
  assert_int_equal(weather_fetch_forecast(&g_f, &g_place, 0), -EAGAIN);
  assert_false(weather_fetch_busy(&g_f));
  run(1, 100);
  assert_int_equal(g_answers, 0);
  assert_int_equal(g_connects, 0);

  assert_int_equal(weather_fetch_forecast(&g_f, &g_place, FIX_NOW), 0);
  run(1, 3000);
  assert_int_equal(g_answer.fail, WEATHER_OK);
  fake_server_end(s);

  assert_false(weather_clock_set(PNUT_TIME_INFO_SOURCE_NONE));
  assert_false(weather_clock_set(PNUT_TIME_INFO_SOURCE_SAVED));
  assert_true(weather_clock_set(PNUT_TIME_INFO_SOURCE_OWNER));
  assert_true(weather_clock_set(PNUT_TIME_INFO_SOURCE_NETWORK));
  assert_true(weather_clock_set(PNUT_TIME_INFO_SOURCE_GNSS));
}

/****************************************************************************
 * Name: test_fetch_cancel
 *
 * Description:
 *   Cancelled while the reply is on its way: no answer, the last good
 *   forecast kept.  Cancelled while its file is written: no answer, the
 *   file whole.  The next one can start at once.
 ****************************************************************************/

static void test_fetch_cancel(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(1);
  struct weather_s kept;
  int i;

  good_before();
  fake_server_reply(s, 0, "HTTP/1.1 200 OK\r\n\r\n{\"latitude\":1,");
  s->stall[0] = true;
  fake_server_go(s);
  g_port = s->port;
  assert_int_equal(weather_fetch_forecast(&g_f, &g_place, FIX_NOW), 0);
  run(1, 150);
  weather_fetch_cancel(&g_f);
  assert_false(weather_fetch_busy(&g_f));
  weather_fetch_cancel(&g_f);
  run(1, 150);
  fake_server_end(s);
  assert_int_equal(g_answers, 0);
  good_after("a cancel");

  s = serve();
  __atomic_store_n(&g_fsync_ms, 200, __ATOMIC_SEQ_CST);
  assert_int_equal(weather_fetch_forecast(&g_f, &g_place, FIX_NOW), 0);
  for (i = 0; i < 100 && g_f.save == NULL; i++)
    {
      run(1, 10);
    }

  assert_non_null(g_f.save);
  assert_true(weather_fetch_busy(&g_f));
  weather_fetch_cancel(&g_f);
  assert_false(weather_fetch_busy(&g_f));
  run(1, 500);
  fake_server_end(s);
  assert_int_equal(g_answers, 0);
  assert_int_equal(weather_store_read(g_dir, &g_place, &kept), 0);
  assert_int_equal(kept.now.temp, 41);

  __atomic_store_n(&g_fsync_ms, 0, __ATOMIC_SEQ_CST);
  s = serve();
  assert_int_equal(weather_fetch_forecast(&g_f, &g_place, FIX_NOW), 0);
  run(1, 3000);
  fake_server_end(s);
  assert_int_equal(g_answers, 1);
  assert_int_equal(g_answer.fail, WEATHER_OK);
}

/****************************************************************************
 * Name: test_fetch_not_kept
 *
 * Description:
 *   A forecast whose file cannot be written, or whose job cannot be
 *   taken, is given all the same, and says that it is not kept; the old
 *   file stays.
 ****************************************************************************/

static void test_fetch_not_kept(void **state)
{
  FAR struct fake_server_s *s = serve();
  struct weather_s kept;
  char path[96];

  good_before();
  snprintf(path, sizeof(path), "%s/forecast-1.new", g_dir);
  assert_int_equal(mkdir(path, 0700), 0);
  assert_int_equal(weather_fetch_forecast(&g_f, &g_place, FIX_NOW), 0);
  run(1, 3000);
  fake_server_end(s);
  assert_int_equal(g_answer.fail, WEATHER_OK);
  assert_true(g_answer.kept < 0);
  assert_int_equal(g_got.now.temp, 41);
  assert_int_equal(weather_store_read(g_dir, &g_place, &kept), 0);
  assert_int_equal(kept.now.temp, 123);
  assert_int_equal(rmdir(path), 0);

  s = serve();
  g_submit_fails = 2;             /* The fetch's own is the first */
  assert_int_equal(weather_fetch_forecast(&g_f, &g_place, FIX_NOW), 0);
  run(2, 3000);
  fake_server_end(s);
  assert_int_equal(g_answers, 2);
  assert_int_equal(g_answer.fail, WEATHER_OK);
  assert_int_equal(g_answer.kept, -EBUSY);
  assert_non_null(g_answer.forecast);
  good_after("no job for the file");
}

/****************************************************************************
 * Name: test_fetch_search
 *
 * Description:
 *   A search's places given; none found is an answer too.  The words are
 *   trimmed, and too few letters or too long a text asked of nobody.  No
 *   position is in the request.
 ****************************************************************************/

static void test_fetch_search(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(2);
  char words[WEATHER_WORDS_MAX + 8];

  assert_int_equal(weather_fetch_search(&g_f, ""), -EINVAL);
  assert_int_equal(weather_fetch_search(&g_f, "   "), -EINVAL);
  assert_int_equal(weather_fetch_search(&g_f, " a "), -EINVAL);
  assert_int_equal(weather_fetch_search(&g_f, "\xc5\x81"), -EINVAL);
  memset(words, 'a', sizeof(words));
  words[WEATHER_WORDS_MAX + 1] = '\0';
  assert_int_equal(weather_fetch_search(&g_f, words), -EINVAL);

  fake_server_reply(s, 0, "HTTP/1.1 200 OK\r\n\r\n"
                    "{\"results\":[{\"name\":\"Exampleton\","
                    "\"latitude\":-12.34,\"longitude\":-111.11,"
                    "\"elevation\":321,\"country\":\"Testland\"}],"
                    "\"generationtime_ms\":0.5}");
  fake_server_reply(s, 1, "HTTP/1.1 200 OK\r\n\r\n"
                    "{\"generationtime_ms\":0.5}");
  fake_server_go(s);
  g_port = s->port;

  assert_int_equal(weather_fetch_search(&g_f, "  Example \xc5\x81 "), 0);
  run(1, 3000);
  assert_int_equal(g_answer.fail, WEATHER_OK);
  assert_null(g_answer.forecast);
  assert_non_null(g_answer.matches);
  assert_int_equal(g_matches.count, 1);
  assert_string_equal(g_matches.places[0].name, "Exampleton");
  assert_int_equal(g_matches.places[0].height, 321);

  assert_int_equal(weather_fetch_search(&g_f, "Nowhere"), 0);
  run(2, 3000);
  assert_int_equal(g_answer.fail, WEATHER_OK);
  assert_int_equal(g_matches.count, 0);
  fake_server_end(s);

  assert_memory_equal(s->request[0], "GET /v1/search?count=5&format=json"
                      "&language=en&name=Example%20%C5%81 HTTP/1.1\r\n",
                      75);
  assert_non_null(strstr(s->request[0],
                         "\r\nHost: geocoding-api.open-meteo.com\r\n"));
  assert_null(strstr(s->request[0], "12.34"));
  assert_int_equal(files(), 0);
}

/****************************************************************************
 * Name: test_fetch_language
 *
 * Description:
 *   A search says the phone's language, "pl", "fr" or "en", and nothing
 *   else that LANG may hold; a forecast says none.
 ****************************************************************************/

static void test_fetch_language(void **state)
{
  static FAR const char * const langs[][2] =
  {
    { NULL, "en" },
    { "pl", "pl" },
    { "fr", "fr" },
    { "", "en" },
    { "en_US.UTF-8", "en" },
    { "pl_PL", "en" },
    { "p", "en" },
    { "xx", "en" },
    { "fr&name=x", "en" }
  };

  FAR struct fake_server_s *s;
  char asks[96];
  size_t n = sizeof(langs) / sizeof(langs[0]);
  size_t i;

  for (i = 0; i < n; i++)
    {
      assert_int_equal(langs[i][0] != NULL ?
                       setenv("LANG", langs[i][0], 1) : unsetenv("LANG"), 0);
      s = fake_server_new(1);
      fake_server_reply(s, 0, "HTTP/1.1 200 OK\r\n\r\n"
                        "{\"generationtime_ms\":0.5}");
      fake_server_go(s);
      g_port = s->port;
      assert_int_equal(weather_fetch_search(&g_f, "Exampleton"), 0);
      run((int)i + 1, 3000);
      fake_server_end(s);
      assert_int_equal(g_answer.fail, WEATHER_OK);
      snprintf(asks, sizeof(asks), "GET /v1/search?count=5&format=json"
               "&language=%s&name=Exampleton HTTP/1.1\r\n", langs[i][1]);
      assert_memory_equal(s->request[0], asks, strlen(asks));
    }

  assert_int_equal(setenv("LANG", "pl", 1), 0);
  s = serve();
  assert_int_equal(weather_fetch_forecast(&g_f, &g_place, FIX_NOW), 0);
  run((int)n + 1, 3000);
  fake_server_end(s);
  assert_int_equal(g_answer.fail, WEATHER_OK);
  assert_null(strstr(s->request[0], "lang"));
}

/****************************************************************************
 * Name: test_fetch_destroyed
 *
 * Description:
 *   The program stopped with a fetch under way, or its file's job queued:
 *   no answer, nothing lost (seen by the address sanitizer).
 ****************************************************************************/

static void test_fetch_destroyed(void **state)
{
  FAR struct fake_server_s *s = serve();
  int i;

  __atomic_store_n(&g_fsync_ms, 100, __ATOMIC_SEQ_CST);
  assert_int_equal(weather_fetch_forecast(&g_f, &g_place, FIX_NOW), 0);
  for (i = 0; i < 100 && g_f.save == NULL; i++)
    {
      run(1, 10);
    }

  assert_non_null(g_f.save);
  fake_server_end(s);
  assert_int_equal(g_answers, 0);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_fetch_forecast, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_bad, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_unreached, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_allowed, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_cancel, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_not_kept, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_search, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_language, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_destroyed, setup, teardown)
  };

  return cmocka_run_group_tests_name("weather_fetch", tests, NULL, NULL);
}
