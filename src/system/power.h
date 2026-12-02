/****************************************************************************
 * pnut-os/src/system/power.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_SYSTEM_POWER_H
#define __PNUT_OS_SYSTEM_POWER_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#include <pnut/compiler.h>
#include <pnut/module.h>
#include <pnut/timer.h>

#include "pnut/board.pnut.h"
#include "pnut/power.pnut.h"
#include "pnut/power.topics.h"
#include "pnut/time.topics.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define POWER_SERVICE  "power"

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* Power (RFC 0007), so far its guard of the battery, the sleep clock's
 * rate and the device's restart: a module of the system program that
 * reads the battery's voltage every interval and, on battery power, once
 * reads in a row have been at or under the cutoff, stops the program to
 * power the device off; and stops it to restart the device when the
 * system UI asks.  The settings are written as the program stops; the
 * program's main powers off, or restarts, after.  It hands the kernel the
 * sleep clock's rate that Time announces (RFC 0028).  It opens the
 * battery's gauge and its charger itself, and holds them while it reads.
 */

struct power_s;

struct power_config_s
{
  uint32_t interval;              /* Between readings, in milliseconds */
  int cutoff;                     /* In mV; zero never powers off */
  uint8_t reads;                  /* In a row, at or under the cutoff */

  /* The battery's gauge and its charger, by their device files; NULL for
   * none.  Without a gauge, nothing is read; without a charger, measure
   * is given none.
   */

  FAR const char *gauge;
  FAR const char *charger;

  /* Board's service: the cutoff, the gauge and the charger are then the
   * device's description's (RFC 0024): the battery's power-off voltage and
   * device file, and the charger's file; none where it gives none.  NULL:
   * as given.
   */

  FAR const char *board;

  /* Read the battery's voltage, in mV, whether the device runs on
   * external power, the gauge's level in percent (-1 when it gives none)
   * and whether it charges, from the gauge and the charger opened (-1 for
   * no charger).  A negated errno value; -ENODEV when the device has no
   * battery to read, which ends the readings.
   */

  CODE int (*measure)(FAR void *arg, int gauge, int charger, FAR int *mv,
                      FAR bool *external, FAR int *level,
                      FAR bool *charging);
  FAR void *arg;

  /* Hand the kernel the sleep clock's rate, parts per billion of the time
   * slept that it gains: a negated errno value on failure.  NULL where
   * the kernel takes none.
   */

  CODE int (*sleep_rate)(FAR void *arg, int32_t ppb);

  /* Stop the device's other programs before it powers off, so that each
   * finishes what has to end in order (RFC 0030: the modem powered down);
   * power_halted() is called once they have, or after halt_wait ms, later
   * on the loop, never from within halt.  A negated errno value when they
   * cannot be asked: the device powers off at once.  NULL: none to stop.
   */

  CODE int (*halt)(FAR void *arg, uint32_t wait, FAR struct power_s *power);
  FAR void *halt_arg;
  uint32_t halt_wait;

  /* The device can restart: Power serves Restart (RFC 0037), to the
   * system UI alone, as who names the asking process's program (-EAGAIN:
   * not known yet).  The others are stopped as for a power-off (halt);
   * the program's main restarts the device after.
   */

  bool restart;
  CODE int (*who)(FAR void *identity, pid_t pid,
                  FAR const char **programp);
  FAR void *identity;
};

struct power_s
{
  struct pnut_module_s module;    /* First: the module is the power */
  struct power_config_s config;

  struct pnut_board_client_s board;
  bool board_open;                /* Asking Board for the description */
  FAR struct pnut_timer_s *timer; /* The readings, periodic */
  int gauge;                      /* The gauge's file, or -1 */
  int charger;                    /* The charger's file, or -1 */
  struct pnut_sleep_rate_reader_s rates;
  bool rates_open;

  /* The battery topic (NULL if it could not be had), and what it was last
   * told
   */

  FAR struct pnut_publisher_s *battery;
  pnut_battery_info_t shown;
  bool published;

  struct pnut_power_server_s server;
  bool serving;

  uint8_t low;                    /* Readings in a row under the cutoff */
  bool failing;                   /* The last reading failed, logged */
  bool off;                       /* The program stopped to end the run */
  bool restart;                   /* To restart, not to power off */
  bool halting;                   /* The other programs stopping first */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: power_init
 *
 * Description:
 *   Set up the module, to be added to the program's loop.
 *
 ****************************************************************************/

void power_init(FAR struct power_s *power,
                FAR const struct power_config_s *config);

/****************************************************************************
 * Name: power_wants_off
 *
 * Description:
 *   Whether the module stopped the program to power the device off.
 *
 ****************************************************************************/

bool power_wants_off(FAR const struct power_s *power);

/****************************************************************************
 * Name: power_wants_restart
 *
 * Description:
 *   Whether the module stopped the program to restart the device.
 *
 ****************************************************************************/

bool power_wants_restart(FAR const struct power_s *power);

/****************************************************************************
 * Name: power_halted
 *
 * Description:
 *   The other programs have stopped, or the wait for them is over, with
 *   running still running: the program stops, to power the device off or
 *   restart it.
 *
 ****************************************************************************/

void power_halted(FAR struct power_s *power, int running);

#endif /* __PNUT_OS_SYSTEM_POWER_H */
