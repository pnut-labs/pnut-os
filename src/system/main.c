/****************************************************************************
 * pnut-os/src/system/main.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The system program (RFC 0007): the services every other program waits
 * on.  Board comes first, so that the others can ask it for the device's
 * description; then Service states, since the others ask it who calls;
 * then Settings, then Time, which keeps its settings there, then Time's
 * alarms, on Time's clock and zone, then Log, once the clock is near the
 * right time for its marks, then Power, which may stop the program to
 * power the device off: Settings, Time, the alarms and Log, stopping,
 * write what they have not written yet.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>
#include <sys/boardctl.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/statfs.h>

#include <nuttx/macro.h>
#include <nuttx/power/battery_ioctl.h>

#include <pnut/loop.h>
#include <pnut/module.h>

#include "alarms.h"
#include "alarms_post.h"
#include "board.h"
#include "firmware.h"
#include "logs.h"
#include "notifications.h"
#include "power.h"
#include "settings.h"
#include "states.h"
#include "wallclock.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

#ifdef CONFIG_PNUT_USR
/* /usr's image (tools/stage-usr.sh): ROMFS, in sectors of 64 bytes */

#  define USR_SECTOR  64
#  define USR_DEVICE  "/dev/ram" STRINGIFY(CONFIG_PNUT_USR_DEVNO)

extern const unsigned char g_pnut_usr_romfs[];
extern const unsigned int g_pnut_usr_romfs_len;

/* /usr mounted, the firmware's read-only files (RFC 0010), before any
 * other program starts: they wait for this one to be ready
 */

static void system_usr(void)
{
  struct boardioc_romdisk_s desc;
  struct statfs st;
  int ret;

  /* Mounted already: by this program, before a restart */

  if (statfs("/usr", &st) == 0 && st.f_type == ROMFS_MAGIC)
    {
      return;
    }

  memset(&desc, 0, sizeof(desc));
  desc.minor    = CONFIG_PNUT_USR_DEVNO;
  desc.nsectors = (g_pnut_usr_romfs_len + USR_SECTOR - 1) / USR_SECTOR;
  desc.sectsize = USR_SECTOR;
  desc.image    = g_pnut_usr_romfs;

  ret = boardctl(BOARDIOC_ROMDISK, (uintptr_t)&desc);
  if (ret >= 0)
    {
      ret = mount(USR_DEVICE, "/usr", "romfs", MS_RDONLY, NULL);
    }

  if (ret < 0)
    {
      syslog(LOG_ERR, "pnut_system: /usr not mounted: %d\n", -errno);
    }
}
#endif

/* Time tells its alarms of a step of the clock or a change of the zone,
 * and gives them the zone in use
 */

static void system_time_changed(FAR void *arg, int64_t step)
{
  alarms_changed(arg, step);
}

static FAR const struct pnut_tz_s *system_zone(FAR void *arg)
{
  FAR struct wallclock_s *wall = arg;

  return &wall->tz;
}

/* The wall clock, for Notifications: the time, and whether a source set
 * it (RFC 0028)
 */

static int64_t system_now(FAR void *arg)
{
  return (int64_t)time(NULL);
}

static bool system_clock_set(FAR void *arg)
{
  FAR struct wallclock_s *wall = arg;

  return wall->source != 0;
}

/* Settings asks Service states who calls (RFC 0006) */

static int system_who(FAR void *arg, pid_t pid,
                      FAR const char **programp)
{
  return states_who(arg, pid, programp);
}

static bool system_runs(FAR void *arg, FAR const char *program,
                        FAR const char *service)
{
  return states_runs(arg, program, service);
}

/* And which program started a caller that is none: a command typed in a
 * shell is the shell's (RFC 0012)
 */

#ifdef CONFIG_PNUT_SETTINGS_SHELLS
static int system_origin(FAR void *arg, pid_t pid,
                         FAR const char **programp)
{
  return states_origin(arg, pid, programp);
}
#endif

/* Power reads the battery through the gauge's and the charger's devices,
 * which it opens.  Without a charger, a gauge that sees the battery
 * charge, or full, tells of external power.
 */

