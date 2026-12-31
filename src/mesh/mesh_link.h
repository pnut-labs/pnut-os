/****************************************************************************
 * pnut-os/src/mesh/mesh_link.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_MESH_MESH_LINK_H
#define __PNUT_OS_MESH_MESH_LINK_H

/* The providers' side of the mesh layer (RFC 0039): the interface
 * MeshProvider (pnut/mesh_provider.proto).  It knows which providers are
 * attached, gives each its orders as the provider lets it, and checks what
 * they say as if they were strangers, as an installed one will be.  What a
 * text, a node or a channel is, whoever joins this with the rest knows
 * (struct mesh_link_ops_s): nothing of it is kept here.
 *
 * A provider's life:
 *
 *   Attach      its caller is asked for (ops->who), then its files
 *               (ops->may), then ops->came is called and Start goes.  From
 *               here mesh_link_attached() is true and orders are taken; they
 *               are kept until it opens Orders.
 *   Orders      first run or stop, as mesh_link_run() or mesh_link_stop()
 *               said last, stop when neither was called; then what was kept.
 *   gone        its connection closed, or it ended its Orders, or attached
 *               anew, on this connection or another: ops->gone, once.  What
 *               it was ordered is over, and nothing of it is reported any
 *               more.  Its other calls are answered NOT_ATTACHED.  An order
 *               that cannot be given at all, a fault of this side, ends its
 *               Orders too, since nobody would ever report it.
 *
 * A newer Attach of the same id: ops->gone for the older one first, then
 * ops->came, both within that call.  The older connection's end is told to
 * nobody.  One that is refused changes nothing for the older one.
 *
 * All of it is called on the loop.  No function of ops is called from inside
 * a call to this file, but for mesh_link_told(), which goes on with an
 * Attach; there ops->gone may be told of another mesh too, whose connection
 * is found closed.  Functions of ops may call this file.
 *
 * It takes a timer of the loop beside the service's own, with room for
 * another for a moment, while there is something to look after: a provider
 * without Orders, whose end nobody tells, first looked at after a second; or
 * an order that found no room on its connection, first given again after
 * 200 ms, and at once when credit comes.  Each wait is twice the one before,
 * up to MESH_LINK_WAIT_MAX, so one that hangs costs a wake a minute.  Hung
 * with its connection open it is not gone: what it was given stays under
 * way.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/module.h>
#include <pnut/node.h>
#include <pnut/service.h>
#include <pnut/timer.h>

#include "pnut/mesh_provider.pnut.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The providers attached at once: one for each connection of the service.
 * A mesh's id, and a channel's, each with its NUL.
 */

#define MESH_LINK_SIDES        4
#define MESH_LINK_MESH_MAX     64
#define MESH_LINK_CHANNEL_MAX  23

/* What one provider is kept while it gives no credit.  Texts: no more are
 * given to it at once, whatever it says it can work on.
 */

#define MESH_LINK_TEXTS        8
#define MESH_LINK_CHANGES      6  /* Channels, adverts, keys */
#define MESH_LINK_STORED       16
#define MESH_LINK_ORDERS       (2 * MESH_LINK_TEXTS + MESH_LINK_CHANGES + 3)

/* The longest wait before a provider that needs looking after is looked at
 * again, in ms
 */

#define MESH_LINK_WAIT_MAX     60000

/* The longest a channel's key is, in bytes; an identity is as long as its
 * field
 */

#define MESH_LINK_KEY_MAX      32

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct mesh_link_s;

/* What it calls.  All are given, and each has arg first.  mesh is the id of
 * the provider that calls, the whole key to whatever is its own: an order's
 * number alone proves nothing, since another provider can name it too.
 *
 * What a request holds is checked before: every string is within its field,
 * valid UTF-8 and without control characters (those under U+0020 and U+007F
 * to U+009F; tab and new line may be in a text), a node's id is one of that
 * mesh's in the form it is kept in (pnut_node_id()), and names and ids that
 * have to be there are.  A request is good until the function returns.
 *
 * A function that returns a code gives one of MeshProviderError's, NONE
 * when all is well, and the provider is answered with it.
 */

