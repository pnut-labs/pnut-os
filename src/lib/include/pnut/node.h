/****************************************************************************
 * pnut-os/src/lib/include/pnut/node.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_LIB_PNUT_NODE_H
#define __PNUT_OS_LIB_PNUT_NODE_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A LoRa node is known by two strings (RFC 0038, RFC 0039): its mesh, the
 * id of the provider that speaks it, and the node's id there.  Their
 * sizes, each with its NUL, as Contacts takes them.
 *
 * Of a mesh whose ids have a form that RFC 0039 gives, the functions here
 * know that form: MeshCore's is a node's public key, 64 hexadecimal
 * digits, kept in small letters.  Every other mesh's ids are opaque:
 * taken and compared as they are.
 *
 * An id is never written whole to a log, nor a node's name (RFC 0038).
 */

#define PNUT_NODE_MESH_MAX   64
#define PNUT_NODE_ID_MAX     65

#define PNUT_NODE_MESHCORE   "org.pnut.mesh.mc"

/* An id with a space after every fourth digit, with its NUL
 * (pnut_node_spaced()); one written short (pnut_node_short())
 */

#define PNUT_NODE_SPACED_MAX (PNUT_NODE_ID_MAX + PNUT_NODE_ID_MAX / 4)
#define PNUT_NODE_SHORT_MAX  24

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* What a key typed, or a link, holds so far, for the line under it */

struct pnut_node_typed_s
{
  uint16_t digits;                /* The key's digits */
  uint16_t whole;                 /* A whole key's; 0 for a mesh whose ids
                                   * are opaque */
  bool link;                      /* A link of the mesh's, or its start */
  bool wrong;                     /* Something in it that no key has */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

#ifdef __cplusplus
extern "C"
{
#endif

/****************************************************************************
 * Name: pnut_node_mesh
 *
 * Description:
 *   A mesh's name for the owner ("MeshCore"), which no language changes.
 *
 * Returned Value:
 *   The name; NULL for a mesh not known here.
 *
 ****************************************************************************/

FAR const char *pnut_node_mesh(FAR const char *mesh);

/****************************************************************************
 * Name: pnut_node_id
 *
 * Description:
 *   A node's id in the form it is kept and compared in: MeshCore's in
 *   small letters.  Only a whole one: half a key is nobody's.
 *
 * Returned Value:
 *   Zero (OK), the id in out, which may be id itself; -EINVAL for no
 *   mesh, or an id that is not one of that mesh's; -E2BIG for one longer
 *   than out.  An error leaves out as it was.
 *
 ****************************************************************************/

int pnut_node_id(FAR const char *mesh, FAR const char *id, FAR char *out,
                 size_t size);

/****************************************************************************
 * Name: pnut_node_typed
 *
 * Description:
 *   A node's id from what the owner typed: the key, in any letters, with
 *   spaces and new lines anywhere; or a link to a node, as MeshCore's own
 *   app shares one ("meshcore://contact/add?...&public_key=...").  Only
 *   the key is taken from a link: the name in it is whatever its sender
 *   wrote.  Of a mesh whose ids are opaque, the text without the spaces
 *   around it.
 *
 * Returned Value:
 *   Zero (OK), the id in out, as pnut_node_id()'s; -EINVAL for a text
 *   that holds no whole key; -E2BIG.  typed (if not NULL) says what the
 *   text holds, either way.
 *
 ****************************************************************************/

int pnut_node_typed(FAR const char *mesh, FAR const char *text,
                    FAR char *out, size_t size,
                    FAR struct pnut_node_typed_s *typed);

/****************************************************************************
 * Name: pnut_node_spaced, pnut_node_short
 *
 * Description:
 *   An id for the owner to read: whole, in capitals, by four ("C3D4 0123
 *   ..."), to compare with another phone's; short, its first eight digits
 *   and its last four.  Another mesh's as it is; short, one of more than
 *   16 bytes by its first eight and last four.  Short ones tell nodes
 *   apart on a screen, and prove nothing: anybody can make a key whose
 *   ends are the same.
 *
 * Returned Value:
 *   The text's length, cut to size.
 *
 ****************************************************************************/

size_t pnut_node_spaced(FAR const char *mesh, FAR const char *id,
                        FAR char *out, size_t size);
size_t pnut_node_short(FAR const char *mesh, FAR const char *id,
                       FAR char *out, size_t size);

#ifdef __cplusplus
}
#endif

#endif /* __PNUT_OS_LIB_PNUT_NODE_H */
