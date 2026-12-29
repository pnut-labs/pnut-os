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
 * (__wrap_connect(), below).  A name with several addresses is
 * LOOKUP_HOST, whose lookup is the test's (__wrap_getaddrinfo()).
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
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <netdb.h>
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

/* A name the test's getaddrinfo() answers with a list of its own, never
 * looked up (.test is reserved, RFC 2606), and that list's length at most
 */

#define LOOKUP_HOST  "several.test"
#define LOOKUP_MAX   4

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

/* An address LOOKUP_HOST's lookup gives, as inet_ntop() writes it, and
 * the error connect() gives it; 0: connect() as it is for any address
 */

struct lookup_s
{
  FAR const char *addr;
  int err;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct pnut_http_s g_http;

/* LOOKUP_HOST's addresses, set for one pnut_http_get() (lookup_get());
 * the list getaddrinfo() gives of them; the addresses connect() was
 * given meanwhile, in turn, a space between
 */

static FAR const struct lookup_s *g_lookup;
static size_t g_nlookup;
static struct addrinfo g_lookup_ai[LOOKUP_MAX];
static struct sockaddr_storage g_lookup_sa[LOOKUP_MAX];
static char g_tried[LOOKUP_MAX * (INET6_ADDRSTRLEN + 1)];

/* A port of 127.0.0.1's connect() takes to the server's, so that the one
 * server answers at two ports; 0: none
 */

static uint16_t g_other_port;

/* LOOKUP_HOST's lookups, all told; how long each takes, in ms */

static int g_lookups;
static int g_lookup_ms;

/* connect()'s calls, all told */

static int g_connects;

/* Each range's first and last address, and those just outside it; the
 * IPv6 forms that carry an IPv4 address with a public one and a local
 * one, so that wrong bytes or a wrong prefix show
 */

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
  {"0:0:0:0:0:1::", false},
  {"::1:0:0:0", false},
  {"::ffff:0.0.0.0", false},
  {"::ffff:127.0.0.1", false},
  {"::ffff:10.1.2.3", false},
  {"::ffff:192.168.1.1", false},
  {"::ffff:255.255.255.255", false},
  {"::ffff:8.8.8.8", true},
  {"::fffe:7f00:1", false},
  {"::fffe:808:808", false},
  {"::1:ffff:7f00:1", false},
  {"::1:ffff:808:808", false},
  {"::ffff:0:0:0", false},
  {"::ffff:0:a00:1", false},
  {"::ffff:0:7f00:1", false},
  {"::ffff:0:808:808", true},
  {"::ffff:0:ffff:ffff", false},
  {"::fffe:0:808:808", false},
  {"::1:ffff:0:808:808", false},
  {"::ffff:1:808:808", false},
  {"64:ff9b::7f00:1", false},
  {"64:ff9b::a00:1", false},
  {"64:ff9b::c0a8:101", false},
  {"64:ff9b::808:808", true},
  {"64:ff9b:0:0:0:1:7f00:1", false},
  {"64:ff9b:0:0:0:1:808:808", false},
  {"64:ff9b:1::7f00:1", false},
  {"64:ff9b:1::808:808", false},
  {"64:ff9b:1:ffff:ffff:ffff:ffff:ffff", false},
  {"64:ff9b:2::808:808", false},
  {"64:ff9a:ffff:ffff:ffff:ffff:7f00:1", false},
  {"64:ff9a:ffff:ffff:ffff:ffff:808:808", false},
  {"64:ff9c::808:808", false},
  {"1fff:ffff:ffff:ffff:ffff:ffff:ffff:ffff", false},
  {"2000::", true},
  {"2000:ffff:ffff:ffff:ffff:ffff:ffff:ffff", true},
  {"2001:0::", false},
  {"2001:0:ffff::", false},
  {"2001:0:ffff:ffff:ffff:ffff:ffff:ffff", false},
  {"2001:1::", true},
  {"2001:b8::", true},
  {"2001:a00:1::", true},
  {"2001:cb8::", true},
  {"2001:d00::", true},
  {"2001:db7:ffff:ffff:ffff:ffff:ffff:ffff", true},
  {"2001:db8::", false},
  {"2001:db8:ffff:ffff:ffff:ffff:ffff:ffff", false},
  {"2001:db9::", true},
  {"2001:4860:4860::8888", true},
  {"2001:ffff:ffff:ffff:ffff:ffff:ffff:ffff", true},
  {"2002::", false},
  {"2002:0a00:0001::", false},
  {"2002:a00:1::808:808", false},
  {"2002:7f00:1::", false},
  {"2002:c0a8:101::", false},
  {"2002:0808:0808::", true},
  {"2002:808:808::7f00:1", true},
  {"2002:ffff:ffff:ffff:ffff:ffff:ffff:ffff", false},
  {"2003::", true},
  {"2003:a00:1::", true},
  {"2102:a00:1::", true},
  {"2a00:1450:4001::1", true},
  {"3001::", true},
  {"3001:db8::", true},
  {"3002:a00:1::", true},
  {"3fff:ffff:ffff:ffff:ffff:ffff:ffff:ffff", true},
  {"4000::", false},
  {"fbff:ffff:ffff:ffff:ffff:ffff:ffff:ffff", false},
  {"fc00::", false},
  {"fd12:3456::1", false},
  {"fdff:ffff:ffff:ffff:ffff:ffff:ffff:ffff", false},
  {"fe00::", false},
  {"fe7f:ffff:ffff:ffff:ffff:ffff:ffff:ffff", false},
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
int __real_getaddrinfo(FAR const char *host, FAR const char *service,
                       FAR const struct addrinfo *hints,
                       FAR struct addrinfo **res);
int __wrap_getaddrinfo(FAR const char *host, FAR const char *service,
                       FAR const struct addrinfo *hints,
                       FAR struct addrinfo **res);
void __real_freeaddrinfo(FAR struct addrinfo *res);
void __wrap_freeaddrinfo(FAR struct addrinfo *res);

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

/* An address's text, as inet_ntop() writes it; "?" for another family */

static void addr_text(FAR const struct sockaddr *addr, socklen_t len,
                      FAR char *buf, size_t size)
{
  struct sockaddr_in6 in6;
  struct sockaddr_in in;

  snprintf(buf, size, "?");
  if (addr->sa_family == AF_INET && len >= sizeof(in))
    {
      memcpy(&in, addr, sizeof(in));
      inet_ntop(AF_INET, &in.sin_addr, buf, size);
    }
  else if (addr->sa_family == AF_INET6 && len >= sizeof(in6))
    {
      memcpy(&in6, addr, sizeof(in6));
      inet_ntop(AF_INET6, &in6.sin6_addr, buf, size);
    }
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

/* After a test, even one that failed: LOOKUP_HOST's list is let go */

static int teardown(void **state)
{
  g_lookup = NULL;
  g_nlookup = 0;
  g_lookup_ms = 0;
  g_other_port = 0;
  pnut_http_deinit(&g_http);
  return 0;
}

/* pnut_http_get() of LOOKUP_HOST at port, its lookup giving the n
 * addresses of list; the addresses connect() was given, in g_tried
 */

static int lookup_get(FAR const struct lookup_s *list, size_t n,
                      bool local, unsigned int port)
{
  char where[64];
  int ret;

  assert_true(n <= LOOKUP_MAX);
  client(2000, 2000);
  g_http.local = local;
  g_lookup = list;
  g_nlookup = n;
  g_tried[0] = '\0';
  snprintf(where, sizeof(where), "http://" LOOKUP_HOST ":%u/", port);
  ret = pnut_http_get(&g_http, where);
  g_lookup = NULL;
  g_nlookup = 0;
  return ret;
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

/* The trailer's lines, all together, are held to what the headers are:
 * that many bytes with the empty line are read, one more is not HTTP, and
 * so are lines that never end, for a client with no deadline; a read
 * after that error takes nothing more
 */

static void test_http_trailer_limit(void **state)
{
  static const char line[] = "X-Trailer: abc\r\n";
  static char trailer[PNUT_HTTP_HEADERS + 2];
  FAR struct fake_server_s *s = fake_server_new(3);
  size_t n = sizeof(line) - 1;
  char where[128];
  char body[64];
  uint16_t pos;
  uint16_t len;
  size_t got;
  size_t at;
  int i;

  /* 16 bytes a line, and as many in the last with the empty one */

  assert_int_equal(PNUT_HTTP_HEADERS % n, 0);
  for (at = 0; at < PNUT_HTTP_HEADERS - n; at += n)
    {
      memcpy(trailer + at, line, n);
    }

  strcpy(trailer + at, "X-Last: abcd\r\n\r\n");
  assert_int_equal(strlen(trailer), PNUT_HTTP_HEADERS);

  for (i = 0; i < 3; i++)
    {
      fake_server_reply(s, i,
                        "HTTP/1.1 200 OK\r\n"
                        "Transfer-Encoding: chunked\r\n\r\n"
                        "2\r\nok\r\n0\r\n%s", i == 1 ? "X" : "");
    }

  /* The second's is a byte longer, the third's 16 MB of lines: enough to
   * tell a reader that stops from one that does not
   */

  fake_server_body(s, 0, trailer, PNUT_HTTP_HEADERS, 1, 0);
  fake_server_body(s, 1, trailer, PNUT_HTTP_HEADERS, 1, 0);
  fake_server_body(s, 2, line, n, 1 << 20, 0);
  fake_server_go(s);

  url(where, sizeof(where), "/");
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  assert_int_equal(read_all(&g_http, body, sizeof(body), 64, &got), 0);
  assert_string_equal(body, "ok");

  for (i = 0; i < 2; i++)
    {
      assert_int_equal(pnut_http_get(&g_http, where), 0);
      assert_int_equal(read_all(&g_http, body, sizeof(body), 64, &got),
                       -EPROTO);
      assert_string_equal(body, "ok");

      /* Read again after it: refused, and not a byte more taken */

      pos = g_http.pos;
      len = g_http.len;
      assert_int_equal(g_http.left, 0);
      assert_int_equal(pnut_http_read(&g_http, body, sizeof(body)),
                       -EPROTO);
      assert_int_equal(g_http.pos, pos);
      assert_int_equal(g_http.len, len);
    }

  /* The client gone, the server stops writing */

  client(2000, 2000);
  fake_server_end(s);
  assert_true(s->sent[2] < 1 << 20);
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

/* A body cut short wherever its framing can tell: after a chunk's bytes,
 * after a whole chunk, in the last chunk's line, before the first byte of
 * a length.  With neither length nor chunks, it cannot: the end
 */

static void test_http_cut(void **state)
{
  static const char *const cut[] =
  {
    "Transfer-Encoding: chunked\r\n\r\n4\r\nhalf",
    "Transfer-Encoding: chunked\r\n\r\n4\r\nhalf\r\n",
    "Transfer-Encoding: chunked\r\n\r\n4\r\nhalf\r\n0",
    "Content-Length: 40\r\n\r\n",
    "\r\nhalf"
  };

  FAR struct fake_server_s *s = fake_server_new(5);
  char where[128];
  char body[64];
  size_t got;
  int i;

  for (i = 0; i < 5; i++)
    {
      fake_server_reply(s, i, "HTTP/1.1 200 OK\r\n%s", cut[i]);
    }

  fake_server_go(s);
  url(where, sizeof(where), "/");
  for (i = 0; i < 5; i++)
    {
      assert_int_equal(pnut_http_get(&g_http, where), 0);
      assert_int_equal(read_all(&g_http, body, sizeof(body), 64, &got),
                       i < 4 ? -EIO : 0);
      assert_string_equal(body, i == 3 ? "" : "half");
    }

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

/* A URL of len bytes, without its NUL, to the tests' server: its path
 * filled with c
 */

static void long_url(FAR char *buf, size_t len, char c)
{
  size_t n;

  url(buf, len + 1, "/");
  n = strlen(buf);
  memset(buf + n, c, len - n);
  buf[len] = '\0';
}

/* The limit, 768 bytes with the NUL (RFC 0023): a URL of 767 is asked
 * whole, of 768 or 769 refused before anything is sent; and one of 767
 * whose path, escaped, passes the request's 1 KB, refused once connected,
 * nothing sent
 */

static void test_http_url_limit(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(2);
  char where[PNUT_HTTP_URL_MAX + 2];
  char want[PNUT_HTTP_URL_MAX + 16];

  assert_int_equal(PNUT_HTTP_URL_MAX, 768);
  fake_server_reply(s, 0,
                    "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n");
  fake_server_reply(s, 1,
                    "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n");
  fake_server_go(s);

  long_url(where, PNUT_HTTP_URL_MAX - 1, 'p');
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  assert_int_equal(g_http.status, 200);
  assert_string_equal(g_http.url, where);
  snprintf(want, sizeof(want), "GET %s HTTP/1.1\r\n",
           strchr(where + 7, '/'));
  assert_non_null(strstr(s->request[0], want));

  long_url(where, PNUT_HTTP_URL_MAX, 'p');
  assert_int_equal(pnut_http_get(&g_http, where), -ENAMETOOLONG);
  long_url(where, PNUT_HTTP_URL_MAX + 1, 'p');
  assert_int_equal(pnut_http_get(&g_http, where), -ENAMETOOLONG);

  /* Each byte past ASCII is sent as three: 745 of them pass 1 KB, found
   * before anything is connected
   */

  long_url(where, PNUT_HTTP_URL_MAX - 1, (char)0xc3);
  g_connects = 0;
  assert_int_equal(pnut_http_get(&g_http, where), -ENAMETOOLONG);
  assert_int_equal(g_connects, 0);
  fake_server_end(s);
  assert_string_equal(s->request[1], "");
}

/* The caller's own headers, sent after the User-Agent; a request they
 * take past 1 KB refused before anything is connected
 */

static void test_http_headers(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(1);
  char where[128];
  char many[1024];

  fake_server_reply(s, 0,
                    "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n");
  fake_server_go(s);

  url(where, sizeof(where), "/h");
  g_http.headers = "X-Key: made-up\r\nAccept-Language: pl\r\n";
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  assert_non_null(strstr(s->request[0], "User-Agent: " AGENT "\r\n"
                         "X-Key: made-up\r\nAccept-Language: pl\r\n"
                         "Accept: */*\r\n"));

  memset(many, 'x', sizeof(many) - 3);
  memcpy(many, "X-Pad: ", 7);
  strcpy(many + sizeof(many) - 3, "\r\n");
  g_http.headers = many;
  g_connects = 0;
  assert_int_equal(pnut_http_get(&g_http, where), -ENAMETOOLONG);
  assert_int_equal(g_connects, 0);
  g_http.headers = NULL;
  fake_server_end(s);
}

/* The caller's own headers go to the URL's origin alone, its host and its
 * port: a redirect within it carries them, however the host's case is
 * written; one to another host the client may reach, or to another port,
 * does not, nor does any after it, one back to the origin included.  The
 * User-Agent goes to all, and the next get starts afresh.
 */

static void test_http_redirect_headers(void **state)
{
  static const char *const hosts[] =
  {
    "127.0.0.1", LOOKUP_HOST
  };

  static const struct lookup_s list[] =
  {
    {"127.0.0.1", 0},
  };

  FAR struct fake_server_s *s;
  char where[128];
  int i;

  g_http.headers = "X-Key: made-up\r\n";
  g_http.hosts = hosts;
  g_http.nhosts = 2;
  g_lookup = list;
  g_nlookup = 1;

  /* The same origin: a path, then a whole URL in other letters */

  s = fake_server_new(3);
  fake_server_reply(s, 0, "HTTP/1.1 302 Found\r\nLocation: /b\r\n\r\n");
  fake_server_reply(s, 1,
                    "HTTP/1.1 302 Found\r\n"
                    "Location: http://Several.TEST:%u/c\r\n\r\n",
                    s->port);
  fake_server_reply(s, 2,
                    "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n");
  fake_server_go(s);
  snprintf(where, sizeof(where), "http://" LOOKUP_HOST ":%u/a", s->port);
  g_tried[0] = '\0';
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  fake_server_end(s);
  assert_non_null(strstr(s->request[1], "GET /b "));
  assert_non_null(strstr(s->request[2], "GET /c "));
  for (i = 0; i < 3; i++)
    {
      assert_non_null(strstr(s->request[i], "\r\nX-Key: made-up\r\n"));
    }

  /* Another host, though at the same address and port, a path of its
   * own, then back; the next get, of the first URL again, sends them
   */

  s = fake_server_new(5);
  fake_server_reply(s, 0,
                    "HTTP/1.1 302 Found\r\n"
                    "Location: http://127.0.0.1:%u/b\r\n\r\n", s->port);
  fake_server_reply(s, 1, "HTTP/1.1 302 Found\r\nLocation: /c\r\n\r\n");
  fake_server_reply(s, 2,
                    "HTTP/1.1 302 Found\r\n"
                    "Location: http://" LOOKUP_HOST ":%u/d\r\n\r\n",
                    s->port);
  fake_server_reply(s, 3,
                    "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n");
  fake_server_reply(s, 4,
                    "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n");
  fake_server_go(s);
  snprintf(where, sizeof(where), "http://" LOOKUP_HOST ":%u/a", s->port);
  g_tried[0] = '\0';
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  assert_int_equal(g_http.redirects, 3);
  g_tried[0] = '\0';
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  fake_server_end(s);
  assert_non_null(strstr(s->request[0], "X-Key"));
  assert_non_null(strstr(s->request[1], "GET /b "));
  assert_null(strstr(s->request[1], "X-Key"));
  assert_non_null(strstr(s->request[1], "User-Agent: " AGENT "\r\n"));
  assert_non_null(strstr(s->request[2], "GET /c "));
  assert_null(strstr(s->request[2], "X-Key"));
  assert_non_null(strstr(s->request[3], "GET /d "));
  assert_null(strstr(s->request[3], "X-Key"));
  assert_non_null(strstr(s->request[4], "X-Key"));

  /* Another port of the same host, then back */

  g_lookup = NULL;
  g_nlookup = 0;
  s = fake_server_new(3);
  g_other_port = s->port == 65535 ? 65534 : s->port + 1;
  fake_server_reply(s, 0,
                    "HTTP/1.1 307 Temporary\r\n"
                    "Location: http://127.0.0.1:%u/b\r\n\r\n",
                    g_other_port);
  fake_server_reply(s, 1,
                    "HTTP/1.1 307 Temporary\r\n"
                    "Location: http://127.0.0.1:%u/c\r\n\r\n", s->port);
  fake_server_reply(s, 2,
                    "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n");
  fake_server_go(s);
  url(where, sizeof(where), "/a");
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  assert_int_equal(g_http.redirects, 2);
  fake_server_end(s);
  assert_non_null(strstr(s->request[0], "X-Key"));
  assert_non_null(strstr(s->request[1], "GET /b "));
  assert_null(strstr(s->request[1], "X-Key"));
  assert_non_null(strstr(s->request[2], "GET /c "));
  assert_null(strstr(s->request[2], "X-Key"));
}

/* Which hosts a list covers: a domain itself and the names under it, an
 * address only itself, "any" every one
 */

static void test_http_host_allowed(void **state)
{
  static const char *const hosts[] =
  {
    "example.com", "api.example.org.", "203.0.113.7", "2001:db8::1"
  };

  static const char *const any[] =
  {
    "example.net", "any"
  };

  assert_true(pnut_http_host_allowed(hosts, 4, "example.com"));
  assert_true(pnut_http_host_allowed(hosts, 4, "api.example.com"));
  assert_true(pnut_http_host_allowed(hosts, 4, "a.b.Example.COM"));
  assert_true(pnut_http_host_allowed(hosts, 4, "example.com."));
  assert_true(pnut_http_host_allowed(hosts, 4, "api.example.org"));
  assert_true(pnut_http_host_allowed(hosts, 4, "v1.api.example.org"));
  assert_true(pnut_http_host_allowed(hosts, 4, "203.0.113.7"));
  assert_true(pnut_http_host_allowed(hosts, 4, "2001:DB8::1"));

  assert_false(pnut_http_host_allowed(hosts, 4, "badexample.com"));
  assert_false(pnut_http_host_allowed(hosts, 4, "example.com.evil.test"));
  assert_false(pnut_http_host_allowed(hosts, 4, "com"));
  assert_false(pnut_http_host_allowed(hosts, 4, "example.org"));
  assert_false(pnut_http_host_allowed(hosts, 4, "www.example.org"));
  assert_false(pnut_http_host_allowed(hosts, 4, "1.203.0.113.7"));
  assert_false(pnut_http_host_allowed(hosts, 4, "203.0.113.70"));
  assert_false(pnut_http_host_allowed(hosts, 4, "2001:db8::2"));
  assert_false(pnut_http_host_allowed(hosts, 0, "example.com"));

  assert_true(pnut_http_host_allowed(any, 2, "example.com"));
  assert_true(pnut_http_host_allowed(any, 2, "198.51.100.1"));
}

/* A client kept to its hosts: a URL elsewhere fails before its lookup,
 * and so does a redirect elsewhere, nothing sent to it
 */

static void test_http_hosts(void **state)
{
  static const char *const server[] =
  {
    "127.0.0.1"
  };

  static const char *const other[] =
  {
    "example.com"
  };

  static const struct lookup_s never[] =
  {
    {"127.0.0.1", 0},
  };

  FAR struct fake_server_s *s = fake_server_new(2);
  char where[128];

  fake_server_reply(s, 0,
                    "HTTP/1.1 302 Found\r\n"
                    "Location: http://" LOOKUP_HOST ":%u/next\r\n\r\n",
                    s->port);
  fake_server_reply(s, 1,
                    "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n");
  fake_server_go(s);

  /* Elsewhere: not looked up, not connected to */

  g_http.hosts = other;
  g_http.nhosts = 1;
  url(where, sizeof(where), "/first");
  assert_int_equal(pnut_http_get(&g_http, where), -EPERM);

  /* Its own host, then a redirect elsewhere: LOOKUP_HOST is never looked
   * up, and the server asked once
   */

  g_http.hosts = server;
  g_lookup = never;
  g_nlookup = 1;
  g_lookups = 0;
  assert_int_equal(pnut_http_get(&g_http, where), -EPERM);
  assert_int_equal(g_lookups, 0);
  assert_non_null(strstr(s->request[0], "GET /first "));
  g_lookup = NULL;
  g_nlookup = 0;

  /* The client of no list, as Radio's, goes anywhere */

  g_http.hosts = NULL;
  g_http.nhosts = 0;
  url(where, sizeof(where), "/again");
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  assert_int_equal(g_http.status, 200);
  fake_server_end(s);
  assert_non_null(strstr(s->request[1], "GET /again "));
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

/* A deadline over the whole of a get: headers that come a byte a
 * millisecond, each in time, end at it, and so does a server that never
 * answers, and a chain of redirects each in time; one passed already
 * connects to nothing
 */

static void test_http_deadline(void **state)
{
  FAR struct fake_server_s *s;
  char pad[2001];
  char where[128];
  int64_t t;
  int i;

  /* Some 2 s of headers */

  client(2000, 2000);
  s = fake_server_new(1);
  memset(pad, 'p', 2000);
  pad[2000] = '\0';
  fake_server_reply(s, 0, "HTTP/1.1 200 OK\r\nX-Pad: %s\r\n"
                    "Content-Length: 0\r\n\r\n", pad);
  s->piece = 1;
  fake_server_go(s);
  url(where, sizeof(where), "/slow");
  pnut_http_deadline(&g_http, 300);
  t = now_ms();
  assert_int_equal(pnut_http_get(&g_http, where), -ETIMEDOUT);
  t = now_ms() - t;
  assert_true(t >= 250 && t < 900);
  fake_server_end(s);

  /* A server that never answers: one wait of read_ms's 2 s, ended at
   * the deadline
   */

  client(2000, 2000);
  s = fake_server_new(1);
  s->silent[0] = true;
  fake_server_go(s);
  url(where, sizeof(where), "/silent");
  pnut_http_deadline(&g_http, 300);
  t = now_ms();
  assert_int_equal(pnut_http_get(&g_http, where), -ETIMEDOUT);
  t = now_ms() - t;
  assert_true(t >= 250 && t < 1000);
  fake_server_end(s);

  /* Four answers of some 270 ms each, redirected in turn */

  client(2000, 2000);
  s = fake_server_new(4);
  for (i = 0; i < 4; i++)
    {
      fake_server_reply(s, i, "HTTP/1.1 302 Found\r\nLocation: /%d\r\n"
                        "X-Pad: %s\r\nContent-Length: 0\r\n\r\n",
                        i + 1, pad + 2000 - 200);
    }

  s->piece = 1;
  fake_server_go(s);
  url(where, sizeof(where), "/0");
  pnut_http_deadline(&g_http, 600);
  t = now_ms();
  assert_int_equal(pnut_http_get(&g_http, where), -ETIMEDOUT);
  t = now_ms() - t;
  assert_true(t >= 550 && t < 1200);
  assert_true(g_http.redirects >= 1);
  fake_server_end(s);

  /* Passed before the get: nothing connected */

  client(2000, 2000);
  s = fake_server_new(1);
  fake_server_reply(s, 0, "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n");
  fake_server_go(s);
  url(where, sizeof(where), "/late");
  pnut_http_deadline(&g_http, 1);
  usleep(5000);
  assert_int_equal(pnut_http_get(&g_http, where), -ETIMEDOUT);
  assert_false(pending(s));
  fake_server_end(s);

  /* None again: it is fetched */

  s = fake_server_new(1);
  fake_server_reply(s, 0, "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n");
  fake_server_go(s);
  url(where, sizeof(where), "/late");
  pnut_http_deadline(&g_http, 0);
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  fake_server_end(s);
}

/* A lookup that returns past the deadline: that is what the get says,
 * whether the name was found or not, and nothing is connected; a name not
 * found in time is said to have no address
 */

static void test_http_deadline_lookup(void **state)
{
  static const struct lookup_s list[] =
  {
    {PUBLIC_HOST, 0}
  };

  int connects = g_connects;

  g_lookup_ms = 60;

  client(2000, 2000);
  pnut_http_deadline(&g_http, 20);
  assert_int_equal(pnut_http_get(&g_http, "http://" LOOKUP_HOST "/"),
                   -ETIMEDOUT);

  client(2000, 2000);
  g_lookup = list;
  g_nlookup = 1;
  pnut_http_deadline(&g_http, 20);
  assert_int_equal(pnut_http_get(&g_http, "http://" LOOKUP_HOST "/"),
                   -ETIMEDOUT);

  client(2000, 2000);
  g_lookup = NULL;
  g_nlookup = 0;
  pnut_http_deadline(&g_http, 2000);
  assert_int_equal(pnut_http_get(&g_http, "http://" LOOKUP_HOST "/"),
                   -ENXIO);
  assert_int_equal(g_connects, connects);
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
  assert_int_equal(g_http.status, 0);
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
  assert_int_equal(g_http.status, 0);
  fake_server_end(s);
  assert_memory_equal(s->request[0], "GET /stream ", 12);
  assert_memory_equal(s->request[1], "GET /next ", 10);
  snprintf(where, sizeof(where), "Host: " PUBLIC_HOST ":%u\r\n", s->port);
  assert_non_null(strstr(s->request[1], where));
}

/* A name with several addresses: each is checked in its turn.  One that
 * is not public is skipped, never given to connect(), wherever it is in
 * the list.  -EACCES only when no address was left to try; else the last
 * tried's error, or the connection.  Allowed, a local address is tried
 * in its turn.
 */

static void test_http_lookup(void **state)
{
  static const struct lookup_s pub_priv[] =
  {
    {"198.51.100.1", ECONNREFUSED},
    {"192.168.1.1", EHOSTUNREACH},
  };

  static const struct lookup_s priv_pub[] =
  {
    {"192.168.1.1", EHOSTUNREACH},
    {"198.51.100.1", ECONNREFUSED},
  };

  static const struct lookup_s privs[] =
  {
    {"10.0.0.1", EHOSTUNREACH},
    {"::1", EHOSTUNREACH},
  };

  static const struct lookup_s mixed[] =
  {
    {"198.51.100.1", ECONNREFUSED},
    {"10.0.0.1", EHOSTUNREACH},
    {"192.0.2.1", ENETDOWN},
    {"127.0.0.1", EHOSTUNREACH},
  };

  static const struct lookup_s served[] =
  {
    {"192.168.1.1", EHOSTUNREACH},
    {PUBLIC_HOST, 0},
  };

  FAR struct fake_server_s *s;
  char where[128];
  char body[64];
  size_t got;

  assert_int_equal(lookup_get(pub_priv, 2, false, 80), -ECONNREFUSED);
  assert_string_equal(g_tried, "198.51.100.1");

  assert_int_equal(lookup_get(priv_pub, 2, false, 80), -ECONNREFUSED);
  assert_string_equal(g_tried, "198.51.100.1");

  assert_int_equal(lookup_get(privs, 2, false, 80), -EACCES);
  assert_int_equal(g_http.status, 0);
  assert_string_equal(g_tried, "");

  assert_int_equal(lookup_get(mixed, 4, false, 80), -ENETDOWN);
  assert_string_equal(g_tried, "198.51.100.1 192.0.2.1");

  /* No address at all: the lookup fails */

  assert_int_equal(lookup_get(pub_priv, 0, false, 80), -ENXIO);
  assert_string_equal(g_tried, "");

  /* Allowed: the local address first, as the list has it */

  assert_int_equal(lookup_get(priv_pub, 2, true, 80), -ECONNREFUSED);
  assert_string_equal(g_tried, "192.168.1.1 198.51.100.1");

  /* The public address after a local one is the one connected to */

  s = fake_server_new(1);
  fake_server_reply(s, 0,
                    "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok");
  fake_server_go(s);
  assert_int_equal(lookup_get(served, 2, false, s->port), 0);
  assert_string_equal(g_tried, PUBLIC_HOST);
  assert_int_equal(g_http.status, 200);
  assert_int_equal(read_all(&g_http, body, sizeof(body), 64, &got), 0);
  assert_string_equal(body, "ok");
  fake_server_end(s);
  snprintf(where, sizeof(where), "Host: " LOOKUP_HOST ":%u\r\n",
           s->port);
  assert_non_null(strstr(s->request[0], where));
}

/* Local addresses allowed: the URL's may be local, and so may a redirect
 * from a server at a local address.  A public server's redirect may lead
 * to a public address only, whatever came before it; the server sees no
 * connection for a local one.
 * What counts is the address the hop was connected to, and each request
 * starts afresh.
 */

static void test_http_redirect_trust(void **state)
{
  static const struct lookup_s pub_last[] =
  {
    {"192.168.1.1", EHOSTUNREACH},
    {PUBLIC_HOST, 0},
  };

  static const struct lookup_s local_last[] =
  {
    {"198.51.100.1", ECONNREFUSED},
    {"127.0.0.1", 0},
  };

  FAR struct fake_server_s *s;
  char where[128];
  char body[64];
  size_t got;

  /* Local to local, twice: followed */

  s = fake_server_new(3);
  fake_server_reply(s, 0,
                    "HTTP/1.1 302 Found\r\n"
                    "Location: http://127.0.0.1:%u/b\r\n\r\n", s->port);
  fake_server_reply(s, 1,
                    "HTTP/1.1 302 Found\r\nLocation: /c\r\n\r\n");
  fake_server_reply(s, 2,
                    "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok");
  fake_server_go(s);
  url(where, sizeof(where), "/a");
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  assert_int_equal(g_http.status, 200);
  assert_int_equal(g_http.redirects, 2);
  assert_int_equal(read_all(&g_http, body, sizeof(body), 64, &got), 0);
  assert_string_equal(body, "ok");
  fake_server_end(s);
  assert_memory_equal(s->request[2], "GET /c ", 7);

  /* Public to public: followed */

  s = fake_server_new(2);
  fake_server_reply(s, 0,
                    "HTTP/1.1 302 Found\r\nLocation: /next\r\n\r\n");
  fake_server_reply(s, 1,
                    "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok");
  fake_server_go(s);
  snprintf(where, sizeof(where), "http://" PUBLIC_HOST ":%u/stream",
           s->port);
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  assert_int_equal(g_http.status, 200);
  assert_int_equal(g_http.redirects, 1);
  fake_server_end(s);
  assert_memory_equal(s->request[1], "GET /next ", 10);

  /* Then, on the same client, public to local: refused */

  s = fake_server_new(1);
  fake_server_reply(s, 0,
                    "HTTP/1.1 302 Found\r\n"
                    "Location: http://127.0.0.1:%u/admin\r\n\r\n",
                    s->port);
  fake_server_go(s);
  snprintf(where, sizeof(where), "http://" PUBLIC_HOST ":%u/stream",
           s->port);
  assert_int_equal(pnut_http_get(&g_http, where), -EACCES);
  assert_int_equal(g_http.status, 0);
  assert_false(pending(s));
  fake_server_end(s);
  assert_memory_equal(s->request[0], "GET /stream ", 12);

  /* Local, public, then local: the public server's redirect refused */

  s = fake_server_new(2);
  fake_server_reply(s, 0,
                    "HTTP/1.1 302 Found\r\n"
                    "Location: http://" PUBLIC_HOST ":%u/b\r\n\r\n",
                    s->port);
  fake_server_reply(s, 1,
                    "HTTP/1.1 302 Found\r\n"
                    "Location: http://127.0.0.1:%u/admin\r\n\r\n",
                    s->port);
  fake_server_go(s);
  url(where, sizeof(where), "/a");
  assert_int_equal(pnut_http_get(&g_http, where), -EACCES);
  assert_int_equal(g_http.status, 0);
  assert_false(pending(s));
  fake_server_end(s);
  assert_memory_equal(s->request[1], "GET /b ", 7);

  /* After the refusals, local to local is followed again */

  s = fake_server_new(2);
  fake_server_reply(s, 0,
                    "HTTP/1.1 307 Temporary\r\nLocation: /b\r\n\r\n");
  fake_server_reply(s, 1,
                    "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok");
  fake_server_go(s);
  url(where, sizeof(where), "/a");
  assert_int_equal(pnut_http_get(&g_http, where), 0);
  assert_int_equal(g_http.status, 200);
  assert_int_equal(g_http.redirects, 1);
  fake_server_end(s);

  /* A name whose local address fails and whose public one connects: the
   * public server's redirect to a local address refused
   */

  s = fake_server_new(1);
  fake_server_reply(s, 0,
                    "HTTP/1.1 302 Found\r\n"
                    "Location: http://127.0.0.1:%u/admin\r\n\r\n",
                    s->port);
  fake_server_go(s);
  assert_int_equal(lookup_get(pub_last, 2, true, s->port), -EACCES);
  assert_string_equal(g_tried, "192.168.1.1 " PUBLIC_HOST);
  assert_int_equal(g_http.status, 0);
  assert_false(pending(s));
  fake_server_end(s);

  /* One whose public address fails and whose local one connects: the
   * local server's redirect to a local address followed
   */

  s = fake_server_new(2);
  fake_server_reply(s, 0,
                    "HTTP/1.1 302 Found\r\n"
                    "Location: http://127.0.0.1:%u/b\r\n\r\n", s->port);
  fake_server_reply(s, 1,
                    "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok");
  fake_server_go(s);
  assert_int_equal(lookup_get(local_last, 2, true, s->port), 0);
  assert_string_equal(g_tried, "198.51.100.1 127.0.0.1 127.0.0.1");
  assert_int_equal(g_http.status, 200);
  assert_int_equal(g_http.redirects, 1);
  fake_server_end(s);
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
  assert_false(pnut_http_public((FAR struct sockaddr *)&in, 0));

  memset(&in6, 0, sizeof(in6));
  in6.sin6_family = AF_INET6;
  assert_int_equal(inet_pton(AF_INET6, "2a00:1450:4001::1",
                             &in6.sin6_addr), 1);
  assert_true(pnut_http_public((FAR struct sockaddr *)&in6, sizeof(in6)));
  assert_false(pnut_http_public((FAR struct sockaddr *)&in6,
                                sizeof(in6) - 1));
  assert_false(pnut_http_public((FAR struct sockaddr *)&in6,
                                sizeof(struct sockaddr_in)));

  memset(&other, 0, sizeof(other));
  other.sa_family = AF_UNIX;
  assert_false(pnut_http_public(&other, sizeof(other)));
}

/****************************************************************************
 * Name: test_http_escape
 *
 * Description:
 *   Words escaped for a URL's query: only the unreserved characters as
 *   they are; a buffer they just fit, and one a byte too small.
 ****************************************************************************/

static void test_http_escape(void **state)
{
  char buf[64];

  assert_int_equal(pnut_http_escape(buf, sizeof(buf),
                                    "Jazz & Blues/\xc3\xbc~a-b_c.d"),
                   35);
  assert_string_equal(buf, "Jazz%20%26%20Blues%2F%C3%BC~a-b_c.d");
  assert_int_equal(pnut_http_escape(buf, 4, "abc"), 3);
  assert_int_equal(pnut_http_escape(buf, 3, "abc"), -ENAMETOOLONG);
  assert_int_equal(pnut_http_escape(buf, 3, " "), -ENAMETOOLONG);
  assert_int_equal(pnut_http_escape(buf, 4, " "), 3);
  assert_int_equal(pnut_http_escape(buf, 1, ""), 0);
  assert_int_equal(pnut_http_escape(buf, 0, ""), -ENAMETOOLONG);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* connect(), wrapped (-Wl,--wrap=connect, the Makefile's): PUBLIC_ADDR
 * reaches the tests' server on 127.0.0.1, so that a server seems to be
 * on the Internet; the loopback's addresses connect as they are, and any
 * other is unreachable: nothing leaves the computer.  While LOOKUP_HOST
 * has a list, each address is noted in g_tried, and one of the list's
 * gets its error.  g_other_port of 127.0.0.1 is the server's port.
 */

int __wrap_connect(int fd, FAR const struct sockaddr *addr, socklen_t len)
{
  struct sockaddr_in6 in6;
  struct sockaddr_in in;
  char text[INET6_ADDRSTRLEN];
  size_t used;
  size_t i;

  g_connects++;
  if (g_lookup != NULL)
    {
      addr_text(addr, len, text, sizeof(text));
      used = strlen(g_tried);
      snprintf(g_tried + used, sizeof(g_tried) - used, "%s%s",
               used > 0 ? " " : "", text);
      for (i = 0; i < g_nlookup; i++)
        {
          if (g_lookup[i].err != 0 && strcmp(text, g_lookup[i].addr) == 0)
            {
              errno = g_lookup[i].err;
              return -1;
            }
        }
    }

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
          if (g_other_port != 0 && ntohs(in.sin_port) == g_other_port)
            {
              in.sin_port = htons(fake_server()->port);
            }

          return __real_connect(fd, (FAR struct sockaddr *)&in,
                                sizeof(in));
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

/* getaddrinfo(), wrapped: LOOKUP_HOST's addresses are its list's, in
 * that order, at the port asked for, with nothing looked up; without a
 * list, the name is unknown; either after g_lookup_ms.  Any other name is
 * looked up as it is.
 */

int __wrap_getaddrinfo(FAR const char *host, FAR const char *service,
                       FAR const struct addrinfo *hints,
                       FAR struct addrinfo **res)
{
  FAR struct sockaddr_in6 *in6;
  FAR struct sockaddr_in *in;
  FAR struct addrinfo *ai;
  uint16_t port;
  size_t i;

  if (host == NULL || strcasecmp(host, LOOKUP_HOST) != 0)
    {
      return __real_getaddrinfo(host, service, hints, res);
    }

  g_lookups++;
  if (g_lookup_ms > 0)
    {
      sleep_ms(g_lookup_ms);
    }

  if (g_lookup == NULL || g_nlookup == 0)
    {
      return EAI_NONAME;
    }

  port = htons(service != NULL ? atoi(service) : 0);
  memset(g_lookup_ai, 0, sizeof(g_lookup_ai));
  memset(g_lookup_sa, 0, sizeof(g_lookup_sa));
  for (i = 0; i < g_nlookup; i++)
    {
      ai = &g_lookup_ai[i];
      ai->ai_socktype = SOCK_STREAM;
      ai->ai_addr = (FAR struct sockaddr *)&g_lookup_sa[i];
      ai->ai_next = i + 1 < g_nlookup ? &g_lookup_ai[i + 1] : NULL;
      if (strchr(g_lookup[i].addr, ':') == NULL)
        {
          in = (FAR struct sockaddr_in *)&g_lookup_sa[i];
          in->sin_family = AF_INET;
          in->sin_port = port;
          assert_int_equal(inet_pton(AF_INET, g_lookup[i].addr,
                                     &in->sin_addr), 1);
          ai->ai_family = AF_INET;
          ai->ai_addrlen = sizeof(*in);
        }
      else
        {
          in6 = (FAR struct sockaddr_in6 *)&g_lookup_sa[i];
          in6->sin6_family = AF_INET6;
          in6->sin6_port = port;
          assert_int_equal(inet_pton(AF_INET6, g_lookup[i].addr,
                                     &in6->sin6_addr), 1);
          ai->ai_family = AF_INET6;
          ai->ai_addrlen = sizeof(*in6);
        }
    }

  *res = g_lookup_ai;
  return 0;
}

/* freeaddrinfo(), wrapped: LOOKUP_HOST's list is the test's, not freed */

void __wrap_freeaddrinfo(FAR struct addrinfo *res)
{
  if (res != NULL && res != g_lookup_ai)
    {
      __real_freeaddrinfo(res);
    }
}

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_http_length, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_chunked, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_chunked_bad, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_http_trailer_limit, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_http_length_short, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_http_cut, setup, teardown),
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
    cmocka_unit_test_setup_teardown(test_http_url_limit, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_headers, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_redirect_headers, setup,
                                    teardown),
    cmocka_unit_test(test_http_host_allowed),
    cmocka_unit_test_setup_teardown(test_http_hosts, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_refused, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_timeout, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_deadline, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_deadline_lookup, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_http_cancel, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_cancel_headers, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_http_local, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_redirect_local, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_http_lookup, setup, teardown),
    cmocka_unit_test_setup_teardown(test_http_redirect_trust, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_http_public, setup, teardown),
    cmocka_unit_test(test_http_escape),
  };

  return cmocka_run_group_tests_name("http", tests, NULL, NULL);
}