struct mesh_link_ops_s
{
  /* Who sent this Attach, and whether they have the permission: asked of
   * Service states (mesh_who_ask() takes the same), and answered later with
   * mesh_link_told(), once, never from inside this.  in is its body, len
   * bytes, to be given back there.  A negated errno value: it cannot be
   * asked now, and the provider is told NOT_YET.
   */

  CODE int (*who)(FAR void *arg, FAR const struct pnut_request_s *req,
                  FAR const char *permission, FAR const void *in,
                  size_t len);

  /* May this id attach, which is its caller's own name: NONE; NOT_YET while
   * the keys' file or this mesh's own files are not read, and for a mesh
   * not known before this may be the time to read them; NOT_YET too while a
   * new identity of this mesh is being saved, since Start would give the old
   * one; BAD_ID when the files its digits name are another id's.  Asked
   * again at each Attach.
   */

  CODE pnut_mesh_provider_error_code_t (*may)(FAR void *arg,
                                              FAR const char *mesh);

  /* It attached, and is what about says: in it, texts is from 1 to
   * MESH_LINK_TEXTS.  start is all zero, to be filled; it is wiped once it
   * was sent.
   */

  CODE void (*came)(FAR void *arg,
                    FAR const pnut_mesh_provider_attach_request_t *about,
                    FAR pnut_mesh_provider_start_t *start);
  CODE void (*gone)(FAR void *arg, FAR const char *mesh);

  CODE pnut_mesh_provider_error_code_t
    (*own_node)(FAR void *arg, FAR const char *mesh,
                FAR const pnut_mesh_provider_own_node_request_t *in);

  /* A page of either, from in->from on.  out is all zero, to be filled;
   * the channels' keys in it are wiped once it was sent.
   */

  CODE pnut_mesh_provider_error_code_t
    (*known_channels)(FAR void *arg, FAR const char *mesh,
                      FAR const pnut_mesh_provider_known_request_t *in,
                      FAR pnut_mesh_provider_known_channels_t *out);
  CODE void (*known_nodes)(FAR void *arg, FAR const char *mesh,
                           FAR const pnut_mesh_provider_known_request_t *in,
                           FAR pnut_mesh_provider_known_nodes_t *out);

  /* A node's kind that is not known here is UNKNOWN: not said */

  CODE pnut_mesh_provider_error_code_t
    (*heard)(FAR void *arg, FAR const char *mesh,
             FAR const pnut_mesh_provider_heard_request_t *in);

  /* FULL; INVALID too for a channel that was never told, which only the
   * channels' list says.  From a node, sender is empty.
   */

  CODE pnut_mesh_provider_error_code_t
    (*received)(FAR void *arg, FAR const char *mesh,
                FAR const pnut_mesh_provider_received_request_t *in);

  /* Of whatever order: one not known, or another mesh's, is passed over */

  CODE void (*report)(FAR void *arg, FAR const char *mesh,
                      FAR const pnut_mesh_provider_report_request_t *in);

  /* Both are answered with mesh_link_answer(), once, now or later.  Whether
   * an order asked for the key is not known here.  The whole list of
   * channels names none twice.
   */

  CODE void (*keys)(FAR void *arg, FAR const char *mesh,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_mesh_provider_keys_request_t *in);
  CODE void (*channels)(FAR void *arg, FAR const char *mesh,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_mesh_provider_channels_request_t *in);
};

struct mesh_link_config_s         /* Its strings and ops are not copied */
{
  FAR const char *service;        /* Its socket's name */
  uint8_t conns;                  /* 1 to MESH_LINK_SIDES */
  uint8_t percaller;              /* Of them, those one program may hold; 0
                                   * for the library's.  With 1, programs
                                   * that only sit there keep no provider
                                   * out; one that made a new connection
                                   * before the old one's end was seen is
                                   * let in at its next try. */
  FAR const struct mesh_link_ops_s *ops;
  FAR void *arg;
};

/* An order the provider was not given yet, but for stored */

struct mesh_link_order_s
{
  uint8_t kind;                   /* MeshProviderOrder's tag */
  uint8_t text;                   /* A text's place in texts */
  bool neighbours;                /* An advert's */
  uint32_t number;
  char channel[MESH_LINK_CHANNEL_MAX];
};

