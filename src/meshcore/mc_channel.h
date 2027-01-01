/****************************************************************************
 * pnut-os/src/meshcore/mc_channel.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* MeshCore's channels: the public one, and those the owner adds by a #name,
 * a key or a link.  A channel is its key: whoever has it reads and writes
 * there, and two of one key are the same channel, whatever each is called.
 * Its id and the byte its packets begin with are made from the key.
 */

#ifndef __PNUT_OS_MESHCORE_MC_CHANNEL_H
#define __PNUT_OS_MESHCORE_MC_CHANNEL_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

#include "pnut/mesh.pb.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A channel's key, in bytes: MeshCore's phones take no other size; and as
 * mc_crypt.h takes it, with zeros after it
 */

#define MC_CHANNEL_KEY      16
#define MC_CHANNEL_SECRET   32

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct mc_channel_s
{
  /* As the mesh layer is told of it, with no key: its id, which is the same
   * whenever the same channel is joined again, its name and its kind.  It
   * is NAMED only while the name gives the key: a channel called "#rain"
   * with a key of its own is PRIVATE.
   */

  pnut_mesh_channel_t told;

  /* The first byte of its packets' payload.  Several channels may have the
   * same: each one's secret is tried.
   */

  uint8_t hash;

  /* The key, MC_CHANNEL_KEY bytes, which is what the layer seals, then
   * zeros.  Never logged; wiped (pnut_wipe()) when the channel goes.
   */

  uint8_t secret[MC_CHANNEL_SECRET];
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mc_channel_public
 *
 * Description:
 *   MeshCore's own channel, "Public", there from the start.  Its key is
 *   known to everybody and always here: the layer keeps none for it.
 *
 ****************************************************************************/

void mc_channel_public(FAR struct mc_channel_s *channel);

/****************************************************************************
 * Name: mc_channel_kept
 *
 * Description:
 *   A channel the layer kept, from its key.  Its name is taken as it is: it
 *   was checked when the channel was added, by the rules of that time, and
 *   is empty where the layer lost its list.  The name and the key may be the
 *   channel's own.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL for a key that is not of MC_CHANNEL_KEY bytes: the
 *   public one's is empty, and it is asked of mc_channel_public().
 *
 ****************************************************************************/

int mc_channel_kept(FAR struct mc_channel_s *channel, FAR const char *name,
                    FAR const uint8_t *key, size_t len);

/****************************************************************************
 * Name: mc_channel_given
 *
 * Description:
 *   A channel from what the owner gave to add one: a #name alone, a key
 *   with a name, or a link alone, as MeshCore's own app shares one
 *   ("meshcore://channel/add?name=...&secret=...").  Each is empty when not
 *   given: spaces alone are something given, and none of the three.
 *
 *   A #name counts to the byte: "#Rain" is another channel than "#rain".  A
 *   key is 32 hexadecimal digits in any letters, with spaces and new lines
 *   anywhere.  A link's own words may be in any letters, tabs and new lines
 *   anywhere in it are left out, and both its name and its key may be
 *   escaped (%XX, + for a space).  Its parts that are not known are passed
 *   over.
 *
 *   With the key of the public channel it is that one, whatever it was
 *   called.  Whether the channel is joined already is for the caller to
 *   see, by its id.
 *
 * Input Parameters:
 *   channel - It holds zeros after an error.
 *   name    - Spaces around it are left out, tabs and new lines too.
 *   typed   - A key, as typed.
 *   link    - A link, as typed or pasted.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL for what is none of the three: a key of another
 *   length, 32 bytes among them; a link without a name and a whole key, or
 *   with either of them twice; a name over the 32 bytes the layer has room
 *   for, or one that nobody can read (pnut/name.h); a #name alone with
 *   nothing after the #.
 *
 ****************************************************************************/

int mc_channel_given(FAR struct mc_channel_s *channel, FAR const char *name,
                     FAR const char *typed, FAR const char *link);

#endif /* __PNUT_OS_MESHCORE_MC_CHANNEL_H */
