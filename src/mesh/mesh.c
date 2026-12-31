/****************************************************************************
 * pnut-os/src/mesh/mesh.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The mesh layer (RFC 0039), between the programs that speak a LoRa mesh on
 * the air and Messages: what joins the parts of it (mesh.h).
 *
 * It is ready as soon as its loop runs, before it has reached anybody: the
 * firmware on trial after an update is confirmed only once every program is
 * ready (RFC 0013), and must not wait for a mesh.  For the same reason a
 * part that cannot start does not end the program: the rest runs without
 * it, and the log says so.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>
#include <sys/stat.h>

#include <pnut/crypto.h>
#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/node.h>

#include "mesh.h"
#include "mesh_answers.h"
#include "mesh_choice.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MESH_CODE(name)      PNUT_MESH_PROVIDER_ERROR_CODE_##name
#define MESH_IDENTITY(name)  PNUT_MESH_MY_NODE_IDENTITY_##name

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint64_t mesh_now(FAR struct mesh_s *mesh)
{
  return mesh_nets_when(&mesh->nets).ms;
}

/****************************************************************************
 * Name: mesh_say, mesh_say_last
 *
 * Description:
 *   The topic mesh: the mesh that is on, if anything of it is other than was
 *   said last, and not sooner than MESH_TOPIC_MS after that.
 *
 *   As the program stops, at once: nobody is on.  A topic keeps its last
 *   word, and whoever reads it later would take the mesh for running.
 *
 ****************************************************************************/

static void mesh_say(FAR struct mesh_s *mesh);

static void mesh_publish(FAR struct mesh_s *mesh,
                         FAR const pnut_mesh_info_t *info)
{
  int ret = pnut_mesh_info_publish(mesh->topic, info);

  if (ret < 0)
    {
      pnut_log(&mesh->module, PNUT_LOG_WARNING,
               "The mesh topic was not published: %d", ret);
    }
}

static void mesh_say_later(FAR struct pnut_loop_s *loop,
                           FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct mesh_s *mesh = arg;

  mesh->timer = NULL;
  mesh_say(mesh);
}

static void mesh_say(FAR struct mesh_s *mesh)
{
  FAR struct mesh_net_s *on = mesh->on;
  pnut_mesh_info_t info;
  uint64_t now = mesh_now(mesh);
  uint64_t passed = now - mesh->said_ms;
  int ret;

  if (mesh->topic == NULL)
    {
      return;
    }

  memset(&info, 0, sizeof(info));
  info.state   = (pnut_mesh_info_state_t)mesh->state;
  info.changes = mesh->changes;
  if (on != NULL)
    {
      strlcpy(info.mesh, on->about.mesh, sizeof(info.mesh));
      info.heard = on->loaded ? mesh_nodes_count_heard(&on->nodes) : 0;
      if (mesh_identity(mesh, on) == MESH_IDENTITY(READY))
        {
          strlcpy(info.node, on->about.node, sizeof(info.node));
        }
    }

  if (mesh->timer != NULL ||
      (mesh->saying && memcmp(&info, &mesh->said, sizeof(info)) == 0))
    {
      return;
    }

  if (mesh->saying && passed < mesh->config.topic)
    {
      ret = pnut_timer_start(mesh->module.loop,
                             (uint32_t)(mesh->config.topic - passed), 0,
                             mesh_say_later, mesh, &mesh->timer);
      if (ret >= 0)
        {
          return;
        }

      mesh->timer = NULL;         /* Then sooner, not never */
    }

  memcpy(&mesh->said, &info, sizeof(info));
  mesh->said_ms = now;
  mesh->saying  = true;
  mesh_publish(mesh, &info);
}

static void mesh_say_last(FAR struct mesh_s *mesh)
{
  pnut_mesh_info_t info;

  memset(&info, 0, sizeof(info));
  info.state   = PNUT_MESH_INFO_STATE_STARTING;
  info.changes = mesh->changes;
  mesh_publish(mesh, &info);
}

/****************************************************************************
 * Name: mesh_unsent
 *
 * Description:
 *   A provider drops the adverts that the owner ordered by hand, and reports
 *   none of them, as it is told to stop and as the owner has a new identity.
 *   Whoever waits for one hears it from here, in the provider's stead, and
 *   its order's place is free again.
 *
 ****************************************************************************/