struct mesh_link_text_s
{
  bool used;
  bool group;
  char peer[PNUT_NODE_ID_MAX];
  char text[256];
};

struct mesh_link_side_s           /* A provider that is attached */
{
  FAR struct mesh_link_s *link;
  bool used;
  char mesh[MESH_LINK_MESH_MAX];
  struct pnut_endpoint_s from;
  struct pnut_stream_s stream;    /* Orders */
  bool told;                      /* It was given the first order */
  bool runs;                      /* What it was told last, or will be */
  bool full;                      /* The last order found no room */
  bool over;                      /* An order could not be given: gone */

  struct mesh_link_order_s orders[MESH_LINK_ORDERS];  /* In their order */
  uint8_t norders;
  struct mesh_link_text_s texts[MESH_LINK_TEXTS];
  pnut_mesh_provider_stored_t stored[MESH_LINK_STORED];
  uint8_t nstored;

  bool renewing;                  /* A new identity is being saved, for */
  struct pnut_request_s renewal;  /* this request */
  uint32_t broken;                /* Requests that did not hold */
};

struct mesh_link_s
{
  FAR struct pnut_module_s *module;
  struct mesh_link_config_s config;
  struct pnut_mesh_provider_server_s server;
  bool serving;
  struct mesh_link_side_s sides[MESH_LINK_SIDES];
  uint32_t number;                /* The last order's */
  uint8_t inside;                 /* Calls to this file under way */
  FAR struct pnut_timer_s *timer;
  uint32_t due;                   /* What the timer was set to, in ms */
  uint32_t wait;                  /* The next look's, in ms: it doubles */

  /* What is being sent, one at a time: too much for the stack */

