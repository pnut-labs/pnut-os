/****************************************************************************
 * pnut-os/src/commands/mesh.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* mesh: the LoRa mesh from the shell (RFC 0039), for developers.  A command
 * typed in the developer's shell may do what the system UI may.
 *
 *   mesh                           the mesh that is on, and its state
 *   mesh nodes [<n>]               the last n nodes heard (20)
 *   mesh node <id>                 one, by its whole id
 *   mesh channels                  the channels joined
 *   mesh add "#name"               join a channel by its name: in quotes,
 *                                  since # starts a comment in the shell
 *   mesh add <name> <key>          by its key, with a name of one's own
 *   mesh add <link>                by a link
 *   mesh leave <id>                leave a channel
 *   mesh advert [near]             tell the whole mesh of the owner's node,
 *                                  or the nodes in range: it transmits
 *   mesh identity                  the owner's node
 *   mesh -m <mesh> identity new [replace]
 *                                  make the owner's identity on a mesh; with
 *                                  replace, another in the place of the one
 *                                  there, which is lost for good.  Where the
 *                                  file of the keys does not open, all that
 *                                  is in it goes too: the channels' keys,
 *                                  and the other meshes' identities
 *
 * -m <mesh>, before the rest, names a mesh by its provider's id, such as
 * org.pnut.mesh.mc; without it, it is the one that is on.  A new identity
 * is made at once: typing the command is the skip of the shake that the
 * screens ask for, so its mesh is always named.
 *
 * What is typed of a channel's key is never printed, but may stay in the
 * shell's history.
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

#include "pnut/mesh.pnut.h"
#include "pnut/mesh.topics.h"
#include "outside.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The mesh layer's service, how long the command waits for it to be there,
 * and what the calls that take long are given (mesh.proto), in ms
 */

#define MESH_SERVICE      "mesh"
#define MESH_WAIT_MS      5000
#define MESH_ADD_MS       30000
#define MESH_LEAVE_MS     30000
#define MESH_ADVERT_MS    30000
#define MESH_IDENTITY_MS  60000

#define MESH_NODES        20      /* Nodes shown, unless told */

/* An identity that is lost, and all that replace gives up with it: no page
 * asks the owner before the command does it
 */

#define MESH_LOST \
  "the owner's identity here cannot be read (mesh -m <mesh> identity new " \
  "replace makes a new one; if the key file does not open, the " \
  "channels' keys and the other meshes' identities in it are given up " \
  "too)"

/****************************************************************************
 * Private Types
 ****************************************************************************/

enum mesh_op_e
{
  MESH_STATE = 0,
  MESH_LIST,
  MESH_NODE,
  MESH_CHANNELS,
  MESH_ADD,
  MESH_LEAVE,
  MESH_ADVERT,
  MESH_IDENTITY,
  MESH_NEW
};

