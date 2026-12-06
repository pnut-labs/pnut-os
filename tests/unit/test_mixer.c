/****************************************************************************
 * pnut-os/tests/unit/test_mixer.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Audio's mixer and WAV reader (RFC 0032): pure computation, no device. */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <cmocka.h>

#include "mixer.h"
#include "wav.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define USE_MEDIA         0
#define USE_INTERFACE     1
#define USE_NOTIFICATION  2
#define USE_RING          3
#define USE_ALARM         4

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A WAV file in memory: a header, an optional chunk before "fmt ", and the
 * data
 */

static size_t make_wav(FAR uint8_t *buf, uint16_t format, uint16_t channels,
                       uint32_t rate, uint16_t bits,
                       FAR const uint8_t *pcm, uint32_t size, bool list)
{
  size_t off = 0;
  uint32_t riff;

  memcpy(buf + off, "RIFF", 4);
  off += 8;
  memcpy(buf + off, "WAVE", 4);
  off += 4;

  if (list)
    {
      memcpy(buf + off, "LIST", 4);
      buf[off + 4] = 3;           /* An odd size: padded */
      buf[off + 5] = 0;
      buf[off + 6] = 0;
      buf[off + 7] = 0;
      off += 8 + 4;
    }

  memcpy(buf + off, "fmt ", 4);
  buf[off + 4]  = 16;
  buf[off + 5]  = 0;
  buf[off + 6]  = 0;
  buf[off + 7]  = 0;
  buf[off + 8]  = format & 0xff;
  buf[off + 9]  = format >> 8;
  buf[off + 10] = channels;
  buf[off + 11] = 0;
  memcpy(buf + off + 12, &rate, 4);
  memset(buf + off + 16, 0, 6);
  buf[off + 22] = bits;
  buf[off + 23] = 0;
  off += 24;

  memcpy(buf + off, "data", 4);
  memcpy(buf + off + 4, &size, 4);
  memcpy(buf + off + 8, pcm, size);
  off += 8 + size;

  riff = (uint32_t)(off - 8);
  memcpy(buf + 4, &riff, 4);
  return off;
}

/* A sound of n frames at a rate, every sample v, mono */

static void make_sound(FAR struct mixer_sound_s *s, FAR int16_t *samples,
                       uint32_t n, uint32_t rate, int16_t v)
{
  uint32_t i;

  for (i = 0; i < n; i++)
    {
      samples[i] = v;
    }

  s->samples  = samples;
  s->frames   = n;
  s->rate     = rate;
  s->channels = 1;
}

/* A stream's ring of n frames (one always empty), its use */

static void make_ring(FAR struct mixer_stream_s *r, FAR int16_t *frames,
                      uint32_t n, uint8_t use)
{
  memset(r, 0, sizeof(*r));
  r->frames = frames;
  r->size   = n;
  r->use    = use;
}

/* Frames written into a ring as its producer does, every sample v */

static void ring_put(FAR struct mixer_stream_s *r, uint32_t n, int16_t v)
{
  uint32_t i;
  int c;

  assert_true(mixer_stream_room(r) >= n);
  for (i = 0; i < n; i++)
    {
      for (c = 0; c < MIXER_CHANNELS; c++)
        {
          r->frames[r->head * MIXER_CHANNELS + c] = v;
        }

      r->head = r->head + 1 == r->size ? 0 : r->head + 1;
    }
}

/* A stream's sample i, channel c: a ramp up (0), or down at half its
 * slope (1), so that their average is neither of them, nor silence; wrapping
 * every 16000 frames
 */

static int16_t ramp(uint32_t i, int c)
{
  int32_t v = (int32_t)(i % 16000) * 2;

  return (int16_t)(c == 0 ? v : -v / 2);
}

/* What a resampler should give at its output frame n: the input
 * interpolated linearly at n * rate / MIXER_RATE
 */

static double ramp_at(uint64_t n, uint32_t rate, int c)
{
  uint64_t num = n * rate;
  uint32_t k = (uint32_t)(num / MIXER_RATE);
  double frac = (double)(num % MIXER_RATE) / MIXER_RATE;

  return ramp(k, c) + (ramp(k + 1, c) - ramp(k, c)) * frac;
}

/* What the ring should hold at output frame n, channel c, of a stream of
 * so many channels: the input's own, but a stereo one's two averaged on a
 * mono output
 */

