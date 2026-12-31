/****************************************************************************
 * pnut-os/src/mesh/mesh_link.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The providers' side of the mesh layer (mesh_link.h).
 *
 * A connection that fails while something is sent on it says so from inside
 * that call.  Whoever called this file then does not expect to hear that the
 * provider is gone, so the timer tells it, right after: it finds each side
 * whose connection is not open any more.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <inttypes.h>
#include <string.h>

#include <pnut/crypto.h>
#include <pnut/log.h>
#include <pnut/msg.h>

#include "mesh_link.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define LINK_CODE(name)  PNUT_MESH_PROVIDER_ERROR_CODE_##name

#define LINK_NOT_YET_S   1        /* A provider asks again after this */
#define LINK_LOOK_MS     1000     /* The first look at one without Orders */
#define LINK_ROOM_MS     200      /* The first try again without room */

#define LINK_TAG_LETTERS 3        /* As Messages takes a transport's */
#define LINK_TEXT_MAX    255      /* A text's bytes */
#define LINK_CHANNELS    32

/* An order's kinds */

#define LINK_RUN         PNUT_MESH_PROVIDER_ORDER_RUN_TAG
#define LINK_STOP        PNUT_MESH_PROVIDER_ORDER_STOP_TAG
#define LINK_TEXT        PNUT_MESH_PROVIDER_ORDER_TEXT_TAG
#define LINK_STORED      PNUT_MESH_PROVIDER_ORDER_STORED_TAG
#define LINK_ADD         PNUT_MESH_PROVIDER_ORDER_ADD_CHANNEL_TAG
#define LINK_REMOVE      PNUT_MESH_PROVIDER_ORDER_REMOVE_CHANNEL_TAG
#define LINK_ADVERTISE   PNUT_MESH_PROVIDER_ORDER_ADVERTISE_TAG
#define LINK_KEYS        PNUT_MESH_PROVIDER_ORDER_MAKE_KEYS_TAG
#define LINK_NODES       PNUT_MESH_PROVIDER_ORDER_NODES_CHANGED_TAG
#define LINK_GIVE_UP     PNUT_MESH_PROVIDER_ORDER_GIVE_UP_TAG

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void link_tick(FAR struct pnut_loop_s *loop,
                      FAR struct pnut_timer_s *timer, FAR void *arg);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: link_wake
 *
 * Description:
 *   Look after the sides in ms at the latest.
 *
 ****************************************************************************/

static void link_wake(FAR struct mesh_link_s *link, uint32_t ms)
{
  int ret;

  if (link->timer != NULL)
    {
      if (link->due <= ms)
        {
          return;
        }

      pnut_timer_cancel(link->module->loop, link->timer);
      link->timer = NULL;
    }

  link->due = ms;
  ret = pnut_timer_start(link->module->loop, ms, 0, link_tick, link,
                         &link->timer);
  if (ret < 0)
    {
      link->timer = NULL;
      pnut_log(link->module, PNUT_LOG_ERROR,
               "No timer for the providers: %d", ret);
    }
}

/****************************************************************************
 * Name: link_watch
 *
 * Description:
 *   A side needs looking after: in ms at the latest, or sooner when another
 *   one does, and from then on after longer and longer waits (link_tick()).
 *
 ****************************************************************************/

static void link_watch(FAR struct mesh_link_s *link, uint32_t ms)
{
  if (link->timer == NULL || ms < link->wait)
    {
      link->wait = ms;
    }

  link_wake(link, link->wait);
}

/****************************************************************************
 * Name: link_refuse
 *
 * Description:
 *   Refuse a request, with the error's code.
 *
 ****************************************************************************/

static void link_refuse(FAR struct mesh_link_s *link,
                        FAR const struct pnut_request_s *req,
                        pnut_mesh_provider_error_code_t code)
{
  FAR const char *text;
  uint32_t wait_s = 0;
  int status = PNUT_STATUS_DENIED;

  switch (code)
    {
      case LINK_CODE(NOT_YET):
        text   = "not ready yet: ask again";
        status = PNUT_STATUS_UNAVAILABLE;
        wait_s = LINK_NOT_YET_S;
        break;

      case LINK_CODE(PERMISSION):
        text = "without " PNUT_MESH_PROVIDER_ATTACH_PERMISSION;
        break;

      case LINK_CODE(BAD_ID):
        text = "not the caller's id, or its files are another's";
        break;

      case LINK_CODE(BAD_DESCRIPTION):
        text   = "a network, a kind of text and its limits are needed";
        status = PNUT_STATUS_INVALID;
        break;

      case LINK_CODE(NOT_ATTACHED):
        text = "this connection is no provider's: attach first";
        break;

      case LINK_CODE(FULL):
        text   = "no room now";
        status = PNUT_STATUS_BUSY;
        break;

      case LINK_CODE(INVALID):
        text   = "something in it does not hold";
        status = PNUT_STATUS_INVALID;
        break;

      case LINK_CODE(KEYS_LOST):
        text = "the file of the keys does not open";
        break;

      default:
        text   = "not on the flash: nothing changed";
        status = PNUT_STATUS_INTERNAL;
        break;
    }

  pnut_mesh_provider_fail_wait(&link->server, req, status, code, wait_s,
                               text);
}

/****************************************************************************
 * Name: link_done
 *
 * Description:
 *   Answer a request whose answer holds nothing but a code.
 *
 ****************************************************************************/

