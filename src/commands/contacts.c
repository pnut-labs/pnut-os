/****************************************************************************
 * pnut-os/src/commands/contacts.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* contacts: the address book and the call history from the shell (RFC
 * 0038), for developers and tests.  A command typed in the developer's
 * shell may do what the system UI may.
 *
 *   contacts                          every contact, as the list has them
 *   contacts show <id>                one, whole
 *   contacts add <name> [<number>|<mesh>:<node>]...
 *                                     a new one, the first number its
 *                                     default; a LoRa node by its mesh's
 *                                     provider and its id there
 *   contacts delete <id>
 *   contacts match <number>           the contact a number is
 *   contacts match <mesh> <node>      the contact a LoRa node is
 *   contacts calls [<n>]              the newest n calls (20)
 *   contacts forget <call>|all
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

#include "pnut/contacts.pnut.h"
#include "outside.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Contacts' service, and how long the command waits for it */

#define CONTACTS_SERVICE  "contacts"
#define CONTACTS_WAIT_MS  15000
#define CONTACTS_COUNT    20      /* Calls shown at most */

/* What a contact holds at most */

#define CONTACTS_NUMBERS \
  ((int)(sizeof(((FAR pnut_contacts_contact_t *)0)->numbers) / \
         sizeof(((FAR pnut_contacts_contact_t *)0)->numbers[0])))
#define CONTACTS_NODES \
  ((int)(sizeof(((FAR pnut_contacts_contact_t *)0)->nodes) / \
         sizeof(((FAR pnut_contacts_contact_t *)0)->nodes[0])))

/****************************************************************************
 * Private Types
 ****************************************************************************/

enum contacts_op_e
{
  CONTACTS_LIST = 0,
  CONTACTS_SHOW,
  CONTACTS_ADD,
  CONTACTS_DELETE,
  CONTACTS_MATCH,
  CONTACTS_CALLS,
  CONTACTS_FORGET
};

struct contacts_cmd_s
{
  struct pnut_module_s module;    /* First: the module is the command */
  struct pnut_contacts_client_s client;
  bool open;                      /* The client is */
  bool asked;                     /* The first question went out */
  FAR struct pnut_timer_s *timer; /* Until the command gives up */
  uint8_t op;                     /* enum contacts_op_e */
  uint32_t id;
  bool all;
  uint32_t shown;
  uint32_t show;                  /* At most */
  pnut_contacts_contact_t contact;
  pnut_contacts_match_request_t match;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static FAR const char *const g_contacts_status[] =
{
  "done", "busy", "denied", "not found", "invalid", "unavailable",
  "no answer in time", "failed"
};

static FAR const char *const g_contacts_kind[] =
{
  "mobile", "home", "work", "other"
};

static FAR const char *const g_contacts_email[] =
{
  "home", "work", "other"
};

static FAR const char *const g_contacts_result[] =
{
  "answered", "missed", "declined", "not answered"
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

#define CONTACTS_NAME(table, i) \
  ((i) < sizeof(table) / sizeof(table[0]) ? table[i] : "?")

/****************************************************************************
 * Name: contacts_usage
 ****************************************************************************/

static void contacts_usage(void)
{
  fprintf(stderr,
          "usage: contacts                           every contact\n"
          "       contacts show <id>                 one, whole\n"
          "       contacts add <name> [<number>|<mesh>:<node>]...\n"
          "       contacts delete <id>\n"
          "       contacts match <number>\n"
          "       contacts match <mesh> <node>\n"
          "       contacts calls [<n>]               the newest n\n"
          "       contacts forget <call>|all\n");
}

/****************************************************************************
 * Name: contacts_end, contacts_failed
 ****************************************************************************/

static void contacts_end(FAR struct contacts_cmd_s *cmd, int status)
{
  pnut_loop_stop(cmd->module.loop, status);
}

static void contacts_failed(FAR struct contacts_cmd_s *cmd, int status,
                            FAR const pnut_error_t *err)
{
  fprintf(stderr, "contacts: %s%s%s\n",
          status >= 0 && status < (int)(sizeof(g_contacts_status) /
                                        sizeof(g_contacts_status[0])) ?
          g_contacts_status[status] : "failed",
          err != NULL && err->text[0] != '\0' ? ": " : "",
          err != NULL ? err->text : "");
  contacts_end(cmd, -EIO);
}

/****************************************************************************
 * Name: contacts_list, contacts_list_done
 ****************************************************************************/

static void contacts_list(FAR struct contacts_cmd_s *cmd,
                          FAR const pnut_contacts_row_t *after);

static void contacts_list_done(FAR struct pnut_contacts_client_s *client,
                               int status,
                               FAR const pnut_contacts_page_t *out,
                               FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct contacts_cmd_s *cmd = arg;
  FAR const pnut_contacts_row_t *row;
  pb_size_t i;

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      contacts_failed(cmd, status, err);
      return;
    }

  for (i = 0; i < out->rows_count; i++)
    {
      row = &out->rows[i];
      printf("%-4" PRIu32 " %s", row->id, row->favourite ? "* " : "");
      outside_print(row->name, sizeof(row->name), NULL);
      printf("  ");
      outside_print(row->number, sizeof(row->number), NULL);
      printf("\n");
      cmd->shown++;
    }

  if (out->more && out->rows_count > 0)
    {
      contacts_list(cmd, &out->rows[out->rows_count - 1]);
      return;
    }

  if (cmd->shown == 0)
    {
      printf("No contacts\n");
    }

  contacts_end(cmd, OK);
}

static void contacts_list(FAR struct contacts_cmd_s *cmd,
                          FAR const pnut_contacts_row_t *after)
{
  pnut_contacts_list_request_t in;
  int ret;

  memset(&in, 0, sizeof(in));
  if (after != NULL)
    {
      in.after           = after->id;
      in.after_favourite = after->favourite;
      strlcpy(in.after_name, after->name, sizeof(in.after_name));
    }

  ret = pnut_contacts_list(&cmd->client, &in, 0, contacts_list_done, cmd);
  if (ret < 0)
    {
      fprintf(stderr, "contacts: cannot ask: %d\n", ret);
      contacts_end(cmd, ret);
    }
}

/****************************************************************************
 * Name: contacts_shown
 ****************************************************************************/

static void contacts_shown(FAR struct pnut_contacts_client_s *client,
                           int status,
                           FAR const pnut_contacts_contact_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct contacts_cmd_s *cmd = arg;
  pb_size_t i;

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      contacts_failed(cmd, status, err);
      return;
    }