struct mesh_cmd_s
{
  struct pnut_module_s module;    /* First: the module is the command */
  struct pnut_mesh_client_s client;
  struct pnut_mesh_info_reader_s reader;
  bool open;                      /* The client is */
  bool reading;                   /* The topic is */
  bool asked;                     /* The first question went out */
  FAR struct pnut_timer_s *timer; /* Until the layer is there */
  uint8_t op;                     /* enum mesh_op_e */
  bool neighbours;                /* The advert: to the nodes in range */
  bool replace;                   /* The identity there is given up */
  uint32_t shown;
  uint32_t show;                  /* At most */
  uint32_t after;                 /* The page asked for: the last order of
                                   * the one before; 0: the first */
  char mesh[sizeof(((FAR pnut_mesh_nodes_request_t *)0)->mesh)];
  char id[sizeof(((FAR pnut_mesh_node_request_t *)0)->id)];
  pnut_mesh_add_channel_request_t add;
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void mesh_nodes(FAR struct mesh_cmd_s *cmd, uint32_t after);

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* PNUT_STATUS_'s, for an answer without an error of the interface's */

static FAR const char *const g_mesh_status[] =
{
  "done", "busy", "denied", "not found", "invalid", "unavailable",
  "no answer in time", "failed"
};

/* pnut.MeshError's codes */

static FAR const char *const g_mesh_errors[] =
{
  [PNUT_MESH_ERROR_CODE_NOT_YET] = "the mesh layer is starting",
  [PNUT_MESH_ERROR_CODE_NO_MESH] =
    "no such mesh, or none is on (mesh -m <mesh> ... names one)",
  [PNUT_MESH_ERROR_CODE_NOT_RUNNING] =
    "the mesh's own program is not running now",
  [PNUT_MESH_ERROR_CODE_NOT_ON] =
    "LoRa is off, or another mesh or program has the radio (settings set "
    "radio lora.app <mesh>)",
  [PNUT_MESH_ERROR_CODE_NO_IDENTITY] =
    "no identity on this mesh yet (mesh -m <mesh> identity new)",
  [PNUT_MESH_ERROR_CODE_KEYS_LOST] = MESH_LOST,
  [PNUT_MESH_ERROR_CODE_HAS_IDENTITY] =
    "there is an identity already (identity new replace makes another, and "
    "the old one is lost for good)",
  [PNUT_MESH_ERROR_CODE_NOT_FOUND] = "no such node or channel",
  [PNUT_MESH_ERROR_CODE_BAD_CHANNEL] =
    "neither a #name, a key nor a link of this mesh's",
  [PNUT_MESH_ERROR_CODE_BUILT_IN] =
    "the mesh's own public channel cannot be left",
  [PNUT_MESH_ERROR_CODE_FULL] = "as many channels as the mesh may have",
  [PNUT_MESH_ERROR_CODE_STORE] =
    "the flash failed, and nothing has changed",
  [PNUT_MESH_ERROR_CODE_BUSY] =
    "a channel is being added, or an identity made: try again after it",
  [PNUT_MESH_ERROR_CODE_NO_REGION] =
    "no region confirmed, so nothing is sent (settings set radio region "
    "EU868)",
  [PNUT_MESH_ERROR_CODE_AIRPLANE] = "airplane mode",
  [PNUT_MESH_ERROR_CODE_NO_CLOCK] =
    "the clock is not set, and others would drop the advert (clock <seconds "
    "since 1970>)",
  [PNUT_MESH_ERROR_CODE_CHANNEL_BUSY] =
    "others were sending all the time: not sent",
  [PNUT_MESH_ERROR_CODE_AIR_TIME] = "the hour's air time is used up",
  [PNUT_MESH_ERROR_CODE_RADIO] = "the radio failed, or there is none",
  [PNUT_MESH_ERROR_CODE_DENIED] = "not allowed",
  [PNUT_MESH_ERROR_CODE_NO_RANDOM] =
    "no random numbers, so no key was made",
  [PNUT_MESH_ERROR_CODE_KEYS_NEWER] =
    "a newer system wrote the file of the owner's keys: nothing is changed "
    "until it runs again",
  [PNUT_MESH_ERROR_CODE_NO_ANSWER_YET] =
    "no answer in time: it may still be done"
};

/* What is said instead where a call had no answer in time, the layer's word
 * for that or none at all, by the form: it is ordered, and may be done all
 * the same
 */

static FAR const char *const g_mesh_late[] =
{
  [MESH_ADD] =
    "the channel may still be joined (mesh channels lists it then)",
  [MESH_LEAVE] =
    "the channel may still be left (mesh channels lists it until then)",
  [MESH_ADVERT] = "the advert may still go out",
  [MESH_NEW] =
    "the identity may still be made (mesh identity shows the one in use)"
};

/* pnut.MeshInfo's states */

static FAR const char *const g_mesh_states[] =
{
  [PNUT_MESH_INFO_STATE_OFF] =
    "LoRa is off (settings set radio lora.app <mesh>)",
  [PNUT_MESH_INFO_STATE_OTHER] = "a program that is no mesh has the radio",
  [PNUT_MESH_INFO_STATE_KEYS_LOST] =
    "the owner's keys cannot be read (mesh identity says more)",
  [PNUT_MESH_INFO_STATE_NO_IDENTITY] =
    "no identity yet (mesh -m <mesh> identity new)",
  [PNUT_MESH_INFO_STATE_AIRPLANE] = "airplane mode",
  [PNUT_MESH_INFO_STATE_NO_REGION] =
    "no region confirmed: it hears, and sends nothing (settings set radio "
    "region EU868)",
  [PNUT_MESH_INFO_STATE_STARTING] = "starting",
  [PNUT_MESH_INFO_STATE_ON] = "on"
};

/* MeshMyNode's identities, but the one that is there */

static FAR const char *const g_mesh_identities[] =
{
  [PNUT_MESH_MY_NODE_IDENTITY_NONE] =
    "no identity yet (mesh -m <mesh> identity new)",
  [PNUT_MESH_MY_NODE_IDENTITY_LOST] = "lost: " MESH_LOST,
  [PNUT_MESH_MY_NODE_IDENTITY_NEWER] =
    "in a file that a newer system wrote: it is kept until that system runs "
    "again"
};

static FAR const char *const g_mesh_nodes[] =
{
  "kind not known", "a person", "a repeater", "a room", "a sensor"
};

static FAR const char *const g_mesh_channels[] =
{
  "public", "named", "private"
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A table's word, "?" for a number newer than the table */

#define MESH_WORD(table, i) \
  mesh_word(table, sizeof(table) / sizeof(table[0]), i)

static FAR const char *mesh_word(FAR const char *const *table, size_t n,
                                 unsigned int i)
{
  return i < n && table[i] != NULL ? table[i] : "?";
}

/****************************************************************************
 * Name: mesh_usage
 ****************************************************************************/

static void mesh_usage(void)
{
  fprintf(stderr,
          "usage: mesh [-m <mesh>] nodes [<n>]\n"
          "       mesh [-m <mesh>] node <id>\n"
          "       mesh [-m <mesh>] channels\n"
          "       mesh [-m <mesh>] add \"#name\"\n"
          "       mesh [-m <mesh>] add <name> <key>\n"
          "       mesh [-m <mesh>] add <link>\n"
          "       mesh [-m <mesh>] leave <id>\n"
          "       mesh [-m <mesh>] advert [near]\n"
          "       mesh [-m <mesh>] identity\n"
          "       mesh -m <mesh> identity new [replace]\n"
          "       mesh                                the one that is on\n");
}

/****************************************************************************
 * Name: mesh_end
 ****************************************************************************/

static void mesh_end(FAR struct mesh_cmd_s *cmd, int status)
{
  pnut_loop_stop(cmd->module.loop, status);
}

/****************************************************************************
 * Name: mesh_failed
 *
 * Description:
 *   An error answer, in the words here.  The layer's own text for it is
 *   left out: it might hold what was typed of a key.
 *
 ****************************************************************************/

static void mesh_failed(FAR struct mesh_cmd_s *cmd, int status,
                        FAR const pnut_error_t *err)
{
  uint32_t code = err != NULL ? err->code : 0;

  if ((status == PNUT_STATUS_TIMEOUT ||
       code == PNUT_MESH_ERROR_CODE_NO_ANSWER_YET) &&
      g_mesh_late[cmd->op] != NULL)
    {
      fprintf(stderr, "mesh: no answer in time: %s\n",
              g_mesh_late[cmd->op]);
      mesh_end(cmd, -EIO);
      return;
    }

  if (code < sizeof(g_mesh_errors) / sizeof(g_mesh_errors[0]) &&
      g_mesh_errors[code] != NULL)
    {
      fprintf(stderr, "mesh: %s", g_mesh_errors[code]);
    }
  else
    {
      fprintf(stderr, "mesh: %s", MESH_WORD(g_mesh_status, status));
      if (code > 0)
        {
          fprintf(stderr, " (code %" PRIu32 ")", code);
        }
    }

  if (err != NULL && err->wait_s > 0)
    {
      fprintf(stderr, ": again in %" PRIu32 " s", err->wait_s);
    }

  fprintf(stderr, "\n");
  mesh_end(cmd, -EIO);
}

/****************************************************************************
 * Name: mesh_print_time
 ****************************************************************************/

static void mesh_print_time(int64_t utc)
{
  time_t when = (time_t)utc;
  struct tm tm;
  char text[24];

  if (gmtime_r(&when, &tm) == NULL ||
      strftime(text, sizeof(text), "%Y-%m-%d %H:%M", &tm) == 0)
    {
      strlcpy(text, "?", sizeof(text));
    }

  printf("%s UTC", text);
}

/****************************************************************************
 * Name: mesh_print_node
 ****************************************************************************/

static void mesh_print_node(FAR const pnut_mesh_node_t *node)
{
  uint32_t snr;

  outside_print(node->id, sizeof(node->id), NULL);
  printf("%s", node->name[0] != '\0' ? "  " : "");
  outside_print(node->name, sizeof(node->name), NULL);
  printf("\n  %s, ", MESH_WORD(g_mesh_nodes, node->kind));
  if (node->heard > 0)
    {
      printf("heard ");
      mesh_print_time(node->heard);
    }
  else
    {
      printf("never heard");
    }

  if (node->has_hops)
    {
      printf(", %" PRIu32 " hops", node->hops);
    }

  if (node->has_rssi_dbm)
    {
      printf(", %" PRId32 " dBm", node->rssi_dbm);
    }

  if (node->has_snr_cdb)
    {
      snr = node->snr_cdb < 0 ? 0 - (uint32_t)node->snr_cdb :
                                (uint32_t)node->snr_cdb;
      printf(", SNR %s%" PRIu32 ".%02" PRIu32 " dB",
             node->snr_cdb < 0 ? "-" : "", snr / 100, snr % 100);
    }

  printf("%s%s\n", node->contact ? ", a contact" : "",
         node->key_changed ? ", came with another key and was refused" : "");
}

/****************************************************************************
 * Name: mesh_print_channel
 ****************************************************************************/

static void mesh_print_channel(FAR const pnut_mesh_channel_t *channel)
{
  printf("%s  ", channel->id);
  outside_print(channel->name, sizeof(channel->name), NULL);
  printf(", %s\n", MESH_WORD(g_mesh_channels, channel->kind));
}

/****************************************************************************
 * Name: mesh_nodes_done
 *
 * Description:
 *   A page of nodes.  Each is below the one before, as the orders of their
 *   last nodes tell: one that is not, such as the same page again, ends
 *   the list, and so does one after which no other can be asked for.
 *
 ****************************************************************************/

static void mesh_nodes_done(FAR struct pnut_mesh_client_s *client,
                            int status, FAR const pnut_mesh_nodes_t *out,
                            FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mesh_cmd_s *cmd = arg;
  uint32_t last;
  bool below;
  pb_size_t i;

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      mesh_failed(cmd, status, err);
      return;
    }

  last  = out->nodes_count > 0 ? out->nodes[out->nodes_count - 1].order : 0;
  below = cmd->after == 0 || last < cmd->after;
  for (i = 0; below && i < out->nodes_count && cmd->shown < cmd->show; i++)
    {
      mesh_print_node(&out->nodes[i]);
      cmd->shown++;
    }

  if (below && out->more && last > 0 && cmd->shown < cmd->show)
    {
      mesh_nodes(cmd, last);
      return;
    }

  if (cmd->shown == 0 && out->count == 0)
    {
      printf("No nodes\n");
    }
  else
    {
      printf("%" PRIu32 " of %" PRIu32 " nodes\n", cmd->shown, out->count);
    }

  mesh_end(cmd, OK);
}

/****************************************************************************
 * Name: mesh_asked
 *
 * Description:
 *   A question that could not go out ends the command.
 *
 ****************************************************************************/

static void mesh_asked(FAR struct mesh_cmd_s *cmd, int ret)
{
  if (ret < 0)
    {
      fprintf(stderr, "mesh: cannot ask: %d\n", ret);
      mesh_end(cmd, ret);
    }
}

/****************************************************************************
 * Name: mesh_nodes
 ****************************************************************************/

static void mesh_nodes(FAR struct mesh_cmd_s *cmd, uint32_t after)
{
  pnut_mesh_nodes_request_t in;

  cmd->after = after;
  memset(&in, 0, sizeof(in));
  strlcpy(in.mesh, cmd->mesh, sizeof(in.mesh));
  in.after = after;
  mesh_asked(cmd, pnut_mesh_nodes(&cmd->client, &in, 0, mesh_nodes_done,
                                  cmd));
}

/****************************************************************************
 * Name: mesh_node_done
 ****************************************************************************/

static void mesh_node_done(FAR struct pnut_mesh_client_s *client, int status,
                           FAR const pnut_mesh_node_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mesh_cmd_s *cmd = arg;

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      mesh_failed(cmd, status, err);
      return;
    }

