/****************************************************************************
 * pnut-os/src/media/mixer.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_MEDIA_MIXER_H
#define __PNUT_OS_MEDIA_MIXER_H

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

#define MIXER_RATE      48000     /* The output's, every sound resampled */
#define MIXER_CHANNELS  1         /* Mono: the codec's one (RFC 0032) */
#define MIXER_VOICES    4         /* Sounds at once */
#define MIXER_USES      5         /* pnut_audio_use_t */
#define MIXER_LEVELS    11        /* A volume: 0 to 10 */

/* The output's buffers (output.c): so many queued, each of so many frames
 * mixed at once, 16368 bytes of mono, 170 ms.  Starting, the output mixes
 * them all before it plays; then each again as it comes back, played.  A
 * stream has more than they take decoded before it plays (stream.h).
 */

#define MIXER_BUFFERS        4
#define MIXER_BUFFER_FRAMES  8184

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A sound in memory: 16-bit samples, interleaved, at its own rate */

struct mixer_sound_s
{
  FAR int16_t *samples;
  uint32_t frames;
  uint32_t rate;
  uint8_t channels;               /* 1 or 2 */
};

struct mixer_voice_s
{
  FAR const struct mixer_sound_s *sound;   /* NULL: free */
  uint32_t handle;
  uint8_t use;
  bool loop;
  uint64_t pos;                   /* In the sound's frames, 32.32 */
  uint64_t step;                  /* Its frames for one of the output's */
};

/* The output's high-pass for the speaker: two first-order sections in a
 * row, a channel
 */

struct mixer_hp_s
{
  float a;                        /* RC / (RC + dt) */
  float x1[MIXER_CHANNELS];
  float x2[MIXER_CHANNELS];
  float y1[MIXER_CHANNELS];
  float y2[MIXER_CHANNELS];
};

/* A stream's sound (a stream from the network): a ring of the output's
 * frames, at MIXER_RATE in MIXER_CHANNELS (mono), which a producer (the
 * stream's decoding thread) writes and the mixer reads, neither waiting on
 * the other.  head is the producer's, tail the mixer's, each the other's
 * to read: atomic loads and stores, one frame always empty.  The mixer
 * reads the ring only while run is set: when it holds fewer frames than a
 * fill takes, the mixer plays them, then silence, clears run and counts an
 * underrun (but not once ended is set: the stream played out).  Muted,
 * ducked or not, the ring is read at the output's pace.  Once heard is
 * set, its use plays (mixer_uses()), silent or not.
 */

struct mixer_stream_s
{
  FAR int16_t *frames;            /* size frames of MIXER_CHANNELS */
  uint32_t size;
  uint32_t head;                  /* The next to write */
  uint32_t tail;                  /* The next to read */
  uint32_t underruns;             /* The mixer's count */
  uint8_t use;
  bool run;                       /* Set by the producer, cleared by the
                                   * mixer */
  bool heard;                     /* Set by the producer */
  bool ended;                     /* Set by the producer */
};

/* The producer's resampler: a stream's frames at its rate, mono or
 * stereo, into a ring of the output's, a stereo stream's two channels
 * averaged into the mono output as a sound's are, interpolated linearly
 * across the blocks it is given
 */

struct mixer_resampler_s
{
  uint64_t pos;                   /* 32.32: from the last block's last
                                   * frame (0) into this block's (1...) */
  uint64_t step;
  uint32_t rate;                  /* 0: none yet */
  int16_t last[MIXER_CHANNELS];   /* The last block's last frame, as
                                   * the output's channels */
};

struct mixer_s
{
  struct mixer_voice_s voices[MIXER_VOICES];

  /* A stream's ring mixed in; NULL: none */