  printf("Contact %" PRIu32 "%s\n", out->id,
         out->favourite ? ", a favourite" : "");
  printf("  Show as:  ");
  outside_print(out->show_as, sizeof(out->show_as), NULL);
  printf("\n  Names:    ");
  outside_print(out->first, sizeof(out->first), NULL);
  printf(" / ");
  outside_print(out->last, sizeof(out->last), NULL);
  printf("\n");
  for (i = 0; i < out->numbers_count; i++)
    {
      printf("  Number:   ");
      outside_print(out->numbers[i].number, sizeof(out->numbers[i].number),
                    NULL);
      printf(" (%s)%s\n",
             CONTACTS_NAME(g_contacts_kind, (unsigned)out->numbers[i].kind),
             i == out->default_number ? ", the default" : "");
    }

  for (i = 0; i < out->emails_count; i++)
    {
      printf("  Email:    ");
      outside_print(out->emails[i].address, sizeof(out->emails[i].address),
                    NULL);
      printf(" (%s)\n", CONTACTS_NAME(g_contacts_email,
                                      (unsigned)out->emails[i].kind));
    }

  for (i = 0; i < out->nodes_count; i++)
    {
      printf("  Node:     ");
      outside_print(out->nodes[i].id, sizeof(out->nodes[i].id), NULL);
      printf(" on ");
      outside_print(out->nodes[i].mesh, sizeof(out->nodes[i].mesh), NULL);
      printf("\n");
    }

  printf("  UID:      ");
  outside_print(out->uid, sizeof(out->uid), NULL);
  printf("\n  Revision: %" PRId64 "\n", out->revision);
  contacts_end(cmd, OK);
}

/****************************************************************************
 * Name: contacts_added, contacts_matched, contacts_done
 ****************************************************************************/

static void contacts_added(FAR struct pnut_contacts_client_s *client,
                           int status, FAR const pnut_contacts_put_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct contacts_cmd_s *cmd = arg;

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      contacts_failed(cmd, status, err);
      return;
    }

  printf("Added: contact %" PRIu32 "\n", out->id);
  contacts_end(cmd, OK);
}