static void mesh_unsent(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net)
{
  FAR const struct mesh_order_s *order;
  pnut_mesh_provider_report_request_t report;

  memset(&report, 0, sizeof(report));
  report.result = PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_FAILED;
  report.reason = PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_NOT_ALLOWED;
  while ((order = mesh_orders_of(mesh, net,
                                 PNUT_MESH_PROVIDER_ORDER_ADVERTISE_TAG)) !=
         NULL)
    {
      report.order = order->number;
      mesh_orders_report(mesh, net, &report);
    }
}

/****************************************************************************
 * Name: mesh_told
 *
 * Description:
 *   What follows for a mesh, done: its provider ordered to run or to stop
 *   first, then Messages told, then its texts taken, once there is somebody
 *   to give them to.  The Take stays from then on until its provider goes,
 *   or the owner has a new identity: Messages hands nothing to a mesh that
 *   is not ready.
 *
 ****************************************************************************/

static void mesh_told(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net,
                      FAR const struct mesh_told_s *told)
{
  static const char *const names[] =
  {
    [PNUT_MESSAGES_TRANSPORT_STATE_READY]   = "ready",
    [PNUT_MESSAGES_TRANSPORT_STATE_WAITING] = "waiting",
    [PNUT_MESSAGES_TRANSPORT_STATE_QUIET]   = "quiet"
  };

  FAR const char *id = net->about.mesh;
  bool ran = net->runs;

  if (told->run)
    {
      net->runs = mesh_link_run(&mesh->link, id) == 0;
    }
  else
    {
      net->runs = false;
      mesh_link_stop(&mesh->link, id);
      if (ran)
        {
          mesh_unsent(mesh, net);
        }
    }

  if (!net->described)
    {
      mesh_describe(mesh, net);
    }

  if (!net->described)
    {
      return;
    }

  if (net->state != told->state + 1)
    {
      net->state = told->state + 1;
      pnut_log(&mesh->module, PNUT_LOG_INFO, "%s: %s%s%s", id,
               names[told->state], told->reason[0] != '\0' ? ", " : "",
               told->reason);
    }

  mesh_carry_state(&mesh->carry, id, told->state, told->reason);
  if (told->state == PNUT_MESSAGES_TRANSPORT_STATE_READY)
    {
      mesh_carry_take(&mesh->carry, id, net->texts);
    }
}

/****************************************************************************
 * Name: mesh_follow
 *
 * Description:
 *   Something of what is known changed: what follows from it all, for every
 *   mesh (mesh_choice.h) and for the topic.  Those that are not to run go
 *   first, so that of two one has stopped before the other runs.
 *
 ****************************************************************************/

static void mesh_follow(FAR struct mesh_s *mesh)
{
  FAR struct mesh_nets_s *nets = &mesh->nets;
  FAR struct mesh_net_s *net;
  struct mesh_side_s sides[MESH_NETS_MAX];
  struct mesh_known_s known;
  struct mesh_told_s told;
  uint8_t file = mesh_keys_state(&mesh->keys);
  int identity;
  int run;
  int i;

  memset(&known, 0, sizeof(known));
  known.choice   = mesh->radio.chosen ? mesh->radio.choice : NULL;
  known.holder   = mesh->radio.holder;
  known.region   = mesh->radio.region;
  known.airplane = mesh->radio.airplane;
  known.keys     = file == MESH_KEYFILE_LOST ? MESH_KEYS_LOST :
                   file == MESH_KEYFILE_NEWER ? MESH_KEYS_NEWER :
                                                MESH_KEYS_KNOWN;
  known.sure     = mesh->radio.chosen && file != MESH_KEYFILE_UNREAD &&
                   nets->known;

  memset(sides, 0, sizeof(sides));
  for (i = 0; i < nets->count; i++)
    {
      net               = nets->nets[i];
      identity          = mesh_identity(mesh, net);
      sides[i].id       = net->about.mesh;
      sides[i].network  = net->about.network;
      sides[i].attached = mesh_link_attached(&mesh->link, net->about.mesh);
      sides[i].identity = identity == MESH_IDENTITY(READY);
      sides[i].lost     = identity == MESH_IDENTITY(LOST);
    }

  /* That LoRa is off, or goes to a program that is no mesh, holds whatever
   * Radio says: on a device without a LoRa radio it never says more
   */

  mesh->on    = mesh->radio.chosen ? mesh_nets_find(nets, known.choice) :
                                     NULL;
  known.sure  = known.sure && (mesh->radio.known || mesh->on == NULL);
  mesh->state = mesh_choice_topic(&known, sides, nets->count);
  for (run = 0; run < 2; run++)
    {
      for (i = 0; i < nets->count; i++)
        {
          mesh_choice(&known, sides, nets->count, i, &told);
          if (told.run == (run != 0))
            {
              mesh_told(mesh, nets->nets[i], &told);
            }
        }
    }

  mesh_say(mesh);
}

