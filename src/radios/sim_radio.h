/****************************************************************************
 * pnut-os/src/radios/sim_radio.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_RADIOS_SIM_RADIO_H
#define __PNUT_OS_RADIOS_SIM_RADIO_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#include <pnut/module.h>

#include "packetradio.h"
#include "sim_air.h"

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A simulated LoRa radio: what its operations are given (struct
 * radio_config_s's arg)
 */

struct sim_radio_s
{
  FAR struct pnut_module_s *module;     /* Whose log it writes, or NULL */

  /* The air's clock in ms: NULL for the computer's, as the air's file has
   * it (a test's own)
   */

  CODE uint64_t (*now)(void);

  /* The loop receives while a worker sends or sets it up */

  pthread_mutex_t lock;

  int fd;                         /* The air's file, kept once opened */
  int timer;                      /* The descriptor given, while open */
  off_t pos;                      /* The file, read up to here */
  off_t joined;                   /* The end of the line it joined with */
  bool told;                      /* Its number, to the log */
  off_t odd;                      /* The end of a line not understood, 0
                                   * for none, for the log */
  bool gone;                      /* The file was emptied or removed */
  bool gone_told;                 /* That, to the log */
  int64_t ahead_ms;               /* The air's clock less the monotonic */
  uint32_t sent;
  struct sim_air_ear_s ear;
  struct sim_air_s air;
  char buf[4 * SIM_AIR_LINE];
};

/****************************************************************************
 * Public Data
 ****************************************************************************/

/* The simulated radio's operations (sim_radio.c): the path to open is the
 * air's file
 */

extern const struct radio_dev_ops_s g_radio_sim;

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: sim_radio_init, sim_radio_deinit
 *
 * Description:
 *   A simulated radio, on no air yet; and its end, closed before.  It
 *   joins the air of the file it is opened with, and keeps its number
 *   there until sim_radio_deinit().
 *
 ****************************************************************************/

void sim_radio_init(FAR struct sim_radio_s *sim,
                    FAR struct pnut_module_s *module,
                    CODE uint64_t (*now)(void));

void sim_radio_deinit(FAR struct sim_radio_s *sim);

#endif /* __PNUT_OS_RADIOS_SIM_RADIO_H */