  FAR struct mixer_stream_s *stream;
  uint8_t volume[MIXER_USES];     /* 0 to 10, each use's */
  bool muted;                     /* Every use silent, the alarm too: a
                                   * call has the speaker (Route) */
  bool hp;                        /* The high-pass on */
  struct mixer_hp_s filter;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mixer_init
 *
 * Description:
 *   Set a mixer up, silent, its volumes at 6, with a high-pass at hz (0
 *   for none).
 *
 ****************************************************************************/

void mixer_init(FAR struct mixer_s *m, uint32_t hz);

/****************************************************************************
 * Name: mixer_add
 *
 * Description:
 *   Start a sound of a use, once or looping, under a handle.
 *
 * Returned Value:
 *   OK, or -ENOSPC with every voice taken.
 *
 ****************************************************************************/

int mixer_add(FAR struct mixer_s *m, FAR const struct mixer_sound_s *sound,
              uint8_t use, bool loop, uint32_t handle);

/****************************************************************************
 * Name: mixer_remove
 *
 * Description:
 *   Stop a sound by its handle.
 *
 * Returned Value:
 *   OK, or -ENOENT if none plays under it.
 *
 ****************************************************************************/

int mixer_remove(FAR struct mixer_s *m, uint32_t handle);

/****************************************************************************
 * Name: mixer_attach, mixer_detach
 *
 * Description:
 *   Mix a stream's ring in, as one more sound, until it is detached; once
 *   detached, the mixer no longer reads it.  One stream at a time.
 *
 * Returned Value:
 *   OK; -EINVAL for a use there is not, or no ring; -EBUSY with a stream
 *   attached.
 *
 ****************************************************************************/

int mixer_attach(FAR struct mixer_s *m, FAR struct mixer_stream_s *s);
void mixer_detach(FAR struct mixer_s *m);

/****************************************************************************
 * Name: mixer_stream_level, mixer_stream_room
 *
 * Description:
 *   The frames a stream's ring holds, and those it has room for, from
 *   either side.
 *
 ****************************************************************************/

uint32_t mixer_stream_level(FAR const struct mixer_stream_s *s);
uint32_t mixer_stream_room(FAR const struct mixer_stream_s *s);

/****************************************************************************
 * Name: mixer_resample
 *
 * Description:
 *   The producer's: a block of a stream's frames, at its rate (8 to
 *   48 kHz), 1 or 2 channels (2 averaged into the mono output), resampled
 *   to MIXER_RATE by linear interpolation and written to the ring, which
 *   has room for mixer_resample_most() frames.  The first block, or one at
 *   another rate, starts afresh at its first frame.
 *
 * Returned Value:
 *   The frames written.
 *
 ****************************************************************************/

uint32_t mixer_resample(FAR struct mixer_resampler_s *r,
                        FAR const int16_t *in, uint32_t frames,
                        uint32_t rate, uint8_t channels,
                        FAR struct mixer_stream_s *s);

/* The frames mixer_resample() writes for so many at a rate, at most */

uint32_t mixer_resample_most(uint32_t frames, uint32_t rate);

/****************************************************************************
 * Name: mixer_uses
 *
 * Description:
 *   A bit for each use playing (1 << use): the sounds', and a stream's
 *   once heard.
 *
 ****************************************************************************/

uint32_t mixer_uses(FAR const struct mixer_s *m);

/****************************************************************************
 * Name: mixer_fill
 *
 * Description:
 *   Mix frames of the output: MIXER_CHANNELS (mono), 16 bits, interleaved,
 *   at MIXER_RATE, a stereo sound's two channels averaged into one.  Alarm
 *   and ring mute the lower uses while they play, a notification ducks
 *   them by 12 dB; each sound, and the stream, is scaled by its use's
 *   volume, and silent while muted.  The sounds that end are freed, and
 *   their handles given in ended (up to MIXER_VOICES).
 *
 * Returned Value:
 *   How many ended.
 *
 ****************************************************************************/

int mixer_fill(FAR struct mixer_s *m, FAR int16_t *out, size_t frames,
               FAR uint32_t *ended);

#endif /* __PNUT_OS_MEDIA_MIXER_H */
