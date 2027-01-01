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
 * (pnut_node_spaced()); one written short (pnut_node_short()); its first
 * four digits (pnut_node_brief())
 */

#define PNUT_NODE_SPACED_MAX (PNUT_NODE_ID_MAX + PNUT_NODE_ID_MAX / 4)
#define PNUT_NODE_SHORT_MAX  24
#define PNUT_NODE_BRIEF_MAX  5

/* A link to a node (pnut_node_link()) with a name of 40 bytes, as long as
 * the Mesh interface has them, each written as three; with its NUL
 */

#define PNUT_NODE_LINK_MAX   232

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

/****************************************************************************
 * Name: pnut_node_brief
 *
 * Description:
 *   An id's first four digits in capitals ("2B91"), to put beside the name
 *   that a node sent, so that two of one name are told apart; or in place of
 *   a name.  They prove even less than a short id: a key that begins with
 *   any four digits is made in no time.  Where the owner decides whom to
 *   trust, the whole id is shown (pnut_node_spaced()).
 *
 * Returned Value:
 *   Four; or 0, with an empty text in out, for an id that does not begin
 *   with four digits, such as a channel's, for a mesh whose ids are opaque,
 *   and for an out with no room for all four (PNUT_NODE_BRIEF_MAX).
 *
 ****************************************************************************/

size_t pnut_node_brief(FAR const char *mesh, FAR const char *id,
                       FAR char *out, size_t size);

/****************************************************************************
 * Name: pnut_node_has_key
 *
 * Description:
 *   Whether an id is the node's public key, whole, and so what the owner can
 *   compare with the other phone's to be sure whose node it is.  Not so for
 *   half a key, for a channel's id, nor for any id of a mesh whose ids are
 *   opaque.
 *
 ****************************************************************************/

bool pnut_node_has_key(FAR const char *mesh, FAR const char *id);

/****************************************************************************
 * Name: pnut_node_link
 *
 * Description:
 *   A link to a node, for somebody else's phone to add it from, in the
 *   form that MeshCore's documentation gives:
 *   "meshcore://contact/add?name=Ridge%20hut&public_key=...&type=2".
 *   pnut_node_typed() reads the key back, and nothing else.  The whole id is
 *   in it, so it is never written to a log either.
 *
 *   The name is written so that none of it is taken for a part of the link:
 *   every byte but ASCII's letters, digits and - . _ ~ as %XX.  It need not
 *   be one that can be read, nor valid UTF-8.  Whether the link fits a
 *   message is the caller's to look at: a byte of the name may take three,
 *   and a mesh's message may have room for fewer than PNUT_NODE_LINK_MAX.
 *
 *   What is not known is left out: an empty name, a kind of 0.  Such a link
 *   leaves the documented form, which lists both and calls neither optional:
 *   pnut-os reads it; whether MeshCore's own app does was not tried.
 *
 * Input Parameters:
 *   mesh, id - The node; its id in any letters.
 *   name     - Its name, or "".
 *   kind     - What it is, a MeshNodeKind (pnut/mesh.proto), whose numbers
 *              are MeshCore's own; or 0.
 *   out      - May be neither id nor name.
 *
 * Returned Value:
 *   Zero (OK), the link in out; -ENOTSUP for a mesh that has no links, or
 *   none known here: nothing to share is offered then; -EINVAL for an id
 *   that is not one of the mesh's, or a kind its links do not know; -E2BIG
 *   for a link longer than out.  An error leaves out as it was.
 *
 ****************************************************************************/

int pnut_node_link(FAR const char *mesh, FAR const char *id,
                   FAR const char *name, unsigned int kind, FAR char *out,
                   size_t size);

/****************************************************************************
 * Name: pnut_node_which
 *
 * Description:
 *   The mesh that a text typed or pasted is of, where nothing else says it:
 *   the one whose whole key or link it is, as pnut_node_typed() reads them,
 *   which then gives the id.  One of a mesh whose ids are opaque is never
 *   found so, as any text could be one.
 *
 * Returned Value:
 *   How many meshes it could be of: 0 for none, and for a key that is not
 *   whole yet; 1; or more, where only the owner knows which.  For 1, *mesh
 *   points to that mesh's id, a constant that is never freed; for any other
 *   number it is NULL.  mesh itself may not be NULL.
 *
 ****************************************************************************/

int pnut_node_which(FAR const char *text, FAR const char **mesh);

#ifdef __cplusplus
}
#endif

#endif /* __PNUT_OS_LIB_PNUT_NODE_H */