static void link_done(FAR struct mesh_link_s *link,
                      FAR const struct pnut_request_s *req,
                      pnut_mesh_provider_error_code_t code)
{
  static const pnut_mesh_provider_reply_t reply;

  if (code != LINK_CODE(NONE))
    {
      link_refuse(link, req, code);
      return;
    }

  pnut_mesh_provider_report_reply(&link->server, req, PNUT_STATUS_OK,
                                  &reply);
}

/****************************************************************************
 * Name: link_clean
 *
 * Description:
 *   Whether a string is valid UTF-8 without control characters.  Which these
 *   are, a provider that puts broken characters right has to know as it is
 *   here: a check any stricter drops what it has put right.
 *
 * Input Parameters:
 *   lines - Tab and new line may be in it.
 *
 ****************************************************************************/

static bool link_clean(FAR const char *text, bool lines)
{
  FAR const uint8_t *p = (FAR const uint8_t *)text;
  int more;

  while (*p != 0)
    {
      if (*p < 0x80)
        {
          if (*p == 0x7f ||
              (*p < 0x20 && !(lines && (*p == '\t' || *p == '\n'))))
            {
              return false;
            }

          p++;
          continue;
        }

      /* A character's second byte tells most of what is none: one written
       * longer than it needs, half of a pair, one past the last, and
       * U+0080 to U+009F
       */

      if (*p < 0xc2 || *p > 0xf4 ||
          (*p == 0xc2 && p[1] < 0xa0) || (*p == 0xe0 && p[1] < 0xa0) ||
          (*p == 0xed && p[1] > 0x9f) || (*p == 0xf0 && p[1] < 0x90) ||
          (*p == 0xf4 && p[1] > 0x8f))
        {
          return false;
        }

      more = *p < 0xe0 ? 1 : *p < 0xf0 ? 2 : 3;
      for (p++; more > 0; more--, p++)
        {
          if ((*p & 0xc0) != 0x80)
            {
              return false;
            }
        }
    }

  return true;
}

/****************************************************************************
 * Name: link_id
 *
 * Description:
 *   A node's id in the form it is kept in, PNUT_NODE_ID_MAX bytes; false for
 *   one that is none of that mesh's.
 *
 ****************************************************************************/

static bool link_id(FAR const struct mesh_link_side_s *side,
                    FAR const char *id, FAR char *out)
{
  return link_clean(id, false) &&
         pnut_node_id(side->mesh, id, out, PNUT_NODE_ID_MAX) == 0;
}

static bool link_channel(FAR const char *id)
{
  return id[0] != '\0' && link_clean(id, false);
}

/****************************************************************************
 * Name: link_letters
 *
 * Description:
 *   How many characters valid UTF-8 has.
 *
 ****************************************************************************/

static int link_letters(FAR const char *text)
{
  int letters = 0;

  for (; *text != '\0'; text++)
    {
      letters += ((uint8_t)*text & 0xc0) != 0x80;
    }

  return letters;
}

/****************************************************************************
 * Name: link_texts_good, link_described
 *
 * Description:
 *   Whether an Attach says what Messages has to know of a transport.
 *
 ****************************************************************************/

static bool link_texts_good(bool has,
                            FAR const pnut_mesh_provider_texts_t *texts)
{
  return !has ||
         (texts->max >= 1 && texts->max <= LINK_TEXT_MAX &&
          (int)texts->receipt >= PNUT_MESH_PROVIDER_TEXTS_RECEIPT_NONE &&
          (int)texts->receipt <= PNUT_MESH_PROVIDER_TEXTS_RECEIPT_REPEATED);
}

static bool
link_described(FAR const pnut_mesh_provider_attach_request_t *about)
{
  return about->network[0] != '\0' && link_clean(about->network, false) &&
         link_clean(about->tag, false) &&
         link_letters(about->tag) <= LINK_TAG_LETTERS &&
         (about->has_direct || about->has_group) &&
         link_texts_good(about->has_direct, &about->direct) &&
         link_texts_good(about->has_group, &about->group) &&
         about->channels <= LINK_CHANNELS && about->texts >= 1;
}

/****************************************************************************
 * Name: link_find
 *
 * Description:
 *   A mesh's provider, or NULL while none is attached.
 *
 ****************************************************************************/

static FAR struct mesh_link_side_s *link_find(FAR struct mesh_link_s *link,
                                              FAR const char *mesh)
{
  FAR struct mesh_link_side_s *side;
  int i;

  if (!link->serving)
    {
      return NULL;
    }

  for (i = 0; i < MESH_LINK_SIDES; i++)
    {
      side = &link->sides[i];
      if (side->used && strcmp(side->mesh, mesh) == 0)
        {
          return side->over || !pnut_endpoint_open(&side->from) ? NULL :
                                                                  side;
        }
    }

  return NULL;
}

static bool link_same(FAR const struct pnut_endpoint_s *a,
                      FAR const struct pnut_endpoint_s *b)
{
  return a->conn == b->conn && a->gen == b->gen;
}

/****************************************************************************
 * Name: link_side
 *
 * Description:
 *   The provider that a request comes from; NULL for a connection that is
 *   none's, which is told so.
 *
 ****************************************************************************/

