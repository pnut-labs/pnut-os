/****************************************************************************
 * pnut-os/tests/unit/test_node.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* LoRa nodes' ids (pnut/node.h): MeshCore's keys in one form, another
 * mesh's as they are; a key typed, or in a link, at every length; ids
 * spaced, short and by four digits; links written and read back; whose key
 * or link a text is.  Made-up keys only.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <cmocka.h>

#include <pnut/node.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define OTHER  "org.example.mesh"

/* One made-up key: as kept, in capitals, by four */

#define KEY \
  "c3d40123456789abcdef0123456789abcdef0123456789abcdef0123456789ab"
#define KEY_CAPITALS \
  "C3D40123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789AB"
#define KEY_SPACED \
  "C3D4 0123 4567 89AB CDEF 0123 4567 89AB " \
  "CDEF 0123 4567 89AB CDEF 0123 4567 89AB"

/* Another made-up key, and a channel's id */

#define KEY2 \
  "2b91fedcba9876543210fedcba9876543210fedcba9876543210fedcba987654"
#define CHANNEL  "ch:0123456789abcdef"

/* How MeshCore's links to a node begin, and the part after the name */

#define LINK     "meshcore://contact/add?"
#define LINK_KEY "public_key=" KEY

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A text typed, MeshCore's: whether it is whole, and what it holds */

static bool typed(FAR const char *text, unsigned int digits, bool link,
                  bool wrong)
{
  struct pnut_node_typed_s t;
  char id[PNUT_NODE_ID_MAX];
  int ret;

  strcpy(id, "as it was");
  ret = pnut_node_typed(PNUT_NODE_MESHCORE, text, id, sizeof(id), &t);
  assert_int_equal(t.whole, 64);
  assert_int_equal(t.digits, digits);
  assert_int_equal(t.link, link);
  assert_int_equal(t.wrong, wrong);
  assert_string_equal(id, ret == OK ? KEY : "as it was");
  assert_true(ret == OK || ret == -EINVAL);
  return ret == OK;
}

/****************************************************************************
 * Name: test_node_id
 *
 * Description:
 *   A MeshCore id is a whole key, kept in small letters; half a key, one
 *   digit more, another character and a name are none.  Another mesh's is
 *   kept as it is, whatever it looks like.  No mesh and no id are none.
 *
 ****************************************************************************/

static void test_node_id(void **state)
{
  char id[PNUT_NODE_ID_MAX];
  char bad[80];

  assert_int_equal(pnut_node_id(PNUT_NODE_MESHCORE, KEY_CAPITALS, id,
                                sizeof(id)), OK);
  assert_string_equal(id, KEY);
  assert_int_equal(pnut_node_id(PNUT_NODE_MESHCORE, id, id, sizeof(id)),
                   OK);
  assert_string_equal(id, KEY);

  assert_int_equal(pnut_node_id(PNUT_NODE_MESHCORE, "C3D4", id,
                                sizeof(id)), -EINVAL);
  assert_int_equal(pnut_node_id(PNUT_NODE_MESHCORE, KEY "0", id,
                                sizeof(id)), -EINVAL);
  assert_int_equal(pnut_node_id(PNUT_NODE_MESHCORE, "Rowan", id,
                                sizeof(id)), -EINVAL);
  strcpy(bad, KEY);
  bad[63] = 'g';
  assert_int_equal(pnut_node_id(PNUT_NODE_MESHCORE, bad, id, sizeof(id)),
                   -EINVAL);
  assert_int_equal(pnut_node_id(PNUT_NODE_MESHCORE, "", id, sizeof(id)),
                   -EINVAL);
  assert_int_equal(pnut_node_id("", KEY, id, sizeof(id)), -EINVAL);
  assert_string_equal(id, KEY);
  assert_int_equal(pnut_node_id(PNUT_NODE_MESHCORE, KEY, bad, 64), -E2BIG);

  assert_int_equal(pnut_node_id(OTHER, "Node-0A1b", id, sizeof(id)), OK);
  assert_string_equal(id, "Node-0A1b");
  assert_int_equal(pnut_node_id(OTHER, "", id, sizeof(id)), -EINVAL);

  assert_string_equal(pnut_node_mesh(PNUT_NODE_MESHCORE), "MeshCore");
  assert_null(pnut_node_mesh(OTHER));
  assert_null(pnut_node_mesh(""));
}