  mesh_print_node(out);
  mesh_end(cmd, OK);
}

/****************************************************************************
 * Name: mesh_channels_done, mesh_channel_done
 ****************************************************************************/

static void mesh_channels_done(FAR struct pnut_mesh_client_s *client,
                               int status,
                               FAR const pnut_mesh_channels_t *out,
                               FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mesh_cmd_s *cmd = arg;
  pb_size_t i;

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      mesh_failed(cmd, status, err);
      return;
    }

  for (i = 0; i < out->channels_count; i++)
    {
      mesh_print_channel(&out->channels[i]);
    }

  printf("%u of %" PRIu32 " channels\n", (unsigned)out->channels_count,
         out->max);
  mesh_end(cmd, OK);
}

static void mesh_channel_done(FAR struct pnut_mesh_client_s *client,
                              int status, FAR const pnut_mesh_channel_t *out,
                              FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mesh_cmd_s *cmd = arg;

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      mesh_failed(cmd, status, err);
      return;
    }

  mesh_print_channel(out);
  mesh_end(cmd, OK);
}

/****************************************************************************
 * Name: mesh_done
 ****************************************************************************/

static void mesh_done(FAR struct pnut_mesh_client_s *client, int status,
                      FAR const pnut_mesh_reply_t *out,
                      FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mesh_cmd_s *cmd = arg;

  if (status != PNUT_STATUS_OK)
    {
      mesh_failed(cmd, status, err);
      return;
    }

  printf("%s\n", cmd->op == MESH_LEAVE ? "Left" :
         cmd->neighbours ? "Sent, to the nodes in range" :
         "Sent, across the mesh");
  mesh_end(cmd, OK);
}