static int system_measure(FAR void *arg, int gauge, int charger,
                          FAR int *mv, FAR bool *external, FAR int *level,
                          FAR bool *charging)
{
  int capacity;
  int state;
  int ret;

  if (ioctl(gauge, BATIOC_VOLTAGE, (unsigned long)mv) < 0)
    {
      return -errno;
    }

  /* The level and charging, for the battery topic: none if the gauge
   * cannot tell
   */

  *level    = ioctl(gauge, BATIOC_CAPACITY, (unsigned long)&capacity) < 0 ?
              -1 : capacity;
  ret       = ioctl(gauge, BATIOC_STATE, (unsigned long)&state) < 0 ?
              -errno : OK;
  *charging = ret >= 0 && state == BATTERY_CHARGING;

  if (charger >= 0)
    {
      if (ioctl(charger, BATIOC_ONLINE, (unsigned long)external) < 0)
        {
          return -errno;
        }
    }
  else
    {
      /* Without a charger the gauge's state tells of external power */

      if (ret < 0)
        {
          return ret;
        }

      *external = state == BATTERY_CHARGING || state == BATTERY_FULL;
    }

  return OK;
}

/* Power's hand-over of the sleep clock's rate to the kernel (RFC 0028) */

#ifdef CONFIG_BOARDCTL_SLEEP_RATE
static int system_sleep_rate(FAR void *arg, int32_t ppb)
{
  int ret;

  ret = boardctl(BOARDIOC_SLEEP_RATE, (uintptr_t)ppb);
  return ret < 0 ? -errno : ret;
}
#endif

/* Every program has stayed ready: the firmware on trial is confirmed
 * (RFC 0013), or tried again later
 */

static int system_ready(FAR void *arg)
{
  FAR struct states_s *states = arg;

  return firmware_confirm(&states->module);
}

/* Power stops the other programs before it powers the device off or
 * restarts it: through Service states, which asks NxInit, and tells it once
 * they have stopped
 */

#if defined(CONFIG_BOARDCTL_POWEROFF) || defined(CONFIG_BOARDCTL_RESET)
static void system_halted(FAR void *arg, int running)
{
  power_halted(arg, running);
}

static int system_halt(FAR void *arg, uint32_t wait,
                       FAR struct power_s *power)
{
  return states_halt(arg, "system", wait, system_halted, power);
}
#endif

/* Called once the program has stopped for Power: the settings are written
 * by now.  Returns only if the device could not be powered off, when the
 * program exits and NxInit starts it again.
 */

#ifdef CONFIG_BOARDCTL_POWEROFF
static void system_power_off(void)
{
  int ret;

  sync();

  ret = boardctl(BOARDIOC_POWEROFF, 0);
  syslog(LOG_ERR, "cannot power off: %d\n",
         ret < 0 ? -errno : ret);
}
#endif

/* The same, to restart the device (RFC 0037: a change of language) */

#ifdef CONFIG_BOARDCTL_RESET
static void system_restart(void)
{
  int ret;

  sync();

  ret = boardctl(BOARDIOC_RESET, 0);
  syslog(LOG_ERR, "cannot restart: %d\n",
         ret < 0 ? -errno : ret);
}
#endif

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct pnut_loop_config_s config;
  struct board_config_s bconfig;
  struct settings_config_s sconfig;
  struct states_config_s tconfig;
  struct power_config_s pconfig;
  struct wallclock_config_s wconfig;
  struct alarms_config_s aconfig;
  struct alarms_post_config_s oconfig;
  struct logs_config_s lconfig;
  struct notifications_config_s nconfig;
  FAR struct notifications_s *notifs;
  FAR struct settings_s *settings;
  FAR struct board_s *board;
  FAR struct states_s *states;
  FAR struct power_s *power;
  FAR struct wallclock_s *wall;
  FAR struct alarms_s *alarms;
  FAR struct alarms_post_s *post;
  FAR struct logs_s *logs;
  FAR struct pnut_loop_s *loop;
  bool alarms_ok;
  bool restart;
  bool off;
  int ret;