static FAR struct mesh_link_side_s *
link_side(FAR struct mesh_link_s *link, FAR const struct pnut_request_s *req)
{
  int i;

  for (i = 0; i < MESH_LINK_SIDES; i++)
    {
      if (link->sides[i].used &&
          link_same(&link->sides[i].from, &req->from))
        {
          return &link->sides[i];
        }
    }

  link_refuse(link, req, LINK_CODE(NOT_ATTACHED));
  return NULL;
}

/****************************************************************************
 * Name: link_broken
 *
 * Description:
 *   Refuse what a provider said and does not hold.  The log has the first of
 *   a provider's, and how many there were as it goes.
 *
 ****************************************************************************/

static void link_broken(FAR struct mesh_link_side_s *side,
                        FAR const struct pnut_request_s *req,
                        FAR const char *what)
{
  if (side->broken++ == 0)
    {
      pnut_log(side->link->module, PNUT_LOG_WARNING,
               "%s said something that does not hold (%s)", side->mesh,
               what);
    }

  link_refuse(side->link, req, LINK_CODE(INVALID));
}

/****************************************************************************
 * Name: link_gone
 *
 * Description:
 *   A provider's time is over.
 *
 ****************************************************************************/

static void link_gone(FAR struct mesh_link_side_s *side)
{
  FAR struct mesh_link_s *link = side->link;
  char mesh[MESH_LINK_MESH_MAX];

  strlcpy(mesh, side->mesh, sizeof(mesh));
  pnut_log(link->module, PNUT_LOG_INFO,
           "%s is gone; refused of what it said: %" PRIu32, mesh,
           side->broken);
  pnut_stream_end(&side->stream, PNUT_STATUS_ENDED);
  memset(side, 0, sizeof(*side));
  link->config.ops->gone(link->config.arg, mesh);
}

/****************************************************************************
 * Name: link_drop
 *
 * Description:
 *   Take a kept order out.
 *
 ****************************************************************************/

static void link_drop(FAR struct mesh_link_side_s *side, int at)
{
  if (side->orders[at].kind == LINK_TEXT)
    {
      memset(&side->texts[side->orders[at].text], 0,
             sizeof(side->texts[0]));
    }

  side->norders--;
  memmove(&side->orders[at], &side->orders[at + 1],
          (side->norders - at) * sizeof(side->orders[0]));
}

/****************************************************************************
 * Name: link_drop_texts
 *
 * Description:
 *   What was ordered of texts is over: the kept ones go, and what gives one
 *   up too.
 *
 ****************************************************************************/

static void link_drop_texts(FAR struct mesh_link_side_s *side)
{
  int i;

  for (i = side->norders - 1; i >= 0; i--)
    {
      if (side->orders[i].kind == LINK_TEXT ||
          side->orders[i].kind == LINK_GIVE_UP)
        {
          link_drop(side, i);
        }
    }
}

/****************************************************************************
 * Name: link_kept
 *
 * Description:
 *   How many orders of a kind wait; and where the one with a number is, or
 *   -1.
 *
 ****************************************************************************/

static int link_kept(FAR const struct mesh_link_side_s *side, uint8_t kind)
{
  int count = 0;
  int i;

  for (i = 0; i < side->norders; i++)
    {
      count += side->orders[i].kind == kind;
    }

  return count;
}

static int link_at(FAR const struct mesh_link_side_s *side, uint8_t kind,
                   uint32_t number)
{
  int i;

  for (i = 0; i < side->norders; i++)
    {
      if (side->orders[i].kind == kind && side->orders[i].number == number)
        {
          return i;
        }
    }

  return -1;
}

/****************************************************************************
 * Name: link_keep
 *
 * Description:
 *   A kept order's place after all others.  There is room: whoever calls has
 *   counted those of its kind.
 *
 ****************************************************************************/

static FAR struct mesh_link_order_s *
link_keep(FAR struct mesh_link_side_s *side, uint8_t kind)
{
  FAR struct mesh_link_order_s *order = &side->orders[side->norders++];

  memset(order, 0, sizeof(*order));
  order->kind = kind;
  return order;
}

/****************************************************************************
 * Name: link_write
 *
 * Description:
 *   The next order, as it goes.
 *
 ****************************************************************************/

static void link_write(FAR struct mesh_link_side_s *side, bool stored,
                       FAR pnut_mesh_provider_order_t *out)
{
  FAR const struct mesh_link_order_s *order = &side->orders[0];
  FAR const struct mesh_link_text_s *text;

  memset(out, 0, sizeof(*out));
  if (stored)
    {
      out->which_kind  = LINK_STORED;
      out->kind.stored = side->stored[0];
      return;
    }

  out->which_kind = order->kind;
  switch (order->kind)
    {
      case LINK_TEXT:
        text = &side->texts[order->text];
        out->kind.text.order = order->number;
        out->kind.text.group = text->group;
        strlcpy(out->kind.text.peer, text->peer,
                sizeof(out->kind.text.peer));
        strlcpy(out->kind.text.text, text->text,
                sizeof(out->kind.text.text));
        break;

      case LINK_ADD:
        out->kind.add_channel.order = order->number;
        break;

      case LINK_REMOVE:
        out->kind.remove_channel.order = order->number;
        strlcpy(out->kind.remove_channel.id, order->channel,
                sizeof(out->kind.remove_channel.id));
        break;

      case LINK_ADVERTISE:
        out->kind.advertise.order      = order->number;
        out->kind.advertise.neighbours = order->neighbours;
        break;

      case LINK_KEYS:
        out->kind.make_keys.order = order->number;
        break;

      case LINK_GIVE_UP:
        out->kind.give_up.order = order->number;
        break;

      default:
        break;                    /* Run, stop, nodes_changed: no more */
    }
}

