/****************************************************************************
 * pnut-os/tests/unit/test_audio.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Audio (RFC 0032) on a real loop with Settings, a fake output and sounds
 * written here: what plays, the errors, the volumes, the media volume a
 * caller sets; a stream (PlayStream) from a server of the test's on
 * 127.0.0.1 serving silent MP3 frames: what the topic says of it,
 * replaced, stopped, refused; streams whose names are looked up for ever
 * (getaddrinfo() of the test's own, for one made-up host), stopped and
 * replaced without the loop waiting for them; a call's route (Route),
 * Telephony's alone as a fake Service states tells, its switches written
 * to fake lines, given back when asked or when the caller's connection
 * goes.  The test mixes itself, calling audio_fill() as the output's
 * thread would, and audio_reserved() as it does around the driver.  How
 * a stream goes in all its cases is test_stream's.  The stream's HTTP
 * client, made for public addresses only, is let reach 127.0.0.1 (the
 * linker's --wrap, the Makefile).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

/* RTLD_NEXT */

#ifndef _GNU_SOURCE
#  define _GNU_SOURCE
#endif

#include <dlfcn.h>
#include <errno.h>
#include <netdb.h>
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
#include <sys/stat.h>

#include <cmocka.h>

#include <pnut/http.h>
#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/timer.h>

#include "pnut/services.pnut.h"
#include "pnut/settings.pnut.h"

#include "audio.h"
#include "fake_server.h"
#include "settings.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SETTINGS_SERVICE  "settings"
#define SAMPLE            8000    /* Every sample of the test's sounds */
#define BEEP_FRAMES       160     /* 10 ms at 16 kHz: 480 at 48 kHz */

#define USE_MEDIA         PNUT_AUDIO_USE_AUDIO_USE_MEDIA
#define USE_NOTIFICATION  PNUT_AUDIO_USE_AUDIO_USE_NOTIFICATION
#define USE_RING          PNUT_AUDIO_USE_AUDIO_USE_RING
#define USE_ALARM         PNUT_AUDIO_USE_AUDIO_USE_ALARM

/* A stream's: silent frames of MPEG-1 layer III, 128 kbps, 44.1 kHz,
 * stereo, 417 bytes, 26.1 ms each; its states and reasons
 */

#define FRAME_BYTES       417
#define FRAMES_1S         38
#define S_NONE            PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_NONE
#define S_CONNECTING      PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_CONNECTING
#define S_PLAYING         PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_PLAYING
#define S_FAILED          PNUT_AUDIO_STREAM_STATE_AUDIO_STREAM_FAILED
#define R_NO_NETWORK      \
  PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_NO_NETWORK
#define R_HTTP            PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_HTTP
#define R_HTTPS           PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_HTTPS
#define R_NO_SPEAKER      \
  PNUT_AUDIO_STREAM_REASON_AUDIO_STREAM_REASON_NO_SPEAKER
#define OK_HEAD           "HTTP/1.0 200 OK\r\nContent-Type: audio/mpeg\r\n\r\n"
#define STATES            16

/* A host whose name is looked up until the test lets it go, as with no
 * DNS server answering; 5 s at most, so that a test that failed ends
 */

#define SLOW_HOST         "slow.test"
#define SLOW_URL          "http://" SLOW_HOST "/live"
#define SLOW_MOST_S       5

/* The output's buffers (output.c): their frames, the time they play; and
 * the device's clock tick
 */

#define CLOCK_FRAMES      MIXER_BUFFER_FRAMES
#define CLOCK_PLAY_NS     (UINT64_C(1000000000) * CLOCK_FRAMES / MIXER_RATE)
#define CLOCK_TICK_NS     10000000

/* aud_run()'s flags */

#define AUD_OPEN_FAILS    1       /* The speaker does not open */
#define AUD_NO_SETTINGS   2       /* Settings is not there */

#define AUD_VOLUMES       8       /* The topic's media volumes kept */

/* The call's switches, as fake lines; what they were written, in order */

#define SEL               "/dev/fake_sel"
#define AMP               "/dev/fake_amp"
#define SEL_ON            SEL "=1;"
#define SEL_OFF           SEL "=0;"
#define AMP_ON            AMP "=1;"
#define AMP_OFF           AMP "=0;"

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct aud_s;
typedef CODE bool (*aud_step_t)(FAR struct aud_s *t);