static double ramp_out(uint64_t n, uint32_t rate, int channels, int c)
{
  if (channels == 1)
    {
      return ramp_at(n, rate, 0);
    }

  if (MIXER_CHANNELS == 1)
    {
      return (ramp_at(n, rate, 0) + ramp_at(n, rate, 1)) / 2;
    }

  return ramp_at(n, rate, c);
}

/****************************************************************************
 * Name: test_wav_formats
 ****************************************************************************/

static void test_wav_formats(void **state)
{
  static const uint8_t pcm16[] =
  {
    0x00, 0x10, 0x00, 0xf0           /* 4096, -4096 */
  };

  static const uint8_t pcm8[] =
  {
    0x80, 0xc0, 0x40                 /* 0, 16384, -16384 */
  };

  static const uint8_t pcm24[] =
  {
    0x00, 0x00, 0x20, 0xff, 0xff, 0xff   /* 0x200000, -1 */
  };

  struct mixer_sound_s s;
  uint8_t buf[128];
  size_t n;

  n = make_wav(buf, 1, 1, 16000, 16, pcm16, sizeof(pcm16), true);
  assert_int_equal(wav_parse(buf, n, &s), 0);
  assert_int_equal(s.frames, 2);
  assert_int_equal(s.rate, 16000);
  assert_int_equal(s.channels, 1);
  assert_int_equal(s.samples[0], 4096);
  assert_int_equal(s.samples[1], -4096);
  wav_free(&s);

  n = make_wav(buf, 1, 1, 8000, 8, pcm8, sizeof(pcm8), false);
  assert_int_equal(wav_parse(buf, n, &s), 0);
  assert_int_equal(s.frames, 3);
  assert_int_equal(s.samples[0], 0);
  assert_int_equal(s.samples[1], 16384);
  assert_int_equal(s.samples[2], -16384);
  wav_free(&s);

  n = make_wav(buf, 1, 2, 48000, 24, pcm24, sizeof(pcm24), false);
  assert_int_equal(wav_parse(buf, n, &s), 0);
  assert_int_equal(s.frames, 1);
  assert_int_equal(s.channels, 2);
  assert_int_equal(s.samples[0], 0x2000);
  assert_int_equal(s.samples[1], -1);
  wav_free(&s);

  /* Refused: not PCM, extensible with no sub-format to say PCM, three
   * channels, no data, not RIFF
   */

  n = make_wav(buf, 3, 1, 16000, 16, pcm16, sizeof(pcm16), false);
  assert_int_equal(wav_parse(buf, n, &s), -EINVAL);
  n = make_wav(buf, 0xfffe, 1, 16000, 16, pcm16, sizeof(pcm16), false);
  assert_int_equal(wav_parse(buf, n, &s), -EINVAL);
  n = make_wav(buf, 1, 3, 16000, 16, pcm16, sizeof(pcm16), false);
  assert_int_equal(wav_parse(buf, n, &s), -EINVAL);
  n = make_wav(buf, 1, 1, 16000, 16, pcm16, 0, false);
  assert_int_equal(wav_parse(buf, n, &s), -EINVAL);
  memcpy(buf, "RIFX", 4);
  assert_int_equal(wav_parse(buf, n, &s), -EINVAL);
}

/****************************************************************************
 * Name: test_mixer_basic
 *
 * Description:
 *   A sound at the output's rate at volume 10 passes as it is, frame by
 *   frame, and ends with its handle; one at half the rate lasts twice as
 *   long, its samples interpolated.
 *
 ****************************************************************************/