static void contacts_matched(FAR struct pnut_contacts_client_s *client,
                             int status,
                             FAR const pnut_contacts_match_t *out,
                             FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct contacts_cmd_s *cmd = arg;

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      contacts_failed(cmd, status, err);
      return;
    }

  if (out->id == 0)
    {
      printf("No contact\n");
    }
  else
    {
      printf("%" PRIu32 " ", out->id);
      outside_print(out->name, sizeof(out->name), NULL);
      printf("%s\n", out->more ? "  (more contacts have it)" : "");
    }

  contacts_end(cmd, OK);
}

static void contacts_done(FAR struct pnut_contacts_client_s *client,
                          int status, FAR const pnut_contacts_reply_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct contacts_cmd_s *cmd = arg;

  if (status != PNUT_STATUS_OK)
    {
      contacts_failed(cmd, status, err);
      return;
    }

  printf("Done\n");
  contacts_end(cmd, OK);
}

/****************************************************************************
 * Name: contacts_calls, contacts_calls_done
 ****************************************************************************/

static void contacts_calls(FAR struct contacts_cmd_s *cmd, uint32_t after);

static void contacts_calls_done(FAR struct pnut_contacts_client_s *client,
                                int status,
                                FAR const pnut_contacts_calls_t *out,
                                FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct contacts_cmd_s *cmd = arg;
  FAR const pnut_contacts_call_t *call;
  struct tm tm;
  time_t began;
  char when[24];
  pb_size_t i;

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      contacts_failed(cmd, status, err);
      return;
    }

  for (i = 0; i < out->calls_count && cmd->shown < cmd->show; i++)
    {
      call  = &out->calls[i];
      began = (time_t)call->began;
      if (gmtime_r(&began, &tm) == NULL ||
          strftime(when, sizeof(when), "%Y-%m-%d %H:%M", &tm) == 0)
        {
          strlcpy(when, "?", sizeof(when));
        }

      printf("%-4" PRIu32 " %s UTC  %s %s, %" PRIu32 " s  %s",
             call->id, when,
             call->direction == PNUT_CONTACTS_CALL_DIRECTION_OUT ?
             "out" : "in",
             CONTACTS_NAME(g_contacts_result, (unsigned)call->result),
             call->seconds,
             call->number[0] != '\0' ? "" : "hidden");
      outside_print(call->number, sizeof(call->number), NULL);
      printf("%s", call->name[0] != '\0' ? ", " : "");
      outside_print(call->name, sizeof(call->name), NULL);
      printf("\n");
      cmd->shown++;
    }

  if (out->more && out->calls_count > 0 && cmd->shown < cmd->show)
    {
      contacts_calls(cmd, out->calls[out->calls_count - 1].id);
      return;
    }

  if (cmd->shown == 0)
    {
      printf("No calls\n");
    }

  contacts_end(cmd, OK);
}

static void contacts_calls(FAR struct contacts_cmd_s *cmd, uint32_t after)
{
  pnut_contacts_calls_request_t in;
  int ret;

  memset(&in, 0, sizeof(in));
  in.after = after;
  ret = pnut_contacts_calls(&cmd->client, &in, 0, contacts_calls_done,
                            cmd);
  if (ret < 0)
    {
      fprintf(stderr, "contacts: cannot ask: %d\n", ret);
      contacts_end(cmd, ret);
    }
}

/****************************************************************************
 * Name: contacts_ask
 ****************************************************************************/

static void contacts_ask(FAR struct contacts_cmd_s *cmd)
{
  pnut_contacts_get_request_t get;
  pnut_contacts_delete_request_t del;
  pnut_contacts_forget_request_t forget;
  int ret = OK;

  switch (cmd->op)
    {
      case CONTACTS_SHOW:
        memset(&get, 0, sizeof(get));
        get.id = cmd->id;
        ret = pnut_contacts_get(&cmd->client, &get, 0, contacts_shown,
                                cmd);
        break;

      case CONTACTS_ADD:
        ret = pnut_contacts_put(&cmd->client, &cmd->contact, 0,
                                contacts_added, cmd);
        break;

      case CONTACTS_DELETE:
        memset(&del, 0, sizeof(del));
        del.id = cmd->id;
        ret = pnut_contacts_delete(&cmd->client, &del, 0, contacts_done,
                                   cmd);
        break;

      case CONTACTS_MATCH:
        ret = pnut_contacts_match(&cmd->client, &cmd->match, 0,
                                  contacts_matched, cmd);
        break;

      case CONTACTS_CALLS:
        contacts_calls(cmd, 0);
        return;

      case CONTACTS_FORGET:
        memset(&forget, 0, sizeof(forget));
        forget.call = cmd->id;
        forget.all  = cmd->all;
        ret = pnut_contacts_forget_call(&cmd->client, &forget, 0,
                                        contacts_done, cmd);
        break;

      default:
        contacts_list(cmd, NULL);
        return;
    }

  if (ret < 0)
    {
      fprintf(stderr, "contacts: cannot ask: %d\n", ret);
      contacts_end(cmd, ret);
    }
}

