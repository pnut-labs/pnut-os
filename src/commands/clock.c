/****************************************************************************
 * pnut-os/src/commands/clock.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* clock: the wall clock from the shell (RFC 0028), for developers.  A
 * command typed in the developer's shell may do what the system UI may.
 *
 *   clock                        the time, and where it came from
 *   clock <seconds since 1970>   set it, as the owner would: the next
 *                                reading of a network's, of NTP or of the
 *                                satellites takes its place
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/msg.h>
#include <pnut/timer.h>

#include "pnut/time.pnut.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Time's service, and how long the command waits for it, all its answers
 * together, in ms
 */

#define CLOCK_SERVICE  "time"
#define CLOCK_WAIT_MS  5000

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct clock_cmd_s
{
  struct pnut_module_s module;    /* First: the module is the command */
  struct pnut_time_client_s client;
  bool open;                      /* The client is */
  bool asked;                     /* The first question went out */
  FAR struct pnut_timer_s *timer; /* Until the command gives up */
  int64_t utc;                    /* The time to set; 0: none */
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static FAR const char *const g_clock_status[] =
{
  "done", "busy, try again",
  "denied: only a command typed in one of the developer's shells "
  "(PNUT_SETTINGS_SHELLS) may set the time",
  "not found",
  "a time from 1 January 2020 to 1 January 2100, in seconds since 1970",
  "Time cannot answer now, try again", "no answer in time",
  "the clock could not be set"
};

/* pnut.TimeInfo's sources */

static FAR const char *const g_clock_sources[] =
{
  [PNUT_TIME_INFO_SOURCE_NONE]    = "not set",
  [PNUT_TIME_INFO_SOURCE_SAVED]   = "kept from before the power went",
  [PNUT_TIME_INFO_SOURCE_OWNER]   = "set by the owner",
  [PNUT_TIME_INFO_SOURCE_NETWORK] = "from the mobile network",
  [PNUT_TIME_INFO_SOURCE_NTP]     = "from NTP",
  [PNUT_TIME_INFO_SOURCE_GNSS]    = "from the satellites"
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A table's word, "?" for a number newer than the table */

#define CLOCK_WORD(table, i) \
  ((unsigned int)(i) < sizeof(table) / sizeof(table[0]) ? table[i] : "?")

/****************************************************************************
 * Name: clock_usage
 ****************************************************************************/

static void clock_usage(void)
{
  fprintf(stderr,
          "usage: clock                        the time\n"
          "       clock <seconds since 1970>   set it\n");
}

/****************************************************************************
 * Name: clock_end
 ****************************************************************************/

static void clock_end(FAR struct clock_cmd_s *cmd, int status)
{
  pnut_loop_stop(cmd->module.loop, status);
}

/****************************************************************************
 * Name: clock_failed
 ****************************************************************************/

static void clock_failed(FAR struct clock_cmd_s *cmd, int status)
{
  fprintf(stderr, "clock: %s\n", CLOCK_WORD(g_clock_status, status));
  clock_end(cmd, -EIO);
}

/****************************************************************************
 * Name: clock_got
 ****************************************************************************/

static void clock_got(FAR struct pnut_time_client_s *client, int status,
                      FAR const pnut_time_info_t *out,
                      FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct clock_cmd_s *cmd = arg;
  struct tm tm;
  time_t now;
  char text[32];

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      clock_failed(cmd, status);
      return;
    }

  now = (time_t)out->utc;
  if (gmtime_r(&now, &tm) == NULL ||
      strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &tm) == 0)
    {
      strlcpy(text, "?", sizeof(text));
    }

  printf("%s UTC (%" PRId64 "), %s\n", text, out->utc,
         CLOCK_WORD(g_clock_sources, out->source));
  clock_end(cmd, OK);
}

/****************************************************************************
 * Name: clock_get
 ****************************************************************************/

static int clock_get(FAR struct clock_cmd_s *cmd)
{
  static const pnut_time_get_request_t get;

  return pnut_time_get(&cmd->client, &get, 0, clock_got, cmd);
}

/****************************************************************************
 * Name: clock_asked
 *
 * Description:
 *   A question that could not go out ends the command.
 *
 ****************************************************************************/

static void clock_asked(FAR struct clock_cmd_s *cmd, int ret)
{
  if (ret < 0)
    {
      fprintf(stderr, "clock: cannot ask Time: %d\n", ret);
      clock_end(cmd, ret);
    }
}

/****************************************************************************
 * Name: clock_was_set
 *
 * Description:
 *   Set: the time as Time has it now, for whoever typed it.
 *
 ****************************************************************************/