static void test_mixer_basic(void **state)
{
  struct mixer_s m;
  struct mixer_sound_s s;
  struct mixer_sound_s r;
  int16_t samples[8];
  int16_t ramp[2] =
    {
      0, 1000
    };

  int16_t out[16 * MIXER_CHANNELS];
  uint32_t ended[MIXER_VOICES];

  mixer_init(&m, 0);
  m.volume[USE_MEDIA] = 10;
  make_sound(&s, samples, 4, MIXER_RATE, 10000);
  assert_int_equal(mixer_add(&m, &s, USE_MEDIA, false, 7), 0);
  assert_int_equal(mixer_uses(&m), 1u << USE_MEDIA);

  assert_int_equal(mixer_fill(&m, out, 6, ended), 1);
  assert_int_equal(ended[0], 7);
  assert_int_equal(out[0], 9999);
  assert_int_equal(out[1 * MIXER_CHANNELS], 9999);
  assert_int_equal(out[3 * MIXER_CHANNELS], 9999);
  assert_int_equal(out[4 * MIXER_CHANNELS], 0);   /* Over */
  assert_int_equal(mixer_uses(&m), 0);

  /* Two frames at 24 kHz: four at 48 kHz, the second halfway */

  r.samples  = ramp;
  r.frames   = 2;
  r.rate     = MIXER_RATE / 2;
  r.channels = 1;
  assert_int_equal(mixer_add(&m, &r, USE_MEDIA, false, 8), 0);
  assert_int_equal(mixer_fill(&m, out, 5, ended), 1);
  assert_int_equal(out[0], 0);
  assert_int_equal(out[1 * MIXER_CHANNELS], 499);
  assert_int_equal(out[2 * MIXER_CHANNELS], 999);
  assert_int_equal(out[4 * MIXER_CHANNELS], 0);
}

/****************************************************************************
 * Name: test_mixer_stereo
 *
 * Description:
 *   A stereo WAV plays on the mono output as its two channels averaged,
 *   (L + R) / 2, not its left one, and never overflowing at the extremes;
 *   resampled, the average interpolated.
 *
 ****************************************************************************/

static void test_mixer_stereo(void **state)
{
  /* Left, right, a frame at a time */

  static const int16_t lr[] =
  {
    10000, 2000,
    32767, 32767,
    -32768, -32768,
    32767, -32768,
    -3001, 0
  };

  static const int16_t slow[] =
  {
    0, 1000,
    2000, 3000
  };

  struct mixer_s m;
  struct mixer_sound_s s;
  uint8_t buf[128];
  int16_t out[8 * MIXER_CHANNELS];
  uint32_t ended[MIXER_VOICES];
  size_t n;

  assert_int_equal(MIXER_CHANNELS, 1);

  /* At the output's rate, volume 10 (32767 / 32768) */

  n = make_wav(buf, 1, 2, MIXER_RATE, 16, (FAR const uint8_t *)lr,
               sizeof(lr), false);
  assert_int_equal(wav_parse(buf, n, &s), 0);
  assert_int_equal(s.channels, 2);
  assert_int_equal(s.frames, 5);

  mixer_init(&m, 0);
  m.volume[USE_MEDIA] = 10;
  assert_int_equal(mixer_add(&m, &s, USE_MEDIA, false, 1), 0);
  assert_int_equal(mixer_fill(&m, out, 6, ended), 1);
  assert_int_equal(ended[0], 1);
  assert_int_equal(out[0], 5999);         /* 6000, not the left's 10000 */
  assert_int_equal(out[1], 32766);        /* 32767, not wrapped */
  assert_int_equal(out[2], -32767);       /* -32768, not wrapped */
  assert_int_equal(out[3], 0);            /* -1 / 2 */
  assert_int_equal(out[4], -1500);
  assert_int_equal(out[5], 0);            /* Over */
  wav_free(&s);

  /* At half the rate: 500, 2500, and between them 1500 (the left alone
   * would be 1000)
   */

  n = make_wav(buf, 1, 2, MIXER_RATE / 2, 16, (FAR const uint8_t *)slow,
               sizeof(slow), false);
  assert_int_equal(wav_parse(buf, n, &s), 0);
  assert_int_equal(mixer_add(&m, &s, USE_MEDIA, false, 2), 0);
  assert_int_equal(mixer_fill(&m, out, 5, ended), 1);
  assert_int_equal(ended[0], 2);
  assert_int_equal(out[0], 499);
  assert_int_equal(out[1], 1499);
  assert_int_equal(out[2], 2499);
  assert_int_equal(out[3], 2499);
  assert_int_equal(out[4], 0);
  wav_free(&s);
}

/****************************************************************************
 * Name: test_mixer_uses
 *
 * Description:
 *   Volumes scale each use; a ring mutes media, a notification ducks it by
 *   12 dB, the interface mixes in as it is; an alarm at volume 0 still
 *   sounds.
 *
 ****************************************************************************/