/* Whether a mesh has a channel */

static bool mesh_has(FAR const struct mesh_net_s *net, FAR const char *id)
{
  int i;

  for (i = 0; i < net->about.channels_count &&
       strcmp(net->about.channels[i].id, id) != 0; i++)
    {
    }

  return i < net->about.channels_count;
}

/****************************************************************************
 * Name: mesh_on_known, mesh_on_loaded, mesh_on_finished
 *
 * Description:
 *   The meshes there were are read (mesh_nets.h); one's nodes are, and take
 *   the contacts' marks from now on; and all is written before the program
 *   stops.
 *
 ****************************************************************************/

static void mesh_on_known(FAR void *arg)
{
  FAR struct mesh_s *mesh = arg;
  int i;

  for (i = 0; i < mesh->nets.count; i++)
    {
      mesh_sweep(mesh, mesh->nets.nets[i]);
    }

  mesh_follow(mesh);
}

static void mesh_on_loaded(FAR void *arg, FAR struct mesh_net_s *net)
{
  FAR struct mesh_s *mesh = arg;

  mesh_contacts_mesh(&mesh->contacts, net->about.mesh);
  mesh_say(mesh);
}

static void mesh_on_finished(FAR void *arg)
{
  FAR struct mesh_s *mesh = arg;

  pnut_module_finished(&mesh->module);
}

static const struct mesh_nets_ops_s g_mesh_nets_ops =
{
  .known    = mesh_on_known,
  .loaded   = mesh_on_loaded,
  .finished = mesh_on_finished
};

/****************************************************************************
 * Name: mesh_on_radio, mesh_on_contacts
 *
 * Description:
 *   The owner's choice, or what Radio says, changed; the contacts' nodes on
 *   a mesh did, which are asked for once its table is loaded
 *   (mesh_on_loaded()).
 *
 ****************************************************************************/

static void mesh_on_radio(FAR void *arg)
{
  mesh_follow(arg);
}

static void mesh_on_contacts(FAR void *arg, FAR const char *id,
                             FAR const char (*ids)[PNUT_NODE_ID_MAX],
                             size_t count)
{
  FAR struct mesh_s *mesh = arg;
  FAR struct mesh_net_s *net = mesh_nets_find(&mesh->nets, id);
  struct mesh_when_s when = mesh_nets_when(&mesh->nets);

  if (net != NULL &&
      mesh_nodes_contacts(&net->nodes, ids, count, &when) != 0)
    {
      mesh_nets_heard(net);
      mesh_link_nodes_changed(&mesh->link, id);
      mesh_changed(mesh);
    }
}

/****************************************************************************
 * Name: mesh_unowned, mesh_on_keys, mesh_on_saved
 *
 * Description:
 *   The owner's node on a mesh is not known (any more).  When it last told
 *   the mesh of itself stays, since its provider goes by that for the next
 *   advert, but is marked as the time of a node before.
 *
 *   The keys' file is known, or one that was lost was written over: the
 *   other meshes' keys were in it, and their owner's nodes are gone with
 *   them, so that each says that it has none, not that it lost one; and so
 *   are the channels whose key it had.  That is written at once: after a
 *   restart nothing else tells the two apart.
 *
 *   A key is on the flash, or cannot be.  With a new identity all that was
 *   under way for the old one is over: closed first, so that no text is
 *   ordered before its provider has the answer, and taken again after.
 *
 ****************************************************************************/

static void mesh_unowned(FAR struct mesh_net_s *net)
{
  net->about.id[0]   = '\0';
  net->about.node[0] = '\0';
  net->about.name[0] = '\0';
  net->about.advert_before = net->about.advert_mesh;
  mesh_nets_changed(net);
}

static void mesh_unkeyed(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net)
{
  FAR pnut_mesh_about_record_t *about = &net->about;
  bool gone = about->id[0] != '\0' &&
              mesh_keys_find(&mesh->keys, about->mesh, NULL) == NULL;
  int kept = 0;
  int i;

  if (gone)
    {
      mesh_unowned(net);
    }

  for (i = 0; i < about->channels_count; i++)
    {
      if (about->channels[i].kind == PNUT_MESH_CHANNEL_KIND_PUBLIC ||
          mesh_keys_find(&mesh->keys, about->mesh,
                         about->channels[i].id) != NULL)
        {
          about->channels[kept++] = about->channels[i];
        }
    }

  if (kept != about->channels_count)
    {
      about->channels_count = kept;
      mesh_describe(mesh, net);
      gone = true;
    }

  if (gone)
    {
      mesh_nets_now(net);
    }
}

