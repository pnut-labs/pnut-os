/****************************************************************************
 * pnut-os/src/media/mixer.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Audio's mixer (RFC 0032): every sound playing, resampled to the
 * output's rate by linear interpolation (a stereo one averaged to the mono
 * output), scaled by its use's volume, ducked or muted under a higher use,
 * or all muted while a call has the speaker, summed, high-passed for the
 * speaker, and clipped.  Pure computation: the
 * output's thread calls it with a buffer.  A stream's sound comes resampled
 * already, into a ring its decoding thread fills (mixer_resample()) and
 * the mixer reads, neither waiting on the other.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include "mixer.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The uses, as pnut_audio_use_t numbers them */

#define USE_NOTIFICATION  2
#define USE_RING          3
#define USE_ALARM         4

#define GAIN_ONE          32768   /* Q15 */
#define GAIN_DUCKED       8192    /* -12 dB */

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* A volume's gain, Q15: 10 is 0 dB, each step 3 dB less, 0 silent */

static const uint16_t g_mixer_gain[MIXER_LEVELS] =
{
  0, 1463, 2067, 2920, 4125, 5827, 8231, 11627, 16423, 23197, 32767
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Frame i of samples, a sound's or a stream's, for one of the output's
 * channels: a mono one's one sample for every channel; a stereo one's own
 * channel on a stereo output, and on a mono one its two averaged,
 * (L + R) / 2, summed in 32 bits so never overflowing
 */

static int32_t mixer_frame(FAR const int16_t *samples, uint8_t channels,
                           uint32_t i, int channel)
{
  FAR const int16_t *f = &samples[i * channels];

  if (channels == 1)
    {
      return f[0];
    }

  if (MIXER_CHANNELS == 1)
    {
      return ((int32_t)f[0] + (int32_t)f[1]) / 2;
    }

  return f[channel];
}

/* A sample of a voice's sound at its position, interpolated, for one of
 * the output's channels
 */

static int32_t mixer_sample(FAR const struct mixer_voice_s *v, int channel)
{
  FAR const struct mixer_sound_s *s = v->sound;
  uint32_t i = (uint32_t)(v->pos >> 32);
  uint32_t j = i + 1;
  int32_t frac = (int32_t)((v->pos >> 17) & 0x7fff);   /* Q15 */
  int32_t a;
  int32_t b;

  if (i >= s->frames)
    {
      i = s->frames - 1;          /* Never past the end, whatever pos is */
    }

  if (j >= s->frames)
    {
      j = v->loop ? 0 : i;
    }

  a = mixer_frame(s->samples, s->channels, i, channel);
  b = mixer_frame(s->samples, s->channels, j, channel);
  return a + (((b - a) * frac) >> 15);
}

/* The output's high-pass: two first-order sections in a row, 12 dB an
 * octave below hz; no trigonometry: a = RC / (RC + dt)
 */

static void mixer_hp_init(FAR struct mixer_hp_s *f, uint32_t hz)
{
  float rc = 1.0f / (2.0f * 3.14159265f * (float)hz);
  float dt = 1.0f / (float)MIXER_RATE;

  memset(f, 0, sizeof(*f));
  f->a = rc / (rc + dt);
}

static float mixer_hp(FAR struct mixer_hp_s *f, int c, float x)
{
  float y1;
  float y2;

  /* y[n] = a * (y[n-1] + x[n] - x[n-1]), twice */

  y1 = f->a * (f->y1[c] + x - f->x1[c]);
  f->x1[c] = x;
  f->y1[c] = y1;

  y2 = f->a * (f->y2[c] + y1 - f->x2[c]);
  f->x2[c] = y1;
  f->y2[c] = y2;
  return y2;
}

static int16_t mixer_clip(float x)
{
  return x > 32767.0f ? 32767 : x < -32768.0f ? -32768 : (int16_t)x;
}

/* A use's gain, Q15, with the highest use playing (top; -1 none): its
 * volume's, muted under alarm and ring, ducked under a notification; none
 * while the mixer is muted, whatever the use: the speaker is a call's
 */

static int32_t mixer_gain(FAR const struct mixer_s *m, uint8_t use, int top)
{
  uint8_t level = m->volume[use] < MIXER_LEVELS ? m->volume[use] :
                  MIXER_LEVELS - 1;
  int32_t gain;

  if (m->muted)
    {
      return 0;
    }

  if (use == USE_ALARM && level == 0)
    {
      level = 1;                  /* An alarm is never silent */
    }

  gain = g_mixer_gain[level];
  if (use < top && top >= USE_RING)
    {
      gain = 0;
    }
  else if (use < top && top == USE_NOTIFICATION)
    {
      gain = gain * GAIN_DUCKED / GAIN_ONE;
    }

  return gain;
}

/* The frames between a ring's tail and head */

static uint32_t mixer_held(FAR const struct mixer_stream_s *s,
                           uint32_t head, uint32_t tail)
{
  return head >= tail ? head - tail : head + s->size - tail;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void mixer_init(FAR struct mixer_s *m, uint32_t hz)
{
  int i;

  memset(m, 0, sizeof(*m));
  for (i = 0; i < MIXER_USES; i++)
    {
      m->volume[i] = 6;
    }

  m->hp = hz > 0;
  if (m->hp)
    {
      mixer_hp_init(&m->filter, hz);
    }
}

int mixer_add(FAR struct mixer_s *m, FAR const struct mixer_sound_s *sound,
              uint8_t use, bool loop, uint32_t handle)
{
  FAR struct mixer_voice_s *v;
  int i;

  if (sound == NULL || sound->frames == 0 || sound->rate == 0 ||
      (sound->channels != 1 && sound->channels != 2) || use >= MIXER_USES)
    {
      return -EINVAL;
    }

  for (i = 0; i < MIXER_VOICES; i++)
    {
      v = &m->voices[i];
      if (v->sound == NULL)
        {
          v->sound  = sound;
          v->handle = handle;
          v->use    = use;
          v->loop   = loop;
          v->pos    = 0;
          v->step   = ((uint64_t)sound->rate << 32) / MIXER_RATE;
          return OK;
        }
    }

  return -ENOSPC;
}

int mixer_remove(FAR struct mixer_s *m, uint32_t handle)
{
  int i;

  for (i = 0; i < MIXER_VOICES; i++)
    {
      if (m->voices[i].sound != NULL && m->voices[i].handle == handle)
        {
          m->voices[i].sound = NULL;
          return OK;
        }
    }

  return -ENOENT;
}

int mixer_attach(FAR struct mixer_s *m, FAR struct mixer_stream_s *s)
{
  if (s == NULL || s->frames == NULL || s->size < 2 || s->use >= MIXER_USES)
    {
      return -EINVAL;
    }

  if (m->stream != NULL)
    {
      return -EBUSY;
    }

  m->stream = s;
  return OK;
}

void mixer_detach(FAR struct mixer_s *m)
{
  m->stream = NULL;
}

uint32_t mixer_stream_level(FAR const struct mixer_stream_s *s)
{
  return mixer_held(s, __atomic_load_n(&s->head, __ATOMIC_ACQUIRE),
                    __atomic_load_n(&s->tail, __ATOMIC_ACQUIRE));
}

uint32_t mixer_stream_room(FAR const struct mixer_stream_s *s)
{
  return s->size - 1 - mixer_stream_level(s);
}

uint32_t mixer_resample_most(uint32_t frames, uint32_t rate)
{
  return rate == 0 ? 0 :
         (uint32_t)((uint64_t)frames * MIXER_RATE / rate) + 2;
}

uint32_t mixer_resample(FAR struct mixer_resampler_s *r,
                        FAR const int16_t *in, uint32_t frames,
                        uint32_t rate, uint8_t channels,
                        FAR struct mixer_stream_s *s)
{
  FAR int16_t *out;
  uint32_t head = s->head;        /* The producer's own */
  uint32_t n = 0;
  uint32_t k;
  int32_t frac;
  int32_t a;
  int32_t b;
  int c;

  if (frames == 0 || rate == 0 || (channels != 1 && channels != 2))
    {
      return 0;
    }

  /* The first block, or another rate: afresh, at its first frame */

  if (rate != r->rate)
    {
      r->rate = rate;
      r->step = ((uint64_t)rate << 32) / MIXER_RATE;
      r->pos  = (uint64_t)1 << 32;
      for (c = 0; c < MIXER_CHANNELS; c++)
        {
          r->last[c] = (int16_t)mixer_frame(in, channels, 0, c);
        }
    }

  /* Position k is the last block's last frame (0) or this one's k - 1:
   * each output frame between k and k + 1, while k + 1 is in this block;
   * a stereo block's frames averaged on a mono output, as a sound's are
   */

  for (; ; )
    {
      k = (uint32_t)(r->pos >> 32);
      if (k >= frames)
        {
          break;
        }

      frac = (int32_t)((r->pos >> 17) & 0x7fff);   /* Q15 */
      out  = &s->frames[head * MIXER_CHANNELS];
      for (c = 0; c < MIXER_CHANNELS; c++)
        {
          a = k == 0 ? r->last[c] : mixer_frame(in, channels, k - 1, c);
          b = mixer_frame(in, channels, k, c);
          out[c] = (int16_t)(a + (((b - a) * frac) >> 15));
        }

      head = head + 1 == s->size ? 0 : head + 1;
      r->pos += r->step;
      n++;
    }

  r->pos -= (uint64_t)frames << 32;
  for (c = 0; c < MIXER_CHANNELS; c++)
    {
      r->last[c] = (int16_t)mixer_frame(in, channels, frames - 1, c);
    }

  __atomic_store_n(&s->head, head, __ATOMIC_RELEASE);
  return n;
}

uint32_t mixer_uses(FAR const struct mixer_s *m)
{
  FAR const struct mixer_stream_s *s = m->stream;
  uint32_t uses = 0;
  int i;

  for (i = 0; i < MIXER_VOICES; i++)
    {
      if (m->voices[i].sound != NULL)
        {
          uses |= 1u << m->voices[i].use;
        }
    }

  if (s != NULL && __atomic_load_n(&s->heard, __ATOMIC_ACQUIRE))
    {
      uses |= 1u << s->use;
    }

  return uses;
}

int mixer_fill(FAR struct mixer_s *m, FAR int16_t *out, size_t frames,
               FAR uint32_t *ended)
{
  int32_t gain[MIXER_VOICES];
  FAR struct mixer_voice_s *v;
  FAR struct mixer_stream_s *s = m->stream;
  FAR const int16_t *sf = NULL;
  uint32_t uses = mixer_uses(m);
  uint32_t take = 0;              /* The stream's frames, this fill */
  uint32_t at = 0;                /* The stream's next */
  int32_t sgain = 0;
  int nended = 0;
  int top = -1;
  int32_t acc[MIXER_CHANNELS];
  size_t n;
  int c;
  int i;

  /* The highest use playing mutes (alarm, ring) or ducks (notification)
   * the lower ones
   */

  for (i = MIXER_USES - 1; i >= 0; i--)
    {
      if (uses & (1u << i))
        {
          top = i;
          break;
        }
    }

  for (i = 0; i < MIXER_VOICES; i++)
    {
      v = &m->voices[i];
      if (v->sound != NULL)
        {
          gain[i] = mixer_gain(m, v->use, top);
        }
    }

  /* The stream, while it runs: as many frames as it holds, up to the
   * fill's; fewer, and it has run dry: the rest silent, it stops, and it
   * counts an underrun, unless it ended.  Read whatever its gain, so it
   * keeps its pace.
   */

  if (s != NULL && __atomic_load_n(&s->run, __ATOMIC_ACQUIRE))
    {
      at   = s->tail;             /* The mixer's own */
      take = mixer_held(s, __atomic_load_n(&s->head, __ATOMIC_ACQUIRE),
                        at);
      if (take < frames)
        {
          __atomic_store_n(&s->run, false, __ATOMIC_RELEASE);
          if (!__atomic_load_n(&s->ended, __ATOMIC_ACQUIRE))
            {
              __atomic_fetch_add(&s->underruns, 1, __ATOMIC_RELAXED);
            }
        }
      else
        {
          take = (uint32_t)frames;
        }

      sf    = s->frames;
      sgain = mixer_gain(m, s->use, top);
    }

  for (n = 0; n < frames; n++)
    {
      for (c = 0; c < MIXER_CHANNELS; c++)
        {
          acc[c] = 0;
        }

      if (n < take)
        {
          for (c = 0; c < MIXER_CHANNELS; c++)
            {
              acc[c] += (sf[at * MIXER_CHANNELS + c] * sgain) >> 15;
            }

          at = at + 1 == s->size ? 0 : at + 1;
        }

      for (i = 0; i < MIXER_VOICES; i++)
        {
          v = &m->voices[i];
          if (v->sound == NULL)
            {
              continue;
            }

          if ((v->pos >> 32) >= v->sound->frames)
            {
              if (!v->loop)
                {
                  v->sound = NULL;
                  if (nended < MIXER_VOICES)
                    {
                      ended[nended++] = v->handle;
                    }

                  continue;
                }

              /* Back into the sound, however far past its end: a sound
               * shorter than a step may be passed more than once
               */

              v->pos %= (uint64_t)v->sound->frames << 32;
            }

          for (c = 0; c < MIXER_CHANNELS; c++)
            {
              acc[c] += (mixer_sample(v, c) * gain[i]) >> 15;
            }

          v->pos += v->step;
        }

      for (c = 0; c < MIXER_CHANNELS; c++)
        {
          out[n * MIXER_CHANNELS + c] =
            mixer_clip(m->hp ? mixer_hp(&m->filter, c, (float)acc[c]) :
                       (float)acc[c]);
        }
    }

  if (take > 0)
    {
      __atomic_store_n(&s->tail, at, __ATOMIC_RELEASE);
    }

  return nended;
}