/****************************************************************************
 * Name: test_node_typed
 *
 * Description:
 *   A key typed: its digits counted as they come, spaces and new lines
 *   left out, whole at the 64th and no longer at the 65th; a character
 *   no key has.
 *
 ****************************************************************************/

static void test_node_typed(void **state)
{
  char text[128];
  size_t digits = 0;
  size_t i;

  for (i = 0; i <= strlen(KEY_SPACED); i++)
    {
      memcpy(text, KEY_SPACED, i);
      text[i] = '\0';
      digits += i > 0 && KEY_SPACED[i - 1] != ' ' ? 1 : 0;
      assert_int_equal(typed(text, digits, false, false), digits == 64);
    }

  assert_true(typed("\n " KEY_SPACED " \n", 64, false, false));
  assert_true(typed(KEY, 64, false, false));
  assert_false(typed(KEY "0", 65, false, false));
  assert_false(typed("c3d4-0123", 8, false, true));
  assert_false(typed("Rowan", 1, false, true));   /* Its a */
  assert_false(typed(KEY "g", 64, false, true));
}

/****************************************************************************
 * Name: test_node_link
 *
 * Description:
 *   A link typed: known as one from its first letter; its key alone taken,
 *   wherever it stands in it, whatever its letters; a name that looks like
 *   a key, or a part named almost the same, not taken; cut short, broken
 *   over lines; a channel's, which has no node's key.
 *
 ****************************************************************************/

static void test_node_link(void **state)
{
  static const char whole[] =
    "meshcore://contact/add?name=Rowan&public_key=" KEY_CAPITALS "&type=1";

  size_t start = strstr(whole, "=C3D4") + 1 - whole;
  char text[160];
  size_t digits;
  size_t i;

  for (i = 1; i < sizeof(whole); i++)
    {
      memcpy(text, whole, i);
      text[i] = '\0';
      digits = i <= start ? 0 : i - start > 64 ? 64 : i - start;
      assert_int_equal(typed(text, digits, true, false), digits == 64);
    }

  assert_true(typed("MeshCore://contact/add?public_key=" KEY, 64, true,
                    false));
  assert_true(typed("meshcore\n://contact/add?name=Trail+crew&public_\n"
                    "key=" KEY_SPACED "\n&type=1", 64, true, false));
  assert_false(typed("meshcore://contact/add?name=" KEY "&type=1", 0,
                     true, false));
  assert_false(typed("meshcore://contact/add?my_public_key=" KEY, 0, true,
                     false));
  assert_false(typed("meshcore://contact/add?public_key=" KEY "0&type=1",
                     65, true, false));
  assert_false(typed("meshcore://contact/add?public_key=xyz&type=1", 0,
                     true, true));
  assert_false(typed("meshcore://channel/add?name=Trail+crew&secret="
                     "0011223344556677", 0, true, false));
  assert_false(typed("https://example.org/", 3, false, true));
}

/****************************************************************************
 * Name: test_node_typed_other
 *
 * Description:
 *   Another mesh's id typed: as it is, the spaces around it left out; none
 *   for nothing typed; one too long.
 *
 ****************************************************************************/

static void test_node_typed_other(void **state)
{
  struct pnut_node_typed_s t;
  char id[PNUT_NODE_ID_MAX];

  assert_int_equal(pnut_node_typed(OTHER, " Node 0A1b\n", id, sizeof(id),
                                   &t), OK);
  assert_string_equal(id, "Node 0A1b");
  assert_int_equal(t.whole, 0);
  assert_int_equal(pnut_node_typed(OTHER, " \n", id, sizeof(id), NULL),
                   -EINVAL);
  assert_int_equal(pnut_node_typed(OTHER, KEY "0", id, sizeof(id), NULL),
                   -E2BIG);
  assert_string_equal(id, "Node 0A1b");
}