static void mesh_on_keys(FAR void *arg, uint8_t state, int why)
{
  FAR struct mesh_s *mesh = arg;
  bool over = mesh->lost && state == MESH_KEYFILE_KNOWN;
  int i;

  mesh->lost = state == MESH_KEYFILE_LOST;
  for (i = 0; i < mesh->nets.count; i++)
    {
      if (over)
        {
          mesh_unkeyed(mesh, mesh->nets.nets[i]);
        }

      mesh_sweep(mesh, mesh->nets.nets[i]);
    }

  mesh_follow(mesh);
}

static void mesh_on_saved(FAR void *arg,
                          FAR const struct pnut_request_s *req,
                          FAR const char *id, FAR const char *channel,
                          int ret)
{
  FAR struct mesh_s *mesh = arg;
  FAR struct mesh_net_s *net = mesh_nets_find(&mesh->nets, id);
  bool renewed = channel[0] == '\0' && ret == 0;

  net->saving--;
  if (renewed)
    {
      pnut_log(&mesh->module, PNUT_LOG_INFO,
               "%s: the owner has a new identity", id);
      mesh_calls_renewed(mesh, net);
      mesh_unowned(net);
      mesh_carry_close(&mesh->carry, id);
    }

  mesh_link_answer(&mesh->link, req,
                   ret == 0 ? MESH_CODE(NONE) : MESH_CODE(STORE));
  if (renewed)
    {
      mesh_unsent(mesh, net);
      mesh->changes++;
      mesh_follow(mesh);
    }
  else
    {
      mesh_sweep(mesh, net);      /* Whoever ordered it may have gone */
    }
}

static const struct mesh_keys_ops_s g_mesh_keys_ops =
{
  .state = mesh_on_keys,
  .saved = mesh_on_saved
};

/****************************************************************************
 * Name: mesh_on_send, mesh_on_give_up, mesh_on_stored, mesh_on_closed
 *
 * Description:
 *   Messages' side (mesh_carry.h): a text of the owner's ordered; an order
 *   given up, unless the order to stop said the same; what became of a text
 *   that came, told its provider.  A node that the owner wrote to, or that
 *   wrote to them, is talked with from then on.
 *
 ****************************************************************************/

static uint32_t mesh_on_send(FAR void *arg, FAR const char *id,
                             FAR const pnut_messages_queued_t *text)
{
  FAR struct mesh_s *mesh = arg;
  FAR struct mesh_net_s *net = mesh_nets_find(&mesh->nets, id);
  struct mesh_when_s when = mesh_nets_when(&mesh->nets);
  char node[PNUT_NODE_ID_MAX];
  FAR const char *peer = text->peer;
  uint32_t order = 0;
  int ret;

  if (!text->group)
    {
      if (pnut_node_id(id, text->peer, node, sizeof(node)) < 0)
        {
          /* Whoever wrote it mistyped the peer: nothing is wrong here */

          pnut_log(&mesh->module, PNUT_LOG_INFO,
                   "%s: a text to what is no node's id", id);
          return 0;
        }

      peer = node;
    }

  ret = mesh_link_text(&mesh->link, id, peer, text->group, text->text,
                       &order);
  if (ret < 0)
    {
      pnut_log(&mesh->module, PNUT_LOG_WARNING,
               "A text cannot be ordered of %s: %d", id, ret);
      return 0;
    }

  if (!text->group)
    {
      mesh_noted(mesh, net, mesh_nodes_talked(&net->nodes, node, &when));
    }

  return order;
}

static void mesh_on_give_up(FAR void *arg, FAR const char *id,
                            uint32_t order)
{
  FAR struct mesh_s *mesh = arg;

  if (mesh_nets_find(&mesh->nets, id)->runs)
    {
      mesh_link_give_up(&mesh->link, id, order);
    }
}