/****************************************************************************
 * Name: contacts_state
 ****************************************************************************/

static void contacts_state(FAR struct pnut_contacts_client_s *client,
                           bool connected, FAR void *arg)
{
  FAR struct contacts_cmd_s *cmd = arg;

  if (connected && !cmd->asked)
    {
      cmd->asked = true;
      contacts_ask(cmd);
    }
}

/****************************************************************************
 * Name: contacts_timeout
 ****************************************************************************/

static void contacts_timeout(FAR struct pnut_loop_s *loop,
                             FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct contacts_cmd_s *cmd = arg;

  cmd->timer = NULL;
  fprintf(stderr, "contacts: %s\n", cmd->asked ?
          "Contacts does not answer" : "Contacts is not running");
  contacts_end(cmd, -ETIMEDOUT);
}

/****************************************************************************
 * Name: contacts_start
 ****************************************************************************/

static int contacts_start(FAR struct pnut_module_s *module,
                          FAR struct pnut_loop_s *loop)
{
  FAR struct contacts_cmd_s *cmd = (FAR struct contacts_cmd_s *)module;
  int ret;

  ret = pnut_timer_start(loop, CONTACTS_WAIT_MS, 0, contacts_timeout, cmd,
                         &cmd->timer);
  if (ret < 0)
    {
      fprintf(stderr, "contacts: no timer: %d\n", ret);
      return ret;
    }

  ret = pnut_contacts_connect(loop, CONTACTS_SERVICE, contacts_state, cmd,
                              &cmd->client);
  if (ret < 0)
    {
      fprintf(stderr, "contacts: cannot reach Contacts: %d\n", ret);
      pnut_timer_cancel(loop, cmd->timer);
      cmd->timer = NULL;
      return ret;
    }

  cmd->open = true;
  return OK;
}

/****************************************************************************
 * Name: contacts_stop
 ****************************************************************************/

static void contacts_stop(FAR struct pnut_module_s *module,
                          FAR struct pnut_loop_s *loop)
{
  FAR struct contacts_cmd_s *cmd = (FAR struct contacts_cmd_s *)module;

  if (cmd->open)
    {
      pnut_contacts_disconnect(&cmd->client);
      cmd->open = false;
    }

  if (cmd->timer != NULL)
    {
      pnut_timer_cancel(loop, cmd->timer);
      cmd->timer = NULL;
    }
}

/****************************************************************************
 * Name: contacts_number
 ****************************************************************************/

static int contacts_number(FAR const char *arg, FAR uint32_t *value)
{
  unsigned long v;
  FAR char *end;

  v = strtoul(arg, &end, 10);
  if (*end != '\0' || v == 0 || v > UINT32_MAX)
    {
      return -EINVAL;
    }

  *value = (uint32_t)v;
  return OK;
}

/****************************************************************************
 * Name: contacts_node
 *
 * Description:
 *   A LoRa node: the first len characters of mesh, and its id there.
 *
 ****************************************************************************/

static int contacts_node(FAR const char *mesh, size_t len,
                         FAR const char *id, FAR pnut_contacts_node_t *node)
{
  if (len >= sizeof(node->mesh) ||
      strlcpy(node->id, id, sizeof(node->id)) >= sizeof(node->id))
    {
      fprintf(stderr, "contacts: a node's mesh or id is too long\n");
      return -E2BIG;
    }

  memcpy(node->mesh, mesh, len);
  node->mesh[len] = '\0';
  return OK;
}

/****************************************************************************
 * Name: contacts_args
 ****************************************************************************/

