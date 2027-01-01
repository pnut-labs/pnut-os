/****************************************************************************
 * pnut-os/src/mesh/mesh_answers.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* What a provider says and asks, answered (mesh_answers.h) */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>
#include <strings.h>

#include <pnut/name.h>

#include "mesh.h"
#include "mesh_answers.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define ANSWERS_CODE(name)  PNUT_MESH_PROVIDER_ERROR_CODE_##name

/* What may be said of a packet: more nodes than any path has room for, or
 * what no radio measures, is not
 */

#define ANSWERS_HOPS_MAX    255
#define ANSWERS_RSSI_MIN    (-200)
#define ANSWERS_RSSI_MAX    50
#define ANSWERS_SNR_MAX     10000

/* The last second that a year of four digits holds */

#define ANSWERS_TIME_MAX    INT64_C(253402300799)

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: answers_time, answers_bound
 *
 * Description:
 *   A time, or 0, unknown; and which of a packet's numbers are said.
 *
 ****************************************************************************/

static int64_t answers_time(int64_t at)
{
  return at < 0 || at > ANSWERS_TIME_MAX ? 0 : at;
}

static void answers_bound(FAR bool *has_hops, uint32_t hops,
                          FAR bool *has_rssi, int32_t rssi,
                          FAR bool *has_snr, int32_t snr)
{
  *has_hops = *has_hops && hops <= ANSWERS_HOPS_MAX;
  *has_rssi = *has_rssi && rssi >= ANSWERS_RSSI_MIN &&
              rssi <= ANSWERS_RSSI_MAX;
  *has_snr  = *has_snr && snr >= -ANSWERS_SNR_MAX && snr <= ANSWERS_SNR_MAX;
}

/****************************************************************************
 * Name: answers_short
 *
 * Description:
 *   Whether a node's id written short is of that id: a piece of it, in any
 *   letters.  It goes onto the topic, which every program reads, and a name
 *   must not.
 *
 ****************************************************************************/

static bool answers_short(FAR const char *id, FAR const char *node)
{
  size_t len = strlen(node);

  while (*id != '\0' && strncasecmp(id, node, len) != 0)
    {
      id++;
    }

  return len == 0 || *id != '\0';
}

/****************************************************************************
 * Name: answers_given
 *
 * Description:
 *   What the owner gave for the channel that an order adds.
 *
 ****************************************************************************/

static pnut_mesh_provider_error_code_t
answers_given(FAR const struct mesh_order_s *order,
              FAR pnut_mesh_provider_known_channels_t *out)
{
  FAR pnut_mesh_provider_known_channel_t *known = &out->channels[0];

  if (order == NULL || order->given == NULL)
    {
      return ANSWERS_CODE(INVALID);
    }

  out->channels_count = 1;
  known->has_channel  = true;
  strlcpy(known->channel.name, order->given->name,
          sizeof(known->channel.name));
  strlcpy(known->typed, order->given->key, sizeof(known->typed));
  strlcpy(known->link, order->given->link, sizeof(known->link));
  return ANSWERS_CODE(NONE);
}

/****************************************************************************
 * Name: answers_seal
 *
 * Description:
 *   A key on its way to the flash: NONE, and mesh_keys tells what became of
 *   it, or why it is refused.  The owner's key that is there already is no
 *   new identity.
 *
 ****************************************************************************/

static pnut_mesh_provider_error_code_t
answers_seal(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net,
             FAR const struct pnut_request_s *req,
             FAR const pnut_mesh_provider_keys_request_t *in)
{
  bool identity = in->channel[0] == '\0';
  FAR const struct mesh_order_s *order;
  FAR const struct pnut_key_s *own;
  uint8_t kind;
  int ret = 0;

  kind  = identity ? PNUT_MESH_PROVIDER_ORDER_MAKE_KEYS_TAG :
                     PNUT_MESH_PROVIDER_ORDER_ADD_CHANNEL_TAG;
  order = mesh_orders_at(mesh, net, in->order);
  if (order == NULL || order->kind != kind ||
      (identity && in->key.size < MESH_IDENTITY_MIN))
    {
      return ANSWERS_CODE(INVALID);
    }

  own = mesh_keys_find(&mesh->keys, net->about.mesh, NULL);
  if (identity && own != NULL && own->len == in->key.size &&
      memcmp(own->data, in->key.bytes, in->key.size) == 0)
    {
      return ANSWERS_CODE(INVALID);
    }

  if (identity && order->replace &&
      mesh_keys_state(&mesh->keys) == MESH_KEYFILE_LOST)
    {
      ret = mesh_keys_forget(&mesh->keys);
    }

  if (ret == 0)
    {
      ret = mesh_keys_set(&mesh->keys, net->about.mesh, in->channel,
                          in->key.bytes, in->key.size, req);
    }

  switch (ret)
    {
      case 0:
        net->saving++;
        return ANSWERS_CODE(NONE);

      case -EPERM:
      case -ENOTSUP:
        return ANSWERS_CODE(KEYS_LOST);

      case -EINVAL:
        return ANSWERS_CODE(INVALID);

      default:
        return ANSWERS_CODE(STORE);
    }
}

