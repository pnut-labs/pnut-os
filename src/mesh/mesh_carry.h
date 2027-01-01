/****************************************************************************
 * pnut-os/src/mesh/mesh_carry.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_MESH_MESH_CARRY_H
#define __PNUT_OS_MESH_MESH_CARRY_H

/* The mesh layer's side of Messages (RFC 0039, RFC 0029): each mesh is a
 * transport there, registered with its state and its channels, and its
 * texts go both ways.  It takes only clean ones (MessagesTransport): nodes
 * would show a broken character or an unseen one as something else, or drop
 * the text, so whoever sends such a text is told at once.
 *
 * Messages answers one request after another, the system UI's among them,
 * and refuses more than a few that wait.  So one call is under way at a
 * time, for all meshes together, and the next is the first of these that
 * waits: a transport to register, a state, a Take, a report, a text that
 * came, a channel to describe.  A call that found Messages busy, or had no
 * answer, is made again; each of them may be made twice.
 *
 * Messages may go and come at any time.  What its caller told this is kept:
 * once Messages is back every transport is registered again, its channels
 * are described again, its Take is opened again, and what waited goes on.
 *
 * All of it is called on the loop.  The functions below (mesh_carry_ops_s)
 * are called there too, also from inside a call to this file, and may call
 * it, but for mesh_carry_stop().  A mesh is named by its provider's id.
 * Neither a text, nor a channel's name, nor whose they are is logged.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/timer.h>

#include "pnut/mesh.pb.h"
#include "pnut/mesh_provider.pb.h"
#include "pnut/messages.pnut.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MESH_CARRY_SERVICE   "messages"
#define MESH_CARRY_MESHES    8    /* As many as Messages has transports */
#define MESH_CARRY_TEXTS     8    /* Texts under way at once on a mesh, at
                                   * most, whatever its provider can */
#define MESH_CARRY_CHANNELS  32
#define MESH_CARRY_QUEUE     8    /* Texts that came, waiting, all meshes' */
#define MESH_CARRY_LATE      16   /* Orders that ended without a receipt,
                                   * kept for a late one, all meshes' */

/* The waits, in ms */

#define MESH_CARRY_TIMEOUT   10000     /* For an answer */
#define MESH_CARRY_BUSY      200       /* Before a call that found Messages
                                        * busy is made again; doubled each
                                        * time, to ten times as long */
#define MESH_CARRY_AGAIN     1000      /* ... or one that had no answer; if
                                        * it is a registration, the others
                                        * go on meanwhile */
#define MESH_CARRY_LATER     10000     /* ... or a report that could not be
                                        * written, or a transport refused:
                                        * the others go on meanwhile */
#define MESH_CARRY_OLD       60000     /* A text that came, not kept by
                                        * then, is dropped */
#define MESH_CARRY_RECEIPT   600000    /* A receipt this late still counts */

/* Times in a row Messages may be busy for a registration before the other
 * transports go first
 */

#define MESH_CARRY_TRIES     10

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct mesh_carry_ops_s
{
  /* A text of the owner's to send, to a node or into a channel: order it of
   * the mesh's provider.  Returned: the order's number, never one given
   * before; 0 when it cannot be ordered, and the text fails, "not-sent".
   * The text is within the limits its mesh was described with, and is good
   * until this returns.
   */

  CODE uint32_t (*send)(FAR void *arg, FAR const char *mesh,
                        FAR const pnut_messages_queued_t *text);

  /* An order is over before it ended, and the provider has to hear it: the
   * owner deleted the text, or sent it again, which comes as an order of
   * its own; an older try of it arrived after all; or the mesh went quiet
   * (then the order stop says the same, and this need not go after it).
   */

  CODE void (*give_up)(FAR void *arg, FAR const char *mesh, uint32_t order);

  /* What became of a text that came, once for each that
   * mesh_carry_received() took: kept, it is on the flash and its receipt
   * may go; or not, and no receipt goes.  The text and its number are those
   * given; the text is good until this returns.  Its provider may have gone
   * meanwhile.
   */

  CODE void (*stored)(FAR void *arg, FAR const char *mesh,
                      FAR const pnut_mesh_provider_received_request_t *text,
                      uint32_t number, bool kept);

  /* mesh_carry_close() is done: none of the mesh's texts is under way */

  CODE void (*closed)(FAR void *arg, FAR const char *mesh);
};

struct mesh_carry_config_s
{
  /* The functions, kept, not copied, and what is passed to each */

  FAR const struct mesh_carry_ops_s *ops;
  FAR void *arg;

  /* The waits above, in ms; 0 for each one's own.  A test's are shorter. */