static int contacts_args(FAR struct contacts_cmd_s *cmd, int argc,
                         FAR char *argv[])
{
  FAR pnut_contacts_contact_t *c = &cmd->contact;
  FAR const char *colon;
  int ret;
  int i;

  cmd->show = CONTACTS_COUNT;
  if (argc == 1)
    {
      cmd->op = CONTACTS_LIST;
      return OK;
    }

  if ((strcmp(argv[1], "show") == 0 || strcmp(argv[1], "delete") == 0) &&
      argc == 3)
    {
      cmd->op = argv[1][0] == 's' ? CONTACTS_SHOW : CONTACTS_DELETE;
      return contacts_number(argv[2], &cmd->id);
    }

  if (strcmp(argv[1], "add") == 0 && argc >= 3)
    {
      cmd->op = CONTACTS_ADD;
      if (strlcpy(c->show_as, argv[2], sizeof(c->show_as)) >=
          sizeof(c->show_as))
        {
          fprintf(stderr, "contacts: the name is too long\n");
          return -E2BIG;
        }

      for (i = 3; i < argc; i++)
        {
          colon = strchr(argv[i], ':');
          if (colon != NULL ? c->nodes_count == CONTACTS_NODES :
              c->numbers_count == CONTACTS_NUMBERS)
            {
              fprintf(stderr, "contacts: at most %d numbers and %d nodes\n",
                      CONTACTS_NUMBERS, CONTACTS_NODES);
              return -E2BIG;
            }

          if (colon != NULL)
            {
              ret = contacts_node(argv[i], colon - argv[i], colon + 1,
                                  &c->nodes[c->nodes_count++]);
              if (ret < 0)
                {
                  return ret;
                }

              continue;
            }

          if (strlcpy(c->numbers[c->numbers_count].number, argv[i],
                      sizeof(c->numbers[0].number)) >=
              sizeof(c->numbers[0].number))
            {
              fprintf(stderr, "contacts: a number is too long\n");
              return -E2BIG;
            }

          c->numbers_count++;
        }

      return OK;
    }

  if (strcmp(argv[1], "match") == 0 && argc == 3)
    {
      cmd->op = CONTACTS_MATCH;
      if (strlcpy(cmd->match.number, argv[2], sizeof(cmd->match.number)) >=
          sizeof(cmd->match.number))
        {
          fprintf(stderr, "contacts: the number is too long\n");
          return -E2BIG;
        }

      return OK;
    }

  if (strcmp(argv[1], "match") == 0 && argc == 4)
    {
      cmd->op = CONTACTS_MATCH;
      cmd->match.has_node = true;
      return contacts_node(argv[2], strlen(argv[2]), argv[3],
                           &cmd->match.node);
    }

  if (strcmp(argv[1], "calls") == 0 && (argc == 2 || argc == 3))
    {
      cmd->op = CONTACTS_CALLS;
      return argc == 3 ? contacts_number(argv[2], &cmd->show) : OK;
    }

  if (strcmp(argv[1], "forget") == 0 && argc == 3)
    {
      cmd->op  = CONTACTS_FORGET;
      cmd->all = strcmp(argv[2], "all") == 0;
      return cmd->all ? OK : contacts_number(argv[2], &cmd->id);
    }

  return -EINVAL;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct pnut_loop_config_s config;
  FAR struct contacts_cmd_s *cmd;
  FAR struct pnut_loop_s *loop;
  int ret;

  /* The client holds a contact and a page of them: not for the stack */

  cmd = calloc(1, sizeof(*cmd));
  if (cmd == NULL)
    {
      fprintf(stderr, "contacts: no memory\n");
      return EXIT_FAILURE;
    }

  ret = contacts_args(cmd, argc, argv);
  if (ret < 0)
    {
      if (ret == -EINVAL)
        {
          contacts_usage();
        }

      free(cmd);
      return EXIT_FAILURE;
    }

  cmd->module.name  = "contacts";
  cmd->module.start = contacts_start;
  cmd->module.stop  = contacts_stop;

  /* One connection, its timer and the command's, no workers, and nothing
   * for NxInit; no budget kept, as the console takes its time
   */

  pnut_loop_defaults(&config);
  config.name    = "contacts";
  config.fds     = 2;
  config.timers  = 4;
  config.jobs    = 0;
  config.workers = 0;
  config.initctl = NULL;
  config.budget  = 0;

  ret = pnut_loop_create(&config, &loop);
  if (ret < 0)
    {
      fprintf(stderr, "contacts: no loop: %d\n", ret);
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
