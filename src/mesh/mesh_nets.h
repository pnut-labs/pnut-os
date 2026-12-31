/****************************************************************************
 * pnut-os/src/mesh/mesh_nets.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_MESH_MESH_NETS_H
#define __PNUT_OS_MESH_MESH_NETS_H

/* The meshes the layer knows (RFC 0039), each by its provider's id: what it
 * is, its channels and the owner's node on it (its about record), and the
 * nodes heard on it, in memory and in their files (mesh_files.h).  They are
 * read as the layer starts, and written when it is time to:
 *
 *   the about record   MESH_NETS_SOON after it changed; its channels before
 *                      whoever changed them is answered (mesh_nets_list())
 *   the nodes          as mesh_nodes_due() says
 *   both               as the program is asked to stop (mesh_nets_finish())
 *
 * A write that fails is tried again later, and what is in memory is used
 * meanwhile.  A file that a newer system wrote is not written over: what
 * changes is then in memory alone, and channels cannot be changed.
 *
 * All of it is called on the loop, and its functions (mesh_nets_ops_s and
 * the done handlers) are called there, never from inside a call to this
 * file.  They may call it, but for mesh_nets_deinit().
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/module.h>
#include <pnut/timer.h>

#include "pnut/mesh.pb.h"
#include "pnut/mesh_provider.pnut.h"

#include "mesh_files.h"
#include "mesh_nodes.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* As many meshes as Messages has transports; how often a provider goes in
 * ten minutes before the log says so
 */

#define MESH_NETS_MAX       MESH_FILES_MESHES
#define MESH_NETS_GONE      5

/* The waits, in ms: from a change of an about record to its write, which is
 * on flash within 10 s; before a write or a read that failed is tried again,
 * doubling to the longest
 */

#define MESH_NETS_SOON      5000
#define MESH_NETS_RETRY     30000
#define MESH_NETS_WAIT_MAX  600000

/* Times a nodes' file is read before the mesh goes on without it, twice as
 * long apart each time: half a minute in all.  It holds nothing that is not
 * heard again, and a flash that never reads it would keep the provider out.
 */

#define MESH_NETS_TRIES     5
#define MESH_NETS_READ      2000

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct mesh_nets_s;
struct mesh_net_s;

/* What became of a write: zero, it is on the flash; else a negated errno
 * value, and the flash has what it had
 */

typedef CODE void (*mesh_nets_done_t)(FAR void *arg,
                                      FAR struct mesh_net_s *net, int ret);

struct mesh_net_s                 /* A mesh */
{
  FAR struct mesh_nets_s *nets;

  /* As it is in use; about.mesh is its id.  Whoever changes it calls
   * mesh_nets_changed().  about.network is empty until its provider said
   * what it is.
   */

  pnut_mesh_about_record_t about;
  bool listed;                    /* The channels are the ones that its
                                   * provider told, read from the file or
                                   * since.  Not set: the file was not there
                                   * or damaged, and they are no more than a
                                   * guess: nothing is taken for gone because
                                   * they lack it */
  struct mesh_nodes_s nodes;
  bool loaded;                    /* The nodes' file is read: before that
                                   * nothing is asked of nodes */

  /* mesh.c's: what it told the others of this mesh */

  bool described;                 /* Messages knows its transport */
  bool runs;                      /* Its provider was ordered to run */
  uint8_t texts;                  /* Attach's: texts at once, */
  uint8_t group_max;              /* and the most one in a channel holds */
  uint8_t saving;                 /* Keys of it on their way to the flash */
  uint8_t state;                  /* What Messages was told last: its State
                                   * and one, 0 for nothing */
  struct pnut_request_s lister;   /* Channels', while they are written */
  uint64_t gone[MESH_NETS_GONE];  /* When its provider went, ms */
  uint8_t oldest;                 /* Of these */
  uint64_t warned;                /* When the log said it last, or 0 */

  /* mesh_nets.c's */

  char digits[MESH_FILES_DIGITS];
  bool changed;                   /* The record is not on the flash */
  bool writing;
  bool newer;                     /* Its file is a newer system's */
  bool last;                      /* Written as the program stops */
  uint64_t due;                   /* When it is written, ms */
  uint32_t wait;                  /* The next wait after a failure */

  /* The next channels; whether they are in the write under way */

  FAR pnut_mesh_provider_channels_request_t *list;
  bool listing;
  mesh_nets_done_t list_done;
  FAR void *list_arg;
  bool save_waits;                /* For a write after the one under way */
  mesh_nets_done_t save_done;
  FAR void *save_arg;

  uint8_t tries;                  /* Readings of the nodes that failed */
  uint64_t read_due;              /* When they are read (again), ms */
  bool reading;
  bool nodes_writing;
  bool nodes_newer;
  bool nodes_last;
  bool nodes_failing;             /* The last write failed, and was logged */
};

struct mesh_nets_ops_s
{
  /* The about records are read, and with them the meshes known before: once.
   * Then each one's nodes.
   */

  CODE void (*known)(FAR void *arg);
  CODE void (*loaded)(FAR void *arg, FAR struct mesh_net_s *net);

  /* What mesh_nets_finish() began is done */

  CODE void (*finished)(FAR void *arg);
};

struct mesh_nets_config_s
{
  FAR const char *dir;            /* Kept, not copied */
  uint16_t nodes;                 /* Kept for each mesh, at most */
  FAR const struct mesh_nets_ops_s *ops;
  FAR void *arg;
  CODE uint64_t (*now)(void);     /* A test's clock, in ms; NULL for the
                                   * monotonic one */
  uint32_t soon;                  /* ms; 0 for each one's own */
  uint32_t retry;
  uint32_t read;
};