/****************************************************************************
 * Name: link_flush
 *
 * Description:
 *   Give a provider what waits for it, as far as its credit goes: what
 *   became of the texts that came first, once it was told run or stop.
 *
 ****************************************************************************/

static void link_flush(FAR struct mesh_link_side_s *side)
{
  FAR struct mesh_link_s *link = side->link;
  bool stored;
  int ret;

  link->inside++;
  while (side->stream.open &&
         (side->norders > 0 || (side->told && side->nstored > 0)))
    {
      stored = side->told && side->nstored > 0;
      link_write(side, stored, &link->order);
      ret = pnut_mesh_provider_orders_push(&link->server, &side->stream,
                                           &link->order);
      if (ret == -EAGAIN)
        {
          break;                  /* Credit comes with link_ready() */
        }

      if (ret == -EBUSY)
        {
          link_watch(link, side->full ? link->wait : LINK_ROOM_MS);
          side->full = true;
          break;
        }

      if (!side->stream.open)
        {
          break;                  /* The connection failed: link_closed() */
        }

      if (ret < 0)
        {
          pnut_log(link->module, PNUT_LOG_ERROR,
                   "%s: an order of kind %d cannot be given: %d",
                   side->mesh, (int)link->order.which_kind, ret);
          pnut_stream_end(&side->stream, PNUT_STATUS_INTERNAL);
          side->over = true;
          link_wake(link, 0);
          break;
        }

      side->told = true;
      side->full = false;
      if (stored)
        {
          side->nstored--;
          memmove(&side->stored[0], &side->stored[1],
                  side->nstored * sizeof(side->stored[0]));
        }
      else
        {
          link_drop(side, 0);
        }
    }

  link->inside--;
}

/****************************************************************************
 * Name: link_ready, link_closed
 *
 * Description:
 *   A provider's Orders: credit came; its end, by the provider's own word or
 *   with its connection.
 *
 ****************************************************************************/

static void link_ready(FAR struct pnut_stream_s *stream, FAR void *arg)
{
  link_flush((FAR struct mesh_link_side_s *)arg);
}

static void link_closed(FAR struct pnut_stream_s *stream, int status,
                        FAR void *arg)
{
  FAR struct mesh_link_side_s *side = arg;

  if (side->link->inside > 0)
    {
      link_wake(side->link, 0);
    }
  else
    {
      link_gone(side);
    }
}

/****************************************************************************
 * Name: link_tick
 *
 * Description:
 *   Look after the sides: tell those gone, give what found no room, and look
 *   again while one has no Orders, since nobody tells its end.  The next
 *   look is after twice the wait of this one, unless this one was for a side
 *   that is gone.
 *
 ****************************************************************************/

static void link_tick(FAR struct pnut_loop_s *loop,
                      FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct mesh_link_s *link = arg;
  FAR struct mesh_link_side_s *side;
  int i;

  link->timer = NULL;
  if (link->due > 0)
    {
      link->wait = link->wait < MESH_LINK_WAIT_MAX / 2 ? 2 * link->wait :
                                                         MESH_LINK_WAIT_MAX;
    }

  for (i = 0; i < MESH_LINK_SIDES && link->serving; i++)
    {
      side = &link->sides[i];
      if (!side->used)
        {
          continue;
        }

      if (side->over || !pnut_endpoint_open(&side->from))
        {
          link_gone(side);
        }
      else if (side->stream.open)
        {
          link_flush(side);
        }
      else
        {
          link_watch(link, link->wait);
        }
    }
}

/****************************************************************************
 * Name: link_admit
 *
 * Description:
 *   A provider attaches: the one before it of its id, and the one this
 *   connection was until now, go first.
 *
 ****************************************************************************/

static void
link_admit(FAR struct mesh_link_s *link,
           FAR const struct pnut_request_s *req,
           FAR const pnut_mesh_provider_attach_request_t *about)
{
  FAR struct mesh_link_side_s *side = NULL;
  int ret;
  int i;

  for (i = 0; i < MESH_LINK_SIDES; i++)
    {
      if (link->sides[i].used &&
          (strcmp(link->sides[i].mesh, about->id) == 0 ||
           link_same(&link->sides[i].from, &req->from) ||
           !pnut_endpoint_open(&link->sides[i].from)))
        {
          link_gone(&link->sides[i]);
        }
    }

  for (i = 0; i < MESH_LINK_SIDES && side == NULL; i++)
    {
      if (!link->sides[i].used)
        {
          side = &link->sides[i];
        }
    }

  /* There is one: each side has a connection of its own that is open, and
   * the service has no more of them than there are sides
   */

  if (side == NULL)
    {
      link_refuse(link, req, LINK_CODE(NOT_YET));
      return;
    }

  side->used = true;
  side->link = link;
  side->from = req->from;
  strlcpy(side->mesh, about->id, sizeof(side->mesh));
  pnut_log(link->module, PNUT_LOG_INFO, "%s attached (%d)", side->mesh,
           (int)req->pid);

  memset(&link->out, 0, sizeof(link->out));
  link->config.ops->came(link->config.arg, about, &link->out.start);
  ret = pnut_mesh_provider_attach_reply(&link->server, req, PNUT_STATUS_OK,
                                        &link->out.start);
  pnut_wipe(&link->out, sizeof(link->out));
  if (ret < 0)
    {
      pnut_log(link->module, PNUT_LOG_WARNING, "%s has no Start: %d",
               side->mesh, ret);
    }

  link_watch(link, LINK_LOOK_MS);
}

