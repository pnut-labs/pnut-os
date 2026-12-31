/****************************************************************************
 * pnut-os/src/mesh/mesh_radio.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_MESH_MESH_RADIO_H
#define __PNUT_OS_MESH_MESH_RADIO_H

/* What the mesh layer knows of the LoRa radio (RFC 0034, RFC 0039): which
 * program the owner chose for it, the setting radio.lora.app, and what the
 * topic radio says: whether there is one, the region, airplane mode, and
 * which program has it open.
 *
 * Settings and the radios program may come later, go, and come again:
 * nothing waits for them, and what was known last stays.
 *
 * As the radios program starts, its topic may have the radio before Radio
 * has read its settings: without a region, as if the owner had confirmed
 * none.  Whoever believed that would have every text that waits for the mesh
 * fail.  So a region is taken for gone only where the setting radio.region
 * says so too, and until then it stays as it was, or not known.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/module.h>
#include <pnut/timer.h>

#include "pnut/radio.topics.h"
#include "pnut/settings.pnut.h"
#include "pnut/settings.topics.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A program's name, with its NUL, as the setting and the topic have it */

#define MESH_RADIO_NAME_MAX  64

/* The waits before Settings is asked again, in ms, doubling to the longest */

#define MESH_RADIO_RETRY     1000
#define MESH_RADIO_WAIT_MAX  60000

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct mesh_radio_config_s
{
  FAR const char *settings;       /* Settings' socket's name */

  /* Something to read below is another than it was: on the loop, never from
   * inside mesh_radio_start()
   */

  CODE void (*changed)(FAR void *arg);
  FAR void *arg;
  uint32_t retry;                 /* ms; 0 for MESH_RADIO_RETRY */
};

struct mesh_radio_s
{
  /* To read */

  bool chosen;                    /* The owner's choice is known: a program,
                                   * or "off" */
  char choice[MESH_RADIO_NAME_MAX];
  bool there;                     /* The device has a LoRa radio.  Not set:
                                   * it has none, or Radio has not said
                                   * yet, which nobody can tell apart */
  bool known;                     /* The next three are known */
  bool region;                    /* One is in use */
  bool airplane;

  /* Who has it open; "" for nobody, and for a shell's command */

  char holder[MESH_RADIO_NAME_MAX];

  /* Its own */

  FAR struct pnut_module_s *module;
  struct mesh_radio_config_s config;
  bool started;
  struct pnut_settings_client_s client;
  struct pnut_settings_change_reader_s changes;
  struct pnut_radio_info_reader_s topic;
  FAR struct pnut_timer_s *timer;
  uint32_t wait;                  /* The next wait, in ms */
  uint32_t version;               /* The last change's, 0 for none */
  uint8_t pending;                /* Settings to read, a bit for each */
  uint8_t current;                /* The one being read */
  bool reading;
  bool no_region;                 /* The setting says that none is confirmed */
  bool unsaid;                    /* ... and the topic has none */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_radio_start, mesh_radio_stop
 *
 * Description:
 *   Follow Settings and the topic radio.  It takes a connection to Settings,
 *   the topics settings and radio, and two of the loop's timers, the
 *   connection's among them, with room for a third for a moment.
 *
 *   Stop, from the module's stop handler: nothing is told any more.
 *   Harmless for a zeroed one.
 *
 * Input Parameters:
 *   radio  - It stays where it is until it is stopped.
 *   module - The module it belongs to, on a running loop; it logs as that.
 *   config - Copied.
 *
 * Returned Value:
 *   Zero (OK); a negated errno value, and nothing is open: nothing is ever
 *   known.
 *
 ****************************************************************************/

int mesh_radio_start(FAR struct mesh_radio_s *radio,
                     FAR struct pnut_module_s *module,
                     FAR const struct mesh_radio_config_s *config);
void mesh_radio_stop(FAR struct mesh_radio_s *radio);

#endif /* __PNUT_OS_MESH_MESH_RADIO_H */
