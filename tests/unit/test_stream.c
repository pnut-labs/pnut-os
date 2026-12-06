/****************************************************************************
 * pnut-os/tests/unit/test_stream.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Audio's stream (stream.c) against a server of the test's on 127.0.0.1,
 * serving silent MP3 frames built here (as test_mp3's): the states it
 * goes through, redirects, an HTTP status, https refused, what is not
 * MP3, the server ending it, running dry and back, cancelled while it
 * connects and while it reads, bitrates low and high, a server's icy-br
 * too low or none of MP3's, and how often the decoder is topped up.  The
 * test is the mixer: it reads the stream's ring as the output's thread
 * would, no faster than the stream is decoded but where it means to run
 * it dry.  The samples are silent: their values, the resampling and the
 * volumes are test_mixer's; the decoder's top-ups are counted on their
 * way (the linker's --wrap, the Makefile).  The stream's HTTP client, made
 * for public addresses only, is let reach 127.0.0.1 (the same --wrap).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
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
#include <pnut/mp3.h>

#include "fake_server.h"
#include "mixer.h"
#include "stream.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* MPEG-1 layer III, 128 kbps, 44.1 kHz, stereo: 417 bytes, 26.1 ms */

#define FRAME_BYTES    417
#define FRAMES_1S      38          /* About a second of them */

/* Likewise at 32 kbps (104 bytes) and at 320 (1044): the third byte of
 * their headers
 */

#define LOW_BYTES      104
#define LOW_HEAD       0x10
#define HIGH_BYTES     1044
#define HIGH_HEAD      0xe0

#define AGENT          "pnut-os/0.1"
#define TIMEOUT_MS     500         /* The stream's, short for the tests */
#define WAIT_MS        5000        /* For a state, at most */
#define STATES         16

/* The test's mixer reads as the output's thread fills a buffer */

#define CHUNK          MIXER_BUFFER_FRAMES

#define CONNECTING     PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_CONNECTING
#define PLAYING        PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_PLAYING
#define BUFFERING      PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_BUFFERING
#define FAILED         PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_FAILED

#define R_NONE         PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_NONE
#define R_NO_NETWORK   PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_NO_NETWORK
#define R_HTTP         PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_HTTP
#define R_NOT_MP3      PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_NOT_MP3
#define R_HTTPS        PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_HTTPS
#define R_ENDED        PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_ENDED

