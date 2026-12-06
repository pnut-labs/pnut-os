/****************************************************************************
 * pnut-os/tests/unit/fake_server.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A server of HTTP's for the tests (fake_server.h) */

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
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <cmocka.h>

#include "fake_server.h"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct fake_server_s g_fake_server;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void fake_sleep_ms(int ms)
{
  struct timespec ts;

  ts.tv_sec = ms / 1000;
  ts.tv_nsec = (ms % 1000) * 1000000L;
  nanosleep(&ts, NULL);
}

/* Wait for the stop pipe, 10 s at most */

static void fake_wait(FAR struct fake_server_s *s)
{
  struct pollfd pfd;

  pfd.fd = s->stop[0];
  pfd.events = POLLIN;
  poll(&pfd, 1, 10000);
}

/* Wait for the gate, the stop pipe or the client going away, 10 s at
 * most: whether to write on
 */

static bool fake_gate(FAR struct fake_server_s *s, int fd)
{
  struct pollfd pfd[3];
  char c;

  pfd[0].fd = s->gate[0];
  pfd[0].events = POLLIN;
  pfd[1].fd = s->stop[0];
  pfd[1].events = POLLIN;
  pfd[2].fd = fd;
  pfd[2].events = POLLIN;
  for (; ; )
    {
      pfd[0].revents = 0;
      pfd[1].revents = 0;
      pfd[2].revents = 0;
      if (poll(pfd, 3, 10000) <= 0 || pfd[1].revents != 0)
        {
          return false;
        }

      if (pfd[0].revents != 0)
        {
          return read(s->gate[0], &c, 1) == 1;
        }

      if (pfd[2].revents != 0 && recv(fd, &c, 1, MSG_DONTWAIT) <= 0)
        {
          return false;           /* Gone */
        }
    }
}

/* Write a connection's body */

static void fake_body(FAR struct fake_server_s *s, int i, int fd)
{
  size_t at;
  ssize_t n;
  int t;

  for (t = 0; t < s->body_times[i]; t++)
    {
      if (s->body_gate[i] > 0 && t == s->body_gate[i] && !fake_gate(s, fd))
        {
          return;
        }

      for (at = 0; at < s->body_len[i]; at += n)
        {
          n = send(fd, s->body[i] + at, s->body_len[i] - at, MSG_NOSIGNAL);
          if (n <= 0)
            {
              return;
            }
        }

      s->sent[i]++;
    }
}

static FAR void *fake_main(FAR void *arg)
{
  FAR struct fake_server_s *s = arg;
  struct pollfd pfd[2];
  size_t got;
  size_t at;
  size_t n;
  ssize_t r;
  int fd;
  int i;

  for (i = 0; i < s->conns; i++)
    {
      pfd[0].fd = s->fd;
      pfd[0].events = POLLIN;
      pfd[1].fd = s->stop[0];
      pfd[1].events = POLLIN;
      if (poll(pfd, 2, 10000) <= 0 || pfd[1].revents != 0)
        {
          break;
        }

      fd = accept(s->fd, NULL, NULL);
      if (fd < 0)
        {
          break;
        }

      /* The request, to its empty line */

      got = 0;
      while (got < sizeof(s->request[i]) - 1 &&
             strstr(s->request[i], "\r\n\r\n") == NULL)
        {
          r = recv(fd, s->request[i] + got,
                   sizeof(s->request[i]) - 1 - got, 0);
          if (r <= 0)
            {
              break;
            }

          got += r;
          s->request[i][got] = '\0';
        }

      if (!s->silent[i])
        {
          for (at = 0; at < s->len[i]; at += n)
            {
              n = s->len[i] - at;
              if (s->piece > 0 && n > (size_t)s->piece)
                {
                  n = s->piece;
                }

              if (send(fd, s->reply[i] + at, n, MSG_NOSIGNAL) < 0)
                {
                  break;
                }

              if (s->piece > 0)
                {
                  fake_sleep_ms(1);
                }
            }
        }

      if (!s->silent[i] && s->body[i] != NULL)
        {
          fake_body(s, i, fd);
        }

      if (s->stall[i] || s->silent[i])
        {
          fake_wait(s);
        }

      close(fd);
    }

  return NULL;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

FAR struct fake_server_s *fake_server_new(int conns)
{
  FAR struct fake_server_s *s = &g_fake_server;
  struct sockaddr_in addr;
  socklen_t len = sizeof(addr);

  memset(s, 0, sizeof(*s));
  s->conns = conns;
  s->fd = socket(AF_INET, SOCK_STREAM, 0);
  assert_true(s->fd >= 0);

  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  assert_int_equal(bind(s->fd, (FAR struct sockaddr *)&addr,
                        sizeof(addr)), 0);
  assert_int_equal(listen(s->fd, FAKE_CONNS), 0);
  assert_int_equal(getsockname(s->fd, (FAR struct sockaddr *)&addr, &len),
                   0);
  s->port = ntohs(addr.sin_port);
  assert_int_equal(pipe(s->stop), 0);
  assert_int_equal(pipe(s->gate), 0);
  return s;
}

void fake_server_reply(FAR struct fake_server_s *s, int i,
                       FAR const char *fmt, ...)
{
  va_list ap;

  va_start(ap, fmt);
  s->len[i] = vsnprintf(s->reply[i], sizeof(s->reply[i]), fmt, ap);
  va_end(ap);
  assert_true(s->len[i] < sizeof(s->reply[i]));
}

void fake_server_go(FAR struct fake_server_s *s)
{
  assert_int_equal(pthread_create(&s->thread, NULL, fake_main, s), 0);
}

void fake_server_body(FAR struct fake_server_s *s, int i,
                      FAR const void *block, size_t len, int times,
                      int gate)
{
  s->body[i]       = block;
  s->body_len[i]   = len;
  s->body_times[i] = times;
  s->body_gate[i]  = gate;
}

void fake_server_open(FAR struct fake_server_s *s)
{
  char c = 0;

  assert_int_equal(write(s->gate[1], &c, 1), 1);
}

void fake_server_end(FAR struct fake_server_s *s)
{
  char c = 0;

  assert_int_equal(write(s->stop[1], &c, 1), 1);
  pthread_join(s->thread, NULL);
  close(s->fd);
  close(s->stop[0]);
  close(s->stop[1]);
  close(s->gate[0]);
  close(s->gate[1]);
}

FAR struct fake_server_s *fake_server(void)
{
  return &g_fake_server;
}
