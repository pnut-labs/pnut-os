/****************************************************************************
 * pnut-os/src/mesh/mesh_orders.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The orders that a provider's report answers (mesh_orders.h) */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include "mesh.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define ORDERS_KIND(name)  PNUT_MESH_PROVIDER_ORDER_##name##_TAG
#define ORDERS_RESULT(name) \
  PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_##name

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: orders_new
 *
 * Description:
 *   A place for an order, filled; it is taken once the order has a number.
 *
 ****************************************************************************/

static FAR struct mesh_order_s *
orders_new(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net, uint8_t kind,
           mesh_ordered_t done, FAR void *arg)
{
  FAR struct mesh_order_s *order = NULL;
  int count = 0;
  int i;

  for (i = 0; i < MESH_ORDERS_ALL; i++)
    {
      if (mesh->orders[i].number == 0)
        {
          order = order == NULL ? &mesh->orders[i] : order;
        }
      else
        {
          count += mesh->orders[i].net == net;
        }
    }

  order = count < MESH_ORDERS ? order : NULL;
  if (order != NULL)
    {
      memset(order, 0, sizeof(*order));
      order->kind = kind;
      order->net  = net;
      order->done = done;
      order->arg  = arg;
    }

  return order;
}

/****************************************************************************
 * Name: orders_over
 *
 * Description:
 *   An order is over: its place is free before whoever made it hears of it.
 *   What a channel that was not added left in the keys goes.
 *
 ****************************************************************************/

static void
orders_over(FAR struct mesh_s *mesh, FAR struct mesh_order_s *order,
            FAR const pnut_mesh_provider_report_request_t *report)
{
  struct mesh_order_s over = *order;

  memset(order, 0, sizeof(*order));
  if (over.kind == ORDERS_KIND(ADD_CHANNEL))
    {
      mesh_sweep(mesh, over.net);
    }

  over.done(over.arg, over.net, report);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_order_add, mesh_order_remove, mesh_order_advert,
 *       mesh_order_keys
 ****************************************************************************/

int mesh_order_add(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net,
                   FAR const pnut_mesh_add_channel_request_t *given,
                   mesh_ordered_t done, FAR void *arg)
{
  uint8_t kind = ORDERS_KIND(ADD_CHANNEL);
  FAR struct mesh_order_s *order = orders_new(mesh, net, kind, done, arg);

  if (order == NULL || mesh_orders_of(mesh, net, kind) != NULL)
    {
      return -EBUSY;
    }

  order->given = given;
  return mesh_link_add_channel(&mesh->link, net->about.mesh,
                               &order->number);
}

int mesh_order_remove(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net,
                      FAR const char *channel, mesh_ordered_t done,
                      FAR void *arg)
{
  uint8_t kind = ORDERS_KIND(REMOVE_CHANNEL);
  FAR struct mesh_order_s *order = orders_new(mesh, net, kind, done, arg);

  return order == NULL ? -EBUSY :
         mesh_link_remove_channel(&mesh->link, net->about.mesh, channel,
                                  &order->number);
}

int mesh_order_advert(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net,
                      bool neighbours, mesh_ordered_t done, FAR void *arg)
{
  uint8_t kind = ORDERS_KIND(ADVERTISE);
  FAR struct mesh_order_s *order = orders_new(mesh, net, kind, done, arg);

  return order == NULL ? -EBUSY :
         mesh_link_advertise(&mesh->link, net->about.mesh, neighbours,
                             &order->number);
}

int mesh_order_keys(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net,
                    bool replace, mesh_ordered_t done, FAR void *arg)
{
  uint8_t kind = ORDERS_KIND(MAKE_KEYS);
  FAR struct mesh_order_s *order = orders_new(mesh, net, kind, done, arg);
  int identity = mesh_identity(mesh, net);

  if (identity < 0 || identity == PNUT_MESH_MY_NODE_IDENTITY_NEWER)
    {
      return identity < 0 ? identity : -ENOTSUP;
    }

  if (identity != PNUT_MESH_MY_NODE_IDENTITY_NONE && !replace)
    {
      return -EEXIST;
    }

  if (order == NULL || mesh_orders_of(mesh, net, kind) != NULL)
    {
      return -EBUSY;
    }

  order->replace = replace;
  return mesh_link_make_keys(&mesh->link, net->about.mesh, &order->number);
}

/****************************************************************************
 * Name: mesh_orders_at, mesh_orders_of
 ****************************************************************************/

FAR const struct mesh_order_s *
mesh_orders_at(FAR const struct mesh_s *mesh,
               FAR const struct mesh_net_s *net, uint32_t number)
{
  int i;

  for (i = 0; i < MESH_ORDERS_ALL && number != 0; i++)
    {
      if (mesh->orders[i].number == number && mesh->orders[i].net == net)
        {
          return &mesh->orders[i];
        }
    }

  return NULL;
}

FAR const struct mesh_order_s *
mesh_orders_of(FAR const struct mesh_s *mesh,
               FAR const struct mesh_net_s *net, uint8_t kind)
{
  int i;

  for (i = 0; i < MESH_ORDERS_ALL; i++)
    {
      if (mesh->orders[i].number != 0 && mesh->orders[i].net == net &&
          mesh->orders[i].kind == kind)
        {
          return &mesh->orders[i];
        }
    }

  return NULL;
}

/****************************************************************************
 * Name: mesh_orders_report, mesh_orders_gone
 ****************************************************************************/

bool mesh_orders_report(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net,
                        FAR const pnut_mesh_provider_report_request_t *in)
{
  FAR const struct mesh_order_s *order;
  pnut_mesh_provider_report_request_t report = *in;

  order = mesh_orders_at(mesh, net, in->order);
  if (order == NULL)
    {
      return false;
    }

  if (report.wait_s > MESH_ORDERS_WAIT_MAX)
    {
      report.wait_s = MESH_ORDERS_WAIT_MAX;
    }

  /* A text's result says nothing of these */

  if (in->result == ORDERS_RESULT(DONE) ||
      in->result == ORDERS_RESULT(FAILED))
    {
      orders_over(mesh, &mesh->orders[order - mesh->orders], &report);
    }

  return true;
}

void mesh_orders_gone(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net)
{
  int i;

  for (i = 0; i < MESH_ORDERS_ALL; i++)
    {
      if (mesh->orders[i].number != 0 && mesh->orders[i].net == net)
        {
          orders_over(mesh, &mesh->orders[i], NULL);
        }
    }
}