#define OK_HEAD        "HTTP/1.0 200 OK\r\nContent-Type: audio/mpeg\r\n" \
                       "icy-name: A Made-up Station\r\n\r\n"

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct st_s
{
  struct mixer_s m;
  FAR struct stream_s *s;
  pthread_mutex_t lock;
  int states[STATES];             /* As the stream told them, in order */
  int nstates;
  int notified;
  uint64_t taken;                 /* Frames the test's mixer took */
  char url[STREAM_URL];
  int16_t out[CHUNK * MIXER_CHANNELS];
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static uint8_t g_frame[FRAME_BYTES];
static uint8_t g_rate[HIGH_BYTES];
static uint8_t g_junk[1024];

/* The decoder's top-ups (pnut_mp3_push()) and their bytes, counted on
 * the decoding thread; read once the stream's threads are joined
 */

static uint32_t g_pushes;
static uint64_t g_pushed;

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The decoder's own and the HTTP client's, which the linker's --wrap
 * renames (the Makefile)
 */

size_t __real_pnut_mp3_push(FAR struct pnut_mp3_s *mp3,
                            FAR const void *data, size_t len);
int __real_pnut_http_init(FAR struct pnut_http_s *http,
                          FAR const char *agent, int connect_ms,
                          int read_ms);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void sleep_ms(int ms)
{
  struct timespec ts;

  ts.tv_sec = ms / 1000;
  ts.tv_nsec = (ms % 1000) * 1000000L;
  nanosleep(&ts, NULL);
}

/* A silent frame, as test_mp3 builds it; bytes that are not MP3, never
 * 0xff
 */

static void make_blocks(void)
{
  static const uint8_t head[4] =
  {
    0xff, 0xfb, 0x90, 0x00
  };

  uint32_t seed = 7;
  size_t i;

  memset(g_frame, 0, sizeof(g_frame));
  memcpy(g_frame, head, sizeof(head));
  for (i = 0; i < sizeof(g_junk); i++)
    {
      seed = seed * 1103515245 + 12345;
      g_junk[i] = (uint8_t)((seed >> 16) % 0xff);
    }
}

/* The stream's threads: each state it tells, once */

static void st_notify(FAR void *arg)
{
  FAR struct st_s *t = arg;
  struct stream_status_s status;

  pthread_mutex_lock(&t->lock);
  t->notified++;
  if (t->s != NULL)
    {
      stream_status(t->s, &status);
      if (t->nstates < STATES &&
          (t->nstates == 0 || t->states[t->nstates - 1] != status.state))
        {
          t->states[t->nstates++] = status.state;
        }
    }

  pthread_mutex_unlock(&t->lock);
}

/* A silent frame at another bitrate, into g_rate */

static void make_rate(uint8_t head2)
{
  memset(g_rate, 0, sizeof(g_rate));
  g_rate[0] = 0xff;
  g_rate[1] = 0xfb;
  g_rate[2] = head2;
}

static FAR struct st_s *st_new(void)
{
  FAR struct st_s *t = calloc(1, sizeof(*t));

  assert_non_null(t);
  pthread_mutex_init(&t->lock, NULL);
  mixer_init(&t->m, 0);
  make_blocks();
  return t;
}

static void st_start_ms(FAR struct st_s *t, FAR const char *path,
                        int timeout_ms)
{
  struct stream_config_s config;

  if (strncmp(path, "http", 4) == 0)
    {
      strlcpy(t->url, path, sizeof(t->url));
    }
  else
    {
      snprintf(t->url, sizeof(t->url), "http://127.0.0.1:%u%s",
               fake_server()->port, path);
    }

  memset(&config, 0, sizeof(config));
  config.url        = t->url;
  config.use        = PNUT_AUDIO_USE_AUDIO_USE_MEDIA;
  config.agent      = AGENT;
  config.timeout_ms = timeout_ms;
  config.notify     = st_notify;
  config.arg        = t;

  pthread_mutex_lock(&t->lock);
  assert_int_equal(stream_start(&config, &t->s), 0);
  t->states[0] = CONNECTING;
  t->nstates   = 1;
  t->taken     = 0;
  pthread_mutex_unlock(&t->lock);
  assert_int_equal(mixer_attach(&t->m, stream_ring(t->s)), 0);
}

static void st_start(FAR struct st_s *t, FAR const char *path)
{
  st_start_ms(t, path, TIMEOUT_MS);
}

static void st_status(FAR struct st_s *t, FAR struct stream_status_s *st)
{
  stream_status(t->s, st);
}

/* Wait for a state, reading nothing meanwhile */

static void st_wait(FAR struct st_s *t, int state)
{
  struct stream_status_s st;
  int ms;

  for (ms = 0; ms < WAIT_MS; ms += 5)
    {
      st_status(t, &st);
      if ((int)st.state == state)
        {
          return;
        }

      sleep_ms(5);
    }

  fail_msg("state %d, not %d", st.state, state);
}

/* Read frames from the ring as the output would, a buffer of the
 * output's at a time (CHUNK), each once the ring holds it; dry, it may run
 * dry: after waiting 300 ms for a buffer, it reads on without waiting
 */

static void st_play(FAR struct st_s *t, uint32_t frames, bool dry)
{
  FAR struct mixer_stream_s *r = stream_ring(t->s);
  uint32_t ended[MIXER_VOICES];
  uint32_t read = 0;
  uint32_t n;
  bool waits = true;
  int ms;

  while (read < frames)
    {
      n = frames - read < CHUNK ? frames - read : CHUNK;
      for (ms = 0; waits && mixer_stream_level(r) < n &&
                   ms < (dry ? 300 : WAIT_MS); ms += 2)
        {
          sleep_ms(2);
        }

      if (mixer_stream_level(r) < n)
        {
          if (!dry)
            {
              struct stream_status_s st;

              stream_status(t->s, &st);
              fail_msg("ran dry: %u of %u read; state %d, %u ms buffered, "
                       "%u underruns, level %u, run %d",
                       read, frames, st.state, st.buffered_ms,
                       st.underruns, mixer_stream_level(r), r->run);
            }

          waits = false;
        }

      /* The tail is the mixer's: what it took */

      ms = (int)r->tail;
      mixer_fill(&t->m, t->out, n, ended);
      t->taken += (r->tail + r->size - (uint32_t)ms) % r->size;
      read += n;
    }
}

static void st_end(FAR struct st_s *t)
{
  int ms;

  mixer_detach(&t->m);
  stream_cancel(t->s);
  for (ms = 0; !stream_ended(t->s) && ms < 1000; ms += 2)
    {
      sleep_ms(2);
    }

  assert_true(stream_ended(t->s));

  /* Its threads may still tell their end: joined, then forgotten */

  stream_free(t->s);
  pthread_mutex_lock(&t->lock);
  t->s = NULL;
  pthread_mutex_unlock(&t->lock);
}

static void st_states(FAR struct st_s *t, int n, ...)
{
  va_list ap;
  int i;

  pthread_mutex_lock(&t->lock);
  va_start(ap, n);
  for (i = 0; i < n; i++)
    {
      int want = va_arg(ap, int);

      if (i >= t->nstates || t->states[i] != want)
        {
          va_end(ap);
          pthread_mutex_unlock(&t->lock);
          fail_msg("state %d: %d, not %d", i,
                   i < t->nstates ? t->states[i] : -1, want);
        }
    }

  va_end(ap);
  assert_int_equal(t->nstates, n);
  pthread_mutex_unlock(&t->lock);
}

static void st_failed(FAR struct st_s *t, int reason, uint32_t http)
{
  struct stream_status_s st;

  st_wait(t, FAILED);
  st_status(t, &st);
  assert_int_equal(st.reason, reason);
  assert_int_equal(st.http, http);
}

/****************************************************************************
 * Name: test_stream_plays
 *
 * Description:
 *   CONNECTING, then PLAYING once 2 s are buffered, at 128 kbps, the
 *   output's buffers and one more of them decoded: read at once, as the
 *   output starting reads them, with no underrun; the request names the
 *   client and asks for no metadata; a second read with no underrun;
 *   cancelled while it plays, both threads end.
 *
 ****************************************************************************/

static void test_stream_plays(void **state)
{
  FAR struct fake_server_s *srv = fake_server_new(1);
  FAR struct st_s *t = st_new();
  FAR struct mixer_stream_s *r;
  struct stream_status_s st;
  uint32_t ended[MIXER_VOICES];
  FAR const char *req;
  int i;

  fake_server_reply(srv, 0, OK_HEAD);
  fake_server_body(srv, 0, g_frame, FRAME_BYTES, 10 * FRAMES_1S, 0);
  srv->stall[0] = true;
  fake_server_go(srv);

  st_start(t, "/live");
  st_wait(t, PLAYING);
  st_status(t, &st);
  r = stream_ring(t->s);
  assert_int_equal(st.reason, R_NONE);
  assert_int_equal(st.kbps, 128);
  assert_true(st.buffered_ms >= STREAM_START_MS);
  assert_true(mixer_stream_level(r) >= STREAM_PCM_READY);
  assert_true(mixer_stream_level(r) >=
              (MIXER_BUFFERS + 1) * MIXER_BUFFER_FRAMES);
  assert_true(r->heard);
  assert_int_equal(mixer_uses(&t->m), 1u << PNUT_AUDIO_USE_AUDIO_USE_MEDIA);

  /* The output starting: its buffers filled at once, then the first back
   * filled again, never waiting for the decoder
   */

  for (i = 0; i < MIXER_BUFFERS + 1; i++)
    {
      mixer_fill(&t->m, t->out, MIXER_BUFFER_FRAMES, ended);
      assert_true(r->run);
    }

  st_status(t, &st);
  assert_int_equal(st.underruns, 0);

  req = srv->request[0];
  assert_non_null(strstr(req, "GET /live HTTP/1.1\r\n"));
  assert_non_null(strstr(req, "User-Agent: " AGENT "\r\n"));
  assert_null(strstr(req, "Icy-MetaData"));
  assert_null(strstr(req, "icy-metadata"));

  /* A second of the output's frames, as they are decoded */

  st_play(t, MIXER_RATE, false);
  st_status(t, &st);
  assert_int_equal(st.state, PLAYING);
  assert_int_equal(st.underruns, 0);

  /* No more ahead of the network than 4 s of MP3, a read past them
   * (4 KB, 256 ms) and the output's second
   */

  assert_true(st.buffered_ms <=
              STREAM_AHEAD_MS + 500 + STREAM_PCM * 1000 / MIXER_RATE);
  assert_true(mixer_stream_level(r) <= STREAM_PCM);

  st_end(t);
  st_states(t, 2, CONNECTING, PLAYING);
  fake_server_end(srv);
  free(t);
}

/****************************************************************************
 * Name: test_stream_redirects
 *
 * Description:
 *   Two redirects, relative and absolute, followed to a stream that
 *   plays; four are one too many: FAILED with the last status.
 *
 ****************************************************************************/

static void test_stream_redirects(void **state)
{
  FAR struct fake_server_s *srv = fake_server_new(3);
  FAR struct st_s *t = st_new();
  int i;

  fake_server_reply(srv, 0, "HTTP/1.1 302 Found\r\nLocation: /two\r\n"
                    "Content-Length: 0\r\n\r\n");
  fake_server_reply(srv, 1, "HTTP/1.1 301 Moved\r\nLocation: "
                    "http://127.0.0.1:%u/three\r\nContent-Length: 0\r\n\r\n",
                    srv->port);
  fake_server_reply(srv, 2, OK_HEAD);
  fake_server_body(srv, 2, g_frame, FRAME_BYTES, 5 * FRAMES_1S, 0);
  srv->stall[2] = true;
  fake_server_go(srv);

  st_start(t, "/one");
  st_wait(t, PLAYING);
  assert_non_null(strstr(srv->request[0], "GET /one "));
  assert_non_null(strstr(srv->request[1], "GET /two "));
  assert_non_null(strstr(srv->request[2], "GET /three "));
  st_end(t);
  fake_server_end(srv);

  /* Four */

  srv = fake_server_new(4);
  for (i = 0; i < 4; i++)
    {
      fake_server_reply(srv, i, "HTTP/1.1 302 Found\r\nLocation: /n%d\r\n"
                        "Content-Length: 0\r\n\r\n", i);
    }

  fake_server_go(srv);
  st_start(t, "/n");
  st_failed(t, R_HTTP, 302);
  st_end(t);
  fake_server_end(srv);
  free(t);
}

/****************************************************************************
 * Name: test_stream_refused
 *
 * Description:
 *   404: FAILED, HTTP 404; https://, or a redirect to it: FAILED, HTTPS;
 *   nothing listening: NO_NETWORK; a server that never answers, after the
 *   timeout: NO_NETWORK.
 *
 ****************************************************************************/

static void test_stream_refused(void **state)
{
  FAR struct fake_server_s *srv = fake_server_new(3);
  FAR struct st_s *t = st_new();
  struct sockaddr_in addr;
  socklen_t len = sizeof(addr);
  char url[64];
  int fd;

  fake_server_reply(srv, 0, "HTTP/1.1 404 Not Found\r\n"
                    "Content-Length: 9\r\n\r\nNot found");
  fake_server_reply(srv, 1, "HTTP/1.1 302 Found\r\n"
                    "Location: https://127.0.0.1/secure\r\n"
                    "Content-Length: 0\r\n\r\n");
  srv->silent[2] = true;
  fake_server_go(srv);

  st_start(t, "/gone");
  st_failed(t, R_HTTP, 404);
  st_end(t);
  st_states(t, 2, CONNECTING, FAILED);

  st_start(t, "/moved");
  st_failed(t, R_HTTPS, 0);
  st_end(t);

  st_start(t, "https://127.0.0.1/direct");
  st_failed(t, R_HTTPS, 0);
  st_end(t);

  st_start(t, "/silent");
  sleep_ms(TIMEOUT_MS / 2);
  assert_int_equal(t->states[t->nstates - 1], CONNECTING);
  st_failed(t, R_NO_NETWORK, 0);
  st_end(t);
  fake_server_end(srv);

  /* A port nothing listens on */

  fd = socket(AF_INET, SOCK_STREAM, 0);
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  assert_int_equal(bind(fd, (FAR struct sockaddr *)&addr, sizeof(addr)), 0);
  assert_int_equal(getsockname(fd, (FAR struct sockaddr *)&addr, &len), 0);
  close(fd);
  snprintf(url, sizeof(url), "http://127.0.0.1:%u/x",
           ntohs(addr.sin_port));
  st_start(t, url);
  st_failed(t, R_NO_NETWORK, 0);
  st_end(t);
  free(t);
}

/****************************************************************************
 * Name: test_stream_not_mp3
 *
 * Description:
 *   A stream of bytes that hold no frame: FAILED, NOT_MP3, before it has
 *   all come; a page of text the server ends: NOT_MP3, not ENDED.
 *
 ****************************************************************************/

static void test_stream_not_mp3(void **state)
{
  FAR struct fake_server_s *srv = fake_server_new(2);
  FAR struct st_s *t = st_new();

  fake_server_reply(srv, 0, OK_HEAD);
  fake_server_body(srv, 0, g_junk, sizeof(g_junk), 1000, 0);
  fake_server_reply(srv, 1, "HTTP/1.0 200 OK\r\nContent-Type: text/html"
                    "\r\n\r\n<html><body>Off the air</body></html>");
  fake_server_go(srv);

  st_start(t, "/aac");
  st_failed(t, R_NOT_MP3, 0);
  st_end(t);
  st_states(t, 2, CONNECTING, FAILED);

  st_start(t, "/page");
  st_failed(t, R_NOT_MP3, 0);
  st_end(t);
  fake_server_end(srv);
  free(t);
}

/****************************************************************************
 * Name: test_stream_ends
 *
 * Description:
 *   Three seconds and the server closes: it plays them out, then FAILED,
 *   ENDED, no underrun counted; its 114 frames of 1152 samples at
 *   44.1 kHz were 48 kHz's 142941 (the last sample, with none after it
 *   to be interpolated to, left out); a second and a half, the server
 *   closing: played all the same, short of the 2 s.
 *
 ****************************************************************************/

static void test_stream_ends(void **state)
{
  FAR struct fake_server_s *srv = fake_server_new(2);
  FAR struct st_s *t = st_new();
  struct stream_status_s st;

  fake_server_reply(srv, 0, OK_HEAD);
  fake_server_body(srv, 0, g_frame, FRAME_BYTES, 3 * FRAMES_1S, 0);
  fake_server_reply(srv, 1, OK_HEAD);
  fake_server_body(srv, 1, g_frame, FRAME_BYTES, 3 * FRAMES_1S / 2, 0);
  fake_server_go(srv);

  st_start(t, "/short");
  st_wait(t, PLAYING);
  st_play(t, 5 * MIXER_RATE / 2, false);
  st_play(t, MIXER_RATE, true);
  st_failed(t, R_ENDED, 0);
  st_status(t, &st);
  assert_int_equal(st.underruns, 0);
  assert_false(stream_ring(t->s)->run);
  assert_true(t->taken + 2 >= 142941 && t->taken <= 142941 + 2);
  st_end(t);
  st_states(t, 3, CONNECTING, PLAYING, FAILED);

  st_start(t, "/shorter");
  st_wait(t, PLAYING);
  st_play(t, MIXER_RATE, false);
  st_play(t, MIXER_RATE, true);
  st_failed(t, R_ENDED, 0);
  st_end(t);
  fake_server_end(srv);
  free(t);
}

/****************************************************************************
 * Name: test_stream_buffering
 *
 * Description:
 *   Three seconds, then the network falls behind: played out, it runs
 *   dry, BUFFERING, an underrun; the rest comes: PLAYING again.
 *
 ****************************************************************************/

static void test_stream_buffering(void **state)
{
  FAR struct fake_server_s *srv = fake_server_new(1);
  FAR struct st_s *t = st_new();
  struct stream_status_s st;

  fake_server_reply(srv, 0, OK_HEAD);
  fake_server_body(srv, 0, g_frame, FRAME_BYTES, 10 * FRAMES_1S,
                   3 * FRAMES_1S);
  srv->stall[0] = true;
  fake_server_go(srv);

  st_start_ms(t, "/slow", 20000);
  st_wait(t, PLAYING);
  st_play(t, 2 * MIXER_RATE, false);
  st_play(t, 2 * MIXER_RATE, true);
  st_wait(t, BUFFERING);
  st_status(t, &st);
  assert_int_equal(st.underruns, 1);
  assert_int_equal(mixer_uses(&t->m), 1u << PNUT_AUDIO_USE_AUDIO_USE_MEDIA);

  /* Silent meanwhile, and nothing taken */

  st_play(t, CHUNK, true);
  assert_int_equal(t->out[0], 0);
  st_status(t, &st);
  assert_int_equal(st.underruns, 1);

  fake_server_open(srv);
  st_wait(t, PLAYING);
  st_play(t, MIXER_RATE, false);
  st_status(t, &st);
  assert_int_equal(st.underruns, 1);
  st_end(t);
  st_states(t, 4, CONNECTING, PLAYING, BUFFERING, PLAYING);
  fake_server_end(srv);
  free(t);
}

/****************************************************************************
 * Name: test_stream_cancel
 *
 * Description:
 *   Cancelled while it connects (the server says nothing) and while it
 *   reads (a second came, then nothing): both threads end at once, long
 *   before any timeout.
 *
 ****************************************************************************/

static void test_stream_cancel(void **state)
{
  FAR struct fake_server_s *srv = fake_server_new(1);
  FAR struct st_s *t = st_new();
  struct stream_config_s config;
  struct stream_status_s st;
  struct timespec a;
  struct timespec b;
  int ms;

  srv->silent[0] = true;
  fake_server_go(srv);

  /* A timeout long enough not to end it first */

  snprintf(t->url, sizeof(t->url), "http://127.0.0.1:%u/wait", srv->port);
  memset(&config, 0, sizeof(config));
  config.url        = t->url;
  config.agent      = AGENT;
  config.timeout_ms = 20000;
  config.notify     = st_notify;
  config.arg        = t;
  assert_int_equal(stream_start(&config, &t->s), 0);
  assert_int_equal(mixer_attach(&t->m, stream_ring(t->s)), 0);
  sleep_ms(100);
  st_status(t, &st);
  assert_int_equal(st.state, CONNECTING);

  clock_gettime(CLOCK_MONOTONIC, &a);
  st_end(t);
  clock_gettime(CLOCK_MONOTONIC, &b);
  ms = (int)((b.tv_sec - a.tv_sec) * 1000 +
             (b.tv_nsec - a.tv_nsec) / 1000000);
  assert_true(ms < 500);
  fake_server_end(srv);

  /* Reading: a second, short of the 2 s, then nothing */

  srv = fake_server_new(1);
  fake_server_reply(srv, 0, OK_HEAD);
  fake_server_body(srv, 0, g_frame, FRAME_BYTES, FRAMES_1S, 0);
  srv->stall[0] = true;
  fake_server_go(srv);

  snprintf(t->url, sizeof(t->url), "http://127.0.0.1:%u/trickle",
           srv->port);
  assert_int_equal(stream_start(&config, &t->s), 0);
  assert_int_equal(mixer_attach(&t->m, stream_ring(t->s)), 0);
  for (ms = 0; srv->sent[0] < FRAMES_1S && ms < WAIT_MS; ms += 5)
    {
      sleep_ms(5);
    }

  sleep_ms(200);
  st_status(t, &st);
  assert_int_equal(st.state, CONNECTING);
  assert_true(st.buffered_ms > 500);

  clock_gettime(CLOCK_MONOTONIC, &a);
  st_end(t);
  clock_gettime(CLOCK_MONOTONIC, &b);
  ms = (int)((b.tv_sec - a.tv_sec) * 1000 +
             (b.tv_nsec - a.tv_nsec) / 1000000);
  assert_true(ms < 500);
  fake_server_end(srv);
  free(t);
}

/****************************************************************************
 * Name: test_stream_rates
 *
 * Description:
 *   At 32 kbps, where 4 s fit whole in the decoder's 16 KB, and at 320,
 *   where the 64 KB before it fill first: ten seconds played, no
 *   underrun, the server sending as fast as it is read.
 *
 ****************************************************************************/

static void st_rate(uint8_t head2, size_t bytes, uint32_t kbps)
{
  FAR struct fake_server_s *srv = fake_server_new(1);
  FAR struct st_s *t = st_new();
  struct stream_status_s st;

  make_rate(head2);
  fake_server_reply(srv, 0, OK_HEAD);
  fake_server_body(srv, 0, g_rate, bytes, 20 * FRAMES_1S, 0);
  srv->stall[0] = true;
  fake_server_go(srv);

  st_start(t, "/rate");
  st_wait(t, PLAYING);
  st_status(t, &st);
  assert_int_equal(st.kbps, kbps);
  st_play(t, 10 * MIXER_RATE, false);
  st_status(t, &st);
  assert_int_equal(st.state, PLAYING);
  assert_int_equal(st.underruns, 0);
  st_end(t);
  st_states(t, 2, CONNECTING, PLAYING);
  fake_server_end(srv);
  free(t);
}

static void test_stream_rates(void **state)
{
  st_rate(LOW_HEAD, LOW_BYTES, 32);
  st_rate(HIGH_HEAD, HIGH_BYTES, 320);
}

/****************************************************************************
 * Name: test_stream_icy_low
 *
 * Description:
 *   A server saying 8 kbps of a stream at 128: its 4 s, until a frame
 *   says otherwise, fit in the decoder, which decodes only with more: it
 *   plays all the same, a second with no underrun; and 1 kbps, which is
 *   not believed (test_stream_icy_unlikely).
 *
 ****************************************************************************/

static void st_icy(FAR const char *br)
{
  FAR struct fake_server_s *srv = fake_server_new(1);
  FAR struct st_s *t = st_new();
  struct stream_status_s st;

  fake_server_reply(srv, 0, "HTTP/1.0 200 OK\r\nContent-Type: audio/mpeg"
                    "\r\nicy-br: %s\r\n\r\n", br);
  fake_server_body(srv, 0, g_frame, FRAME_BYTES, 10 * FRAMES_1S, 0);
  srv->stall[0] = true;
  fake_server_go(srv);

  st_start(t, "/icy");
  st_wait(t, PLAYING);
  st_status(t, &st);
  assert_int_equal(st.kbps, 128);
  st_play(t, MIXER_RATE, false);
  st_status(t, &st);
  assert_int_equal(st.underruns, 0);
  st_end(t);
  fake_server_end(srv);
  free(t);
}

static void test_stream_icy_low(void **state)
{
  st_icy("8");
  st_icy("1");
}

/****************************************************************************
 * Name: test_stream_icy_unlikely
 *
 * Description:
 *   A server's icy-br that no MP3 has (1 kbps, 999) is not believed:
 *   five frames came, none decoded yet, and the time they last is told
 *   at 128 kbps, 130 ms.
 *
 ****************************************************************************/

static void st_icy_unlikely(FAR const char *br)
{
  FAR struct fake_server_s *srv = fake_server_new(1);
  FAR struct st_s *t = st_new();
  struct stream_status_s st;
  int ms;

  fake_server_reply(srv, 0, "HTTP/1.0 200 OK\r\nContent-Type: audio/mpeg"
                    "\r\nicy-br: %s\r\n\r\n", br);
  fake_server_body(srv, 0, g_frame, FRAME_BYTES, FRAMES_1S, 5);
  fake_server_go(srv);

  st_start(t, "/icy");
  for (ms = 0; srv->sent[0] < 5 && ms < WAIT_MS; ms += 5)
    {
      sleep_ms(5);
    }

  sleep_ms(200);
  st_status(t, &st);
  assert_int_equal(st.state, CONNECTING);
  assert_int_equal(st.kbps, 0);
  assert_int_equal(st.buffered_ms, 5 * FRAME_BYTES * 8 / 128);
  st_end(t);
  fake_server_end(srv);
  free(t);
}

static void test_stream_icy_unlikely(void **state)
{
  st_icy_unlikely("1");
  st_icy_unlikely("999");
}

/****************************************************************************
 * Name: test_stream_top_up
 *
 * Description:
 *   The decoder topped up only once half its input is free, not after
 *   each frame, so that it seldom moves what it holds to the start of its
 *   input (#193): eight seconds played at 128 kbps, no underrun, its
 *   top-ups 2 KB each at least on average (each frame's would be 417
 *   bytes).
 *
 ****************************************************************************/

static void test_stream_top_up(void **state)
{
  FAR struct fake_server_s *srv = fake_server_new(1);
  FAR struct st_s *t = st_new();
  struct stream_status_s st;

  fake_server_reply(srv, 0, OK_HEAD);
  fake_server_body(srv, 0, g_frame, FRAME_BYTES, 12 * FRAMES_1S, 0);
  srv->stall[0] = true;
  fake_server_go(srv);

  g_pushes = 0;
  g_pushed = 0;
  st_start(t, "/live");
  st_wait(t, PLAYING);
  st_play(t, 8 * MIXER_RATE, false);
  st_status(t, &st);
  assert_int_equal(st.state, PLAYING);
  assert_int_equal(st.underruns, 0);
  st_end(t);

  assert_true(g_pushes > 0);
  assert_true(g_pushed >= 8 * FRAMES_1S * FRAME_BYTES);
  if (g_pushed / g_pushes < 2048)
    {
      fail_msg("%u top-ups of %u bytes on average", g_pushes,
               (unsigned)(g_pushed / g_pushes));
    }

  st_states(t, 2, CONNECTING, PLAYING);
  fake_server_end(srv);
  free(t);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* The decoder's top-ups, counted (the linker's --wrap) */

size_t __wrap_pnut_mp3_push(FAR struct pnut_mp3_s *mp3,
                            FAR const void *data, size_t len)
{
  g_pushes++;
  g_pushed += len;
  return __real_pnut_mp3_push(mp3, data, len);
}

/* The stream's client, local addresses allowed: the test's server is on
 * 127.0.0.1 (the linker's --wrap)
 */

int __wrap_pnut_http_init(FAR struct pnut_http_s *http,
                          FAR const char *agent, int connect_ms,
                          int read_ms)
{
  int ret = __real_pnut_http_init(http, agent, connect_ms, read_ms);

  if (ret == 0)
    {
      http->local = true;
    }

  return ret;
}

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_stream_plays),
    cmocka_unit_test(test_stream_redirects),
    cmocka_unit_test(test_stream_refused),
    cmocka_unit_test(test_stream_not_mp3),
    cmocka_unit_test(test_stream_ends),
    cmocka_unit_test(test_stream_buffering),
    cmocka_unit_test(test_stream_cancel),
    cmocka_unit_test(test_stream_rates),
    cmocka_unit_test(test_stream_icy_low),
    cmocka_unit_test(test_stream_icy_unlikely),
    cmocka_unit_test(test_stream_top_up),
  };

  return cmocka_run_group_tests_name("stream", tests, NULL, NULL);
}
