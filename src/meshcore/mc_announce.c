/****************************************************************************
 * pnut-os/src/meshcore/mc_announce.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The adverts of the owner's node (mc_announce.h).
 *
 * MeshCore's nodes drop an advert that is not later than the last they heard
 * from a node, so each has a second of its own, which is used up as the
 * advert is made, whether it goes or not.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include <pnut/crypto.h>
#include <pnut/log.h>

#include "pnut/mesh.pb.h"

#include "mc_advert.h"
#include "mc_crypt.h"
#include "mc_traffic.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define ANNOUNCE_RESULT(name) \
  PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_ ## name
#define ANNOUNCE_REASON(name) \
  PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_ ## name

/* The neighbours' goes so long after all that it needs is there, in ms, */

#define ANNOUNCE_NEAR_MIN   5000
#define ANNOUNCE_NEAR_MAX   30000

/* the mesh's so long after that one, */

#define ANNOUNCE_APART      60000

/* and the worker is asked again after so long */

#define ANNOUNCE_AGAIN      1000

/* An advert across the mesh that is further ahead of the clock than this
 * went out by a clock that was wrong, in seconds
 */

#define ANNOUNCE_AHEAD_S    600

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* The worker's: an advert signed */

struct announce_sign_s
{
  int ret;
  uint8_t which;                  /* enum mc_announce_e */
  uint32_t time;
  uint8_t secret[PNUT_ED25519_SECRET];
  uint8_t pub[PNUT_ED25519_PUBLIC];
  uint8_t len;
  uint8_t app[MC_PACKET_APP];
  uint8_t signature[PNUT_ED25519_SIGNATURE];
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool announce_ordered(int which)
{
  return which == MC_ANNOUNCE_NEAR_ORDER || which == MC_ANNOUNCE_MESH_ORDER;
}

static bool announce_near(int which)
{
  return which == MC_ANNOUNCE_NEAR || which == MC_ANNOUNCE_NEAR_ORDER;
}

/* What became of an order, to the layer */

static void announce_report(FAR struct mc_traffic_s *t, uint32_t order,
                            uint8_t result, uint8_t reason, uint32_t wait_s)
{
  pnut_mesh_provider_report_request_t report;

  memset(&report, 0, sizeof(report));
  report.order  = order;
  report.result = result;
  report.reason = reason;
  report.wait_s = wait_s;
  mc_report(t->mc, &report);
}

/****************************************************************************
 * Name: announce_over
 *
 * Description:
 *   One is over: on the air, with no reason, or not.  A time that it used
 *   up is told to the layer only once it was on the air.
 *
 ****************************************************************************/

static void announce_over(FAR struct mc_traffic_s *t, int which,
                          uint8_t reason, uint32_t wait_s)
{
  FAR struct mc_announce_one_s *one = &t->announce.ones[which];
  bool sent = reason == ANNOUNCE_REASON(NONE);
  uint32_t order = one->order;
  uint64_t now = mc_now(t->mc);

  one->state = MC_ANNOUNCE_NONE;
  t->again   = true;
  if (which == MC_ANNOUNCE_NEAR)
    {
      t->announce.near_over = now;
    }

  if (sent)
    {
      if (!announce_near(which))
        {
          t->mc->advert_mesh = one->clock;
        }

      pnut_log(&t->mc->module, PNUT_LOG_INFO, "The node told of to %s",
               announce_near(which) ? "its neighbours" : "the mesh");
      mc_say_own_told(t, now);
      mc_own_node(t->mc);
    }
  else
    {
      pnut_log(&t->mc->module, PNUT_LOG_INFO,
               "The node not told of to %s: reason %d",
               announce_near(which) ? "its neighbours" : "the mesh", reason);
    }

  if (announce_ordered(which))
    {
      announce_report(t, order,
                      sent ? ANNOUNCE_RESULT(DONE) : ANNOUNCE_RESULT(FAILED),
                      reason, wait_s);
    }
}

/****************************************************************************
 * Name: announce_sign_run, announce_signed
 *
 * Description:
 *   An advert signed on the worker, then made into a packet for the queue.
 *
 ****************************************************************************/

static void announce_sign_run(FAR void *body)
{
  FAR struct announce_sign_s *work = body;

  work->ret = mc_crypt_sign(work->secret, work->pub, work->time, work->app,
                            work->len, work->signature);
}

static int announce_packet(FAR struct mc_traffic_s *t,
                           FAR const struct announce_sign_s *work,
                           FAR uint8_t *raw)
{
  struct mc_packet_advert_s advert;
  struct mc_peer_s here;
  uint8_t payload[MC_PACKET_PAYLOAD];
  int len;

  advert.time      = work->time;
  advert.len       = work->len;
  advert.key       = work->pub;
  advert.signature = work->signature;
  advert.app       = work->app;
  len = mc_packet_advert_write(&advert, payload, sizeof(payload));
  if (len < 0)
    {
      return len;
    }

  /* To the neighbours it goes along a way of no hops */

  memset(&here, 0, sizeof(here));
  return mc_traffic_frame(t, MC_PACKET_ADVERT,
                          announce_near(work->which) ? &here : NULL, payload,
                          len, raw);
}

static void announce_signed(FAR struct mc_s *mc, FAR void *body)
{
  FAR struct mc_traffic_s *t = mc->traffic;
  FAR struct announce_sign_s *work = body;
  FAR struct mc_announce_one_s *one = &t->announce.ones[work->which];
  uint8_t raw[MC_QUEUE_DATA];
  int len;

  len = work->ret < 0 ? work->ret : announce_packet(t, work, raw);
  if (len < 0)
    {
      pnut_log(&mc->module, PNUT_LOG_ERROR, "No advert made: %d", len);
      announce_over(t, work->which, ANNOUNCE_REASON(RADIO), 0);
    }
  else if (mc_queue_packet(&t->queue,
                           announce_ordered(work->which) ?
                           MC_QUEUE_ADVERT : MC_QUEUE_UPKEEP, work->which,
                           raw, len, 0, mc_now(mc)) < 0)
    {
      announce_over(t, work->which, ANNOUNCE_REASON(CHANNEL_BUSY), 0);
    }
  else
    {
      one->state = MC_ANNOUNCE_QUEUED;
    }

  mc_traffic_go(t);
}

/****************************************************************************
 * Name: announce_make
 *
 * Description:
 *   One that is wanted to the worker, with the clock's time, or the second
 *   after the last one's.
 *
 ****************************************************************************/

static void announce_make(FAR struct mc_traffic_s *t, int which,
                          uint64_t now)
{
  FAR struct mc_announce_one_s *one = &t->announce.ones[which];
  struct announce_sign_s work;
  struct mc_advert_s advert;
  int64_t clock = mc_wall(t->mc);
  int64_t last = t->mc->advert_last;
  int ret;

  memset(&advert, 0, sizeof(advert));
  advert.kind = PNUT_MESH_NODE_KIND_MESH_NODE_PERSON;
  strlcpy(advert.name, t->mc->name, sizeof(advert.name));

  memset(&work, 0, sizeof(work));
  ret = mc_advert_write(&advert, work.app, sizeof(work.app));
  if (ret > 0)
    {
      last       = clock > last ? clock : last + 1;
      work.which = which;
      work.time  = (uint32_t)last;
      work.len   = ret;
      memcpy(work.secret, t->mc->secret, sizeof(work.secret));
      memcpy(work.pub, t->mc->pub, sizeof(work.pub));
      ret = mc_work(t->mc, false, announce_sign_run, announce_signed, &work,
                    sizeof(work));
      pnut_wipe(&work, sizeof(work));
    }

  if (ret >= 0)
    {
      t->mc->advert_last = last;
      one->state = MC_ANNOUNCE_SIGNING;
      one->clock = clock;
    }
  else if (ret == -EBUSY)
    {
      t->announce.again = now + ANNOUNCE_AGAIN;
    }
  else
    {
      pnut_log(&t->mc->module, PNUT_LOG_ERROR, "No advert made: %d", ret);
      announce_over(t, which, ANNOUNCE_REASON(RADIO), 0);
    }
}

/****************************************************************************
 * Name: announce_near_wait
 *
 * Description:
 *   The ms until the one to the neighbours, from the first time that this is
 *   asked: all that it needs is there then.
 *
 ****************************************************************************/

static uint64_t announce_near_wait(FAR struct mc_traffic_s *t, uint64_t now)
{
  FAR struct mc_announce_s *a = &t->announce;
  uint32_t random;

  if (a->near_due == 0)
    {
      mc_traffic_random(t, &random, sizeof(random));
      random     %= ANNOUNCE_NEAR_MAX - ANNOUNCE_NEAR_MIN + 1;
      a->near_due = now + ANNOUNCE_NEAR_MIN + random;
    }

  return a->near_due > now ? a->near_due - now : 0;
}

/****************************************************************************
 * Name: announce_mesh_wait
 *
 * Description:
 *   The ms until the next one across the mesh, by the clock and what the
 *   layer kept of the last.  One that was made here counts whatever became
 *   of it: an advert that failed is not due again until the next.
 *
 ****************************************************************************/

static uint64_t announce_mesh_wait(FAR struct mc_traffic_s *t, uint64_t now)
{
  uint64_t every = (uint64_t)t->mc->settings.values.advert_hours * 3600;
  int64_t since = mc_wall(t->mc) - t->mc->advert_mesh;
  uint64_t made = t->announce.mesh_made;
  uint64_t wait = 0;

  if (t->mc->advert_mesh != 0 && since > -ANNOUNCE_AHEAD_S &&
      since < (int64_t)every)
    {
      wait = (every - since) * 1000;
    }

  if (made != 0 && made + every * 1000 > now + wait)
    {
      wait = made + every * 1000 - now;
    }

  if (t->announce.near_over + ANNOUNCE_APART > now + wait)
    {
      wait = t->announce.near_over + ANNOUNCE_APART - now;
    }

  return wait;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mc_announce_near
 ****************************************************************************/

void mc_announce_near(FAR struct mc_traffic_s *t)
{
  t->announce.near     = true;
  t->announce.near_due = 0;
}

/****************************************************************************
 * Name: mc_announce_order
 ****************************************************************************/

void mc_announce_order(FAR struct mc_traffic_s *t, uint32_t order,
                       bool neighbours)
{
  FAR struct mc_announce_one_s *one;
  uint8_t reason = ANNOUNCE_REASON(NONE);

  one = &t->announce.ones[neighbours ? MC_ANNOUNCE_NEAR_ORDER :
                                       MC_ANNOUNCE_MESH_ORDER];
  if (!t->run || !t->mc->identity)
    {
      reason = ANNOUNCE_REASON(NOT_ALLOWED);
    }
  else if (!t->mc->clock)
    {
      reason = ANNOUNCE_REASON(NO_CLOCK);
    }
  else if (one->state != MC_ANNOUNCE_NONE)
    {
      reason = ANNOUNCE_REASON(CHANNEL_BUSY);
    }

  if (reason != ANNOUNCE_REASON(NONE))
    {
      announce_report(t, order, ANNOUNCE_RESULT(FAILED), reason, 0);
      return;
    }

  one->state = MC_ANNOUNCE_WANTED;
  one->order = order;
}

/****************************************************************************
 * Name: mc_announce_run
 ****************************************************************************/

uint32_t mc_announce_run(FAR struct mc_traffic_s *t, uint64_t now)
{
  FAR struct mc_announce_s *a = &t->announce;
  uint32_t next = MC_QUEUE_IDLE;
  uint64_t wait;
  int i;

  if (!t->run)
    {
      return MC_QUEUE_IDLE;
    }

  if (!t->on || !t->mc->allowed || !t->mc->clock)
    {
      a->near_due = 0;            /* Many phones may get it back together */
    }
  else if (a->ones[MC_ANNOUNCE_NEAR].state == MC_ANNOUNCE_NONE)
    {
      if (a->near)
        {
          wait = announce_near_wait(t, now);
          if (wait == 0)
            {
              a->near = false;
              a->ones[MC_ANNOUNCE_NEAR].state = MC_ANNOUNCE_WANTED;
            }
          else
            {
              next = (uint32_t)wait;
            }
        }
      else if (a->ones[MC_ANNOUNCE_MESH].state == MC_ANNOUNCE_NONE &&
               t->mc->settings.values.advert_hours > 0)
        {
          wait = announce_mesh_wait(t, now);
          if (wait == 0)
            {
              a->mesh_made = now;
              a->ones[MC_ANNOUNCE_MESH].state = MC_ANNOUNCE_WANTED;
            }
          else
            {
              next = (uint32_t)wait;
            }
        }
    }

  for (i = 0; i < MC_ANNOUNCES; i++)
    {
      if (a->ones[i].state == MC_ANNOUNCE_WANTED && now >= a->again)
        {
          announce_make(t, i, now);
        }
    }

  for (i = 0; i < MC_ANNOUNCES; i++)
    {
      if (a->ones[i].state == MC_ANNOUNCE_WANTED && a->again > now &&
          a->again - now < next)
        {
          next = (uint32_t)(a->again - now);
        }
    }

  return next;
}

/****************************************************************************
 * Name: mc_announce_told, mc_announce_drop
 ****************************************************************************/

void mc_announce_told(FAR struct mc_traffic_s *t,
                      FAR const struct mc_queue_told_s *told)
{
  announce_over(t, told->number, told->reason, told->wait_s);
}

void mc_announce_drop(FAR struct mc_traffic_s *t)
{
  memset(&t->announce, 0, sizeof(t->announce));
}