/****************************************************************************
 * Name: test_node_shown
 *
 * Description:
 *   An id for the owner: spaced, read back as the same one; short; one
 *   half a key as older contacts may hold; another mesh's, short past 16
 *   bytes, never cut inside a character; a small buffer.
 *
 ****************************************************************************/

static void test_node_shown(void **state)
{
  char text[PNUT_NODE_SPACED_MAX];
  char out[PNUT_NODE_SHORT_MAX];

  assert_int_equal(pnut_node_spaced(PNUT_NODE_MESHCORE, KEY, text,
                                    sizeof(text)), 79);
  assert_string_equal(text, KEY_SPACED);
  assert_true(typed(text, 64, false, false));

  assert_int_equal(pnut_node_short(PNUT_NODE_MESHCORE, KEY, out,
                                   sizeof(out)),
                   strlen("C3D4 0123 \xe2\x80\xa6 89AB"));
  assert_string_equal(out, "C3D4 0123 \xe2\x80\xa6 89AB");
  pnut_node_short(PNUT_NODE_MESHCORE, "2b91", out, sizeof(out));
  assert_string_equal(out, "2B91");

  pnut_node_short(OTHER, "node-0a1b", out, sizeof(out));
  assert_string_equal(out, "node-0a1b");
  pnut_node_short(OTHER, "0123456789abcdef", out, sizeof(out));
  assert_string_equal(out, "0123456789abcdef");
  pnut_node_short(OTHER, "0123456789abcdefg", out, sizeof(out));
  assert_string_equal(out, "01234567 \xe2\x80\xa6 defg");
  pnut_node_short(OTHER, "0123456\xc5\xbc" "9abcdef\xc5\xbc" "123", out,
                  sizeof(out));
  assert_string_equal(out, "0123456 \xe2\x80\xa6 123");

  assert_int_equal(pnut_node_spaced(OTHER, "node", text, 5), 4);
  assert_string_equal(text, "node");
  assert_int_equal(pnut_node_spaced(PNUT_NODE_MESHCORE, KEY, text, 6), 4);
  assert_string_equal(text, "C3D4");
  assert_int_equal(pnut_node_spaced(OTHER, "node", text, 0), 0);
}

/* A link to the made-up node with that name and kind: the one expected, and
 * its key read back from it
 */

static void link_is(FAR const char *name, unsigned int kind,
                    FAR const char *expected)
{
  char out[PNUT_NODE_LINK_MAX];

  assert_int_equal(pnut_node_link(PNUT_NODE_MESHCORE, KEY, name, kind, out,
                                  sizeof(out)), OK);
  assert_string_equal(out, expected);
  assert_true(typed(out, 64, true, false));
}

/* Whose a text is: how many meshes', and MeshCore's or nobody's */

static int which(FAR const char *text)
{
  FAR const char *mesh = "as it was";
  int ret = pnut_node_which(text, &mesh);

  if (ret == 1)
    {
      assert_string_equal(mesh, PNUT_NODE_MESHCORE);
    }
  else
    {
      assert_null(mesh);
    }

  return ret;
}

/****************************************************************************
 * Name: test_node_brief
 *
 * Description:
 *   An id's first four digits in capitals, half a key's too; none of an id
 *   that does not begin with four, of another mesh's, nor where there is no
 *   room for them all.
 *
 ****************************************************************************/