static void
mesh_on_stored(FAR void *arg, FAR const char *id,
               FAR const pnut_mesh_provider_received_request_t *text,
               uint32_t number, bool kept)
{
  FAR struct mesh_s *mesh = arg;
  FAR struct mesh_net_s *net = mesh_nets_find(&mesh->nets, id);
  struct mesh_when_s when = mesh_nets_when(&mesh->nets);
  pnut_mesh_provider_heard_request_t heard;

  if (kept && !text->group)
    {
      memset(&heard, 0, sizeof(heard));
      strlcpy(heard.id, text->peer, sizeof(heard.id));
      heard.has_hops     = text->has_hops;
      heard.hops         = text->hops;
      heard.has_rssi_dbm = text->has_rssi_dbm;
      heard.rssi_dbm     = text->rssi_dbm;
      heard.has_snr_cdb  = text->has_snr_cdb;
      heard.snr_cdb      = text->snr_cdb;
      mesh_noted(mesh, net, mesh_nodes_wrote(&net->nodes, &heard, &when));
    }

  mesh_link_stored(&mesh->link, id, text->key, kept);
}

static void mesh_on_closed(FAR void *arg, FAR const char *id)
{
  /* Nothing waits for it: the next Take opens after it by itself */
}

static const struct mesh_carry_ops_s g_mesh_carry_ops =
{
  .send    = mesh_on_send,
  .give_up = mesh_on_give_up,
  .stored  = mesh_on_stored,
  .closed  = mesh_on_closed
};

/****************************************************************************
 * Name: mesh_on_who, mesh_on_may
 *
 * Description:
 *   A provider attaches (mesh_link.h): who it is; and whether its files and
 *   the keys are there to answer it from, and are its own.  One not known
 *   before is known from here on: its files are asked for first, as they may
 *   be there without the record that says whose they are.
 *
 ****************************************************************************/

static void mesh_on_caller(FAR void *arg,
                           FAR const struct pnut_request_s *req,
                           FAR const void *in,
                           FAR const struct mesh_caller_s *caller)
{
  FAR struct mesh_s *mesh = arg;

  mesh_link_told(&mesh->link, req, in,
                 caller != NULL ? caller->program : NULL,
                 caller != NULL && caller->permitted);
}

static int mesh_on_who(FAR void *arg, FAR const struct pnut_request_s *req,
                       FAR const char *permission, FAR const void *in,
                       size_t len)
{
  FAR struct mesh_s *mesh = arg;

  return mesh_who_ask(&mesh->who, req, permission, in, len, mesh_on_caller,
                      mesh);
}

static int mesh_new(FAR struct mesh_s *mesh, FAR const char *id)
{
  FAR struct mesh_net_s *net;
  FAR pnut_mesh_channel_t *channel;
  FAR const char *key;
  int ret;
  int i;

  ret = mesh_nets_add(&mesh->nets, id, &net);
  if (ret < 0)
    {
      return ret;
    }

  /* A record that was lost: its channels by their keys */

  for (i = 0; i < MESH_CARRY_CHANNELS &&
       (key = mesh_keys_channel(&mesh->keys, id, i)) != NULL; i++)
    {
      channel       = &net->about.channels[net->about.channels_count++];
      channel->kind = PNUT_MESH_CHANNEL_KIND_PRIVATE;
      strlcpy(channel->id, key, sizeof(channel->id));
    }

  return 0;
}

static pnut_mesh_provider_error_code_t mesh_on_may(FAR void *arg,
                                                   FAR const char *id)
{
  FAR struct mesh_s *mesh = arg;
  FAR struct mesh_net_s *net;
  int ret;

  if (!mesh->nets.known ||
      mesh_keys_state(&mesh->keys) == MESH_KEYFILE_UNREAD)
    {
      return MESH_CODE(NOT_YET);
    }

  net = mesh_nets_find(&mesh->nets, id);
  if (net == NULL)
    {
      ret = mesh_new(mesh, id);
      if (ret < 0)
        {
          pnut_log(&mesh->module, PNUT_LOG_ERROR, "%s cannot be a mesh: %d",
                   id, ret);
        }

      return ret == -EEXIST || ret == -ENOSPC ? MESH_CODE(BAD_ID) :
                                                MESH_CODE(NOT_YET);
    }

  return net->loaded && net->saving == 0 && net->list == NULL ?
         MESH_CODE(NONE) : MESH_CODE(NOT_YET);
}

/****************************************************************************
 * Name: mesh_on_came, mesh_on_gone
 *
 * Description:
 *   A provider attached: what it is, in place of what it was, and Start.
 *
 *   It went: the mesh waits, and its texts are closed.  Then whoever waits
 *   for an order of it hears that.
 *
 ****************************************************************************/