static void test_mixer_uses(void **state)
{
  struct mixer_s m;
  struct mixer_sound_s a;
  struct mixer_sound_s b;
  int16_t sa[64];
  int16_t sb[64];
  int16_t out[4 * MIXER_CHANNELS];
  uint32_t ended[MIXER_VOICES];

  mixer_init(&m, 0);
  make_sound(&a, sa, 64, MIXER_RATE, 10000);
  make_sound(&b, sb, 64, MIXER_RATE, 1000);

  /* Volume 6: -12 dB */

  assert_int_equal(mixer_add(&m, &a, USE_MEDIA, true, 1), 0);
  mixer_fill(&m, out, 1, ended);
  assert_int_equal(out[0], 10000 * 8231 / 32768);

  /* With a ring: muted, the ring alone */

  m.volume[USE_RING] = 10;
  assert_int_equal(mixer_add(&m, &b, USE_RING, true, 2), 0);
  mixer_fill(&m, out, 1, ended);
  assert_int_equal(out[0], 999);
  assert_int_equal(mixer_remove(&m, 2), 0);

  /* With a notification: ducked, both */

  assert_int_equal(mixer_add(&m, &b, USE_NOTIFICATION, true, 3), 0);
  mixer_fill(&m, out, 1, ended);
  assert_int_equal(out[0], (10000 * (8231 * 8192 / 32768)) / 32768 +
                           1000 * 8231 / 32768);
  assert_int_equal(mixer_remove(&m, 3), 0);

  /* With the interface's: both as they are */

  assert_int_equal(mixer_add(&m, &b, USE_INTERFACE, true, 4), 0);
  mixer_fill(&m, out, 1, ended);
  assert_int_equal(out[0], 10000 * 8231 / 32768 + 1000 * 8231 / 32768);
  assert_int_equal(mixer_remove(&m, 4), 0);
  assert_int_equal(mixer_remove(&m, 1), 0);
  assert_int_equal(mixer_remove(&m, 1), -ENOENT);

  /* An alarm at volume 0: at 1 */

  m.volume[USE_ALARM] = 0;
  assert_int_equal(mixer_add(&m, &a, USE_ALARM, false, 5), 0);
  mixer_fill(&m, out, 1, ended);
  assert_int_equal(out[0], 10000 * 1463 / 32768);
}

/****************************************************************************
 * Name: test_mixer_limits
 *
 * Description:
 *   A looping sound goes on until removed; a fifth voice is refused; the
 *   high-pass takes a constant away.
 *
 ****************************************************************************/

static void test_mixer_limits(void **state)
{
  struct mixer_s m;
  struct mixer_sound_s s;
  struct mixer_sound_s p;
  int16_t samples[4];
  int16_t poison[8];
  int16_t out[400 * MIXER_CHANNELS];
  uint32_t ended[MIXER_VOICES];
  int i;

  mixer_init(&m, 0);
  make_sound(&s, samples, 4, MIXER_RATE, 1000);
  for (i = 0; i < MIXER_VOICES; i++)
    {
      assert_int_equal(mixer_add(&m, &s, USE_MEDIA, true, 10 + i), 0);
    }

  assert_int_equal(mixer_add(&m, &s, USE_MEDIA, true, 20), -ENOSPC);
  assert_int_equal(mixer_fill(&m, out, 100, ended), 0);
  for (i = 0; i < MIXER_VOICES; i++)
    {
      assert_int_equal(mixer_remove(&m, 10 + i), 0);
    }

  /* A looping sound of one frame at three times the output's rate, poison
   * past it: each output frame passes its end three times over, and only
   * its one sample is ever read
   */

  poison[0] = 1000;
  for (i = 1; i < 8; i++)
    {
      poison[i] = -32768;
    }

  p.samples  = poison;
  p.frames   = 1;
  p.rate     = MIXER_RATE * 3;
  p.channels = 1;
  assert_int_equal(mixer_add(&m, &p, USE_MEDIA, true, 40), 0);
  assert_int_equal(mixer_fill(&m, out, 100, ended), 0);
  for (i = 0; i < 100 * MIXER_CHANNELS; i++)
    {
      assert_int_equal(out[i], 1000 * 8231 / 32768);
    }

  assert_int_equal(mixer_remove(&m, 40), 0);

  /* A constant through the high-pass at 300 Hz fades out */

  mixer_init(&m, 300);
  m.volume[USE_MEDIA] = 10;
  assert_int_equal(mixer_add(&m, &s, USE_MEDIA, true, 30), 0);
  mixer_fill(&m, out, 400, ended);
  assert_true(out[0] > 900);
  assert_true(abs(out[399 * MIXER_CHANNELS]) < 20);
}