static void test_node_brief(void **state)
{
  char out[PNUT_NODE_BRIEF_MAX];

  assert_int_equal(pnut_node_brief(PNUT_NODE_MESHCORE, KEY2, out,
                                   sizeof(out)), 4);
  assert_string_equal(out, "2B91");
  assert_int_equal(pnut_node_brief(PNUT_NODE_MESHCORE, "C3D4", out,
                                   sizeof(out)), 4);
  assert_string_equal(out, "C3D4");

  assert_int_equal(pnut_node_brief(PNUT_NODE_MESHCORE, CHANNEL, out,
                                   sizeof(out)), 0);
  assert_string_equal(out, "");
  strcpy(out, "was");
  assert_int_equal(pnut_node_brief(PNUT_NODE_MESHCORE, "2b9", out,
                                   sizeof(out)), 0);
  assert_string_equal(out, "");
  assert_int_equal(pnut_node_brief(PNUT_NODE_MESHCORE, "", out,
                                   sizeof(out)), 0);
  strcpy(out, "was");
  assert_int_equal(pnut_node_brief(OTHER, KEY2, out, sizeof(out)), 0);
  assert_string_equal(out, "");

  strcpy(out, "was");
  assert_int_equal(pnut_node_brief(PNUT_NODE_MESHCORE, KEY2, out, 4), 0);
  assert_string_equal(out, "");
  assert_int_equal(pnut_node_brief(PNUT_NODE_MESHCORE, KEY2, out, 0), 0);
}

/****************************************************************************
 * Name: test_node_has_key
 *
 * Description:
 *   MeshCore's whole id is a key, in any letters; half of one, a digit
 *   more, a channel's id and another mesh's are none.
 *
 ****************************************************************************/

static void test_node_has_key(void **state)
{
  assert_true(pnut_node_has_key(PNUT_NODE_MESHCORE, KEY));
  assert_true(pnut_node_has_key(PNUT_NODE_MESHCORE, KEY_CAPITALS));
  assert_false(pnut_node_has_key(PNUT_NODE_MESHCORE, "c3d4"));
  assert_false(pnut_node_has_key(PNUT_NODE_MESHCORE, KEY "0"));
  assert_false(pnut_node_has_key(PNUT_NODE_MESHCORE, CHANNEL));
  assert_false(pnut_node_has_key(PNUT_NODE_MESHCORE, ""));
  assert_false(pnut_node_has_key(OTHER, KEY));
  assert_false(pnut_node_has_key("", KEY));
}

/****************************************************************************
 * Name: test_node_link_written
 *
 * Description:
 *   A link to a node, read back: its name, whatever is in it, taken for no
 *   other part of the link; no name, no kind; every kind, and one too high;
 *   the id in one form.  A mesh without links has none.  The longest name
 *   fits PNUT_NODE_LINK_MAX to the byte, and nothing is written where it
 *   does not fit.
 *
 ****************************************************************************/