static void
mesh_on_came(FAR void *arg,
             FAR const pnut_mesh_provider_attach_request_t *in,
             FAR pnut_mesh_provider_start_t *start)
{
  FAR struct mesh_s *mesh = arg;
  FAR struct mesh_net_s *net = mesh_nets_find(&mesh->nets, in->id);
  FAR pnut_mesh_about_record_t *about = &net->about;
  FAR const struct pnut_key_s *key;

  memcpy(&mesh->about, about, sizeof(*about));
  memset(about->network, 0, sizeof(about->network));
  memset(about->tag, 0, sizeof(about->tag));
  strlcpy(about->network, in->network, sizeof(about->network));
  strlcpy(about->tag, in->tag, sizeof(about->tag));
  about->direct_max     = in->has_direct ? in->direct.max : 0;
  about->direct_receipt = in->has_direct ? in->direct.receipt : 0;
  about->group_receipt  = in->has_group ? in->group.receipt : 0;
  about->channels_max   = in->channels;
  net->texts            = (uint8_t)in->texts;
  net->group_max        = in->has_group ? (uint8_t)in->group.max : 0;

  /* With an identity it tells its node next, and with it how much room the
   * node's name leaves in a channel's text: until then, as it was
   */

  key = mesh_keys_find(&mesh->keys, in->id, NULL);
  if (key == NULL || about->group_max == 0 ||
      about->group_max > net->group_max)
    {
      about->group_max = net->group_max;
    }

  if (key != NULL)
    {
      start->identity.size = key->len;
      memcpy(start->identity.bytes, key->data, key->len);
    }

  strlcpy(start->name, about->own_name, sizeof(start->name));
  start->advert_last = about->advert_last;
  start->advert_mesh = about->advert_mesh;
  start->text_last   = about->text_last;

  if (memcmp(&mesh->about, about, sizeof(*about)) != 0)
    {
      mesh_nets_changed(net);
      mesh_describe(mesh, net);
    }

  mesh_follow(mesh);
}

static void mesh_went(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net)
{
  uint64_t now = mesh_now(mesh);
  uint64_t oldest;

  net->gone[net->oldest] = now;
  net->oldest = (net->oldest + 1) % MESH_NETS_GONE;
  oldest      = net->gone[net->oldest];
  if (oldest != 0 && now - oldest <= MESH_GONE_MS &&
      (net->warned == 0 || now - net->warned > MESH_GONE_MS))
    {
      net->warned = now;
      pnut_log(&mesh->module, PNUT_LOG_WARNING,
               "%s went %d times in ten minutes", net->about.mesh,
               MESH_NETS_GONE);
    }
}

static void mesh_on_gone(FAR void *arg, FAR const char *id)
{
  FAR struct mesh_s *mesh = arg;
  FAR struct mesh_net_s *net = mesh_nets_find(&mesh->nets, id);

  mesh_went(mesh, net);
  mesh_follow(mesh);
  mesh_carry_close(&mesh->carry, id);
  mesh_orders_gone(mesh, net);
}

static const struct mesh_link_ops_s g_mesh_link_ops =
{
  .who            = mesh_on_who,
  .may            = mesh_on_may,
  .came           = mesh_on_came,
  .gone           = mesh_on_gone,
  .own_node       = mesh_answers_own_node,
  .known_channels = mesh_answers_known_channels,
  .known_nodes    = mesh_answers_known_nodes,
  .heard          = mesh_answers_heard,
  .received       = mesh_answers_received,
  .report         = mesh_answers_report,
  .keys           = mesh_answers_keys,
  .channels       = mesh_answers_channels
};

/****************************************************************************
 * Name: mesh_open, mesh_close
 *
 * Description:
 *   Every part of the layer; and its end, those who ask before those they
 *   ask for.
 *
 ****************************************************************************/

static void mesh_part(FAR struct mesh_s *mesh, FAR const char *what, int ret)
{
  if (ret < 0)
    {
      pnut_log(&mesh->module, PNUT_LOG_ERROR, "Without %s: %d", what, ret);
    }
}