  uint32_t timeout;
  uint32_t busy;
  uint32_t again;
  uint32_t later;
  uint32_t old;
  uint32_t receipt;
};

/* A text under way: from when Messages handed it over until it was told
 * what became of it
 */

struct mesh_carry_slot_s
{
  bool used;
  bool group;
  bool over;                      /* Nothing more comes of its order */
  bool tell;                      /* Messages has not heard status yet */
  uint8_t status;                 /* MessagesMessage's Status: SENT, FAILED,
                                   * DELIVERED; 0 while nothing is known */
  uint8_t receipt;                /* DELIVERED's */
  uint32_t order;                 /* 0: it was never ordered */
  uint64_t conversation;
  uint64_t message;
  uint64_t later;                 /* Not told again before this time */
  char reason[65];                /* FAILED's */
};

/* An order that ended without a receipt, or gave way to a newer one of the
 * same text
 */

struct mesh_carry_late_s
{
  uint32_t order;                 /* 0: free */
  FAR struct mesh_carry_mesh_s *mesh;
  uint64_t conversation;
  uint64_t message;
  uint64_t when;                  /* It ended */
  bool delivered;                 /* Its receipt came after all */
  bool tell;                      /* Messages has not heard it yet */
  uint8_t receipt;
  uint64_t later;
};

/* A text that came, until Messages has it */

struct mesh_carry_in_s
{
  FAR struct mesh_carry_mesh_s *mesh;

  /* Free while mesh is NULL */

  bool over;                      /* Being told what became of it */
  uint32_t turn;                  /* The lower, the longer it waits */
  uint32_t number;
  uint64_t when;
  pnut_mesh_provider_received_request_t text;

  /* Its channel, as it was called when the text came */

  char title[33];
  bool public;
};

struct mesh_carry_channel_s
{
  pnut_mesh_channel_t channel;
  bool tell;                      /* Messages has not heard it so yet */
};

struct mesh_carry_mesh_s
{
  FAR struct mesh_carry_s *carry;
  char mesh[64];
  uint8_t state;                  /* MessagesTransport's State */
  char reason[65];

  /* What it is, as Messages is told, but for its state and reason */

  pnut_messages_transport_t about;

  bool registered;                /* On this connection */
  bool anew;                      /* It describes itself otherwise since */
  uint8_t told;                   /* The state told last */
  char told_reason[65];
  uint8_t tries;                  /* Registrations that found it busy */
  uint64_t later;                 /* Not registered before this time, */
  uint64_t reopen;                /* nor its Take opened before this */

  bool take;                      /* The Take is wanted */
  bool open;
  bool closing;
  uint16_t stream;
  uint8_t texts;                  /* Under way at once */
  uint16_t credit;                /* Given and not used yet */
  struct mesh_carry_slot_s slots[MESH_CARRY_TEXTS];

  uint8_t nchannels;
  struct mesh_carry_channel_s channels[MESH_CARRY_CHANNELS];
};

/* What is asked of Messages, what goes first first */

enum mesh_call_e
{
  MESH_CALL_NONE = 0,
  MESH_CALL_REGISTER,             /* A transport, with its state */
  MESH_CALL_STATE,
  MESH_CALL_TAKE,
  MESH_CALL_REPORT,               /* Of a text under way */
  MESH_CALL_LATE,                 /* ... of one whose order had ended */
  MESH_CALL_DELIVER,              /* A text that came */
  MESH_CALL_DESCRIBE              /* A channel */
};

/* The call under way */

struct mesh_carry_call_s
{
  uint8_t kind;                   /* enum mesh_call_e */
  uint8_t place;                  /* Which slot, late order or text in */
  uint32_t order;                 /* A report's: its slot may have been
                                   * given to a newer order meanwhile */
  uint64_t message;
  FAR struct mesh_carry_mesh_s *mesh;
  char channel[23];
  bool heard;                     /* A registration's: Messages has its
                                   * state already */
};

struct mesh_carry_s
{
  FAR struct pnut_module_s *module;
  struct mesh_carry_config_s config;
  bool started;
  bool running;                   /* The line is being gone through */
  struct pnut_messages_client_s client;
  struct mesh_carry_call_s call;
  uint32_t wait;                  /* The last wait for a busy Messages */
  uint64_t resume;                /* No call before this time */
  FAR struct pnut_timer_s *timer;
  uint64_t due;                   /* It ends */
  uint32_t turn;                  /* The next text's that comes */

  FAR struct mesh_carry_mesh_s *meshes[MESH_CARRY_MESHES];
  struct mesh_carry_in_s ins[MESH_CARRY_QUEUE];
  struct mesh_carry_late_s lates[MESH_CARRY_LATE];

