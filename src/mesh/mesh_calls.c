/****************************************************************************
 * pnut-os/src/mesh/mesh_calls.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The interface Mesh, answered (mesh_calls.h) */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include <pnut/crypto.h>
#include <pnut/log.h>
#include <pnut/msg.h>
#include <pnut/node.h>

#include "mesh.h"
#include "mesh_calls.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CALLS_CODE(name)      PNUT_MESH_ERROR_CODE_##name
#define CALLS_IDENTITY(name)  PNUT_MESH_MY_NODE_IDENTITY_##name
#define CALLS_STATE(name)     PNUT_MESH_INFO_STATE_##name
#define CALLS_ORDER(name)     PNUT_MESH_PROVIDER_ORDER_##name##_TAG
#define CALLS_DONE            PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_DONE
#define CALLS_REASON(name) \
  PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_##name

/* When asking again may do, in seconds: the layer starts within moments, a
 * provider that died is started again after 5 s
 */

#define CALLS_NOT_YET_S       1
#define CALLS_NOT_RUNNING_S   5

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct calls_refusal_s
{
  uint8_t status;
  uint8_t wait_s;
  FAR const char *text;           /* For the log of whoever asked */
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* By MeshError's code */

static const struct calls_refusal_s g_calls_refusals[] =
{
  [CALLS_CODE(NOT_YET)] =
  {
    PNUT_STATUS_UNAVAILABLE, CALLS_NOT_YET_S, "not ready yet: ask again"
  },
  [CALLS_CODE(NO_MESH)] =
  {
    PNUT_STATUS_NOTFOUND, 0, "no such mesh, or none is on"
  },
  [CALLS_CODE(NOT_RUNNING)] =
  {
    PNUT_STATUS_UNAVAILABLE, CALLS_NOT_RUNNING_S,
    "the mesh's provider is not there"
  },
  [CALLS_CODE(NOT_ON)] =
  {
    PNUT_STATUS_UNAVAILABLE, 0, "this mesh is not on"
  },
  [CALLS_CODE(NO_IDENTITY)] =
  {
    PNUT_STATUS_UNAVAILABLE, 0, "no identity on this mesh"
  },
  [CALLS_CODE(KEYS_LOST)] =
  {
    PNUT_STATUS_UNAVAILABLE, 0, "the identity cannot be read"
  },
  [CALLS_CODE(HAS_IDENTITY)] =
  {
    PNUT_STATUS_INVALID, 0, "there is an identity"
  },
  [CALLS_CODE(NOT_FOUND)] =
  {
    PNUT_STATUS_NOTFOUND, 0, "no such node or channel"
  },
  [CALLS_CODE(BAD_CHANNEL)] =
  {
    PNUT_STATUS_INVALID, 0, "no name, key or link of a channel"
  },
  [CALLS_CODE(BUILT_IN)] =
  {
    PNUT_STATUS_INVALID, 0, "the mesh's own channel"
  },
  [CALLS_CODE(FULL)] =
  {
    PNUT_STATUS_UNAVAILABLE, 0, "as many channels as there may be"
  },
  [CALLS_CODE(STORE)] =
  {
    PNUT_STATUS_INTERNAL, 0, "not kept: nothing changed"
  },
  [CALLS_CODE(BUSY)] =
  {
    PNUT_STATUS_BUSY, 0, "one before is not finished"
  },
  [CALLS_CODE(NO_REGION)] =
  {
    PNUT_STATUS_UNAVAILABLE, 0, "no region confirmed"
  },
  [CALLS_CODE(AIRPLANE)] =
  {
    PNUT_STATUS_UNAVAILABLE, 0, "airplane mode"
  },
  [CALLS_CODE(NO_CLOCK)] =
  {
    PNUT_STATUS_UNAVAILABLE, 0, "the clock is not set"
  },
  [CALLS_CODE(CHANNEL_BUSY)] =
  {
    PNUT_STATUS_BUSY, 0, "others were sending all the time"
  },
  [CALLS_CODE(AIR_TIME)] =
  {
    PNUT_STATUS_BUSY, 0, "its air time for the hour used up"
  },
  [CALLS_CODE(RADIO)] =
  {
    PNUT_STATUS_INTERNAL, 0, "the radio failed"
  },
  [CALLS_CODE(DENIED)] =
  {
    PNUT_STATUS_DENIED, 0, "without the permission"
  },
  [CALLS_CODE(NO_RANDOM)] =
  {
    PNUT_STATUS_INTERNAL, 0, "no random numbers"
  },
  [CALLS_CODE(KEYS_NEWER)] =
  {
    PNUT_STATUS_UNAVAILABLE, 0, "the keys are a newer system's"
  },
  [CALLS_CODE(NO_ANSWER_YET)] =
  {
    PNUT_STATUS_TIMEOUT, 0, "no answer yet, it may still be done"
  }
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: calls_refuse
 *
 * Description:
 *   Refuse a request, with the error's code; wait_s of zero is the code's
 *   own.
 *
 ****************************************************************************/

static void calls_refuse(FAR struct mesh_s *mesh,
                         FAR const struct pnut_request_s *req, uint32_t code,
                         uint32_t wait_s)
{
  FAR const struct calls_refusal_s *refusal = &g_calls_refusals[code];

  pnut_mesh_fail_wait(&mesh->server, req, refusal->status, code,
                      wait_s != 0 ? wait_s : refusal->wait_s, refusal->text);
}

/****************************************************************************
 * Name: calls_net
 *
 * Description:
 *   The mesh a request means.
 *
 * Returned Value:
 *   NULL, and the request was refused.
 *
 ****************************************************************************/

static FAR struct mesh_net_s *calls_net(FAR struct mesh_s *mesh,
                                        FAR const struct pnut_request_s *req,
                                        FAR const char *id)
{
  FAR struct mesh_net_s *net;

  if (!mesh->nets.known || (id[0] == '\0' && !mesh->radio.chosen))
    {
      calls_refuse(mesh, req, CALLS_CODE(NOT_YET), 0);
      return NULL;
    }

  net = mesh_named(mesh, id);
  if (net == NULL)
    {
      calls_refuse(mesh, req, CALLS_CODE(NO_MESH), 0);
    }

  return net;
}

/****************************************************************************
 * Name: calls_keys, calls_ready, calls_off
 *
 * Description:
 *   Why nothing can be done now with the owner's identity on a mesh; nor
 *   ordered of its provider that takes one; nor sent.
 *
 * Returned Value:
 *   MeshError's code, NONE where nothing is in the way.
 *
 ****************************************************************************/

static uint32_t calls_keys(FAR struct mesh_s *mesh,
                           FAR struct mesh_net_s *net)
{
  switch (mesh_identity(mesh, net))
    {
      case CALLS_IDENTITY(READY):
        return CALLS_CODE(NONE);

      case CALLS_IDENTITY(NONE):
        return CALLS_CODE(NO_IDENTITY);

      case CALLS_IDENTITY(LOST):
        return CALLS_CODE(KEYS_LOST);

      case CALLS_IDENTITY(NEWER):
        return CALLS_CODE(KEYS_NEWER);

      default:
        return CALLS_CODE(NOT_YET);
    }
}

static uint32_t calls_ready(FAR struct mesh_s *mesh,
                            FAR struct mesh_net_s *net)
{
  uint32_t code = calls_keys(mesh, net);

  return code != CALLS_CODE(NOT_YET) &&
         !mesh_link_attached(&mesh->link, net->about.mesh) ?
         CALLS_CODE(NOT_RUNNING) : code;
}

static uint32_t calls_off(FAR struct mesh_s *mesh,
                          FAR struct mesh_net_s *net)
{
  uint32_t code = calls_keys(mesh, net);

  if (!mesh->radio.chosen)
    {
      return CALLS_CODE(NOT_YET);
    }

  if (net != mesh->on)
    {
      return CALLS_CODE(NOT_ON);
    }

  if (code != CALLS_CODE(NONE))
    {
      return code;
    }

  switch (mesh->state)
    {
      case CALLS_STATE(ON):
        return CALLS_CODE(NONE);

      case CALLS_STATE(AIRPLANE):
        return CALLS_CODE(AIRPLANE);

      case CALLS_STATE(NO_REGION):
        return CALLS_CODE(NO_REGION);

      default:
        return CALLS_CODE(NOT_RUNNING);
    }
}

/****************************************************************************
 * Name: calls_channel
 *
 * Returned Value:
 *   A mesh's channel by its id, or NULL.
 *
 ****************************************************************************/

static FAR const pnut_mesh_channel_t *
calls_channel(FAR const struct mesh_net_s *net, FAR const char *id)
{
  int i;

  for (i = 0; i < net->about.channels_count; i++)
    {
      if (strcmp(net->about.channels[i].id, id) == 0)
        {
          return &net->about.channels[i];
        }
    }

  return NULL;
}

/****************************************************************************
 * Name: calls_given
 *
 * Returned Value:
 *   Where what the owner gives for a channel of a mesh is kept.
 *
 ****************************************************************************/

static FAR pnut_mesh_add_channel_request_t *
calls_given(FAR struct mesh_s *mesh, FAR const struct mesh_net_s *net)
{
  int i = 0;

  while (mesh->nets.nets[i] != net)
    {
      i++;
    }

  return &mesh->calls.given[i];
}

/****************************************************************************
 * Name: calls_mine
 *
 * Description:
 *   The owner's node on a mesh, as it is told.  One that is lost was
 *   somebody's, and is nobody's now: nothing of it is told; nor is an advert
 *   of the node before this one.
 *
 ****************************************************************************/

static void calls_mine(FAR struct mesh_net_s *net, int identity,
                       FAR pnut_mesh_my_node_t *out)
{
  memset(out, 0, sizeof(*out));
  strlcpy(out->mesh, net->about.mesh, sizeof(out->mesh));
  out->identity = (pnut_mesh_my_node_identity_t)identity;
  if (identity == CALLS_IDENTITY(READY))
    {
      strlcpy(out->id, net->about.id, sizeof(out->id));
      strlcpy(out->name, net->about.name, sizeof(out->name));
      strlcpy(out->node, net->about.node, sizeof(out->node));
      if (net->about.advert_mesh != net->about.advert_before)
        {
          out->advert_mesh = net->about.advert_mesh;
        }
    }
}

/****************************************************************************
 * Name: calls_answered, calls_tick
 *
 * Description:
 *   A call has its answer: the timer goes with the last one.
 *
 *   A second passed: those at their limit are answered that it may still be
 *   done, with nothing on when to ask again.  Their orders go on, so that
 *   would be BUSY, but a provider that has not asked yet for what the owner
 *   gave gets nothing any more.
 *
 ****************************************************************************/

static void calls_answered(FAR struct mesh_call_s *call)
{
  FAR struct mesh_s *mesh = call->mesh;
  int i;

  call->left = 0;
  for (i = 0; i < MESH_CALLS && mesh->calls.calls[i].left == 0; i++)
    {
    }

  if (i == MESH_CALLS && mesh->calls.timer != NULL)
    {
      pnut_timer_cancel(mesh->module.loop, mesh->calls.timer);
      mesh->calls.timer = NULL;
    }
}

static void calls_tick(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct mesh_s *mesh = arg;
  FAR struct mesh_call_s *call;
  int i;

  for (i = 0; i < MESH_CALLS; i++)
    {
      call = &mesh->calls.calls[i];
      if (call->left == 0 || --call->left > 0)
        {
          continue;
        }

      if (call->kind == CALLS_ORDER(ADD_CHANNEL))
        {
          pnut_wipe(calls_given(mesh, call->net),
                    sizeof(mesh->calls.given[0]));
        }

      pnut_log(&mesh->module, PNUT_LOG_WARNING,
               "%s has not answered an order in time",
               call->net->about.mesh);
      calls_refuse(mesh, &call->req, CALLS_CODE(NO_ANSWER_YET), 0);
      calls_answered(call);
    }
}

/****************************************************************************
 * Name: calls_new
 *
 * Description:
 *   A place for a call that waits for an order, with its limit, of which it
 *   has waited some ms already.  The timer is one that comes again each
 *   second, so that it never has to be started again from its own handler,
 *   where there might be none.
 *
 * Returned Value:
 *   NULL, and the request was refused.
 *
 ****************************************************************************/

static FAR struct mesh_call_s *
calls_new(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net,
          FAR const struct pnut_request_s *req, uint32_t waited,
          uint8_t kind, uint8_t seconds)
{
  FAR struct mesh_call_s *call = NULL;
  uint32_t second = mesh->config.second;
  int ret = 0;
  int i;

  second = second == 0 ? 1000 : second;
  waited = (waited + second / 2) / second;

  for (i = 0; i < MESH_CALLS && call == NULL; i++)
    {
      if (mesh->calls.calls[i].kind == 0)
        {
          call = &mesh->calls.calls[i];
        }
    }

  if (call == NULL)
    {
      calls_refuse(mesh, req, CALLS_CODE(BUSY), 0);
      return NULL;
    }

  if (mesh->calls.timer == NULL)
    {
      ret = pnut_timer_start(mesh->module.loop, second, second, calls_tick,
                             mesh, &mesh->calls.timer);
    }

  if (ret < 0)
    {
      mesh->calls.timer = NULL;
      calls_refuse(mesh, req, CALLS_CODE(NOT_YET), 0);
      return NULL;
    }

  memset(call, 0, sizeof(*call));
  call->kind = kind;
  call->left = waited < seconds ? seconds - waited : 1;
  call->mesh = mesh;
  call->net  = net;
  call->req  = *req;
  return call;
}

/****************************************************************************
 * Name: calls_why
 *
 * Description:
 *   Why an order failed, as its caller is told.  What refused a send may be
 *   over since: then asking again does.  Any other reason, one not known
 *   here too, says that an advert did not go, or that nothing changed.
 *
 * Returned Value:
 *   MeshError's code.
 *
 ****************************************************************************/

static uint32_t calls_why(FAR const struct mesh_call_s *call,
                          uint32_t reason)
{
  bool advert = call->kind == CALLS_ORDER(ADVERTISE);
  uint32_t code;

  switch (reason)
    {
      case CALLS_REASON(CHANNEL_BUSY):
        return CALLS_CODE(CHANNEL_BUSY);

      case CALLS_REASON(AIR_TIME):
        return CALLS_CODE(AIR_TIME);

      case CALLS_REASON(NOT_ALLOWED):
        if (advert)
          {
            code = calls_off(call->mesh, call->net);
            return code != CALLS_CODE(NONE) ? code : CALLS_CODE(NOT_RUNNING);
          }

        break;

      case CALLS_REASON(BAD_CHANNEL):
        return CALLS_CODE(BAD_CHANNEL);

      case CALLS_REASON(FULL):
        return CALLS_CODE(FULL);

      case CALLS_REASON(BUILT_IN):
        return CALLS_CODE(BUILT_IN);

      case CALLS_REASON(NO_CLOCK):
        return CALLS_CODE(NO_CLOCK);

      case CALLS_REASON(NO_RANDOM):
        return CALLS_CODE(NO_RANDOM);

      default:
        break;
    }

  return advert ? CALLS_CODE(RADIO) : CALLS_CODE(STORE);
}

/****************************************************************************
 * Name: calls_gone, calls_well
 *
 * Description:
 *   Whether the channel that was to be left is gone from the list.
 *
 *   An order is done, as its provider says or as the layer sees: its caller
 *   is told what the layer has of it, or that there is nothing.  A channel
 *   without its key is nothing, but for the mesh's own.
 *
 ****************************************************************************/

static bool calls_gone(FAR const struct mesh_call_s *call)
{
  return call->kind == CALLS_ORDER(REMOVE_CHANNEL) &&
         calls_channel(call->net, call->channel) == NULL;
}

static void calls_well(FAR struct mesh_call_s *call,
                       FAR const char *channel)
{
  static const pnut_mesh_reply_t none;

  FAR struct mesh_s *mesh = call->mesh;
  FAR struct pnut_mesh_server_s *server = &mesh->server;
  FAR const char *id = call->net->about.mesh;
  FAR const pnut_mesh_channel_t *found;
  pnut_mesh_my_node_t mine;
  bool well = true;

  switch (call->kind)
    {
      case CALLS_ORDER(ADD_CHANNEL):
        found = calls_channel(call->net, channel);
        well  = found != NULL &&
                (found->kind == PNUT_MESH_CHANNEL_KIND_PUBLIC ||
                 mesh_keys_find(&mesh->keys, id, channel) != NULL);
        if (well)
          {
            /* Now, or since before */

            pnut_log(&mesh->module, PNUT_LOG_INFO, "%s: a channel is joined",
                     id);
            pnut_mesh_add_channel_reply(server, &call->req, PNUT_STATUS_OK,
                                        found);
          }
        break;

      case CALLS_ORDER(REMOVE_CHANNEL):
        well = calls_gone(call);
        if (well)
          {
            pnut_log(&mesh->module, PNUT_LOG_INFO, "%s: a channel left", id);
            pnut_mesh_remove_channel_reply(server, &call->req,
                                           PNUT_STATUS_OK, &none);
          }
        break;

      case CALLS_ORDER(ADVERTISE):
        pnut_mesh_advertise_reply(server, &call->req, PNUT_STATUS_OK, &none);
        break;

      default:
        well = call->renewed;
        if (well)
          {
            calls_mine(call->net, CALLS_IDENTITY(READY), &mine);
            pnut_mesh_new_identity_reply(server, &call->req, PNUT_STATUS_OK,
                                         &mine);
          }
        break;
    }

  if (!well)
    {
      pnut_log(&mesh->module, PNUT_LOG_WARNING,
               "%s says that it did what it was ordered, and did not", id);
      calls_refuse(mesh, &call->req, CALLS_CODE(STORE), 0);
    }
}

/****************************************************************************
 * Name: calls_saved, calls_over
 *
 * Description:
 *   The record of a new identity's node is on the flash, or cannot be: the
 *   identity is the owner's either way (mesh_calls.h).
 *
 *   An order is over (mesh_ordered_t).  Its caller may have been told
 *   already.  The key of a channel that was left goes here: mesh_sweep()
 *   leaves it while another channel is being added.
 *
 ****************************************************************************/

static void calls_saved(FAR void *arg, FAR struct mesh_net_s *net, int ret)
{
  FAR struct mesh_call_s *call = arg;

  if (call->left > 0)
    {
      calls_well(call, "");
      calls_answered(call);
    }

  call->kind = 0;
}

static void calls_over(FAR void *arg, FAR struct mesh_net_s *net,
                       FAR const pnut_mesh_provider_report_request_t *report)
{
  FAR struct mesh_call_s *call = arg;
  FAR struct mesh_s *mesh = call->mesh;
  bool gone = report != NULL && calls_gone(call);
  bool done = report != NULL && (report->result == CALLS_DONE || gone ||
                                 call->renewed);
  uint32_t code;

  if (call->kind == CALLS_ORDER(ADD_CHANNEL))
    {
      pnut_wipe(calls_given(mesh, net), sizeof(mesh->calls.given[0]));
    }

  if (gone)
    {
      mesh_keys_remove(&mesh->keys, net->about.mesh, call->channel);
    }

  if (call->left > 0)
    {
      if (done && call->kind == CALLS_ORDER(MAKE_KEYS) &&
          mesh_nets_save(net, calls_saved, call) == 0)
        {
          return;
        }

      if (done)
        {
          calls_well(call, report->channel);
        }
      else
        {
          code = report != NULL ? calls_why(call, report->reason) :
                                  CALLS_CODE(NOT_RUNNING);
          calls_refuse(mesh, &call->req, code,
                       code == CALLS_CODE(AIR_TIME) ? report->wait_s : 0);
        }

      calls_answered(call);
    }

  call->kind = 0;
}

/****************************************************************************
 * Name: calls_ordered
 *
 * Description:
 *   What came of making a call's order: nothing more to do, or why it was
 *   not made.
 *
 ****************************************************************************/

static void calls_ordered(FAR struct mesh_call_s *call, int ret)
{
  if (ret < 0)
    {
      calls_refuse(call->mesh, &call->req,
                   ret == -EBUSY ? CALLS_CODE(BUSY) :
                                   CALLS_CODE(NOT_RUNNING), 0);
      calls_answered(call);
      call->kind = 0;
    }
}

/****************************************************************************
 * Name: calls_nodes, calls_node, calls_my_node, calls_channels
 *
 * Description:
 *   What the layer knows by itself.
 *
 ****************************************************************************/

static void calls_nodes(FAR struct mesh_s *mesh,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_mesh_nodes_request_t *in)
{
  FAR struct mesh_net_s *net = calls_net(mesh, req, in->mesh);
  FAR pnut_mesh_nodes_t *out = &mesh->calls.out.nodes;

  if (net == NULL)
    {
      return;
    }

  if (!net->loaded)
    {
      calls_refuse(mesh, req, CALLS_CODE(NOT_YET), 0);
      return;
    }

  mesh_nodes_list(&net->nodes, in->after, out);
  pnut_mesh_nodes_reply(&mesh->server, req, PNUT_STATUS_OK, out);
}

static void calls_node(FAR struct mesh_s *mesh,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_mesh_node_request_t *in)
{
  FAR struct mesh_net_s *net = calls_net(mesh, req, in->mesh);
  FAR const pnut_mesh_node_record_t *record = NULL;
  char id[PNUT_NODE_ID_MAX];

  if (net == NULL)
    {
      return;
    }

  if (!net->loaded)
    {
      calls_refuse(mesh, req, CALLS_CODE(NOT_YET), 0);
      return;
    }

  if (pnut_node_id(net->about.mesh, in->id, id, sizeof(id)) == 0)
    {
      record = mesh_nodes_find(&net->nodes, id);
    }

  if (record == NULL)
    {
      calls_refuse(mesh, req, CALLS_CODE(NOT_FOUND), 0);
      return;
    }

  pnut_mesh_node_reply(&mesh->server, req, PNUT_STATUS_OK, &record->node);
}

static void calls_my_node(FAR struct mesh_s *mesh,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_mesh_my_node_request_t *in)
{
  FAR struct mesh_net_s *net = calls_net(mesh, req, in->mesh);
  pnut_mesh_my_node_t out;
  int identity;

  if (net == NULL)
    {
      return;
    }

  identity = mesh_identity(mesh, net);
  if (identity < 0)
    {
      calls_refuse(mesh, req, CALLS_CODE(NOT_YET), 0);
      return;
    }

  calls_mine(net, identity, &out);
  pnut_mesh_my_node_reply(&mesh->server, req, PNUT_STATUS_OK, &out);
}

static void calls_channels(FAR struct mesh_s *mesh,
                           FAR const struct pnut_request_s *req,
                           FAR const pnut_mesh_channels_request_t *in)
{
  FAR struct mesh_net_s *net = calls_net(mesh, req, in->mesh);
  FAR pnut_mesh_channels_t *out = &mesh->calls.out.channels;

  if (net == NULL)
    {
      return;
    }

  memset(out, 0, sizeof(*out));
  out->max            = net->about.channels_max;
  out->channels_count = net->about.channels_count;
  memcpy(out->channels, net->about.channels, sizeof(out->channels));
  pnut_mesh_channels_reply(&mesh->server, req, PNUT_STATUS_OK, out);
}

/****************************************************************************
 * Name: calls_add, calls_remove, calls_advertise, calls_new_identity
 *
 * Description:
 *   What takes the mesh's provider: refused where the layer knows by itself
 *   that it cannot be done, else ordered, and answered as that is over.
 *   waited is what the call has waited until now, in ms.
 *
 ****************************************************************************/

static void calls_add(FAR struct mesh_s *mesh,
                      FAR const struct pnut_request_s *req, uint32_t waited,
                      FAR const pnut_mesh_add_channel_request_t *in)
{
  FAR struct mesh_net_s *net = calls_net(mesh, req, in->mesh);
  FAR pnut_mesh_add_channel_request_t *given;
  FAR struct mesh_call_s *call;
  uint32_t code;
  int ret;

  if (net == NULL)
    {
      return;
    }

  /* Whether there are too many is the provider's to say: only it knows
   * whether what was given is a channel that is there already.  And the one
   * before still has what was given for it.
   */

  code = calls_ready(mesh, net);
  if (code == CALLS_CODE(NONE) &&
      mesh_orders_of(mesh, net, CALLS_ORDER(ADD_CHANNEL)) != NULL)
    {
      code = CALLS_CODE(BUSY);
    }

  if (code != CALLS_CODE(NONE))
    {
      calls_refuse(mesh, req, code, 0);
      return;
    }

  call = calls_new(mesh, net, req, waited, CALLS_ORDER(ADD_CHANNEL),
                   MESH_CALLS_ADD);
  if (call == NULL)
    {
      return;
    }

  given  = calls_given(mesh, net);
  *given = *in;
  ret = mesh_order_add(mesh, net, given, calls_over, call);
  if (ret < 0)
    {
      pnut_wipe(given, sizeof(*given));
    }

  calls_ordered(call, ret);
}

static void calls_remove(FAR struct mesh_s *mesh,
                         FAR const struct pnut_request_s *req,
                         uint32_t waited,
                         FAR const pnut_mesh_remove_channel_request_t *in)
{
  FAR struct mesh_net_s *net = calls_net(mesh, req, in->mesh);
  FAR const pnut_mesh_channel_t *channel;
  FAR struct mesh_call_s *call;
  uint32_t code;

  if (net == NULL)
    {
      return;
    }

  channel = calls_channel(net, in->id);
  code    = channel == NULL ? CALLS_CODE(NOT_FOUND) :
            channel->kind == PNUT_MESH_CHANNEL_KIND_PUBLIC ?
            CALLS_CODE(BUILT_IN) : calls_ready(mesh, net);
  if (code != CALLS_CODE(NONE))
    {
      calls_refuse(mesh, req, code, 0);
      return;
    }

  call = calls_new(mesh, net, req, waited, CALLS_ORDER(REMOVE_CHANNEL),
                   MESH_CALLS_REMOVE);
  if (call != NULL)
    {
      strlcpy(call->channel, in->id, sizeof(call->channel));
      calls_ordered(call, mesh_order_remove(mesh, net, call->channel,
                                            calls_over, call));
    }
}

static void calls_advertise(FAR struct mesh_s *mesh,
                            FAR const struct pnut_request_s *req,
                            uint32_t waited,
                            FAR const pnut_mesh_advertise_request_t *in)
{
  FAR struct mesh_net_s *net = calls_net(mesh, req, in->mesh);
  FAR struct mesh_call_s *call;
  uint32_t code;

  if (net == NULL)
    {
      return;
    }

  code = calls_off(mesh, net);
  if (code != CALLS_CODE(NONE))
    {
      calls_refuse(mesh, req, code, 0);
      return;
    }

  call = calls_new(mesh, net, req, waited, CALLS_ORDER(ADVERTISE),
                   MESH_CALLS_ADVERT);
  if (call != NULL)
    {
      calls_ordered(call, mesh_order_advert(mesh, net, in->neighbours,
                                            calls_over, call));
    }
}

static void
calls_new_identity(FAR struct mesh_s *mesh,
                   FAR const struct pnut_request_s *req, uint32_t waited,
                   FAR const pnut_mesh_new_identity_request_t *in)
{
  FAR struct mesh_net_s *net;
  FAR struct mesh_call_s *call;
  uint32_t code;

  /* Its mesh is named: the one that is on may be another than its caller
   * thinks, and an identity would be lost for it
   */

  if (in->mesh[0] == '\0')
    {
      calls_refuse(mesh, req, CALLS_CODE(NO_MESH), 0);
      return;
    }

  net = calls_net(mesh, req, in->mesh);
  if (net == NULL)
    {
      return;
    }

  code = calls_keys(mesh, net);
  if (code == CALLS_CODE(NONE))
    {
      code = in->replace ? CALLS_CODE(NONE) : CALLS_CODE(HAS_IDENTITY);
    }
  else if (code == CALLS_CODE(NO_IDENTITY) ||
           (code == CALLS_CODE(KEYS_LOST) && in->replace))
    {
      code = CALLS_CODE(NONE);
    }

  if (code != CALLS_CODE(NONE))
    {
      calls_refuse(mesh, req, code, 0);
      return;
    }

  call = calls_new(mesh, net, req, waited, CALLS_ORDER(MAKE_KEYS),
                   MESH_CALLS_IDENTITY);
  if (call != NULL)
    {
      calls_ordered(call, mesh_order_keys(mesh, net, in->replace, calls_over,
                                          call));
    }
}

/****************************************************************************
 * Name: calls_told
 *
 * Description:
 *   Service states said who calls (mesh_who_told_t): the call, if they may.
 *   One who may not is told so; the log is not theirs to fill.
 *
 ****************************************************************************/

static void calls_told(FAR void *arg, FAR const struct pnut_request_s *req,
                       FAR const void *in,
                       FAR const struct mesh_caller_s *caller)
{
  FAR struct mesh_s *mesh = arg;

  if (caller == NULL)
    {
      calls_refuse(mesh, req, CALLS_CODE(NOT_YET), 0);
      return;
    }

  if (!caller->permitted)
    {
      pnut_log(&mesh->module, PNUT_LOG_DEBUG,
               "%s (%d) may not make the call %d",
               caller->program[0] != '\0' ? caller->program : "No program",
               (int)req->pid, req->method);
      calls_refuse(mesh, req, CALLS_CODE(DENIED), 0);
      return;
    }

  switch (req->method)
    {
      case PNUT_MESH_NODES:
        calls_nodes(mesh, req, in);
        break;

      case PNUT_MESH_NODE:
        calls_node(mesh, req, in);
        break;

      case PNUT_MESH_MY_NODE:
        calls_my_node(mesh, req, in);
        break;

      case PNUT_MESH_CHANNELS:
        calls_channels(mesh, req, in);
        break;

      case PNUT_MESH_ADD_CHANNEL:
        calls_add(mesh, req, caller->waited, in);
        break;

      case PNUT_MESH_REMOVE_CHANNEL:
        calls_remove(mesh, req, caller->waited, in);
        break;

      case PNUT_MESH_ADVERTISE:
        calls_advertise(mesh, req, caller->waited, in);
        break;

      default:
        calls_new_identity(mesh, req, caller->waited, in);
        break;
    }
}

/****************************************************************************
 * Name: calls_ask, calls_on_*
 *
 * Description:
 *   A call came: who makes it is asked first, and whether they have the
 *   permission that the interface names for it.
 *
 ****************************************************************************/

static void calls_ask(FAR void *arg, FAR const struct pnut_request_s *req,
                      FAR const char *permission, FAR const void *in,
                      size_t len)
{
  FAR struct mesh_s *mesh = arg;

  if (mesh_who_ask(&mesh->who, req, permission, in, len, calls_told,
                   mesh) < 0)
    {
      calls_refuse(mesh, req, CALLS_CODE(NOT_YET), 0);
    }
}

static void calls_on_nodes(FAR struct pnut_mesh_server_s *server,
                           FAR const struct pnut_request_s *req,
                           FAR const pnut_mesh_nodes_request_t *in,
                           FAR void *arg)
{
  calls_ask(arg, req, PNUT_MESH_NODES_PERMISSION, in, sizeof(*in));
}

static void calls_on_node(FAR struct pnut_mesh_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_mesh_node_request_t *in,
                          FAR void *arg)
{
  calls_ask(arg, req, PNUT_MESH_NODE_PERMISSION, in, sizeof(*in));
}

static void calls_on_my_node(FAR struct pnut_mesh_server_s *server,
                             FAR const struct pnut_request_s *req,
                             FAR const pnut_mesh_my_node_request_t *in,
                             FAR void *arg)
{
  calls_ask(arg, req, PNUT_MESH_MY_NODE_PERMISSION, in, sizeof(*in));
}

static void calls_on_channels(FAR struct pnut_mesh_server_s *server,
                              FAR const struct pnut_request_s *req,
                              FAR const pnut_mesh_channels_request_t *in,
                              FAR void *arg)
{
  calls_ask(arg, req, PNUT_MESH_CHANNELS_PERMISSION, in, sizeof(*in));
}

static void
calls_on_add_channel(FAR struct pnut_mesh_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_mesh_add_channel_request_t *in,
                     FAR void *arg)
{
  calls_ask(arg, req, PNUT_MESH_ADD_CHANNEL_PERMISSION, in, sizeof(*in));
}

static void
calls_on_remove_channel(FAR struct pnut_mesh_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_mesh_remove_channel_request_t *in,
                        FAR void *arg)
{
  calls_ask(arg, req, PNUT_MESH_REMOVE_CHANNEL_PERMISSION, in, sizeof(*in));
}

static void calls_on_advertise(FAR struct pnut_mesh_server_s *server,
                               FAR const struct pnut_request_s *req,
                               FAR const pnut_mesh_advertise_request_t *in,
                               FAR void *arg)
{
  calls_ask(arg, req, PNUT_MESH_ADVERTISE_PERMISSION, in, sizeof(*in));
}

static void
calls_on_new_identity(FAR struct pnut_mesh_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_mesh_new_identity_request_t *in,
                      FAR void *arg)
{
  calls_ask(arg, req, PNUT_MESH_NEW_IDENTITY_PERMISSION, in, sizeof(*in));
}

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct pnut_mesh_handlers_s g_mesh_calls =
{
  .nodes          = calls_on_nodes,
  .node           = calls_on_node,
  .my_node        = calls_on_my_node,
  .channels       = calls_on_channels,
  .add_channel    = calls_on_add_channel,
  .remove_channel = calls_on_remove_channel,
  .advertise      = calls_on_advertise,
  .new_identity   = calls_on_new_identity
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_calls_renewed
 ****************************************************************************/

void mesh_calls_renewed(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net)
{
  int i;

  for (i = 0; i < MESH_CALLS; i++)
    {
      if (mesh->calls.calls[i].kind == CALLS_ORDER(MAKE_KEYS) &&
          mesh->calls.calls[i].net == net)
        {
          mesh->calls.calls[i].renewed = true;
        }
    }
}

/****************************************************************************
 * Name: mesh_calls_stop
 ****************************************************************************/

void mesh_calls_stop(FAR struct mesh_s *mesh)
{
  if (mesh->calls.timer != NULL)
    {
      pnut_timer_cancel(mesh->module.loop, mesh->calls.timer);
    }

  pnut_wipe(&mesh->calls, sizeof(mesh->calls));
}
