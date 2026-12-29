/****************************************************************************
 * pnut-os/src/radios/sim_radio.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The simulator's LoRa radio (RFC 0022): behind the operations of the
 * device's (device.c), a file on the computer is the air.  A send adds its
 * packet's line to the file, and takes as long as the packet; every radio
 * that has the file open reads the lines added and works out, once a
 * packet has ended, whether it heard it (sim_air.c).  So running copies of
 * the simulator hear each other, and tools/lora-air.py sees and sends
 * packets too.
 *
 * The simulator mounts the computer's folder it was started in at /data,
 * and Board's description names a file there.  A line is written whole,
 * at the file's end, whoever else writes.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#include <pnut/log.h>

#include "sim_radio.h"

#if defined(__NuttX__) && !defined(CONFIG_ARCH_SIM)
#  error "The simulated LoRa radio is the simulator's alone"
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* How often the file is looked at: a packet is heard this long after its
 * end, at most
 */

#define SIM_LOOK_MS      10

/****************************************************************************
 * Private Data
 ****************************************************************************/

static FAR const char * const g_fates[SIM_FATE_COUNT] =
{
  "heard",
  "another channel or configuration",
  "it began before this radio listened",
  "its preamble is too short for the duty cycle",
  "this radio was sending",
  "too weak",
  "it collided with another",
  "lost by a rule"
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int64_t sim_monotonic(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static uint64_t sim_now(FAR struct sim_radio_s *sim)
{
  return sim->now != NULL ? sim->now() :
         (uint64_t)(sim_monotonic() + sim->ahead_ms);
}

/****************************************************************************
 * Name: sim_stamp
 *
 * Description:
 *   Set the air's clock by the file, a line just written or found there.
 *   The copies of the simulator share no clock, but the computer stamps
 *   the file with its own at each line.  That moment has passed: a clock
 *   it lies ahead of is behind (the computer was asleep, say).
 *
 ****************************************************************************/

static void sim_stamp(FAR struct sim_radio_s *sim)
{
  struct stat st;
  int64_t ahead;

  if (fstat(sim->fd, &st) >= 0)
    {
      ahead = (int64_t)st.st_mtim.tv_sec * 1000 +
              st.st_mtim.tv_nsec / 1000000 - sim_monotonic();
      if (ahead > sim->ahead_ms)
        {
          sim->ahead_ms = ahead;
        }
    }
}

/****************************************************************************
 * Name: sim_write
 *
 * Description:
 *   A line added to the air's file.
 *
 ****************************************************************************/

static int sim_write(FAR struct sim_radio_s *sim, FAR const char *line,
                     size_t len)
{
  ssize_t n;

  n = write(sim->fd, line, len);
  if (n < 0)
    {
      return -errno;
    }

  if ((size_t)n != len)
    {
      return -EIO;
    }

  sim_stamp(sim);
  return OK;
}

/****************************************************************************
 * Name: sim_read
 *
 * Description:
 *   Take in the lines added to the air's file since.  One whose end is
 *   not there yet waits for it.  A file emptied or removed meanwhile has
 *   nothing more for this radio, though it grows again: the radios count
 *   themselves anew in it, and another may have this one's number.
 *
 ****************************************************************************/

static void sim_read(FAR struct sim_radio_s *sim)
{
  struct stat st;
  FAR char *line;
  FAR char *end;
  off_t at;
  ssize_t n;
  int ret;

  for (; ; )
    {
      if (sim->gone || lseek(sim->fd, sim->pos, SEEK_SET) < 0)
        {
          return;
        }

      n = read(sim->fd, sim->buf, sizeof(sim->buf));
      if (n <= 0)
        {
          if (fstat(sim->fd, &st) >= 0 &&
              (st.st_size < sim->pos || st.st_nlink == 0))
            {
              sim->gone = true;
            }

          return;
        }

      sim_stamp(sim);
      line = sim->buf;
      while ((end = memchr(line, '\n', sim->buf + n - line)) != NULL)
        {
          *end = '\0';
          at   = sim->pos + (end + 1 - sim->buf);
          ret  = sim_air_line(&sim->air, &sim->ear, line);
          if (ret == SIM_AIR_ON && at == sim->joined)
            {
              sim->ear.number = sim->air.radios;
            }
          else if (ret < 0)
            {
              sim->odd = at;
            }

          line = end + 1;
        }

      if (line == sim->buf)
        {
          if ((size_t)n < sizeof(sim->buf))
            {
              return;
            }

          line += n;              /* Longer than any line: past it */
        }

      sim->pos += line - sim->buf;
    }
}

/****************************************************************************
 * Name: sim_join
 *
 * Description:
 *   Open the air's file, and join it: the radio's number is how many
 *   joined, with it.  It then reads the file anew, for the rules of the
 *   way to that number; what has ended by now is not for it.  The file it
 *   already joined stays open, so that opened again it is known, by its
 *   place on the computer's disk, from a new one of the same name.
 *
 ****************************************************************************/

static int sim_join(FAR struct sim_radio_s *sim, FAR const char *path)
{
  struct stat before;
  struct stat st;
  int ret;
  int fd;

  fd = open(path, O_RDWR | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
  if (fd < 0)
    {
      return -errno;
    }

  if (sim->fd >= 0)
    {
      if (!sim->gone &&
          fstat(sim->fd, &before) >= 0 && fstat(fd, &st) >= 0 &&
          st.st_ino == before.st_ino && st.st_dev == before.st_dev &&
          st.st_size >= sim->pos)
        {
          close(fd);
          return OK;
        }

      close(sim->fd);
    }

  sim->fd         = fd;
  sim->pos        = 0;
  sim->sent       = 0;
  sim->told       = false;
  sim->gone       = false;
  sim->gone_told  = false;
  sim->ear.number = 0;
  sim_air_init(&sim->air);

  ret = sim_write(sim, "on\n", 3);
  if (ret >= 0)
    {
      sim->joined       = lseek(fd, 0, SEEK_CUR);
      sim->ear.since_ms = sim_now(sim);
      sim_read(sim);
      ret = sim->ear.number > 0 ? OK : -EIO;
    }

  if (ret >= 0)
    {
      sim->pos = 0;
      sim_air_init(&sim->air);
      sim_read(sim);
    }

  if (ret < 0)
    {
      close(fd);
      sim->fd = -1;
    }

  return ret;
}

/****************************************************************************
 * Name: sim_open, sim_close
 *
 * Description:
 *   The descriptor given is a timer's: readable every SIM_LOOK_MS, when
 *   the loop asks for the packets heard, as the device's driver is when it
 *   has one.
 *
 ****************************************************************************/

static int sim_open(FAR void *arg, FAR const char *path)
{
  FAR struct sim_radio_s *sim = arg;
  struct itimerspec every;
  int ret;

  pthread_mutex_lock(&sim->lock);
  ret = sim_join(sim, path);
  if (ret >= 0)
    {
      memset(&every, 0, sizeof(every));
      every.it_value.tv_nsec    = SIM_LOOK_MS * 1000000;
      every.it_interval.tv_nsec = SIM_LOOK_MS * 1000000;

      sim->timer = timerfd_create(CLOCK_MONOTONIC,
                                  TFD_NONBLOCK | TFD_CLOEXEC);
      ret = sim->timer;
      if (ret < 0)
        {
          ret = -errno;
        }
      else if (timerfd_settime(sim->timer, 0, &every, NULL) < 0)
        {
          ret = -errno;
          close(sim->timer);
          sim->timer = -1;
        }
    }

  pthread_mutex_unlock(&sim->lock);
  return ret;
}

static void sim_close(FAR void *arg)
{
  FAR struct sim_radio_s *sim = arg;

  if (sim->timer >= 0)
    {
      close(sim->timer);
      sim->timer = -1;
    }
}

static int sim_setup(FAR void *arg, FAR const struct radio_lora_s *lora,
                     uint8_t listen, uint32_t listen_us, uint32_t sleep_us)
{
  FAR struct sim_radio_s *sim = arg;

  pthread_mutex_lock(&sim->lock);
  sim->ear.lora     = *lora;
  sim->ear.since_ms = sim_now(sim);
  sim->ear.gap_us   = listen == PNUT_RADIO_LISTEN_RADIO_LISTEN_DUTY_CYCLE ?
                      listen_us + sleep_us : 0;
  pthread_mutex_unlock(&sim->lock);
  return OK;
}

/****************************************************************************
 * Name: sim_tell
 *
 * Description:
 *   To the log, on the loop: the radio's number, which the air's rules
 *   name, a line of the file that was not understood, and a file that is
 *   gone.
 *
 ****************************************************************************/

static void sim_tell(FAR struct sim_radio_s *sim)
{
  if (sim->module != NULL && !sim->told)
    {
      pnut_log(sim->module, PNUT_LOG_INFO,
               "Simulated: radio %" PRIu32 " of the air's file",
               sim->ear.number);
    }

  if (sim->module != NULL && sim->odd > 0)
    {
      pnut_log(sim->module, PNUT_LOG_WARNING,
               "Not understood, or a packet or a rule too many: the line "
               "of the air's file that ends at byte %ld", (long)sim->odd);
    }

  if (sim->module != NULL && sim->gone && !sim->gone_told)
    {
      pnut_log(sim->module, PNUT_LOG_WARNING,
               "The air's file was emptied or removed: nothing is heard "
               "until the radio is opened again");
    }

  sim->told      = true;
  sim->odd       = 0;
  sim->gone_told = sim->gone;
}

/****************************************************************************
 * Name: sim_receive
 *
 * Description:
 *   The next packet heard.  One that is not heard is told to the log, with
 *   why, at the level debug.
 *
 ****************************************************************************/

static int sim_receive(FAR void *arg, FAR struct radio_heard_s *heard)
{
  FAR struct sim_radio_s *sim = arg;
  FAR struct sim_air_packet_s *p;
  uint64_t times;
  int ret = 0;
  int fate;

  pthread_mutex_lock(&sim->lock);
  while (read(sim->timer, &times, sizeof(times)) > 0);
  sim_read(sim);
  sim_tell(sim);
  while (ret == 0 &&
         (p = sim_air_ended(&sim->air, sim_now(sim))) != NULL)
    {
      p->done = true;
      if (p->from == sim->ear.number || p->end_ms <= sim->ear.since_ms)
        {
          continue;
        }

      fate = sim_air_fate(&sim->air, p, &sim->ear, heard);
      if (fate == SIM_FATE_HEARD)
        {
          ret = 1;
        }
      else if (sim->module != NULL)
        {
          pnut_log(sim->module, PNUT_LOG_DEBUG,
                   "Radio %" PRIu32 "'s packet %" PRIu32 " not heard by "
                   "radio %" PRIu32 ": %s", p->from, p->count,
                   sim->ear.number, g_fates[fate]);
        }
    }

  pthread_mutex_unlock(&sim->lock);
  return ret;
}

static int sim_clear(FAR void *arg)
{
  FAR struct sim_radio_s *sim = arg;
  bool busy;

  pthread_mutex_lock(&sim->lock);
  sim_read(sim);
  busy = sim_air_busy(&sim->air, &sim->ear, sim_now(sim));
  pthread_mutex_unlock(&sim->lock);
  return !busy;
}

static int sim_send(FAR void *arg, FAR const uint8_t *data, size_t len)
{
  FAR struct sim_radio_s *sim = arg;
  struct sim_air_packet_s p;
  struct timespec ts;
  uint32_t ms;
  int ret;

  if (len == 0 || len > RADIO_PAYLOAD)
    {
      return -EINVAL;
    }

  memset(&p, 0, sizeof(p));
  p.len = (uint8_t)len;
  memcpy(p.data, data, len);

  pthread_mutex_lock(&sim->lock);
  p.lora     = sim->ear.lora;
  p.from     = sim->ear.number;
  p.count    = ++sim->sent;
  p.start_ms = sim_now(sim);
  ret = sim_air_format(&p, sim->buf, sizeof(sim->buf));
  if (ret >= 0)
    {
      ret = sim_write(sim, sim->buf, (size_t)ret);
    }

  pthread_mutex_unlock(&sim->lock);
  if (ret < 0)
    {
      return ret;
    }

  /* It is on the air now */

  ms         = radio_air_ms(radio_airtime_us(&p.lora, len));
  ts.tv_sec  = ms / 1000;
  ts.tv_nsec = (long)(ms % 1000) * 1000000;
  while (nanosleep(&ts, &ts) < 0 && errno == EINTR);
  return OK;
}

/* The simulator has no antenna to switch */

static int sim_antenna(FAR void *arg, FAR const char *line, bool internal)
{
  return OK;
}

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct radio_dev_ops_s g_radio_sim =
{
  sim_open,
  sim_close,
  sim_setup,
  sim_receive,
  sim_clear,
  sim_send,
  sim_antenna
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void sim_radio_init(FAR struct sim_radio_s *sim,
                    FAR struct pnut_module_s *module,
                    CODE uint64_t (*now)(void))
{
  memset(sim, 0, sizeof(*sim));
  pthread_mutex_init(&sim->lock, NULL);
  sim->module   = module;
  sim->now      = now;
  sim->fd       = -1;
  sim->timer    = -1;
  sim->ahead_ms = INT64_MIN;
}

void sim_radio_deinit(FAR struct sim_radio_s *sim)
{
  if (sim->fd >= 0)
    {
      close(sim->fd);
      sim->fd = -1;
    }

  pthread_mutex_destroy(&sim->lock);
}
