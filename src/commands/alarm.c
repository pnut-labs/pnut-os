/****************************************************************************
 * pnut-os/src/commands/alarm.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* alarm: Time's alarms from the shell, for developers.  A command typed
 * in the developer's shell may do what the system UI may: any app's.
 *
 *   alarm [list [<app>]]               every alarm, or an app's
 *   alarm add <app> <id> <when> [<option>...]
 *   alarm remove <app> <id>|all
 *   alarm stop [<app> [<id>]]          end a ring or a snooze; all
 *   alarm snooze <app> <id> [<min>]
 *   alarm test [<s>] [notify]          Clock's alarm 9999 in s (10)
 *
 * When: HH:MM, a wall time in the phone's zone; +<s>, a timer; @<utc>,
 * an instant.  Options: days=mon,tue,...|weekdays|daily, date=YYYY-MM-DD,
 * notify, snooze=<min>, label=<text>, channel=<name>, off.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/msg.h>
#include <pnut/timer.h>

#include "pnut/alarms.pnut.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define ALARM_SERVICE   "alarms"
#define ALARM_WAIT_MS   3000
#define ALARM_CLOCK     "org.pnut.clock"
#define ALARM_TEST_ID   9999

/****************************************************************************
 * Private Types
 ****************************************************************************/

enum alarm_op_e
{
  ALARM_LIST = 0,
  ALARM_ADD,
  ALARM_REMOVE,
  ALARM_STOP,
  ALARM_SNOOZE
};

