/****************************************************************************
 * pnut-os/src/media/stream.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A stream Audio plays (RFC 0032): MP3 over plain HTTP, read by one
 * thread and decoded by another, into a ring the mixer reads (mixer.h).
 *
 * The reader GETs the URL (libpnut's client, its User-Agent the caller's,
 * no metadata asked for) and keeps about 4 s of the MP3 ahead in a ring
 * of its own, and more than the decoder's 16 KB in all (at 32 kbps and
 * less, 4 s fit in the decoder, which decodes only with more behind a
 * frame), waiting for the network as long as it has to; the decoder
 * decodes just in time, a frame whenever the mixer's ring has room for
 * one, waiting for nothing but a short tick, so a network falling behind
 * never stops it while MP3 waits.  Two threads, since the client's calls
 * block: one cannot both wait for the network and decode on time.
 *
 * The decoder alone says how it goes, under the stream's lock: it plays
 * once about 2 s wait (or all there is, the server done), says it buffers
 * when the mixer found the ring dry, and fails, ending both threads, when
 * the reader could not connect or had an answer other than 200, when no
 * frame came in the first 32 KB, or once all that came has played after
 * the server ended it.  Each change, and each thread's end, is told
 * through the caller's notify; the caller's loop reads stream_status().
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

/* pthread_setname_np(), on the computer */

#ifndef _GNU_SOURCE
#  define _GNU_SOURCE
#endif

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include <pnut/http.h>
#include <pnut/mp3.h>

#include "stream.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define STREAM_KBPS         128   /* Until its frames say */

/* MP3's bitrates, the least and the most: a server's icy-br outside them
 * (bits a second, or not MP3's) is not believed
 */

#define STREAM_KBPS_LEAST   8
#define STREAM_KBPS_MOST    320

#define STREAM_READ         4096  /* Bytes read at a time, at most */

/* The reader's stack: the client's and getaddrinfo()'s.  radiobench's
 * list, the same calls and the directory's reader besides, runs on a
 * command's 8 KB on the T-Deck Max; half as much again for room
 */

#define STREAM_READER_STACK 12288

/* The decoder's tick: it looks again this often while it waits; a burst
 * of decoding stops after STREAM_BURST_MS (STREAM_BURST_LOW_MS while the
 * ring holds less than half its frames), for STREAM_YIELD_MS, so that the
 * threads below it run
 */

#define STREAM_TICK_MS      40
#define STREAM_BURST_MS     20
#define STREAM_BURST_LOW_MS 100
#define STREAM_YIELD_MS     5

/* Room for a frame at its most in the mixer's ring: 576 samples at 8 kHz
 * (MPEG-2.5) give 3456 of the output's
 */

#define STREAM_FRAME_MOST   (3456 + 2)

/* The decoder decodes only while the ring has room for a frame at its
 * most: it would never reach the frames a stream plays with
 */

#if STREAM_PCM_READY + STREAM_FRAME_MOST > STREAM_PCM
#  error "The decoder would stop short of STREAM_PCM_READY"
#endif

/* The decoder is topped up only once this much of its input is free: a
 * top-up moves the bytes it holds to the start of its input
 * (pnut_mp3_push()), near 16 KB each time if it came after every frame
 * (#193).  No more than the input less PNUT_MP3_LOW, so that it never
 * waits for MP3 the ring holds: holding too little to decode, it has at
 * least this much free.
 */

#define STREAM_TOP_UP       (PNUT_MP3_INPUT / 2)