/****************************************************************************
 * Name: test_mixer_resample
 *
 * Description:
 *   A stream's frames resampled into its ring: 44.1 kHz stereo in MP3's
 *   frames of 1152, its two channels averaged on the mono output,
 *   interpolated across them, a second of it 48000 frames (give or take
 *   one); 22.05 kHz and 32 kHz mono, each channel the same; 48 kHz as it
 *   is; a block at another rate starts afresh.
 *
 ****************************************************************************/

static void test_mixer_resample(void **state)
{
  static const uint32_t rates[] =
  {
    44100, 22050, 32000, 48000
  };

  struct mixer_resampler_s rs;
  struct mixer_stream_s r;
  FAR int16_t *ring;
  int16_t in[1152 * 2];
  uint64_t out;                   /* Output frames so far */
  uint32_t total;                 /* Input frames so far */
  uint32_t got;
  uint32_t i;
  uint32_t j;
  int channels;
  int k;
  int c;

  ring = malloc(4096 * MIXER_CHANNELS * sizeof(int16_t));
  assert_non_null(ring);

  for (k = 0; k < (int)(sizeof(rates) / sizeof(rates[0])); k++)
    {
      channels = rates[k] == 44100 ? 2 : 1;
      memset(&rs, 0, sizeof(rs));
      make_ring(&r, ring, 4096, USE_MEDIA);
      out   = 0;
      total = 0;

      /* A second, a frame of 1152 at a time */

      while (total < rates[k])
        {
          for (i = 0; i < 1152; i++)
            {
              for (c = 0; c < channels; c++)
                {
                  in[i * channels + c] = ramp(total + i, c);
                }
            }

          assert_true(mixer_resample_most(1152, rates[k]) <=
                      mixer_stream_room(&r));
          got = mixer_resample(&rs, in, 1152, rates[k], channels, &r);
          assert_true(got <= mixer_resample_most(1152, rates[k]));
          assert_int_equal(mixer_stream_level(&r), got);

          /* Each frame as the ramp has it, every channel (mono's the
           * same; stereo's averaged on a mono output)
           */

          for (j = 0; j < got; j++)
            {
              for (c = 0; c < MIXER_CHANNELS; c++)
                {
                  double want = ramp_out(out + j, rates[k], channels, c);
                  int16_t v = r.frames[((r.tail + j) % r.size) *
                                       MIXER_CHANNELS + c];

                  assert_true(v - want < 1.5 && want - v < 1.5);
                }
            }

          /* Taken, as the mixer would */

          r.tail = (r.tail + got) % r.size;
          out   += got;
          total += 1152;
        }

      /* As many as the rates say, give or take one: up to the last
       * frame but one, which waits for the next block to be interpolated
       * to
       */

      j = (uint32_t)((uint64_t)(total - 1) * MIXER_RATE / rates[k]);
      assert_true(out + 1 >= j && out <= j + 1);
    }

  /* Another rate: afresh, at the block's first frame */

  memset(&rs, 0, sizeof(rs));
  make_ring(&r, ring, 4096, USE_MEDIA);
  for (i = 0; i < 1152; i++)
    {
      in[i] = 1000;
    }

  got = mixer_resample(&rs, in, 1152, 24000, 1, &r);
  assert_int_equal(got, 2302);       /* 1151 frames' worth, twice */
  for (i = 0; i < 1152; i++)
    {
      in[i] = -500;
    }

  r.tail = r.head;
  got = mixer_resample(&rs, in, 1152, 48000, 1, &r);
  assert_int_equal(got, 1151);
  for (c = 0; c < MIXER_CHANNELS; c++)
    {
      assert_int_equal(r.frames[r.tail * MIXER_CHANNELS + c], -500);
    }

  free(ring);
}

/****************************************************************************
 * Name: test_mixer_stream
 *
 * Description:
 *   A stream mixed in: nothing taken until it runs; scaled by its use's
 *   volume; muted under a ring, ducked under a notification, and read at
 *   the output's pace all the same; run dry, it plays what it has, then
 *   silence, stops and counts an underrun, but not once ended; its use
 *   plays once heard; detached, it is no longer read.
 *
 ****************************************************************************/

