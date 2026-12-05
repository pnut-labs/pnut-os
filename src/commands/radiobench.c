/****************************************************************************
 * pnut-os/src/commands/radiobench.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* radiobench: the Radio app's network and decoder measured from the
 * shell, before its screens and before Audio has an output (#79).
 *
 *   radiobench list                    the most voted stations
 *   radiobench search <words>          the stations whose name has them
 *   radiobench play <n|url> [seconds]  a station of list's (its number) or
 *                                      a stream's http:// URL, fetched and
 *                                      decoded for 20 s or the seconds
 *                                      given, its samples thrown away
 *
 * The stations are the Radio Browser directory's (radio-browser.info):
 * MP3 over plain HTTP, 128 kbps at most.  Ctrl-C stops any of them.
 * Anyone can add a station to the directory, so its servers and a
 * station of its list are asked at public addresses only (pnut/http.h);
 * a URL the owner types may be local, a server on the local network or
 * the phone's own.  A redirect may lead to a local address only from a
 * local server: a public server's redirect to one is refused.
 *
 * play's thread reads the stream and decodes it, as the app's will; the
 * command prints, once a second and at the end, what came and what it
 * cost.  A player's 2-second buffer is played as if a speaker took the
 * samples: each frame decoded fills it by the frame's length, the clock
 * empties it once full (play starts then), reading waits while it is
 * full, and an underrun is the buffer running dry while playing, play
 * starting again once it is full.  Wi-Fi is not checked: the stream goes
 * over whatever link Network gives, mobile data too.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <inttypes.h>
#include <malloc.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include <pnut/http.h>

#include "netradio_dir.h"
#include "netradio_mp3.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define BENCH_SECONDS     20
#define BENCH_SECONDS_MAX 3600
#define BENCH_BUFFER_US   2000000   /* The player's buffer */
#define BENCH_READ        2048      /* Bytes read at a time */
#define BENCH_NAP_MS      20        /* A wait while the buffer is full */

/* The stream's timeouts: a station that sends nothing for 10 s is gone */

#define BENCH_CONNECT_MS  10000
#define BENCH_READ_MS     10000

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* What play's thread has done: written by it, read by the command, both
 * under the lock
 */

struct bench_stats_s
{
  uint64_t bytes;                 /* Received */
  uint64_t audio_us;              /* Sound decoded */
  uint64_t decode_us;             /* Spent decoding it */
  uint32_t frames;
  uint32_t max_us;                /* The longest frame's decoding */
  uint32_t underruns;
  int64_t level_us;               /* Sound in the buffer, not played */
  int64_t first_us;               /* Play first started, from the start */
  int64_t connect_us;             /* The answer's headers had, likewise */
  int rate;
  int channels;
  int kbps;
  bool playing;
  bool done;                      /* The thread has ended */
  int error;                      /* Why: 0, the stream's end, -errno */
};