struct mesh_nets_s
{
  /* To read */

  bool known;                     /* The about records are read */
  uint8_t count;
  FAR struct mesh_net_s *nets[MESH_NETS_MAX];  /* One keeps its place */

  /* Its own */

  FAR struct pnut_module_s *module;
  struct mesh_nets_config_s config;
  struct mesh_files_s files;
  bool started;
  bool finishing;
  bool reading;
  uint64_t again;                 /* When they are read again, ms */
  uint32_t wait;
  FAR struct pnut_timer_s *timer;
  uint64_t due;                   /* It ends */

  /* As it is written: too much for the stack */

  pnut_mesh_about_record_t record;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_nets_start, mesh_nets_stop, mesh_nets_deinit
 *
 * Description:
 *   Read the about records in the folder, then each mesh's nodes.  While the
 *   folder cannot be read for a fault of the flash, that is tried again for
 *   as long as it takes: taken for empty, the records would be written over,
 *   and the channels' names lost.  It takes one of the loop's timers, with
 *   room for another for a moment, and for each mesh as it becomes known
 *   about 3 KB and its table of nodes.
 *
 *   Stop, from the module's stop handler: nothing is called any more, and
 *   what was not written is lost.  Deinit, after pnut_loop_destroy(), gives
 *   the memory back.  Both are harmless for a zeroed one.
 *
 * Input Parameters:
 *   module - The module it belongs to, on a running loop with a worker; it
 *            logs as that.
 *   config - Copied.
 *
 ****************************************************************************/

void mesh_nets_start(FAR struct mesh_nets_s *nets,
                     FAR struct pnut_module_s *module,
                     FAR const struct mesh_nets_config_s *config);
void mesh_nets_stop(FAR struct mesh_nets_s *nets);
void mesh_nets_deinit(FAR struct mesh_nets_s *nets);

/****************************************************************************
 * Name: mesh_nets_finish
 *
 * Description:
 *   Write what is not on the flash now, whenever it was due: the program is
 *   asked to stop.  Each file is written once more at most.
 *
 * Returned Value:
 *   Zero (OK): there is nothing to write; -EINPROGRESS, and ops->finished()
 *   is called once it is written, or cannot be.
 *
 ****************************************************************************/

int mesh_nets_finish(FAR struct mesh_nets_s *nets);

/****************************************************************************
 * Name: mesh_nets_find, mesh_nets_add
 *
 * Description:
 *   A mesh by its provider's id; one not known before, whose nodes are read
 *   now (ops->loaded()): its file may be there though its record is not.
 *
 * Returned Value:
 *   mesh_nets_find(): NULL for none.  mesh_nets_add(): zero (OK), the mesh
 *   in netp, its about record empty but for the id, and not listed; -EAGAIN
 *   while the records are not read; -EEXIST for an id whose files are
 *   another's, or for one known; -ENOSPC past MESH_NETS_MAX; -EINVAL;
 *   -ENOMEM.
 *
 ****************************************************************************/

FAR struct mesh_net_s *mesh_nets_find(FAR const struct mesh_nets_s *nets,
                                      FAR const char *mesh);
int mesh_nets_add(FAR struct mesh_nets_s *nets, FAR const char *mesh,
                  FAR struct mesh_net_s **netp);

/****************************************************************************
 * Name: mesh_nets_changed, mesh_nets_now, mesh_nets_heard
 *
 * Description:
 *   Its about record was changed, or its table of nodes: to be written when
 *   it is time to; or, a record that would be wrong after a restart, now.
 *
 ****************************************************************************/

void mesh_nets_changed(FAR struct mesh_net_s *net);
void mesh_nets_now(FAR struct mesh_net_s *net);
void mesh_nets_heard(FAR struct mesh_net_s *net);

/****************************************************************************
 * Name: mesh_nets_list
 *
 * Description:
 *   A mesh's channels, all of them, in place of those there are: in use, and
 *   listed, once they are on the flash, just before done is called.  Until
 *   then, and where the write fails, about has the old ones.
 *
 * Returned Value:
 *   Zero (OK), and done is called later, once; a negated errno value, and it
 *   is not: -EALREADY where they are the ones listed, and on the flash;
 *   -EBUSY while others are being written, -ENOTSUP where the file is a
 *   newer system's, -ENOMEM, or why the write could not begin.
 *
 ****************************************************************************/

int mesh_nets_list(FAR struct mesh_net_s *net,
                   FAR const pnut_mesh_provider_channels_request_t *in,
                   mesh_nets_done_t done, FAR void *arg);

/****************************************************************************
 * Name: mesh_nets_save
 *
 * Description:
 *   Write a mesh's about record now, for whoever has to answer only once it
 *   is on the flash.
 *
 * Returned Value:
 *   As mesh_nets_list(); -EBUSY while another waits for its own.
 *
 ****************************************************************************/

int mesh_nets_save(FAR struct mesh_net_s *net, mesh_nets_done_t done,
                   FAR void *arg);

/****************************************************************************
 * Name: mesh_nets_when
 *
 * Description:
 *   Now, as the table of nodes is told it.
 *
 ****************************************************************************/

struct mesh_when_s mesh_nets_when(FAR const struct mesh_nets_s *nets);

#endif /* __PNUT_OS_MESH_MESH_NETS_H */
