/****************************************************************************
 * pnut-os/src/media/audio.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_MEDIA_AUDIO_H
#define __PNUT_OS_MEDIA_AUDIO_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include <pnut/module.h>
#include <pnut/service.h>
#include <pnut/timer.h>

#include "pnut/audio.pnut.h"
#include "pnut/audio.settings.h"
#include "pnut/audio.topics.h"
#include "pnut/board.pnut.h"
#include "pnut/services.pnut.h"

#include "mixer.h"
#ifdef CONFIG_PNUT_AUDIO_STREAM
#  include "stream.h"
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define AUDIO_SERVICE  "audio"
#define AUDIO_SOUNDS   8          /* Built-in sounds, at most */
#define AUDIO_NAME     16         /* A sound's name, with its NUL */
#define AUDIO_PATH     32

/* A stream's: its requests' User-Agent; how often the topic says how much
 * it has buffered, at most; the streams whose threads may still run, at
 * most: the one going and those stopped whose threads are still ending (a
 * name being looked up, which nothing interrupts), about 230 KB of the
 * heap each
 */

#define AUDIO_AGENT        "pnut-os/0.1"
#define AUDIO_STREAM_MS    1000
#define AUDIO_STREAMS      3

/* The call's route (Route): Telephony's program, the only one that may
 * ask; how often its connection is looked at while it has the speaker;
 * Route's requests waiting for Service states to say who sent them
 */

#define AUDIO_TELEPHONY    "telephony"
#define AUDIO_ROUTE_MS     1000
#define AUDIO_ASKS         2

/* The output's clock: buffers checked as they come back, in windows of
 * so many (see audio_clock_back())
 */

#define AUDIO_CLOCK_BUFFERS  16

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct audio_s;

/* The speaker's output: its driver on the device, a fake in the tests.
 * Once open, its thread asks audio_fill() for sound while it plays; wake
 * says a sound was added, so it plays if it was idle.  open and close are
 * called on the loop, wake on the loop too.  line writes one of the
 * board's switches in front of the speaker, a GPIO device (the call's
 * route): zero, or a negated errno value; called on the loop, under the
 * lock (audio_reserved()).
 */

struct audio_output_ops_s
{
  CODE int (*open)(FAR void *arg, FAR const char *path,
                   FAR struct audio_s *audio);
  CODE void (*close)(FAR void *arg);
  CODE void (*wake)(FAR void *arg);
  CODE int (*line)(FAR void *arg, FAR const char *path, bool high);
};

struct audio_config_s
{
  FAR const struct audio_output_ops_s *ops;
  FAR void *arg;

  /* Board's service, asked for the speaker; or the speaker's device as
   * given, Board not asked (device non-NULL)
   */

  FAR const char *board;
  FAR const char *device;

  FAR const char *sounds;         /* The built-in sounds' directory */
  uint32_t highpass;              /* The speaker's high-pass, Hz; 0: none */
  int stream_timeout_ms;          /* A stream's, to connect and for each
                                   * byte; 0: STREAM_TIMEOUT_MS */

  /* Service states': who sends Route, which Telephony alone may; NULL:
   * not asked, anyone may (the tests that do not route)
   */

  FAR const char *services;

  /* The call's route: the switch in front of the amplifier (1: the
   * modem's audio, 0: the codec's) and the amplifier's own, GPIO devices
   * written with line; NULL, either: the device has none, and Route only
   * says routed and mutes what plays
   */

  FAR const char *sel;
  FAR const char *amp;
};

/* Route asked, kept while Service states says who sent it */

struct audio_ask_s
{
  FAR struct audio_s *audio;
  struct pnut_request_s req;
  bool modem;
  bool used;
};

/* The output's clock: the window's start, and the buffers back since */

struct audio_clock_s
{
  struct timespec start;
  uint32_t buffers;
};

struct audio_sound_s
{
  char name[AUDIO_NAME];
  struct mixer_sound_s sound;
};

struct audio_s
{
  struct pnut_module_s module;    /* First */
  struct audio_config_s config;
  struct pnut_audio_server_s server;
  bool serving;
  struct pnut_audio_settings_s settings;
  bool settings_open;
  FAR struct pnut_publisher_s *topic;
  struct pnut_board_client_s board;
  bool board_open;

  /* The speaker, once known and open */

  bool speaker;
  char path[AUDIO_PATH];

  /* The built-in sounds, read whole at start */

  struct audio_sound_s sounds[AUDIO_SOUNDS];
  uint8_t nsounds;

  uint32_t handle;                /* The last given */
  pnut_audio_info_t info;         /* As last published */

#ifdef CONFIG_PNUT_AUDIO_STREAM
  /* The stream: the one going (NULL once it failed or stopped), what the
   * topic says of it (its handle 0: none), the timer that says how it
   * goes meanwhile; and every stream whose threads may still run, the one
   * going among them, each in the place it took to start until its
   * threads have ended
   */