/****************************************************************************
 * Name: mesh_identity_done
 ****************************************************************************/

static void mesh_identity_done(FAR struct pnut_mesh_client_s *client,
                               int status,
                               FAR const pnut_mesh_my_node_t *out,
                               FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mesh_cmd_s *cmd = arg;

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      mesh_failed(cmd, status, err);
      return;
    }

  if (out->identity != PNUT_MESH_MY_NODE_IDENTITY_READY)
    {
      printf("%s: %s\n", out->mesh, MESH_WORD(g_mesh_identities,
                                              out->identity));
      mesh_end(cmd, OK);
      return;
    }

  printf("%s: %s\n  ", out->mesh, out->id);
  outside_print(out->name, sizeof(out->name), NULL);
  printf(", written short %s\n  last told the whole mesh of itself: ",
         out->node);
  if (out->advert_mesh > 0)
    {
      mesh_print_time(out->advert_mesh);
      printf("\n");
    }
  else
    {
      printf("never\n");
    }

  mesh_end(cmd, OK);
}

/****************************************************************************
 * Name: mesh_info
 *
 * Description:
 *   The topic's last message, which a new reader gets at once: said, unless
 *   one was, or the time is up.
 *
 ****************************************************************************/

static void mesh_info(FAR struct pnut_mesh_info_reader_s *reader,
                      FAR const pnut_mesh_info_t *msg, FAR void *arg)
{
  FAR struct mesh_cmd_s *cmd = arg;

  if (cmd->timer == NULL)
    {
      return;
    }

  pnut_timer_cancel(cmd->module.loop, cmd->timer);
  cmd->timer = NULL;
  printf("%s: %s\n", msg->mesh[0] != '\0' ? msg->mesh : "No mesh",
         MESH_WORD(g_mesh_states, msg->state));
  if (msg->node[0] != '\0')
    {
      printf("The owner's node: %s\n", msg->node);
    }

  if (msg->mesh[0] != '\0')
    {
      printf("Nodes heard: %" PRIu32 "\n", msg->heard);
    }

  mesh_end(cmd, OK);
}