  /* The call's request: too large for the loop's stack */

  union
    {
      pnut_messages_register_request_t registers;
      pnut_messages_state_request_t state;
      pnut_messages_take_request_t take;
      pnut_messages_report_request_t report;
      pnut_messages_deliver_request_t deliver;
      pnut_messages_describe_request_t describe;
    } out;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_carry_start, mesh_carry_stop
 *
 * Description:
 *   Open the connection to Messages, which may come up at any time later.
 *   It takes a connection, two of the loop's timers (the connection's, and
 *   one for all waits here) and no job; and one more timer for a moment,
 *   as a wait here begins from the end of another, which any part of the
 *   program that does so may share.  About 4 KB more are taken for each
 *   mesh as it is described first, and kept until the stop.  carry itself
 *   is 13 KB: in the module's own memory, on the heap.
 *
 *   Stop, from the module's stop handler; harmless for a zeroed one that
 *   did not start.  No function is called any more, and what was not told
 *   Messages is lost: it marks the texts it waits for as not known to be
 *   sent.
 *
 * Input Parameters:
 *   module - The module it belongs to, on a running loop; it logs as that.
 *   config - Copied.
 *
 * Returned Value:
 *   Zero (OK); a negated errno value, and nothing is open.
 *
 ****************************************************************************/

int mesh_carry_start(FAR struct mesh_carry_s *carry,
                     FAR struct pnut_module_s *module,
                     FAR const struct mesh_carry_config_s *config);
void mesh_carry_stop(FAR struct mesh_carry_s *carry);

/****************************************************************************
 * Name: mesh_carry_describe
 *
 * Description:
 *   What a mesh is, and its channels, as its about record says it now.  The
 *   first time its transport is registered, waiting until
 *   mesh_carry_state() says otherwise.  After that, call it whenever the
 *   record changed: Messages hears of what did, and nothing under way is
 *   touched.  A channel no longer in the record is forgotten here; its
 *   conversation stays, and Messages is not told: described as nothing, the
 *   conversation would lose its name.
 *
 *   A channel is described at each registration, and as it changes:
 *   Messages remembers it for the first text there, which may be the owner's
 *   and never come here, as while the mesh is quiet.  It is described as the
 *   owner writes in it too, for a Messages that remembers it no more.  One
 *   without a name is known from its key alone (its record was lost):
 *   Messages is not told what it is, and keeps the name and the kind it has.
 *   Its texts are taken like any other's.
 *
 *   A program that the programs' table does not let carry a mesh's
 *   transport is refused by Messages: that is logged, and asked again from
 *   time to time.
 *
 *   A transport is not taken away again.  So on a device without a LoRa
 *   radio call this for no mesh: wait until the topic radio says that there
 *   is one.
 *
 * Input Parameters:
 *   about - mesh, network, tag, the limits and receipts of its two kinds of
 *           text, and the channels are read, and copied.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL for a record without a mesh; -ENOSPC for one mesh
 *   more than MESH_CARRY_MESHES; -ENOMEM; -EAGAIN when not started.
 *
 ****************************************************************************/

int mesh_carry_describe(FAR struct mesh_carry_s *carry,
                        FAR const pnut_mesh_about_record_t *about);

/****************************************************************************
 * Name: mesh_carry_state
 *
 * Description:
 *   A mesh's state in Messages, as mesh_choice() has it: call it with every
 *   answer of that, changed or not.
 *
 *   Going quiet, Messages hears it first, so that it hands over no more and
 *   fails what waits there.  Then every text under way fails with the same
 *   reason, after give_up() for each; one that was on its way here fails so
 *   too, and is never ordered.  The Take stays open, and serves again when
 *   the mesh is ready.  Waiting touches nothing: what is under way goes on.
 *
 * Input Parameters:
 *   state  - MessagesTransport's State.
 *   reason - QUIET's, one of RFC 0029's codes; else ignored.
 *
 * Returned Value:
 *   Zero (OK); -ENOENT for a mesh not described; -EINVAL for a state that
 *   is none, or quiet without a reason.
 *
 ****************************************************************************/

int mesh_carry_state(FAR struct mesh_carry_s *carry, FAR const char *mesh,
                     uint8_t state, FAR const char *reason);

