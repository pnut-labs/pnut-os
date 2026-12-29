/****************************************************************************
 * pnut-os/tests/unit/test_fetch.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* libpnut's fetch helper (pnut/fetch.h) on a real loop with one worker,
 * against a server of the test's own on 127.0.0.1: nothing leaves the
 * computer.  The names under example.com and example.net are the test's
 * (__wrap_getaddrinfo()): each is PUBLIC_HOST, a documentation address
 * that connect() takes to the server (__wrap_connect()); HANG_HOST's
 * lookup is held until the test lets it go, as a lookup no cancel ends.
 * So is the fetch's next recv() when a test asks (__wrap_recv()), to stop
 * a fetch that has read bytes and not yet handed them over.
 *
 * The app's handler runs on the worker, where a failed cmocka assert ends
 * the whole program: what it finds wrong it leaves in g_wrong, for the
 * teardown.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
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
#include <sys/stat.h>

#include <dirent.h>

#include <cmocka.h>

#include <pnut/fetch.h>
#include <pnut/loop.h>
#include <pnut/timer.h>

#include "fake_server.h"
#include "pnut/manifest.pb.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define AGENT        "pnut-test/0.1"
#define PUBLIC_ADDR  0xcb007107   /* 203.0.113.7, TEST-NET-3 */
#define HANG_HOST    "hang.example.com"
#define ANSWERS_MAX  8
#define WAIT_MS      3000         /* For the worker, at most */

/* The fetch's next recv(): held once it has received, until the test
 * sets RECV_FREE again
 */

#define RECV_FREE    0
#define RECV_ARMED   1
#define RECV_HELD    2

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* An answer, as the done callback had it */