/****************************************************************************
 * Name: mesh_ask
 *
 * Description:
 *   The command's question, once connected.
 *
 ****************************************************************************/

static void mesh_ask(FAR struct mesh_cmd_s *cmd)
{
  union
  {
    pnut_mesh_node_request_t node;
    pnut_mesh_channels_request_t channels;
    pnut_mesh_remove_channel_request_t leave;
    pnut_mesh_advertise_request_t advert;
    pnut_mesh_my_node_request_t mine;
    pnut_mesh_new_identity_request_t new;
  } in;

  FAR struct pnut_mesh_client_s *client = &cmd->client;
  int ret;

  memset(&in, 0, sizeof(in));
  switch (cmd->op)
    {
      case MESH_NODE:
        strlcpy(in.node.mesh, cmd->mesh, sizeof(in.node.mesh));
        strlcpy(in.node.id, cmd->id, sizeof(in.node.id));
        ret = pnut_mesh_node(client, &in.node, 0, mesh_node_done, cmd);
        break;

      case MESH_CHANNELS:
        strlcpy(in.channels.mesh, cmd->mesh, sizeof(in.channels.mesh));
        ret = pnut_mesh_channels(client, &in.channels, 0,
                                 mesh_channels_done, cmd);
        break;

      case MESH_ADD:
        ret = pnut_mesh_add_channel(client, &cmd->add, MESH_ADD_MS,
                                    mesh_channel_done, cmd);
        explicit_bzero(&cmd->add, sizeof(cmd->add));
        break;

      case MESH_LEAVE:
        strlcpy(in.leave.mesh, cmd->mesh, sizeof(in.leave.mesh));
        strlcpy(in.leave.id, cmd->id, sizeof(in.leave.id));
        ret = pnut_mesh_remove_channel(client, &in.leave, MESH_LEAVE_MS,
                                       mesh_done, cmd);
        break;

      case MESH_ADVERT:
        strlcpy(in.advert.mesh, cmd->mesh, sizeof(in.advert.mesh));
        in.advert.neighbours = cmd->neighbours;
        ret = pnut_mesh_advertise(client, &in.advert, MESH_ADVERT_MS,
                                  mesh_done, cmd);
        break;

      case MESH_IDENTITY:
        strlcpy(in.mine.mesh, cmd->mesh, sizeof(in.mine.mesh));
        ret = pnut_mesh_my_node(client, &in.mine, 0, mesh_identity_done,
                                cmd);
        break;

      case MESH_NEW:
        strlcpy(in.new.mesh, cmd->mesh, sizeof(in.new.mesh));
        in.new.replace = cmd->replace;
        ret = pnut_mesh_new_identity(client, &in.new, MESH_IDENTITY_MS,
                                     mesh_identity_done, cmd);
        break;

      default:
        mesh_nodes(cmd, 0);
        return;
    }

  mesh_asked(cmd, ret);
}