/****************************************************************************
 * Name: link_attach, link_orders, link_own_node, link_known_channels,
 *       link_known_nodes, link_heard, link_received, link_report,
 *       link_keys, link_channels
 *
 * Description:
 *   The providers' calls.
 *
 ****************************************************************************/

static void link_attach(FAR struct pnut_mesh_provider_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_mesh_provider_attach_request_t *in,
                        FAR void *arg)
{
  FAR struct mesh_link_s *link = arg;
  int ret;

  ret = link->config.ops->who(link->config.arg, req,
                              PNUT_MESH_PROVIDER_ATTACH_PERMISSION, in,
                              sizeof(*in));
  if (ret < 0)
    {
      link_refuse(link, req, LINK_CODE(NOT_YET));
    }
}

static void link_orders(FAR struct pnut_mesh_provider_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_mesh_provider_orders_request_t *in,
                        FAR void *arg)
{
  FAR struct mesh_link_s *link = arg;
  FAR struct mesh_link_side_s *side = link_side(link, req);
  int ret;

  if (side == NULL)
    {
      return;
    }

  /* A second one would leave open what became of the orders on the first */

  if (side->stream.open)
    {
      pnut_mesh_provider_fail(server, req, PNUT_STATUS_BUSY, LINK_CODE(NONE),
                              "its orders go on another stream");
      return;
    }

  ret = pnut_mesh_provider_orders_accept(server, req, &side->stream,
                                         link_ready, link_closed, side);
  if (ret < 0)
    {
      pnut_log(link->module, PNUT_LOG_WARNING, "%s has no orders: %d",
               side->mesh, ret);
      return;                     /* The timer finds its connection closed */
    }

  /* What it is to do goes before all that was kept */

  memmove(&side->orders[1], &side->orders[0],
          side->norders * sizeof(side->orders[0]));
  side->norders++;
  memset(&side->orders[0], 0, sizeof(side->orders[0]));
  side->orders[0].kind = side->runs ? LINK_RUN : LINK_STOP;
  link_flush(side);
}

static void
link_own_node(FAR struct pnut_mesh_provider_server_s *server,
              FAR const struct pnut_request_s *req,
              FAR const pnut_mesh_provider_own_node_request_t *in,
              FAR void *arg)
{
  FAR struct mesh_link_s *link = arg;
  FAR struct mesh_link_side_s *side = link_side(link, req);
  pnut_mesh_provider_own_node_request_t node;

  if (side == NULL)
    {
      return;
    }

  node = *in;
  if (!link_id(side, in->id, node.id) || !link_clean(in->node, false) ||
      !link_clean(in->name, false) || in->group_max > LINK_TEXT_MAX)
    {
      link_broken(side, req, "OwnNode");
      return;
    }

  link_done(link, req, link->config.ops->own_node(link->config.arg,
                                                  side->mesh, &node));
}

static void
link_known_channels(FAR struct pnut_mesh_provider_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_mesh_provider_known_request_t *in,
                    FAR void *arg)
{
  FAR struct mesh_link_s *link = arg;
  FAR struct mesh_link_side_s *side = link_side(link, req);
  pnut_mesh_provider_error_code_t code;

  if (side == NULL)
    {
      return;
    }

  memset(&link->out, 0, sizeof(link->out));
  code = link->config.ops->known_channels(link->config.arg, side->mesh, in,
                                          &link->out.channels);
  if (code == LINK_CODE(NONE))
    {
      pnut_mesh_provider_known_channels_reply(server, req, PNUT_STATUS_OK,
                                              &link->out.channels);
    }
  else
    {
      link_refuse(link, req, code);
    }

  pnut_wipe(&link->out, sizeof(link->out));
}

static void
link_known_nodes(FAR struct pnut_mesh_provider_server_s *server,
                 FAR const struct pnut_request_s *req,
                 FAR const pnut_mesh_provider_known_request_t *in,
                 FAR void *arg)
{
  FAR struct mesh_link_s *link = arg;
  FAR struct mesh_link_side_s *side = link_side(link, req);

  if (side == NULL)
    {
      return;
    }

  memset(&link->out, 0, sizeof(link->out));
  link->config.ops->known_nodes(link->config.arg, side->mesh, in,
                                &link->out.nodes);
  pnut_mesh_provider_known_nodes_reply(server, req, PNUT_STATUS_OK,
                                       &link->out.nodes);
}

static void link_heard(FAR struct pnut_mesh_provider_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_mesh_provider_heard_request_t *in,
                       FAR void *arg)
{
  FAR struct mesh_link_s *link = arg;
  FAR struct mesh_link_side_s *side = link_side(link, req);
  pnut_mesh_provider_heard_request_t heard;

  if (side == NULL)
    {
      return;
    }

  heard = *in;
  if (!link_id(side, in->id, heard.id) || !link_clean(in->name, false))
    {
      link_broken(side, req, "Heard");
      return;
    }

  if ((int)in->kind < PNUT_MESH_NODE_KIND_MESH_NODE_UNKNOWN ||
      (int)in->kind > PNUT_MESH_NODE_KIND_MESH_NODE_SENSOR)
    {
      heard.kind = PNUT_MESH_NODE_KIND_MESH_NODE_UNKNOWN;
    }

  link_done(link, req, link->config.ops->heard(link->config.arg, side->mesh,
                                               &heard));
}