#ifdef CONFIG_PNUT_USR
  system_usr();
#endif

  settings = calloc(1, sizeof(*settings));
  board    = calloc(1, sizeof(*board));
  states   = calloc(1, sizeof(*states));
  power    = calloc(1, sizeof(*power));
  wall     = calloc(1, sizeof(*wall));
  alarms   = calloc(1, sizeof(*alarms));
  logs     = calloc(1, sizeof(*logs));
  notifs   = calloc(1, sizeof(*notifs));
  if (settings == NULL || board == NULL || states == NULL || power == NULL ||
      wall == NULL || alarms == NULL || logs == NULL || notifs == NULL)
    {
      fprintf(stderr, "pnut_system: no memory\n");
      free(settings);
      free(board);
      free(states);
      free(power);
      free(wall);
      free(alarms);
      free(logs);
      free(notifs);
      return EXIT_FAILURE;
    }

  pnut_loop_defaults(&config);
  config.name   = "system";
  config.levels = true;

  /* Its services' sockets and connections, the settings link, the topics
   * it reads, the RAM log, and Time's and Power's questions to Board as
   * they start: room besides for other programs' connections
   */

  config.fds    = 44;           /* 12 of them Notifications' */

  /* Time's alarms: their service, Haptics' client, their timer, and one
   * more as the timer is armed again in its own handler
   */

  config.fds    += 2;
  config.timers += 4;

  /* Their notifications' poster: its client of Notifications (its
   * accepted end one of Notifications' own), and its timer to try again
   */

  config.fds    += 1;
  config.timers += 2;

  /* The mesh's two programs and Motion: their connections to Settings and
   * to Service states
   */

  config.fds    += 8;

#ifdef CONFIG_PNUT_TIME_NTP
  /* Two workers: Time's NTP question may wait half a minute for a name
   * server, and Settings' and Log's writes should not wait behind it
   * (each runs one write at a time itself; Settings' loads at start, one
   * per owner, read files of their own)
   */

  config.workers = 2;
#endif

  ret = pnut_loop_create(&config, &loop);
  if (ret < 0)
    {
      fprintf(stderr, "pnut_system: no loop: %d\n", ret);
      free(settings);
      free(board);
      free(states);
      free(power);
      free(wall);
      free(alarms);
      free(logs);
      free(notifs);
      return EXIT_FAILURE;
    }

  bconfig.path = CONFIG_PNUT_BOARD_DESCRIPTION[0] != '\0' ?
                 CONFIG_PNUT_BOARD_DESCRIPTION : NULL;
  board_init(board, &bconfig);

  memset(&tconfig, 0, sizeof(tconfig));
  tconfig.initctl  = config.initctl;
  tconfig.programs = CONFIG_PNUT_PROGRAMS_PATH;
  tconfig.services = CONFIG_PNUT_STATES_SERVICES;
  tconfig.conns    = CONFIG_PNUT_STATES_CONNS;
#ifdef CONFIG_PNUT_SETTINGS_SHELLS
  tconfig.shells   = CONFIG_PNUT_SETTINGS_SHELLS;
#endif
  tconfig.ready      = system_ready;
  tconfig.ready_arg  = states;
  tconfig.ready_hold = CONFIG_PNUT_STATES_READY_HOLD;
  states_init(states, &tconfig);

  memset(&sconfig, 0, sizeof(sconfig));
  sconfig.dir             = CONFIG_PNUT_SETTINGS_DIR;
  sconfig.defaults        = CONFIG_PNUT_SETTINGS_DEFAULTS[0] != '\0' ?
                            CONFIG_PNUT_SETTINGS_DEFAULTS : NULL;
  sconfig.limits.owners    = CONFIG_PNUT_SETTINGS_OWNERS;
  sconfig.limits.per_owner = CONFIG_PNUT_SETTINGS_PER_OWNER;
#ifdef CONFIG_PNUT_SETTINGS_SECRETS
  sconfig.limits.secrets  = CONFIG_PNUT_SETTINGS_SECRETS;
