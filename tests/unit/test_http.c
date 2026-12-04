/****************************************************************************
 * pnut-os/tests/unit/test_http.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* libpnut's HTTP client (pnut/http.h) against servers of the test's own,
 * threads listening on 127.0.0.1: nothing leaves the computer.  Local
 * addresses are allowed for them; the tests of the public ones refused
 * reach the server through PUBLIC_ADDR, an address connect() changes
 * (__wrap_connect(), below).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <poll.h>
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

#include <cmocka.h>

#include <pnut/http.h>

#include "fake_server.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define AGENT        "pnut-radio/0.1"
#define FAKE_REPLY_MAX    20480

/* A public address no one has (TEST-NET-3, documentation's): the tests'
 * connect() takes it to their server on 127.0.0.1
 */

#define PUBLIC_ADDR  0xcb007107   /* 203.0.113.7 */
#define PUBLIC_HOST  "203.0.113.7"

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct canceller_s
{
  FAR struct pnut_http_s *http;
  int ms;
};

/* An address and whether pnut_http_public() takes it for public */

struct addr_case_s
{
  FAR const char *addr;
  bool public;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct pnut_http_s g_http;

/* Each range's first and last address, and those just outside it */

static const struct addr_case_s g_addrs[] =
{
  {"0.0.0.0", false},
  {"0.255.255.255", false},
  {"1.0.0.0", true},
  {"8.8.8.8", true},
  {"9.255.255.255", true},
  {"10.0.0.0", false},
  {"10.255.255.255", false},
  {"11.0.0.0", true},
  {"100.63.255.255", true},
  {"100.64.0.0", false},
  {"100.127.255.255", false},
  {"100.128.0.0", true},
  {"126.255.255.255", true},
  {"127.0.0.0", false},
  {"127.0.0.1", false},
  {"127.255.255.255", false},
  {"128.0.0.0", true},
  {"169.253.255.255", true},
  {"169.254.0.0", false},
  {"169.254.255.255", false},
  {"169.255.0.0", true},
  {"172.15.255.255", true},
  {"172.16.0.0", false},
  {"172.31.255.255", false},
  {"172.32.0.0", true},
  {"191.255.255.255", true},
  {"192.0.0.0", false},
  {"192.0.0.255", false},
  {"192.0.1.0", true},
  {"192.0.2.1", true},
  {"192.167.255.255", true},
  {"192.168.0.0", false},
  {"192.168.1.1", false},
  {"192.168.255.255", false},
  {"192.169.0.0", true},
  {"198.17.255.255", true},
  {"198.18.0.0", false},
  {"198.19.255.255", false},
  {"198.20.0.0", true},
  {PUBLIC_HOST, true},
  {"223.255.255.255", true},
  {"224.0.0.0", false},
  {"239.255.255.255", false},
  {"240.0.0.0", false},
  {"255.255.255.254", false},
  {"255.255.255.255", false},
  {"::", false},
  {"::1", false},
  {"::2", false},
  {"::7f00:1", false},
  {"::808:808", false},
  {"::ffff:ffff", false},
  {"0:0:0:0:0:1::", true},
  {"::1:0:0:0", true},
  {"::ffff:0.0.0.0", false},
  {"::ffff:127.0.0.1", false},
  {"::ffff:10.1.2.3", false},
  {"::ffff:192.168.1.1", false},
  {"::ffff:255.255.255.255", false},
  {"::ffff:8.8.8.8", true},
  {"::fffe:7f00:1", true},
  {"::1:ffff:7f00:1", true},
  {"64:ff9b::7f00:1", false},
  {"64:ff9b::a00:1", false},
  {"64:ff9b::c0a8:101", false},
  {"64:ff9b::808:808", true},
  {"64:ff9b:0:0:0:1:7f00:1", true},
  {"64:ff9b:1::7f00:1", true},
  {"64:ff9a:ffff:ffff:ffff:ffff:7f00:1", true},
  {"2001:4860:4860::8888", true},
  {"2a00:1450:4001::1", true},
  {"fbff:ffff:ffff:ffff:ffff:ffff:ffff:ffff", true},
  {"fc00::", false},
  {"fd12:3456::1", false},
  {"fdff:ffff:ffff:ffff:ffff:ffff:ffff:ffff", false},
  {"fe00::", true},
  {"fe7f:ffff:ffff:ffff:ffff:ffff:ffff:ffff", true},
  {"fe80::", false},
  {"fe80::1", false},
  {"febf:ffff:ffff:ffff:ffff:ffff:ffff:ffff", false},
  {"fec0::", false},
  {"feff:ffff:ffff:ffff:ffff:ffff:ffff:ffff", false},
  {"ff00::", false},
  {"ff02::1", false},
  {"ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff", false},
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

int __real_connect(int fd, FAR const struct sockaddr *addr, socklen_t len);
int __wrap_connect(int fd, FAR const struct sockaddr *addr, socklen_t len);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int64_t now_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void sleep_ms(int ms)
{
  struct timespec ts;

  ts.tv_sec = ms / 1000;
  ts.tv_nsec = (ms % 1000) * 1000000L;
  nanosleep(&ts, NULL);
}

static void url(FAR char *buf, size_t size, FAR const char *path)
{
  snprintf(buf, size, "http://127.0.0.1:%u%s", fake_server()->port,
           path);
}

/* The whole body, into buf; the last read's result */

static ssize_t read_all(FAR struct pnut_http_s *http, FAR char *buf,
                        size_t size, size_t piece, FAR size_t *got)
{
  ssize_t n;

  *got = 0;
  for (; ; )
    {
      n = pnut_http_read(http, buf + *got,
                         size - *got < piece ? size - *got : piece);
      if (n <= 0)
        {
          buf[*got] = '\0';
          return n;
        }

      *got += n;
      assert_true(*got < size);
    }
}

/* Whether a connection waits for the server to accept it */

static bool pending(FAR struct fake_server_s *s)
{
  struct pollfd pfd;

  pfd.fd = s->fd;
  pfd.events = POLLIN;
  pfd.revents = 0;
  return poll(&pfd, 1, 100) == 1;
}

/* The client afresh, local addresses allowed: the server's are */

static void client(int connect_ms, int read_ms)
{
  pnut_http_deinit(&g_http);
  assert_int_equal(pnut_http_init(&g_http, AGENT, connect_ms, read_ms), 0);
  g_http.local = true;
}

static int setup(void **state)
{
  assert_int_equal(pnut_http_init(&g_http, AGENT, 2000, 2000), 0);
  g_http.local = true;
  return 0;
}

static int teardown(void **state)
{
  pnut_http_deinit(&g_http);
  return 0;
}

static void test_http_length(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(1);
  char where[128];
  char body[64];
  size_t got;

  fake_server_reply(s, 0,
                    "HTTP/1.1 200 OK\r\n"
                    "content-type: application/json\r\n"
                    "Content-Length: 11\r\n"
                    "X-Other:  ignored  \r\n"
                    "\r\n"
                    "hello worldNOT THE BODY");
  fake_server_go(s);

  url(where, sizeof(where), "/json/stations?a=1&b=two#part");
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  assert_int_equal(g_http.status, 200);
  assert_false(g_http.icy);
  assert_false(g_http.chunked);
  assert_int_equal(g_http.length, 11);
  assert_string_equal(g_http.type, "application/json");
  assert_int_equal(g_http.redirects, 0);
  assert_string_equal(g_http.url, where);

  assert_int_equal(read_all(&g_http, body, sizeof(body), 4, &got), 0);
  assert_string_equal(body, "hello world");
  assert_int_equal(pnut_http_read(&g_http, body, sizeof(body)), 0);
  fake_server_end(s);

  /* The request: the path without its fragment, the host and port, the
   * agent, nothing else of the device's
   */

  snprintf(where, sizeof(where), "Host: 127.0.0.1:%u\r\n", s->port);
  assert_memory_equal(s->request[0],
                      "GET /json/stations?a=1&b=two HTTP/1.1\r\n", 39);
  assert_non_null(strstr(s->request[0], where));
  assert_non_null(strstr(s->request[0],
                         "\r\nUser-Agent: pnut-radio/0.1\r\n"));
  assert_non_null(strstr(s->request[0], "\r\nConnection: close\r\n"));
  assert_null(strstr(s->request[0], "Icy-MetaData"));
  assert_non_null(strstr(s->request[0], "\r\n\r\n"));
}

/* Chunked, in pieces of 3 bytes: sizes, an extension, a chunk longer than
 * the read-ahead, a trailer
 */

static void test_http_chunked(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(1);
  char where[128];
  char big[3001];
  char want[3100];
  char body[3200];
  size_t got;

  memset(big, 'x', 3000);
  big[3000] = '\0';
  fake_server_reply(s, 0,
                    "HTTP/1.1 200 OK\r\n"
                    "Transfer-Encoding: chunked\r\n"
                    "Content-Length: 99\r\n"
                    "\r\n"
                    "5\r\nhello\r\n"
                    "7;name=value\r\n, world\r\n"
                    "BB8\r\n%s\r\n"
                    "0\r\n"
                    "X-Trailer: 1\r\n"
                    "\r\n", big);
  s->piece = 3;
  fake_server_go(s);

  url(where, sizeof(where), "/c");
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  assert_true(g_http.chunked);
  assert_int_equal(read_all(&g_http, body, sizeof(body), 100, &got), 0);
  snprintf(want, sizeof(want), "hello, world%s", big);
  assert_int_equal(got, 12 + 3000);
  assert_string_equal(body, want);
  fake_server_end(s);
}

/* A chunk's size not hexadecimal, and a body cut short */

static void test_http_chunked_bad(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(2);
  char where[128];
  char body[64];
  size_t got;

  fake_server_reply(s, 0,
                    "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                    "3\r\nabc\r\nzz\r\n");
  fake_server_reply(s, 1,
                    "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                    "10\r\nabc");
  fake_server_go(s);

  url(where, sizeof(where), "/");
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  assert_int_equal(read_all(&g_http, body, sizeof(body), 64, &got),
                   -EPROTO);
  assert_string_equal(body, "abc");

  assert_int_equal(pnut_http_get(&g_http, where), 0);
  assert_int_equal(read_all(&g_http, body, sizeof(body), 64, &got), -EIO);
  assert_string_equal(body, "abc");
  fake_server_end(s);
}

/* A body shorter than its length */

static void test_http_length_short(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(1);
  char where[128];
  char body[64];
  size_t got;

  fake_server_reply(s, 0,
                    "HTTP/1.0 200 OK\r\nContent-Length: 40\r\n\r\n"
                    "only ten..");
  fake_server_go(s);

  url(where, sizeof(where), "/");
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  assert_int_equal(read_all(&g_http, body, sizeof(body), 64, &got), -EIO);
  assert_string_equal(body, "only ten..");
  fake_server_end(s);
}

/* 302 to a path, 301 to a URL, then 200, read until the server closes */

static void test_http_redirects(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(3);
  char where[128];
  char body[64];
  size_t got;

  fake_server_reply(s, 0,
                    "HTTP/1.1 302 Found\r\nLocation: /next?x=1\r\n"
                    "Content-Length: 5\r\n\r\nmoved");
  fake_server_reply(s, 1,
                    "HTTP/1.0 301 Moved Permanently\r\n"
                    "Location: http://127.0.0.1:%u/last\r\n"
                    "icy-name: not this one\r\n\r\n", s->port);
  fake_server_reply(s, 2,
                    "HTTP/1.0 200 OK\r\nContent-Type: audio/mpeg\r\n\r\n"
                    "the stream");
  fake_server_go(s);

  url(where, sizeof(where), "/first");
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  assert_int_equal(g_http.status, 200);
  assert_int_equal(g_http.redirects, 2);
  assert_int_equal(g_http.length, -1);
  assert_string_equal(g_http.name, "");
  assert_string_equal(g_http.type, "audio/mpeg");
  url(where, sizeof(where), "/last");
  assert_string_equal(g_http.url, where);

  assert_int_equal(read_all(&g_http, body, sizeof(body), 64, &got), 0);
  assert_string_equal(body, "the stream");
  fake_server_end(s);

  assert_memory_equal(s->request[0], "GET /first ", 11);
  assert_memory_equal(s->request[1], "GET /next?x=1 ", 14);
  assert_memory_equal(s->request[2], "GET /last ", 10);
}

/* A Location relative to the path's directory */

static void test_http_redirect_relative(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(2);
  char where[128];

  fake_server_reply(s, 0,
                    "HTTP/1.1 307 Temporary\r\nLocation: b.mp3\r\n\r\n");
  fake_server_reply(s, 1,
                    "HTTP/1.1 204 No Content\r\n\r\n");
  fake_server_go(s);

  url(where, sizeof(where), "/dir/a.mp3?q=1");
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  assert_int_equal(g_http.status, 204);
  assert_int_equal(pnut_http_read(&g_http, where, sizeof(where)), 0);
  fake_server_end(s);
  assert_memory_equal(s->request[1], "GET /dir/b.mp3 ", 15);
}

/* A fourth redirect is one too many */

static void test_http_redirect_loop(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(4);
  char where[128];
  int i;

  for (i = 0; i < 4; i++)
    {
      fake_server_reply(s, i,
                        "HTTP/1.1 302 Found\r\nLocation: /again%d\r\n\r\n",
                        i);
    }

  fake_server_go(s);
  url(where, sizeof(where), "/");
  assert_int_equal(pnut_http_get(&g_http, where), -ELOOP);
  fake_server_end(s);
  assert_memory_equal(s->request[3], "GET /again2 ", 12);
}

/* A redirect to https:// is refused, as https:// is */

static void test_http_redirect_https(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(1);
  char where[128];

  fake_server_reply(s, 0,
                    "HTTP/1.1 302 Found\r\n"
                    "Location: https://radio.invalid/stream\r\n\r\n");
  fake_server_go(s);
  url(where, sizeof(where), "/");
  assert_int_equal(pnut_http_get(&g_http, where), -EPROTONOSUPPORT);
  fake_server_end(s);
}

/* 404 is a response: its status and its body */

static void test_http_404(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(1);
  char where[128];
  char body[64];
  size_t got;

  fake_server_reply(s, 0,
                    "HTTP/1.1 404 Not Found\r\n"
                    "Content-Length: 9\r\n\r\nnot found");
  fake_server_go(s);

  url(where, sizeof(where), "/gone");
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  assert_int_equal(g_http.status, 404);
  assert_int_equal(read_all(&g_http, body, sizeof(body), 64, &got), 0);
  assert_string_equal(body, "not found");
  fake_server_end(s);
}

/* SHOUTcast's ICY: its name and bitrate, the stream until it closes */

static void test_http_icy(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(1);
  char where[128];
  char body[FAKE_REPLY_MAX];
  size_t got;
  size_t head;
  int i;

  fake_server_reply(s, 0,
                    "ICY 200 OK\r\n"
                    "icy-notice1:<BR>a notice<BR>\r\n"
                    "icy-name:Made-Up FM \xc5\xbc\r\n"
                    "icy-br:128\r\n"
                    "content-type:audio/mpeg\r\n"
                    "\r\n");
  head = s->len[0];
  for (i = 0; i < 4000; i++)
    {
      s->reply[0][head + i] = (char)(0x80 | (i & 0x7f));
    }

  s->len[0] = head + 4000;
  fake_server_go(s);

  url(where, sizeof(where), "/stream");
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  assert_true(g_http.icy);
  assert_int_equal(g_http.status, 200);
  assert_int_equal(g_http.bitrate, 128);
  assert_string_equal(g_http.name, "Made-Up FM \xc5\xbc");
  assert_string_equal(g_http.type, "audio/mpeg");
  assert_int_equal(read_all(&g_http, body, sizeof(body), 1460, &got), 0);
  assert_int_equal(got, 4000);
  assert_memory_equal(body, s->reply[0] + head, 4000);
  fake_server_end(s);
}

/* What is not HTTP: a status line of something else, headers longer than
 * 16 KB; and a redirect's Location longer than a URL
 */

static void test_http_not_http(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(3);
  char where[128];
  int i;

  fake_server_reply(s, 0,
                    "SSH-2.0-OpenSSH_9.9\r\n\r\n");
  fake_server_reply(s, 1,
                    "HTTP/1.1 200 OK\r\nX-Long: ");
  for (i = 0; i < 17000; i++)
    {
      s->reply[1][s->len[1]++] = 'a';
    }

  memcpy(s->reply[1] + s->len[1], "\r\n\r\n", 4);
  s->len[1] += 4;

  fake_server_reply(s, 2,
                    "HTTP/1.1 302 Found\r\nLocation: /");
  for (i = 0; i < PNUT_HTTP_URL_MAX; i++)
    {
      s->reply[2][s->len[2]++] = 'p';
    }

  memcpy(s->reply[2] + s->len[2], "\r\n\r\n", 4);
  s->len[2] += 4;
  fake_server_go(s);

  url(where, sizeof(where), "/");
  assert_int_equal(pnut_http_get(&g_http, where), -EPROTO);
  assert_int_equal(pnut_http_get(&g_http, where), -EPROTO);
  assert_int_equal(pnut_http_get(&g_http, where), -ENAMETOOLONG);
  fake_server_end(s);
}

static void test_http_urls(void **state)
{
  struct pnut_http_url_s parts;
  char longer[PNUT_HTTP_URL_MAX + 8];

  assert_int_equal(pnut_http_get(&g_http, "https://127.0.0.1:1/"),
                   -EPROTONOSUPPORT);
  assert_int_equal(pnut_http_parse_url("HTTPS://x/", &parts),
                   -EPROTONOSUPPORT);
  assert_int_equal(pnut_http_parse_url("ftp://x/", &parts), -EINVAL);
  assert_int_equal(pnut_http_parse_url("http://", &parts), -EINVAL);
  assert_int_equal(pnut_http_parse_url("http:///a", &parts), -EINVAL);
  assert_int_equal(pnut_http_parse_url("http://x:0/", &parts), -EINVAL);
  assert_int_equal(pnut_http_parse_url("http://x:65536/", &parts),
                   -EINVAL);
  assert_int_equal(pnut_http_parse_url("http://x:/", &parts), -EINVAL);
  assert_int_equal(pnut_http_parse_url("http://user@x/", &parts), -EINVAL);
  assert_int_equal(pnut_http_parse_url("http://a b/", &parts), -EINVAL);
  assert_int_equal(pnut_http_parse_url("http://x:80x/", &parts), -EINVAL);

  assert_int_equal(pnut_http_parse_url("http://Radio.Example", &parts), 0);
  assert_string_equal(parts.host, "Radio.Example");
  assert_int_equal(parts.port, 80);
  assert_string_equal(parts.path, "");

  assert_int_equal(pnut_http_parse_url("HTTP://10.1.2.3:8000/live?x#y",
                                       &parts), 0);
  assert_string_equal(parts.host, "10.1.2.3");
  assert_int_equal(parts.port, 8000);
  assert_string_equal(parts.path, "/live?x#y");

  assert_int_equal(pnut_http_parse_url("http://[2001:db8::1]:8080?q",
                                       &parts), 0);
  assert_string_equal(parts.host, "2001:db8::1");
  assert_int_equal(parts.port, 8080);
  assert_string_equal(parts.path, "?q");

  memset(longer, 'a', sizeof(longer) - 1);
  longer[sizeof(longer) - 1] = '\0';
  memcpy(longer, "http://", 7);
  assert_int_equal(pnut_http_parse_url(longer, &parts), -ENAMETOOLONG);
  assert_int_equal(pnut_http_get(&g_http, longer), -ENAMETOOLONG);
  longer[7 + PNUT_HTTP_HOST_MAX] = '\0';
  assert_int_equal(pnut_http_parse_url(longer, &parts), -ENAMETOOLONG);
}

/* Nobody listening */

static void test_http_refused(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(0);
  char where[128];

  url(where, sizeof(where), "/");
  close(s->fd);
  close(s->stop[0]);
  close(s->stop[1]);
  assert_int_equal(pnut_http_get(&g_http, where), -ECONNREFUSED);
}

/* No answer, and a body that stops coming: each wait's time */

static void test_http_timeout(void **state)
{
  FAR struct fake_server_s *s;
  char where[128];
  char body[64];
  int64_t t;

  client(2000, 200);

  s = fake_server_new(1);
  s->silent[0] = true;
  fake_server_go(s);
  url(where, sizeof(where), "/");
  t = now_ms();
  assert_int_equal(pnut_http_get(&g_http, where), -ETIMEDOUT);
  t = now_ms() - t;
  assert_true(t >= 150 && t < 2000);
  fake_server_end(s);

  s = fake_server_new(1);
  fake_server_reply(s, 0,
                    "HTTP/1.0 200 OK\r\n\r\nsome");
  s->stall[0] = true;
  fake_server_go(s);
  url(where, sizeof(where), "/");
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  assert_int_equal(pnut_http_read(&g_http, body, sizeof(body)), 4);
  t = now_ms();
  assert_int_equal(pnut_http_read(&g_http, body, sizeof(body)),
                   -ETIMEDOUT);
  t = now_ms() - t;
  assert_true(t >= 150 && t < 2000);
  fake_server_end(s);
}

static FAR void *canceller(FAR void *arg)
{
  FAR struct canceller_s *c = arg;

  sleep_ms(c->ms);
  pnut_http_cancel(c->http);
  return NULL;
}

/* Cancelled from another thread: a reader waiting for the body, and a
 * caller waiting for the headers, return at once, and every call after
 */

static void test_http_cancel(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(1);
  struct canceller_s c;
  pthread_t thread;
  char where[128];
  char body[64];
  int64_t t;

  client(10000, 10000);

  fake_server_reply(s, 0,
                    "HTTP/1.0 200 OK\r\n\r\nfirst");
  s->stall[0] = true;
  fake_server_go(s);

  url(where, sizeof(where), "/");
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  assert_int_equal(pnut_http_read(&g_http, body, sizeof(body)), 5);

  c.http = &g_http;
  c.ms = 100;
  assert_int_equal(pthread_create(&thread, NULL, canceller, &c), 0);
  t = now_ms();
  assert_int_equal(pnut_http_read(&g_http, body, sizeof(body)), -ECANCELED);
  t = now_ms() - t;
  assert_true(t >= 50 && t < 2000);
  pthread_join(thread, NULL);

  assert_int_equal(pnut_http_read(&g_http, body, sizeof(body)),
                   -ECANCELED);
  assert_int_equal(pnut_http_get(&g_http, where), -ECANCELED);
  fake_server_end(s);
}

static void test_http_cancel_headers(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(1);
  struct canceller_s c;
  pthread_t thread;
  char where[128];
  int64_t t;

  client(10000, 10000);
  s->silent[0] = true;
  fake_server_go(s);

  c.http = &g_http;
  c.ms = 100;
  assert_int_equal(pthread_create(&thread, NULL, canceller, &c), 0);
  url(where, sizeof(where), "/");
  t = now_ms();
  assert_int_equal(pnut_http_get(&g_http, where), -ECANCELED);
  t = now_ms() - t;
  assert_true(t >= 50 && t < 2000);
  pthread_join(thread, NULL);
  fake_server_end(s);
}

/* Local addresses refused by default, before a socket is made: the server
 * sees no connection, until they are allowed
 */

static void test_http_local(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(2);
  static const char *const hosts[] =
  {
    "127.0.0.1", "0.0.0.0", "[::ffff:127.0.0.1]", "[::1]", "[::]"
  };

  char where[128];
  char body[64];
  size_t got;
  size_t i;

  pnut_http_deinit(&g_http);
  assert_int_equal(pnut_http_init(&g_http, AGENT, 2000, 300), 0);
  assert_false(g_http.local);

  fake_server_reply(s, 1,
                    "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok");

  for (i = 0; i < sizeof(hosts) / sizeof(hosts[0]); i++)
    {
      snprintf(where, sizeof(where), "http://%s:%u/", hosts[i], s->port);
      assert_int_equal(pnut_http_get(&g_http, where), -EACCES);
      assert_int_equal(g_http.status, 0);
    }

  assert_false(pending(s));

  /* Allowed, the connection comes: it waits, the server not started */

  g_http.local = true;
  url(where, sizeof(where), "/");
  assert_int_equal(pnut_http_get(&g_http, where), -ETIMEDOUT);
  assert_true(pending(s));

  fake_server_go(s);
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  assert_int_equal(g_http.status, 200);
  assert_int_equal(read_all(&g_http, body, sizeof(body), 64, &got), 0);
  assert_string_equal(body, "ok");
  fake_server_end(s);
}

/* A station at a public address whose redirect names a local address: the
 * phone's own, refused with no second connection; or the owner's router,
 * refused after a redirect to the station's own path is followed (had the
 * router's address been tried, connect() would give -ENETUNREACH)
 */

static void test_http_redirect_local(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(1);
  char where[128];

  pnut_http_deinit(&g_http);
  assert_int_equal(pnut_http_init(&g_http, AGENT, 2000, 2000), 0);

  fake_server_reply(s, 0,
                    "HTTP/1.1 302 Found\r\n"
                    "Location: http://127.0.0.1:%u/admin\r\n\r\n",
                    s->port);
  fake_server_go(s);
  snprintf(where, sizeof(where), "http://" PUBLIC_HOST ":%u/stream",
           s->port);
  assert_int_equal(pnut_http_get(&g_http, where), -EACCES);
  assert_false(pending(s));
  fake_server_end(s);
  assert_memory_equal(s->request[0], "GET /stream ", 12);

  s = fake_server_new(2);
  fake_server_reply(s, 0,
                    "HTTP/1.1 302 Found\r\nLocation: /next\r\n\r\n");
  fake_server_reply(s, 1,
                    "HTTP/1.1 307 Temporary\r\n"
                    "Location: http://192.168.1.1/\r\n\r\n");
  fake_server_go(s);
  snprintf(where, sizeof(where), "http://" PUBLIC_HOST ":%u/stream",
           s->port);
  assert_int_equal(pnut_http_get(&g_http, where), -EACCES);
  fake_server_end(s);
  assert_memory_equal(s->request[0], "GET /stream ", 12);
  assert_memory_equal(s->request[1], "GET /next ", 10);
  snprintf(where, sizeof(where), "Host: " PUBLIC_HOST ":%u\r\n", s->port);
  assert_non_null(strstr(s->request[1], where));
}

/* Which addresses are public: each range's edges; another family, and an
 * address cut short, are not
 */

static void test_http_public(void **state)
{
  struct sockaddr_in6 in6;
  struct sockaddr_in in;
  struct sockaddr other;
  bool got;
  size_t i;

  for (i = 0; i < sizeof(g_addrs) / sizeof(g_addrs[0]); i++)
    {
      if (strchr(g_addrs[i].addr, ':') == NULL)
        {
          memset(&in, 0, sizeof(in));
          in.sin_family = AF_INET;
          assert_int_equal(inet_pton(AF_INET, g_addrs[i].addr,
                                     &in.sin_addr), 1);
          got = pnut_http_public((FAR struct sockaddr *)&in, sizeof(in));
        }
      else
        {
          memset(&in6, 0, sizeof(in6));
          in6.sin6_family = AF_INET6;
          assert_int_equal(inet_pton(AF_INET6, g_addrs[i].addr,
                                     &in6.sin6_addr), 1);
          got = pnut_http_public((FAR struct sockaddr *)&in6, sizeof(in6));
        }

      if (got != g_addrs[i].public)
        {
          fail_msg("%s: %s", g_addrs[i].addr,
                   got ? "public" : "not public");
        }
    }

  memset(&in, 0, sizeof(in));
  in.sin_family = AF_INET;
  in.sin_addr.s_addr = htonl(0x08080808);
  assert_true(pnut_http_public((FAR struct sockaddr *)&in, sizeof(in)));
  assert_false(pnut_http_public((FAR struct sockaddr *)&in,
                                sizeof(in) - 1));

  memset(&other, 0, sizeof(other));
  other.sa_family = AF_UNIX;
  assert_false(pnut_http_public(&other, sizeof(other)));
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* connect(), wrapped (-Wl,--wrap=connect, the Makefile's): PUBLIC_ADDR
 * reaches the tests' server on 127.0.0.1, so that a server seems to be
 * on the Internet; the loopback's addresses connect as they are, and any
 * other is unreachable: nothing leaves the computer
 */

int __wrap_connect(int fd, FAR const struct sockaddr *addr, socklen_t len)
{
  struct sockaddr_in6 in6;
  struct sockaddr_in in;

  if (addr->sa_family == AF_INET && len >= sizeof(in))
    {
      memcpy(&in, addr, sizeof(in));
      if (ntohl(in.sin_addr.s_addr) == PUBLIC_ADDR)
        {
          in.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
          return __real_connect(fd, (FAR struct sockaddr *)&in,
                                sizeof(in));
        }

      if ((ntohl(in.sin_addr.s_addr) >> 24) == 127)
        {
          return __real_connect(fd, addr, len);
        }
    }
  else if (addr->sa_family == AF_INET6 && len >= sizeof(in6))
    {
      memcpy(&in6, addr, sizeof(in6));
      if (IN6_IS_ADDR_LOOPBACK(&in6.sin6_addr))
        {
          return __real_connect(fd, addr, len);
        }
    }

  errno = ENETUNREACH;
  return -1;
}

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_http_length, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_chunked, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_chunked_bad, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_http_length_short, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_http_redirects, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_redirect_relative, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_http_redirect_loop, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_http_redirect_https, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_http_404, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_icy, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_not_http, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_urls, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_refused, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_timeout, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_cancel, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_cancel_headers, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_http_local, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_redirect_local, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_http_public, setup, teardown),
  };

  return cmocka_run_group_tests_name("http", tests, NULL, NULL);
}