static void test_mixer_stream(void **state)
{
  struct mixer_stream_s r;
  struct mixer_sound_s b;
  struct mixer_s m;
  int16_t frames[64 * MIXER_CHANNELS];
  int16_t sb[64];
  int16_t out[16 * MIXER_CHANNELS];
  uint32_t ended[MIXER_VOICES];

  mixer_init(&m, 0);
  make_ring(&r, frames, 64, USE_MEDIA);
  make_sound(&b, sb, 64, MIXER_RATE, 1000);
  ring_put(&r, 40, 8000);
  assert_int_equal(mixer_stream_level(&r), 40);
  assert_int_equal(mixer_stream_room(&r), 23);

  assert_int_equal(mixer_attach(&m, &r), 0);
  assert_int_equal(mixer_attach(&m, &r), -EBUSY);
  assert_int_equal(mixer_uses(&m), 0);

  /* Not running: silent, nothing taken */

  mixer_fill(&m, out, 4, ended);
  assert_int_equal(out[0], 0);
  assert_int_equal(mixer_stream_level(&r), 40);

  /* Running, heard: media at 6 */

  r.run   = true;
  r.heard = true;
  assert_int_equal(mixer_uses(&m), 1u << USE_MEDIA);
  mixer_fill(&m, out, 4, ended);
  assert_int_equal(out[0], 8000 * 8231 / 32768);
  assert_int_equal(out[4 * MIXER_CHANNELS - 1], 8000 * 8231 / 32768);
  assert_int_equal(mixer_stream_level(&r), 36);

  m.volume[USE_MEDIA] = 10;
  mixer_fill(&m, out, 4, ended);
  assert_int_equal(out[0], 8000 * 32767 / 32768);

  /* Under a ring: muted, still taken */

  m.volume[USE_RING] = 10;
  assert_int_equal(mixer_add(&m, &b, USE_RING, true, 2), 0);
  mixer_fill(&m, out, 4, ended);
  assert_int_equal(out[0], 999);
  assert_int_equal(mixer_stream_level(&r), 28);
  assert_int_equal(mixer_remove(&m, 2), 0);

  /* Under a notification: ducked by 12 dB */

  m.volume[USE_NOTIFICATION] = 10;
  assert_int_equal(mixer_add(&m, &b, USE_NOTIFICATION, true, 3), 0);
  mixer_fill(&m, out, 4, ended);
  assert_int_equal(out[0], 8000 * (32767 * 8192 / 32768) / 32768 + 999);
  assert_int_equal(mixer_stream_level(&r), 24);
  assert_int_equal(mixer_remove(&m, 3), 0);

  /* Run dry: 24 frames for 16 and 16: the last 8, then silence, stopped,
   * one underrun; its use still plays
   */

  mixer_fill(&m, out, 16, ended);
  assert_int_equal(r.underruns, 0);
  mixer_fill(&m, out, 16, ended);
  assert_int_equal(out[7 * MIXER_CHANNELS], 8000 * 32767 / 32768);
  assert_int_equal(out[8 * MIXER_CHANNELS], 0);
  assert_int_equal(out[16 * MIXER_CHANNELS - 1], 0);
  assert_false(r.run);
  assert_int_equal(r.underruns, 1);
  assert_int_equal(mixer_stream_level(&r), 0);
  assert_int_equal(mixer_uses(&m), 1u << USE_MEDIA);

  /* Filled again across the ring's end, running again: then dry at its
   * end, not counted
   */

  ring_put(&r, 30, -4000);
  r.run = true;
  mixer_fill(&m, out, 16, ended);
  assert_int_equal(out[15 * MIXER_CHANNELS], (-4000 * 32767) >> 15);
  r.ended = true;
  mixer_fill(&m, out, 16, ended);
  assert_int_equal(out[13 * MIXER_CHANNELS], (-4000 * 32767) >> 15);
  assert_int_equal(out[14 * MIXER_CHANNELS], 0);
  assert_false(r.run);
  assert_int_equal(r.underruns, 1);

  /* Detached: not read, not playing */

  ring_put(&r, 10, 100);
  r.run = true;
  mixer_detach(&m);
  assert_int_equal(mixer_uses(&m), 0);
  mixer_fill(&m, out, 4, ended);
  assert_int_equal(out[0], 0);
  assert_int_equal(mixer_stream_level(&r), 10);

  /* A use there is not */

  r.use = MIXER_USES;
  assert_int_equal(mixer_attach(&m, &r), -EINVAL);
}