static void test_node_link_written(void **state)
{
  char out[PNUT_NODE_LINK_MAX];
  char name[42];
  unsigned int kind;
  size_t len;

  link_is("Rowan", 1, LINK "name=Rowan&" LINK_KEY "&type=1");
  link_is("Ridge hut", 2,
          LINK "name=Ridge%20hut&" LINK_KEY "&type=2");
  link_is("a-b.c_d~e9Z", 1, LINK "name=a-b.c_d~e9Z&" LINK_KEY "&type=1");
  link_is("50%+1 & more?#", 1,
          LINK "name=50%25%2B1%20%26%20more%3F%23&" LINK_KEY "&type=1");
  link_is("!\"$'()*,/:;<>@[\\]^`{|}\x7f", 1,
          LINK "name=%21%22%24%27%28%29%2A%2C%2F%3A%3B%3C%3E%40%5B%5C%5D"
          "%5E%60%7B%7C%7D%7F&" LINK_KEY "&type=1");
  link_is("\xc5\x81ucja", 1, LINK "name=%C5%81ucja&" LINK_KEY "&type=1");
  link_is("\xff\t\n", 1, LINK "name=%FF%09%0A&" LINK_KEY "&type=1");
  link_is("&public_key=" KEY2, 1,
          LINK "name=%26public_key%3D" KEY2 "&" LINK_KEY "&type=1");

  link_is("", 1, LINK LINK_KEY "&type=1");
  link_is("Rowan", 0, LINK "name=Rowan&" LINK_KEY);
  link_is("", 0, LINK LINK_KEY);

  strcpy(out, "as it was");
  for (kind = 5; kind < 300; kind++)
    {
      assert_int_equal(pnut_node_link(PNUT_NODE_MESHCORE, KEY, "Rowan", kind,
                                      out, sizeof(out)), -EINVAL);
    }

  assert_int_equal(pnut_node_link(OTHER, KEY, "Rowan", 1, out,
                                  sizeof(out)), -ENOTSUP);
  assert_int_equal(pnut_node_link("", KEY, "Rowan", 1, out, sizeof(out)),
                   -ENOTSUP);
  assert_int_equal(pnut_node_link(PNUT_NODE_MESHCORE, CHANNEL, "Rowan", 1,
                                  out, sizeof(out)), -EINVAL);
  assert_int_equal(pnut_node_link(PNUT_NODE_MESHCORE, "c3d4", "Rowan", 1,
                                  out, sizeof(out)), -EINVAL);
  assert_string_equal(out, "as it was");

  assert_int_equal(pnut_node_link(PNUT_NODE_MESHCORE, KEY_CAPITALS, "", 4,
                                  out, sizeof(out)), OK);
  assert_string_equal(out, LINK LINK_KEY "&type=4");

  /* Forty bytes of letters past ASCII, and one more */

  memset(name, 0xc5, 40);
  name[40] = '\0';
  assert_int_equal(pnut_node_link(PNUT_NODE_MESHCORE, KEY, name, 1, out,
                                  sizeof(out)), OK);
  len = strlen(out);
  assert_int_equal(len, sizeof(out) - 1);
  strcpy(out, "as it was");
  assert_int_equal(pnut_node_link(PNUT_NODE_MESHCORE, KEY, name, 1, out,
                                  len), -E2BIG);
  assert_int_equal(pnut_node_link(PNUT_NODE_MESHCORE, KEY, name, 1, out,
                                  0), -E2BIG);
  strcpy(name + 40, "a");
  assert_int_equal(pnut_node_link(PNUT_NODE_MESHCORE, KEY, name, 1, out,
                                  sizeof(out)), -E2BIG);
  assert_string_equal(out, "as it was");
}

/****************************************************************************
 * Name: test_node_which
 *
 * Description:
 *   Whose key or link a text is: MeshCore's, as it is typed or pasted;
 *   nobody's for one that is not whole, a channel's link, another app's,
 *   and any other text, which a mesh whose ids are opaque could have.
 *
 ****************************************************************************/

static void test_node_which(void **state)
{
  char out[PNUT_NODE_LINK_MAX];

  assert_int_equal(which(KEY), 1);
  assert_int_equal(which(" " KEY_SPACED "\n"), 1);
  assert_int_equal(pnut_node_link(PNUT_NODE_MESHCORE, KEY, "Ridge hut", 2,
                                  out, sizeof(out)), OK);
  assert_int_equal(which(out), 1);

  out[strlen(LINK "name=Ridge%20hut&" LINK_KEY) - 1] = '\0';
  assert_int_equal(which(out), 0);
  assert_int_equal(which("c3d40123"), 0);
  assert_int_equal(which(KEY "0"), 0);
  assert_int_equal(which("meshcore://channel/add?name=Trail+crew&secret="
                         "00112233445566778899aabbccddeeff"), 0);
  assert_int_equal(which("othermesh://contact/add?" LINK_KEY), 0);
  assert_int_equal(which("Rowan"), 0);
  assert_int_equal(which(" \n"), 0);
  assert_int_equal(which(""), 0);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_node_id),
    cmocka_unit_test(test_node_typed),
    cmocka_unit_test(test_node_link),
    cmocka_unit_test(test_node_typed_other),
    cmocka_unit_test(test_node_shown),
    cmocka_unit_test(test_node_brief),
    cmocka_unit_test(test_node_has_key),
    cmocka_unit_test(test_node_link_written),
    cmocka_unit_test(test_node_which),
  };

  return cmocka_run_group_tests_name("node", tests, NULL, NULL);
}