  FAR struct stream_s *stream;
  uint32_t stream_handle;
  struct stream_status_s stream_status;
  FAR struct pnut_timer_s *stream_timer;
  FAR struct stream_s *streams[AUDIO_STREAMS];
#endif

  /* The media volume in effect (as last published: info).  A caller's
   * (SetMediaVolume) is written to Settings, one write at a time; while
   * one is under way the setting's value read back is not taken, being
   * older than the caller's.
   */

  uint8_t media;
  bool writing;
  uint8_t written;                /* The value under way */

  /* The call's route (Route): Telephony's while the connection it asked
   * on lasts, looked at on a timer; Service states says who asks.  The
   * board's driver switches the amplifier off whenever the codec's output
   * is released, so while routed Audio switches it on again at each
   * release, from the output's thread (audio_reserved()).  routed is
   * written under the lock, for that thread to read; at start the switch
   * goes to the codec, wherever a media program that stopped left it.
   */

  struct pnut_services_client_s services;
  bool services_open;
  struct audio_ask_s asks[AUDIO_ASKS];
  bool routed;
  struct pnut_endpoint_s route_from;
  FAR struct pnut_timer_s *route_timer;
  bool no_switches;               /* Said once: the device has none */

  /* The output's thread tells the loop that sounds ended, or that the
   * output failed
   */

  int eventfd;

  /* Shared with the output's thread, under lock */

  pthread_mutex_t lock;
  struct mixer_s mixer;
  int failed;                     /* The output's last failure, not yet
                                   * logged; 0 none */
  uint32_t played;                /* The output's last time playing: its */
  uint32_t played_ms;             /* buffers, the first to the last */
  bool reserved;                  /* The output holds the codec's */
  int amp_failed;                 /* The amplifier not switched on again
                                   * at a release: not yet logged */
};

/****************************************************************************
 * Public Data
 ****************************************************************************/

/* NuttX's audio driver, /dev/audio/pcmN (output.c) */

extern const struct audio_output_ops_s g_audio_output;

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: audio_init
 *
 * Description:
 *   Set Audio up, as a module to add to a loop.
 *
 ****************************************************************************/

void audio_init(FAR struct audio_s *audio,
                FAR const struct audio_config_s *config);

/****************************************************************************
 * Name: audio_fill
 *
 * Description:
 *   The output's thread: mix frames of sound (MIXER_CHANNELS, mono, 16
 *   bits, at MIXER_RATE) into out.
 *
 * Returned Value:
 *   Whether anything still plays.
 *
 ****************************************************************************/

bool audio_fill(FAR struct audio_s *audio, FAR int16_t *out, size_t frames);

/****************************************************************************
 * Name: audio_failed
 *
 * Description:
 *   The output's thread: the output failed (a negated errno value), so
 *   every sound ends.
 *
 ****************************************************************************/

void audio_failed(FAR struct audio_s *audio, int error);

/****************************************************************************
 * Name: audio_played
 *
 * Description:
 *   The output's thread: it stopped, after so many buffers came back over
 *   so many ms from the first to the last; logged at debug, the check of
 *   the output's clock.
 *
 ****************************************************************************/

void audio_played(FAR struct audio_s *audio, uint32_t buffers,
                  uint32_t ms);

/****************************************************************************
 * Name: audio_reserved
 *
 * Description:
 *   The output's thread: it reserved the codec's output (true), or
 *   released it (false), which the board's driver switches the amplifier
 *   with.  Called with the lock held across the driver's call and this
 *   one, so that a route given back reads the output's state as it is,
 *   and Route's switches are never written between the two.  At a
 *   release while routed, the amplifier the driver just switched off is
 *   switched on again at once, here.
 *
 ****************************************************************************/

void audio_reserved(FAR struct audio_s *audio, bool reserved);

/****************************************************************************
 * Name: audio_clock_start
 *
 * Description:
 *   The output's thread: it started the driver, now; the first window
 *   starts.
 *
 ****************************************************************************/

void audio_clock_start(FAR struct audio_clock_s *c,
                       FAR const struct timespec *now);

/****************************************************************************
 * Name: audio_clock_back
 *
 * Description:
 *   The output's thread: a buffer of so many frames came back from the
 *   driver, now (CLOCK_MONOTONIC).  Each AUDIO_CLOCK_BUFFERS buffers end
 *   a window, the next starting there: buffers back in less than half
 *   the time they play are the I2S failing, which hands every buffer
 *   back at once, looking played.
 *
 * Returned Value:
 *   Whether the window just ended says the output fails.
 *
 ****************************************************************************/

bool audio_clock_back(FAR struct audio_clock_s *c,
                      FAR const struct timespec *now, uint32_t frames);

#endif /* __PNUT_OS_MEDIA_AUDIO_H */
