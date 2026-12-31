/****************************************************************************
 * pnut-os/src/commands/notify.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* notify: notifications from the shell (RFC 0020), for developers and
 * tests; a command typed in the shell is as the system UI (RFC 0012).
 *
 *   notify                            the notifications posted
 *   notify history                    the dismissed ones
 *   notify post <app> <channel> <title> <text>
 *   notify dismiss <id>               one, to the history
 *   notify clear                      all but the ongoing ones
 *   notify asks                       the apps waiting for an answer
 *   notify answer <app> deny|ask      never allowed from here: a person
 *                                     does that, on the sheet (RFC 0027)
 *
 * Do not disturb is a setting: `settings set notifications dnd true`.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/msg.h>
#include <pnut/timer.h>

#include "pnut/notifications.pnut.h"
#include "outside.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NOTIFY_SERVICE  "notifications"
#define NOTIFY_WAIT_MS  3000

/****************************************************************************
 * Private Types
 ****************************************************************************/

enum notify_op_e
{
  NOTIFY_LIST = 0,
  NOTIFY_HISTORY,
  NOTIFY_POST,
  NOTIFY_DISMISS,
  NOTIFY_CLEAR,
  NOTIFY_ASKS,
  NOTIFY_ANSWER
};

struct notify_cmd_s
{
  struct pnut_module_s module;    /* First: the module is the command */
  struct pnut_notifications_client_s client;
  bool open;
  FAR struct pnut_timer_s *timer;
  uint8_t op;                     /* enum notify_op_e */
  uint32_t after;                 /* The next page's cursor */
  uint32_t id;
  int answer;
  FAR char **argv;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static FAR const char * const g_notify_levels[] =
{
  "silent", "quiet", "normal", "urgent"
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void notify_usage(void)
{
  fprintf(stderr,
          "Usage: notify [history|clear|asks]\n"
          "       notify post <app> <channel> <title> <text>\n"
          "       notify dismiss <id>\n"
          "       notify answer <app> deny|ask\n"
          "Only the owner allows an app, on the screen.\n");
}

static void notify_end(FAR struct notify_cmd_s *cmd, int ret)
{
  if (cmd->timer != NULL)
    {
      pnut_timer_cancel(cmd->module.loop, cmd->timer);
      cmd->timer = NULL;
    }

  pnut_loop_stop(cmd->module.loop, ret);
}

static void notify_failed(FAR struct notify_cmd_s *cmd, int status,
                          FAR const pnut_error_t *err)
{
  fprintf(stderr, "notify: %s\n",
          status == PNUT_STATUS_DENIED ?
          (err != NULL && err->code ==
           PNUT_NOTIFICATIONS_ERROR_CODE_NOT_ALLOWED ?
           "the owner does not allow it" : "not allowed") :
          status == PNUT_STATUS_NOTFOUND ? "no such app, channel or one" :
          status == PNUT_STATUS_TIMEOUT ? "Notifications did not answer" :
          "Notifications cannot answer now");
  notify_end(cmd, -EIO);
}

static void notify_ask(FAR struct notify_cmd_s *cmd);

/* A page of lines printed, and the next asked */

static void notify_page(FAR struct pnut_notifications_client_s *client,
                        int status, FAR const pnut_notifications_page_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct notify_cmd_s *cmd = arg;
  FAR const pnut_notification_line_t *l;
  pb_size_t i;

  if (status != PNUT_STATUS_OK)
    {
      notify_failed(cmd, status, err);
      return;
    }

  for (i = 0; i < out->lines_count; i++)
    {
      l = &out->lines[i];
      printf("%lu %s/%s %s%s: ", (unsigned long)l->id, l->app,
             l->channel, l->level < 4 ? g_notify_levels[l->level] : "?",
             l->ongoing ? " ongoing" : "");
      outside_print(l->title, sizeof(l->title), NULL);
      printf("%s\n", l->private ? " (private)" : "");
    }

  if (out->next == 0)
    {
      notify_end(cmd, OK);
      return;
    }

  cmd->after = out->next;
  notify_ask(cmd);
}

static void notify_posted(FAR struct pnut_notifications_client_s *client,
                          int status,
                          FAR const pnut_notifications_post_reply_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct notify_cmd_s *cmd = arg;

  /* No room: Answer and SetLevel answer so too, with no slot left */

  if (status == PNUT_STATUS_UNAVAILABLE && err != NULL &&
      err->code == PNUT_NOTIFICATIONS_ERROR_CODE_FULL)
    {
      fprintf(stderr,
              "notify: no room: the app's 16, or all 64, are ongoing\n");
      notify_end(cmd, -EIO);
      return;
    }

  if (status != PNUT_STATUS_OK)
    {
      notify_failed(cmd, status, err);
      return;
    }

  if (out->id == 0)
    {
      printf("held: the owner is asked first\n");
    }
  else
    {
      printf("%lu\n", (unsigned long)out->id);
    }

  notify_end(cmd, OK);
}

static void notify_done(FAR struct pnut_notifications_client_s *client,
                        int status,
                        FAR const pnut_notifications_reply_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct notify_cmd_s *cmd = arg;

  if (status != PNUT_STATUS_OK)
    {
      notify_failed(cmd, status, err);
      return;
    }

  notify_end(cmd, OK);
}

static void notify_asks(FAR struct pnut_notifications_client_s *client,
                        int status,
                        FAR const pnut_notifications_questions_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct notify_cmd_s *cmd = arg;
  pb_size_t i;

  if (status != PNUT_STATUS_OK)
    {
      notify_failed(cmd, status, err);
      return;
    }

  for (i = 0; i < out->questions_count; i++)
    {
      printf("%s (%s)\n", out->questions[i].app, out->questions[i].channel);
    }

  notify_end(cmd, OK);
}

static void notify_ask(FAR struct notify_cmd_s *cmd)
{
  pnut_notifications_page_request_t page;
  pnut_notifications_post_request_t *post;
  pnut_notifications_id_request_t id;
  pnut_notifications_clear_request_t clear;
  pnut_notifications_questions_request_t asks;
  pnut_notifications_answer_request_t answer;
  FAR struct pnut_notifications_client_s *c = &cmd->client;
  int ret = -EINVAL;

  memset(&page, 0, sizeof(page));
  page.after = cmd->after;
  switch (cmd->op)
    {
      case NOTIFY_LIST:
        ret = pnut_notifications_list(c, &page, 0, notify_page, cmd);
        break;

      case NOTIFY_HISTORY:
        ret = pnut_notifications_history(c, &page, 0, notify_page, cmd);
        break;

      case NOTIFY_POST:
        post = calloc(1, sizeof(*post));
        if (post == NULL)
          {
            ret = -ENOMEM;
            break;
          }

        post->has_notification = true;
        strlcpy(post->notification.app, cmd->argv[2],
                sizeof(post->notification.app));
        strlcpy(post->notification.channel, cmd->argv[3],
                sizeof(post->notification.channel));
        strlcpy(post->notification.title, cmd->argv[4],
                sizeof(post->notification.title));
        strlcpy(post->notification.text, cmd->argv[5],
                sizeof(post->notification.text));
        ret = pnut_notifications_post(c, post, 0, notify_posted, cmd);
        free(post);
        break;

      case NOTIFY_DISMISS:
        memset(&id, 0, sizeof(id));
        id.id = cmd->id;
        ret = pnut_notifications_dismiss(c, &id, 0, notify_done, cmd);
        break;

      case NOTIFY_CLEAR:
        memset(&clear, 0, sizeof(clear));
        ret = pnut_notifications_clear(c, &clear, 0, notify_done, cmd);
        break;

      case NOTIFY_ASKS:
        memset(&asks, 0, sizeof(asks));
        ret = pnut_notifications_questions(c, &asks, 0, notify_asks, cmd);
        break;

      case NOTIFY_ANSWER:
        memset(&answer, 0, sizeof(answer));
        strlcpy(answer.app, cmd->argv[2], sizeof(answer.app));
        answer.answer = cmd->answer;
        ret = pnut_notifications_answer(c, &answer, 0, notify_done, cmd);
        break;
    }

  if (ret < 0)
    {
      fprintf(stderr, "notify: cannot ask Notifications: %d\n", ret);
      notify_end(cmd, ret);
    }
}

static void notify_state(FAR struct pnut_notifications_client_s *client,
                         bool connected, FAR void *arg)
{
  if (connected)
    {
      notify_ask(arg);
    }
}

static void notify_timeout(FAR struct pnut_loop_s *loop,
                           FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct notify_cmd_s *cmd = arg;

  cmd->timer = NULL;
  fprintf(stderr, "notify: Notifications does not answer (is the system "
          "program running?)\n");
  notify_end(cmd, -ETIMEDOUT);
}

static int notify_start(FAR struct pnut_module_s *module,
                        FAR struct pnut_loop_s *loop)
{
  FAR struct notify_cmd_s *cmd = (FAR struct notify_cmd_s *)module;
  int ret;

  ret = pnut_timer_start(loop, NOTIFY_WAIT_MS, 0, notify_timeout, cmd,
                         &cmd->timer);
  if (ret >= 0)
    {
      ret = pnut_notifications_connect(loop, NOTIFY_SERVICE, notify_state,
                                       cmd, &cmd->client);
      cmd->open = ret >= 0;
    }

  if (ret < 0)
    {
      fprintf(stderr, "notify: cannot reach Notifications: %d\n", ret);
      return ret;
    }

  pnut_module_ready(module);
  return OK;
}

static void notify_stop(FAR struct pnut_module_s *module,
                        FAR struct pnut_loop_s *loop)
{
  FAR struct notify_cmd_s *cmd = (FAR struct notify_cmd_s *)module;

  if (cmd->timer != NULL)
    {
      pnut_timer_cancel(loop, cmd->timer);
      cmd->timer = NULL;
    }

  if (cmd->open)
    {
      pnut_notifications_disconnect(&cmd->client);
      cmd->open = false;
    }
}

static int notify_args(FAR struct notify_cmd_s *cmd, int argc,
                       FAR char *argv[])
{
  cmd->argv = argv;
  if (argc == 1)
    {
      cmd->op = NOTIFY_LIST;
      return OK;
    }

  if (argc == 2 && strcmp(argv[1], "history") == 0)
    {
      cmd->op = NOTIFY_HISTORY;
      return OK;
    }

  if (argc == 2 && strcmp(argv[1], "clear") == 0)
    {
      cmd->op = NOTIFY_CLEAR;
      return OK;
    }

  if (argc == 2 && strcmp(argv[1], "asks") == 0)
    {
      cmd->op = NOTIFY_ASKS;
      return OK;
    }

  if (argc == 6 && strcmp(argv[1], "post") == 0)
    {
      cmd->op = NOTIFY_POST;
      return OK;
    }

  if (argc == 3 && strcmp(argv[1], "dismiss") == 0)
    {
      cmd->op = NOTIFY_DISMISS;
      cmd->id = strtoul(argv[2], NULL, 10);
      return cmd->id != 0 ? OK : -EINVAL;
    }

  if (argc == 4 && strcmp(argv[1], "answer") == 0)
    {
      cmd->op = NOTIFY_ANSWER;
      if (strcmp(argv[3], "deny") == 0)
        {
          cmd->answer = PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_DENY;
          return OK;
        }

      if (strcmp(argv[3], "ask") == 0)
        {
          cmd->answer = PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_ASK;
          return OK;
        }
    }

  return -EINVAL;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct pnut_loop_config_s config;
  FAR struct notify_cmd_s *cmd;
  FAR struct pnut_loop_s *loop;
  int ret;

  cmd = calloc(1, sizeof(*cmd));
  if (cmd == NULL)
    {
      fprintf(stderr, "notify: no memory\n");
      return EXIT_FAILURE;
    }

  if (notify_args(cmd, argc, argv) < 0)
    {
      notify_usage();
      free(cmd);
      return EXIT_FAILURE;
    }

  cmd->module.name  = "notify";
  cmd->module.start = notify_start;
  cmd->module.stop  = notify_stop;

  pnut_loop_defaults(&config);
  config.name    = "notify";
  config.fds     = 3;
  config.timers  = 2;
  config.jobs    = 0;
  config.workers = 0;
  config.initctl = NULL;
  config.budget  = 0;           /* A command: no one else to serve */

  ret = pnut_loop_create(&config, &loop);
  if (ret < 0)
    {
      fprintf(stderr, "notify: no loop: %d\n", ret);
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