struct answer_s
{
  int ret;
  int status;
  int redirects;
  size_t len;
  char type[32];
  char body[256];
  bool had_body;
  int64_t at;                     /* ms after the fetch's start */
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static FAR struct pnut_loop_s *g_loop;
static struct answer_s g_answers[ANSWERS_MAX];
static int g_nanswers;
static int g_expect;              /* Answers that stop the loop */
static int64_t g_start;
static FAR struct pnut_fetch_s *g_fetch;
static bool g_cancel_in_done;

/* The test's lookups and connections, from the worker */

static int g_lookups;
static int g_connects;
static int g_hold[2];
static int g_held;
static int g_client = -1;         /* The fetch's socket */
static int g_recv;                /* RECV_* */
static struct addrinfo g_ai;
static struct sockaddr_in g_sa;

/* The pieces the worker handed over, and when to fail one; the call after
 * the last
 */

static char g_pieces_got[4096];
static size_t g_pieces_len;
static int g_pieces;
static int g_piece_fails;         /* This piece fails; 0: none */
static int g_ends;
static int g_piece_ms;            /* Each piece held this long */
static int g_end_ms;              /* The last call held this long */
static int g_in_piece;            /* A call under way */
static pthread_t g_piece_thread;
static FAR const char *g_wrong;   /* What a call found wrong, the first */

/* What the app's check looks at besides: the file a fetch replaces, as
 * it was during the last call, and the one beside it
 */

static FAR const char *g_check_path;
static char g_check_old[64];
static char g_check_new[4096];

/* fsync() held this long, from the worker: a flush past the deadline */

static int g_fsync_ms;

/* The hosts the made-up app's manifest names */

static const char *const g_hosts[] =
{
  "example.com"
};

static char g_dir[] = "/tmp/pnut-fetch-XXXXXX";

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
int __real_fsync(int fd);
int __wrap_fsync(int fd);
ssize_t __real_recv(int fd, FAR void *buf, size_t len, int flags);
ssize_t __wrap_recv(int fd, FAR void *buf, size_t len, int flags);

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

/* Wait until a count of the worker's is at least so much */

static void wait_for(FAR int *count, int least)
{
  int64_t end = now_ms() + WAIT_MS;

  while (__atomic_load_n(count, __ATOMIC_SEQ_CST) < least)
    {
      assert_true(now_ms() < end);
      sleep_ms(1);
    }
}

static bool made_up(FAR const char *host)
{
  size_t n = strlen(host);

  return (n >= 11 && strcmp(host + n - 11, "example.com") == 0) ||
         (n >= 11 && strcmp(host + n - 11, "example.net") == 0);
}

/* The made-up names' lookup: PUBLIC_HOST; HANG_HOST's held first */

int __wrap_getaddrinfo(FAR const char *host, FAR const char *service,
                       FAR const struct addrinfo *hints,
                       FAR struct addrinfo **res)
{
  struct pollfd pfd;

  if (host == NULL || !made_up(host))
    {
      return __real_getaddrinfo(host, service, hints, res);
    }

  __atomic_add_fetch(&g_lookups, 1, __ATOMIC_SEQ_CST);
  if (strcmp(host, HANG_HOST) == 0)
    {
      __atomic_store_n(&g_held, 1, __ATOMIC_SEQ_CST);
      pfd.fd = g_hold[0];
      pfd.events = POLLIN;
      poll(&pfd, 1, 5000);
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
  if (res != &g_ai)
    {
      __real_freeaddrinfo(res);
    }
}

/* PUBLIC_HOST is the server's, on 127.0.0.1; nothing else is reached */

int __wrap_connect(int fd, FAR const struct sockaddr *addr, socklen_t len)
{
  struct sockaddr_in in;

  if (addr->sa_family == AF_INET && len >= sizeof(in))
    {
      memcpy(&in, addr, sizeof(in));
      if (ntohl(in.sin_addr.s_addr) == PUBLIC_ADDR)
        {
          __atomic_store_n(&g_client, fd, __ATOMIC_SEQ_CST);
          __atomic_add_fetch(&g_connects, 1, __ATOMIC_SEQ_CST);
          in.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
          return __real_connect(fd, (FAR struct sockaddr *)&in,
                                sizeof(in));
        }
    }

  errno = ENETUNREACH;
  return -1;
}

int __wrap_fsync(int fd)
{
  sleep_ms(__atomic_load_n(&g_fsync_ms, __ATOMIC_SEQ_CST));
  return __real_fsync(fd);
}

/* The fetch's, not the server's, which is in this program too */

ssize_t __wrap_recv(int fd, FAR void *buf, size_t len, int flags)
{
  ssize_t n = __real_recv(fd, buf, len, flags);
  int64_t end;

  if (n >= 0 && fd == __atomic_load_n(&g_client, __ATOMIC_SEQ_CST) &&
      __atomic_load_n(&g_recv, __ATOMIC_SEQ_CST) == RECV_ARMED)
    {
      end = now_ms() + WAIT_MS;
      __atomic_store_n(&g_recv, RECV_HELD, __ATOMIC_SEQ_CST);
      while (__atomic_load_n(&g_recv, __ATOMIC_SEQ_CST) == RECV_HELD &&
             now_ms() < end)
        {
          sleep_ms(1);
        }
    }

  return n;
}

static void on_done(FAR struct pnut_loop_s *loop,
                    FAR const struct pnut_fetch_answer_s *answer,
                    FAR void *arg)
{
  FAR struct answer_s *a;

  assert_true(g_nanswers < ANSWERS_MAX);
  a = &g_answers[g_nanswers++];
  a->ret = answer->ret;
  a->status = answer->status;
  a->redirects = answer->redirects;
  a->len = answer->len;
  a->at = now_ms() - g_start;
  strlcpy(a->type, answer->type, sizeof(a->type));
  a->had_body = answer->body != NULL;
  if (answer->body != NULL)
    {
      assert_int_equal(answer->body[answer->len], '\0');
      strlcpy(a->body, (FAR const char *)answer->body, sizeof(a->body));
    }

  /* Cancelled from its own callback: nothing happens */

  if (g_cancel_in_done)
    {
      pnut_fetch_cancel(g_fetch);
    }

  if (g_nanswers == g_expect)
    {
      pnut_loop_stop(loop, 0);
    }
}

/* On the worker: what is not as it should be, kept for the teardown */

static bool check(bool ok, FAR const char *wrong)
{
  if (!ok && g_wrong == NULL)
    {
      g_wrong = wrong;
    }

  return ok;
}

/* What a call does, for on_piece() */

static int take_piece(FAR const uint8_t *data, size_t len)
{
  int n;

  check(g_ends == 0, "a call after the last");
  if (len == 0)
    {
      check(data == NULL, "the last call has data");
      __atomic_add_fetch(&g_ends, 1, __ATOMIC_SEQ_CST);
      sleep_ms(g_end_ms);
      return OK;
    }

  n = __atomic_add_fetch(&g_pieces, 1, __ATOMIC_SEQ_CST);
  sleep_ms(g_piece_ms);
  if (n == g_piece_fails)
    {
      return -EILSEQ;
    }

  if (!check(len <= 512, "a piece of more than 512 bytes") ||
      !check(g_pieces_len + len <= sizeof(g_pieces_got),
             "more bytes than any body of the test's"))
    {
      return -ENOBUFS;
    }

  memcpy(g_pieces_got + g_pieces_len, data, len);
  g_pieces_len += len;
  return OK;
}

/* A piece, on the worker */

static int on_piece(FAR const uint8_t *data, size_t len, FAR void *arg)
{
  int ret;

  g_piece_thread = pthread_self();
  __atomic_store_n(&g_in_piece, 1, __ATOMIC_SEQ_CST);
  ret = take_piece(data, len);
  __atomic_store_n(&g_in_piece, 0, __ATOMIC_SEQ_CST);
  return ret;
}

static void on_stop(FAR struct pnut_loop_s *loop,
                    FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_loop_stop(loop, 0);
}

/* Run the loop until expect answers have come, or ms pass */

static void run(int expect, uint32_t ms)
{
  FAR struct pnut_timer_s *timer;

  g_expect = expect;
  assert_int_equal(pnut_timer_start(g_loop, ms, 0, on_stop, NULL, &timer),
                   0);
  assert_int_equal(pnut_loop_run(g_loop), 0);
  if (g_nanswers == expect)
    {
      pnut_timer_cancel(g_loop, timer);
    }
}

static void request(FAR struct pnut_fetch_request_s *req,
                    FAR char *url, size_t size, FAR const char *host,
                    FAR const char *path)
{
  snprintf(url, size, "http://%s:%u%s", host, fake_server()->port, path);
  memset(req, 0, sizeof(*req));
  req->method = PNUT_FETCH_GET;
  req->url = url;
  req->agent = AGENT;
  req->hosts = g_hosts;
  req->nhosts = 1;
  req->deadline_ms = 3000;
  req->max_size = 64;
  req->allowed = true;
}

static int start(FAR const struct pnut_fetch_request_s *req)
{
  g_start = now_ms();
  return pnut_fetch_start(g_loop, req, on_done, NULL, &g_fetch);
}

static bool load_file(FAR const char *path, FAR char *buf, size_t size)
{
  ssize_t n;
  int fd;

  fd = open(path, O_RDONLY);
  if (fd < 0)
    {
      return false;
    }

  n = read(fd, buf, size - 1);
  buf[n < 0 ? 0 : n] = '\0';
  close(fd);
  return n >= 0;
}

static void read_file(FAR const char *path, FAR char *buf, size_t size)
{
  assert_true(load_file(path, buf, size));
}

static void write_file(FAR const char *path, FAR const char *text)
{
  int fd;

  fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  assert_true(fd >= 0);
  assert_int_equal(write(fd, text, strlen(text)), (ssize_t)strlen(text));
  close(fd);
}

static bool exists(FAR const char *path)
{
  struct stat st;

  return stat(path, &st) == 0;
}

/* The pieces forgotten, for the next fetch of a test */

static void forget_pieces(void)
{
  g_pieces = 0;
  g_pieces_len = 0;
  g_ends = 0;
}

/* An app's check of a reply that must be a whole JSON object, as a
 * reader fed the pieces does it: a page refused at its first byte, half
 * a reply once there is no more.  It keeps what the two files held at
 * either.
 */

static int on_check(FAR const uint8_t *data, size_t len, FAR void *arg)
{
  char temp[104];
  int ret;

  snprintf(temp, sizeof(temp), "%s.new", g_check_path);
  if (len > 0 && g_pieces_len == 0 && data[0] != '{')
    {
      __atomic_add_fetch(&g_pieces, 1, __ATOMIC_SEQ_CST);
      check(load_file(temp, g_check_new, sizeof(g_check_new)),
            "no new file at the first piece");
      return -EILSEQ;
    }

  ret = on_piece(data, len, arg);
  if (ret == OK && len == 0)
    {
      check(load_file(g_check_path, g_check_old, sizeof(g_check_old)),
            "no old file at the last call");
      check(load_file(temp, g_check_new, sizeof(g_check_new)),
            "no new file at the last call");
      ret = g_pieces_got[g_pieces_len - 1] == '}' ? OK : -ENOMSG;
    }

  return ret;
}

/* Descriptors open: a fetch never freed keeps its client's eventfd */

static int open_fds(void)
{
  FAR struct dirent *d;
  FAR DIR *dir;
  int n = 0;

  dir = opendir("/proc/self/fd");
  assert_non_null(dir);
  while ((d = readdir(dir)) != NULL)
    {
      n += d->d_name[0] != '.';
    }

  closedir(dir);
  return n;
}

static void make_loop(void)
{
  struct pnut_loop_config_s config;

  pnut_loop_defaults(&config);
  config.workers = 1;
  config.stacksize = PNUT_FETCH_STACK;
  assert_int_equal(pnut_loop_create(&config, &g_loop), 0);
}

static int setup(void **state)
{
  make_loop();
  memset(g_answers, 0, sizeof(g_answers));
  g_nanswers = 0;
  g_expect = 0;
  g_fetch = NULL;
  g_cancel_in_done = false;
  g_lookups = 0;
  g_connects = 0;
  g_held = 0;
  g_client = -1;
  g_recv = RECV_FREE;
  g_fsync_ms = 0;
  g_pieces_len = 0;
  g_pieces = 0;
  g_piece_fails = 0;
  g_ends = 0;
  g_piece_ms = 0;
  g_end_ms = 0;
  g_wrong = NULL;
  g_check_path = NULL;
  strcpy(g_check_old, "none");
  strcpy(g_check_new, "none");
  assert_int_equal(pipe(g_hold), 0);
  strcpy(g_dir, "/tmp/pnut-fetch-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  return 0;
}

static int teardown(void **state)
{
  char cmd[64];
  char c = 0;

  /* A lookup or a recv() still held lets the worker go first */

  __atomic_store_n(&g_recv, RECV_FREE, __ATOMIC_SEQ_CST);
  assert_int_equal(write(g_hold[1], &c, 1), 1);
  pnut_loop_destroy(g_loop);
  close(g_hold[0]);
  close(g_hold[1]);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
  assert_int_equal(system(cmd), 0);

  /* The worker is gone: what its calls found */

  if (g_wrong != NULL)
    {
      fail_msg("On the worker: %s", g_wrong);
    }

  return 0;
}

/****************************************************************************
 * Name: test_fetch_memory
 *
 * Description:
 *   A body into memory, handed over with a NUL after it; the request as
 *   the client sends it, the User-Agent the app's.
 ****************************************************************************/

static void test_fetch_memory(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(1);
  struct pnut_fetch_request_s req;
  char agent[32];
  char url[128];

  fake_server_reply(s, 0,
                    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                    "Content-Length: 11\r\n\r\n{\"t\": 4.5}\n");
  fake_server_go(s);

  /* The User-Agent copied: its buffer changed once the fetch started */

  strcpy(agent, AGENT);
  request(&req, url, sizeof(url), "api.example.com", "/v1/forecast?x=1");
  req.agent = agent;
  assert_int_equal(start(&req), 0);
  memset(agent, 'z', sizeof(agent) - 1);
  run(1, 3000);
  fake_server_end(s);

  assert_int_equal(g_nanswers, 1);
  assert_int_equal(g_answers[0].ret, 0);
  assert_int_equal(g_answers[0].status, 200);
  assert_int_equal(g_answers[0].len, 11);
  assert_true(g_answers[0].had_body);
  assert_string_equal(g_answers[0].body, "{\"t\": 4.5}\n");
  assert_string_equal(g_answers[0].type, "application/json");
  assert_non_null(strstr(s->request[0], "GET /v1/forecast?x=1 HTTP/1.1"));
  assert_non_null(strstr(s->request[0], "User-Agent: " AGENT "\r\n"));
}

/****************************************************************************
 * Name: test_fetch_cap
 *
 * Description:
 *   A body of exactly the cap is kept; one byte more fails with -EFBIG,
 *   whether its length is given (refused before its body is read) or not
 *   (chunked: found as it comes).
 ****************************************************************************/

static void test_fetch_cap(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(3);
  struct pnut_fetch_request_s req;
  char url[128];

  fake_server_reply(s, 0,
                    "HTTP/1.1 200 OK\r\nContent-Length: 8\r\n\r\n12345678");
  fake_server_reply(s, 1,
                    "HTTP/1.1 200 OK\r\nContent-Length: 9\r\n\r\n123456789");
  fake_server_reply(s, 2,
                    "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                    "5\r\n12345\r\n4\r\n6789\r\n0\r\n\r\n");
  fake_server_go(s);

  request(&req, url, sizeof(url), "api.example.com", "/");
  req.max_size = 8;
  assert_int_equal(start(&req), 0);
  run(1, 3000);
  assert_int_equal(start(&req), 0);
  run(2, 3000);
  assert_int_equal(start(&req), 0);
  run(3, 3000);
  fake_server_end(s);

  assert_int_equal(g_nanswers, 3);
  assert_int_equal(g_answers[0].ret, 0);
  assert_string_equal(g_answers[0].body, "12345678");
  assert_int_equal(g_answers[1].ret, -EFBIG);
  assert_false(g_answers[1].had_body);
  assert_int_equal(g_answers[1].len, 0);
  assert_int_equal(g_answers[2].ret, -EFBIG);
  assert_false(g_answers[2].had_body);

  /* Chunked, with a Content-Length too, which means nothing: one smaller
   * than the body (the body's memory is not sized by it), one over the
   * cap
   */

  s = fake_server_new(2);
  fake_server_reply(s, 0,
                    "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n"
                    "Content-Length: 2\r\n\r\n"
                    "4\r\n1234\r\n3\r\n567\r\n0\r\n\r\n");
  fake_server_reply(s, 1,
                    "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n"
                    "Content-Length: 999\r\n\r\n2\r\nok\r\n0\r\n\r\n");
  fake_server_go(s);
  request(&req, url, sizeof(url), "api.example.com", "/");
  req.max_size = 8;
  assert_int_equal(start(&req), 0);
  run(4, 3000);
  assert_int_equal(start(&req), 0);
  run(5, 3000);
  fake_server_end(s);

  assert_int_equal(g_answers[3].ret, 0);
  assert_string_equal(g_answers[3].body, "1234567");
  assert_int_equal(g_answers[4].ret, 0);
  assert_string_equal(g_answers[4].body, "ok");
}

/****************************************************************************
 * Name: test_fetch_status
 *
 * Description:
 *   A status other than 2xx fails with -EBADMSG, its status given, its
 *   body not kept.
 ****************************************************************************/

static void test_fetch_status(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(1);
  struct pnut_fetch_request_s req;
  char url[128];

  fake_server_reply(s, 0,
                    "HTTP/1.1 404 Not Found\r\nContent-Length: 4\r\n\r\n"
                    "gone");
  fake_server_go(s);

  request(&req, url, sizeof(url), "api.example.com", "/none");
  assert_int_equal(start(&req), 0);
  run(1, 3000);
  fake_server_end(s);

  assert_int_equal(g_answers[0].ret, -EBADMSG);
  assert_int_equal(g_answers[0].status, 404);
  assert_false(g_answers[0].had_body);
}

/****************************************************************************
 * Name: test_fetch_hosts
 *
 * Description:
 *   A URL to a host the manifest does not name is refused at once, nothing
 *   looked up; a redirect to one fails with -EPERM, nothing sent to it; a
 *   redirect to a name under a named domain is followed, without the
 *   request's own headers, another host being another origin; https://,
 *   the URL's or a redirect's, is refused (plain HTTP until apps have
 *   TLS).
 ****************************************************************************/

static void test_fetch_hosts(void **state)
{
  static const char *const key[] =
  {
    "X-Key: made-up"
  };

  FAR struct fake_server_s *s = fake_server_new(4);
  struct pnut_fetch_request_s req;
  char url[128];

  fake_server_reply(s, 0,
                    "HTTP/1.1 302 Found\r\n"
                    "Location: http://other.example.net:%u/x\r\n\r\n",
                    s->port);
  fake_server_reply(s, 1,
                    "HTTP/1.1 301 Moved\r\n"
                    "Location: http://cdn.example.com:%u/y\r\n\r\n",
                    s->port);
  fake_server_reply(s, 2,
                    "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok");
  fake_server_reply(s, 3,
                    "HTTP/1.1 302 Found\r\n"
                    "Location: https://api.example.com/z\r\n\r\n");
  fake_server_go(s);

  request(&req, url, sizeof(url), "other.example.net", "/");
  assert_int_equal(start(&req), -EPERM);
  assert_int_equal(g_lookups, 0);

  request(&req, url, sizeof(url), "badexample.com", "/");
  assert_int_equal(start(&req), -EPERM);

  request(&req, url, sizeof(url), "api.example.com", "/");
  req.nhosts = 0;
  assert_int_equal(start(&req), -EPERM);

  /* The redirect elsewhere: one lookup, one request */

  request(&req, url, sizeof(url), "api.example.com", "/a");
  assert_int_equal(start(&req), 0);
  run(1, 3000);
  assert_int_equal(g_answers[0].ret, -EPERM);
  assert_int_equal(g_lookups, 1);
  assert_int_equal(g_connects, 1);

  request(&req, url, sizeof(url), "api.example.com", "/b");
  req.headers = key;
  req.nheaders = 1;
  assert_int_equal(start(&req), 0);
  run(2, 3000);
  assert_int_equal(g_answers[1].ret, 0);
  assert_int_equal(g_answers[1].redirects, 1);
  assert_string_equal(g_answers[1].body, "ok");

  request(&req, url, sizeof(url), "api.example.com", "/c");
  assert_int_equal(start(&req), 0);
  run(3, 3000);
  assert_int_equal(g_answers[2].ret, -EPROTONOSUPPORT);
  fake_server_end(s);

  assert_non_null(strstr(s->request[0], "GET /a "));
  assert_non_null(strstr(s->request[1], "GET /b "));
  assert_non_null(strstr(s->request[1], "X-Key: made-up\r\n"));
  assert_non_null(strstr(s->request[2], "GET /y "));
  assert_null(strstr(s->request[2], "X-Key"));
  assert_non_null(strstr(s->request[2], "Host: cdn.example.com:"));
  assert_non_null(strstr(s->request[3], "GET /c "));

  req.url = "https://api.example.com/";
  assert_int_equal(start(&req), -EPROTONOSUPPORT);
}

/****************************************************************************
 * Name: test_fetch_not_allowed
 *
 * Description:
 *   Until the owner allowed the app the internet (RFC 0015), a fetch is
 *   refused with -EACCES at once: no lookup, no connection, nothing sent,
 *   whatever else the request says (a host not listed, a bad deadline).
 *   Allowed, the same request goes out.
 ****************************************************************************/

static void test_fetch_not_allowed(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(1);
  struct pnut_fetch_request_s req;
  char url[128];

  fake_server_reply(s, 0,
                    "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok");
  fake_server_go(s);

  request(&req, url, sizeof(url), "api.example.com", "/a");
  req.allowed = false;
  assert_int_equal(start(&req), -EACCES);
  req.nhosts = 0;
  assert_int_equal(start(&req), -EACCES);
  req.deadline_ms = 0;
  assert_int_equal(start(&req), -EACCES);
  assert_int_equal(g_lookups, 0);
  assert_int_equal(g_connects, 0);
  assert_int_equal(g_nanswers, 0);

  request(&req, url, sizeof(url), "api.example.com", "/a");
  assert_int_equal(start(&req), 0);
  run(1, 3000);
  fake_server_end(s);
  assert_int_equal(g_answers[0].ret, 0);
  assert_string_equal(g_answers[0].body, "ok");
  assert_int_equal(g_lookups, 1);
  assert_non_null(strstr(s->request[0], "GET /a "));
}

/****************************************************************************
 * Name: test_fetch_deadline
 *
 * Description:
 *   A body that keeps coming, a byte at a time, each in time: the whole
 *   fetch's deadline answers -ETIMEDOUT when it passes, and the worker is
 *   free again soon after for the next fetch; and a server that never
 *   answers.
 ****************************************************************************/

static void test_fetch_deadline(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(2);
  struct pnut_fetch_request_s req;
  char url[128];

  /* Written a byte a millisecond: some 4 s in all */

  fake_server_reply(s, 0,
                    "HTTP/1.1 200 OK\r\nContent-Length: 4000\r\n\r\n");
  memset(s->reply[0] + s->len[0], 'x', 4000);
  s->len[0] += 4000;
  s->piece = 1;
  fake_server_reply(s, 1,
                    "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok");
  fake_server_go(s);

  request(&req, url, sizeof(url), "api.example.com", "/slow");
  req.deadline_ms = 300;
  req.max_size = 8000;
  assert_int_equal(start(&req), 0);
  run(1, 3000);
  assert_int_equal(g_answers[0].ret, -ETIMEDOUT);
  assert_true(g_answers[0].at >= 290);
  assert_true(g_answers[0].at < 600);
  assert_false(g_answers[0].had_body);

  /* The next fetch, queued behind the stopped one */

  request(&req, url, sizeof(url), "api.example.com", "/next");
  assert_int_equal(start(&req), 0);
  run(2, 3000);
  fake_server_end(s);
  assert_int_equal(g_answers[1].ret, 0);
  assert_string_equal(g_answers[1].body, "ok");
  assert_true(g_answers[1].at < 1000);

  /* A server that never answers */

  s = fake_server_new(1);
  s->silent[0] = true;
  fake_server_go(s);
  request(&req, url, sizeof(url), "api.example.com", "/silent");
  req.deadline_ms = 300;
  assert_int_equal(start(&req), 0);
  run(3, 3000);
  fake_server_end(s);
  assert_int_equal(g_answers[2].ret, -ETIMEDOUT);

  /* Its worker done, and the fetch freed, with no answer more */

  run(4, 300);
  assert_int_equal(g_nanswers, 3);
  assert_true(g_answers[2].at >= 290);
  assert_true(g_answers[2].at < 600);
}

/****************************************************************************
 * Name: test_fetch_deadline_unrun
 *
 * Description:
 *   The worker keeps to the deadline by itself, while no loop runs to stop
 *   it (one stopping, say): a body trickling into a file past it ends
 *   there, the file beside the old one removed, not when the server is
 *   done some 4 s later.
 ****************************************************************************/

static void test_fetch_deadline_unrun(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(1);
  struct pnut_fetch_request_s req;
  struct timespec ts;
  char path[96];
  char temp[104];
  char url[128];

  fake_server_reply(s, 0,
                    "HTTP/1.1 200 OK\r\nContent-Length: 4000\r\n\r\n");
  memset(s->reply[0] + s->len[0], 'x', 4000);
  s->len[0] += 4000;
  s->piece = 1;
  fake_server_go(s);

  snprintf(path, sizeof(path), "%s/place-1", g_dir);
  snprintf(temp, sizeof(temp), "%s.new", path);
  request(&req, url, sizeof(url), "api.example.com", "/slow");
  req.deadline_ms = 300;
  req.max_size = 8000;
  req.path = path;
  assert_int_equal(start(&req), 0);

  /* No loop for 1.2 s: the worker alone has stopped, its file gone */

  ts.tv_sec = 1;
  ts.tv_nsec = 200000000;
  nanosleep(&ts, NULL);
  assert_false(exists(temp));
  assert_false(exists(path));

  run(1, 3000);
  fake_server_end(s);
  assert_int_equal(g_answers[0].ret, -ETIMEDOUT);
}

/****************************************************************************
 * Name: test_fetch_deadline_alone
 *
 * Description:
 *   The worker keeps to the deadline through the whole get, with no loop
 *   to stop it: the loop destroyed at once waits no longer than the
 *   deadline for headers that come a byte a millisecond, each in time,
 *   nor for a chain of redirects, each in time; and a flush that ends
 *   past the deadline renames nothing.
 ****************************************************************************/

static void destroy_timed(int64_t most)
{
  int64_t t;

  /* The worker has the fetch: it has connected (from 0) */

  wait_for(&g_connects, 1);

  t = now_ms();

  pnut_loop_destroy(g_loop);
  g_loop = NULL;
  t = now_ms() - t;
  assert_true(t < most);
  make_loop();
}

static void test_fetch_deadline_alone(void **state)
{
  FAR struct fake_server_s *s;
  struct pnut_fetch_request_s req;
  char pad[3001];
  char path[96];
  char temp[104];
  char url[128];
  int i;

  /* Some 3 s of headers */

  memset(pad, 'p', 3000);
  pad[3000] = '\0';
  s = fake_server_new(1);
  fake_server_reply(s, 0, "HTTP/1.1 200 OK\r\nX-Pad: %s\r\n"
                    "Content-Length: 2\r\n\r\nok", pad);
  s->piece = 1;
  fake_server_go(s);
  request(&req, url, sizeof(url), "api.example.com", "/slow");
  req.deadline_ms = 300;
  __atomic_store_n(&g_connects, 0, __ATOMIC_SEQ_CST);
  assert_int_equal(start(&req), 0);
  destroy_timed(1000);
  fake_server_end(s);

  /* Four answers of some 400 ms each, redirected in turn */

  s = fake_server_new(4);
  for (i = 0; i < 4; i++)
    {
      fake_server_reply(s, i, "HTTP/1.1 302 Found\r\nLocation: /%d\r\n"
                        "X-Pad: %s\r\nContent-Length: 0\r\n\r\n",
                        i + 1, pad + 3000 - 400);
    }

  s->piece = 1;
  fake_server_go(s);
  request(&req, url, sizeof(url), "api.example.com", "/0");
  req.deadline_ms = 600;
  __atomic_store_n(&g_connects, 0, __ATOMIC_SEQ_CST);
  assert_int_equal(start(&req), 0);
  destroy_timed(1300);
  fake_server_end(s);

  /* A flush of 600 ms past a deadline of 300 */

  s = fake_server_new(1);
  fake_server_reply(s, 0, "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n"
                    "ok");
  fake_server_go(s);
  snprintf(path, sizeof(path), "%s/place-1", g_dir);
  snprintf(temp, sizeof(temp), "%s.new", path);
  request(&req, url, sizeof(url), "api.example.com", "/flush");
  req.deadline_ms = 300;
  req.path = path;
  __atomic_store_n(&g_fsync_ms, 600, __ATOMIC_SEQ_CST);
  __atomic_store_n(&g_connects, 0, __ATOMIC_SEQ_CST);
  assert_int_equal(start(&req), 0);
  destroy_timed(1500);
  fake_server_end(s);
  assert_false(exists(path));
  assert_false(exists(temp));
  assert_int_equal(g_nanswers, 0);
}

/****************************************************************************
 * Name: test_fetch_lookup_hangs
 *
 * Description:
 *   A lookup that hangs: the fetch is answered -ETIMEDOUT at its deadline
 *   all the same, and so is a fetch queued behind it, which never ran.
 *   Once the lookup returns, the stopped fetch connects to nothing, and
 *   neither is answered again; the worker then takes the next fetch.
 ****************************************************************************/

static void test_fetch_lookup_hangs(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(1);
  struct pnut_fetch_request_s req;
  char url[128];
  char c = 0;

  fake_server_reply(s, 0,
                    "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok");
  fake_server_go(s);

  request(&req, url, sizeof(url), HANG_HOST, "/");
  req.deadline_ms = 300;
  assert_int_equal(start(&req), 0);
  request(&req, url, sizeof(url), "api.example.com", "/queued");
  req.deadline_ms = 400;
  assert_int_equal(pnut_fetch_start(g_loop, &req, on_done, NULL, NULL), 0);
  run(2, 3000);

  assert_int_equal(g_nanswers, 2);
  assert_int_equal(g_answers[0].ret, -ETIMEDOUT);
  assert_true(g_answers[0].at >= 290 && g_answers[0].at < 600);
  assert_int_equal(g_answers[1].ret, -ETIMEDOUT);
  assert_true(g_answers[1].at >= 390 && g_answers[1].at < 700);
  assert_int_equal(__atomic_load_n(&g_held, __ATOMIC_SEQ_CST), 1);

  /* The lookup returns: nothing connected, nothing answered */

  assert_int_equal(write(g_hold[1], &c, 1), 1);
  run(3, 500);
  assert_int_equal(g_nanswers, 2);
  assert_int_equal(__atomic_load_n(&g_connects, __ATOMIC_SEQ_CST), 0);
  assert_int_equal(__atomic_load_n(&g_lookups, __ATOMIC_SEQ_CST), 1);

  request(&req, url, sizeof(url), "api.example.com", "/after");
  assert_int_equal(start(&req), 0);
  run(3, 3000);
  fake_server_end(s);
  assert_int_equal(g_answers[2].ret, 0);
  assert_non_null(strstr(s->request[0], "GET /after "));
}

/****************************************************************************
 * Name: test_fetch_file
 *
 * Description:
 *   A body into a file: its folders made, the old file replaced whole,
 *   nothing left beside it.
 ****************************************************************************/

static void test_fetch_file(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(1);
  struct pnut_fetch_request_s req;
  char path[96];
  char temp[104];
  char url[128];
  char got[64];

  fake_server_reply(s, 0,
                    "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                    "3\r\nnew\r\n5\r\n data\r\n0\r\n\r\n");
  fake_server_go(s);

  snprintf(path, sizeof(path), "%s/app/data/place-1", g_dir);
  snprintf(temp, sizeof(temp), "%s.new", path);
  request(&req, url, sizeof(url), "api.example.com", "/");
  req.path = path;
  assert_int_equal(start(&req), 0);
  run(1, 3000);
  fake_server_end(s);

  assert_int_equal(g_answers[0].ret, 0);
  assert_int_equal(g_answers[0].len, 8);
  assert_false(g_answers[0].had_body);
  read_file(path, got, sizeof(got));
  assert_string_equal(got, "new data");
  assert_false(exists(temp));
}

/****************************************************************************
 * Name: test_fetch_file_kept
 *
 * Description:
 *   A fetch into a file that fails leaves the last good file as it was,
 *   and nothing beside it: a body cut short, one over the cap, a status
 *   not 2xx, the deadline passing mid-body, a cancel mid-body.
 ****************************************************************************/

static void test_fetch_file_kept(void **state)
{
  static const uint8_t block[] = "partial ";
  FAR struct fake_server_s *s = fake_server_new(5);
  struct pnut_fetch_request_s req;
  FAR struct pnut_timer_s *timer;
  char path[96];
  char temp[104];
  char url[128];
  char got[64];

  fake_server_reply(s, 0,
                    "HTTP/1.1 200 OK\r\nContent-Length: 20\r\n\r\nshort");
  fake_server_reply(s, 1,
                    "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                    "40\r\n");
  fake_server_body(s, 1, block, 8, 8, 0);
  fake_server_reply(s, 2,
                    "HTTP/1.1 500 Oops\r\nContent-Length: 4\r\n\r\nfail");
  fake_server_reply(s, 3,
                    "HTTP/1.1 200 OK\r\nContent-Length: 64\r\n\r\n");
  fake_server_body(s, 3, block, 8, 8, 2);
  fake_server_reply(s, 4,
                    "HTTP/1.1 200 OK\r\nContent-Length: 64\r\n\r\n");
  fake_server_body(s, 4, block, 8, 8, 2);
  fake_server_go(s);

  snprintf(path, sizeof(path), "%s/place-1", g_dir);
  snprintf(temp, sizeof(temp), "%s.new", path);
  write_file(path, "last good");

  request(&req, url, sizeof(url), "api.example.com", "/");
  req.path = path;
  req.max_size = 32;
  assert_int_equal(start(&req), 0);
  run(1, 3000);
  assert_int_equal(g_answers[0].ret, -EIO);

  assert_int_equal(start(&req), 0);
  run(2, 3000);
  assert_int_equal(g_answers[1].ret, -EFBIG);

  assert_int_equal(start(&req), 0);
  run(3, 3000);
  assert_int_equal(g_answers[2].ret, -EBADMSG);
  assert_int_equal(g_answers[2].status, 500);

  /* Two blocks come, then nothing until the client goes */

  req.max_size = 64;
  req.deadline_ms = 300;
  assert_int_equal(start(&req), 0);
  run(4, 3000);
  assert_int_equal(g_answers[3].ret, -ETIMEDOUT);

  /* The same, cancelled at 100 ms: never answered */

  req.deadline_ms = 3000;
  assert_int_equal(start(&req), 0);
  assert_int_equal(pnut_timer_start(g_loop, 100, 0, on_stop, NULL,
                                    &timer), 0);
  assert_int_equal(pnut_loop_run(g_loop), 0);
  pnut_fetch_cancel(g_fetch);
  run(5, 500);
  assert_int_equal(g_nanswers, 4);
  fake_server_end(s);

  read_file(path, got, sizeof(got));
  assert_string_equal(got, "last good");
  assert_false(exists(temp));
}

/****************************************************************************
 * Name: test_fetch_file_late
 *
 * Description:
 *   A body read whole, but its flush ending past the deadline: the app is
 *   answered -ETIMEDOUT at the deadline, and the worker then renames
 *   nothing over the last good file, nor answers again.
 ****************************************************************************/

static void test_fetch_file_late(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(1);
  struct pnut_fetch_request_s req;
  char path[96];
  char temp[104];
  char url[128];
  char got[64];

  fake_server_reply(s, 0,
                    "HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nnew");
  fake_server_go(s);

  snprintf(path, sizeof(path), "%s/place-1", g_dir);
  snprintf(temp, sizeof(temp), "%s.new", path);
  write_file(path, "last good");

  g_fsync_ms = 1500;
  request(&req, url, sizeof(url), "api.example.com", "/");
  req.path = path;
  req.deadline_ms = 200;
  assert_int_equal(start(&req), 0);
  run(1, 3000);
  assert_int_equal(g_answers[0].ret, -ETIMEDOUT);
  assert_true(g_answers[0].at < 1000);

  /* The flush ends: nothing more */

  run(2, 1600);
  fake_server_end(s);
  assert_int_equal(g_nanswers, 1);
  read_file(path, got, sizeof(got));
  assert_string_equal(got, "last good");
  assert_false(exists(temp));
}

/****************************************************************************
 * Name: test_fetch_cancel
 *
 * Description:
 *   A cancel returns at once, the fetch is never answered, and the worker
 *   is free soon after; a cancel from the fetch's own callback does
 *   nothing.
 ****************************************************************************/

static void test_fetch_cancel(void **state)
{
  static const uint8_t block[] = "partial ";
  FAR struct fake_server_s *s = fake_server_new(2);
  struct pnut_fetch_request_s req;
  FAR struct pnut_timer_s *timer;
  char url[128];
  int64_t t;

  /* A block of the body, then nothing until the client goes; then the
   * next connection's answer
   */

  fake_server_reply(s, 0,
                    "HTTP/1.1 200 OK\r\nContent-Length: 64\r\n\r\n");
  fake_server_body(s, 0, block, 8, 8, 1);
  fake_server_reply(s, 1,
                    "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok");
  fake_server_go(s);

  request(&req, url, sizeof(url), "api.example.com", "/first");
  assert_int_equal(start(&req), 0);
  assert_int_equal(pnut_timer_start(g_loop, 100, 0, on_stop, NULL,
                                    &timer), 0);
  assert_int_equal(pnut_loop_run(g_loop), 0);

  t = now_ms();
  pnut_fetch_cancel(g_fetch);
  assert_true(now_ms() - t < 200);
  run(1, 300);
  assert_int_equal(g_nanswers, 0);

  /* The next, cancelled in its own callback once answered: the worker
   * was free for it, the cancelled fetch's wait stopped at once
   */

  request(&req, url, sizeof(url), "api.example.com", "/next");
  g_cancel_in_done = true;
  assert_int_equal(start(&req), 0);
  run(1, 3000);
  fake_server_end(s);
  assert_int_equal(g_nanswers, 1);
  assert_int_equal(g_answers[0].ret, 0);
  assert_string_equal(g_answers[0].body, "ok");
  assert_true(g_answers[0].at < 1000);
  assert_non_null(strstr(s->request[1], "GET /next "));
}

/****************************************************************************
 * Name: test_fetch_dropped
 *
 * Description:
 *   The loop destroyed with fetches not handed back, as when an app stops:
 *   one cancelled while it waits for a server, one queued behind it.  Both
 *   are freed, their clients' descriptors closed, and neither is answered.
 ****************************************************************************/

static void test_fetch_dropped(void **state)
{
  FAR struct fake_server_s *s;
  struct pnut_fetch_request_s req;
  char url[128];
  int fds;

  /* A loop and a server of their own, the descriptors counted from
   * before them
   */

  pnut_loop_destroy(g_loop);
  g_loop = NULL;
  fds = open_fds();
  make_loop();
  s = fake_server_new(2);
  s->silent[0] = true;
  s->silent[1] = true;
  fake_server_go(s);

  request(&req, url, sizeof(url), "api.example.com", "/silent");
  assert_int_equal(start(&req), 0);
  request(&req, url, sizeof(url), "api.example.com", "/queued");
  assert_int_equal(pnut_fetch_start(g_loop, &req, on_done, NULL, NULL), 0);

  /* The worker has the first: it has connected */

  wait_for(&g_connects, 1);

  assert_int_equal(__atomic_load_n(&g_connects, __ATOMIC_SEQ_CST), 1);

  pnut_fetch_cancel(g_fetch);
  pnut_loop_destroy(g_loop);
  g_loop = NULL;
  fake_server_end(s);
  assert_int_equal(open_fds(), fds);
  assert_int_equal(g_nanswers, 0);

  /* Another loop, for the teardown */

  make_loop();
}

/****************************************************************************
 * Name: test_fetch_headers
 *
 * Description:
 *   The request's own headers, sent after the User-Agent; those refused:
 *   one the client sets, one that changes how the body comes, a name
 *   that is not a token, a line in a value, too many bytes; a User-Agent
 *   with a line in it.
 ****************************************************************************/

static void test_fetch_headers(void **state)
{
  static const char *const good[] =
  {
    "X-Api-Key: made-up", "Accept-Language:pl"
  };

  static const char *const bad[] =
  {
    "Host: elsewhere.example.com", "host:x", "Accept-Encoding: gzip",
    "Transfer-Encoding: chunked", "NoColon", ": empty", "X Y: z",
    "X-A: b\r\nX-B: c", "X-A: b\n"
  };

  FAR struct fake_server_s *s = fake_server_new(1);
  struct pnut_fetch_request_s req;
  FAR const char *one[1];
  char longer[PNUT_FETCH_HEADERS_MAX];
  char url[128];
  size_t i;

  fake_server_reply(s, 0,
                    "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok");
  fake_server_go(s);

  request(&req, url, sizeof(url), "api.example.com", "/h");
  req.headers = good;
  req.nheaders = 2;
  assert_int_equal(start(&req), 0);
  run(1, 3000);
  fake_server_end(s);
  assert_int_equal(g_answers[0].ret, 0);
  assert_non_null(strstr(s->request[0], "User-Agent: " AGENT "\r\n"
                         "X-Api-Key: made-up\r\nAccept-Language:pl\r\n"
                         "Accept: */*\r\n"));

  for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
    {
      request(&req, url, sizeof(url), "api.example.com", "/h");
      one[0] = bad[i];
      req.headers = one;
      req.nheaders = 1;
      assert_int_equal(start(&req), -EINVAL);
    }

  /* Within the bytes, and past them with its CR LF */

  memset(longer, 'v', sizeof(longer) - 3);
  memcpy(longer, "X-Pad: ", 7);
  longer[sizeof(longer) - 3] = '\0';
  request(&req, url, sizeof(url), "api.example.com", "/h");
  one[0] = longer;
  req.headers = one;
  req.nheaders = 1;
  assert_int_equal(start(&req), 0);
  pnut_fetch_cancel(g_fetch);
  longer[sizeof(longer) - 3] = 'v';
  longer[sizeof(longer) - 2] = '\0';
  assert_int_equal(start(&req), -EINVAL);

  request(&req, url, sizeof(url), "api.example.com", "/h");
  req.nheaders = 1;
  assert_int_equal(start(&req), -EINVAL);

  request(&req, url, sizeof(url), "api.example.com", "/h");
  req.agent = "pnut-test\r\nX-Extra: 1";
  assert_int_equal(start(&req), -EINVAL);

  run(2, 300);
  assert_int_equal(g_nanswers, 1);
}

/****************************************************************************
 * Name: test_fetch_pieces
 *
 * Description:
 *   The body in pieces, on the worker, in order, none kept: whole, a call
 *   with none after the last; ended by a piece that fails; the cap over
 *   them all, with and without a length; and none after a cancel.  Only
 *   the whole body has the last call.
 ****************************************************************************/

static void test_fetch_pieces(void **state)
{
  static const uint8_t block[] = "abcdefgh";
  FAR struct fake_server_s *s = fake_server_new(5);
  struct pnut_fetch_request_s req;
  FAR struct pnut_timer_s *timer;
  char body[2001];
  char url[128];
  int pieces;
  int i;

  for (i = 0; i < 2000; i++)
    {
      body[i] = 'a' + i % 26;
    }

  body[2000] = '\0';
  fake_server_reply(s, 0, "HTTP/1.1 200 OK\r\nContent-Length: 2000\r\n"
                    "\r\n%s", body);
  fake_server_reply(s, 1, "HTTP/1.1 200 OK\r\nContent-Length: 2000\r\n"
                    "\r\n%s", body);
  fake_server_reply(s, 2, "HTTP/1.1 200 OK\r\nContent-Length: 2000\r\n"
                    "\r\n%s", body);
  fake_server_reply(s, 3, "HTTP/1.0 200 OK\r\n\r\n%s", body);
  fake_server_reply(s, 4, "HTTP/1.1 200 OK\r\nContent-Length: 512\r\n"
                    "\r\n");
  fake_server_body(s, 4, block, 8, 64, 4);
  fake_server_go(s);

  /* Whole, in pieces of 512 bytes at most */

  request(&req, url, sizeof(url), "api.example.com", "/p");
  req.max_size = 4096;
  req.piece = on_piece;
  assert_int_equal(start(&req), 0);
  run(1, 3000);
  assert_int_equal(g_answers[0].ret, 0);
  assert_false(g_answers[0].had_body);
  assert_int_equal(g_answers[0].len, 2000);
  assert_int_equal(g_pieces_len, 2000);
  assert_memory_equal(g_pieces_got, body, 2000);
  assert_true(g_pieces >= 4);
  assert_int_equal(g_ends, 1);
  assert_false(pthread_equal(g_piece_thread, pthread_self()));

  /* The second piece fails: its error, nothing more */

  forget_pieces();
  g_piece_fails = 2;
  assert_int_equal(start(&req), 0);
  run(2, 3000);
  assert_int_equal(g_answers[1].ret, -EILSEQ);
  assert_int_equal(g_pieces, 2);
  g_piece_fails = 0;

  /* The cap: a length over it, no piece; no length, pieces up to it */

  forget_pieces();
  req.max_size = 1000;
  assert_int_equal(start(&req), 0);
  run(3, 3000);
  assert_int_equal(g_answers[2].ret, -EFBIG);
  assert_int_equal(g_pieces, 0);
  assert_int_equal(start(&req), 0);
  run(4, 3000);
  assert_int_equal(g_answers[3].ret, -EFBIG);
  assert_int_equal(g_pieces_len, 1000);

  /* Cancelled with pieces coming: none after the cancel returns */

  forget_pieces();
  req.max_size = 4096;
  assert_int_equal(start(&req), 0);
  assert_int_equal(pnut_timer_start(g_loop, 150, 0, on_stop, NULL,
                                    &timer), 0);
  assert_int_equal(pnut_loop_run(g_loop), 0);
  assert_true(__atomic_load_n(&g_pieces, __ATOMIC_SEQ_CST) >= 1);
  pnut_fetch_cancel(g_fetch);
  pieces = __atomic_load_n(&g_pieces, __ATOMIC_SEQ_CST);
  fake_server_open(s);
  run(5, 300);
  fake_server_end(s);
  assert_int_equal(__atomic_load_n(&g_pieces, __ATOMIC_SEQ_CST), pieces);
  assert_int_equal(g_ends, 0);
  assert_int_equal(g_nanswers, 4);
}

/****************************************************************************
 * Name: test_fetch_pieces_stopped
 *
 * Description:
 *   A fetch stopped while its worker has read a piece, or the body's end,
 *   and not yet handed it over: it never does.  Whether the app cancelled
 *   it, and may have freed what the handler writes to, or its deadline
 *   passed with no loop to stop it.  A cancel during a piece's call comes
 *   back once the call has, and no call follows.
 ****************************************************************************/

static void test_fetch_pieces_stopped(void **state)
{
  static const uint8_t block[] = "{}";
  FAR struct fake_server_s *s = fake_server_new(5);
  struct pnut_fetch_request_s req;
  char url[128];
  bool cancel;
  int calls;
  int i;

  /* A piece, then at the gate: another, or the server closing, the end of
   * a body of no length.  The last has no gate.
   */

  for (i = 0; i < 2; i++)
    {
      fake_server_reply(s, i,
                        "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\n");
      fake_server_body(s, i, block, 2, 2, 1);
      fake_server_reply(s, 2 + i, "HTTP/1.0 200 OK\r\n\r\n{}");
      fake_server_body(s, 2 + i, block, 0, 2, 1);
    }

  fake_server_reply(s, 4,
                    "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n{}");
  fake_server_go(s);

  request(&req, url, sizeof(url), "api.example.com", "/h");
  req.piece = on_piece;

  for (i = 0; i < 4; i++)
    {
      cancel = i % 2 == 0;
      forget_pieces();
      req.deadline_ms = cancel ? 3000 : 800;
      assert_int_equal(start(&req), 0);
      wait_for(&g_pieces, 1);
      __atomic_store_n(&g_recv, RECV_ARMED, __ATOMIC_SEQ_CST);
      fake_server_open(s);
      wait_for(&g_recv, RECV_HELD);
      if (cancel)
        {
          pnut_fetch_cancel(g_fetch);
        }
      else
        {
          while (now_ms() - g_start < 850)
            {
              sleep_ms(10);
            }
        }

      /* The worker goes on, and has ended once the loop is destroyed */

      __atomic_store_n(&g_recv, RECV_FREE, __ATOMIC_SEQ_CST);
      pnut_loop_destroy(g_loop);
      g_loop = NULL;
      make_loop();
      assert_int_equal(g_pieces, 1);
      assert_int_equal(g_ends, 0);
    }

  /* Cancelled in a piece's call.  Another may begin before the cancel has
   * the lock (the computer's mutex, unlike NuttX's, is not handed to the
   * one waiting), but none is under way once it returns, nor after
   */

  forget_pieces();
  g_piece_ms = 300;
  req.deadline_ms = 3000;
  assert_int_equal(start(&req), 0);
  wait_for(&g_pieces, 1);
  pnut_fetch_cancel(g_fetch);
  assert_int_equal(__atomic_load_n(&g_in_piece, __ATOMIC_SEQ_CST), 0);
  calls = g_pieces + g_ends;
  run(1, 300);
  fake_server_end(s);
  assert_int_equal(g_pieces + g_ends, calls);
  assert_int_equal(g_nanswers, 0);
}

/****************************************************************************
 * Name: test_fetch_empty
 *
 * Description:
 *   A 2xx answer with no body is never an answer: -ENODATA, its status
 *   given, into memory, into a file (the last good one kept, nothing
 *   beside it) and in pieces (none, and no last call); whether its length
 *   is 0, its only chunk the last, the server closes at once, or it is a
 *   204.  An empty error page is still its status's -EBADMSG.
 ****************************************************************************/

static void test_fetch_empty(void **state)
{
  FAR struct fake_server_s *s;
  struct pnut_fetch_request_s req;
  char path[96];
  char temp[104];
  char url[128];
  char got[64];
  int way;
  int i;

  snprintf(path, sizeof(path), "%s/place-1", g_dir);
  snprintf(temp, sizeof(temp), "%s.new", path);
  write_file(path, "last good");

  for (way = 0; way < 3; way++)
    {
      s = fake_server_new(5);
      fake_server_reply(s, 0,
                        "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n");
      fake_server_reply(s, 1,
                        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n"
                        "\r\n0\r\n\r\n");
      fake_server_reply(s, 2, "HTTP/1.0 200 OK\r\n\r\n");
      fake_server_reply(s, 3, "HTTP/1.1 204 No Content\r\n\r\n");
      fake_server_reply(s, 4,
                        "HTTP/1.1 503 Busy\r\nContent-Length: 0\r\n\r\n");
      fake_server_go(s);

      request(&req, url, sizeof(url), "api.example.com", "/empty");
      req.path = way == 1 ? path : NULL;
      req.piece = way == 2 ? on_piece : NULL;
      g_nanswers = 0;
      for (i = 0; i < 5; i++)
        {
          assert_int_equal(start(&req), 0);
          run(i + 1, 3000);
          assert_int_equal(g_answers[i].ret, i < 4 ? -ENODATA : -EBADMSG);
          assert_int_equal(g_answers[i].len, 0);
          assert_false(g_answers[i].had_body);
          assert_false(exists(temp));
        }

      fake_server_end(s);
      assert_int_equal(g_answers[2].status, 200);
      assert_int_equal(g_answers[3].status, 204);
      assert_int_equal(g_answers[4].status, 503);
    }

  assert_int_equal(g_pieces, 0);
  assert_int_equal(g_ends, 0);
  read_file(path, got, sizeof(got));
  assert_string_equal(got, "last good");
}

/****************************************************************************
 * Name: test_fetch_cut
 *
 * Description:
 *   A body that can be told was cut short fails with -EIO, into memory,
 *   into a file (the last good one kept, nothing beside it) and in pieces
 *   (no last call): fewer bytes than its length, none of them (not an
 *   empty body, which was said to be so), and chunks without the last,
 *   cut in one or after it.  One with neither, ended by the server's
 *   close, cannot be told: answered as whole.
 ****************************************************************************/

static void test_fetch_cut(void **state)
{
  FAR struct fake_server_s *s;
  struct pnut_fetch_request_s req;
  char path[96];
  char temp[104];
  char url[128];
  char got[64];
  int way;
  int i;

  snprintf(path, sizeof(path), "%s/place-1", g_dir);
  snprintf(temp, sizeof(temp), "%s.new", path);
  write_file(path, "last good");

  for (way = 0; way < 3; way++)
    {
      s = fake_server_new(5);
      fake_server_reply(s, 0,
                        "HTTP/1.1 200 OK\r\nContent-Length: 20\r\n\r\n"
                        "{\"half\":");
      fake_server_reply(s, 1,
                        "HTTP/1.1 200 OK\r\nContent-Length: 20\r\n\r\n");
      fake_server_reply(s, 2,
                        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n"
                        "\r\n14\r\n{\"half\":");
      fake_server_reply(s, 3,
                        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n"
                        "\r\n8\r\n{\"half\":\r\n");
      fake_server_reply(s, 4, "HTTP/1.0 200 OK\r\n\r\n{\"half\":");
      fake_server_go(s);

      request(&req, url, sizeof(url), "api.example.com", "/cut");
      req.path = way == 1 ? path : NULL;
      req.piece = way == 2 ? on_piece : NULL;
      g_nanswers = 0;
      for (i = 0; i < 4; i++)
        {
          assert_int_equal(start(&req), 0);
          run(i + 1, 3000);
          assert_int_equal(g_answers[i].ret, -EIO);
          assert_int_equal(g_answers[i].status, 200);
          assert_false(g_answers[i].had_body);
          assert_false(exists(temp));
          assert_int_equal(g_ends, 0);
        }

      read_file(path, got, sizeof(got));
      assert_string_equal(got, "last good");

      assert_int_equal(start(&req), 0);
      run(5, 3000);
      fake_server_end(s);
      assert_int_equal(g_answers[4].ret, 0);
      assert_int_equal(g_answers[4].len, 8);
      assert_int_equal(g_ends, way == 2 ? 1 : 0);
      read_file(path, got, sizeof(got));
      assert_string_equal(got, way == 1 ? "{\"half\":" : "last good");
      write_file(path, "last good");
    }
}

/****************************************************************************
 * Name: test_fetch_file_checked
 *
 * Description:
 *   A body into a file, each piece given to the app's check too.  A whole
 *   reply replaces the old file, which is still there, the new one whole
 *   beside it, at the check's last call.  A login page answered with 200
 *   is refused at its first piece, before that is written, and half a
 *   reply with no length at the last call: the check's own errno values,
 *   the last good file as it was, nothing beside it.
 ****************************************************************************/

static void test_fetch_file_checked(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(3);
  struct pnut_fetch_request_s req;
  char body[2001];
  char page[2001];
  char path[96];
  char temp[104];
  char url[128];
  char got[2100];

  memset(body, 'x', 2000);
  body[0] = '{';
  body[1999] = '}';
  body[2000] = '\0';
  memset(page, 'p', 2000);
  memcpy(page, "<html>", 6);
  page[2000] = '\0';

  fake_server_reply(s, 0, "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n"
                    "Content-Length: 2000\r\n\r\n%s", page);
  fake_server_reply(s, 1, "HTTP/1.0 200 OK\r\n\r\n%.1500s", body);
  fake_server_reply(s, 2, "HTTP/1.0 200 OK\r\n\r\n%s", body);
  fake_server_go(s);

  snprintf(path, sizeof(path), "%s/place-1", g_dir);
  snprintf(temp, sizeof(temp), "%s.new", path);
  write_file(path, "last good");
  g_check_path = path;

  request(&req, url, sizeof(url), "api.example.com", "/c");
  req.max_size = 4096;
  req.path = path;
  req.piece = on_check;
  assert_int_equal(start(&req), 0);
  run(1, 3000);
  assert_int_equal(g_answers[0].ret, -EILSEQ);
  assert_int_equal(g_answers[0].status, 200);
  assert_string_equal(g_answers[0].type, "text/html");
  assert_int_equal(g_pieces, 1);
  assert_int_equal(g_ends, 0);
  assert_string_equal(g_check_new, "");
  assert_false(exists(temp));

  forget_pieces();
  assert_int_equal(start(&req), 0);
  run(2, 3000);
  assert_int_equal(g_answers[1].ret, -ENOMSG);
  assert_int_equal(g_pieces_len, 1500);
  assert_int_equal(g_ends, 1);
  assert_false(exists(temp));
  read_file(path, got, sizeof(got));
  assert_string_equal(got, "last good");

  forget_pieces();
  assert_int_equal(start(&req), 0);
  run(3, 3000);
  fake_server_end(s);
  assert_int_equal(g_answers[2].ret, 0);
  assert_int_equal(g_answers[2].len, 2000);
  assert_false(g_answers[2].had_body);
  assert_int_equal(g_pieces_len, 2000);
  assert_memory_equal(g_pieces_got, body, 2000);
  assert_int_equal(g_ends, 1);
  assert_false(pthread_equal(g_piece_thread, pthread_self()));
  assert_string_equal(g_check_old, "last good");
  assert_string_equal(g_check_new, body);
  read_file(path, got, sizeof(got));
  assert_string_equal(got, body);
  assert_false(exists(temp));
}

/****************************************************************************
 * Name: test_fetch_file_check_stopped
 *
 * Description:
 *   A fetch stopped at its check renames nothing, whatever the check says:
 *   the deadline passing in the last call answers -ETIMEDOUT; a cancel in
 *   it returns once the call does, and nothing is answered; a cancel
 *   before the body's end has no last call after it.
 ****************************************************************************/

static void test_fetch_file_check_stopped(void **state)
{
  static const uint8_t block[] = "{}";
  FAR struct fake_server_s *s = fake_server_new(3);
  struct pnut_fetch_request_s req;
  FAR struct pnut_timer_s *timer;
  char path[96];
  char temp[104];
  char url[128];
  char got[64];

  fake_server_reply(s, 0,
                    "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n{}");
  fake_server_reply(s, 1,
                    "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n{}");
  fake_server_reply(s, 2,
                    "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\n");
  fake_server_body(s, 2, block, 2, 2, 1);
  fake_server_go(s);

  snprintf(path, sizeof(path), "%s/place-1", g_dir);
  snprintf(temp, sizeof(temp), "%s.new", path);
  write_file(path, "last good");
  g_check_path = path;

  /* The last call begins in time, and ends past the deadline */

  request(&req, url, sizeof(url), "api.example.com", "/s");
  req.path = path;
  req.piece = on_check;
  req.deadline_ms = 800;
  g_end_ms = 900;
  assert_int_equal(start(&req), 0);
  run(1, 3000);
  assert_int_equal(g_answers[0].ret, -ETIMEDOUT);
  assert_int_equal(g_ends, 1);
  run(2, 200);
  assert_int_equal(g_nanswers, 1);
  read_file(path, got, sizeof(got));
  assert_string_equal(got, "last good");
  assert_false(exists(temp));

  /* Cancelled in the last call: the cancel waits for it, and finds the
   * worker in the flush after it, not yet renaming
   */

  forget_pieces();
  __atomic_store_n(&g_fsync_ms, 200, __ATOMIC_SEQ_CST);
  req.deadline_ms = 3000;
  assert_int_equal(start(&req), 0);
  wait_for(&g_ends, 1);

  pnut_fetch_cancel(g_fetch);
  assert_int_equal(__atomic_load_n(&g_in_piece, __ATOMIC_SEQ_CST), 0);
  assert_string_equal(g_check_new, "{}");
  run(2, 600);
  assert_int_equal(g_nanswers, 1);
  read_file(path, got, sizeof(got));
  assert_string_equal(got, "last good");
  assert_false(exists(temp));

  /* Cancelled with a piece given and the end to come: no last call */

  forget_pieces();
  g_end_ms = 0;
  assert_int_equal(start(&req), 0);
  assert_int_equal(pnut_timer_start(g_loop, 150, 0, on_stop, NULL,
                                    &timer), 0);
  assert_int_equal(pnut_loop_run(g_loop), 0);
  assert_int_equal(__atomic_load_n(&g_pieces, __ATOMIC_SEQ_CST), 1);
  pnut_fetch_cancel(g_fetch);
  fake_server_open(s);
  run(2, 300);
  fake_server_end(s);
  assert_int_equal(g_ends, 0);
  assert_int_equal(g_nanswers, 1);
  read_file(path, got, sizeof(got));
  assert_string_equal(got, "last good");
  assert_false(exists(temp));
}

/****************************************************************************
 * Name: test_fetch_bad
 *
 * Description:
 *   Requests refused before anything is done, never answered: none, a
 *   worker's stack too small, no URL,
 *   another method, no deadline, no cap, a User-Agent too long, too many
 *   hosts, a host too long, a URL past 768 bytes (767 is taken), a path
 *   too long with ".new", a path of no name.
 ****************************************************************************/

static void test_fetch_bad(void **state)
{
  static const char *const many[PNUT_FETCH_HOSTS + 1] =
  {
    "example.com", "a.example", "b.example", "c.example", "d.example",
    "e.example", "f.example", "g.example", "h.example"
  };

  FAR struct fake_server_s *s = fake_server_new(1);
  struct pnut_fetch_request_s req;
  char url[PNUT_HTTP_URL_MAX + 2];
  char host[PNUT_FETCH_HOST_MAX + 1];
  FAR const char *one[1];
  char path[PNUT_FETCH_PATH_MAX + 8];
  pnut_app_internet_t internet;
  size_t n;

  /* The helper's limits are a manifest's: as many hosts, as long */

  assert_int_equal(sizeof(internet.hosts) / sizeof(internet.hosts[0]),
                   PNUT_FETCH_HOSTS);
  assert_int_equal(sizeof(internet.hosts[0]), PNUT_FETCH_HOST_MAX);

  fake_server_reply(s, 0,
                    "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok");
  fake_server_go(s);

  assert_int_equal(pnut_fetch_start(g_loop, NULL, on_done, NULL, NULL),
                   -EINVAL);

  /* A loop whose worker has the library's default stack, too small */

  pnut_loop_destroy(g_loop);
  g_loop = NULL;
  assert_int_equal(pnut_loop_create(NULL, &g_loop), 0);
  request(&req, url, sizeof(url), "api.example.com", "/");
  assert_int_equal(start(&req), -EINVAL);
  pnut_loop_destroy(g_loop);
  g_loop = NULL;
  make_loop();

  request(&req, url, sizeof(url), "api.example.com", "/");
  req.url = NULL;
  assert_int_equal(start(&req), -EINVAL);

  request(&req, url, sizeof(url), "api.example.com", "/");
  req.method = 1;
  assert_int_equal(start(&req), -EINVAL);

  request(&req, url, sizeof(url), "api.example.com", "/");
  req.deadline_ms = 0;
  assert_int_equal(start(&req), -EINVAL);

  request(&req, url, sizeof(url), "api.example.com", "/");
  req.max_size = 0;
  assert_int_equal(start(&req), -EINVAL);

  request(&req, url, sizeof(url), "api.example.com", "/");
  memset(host, 'a', sizeof(host) - 1);
  host[sizeof(host) - 1] = '\0';
  req.agent = host;
  assert_int_equal(start(&req), -EINVAL);

  request(&req, url, sizeof(url), "api.example.com", "/");
  req.hosts = many;
  req.nhosts = PNUT_FETCH_HOSTS + 1;
  assert_int_equal(start(&req), -EINVAL);
  req.nhosts = PNUT_FETCH_HOSTS;
  assert_int_equal(start(&req), 0);
  run(1, 3000);
  assert_int_equal(g_answers[0].ret, 0);

  memset(host, 'h', sizeof(host) - 1);
  host[sizeof(host) - 1] = '\0';
  one[0] = host;
  request(&req, url, sizeof(url), "api.example.com", "/");
  req.hosts = one;
  assert_int_equal(start(&req), -EINVAL);

  /* The URL limit: 768 and 769 refused; 767 is asked, as test_http's */

  request(&req, url, sizeof(url), "api.example.com", "/");
  n = strlen(url);
  memset(url + n, 'q', PNUT_HTTP_URL_MAX - n);
  url[PNUT_HTTP_URL_MAX] = '\0';
  assert_int_equal(start(&req), -ENAMETOOLONG);
  url[PNUT_HTTP_URL_MAX] = 'q';
  url[PNUT_HTTP_URL_MAX + 1] = '\0';
  assert_int_equal(start(&req), -ENAMETOOLONG);
  url[PNUT_HTTP_URL_MAX - 1] = '\0';
  assert_int_equal(start(&req), 0);
  pnut_fetch_cancel(g_fetch);

  /* A path too long with ".new" (a name too long with it, past NAME_MAX,
   * is the device's 64 bytes, never reached here); a path of no name
   */

  request(&req, url, sizeof(url), "api.example.com", "/");
  memset(path, 'p', sizeof(path) - 1);
  path[0] = '/';
  path[PNUT_FETCH_PATH_MAX - 4] = '\0';
  path[40] = '/';
  req.path = path;
  assert_int_equal(start(&req), -ENAMETOOLONG);
  req.path = "/tmp/";
  assert_int_equal(start(&req), -EINVAL);

  run(2, 300);
  fake_server_end(s);
  assert_int_equal(g_nanswers, 1);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_fetch_memory, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_cap, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_status, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_hosts, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_not_allowed, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_fetch_deadline, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_deadline_unrun, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_fetch_deadline_alone, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_fetch_lookup_hangs, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_fetch_file, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_file_kept, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_file_late, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_cancel, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_dropped, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_headers, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_pieces, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_pieces_stopped, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_fetch_empty, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_cut, setup, teardown),
    cmocka_unit_test_setup_teardown(test_fetch_file_checked, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_fetch_file_check_stopped, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_fetch_bad, setup, teardown),
  };

  return cmocka_run_group_tests_name("fetch", tests, NULL, NULL);
}