struct bench_s
{
  struct pnut_http_s http;
  FAR struct netradio_mp3_s *mp3;
  pthread_t thread;
  pthread_mutex_t lock;
  volatile bool stop;
  int64_t start_us;               /* When play began */
  int64_t tick_us;                /* The buffer's last emptying */
  struct bench_stats_s stats;
  char url[PNUT_HTTP_URL_MAX];
  uint8_t buf[BENCH_READ];
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* What Ctrl-C cancels */

static FAR struct pnut_http_s *volatile g_cancel;
static volatile bool g_interrupted;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void bench_usage(void)
{
  fprintf(stderr,
          "Usage: radiobench list\n"
          "       radiobench search <words>\n"
          "       radiobench play <n|url> [seconds, 20]\n"
          "  n: a station's number in list; url: an http:// stream, a "
          "local one too\n");
}

static void bench_sigint(int signo)
{
  FAR struct pnut_http_s *http = g_cancel;

  g_interrupted = true;
  if (http != NULL)
    {
      pnut_http_cancel(http);
    }
}

static int64_t bench_now(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static FAR const char *bench_error(int error)
{
  switch (error)
    {
      case -EPROTONOSUPPORT:
        return "https:// is not supported yet: plain http:// only";

      case -EINVAL:
        return "not an http:// URL";

      case -ENAMETOOLONG:
        return "the URL is too long";

      case -ENXIO:
        return "the host's name has no address (no network?)";

      case -EACCES:
        return "the host's address is local: refused for the directory, "
               "its stations, and a public server's redirect";

      case -ETIMEDOUT:
        return "no answer in time";

      case -ECANCELED:
        return "stopped";

      case -EPROTO:
        return "the answer is not HTTP, or not the directory's";

      case -EIO:
        return "the connection ended early, or the answer was not 200";

      case -ELOOP:
        return "too many redirects";

      case -ENOMEM:
        return "no memory";

      default:
        return strerror(-error);
    }
}

/* The directory's server, then a list into out */

static int bench_list(FAR struct netradio_dir_s *dir,
                      FAR const char *words,
                      FAR struct netradio_station_s *out, int max)
{
  int ret;

  ret = netradio_dir_server(dir, NETRADIO_LOOKUP, NETRADIO_FALLBACK,
                            (unsigned int)bench_now());
  if (ret < 0)
    {
      return ret;
    }

  printf("directory: %s%s\n", dir->server,
         ret == 1 ? " (its list of servers could not be had)" : "");

  ret = words != NULL ? netradio_dir_search(dir, words, out, max) :
                        netradio_dir_popular(dir, out, max);
  if (ret >= 0 && dir->truncated)
    {
      printf("(the answer broke off: the stations before it)\n");
    }

  return ret;
}

/* list and search, and play's station by its number */

static int bench_stations(FAR const char *words, int pick,
                          FAR char *url, size_t size)
{
  FAR struct netradio_station_s *st;
  FAR struct netradio_dir_s *dir;
  int ret;
  int i;

  dir = malloc(sizeof(*dir));
  st = malloc(sizeof(*st) * NETRADIO_STATIONS);
  if (dir == NULL || st == NULL)
    {
      free(dir);
      free(st);
      return -ENOMEM;
    }

  ret = netradio_dir_init(dir);
  if (ret < 0)
    {
      free(dir);
      free(st);
      return ret;
    }

  g_cancel = &dir->http;
  ret = bench_list(dir, words, st, NETRADIO_STATIONS);
  g_cancel = NULL;

  if (ret >= 0 && pick > 0)
    {
      if (pick > ret)
        {
          fprintf(stderr, "radiobench: the list has %d stations\n", ret);
          ret = -ERANGE;
        }
      else
        {
          printf("station %d: %s, %u kbps, %s\n", pick, st[pick - 1].name,
                 st[pick - 1].bitrate, st[pick - 1].country);
          strlcpy(url, st[pick - 1].url, size);
        }
    }
  else if (ret >= 0)
    {
      for (i = 0; i < ret; i++)
        {
          printf("%3d %4u  %s\n", i + 1, st[i].bitrate, st[i].name);
        }

      printf("%d stations; %d left out (not MP3, not http://)\n", ret,
             dir->dropped);
    }

  netradio_dir_deinit(dir);
  free(dir);
  free(st);
  return ret;
}

/* The buffer emptied by the time since the last call, while it plays */

static void bench_drain(FAR struct bench_s *b, int64_t now)
{
  FAR struct bench_stats_s *s = &b->stats;

  if (s->playing)
    {
      s->level_us -= now - b->tick_us;
      if (s->level_us < 0)
        {
          s->level_us = 0;
          s->playing = false;
          s->underruns++;
        }
    }

  b->tick_us = now;
}

/* A frame decoded: the buffer filled by its length; play starts once full */

static void bench_frame(FAR struct bench_s *b,
                        FAR const struct netradio_pcm_s *pcm, int64_t took)
{
  FAR struct bench_stats_s *s = &b->stats;
  int64_t now = bench_now();
  int64_t length;

  length = (int64_t)pcm->frames * 1000000 / pcm->rate;

  pthread_mutex_lock(&b->lock);
  bench_drain(b, now);
  s->frames++;
  s->audio_us += length;
  s->decode_us += took;
  if (took > s->max_us)
    {
      s->max_us = (uint32_t)took;
    }

  s->rate = pcm->rate;
  s->channels = pcm->channels;
  s->kbps = pcm->kbps;
  s->level_us += length;
  if (!s->playing && s->level_us >= BENCH_BUFFER_US)
    {
      s->playing = true;
      if (s->first_us == 0)
        {
          s->first_us = now - b->start_us;
        }
    }

  pthread_mutex_unlock(&b->lock);
}

/* Wait while the buffer is full: true when it has room */

static bool bench_room(FAR struct bench_s *b)
{
  bool full;

  pthread_mutex_lock(&b->lock);
  bench_drain(b, bench_now());
  full = b->stats.playing && b->stats.level_us >= BENCH_BUFFER_US;
  pthread_mutex_unlock(&b->lock);

  if (full)
    {
      usleep(BENCH_NAP_MS * 1000);
    }

  return !full;
}

/* play's thread: the stream read and decoded, its samples thrown away */

static FAR void *bench_main(FAR void *arg)
{
  FAR struct bench_s *b = arg;
  struct netradio_pcm_s pcm;
  size_t room;
  ssize_t n;
  int64_t t;
  int error;
  int ret;

  error = pnut_http_get(&b->http, b->url);
  pthread_mutex_lock(&b->lock);
  b->stats.connect_us = bench_now() - b->start_us;
  b->tick_us = bench_now();
  pthread_mutex_unlock(&b->lock);

  if (error == OK && b->http.status != 200)
    {
      error = -EIO;
    }

  while (error == OK && !b->stop)
    {
      if (!bench_room(b))
        {
          continue;
        }

      room = netradio_mp3_room(b->mp3);
      n = pnut_http_read(&b->http, b->buf,
                         room < sizeof(b->buf) ? room : sizeof(b->buf));
      if (n <= 0)
        {
          error = n < 0 ? (int)n : 1;
          break;
        }

      pthread_mutex_lock(&b->lock);
      b->stats.bytes += n;
      pthread_mutex_unlock(&b->lock);

      netradio_mp3_push(b->mp3, b->buf, n);
      for (; ; )
        {
          t = bench_now();
          ret = netradio_mp3_next(b->mp3, false, &pcm);
          if (ret <= 0)
            {
              break;
            }

          bench_frame(b, &pcm, bench_now() - t);
        }
    }

  /* At the stream's end, what is left */

  for (; error == 1; )
    {
      t = bench_now();
      if (netradio_mp3_next(b->mp3, true, &pcm) <= 0)
        {
          break;
        }

      bench_frame(b, &pcm, bench_now() - t);
    }

  pthread_mutex_lock(&b->lock);
  b->stats.error = b->stop ? 0 : error;
  b->stats.done = true;
  pthread_mutex_unlock(&b->lock);
  return NULL;
}

static void bench_line(FAR const struct bench_stats_s *s, uint32_t second,
                       uint64_t bytes, struct mallinfo *mi)
{
  uint32_t permille;
  uint32_t avg;

  avg = s->frames > 0 ? (uint32_t)(s->decode_us / s->frames) : 0;
  permille = s->audio_us > 0 ?
             (uint32_t)(s->decode_us * 1000 / s->audio_us) : 0;

  printf("%3" PRIu32 " s %4" PRIu32 ".%" PRIu32 " KB/s %5" PRIu32
         " fr %5d Hz %d ch  dec %4" PRIu32 "/%5" PRIu32 " us  RT %2" PRIu32
         ".%" PRIu32 "%%  buf %" PRId32 ".%" PRId32 " s%s  under %" PRIu32
         "  heap %d KB\n",
         second, (uint32_t)(bytes / 1024),
         (uint32_t)(bytes % 1024 * 10 / 1024), s->frames, s->rate,
         s->channels, avg, s->max_us, permille / 10, permille % 10,
         (int32_t)(s->level_us / 1000000),
         (int32_t)(s->level_us % 1000000 / 100000),
         s->playing ? "" : " filling", s->underruns,
         mi->uordblks / 1024);
}

static void bench_summary(FAR struct bench_s *b,
                          FAR const struct bench_stats_s *s,
                          int64_t elapsed, int heap0, int heap)
{
  struct netradio_mp3_stats_s ms;
  uint64_t rate;
  uint32_t permille;

  netradio_mp3_stats(b->mp3, &ms);
  rate = elapsed > 0 ? s->bytes * 1000000 / elapsed : 0;
  permille = s->audio_us > 0 ?
             (uint32_t)(s->decode_us * 1000 / s->audio_us) : 0;

  printf("radiobench: %" PRId32 ".%" PRId32 " s\n",
         (int32_t)(elapsed / 1000000),
         (int32_t)(elapsed % 1000000 / 100000));
  printf("  connected  in %" PRId32 " ms (name, connection, headers)\n",
         (int32_t)(s->connect_us / 1000));
  printf("  received   %" PRIu32 " KB, %" PRIu32 ".%" PRIu32
         " KB/s on average\n", (uint32_t)(s->bytes / 1024),
         (uint32_t)(rate / 1024), (uint32_t)(rate % 1024 * 10 / 1024));
  printf("  decoded    %" PRIu32 " frames, %d Hz, %d channels, %d kbps: "
         "%" PRIu32 ".%" PRIu32 " s of sound\n", s->frames, s->rate,
         s->channels, s->kbps, (uint32_t)(s->audio_us / 1000000),
         (uint32_t)(s->audio_us % 1000000 / 100000));
  printf("  decoding   %" PRIu32 " us a frame on average, %" PRIu32
         " at most: %" PRIu32 ".%" PRIu32 "%% of one core (real time "
         "factor)\n", s->frames > 0 ? (uint32_t)(s->decode_us / s->frames) :
         0, s->max_us, permille / 10, permille % 10);
  if (s->first_us > 0)
    {
      printf("  buffer     2 s, full after %" PRId32 " ms; %" PRIu32
             " underruns\n", (int32_t)(s->first_us / 1000), s->underruns);
    }
  else
    {
      printf("  buffer     2 s, never full; %" PRIu32 " underruns\n",
             s->underruns);
    }

  printf("  skipped    %" PRIu32 " bytes not MP3, %" PRIu32 " frames "
         "without sound, %" PRIu32 " resyncs\n", (uint32_t)ms.skipped,
         ms.empty, ms.resyncs);
  printf("  heap       %d KB used, %d KB of it play's (decoder %zu, "
         "thread's stack %d)\n", heap / 1024, (heap - heap0) / 1024,
         netradio_mp3_size(), NETRADIO_MP3_STACK);
}

/* A stream played: url at a local address too when local is set */

static int bench_play(FAR const char *url, int seconds, bool local)
{
  struct bench_stats_s s;
  struct mallinfo mi;
  pthread_attr_t attr;
  FAR struct bench_s *b;
  uint64_t last = 0;
  int64_t elapsed;
  int64_t next;
  uint32_t second = 0;
  int heap0;
  int ret;

  mi = mallinfo();
  heap0 = mi.uordblks;

  b = calloc(1, sizeof(*b));
  if (b == NULL)
    {
      return -ENOMEM;
    }

  b->mp3 = netradio_mp3_new();
  if (b->mp3 == NULL)
    {
      free(b);
      return -ENOMEM;
    }

  strlcpy(b->url, url, sizeof(b->url));
  ret = pnut_http_init(&b->http, NETRADIO_AGENT, BENCH_CONNECT_MS,
                       BENCH_READ_MS);
  if (ret < 0)
    {
      netradio_mp3_free(b->mp3);
      free(b);
      return ret;
    }

  b->http.local = local;

  pthread_mutex_init(&b->lock, NULL);
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, NETRADIO_MP3_STACK);
  b->start_us = bench_now();
  b->tick_us = b->start_us;
  ret = -pthread_create(&b->thread, &attr, bench_main, b);
  pthread_attr_destroy(&attr);
  if (ret < 0)
    {
      pnut_http_deinit(&b->http);
      pthread_mutex_destroy(&b->lock);
      netradio_mp3_free(b->mp3);
      free(b);
      return ret;
    }

  g_cancel = &b->http;
  next = b->start_us + 1000000;
  printf("playing for %d s; each second: KB/s received, frames (fr) "
         "decoded, a frame's\ndecoding (dec, average/longest), its share of "
         "one core (RT), the 2 s buffer\n(buf), its underruns, the heap "
         "used\n", seconds);

  for (; ; )
    {
      usleep(100 * 1000);
      pthread_mutex_lock(&b->lock);
      bench_drain(b, bench_now());
      s = b->stats;
      pthread_mutex_unlock(&b->lock);

      elapsed = bench_now() - b->start_us;
      if (s.done || g_interrupted || elapsed >= (int64_t)seconds * 1000000)
        {
          break;
        }

      if (bench_now() >= next)
        {
          second++;
          next += 1000000;
          mi = mallinfo();
          bench_line(&s, second, s.bytes - last, &mi);
          last = s.bytes;
        }
    }

  /* The heap while play's thread still runs, its stack counted */

  mi = mallinfo();
  b->stop = true;
  pnut_http_cancel(&b->http);
  pthread_join(b->thread, NULL);
  g_cancel = NULL;

  s = b->stats;
  elapsed = bench_now() - b->start_us;
  if (s.bytes == 0 && (s.error < 0 || g_interrupted))
    {
      /* Nothing came: what went wrong is all there is to say */

      if (b->http.status != 0 && b->http.status != 200)
        {
          printf("radiobench: the stream answered HTTP %d\n",
                 b->http.status);
        }
      else if (g_interrupted)
        {
          printf("radiobench: stopped before the stream came\n");
        }

      ret = s.error;
      goto out;
    }

  if (b->http.status != 0)
    {
      printf("  stream     HTTP %d%s, %s, %d kbps, %d redirects%s%s\n",
             b->http.status, b->http.icy ? " (ICY)" : "",
             b->http.type[0] != '\0' ? b->http.type : "no type",
             b->http.bitrate, b->http.redirects,
             b->http.name[0] != '\0' ? ", " : "", b->http.name);
    }

  bench_summary(b, &s, elapsed, heap0, mi.uordblks);
  ret = s.error == 1 ? 0 : s.error;
  if (s.error == 1)
    {
      printf("radiobench: the stream ended\n");
    }

out:
  pnut_http_deinit(&b->http);
  pthread_mutex_destroy(&b->lock);
  netradio_mp3_free(b->mp3);
  free(b);
  return ret;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct sigaction act;
  char words[NETRADIO_SEARCH_MAX + 1];
  char url[PNUT_HTTP_URL_MAX];
  FAR char *end;
  int seconds = BENCH_SECONDS;
  bool typed = false;
  size_t n;
  int pick;
  int ret;
  int i;

  if (argc < 2)
    {
      bench_usage();
      return EXIT_FAILURE;
    }

  g_interrupted = false;
  g_cancel = NULL;
  memset(&act, 0, sizeof(act));
  act.sa_handler = bench_sigint;
  sigaction(SIGINT, &act, NULL);

  if (strcmp(argv[1], "list") == 0 && argc == 2)
    {
      ret = bench_stations(NULL, 0, NULL, 0);
    }
  else if (strcmp(argv[1], "search") == 0 && argc >= 3)
    {
      /* The words, one space between them */

      words[0] = '\0';
      for (i = 2, n = 0; i < argc; i++)
        {
          n += snprintf(words + n, sizeof(words) - n, "%s%s",
                        i > 2 ? " " : "", argv[i]);
          if (n >= sizeof(words))
            {
              fprintf(stderr, "radiobench: %d bytes of words at most\n",
                      NETRADIO_SEARCH_MAX);
              return EXIT_FAILURE;
            }
        }

      ret = bench_stations(words, 0, NULL, 0);
    }
  else if (strcmp(argv[1], "play") == 0 && (argc == 3 || argc == 4))
    {
      if (argc == 4)
        {
          seconds = (int)strtol(argv[3], &end, 10);
          if (*end != '\0' || seconds < 1 || seconds > BENCH_SECONDS_MAX)
            {
              fprintf(stderr, "radiobench: 1 to %d seconds\n",
                      BENCH_SECONDS_MAX);
              return EXIT_FAILURE;
            }
        }

      if (strstr(argv[2], "://") != NULL)
        {
          /* Typed by the owner: a local address too */

          ret = strlen(argv[2]) < sizeof(url) ? OK : -ENAMETOOLONG;
          strlcpy(url, argv[2], sizeof(url));
          typed = true;
        }
      else
        {
          pick = (int)strtol(argv[2], &end, 10);
          if (*end != '\0' || pick < 1 || pick > NETRADIO_STATIONS)
            {
              bench_usage();
              return EXIT_FAILURE;
            }

          ret = bench_stations(NULL, pick, url, sizeof(url));
        }

      if (ret >= 0 && !g_interrupted)
        {
          ret = bench_play(url, seconds, typed);
        }
    }
  else
    {
      bench_usage();
      return EXIT_FAILURE;
    }

  signal(SIGINT, SIG_DFL);
  if (ret < 0)
    {
      fprintf(stderr, "radiobench: %s\n", bench_error(ret));
      return EXIT_FAILURE;
    }

  return EXIT_SUCCESS;
}