struct alarm_cmd_s
{
  struct pnut_module_s module;    /* First: the module is the command */
  struct pnut_alarms_client_s client;
  bool open;
  FAR struct pnut_timer_s *timer;
  uint8_t op;                     /* enum alarm_op_e */
  int listed;
  pnut_alarm_t alarm;
  pnut_alarms_id_request_t id;
  pnut_alarms_list_request_t list;
  pnut_alarms_snooze_request_t snooze;
  FAR const char *done;           /* Said once it is done, or NULL */
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static FAR const char * const g_alarm_days[] =
{
  "mon", "tue", "wed", "thu", "fri", "sat", "sun"
};

static FAR const char * const g_alarm_failures[] =
{
  "", "no such alarm", "full: 32 for an app, or every app's",
  "more than 15 minutes ago", "neither rings nor is snoozed",
  "no snooze: off, or used 3 times"
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void alarm_usage(void)
{
  fprintf(stderr,
          "Usage: alarm [list [<app>]]\n"
          "       alarm add <app> <id> <HH:MM>|+<s>|@<utc> [<option>...]\n"
          "       alarm remove <app> <id>|all\n"
          "       alarm stop [<app> [<id>]]\n"
          "       alarm snooze <app> <id> [<min>]\n"
          "       alarm test [<s>] [notify]\n"
          "  options: days=mon,tue,...|weekdays|daily date=YYYY-MM-DD "
          "notify\n"
          "           snooze=<min> label=<text> channel=<name> off\n");
}

static void alarm_end(FAR struct alarm_cmd_s *cmd, int ret)
{
  if (cmd->timer != NULL)
    {
      pnut_timer_cancel(cmd->module.loop, cmd->timer);
      cmd->timer = NULL;
    }

  pnut_loop_stop(cmd->module.loop, ret);
}

/* A time as YYYY-MM-DD HH:MM:SSZ */

static void alarm_utc(int64_t utc, FAR char *buf, size_t size)
{
  time_t t = (time_t)utc;
  struct tm tm;

  gmtime_r(&t, &tm);
  strftime(buf, size, "%Y-%m-%d %H:%M:%SZ", &tm);
}

static void alarm_print(FAR const pnut_alarm_t *a)
{
  char when[24];
  char next[24];
  int i;

  printf("%s %" PRIu32 " %s %s ", a->app, a->id, a->on ? "on" : "off",
         a->kind == PNUT_ALARM_KIND_NOTIFY ? "notify" : "ring");

  if (a->at != 0)
    {
      alarm_utc(a->at, when, sizeof(when));
      printf("at %s%s", when, a->countdown ? " (timer)" : "");
    }
  else
    {
      printf("%02u:%02u", (unsigned int)(a->minute / 60),
             (unsigned int)(a->minute % 60));
      if (a->date != 0)
        {
          printf(" on %04u-%02u-%02u", (unsigned int)(a->date / 10000),
                 (unsigned int)(a->date / 100 % 100),
                 (unsigned int)(a->date % 100));
        }

      for (i = 0; i < 7; i++)
        {
          if (a->days & (1u << i))
            {
              printf("%s%s", (a->days & ((1u << i) - 1)) ? "," : " ",
                     g_alarm_days[i]);
            }
        }
    }

  if (a->snooze != 0)
    {
      printf(" snooze %" PRIu32, a->snooze);
    }

  if (a->next != 0)
    {
      alarm_utc(a->next, next, sizeof(next));
      printf(" next %s", next);
    }

  if (a->ringing)
    {
      printf(" RINGING");
    }

  if (a->until != 0)
    {
      alarm_utc(a->until, next, sizeof(next));
      printf(" snoozed until %s", next);
    }

  if (a->missed)
    {
      alarm_utc(a->due, next, sizeof(next));
      printf(" missed %s", next);
    }

  printf(" \"%s\"\n", a->label);
}

static void alarm_failed(FAR struct alarm_cmd_s *cmd, int status,
                         FAR const pnut_error_t *err)
{
  if (err != NULL && err->code != 0 &&
      err->code < sizeof(g_alarm_failures) / sizeof(g_alarm_failures[0]))
    {
      fprintf(stderr, "alarm: %s\n", g_alarm_failures[err->code]);
    }
  else
    {
      fprintf(stderr, "alarm: %s\n",
              status == PNUT_STATUS_TIMEOUT ? "Time did not answer" :
              status == PNUT_STATUS_INVALID ? "not understood" :
              status == PNUT_STATUS_DENIED ? "not allowed" :
              "Time cannot answer now");
    }

  alarm_end(cmd, -EIO);
}

static void alarm_replied(FAR struct pnut_alarms_client_s *client,
                          int status, FAR const pnut_alarms_reply_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct alarm_cmd_s *cmd = arg;

  if (status != PNUT_STATUS_OK)
    {
      alarm_failed(cmd, status, err);
      return;
    }

  if (cmd->done != NULL)
    {
      printf("%s\n", cmd->done);
    }

  alarm_end(cmd, OK);
}

static void alarm_listed(FAR struct pnut_alarms_client_s *client,
                         int status, FAR const pnut_alarms_page_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct alarm_cmd_s *cmd = arg;
  pb_size_t i;
  int ret;

  if (status != PNUT_STATUS_OK)
    {
      alarm_failed(cmd, status, err);
      return;
    }

  for (i = 0; i < out->alarms_count; i++)
    {
      alarm_print(&out->alarms[i]);
      cmd->listed++;
    }

  if (!out->more || out->alarms_count == 0)
    {
      if (cmd->listed == 0)
        {
          printf("No alarms\n");
        }

      alarm_end(cmd, OK);
      return;
    }

  /* The next page, after the last */

  strlcpy(cmd->list.after_app, out->alarms[out->alarms_count - 1].app,
          sizeof(cmd->list.after_app));
  cmd->list.after_id = out->alarms[out->alarms_count - 1].id;
  ret = pnut_alarms_list(client, &cmd->list, 0, alarm_listed, cmd);
  if (ret < 0)
    {
      fprintf(stderr, "alarm: cannot ask Time: %d\n", ret);
      alarm_end(cmd, ret);
    }
}

/* Connected: the request */

static void alarm_state(FAR struct pnut_alarms_client_s *client,
                        bool connected, FAR void *arg)
{
  FAR struct alarm_cmd_s *cmd = arg;
  int ret = OK;

  if (!connected)
    {
      return;
    }

  switch (cmd->op)
    {
      case ALARM_LIST:
        ret = pnut_alarms_list(client, &cmd->list, 0, alarm_listed, cmd);
        break;

      case ALARM_ADD:
        ret = pnut_alarms_set(client, &cmd->alarm, 0, alarm_replied, cmd);
        break;

      case ALARM_REMOVE:
        ret = pnut_alarms_cancel(client, &cmd->id, 0, alarm_replied, cmd);
        break;

      case ALARM_STOP:
        ret = pnut_alarms_stop(client, &cmd->id, 0, alarm_replied, cmd);
        break;

      case ALARM_SNOOZE:
        ret = pnut_alarms_snooze(client, &cmd->snooze, 0, alarm_replied,
                                 cmd);
        break;

      default:
        break;
    }

  if (ret < 0)
    {
      fprintf(stderr, "alarm: cannot ask Time: %d\n", ret);
      alarm_end(cmd, ret);
    }
}

static void alarm_timeout(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct alarm_cmd_s *cmd = arg;

  cmd->timer = NULL;
  fprintf(stderr, "alarm: Time does not answer (is the system program "
          "running?)\n");
  alarm_end(cmd, -ETIMEDOUT);
}

static int alarm_start(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct alarm_cmd_s *cmd = (FAR struct alarm_cmd_s *)module;
  int ret;

  ret = pnut_timer_start(loop, ALARM_WAIT_MS, 0, alarm_timeout, cmd,
                         &cmd->timer);
  if (ret < 0)
    {
      fprintf(stderr, "alarm: no timer: %d\n", ret);
      return ret;
    }

  ret = pnut_alarms_connect(loop, ALARM_SERVICE, alarm_state, cmd,
                            &cmd->client);
  cmd->open = ret >= 0;
  if (ret < 0)
    {
      fprintf(stderr, "alarm: cannot reach Time: %d\n", ret);
      pnut_timer_cancel(loop, cmd->timer);
      cmd->timer = NULL;
      return ret;
    }

  return OK;
}

static void alarm_stop_module(FAR struct pnut_module_s *module,
                              FAR struct pnut_loop_s *loop)
{
  FAR struct alarm_cmd_s *cmd = (FAR struct alarm_cmd_s *)module;

  if (cmd->open)
    {
      pnut_alarms_disconnect(&cmd->client);
      cmd->open = false;
    }

  if (cmd->timer != NULL)
    {
      pnut_timer_cancel(loop, cmd->timer);
      cmd->timer = NULL;
    }
}

/* A number, whole and in range */

static int alarm_number(FAR const char *text, long min, long max,
                        FAR long *value)
{
  FAR char *end;

  *value = strtol(text, &end, 10);
  return end != text && *end == '\0' && *value >= min && *value <= max ?
         OK : -EINVAL;
}

/* days=: names separated by commas, weekdays or daily */

static int alarm_days(FAR const char *text, FAR uint32_t *days)
{
  char word[8];
  size_t len;
  int i;

  if (strcmp(text, "weekdays") == 0)
    {
      *days = 0x1f;
      return OK;
    }

  if (strcmp(text, "daily") == 0)
    {
      *days = 0x7f;
      return OK;
    }

  *days = 0;
  while (*text != '\0')
    {
      len = strcspn(text, ",");
      if (len == 0 || len >= sizeof(word))
        {
          return -EINVAL;
        }

      memcpy(word, text, len);
      word[len] = '\0';
      for (i = 0; i < 7 && strcmp(word, g_alarm_days[i]) != 0; i++)
        {
        }

      if (i == 7)
        {
          return -EINVAL;
        }

      *days |= 1u << i;
      text  += len + (text[len] == ',');
    }

  return *days != 0 ? OK : -EINVAL;
}

/* add's when and options into the alarm */

static int alarm_options(FAR pnut_alarm_t *a, int argc, FAR char *argv[])
{
  unsigned int y;
  unsigned int mo;
  unsigned int d;
  unsigned int h;
  unsigned int mi;
  char extra;
  long value;
  int i;

  a->on = true;
  if (argv[0][0] == '+')
    {
      if (alarm_number(argv[0] + 1, 1, 7 * 86400, &value) < 0)
        {
          return -EINVAL;
        }

      a->at        = (int64_t)time(NULL) + value;
      a->countdown = true;
    }
  else if (argv[0][0] == '@')
    {
      if (alarm_number(argv[0] + 1, 1, LONG_MAX, &value) < 0)
        {
          return -EINVAL;
        }

      a->at = value;
    }
  else
    {
      if (sscanf(argv[0], "%2u:%2u%c", &h, &mi, &extra) != 2 || h > 23 ||
          mi > 59)
        {
          return -EINVAL;
        }

      a->minute = h * 60 + mi;
    }

  for (i = 1; i < argc; i++)
    {
      if (strncmp(argv[i], "days=", 5) == 0)
        {
          if (alarm_days(argv[i] + 5, &a->days) < 0)
            {
              return -EINVAL;
            }
        }
      else if (strncmp(argv[i], "date=", 5) == 0)
        {
          if (sscanf(argv[i] + 5, "%4u-%2u-%2u%c", &y, &mo, &d,
                     &extra) != 3)
            {
              return -EINVAL;
            }

          a->date = y * 10000 + mo * 100 + d;
        }
      else if (strncmp(argv[i], "snooze=", 7) == 0)
        {
          if (alarm_number(argv[i] + 7, 0, 60, &value) < 0)
            {
              return -EINVAL;
            }

          a->snooze = (uint32_t)value;
        }
      else if (strncmp(argv[i], "label=", 6) == 0)
        {
          strlcpy(a->label, argv[i] + 6, sizeof(a->label));
        }
      else if (strncmp(argv[i], "channel=", 8) == 0)
        {
          strlcpy(a->channel, argv[i] + 8, sizeof(a->channel));
        }
      else if (strcmp(argv[i], "notify") == 0)
        {
          a->kind = PNUT_ALARM_KIND_NOTIFY;
        }
      else if (strcmp(argv[i], "off") == 0)
        {
          a->on = false;
        }
      else
        {
          return -EINVAL;
        }
    }

  return OK;
}

static int alarm_args(FAR struct alarm_cmd_s *cmd, int argc,
                      FAR char *argv[])
{
  long value;

  cmd->op = ALARM_LIST;
  if (argc == 1 || (strcmp(argv[1], "list") == 0 && argc <= 3))
    {
      if (argc == 3)
        {
          strlcpy(cmd->list.app, argv[2], sizeof(cmd->list.app));
        }

      return OK;
    }

  if (strcmp(argv[1], "add") == 0 && argc >= 5)
    {
      if (alarm_number(argv[3], 1, INT32_MAX, &value) < 0)
        {
          return -EINVAL;
        }

      cmd->op       = ALARM_ADD;
      cmd->alarm.id = (uint32_t)value;
      cmd->done     = "Set";
      strlcpy(cmd->alarm.app, argv[2], sizeof(cmd->alarm.app));
      return alarm_options(&cmd->alarm, argc - 4, argv + 4);
    }

  if (strcmp(argv[1], "remove") == 0 && argc == 4)
    {
      cmd->op   = ALARM_REMOVE;
      cmd->done = "Removed";
      strlcpy(cmd->id.app, argv[2], sizeof(cmd->id.app));
      if (strcmp(argv[3], "all") == 0)
        {
          return OK;
        }

      if (alarm_number(argv[3], 1, INT32_MAX, &value) < 0)
        {
          return -EINVAL;
        }

      cmd->id.id = (uint32_t)value;
      return OK;
    }

  if (strcmp(argv[1], "stop") == 0 && argc <= 4)
    {
      cmd->op   = ALARM_STOP;
      cmd->done = "Stopped";
      if (argc >= 3)
        {
          strlcpy(cmd->id.app, argv[2], sizeof(cmd->id.app));
        }

      if (argc == 4)
        {
          if (alarm_number(argv[3], 1, INT32_MAX, &value) < 0)
            {
              return -EINVAL;
            }

          cmd->id.id = (uint32_t)value;
        }

      return OK;
    }

  if (strcmp(argv[1], "snooze") == 0 && (argc == 4 || argc == 5))
    {
      if (alarm_number(argv[3], 1, INT32_MAX, &value) < 0)
        {
          return -EINVAL;
        }

      cmd->op        = ALARM_SNOOZE;
      cmd->done      = "Snoozed";
      cmd->snooze.id = (uint32_t)value;
      strlcpy(cmd->snooze.app, argv[2], sizeof(cmd->snooze.app));
      if (argc == 5)
        {
          if (alarm_number(argv[4], 1, 60, &value) < 0)
            {
              return -EINVAL;
            }

          cmd->snooze.minutes = (uint32_t)value;
        }

      return OK;
    }

  /* Clock's test alarm: in s seconds, replacing the last test's */

  if (strcmp(argv[1], "test") == 0 && argc <= 4)
    {
      value = 10;
      if ((argc >= 3 && strcmp(argv[2], "notify") != 0 &&
           alarm_number(argv[2], 1, 86400, &value) < 0) ||
          (argc == 4 && strcmp(argv[3], "notify") != 0))
        {
          return -EINVAL;
        }

      cmd->op              = ALARM_ADD;
      cmd->alarm.id        = ALARM_TEST_ID;
      cmd->alarm.on        = true;
      cmd->alarm.at        = (int64_t)time(NULL) + value;
      cmd->alarm.countdown = true;
      if (strcmp(argv[argc - 1], "notify") == 0)
        {
          cmd->alarm.kind = PNUT_ALARM_KIND_NOTIFY;
        }

      strlcpy(cmd->alarm.app, ALARM_CLOCK, sizeof(cmd->alarm.app));
      strlcpy(cmd->alarm.label, "Test", sizeof(cmd->alarm.label));
      cmd->done = cmd->alarm.kind == PNUT_ALARM_KIND_NOTIFY ?
                  "Set: Clock's alarm 9999, a notification" :
                  "Set: Clock's alarm 9999 rings; alarm stop stops it";
      return OK;
    }

  return -EINVAL;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct pnut_loop_config_s config;
  FAR struct alarm_cmd_s *cmd;
  FAR struct pnut_loop_s *loop;
  int ret;

  cmd = calloc(1, sizeof(*cmd));
  if (cmd == NULL)
    {
      fprintf(stderr, "alarm: no memory\n");
      return EXIT_FAILURE;
    }

  if (alarm_args(cmd, argc, argv) < 0)
    {
      alarm_usage();
      free(cmd);
      return EXIT_FAILURE;
    }

  cmd->module.name  = "alarm";
  cmd->module.start = alarm_start;
  cmd->module.stop  = alarm_stop_module;

  pnut_loop_defaults(&config);
  config.name    = "alarm";
  config.fds     = 3;
  config.timers  = 2;
  config.jobs    = 0;
  config.workers = 0;
  config.initctl = NULL;
  config.budget  = 0;           /* A command: no one else to serve */

  ret = pnut_loop_create(&config, &loop);
  if (ret < 0)
    {
      fprintf(stderr, "alarm: no loop: %d\n", ret);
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