static void
link_received(FAR struct pnut_mesh_provider_server_s *server,
              FAR const struct pnut_request_s *req,
              FAR const pnut_mesh_provider_received_request_t *in,
              FAR void *arg)
{
  FAR struct mesh_link_s *link = arg;
  FAR struct mesh_link_side_s *side = link_side(link, req);
  pnut_mesh_provider_received_request_t text;

  if (side == NULL)
    {
      return;
    }

  text = *in;
  if ((in->group ? !link_channel(in->peer) :
                   !link_id(side, in->peer, text.peer)) ||
      in->key[0] == '\0' || !link_clean(in->key, false) ||
      !link_clean(in->sender, false) || !link_clean(in->text, true))
    {
      link_broken(side, req, "Received");
      return;
    }

  if (!in->group)
    {
      text.sender[0] = '\0';
    }

  link_done(link, req, link->config.ops->received(link->config.arg,
                                                  side->mesh, &text));
}

static void link_report(FAR struct pnut_mesh_provider_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_mesh_provider_report_request_t *in,
                        FAR void *arg)
{
  FAR struct mesh_link_s *link = arg;
  FAR struct mesh_link_side_s *side = link_side(link, req);

  if (side == NULL)
    {
      return;
    }

  if ((int)in->result < PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_DONE ||
      (int)in->result > PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_FAILED ||
      (int)in->how < PNUT_MESH_PROVIDER_TEXTS_RECEIPT_NONE ||
      (int)in->how > PNUT_MESH_PROVIDER_TEXTS_RECEIPT_REPEATED ||
      !link_clean(in->channel, false))
    {
      link_broken(side, req, "Report");
      return;
    }

  link->config.ops->report(link->config.arg, side->mesh, in);
  link_done(link, req, LINK_CODE(NONE));
}

static void link_keys(FAR struct pnut_mesh_provider_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_mesh_provider_keys_request_t *in,
                      FAR void *arg)
{
  FAR struct mesh_link_s *link = arg;
  FAR struct mesh_link_side_s *side = link_side(link, req);
  bool identity = in->channel[0] == '\0';

  if (side == NULL)
    {
      return;
    }

  if (in->key.size == 0 || !link_clean(in->channel, false) ||
      (!identity && in->key.size > MESH_LINK_KEY_MAX))
    {
      link_broken(side, req, "Keys");
      return;
    }

  /* One at a time: which texts are over is told by the answer */

  if (identity && side->renewing)
    {
      pnut_mesh_provider_fail(server, req, PNUT_STATUS_BUSY, LINK_CODE(NONE),
                              "an identity is being saved");
      return;
    }

  if (identity)
    {
      side->renewing = true;
      side->renewal  = *req;
    }

  link->config.ops->keys(link->config.arg, side->mesh, req, in);
}

static void
link_channels(FAR struct pnut_mesh_provider_server_s *server,
              FAR const struct pnut_request_s *req,
              FAR const pnut_mesh_provider_channels_request_t *in,
              FAR void *arg)
{
  FAR struct mesh_link_s *link = arg;
  FAR struct mesh_link_side_s *side = link_side(link, req);
  FAR const pnut_mesh_channel_t *channel;
  bool good = true;
  int i;
  int k;

  if (side == NULL)
    {
      return;
    }

  for (i = 0; i < in->channels_count && good; i++)
    {
      channel = &in->channels[i];
      good = link_channel(channel->id) && link_clean(channel->name, false) &&
             (int)channel->kind >= PNUT_MESH_CHANNEL_KIND_PUBLIC &&
             (int)channel->kind <= PNUT_MESH_CHANNEL_KIND_PRIVATE;
      for (k = 0; k < i && good; k++)
        {
          good = strcmp(channel->id, in->channels[k].id) != 0;
        }
    }

  if (!good)
    {
      link_broken(side, req, "Channels");
      return;
    }

  link->config.ops->channels(link->config.arg, side->mesh, req, in);
}

static const struct pnut_mesh_provider_handlers_s g_link_handlers =
{
  .attach         = link_attach,
  .orders         = link_orders,
  .own_node       = link_own_node,
  .known_channels = link_known_channels,
  .known_nodes    = link_known_nodes,
  .heard          = link_heard,
  .received       = link_received,
  .report         = link_report,
  .keys           = link_keys,
  .channels       = link_channels,
};

/****************************************************************************
 * Name: link_number
 *
 * Description:
 *   The next order's number.
 *
 ****************************************************************************/

static uint32_t link_number(FAR struct mesh_link_s *link)
{
  link->number = link->number == UINT32_MAX ? 1 : link->number + 1;
  return link->number;
}

/****************************************************************************
 * Name: link_change
 *
 * Description:
 *   Keep a numbered order that is no text's, or say that it cannot be.
 *
 ****************************************************************************/