/****************************************************************************
 * Name: answers_listed
 *
 * Description:
 *   A mesh's channels are on the flash, or cannot be.  Messages is told
 *   before their provider hears it, since a text in a new channel may come
 *   right after.
 *
 ****************************************************************************/

static void answers_listed(FAR void *arg, FAR struct mesh_net_s *net,
                           int ret)
{
  FAR struct mesh_s *mesh = arg;
  struct pnut_request_s req = net->lister;

  mesh_sweep(mesh, net);
  if (ret == 0)
    {
      mesh_describe(mesh, net);
      mesh_changed(mesh);
    }

  mesh_link_answer(&mesh->link, &req,
                   ret == 0 ? ANSWERS_CODE(NONE) : ANSWERS_CODE(STORE));
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_answers_own_node
 *
 * Description:
 *   Not without a key: the node would be remembered, and be taken for one
 *   whose key was lost.
 *
 ****************************************************************************/

pnut_mesh_provider_error_code_t
mesh_answers_own_node(FAR void *arg, FAR const char *id,
                      FAR const pnut_mesh_provider_own_node_request_t *in)
{
  FAR struct mesh_s *mesh = arg;
  FAR struct mesh_net_s *net = mesh_nets_find(&mesh->nets, id);
  FAR pnut_mesh_about_record_t *about = &net->about;
  int64_t advert_last = answers_time(in->advert_last);
  int64_t advert_mesh = answers_time(in->advert_mesh);
  int64_t text_last = answers_time(in->text_last);
  uint32_t group_max;
  bool limit;
  bool node;

  if (mesh_keys_find(&mesh->keys, id, NULL) == NULL ||
      !answers_short(in->id, in->node))
    {
      return ANSWERS_CODE(INVALID);
    }

  /* The name takes room, it never makes any */

  group_max = in->group_max == 0 || in->group_max > net->group_max ?
              net->group_max : in->group_max;
  limit = about->group_max != group_max;
  node  = strcmp(about->id, in->id) != 0 ||
          strcmp(about->node, in->node) != 0 ||
          strcmp(about->name, in->name) != 0 ||
          about->advert_mesh != advert_mesh;
  if (!limit && !node && about->advert_last == advert_last &&
      about->text_last == text_last)
    {
      return ANSWERS_CODE(NONE);
    }

  strlcpy(about->id, in->id, sizeof(about->id));
  strlcpy(about->node, in->node, sizeof(about->node));
  strlcpy(about->name, in->name, sizeof(about->name));
  about->group_max   = group_max;
  about->advert_last = advert_last;
  about->advert_mesh = advert_mesh;
  about->text_last   = text_last;
  mesh_nets_changed(net);
  if (limit)
    {
      mesh_describe(mesh, net);
    }

  if (node)
    {
      mesh_changed(mesh);
    }

  return ANSWERS_CODE(NONE);
}

/****************************************************************************
 * Name: mesh_answers_known_channels, mesh_answers_known_nodes
 ****************************************************************************/

pnut_mesh_provider_error_code_t
mesh_answers_known_channels(FAR void *arg, FAR const char *id,
                            FAR const pnut_mesh_provider_known_request_t *in,
                            FAR pnut_mesh_provider_known_channels_t *out)
{
  FAR struct mesh_s *mesh = arg;
  FAR struct mesh_net_s *net = mesh_nets_find(&mesh->nets, id);
  FAR pnut_mesh_provider_known_channel_t *known;
  FAR const struct pnut_key_s *key;
  uint32_t i;

  if (in->order != 0)
    {
      return answers_given(mesh_orders_at(mesh, net, in->order), out);
    }

  for (i = in->from; i < net->about.channels_count; i++)
    {
      if (out->channels_count ==
          sizeof(out->channels) / sizeof(out->channels[0]))
        {
          out->next = i;
          break;
        }

      known              = &out->channels[out->channels_count++];
      known->has_channel = true;
      known->channel     = net->about.channels[i];
      key = mesh_keys_find(&mesh->keys, id, known->channel.id);
      if (key != NULL && key->len <= sizeof(known->key.bytes))
        {
          known->key.size = key->len;
          memcpy(known->key.bytes, key->data, key->len);
        }
    }

  return ANSWERS_CODE(NONE);
}

void
mesh_answers_known_nodes(FAR void *arg, FAR const char *id,
                         FAR const pnut_mesh_provider_known_request_t *in,
                         FAR pnut_mesh_provider_known_nodes_t *out)
{
  FAR struct mesh_s *mesh = arg;

  mesh_nodes_known(&mesh_nets_find(&mesh->nets, id)->nodes, in->from, out);
}

/****************************************************************************
 * Name: mesh_answers_heard, mesh_answers_received, mesh_answers_report
 ****************************************************************************/

pnut_mesh_provider_error_code_t
mesh_answers_heard(FAR void *arg, FAR const char *id,
                   FAR const pnut_mesh_provider_heard_request_t *in)
{
  FAR struct mesh_s *mesh = arg;
  FAR struct mesh_net_s *net = mesh_nets_find(&mesh->nets, id);
  struct mesh_when_s when = mesh_nets_when(&mesh->nets);
  pnut_mesh_provider_heard_request_t heard = *in;

  answers_bound(&heard.has_hops, in->hops, &heard.has_rssi_dbm, in->rssi_dbm,
                &heard.has_snr_cdb, in->snr_cdb);
  heard.announced = answers_time(in->announced);

  /* One that is not kept, for want of room, is no fault of the provider's */

  mesh_noted(mesh, net, mesh_nodes_heard(&net->nodes, &heard, &when));
  return ANSWERS_CODE(NONE);
}

pnut_mesh_provider_error_code_t
mesh_answers_received(FAR void *arg, FAR const char *id,
                      FAR const pnut_mesh_provider_received_request_t *in)
{
  FAR struct mesh_s *mesh = arg;
  pnut_mesh_provider_received_request_t text = *in;
  int ret;

  answers_bound(&text.has_hops, in->hops, &text.has_rssi_dbm, in->rssi_dbm,
                &text.has_snr_cdb, in->snr_cdb);
  text.sent = answers_time(in->sent);
  ret = mesh_carry_received(&mesh->carry, id, &text, 0);
  return ret == 0 ? ANSWERS_CODE(NONE) :
         ret == -ENOSPC ? ANSWERS_CODE(FULL) : ANSWERS_CODE(INVALID);
}

void mesh_answers_report(FAR void *arg, FAR const char *id,
                         FAR const pnut_mesh_provider_report_request_t *in)
{
  FAR struct mesh_s *mesh = arg;
  FAR const struct mesh_radio_s *radio = &mesh->radio;
  FAR const char *why = NULL;

  /* What refuses a send now: the topic may have told of it since */

  if (radio->airplane)
    {
      why = "airplane";
    }
  else if (radio->known && !radio->region)
    {
      why = "no-region";
    }

  if (!mesh_orders_report(mesh, mesh_nets_find(&mesh->nets, id), in))
    {
      mesh_carry_report(&mesh->carry, id, in, why);
    }
}

/****************************************************************************
 * Name: answers_named
 *
 * Description:
 *   Whether each channel of a list has a name that can be read, or none.
 *   One that is known by a name that cannot be keeps it; one known without
 *   a name does not get such a name.
 *
 ****************************************************************************/

static bool
answers_named(FAR const struct mesh_net_s *net,
              FAR const pnut_mesh_provider_channels_request_t *in)
{
  FAR const pnut_mesh_channel_t *known = net->about.channels;
  FAR const pnut_mesh_channel_t *channel;
  int count = net->about.channels_count;
  int i;
  int k;

  for (i = 0; i < in->channels_count; i++)
    {
      channel = &in->channels[i];
      for (k = 0; k < count && strcmp(known[k].id, channel->id) != 0; k++)
        {
        }

      if (channel->name[0] != '\0' && !pnut_name_readable(channel->name) &&
          (k == count || strcmp(known[k].name, channel->name) != 0))
        {
          return false;
        }
    }

  return true;
}

/****************************************************************************
 * Name: mesh_answers_keys, mesh_answers_channels
 ****************************************************************************/

void mesh_answers_keys(FAR void *arg, FAR const char *id,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_mesh_provider_keys_request_t *in)
{
  FAR struct mesh_s *mesh = arg;
  pnut_mesh_provider_error_code_t code;

  code = answers_seal(mesh, mesh_nets_find(&mesh->nets, id), req, in);
  if (code != ANSWERS_CODE(NONE))
    {
      mesh_link_answer(&mesh->link, req, code);
    }
}

void
mesh_answers_channels(FAR void *arg, FAR const char *id,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_mesh_provider_channels_request_t *in)
{
  FAR struct mesh_s *mesh = arg;
  FAR struct mesh_net_s *net = mesh_nets_find(&mesh->nets, id);
  int ret;

  if (in->channels_count > net->about.channels_max ||
      !answers_named(net, in))
    {
      mesh_link_answer(&mesh->link, req, ANSWERS_CODE(INVALID));
      return;
    }

  /* A list that is there already is no reason to wear the flash */

  ret = mesh_nets_list(net, in, answers_listed, mesh);
  if (ret == -EALREADY)
    {
      mesh_link_answer(&mesh->link, req, ANSWERS_CODE(NONE));
      return;
    }

  if (ret < 0)
    {
      mesh_link_answer(&mesh->link, req, ANSWERS_CODE(STORE));
      return;
    }

  net->lister = *req;
}
