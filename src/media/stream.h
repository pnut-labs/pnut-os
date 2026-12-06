/****************************************************************************
 * pnut-os/src/media/stream.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_MEDIA_STREAM_H
#define __PNUT_OS_MEDIA_STREAM_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

#include "pnut/audio.pb.h"

#include "mixer.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define STREAM_URL         256    /* A stream's URL, its NUL included, as
                                   * AudioStreamRequest's */
#define STREAM_TIMEOUT_MS  10000  /* To connect, and for each byte */

/* What is kept ahead: the MP3 as it comes, about 4 s of it, at most
 * 64 KB and the decoder's 16 KB (5 s at 128 kbps, 2 s at 320), at least
 * more than those 16 KB (4 s at 32 kbps, 16 s at 8), decoded just in
 * time into a second of the output's frames (mono, 96 KB).  The output
 * takes a buffer of them at once (MIXER_BUFFER_FRAMES, 170 ms), so the
 * second rides out the decoding thread kept from running for 0.7 s at
 * least (the scheduler stalled by a flash write elsewhere, a busier thread
 * above it).  It plays once about 2 s are buffered, and again so after it
 * ran dry, with STREAM_PCM_READY of them decoded.  The 2 s and the MP3's
 * 64 KB are as they were with the output's buffers of 21 ms: its buffers
 * take 0.7 s of the 2 s as it starts, and hold them, so as much as ever
 * stands between the network and the speaker.
 */

#define STREAM_IN          65536  /* MP3 bytes, before the decoder's */
#define STREAM_AHEAD_MS    4000   /* Read until this much waits */
#define STREAM_START_MS    2000   /* Played once this much waits */
#define STREAM_PCM         48000  /* Frames of the output's, 1 s */

/* Played (again) only with this much of the output's frames decoded
 * ahead, 850 ms, unless it is all there is: the output, starting, mixes
 * its MIXER_BUFFERS (680 ms) at once on a thread above the decoder's, and
 * the first comes back to be filled again once played, 170 ms later,
 * whether the decoder ran meanwhile or not: one buffer more.
 */

#define STREAM_PCM_READY   ((MIXER_BUFFERS + 1) * MIXER_BUFFER_FRAMES)

/* So many bytes without a frame of MP3 found: not MP3 (2 s at 128 kbps) */

#define STREAM_NOT_MP3     32768

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct stream_s;

struct stream_config_s
{
  FAR const char *url;            /* http://, copied */
  uint8_t use;                    /* pnut_audio_use_t */
  FAR const char *agent;          /* The User-Agent, kept by the caller */
  int timeout_ms;                 /* 0: STREAM_TIMEOUT_MS */

  /* Called on the stream's threads, never under a lock of the caller's:
   * its state changed, or one of its threads ended
   */

  CODE void (*notify)(FAR void *arg);
  FAR void *arg;
};

/* How it goes */

struct stream_status_s
{
  pnut_audio_stream_state_t state;
  pnut_audio_stream_reason_t reason;
  uint32_t http;                  /* The status, with the reason HTTP */
  uint32_t kbps;                  /* As decoded, on average; 0: none yet */
  uint32_t buffered_ms;           /* Waiting to be played */
  uint32_t underruns;             /* Run dry while playing */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: stream_start
 *
 * Description:
 *   Start a stream: its state, its buffers and its two threads' stacks on
 *   the heap (about 230 KB).  One thread reads it over HTTP, following up
 *   to 3 redirects; the other decodes it, as the ring (stream_ring())
 *   needs, and says how it goes: CONNECTING, then PLAYING once about 2 s
 *   are buffered, BUFFERING while it has run dry (the mixer said so), and
 *   FAILED with its reason, the threads ending by themselves then.  It
 *   never logs: its owner does, from stream_status().
 *
 * Returned Value:
 *   OK, or a negated errno value: -ENOMEM, or the threads' own.
 *
 ****************************************************************************/

int stream_start(FAR const struct stream_config_s *config,
                 FAR struct stream_s **sp);

/* Its ring, for the mixer to read once attached */

FAR struct mixer_stream_s *stream_ring(FAR struct stream_s *s);

void stream_status(FAR struct stream_s *s,
                   FAR struct stream_status_s *status);

/****************************************************************************
 * Name: stream_cancel
 *
 * Description:
 *   Ask its threads to end, without waiting: a wait for the network or for
 *   room ends at once, but a name being looked up (getaddrinfo(), which
 *   nothing interrupts) ends in its own time.  Detach its ring from the
 *   mixer first.
 *
 ****************************************************************************/

void stream_cancel(FAR struct stream_s *s);

/* Whether both its threads have ended, so stream_free() does not wait */

bool stream_ended(FAR struct stream_s *s);

/* Cancel it, wait for its threads to end, and free it */

void stream_free(FAR struct stream_s *s);

#endif /* __PNUT_OS_MEDIA_STREAM_H */