/****************************************************************************
 * Name: mesh_state
 *
 * Description:
 *   Connected: ask, once; from here each call has a time of its own.  A
 *   connection lost in a call ends the call, as unavailable.
 *
 *   The topic is read only now, and in the time there was to connect: it
 *   has a last word also of a program that died.
 *
 ****************************************************************************/

static void mesh_state(FAR struct pnut_mesh_client_s *client,
                       bool connected, FAR void *arg)
{
  FAR struct mesh_cmd_s *cmd = arg;
  int ret;

  if (!connected || cmd->asked)
    {
      return;
    }

  cmd->asked = true;
  if (cmd->op == MESH_STATE)
    {
      ret = pnut_mesh_info_subscribe(cmd->module.loop, mesh_info, cmd,
                                     &cmd->reader);
      cmd->reading = ret >= 0;
      mesh_asked(cmd, ret);
      return;
    }

  pnut_timer_cancel(cmd->module.loop, cmd->timer);
  cmd->timer = NULL;
  mesh_ask(cmd);
}

/****************************************************************************
 * Name: mesh_timeout
 ****************************************************************************/

static void mesh_timeout(FAR struct pnut_loop_s *loop,
                         FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct mesh_cmd_s *cmd = arg;

  cmd->timer = NULL;
  fprintf(stderr, "mesh: the mesh program does not answer (is it "
          "running?)\n");
  mesh_end(cmd, -ETIMEDOUT);
}

/****************************************************************************
 * Name: mesh_start
 ****************************************************************************/

