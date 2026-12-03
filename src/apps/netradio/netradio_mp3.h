/****************************************************************************
 * pnut-os/src/apps/netradio/netradio_mp3.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_NETRADIO_NETRADIO_MP3_H
#define __PNUT_OS_APPS_NETRADIO_NETRADIO_MP3_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The MP3 bytes the decoder holds, waiting to be decoded */

#define NETRADIO_MP3_INPUT    16384

/* minimp3 decodes a frame only with the next frame's header behind it,
 * and starts over, losing its state, when it is not there: so frames are
 * decoded only while more than this many bytes wait, several frames (a
 * frame is 2304 bytes at most, 418 at 128 kbps), until the stream's end.
 * Searching bytes that hold no frame, all but the last NETRADIO_MP3_KEEP
 * are dropped: a frame may begin there.
 */

#define NETRADIO_MP3_LOW      4096
#define NETRADIO_MP3_KEEP     (2304 + 4)

/* A decoding thread's stack: minimp3's mp3dec_decode_frame() takes 16.6 KB
 * of it (its scratch: the bit reservoir, a granule's samples, the
 * synthesis' window; -fstack-usage, -O2, for the ESP32-S3), the rest is
 * for the calls before and after it (the HTTP client's, getaddrinfo's),
 * the context an interrupt saves, and room
 */

#define NETRADIO_MP3_STACK    24576

/* A frame's samples at most, of all its channels: 1152 of 2 */

#define NETRADIO_MP3_SAMPLES  (1152 * 2)

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct netradio_mp3_s;

/* A decoded frame */

struct netradio_pcm_s
{
  FAR const int16_t *samples;     /* Interleaved; the decoder's own, until
                                   * its next call */
  int frames;                     /* Samples of each channel: 1152 for
                                   * MPEG-1, 576 for MPEG-2 and 2.5 */
  int rate;                       /* Hz */
  int channels;                   /* 1 or 2 */
  int kbps;                       /* The frame's bitrate */
};

/* What the decoder has done since it was made or reset */

struct netradio_mp3_stats_s
{
  uint32_t frames;                /* Frames decoded into samples */
  uint32_t empty;                 /* Frames found that gave no samples: those
                                   * of a layer other than III, or whose
                                   * data went with the state at a resync */
  uint32_t resyncs;               /* Times it searched for a frame anew */
  uint64_t skipped;               /* Bytes dropped that held no frame */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: netradio_mp3_new
 *
 * Description:
 *   Make a decoder, its state, input and samples on the heap (about 27 KB,
 *   netradio_mp3_size()).  minimp3 needs netradio_mp3_stack() bytes of the
 *   caller's stack besides, while it decodes a frame.
 *
 * Returned Value:
 *   The decoder; NULL when the heap has no room.
 *
 ****************************************************************************/

FAR struct netradio_mp3_s *netradio_mp3_new(void);

void netradio_mp3_free(FAR struct netradio_mp3_s *mp3);

/* Forget the bytes held and the state, for another stream */

void netradio_mp3_reset(FAR struct netradio_mp3_s *mp3);

/* The bytes netradio_mp3_push() takes now */

size_t netradio_mp3_room(FAR const struct netradio_mp3_s *mp3);

/****************************************************************************
 * Name: netradio_mp3_push
 *
 * Description:
 *   Hand the decoder bytes of the stream, as they come, in pieces of any
 *   size; it copies as many as it has room for.
 *
 * Returned Value:
 *   The bytes taken: fewer than len when it is full, and frames should be
 *   taken out with netradio_mp3_next() first.
 *
 ****************************************************************************/

size_t netradio_mp3_push(FAR struct netradio_mp3_s *mp3,
                         FAR const void *data, size_t len);

/****************************************************************************
 * Name: netradio_mp3_next
 *
 * Description:
 *   Decode the next frame of the bytes held, skipping anything that is not
 *   one.  With end false, it waits for more than NETRADIO_MP3_LOW bytes;
 *   with end true, at the stream's end, it decodes what is left.
 *
 * Returned Value:
 *   1 with a frame in pcm; 0 when more bytes are needed (or, with end,
 *   none are left).
 *
 ****************************************************************************/

int netradio_mp3_next(FAR struct netradio_mp3_s *mp3, bool end,
                      FAR struct netradio_pcm_s *pcm);

void netradio_mp3_stats(FAR const struct netradio_mp3_s *mp3,
                        FAR struct netradio_mp3_stats_s *stats);

/* The decoder's heap, in bytes, and minimp3's stack while it decodes */

size_t netradio_mp3_size(void);
size_t netradio_mp3_stack(void);

#endif /* __PNUT_OS_APPS_NETRADIO_NETRADIO_MP3_H */