#endif
  sconfig.delay           = CONFIG_PNUT_SETTINGS_DELAY;
  sconfig.conns           = CONFIG_PNUT_SETTINGS_CONNS;
  sconfig.percaller       = CONFIG_PNUT_SETTINGS_PERCALLER;
  sconfig.who             = system_who;
  sconfig.runs            = system_runs;
  sconfig.identity        = states;
#ifdef CONFIG_PNUT_SETTINGS_SHELLS
  sconfig.origin          = system_origin;
  sconfig.shells          = CONFIG_PNUT_SETTINGS_SHELLS;
#endif
  settings_init(settings, &sconfig);

  memset(&wconfig, 0, sizeof(wconfig));
  wconfig.state     = CONFIG_PNUT_TIME_STATE[0] != '\0' ?
                      CONFIG_PNUT_TIME_STATE : NULL;
  wconfig.tolerance = CONFIG_PNUT_TIME_TOLERANCE;
  wconfig.board     = BOARD_SERVICE;
  wconfig.who       = system_who;
  wconfig.identity  = states;
#ifdef CONFIG_PNUT_SETTINGS_SHELLS
  wconfig.origin    = system_origin;
  wconfig.shells    = CONFIG_PNUT_SETTINGS_SHELLS;
#endif
  wconfig.changed   = system_time_changed;
  wconfig.changed_arg = alarms;
  wallclock_init(wall, &wconfig);

  /* Without room for the alarms, the program goes on without them */

  memset(&aconfig, 0, sizeof(aconfig));
  aconfig.path     = CONFIG_PNUT_TIME_ALARMS[0] != '\0' ?
                     CONFIG_PNUT_TIME_ALARMS : NULL;
  aconfig.max      = CONFIG_PNUT_TIME_ALARMS_MAX;
#ifdef CONFIG_PNUT_MEDIA
  aconfig.haptics  = "haptics";
#endif
  aconfig.who      = system_who;
  aconfig.identity = states;
#ifdef CONFIG_PNUT_SETTINGS_SHELLS
  aconfig.origin   = system_origin;
  aconfig.shells   = CONFIG_PNUT_SETTINGS_SHELLS;
#endif
  aconfig.zone     = system_zone;
  aconfig.clock    = wall;

  /* Their notifications (Clock 5; a notify alarm's, Calendar's and
   * Reminders'): the poster, told of each event; without room for it, the
   * alarms go on without
   */

  post = calloc(1, sizeof(*post));
  if (post != NULL)
    {
      memset(&oconfig, 0, sizeof(oconfig));
      oconfig.notifications = "notifications";
      oconfig.zone          = system_zone;
      oconfig.clock         = wall;
      alarms_post_init(post, &oconfig);
      aconfig.event         = alarms_post_event;
      aconfig.event_arg     = post;
    }

  ret = alarms_init(alarms, &aconfig);
  if (ret < 0)
    {
      fprintf(stderr, "pnut_system: no room for the alarms: %d\n", ret);
    }

  alarms_ok = ret >= 0;

  memset(&lconfig, 0, sizeof(lconfig));
  lconfig.source     = CONFIG_PNUT_LOG_SOURCE[0] != '\0' ?
                       CONFIG_PNUT_LOG_SOURCE : NULL;
  lconfig.dir        = CONFIG_PNUT_LOG_DIR;
  lconfig.file_size  = CONFIG_PNUT_LOG_FILE_SIZE;
  lconfig.files      = CONFIG_PNUT_LOG_FILES;
  lconfig.crashes    = CONFIG_PNUT_LOG_CRASHES;
  lconfig.crash_size = CONFIG_PNUT_LOG_CRASH_SIZE;
  lconfig.copy_size  = CONFIG_PNUT_LOG_COPY_SIZE;
  lconfig.copy_files = CONFIG_PNUT_LOG_COPY_FILES;
  lconfig.copy_fs    = MSDOS_SUPER_MAGIC;   /* Storage mounts FAT alone */
  lconfig.delay      = CONFIG_PNUT_LOG_DELAY;
  lconfig.batch      = CONFIG_PNUT_LOG_BATCH;
  lconfig.service    = LOGS_SERVICE;
  lconfig.who        = system_who;
  lconfig.identity   = states;