static void mesh_open(FAR struct mesh_s *mesh)
{
  FAR struct pnut_module_s *module = &mesh->module;
  FAR const struct mesh_config_s *config = &mesh->config;
  struct mesh_nets_config_s nets;
  struct mesh_keys_config_s keys;
  struct mesh_carry_config_s carry;
  struct mesh_contacts_config_s contacts;
  struct mesh_radio_config_s radio;
  int ret;

  ret = pnut_mesh_info_advertise(module->loop, &mesh->topic);
  if (ret < 0)
    {
      mesh->topic = NULL;
    }

  mesh_part(mesh, "its topic", ret);

  memset(&nets, 0, sizeof(nets));
  nets.dir   = config->dir;
  nets.nodes = config->nodes;
  nets.ops   = &g_mesh_nets_ops;
  nets.arg   = mesh;
  nets.now   = config->now;
  nets.soon  = config->soon;
  nets.retry = config->retry;
  mesh_nets_start(&mesh->nets, module, &nets);

  mesh_part(mesh, "Service states: no provider attaches",
            mesh_who_open(&mesh->who, module->loop, MESH_SERVICES));

  memset(&keys, 0, sizeof(keys));
  keys.dir   = config->dir;
  keys.ops   = &g_mesh_keys_ops;
  keys.arg   = mesh;
  keys.retry = config->retry;
  mesh_part(mesh, "the owner's keys: no mesh runs",
            mesh_keys_start(&mesh->keys, module, &keys));

  memset(&carry, 0, sizeof(carry));
  carry.ops = &g_mesh_carry_ops;
  carry.arg = mesh;
  mesh_part(mesh, "Messages",
            mesh_carry_start(&mesh->carry, module, &carry));

  memset(&contacts, 0, sizeof(contacts));
  contacts.service = MESH_CONTACTS;
  contacts.max     = config->nodes;
  contacts.nodes   = mesh_on_contacts;
  contacts.arg     = mesh;
  contacts.settle  = config->settle;
  mesh_part(mesh, "the contacts' nodes",
            mesh_contacts_start(&mesh->contacts, module, &contacts));

  memset(&radio, 0, sizeof(radio));
  radio.settings = MESH_SETTINGS;
  radio.changed  = mesh_on_radio;
  radio.arg      = mesh;
  radio.retry    = config->retry;
  mesh_part(mesh, "the owner's choice: no mesh runs",
            mesh_radio_start(&mesh->radio, module, &radio));
}

static void mesh_close(FAR struct mesh_s *mesh)
{
  mesh_calls_stop(mesh);
  mesh_who_close(&mesh->who);
  mesh_radio_stop(&mesh->radio);
  mesh_contacts_stop(&mesh->contacts);
  mesh_carry_stop(&mesh->carry);
  mesh_keys_stop(&mesh->keys);
  mesh_nets_stop(&mesh->nets);
  mesh_link_close(&mesh->link);
  if (mesh->serving)
    {
      pnut_mesh_close(&mesh->server);
      mesh->serving = false;
    }

  if (mesh->timer != NULL)
    {
      pnut_timer_cancel(mesh->module.loop, mesh->timer);
      mesh->timer = NULL;
    }

  if (mesh->topic != NULL)
    {
      mesh_say_last(mesh);
      pnut_topic_unadvertise(mesh->topic);
      mesh->topic = NULL;
    }
}

/****************************************************************************
 * Name: mesh_start, mesh_finish, mesh_stop
 ****************************************************************************/

static int mesh_start(FAR struct pnut_module_s *module,
                      FAR struct pnut_loop_s *loop)
{
  FAR struct mesh_s *mesh = (FAR struct mesh_s *)module;
  struct mesh_link_config_s link;
  int ret;

  /* Without the folder every save fails, which is no reason not to start
   * (above)
   */

  if (mkdir(mesh->config.dir, 0700) < 0 && errno != EEXIST)
    {
      pnut_log(module, PNUT_LOG_ERROR, "Cannot make %s: %d",
               mesh->config.dir, -errno);
    }

  ret = pnut_mesh_serve(loop, MESH_SERVICE, MESH_CONNS, &g_mesh_calls,
                        mesh, &mesh->server);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_ERROR, "Cannot serve: %d", ret);
      return ret;
    }

  mesh->serving = true;

  memset(&link, 0, sizeof(link));
  link.service   = MESH_PROVIDER;
  link.conns     = MESH_PROVIDER_CONNS;
  link.percaller = mesh->config.percaller;
  link.ops       = &g_mesh_link_ops;
  link.arg       = mesh;
  ret = mesh_link_open(&mesh->link, module, &link);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_ERROR, "Cannot serve the providers: %d",
               ret);
      mesh_close(mesh);
      return ret;
    }

  mesh_open(mesh);
  mesh->state = PNUT_MESH_INFO_STATE_STARTING;
  mesh_say(mesh);
  pnut_module_ready(module);
  return OK;
}

static int mesh_finish(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct mesh_s *mesh = (FAR struct mesh_s *)module;

  return mesh_nets_finish(&mesh->nets);
}