#if STREAM_TOP_UP > PNUT_MP3_INPUT - PNUT_MP3_LOW
#  error "The decoder would wait for MP3 the ring holds"
#endif

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct stream_s
{
  /* Set at start, read alone after */

  char url[STREAM_URL];
  FAR const char *agent;
  int timeout_ms;
  CODE void (*notify)(FAR void *arg);
  FAR void *arg;
  pthread_t reader;
  pthread_t decoder;
  bool readers;                   /* Each thread made, to join */
  bool decoders;

  pthread_mutex_t lock;
  pthread_cond_t cond;            /* On the monotonic clock */

  /* Under the lock */

  bool quit;                      /* The threads end */
  uint8_t alive;                  /* The threads not ended */
  pnut_audio_stream_state_t state;
  pnut_audio_stream_reason_t reason;
  uint32_t http;
  bool connected;                 /* An answer of 200 came */
  bool eof;                       /* The reader is done */
  int error;                      /* Why: 0 the body's end, or a negated
                                   * errno value */
  bool drained;                   /* Decoded to the last frame */
  uint32_t icy_kbps;              /* icy-br, if any and likely */
  uint32_t kbps;                  /* As decoded, on average */
  uint32_t held;                  /* Bytes the decoder holds */
  uint32_t buffered_ms;

  /* The MP3 as it came: the reader writes after in_head, the decoder
   * takes from in_head - in_count, the lock held to move either
   */

  FAR uint8_t *in;
  uint32_t in_head;
  uint32_t in_count;

  /* The decoder's own */

  FAR struct pnut_mp3_s *mp3;
  struct mixer_resampler_s rs;
  uint64_t pushed;                /* Bytes into the decoder */
  uint64_t frames;                /* Frames decoded */
  uint64_t kbps_sum;              /* Each frame's kbps by its samples */
  uint64_t samples;

  /* The reader's own */

  struct pnut_http_s client;

  /* The mixer's: the output's frames, at its rate, mono */

  struct mixer_stream_s ring;
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A time on the monotonic clock, ms from now */

static void stream_deadline(FAR struct timespec *ts, int ms)
{
  clock_gettime(CLOCK_MONOTONIC, ts);
  ts->tv_sec  += ms / 1000;
  ts->tv_nsec += (long)(ms % 1000) * 1000000L;
  if (ts->tv_nsec >= 1000000000L)
    {
      ts->tv_sec++;
      ts->tv_nsec -= 1000000000L;
    }
}

static uint32_t stream_ms_since(FAR const struct timespec *t0)
{
  struct timespec now;

  clock_gettime(CLOCK_MONOTONIC, &now);
  return (uint32_t)((now.tv_sec - t0->tv_sec) * 1000 +
                    (now.tv_nsec - t0->tv_nsec) / 1000000);
}

/* Wait on the stream's condition, the lock held, ms at most */

static void stream_wait(FAR struct stream_s *s, int ms)
{
  struct timespec ts;

  stream_deadline(&ts, ms);
  pthread_cond_timedwait(&s->cond, &s->lock, &ts);
}

/* Its bitrate, for the time its bytes last: as decoded, or as the server
 * says, or the most stations have
 */

static uint32_t stream_rate(FAR const struct stream_s *s)
{
  return s->kbps > 0 ? s->kbps : s->icy_kbps > 0 ? s->icy_kbps :
         STREAM_KBPS;
}

/* The MP3 waiting, before the decoder and in it, in ms; under the lock */

static uint32_t stream_ahead_ms(FAR const struct stream_s *s)
{
  return (uint32_t)(((uint64_t)s->in_count + s->held) * 8 /
                    stream_rate(s));
}

/* Tell the caller, the lock not held */

static void stream_tell(FAR struct stream_s *s)
{
  if (s->notify != NULL)
    {
      s->notify(s->arg);
    }
}

/****************************************************************************
 * Name: stream_why
 *
 * Description:
 *   The reason a stream failed, from its reader's last error: before an
 *   answer of 200 came (connected false), or after.
 *
 ****************************************************************************/

static pnut_audio_stream_reason_t stream_why(FAR struct stream_s *s)
{
  int error = s->error;

  if (!s->connected)
    {
      switch (error)
        {
          case -EPROTONOSUPPORT:
            return PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_HTTPS;

          case -EPROTO:           /* Not HTTP */
            return PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_NOT_MP3;

          case -ELOOP:            /* Redirects, too many or broken */
          case -EINVAL:
          case -ENAMETOOLONG:
            if (s->http != 0)
              {
                return PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_HTTP;
              }

            break;

          case 0:                 /* An answer other than 200 */
            return PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_HTTP;

          default:
            break;
        }

      return PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_NO_NETWORK;
    }

  /* Once it played: ended by the server, or by the network */

  switch (error)
    {
      case 0:
      case -EIO:
      case -EPROTO:
      case -ECONNRESET:
      case -EPIPE:
      case -ENOTCONN:
        return PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_ENDED;

      default:
        return PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_NO_NETWORK;
    }
}

/* Fail, under the lock: the reason set, the reader stopped */

static void stream_fail(FAR struct stream_s *s,
                        pnut_audio_stream_reason_t reason)
{
  s->state  = PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_FAILED;
  s->reason = reason;
  if (reason != PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_HTTP)
    {
      s->http = 0;
    }

  s->quit = true;
  pnut_http_cancel(&s->client);
  pthread_cond_broadcast(&s->cond);
}

/****************************************************************************
 * Name: stream_reader
 *
 * Description:
 *   The reader's thread: connect, then keep about 4 s of MP3 ahead.
 *
 ****************************************************************************/

static FAR void *stream_reader(FAR void *arg)
{
  FAR struct stream_s *s = arg;
  uint32_t room;
  ssize_t n;
  int ret;

  ret = pnut_http_get(&s->client, s->url);

  pthread_mutex_lock(&s->lock);
  if (ret < 0 || s->client.status != 200)
    {
      s->error = ret < 0 ? ret : 0;
      s->http  = s->client.status > 0 ? (uint32_t)s->client.status : 0;
      s->eof   = true;
      goto out;
    }

  s->connected = true;
  if (s->client.bitrate >= STREAM_KBPS_LEAST &&
      s->client.bitrate <= STREAM_KBPS_MOST)
    {
      s->icy_kbps = (uint32_t)s->client.bitrate;
    }

  for (; ; )
    {
      /* Room for more, while less than 4 s wait, or no more than the
       * decoder's 16 KB in all: it never waits while the decoder cannot
       * go on, and what the decoder then takes from the ring
       * (stream_feed()) wakes it
       */

      while (!s->quit && (s->in_count == STREAM_IN ||
                          (stream_ahead_ms(s) >= STREAM_AHEAD_MS &&
                           s->in_count + s->held > PNUT_MP3_INPUT)))
        {
          pthread_cond_wait(&s->cond, &s->lock);
        }

      if (s->quit)
        {
          break;
        }

      /* Read after the head, where the decoder takes nothing */

      room = STREAM_IN - s->in_count;
      if (room > STREAM_IN - s->in_head)
        {
          room = STREAM_IN - s->in_head;
        }

      if (room > STREAM_READ)
        {
          room = STREAM_READ;
        }

      pthread_mutex_unlock(&s->lock);
      n = pnut_http_read(&s->client, s->in + s->in_head, room);
      pthread_mutex_lock(&s->lock);

      if (n <= 0)
        {
          s->error = (int)n;
          s->eof   = true;
          break;
        }

      s->in_head   = (s->in_head + (uint32_t)n) % STREAM_IN;
      s->in_count += (uint32_t)n;
      pthread_cond_broadcast(&s->cond);
    }

out:
  s->alive--;
  pthread_cond_broadcast(&s->cond);
  pthread_mutex_unlock(&s->lock);
  stream_tell(s);
  return NULL;
}

/****************************************************************************
 * Name: stream_feed
 *
 * Description:
 *   The decoder's, under the lock: the MP3 waiting into the decoder, as
 *   much as it has room for, once half its input is free
 *   (STREAM_TOP_UP).
 *
 ****************************************************************************/

static void stream_feed(FAR struct stream_s *s)
{
  uint32_t tail;
  uint32_t n;
  uint32_t first;

  n = (uint32_t)pnut_mp3_room(s->mp3);
  if (n < STREAM_TOP_UP)
    {
      n = 0;
    }
  else if (n > s->in_count)
    {
      n = s->in_count;
    }

  if (n > 0)
    {
      tail  = (s->in_head + STREAM_IN - s->in_count) % STREAM_IN;
      first = STREAM_IN - tail < n ? STREAM_IN - tail : n;
      pnut_mp3_push(s->mp3, s->in + tail, first);
      if (first < n)
        {
          pnut_mp3_push(s->mp3, s->in, n - first);
        }

      s->in_count -= n;
      s->pushed   += n;
      pthread_cond_broadcast(&s->cond);
    }

  s->held = PNUT_MP3_INPUT - (uint32_t)pnut_mp3_room(s->mp3);
}

/****************************************************************************
 * Name: stream_step
 *
 * Description:
 *   The decoder's, under the lock: how it goes now.
 *
 * Returned Value:
 *   Whether the state changed.
 *
 ****************************************************************************/

static bool stream_step(FAR struct stream_s *s)
{
  pnut_audio_stream_state_t was = s->state;
  uint32_t level = mixer_stream_level(&s->ring);
  bool ready;

  s->buffered_ms = level * 1000 / MIXER_RATE + stream_ahead_ms(s);

  if (s->eof && !s->connected)
    {
      stream_fail(s, stream_why(s));
      return true;
    }

  if (s->frames == 0 && (s->pushed >= STREAM_NOT_MP3 || s->drained))
    {
      stream_fail(s, PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_NOT_MP3);
      return true;
    }

  switch (s->state)
    {
      case PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_CONNECTING:
      case PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_BUFFERING:

        /* About 2 s, or as much as fits, or all there is; the output's
         * buffers and one more of it decoded (STREAM_PCM_READY)
         */

        ready = (s->buffered_ms >= STREAM_START_MS ||
                 s->in_count == STREAM_IN || s->eof) &&
                (level >= STREAM_PCM_READY || (s->drained && level > 0));
        if (ready)
          {
            s->state = PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_PLAYING;
            __atomic_store_n(&s->ring.heard, true, __ATOMIC_RELEASE);
            __atomic_store_n(&s->ring.run, true, __ATOMIC_RELEASE);
          }
        else if (s->drained && level == 0)
          {
            stream_fail(s, stream_why(s));
          }
        break;

      case PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_PLAYING:

        /* The mixer found it dry: the end, or the network behind */

        if (!__atomic_load_n(&s->ring.run, __ATOMIC_ACQUIRE))
          {
            if (s->drained)
              {
                stream_fail(s, stream_why(s));
              }
            else
              {
                s->state = PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_BUFFERING;
              }
          }
        break;

      default:
        break;
    }

  return s->state != was;
}

/****************************************************************************
 * Name: stream_decode
 *
 * Description:
 *   The decoder's, the lock not held: a frame decoded into the ring, which
 *   has room for it; end once all the MP3 has come.
 *
 * Returned Value:
 *   1 with a frame, 0 with none (more MP3 needed, or none left).
 *
 ****************************************************************************/

static int stream_decode(FAR struct stream_s *s, bool end)
{
  struct pnut_mp3_pcm_s pcm;

  if (pnut_mp3_next(s->mp3, end, &pcm) <= 0)
    {
      return 0;
    }

  mixer_resample(&s->rs, pcm.samples, (uint32_t)pcm.frames,
                 (uint32_t)pcm.rate, (uint8_t)pcm.channels, &s->ring);
  s->frames++;
  s->kbps_sum += (uint64_t)pcm.kbps * (uint32_t)pcm.frames;
  s->samples  += (uint32_t)pcm.frames;
  return 1;
}

/****************************************************************************
 * Name: stream_decoder
 *
 * Description:
 *   The decoder's thread.
 *
 ****************************************************************************/

static FAR void *stream_decoder(FAR void *arg)
{
  FAR struct stream_s *s = (FAR struct stream_s *)arg;
  struct timespec burst;
  bool changed;
  bool end;
  int got;

  clock_gettime(CLOCK_MONOTONIC, &burst);
  pthread_mutex_lock(&s->lock);
  while (!s->quit)
    {
      stream_feed(s);

      /* A frame, while the ring has room for one and MP3 is left */

      got = 0;
      if (!s->drained &&
          mixer_stream_room(&s->ring) >= STREAM_FRAME_MOST)
        {
          end = s->eof && s->in_count == 0;
          pthread_mutex_unlock(&s->lock);
          got = stream_decode(s, end);
          pthread_mutex_lock(&s->lock);

          if (got > 0)
            {
              s->kbps = (uint32_t)((s->kbps_sum + s->samples / 2) /
                                   s->samples);
            }
          else if (end)
            {
              s->drained = true;
              __atomic_store_n(&s->ring.ended, true, __ATOMIC_RELEASE);
            }

          /* Less held, the bitrate known: the reader may read again */

          s->held = PNUT_MP3_INPUT - (uint32_t)pnut_mp3_room(s->mp3);
          pthread_cond_broadcast(&s->cond);
        }

      changed = stream_step(s);
      if (changed)
        {
          pthread_mutex_unlock(&s->lock);
          stream_tell(s);
          pthread_mutex_lock(&s->lock);
        }

      if (s->quit)
        {
          break;
        }

      /* On while it decodes, for a burst at most; then a pause.  While
       * the ring holds less than half its frames, the burst is longer:
       * the pause lasts a tick or two (10 ms each), and the threads above
       * it take their share of the burst, so that with the short burst
       * alone it fell behind on the T-Deck Max, the ring running dry
       * every few seconds.  Never without a pause, so that the programs
       * below it, and its reader, run even when it cannot keep up.
       */

      if (got > 0 &&
          stream_ms_since(&burst) <
          (mixer_stream_level(&s->ring) < STREAM_PCM / 2 ?
           STREAM_BURST_LOW_MS : STREAM_BURST_MS))
        {
          continue;
        }

      stream_wait(s, got > 0 ? STREAM_YIELD_MS : STREAM_TICK_MS);
      clock_gettime(CLOCK_MONOTONIC, &burst);
    }

  s->alive--;
  pthread_cond_broadcast(&s->cond);
  pthread_mutex_unlock(&s->lock);
  stream_tell(s);
  return NULL;
}

/* A thread of the stream's, its stack on the heap */

static int stream_thread(FAR struct stream_s *s, FAR pthread_t *thread,
                         size_t stack, int priority,
                         FAR void *(*main)(FAR void *),
                         FAR const char *name)
{
  struct sched_param param;
  pthread_attr_t attr;
  int ret;

  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, stack);
  if (priority > 0)
    {
      param.sched_priority = priority;
      pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
      pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
      pthread_attr_setschedparam(&attr, &param);
    }

  ret = -pthread_create(thread, &attr, main, s);
  pthread_attr_destroy(&attr);
  if (ret == OK)
    {
      pthread_setname_np(*thread, name);
    }

  return ret;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int stream_start(FAR const struct stream_config_s *config,
                 FAR struct stream_s **sp)
{
  FAR struct stream_s *s;
  pthread_condattr_t cattr;
  int priority = 0;
  int ret;

  if (config->url == NULL || strlen(config->url) >= STREAM_URL ||
      config->use >= MIXER_USES)
    {
      return -EINVAL;
    }

  s = calloc(1, sizeof(*s));
  if (s == NULL)
    {
      return -ENOMEM;
    }

  strlcpy(s->url, config->url, sizeof(s->url));
  s->agent      = config->agent;
  s->timeout_ms = config->timeout_ms > 0 ? config->timeout_ms :
                  STREAM_TIMEOUT_MS;
  s->notify     = config->notify;
  s->arg        = config->arg;
  s->state      = PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_CONNECTING;
  s->client.fd  = -1;
  s->client.wake = -1;

  s->in          = malloc(STREAM_IN);
  s->mp3         = pnut_mp3_new();
  s->ring.frames = malloc((STREAM_PCM + 1) * MIXER_CHANNELS *
                          sizeof(int16_t));
  s->ring.size   = STREAM_PCM + 1;
  s->ring.use    = config->use;
  if (s->in == NULL || s->mp3 == NULL || s->ring.frames == NULL)
    {
      ret = -ENOMEM;
      goto err;
    }

  ret = pnut_http_init(&s->client, s->agent, s->timeout_ms, s->timeout_ms);
  if (ret < 0)
    {
      goto err;
    }

  pthread_mutex_init(&s->lock, NULL);
  pthread_condattr_init(&cattr);
  pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);
  pthread_cond_init(&s->cond, &cattr);
  pthread_condattr_destroy(&cattr);

#ifdef CONFIG_PNUT_AUDIO_STREAM_PRIORITY
  priority = CONFIG_PNUT_AUDIO_STREAM_PRIORITY;
#endif

  s->alive = 2;
  ret = stream_thread(s, &s->reader, STREAM_READER_STACK, 0,
                      stream_reader, "audio-net");
  if (ret < 0)
    {
      s->alive = 0;
      stream_free(s);
      return ret;
    }

  s->readers = true;
  ret = stream_thread(s, &s->decoder, PNUT_MP3_STACK, priority,
                      stream_decoder, "audio-mp3");
  if (ret < 0)
    {
      pthread_mutex_lock(&s->lock);
      s->alive--;
      pthread_mutex_unlock(&s->lock);
      stream_free(s);
      return ret;
    }

  s->decoders = true;
  *sp = s;
  return OK;

err:
  pnut_mp3_free(s->mp3);
  free(s->ring.frames);
  free(s->in);
  free(s);
  return ret;
}

