/****************************************************************************
 * pnut-os/src/mesh/mesh_choice.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_MESH_MESH_CHOICE_H
#define __PNUT_OS_MESH_MESH_CHOICE_H

/* The mesh layer's rules (RFC 0039): from what the layer knows now, who
 * runs, what Messages is told of each mesh, and what the topic mesh says.
 * Nothing is kept and nothing is called, so each may be asked again after
 * every change.
 *
 * Going quiet fails every text that waits in Messages (RFC 0029), so what
 * is not known is never said as quiet: it is waiting.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A reason, with its NUL: as MessagesTransport and MessagesReportRequest
 * hold one
 */

#define MESH_REASON_MAX  65

/****************************************************************************
 * Public Types
 ****************************************************************************/

enum mesh_keys_e                  /* The owner's keys */
{
  MESH_KEYS_KNOWN = 0,
  MESH_KEYS_LOST,                 /* Their file cannot be opened */
  MESH_KEYS_NEWER                 /* A newer system wrote it */
};

/* What the layer knows.  What is not known yet is left zero, and sure is
 * not set.  The choice and a side's identity are given as soon as they are
 * known, sure or not: they alone say who runs, so that no provider is told
 * to stop for want of the topic radio.
 */

struct mesh_known_s
{
  bool sure;                      /* The choice, the topic radio and the
                                   * key file are known, all three */
  FAR const char *choice;         /* The setting radio.lora.app; NULL or ""
                                   * while it is not known */
  FAR const char *holder;         /* Who has the radio, NULL or "" for
                                   * nobody */
  bool region;                    /* One is in use */
  bool airplane;
  uint8_t keys;                   /* enum mesh_keys_e */
};

struct mesh_side_s                /* A provider the layer knows of */
{
  FAR const char *id;
  FAR const char *network;        /* As it calls itself: "MeshCore"; NULL or
                                   * "": it is called by its id */
  bool attached;
  bool identity;                  /* Its key is there: not set while the key
                                   * file is not known */
  bool lost;                      /* Its identity alone is not in the file */
};

struct mesh_told_s                /* What follows for it */
{
  uint8_t state;                  /* MessagesTransport's State */
  char reason[MESH_REASON_MAX];   /* QUIET's, one of RFC 0029's codes; else
                                   * empty */
  bool run;                       /* The order run; else stop */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_choice
 *
 * Description:
 *   What follows for one provider: the state and the reason its transport
 *   has in Messages, and whether it is to run.
 *
 *   It runs from when the choice names it and its identity is there: with
 *   airplane mode on, with no region and before the topic radio is known
 *   too, since Radio refuses what may not be sent.  So a provider can run
 *   while its transport is quiet.
 *
 * Input Parameters:
 *   sides, nsides - Every provider the layer knows of, attached or not: the
 *                   name of the one chosen instead is taken from here.
 *   which         - The one it is asked for.
 *
 ****************************************************************************/

void mesh_choice(FAR const struct mesh_known_s *known,
                 FAR const struct mesh_side_s *sides, int nsides, int which,
                 FAR struct mesh_told_s *told);

/****************************************************************************
 * Name: mesh_choice_topic
 *
 * Description:
 *   The state on the topic mesh, of the mesh that is on.
 *
 * Returned Value:
 *   MeshInfo's State.  A choice that names none of sides is OTHER, a
 *   program that is no mesh.
 *
 ****************************************************************************/

uint8_t mesh_choice_topic(FAR const struct mesh_known_s *known,
                          FAR const struct mesh_side_s *sides, int nsides);

#endif /* __PNUT_OS_MESH_MESH_CHOICE_H */