static void mesh_stop(FAR struct pnut_module_s *module,
                      FAR struct pnut_loop_s *loop)
{
  mesh_close((FAR struct mesh_s *)module);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_init, mesh_deinit
 ****************************************************************************/

void mesh_init(FAR struct mesh_s *mesh,
               FAR const struct mesh_config_s *config)
{
  memset(mesh, 0, sizeof(*mesh));
  mesh->config        = *config;
  mesh->module.name   = "mesh";
  mesh->module.start  = mesh_start;
  mesh->module.finish = mesh_finish;
  mesh->module.stop   = mesh_stop;
  if (mesh->config.topic == 0)
    {
      mesh->config.topic = MESH_TOPIC_MS;
    }
}

void mesh_deinit(FAR struct mesh_s *mesh)
{
  mesh_nets_deinit(&mesh->nets);
  mesh_keys_deinit(&mesh->keys);
}

/****************************************************************************
 * Name: mesh_named
 ****************************************************************************/

FAR struct mesh_net_s *mesh_named(FAR struct mesh_s *mesh,
                                  FAR const char *id)
{
  return id[0] == '\0' ? mesh->on : mesh_nets_find(&mesh->nets, id);
}

/****************************************************************************
 * Name: mesh_identity
 ****************************************************************************/

int mesh_identity(FAR struct mesh_s *mesh, FAR const struct mesh_net_s *net)
{
  switch (mesh_keys_state(&mesh->keys))
    {
      case MESH_KEYFILE_UNREAD:
        return -EAGAIN;

      case MESH_KEYFILE_LOST:
        return MESH_IDENTITY(LOST);

      case MESH_KEYFILE_NEWER:
        return MESH_IDENTITY(NEWER);

      default:
        return mesh_keys_find(&mesh->keys, net->about.mesh, NULL) != NULL ?
               MESH_IDENTITY(READY) :
               net->about.id[0] != '\0' ? MESH_IDENTITY(LOST) :
                                          MESH_IDENTITY(NONE);
    }
}

/****************************************************************************
 * Name: mesh_describe
 *
 * Description:
 *   A mesh as Messages is to know it, once its provider said what it is, and
 *   once there is a LoRa radio.  Channels known from their keys alone are
 *   left out: they have no name, and told so, a #name's conversation would
 *   no longer say that anyone may read it.
 *
 ****************************************************************************/

void mesh_describe(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net)
{
  int ret;

  if (!mesh->radio.there || net->about.network[0] == '\0')
    {
      return;
    }

  memcpy(&mesh->about, &net->about, sizeof(mesh->about));
  if (!net->listed)
    {
      mesh->about.channels_count = 0;
    }

  ret = mesh_carry_describe(&mesh->carry, &mesh->about);
  net->described = ret >= 0;
  if (ret < 0)
    {
      pnut_log(&mesh->module, PNUT_LOG_ERROR,
               "%s cannot be a transport of Messages: %d", net->about.mesh,
               ret);
    }
}

/****************************************************************************
 * Name: mesh_sweep
 *
 * Description:
 *   What a channel left in the keys that was being added as its provider
 *   went, or as the flash failed.  Only by a list that its provider told:
 *   one guessed from the keys, or on its way to the flash, says nothing of
 *   them.
 *
 ****************************************************************************/

void mesh_sweep(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net)
{
  FAR const char *mine = net->about.mesh;
  FAR const char *id;
  char gone[MESH_KEYS_CHANNEL_MAX];
  int i = 0;

  if (!net->listed || net->list != NULL ||
      mesh_orders_of(mesh, net, PNUT_MESH_PROVIDER_ORDER_ADD_CHANNEL_TAG) !=
      NULL)
    {
      return;
    }

  while ((id = mesh_keys_channel(&mesh->keys, mine, i)) != NULL)
    {
      strlcpy(gone, id, sizeof(gone));
      if (mesh_has(net, gone) ||
          mesh_keys_remove(&mesh->keys, mine, gone) < 0)
        {
          i++;
        }
    }
}

/****************************************************************************
 * Name: mesh_noted, mesh_changed
 ****************************************************************************/

void mesh_noted(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net,
                int changed)
{
  if (changed >= 0)
    {
      mesh_nets_heard(net);
    }

  if (changed > 0)
    {
      mesh_changed(mesh);
    }
}

void mesh_changed(FAR struct mesh_s *mesh)
{
  mesh->changes++;
  mesh_say(mesh);
}
