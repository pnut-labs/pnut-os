/****************************************************************************
 * pnut-os/src/mesh/mesh_choice.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The mesh layer's rules (mesh_choice.h), as one list: the first line that
 * is so says what a transport's state is, and what the topic's.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "pnut/mesh.pb.h"
#include "pnut/messages.pb.h"

#include "mesh_choice.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CHOICE_OFF       "off"
#define CHOICE_SWITCHED  "switched "

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* The list, in its order */

enum choice_line_e
{
  CHOICE_UNSURE = 0,
  CHOICE_NOBODY,
  CHOICE_ANOTHER,
  CHOICE_KEYS_NEWER,
  CHOICE_KEYS_LOST,
  CHOICE_NO_IDENTITY,
  CHOICE_AIRPLANE,
  CHOICE_NO_REGION,
  CHOICE_NOT_THERE,
  CHOICE_WELL
};

struct choice_says_s
{
  uint8_t state;                  /* MessagesTransport's */
  uint8_t topic;                  /* MeshInfo's */
  FAR const char *reason;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct choice_says_s g_choice_says[] =
{
  [CHOICE_UNSURE] =
  {
    PNUT_MESSAGES_TRANSPORT_STATE_WAITING,
    PNUT_MESH_INFO_STATE_STARTING, ""
  },
  [CHOICE_NOBODY] =
  {
    PNUT_MESSAGES_TRANSPORT_STATE_QUIET,
    PNUT_MESH_INFO_STATE_OFF, "off"
  },
  [CHOICE_ANOTHER] =
  {
    PNUT_MESSAGES_TRANSPORT_STATE_QUIET,
    PNUT_MESH_INFO_STATE_OTHER, CHOICE_SWITCHED
  },
  [CHOICE_KEYS_NEWER] =
  {
    PNUT_MESSAGES_TRANSPORT_STATE_QUIET,
    PNUT_MESH_INFO_STATE_KEYS_LOST, "keys-newer"
  },
  [CHOICE_KEYS_LOST] =
  {
    PNUT_MESSAGES_TRANSPORT_STATE_QUIET,
    PNUT_MESH_INFO_STATE_KEYS_LOST, "keys-lost"
  },
  [CHOICE_NO_IDENTITY] =
  {
    PNUT_MESSAGES_TRANSPORT_STATE_QUIET,
    PNUT_MESH_INFO_STATE_NO_IDENTITY, "no-identity"
  },
  [CHOICE_AIRPLANE] =
  {
    PNUT_MESSAGES_TRANSPORT_STATE_QUIET,
    PNUT_MESH_INFO_STATE_AIRPLANE, "airplane"
  },
  [CHOICE_NO_REGION] =
  {
    PNUT_MESSAGES_TRANSPORT_STATE_QUIET,
    PNUT_MESH_INFO_STATE_NO_REGION, "no-region"
  },
  [CHOICE_NOT_THERE] =
  {
    PNUT_MESSAGES_TRANSPORT_STATE_WAITING,
    PNUT_MESH_INFO_STATE_STARTING, ""
  },
  [CHOICE_WELL] =
  {
    PNUT_MESSAGES_TRANSPORT_STATE_READY,
    PNUT_MESH_INFO_STATE_ON, ""
  },
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The choice, or "" for nobody */

static FAR const char *choice_of(FAR const struct mesh_known_s *known)
{
  return known->choice == NULL || strcmp(known->choice, CHOICE_OFF) == 0 ?
         "" : known->choice;
}

static bool choice_keys(FAR const struct mesh_known_s *known,
                        FAR const struct mesh_side_s *side)
{
  return known->keys == MESH_KEYS_KNOWN && !side->lost && side->identity;
}

/* The list's first line that is so for a provider; NULL for a program that
 * the layer knows as no mesh's
 */

static int choice_line(FAR const struct mesh_known_s *known,
                       FAR const struct mesh_side_s *side)
{
  FAR const char *choice = choice_of(known);

  if (!known->sure)
    {
      return CHOICE_UNSURE;
    }

  if (choice[0] == '\0')
    {
      return CHOICE_NOBODY;
    }

  if (side == NULL || strcmp(choice, side->id) != 0)
    {
      return CHOICE_ANOTHER;
    }

  if (known->keys == MESH_KEYS_NEWER)
    {
      return CHOICE_KEYS_NEWER;
    }

  if (known->keys != MESH_KEYS_KNOWN || side->lost)
    {
      return CHOICE_KEYS_LOST;
    }

  if (!side->identity)
    {
      return CHOICE_NO_IDENTITY;
    }

  if (known->airplane)
    {
      return CHOICE_AIRPLANE;
    }

  if (!known->region)
    {
      return CHOICE_NO_REGION;
    }

  if (!side->attached || known->holder == NULL ||
      strcmp(known->holder, side->id) != 0)
    {
      return CHOICE_NOT_THERE;
    }

  return CHOICE_WELL;
}

/* The provider chosen, or NULL */

static FAR const struct mesh_side_s *
choice_side(FAR const struct mesh_known_s *known,
            FAR const struct mesh_side_s *sides, int nsides)
{
  int i;

  for (i = 0; i < nsides; i++)
    {
      if (strcmp(sides[i].id, choice_of(known)) == 0)
        {
          return &sides[i];
        }
    }

  return NULL;
}

/* A name added to a reason, cut at a character's start to fit */

static void choice_name(FAR char *reason, FAR const char *name)
{
  size_t at   = strlen(reason);
  size_t room = MESH_REASON_MAX - 1 - at;
  size_t n    = strlen(name);

  if (n > room)
    {
      n = room;
      while (n > 0 && ((uint8_t)name[n] & 0xc0) == 0x80)
        {
          n--;
        }
    }

  memcpy(reason + at, name, n);
  reason[at + n] = '\0';
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void mesh_choice(FAR const struct mesh_known_s *known,
                 FAR const struct mesh_side_s *sides, int nsides, int which,
                 FAR struct mesh_told_s *told)
{
  FAR const struct mesh_side_s *side = &sides[which];
  FAR const struct mesh_side_s *chosen;
  FAR const char *name;
  int line = choice_line(known, side);

  memset(told, 0, sizeof(*told));
  told->state = g_choice_says[line].state;
  told->run   = strcmp(choice_of(known), side->id) == 0 &&
                choice_keys(known, side);

  snprintf(told->reason, sizeof(told->reason), "%s",
           g_choice_says[line].reason);
  if (line == CHOICE_ANOTHER)
    {
      chosen = choice_side(known, sides, nsides);
      name   = chosen != NULL ? chosen->network : NULL;
      choice_name(told->reason,
                  name != NULL && name[0] != '\0' ? name : known->choice);
    }
}

uint8_t mesh_choice_topic(FAR const struct mesh_known_s *known,
                          FAR const struct mesh_side_s *sides, int nsides)
{
  return g_choice_says[choice_line(known,
                                   choice_side(known, sides,
                                               nsides))].topic;
}