static int link_change(FAR struct mesh_link_s *link, FAR const char *mesh,
                       uint8_t kind, bool neighbours,
                       FAR const char *channel, FAR uint32_t *number)
{
  FAR struct mesh_link_side_s *side = link_find(link, mesh);
  FAR struct mesh_link_order_s *order;

  if (side == NULL)
    {
      return -ENOTCONN;
    }

  if (link_kept(side, LINK_ADD) + link_kept(side, LINK_REMOVE) +
      link_kept(side, LINK_ADVERTISE) + link_kept(side, LINK_KEYS) >=
      MESH_LINK_CHANGES)
    {
      return -EBUSY;
    }

  order             = link_keep(side, kind);
  order->number     = link_number(link);
  order->neighbours = neighbours;
  strlcpy(order->channel, channel, sizeof(order->channel));
  *number = order->number;
  link_flush(side);
  return 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_link_open, mesh_link_close
 ****************************************************************************/

int mesh_link_open(FAR struct mesh_link_s *link,
                   FAR struct pnut_module_s *module,
                   FAR const struct mesh_link_config_s *config)
{
  int ret;

  memset(link, 0, sizeof(*link));
  link->module = module;
  link->config = *config;
  if (config->conns == 0 || config->conns > MESH_LINK_SIDES)
    {
      return -EINVAL;
    }

  ret = pnut_mesh_provider_serve(module->loop, config->service,
                                 config->conns, &g_link_handlers, link,
                                 &link->server);
  if (ret < 0)
    {
      return ret;
    }

  pnut_service_percaller(link->server.service, config->percaller);
  link->serving = true;
  return ret;
}

void mesh_link_close(FAR struct mesh_link_s *link)
{
  if (!link->serving)
    {
      return;
    }

  link->serving = false;
  if (link->timer != NULL)
    {
      pnut_timer_cancel(link->module->loop, link->timer);
      link->timer = NULL;
    }

  pnut_mesh_provider_close(&link->server);
  memset(link->sides, 0, sizeof(link->sides));
}

/****************************************************************************
 * Name: mesh_link_told
 ****************************************************************************/

void mesh_link_told(FAR struct mesh_link_s *link,
                    FAR const struct pnut_request_s *req, FAR const void *in,
                    FAR const char *program, bool permitted)
{
  pnut_mesh_provider_attach_request_t about;
  pnut_mesh_provider_error_code_t code = LINK_CODE(NONE);

  if (!link->serving || !pnut_endpoint_open(&req->from))
    {
      return;
    }

  memcpy(&about, in, sizeof(about));
  if (program == NULL)
    {
      code = LINK_CODE(NOT_YET);
    }
  else if (!permitted)
    {
      code = LINK_CODE(PERMISSION);
    }
  else if (about.id[0] == '\0' || strcmp(about.id, program) != 0)
    {
      code = LINK_CODE(BAD_ID);
    }
  else if (!link_described(&about))
    {
      code = LINK_CODE(BAD_DESCRIPTION);
    }

  if (code == LINK_CODE(NONE))
    {
      code = link->config.ops->may(link->config.arg, about.id);
    }

  if (code != LINK_CODE(NONE))
    {
      pnut_log(link->module, code == LINK_CODE(NOT_YET) ? PNUT_LOG_DEBUG :
                                                          PNUT_LOG_INFO,
               "%s (%d) does not attach: %d",
               program == NULL || program[0] == '\0' ? "No program" :
                                                       program,
               (int)req->pid, (int)code);
      link_refuse(link, req, code);
      return;
    }

  if (about.texts > MESH_LINK_TEXTS)
    {
      about.texts = MESH_LINK_TEXTS;
    }

  link_admit(link, req, &about);
}

/****************************************************************************
 * Name: mesh_link_answer
 ****************************************************************************/

void mesh_link_answer(FAR struct mesh_link_s *link,
                      FAR const struct pnut_request_s *req,
                      pnut_mesh_provider_error_code_t code)
{
  FAR struct mesh_link_side_s *side;
  int i;

  if (!link->serving)
    {
      return;
    }

  for (i = 0; i < MESH_LINK_SIDES; i++)
    {
      side = &link->sides[i];
      if (side->used && side->renewing &&
          link_same(&side->renewal.from, &req->from) &&
          side->renewal.seq == req->seq)
        {
          side->renewing = false;
          if (code == LINK_CODE(NONE))
            {
              link_drop_texts(side);
            }
        }
    }

  link->inside++;
  link_done(link, req, code);
  link->inside--;
}

/****************************************************************************
 * Name: mesh_link_attached
 ****************************************************************************/

bool mesh_link_attached(FAR struct mesh_link_s *link, FAR const char *mesh)
{
  return link_find(link, mesh) != NULL;
}

/****************************************************************************
 * Name: mesh_link_run, mesh_link_stop
 ****************************************************************************/

int mesh_link_run(FAR struct mesh_link_s *link, FAR const char *mesh)
{
  FAR struct mesh_link_side_s *side = link_find(link, mesh);

  if (side == NULL)
    {
      return -ENOTCONN;
    }

  if (side->runs)
    {
      return 0;
    }

  /* Before Orders is open it is only remembered.  A stop that waits is not
   * taken back: it ends the texts the provider has.
   */

  side->runs = true;
  if (side->stream.open)
    {
      if (side->told)
        {
          link_keep(side, LINK_RUN);
        }
      else
        {
          side->orders[0].kind = LINK_RUN;
        }

      link_flush(side);
    }

  return 0;
}

int mesh_link_stop(FAR struct mesh_link_s *link, FAR const char *mesh)
{
  FAR struct mesh_link_side_s *side = link_find(link, mesh);
  int at;

  if (side == NULL)
    {
      return -ENOTCONN;
    }

  link_drop_texts(side);
  if (!side->runs)
    {
      return 0;
    }

  side->runs = false;
  if (side->stream.open)
    {
      at = link_at(side, LINK_RUN, 0);
      if (!side->told)
        {
          side->orders[0].kind = LINK_STOP;
        }
      else if (at >= 0)
        {
          link_drop(side, at);    /* It never ran */
        }
      else
        {
          link_keep(side, LINK_STOP);
        }

      link_flush(side);
    }

  return 0;
}

/****************************************************************************
 * Name: mesh_link_text, mesh_link_add_channel, mesh_link_remove_channel,
 *       mesh_link_advertise, mesh_link_make_keys
 ****************************************************************************/

int mesh_link_text(FAR struct mesh_link_s *link, FAR const char *mesh,
                   FAR const char *peer, bool group, FAR const char *text,
                   FAR uint32_t *order)
{
  FAR struct mesh_link_side_s *side = link_find(link, mesh);
  FAR struct mesh_link_order_s *kept;
  int i;

  if (side == NULL)
    {
      return -ENOTCONN;
    }

  if (peer[0] == '\0' || text[0] == '\0' ||
      strlen(peer) >= sizeof(side->texts[0].peer) ||
      strlen(text) >= sizeof(side->texts[0].text))
    {
      return -EINVAL;
    }

  for (i = 0; i < MESH_LINK_TEXTS && side->texts[i].used; i++)
    {
    }

  if (i == MESH_LINK_TEXTS)
    {
      return -EBUSY;
    }

  side->texts[i].used  = true;
  side->texts[i].group = group;
  strlcpy(side->texts[i].peer, peer, sizeof(side->texts[i].peer));
  strlcpy(side->texts[i].text, text, sizeof(side->texts[i].text));

  kept         = link_keep(side, LINK_TEXT);
  kept->text   = (uint8_t)i;
  kept->number = link_number(link);
  *order       = kept->number;
  link_flush(side);
  return 0;
}

int mesh_link_add_channel(FAR struct mesh_link_s *link, FAR const char *mesh,
                          FAR uint32_t *order)
{
  return link_change(link, mesh, LINK_ADD, false, "", order);
}

int mesh_link_remove_channel(FAR struct mesh_link_s *link,
                             FAR const char *mesh, FAR const char *channel,
                             FAR uint32_t *order)
{
  if (channel[0] == '\0' || strlen(channel) >= MESH_LINK_CHANNEL_MAX)
    {
      return -EINVAL;
    }

  return link_change(link, mesh, LINK_REMOVE, false, channel, order);
}

int mesh_link_advertise(FAR struct mesh_link_s *link, FAR const char *mesh,
                        bool neighbours, FAR uint32_t *order)
{
  return link_change(link, mesh, LINK_ADVERTISE, neighbours, "", order);
}

int mesh_link_make_keys(FAR struct mesh_link_s *link, FAR const char *mesh,
                        FAR uint32_t *order)
{
  return link_change(link, mesh, LINK_KEYS, false, "", order);
}

/****************************************************************************
 * Name: mesh_link_give_up
 ****************************************************************************/

int mesh_link_give_up(FAR struct mesh_link_s *link, FAR const char *mesh,
                      uint32_t order)
{
  FAR struct mesh_link_side_s *side = link_find(link, mesh);
  int at;

  if (side == NULL)
    {
      return -ENOTCONN;
    }

  at = link_at(side, LINK_TEXT, order);
  if (at >= 0)
    {
      link_drop(side, at);
      return 0;
    }

  if (link_at(side, LINK_GIVE_UP, order) >= 0)
    {
      return 0;
    }

  if (link_kept(side, LINK_GIVE_UP) >= MESH_LINK_TEXTS)
    {
      return -EBUSY;
    }

  link_keep(side, LINK_GIVE_UP)->number = order;
  link_flush(side);
  return 0;
}

/****************************************************************************
 * Name: mesh_link_stored
 ****************************************************************************/

int mesh_link_stored(FAR struct mesh_link_s *link, FAR const char *mesh,
                     FAR const char *key, bool kept)
{
  FAR struct mesh_link_side_s *side = link_find(link, mesh);
  FAR pnut_mesh_provider_stored_t *stored;
  int i;

  if (side == NULL)
    {
      return -ENOTCONN;
    }

  if (key[0] == '\0' || strlen(key) >= sizeof(stored->key))
    {
      return -EINVAL;
    }

  for (i = 0; i < side->nstored; i++)
    {
      if (strcmp(side->stored[i].key, key) == 0)
        {
          side->stored[i].kept = kept;
          return 0;
        }
    }

  if (side->nstored == MESH_LINK_STORED)
    {
      side->nstored--;
      memmove(&side->stored[0], &side->stored[1],
              side->nstored * sizeof(side->stored[0]));
    }

  stored = &side->stored[side->nstored++];
  strlcpy(stored->key, key, sizeof(stored->key));
  stored->kept = kept;
  link_flush(side);
  return 0;
}

/****************************************************************************
 * Name: mesh_link_nodes_changed
 ****************************************************************************/

int mesh_link_nodes_changed(FAR struct mesh_link_s *link,
                            FAR const char *mesh)
{
  FAR struct mesh_link_side_s *side = link_find(link, mesh);

  if (side == NULL)
    {
      return -ENOTCONN;
    }

  if (link_kept(side, LINK_NODES) == 0)
    {
      link_keep(side, LINK_NODES);
      link_flush(side);
    }

  return 0;
}
