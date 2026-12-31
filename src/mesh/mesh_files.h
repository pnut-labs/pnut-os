/****************************************************************************
 * pnut-os/src/mesh/mesh_files.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_MESH_MESH_FILES_H
#define __PNUT_OS_MESH_MESH_FILES_H

/* The mesh layer's files but for the keys (RFC 0039): for each provider
 * <digits>.about, what it is and its channels, and <digits>.nodes, the
 * nodes it heard (MeshAboutRecord, MeshNodesHead and MeshNodeRecord in
 * pnut/mesh.proto).
 *
 * Every call here is made on the loop and returns at once; the files are
 * read and written on its worker.  A call that returns zero is answered
 * later, on the loop, by its done handler, once; one that returns an error
 * is not answered.  When the loop is destroyed, what is not answered yet
 * never is, and the file stays as it was.  Calls for the same file are done
 * one after another, in the order made, so a caller need not wait for one
 * before it makes the next.
 *
 * A file is written beside the old one and then put in its place
 * (pnut/file.h): when it fails, the old one stays.  A file of a higher
 * version, which a newer system wrote, is neither read nor written over:
 * each call says -ENOTSUP, and will as long as this system runs.
 *
 * Nothing is logged here.  Errors are the file system's, or:
 *
 *   -ENOENT    no file
 *   -EBADMSG   the file is damaged, or cut short; it may be written over
 *   -ENOTSUP   a newer system's
 *   -ESTALE    the file of another id with the same digits (below); it may
 *              be written over
 *   -EAGAIN    a table got shorter while it was written (below)
 *   -E2BIG     more about records than MESH_FILES_MESHES
 *   -EBUSY     too much work waits for the loop's worker: again later
 *   -EINVAL    no mesh, or an id too long
 *   -ENOMEM
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/loop.h>

#include "pnut/mesh.pb.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MESH_FILES_DIR_MAX  96    /* The folder's path, with its NUL */
#define MESH_FILES_DIGITS   9     /* An id's digits, with their NUL */
#define MESH_FILES_PIECE    32    /* Nodes in a job, at most */
#define MESH_FILES_MESHES   8     /* About records read: as many as Messages
                                   * has transports */

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct mesh_files_op_s;

struct mesh_files_s
{
  FAR struct pnut_loop_s *loop;
  FAR const char *dir;
  FAR struct mesh_files_op_s *ops;
};

typedef CODE void (*mesh_files_done_t)(FAR void *arg, int ret);

/* An about record read: its file's digits, and zero with the record, or an
 * error with NULL.  The record is there until the handler returns.
 */

typedef CODE void (*mesh_files_about_t)(FAR void *arg,
                                        FAR const char *digits, int ret,
                                        FAR const pnut_mesh_about_record_t *
                                        about);

/* Nodes read, 1 to MESH_FILES_PIECE of them, there until the handler
 * returns
 */

typedef CODE void (*mesh_files_nodes_t)(FAR void *arg,
                                        FAR const pnut_mesh_node_record_t *
                                        nodes, size_t count);

/* The next nodes to write, max at most; how many: fewer than max only where
 * there are no more.  *place is zero at first, and the handler's own then:
 * where it goes on.  mesh_nodes_records() does just this.
 */

typedef CODE size_t (*mesh_files_next_t)(FAR void *arg, FAR uint32_t *place,
                                         FAR pnut_mesh_node_record_t *nodes,
                                         size_t max);

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_files_init
 *
 * Description:
 *   The files in a folder, on a loop with a worker.  Nothing is read.  dir
 *   is kept, not copied.
 *
 ****************************************************************************/

void mesh_files_init(FAR struct mesh_files_s *files,
                     FAR struct pnut_loop_s *loop, FAR const char *dir);

/****************************************************************************
 * Name: mesh_files_digits
 *
 * Description:
 *   The digits that name a mesh's files: the first 8 hexadecimal digits of
 *   the SHA-256 of its provider's id, in small letters.  Another id with
 *   the same digits can be made on purpose, so they prove nothing: whose
 *   the files are, the id in the about record says.
 *
 * Input Parameters:
 *   digits - MESH_FILES_DIGITS bytes.
 *
 ****************************************************************************/

void mesh_files_digits(FAR const char *mesh, FAR char *digits);

/****************************************************************************
 * Name: mesh_files_read_abouts
 *
 * Description:
 *   Read every about record there is, for the layer's start, when it does
 *   not know yet whose they are: each is given to a handler, one after
 *   another, then done is called.
 *
 *   A record that names an id with other digits than its file is damaged.
 *
 * Input Parameters:
 *   about - Called for each file, one that cannot be read too: then the
 *           layer knows that there is one, not whose.
 *   done  - Zero, with no folder and no file too; -E2BIG: there are more
 *           than MESH_FILES_MESHES, and only so many were given; or why the
 *           folder could not be read.
 *
 * Returned Value:
 *   Zero (OK); a negated errno value: neither handler is called.
 *
 ****************************************************************************/

int mesh_files_read_abouts(FAR struct mesh_files_s *files,
                           mesh_files_about_t about, mesh_files_done_t done,
                           FAR void *arg);

/****************************************************************************
 * Name: mesh_files_write_about
 *
 * Description:
 *   Write a provider's about record, in the file of about->mesh's digits.
 *   The record is copied; its version is set here.
 *
 ****************************************************************************/

int mesh_files_write_about(FAR struct mesh_files_s *files,
                           FAR const pnut_mesh_about_record_t *about,
                           mesh_files_done_t done, FAR void *arg);

/****************************************************************************
 * Name: mesh_files_read_nodes
 *
 * Description:
 *   Read a mesh's nodes, a piece at a time.  Of a file that is damaged or
 *   cut short, those before the damage are given, and done has the error:
 *   they are good, and the rest will be heard again.
 *
 * Input Parameters:
 *   nodes - Called for each piece; not at all for a file without nodes.
 *   done  - Zero once all are given; an error.
 *
 ****************************************************************************/

int mesh_files_read_nodes(FAR struct mesh_files_s *files,
                          FAR const char *mesh, mesh_files_nodes_t nodes,
                          mesh_files_done_t done, FAR void *arg);

/****************************************************************************
 * Name: mesh_files_write_nodes
 *
 * Description:
 *   Write a mesh's nodes, a piece at a time: next is called for each, the
 *   first time before this returns, then on the loop as each piece is
 *   written, until it has no more.  So the table may change meanwhile.  It
 *   may get longer; where next gave fewer than count in all, as when a node
 *   went, the old file stays, done has -EAGAIN, and the caller begins again
 *   at once.
 *
 * Input Parameters:
 *   count - How many there are now.
 *   next  - It gives them.
 *
 ****************************************************************************/

int mesh_files_write_nodes(FAR struct mesh_files_s *files,
                           FAR const char *mesh, uint32_t count,
                           mesh_files_next_t next, mesh_files_done_t done,
                           FAR void *arg);

#endif /* __PNUT_OS_MESH_MESH_FILES_H */