static void clock_was_set(FAR struct pnut_time_client_s *client, int status,
                          FAR const pnut_time_reply_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct clock_cmd_s *cmd = arg;

  if (status != PNUT_STATUS_OK)
    {
      clock_failed(cmd, status);
      return;
    }

  clock_asked(cmd, clock_get(cmd));
}

/****************************************************************************
 * Name: clock_state
 *
 * Description:
 *   Connected: ask, once.  A connection lost in a call ends the call, as
 *   unavailable.
 *
 ****************************************************************************/

static void clock_state(FAR struct pnut_time_client_s *client,
                        bool connected, FAR void *arg)
{
  FAR struct clock_cmd_s *cmd = arg;
  pnut_time_set_request_t set;

  if (!connected || cmd->asked)
    {
      return;
    }

  cmd->asked = true;
  if (cmd->utc == 0)
    {
      clock_asked(cmd, clock_get(cmd));
      return;
    }

  memset(&set, 0, sizeof(set));
  set.utc = cmd->utc;
  clock_asked(cmd, pnut_time_set(client, &set, 0, clock_was_set, cmd));
}

/****************************************************************************
 * Name: clock_timeout
 ****************************************************************************/

static void clock_timeout(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct clock_cmd_s *cmd = arg;

  cmd->timer = NULL;
  fprintf(stderr, "clock: Time does not answer (is the system program "
          "running?)\n");
  clock_end(cmd, -ETIMEDOUT);
}

/****************************************************************************
 * Name: clock_start
 ****************************************************************************/

static int clock_start(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct clock_cmd_s *cmd = (FAR struct clock_cmd_s *)module;
  int ret;

  ret = pnut_timer_start(loop, CLOCK_WAIT_MS, 0, clock_timeout, cmd,
                         &cmd->timer);
  if (ret < 0)
    {
      fprintf(stderr, "clock: no timer: %d\n", ret);
      return ret;
    }

  ret = pnut_time_connect(loop, CLOCK_SERVICE, clock_state, cmd,
                          &cmd->client);
  if (ret < 0)
    {
      fprintf(stderr, "clock: cannot reach Time: %d\n", ret);
      pnut_timer_cancel(loop, cmd->timer);
      cmd->timer = NULL;
      return ret;
    }

  cmd->open = true;
  return OK;
}

/****************************************************************************
 * Name: clock_stop
 ****************************************************************************/

static void clock_stop(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct clock_cmd_s *cmd = (FAR struct clock_cmd_s *)module;

  if (cmd->open)
    {
      pnut_time_disconnect(&cmd->client);
      cmd->open = false;
    }

  if (cmd->timer != NULL)
    {
      pnut_timer_cancel(loop, cmd->timer);
      cmd->timer = NULL;
    }
}

/****************************************************************************
 * Name: clock_args
 ****************************************************************************/

static int clock_args(FAR struct clock_cmd_s *cmd, int argc,
                      FAR char *argv[])
{
  FAR char *end;

  if (argc == 1)
    {
      return OK;
    }

  errno    = 0;
  cmd->utc = strtoll(argv[1], &end, 10);
  return argc == 2 && *end == '\0' && errno == 0 && cmd->utc > 0 ?
         OK : -EINVAL;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct pnut_loop_config_s config;
  FAR struct clock_cmd_s *cmd;
  FAR struct pnut_loop_s *loop;
  int ret;

  cmd = calloc(1, sizeof(*cmd));
  if (cmd == NULL)
    {
      fprintf(stderr, "clock: no memory\n");
      return EXIT_FAILURE;
    }

  if (clock_args(cmd, argc, argv) < 0)
    {
      clock_usage();
      free(cmd);
      return EXIT_FAILURE;
    }

  cmd->module.name  = "clock";
  cmd->module.start = clock_start;
  cmd->module.stop  = clock_stop;

  /* One connection, its timer and the command's, no workers, and nothing
   * for NxInit
   */

  pnut_loop_defaults(&config);
  config.name    = "clock";
  config.fds     = 2;
  config.timers  = 4;
  config.jobs    = 0;
  config.workers = 0;
  config.initctl = NULL;

  /* A command's handlers print to the console, which takes its time; its
   * loop serves no one else, so no budget is kept (RFC 0007's is for
   * services)
   */

  config.budget  = 0;

  ret = pnut_loop_create(&config, &loop);
  if (ret < 0)
    {
      fprintf(stderr, "clock: no loop: %d\n", ret);
      free(cmd);
      return EXIT_FAILURE;
    }

  ret = pnut_module_add(loop, &cmd->module);
  if (ret >= 0)
    {
      ret = pnut_loop_run(loop);
    }

  pnut_loop_destroy(loop);
  free(cmd);
  return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
