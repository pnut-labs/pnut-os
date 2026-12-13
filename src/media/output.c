/****************************************************************************
 * pnut-os/src/media/output.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Audio's output (RFC 0032): NuttX's audio driver, /dev/audio/pcmN, fed by
 * a thread of its own.  The device stays open with its buffers; it is
 * reserved only while sounds play and for a while after, since the board
 * switches the amplifier on and keeps the chip from light sleep while it
 * is.  Audio is told of each reservation and release, under its lock
 * (audio_reserved()): during a call it switches the amplifier on again
 * after a release.  The call's switches are GPIO devices, written here
 * for Audio (output_line()).  Each time: reserved, set to 48 kHz mono, the
 * codec's one channel
 * (its reset after a stop takes its volume back to the driver's own), the
 * buffers filled from the mixer and queued, started, the volume set; each
 * buffer that comes back filled again, until two seconds of silence have
 * been mixed (about one and a half heard): stopped, the buffers back,
 * released.  Buffers back much faster than
 * they play stop it too, failed (output_thread()).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <fcntl.h>
#include <mqueue.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>

#include <nuttx/audio/audio.h>
#include <nuttx/ioexpander/gpio.h>

#include "audio.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The buffers: 4 of 16368 bytes, 8184 frames of mono, 170 ms each.  How
 * well the output plays follows how many buffers a second the I2S driver
 * is handed, not the rate: each hand-off glitches on the ESP32-S3's.
 * Buffers of 1024 stereo frames, 21 ms, 47 a second, distorted every sound
 * at every volume; these, under 6 a second, play clean.  16368 bytes
 * (4 x 4092, the size listened to on the device) is within the most the
 * driver takes, its 4 DMA descriptors (CONFIG_I2S_DMADESC_NUM) of 4095
 * bytes: 16380.  RFC 0032 starts with 20 ms periods; this is the first
 * device's.  Their number and frames are mixer.h's, MIXER_BUFFERS and
 * MIXER_BUFFER_FRAMES, which a stream's start follows (stream.h).
 *
 * The cost: while the output runs, during a sound or the hold after it, a
 * sound asked for waits behind the buffers queued, 0.5 to 0.7 s, and so do
 * a stop and a volume change; only a sound asked for once the output has
 * stopped starts at once, the buffers filled before the start.  A sound's
 * end (its handle in "ended", the uses published) is told as it is mixed,
 * up to 0.7 s before the speaker goes quiet.  Then the frames of silence
 * before the output stops: counted as they are mixed, so more than the
 * buffers queued, none of which a stop then cuts short.
 */

#define OUTPUT_BUFFERS   MIXER_BUFFERS
#define OUTPUT_BYTES     (MIXER_BUFFER_FRAMES * MIXER_CHANNELS * 2)
#define OUTPUT_HOLD      (2 * MIXER_RATE)
#define OUTPUT_VOLUME    730      /* The driver's 0 dB: volume is the
                                   * mixer's */
#define OUTPUT_STACK     4096     /* As nxplayer's: the start's path */
#define OUTPUT_DRAIN_MS  2000     /* A stop's buffers back by then */

#if defined(CONFIG_I2S_DMADESC_NUM) && \
    OUTPUT_BYTES > CONFIG_I2S_DMADESC_NUM * 4095
#  error "OUTPUT_BYTES is more than the I2S driver's DMA descriptors take"
#endif

#if OUTPUT_HOLD <= OUTPUT_BUFFERS * OUTPUT_BYTES / (MIXER_CHANNELS * 2)
#  error "OUTPUT_HOLD is no more than the buffers queued"
#endif

/* The thread's own messages, on the queue the driver writes to */