  union
  {
    pnut_mesh_provider_start_t start;
    pnut_mesh_provider_known_channels_t channels;
    pnut_mesh_provider_known_nodes_t nodes;
  } out;
  pnut_mesh_provider_order_t order;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_link_open, mesh_link_close
 *
 * Description:
 *   Serve the providers.  Close, from the module's stop handler: no function
 *   of ops is called any more, not gone either, and requests not answered
 *   yet never are.  Harmless for a zeroed one.
 *
 * Input Parameters:
 *   link   - It stays where it is until it is closed.
 *   module - The module it belongs to, on a running loop; it logs as that.
 *   config - Copied.
 *
 * Returned Value:
 *   Zero (OK); a negated errno value, and nothing is open.
 *
 ****************************************************************************/

int mesh_link_open(FAR struct mesh_link_s *link,
                   FAR struct pnut_module_s *module,
                   FAR const struct mesh_link_config_s *config);
void mesh_link_close(FAR struct mesh_link_s *link);

/****************************************************************************
 * Name: mesh_link_told
 *
 * Description:
 *   Who sent an Attach, as ops->who was asked.
 *
 * Input Parameters:
 *   in        - Its body, as ops->who had it.
 *   program   - The caller's name in the programs' table, "" for a shell's
 *               command or for no program; NULL: that cannot be told now.
 *   permitted - It has the permission.
 *
 ****************************************************************************/

void mesh_link_told(FAR struct mesh_link_s *link,
                    FAR const struct pnut_request_s *req, FAR const void *in,
                    FAR const char *program, bool permitted);

/****************************************************************************
 * Name: mesh_link_answer
 *
 * Description:
 *   Answer a provider's Keys or Channels.  A connection that closed
 *   meanwhile is no error, and one of a provider that attached anew since
 *   gets its answer all the same.
 *
 *   A new identity that was saved (NONE for a Keys without a channel) ends
 *   what was ordered before for both sides: the provider drops the texts it
 *   has as this answer comes, and the texts it was not given yet are dropped
 *   here.
 *
 * Input Parameters:
 *   code - NONE, STORE, KEYS_LOST or INVALID.
 *
 ****************************************************************************/

void mesh_link_answer(FAR struct mesh_link_s *link,
                      FAR const struct pnut_request_s *req,
                      pnut_mesh_provider_error_code_t code);

/****************************************************************************
 * Name: mesh_link_attached
 *
 * Description:
 *   Whether a mesh's provider is attached.  It may not have opened its
 *   Orders yet, which an order waits for.
 *
 ****************************************************************************/

bool mesh_link_attached(FAR struct mesh_link_s *link, FAR const char *mesh);

/****************************************************************************
 * Name: mesh_link_run, mesh_link_stop
 *
 * Description:
 *   Order a mesh's provider to run, or to stop: the state it is to be in,
 *   which may be said as often as it is worked out; only a change is sent.
 *   A stop ends every text ordered before, those not given to it yet too.
 *
 * Returned Value:
 *   Zero (OK); -ENOTCONN when it is not attached: it is to be said again
 *   once it is.
 *
 ****************************************************************************/

int mesh_link_run(FAR struct mesh_link_s *link, FAR const char *mesh);
int mesh_link_stop(FAR struct mesh_link_s *link, FAR const char *mesh);

/****************************************************************************
 * Name: mesh_link_text, mesh_link_add_channel, mesh_link_remove_channel,
 *       mesh_link_advertise, mesh_link_make_keys
 *
 * Description:
 *   An order that a Report answers, given to a mesh's provider now, or kept
 *   until it gives credit or opens its Orders.  They go in the order they
 *   were made.
 *
 * Input Parameters:
 *   order - Its number, set on success: never zero, and never given twice,
 *           to whichever provider.
 *
 * Returned Value:
 *   Zero (OK); -ENOTCONN when the provider is not attached, and ops->gone
 *   was called or will be; -EBUSY when as many are kept as there is room
 *   for: MESH_LINK_TEXTS texts, or MESH_LINK_CHANGES of the others;
 *   -EINVAL for an id or a text that is empty or longer than its field.
 *
 ****************************************************************************/

int mesh_link_text(FAR struct mesh_link_s *link, FAR const char *mesh,
                   FAR const char *peer, bool group, FAR const char *text,
                   FAR uint32_t *order);
int mesh_link_add_channel(FAR struct mesh_link_s *link, FAR const char *mesh,
                          FAR uint32_t *order);
int mesh_link_remove_channel(FAR struct mesh_link_s *link,
                             FAR const char *mesh, FAR const char *channel,
                             FAR uint32_t *order);
int mesh_link_advertise(FAR struct mesh_link_s *link, FAR const char *mesh,
                        bool neighbours, FAR uint32_t *order);
int mesh_link_make_keys(FAR struct mesh_link_s *link, FAR const char *mesh,
                        FAR uint32_t *order);

/****************************************************************************
 * Name: mesh_link_give_up
 *
 * Description:
 *   Give a text up, by its order's number.  One that the provider was not
 *   given yet is dropped here, and the provider hears of neither.  A report
 *   of it may still come, sent before the provider read this.
 *
 * Returned Value:
 *   Zero (OK); -ENOTCONN; -EBUSY when MESH_LINK_TEXTS of these wait, which
 *   takes more texts at once than about->texts.
 *
 ****************************************************************************/

int mesh_link_give_up(FAR struct mesh_link_s *link, FAR const char *mesh,
                      uint32_t order);

/****************************************************************************
 * Name: mesh_link_stored
 *
 * Description:
 *   What became of a text that came (ops->received), by its key: on flash,
 *   or not kept.  It goes before every other order that waits, since a
 *   receipt waits for it.  When more than MESH_LINK_STORED wait, the oldest
 *   is dropped: its sender tries again.
 *
 * Returned Value:
 *   Zero (OK); -ENOTCONN; -EINVAL for a key that is empty or too long.
 *
 ****************************************************************************/

int mesh_link_stored(FAR struct mesh_link_s *link, FAR const char *mesh,
                     FAR const char *key, bool kept);

/****************************************************************************
 * Name: mesh_link_nodes_changed
 *
 * Description:
 *   The nodes kept changed other than by what the provider heard: it asks
 *   for them again.  One that waits already stands for all.
 *
 * Returned Value:
 *   Zero (OK); -ENOTCONN.
 *
 ****************************************************************************/

int mesh_link_nodes_changed(FAR struct mesh_link_s *link,
                            FAR const char *mesh);

#endif /* __PNUT_OS_MESH_MESH_LINK_H */
