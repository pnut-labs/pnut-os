/****************************************************************************
 * pnut-os/src/media/main.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The media program (RFC 0007): so far Haptics (RFC 0033) and Audio
 * (RFC 0032).  NxInit starts it once the system program is ready.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pnut/loop.h>
#include <pnut/module.h>

#include "haptics.h"
#ifdef CONFIG_PNUT_AUDIO
#  include "audio.h"
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Board's service, in the system program: the motor, the speaker; and
 * Service states', who sends Audio's Route
 */

#define MEDIA_BOARD     "board"
#define MEDIA_SERVICES  "services"

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* The program's modules, on its heap */

struct media_s
{
  struct haptics_s haptics;
#ifdef CONFIG_PNUT_AUDIO
  struct audio_s audio;
#endif
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct pnut_loop_config_s config;
  struct haptics_config_s hconfig;
  FAR struct pnut_loop_s *loop;
  FAR struct media_s *m;
#ifdef CONFIG_PNUT_AUDIO
  struct audio_config_s aconfig;
#endif
  int ret;

  /* The modules' state (Haptics' 5.2 KB, Audio's 6.6 KB) from the heap, in
   * external memory: statics would keep it in the internal memory, the
   * kernel's (#180)
   */

  m = calloc(1, sizeof(*m));
  if (m == NULL)
    {
      fprintf(stderr, "pnut_media: no memory\n");
      return EXIT_FAILURE;
    }

  pnut_loop_defaults(&config);
  config.name    = "media";
  config.levels  = true;
  config.workers = 0;
  config.jobs    = 0;

  /* Audio's route: a client of Service states, and a timer while a call
   * has the speaker
   */

  config.fds     = CONFIG_PNUT_LIB_FDS + 1;
  config.timers  = CONFIG_PNUT_LIB_TIMERS + 2;

  ret = pnut_loop_create(&config, &loop);
  if (ret < 0)
    {
      fprintf(stderr, "pnut_media: no loop: %d\n", ret);
      free(m);
      return EXIT_FAILURE;
    }

  memset(&hconfig, 0, sizeof(hconfig));
  hconfig.ops   = &g_haptics_ff;
  hconfig.board = MEDIA_BOARD;
  if (CONFIG_PNUT_HAPTICS_DEVICE[0] != '\0')
    {
      hconfig.device = CONFIG_PNUT_HAPTICS_DEVICE;
    }

  haptics_init(&m->haptics, &hconfig);

  ret = pnut_module_add(loop, &m->haptics.module);

#ifdef CONFIG_PNUT_AUDIO
  if (ret >= 0)
    {
      memset(&aconfig, 0, sizeof(aconfig));
      aconfig.ops      = &g_audio_output;
      aconfig.board    = MEDIA_BOARD;
      aconfig.sounds   = CONFIG_PNUT_AUDIO_SOUNDS;
      aconfig.highpass = CONFIG_PNUT_AUDIO_HIGHPASS;
      aconfig.services = MEDIA_SERVICES;
      if (CONFIG_PNUT_AUDIO_DEVICE[0] != '\0')
        {
          aconfig.device = CONFIG_PNUT_AUDIO_DEVICE;
        }

      if (CONFIG_PNUT_AUDIO_SEL[0] != '\0' &&
          CONFIG_PNUT_AUDIO_AMP[0] != '\0')
        {
          aconfig.sel = CONFIG_PNUT_AUDIO_SEL;
          aconfig.amp = CONFIG_PNUT_AUDIO_AMP;
        }

      audio_init(&m->audio, &aconfig);
      ret = pnut_module_add(loop, &m->audio.module);
    }
#endif

  if (ret >= 0)
    {
      ret = pnut_loop_run(loop);
    }

  pnut_loop_destroy(loop);
  free(m);
  return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
