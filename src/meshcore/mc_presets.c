/****************************************************************************
 * pnut-os/src/meshcore/mc_presets.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* MeshCore's presets (mc_presets.h).  Their names are the choices of the
 * setting (pnut/meshcore.proto); another is a row here and a choice there.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "mc_presets.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* What MeshCore's nodes have in common: the sync word of private networks,
 * and a preamble of more symbols at a low spreading factor, where each is
 * short
 */

#define PRESET_SYNC_WORD      0x12
#define PRESET_PREAMBLE       16
#define PRESET_PREAMBLE_LOW   32
#define PRESET_LOW            8         /* The spreading factor up to which */

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* All of them lie in 869.40 to 869.65 MHz, where a device may send for
 * 10 % of an hour
 */

static const struct mc_preset_s g_presets[] =
{
  { "eu-narrow",   869618000, 62500,  8,  1 },
  { "eu-old",      869525000, 250000, 11, 1 },
  { "czechia",     869432000, 62500,  7,  2 },
  { "hungary",     869618000, 62500,  7,  2 },
  { "netherlands", 869618000, 62500,  7,  1 },
  { "limburg",     869618000, 62500,  8,  2 },
  { "portugal",    869618000, 62500,  7,  2 },
  { "slovakia",    869618000, 62500,  7,  2 },
  { "switzerland", 869618000, 62500,  8,  1 }
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mc_preset_find
 ****************************************************************************/

FAR const struct mc_preset_s *mc_preset_find(FAR const char *name)
{
  size_t i;

  for (i = 0; i < sizeof(g_presets) / sizeof(g_presets[0]); i++)
    {
      if (strcmp(g_presets[i].name, name) == 0)
        {
          return &g_presets[i];
        }
    }

  return NULL;
}

/****************************************************************************
 * Name: mc_preset_lora
 ****************************************************************************/

void mc_preset_lora(FAR const struct mc_preset_s *preset,
                    uint32_t coding_rate, int32_t power_dbm,
                    FAR pnut_radio_lora_t *lora)
{
  memset(lora, 0, sizeof(*lora));
  lora->frequency_hz     = preset->frequency_hz;
  lora->bandwidth_hz     = preset->bandwidth_hz;
  lora->spreading_factor = preset->spreading_factor;
  lora->coding_rate      = coding_rate;
  lora->sync_word        = PRESET_SYNC_WORD;
  lora->preamble         = preset->spreading_factor <= PRESET_LOW ?
                           PRESET_PREAMBLE_LOW : PRESET_PREAMBLE;
  lora->power_dbm        = power_dbm;
  lora->crc              = true;
  lora->invert_iq        = false;
}