FAR struct mixer_stream_s *stream_ring(FAR struct stream_s *s)
{
  return &s->ring;
}

void stream_status(FAR struct stream_s *s,
                   FAR struct stream_status_s *status)
{
  pthread_mutex_lock(&s->lock);
  status->state       = s->state;
  status->reason      = s->reason;
  status->http        = s->http;
  status->kbps        = s->kbps;
  status->buffered_ms = s->buffered_ms;
  pthread_mutex_unlock(&s->lock);
  status->underruns = __atomic_load_n(&s->ring.underruns,
                                      __ATOMIC_RELAXED);
}

void stream_cancel(FAR struct stream_s *s)
{
  pthread_mutex_lock(&s->lock);
  s->quit = true;
  pnut_http_cancel(&s->client);
  pthread_cond_broadcast(&s->cond);
  pthread_mutex_unlock(&s->lock);
}

bool stream_ended(FAR struct stream_s *s)
{
  bool ended;

  pthread_mutex_lock(&s->lock);
  ended = s->alive == 0;
  pthread_mutex_unlock(&s->lock);
  return ended;
}

void stream_free(FAR struct stream_s *s)
{
  stream_cancel(s);
  if (s->readers)
    {
      pthread_join(s->reader, NULL);
    }

  if (s->decoders)
    {
      pthread_join(s->decoder, NULL);
    }

  pnut_http_deinit(&s->client);
  pthread_cond_destroy(&s->cond);
  pthread_mutex_destroy(&s->lock);
  pnut_mp3_free(s->mp3);
  free(s->ring.frames);
  free(s->in);
  free(s);
}
