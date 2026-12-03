/****************************************************************************
 * pnut-os/tests/unit/test_netradio_mp3.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Radio app's MP3 decoder, on frames built here: silent MPEG-1 and
 * MPEG-2 layer III frames (a header, side information of zeros, no main
 * data), fed whole, in pieces of every size, and among bytes that are not
 * MP3.  No encoder is needed: the frames' count, length, rate and
 * channels are what is checked, and their silence.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cmocka.h>

#include "netradio_mp3.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* MPEG-1 layer III, 128 kbps, 44.1 kHz, stereo, no CRC, no padding:
 * 1152 x 128000 / 8 / 44100 = 417 bytes
 */

#define STEREO_BYTES  417

/* MPEG-2 layer III, 64 kbps, 22.05 kHz, mono: 576 x 64000 / 8 / 22050 */

#define MONO_BYTES    208

#define STREAM_MAX    65536

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct result_s
{
  int frames;
  int samples;                    /* Of each channel, all frames */
  int rate;
  int channels;
  int kbps;
  bool loud;                      /* A sample was not zero */
  bool mixed;                     /* Frames of different rates or sizes */
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static uint8_t g_stream[STREAM_MAX];

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static size_t add_frames(FAR uint8_t *at, int n, bool mono)
{
  static const uint8_t stereo[4] =
  {
    0xff, 0xfb, 0x90, 0x00
  };

  static const uint8_t mpeg2[4] =
  {
    0xff, 0xf3, 0x80, 0xc0
  };

  size_t size = mono ? MONO_BYTES : STEREO_BYTES;
  int i;

  for (i = 0; i < n; i++)
    {
      memset(at + i * size, 0, size);
      memcpy(at + i * size, mono ? mpeg2 : stereo, 4);
    }

  return n * size;
}

/* Bytes that are not MP3: never 0xff, so never a frame's sync */

static size_t add_junk(FAR uint8_t *at, size_t n, uint32_t seed)
{
  size_t i;

  for (i = 0; i < n; i++)
    {
      seed = seed * 1103515245 + 12345;
      at[i] = (uint8_t)((seed >> 16) % 0xff);
    }

  return n;
}

static void take(FAR struct netradio_mp3_s *mp3, bool end,
                 FAR struct result_s *r)
{
  struct netradio_pcm_s pcm;
  int i;

  while (netradio_mp3_next(mp3, end, &pcm) == 1)
    {
      if (r->frames > 0 && (pcm.rate != r->rate ||
                            pcm.channels != r->channels ||
                            pcm.frames != r->samples / r->frames))
        {
          r->mixed = true;
        }

      r->frames++;
      r->samples += pcm.frames;
      r->rate = pcm.rate;
      r->channels = pcm.channels;
      r->kbps = pcm.kbps;
      for (i = 0; i < pcm.frames * pcm.channels; i++)
        {
          if (pcm.samples[i] != 0)
            {
              r->loud = true;
            }
        }
    }
}

/* Feed the stream in pieces of the given size, taking frames as they
 * come, as a reader of the network would
 */

static void feed(FAR struct netradio_mp3_s *mp3, FAR const uint8_t *data,
                 size_t len, size_t piece, FAR struct result_s *r)
{
  size_t at = 0;
  size_t n;
  size_t taken;

  memset(r, 0, sizeof(*r));
  while (at < len)
    {
      n = len - at < piece ? len - at : piece;
      taken = netradio_mp3_push(mp3, data + at, n);
      at += taken;
      if (taken < n)
        {
          take(mp3, false, r);
          assert_true(netradio_mp3_room(mp3) > 0);
        }
    }

  take(mp3, false, r);
  take(mp3, true, r);
}

static void test_mp3_stereo_whole(void **state)
{
  FAR struct netradio_mp3_s *mp3;
  struct netradio_mp3_stats_s stats;
  struct result_s r;
  size_t len;

  mp3 = netradio_mp3_new();
  assert_non_null(mp3);

  len = add_frames(g_stream, 40, false);
  feed(mp3, g_stream, len, len, &r);

  assert_int_equal(r.frames, 40);
  assert_int_equal(r.samples, 40 * 1152);
  assert_int_equal(r.rate, 44100);
  assert_int_equal(r.channels, 2);
  assert_int_equal(r.kbps, 128);
  assert_false(r.loud);
  assert_false(r.mixed);

  netradio_mp3_stats(mp3, &stats);
  assert_int_equal(stats.frames, 40);
  assert_int_equal(stats.skipped, 0);
  assert_int_equal(stats.resyncs, 0);
  assert_int_equal(stats.empty, 0);
  netradio_mp3_free(mp3);
}

/* Pieces of any size give the same frames: none lost at a piece's edge */

static void test_mp3_stereo_pieces(void **state)
{
  static const size_t pieces[] =
  {
    1, 2, 3, 7, 100, 416, 417, 418, 1000, 4095, 4096, 4097, 16384
  };

  FAR struct netradio_mp3_s *mp3;
  struct netradio_mp3_stats_s stats;
  struct result_s r;
  size_t len;
  size_t i;

  mp3 = netradio_mp3_new();
  assert_non_null(mp3);
  len = add_frames(g_stream, 60, false);

  for (i = 0; i < sizeof(pieces) / sizeof(pieces[0]); i++)
    {
      netradio_mp3_reset(mp3);
      feed(mp3, g_stream, len, pieces[i], &r);
      assert_int_equal(r.frames, 60);
      assert_int_equal(r.samples, 60 * 1152);
      assert_false(r.mixed);
      netradio_mp3_stats(mp3, &stats);
      assert_int_equal(stats.skipped, 0);
      assert_int_equal(stats.resyncs, 0);
    }

  netradio_mp3_free(mp3);
}

static void test_mp3_mono_mpeg2(void **state)
{
  FAR struct netradio_mp3_s *mp3;
  struct result_s r;
  size_t len;

  mp3 = netradio_mp3_new();
  assert_non_null(mp3);

  len = add_frames(g_stream, 50, true);
  feed(mp3, g_stream, len, 333, &r);

  assert_int_equal(r.frames, 50);
  assert_int_equal(r.samples, 50 * 576);
  assert_int_equal(r.rate, 22050);
  assert_int_equal(r.channels, 1);
  assert_int_equal(r.kbps, 64);
  assert_false(r.loud);
  netradio_mp3_free(mp3);
}

/* Junk before the frames, and between them: found again past it.  The
 * frame before the junk is lost with it (minimp3 takes a frame only with
 * the next one's header behind it).
 */

static void test_mp3_resync(void **state)
{
  FAR struct netradio_mp3_s *mp3;
  struct netradio_mp3_stats_s stats;
  struct result_s r;
  size_t len = 0;

  mp3 = netradio_mp3_new();
  assert_non_null(mp3);

  len += add_junk(g_stream + len, 1000, 1);
  len += add_frames(g_stream + len, 20, false);
  len += add_junk(g_stream + len, 777, 2);
  len += add_frames(g_stream + len, 20, false);
  feed(mp3, g_stream, len, 512, &r);

  assert_int_equal(r.frames, 39);
  assert_int_equal(r.rate, 44100);
  assert_false(r.mixed);
  assert_false(r.loud);

  netradio_mp3_stats(mp3, &stats);
  assert_int_equal(stats.frames, 39);
  assert_int_equal(stats.skipped, 1000 + STEREO_BYTES + 777);
  assert_int_equal(stats.resyncs, 1);
  netradio_mp3_free(mp3);
}

/* Nothing but junk: no frame, the bytes dropped as they come, never full
 * for good
 */

static void test_mp3_junk(void **state)
{
  FAR struct netradio_mp3_s *mp3;
  struct netradio_mp3_stats_s stats;
  struct result_s r;
  size_t len;

  mp3 = netradio_mp3_new();
  assert_non_null(mp3);

  len = add_junk(g_stream, 50000, 3);
  feed(mp3, g_stream, len, 1460, &r);
  assert_int_equal(r.frames, 0);

  netradio_mp3_stats(mp3, &stats);
  assert_int_equal(stats.frames, 0);
  assert_int_equal(stats.skipped, 50000);
  assert_int_equal(netradio_mp3_room(mp3), NETRADIO_MP3_INPUT);

  /* And frames after it, once reset */

  netradio_mp3_reset(mp3);
  len = add_frames(g_stream, 12, false);
  feed(mp3, g_stream, len, len, &r);
  assert_int_equal(r.frames, 12);
  netradio_mp3_free(mp3);
}

/* Full: push takes what fits, and frames taken out make room */

static void test_mp3_full(void **state)
{
  FAR struct netradio_mp3_s *mp3;
  struct netradio_pcm_s pcm;
  size_t len;

  mp3 = netradio_mp3_new();
  assert_non_null(mp3);

  len = add_frames(g_stream, 60, false);
  assert_int_equal(netradio_mp3_push(mp3, g_stream, len),
                   NETRADIO_MP3_INPUT);
  assert_int_equal(netradio_mp3_room(mp3), 0);
  assert_int_equal(netradio_mp3_push(mp3, g_stream, 1), 0);

  assert_int_equal(netradio_mp3_next(mp3, false, &pcm), 1);
  assert_int_equal(netradio_mp3_room(mp3), STEREO_BYTES);
  assert_int_equal(netradio_mp3_push(mp3, g_stream, 1000), STEREO_BYTES);
  netradio_mp3_free(mp3);
}

/* What the device's thread and heap must hold (radiobench's sizes) */

static void test_mp3_sizes(void **state)
{
  printf("decoder: %zu bytes of heap, %zu of minimp3's stack\n",
         netradio_mp3_size(), netradio_mp3_stack());
  assert_true(netradio_mp3_size() < 32 * 1024);
  assert_true(netradio_mp3_stack() < 20 * 1024);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_mp3_stereo_whole),
    cmocka_unit_test(test_mp3_stereo_pieces),
    cmocka_unit_test(test_mp3_mono_mpeg2),
    cmocka_unit_test(test_mp3_resync),
    cmocka_unit_test(test_mp3_junk),
    cmocka_unit_test(test_mp3_full),
    cmocka_unit_test(test_mp3_sizes),
  };

  return cmocka_run_group_tests_name("netradio_mp3", tests, NULL, NULL);
}