static int mesh_start(FAR struct pnut_module_s *module,
                      FAR struct pnut_loop_s *loop)
{
  FAR struct mesh_cmd_s *cmd = (FAR struct mesh_cmd_s *)module;
  int ret;

  ret = pnut_timer_start(loop, MESH_WAIT_MS, 0, mesh_timeout, cmd,
                         &cmd->timer);
  if (ret < 0)
    {
      fprintf(stderr, "mesh: no timer: %d\n", ret);
      return ret;
    }

  ret = pnut_mesh_connect(loop, MESH_SERVICE, mesh_state, cmd,
                          &cmd->client);
  cmd->open = ret >= 0;
  if (ret < 0)
    {
      fprintf(stderr, "mesh: cannot reach the mesh program: %d\n", ret);
      pnut_timer_cancel(loop, cmd->timer);
      cmd->timer = NULL;
      return ret;
    }

  return OK;
}

/****************************************************************************
 * Name: mesh_stop
 ****************************************************************************/

static void mesh_stop(FAR struct pnut_module_s *module,
                      FAR struct pnut_loop_s *loop)
{
  FAR struct mesh_cmd_s *cmd = (FAR struct mesh_cmd_s *)module;

  if (cmd->reading)
    {
      pnut_mesh_info_unsubscribe(&cmd->reader);
      cmd->reading = false;
    }

  if (cmd->open)
    {
      pnut_mesh_disconnect(&cmd->client);
      cmd->open = false;
    }

  if (cmd->timer != NULL)
    {
      pnut_timer_cancel(loop, cmd->timer);
      cmd->timer = NULL;
    }
}

/****************************************************************************
 * Name: mesh_copy
 *
 * Description:
 *   A word of the command's, kept.  One that is too long is refused, not
 *   cut, and not repeated: it may be a key.
 *
 ****************************************************************************/

static int mesh_copy(FAR char *out, size_t size, FAR const char *word,
                     FAR const char *what)
{
  if (strlcpy(out, word, size) >= size)
    {
      fprintf(stderr, "mesh: the %s is too long\n", what);
      return -E2BIG;
    }

  return OK;
}

/****************************************************************************
 * Name: mesh_add_args
 *
 * Description:
 *   A channel by its name and key; by its #name; else by a link, which the
 *   mesh's own program tells from anything else.
 *
 ****************************************************************************/

static int mesh_add_args(FAR struct mesh_cmd_s *cmd, int argc,
                         FAR char *argv[])
{
  int ret;

  strlcpy(cmd->add.mesh, cmd->mesh, sizeof(cmd->add.mesh));
  if (argc == 1 && argv[0][0] == '#')
    {
      return mesh_copy(cmd->add.name, sizeof(cmd->add.name), argv[0],
                       "name");
    }

  if (argc == 1)
    {
      return mesh_copy(cmd->add.link, sizeof(cmd->add.link), argv[0],
                       "link");
    }

  ret = mesh_copy(cmd->add.name, sizeof(cmd->add.name), argv[0], "name");
  if (ret < 0)
    {
      return ret;
    }

  return mesh_copy(cmd->add.key, sizeof(cmd->add.key), argv[1], "key");
}

/****************************************************************************
 * Name: mesh_identity_args
 ****************************************************************************/

static int mesh_identity_args(FAR struct mesh_cmd_s *cmd, int argc,
                              FAR char *argv[])
{
  cmd->op = MESH_IDENTITY;
  if (argc == 0)
    {
      return OK;
    }

  if (strcmp(argv[0], "new") != 0 ||
      (argc == 2 && strcmp(argv[1], "replace") != 0))
    {
      return -EINVAL;
    }

  if (cmd->mesh[0] == '\0')
    {
      fprintf(stderr, "mesh: name the mesh: mesh -m <mesh> identity new\n");
      return -EDESTADDRREQ;
    }

  cmd->op      = MESH_NEW;
  cmd->replace = argc == 2;
  return OK;
}

/****************************************************************************
 * Name: mesh_args
 *
 * Description:
 *   The command line, checked before anything is asked: -EINVAL for what
 *   is no form of the command, an empty word among it, another error once
 *   said why.
 *
 ****************************************************************************/