/****************************************************************************
 * Name: test_mixer_stream_stereo
 *
 * Description:
 *   A stereo stream plays on the mono output as its two channels averaged,
 *   (L + R) / 2, not its left one, and never overflowing at the extremes:
 *   at the output's rate each frame as it is, a block's last, kept until
 *   the next block, averaged too, and so mixed; at half the rate the
 *   averages interpolated, across two blocks.
 *
 ****************************************************************************/

static void test_mixer_stream_stereo(void **state)
{
  /* Left, right, a frame at a time, in blocks */

  static const int16_t one[] =
  {
    10000, 2000,
    32767, 32767,
    -32768, -32768
  };

  static const int16_t two[] =
  {
    32767, -32768,
    -3001, 0
  };

  static const int16_t three[] =
  {
    100, -100
  };

  static const int16_t slow1[] =
  {
    0, 1000,
    2000, 3000
  };

  static const int16_t slow2[] =
  {
    4000, 6000
  };

  static const int16_t slow[] =
  {
    500, 1500, 2500, 3750         /* The left alone: 0, 1000, 2000, 3000 */
  };

  struct mixer_resampler_s rs;
  struct mixer_stream_s r;
  struct mixer_s m;
  int16_t frames[16 * MIXER_CHANNELS];
  int16_t out[8 * MIXER_CHANNELS];
  uint32_t ended[MIXER_VOICES];
  uint32_t i;

  assert_int_equal(MIXER_CHANNELS, 1);
  memset(&rs, 0, sizeof(rs));
  make_ring(&r, frames, 16, USE_MEDIA);

  /* At the output's rate: each block's frames but its last, which comes
   * first with the next
   */

  assert_int_equal(mixer_resample(&rs, one, 3, MIXER_RATE, 2, &r), 2);
  assert_int_equal(mixer_resample(&rs, two, 2, MIXER_RATE, 2, &r), 2);
  assert_int_equal(mixer_resample(&rs, three, 1, MIXER_RATE, 2, &r), 1);
  assert_int_equal(mixer_stream_level(&r), 5);
  assert_int_equal(frames[0], 6000);      /* Not the left's 10000 */
  assert_int_equal(frames[1], 32767);     /* Not wrapped */
  assert_int_equal(frames[2], -32768);    /* One's last, not wrapped */
  assert_int_equal(frames[3], 0);         /* -1 / 2 */
  assert_int_equal(frames[4], -1500);     /* Two's last, not -3001 */

  /* Mixed as it is, at volume 10 (32767 / 32768) */

  mixer_init(&m, 0);
  m.volume[USE_MEDIA] = 10;
  assert_int_equal(mixer_attach(&m, &r), 0);
  r.run   = true;
  r.heard = true;
  mixer_fill(&m, out, 5, ended);
  assert_int_equal(out[0], 5999);
  assert_int_equal(out[1], 32766);
  assert_int_equal(out[2], -32767);
  assert_int_equal(out[3], 0);
  assert_int_equal(out[4], -1500);
  assert_true(r.run);
  assert_int_equal(r.underruns, 0);
  assert_int_equal(mixer_stream_level(&r), 0);
  mixer_detach(&m);

  /* At half the rate, afresh: 500 and 2500 and between them 1500, then
   * from 2500 to the next block's 5000
   */

  assert_int_equal(mixer_resample(&rs, slow1, 2, MIXER_RATE / 2, 2, &r),
                   2);
  assert_int_equal(mixer_resample(&rs, slow2, 1, MIXER_RATE / 2, 2, &r),
                   2);
  assert_int_equal(mixer_stream_level(&r), 4);
  for (i = 0; i < 4; i++)
    {
      assert_int_equal(frames[(r.tail + i) % r.size], slow[i]);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_wav_formats),
    cmocka_unit_test(test_mixer_basic),
    cmocka_unit_test(test_mixer_stereo),
    cmocka_unit_test(test_mixer_uses),
    cmocka_unit_test(test_mixer_limits),
    cmocka_unit_test(test_mixer_resample),
    cmocka_unit_test(test_mixer_stream),
    cmocka_unit_test(test_mixer_stream_stereo),
  };

  return cmocka_run_group_tests_name("mixer", tests, NULL, NULL);
}