struct aud_s
{
  FAR struct pnut_loop_s *loop;
  aud_step_t steps;
  int last;
  struct settings_s settings;
  struct audio_s audio;
  struct pnut_module_s module;
  struct pnut_audio_client_s client;
  struct pnut_audio_client_s tel;   /* Route's caller, as Telephony */
  bool tel_open;
  bool tel_gone;                  /* Disconnected by the test */
  struct pnut_services_server_s services;
  FAR const char *who;            /* Who asks, as Service states says;
                                   * NULL: the shell */
  char lines[256];                /* The switches written */
  struct pnut_settings_client_s other;
  struct pnut_audio_info_reader_s reader;
  char dir[64];
  char sdir[80];
  char sounds[80];
  int step;
  bool waiting;
  int status;                     /* The last answer's */
  uint32_t code;
  uint32_t handle;
  uint32_t handles[MIXER_VOICES];
  uint32_t uses;                  /* The topic's last */
  pnut_audio_info_t info;         /* Likewise, whole */
  int states[STATES];             /* The stream's, as the topic told */
  int nstates;
  int round;                      /* A test's steps, again */
  uint32_t volume;                /* The topic's last media volume */
  uint32_t volumes[AUD_VOLUMES];  /* Its changes */
  int nvolumes;
  int infos;                      /* The topic's messages */
  int pending;                    /* SetMediaVolume calls unanswered */
  uint32_t replied[AUD_VOLUMES];  /* Their answers, as they came, */
  uint8_t mixed[AUD_VOLUMES];     /* and the mixer's media volume then */
  int nreplied;
  int64_t setting;                /* Settings' Get's last answer */
  uint32_t version;               /* Settings' last change, as noted */
  int idle;                       /* Ticks settled */
  uint64_t mark;                  /* A step's start, ms */
  bool open_fails;
  bool opened;
  int wakes;
  int16_t out[BEEP_FRAMES * 3 * MIXER_CHANNELS];
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The system's getaddrinfo(); the lookups of SLOW_HOST waiting, and the
 * gate that lets them go
 */

static int (*g_getaddrinfo)(FAR const char *node,
                            FAR const char *service,
                            FAR const struct addrinfo *hints,
                            FAR struct addrinfo **res);
static pthread_mutex_t g_dns_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_dns_cond = PTHREAD_COND_INITIALIZER;
static bool g_dns_open;
static int g_dns_waiting;

/* Settings refuses Audio's writes, as if not its owner's */

static bool g_aud_deny;

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The HTTP client's own, which the linker's --wrap renames (the Makefile) */

int __real_pnut_http_init(FAR struct pnut_http_s *http,
                          FAR const char *agent, int connect_ms,
                          int read_ms);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: getaddrinfo
 *
 * Description:
 *   The test's, for every lookup the code under test makes: SLOW_HOST's
 *   waits until the gate opens (SLOW_MOST_S at most), then fails, as a
 *   DNS server that never answers; the others are the system's.
 *
 ****************************************************************************/

int getaddrinfo(FAR const char *node, FAR const char *service,
                FAR const struct addrinfo *hints,
                FAR struct addrinfo **res)
{
  struct timespec ts;

  if (node == NULL || strcmp(node, SLOW_HOST) != 0)
    {
      return g_getaddrinfo(node, service, hints, res);
    }

  clock_gettime(CLOCK_REALTIME, &ts);
  ts.tv_sec += SLOW_MOST_S;

  pthread_mutex_lock(&g_dns_lock);
  g_dns_waiting++;
  while (!g_dns_open &&
         pthread_cond_timedwait(&g_dns_cond, &g_dns_lock, &ts) == 0)
    {
    }

  g_dns_waiting--;
  pthread_mutex_unlock(&g_dns_lock);
  return EAI_AGAIN;
}

static int dns_waiting(void)
{
  int n;

  pthread_mutex_lock(&g_dns_lock);
  n = g_dns_waiting;
  pthread_mutex_unlock(&g_dns_lock);
  return n;
}

static void dns_gate(bool open)
{
  pthread_mutex_lock(&g_dns_lock);
  g_dns_open = open;
  pthread_cond_broadcast(&g_dns_cond);
  pthread_mutex_unlock(&g_dns_lock);
}

/* A test's start: the lookups a test that failed left let go, the gate
 * shut
 */

static void dns_shut(void)
{
  int ms;

  dns_gate(true);
  for (ms = 0; dns_waiting() > 0 && ms < 1000; ms += 10)
    {
      usleep(10000);
    }

  assert_int_equal(dns_waiting(), 0);
  dns_gate(false);
}

/* Milliseconds of the monotonic clock */

static uint64_t aud_now(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* The fake output */

static int fake_open(FAR void *arg, FAR const char *path,
                     FAR struct audio_s *audio)
{
  FAR struct aud_s *t = arg;

  assert_string_equal(path, "/dev/fake_pcm");
  assert_ptr_equal(audio, &t->audio);
  t->opened = !t->open_fails;
  return t->open_fails ? -ENODEV : OK;
}

static void fake_close(FAR void *arg)
{
  FAR struct aud_s *t = arg;

  t->opened = false;
}

static void fake_wake(FAR void *arg)
{
  FAR struct aud_s *t = arg;

  t->wakes++;
}

/* The call's switches: written under Audio's lock, always */

static int fake_line(FAR void *arg, FAR const char *path, bool high)
{
  FAR struct aud_s *t = arg;
  char line[32];

  assert_int_equal(pthread_mutex_trylock(&t->audio.lock), EBUSY);
  snprintf(line, sizeof(line), "%s=%d;", path, high);
  strlcat(t->lines, line, sizeof(t->lines));
  return OK;
}

static const struct audio_output_ops_s g_fake =
{
  fake_open,
  fake_close,
  fake_wake,
  fake_line
};

/* The output's thread reserving or releasing the codec's output */

static void fake_reserved(FAR struct aud_s *t, bool reserved)
{
  pthread_mutex_lock(&t->audio.lock);
  audio_reserved(&t->audio, reserved);
  pthread_mutex_unlock(&t->audio.lock);
}

/* Service states' Who, as the test sets it */

static void fake_who(FAR struct pnut_services_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_services_who_request_t *in,
                     FAR void *arg)
{
  FAR struct aud_s *t = arg;
  pnut_services_who_reply_t out;

  memset(&out, 0, sizeof(out));
  if (t->who == NULL)
    {
      out.shell = true;
      strlcpy(out.name, "nsh", sizeof(out.name));
    }
  else
    {
      strlcpy(out.name, t->who, sizeof(out.name));
    }

  pnut_services_who_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_services_handlers_s g_fake_services =
{
  .who = fake_who,
};

/* A WAV file of n frames at 16 kHz, mono, 16 bits, every sample SAMPLE */

static void write_wav(FAR const char *dir, FAR const char *name,
                      uint32_t n)
{
  char path[128];
  uint8_t head[44];
  uint32_t v32;
  uint16_t v16;
  int16_t s = SAMPLE;
  FILE *f;
  uint32_t i;

  memcpy(head, "RIFF", 4);
  v32 = 36 + n * 2;
  memcpy(head + 4, &v32, 4);
  memcpy(head + 8, "WAVEfmt ", 8);
  v32 = 16;
  memcpy(head + 16, &v32, 4);
  v16 = 1;                        /* PCM */
  memcpy(head + 20, &v16, 2);
  memcpy(head + 22, &v16, 2);     /* One channel */
  v32 = 16000;
  memcpy(head + 24, &v32, 4);
  v32 = 32000;
  memcpy(head + 28, &v32, 4);
  v16 = 2;
  memcpy(head + 32, &v16, 2);
  v16 = 16;
  memcpy(head + 34, &v16, 2);
  memcpy(head + 36, "data", 4);
  v32 = n * 2;
  memcpy(head + 40, &v32, 4);

  snprintf(path, sizeof(path), "%s/%s", dir, name);
  f = fopen(path, "wb");
  assert_non_null(f);
  assert_int_equal(fwrite(head, 1, sizeof(head), f), sizeof(head));
  for (i = 0; i < n; i++)
    {
      assert_int_equal(fwrite(&s, 1, 2, f), 2);
    }

  fclose(f);
}

static void write_file(FAR const char *dir, FAR const char *name,
                       FAR const char *text)
{
  char path[128];
  FILE *f;

  snprintf(path, sizeof(path), "%s/%s", dir, name);
  f = fopen(path, "w");
  assert_non_null(f);
  fputs(text, f);
  fclose(f);
}

/* Calls to Audio and Settings */

static void aud_replied(FAR struct aud_s *t, int status,
                        FAR const pnut_error_t *err)
{
  t->status  = status;
  t->code    = err != NULL ? err->code : 0;
  t->waiting = false;
}

static void aud_played(FAR struct pnut_audio_client_s *client, int status,
                       FAR const pnut_audio_play_reply_t *out,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct aud_s *t = arg;

  t->handle = status == PNUT_STATUS_OK ? out->handle : 0;
  aud_replied(t, status, err);
}

static void aud_stopped(FAR struct pnut_audio_client_s *client, int status,
                        FAR const pnut_audio_reply_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  aud_replied(arg, status, err);
}

static void aud_play(FAR struct aud_s *t, FAR const char *name, int use,
                     bool loop)
{
  pnut_audio_play_request_t req;

  memset(&req, 0, sizeof(req));
  strlcpy(req.name, name, sizeof(req.name));
  req.use    = use;
  req.loop   = loop;
  t->waiting = true;
  assert_int_equal(pnut_audio_play(&t->client, &req, 0, aud_played, t), 0);
}

static void aud_route(FAR struct aud_s *t, bool modem)
{
  pnut_audio_route_request_t req;

  memset(&req, 0, sizeof(req));
  req.modem  = modem;
  t->waiting = true;
  assert_int_equal(pnut_audio_route(&t->tel, &req, 0, aud_stopped, t), 0);
}

static void aud_stop(FAR struct aud_s *t, uint32_t handle)
{
  pnut_audio_stop_request_t req;

  memset(&req, 0, sizeof(req));
  req.handle = handle;
  t->waiting = true;
  assert_int_equal(pnut_audio_stop(&t->client, &req, 0, aud_stopped, t),
                   0);
}

static void aud_set_done(FAR struct pnut_settings_client_s *client,
                         int status, FAR const pnut_settings_reply_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct aud_s *t = arg;

  assert_int_equal(status, PNUT_STATUS_OK);
  t->waiting = false;
}

static void aud_set(FAR struct aud_s *t, FAR const char *key, int value)
{
  pnut_settings_set_request_t req;

  memset(&req, 0, sizeof(req));
  strlcpy(req.owner, PNUT_AUDIO_SETTINGS_OWNER, sizeof(req.owner));
  strlcpy(req.key, key, sizeof(req.key));
  req.has_value             = true;
  req.value.which_value     = PNUT_SETTING_VALUE_INTEGER_TAG;
  req.value.value.integer   = value;
  t->waiting = true;
  assert_int_equal(pnut_settings_set(&t->other, &req, 0, aud_set_done, t),
                   0);
}

/* SetMediaVolume, several in flight at once if asked one after the other;
 * the mixer's media volume read as each answer comes
 */

static void aud_volume_set(FAR struct pnut_audio_client_s *client,
                           int status,
                           FAR const pnut_audio_volume_reply_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct aud_s *t = arg;

  t->status = status;
  t->code   = err != NULL ? err->code : 0;
  if (status == PNUT_STATUS_OK && t->nreplied < AUD_VOLUMES)
    {
      t->replied[t->nreplied] = out->volume;
      t->mixed[t->nreplied]   = t->audio.mixer.volume[USE_MEDIA];
      t->nreplied++;
    }

  t->waiting = --t->pending > 0;
}

static void aud_volume(FAR struct aud_s *t, uint32_t volume)
{
  pnut_audio_volume_request_t req;

  memset(&req, 0, sizeof(req));
  req.volume = volume;
  t->pending++;
  t->waiting = true;
  assert_int_equal(pnut_audio_set_media_volume(&t->client, &req, 0,
                                               aud_volume_set, t), 0);
}

static void aud_got(FAR struct pnut_settings_client_s *client, int status,
                    FAR const pnut_setting_value_t *out,
                    FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct aud_s *t = arg;

  assert_int_equal(status, PNUT_STATUS_OK);
  assert_int_equal(out->which_value, PNUT_SETTING_VALUE_INTEGER_TAG);
  t->setting = out->value.integer;
  t->waiting = false;
}

static void aud_get(FAR struct aud_s *t, FAR const char *key)
{
  pnut_settings_get_request_t req;

  memset(&req, 0, sizeof(req));
  strlcpy(req.owner, PNUT_AUDIO_SETTINGS_OWNER, sizeof(req.owner));
  strlcpy(req.key, key, sizeof(req.key));
  t->setting = -1;
  t->waiting = true;
  assert_int_equal(pnut_settings_get(&t->other, &req, 0, aud_got, t), 0);
}

/* The media volume settled: in the mixer, on the topic, and read back
 * from Settings into Audio's cache, no write under way
 */

static bool aud_settled(FAR struct aud_s *t, uint32_t volume)
{
  return t->volume == volume && t->audio.media == volume &&
         t->audio.mixer.volume[USE_MEDIA] == volume &&
         t->audio.settings.values.volume_media == volume &&
         !t->audio.writing;
}

/* The output's thread's part: frames mixed; whether anything plays */

static bool aud_fill(FAR struct aud_s *t, size_t frames)
{
  assert_true(frames <= sizeof(t->out) / sizeof(t->out[0]) /
                        MIXER_CHANNELS);
  memset(t->out, 0x55, sizeof(t->out));
  return audio_fill(&t->audio, t->out, frames);
}

static void aud_expect(FAR struct aud_s *t, int status, uint32_t code)
{
  assert_int_equal(t->status, status);
  assert_int_equal(t->code, code);
}

/* A stream asked for, and the URL of a path on the tests' server */

static void aud_stream(FAR struct aud_s *t, FAR const char *url, int use)
{
  pnut_audio_stream_request_t req;

  memset(&req, 0, sizeof(req));
  strlcpy(req.url, url, sizeof(req.url));
  req.use    = use;
  t->waiting = true;
  assert_int_equal(pnut_audio_play_stream(&t->client, &req, 0, aud_played,
                                          t), 0);
}

static FAR const char *aud_url(FAR const char *path)
{
  static char url[64];

  snprintf(url, sizeof(url), "http://127.0.0.1:%u%s",
           fake_server()->port, path);
  return url;
}

static void aud_states(FAR struct aud_s *t, int n, ...)
{
  va_list ap;
  int i;

  va_start(ap, n);
  for (i = 0; i < n; i++)
    {
      int want = va_arg(ap, int);

      if (i >= t->nstates || t->states[i] != want)
        {
          va_end(ap);
          fail_msg("state %d: %d, not %d", i,
                   i < t->nstates ? t->states[i] : -1, want);
        }
    }

  va_end(ap);
  assert_int_equal(t->nstates, n);
}

/* The streams whose threads may still run, the one going among them */

static int aud_streams(FAR struct aud_s *t)
{
  int n = 0;
  int i;

  for (i = 0; i < AUDIO_STREAMS; i++)
    {
      n += t->audio.streams[i] != NULL;
    }

  return n;
}

/* A silent frame, as test_mp3 builds it */

static uint8_t g_frame[FRAME_BYTES] =
{
  0xff, 0xfb, 0x90, 0x00
};

/****************************************************************************
 * Name: aud_plays
 *
 * Description:
 *   A notification plays at the ring volume (6: -12 dB), every frame,
 *   resampled from 16 kHz; the topic says a notification plays, then that
 *   nothing does once the sound is over.
 *
 ****************************************************************************/

static bool aud_plays(FAR struct aud_s *t)
{
  int16_t expect = SAMPLE * 8231 / 32768;
  int i;

  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        assert_true(t->opened);
        assert_int_equal(t->audio.nsounds, 2);
        assert_int_equal(t->uses, 0);
        aud_play(t, "beep", USE_NOTIFICATION, false);
        break;

      case 1:
        aud_expect(t, PNUT_STATUS_OK, 0);
        assert_int_equal(t->handle, 1);
        assert_int_equal(t->wakes, 1);
        if (t->uses != 1u << USE_NOTIFICATION)
          {
            return false;
          }

        /* 160 frames at 16 kHz: 480 at 48 kHz (and one more, the step
         * rounded down), then over
         */

        assert_true(aud_fill(t, BEEP_FRAMES * 3));
        for (i = 0; i < BEEP_FRAMES * 3 * MIXER_CHANNELS; i++)
          {
            assert_int_equal(t->out[i], expect);
          }

        assert_false(aud_fill(t, 4));
        assert_int_equal(t->out[3 * MIXER_CHANNELS], 0);
        break;

      case 2:
        if (t->uses != 0)
          {
            return false;
          }

        /* A second, looping: its own handle; over only when stopped */

        aud_play(t, "beep", USE_MEDIA, true);
        break;

      case 3:
        aud_expect(t, PNUT_STATUS_OK, 0);
        assert_int_equal(t->handle, 2);
        assert_true(aud_fill(t, BEEP_FRAMES * 3));
        assert_true(aud_fill(t, BEEP_FRAMES * 3));
        assert_int_equal(t->out[(BEEP_FRAMES * 3 - 1) * MIXER_CHANNELS],
                         expect);
        aud_stop(t, 2);
        break;

      case 4:
        aud_expect(t, PNUT_STATUS_OK, 0);
        assert_false(aud_fill(t, 4));
        if (t->uses != 0)
          {
            return false;
          }
        break;
    }

  return true;
}

/****************************************************************************
 * Name: aud_errors
 *
 * Description:
 *   No such sound, no such use, no such handle; four sounds at once and
 *   not five; the sounds that play mixed; the output's failure ends them
 *   all.
 *
 ****************************************************************************/

static bool aud_errors(FAR struct aud_s *t)
{
  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        aud_play(t, "nope", USE_MEDIA, false);
        break;

      case 1:
        aud_expect(t, PNUT_STATUS_NOTFOUND, PNUT_AUDIO_ERROR_CODE_NO_SOUND);
        aud_play(t, "beep", 9, false);
        break;

      case 2:
        aud_expect(t, PNUT_STATUS_INVALID, PNUT_AUDIO_ERROR_CODE_NONE);
        aud_stop(t, 999);
        break;

      case 3:
        aud_expect(t, PNUT_STATUS_NOTFOUND,
                   PNUT_AUDIO_ERROR_CODE_NOT_PLAYING);
        aud_play(t, "long", USE_MEDIA, true);
        break;

      case 4:
      case 5:
      case 6:
        aud_expect(t, PNUT_STATUS_OK, 0);
        t->handles[t->step - 4] = t->handle;
        aud_play(t, "long", USE_MEDIA, true);
        break;

      case 7:
        aud_expect(t, PNUT_STATUS_OK, 0);
        t->handles[3] = t->handle;
        aud_play(t, "beep", USE_ALARM, false);
        break;

      case 8:
        aud_expect(t, PNUT_STATUS_BUSY, PNUT_AUDIO_ERROR_CODE_FULL);
        aud_stop(t, t->handles[0]);
        break;

      case 9:
        aud_expect(t, PNUT_STATUS_OK, 0);

        /* Three play, each at media's 6 */

        assert_true(aud_fill(t, 8));
        assert_int_equal(t->out[0], 3 * (SAMPLE * 8231 / 32768));
        assert_int_equal(t->uses, 1u << USE_MEDIA);
        audio_failed(&t->audio, -EIO);
        break;

      case 10:
        if (t->uses != 0)
          {
            return false;
          }

        assert_false(aud_fill(t, 4));
        assert_int_equal(t->out[0], 0);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: aud_volumes
 *
 * Description:
 *   The ring volume at 0 silences a ring, but an alarm plays at 1; the
 *   media volume at 10 plays a sound as it is, and the topic says it.
 *
 ****************************************************************************/

static bool aud_volumes(FAR struct aud_s *t)
{
  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        aud_set(t, "volume.ring", 0);
        break;

      case 1:
        if (t->audio.mixer.volume[USE_RING] != 0)
          {
            return false;           /* Not yet told */
          }

        aud_play(t, "long", USE_RING, false);
        break;

      case 2:
        aud_expect(t, PNUT_STATUS_OK, 0);
        assert_true(aud_fill(t, 8));
        assert_int_equal(t->out[0], 0);
        aud_stop(t, t->handle);
        break;

      case 3:
        aud_expect(t, PNUT_STATUS_OK, 0);
        aud_play(t, "long", USE_ALARM, false);
        break;

      case 4:
        aud_expect(t, PNUT_STATUS_OK, 0);
        assert_true(aud_fill(t, 8));
        assert_int_equal(t->out[0], SAMPLE * 1463 / 32768);
        aud_stop(t, t->handle);
        break;

      case 5:
        aud_expect(t, PNUT_STATUS_OK, 0);
        aud_set(t, "volume.media", 10);
        break;

      case 6:
        if (t->audio.mixer.volume[USE_MEDIA] != 10 || t->volume != 10)
          {
            return false;
          }

        aud_play(t, "long", USE_MEDIA, false);
        break;

      case 7:
        aud_expect(t, PNUT_STATUS_OK, 0);
        assert_true(aud_fill(t, 8));
        assert_int_equal(t->out[0], SAMPLE * 32767 / 32768);
        aud_stop(t, t->handle);
        break;

      case 8:
        aud_expect(t, PNUT_STATUS_OK, 0);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: aud_no_speaker
 ****************************************************************************/

static bool aud_no_speaker(FAR struct aud_s *t)
{
  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        assert_false(t->opened);
        aud_play(t, "beep", USE_MEDIA, false);
        break;

      case 1:
        aud_expect(t, PNUT_STATUS_UNAVAILABLE,
                   PNUT_AUDIO_ERROR_CODE_NO_SPEAKER);
        assert_int_equal(t->wakes, 0);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: aud_stream_refused
 *
 * Description:
 *   A URL not http:// (another scheme, none, no host), a use there is not:
 *   refused.  https://: a handle, the topic FAILED, HTTPS; stopped by it,
 *   the topic says no stream; stopped again, no such handle.
 *
 ****************************************************************************/

static bool aud_stream_refused(FAR struct aud_s *t)
{
  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        aud_stream(t, "ftp://example.org/live", USE_MEDIA);
        break;

      case 1:
        aud_expect(t, PNUT_STATUS_INVALID, PNUT_AUDIO_ERROR_CODE_BAD_URL);
        aud_stream(t, "", USE_MEDIA);
        break;

      case 2:
        aud_expect(t, PNUT_STATUS_INVALID, PNUT_AUDIO_ERROR_CODE_BAD_URL);
        aud_stream(t, "http://", USE_MEDIA);
        break;

      case 3:
        aud_expect(t, PNUT_STATUS_INVALID, PNUT_AUDIO_ERROR_CODE_BAD_URL);
        aud_stream(t, "http://127.0.0.1/live", 9);
        break;

      case 4:
        aud_expect(t, PNUT_STATUS_INVALID, PNUT_AUDIO_ERROR_CODE_NONE);
        aud_stream(t, "HTTPS://radio.example.org/live", USE_MEDIA);
        break;

      case 5:
        aud_expect(t, PNUT_STATUS_OK, 0);
        assert_int_equal(t->handle, 1);
        if (t->info.stream != 1)
          {
            return false;
          }

        assert_int_equal(t->info.stream_state, S_FAILED);
        assert_int_equal(t->info.stream_reason, R_HTTPS);
        assert_int_equal(t->info.uses, 0);
        assert_int_equal(t->wakes, 0);
        aud_stop(t, 1);
        break;

      case 6:
        aud_expect(t, PNUT_STATUS_OK, 0);
        if (t->info.stream != 0)
          {
            return false;
          }

        assert_int_equal(t->info.stream_state, S_NONE);
        assert_int_equal(t->info.stream_reason, 0);
        aud_stop(t, 1);
        break;

      case 7:
        aud_expect(t, PNUT_STATUS_NOTFOUND,
                   PNUT_AUDIO_ERROR_CODE_NOT_PLAYING);
        aud_states(t, 3, S_NONE, S_FAILED, S_NONE);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: aud_stream_plays
 *
 * Description:
 *   A stream plays: a handle at once, the topic CONNECTING, then PLAYING
 *   at 128 kbps with media among the uses, the output woken; its requests
 *   Audio's own; a notification over it; the topic says how much is
 *   buffered; stopped, the topic says no stream and nothing plays.
 *
 ****************************************************************************/

static bool aud_stream_plays(FAR struct aud_s *t)
{
  FAR struct fake_server_s *srv = fake_server();

  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        aud_stream(t, aud_url("/live"), USE_MEDIA);
        break;

      case 1:
        aud_expect(t, PNUT_STATUS_OK, 0);
        assert_int_equal(t->handle, 1);
        if (t->info.stream_state != S_PLAYING)
          {
            return false;
          }

        assert_int_equal(t->info.stream, 1);
        assert_int_equal(t->info.stream_kbps, 128);
        assert_true(t->info.stream_buffered_ms >= 2000);
        assert_int_equal(t->info.uses, 1u << USE_MEDIA);
        assert_int_equal(t->wakes, 1);
        assert_non_null(strstr(srv->request[0],
                               "User-Agent: " AUDIO_AGENT "\r\n"));
        assert_null(strstr(srv->request[0], "cy-MetaData"));

        /* Played, as the output's thread would: silent frames */

        assert_true(aud_fill(t, 8));
        assert_int_equal(t->out[0], 0);
        aud_play(t, "beep", USE_NOTIFICATION, false);
        break;

      case 2:
        aud_expect(t, PNUT_STATUS_OK, 0);
        assert_int_equal(t->handle, 2);
        if (t->info.uses != ((1u << USE_MEDIA) | (1u << USE_NOTIFICATION)))
          {
            return false;
          }

        assert_true(aud_fill(t, BEEP_FRAMES * 3));
        assert_int_equal(t->out[0], SAMPLE * 8231 / 32768);
        break;

      case 3:

        /* Media alone again, still playing; then stopped */

        assert_true(aud_fill(t, 4));
        if (t->info.uses != 1u << USE_MEDIA)
          {
            return false;
          }

        assert_int_equal(t->info.stream_state, S_PLAYING);
        aud_stop(t, 1);
        break;

      case 4:
        aud_expect(t, PNUT_STATUS_OK, 0);
        if (t->info.stream != 0 || t->info.uses != 0)
          {
            return false;
          }

        assert_false(aud_fill(t, 4));
        aud_states(t, 4, S_NONE, S_CONNECTING, S_PLAYING, S_NONE);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: aud_stream_replace
 *
 * Description:
 *   A second stream replaces the first: its own handle, the topic on it;
 *   the first's handle no longer stops anything, its threads end and it
 *   is freed; one that cannot connect fails (HTTP 404), media no longer
 *   plays, and stopping it clears the topic.
 *
 ****************************************************************************/

static bool aud_stream_replace(FAR struct aud_s *t)
{
  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        aud_stream(t, aud_url("/one"), USE_MEDIA);
        break;

      case 1:
        aud_expect(t, PNUT_STATUS_OK, 0);
        if (t->info.stream_state != S_PLAYING)
          {
            return false;
          }

        aud_stream(t, aud_url("/two"), USE_MEDIA);
        break;

      case 2:
        aud_expect(t, PNUT_STATUS_OK, 0);
        assert_int_equal(t->handle, 2);
        assert_int_equal(t->info.stream, 2);
        assert_true(t->info.stream_state == S_CONNECTING ||
                    t->info.stream_state == S_PLAYING);
        aud_stop(t, 1);
        break;

      case 3:
        aud_expect(t, PNUT_STATUS_NOTFOUND,
                   PNUT_AUDIO_ERROR_CODE_NOT_PLAYING);
        if (t->info.stream_state != S_PLAYING)
          {
            return false;
          }

        /* The first freed once its threads ended */

        if (aud_streams(t) != 1)
          {
            return false;
          }

        aud_stream(t, aud_url("/three"), USE_MEDIA);
        break;

      case 4:
        aud_expect(t, PNUT_STATUS_OK, 0);
        if (t->info.stream_state != S_FAILED)
          {
            return false;
          }

        assert_int_equal(t->info.stream, 3);
        assert_int_equal(t->info.stream_reason, R_HTTP);
        assert_int_equal(t->info.stream_http, 404);
        assert_null(t->audio.stream);
        if (t->info.uses != 0)
          {
            return false;
          }

        aud_stop(t, 3);
        break;

      case 5:
        aud_expect(t, PNUT_STATUS_OK, 0);
        if (t->info.stream != 0)
          {
            return false;
          }

        aud_states(t, 8, S_NONE, S_CONNECTING, S_PLAYING, S_CONNECTING,
                   S_PLAYING, S_CONNECTING, S_FAILED, S_NONE);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: aud_stream_speaker
 *
 * Description:
 *   The speaker failing while a stream plays: FAILED, NO_SPEAKER.
 *
 ****************************************************************************/

static bool aud_stream_speaker(FAR struct aud_s *t)
{
  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        aud_stream(t, aud_url("/live"), USE_MEDIA);
        break;

      case 1:
        aud_expect(t, PNUT_STATUS_OK, 0);
        if (t->info.stream_state != S_PLAYING)
          {
            return false;
          }

        audio_failed(&t->audio, -EIO);
        break;

      case 2:
        if (t->info.stream_state != S_FAILED)
          {
            return false;
          }

        assert_int_equal(t->info.stream_reason, R_NO_SPEAKER);
        assert_int_equal(t->info.uses, 0);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: aud_stream_no_speaker
 *
 * Description:
 *   No speaker: a stream has a handle all the same, and fails at once.
 *
 ****************************************************************************/

static bool aud_stream_no_speaker(FAR struct aud_s *t)
{
  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        aud_stream(t, "http://127.0.0.1:9/live", USE_MEDIA);
        break;

      case 1:
        aud_expect(t, PNUT_STATUS_OK, 0);
        if (t->info.stream != t->handle)
          {
            return false;
          }

        assert_int_equal(t->info.stream_state, S_FAILED);
        assert_int_equal(t->info.stream_reason, R_NO_SPEAKER);
        assert_int_equal(t->wakes, 0);
        break;
    }

  return true;
}

/* The steps from this one on, again */

static void aud_again(FAR struct aud_s *t, int step)
{
  t->step = step - 1;
}

/* The streams stopped all freed, their lookups let go */

static bool aud_reaped(FAR struct aud_s *t)
{
  return aud_streams(t) == (t->audio.stream != NULL) &&
         dns_waiting() == 0;
}

/****************************************************************************
 * Name: aud_ending_after
 *
 * Description:
 *   The gate opened: once the streams stopped are freed, a stream is
 *   taken again, and fails, its host unknown.  The ending tests' last
 *   steps, from step on.
 *
 ****************************************************************************/

static bool aud_ending_after(FAR struct aud_s *t, int step)
{
  if (t->step == step)
    {
      dns_gate(true);
      if (!aud_reaped(t))
        {
          return false;
        }

      aud_stream(t, SLOW_URL, USE_MEDIA);
    }
  else
    {
      aud_expect(t, PNUT_STATUS_OK, 0);
      if (t->info.stream != t->handle ||
          t->info.stream_state != S_FAILED)
        {
          return false;
        }

      assert_int_equal(t->info.stream_reason, R_NO_NETWORK);
    }

  return true;
}

/****************************************************************************
 * Name: aud_ending_stops
 *
 * Description:
 *   Streams looking their names up for ever, each stopped: each Stop is
 *   answered while the lookups still wait, the loop never waiting for a
 *   stream's threads; once AUDIO_STREAMS of them are ending, PlayStream
 *   answers BUSY, FULL (no place left for one more stream's threads);
 *   once their lookups end, it plays again.
 *
 ****************************************************************************/

static bool aud_ending_stops(FAR struct aud_s *t)
{
  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        aud_stream(t, SLOW_URL, USE_MEDIA);
        break;

      case 1:
        aud_expect(t, PNUT_STATUS_OK, 0);
        if (dns_waiting() != t->round + 1)
          {
            return false;
          }

        aud_stop(t, t->handle);
        break;

      case 2:
        aud_expect(t, PNUT_STATUS_OK, 0);
        assert_int_equal(dns_waiting(), t->round + 1);
        if (++t->round < AUDIO_STREAMS)
          {
            aud_again(t, 0);
            break;
          }

        aud_stream(t, SLOW_URL, USE_MEDIA);
        break;

      case 3:
        aud_expect(t, PNUT_STATUS_BUSY, PNUT_AUDIO_ERROR_CODE_FULL);
        assert_null(t->audio.stream);
        assert_int_equal(dns_waiting(), AUDIO_STREAMS);
        break;

      default:
        return aud_ending_after(t, 4);
    }

  return true;
}

/****************************************************************************
 * Name: aud_ending_replaced
 *
 * Description:
 *   Streams looking their names up for ever, each replaced by the next:
 *   AUDIO_STREAMS are taken, one going and the others ending; the next is
 *   refused, BUSY, FULL, the one going still going; it is stopped, the
 *   answer coming while the lookups still wait.
 *
 ****************************************************************************/

static bool aud_ending_replaced(FAR struct aud_s *t)
{
  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        aud_stream(t, SLOW_URL, USE_MEDIA);
        break;

      case 1:
        aud_expect(t, PNUT_STATUS_OK, 0);
        if (dns_waiting() != t->round + 1 || t->info.stream != t->handle)
          {
            return false;
          }

        t->handles[0] = t->handle;
        aud_stream(t, SLOW_URL, USE_MEDIA);
        if (++t->round < AUDIO_STREAMS)
          {
            aud_again(t, 1);
          }

        break;

      case 2:
        aud_expect(t, PNUT_STATUS_BUSY, PNUT_AUDIO_ERROR_CODE_FULL);
        assert_non_null(t->audio.stream);
        assert_int_equal(t->info.stream, t->handles[0]);
        assert_int_equal(t->info.stream_state, S_CONNECTING);
        assert_int_equal(dns_waiting(), AUDIO_STREAMS);
        aud_stop(t, t->handles[0]);
        break;

      case 3:
        aud_expect(t, PNUT_STATUS_OK, 0);
        assert_null(t->audio.stream);
        assert_int_equal(dns_waiting(), AUDIO_STREAMS);
        break;

      default:
        return aud_ending_after(t, 4);
    }

  return true;
}

/****************************************************************************
 * Name: aud_ending_speaker
 *
 * Description:
 *   AUDIO_STREAMS - 1 streams stopped, looking their names up for ever,
 *   and one more going, likewise: the speaker failing ends it, FAILED,
 *   NO_SPEAKER, the loop not waiting for its threads; the next is
 *   refused, BUSY, FULL.
 *
 ****************************************************************************/

static bool aud_ending_speaker(FAR struct aud_s *t)
{
  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        aud_stream(t, SLOW_URL, USE_MEDIA);
        break;

      case 1:
        aud_expect(t, PNUT_STATUS_OK, 0);
        if (dns_waiting() != t->round + 1)
          {
            return false;
          }

        if (t->round == AUDIO_STREAMS - 1)
          {
            audio_failed(&t->audio, -EIO);
            break;
          }

        aud_stop(t, t->handle);
        t->round++;
        aud_again(t, 0);
        break;

      case 2:
        if (t->info.stream_state != S_FAILED)
          {
            return false;
          }

        assert_int_equal(t->info.stream, t->handle);
        assert_int_equal(t->info.stream_reason, R_NO_SPEAKER);
        assert_null(t->audio.stream);
        assert_int_equal(dns_waiting(), AUDIO_STREAMS);
        aud_stream(t, SLOW_URL, USE_MEDIA);
        break;

      case 3:
        aud_expect(t, PNUT_STATUS_BUSY, PNUT_AUDIO_ERROR_CODE_FULL);
        assert_int_equal(dns_waiting(), AUDIO_STREAMS);
        break;

      default:
        return aud_ending_after(t, 4);
    }

  return true;
}

/****************************************************************************
 * Name: aud_media
 *
 * Description:
 *   A caller's media volume: in the mixer once answered, then on the topic
 *   and kept in Settings; above 10 is 10, and a sound plays at it.  Three
 *   set one after the other: each answered with its own, the last kept,
 *   the topic never going back on the way.  The setting changed in
 *   Settings comes in too, and is not written back.
 *
 ****************************************************************************/

static bool aud_media(FAR struct aud_s *t)
{
  int i;

  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        if (t->infos == 0 || !aud_settled(t, 6))
          {
            return false;
          }

        aud_volume(t, 3);
        break;

      case 1:
        aud_expect(t, PNUT_STATUS_OK, 0);
        assert_int_equal(t->nreplied, 1);
        assert_int_equal(t->replied[0], 3);
        assert_int_equal(t->mixed[0], 3);
        if (!aud_settled(t, 3))
          {
            return false;
          }

        aud_get(t, "volume.media");
        break;

      case 2:
        assert_int_equal(t->setting, 3);
        t->nreplied = 0;
        aud_volume(t, 25);
        break;

      case 3:
        aud_expect(t, PNUT_STATUS_OK, 0);
        assert_int_equal(t->nreplied, 1);
        assert_int_equal(t->replied[0], 10);
        assert_int_equal(t->mixed[0], 10);
        if (!aud_settled(t, 10))
          {
            return false;
          }

        aud_get(t, "volume.media");
        break;

      case 4:
        assert_int_equal(t->setting, 10);
        aud_play(t, "long", USE_MEDIA, false);
        break;

      case 5:
        aud_expect(t, PNUT_STATUS_OK, 0);
        assert_true(aud_fill(t, 8));
        assert_int_equal(t->out[0], SAMPLE * 32767 / 32768);
        aud_stop(t, t->handle);
        break;

      case 6:
        aud_expect(t, PNUT_STATUS_OK, 0);
        t->nreplied = 0;
        t->nvolumes = 0;
        aud_volume(t, 7);
        aud_volume(t, 8);
        aud_volume(t, 9);
        break;

      case 7:
        aud_expect(t, PNUT_STATUS_OK, 0);
        assert_int_equal(t->nreplied, 3);
        assert_int_equal(t->replied[0], 7);
        assert_int_equal(t->replied[1], 8);
        assert_int_equal(t->replied[2], 9);

        /* Settled for a while: the topic went only up, to 9 */

        if (!aud_settled(t, 9))
          {
            t->idle = 0;
            return false;
          }

        if (++t->idle < 5)
          {
            return false;
          }

        assert_true(t->nvolumes > 0);
        assert_int_equal(t->volumes[t->nvolumes - 1], 9);
        for (i = 1; i < t->nvolumes; i++)
          {
            assert_true(t->volumes[i] > t->volumes[i - 1]);
          }

        aud_get(t, "volume.media");
        break;

      case 8:
        assert_int_equal(t->setting, 9);

        /* As from the shell: one change in Settings, Audio's own none */

        t->nvolumes = 0;
        t->idle     = 0;
        t->version  = t->settings.version;
        aud_set(t, "volume.media", 5);
        break;

      case 9:
        if (!aud_settled(t, 5))
          {
            t->idle = 0;
            return false;
          }

        if (++t->idle < 5)
          {
            return false;
          }

        assert_int_equal(t->nvolumes, 1);
        assert_int_equal(t->volumes[0], 5);
        assert_int_equal(t->settings.version, t->version + 1);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: aud_media_refused
 *
 * Description:
 *   Settings does not keep the caller's media volume: answered, in effect
 *   at once, then back to the setting's.
 *
 ****************************************************************************/

static bool aud_media_refused(FAR struct aud_s *t)
{
  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        if (t->infos == 0 || !aud_settled(t, 6))
          {
            return false;
          }

        g_aud_deny = true;
        aud_volume(t, 4);
        break;

      case 1:
        aud_expect(t, PNUT_STATUS_OK, 0);
        assert_int_equal(t->nreplied, 1);
        assert_int_equal(t->replied[0], 4);
        if (!aud_settled(t, 6))
          {
            return false;
          }

        g_aud_deny = false;
        assert_int_equal(t->volumes[t->nvolumes - 1], 6);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: aud_media_no_settings
 *
 * Description:
 *   Settings cannot be reached: the media volume refused, nothing changed.
 *
 ****************************************************************************/

static bool aud_media_no_settings(FAR struct aud_s *t)
{
  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        if (t->infos == 0)
          {
            return false;
          }

        assert_int_equal(t->volume, 6);
        aud_volume(t, 4);
        break;

      case 1:
        aud_expect(t, PNUT_STATUS_UNAVAILABLE, PNUT_AUDIO_ERROR_CODE_NONE);
        assert_int_equal(t->nreplied, 0);
        assert_int_equal(t->audio.media, 6);
        assert_int_equal(t->audio.mixer.volume[USE_MEDIA], 6);
        assert_int_equal(t->volume, 6);
        assert_int_equal(t->infos, 1);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: aud_routes
 *
 * Description:
 *   At start the switch goes to the codec, the amplifier left alone.
 *   Route, Telephony's alone: the system UI and the shell refused, nothing
 *   switched.  Telephony's: the modem's audio and the amplifier on, the
 *   topic says routed, every use silent, the alarm too, a sound asked
 *   for meanwhile taken; the output's release (the board's driver then
 *   switches the amplifier off) switches it on again at once.  Given
 *   back: the codec's, the amplifier as the output holds it, what plays
 *   heard again.  Routed again, given back once Telephony's connection
 *   goes.
 *
 ****************************************************************************/

static bool aud_routes(FAR struct aud_s *t)
{
  int16_t media = SAMPLE * 8231 / 32768;
  int i;

  if (t->waiting)
    {
      return false;
    }

  switch (t->step)
    {
      case 0:
        if (!t->tel_open || t->infos == 0)
          {
            return false;
          }

        assert_false(t->info.routed);
        aud_play(t, "long", USE_MEDIA, true);
        break;

      case 1:
        aud_expect(t, PNUT_STATUS_OK, 0);
        t->handles[0] = t->handle;
        assert_true(aud_fill(t, 8));
        assert_int_equal(t->out[0], media);
        t->who = "ui";
        aud_route(t, true);
        break;

      case 2:
        aud_expect(t, PNUT_STATUS_DENIED, PNUT_AUDIO_ERROR_CODE_NONE);
        t->who = NULL;
        aud_route(t, true);
        break;

      case 3:
        aud_expect(t, PNUT_STATUS_DENIED, PNUT_AUDIO_ERROR_CODE_NONE);
        assert_false(t->audio.routed);
        assert_string_equal(t->lines, SEL_OFF);
        t->lines[0] = '\0';
        t->who = "telephony";
        aud_route(t, true);
        break;

      case 4:
        aud_expect(t, PNUT_STATUS_OK, 0);
        if (!t->info.routed)
          {
            return false;
          }

        assert_string_equal(t->lines, SEL_ON AMP_ON);
        assert_true(aud_fill(t, 8));
        assert_int_equal(t->out[0], 0);
        aud_play(t, "beep", USE_ALARM, false);
        break;

      case 5:
        aud_expect(t, PNUT_STATUS_OK, 0);
        assert_true(aud_fill(t, BEEP_FRAMES * 3));
        for (i = 0; i < BEEP_FRAMES * 3 * MIXER_CHANNELS; i++)
          {
            assert_int_equal(t->out[i], 0);
          }

        assert_true(aud_fill(t, 4));      /* The beep over, media goes */
        fake_reserved(t, true);
        assert_string_equal(t->lines, SEL_ON AMP_ON);
        fake_reserved(t, false);
        assert_string_equal(t->lines, SEL_ON AMP_ON AMP_ON);
        break;

      case 6:

        /* The output holds the codec's again as the route goes */

        fake_reserved(t, true);
        aud_route(t, false);
        break;

      case 7:
        aud_expect(t, PNUT_STATUS_OK, 0);
        if (t->info.routed)
          {
            return false;
          }

        assert_string_equal(t->lines, SEL_ON AMP_ON AMP_ON SEL_OFF AMP_ON);
        assert_true(aud_fill(t, 8));
        assert_int_equal(t->out[0], media);

        /* Not routed: a release is the driver's alone */

        fake_reserved(t, false);
        t->mark = aud_now();
        break;

      case 8:
        if (aud_now() - t->mark < 100)
          {
            return false;
          }

        assert_string_equal(t->lines, SEL_ON AMP_ON AMP_ON SEL_OFF AMP_ON);
        t->lines[0] = '\0';
        aud_route(t, true);
        break;

      case 9:
        aud_expect(t, PNUT_STATUS_OK, 0);
        if (!t->info.routed)
          {
            return false;
          }

        assert_string_equal(t->lines, SEL_ON AMP_ON);
        pnut_audio_disconnect(&t->tel);
        t->tel_open = false;
        t->tel_gone = true;
        t->mark     = aud_now();
        break;

      case 10:
        if (t->info.routed)
          {
            return false;
          }

        assert_true(aud_now() - t->mark <= 5 * AUDIO_ROUTE_MS);
        assert_false(t->audio.routed);
        assert_string_equal(t->lines, SEL_ON AMP_ON SEL_OFF AMP_OFF);
        assert_true(aud_fill(t, 8));
        assert_int_equal(t->out[0], media);
        aud_stop(t, t->handles[0]);
        break;

      case 11:
        aud_expect(t, PNUT_STATUS_OK, 0);
        break;
    }

  return true;
}

/****************************************************************************
 * Name: aud_run
 ****************************************************************************/

static void aud_tick(FAR struct pnut_loop_s *loop,
                     FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct aud_s *t = arg;

  if (t->step > t->last || !t->steps(t))
    {
      return;
    }

  if (t->step++ == t->last)
    {
      pnut_loop_stop(loop, 0);
    }
}

static void aud_state(FAR struct pnut_audio_info_reader_s *reader,
                      FAR const pnut_audio_info_t *msg, FAR void *arg)
{
  FAR struct aud_s *t = arg;

  if ((t->infos == 0 || msg->volume_media != t->volume) &&
      t->nvolumes < AUD_VOLUMES)
    {
      t->volumes[t->nvolumes++] = msg->volume_media;
    }

  t->uses   = msg->uses;
  t->volume = msg->volume_media;
  t->infos++;
  t->info = *msg;
  if (t->nstates < STATES && (t->nstates == 0 ||
      t->states[t->nstates - 1] != (int)msg->stream_state))
    {
      t->states[t->nstates++] = msg->stream_state;
    }
}

static void aud_tel_state(FAR struct pnut_audio_client_s *client,
                          bool connected, FAR void *arg)
{
  FAR struct aud_s *t = arg;

  t->tel_open = connected;
}

static int aud_start(FAR struct pnut_module_s *module,
                     FAR struct pnut_loop_s *loop)
{
  FAR struct aud_s *t = (FAR struct aud_s *)
    ((FAR uint8_t *)module - offsetof(struct aud_s, module));

  assert_int_equal(pnut_audio_info_subscribe(loop, aud_state, t,
                                             &t->reader), 0);
  assert_int_equal(pnut_audio_connect(loop, AUDIO_SERVICE, NULL, NULL,
                                      &t->client), 0);
  assert_int_equal(pnut_settings_connect(loop, SETTINGS_SERVICE, NULL, NULL,
                                         &t->other), 0);
  assert_int_equal(pnut_services_serve(loop, "services", 0,
                                       &g_fake_services, t, &t->services),
                   0);
  assert_int_equal(pnut_audio_connect(loop, AUDIO_SERVICE, aud_tel_state, t,
                                      &t->tel), 0);
  assert_int_equal(pnut_timer_start(loop, 20, 20, aud_tick, t, NULL), 0);
  pnut_module_ready(module);
  return 0;
}

static void aud_stop_module(FAR struct pnut_module_s *module,
                            FAR struct pnut_loop_s *loop)
{
  FAR struct aud_s *t = (FAR struct aud_s *)
    ((FAR uint8_t *)module - offsetof(struct aud_s, module));

  pnut_audio_info_unsubscribe(&t->reader);
  pnut_audio_disconnect(&t->client);
  if (!t->tel_gone)
    {
      pnut_audio_disconnect(&t->tel);
    }

  pnut_settings_disconnect(&t->other);
  pnut_services_close(&t->services);
}

static void aud_timeout(FAR struct pnut_loop_s *loop,
                        FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_loop_stop(loop, -ETIMEDOUT);
}

/* Audio's settings are the media program's */

static int aud_who(FAR void *arg, pid_t pid, FAR const char **programp)
{
  *programp = "media";
  return OK;
}

static bool aud_runs(FAR void *arg, FAR const char *program,
                     FAR const char *service)
{
  return strcmp(program, "media") == 0 && !g_aud_deny;
}

static void aud_run(aud_step_t steps, int last, int flags)
{
  static const struct settings_limits_s limits =
  {
    .owners   = 4,
    .per_owner = 16,
    .secrets  = 2,
  };

  FAR struct aud_s *t = calloc(1, sizeof(*t));
  struct pnut_loop_config_s config;
  struct settings_config_s sconfig;
  struct audio_config_s aconfig;
  char cmd[96];
  int ret;

  assert_non_null(t);
  t->steps      = steps;
  t->last       = last;
  t->who        = "telephony";
  t->open_fails = (flags & AUD_OPEN_FAILS) != 0;
  g_aud_deny    = false;

  snprintf(t->dir, sizeof(t->dir), "/tmp/pnut-audio-%d", (int)getpid());
  snprintf(t->sdir, sizeof(t->sdir), "%s/s", t->dir);
  snprintf(t->sounds, sizeof(t->sounds), "%s/sounds", t->dir);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", t->dir);
  assert_int_equal(system(cmd), 0);
  assert_int_equal(mkdir(t->dir, 0700), 0);
  assert_int_equal(mkdir(t->sdir, 0700), 0);
  assert_int_equal(mkdir(t->sounds, 0700), 0);

  /* Two sounds; and what is not one: another file, a broken WAV, a name
   * too long
   */

  write_wav(t->sounds, "beep.wav", BEEP_FRAMES);
  write_wav(t->sounds, "long.wav", 16000);
  write_wav(t->sounds, "a-name-far-too-long.wav", BEEP_FRAMES);
  write_file(t->sounds, "bad.wav", "RIFF");
  write_file(t->sounds, "notes.txt", "not a sound");

  pnut_loop_defaults(&config);
  config.rundir = t->dir;
  assert_int_equal(pnut_loop_create(&config, &t->loop), 0);

  if ((flags & AUD_NO_SETTINGS) == 0)
    {
      memset(&sconfig, 0, sizeof(sconfig));
      sconfig.dir    = t->sdir;
      sconfig.limits = limits;
      sconfig.delay  = 20;
      sconfig.who    = aud_who;
      sconfig.runs   = aud_runs;
      settings_init(&t->settings, &sconfig);
      assert_int_equal(pnut_module_add(t->loop, &t->settings.module), 0);
    }

  memset(&aconfig, 0, sizeof(aconfig));
  aconfig.ops      = &g_fake;
  aconfig.arg      = t;
  aconfig.device   = "/dev/fake_pcm";
  aconfig.sounds   = t->sounds;
  aconfig.highpass = 0;           /* The samples exact */
  aconfig.stream_timeout_ms = 2000;
  aconfig.services = "services";
  aconfig.sel      = SEL;
  aconfig.amp      = AMP;
  audio_init(&t->audio, &aconfig);
  assert_int_equal(pnut_module_add(t->loop, &t->audio.module), 0);

  t->module.name  = "test";
  t->module.start = aud_start;
  t->module.stop  = aud_stop_module;
  assert_int_equal(pnut_module_add(t->loop, &t->module), 0);

  pnut_timer_start(t->loop, 10000, 0, aud_timeout, NULL, NULL);
  ret = pnut_loop_run(t->loop);
  pnut_loop_destroy(t->loop);
  if ((flags & AUD_NO_SETTINGS) == 0)
    {
      settings_deinit(&t->settings);
    }

  assert_int_equal(ret, 0);
  assert_int_equal(t->step, last + 1);
  assert_false(t->opened);        /* Closed when the module stopped */
  assert_int_equal(t->audio.nsounds, 0);
  assert_int_equal(system(cmd), 0);
  free(t);
}

static void test_audio_plays(void **state)
{
  aud_run(aud_plays, 4, 0);
}

static void test_audio_errors(void **state)
{
  aud_run(aud_errors, 10, 0);
}

static void test_audio_volumes(void **state)
{
  aud_run(aud_volumes, 8, 0);
}

static void test_audio_no_speaker(void **state)
{
  aud_run(aud_no_speaker, 1, AUD_OPEN_FAILS);
}

static void test_audio_route(void **state)
{
  aud_run(aud_routes, 11, 0);
}

static void test_audio_media_volume(void **state)
{
  aud_run(aud_media, 9, 0);
}

static void test_audio_media_refused(void **state)
{
  aud_run(aud_media_refused, 1, 0);
}

static void test_audio_media_no_settings(void **state)
{
  aud_run(aud_media_no_settings, 1, AUD_NO_SETTINGS);
}

static void test_audio_stream_refused(void **state)
{
  aud_run(aud_stream_refused, 7, 0);
}

/* The tests' server: a stream for each connection, n of them, of seconds
 * of silent frames, waiting after them
 */

static FAR struct fake_server_s *aud_server(int n, int seconds)
{
  FAR struct fake_server_s *srv = fake_server_new(n);
  int i;

  for (i = 0; i < n; i++)
    {
      fake_server_reply(srv, i, OK_HEAD);
      fake_server_body(srv, i, g_frame, FRAME_BYTES, seconds * FRAMES_1S,
                       0);
    }

  return srv;
}

static void test_audio_stream_plays(void **state)
{
  FAR struct fake_server_s *srv = aud_server(1, 20);

  srv->stall[0] = true;
  fake_server_go(srv);
  aud_run(aud_stream_plays, 4, 0);
  fake_server_end(srv);
}

static void test_audio_stream_replace(void **state)
{
  FAR struct fake_server_s *srv = aud_server(3, 20);

  /* Each served until its client goes: the next then */

  fake_server_reply(srv, 2, "HTTP/1.1 404 Not Found\r\n"
                    "Content-Length: 0\r\n\r\n");
  srv->body[2] = NULL;
  fake_server_go(srv);
  aud_run(aud_stream_replace, 5, 0);
  fake_server_end(srv);
}

static void test_audio_stream_speaker(void **state)
{
  FAR struct fake_server_s *srv = aud_server(1, 20);

  srv->stall[0] = true;
  fake_server_go(srv);
  aud_run(aud_stream_speaker, 2, 0);
  fake_server_end(srv);
}

static void test_audio_stream_no_speaker(void **state)
{
  aud_run(aud_stream_no_speaker, 1, AUD_OPEN_FAILS);
}

static void test_audio_stream_ending_stops(void **state)
{
  dns_shut();
  aud_run(aud_ending_stops, 5, 0);
}

static void test_audio_stream_ending_replaced(void **state)
{
  dns_shut();
  aud_run(aud_ending_replaced, 5, 0);
}

static void test_audio_stream_ending_speaker(void **state)
{
  dns_shut();
  aud_run(aud_ending_speaker, 5, 0);
}

/* The output's clock (output.c), on a clock of the test's own: buffers of
 * the output's size coming back from the driver, as they play, much
 * faster, or late and then together.  Times as the device reads them: in
 * 10 ms ticks.
 */

static void clock_at(FAR struct timespec *ts, uint64_t ns)
{
  ns         -= ns % CLOCK_TICK_NS;
  ts->tv_sec  = 1000 + ns / 1000000000;
  ts->tv_nsec = ns % 1000000000;
}

static void clock_start(FAR struct audio_clock_s *c, uint64_t ns)
{
  struct timespec now;

  clock_at(&now, ns);
  audio_clock_start(c, &now);
}

static bool clock_back(FAR struct audio_clock_s *c, uint64_t ns)
{
  struct timespec now;

  clock_at(&now, ns);
  return audio_clock_back(c, &now, CLOCK_FRAMES);
}

/* As they play, the first a buffer's time after the start: never failing,
 * over a long time
 */

static void test_audio_clock_steady(void **state)
{
  struct audio_clock_s c;
  uint32_t k;

  clock_start(&c, 0);
  for (k = 1; k <= 100000; k++)
    {
      assert_false(clock_back(&c, k * CLOCK_PLAY_NS));
    }
}

/* Back at once, as when the I2S cannot allocate its internal buffer:
 * failing within a window; and at 40% of their time too, but not at 60%
 */

static void test_audio_clock_fast(void **state)
{
  static const uint64_t every[] =
  {
    100000,                       /* The thread circling: 0.1 ms */
    CLOCK_PLAY_NS * 4 / 10,
  };

  struct audio_clock_s c;
  uint32_t k;
  int i;

  for (i = 0; i < sizeof(every) / sizeof(every[0]); i++)
    {
      clock_start(&c, 0);
      for (k = 1; !clock_back(&c, k * every[i]); k++)
        {
          assert_true(k < AUDIO_CLOCK_BUFFERS);
        }

      assert_int_equal(k, AUDIO_CLOCK_BUFFERS);
    }

  clock_start(&c, 0);
  for (k = 1; k <= 1000; k++)
    {
      assert_false(clock_back(&c, k * (CLOCK_PLAY_NS * 6 / 10)));
    }
}

/* Half an hour as they play (a radio), then back at once: failing within
 * two windows all the same, not after as many buffers again
 */

static void test_audio_clock_late_failure(void **state)
{
  const uint32_t steady = 30 * 60 * MIXER_RATE / CLOCK_FRAMES;
  struct audio_clock_s c;
  uint64_t ns;
  uint32_t k;

  clock_start(&c, 0);
  for (k = 1; k <= steady; k++)
    {
      assert_false(clock_back(&c, k * CLOCK_PLAY_NS));
    }

  ns = steady * CLOCK_PLAY_NS;
  for (k = 1; ; k++)
    {
      ns += 100000;
      if (clock_back(&c, ns))
        {
          break;
        }

      assert_true(k < 2 * AUDIO_CLOCK_BUFFERS);
    }
}

/* The thread held off for a while: the four buffers back together after
 * it, then as they play again.  Never failing, wherever the hold falls in
 * a window.
 */

static void test_audio_clock_held_off(void **state)
{
  static const uint64_t holds[] =
  {
    100000000,
    1000000000,
  };

  struct audio_clock_s c;
  uint64_t ns;
  uint32_t k;
  int offset;
  int h;
  int j;

  for (h = 0; h < sizeof(holds) / sizeof(holds[0]); h++)
    {
      for (offset = 0; offset < AUDIO_CLOCK_BUFFERS; offset++)
        {
          clock_start(&c, 0);
          for (k = 1; k <= 3 * AUDIO_CLOCK_BUFFERS + offset; k++)
            {
              assert_false(clock_back(&c, k * CLOCK_PLAY_NS));
            }

          ns = (k - 1) * CLOCK_PLAY_NS + holds[h];
          for (j = 0; j < 4; j++)
            {
              assert_false(clock_back(&c, ns));
            }

          for (k = 1; k <= 4 * AUDIO_CLOCK_BUFFERS; k++)
            {
              assert_false(clock_back(&c, ns + k * CLOCK_PLAY_NS));
            }
        }
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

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
    cmocka_unit_test(test_audio_plays),
    cmocka_unit_test(test_audio_errors),
    cmocka_unit_test(test_audio_volumes),
    cmocka_unit_test(test_audio_no_speaker),
    cmocka_unit_test(test_audio_route),
    cmocka_unit_test(test_audio_media_volume),
    cmocka_unit_test(test_audio_media_refused),
    cmocka_unit_test(test_audio_media_no_settings),
    cmocka_unit_test(test_audio_stream_refused),
    cmocka_unit_test(test_audio_stream_plays),
    cmocka_unit_test(test_audio_stream_replace),
    cmocka_unit_test(test_audio_stream_speaker),
    cmocka_unit_test(test_audio_stream_no_speaker),
    cmocka_unit_test(test_audio_stream_ending_stops),
    cmocka_unit_test(test_audio_stream_ending_replaced),
    cmocka_unit_test(test_audio_stream_ending_speaker),
    cmocka_unit_test(test_audio_clock_steady),
    cmocka_unit_test(test_audio_clock_fast),
    cmocka_unit_test(test_audio_clock_late_failure),
    cmocka_unit_test(test_audio_clock_held_off),
  };

  g_getaddrinfo = dlsym(RTLD_NEXT, "getaddrinfo");
  if (g_getaddrinfo == NULL)
    {
      fprintf(stderr, "No getaddrinfo()\n");
      return 1;
    }

  return cmocka_run_group_tests_name("audio", tests, NULL, NULL);
}
