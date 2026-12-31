/****************************************************************************
 * pnut-os/src/meshcore/mc_presets.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* MeshCore's presets that fit the radio's band, 863 to 870 MHz: where on
 * the band the nodes of a country, or of a region, meet.  Nodes hear each
 * other only with the same frequency, bandwidth and spreading factor.
 */

#ifndef __PNUT_OS_MESHCORE_MC_PRESETS_H
#define __PNUT_OS_MESHCORE_MC_PRESETS_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdint.h>

#include <pnut/compiler.h>

#include "pnut/radio.pb.h"

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct mc_preset_s
{
  FAR const char *name;           /* As the setting has it */
  uint32_t frequency_hz;
  uint32_t bandwidth_hz;
  uint8_t spreading_factor;

  /* The bytes of its key by which a repeater writes itself into the path
   * of a packet this phone sends to everyone, 1 or 2: the sender chooses
   * for the whole way.  A path heard has its sender's size, up to 3.
   */

  uint8_t hash_size;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mc_preset_find
 *
 * Returned Value:
 *   The preset the setting names; NULL for a name that is none.  Settings
 *   gives no such name: a choice in its file that is no longer one is the
 *   setting's default.
 *
 ****************************************************************************/

FAR const struct mc_preset_s *mc_preset_find(FAR const char *name);

/****************************************************************************
 * Name: mc_preset_lora
 *
 * Description:
 *   A preset as Radio's Open and Configure take it, with what MeshCore's
 *   nodes have in common: the sync word, the preamble, the CRC.
 *
 * Input Parameters:
 *   preset      - One found, or the owner's own.
 *   coding_rate - 5 to 8, the setting's: 4/5 to 4/8.  It is not a part of
 *                 the preset: each packet says its own, so nodes with
 *                 different ones hear each other.
 *   power_dbm   - At the chip, the setting's.
 *   lora        - Filled, whole.
 *
 ****************************************************************************/

void mc_preset_lora(FAR const struct mc_preset_s *preset,
                    uint32_t coding_rate, int32_t power_dbm,
                    FAR pnut_radio_lora_t *lora);

#endif /* __PNUT_OS_MESHCORE_MC_PRESETS_H */
