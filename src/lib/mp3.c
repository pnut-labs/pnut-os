/****************************************************************************
 * pnut-os/src/lib/mp3.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* An MP3 decoder (pnut/mp3.h), Audio's for a stream and radiobench's:
 * minimp3 (RFC 0032), fed a stream's bytes as they come, giving 16-bit
 * samples a frame at a time.  minimp3's
 * implementation is compiled here, layer III alone, in plain C on every
 * machine (no SSE on the computer, as the device has none), so that the
 * tests decode as the device does.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdlib.h>
#include <string.h>

#include <pnut/mp3.h>

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD

#include <minimp3.h>

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct pnut_mp3_s
{
  mp3dec_t dec;                   /* minimp3's state between frames */
  struct pnut_mp3_stats_s stats;
  bool found;                     /* A frame was found since the last
                                   * search began */
  size_t pos;                     /* The next byte to decode */
  size_t len;                     /* The bytes held, from in[0] */
  int16_t pcm[PNUT_MP3_SAMPLES];
  uint8_t in[PNUT_MP3_INPUT];
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Move the bytes not decoded yet to the start */

static void mp3_compact(FAR struct pnut_mp3_s *mp3)
{
  if (mp3->pos > 0)
    {
      memmove(mp3->in, mp3->in + mp3->pos, mp3->len - mp3->pos);
      mp3->len -= mp3->pos;
      mp3->pos = 0;
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

FAR struct pnut_mp3_s *pnut_mp3_new(void)
{
  FAR struct pnut_mp3_s *mp3;

  mp3 = malloc(sizeof(*mp3));
  if (mp3 != NULL)
    {
      pnut_mp3_reset(mp3);
    }

  return mp3;
}

void pnut_mp3_free(FAR struct pnut_mp3_s *mp3)
{
  free(mp3);
}

void pnut_mp3_reset(FAR struct pnut_mp3_s *mp3)
{
  mp3dec_init(&mp3->dec);
  memset(&mp3->stats, 0, sizeof(mp3->stats));
  mp3->found = false;
  mp3->pos = 0;
  mp3->len = 0;
}

size_t pnut_mp3_room(FAR const struct pnut_mp3_s *mp3)
{
  return PNUT_MP3_INPUT - (mp3->len - mp3->pos);
}

size_t pnut_mp3_push(FAR struct pnut_mp3_s *mp3,
                         FAR const void *data, size_t len)
{
  if (len > PNUT_MP3_INPUT - mp3->len)
    {
      mp3_compact(mp3);
    }

  if (len > PNUT_MP3_INPUT - mp3->len)
    {
      len = PNUT_MP3_INPUT - mp3->len;
    }

  memcpy(mp3->in + mp3->len, data, len);
  mp3->len += len;
  return len;
}

int pnut_mp3_next(FAR struct pnut_mp3_s *mp3, bool end,
                      FAR struct pnut_mp3_pcm_s *pcm)
{
  mp3dec_frame_info_t info;
  size_t avail;
  size_t drop;
  int samples;

  for (; ; )
    {
      avail = mp3->len - mp3->pos;
      if (avail == 0 || (!end && avail <= PNUT_MP3_LOW))
        {
          if (avail == 0)
            {
              mp3->pos = 0;
              mp3->len = 0;
            }

          return 0;
        }

      /* minimp3 sets hz only for a frame it found; with none, it counts
       * every byte given as skippable
       */

      memset(&info, 0, sizeof(info));
      samples = mp3dec_decode_frame(&mp3->dec, mp3->in + mp3->pos,
                                    (int)avail, mp3->pcm, &info);

      if (info.hz == 0 || info.frame_bytes <= 0)
        {
          /* No frame: a search, from here on, keeping the bytes where a
           * frame may begin
           */

          if (mp3->found)
            {
              mp3->found = false;
              mp3->stats.resyncs++;
            }

          drop = avail;
          if (!end)
            {
              drop = avail > PNUT_MP3_KEEP ?
                     avail - PNUT_MP3_KEEP : 0;
            }

          mp3->stats.skipped += drop;
          mp3->pos += drop;
          if (!end)
            {
              mp3_compact(mp3);
            }

          if (drop == 0 || !end)
            {
              return 0;
            }

          continue;
        }

      if (info.frame_offset > 0)
        {
          mp3->stats.skipped += (uint32_t)info.frame_offset;
          if (mp3->found)
            {
              mp3->stats.resyncs++;
            }
        }

      mp3->found = true;
      mp3->pos += (size_t)info.frame_bytes;
      if (samples <= 0)
        {
          mp3->stats.empty++;
          continue;
        }

      mp3->stats.frames++;
      pcm->samples  = mp3->pcm;
      pcm->frames   = samples;
      pcm->rate     = info.hz;
      pcm->channels = info.channels;
      pcm->kbps     = info.bitrate_kbps;
      return 1;
    }
}

void pnut_mp3_stats(FAR const struct pnut_mp3_s *mp3,
                        FAR struct pnut_mp3_stats_s *stats)
{
  *stats = mp3->stats;
}

size_t pnut_mp3_size(void)
{
  return sizeof(struct pnut_mp3_s);
}

size_t pnut_mp3_stack(void)
{
  return sizeof(mp3dec_scratch_t) + sizeof(bs_t);
}
