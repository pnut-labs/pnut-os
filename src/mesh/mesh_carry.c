/****************************************************************************
 * pnut-os/src/mesh/mesh_carry.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The mesh layer's side of Messages (mesh_carry.h).
 *
 * Whatever changes only notes what Messages has to hear, and carry_next()
 * makes the calls: the one that goes first of all that wait, when none is
 * under way.  An answer clears what it was for, or leaves it to be asked
 * again.  So nothing is lost when a connection is: all of it still waits.
 *
 * A text under way has a slot, and Messages is given credit for the slots
 * that are free, no more: so a text that comes always finds one, and there
 * are never more orders than the provider works on.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pnut/client.h>
#include <pnut/log.h>
#include <pnut/msg.h>

#include "mesh_carry.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* From the system's set of icons */

#define CARRY_ICON      "lora"

/* A busy Messages: the longest wait, in first ones */

#define CARRY_BUSY_MAX  10

#define CARRY_READY     PNUT_MESSAGES_TRANSPORT_STATE_READY
#define CARRY_WAITING   PNUT_MESSAGES_TRANSPORT_STATE_WAITING
#define CARRY_QUIET     PNUT_MESSAGES_TRANSPORT_STATE_QUIET

#define CARRY_SENT      PNUT_MESSAGES_MESSAGE_STATUS_SENT
#define CARRY_DELIVERED PNUT_MESSAGES_MESSAGE_STATUS_DELIVERED
#define CARRY_FAILED    PNUT_MESSAGES_MESSAGE_STATUS_FAILED

#define CARRY_NEVER     UINT64_MAX

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* What an answer comes to; the first four: the same is asked again */