static int mesh_args(FAR struct mesh_cmd_s *cmd, int argc, FAR char *argv[])
{
  FAR const char *form;
  FAR char *end;
  uint64_t n;
  int ret;
  int i;

  if (argc == 1)
    {
      cmd->op = MESH_STATE;
      return OK;
    }

  for (i = 1; i < argc; i++)
    {
      if (argv[i][0] == '\0')
        {
          return -EINVAL;
        }
    }

  if (strcmp(argv[1], "-m") == 0)
    {
      if (argc < 4)
        {
          return -EINVAL;
        }

      ret = mesh_copy(cmd->mesh, sizeof(cmd->mesh), argv[2], "mesh's id");
      if (ret < 0)
        {
          return ret;
        }

      argc -= 2;
      argv += 2;
    }

  /* From here argv has the words after the form's first */

  form  = argv[1];
  argc -= 2;
  argv += 2;

  if (strcmp(form, "nodes") == 0 && argc <= 1)
    {
      cmd->op   = MESH_LIST;
      cmd->show = MESH_NODES;
      if (argc == 1)
        {
          n = strtoull(argv[0], &end, 10);
          if (*end != '\0' || n == 0 || n > UINT32_MAX)
            {
              return -EINVAL;
            }

          cmd->show = (uint32_t)n;
        }

      return OK;
    }

  if (strcmp(form, "node") == 0 && argc == 1)
    {
      cmd->op = MESH_NODE;
      return mesh_copy(cmd->id, sizeof(cmd->id), argv[0], "node's id");
    }

  if (strcmp(form, "channels") == 0 && argc == 0)
    {
      cmd->op = MESH_CHANNELS;
      return OK;
    }

  if (strcmp(form, "add") == 0 && (argc == 1 || argc == 2))
    {
      cmd->op = MESH_ADD;
      return mesh_add_args(cmd, argc, argv);
    }

  if (strcmp(form, "leave") == 0 && argc == 1)
    {
      cmd->op = MESH_LEAVE;
      return mesh_copy(cmd->id,
                       sizeof(((FAR pnut_mesh_channel_t *)0)->id), argv[0],
                       "channel's id");
    }

  if (strcmp(form, "advert") == 0 &&
      (argc == 0 || (argc == 1 && strcmp(argv[0], "near") == 0)))
    {
      cmd->op   = MESH_ADVERT;
      cmd->neighbours = argc == 1;
      return OK;
    }

  if (strcmp(form, "identity") == 0 && argc <= 2)
    {
      return mesh_identity_args(cmd, argc, argv);
    }

  return -EINVAL;
}

/****************************************************************************
 * Name: mesh_free
 ****************************************************************************/

static void mesh_free(FAR struct mesh_cmd_s *cmd)
{
  explicit_bzero(cmd, sizeof(*cmd));
  free(cmd);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct pnut_loop_config_s config;
  FAR struct mesh_cmd_s *cmd;
  FAR struct pnut_loop_s *loop;
  int ret;
  int i;

  /* The client holds a page of nodes, 3 KB: not for the stack */

  cmd = calloc(1, sizeof(*cmd));
  if (cmd == NULL)
    {
      fprintf(stderr, "mesh: no memory\n");
      return EXIT_FAILURE;
    }

  ret = mesh_args(cmd, argc, argv);

  /* Any word may be a key, in a line mistyped too, and all that is needed
   * of them was copied
   */

  for (i = 1; i < argc; i++)
    {
      explicit_bzero(argv[i], strlen(argv[i]));
    }

  if (ret < 0)
    {
      if (ret == -EINVAL)
        {
          mesh_usage();
        }

      mesh_free(cmd);
      return EXIT_FAILURE;
    }

  cmd->module.name  = "mesh";
  cmd->module.start = mesh_start;
  cmd->module.stop  = mesh_stop;

  /* One connection and the topic, the connection's timer and the
   * command's, no workers, and nothing for NxInit
   */

  pnut_loop_defaults(&config);
  config.name    = "mesh";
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
      fprintf(stderr, "mesh: no loop: %d\n", ret);
      mesh_free(cmd);
      return EXIT_FAILURE;
    }

  ret = pnut_module_add(loop, &cmd->module);
  if (ret >= 0)
    {
      ret = pnut_loop_run(loop);
    }

  pnut_loop_destroy(loop);
  mesh_free(cmd);
  return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