/****************************************************************************
 * Name: mesh_carry_take
 *
 * Description:
 *   Take a mesh's texts from Messages from now on, over every connection to
 *   it, until mesh_carry_close().  To be called once its provider takes
 *   orders and the mesh is ready: Messages shows a ready mesh as waiting
 *   while no Take is open.  Called while the mesh is still closing, the
 *   Take opens after that.
 *
 *   No more than texts orders are under way at once, also after Messages
 *   was away.
 *
 * Input Parameters:
 *   texts - As many as the provider works on at once (Attach's), 1 to
 *           MESH_CARRY_TEXTS; past either, the nearest.
 *
 * Returned Value:
 *   Zero (OK); -ENOENT for a mesh not described.
 *
 ****************************************************************************/

int mesh_carry_take(FAR struct mesh_carry_s *carry, FAR const char *mesh,
                    uint32_t texts);

/****************************************************************************
 * Name: mesh_carry_close
 *
 * Description:
 *   Every order under way is over without a word more: the provider went,
 *   or a newer one took its place, or it has a new identity.  Messages
 *   hears that the mesh waits, whatever its state is, so that the texts
 *   still there stay; and what it has not heard yet of the others is told,
 *   and answered.  Then the Take is cancelled, by which Messages marks what
 *   was ordered and not sent yet as not known to be sent, and what was sent
 *   stays sent; then the slots are free, and closed() is called, once,
 *   perhaps before this returns.
 *
 *   No text is ordered from this call on, until a new mesh_carry_take(),
 *   which may follow at once.  One that Messages handed over before it heard
 *   that the mesh waits was never ordered, and cannot be given back: it
 *   fails, "not-sent".  give_up() is called for none of them, but for one
 *   that send() is just returning.  A receipt reported after that still
 *   counts, as after a failure.
 *
 *   It may take long.  What Messages does not hear, being away, or cannot
 *   write is told again until it is written, or a text that went would be
 *   marked as if it may not have.  Nothing is lost by it: Messages writes
 *   each text before it hands it over, so none could go meanwhile.  Let
 *   nothing wait for closed() but the new Take, which does so by itself.
 *
 *   Called again before that, it is the same closing: closed() is called
 *   once for both, and the last mesh_carry_take() counts.
 *
 *   Where the provider went, say WAITING too (mesh_carry_state()), before
 *   or after: once it is closed the mesh has its own state again.
 *
 * Returned Value:
 *   Zero (OK); -ENOENT for a mesh not described, and closed() is not
 *   called.
 *
 ****************************************************************************/

int mesh_carry_close(FAR struct mesh_carry_s *carry, FAR const char *mesh);

/****************************************************************************
 * Name: mesh_carry_report
 *
 * Description:
 *   A provider's report of an order.  Only what adds to what is known
 *   counts: DELIVERED always does; SENT or FAILED after the end do not.  A
 *   receipt that comes up to MESH_CARRY_RECEIPT after its text failed is
 *   told too, and where the text was sent again meanwhile, that order is
 *   given up.
 *
 * Input Parameters:
 *   in  - Any report of the provider's, of an order that is no text's too.
 *   why - What NOT_ALLOWED means now, as the topic radio says: "airplane"
 *         or "no-region"; NULL where it says neither, and the text fails as
 *         "not-sent".
 *
 * Returned Value:
 *   Whether the order is a text's of this mesh; false too for one that
 *   ended and is forgotten.
 *
 ****************************************************************************/

bool mesh_carry_report(FAR struct mesh_carry_s *carry, FAR const char *mesh,
                       FAR const pnut_mesh_provider_report_request_t *in,
                       FAR const char *why);

/****************************************************************************
 * Name: mesh_carry_received
 *
 * Description:
 *   A text came, checked already: hand it to Messages, and say with
 *   stored() what became of it.  One of the same key that waits already is
 *   the same text: taken, and told once, with the first one's number.  One
 *   that Messages has not kept after MESH_CARRY_OLD is dropped: its sender
 *   has stopped trying.
 *
 *   It goes whatever the mesh's state is, and whether its Take is open or
 *   not.  A channel's name and kind are those it was described with as the
 *   text came.  So describe a new channel before its provider hears that it
 *   is saved: a text in one not described is refused.
 *
 * Input Parameters:
 *   in     - The provider's Received; copied.
 *   number - The caller's own, given back.
 *
 * Returned Value:
 *   Zero (OK); -ENOSPC with MESH_CARRY_QUEUE waiting: FULL to the provider;
 *   -ENOENT for a mesh, or a channel of it, not described, and -EINVAL
 *   without a peer or a key: INVALID.
 *
 ****************************************************************************/

int mesh_carry_received(FAR struct mesh_carry_s *carry,
                        FAR const char *mesh,
                        FAR const pnut_mesh_provider_received_request_t *in,
                        uint32_t number);

#endif /* __PNUT_OS_MESH_MESH_CARRY_H */