enum carry_answer_e
{
  CARRY_LOST = 0,                 /* No connection: once there is one */
  CARRY_NO_ANSWER,
  CARRY_IS_BUSY,
  CARRY_UNKNOWN,                  /* The transport is not registered */
  CARRY_OK,
  CARRY_GONE,                     /* No such message or conversation */
  CARRY_NO_STORE,                 /* Its flash failed, or it is full */
  CARRY_REFUSED
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void carry_next(FAR struct mesh_carry_s *carry);
static void carry_answered(FAR struct mesh_carry_s *carry, int answer);
static int carry_answer(int status, FAR const pnut_error_t *err);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint64_t carry_now(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static FAR struct mesh_carry_mesh_s *
carry_find(FAR const struct mesh_carry_s *carry, FAR const char *mesh)
{
  int i;

  for (i = 0; i < MESH_CARRY_MESHES; i++)
    {
      if (carry->meshes[i] != NULL &&
          strcmp(carry->meshes[i]->mesh, mesh) == 0)
        {
          return carry->meshes[i];
        }
    }

  return NULL;
}

/****************************************************************************
 * Name: carry_slot, carry_ordered, carry_used
 *
 * Description:
 *   The slot of a text, or of an order, or NULL; how many are taken.
 *
 ****************************************************************************/

static FAR struct mesh_carry_slot_s *
carry_slot(FAR struct mesh_carry_mesh_s *m, uint64_t message)
{
  int i;

  for (i = 0; i < MESH_CARRY_TEXTS; i++)
    {
      if (m->slots[i].used && m->slots[i].message == message)
        {
          return &m->slots[i];
        }
    }

  return NULL;
}

static FAR struct mesh_carry_slot_s *
carry_ordered(FAR struct mesh_carry_mesh_s *m, uint32_t order)
{
  int i;

  for (i = 0; i < MESH_CARRY_TEXTS; i++)
    {
      if (m->slots[i].used && m->slots[i].order == order)
        {
          return &m->slots[i];
        }
    }

  return NULL;
}

static int carry_used(FAR const struct mesh_carry_mesh_s *m)
{
  int used = 0;
  int i;

  for (i = 0; i < MESH_CARRY_TEXTS; i++)
    {
      used += m->slots[i].used;
    }

  return used;
}

/* The state Messages is to have: a mesh that is closing waits, whatever it
 * is else, until its Take has ended (carry_close()); and whether it was
 * told that
 */

static uint8_t carry_said(FAR const struct mesh_carry_mesh_s *m)
{
  return m->closing && m->open && m->state == CARRY_READY ? CARRY_WAITING :
                                                            m->state;
}

static bool carry_heard(FAR const struct mesh_carry_mesh_s *m)
{
  return m->told == carry_said(m) && strcmp(m->told_reason, m->reason) == 0;
}

/* Whether the other side ever says that a text of the kind arrived */

static bool carry_receipts(FAR const struct mesh_carry_mesh_s *m, bool group)
{
  return (group ? m->about.group.receipt : m->about.direct.receipt) !=
         PNUT_MESSAGES_MESSAGE_RECEIPT_NO_RECEIPT;
}

/****************************************************************************
 * Name: carry_learn
 *
 * Description:
 *   What is known now of a text under way, to be told: only what goes
 *   further than what was known.  A receipt goes past everything: the text
 *   is there, whatever was thought of it.
 *
 ****************************************************************************/

static int carry_rank(uint8_t status)
{
  return status == CARRY_DELIVERED ? 3 : status == CARRY_FAILED ? 2 :
         status == CARRY_SENT ? 1 : 0;
}

static void carry_learn(FAR struct mesh_carry_slot_s *slot, uint8_t status,
                        uint8_t receipt, FAR const char *reason)
{
  if (carry_rank(status) > carry_rank(slot->status))
    {
      slot->status  = status;
      slot->receipt = receipt;
      slot->tell    = true;
      strlcpy(slot->reason, reason, sizeof(slot->reason));
    }
}

/****************************************************************************
 * Name: carry_worth, carry_keep, carry_free
 *
 * Description:
 *   An order that ended without its receipt, remembered in case it still
 *   comes, in the place worth least (carry_worth()): a free one, then the
 *   one that ended first, and last one whose late receipt Messages has not
 *   heard yet; and a slot given back, its order remembered so.
 *
 ****************************************************************************/

static uint64_t carry_worth(FAR const struct mesh_carry_s *carry, int i)
{
  FAR const struct mesh_carry_late_s *late = &carry->lates[i];
  bool untold = late->tell || (carry->call.kind == MESH_CALL_LATE &&
                               carry->call.place == i);

  return late->order == 0 ? 0 : late->when + (untold ? CARRY_NEVER / 2 : 0);
}

static void carry_keep(FAR struct mesh_carry_s *carry,
                       FAR struct mesh_carry_mesh_s *m,
                       FAR const struct mesh_carry_slot_s *slot)
{
  FAR struct mesh_carry_late_s *place;
  int least = 0;
  int i;

  for (i = 1; i < MESH_CARRY_LATE; i++)
    {
      least = carry_worth(carry, i) < carry_worth(carry, least) ? i : least;
    }

  place = &carry->lates[least];
  memset(place, 0, sizeof(*place));
  place->order        = slot->order;
  place->mesh         = m;
  place->conversation = slot->conversation;
  place->message      = slot->message;
  place->when         = carry_now();
}

static void carry_free(FAR struct mesh_carry_s *carry,
                       FAR struct mesh_carry_mesh_s *m,
                       FAR struct mesh_carry_slot_s *slot)
{
  if (slot->order != 0 && slot->status != CARRY_DELIVERED &&
      carry_receipts(m, slot->group))
    {
      carry_keep(carry, m, slot);
    }

  memset(slot, 0, sizeof(*slot));
}

/****************************************************************************
 * Name: carry_give_up
 *
 * Description:
 *   The order of a slot given up, unless nothing more comes of it anyway.
 *   The slot is put in order before, since the caller's function may call
 *   this file again, and take the slot away.
 *
 ****************************************************************************/

static void carry_give_up(FAR struct mesh_carry_s *carry,
                          FAR struct mesh_carry_mesh_s *m,
                          FAR struct mesh_carry_slot_s *slot)
{
  uint32_t order = slot->over ? 0 : slot->order;

  slot->over = true;
  if (order != 0)
    {
      carry->config.ops->give_up(carry->config.arg, m->mesh, order);
    }
}

/****************************************************************************
 * Name: carry_code
 *
 * Description:
 *   A provider's reason as one of Messages' codes (RFC 0029).
 *
 ****************************************************************************/

static FAR const char *carry_code(int reason, FAR const char *why)
{
  switch (reason)
    {
      case PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_NO_ANSWER:
        return "no-answer";

      case PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_CHANNEL_BUSY:
        return "radio-busy";

      case PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_AIR_TIME:
        return "air-time";

      case PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_NOT_ALLOWED:
        return why != NULL && why[0] != '\0' ? why : "not-sent";

      default:
        return "not-sent";
    }
}

static uint8_t carry_receipt(int how)
{
  switch (how)
    {
      case PNUT_MESH_PROVIDER_TEXTS_RECEIPT_ACKNOWLEDGED:
        return PNUT_MESSAGES_MESSAGE_RECEIPT_ACKNOWLEDGED;

      case PNUT_MESH_PROVIDER_TEXTS_RECEIPT_REPEATED:
        return PNUT_MESSAGES_MESSAGE_RECEIPT_REPEATED;

      default:
        return PNUT_MESSAGES_MESSAGE_RECEIPT_NO_RECEIPT;
    }
}

/****************************************************************************
 * Name: carry_late
 *
 * Description:
 *   The receipt of an order that had ended: told, for as long as it counts.
 *   Where the text was sent again meanwhile, that order is given up, and
 *   its slot tells it.
 *
 ****************************************************************************/

static bool carry_late(FAR struct mesh_carry_s *carry,
                       FAR struct mesh_carry_mesh_s *m,
                       FAR const pnut_mesh_provider_report_request_t *in)
{
  FAR struct mesh_carry_late_s *late = NULL;
  FAR struct mesh_carry_slot_s *slot;
  int i;

  for (i = 0; i < MESH_CARRY_LATE && late == NULL; i++)
    {
      if (carry->lates[i].order == in->order && carry->lates[i].mesh == m)
        {
          late = &carry->lates[i];
        }
    }

  if (late == NULL)
    {
      return false;
    }

  if (in->result != PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_DELIVERED ||
      late->delivered || carry_now() - late->when > carry->config.receipt)
    {
      return true;
    }

  pnut_log(carry->module, PNUT_LOG_INFO,
           "A text over %s arrived after all", m->about.label);
  slot = carry_slot(m, late->message);
  if (slot != NULL)
    {
      late->order = 0;
      carry_learn(slot, CARRY_DELIVERED, carry_receipt(in->how), "");
      carry_give_up(carry, m, slot);
      return true;
    }

  late->delivered = true;
  late->tell      = true;
  late->receipt   = carry_receipt(in->how);
  return true;
}

/* The channel a text of the owner's goes into, described again: Messages may
 * have had no room to remember it, or could not write what it is
 */

static void carry_wrote(FAR struct mesh_carry_mesh_s *m,
                        FAR const char *channel)
{
  int i;

  for (i = 0; i < m->nchannels; i++)
    {
      m->channels[i].tell = m->channels[i].tell ||
                            strcmp(m->channels[i].channel.id, channel) == 0;
    }
}

/****************************************************************************
 * Name: carry_order
 *
 * Description:
 *   A text Messages hands over, in a slot, and ordered of its provider.
 *   One under way already was sent again by its owner: the older order is
 *   given up.  One that arrived meanwhile is told so, not ordered; nor is
 *   one for a mesh that went quiet, which fails with its reason.
 *
 *   Nor is one whose mesh is closing: it never went, and is told so.  Not
 *   where its older order is under way, which may have gone: Messages marks
 *   that one with the others as the Take ends.
 *
 ****************************************************************************/

static void carry_order(FAR struct mesh_carry_s *carry,
                        FAR struct mesh_carry_mesh_s *m,
                        FAR const pnut_messages_queued_t *item)
{
  FAR struct mesh_carry_slot_s *slot = carry_slot(m, item->message);
  uint64_t message = item->message;
  uint32_t order;
  int i;

  if (slot != NULL && slot->status == CARRY_DELIVERED)
    {
      slot->tell = true;
      return;
    }

  if (slot != NULL && m->closing)
    {
      return;
    }

  if (slot != NULL)
    {
      struct mesh_carry_slot_s older = *slot;

      carry_free(carry, m, slot);
      carry_give_up(carry, m, &older);
      if (m->closing || !m->open)
        {
          return;                 /* The provider went over it */
        }
    }

  slot = NULL;
  for (i = 0; i < MESH_CARRY_TEXTS && slot == NULL; i++)
    {
      slot = m->slots[i].used ? NULL : &m->slots[i];
    }

  if (slot == NULL)
    {
      pnut_log(carry->module, PNUT_LOG_ERROR,
               "A text without credit for it, over %s", m->about.label);
      return;
    }

  slot->used         = true;
  slot->group        = item->group;
  slot->conversation = item->conversation;
  slot->message      = message;
  if (item->group)
    {
      carry_wrote(m, item->peer);
    }

  for (i = 0; i < MESH_CARRY_LATE; i++)
    {
      if (carry->lates[i].order != 0 && carry->lates[i].mesh == m &&
          carry->lates[i].message == message && carry->lates[i].delivered)
        {
          slot->over = true;
          carry_learn(slot, CARRY_DELIVERED, carry->lates[i].receipt, "");
          return;
        }
    }

  if (m->state == CARRY_QUIET)
    {
      slot->over = true;
      carry_learn(slot, CARRY_FAILED, 0, m->reason);
      return;
    }

  if (m->closing)
    {
      pnut_log(carry->module, PNUT_LOG_INFO,
               "A text over %s came as its mesh closed: not sent",
               m->about.label);
      slot->over = true;
      carry_learn(slot, CARRY_FAILED, 0, "not-sent");
      return;
    }

  order = carry->config.ops->send(carry->config.arg, m->mesh, item);
  if (!slot->used || slot->message != message)
    {
      /* Its provider went meanwhile, and the slot with it */

      if (order != 0)
        {
          carry->config.ops->give_up(carry->config.arg, m->mesh, order);
        }

      return;
    }

  slot->order = order;
  if (order == 0)
    {
      slot->over = true;
      carry_learn(slot, CARRY_FAILED, 0, "not-sent");
    }
  else if (m->closing)
    {
      carry_give_up(carry, m, slot);
    }
}

/****************************************************************************
 * Name: carry_opened, carry_item
 *
 * Description:
 *   The Take's answer, and what comes by it: a text, or its end.
 *
 ****************************************************************************/

static void carry_opened(FAR struct pnut_messages_client_s *client,
                         int status, FAR const pnut_error_t *err,
                         FAR void *arg)
{
  FAR struct mesh_carry_mesh_s *m = arg;

  carry_answered(m->carry, carry_answer(status, err));
}

static void carry_item(FAR struct pnut_messages_client_s *client, int status,
                       FAR const pnut_messages_queued_t *item, FAR void *arg)
{
  FAR struct mesh_carry_mesh_s *m = arg;
  FAR struct mesh_carry_s *carry = m->carry;

  if (status != PNUT_STATUS_OK)
    {
      m->open   = false;
      m->credit = 0;
      m->reopen = carry_now() + carry->config.again;
    }
  else
    {
      m->credit -= m->credit > 0;
      carry_order(carry, m, item);
    }

  carry_next(carry);
}

/****************************************************************************
 * Name: carry_answer
 *
 * Description:
 *   What an answer comes to.  The library's own have no detail.
 *
 ****************************************************************************/

static int carry_answer(int status, FAR const pnut_error_t *err)
{
  uint32_t code = err != NULL ? err->code : 0;

  if (status == PNUT_STATUS_OK)
    {
      return CARRY_OK;
    }

  if (status == PNUT_STATUS_TIMEOUT)
    {
      return CARRY_NO_ANSWER;
    }

  switch (code)
    {
      case PNUT_MESSAGES_ERROR_CODE_UNREGISTERED:
        return CARRY_UNKNOWN;

      case PNUT_MESSAGES_ERROR_CODE_NOT_FOUND:
        return CARRY_GONE;

      case PNUT_MESSAGES_ERROR_CODE_FULL:
      case PNUT_MESSAGES_ERROR_CODE_STORE:
        return CARRY_NO_STORE;

      default:
        break;
    }

  return status == PNUT_STATUS_BUSY ? CARRY_IS_BUSY :
         status == PNUT_STATUS_UNAVAILABLE ? CARRY_LOST : CARRY_REFUSED;
}

static void carry_done(FAR struct pnut_messages_client_s *client, int status,
                       FAR const pnut_messages_reply_t *out,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  carry_answered(arg, carry_answer(status, err));
}

static void carry_delivered(FAR struct pnut_messages_client_s *client,
                            int status,
                            FAR const pnut_messages_delivered_t *out,
                            FAR const pnut_error_t *err, FAR void *arg)
{
  carry_answered(arg, carry_answer(status, err));
}

/****************************************************************************
 * Name: carry_registered
 *
 * Description:
 *   A registration's answer.  New on this connection: its channels are
 *   said again.  One that has no answer, is refused, or finds Messages busy
 *   time after time (it has places for eight), lets the others go first: as
 *   the first in the line it would hold all of them up.  A state that it
 *   was the first to say is not told then.
 *
 ****************************************************************************/

static void carry_registered(FAR struct mesh_carry_s *carry,
                             FAR struct mesh_carry_mesh_s *m, int answer)
{
  int i;

  if (answer == CARRY_OK)
    {
      for (i = 0; i < m->nchannels && !m->registered; i++)
        {
          m->channels[i].tell = true;
        }

      m->registered = true;
      m->tries      = 0;
      return;
    }

  m->anew = m->registered;
  m->told = carry->call.heard ? m->told : UINT8_MAX;
  if (answer == CARRY_NO_ANSWER)
    {
      m->later = carry_now() + carry->config.again;
      return;
    }

  if (answer < CARRY_OK &&
      (answer != CARRY_IS_BUSY || ++m->tries < MESH_CARRY_TRIES))
    {
      return;
    }

  m->tries = 0;
  m->later = carry_now() + carry->config.later;
  pnut_log(carry->module, PNUT_LOG_WARNING,
           "Messages does not take the transport %s: again in %u ms",
           m->mesh, (unsigned)carry->config.later);
}

/****************************************************************************
 * Name: carry_told, carry_late_told
 *
 * Description:
 *   A report's answer: of a text under way, whose slot is free once nothing
 *   more comes of its order; or of a late receipt, which is remembered
 *   until its place is needed, for a text that crosses it.
 *
 ****************************************************************************/

static void carry_told(FAR struct mesh_carry_s *carry,
                       FAR struct mesh_carry_mesh_s *m, int answer)
{
  FAR struct mesh_carry_slot_s *slot = &m->slots[carry->call.place];

  /* Sent again meanwhile: the slot is the newer order's */

  if (!slot->used || slot->message != carry->call.message ||
      slot->order != carry->call.order)
    {
      return;
    }

  if (answer < CARRY_OK || answer == CARRY_NO_STORE)
    {
      slot->tell  = true;
      slot->later = answer == CARRY_NO_STORE ?
                    carry_now() + carry->config.later : 0;
      return;
    }

  if (answer == CARRY_GONE)
    {
      struct mesh_carry_slot_s deleted = *slot;

      memset(slot, 0, sizeof(*slot));
      carry_give_up(carry, m, &deleted);
      return;
    }

  if (answer == CARRY_REFUSED)
    {
      pnut_log(carry->module, PNUT_LOG_ERROR,
               "Messages does not take a report over %s", m->about.label);
    }

  if (slot->over && !slot->tell)
    {
      carry_free(carry, m, slot);
    }
}

static void carry_late_told(FAR struct mesh_carry_s *carry, int answer)
{
  FAR struct mesh_carry_late_s *late = &carry->lates[carry->call.place];

  if (late->order != carry->call.order)
    {
      return;
    }

  if (answer < CARRY_OK || answer == CARRY_NO_STORE)
    {
      late->tell  = true;
      late->later = answer == CARRY_NO_STORE ?
                    carry_now() + carry->config.later : 0;
    }
  else if (answer == CARRY_GONE)
    {
      late->order = 0;
    }
}

/****************************************************************************
 * Name: carry_in_end
 *
 * Description:
 *   A text that came is kept, or will not be: its caller told, and its
 *   place free, after that, as the text is the caller's until then.
 *
 ****************************************************************************/

static void carry_in_end(FAR struct mesh_carry_s *carry,
                         FAR struct mesh_carry_in_s *in, bool kept,
                         FAR const char *why)
{
  char hops[24];

  hops[0] = '\0';
  if (in->text.has_hops)
    {
      snprintf(hops, sizeof(hops), ", %u hops", (unsigned)in->text.hops);
    }

  pnut_log(carry->module, kept ? PNUT_LOG_INFO : PNUT_LOG_WARNING,
           "%s: %zu bytes%s, %s", in->text.group ? "A channel's text" :
           "A DM", strlen(in->text.text), hops, why);
  in->over = true;
  carry->config.ops->stored(carry->config.arg, in->mesh->mesh, &in->text,
                            in->number, kept);
  in->mesh = NULL;
  in->over = false;
}

static void carry_stored(FAR struct mesh_carry_s *carry, int answer)
{
  FAR struct mesh_carry_in_s *in = &carry->ins[carry->call.place];

  if (answer == CARRY_OK)
    {
      carry_in_end(carry, in, true, "delivered to Messages");
    }
  else if (answer > CARRY_OK)
    {
      carry_in_end(carry, in, false,
                   answer == CARRY_NO_STORE ? "Messages cannot keep it" :
                                              "Messages does not take it");
    }
}

/****************************************************************************
 * Name: carry_cancel
 *
 * Description:
 *   A mesh's Take ended from here, if it is open: Messages marks what it
 *   had handed over, and nobody reported on, as not known to be sent.
 *
 ****************************************************************************/

static void carry_cancel(FAR struct mesh_carry_s *carry,
                         FAR struct mesh_carry_mesh_s *m)
{
  bool open = m->open;

  m->open   = false;
  m->credit = 0;
  if (open)
    {
      pnut_messages_take_cancel(&carry->client, m->stream);
    }
}

/****************************************************************************
 * Name: carry_answered
 *
 * Description:
 *   The call under way answered, or lost, or not made at all: what it was
 *   for is done, or waits again; and the next.
 *
 ****************************************************************************/

static void carry_answered(FAR struct mesh_carry_s *carry, int answer)
{
  FAR struct mesh_carry_mesh_s *m = carry->call.mesh;
  uint32_t longest = carry->config.busy * CARRY_BUSY_MAX;
  uint8_t kind = carry->call.kind;
  int i;

  /* Said by Messages itself, which cannot tell now who calls */

  if (answer == CARRY_LOST && pnut_client_connected(carry->client.client))
    {
      answer = CARRY_NO_ANSWER;
    }

  carry->call.kind = MESH_CALL_NONE;
  if (answer == CARRY_IS_BUSY || answer == CARRY_UNKNOWN)
    {
      carry->wait = carry->wait == 0 ? carry->config.busy :
                    carry->wait * 2 < longest ? carry->wait * 2 : longest;
      carry->resume = carry_now() + carry->wait;
    }
  else
    {
      carry->wait   = 0;
      carry->resume = answer == CARRY_NO_ANSWER &&
                      kind != MESH_CALL_REGISTER ?
                      carry_now() + carry->config.again : 0;
    }

  if (answer == CARRY_UNKNOWN)
    {
      m->registered = false;
      carry_cancel(carry, m);
    }

  switch (kind)
    {
      case MESH_CALL_REGISTER:
        carry_registered(carry, m, answer);
        break;

      case MESH_CALL_STATE:
        if (answer < CARRY_OK)
          {
            m->told = UINT8_MAX;
          }
        break;

      case MESH_CALL_TAKE:
        m->open = answer == CARRY_OK;
        if (!m->open)
          {
            m->credit = 0;
            m->reopen = answer > CARRY_OK ?
                        carry_now() + carry->config.later : m->reopen;
          }
        break;

      case MESH_CALL_REPORT:
        carry_told(carry, m, answer);
        break;

      case MESH_CALL_LATE:
        carry_late_told(carry, answer);
        break;

      case MESH_CALL_DELIVER:
        carry_stored(carry, answer);
        break;

      default:

        /* What cannot be written now comes with the channel's next text */

        for (i = 0; i < m->nchannels && answer < CARRY_OK; i++)
          {
            if (strcmp(m->channels[i].channel.id, carry->call.channel) == 0)
              {
                m->channels[i].tell = true;
              }
          }
        break;
    }

  carry_next(carry);
}

/****************************************************************************
 * Name: carry_begin, carry_asked
 *
 * Description:
 *   A call begins; what the library made of it.  One it did not make is as
 *   good as answered.
 *
 * Returned Value:
 *   carry_asked(): true.
 *
 ****************************************************************************/

static void carry_begin(FAR struct mesh_carry_s *carry, uint8_t kind,
                        FAR struct mesh_carry_mesh_s *m, int place)
{
  memset(&carry->out, 0, sizeof(carry->out));
  memset(&carry->call, 0, sizeof(carry->call));
  carry->call.kind  = kind;
  carry->call.mesh  = m;
  carry->call.place = (uint8_t)place;
}

static bool carry_asked(FAR struct mesh_carry_s *carry, int ret)
{
  if (ret < 0)
    {
      carry_answered(carry, ret == -EBUSY ? CARRY_IS_BUSY :
                            ret == -EINVAL || ret == -EMSGSIZE ?
                            CARRY_REFUSED : CARRY_LOST);
    }

  return true;
}

/****************************************************************************
 * Name: carry_register, carry_state, carry_take, carry_report,
 *       carry_deliver, carry_describe
 *
 * Description:
 *   Each kind of call, made if one of it waits.
 *
 * Returned Value:
 *   Whether one did.
 *
 ****************************************************************************/

static bool carry_register(FAR struct mesh_carry_s *carry,
                           FAR struct mesh_carry_mesh_s *m, uint64_t now)
{
  FAR pnut_messages_transport_t *t = &carry->out.registers.transport;

  if ((m->registered && !m->anew) || now < m->later)
    {
      return false;
    }

  carry_begin(carry, MESH_CALL_REGISTER, m, 0);
  carry->call.heard = carry_heard(m);
  carry->out.registers.has_transport = true;
  *t       = m->about;
  m->anew  = false;
  m->told  = carry_said(m);
  t->state = (pnut_messages_transport_state_t)m->told;
  strlcpy(t->reason, m->reason, sizeof(t->reason));
  strlcpy(m->told_reason, m->reason, sizeof(m->told_reason));
  return carry_asked(carry, pnut_messages_register_transport(
                              &carry->client, &carry->out.registers,
                              carry->config.timeout, carry_done, carry));
}

static bool carry_state(FAR struct mesh_carry_s *carry,
                        FAR struct mesh_carry_mesh_s *m)
{
  FAR pnut_messages_state_request_t *out = &carry->out.state;

  if (!m->registered || carry_heard(m))
    {
      return false;
    }

  carry_begin(carry, MESH_CALL_STATE, m, 0);
  strlcpy(out->transport, m->mesh, sizeof(out->transport));
  strlcpy(out->reason, m->reason, sizeof(out->reason));
  m->told    = carry_said(m);
  out->state = (pnut_messages_transport_state_t)m->told;
  strlcpy(m->told_reason, m->reason, sizeof(m->told_reason));
  return carry_asked(carry, pnut_messages_set_state(
                              &carry->client, out, carry->config.timeout,
                              carry_done, carry));
}

static bool carry_take(FAR struct mesh_carry_s *carry,
                       FAR struct mesh_carry_mesh_s *m, uint64_t now)
{
  FAR pnut_messages_take_request_t *out = &carry->out.take;
  int used = carry_used(m);

  if (!m->registered || !m->take || m->open || m->closing ||
      now < m->reopen)
    {
      return false;
    }

  carry_begin(carry, MESH_CALL_TAKE, m, 0);
  strlcpy(out->transport, m->mesh, sizeof(out->transport));
  m->credit = (uint16_t)(m->texts > used ? m->texts - used : 0);
  return carry_asked(carry, pnut_messages_take(
                              &carry->client, out, m->credit,
                              carry->config.timeout, carry_opened,
                              carry_item, m, &m->stream));
}

static bool carry_tell(FAR struct mesh_carry_s *carry, uint64_t conversation,
                       uint64_t message, uint32_t order, uint8_t status,
                       uint8_t receipt, FAR const char *reason)
{
  FAR pnut_messages_report_request_t *out = &carry->out.report;

  carry->call.order   = order;
  carry->call.message = message;
  strlcpy(out->transport, carry->call.mesh->mesh, sizeof(out->transport));
  strlcpy(out->reason, reason, sizeof(out->reason));
  out->conversation = conversation;
  out->message      = message;
  out->status       = (pnut_messages_message_status_t)status;
  out->receipt      = (pnut_messages_message_receipt_t)receipt;
  return carry_asked(carry, pnut_messages_report(
                              &carry->client, out, carry->config.timeout,
                              carry_done, carry));
}

static bool carry_report(FAR struct mesh_carry_s *carry,
                         FAR struct mesh_carry_mesh_s *m, uint64_t now)
{
  FAR struct mesh_carry_slot_s *slot;
  int i;

  for (i = 0; i < MESH_CARRY_TEXTS && m->registered; i++)
    {
      slot = &m->slots[i];
      if (slot->used && slot->tell && now >= slot->later)
        {
          carry_begin(carry, MESH_CALL_REPORT, m, i);
          slot->tell = false;
          return carry_tell(carry, slot->conversation, slot->message,
                            slot->order, slot->status, slot->receipt,
                            slot->reason);
        }
    }

  return false;
}

static bool carry_report_late(FAR struct mesh_carry_s *carry, uint64_t now)
{
  FAR struct mesh_carry_late_s *late;
  int i;

  for (i = 0; i < MESH_CARRY_LATE; i++)
    {
      late = &carry->lates[i];
      if (late->order != 0 && late->tell && now >= late->later &&
          late->mesh->registered)
        {
          carry_begin(carry, MESH_CALL_LATE, late->mesh, i);
          late->tell = false;
          return carry_tell(carry, late->conversation, late->message,
                            late->order, CARRY_DELIVERED, late->receipt, "");
        }
    }

  return false;
}

static bool carry_deliver(FAR struct mesh_carry_s *carry)
{
  FAR pnut_messages_deliver_request_t *out = &carry->out.deliver;
  FAR const pnut_mesh_provider_received_request_t *text;
  FAR struct mesh_carry_in_s *first = NULL;
  FAR struct mesh_carry_in_s *in;
  int i;

  for (i = 0; i < MESH_CARRY_QUEUE; i++)
    {
      in = &carry->ins[i];
      if (in->mesh != NULL && !in->over && in->mesh->registered &&
          (first == NULL || (int32_t)(in->turn - first->turn) < 0))
        {
          first = in;
        }
    }

  if (first == NULL)
    {
      return false;
    }

  carry_begin(carry, MESH_CALL_DELIVER, first->mesh,
              (int)(first - carry->ins));
  text = &first->text;
  strlcpy(out->transport, first->mesh->mesh, sizeof(out->transport));
  strlcpy(out->peer, text->peer, sizeof(out->peer));
  strlcpy(out->text, text->text, sizeof(out->text));
  strlcpy(out->key, text->key, sizeof(out->key));
  out->sent         = text->sent;
  out->has_hops     = text->has_hops;
  out->hops         = text->hops;
  out->has_rssi_dbm = text->has_rssi_dbm;
  out->rssi_dbm     = text->rssi_dbm;
  out->has_snr_cdb  = text->has_snr_cdb;
  out->snr_cdb      = text->snr_cdb;
  if (text->group)
    {
      out->group  = true;
      out->public = first->public;
      strlcpy(out->sender, text->sender, sizeof(out->sender));
      strlcpy(out->title, first->title, sizeof(out->title));
    }

  return carry_asked(carry, pnut_messages_deliver(
                              &carry->client, out, carry->config.timeout,
                              carry_delivered, carry));
}

/* Whether anyone may read a channel: the mesh's own, or a #name's.  And
 * whether what it is is known: every channel has a name, and one without is
 * known from its key alone, its name and kind lost.  Described so, its
 * conversation would lose both.
 */

static bool carry_public(FAR const pnut_mesh_channel_t *channel)
{
  return channel->kind != PNUT_MESH_CHANNEL_KIND_PRIVATE;
}

static bool carry_known(FAR const pnut_mesh_channel_t *channel)
{
  return channel->name[0] != '\0';
}

static bool carry_describe(FAR struct mesh_carry_s *carry,
                           FAR struct mesh_carry_mesh_s *m)
{
  FAR pnut_messages_describe_request_t *out = &carry->out.describe;
  FAR const pnut_mesh_channel_t *channel;
  int i;

  for (i = 0; i < m->nchannels && m->registered; i++)
    {
      channel = &m->channels[i].channel;
      if (m->channels[i].tell && carry_known(channel))
        {
          carry_begin(carry, MESH_CALL_DESCRIBE, m, 0);
          m->channels[i].tell = false;
          strlcpy(carry->call.channel, channel->id,
                  sizeof(carry->call.channel));
          strlcpy(out->transport, m->mesh, sizeof(out->transport));
          strlcpy(out->peer, channel->id, sizeof(out->peer));
          strlcpy(out->title, channel->name, sizeof(out->title));
          out->group  = true;
          out->public = carry_public(channel);
          return carry_asked(carry, pnut_messages_describe(
                                      &carry->client, out,
                                      carry->config.timeout, carry_done,
                                      carry));
        }
    }

  return false;
}

/****************************************************************************
 * Name: carry_pick
 *
 * Description:
 *   The first of all that waits, asked of Messages.
 *
 * Returned Value:
 *   Whether anything did.
 *
 ****************************************************************************/

static bool carry_pick(FAR struct mesh_carry_s *carry, uint64_t now)
{
  FAR struct mesh_carry_mesh_s *m;
  bool asked = false;
  int kind;
  int i;

  for (kind = MESH_CALL_REGISTER; kind <= MESH_CALL_DESCRIBE && !asked;
       kind++)
    {
      if (kind == MESH_CALL_LATE)
        {
          asked = carry_report_late(carry, now);
          continue;
        }

      if (kind == MESH_CALL_DELIVER)
        {
          asked = carry_deliver(carry);
          continue;
        }

      for (i = 0; i < MESH_CARRY_MESHES && !asked; i++)
        {
          m = carry->meshes[i];
          if (m == NULL)
            {
              continue;
            }

          asked = kind == MESH_CALL_REGISTER ? carry_register(carry, m,
                                                              now) :
                  kind == MESH_CALL_STATE ? carry_state(carry, m) :
                  kind == MESH_CALL_TAKE ? carry_take(carry, m, now) :
                  kind == MESH_CALL_REPORT ? carry_report(carry, m, now) :
                  carry_describe(carry, m);
        }
    }

  return asked;
}

/****************************************************************************
 * Name: carry_tells, carry_hands, carry_close, carry_expire
 *
 * Description:
 *   Whether something is still to be told, or answered, of a mesh's texts,
 *   or its Take is being opened; whether Messages may still hand one over,
 *   not having answered yet that the mesh takes none.  A mesh that is
 *   closing, without either: its Take cancelled, its slots free, and its
 *   caller told.  A text that came and waited too long, dropped, but not
 *   while Messages has it.
 *
 * Returned Value:
 *   carry_close(), carry_expire(): whether there was one.
 *
 ****************************************************************************/

static bool carry_tells(FAR const struct mesh_carry_s *carry,
                        FAR const struct mesh_carry_mesh_s *m)
{
  int i;

  if (carry->call.mesh == m && (carry->call.kind == MESH_CALL_TAKE ||
                                carry->call.kind == MESH_CALL_REPORT ||
                                carry->call.kind == MESH_CALL_LATE))
    {
      return true;
    }

  for (i = 0; i < MESH_CARRY_TEXTS; i++)
    {
      if (m->slots[i].used && m->slots[i].tell)
        {
          return true;
        }
    }

  for (i = 0; i < MESH_CARRY_LATE; i++)
    {
      if (carry->lates[i].order != 0 && carry->lates[i].mesh == m &&
          carry->lates[i].tell)
        {
          return true;
        }
    }

  return false;
}

static bool carry_hands(FAR const struct mesh_carry_s *carry,
                        FAR const struct mesh_carry_mesh_s *m)
{
  bool telling = carry->call.mesh == m &&
                 (carry->call.kind == MESH_CALL_STATE ||
                  carry->call.kind == MESH_CALL_REGISTER);

  return m->open &&
         (telling || m->told == CARRY_READY || m->told == UINT8_MAX);
}

static bool carry_close(FAR struct mesh_carry_s *carry,
                        FAR struct mesh_carry_mesh_s *m)
{
  int i;

  if (!m->closing || carry_hands(carry, m) || carry_tells(carry, m))
    {
      return false;
    }

  carry_cancel(carry, m);
  for (i = 0; i < MESH_CARRY_TEXTS; i++)
    {
      if (m->slots[i].used)
        {
          carry_free(carry, m, &m->slots[i]);
        }
    }

  m->closing = false;
  carry->config.ops->closed(carry->config.arg, m->mesh);
  return true;
}

static bool carry_expire(FAR struct mesh_carry_s *carry, uint64_t now)
{
  FAR struct mesh_carry_in_s *in;
  int i;

  for (i = 0; i < MESH_CARRY_QUEUE; i++)
    {
      in = &carry->ins[i];
      if (in->mesh != NULL && !in->over &&
          now - in->when >= carry->config.old &&
          !(carry->call.kind == MESH_CALL_DELIVER && carry->call.place == i))
        {
          carry_in_end(carry, in, false, "not kept in time");
          return true;
        }
    }

  return false;
}

/****************************************************************************
 * Name: carry_credit
 *
 * Description:
 *   Credit for the slots that are free, less what Messages has already.
 *
 * Returned Value:
 *   When to try again where the connection had no room for it, or
 *   CARRY_NEVER.
 *
 ****************************************************************************/

static uint64_t carry_credit(FAR struct mesh_carry_s *carry, uint64_t now)
{
  FAR struct mesh_carry_mesh_s *m;
  uint64_t due = CARRY_NEVER;
  int more;
  int i;

  for (i = 0; i < MESH_CARRY_MESHES; i++)
    {
      m = carry->meshes[i];
      if (m == NULL || !m->open || m->closing)
        {
          continue;
        }

      more = m->texts - carry_used(m) - m->credit;
      if (more <= 0)
        {
          continue;
        }

      if (pnut_messages_take_credit(&carry->client, m->stream,
                                    (uint16_t)more) == 0)
        {
          m->credit += (uint16_t)more;
        }
      else if (m->open)
        {
          due = now + carry->config.busy;
        }
    }

  return due;
}

/****************************************************************************
 * Name: carry_due
 *
 * Description:
 *   When there is something to do by itself, with no answer or call to
 *   wait for: a wait that ends, a text that gets too old.
 *
 ****************************************************************************/

static uint64_t carry_sooner(uint64_t due, uint64_t at, uint64_t now)
{
  return at > now && at < due ? at : due;
}

static uint64_t carry_due(FAR const struct mesh_carry_s *carry, uint64_t due,
                          uint64_t now)
{
  FAR const struct mesh_carry_mesh_s *m;
  int i;
  int j;

  for (i = 0; i < MESH_CARRY_QUEUE; i++)
    {
      if (carry->ins[i].mesh != NULL)
        {
          due = carry_sooner(due, carry->ins[i].when + carry->config.old,
                             now);
        }
    }

  if (!pnut_client_connected(carry->client.client))
    {
      return due;                 /* It says when it is there */
    }

  due = carry_sooner(due, carry->resume, now);
  for (i = 0; i < MESH_CARRY_MESHES; i++)
    {
      m = carry->meshes[i];
      if (m == NULL)
        {
          continue;
        }

      if (!m->registered || m->anew)
        {
          due = carry_sooner(due, m->later, now);
        }

      if (m->take && !m->open)
        {
          due = carry_sooner(due, m->reopen, now);
        }

      for (j = 0; j < MESH_CARRY_TEXTS; j++)
        {
          if (m->slots[j].used && m->slots[j].tell)
            {
              due = carry_sooner(due, m->slots[j].later, now);
            }
        }
    }

  for (i = 0; i < MESH_CARRY_LATE; i++)
    {
      if (carry->lates[i].order != 0 && carry->lates[i].tell)
        {
          due = carry_sooner(due, carry->lates[i].later, now);
        }
    }

  return due;
}

/****************************************************************************
 * Name: carry_timer, carry_arm
 *
 * Description:
 *   The one timer, set for the soonest wait: one that runs already and ends
 *   before it is left, since it looks at everything anew.
 *
 ****************************************************************************/

static void carry_timer(FAR struct pnut_loop_s *loop,
                        FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct mesh_carry_s *carry = arg;

  carry->timer = NULL;
  carry_next(carry);
}

static void carry_arm(FAR struct mesh_carry_s *carry, uint64_t due,
                      uint64_t now)
{
  if (carry->timer != NULL && (due == CARRY_NEVER || due < carry->due))
    {
      pnut_timer_cancel(carry->module->loop, carry->timer);
      carry->timer = NULL;
    }

  if (carry->timer != NULL || due == CARRY_NEVER)
    {
      return;
    }

  carry->due = due;
  if (pnut_timer_start(carry->module->loop,
                       due > now ? (uint32_t)(due - now) : 1, 0,
                       carry_timer, carry, &carry->timer) < 0)
    {
      carry->timer = NULL;
      pnut_log(carry->module, PNUT_LOG_ERROR,
               "No timer: Messages is asked again with the next text");
    }
}

/****************************************************************************
 * Name: carry_next
 *
 * Description:
 *   After anything changed: all that can be done now, then the timer for
 *   what cannot.  Called again from inside, by what the caller's functions
 *   do, it leaves the work to the call that is at it, which looks at
 *   everything anew after each step.
 *
 ****************************************************************************/

static bool carry_step(FAR struct mesh_carry_s *carry, uint64_t now)
{
  int i;

  if (carry_expire(carry, now))
    {
      return true;
    }

  for (i = 0; i < MESH_CARRY_MESHES; i++)
    {
      if (carry->meshes[i] != NULL && carry_close(carry, carry->meshes[i]))
        {
          return true;
        }
    }

  return carry->call.kind == MESH_CALL_NONE && now >= carry->resume &&
         pnut_client_connected(carry->client.client) &&
         carry_pick(carry, now);
}

static void carry_next(FAR struct mesh_carry_s *carry)
{
  uint64_t now;

  if (carry->running || !carry->started)
    {
      return;
    }

  /* The timer goes by the time of the last step: by a later one, a wait
   * that ended in between would be neither looked at nor waited for
   */

  carry->running = true;
  do
    {
      now = carry_now();
    }
  while (carry_step(carry, now));

  carry_arm(carry, carry_due(carry, carry_credit(carry, now), now), now);
  carry->running = false;
}

/****************************************************************************
 * Name: carry_connected
 *
 * Description:
 *   Messages is there, or not any more: then nothing of what it was told
 *   holds, and all of it is told again.  The answers and the Take that went
 *   with the connection have been heard of before this.
 *
 ****************************************************************************/

static void carry_connected(FAR struct pnut_messages_client_s *client,
                            bool connected, FAR void *arg)
{
  FAR struct mesh_carry_s *carry = arg;
  FAR struct mesh_carry_mesh_s *m;
  int i;
  int j;

  carry->wait   = 0;
  carry->resume = 0;
  for (i = 0; i < MESH_CARRY_MESHES; i++)
    {
      m = carry->meshes[i];
      if (m == NULL)
        {
          continue;
        }

      m->registered = false;
      m->open       = false;
      m->credit     = 0;
      m->tries      = 0;
      m->later      = 0;
      m->reopen     = 0;
      for (j = 0; j < MESH_CARRY_TEXTS; j++)
        {
          m->slots[j].later = 0;
        }
    }

  for (i = 0; i < MESH_CARRY_LATE; i++)
    {
      carry->lates[i].later = 0;
    }

  carry_next(carry);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_carry_start, mesh_carry_stop
 ****************************************************************************/

static uint32_t carry_or(uint32_t given, uint32_t own)
{
  return given != 0 ? given : own;
}

int mesh_carry_start(FAR struct mesh_carry_s *carry,
                     FAR struct pnut_module_s *module,
                     FAR const struct mesh_carry_config_s *config)
{
  FAR struct mesh_carry_config_s *c = &carry->config;
  int ret;

  memset(carry, 0, sizeof(*carry));
  carry->module = module;
  *c            = *config;
  c->timeout    = carry_or(c->timeout, MESH_CARRY_TIMEOUT);
  c->busy       = carry_or(c->busy, MESH_CARRY_BUSY);
  c->again      = carry_or(c->again, MESH_CARRY_AGAIN);
  c->later      = carry_or(c->later, MESH_CARRY_LATER);
  c->old        = carry_or(c->old, MESH_CARRY_OLD);
  c->receipt    = carry_or(c->receipt, MESH_CARRY_RECEIPT);

  ret = pnut_messages_connect(module->loop, MESH_CARRY_SERVICE,
                              carry_connected, carry, &carry->client);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_ERROR, "No connection to Messages: %d", ret);
      return ret;
    }

  carry->started = true;
  return OK;
}

void mesh_carry_stop(FAR struct mesh_carry_s *carry)
{
  int i;

  if (!carry->started)
    {
      return;
    }

  carry->started = false;
  if (carry->timer != NULL)
    {
      pnut_timer_cancel(carry->module->loop, carry->timer);
      carry->timer = NULL;
    }

  pnut_messages_disconnect(&carry->client);
  for (i = 0; i < MESH_CARRY_MESHES; i++)
    {
      free(carry->meshes[i]);
      carry->meshes[i] = NULL;
    }
}

/****************************************************************************
 * Name: mesh_carry_describe
 ****************************************************************************/

/* The transport of a mesh, but for its state */

static void carry_transport(FAR const pnut_mesh_about_record_t *about,
                            FAR pnut_messages_transport_t *t)
{
  memset(t, 0, sizeof(*t));
  strlcpy(t->name, about->mesh, sizeof(t->name));
  strlcpy(t->label, about->network[0] != '\0' ? about->network : about->mesh,
          sizeof(t->label));
  strlcpy(t->icon, CARRY_ICON, sizeof(t->icon));
  strlcpy(t->tag, about->tag, sizeof(t->tag));
  t->has_direct     = about->direct_max > 0;
  t->direct.max     = about->direct_max;
  t->direct.receipt =
    (pnut_messages_message_receipt_t)about->direct_receipt;
  t->has_group      = about->group_max > 0;
  t->group.max      = about->group_max;
  t->group.receipt  = (pnut_messages_message_receipt_t)about->group_receipt;
  t->clean          = true;
}

static bool carry_transport_same(FAR const pnut_messages_transport_t *a,
                                 FAR const pnut_messages_transport_t *b)
{
  return strcmp(a->label, b->label) == 0 && strcmp(a->tag, b->tag) == 0 &&
         a->has_direct == b->has_direct && a->has_group == b->has_group &&
         a->direct.max == b->direct.max && a->group.max == b->group.max &&
         a->direct.receipt == b->direct.receipt &&
         a->group.receipt == b->group.receipt;
}

/* The channels, as they are now: one new, or called otherwise, is to be
 * described, and one that still was stays so
 */

static void carry_channels(FAR struct mesh_carry_mesh_s *m,
                           FAR const pnut_mesh_about_record_t *about)
{
  FAR const pnut_mesh_channel_t *now;
  FAR struct mesh_carry_channel_s *c;
  int found;
  int i;
  int j;

  /* Those that are gone first, the others moved up, so that none is looked
   * for past the room there is
   */

  for (i = m->nchannels - 1; i >= 0; i--)
    {
      found = -1;
      for (j = 0; j < about->channels_count && found < 0; j++)
        {
          found = strcmp(about->channels[j].id,
                         m->channels[i].channel.id) == 0 ? j : -1;
        }

      if (found < 0)
        {
          m->nchannels--;
          memmove(&m->channels[i], &m->channels[i + 1],
                  (size_t)(m->nchannels - i) * sizeof(m->channels[0]));
        }
    }

  for (j = 0; j < about->channels_count; j++)
    {
      now = &about->channels[j];
      for (i = 0; i < m->nchannels; i++)
        {
          if (strcmp(now->id, m->channels[i].channel.id) == 0)
            {
              break;
            }
        }

      if (now->id[0] == '\0' || i == MESH_CARRY_CHANNELS)
        {
          continue;
        }

      c = &m->channels[i];
      if (i == m->nchannels)
        {
          m->nchannels++;
          c->tell = true;
        }
      else
        {
          c->tell = c->tell || c->channel.kind != now->kind ||
                    strcmp(c->channel.name, now->name) != 0;
        }

      c->channel = *now;
    }
}

int mesh_carry_describe(FAR struct mesh_carry_s *carry,
                        FAR const pnut_mesh_about_record_t *about)
{
  FAR struct mesh_carry_mesh_s *m;
  pnut_messages_transport_t t;
  int place = -1;
  int i;

  if (!carry->started)
    {
      return -EAGAIN;
    }

  if (about->mesh[0] == '\0')
    {
      return -EINVAL;
    }

  carry_transport(about, &t);
  m = carry_find(carry, about->mesh);
  if (m == NULL)
    {
      for (i = MESH_CARRY_MESHES - 1; i >= 0; i--)
        {
          place = carry->meshes[i] == NULL ? i : place;
        }

      if (place < 0)
        {
          return -ENOSPC;
        }

      m = calloc(1, sizeof(*m));
      if (m == NULL)
        {
          return -ENOMEM;
        }

      m->carry = carry;
      m->state = CARRY_WAITING;
      m->about = t;
      strlcpy(m->mesh, about->mesh, sizeof(m->mesh));
      carry->meshes[place] = m;
    }
  else if (!carry_transport_same(&m->about, &t))
    {
      m->about = t;
      m->anew  = true;
    }

  carry_channels(m, about);
  carry_next(carry);
  return OK;
}

/****************************************************************************
 * Name: mesh_carry_state
 ****************************************************************************/

int mesh_carry_state(FAR struct mesh_carry_s *carry, FAR const char *mesh,
                     uint8_t state, FAR const char *reason)
{
  FAR struct mesh_carry_mesh_s *m = carry_find(carry, mesh);
  FAR struct mesh_carry_slot_s *slot;
  int i;

  if (state > CARRY_QUIET ||
      (state == CARRY_QUIET && (reason == NULL || reason[0] == '\0')))
    {
      return -EINVAL;
    }

  if (m == NULL)
    {
      return -ENOENT;
    }

  m->state = state;
  strlcpy(m->reason, state == CARRY_QUIET ? reason : "", sizeof(m->reason));

  /* Not of a mesh that is closing: what was not told of its texts is not
   * known, and Messages says so
   */

  for (i = 0; i < MESH_CARRY_TEXTS && state == CARRY_QUIET && !m->closing;
       i++)
    {
      slot = &m->slots[i];
      if (slot->used && !slot->over)
        {
          carry_learn(slot, CARRY_FAILED, 0, m->reason);
          carry_give_up(carry, m, slot);
        }
    }

  carry_next(carry);
  return OK;
}

/****************************************************************************
 * Name: mesh_carry_take, mesh_carry_close
 ****************************************************************************/

int mesh_carry_take(FAR struct mesh_carry_s *carry, FAR const char *mesh,
                    uint32_t texts)
{
  FAR struct mesh_carry_mesh_s *m = carry_find(carry, mesh);

  if (m == NULL)
    {
      return -ENOENT;
    }

  m->take  = true;
  m->texts = (uint8_t)(texts == 0 ? 1 : texts > MESH_CARRY_TEXTS ?
                       MESH_CARRY_TEXTS : texts);
  carry_next(carry);
  return OK;
}

int mesh_carry_close(FAR struct mesh_carry_s *carry, FAR const char *mesh)
{
  FAR struct mesh_carry_mesh_s *m = carry_find(carry, mesh);
  int i;

  if (m == NULL)
    {
      return -ENOENT;
    }

  /* A report that was put off holds this up: it is told now */

  for (i = 0; i < MESH_CARRY_TEXTS; i++)
    {
      m->slots[i].later = 0;
    }

  for (i = 0; i < MESH_CARRY_LATE; i++)
    {
      if (carry->lates[i].mesh == m)
        {
          carry->lates[i].later = 0;
        }
    }

  m->take    = false;
  m->closing = true;
  carry_next(carry);
  return OK;
}

/****************************************************************************
 * Name: mesh_carry_report
 ****************************************************************************/

bool mesh_carry_report(FAR struct mesh_carry_s *carry, FAR const char *mesh,
                       FAR const pnut_mesh_provider_report_request_t *in,
                       FAR const char *why)
{
  FAR struct mesh_carry_mesh_s *m = carry_find(carry, mesh);
  FAR struct mesh_carry_slot_s *slot;
  FAR const char *code;
  bool known = true;

  if (m == NULL || in->order == 0)
    {
      return false;
    }

  slot = carry_ordered(m, in->order);
  if (slot == NULL)
    {
      known = carry_late(carry, m, in);
      carry_next(carry);
      return known;
    }

  switch (in->result)
    {
      case PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_SENT:
        carry_learn(slot, CARRY_SENT, 0, "");
        slot->over = slot->over || !carry_receipts(m, slot->group);
        break;

      case PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_DELIVERED:
        carry_learn(slot, CARRY_DELIVERED, carry_receipt(in->how), "");
        slot->over = true;
        break;

      case PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_FAILED:
        if (slot->over)
          {
            break;
          }

        code = carry_code(in->reason, why);
        pnut_log(carry->module, PNUT_LOG_INFO,
                 "A text over %s failed: %s (its provider's reason %d)",
                 m->about.label, code, (int)in->reason);
        carry_learn(slot, CARRY_FAILED, 0, code);
        slot->over = true;
        break;

      default:
        break;
    }

  carry_next(carry);
  return true;
}

/****************************************************************************
 * Name: mesh_carry_received
 ****************************************************************************/

int mesh_carry_received(FAR struct mesh_carry_s *carry,
                        FAR const char *mesh,
                        FAR const pnut_mesh_provider_received_request_t *in,
                        uint32_t number)
{
  FAR struct mesh_carry_mesh_s *m = carry_find(carry, mesh);
  FAR const pnut_mesh_channel_t *channel = NULL;
  FAR struct mesh_carry_in_s *place = NULL;
  FAR struct mesh_carry_in_s *other;
  int i;

  if (in->peer[0] == '\0' || in->key[0] == '\0')
    {
      return -EINVAL;
    }

  if (m == NULL)
    {
      return -ENOENT;
    }

  for (i = 0; i < MESH_CARRY_QUEUE; i++)
    {
      other = &carry->ins[i];
      if (other->mesh == NULL)
        {
          place = place == NULL ? other : place;
        }
      else if (other->mesh == m && !other->over &&
               strcmp(other->text.key, in->key) == 0)
        {
          return OK;              /* It waits already */
        }
    }

  for (i = 0; i < m->nchannels && in->group; i++)
    {
      if (strcmp(m->channels[i].channel.id, in->peer) == 0)
        {
          channel = &m->channels[i].channel;
        }
    }

  if (in->group && channel == NULL)
    {
      pnut_log(carry->module, PNUT_LOG_WARNING,
               "A text over %s in a channel it does not have: refused",
               m->about.label);
      return -ENOENT;
    }

  if (place == NULL)
    {
      pnut_log(carry->module, PNUT_LOG_WARNING,
               "No room for a text that came over %s", m->about.label);
      return -ENOSPC;
    }

  place->mesh     = m;
  place->over     = false;
  place->turn     = carry->turn++;
  place->number   = number;
  place->when     = carry_now();
  place->text     = *in;
  place->public   = channel != NULL && carry_public(channel);
  strlcpy(place->title, channel != NULL ? channel->name : "",
          sizeof(place->title));
  carry_next(carry);
  return OK;
}
