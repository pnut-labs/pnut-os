/****************************************************************************
 * pnut-os/tests/unit/test_mesh_choice.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The mesh layer's rules (RFC 0039): what Messages is told of each mesh,
 * what the topic says, and who runs; each line of the list by itself, and
 * before every line below it.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <cmocka.h>

#include "pnut/mesh.pb.h"
#include "pnut/messages.pb.h"

#include "mesh_choice.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MC       "org.example.mesh.one"
#define MT       "org.example.mesh.two"
#define GAME     "org.example.lora"

#define READY    PNUT_MESSAGES_TRANSPORT_STATE_READY
#define WAITING  PNUT_MESSAGES_TRANSPORT_STATE_WAITING
#define QUIET    PNUT_MESSAGES_TRANSPORT_STATE_QUIET

#define TOPIC(state) PNUT_MESH_INFO_STATE_##state

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* The list's lines, in its order */

enum line_e
{
  UNKNOWN = 0,
  OFF,
  OTHER,
  LOST,
  LOST_ALONE,                     /* This mesh's identity, not the file */
  NEWER,
  NO_IDENTITY,
  AIRPLANE,
  NO_REGION,
  NOT_ATTACHED,
  NO_RADIO,
  NONE_OF_THEM,
  LINES
};

struct line_s
{
  uint8_t state;
  FAR const char *reason;
  uint8_t topic;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct line_s g_lines[LINES] =
{
  { WAITING, "",             TOPIC(STARTING)    },
  { QUIET,   "off",          TOPIC(OFF)         },
  { QUIET,   "switched Two", TOPIC(ON)          },
  { QUIET,   "keys-lost",    TOPIC(KEYS_LOST)   },
  { QUIET,   "keys-lost",    TOPIC(KEYS_LOST)   },
  { QUIET,   "keys-newer",   TOPIC(KEYS_LOST)   },
  { QUIET,   "no-identity",  TOPIC(NO_IDENTITY) },
  { QUIET,   "airplane",     TOPIC(AIRPLANE)    },
  { QUIET,   "no-region",    TOPIC(NO_REGION)   },
  { WAITING, "",             TOPIC(STARTING)    },
  { WAITING, "",             TOPIC(STARTING)    },
  { READY,   "",             TOPIC(ON)          },
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The first mesh on, with nothing in its way; the second one there too */

static void all_well(FAR struct mesh_known_s *known,
                     FAR struct mesh_side_s *sides)
{
  memset(known, 0, sizeof(*known));
  known->sure   = true;
  known->choice = MC;
  known->holder = MC;
  known->region = true;
  known->keys   = MESH_KEYS_KNOWN;

  memset(sides, 0, 2 * sizeof(*sides));
  sides[0].id       = MC;
  sides[0].network  = "One";
  sides[0].attached = true;
  sides[0].identity = true;
  sides[1].id       = MT;
  sides[1].network  = "Two";
  sides[1].attached = true;
  sides[1].identity = true;
}

/* A line of the list made to be so, for the first mesh */

static void make_so(int line, FAR struct mesh_known_s *known,
                    FAR struct mesh_side_s *sides)
{
  switch (line)
    {
      case UNKNOWN:
        known->sure = false;
        break;

      case OFF:
        known->choice = "off";
        break;

      case OTHER:
        known->choice = MT;
        break;

      case LOST:
        known->keys = MESH_KEYS_LOST;
        break;

      case LOST_ALONE:
        sides[0].lost = true;
        break;

      case NEWER:
        known->keys = MESH_KEYS_NEWER;
        break;

      case NO_IDENTITY:
        sides[0].identity = false;
        break;

      case AIRPLANE:
        known->airplane = true;
        break;

      case NO_REGION:
        known->region = false;
        break;

      case NOT_ATTACHED:
        sides[0].attached = false;
        break;

      case NO_RADIO:
        known->holder = "";
        break;

      default:
        break;
    }
}

static void assert_line(int line, FAR const struct mesh_known_s *known,
                        FAR const struct mesh_side_s *sides)
{
  struct mesh_told_s told;

  mesh_choice(known, sides, 2, 0, &told);
  assert_int_equal(told.state, g_lines[line].state);
  assert_string_equal(told.reason, g_lines[line].reason);
}

static bool runs(FAR const struct mesh_known_s *known,
                 FAR const struct mesh_side_s *sides, int which)
{
  struct mesh_told_s told;

  mesh_choice(known, sides, 2, which, &told);
  return told.run;
}

/****************************************************************************
 * Name: test_choice_lines
 *
 * Description:
 *   Each line of the list by itself: the transport's state and reason, and
 *   the topic's state.  In the line of another mesh chosen, that one is on.
 *
 ****************************************************************************/

static void test_choice_lines(void **state)
{
  struct mesh_known_s known;
  struct mesh_side_s sides[2];
  int i;

  for (i = 0; i < LINES; i++)
    {
      all_well(&known, sides);
      make_so(i, &known, sides);
      if (i == OTHER)
        {
          known.holder = MT;
        }

      assert_line(i, &known, sides);
      assert_int_equal(mesh_choice_topic(&known, sides, 2),
                       g_lines[i].topic);
    }
}

/****************************************************************************
 * Name: test_choice_order
 *
 * Description:
 *   Two lines so at once: the upper one is told, for each two of the list.
 *   Off and another mesh cannot be so together; lost and newer are one line
 *   (test_choice_keys).
 *
 ****************************************************************************/

static void test_choice_order(void **state)
{
  struct mesh_known_s known;
  struct mesh_side_s sides[2];
  int i;
  int k;

  for (i = 0; i < LINES - 1; i++)
    {
      for (k = i + 1; k < LINES; k++)
        {
          if ((i == OFF && k == OTHER) ||
              (i >= LOST && i <= NEWER && k <= NEWER))
            {
              continue;
            }

          all_well(&known, sides);
          make_so(i, &known, sides);
          make_so(k, &known, sides);
          assert_line(i, &known, sides);

          /* With another mesh chosen, the topic is of that one */

          if (i != OTHER && k != OTHER)
            {
              assert_int_equal(mesh_choice_topic(&known, sides, 2),
                               g_lines[i].topic);
            }
        }
    }
}

/****************************************************************************
 * Name: test_choice_keys
 *
 * Description:
 *   A file of a newer system is not lost, whatever is missing: that system
 *   reads it again.
 *
 ****************************************************************************/

static void test_choice_keys(void **state)
{
  struct mesh_known_s known;
  struct mesh_side_s sides[2];

  all_well(&known, sides);
  make_so(NEWER, &known, sides);
  make_so(LOST_ALONE, &known, sides);
  make_so(NO_IDENTITY, &known, sides);
  assert_line(NEWER, &known, sides);
}

/****************************************************************************
 * Name: test_choice_none
 *
 * Description:
 *   A choice that is empty, or none given, is off; so is nobody having the
 *   radio, however it is said.
 *
 ****************************************************************************/

static void test_choice_none(void **state)
{
  struct mesh_known_s known;
  struct mesh_side_s sides[2];

  all_well(&known, sides);
  known.choice = "";
  assert_line(OFF, &known, sides);
  assert_int_equal(mesh_choice_topic(&known, sides, 2), TOPIC(OFF));
  assert_false(runs(&known, sides, 0));

  known.choice = NULL;
  assert_line(OFF, &known, sides);
  assert_int_equal(mesh_choice_topic(&known, sides, 2), TOPIC(OFF));
  assert_false(runs(&known, sides, 0));

  all_well(&known, sides);
  known.holder = NULL;
  assert_line(NO_RADIO, &known, sides);
  assert_int_equal(mesh_choice_topic(&known, sides, 2), TOPIC(STARTING));

  known.holder = GAME;
  assert_line(NO_RADIO, &known, sides);
  assert_int_equal(mesh_choice_topic(&known, sides, 2), TOPIC(STARTING));
}

/****************************************************************************
 * Name: test_choice_switched
 *
 * Description:
 *   The reason names who has the radio: a mesh by its network, another
 *   program by its id, cut at a whole character where it is too long.
 *
 ****************************************************************************/

static void test_choice_switched(void **state)
{
  struct mesh_known_s known;
  struct mesh_side_s sides[2];
  struct mesh_told_s told;
  char longest[] = "org.example.0123456789012345678901234567890123456789"
                   "01234567890";

  all_well(&known, sides);
  known.choice = GAME;
  known.holder = GAME;
  mesh_choice(&known, sides, 2, 0, &told);
  assert_int_equal(told.state, QUIET);
  assert_string_equal(told.reason, "switched " GAME);
  assert_int_equal(mesh_choice_topic(&known, sides, 2), TOPIC(OTHER));

  /* The other mesh hears of the first by the same rule */

  all_well(&known, sides);
  mesh_choice(&known, sides, 2, 1, &told);
  assert_int_equal(told.state, QUIET);
  assert_string_equal(told.reason, "switched One");

  /* A mesh that names no network goes by its id, as a program does */

  sides[0].network = "";
  mesh_choice(&known, sides, 2, 1, &told);
  assert_string_equal(told.reason, "switched " MC);
  sides[0].network = NULL;
  mesh_choice(&known, sides, 2, 1, &told);
  assert_string_equal(told.reason, "switched " MC);

  /* 63 bytes, as long as an id may be, where 55 have room; and with a
   * letter of two bytes over the edge
   */

  assert_int_equal(strlen(longest), 63);
  known.choice = longest;
  mesh_choice(&known, sides, 2, 0, &told);
  assert_int_equal(strlen(told.reason), MESH_REASON_MAX - 1);
  assert_memory_equal(told.reason, "switched ", 9);
  assert_memory_equal(told.reason + 9, longest, 55);

  memcpy(longest + 54, "\xc3\xb3", 2);
  mesh_choice(&known, sides, 2, 0, &told);
  assert_int_equal(strlen(told.reason), MESH_REASON_MAX - 2);
  assert_memory_equal(told.reason + 9, longest, 54);
}

/****************************************************************************
 * Name: test_choice_run
 *
 * Description:
 *   The mesh chosen runs once its identity is there, whatever else is so;
 *   no other does, nor one without its identity.
 *
 ****************************************************************************/

static void test_choice_run(void **state)
{
  static const bool runs_so[LINES] =
  {
    [UNKNOWN]      = true,        /* For want of the topic radio */
    [AIRPLANE]     = true,
    [NO_REGION]    = true,
    [NOT_ATTACHED] = true,        /* The first order it will get */
    [NO_RADIO]     = true,
    [NONE_OF_THEM] = true,
  };

  struct mesh_known_s known;
  struct mesh_side_s sides[2];
  int i;

  for (i = 0; i < LINES; i++)
    {
      all_well(&known, sides);
      make_so(i, &known, sides);
      assert_int_equal(runs(&known, sides, 0), runs_so[i]);
      assert_int_equal(runs(&known, sides, 1), i == OTHER);
    }

  /* The choice, or the keys, not known yet: nobody runs */

  all_well(&known, sides);
  known.sure   = false;
  known.choice = NULL;
  assert_false(runs(&known, sides, 0));
  assert_line(UNKNOWN, &known, sides);

  all_well(&known, sides);
  known.sure        = false;
  sides[0].identity = false;
  assert_false(runs(&known, sides, 0));
  assert_line(UNKNOWN, &known, sides);
}

/****************************************************************************
 * Name: test_choice_nobody
 *
 * Description:
 *   No provider known at all, as at the first start of all.
 *
 ****************************************************************************/

static void test_choice_nobody(void **state)
{
  struct mesh_known_s known;
  struct mesh_side_s sides[2];

  all_well(&known, sides);
  known.choice = "off";
  assert_int_equal(mesh_choice_topic(&known, NULL, 0), TOPIC(OFF));
  known.choice = MC;
  assert_int_equal(mesh_choice_topic(&known, NULL, 0), TOPIC(OTHER));
  known.sure = false;
  assert_int_equal(mesh_choice_topic(&known, NULL, 0), TOPIC(STARTING));
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_choice_lines),
    cmocka_unit_test(test_choice_order),
    cmocka_unit_test(test_choice_keys),
    cmocka_unit_test(test_choice_none),
    cmocka_unit_test(test_choice_switched),
    cmocka_unit_test(test_choice_run),
    cmocka_unit_test(test_choice_nobody),
  };

  return cmocka_run_group_tests_name("mesh_choice", tests, NULL, NULL);
}