#define OUTPUT_MSG_WAKE  (AUDIO_MSG_USER + 0)
#define OUTPUT_MSG_QUIT  (AUDIO_MSG_USER + 1)

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct output_s
{
  FAR struct audio_s *audio;
  int fd;
  mqd_t mq;                       /* The thread's: the driver's and ours */
  mqd_t wake;                     /* The loop's end, never blocking */
  char mqname[24];
  pthread_t thread;
  bool running;
  FAR struct ap_buffer_s *buffers[OUTPUT_BUFFERS];
  bool queued[OUTPUT_BUFFERS];    /* With the driver */
  int nbuffers;
  uint32_t bytes;                 /* A buffer's */

  /* A wake waits in the queue: one at most, so that the queue always
   * has room for the driver, which waits for it (and would, inside a
   * stop, for ever).  Set by the loop alone, cleared by the thread alone,
   * as it takes the wake and before it acts on it: so a wake skipped
   * because one waits finds its sound mixed all the same.  Atomic loads
   * and stores.
   */

  bool woken;

  /* The thread's: a stop asked meanwhile for a start or the end; the
   * driver kept buffers past a stop, so none can be queued again
   */

  bool rewake;
  bool quit;
  bool broken;

  /* The buffers back, and when the first and last came: told when it
   * stops; and the clock, checked as they come
   */

  uint32_t back;
  struct timespec first;
  struct timespec last;
  struct audio_clock_s clock;
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static int output_open(FAR void *arg, FAR const char *path,
                       FAR struct audio_s *audio);
static void output_close(FAR void *arg);
static void output_wake(FAR void *arg);
static int output_line(FAR void *arg, FAR const char *path, bool high);

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct output_s g_output =
{
  .fd   = -1,
  .mq   = (mqd_t)-1,
  .wake = (mqd_t)-1,
};

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct audio_output_ops_s g_audio_output =
{
  output_open,
  output_close,
  output_wake,
  output_line
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int output_index(FAR struct output_s *o,
                        FAR struct ap_buffer_s *apb)
{
  int i;

  for (i = 0; i < o->nbuffers; i++)
    {
      if (o->buffers[i] == apb)
        {
          return i;
        }
    }

  return -1;
}

static int output_ioctl(FAR struct output_s *o, int cmd, unsigned long arg)
{
  return ioctl(o->fd, cmd, arg) < 0 ? -errno : OK;
}

/* The codec's output reserved, or released, Audio told under its lock:
 * the board's driver switches the amplifier with it, and Audio's route
 * reads and writes the amplifier under the same lock
 */

static int output_reserve(FAR struct output_s *o)
{
  int ret;

  pthread_mutex_lock(&o->audio->lock);
  ret = output_ioctl(o, AUDIOIOC_RESERVE, 0);
  audio_reserved(o->audio, ret >= 0);
  pthread_mutex_unlock(&o->audio->lock);
  return ret;
}

static void output_release(FAR struct output_s *o)
{
  pthread_mutex_lock(&o->audio->lock);
  output_ioctl(o, AUDIOIOC_RELEASE, 0);
  audio_reserved(o->audio, false);
  pthread_mutex_unlock(&o->audio->lock);
}

/* A buffer filled from the mixer; whether anything still plays */

static bool output_fill(FAR struct output_s *o, int i)
{
  FAR struct ap_buffer_s *apb = o->buffers[i];

  apb->nbytes  = o->bytes;
  apb->curbyte = 0;
  apb->flags   = 0;
  return audio_fill(o->audio, (FAR int16_t *)apb->samp,
                    o->bytes / (MIXER_CHANNELS * sizeof(int16_t)));
}

/* A filled buffer given to the driver */

static int output_queue(FAR struct output_s *o, int i)
{
  FAR struct ap_buffer_s *apb = o->buffers[i];
  struct audio_buf_desc_s desc;
  int ret;

  memset(&desc, 0, sizeof(desc));
  desc.numbytes = o->bytes;
  desc.u.buffer = apb;
  ret = output_ioctl(o, AUDIOIOC_ENQUEUEBUFFER, (unsigned long)&desc);
  if (ret >= 0)
    {
      o->queued[i] = true;
    }

  return ret;
}

/* A buffer back from the driver */

static int output_back(FAR struct output_s *o, FAR struct ap_buffer_s *apb)
{
  int i = output_index(o, apb);

  if (i >= 0)
    {
      o->queued[i] = false;
      clock_gettime(CLOCK_MONOTONIC, &o->last);
      if (o->back++ == 0)
        {
          o->first = o->last;
        }
    }

  return i;
}

/****************************************************************************
 * Name: output_begin
 *
 * Description:
 *   Reserve, configure, fill, queue and start.
 *
 ****************************************************************************/

static int output_begin(FAR struct output_s *o)
{
  struct audio_caps_desc_s caps;
  struct timespec now;
  int ret;
  int i;

  if (o->broken)
    {
      return -EIO;
    }

  ret = output_reserve(o);
  if (ret < 0)
    {
      return ret;
    }

  memset(&caps, 0, sizeof(caps));
  caps.caps.ac_len            = sizeof(struct audio_caps_s);
  caps.caps.ac_type           = AUDIO_TYPE_OUTPUT;
  caps.caps.ac_channels       = MIXER_CHANNELS;
  caps.caps.ac_controls.hw[0] = MIXER_RATE & 0xffff;
  caps.caps.ac_controls.b[3]  = MIXER_RATE >> 16;
  caps.caps.ac_controls.b[2]  = 16;
  caps.caps.ac_subtype        = AUDIO_FMT_PCM;
  ret = output_ioctl(o, AUDIOIOC_CONFIGURE, (unsigned long)&caps);
  if (ret < 0)
    {
      goto err;
    }

  o->back = 0;
  for (i = 0; i < o->nbuffers; i++)
    {
      if (!o->queued[i])
        {
          output_fill(o, i);
          ret = output_queue(o, i);
          if (ret < 0)
            {
              goto err;
            }
        }
    }

  ret = output_ioctl(o, AUDIOIOC_START, 0);
  if (ret < 0)
    {
      goto err;
    }

  clock_gettime(CLOCK_MONOTONIC, &now);
  audio_clock_start(&o->clock, &now);

  /* After the start, as nxplayer does: the stop before set it to mute */

  memset(&caps, 0, sizeof(caps));
  caps.caps.ac_len            = sizeof(struct audio_caps_s);
  caps.caps.ac_type           = AUDIO_TYPE_FEATURE;
  caps.caps.ac_format.hw      = AUDIO_FU_VOLUME;
  caps.caps.ac_controls.hw[0] = OUTPUT_VOLUME;
  output_ioctl(o, AUDIOIOC_CONFIGURE, (unsigned long)&caps);
  return OK;

err:
  output_release(o);
  return ret;
}

/****************************************************************************
 * Name: output_end
 *
 * Description:
 *   Stop, wait for the buffers to come back, release; and say how fast
 *   they came, from the first to the last before the stop.
 *
 ****************************************************************************/

static void output_end(FAR struct output_s *o)
{
  struct audio_msg_s msg;
  struct timespec until;
  unsigned int prio;
  uint32_t ms = 0;
  ssize_t n;
  int i;

  if (o->back > 1)
    {
      ms = (uint32_t)((o->last.tv_sec - o->first.tv_sec) * 1000 +
                      (o->last.tv_nsec - o->first.tv_nsec) / 1000000);
    }

  audio_played(o->audio, o->back, ms);
  output_ioctl(o, AUDIOIOC_STOP, 0);

  clock_gettime(CLOCK_REALTIME, &until);
  until.tv_sec += OUTPUT_DRAIN_MS / 1000;
  for (; ; )
    {
      n = mq_timedreceive(o->mq, (FAR char *)&msg, sizeof(msg), &prio,
                          &until);
      if (n < 0 && errno == EINTR)
        {
          continue;
        }

      if (n < 0)
        {
          /* Not all back: those the driver keeps cannot be queued again,
           * nor freed while it may use them
           */

          o->broken = true;
          output_release(o);
          audio_failed(o->audio, -ETIMEDOUT);
          return;
        }

      if (n != sizeof(msg) || msg.msg_id == AUDIO_MSG_COMPLETE)
        {
          break;
        }

      if (msg.msg_id == AUDIO_MSG_DEQUEUE)
        {
          output_back(o, msg.u.ptr);
        }
      else if (msg.msg_id == OUTPUT_MSG_WAKE)
        {
          __atomic_store_n(&o->woken, false, __ATOMIC_RELEASE);
          o->rewake = true;
        }
      else if (msg.msg_id == OUTPUT_MSG_QUIT)
        {
          o->quit = true;
        }
    }

  output_release(o);

  /* After the driver's own end, every buffer is back */

  for (i = 0; i < o->nbuffers; i++)
    {
      o->queued[i] = false;
    }
}

/****************************************************************************
 * Name: output_thread
 ****************************************************************************/

static FAR void *output_thread(FAR void *arg)
{
  FAR struct output_s *o = arg;
  struct audio_msg_s msg;
  unsigned int prio;
  uint32_t silent = 0;            /* Frames of it, playing */
  uint32_t frames = o->bytes / (MIXER_CHANNELS * sizeof(int16_t));
  bool playing = false;
  bool sound;
  ssize_t n;
  int ret;
  int i;

  while (!o->quit)
    {
      if (o->rewake && !playing)
        {
          msg.msg_id = OUTPUT_MSG_WAKE;
          o->rewake  = false;
        }
      else
        {
          n = mq_receive(o->mq, (FAR char *)&msg, sizeof(msg), &prio);
          if (n != sizeof(msg))
            {
              continue;
            }
        }

      switch (msg.msg_id)
        {
          case OUTPUT_MSG_WAKE:
            __atomic_store_n(&o->woken, false, __ATOMIC_RELEASE);
            if (!playing)
              {
                ret = output_begin(o);
                if (ret < 0)
                  {
                    audio_failed(o->audio, ret);
                    break;
                  }

                playing = true;
                silent  = 0;
              }
            break;

          case OUTPUT_MSG_QUIT:
            o->quit = true;
            break;

          case AUDIO_MSG_DEQUEUE:
            i = output_back(o, msg.u.ptr);
            if (!playing || i < 0)
              {
                break;
              }

            /* Back much faster than they play: the I2S failing, as when
             * it cannot allocate the internal buffer its DMA needs.  The
             * driver hands such a buffer back at once, emptied as a played
             * one is, and says nothing else.  Queued again, the buffers
             * would circle without a wait, above every thread below:
             * Audio's loop, which would stop the sound, among them.
             */

            if (audio_clock_back(&o->clock, &o->last, frames))
              {
                output_end(o);
                playing = false;
                audio_failed(o->audio, -EIO);
                break;
              }

            /* Filled first: a sound added meanwhile plays on, even in the
             * hold's last moment, when its wake was taken while playing
             */

            sound  = output_fill(o, i);
            silent = sound ? 0 : silent + frames;
            if (silent >= OUTPUT_HOLD)
              {
                output_end(o);
                playing = false;
                break;
              }

            ret = output_queue(o, i);
            if (ret < 0)
              {
                output_end(o);
                playing = false;
                audio_failed(o->audio, ret);
              }
            break;

          case AUDIO_MSG_COMPLETE:
            if (playing)
              {
                /* Ended by itself: not by us */

                output_end(o);
                playing = false;
                audio_failed(o->audio, -EIO);
              }
            break;

          default:
            break;
        }
    }

  if (playing)
    {
      output_end(o);
    }

  return NULL;
}

/****************************************************************************
 * Name: output_open
 ****************************************************************************/

static int output_open(FAR void *arg, FAR const char *path,
                       FAR struct audio_s *audio)
{
  FAR struct output_s *o = &g_output;
  struct audio_buf_desc_s desc;
  struct sched_param param;
  struct mq_attr attr;
  pthread_attr_t tattr;
  int ret;
  int i;

  memset(o, 0, sizeof(*o));
  o->audio = audio;
  o->mq    = (mqd_t)-1;
  o->wake  = (mqd_t)-1;

  o->fd = open(path, O_RDWR | O_CLOEXEC);
  if (o->fd < 0)
    {
      return -errno;
    }

  o->nbuffers = OUTPUT_BUFFERS;
  o->bytes    = OUTPUT_BYTES;

  /* The queue: every buffer, the driver's end, and our own messages */

  snprintf(o->mqname, sizeof(o->mqname), "/pnut-audio-%d", (int)getpid());
  memset(&attr, 0, sizeof(attr));
  attr.mq_maxmsg  = o->nbuffers + 8;
  attr.mq_msgsize = sizeof(struct audio_msg_s);
  o->mq = mq_open(o->mqname, O_RDWR | O_CREAT, 0600, &attr);
  if (o->mq == (mqd_t)-1)
    {
      ret = -errno;
      goto err;
    }

  o->wake = mq_open(o->mqname, O_WRONLY | O_NONBLOCK);
  if (o->wake == (mqd_t)-1)
    {
      ret = -errno;
      goto err;
    }

  ret = output_ioctl(o, AUDIOIOC_REGISTERMQ, (unsigned long)o->mq);
  if (ret < 0)
    {
      goto err;
    }

  for (i = 0; i < o->nbuffers; i++)
    {
      memset(&desc, 0, sizeof(desc));
      desc.numbytes  = OUTPUT_BYTES;
      desc.u.pbuffer = &o->buffers[i];
      if (ioctl(o->fd, AUDIOIOC_ALLOCBUFFER, (unsigned long)&desc) !=
          sizeof(desc))
        {
          ret = -ENOMEM;
          goto err;
        }
    }

  pthread_attr_init(&tattr);
  param.sched_priority = sched_get_priority_max(SCHED_FIFO) - 9;
  pthread_attr_setinheritsched(&tattr, PTHREAD_EXPLICIT_SCHED);
  pthread_attr_setschedpolicy(&tattr, SCHED_FIFO);
  pthread_attr_setschedparam(&tattr, &param);
  pthread_attr_setstacksize(&tattr, OUTPUT_STACK);
  ret = -pthread_create(&o->thread, &tattr, output_thread, o);
  pthread_attr_destroy(&tattr);
  if (ret < 0)
    {
      goto err;
    }

  pthread_setname_np(o->thread, "audio");
  o->running = true;
  return OK;

err:
  output_close(o);
  return ret;
}

/****************************************************************************
 * Name: output_close
 ****************************************************************************/

static void output_close(FAR void *arg)
{
  FAR struct output_s *o = &g_output;
  struct audio_buf_desc_s desc;
  struct audio_msg_s msg;
  int i;

  if (o->running)
    {
      memset(&msg, 0, sizeof(msg));
      msg.msg_id = OUTPUT_MSG_QUIT;
      mq_send(o->mq, (FAR const char *)&msg, sizeof(msg), 0);
      pthread_join(o->thread, NULL);
      o->running = false;
    }

  /* Every buffer freed, but those a broken driver may still use: left */

  for (i = 0; i < o->nbuffers; i++)
    {
      if (o->buffers[i] != NULL && !(o->broken && o->queued[i]))
        {
          memset(&desc, 0, sizeof(desc));
          desc.u.buffer = o->buffers[i];
          ioctl(o->fd, AUDIOIOC_FREEBUFFER, (unsigned long)&desc);
          o->buffers[i] = NULL;
        }
    }

  if (o->fd >= 0)
    {
      ioctl(o->fd, AUDIOIOC_UNREGISTERMQ, 0);
      close(o->fd);
      o->fd = -1;
    }

  if (o->wake != (mqd_t)-1)
    {
      mq_close(o->wake);
      o->wake = (mqd_t)-1;
    }

  if (o->mq != (mqd_t)-1)
    {
      mq_close(o->mq);
      mq_unlink(o->mqname);
      o->mq = (mqd_t)-1;
    }
}

/****************************************************************************
 * Name: output_wake
 *
 * Description:
 *   The loop: a sound was added.  Never blocks.  A wake not yet taken
 *   is enough: the thread mixes every sound added before it takes it.
 *
 ****************************************************************************/

static void output_wake(FAR void *arg)
{
  FAR struct output_s *o = &g_output;
  struct audio_msg_s msg;

  if (o->wake == (mqd_t)-1 || __atomic_load_n(&o->woken, __ATOMIC_ACQUIRE))
    {
      return;
    }

  __atomic_store_n(&o->woken, true, __ATOMIC_RELEASE);
  memset(&msg, 0, sizeof(msg));
  msg.msg_id = OUTPUT_MSG_WAKE;
  if (mq_send(o->wake, (FAR const char *)&msg, sizeof(msg), 0) < 0)
    {
      __atomic_store_n(&o->woken, false, __ATOMIC_RELEASE);
    }
}

/****************************************************************************
 * Name: output_line
 *
 * Description:
 *   One of the call's switches, a GPIO device, written: opened each time,
 *   as a call routes rarely.
 *
 ****************************************************************************/

static int output_line(FAR void *arg, FAR const char *path, bool high)
{
  int ret = OK;
  int fd;

  fd = open(path, O_RDWR | O_CLOEXEC);
  if (fd < 0)
    {
      return -errno;
    }

  if (ioctl(fd, GPIOC_WRITE, (unsigned long)high) < 0)
    {
      ret = -errno;
    }

  close(fd);
  return ret;
}