#ifdef CONFIG_PNUT_SETTINGS_SHELLS
  lconfig.origin     = system_origin;
  lconfig.shells     = CONFIG_PNUT_SETTINGS_SHELLS;
#endif
  logs_init(logs, &lconfig);

  /* Without a way to power off, the guard never acts: it would only stop
   * the program again and again.  The voltage it powers off at, and the
   * battery's gauge and charger, are Board's description's.
   */

  memset(&pconfig, 0, sizeof(pconfig));
#ifdef CONFIG_BOARDCTL_POWEROFF
  pconfig.interval  = CONFIG_PNUT_POWER_INTERVAL;
  pconfig.reads     = CONFIG_PNUT_POWER_READS;
  pconfig.board     = BOARD_SERVICE;
#endif
#if defined(CONFIG_BOARDCTL_POWEROFF) || defined(CONFIG_BOARDCTL_RESET)
  pconfig.halt      = system_halt;
  pconfig.halt_arg  = states;
  pconfig.halt_wait = CONFIG_PNUT_POWER_HALT_WAIT;
#endif
#ifdef CONFIG_BOARDCTL_RESET
  pconfig.restart   = true;
  pconfig.who       = system_who;
  pconfig.identity  = states;
#endif
  pconfig.measure  = system_measure;
#ifdef CONFIG_BOARDCTL_SLEEP_RATE
  pconfig.sleep_rate = system_sleep_rate;
#endif
  power_init(power, &pconfig);

  memset(&nconfig, 0, sizeof(nconfig));
  nconfig.dir       = CONFIG_PNUT_NOTIFICATIONS_DIR;
  nconfig.apps      = "/etc/apps";
  nconfig.who       = system_who;
  nconfig.identity  = states;
#ifdef CONFIG_PNUT_SETTINGS_SHELLS
  nconfig.origin    = system_origin;
  nconfig.shells    = CONFIG_PNUT_SETTINGS_SHELLS;
#endif
  nconfig.now       = system_now;
  nconfig.clock_set = system_clock_set;
  nconfig.clock     = wall;
  notifications_init(notifs, &nconfig);

  /* Board first: the others read the description (RFC 0024) */

  ret = pnut_module_add(loop, &board->module);
  if (ret >= 0)
    {
      ret = pnut_module_add(loop, &states->module);
    }

  if (ret >= 0)
    {
      ret = pnut_module_add(loop, &settings->module);
    }

  if (ret >= 0)
    {
      ret = pnut_module_add(loop, &wall->module);
    }

  if (ret >= 0 && alarms_ok)
    {
      ret = pnut_module_add(loop, &alarms->module);
    }

  if (ret >= 0 && alarms_ok && post != NULL)
    {
      ret = pnut_module_add(loop, &post->module);
    }

  if (ret >= 0)
    {
      ret = pnut_module_add(loop, &logs->module);
    }

  if (ret >= 0)
    {
      ret = pnut_module_add(loop, &power->module);
    }

  if (ret >= 0)
    {
      ret = pnut_module_add(loop, &notifs->module);
    }

  if (ret >= 0)
    {
      ret = pnut_loop_run(loop);
    }

  /* A write may run on a worker until the loop is destroyed */

  pnut_loop_destroy(loop);
  off     = power_wants_off(power);
  restart = power_wants_restart(power);
  settings_deinit(settings);
  states_deinit(states);
  logs_deinit(logs);
  alarms_deinit(alarms);
  free(settings);
  free(board);
  free(states);
  free(power);
  free(wall);
  free(alarms);
  free(post);
  free(logs);
  free(notifs);

#ifdef CONFIG_BOARDCTL_POWEROFF
  if (off)
    {
      system_power_off();
      return EXIT_FAILURE;
    }
#else
  (void)off;
#endif

#ifdef CONFIG_BOARDCTL_RESET
  if (restart)
    {
      system_restart();
      return EXIT_FAILURE;
    }
#else
  (void)restart;
#endif

  return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
