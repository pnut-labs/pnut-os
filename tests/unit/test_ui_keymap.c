/****************************************************************************
 * pnut-os/tests/unit/test_ui_keymap.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* What keys mean in the system UI (keymap.c): RFC 0019's suggested map,
 * outside a text field and while typing, chords with Alt, Shift and Find,
 * and which keys repeat when held (RFC 0027).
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

#include "keymap.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A key's press: its action, and whether it repeats */

static void press(struct keymap_state_s *s, uint32_t code, bool special,
                  uint8_t action, bool repeats)
{
  struct keymap_result_s r;

  keymap_key(s, code, special, true, &r);
  assert_int_equal(r.action, action);
  assert_int_equal(r.repeats, repeats);
  keymap_key(s, code, special, false, &r);
  assert_int_equal(r.action, UI_ACT_NONE);
}

static void hold(struct keymap_state_s *s, uint32_t code, bool on)
{
  struct keymap_result_s r;

  keymap_key(s, code, true, on, &r);
  assert_int_equal(r.action, UI_ACT_NONE);
}

/* A letter that does not steer, outside a text field: a command letter
 * (RFC 0037), lowercase; anything else is nothing
 */

static void test_command_letters(void **state)
{
  struct keymap_state_s s;
  struct keymap_result_s r;

  memset(&s, 0, sizeof(s));
  keymap_key(&s, 'x', false, true, &r);
  assert_int_equal(r.action, UI_ACT_CHAR);
  assert_int_equal(r.ch, 'x');
  assert_false(r.repeats);

  keymap_key(&s, 'C', false, true, &r);
  assert_int_equal(r.action, UI_ACT_CHAR);
  assert_int_equal(r.ch, 'c');

  /* A digit is one, for the pickers (test_picker_digits); punctuation is
   * nothing
   */

  keymap_key(&s, '1', false, true, &r);
  assert_int_equal(r.action, UI_ACT_CHAR);
  assert_int_equal(r.ch, '1');
  press(&s, '.', false, UI_ACT_NONE, false);
}

static void test_steering(void **state)
{
  struct keymap_state_s s;

  memset(&s, 0, sizeof(s));
  press(&s, 'w', false, UI_ACT_UP, true);
  press(&s, 's', false, UI_ACT_DOWN, true);
  press(&s, 'a', false, UI_ACT_LEFT, true);
  press(&s, 'd', false, UI_ACT_RIGHT, true);
  press(&s, 'q', false, UI_ACT_BACK, false);
  press(&s, KEYMAP_BACKSPACE, true, UI_ACT_BACK, true);
  press(&s, 'e', false, UI_ACT_OPEN, false);
  press(&s, KEYMAP_ENTER, true, UI_ACT_ENTER, false);
  press(&s, ' ', false, UI_ACT_PAGE_NEXT, true);
  press(&s, KEYMAP_F1, true, UI_ACT_SOFT_LEFT, false);
  press(&s, KEYMAP_F2, true, UI_ACT_SOFT_MIDDLE, false);
  press(&s, KEYMAP_F3, true, UI_ACT_SOFT_RIGHT, false);

  /* Shifted letters steer as their own */

  press(&s, 'W', false, UI_ACT_UP, true);

  hold(&s, KEYMAP_SHIFT, true);
  press(&s, ' ', false, UI_ACT_PAGE_PREV, true);
  hold(&s, KEYMAP_SHIFT, false);
  press(&s, ' ', false, UI_ACT_PAGE_NEXT, true);
}

static void test_alt_enter(void **state)
{
  struct keymap_state_s s;

  memset(&s, 0, sizeof(s));
  hold(&s, KEYMAP_ALT, true);
  press(&s, KEYMAP_ENTER, true, UI_ACT_OPTIONS, false);
  hold(&s, KEYMAP_ALT, false);
  press(&s, KEYMAP_ENTER, true, UI_ACT_ENTER, false);

  /* In a text field too */

  s.typing = true;
  hold(&s, KEYMAP_ALT, true);
  press(&s, KEYMAP_ENTER, true, UI_ACT_OPTIONS, false);
  hold(&s, KEYMAP_ALT, false);
}

/* Alt+N: the notification centre (Cat-Notify), never in a text field */

static void test_alt_n(void **state)
{
  struct keymap_state_s s;
  struct keymap_result_s r;

  memset(&s, 0, sizeof(s));
  hold(&s, KEYMAP_ALT, true);
  press(&s, 'n', false, UI_ACT_NOTIFS, false);
  press(&s, 'N', false, UI_ACT_NOTIFS, false);
  hold(&s, KEYMAP_ALT, false);

  s.typing = true;
  hold(&s, KEYMAP_ALT, true);
  keymap_key(&s, 'n', false, true, &r);
  assert_int_equal(r.action, UI_ACT_CHAR);
  hold(&s, KEYMAP_ALT, false);
}

/* The chord as the Q20's driver gives it, its Alt layer applied: Alt and
 * what N has printed, a comma.  A comma without Alt, or on a keyboard whose
 * keys' symbols are not known, is none.
 */

static void test_alt_n_printed(void **state)
{
  struct keymap_state_s s;

  memset(&s, 0, sizeof(s));
  s.layout = "blackberry-q20";
  assert_int_equal(keymap_centre(s.layout), ',');
  assert_int_equal(keymap_centre("other"), 0);
  assert_int_equal(keymap_centre(NULL), 0);

  press(&s, ',', false, UI_ACT_NONE, false);
  hold(&s, KEYMAP_ALT, true);
  press(&s, ',', false, UI_ACT_NOTIFS, false);
  press(&s, '.', false, UI_ACT_NONE, false);
  s.layout = "other";
  press(&s, ',', false, UI_ACT_NONE, false);
  press(&s, 'n', false, UI_ACT_NOTIFS, false);
}

/* In a Board's line (RFC 0037) the letters, digits and "-" come as the
 * driver gives them, W, A, S, D, Q and E too; Alt+N is the notification
 * centre; Space does not repeat; Enter and the middle softkey act as they
 * are pressed, with no hold; Alt and Backspace tapped clears, held goes
 * Home; Find steers.  Once the line no longer has the keys, all is as ever.
 */

static void test_board_line(void **state)
{
  const char *typed = "wasdqeNf3-0,";
  struct keymap_state_s s;
  struct keymap_result_s r;
  int i;

  memset(&s, 0, sizeof(s));
  s.layout = "blackberry-q20";
  s.typing = true;
  s.board  = true;
  for (i = 0; typed[i] != '\0'; i++)
    {
      keymap_key(&s, typed[i], false, true, &r);
      assert_int_equal(r.action, UI_ACT_CHAR);
      assert_int_equal(r.ch, typed[i]);
      assert_false(r.repeats);
    }

  keymap_key(&s, ' ', false, true, &r);
  assert_int_equal(r.action, UI_ACT_CHAR);
  assert_int_equal(r.ch, ' ');
  assert_false(r.repeats);

  keymap_key(&s, KEYMAP_ENTER, true, true, &r);
  assert_int_equal(r.action, UI_ACT_CONFIRM);
  assert_int_equal(r.hold, UI_ACT_NONE);
  keymap_key(&s, KEYMAP_F2, true, true, &r);
  assert_int_equal(r.action, UI_ACT_SOFT_MIDDLE);
  assert_int_equal(r.hold, UI_ACT_NONE);
  press(&s, KEYMAP_BACKSPACE, true, UI_ACT_DELETE, true);

  hold(&s, KEYMAP_ALT, true);
  press(&s, ',', false, UI_ACT_NOTIFS, false);
  press(&s, 'n', false, UI_ACT_NOTIFS, false);
  press(&s, KEYMAP_ENTER, true, UI_ACT_OPTIONS, false);
  keymap_key(&s, '4', false, true, &r);
  assert_int_equal(r.action, UI_ACT_CHAR);
  assert_int_equal(r.ch, '4');
  keymap_key(&s, KEYMAP_BACKSPACE, true, true, &r);
  assert_int_equal(r.action, UI_ACT_CLEAR);
  assert_int_equal(r.hold, UI_ACT_HOME);
  assert_false(r.repeats);
  hold(&s, KEYMAP_ALT, false);

  hold(&s, KEYMAP_FIND, true);
  press(&s, 'd', false, UI_ACT_RIGHT, true);
  hold(&s, KEYMAP_FIND, false);

  s.typing = false;
  press(&s, 'd', false, UI_ACT_RIGHT, true);
  press(&s, ' ', false, UI_ACT_PAGE_NEXT, true);
}

static void test_typing(void **state)
{
  struct keymap_state_s s;
  struct keymap_result_s r;

  memset(&s, 0, sizeof(s));
  s.typing = true;

  keymap_key(&s, 'w', false, true, &r);
  assert_int_equal(r.action, UI_ACT_CHAR);
  assert_int_equal(r.ch, 'w');
  assert_false(r.repeats);
  keymap_key(&s, 0x0105, false, true, &r);      /* ą, from a layout */
  assert_int_equal(r.action, UI_ACT_CHAR);
  assert_int_equal(r.ch, 0x0105);

  keymap_key(&s, ' ', false, true, &r);
  assert_int_equal(r.action, UI_ACT_CHAR);
  assert_int_equal(r.ch, ' ');
  assert_true(r.repeats);

  press(&s, KEYMAP_BACKSPACE, true, UI_ACT_DELETE, true);
  press(&s, KEYMAP_ENTER, true, UI_ACT_CONFIRM, false);
  press(&s, KEYMAP_F3, true, UI_ACT_SOFT_RIGHT, false);

  /* Find held: leave, the primary action, steering; left and right move
   * an Editor's cursor
   */

  hold(&s, KEYMAP_FIND, true);
  press(&s, 'q', false, UI_ACT_LEAVE_FIELD, false);
  press(&s, 'e', false, UI_ACT_OPEN, false);
  press(&s, 's', false, UI_ACT_DOWN, true);
  press(&s, 'w', false, UI_ACT_UP, true);
  press(&s, 'a', false, UI_ACT_LEFT, true);
  press(&s, 'd', false, UI_ACT_RIGHT, true);
  hold(&s, KEYMAP_FIND, false);

  keymap_key(&s, 'q', false, true, &r);
  assert_int_equal(r.action, UI_ACT_CHAR);
  assert_int_equal(r.ch, 'q');

  /* A code past Unicode is no character, typed or not: as a character it
   * would read as one of the UI's actions
   */

  keymap_key(&s, UI_KEY(UI_ACT_OPEN), false, true, &r);
  assert_int_equal(r.action, UI_ACT_NONE);
  s.typing = false;
  keymap_key(&s, UI_KEY(UI_ACT_OPEN), false, true, &r);
  assert_int_equal(r.action, UI_ACT_NONE);
}

static void test_find_steers(void **state)
{
  struct keymap_state_s s;

  memset(&s, 0, sizeof(s));
  hold(&s, KEYMAP_FIND, true);
  press(&s, 'w', false, UI_ACT_UP, true);
  press(&s, 'q', false, UI_ACT_BACK, false);
  hold(&s, KEYMAP_FIND, false);
}

static void test_digits(void **state)
{
  const char *letters = "wersdfzxc0";
  const char *digits  = "1234567890";
  int i;

  for (i = 0; letters[i] != '\0'; i++)
    {
      assert_int_equal(keymap_digit("blackberry-q20", letters[i]),
                       digits[i]);
      assert_int_equal(keymap_digit("blackberry-q20",
                                    letters[i] - 'a' + 'A'),
                       letters[i] == '0' ? 0 : digits[i]);
    }

  assert_int_equal(keymap_digit("blackberry-q20", '1'), '1');
  assert_int_equal(keymap_digit("blackberry-q20", 'q'), 0);
  assert_int_equal(keymap_digit("other", 'w'), 0);
  assert_int_equal(keymap_digit("other", '7'), '7');
  assert_int_equal(keymap_digit(NULL, 'w'), 0);
}

/* A Readout's line (RFC 0037): every letter key types what is printed on
 * it, the Q20's Alt layer; '0' has its own key; digits and symbols stay
 * themselves; a letter of a keyboard whose symbols are not known is
 * nothing
 */

static void test_printed(void **state)
{
  const char *letters = "qwertyuiopasdfghjklzxcvbnm";
  const char *printed = "#123()_-+@*456/:;'\"789?!,.";
  int i;

  for (i = 0; letters[i] != '\0'; i++)
    {
      assert_int_equal(keymap_printed("blackberry-q20", letters[i]),
                       printed[i]);
      assert_int_equal(keymap_printed("blackberry-q20",
                                      letters[i] - 'a' + 'A'),
                       printed[i]);
      assert_int_equal(keymap_printed("other", letters[i]), 0);
      assert_int_equal(keymap_printed(NULL, letters[i]), 0);
    }

  assert_int_equal(keymap_printed("blackberry-q20", '0'), '0');
  assert_int_equal(keymap_printed("blackberry-q20", '7'), '7');
  assert_int_equal(keymap_printed("blackberry-q20", '$'), '$');
  assert_int_equal(keymap_printed("blackberry-q20", ' '), ' ');
  assert_int_equal(keymap_printed("blackberry-q20", 0xd7), 0xd7);
  assert_int_equal(keymap_printed(NULL, '+'), '+');

  /* The digits are those printed: the same table */

  for (i = 0; letters[i] != '\0'; i++)
    {
      assert_int_equal(keymap_digit("blackberry-q20", letters[i]),
                       printed[i] >= '0' && printed[i] <= '9' ?
                       printed[i] : 0);
    }
}

/* In a Readout's line Alt and Backspace tapped clears it, held goes Home,
 * once; Backspace alone deletes, repeating, as in any text field
 */

static void test_line_clear(void **state)
{
  struct keymap_state_s s;
  struct keymap_result_s r;
  struct keyrepeat_s k;

  memset(&s, 0, sizeof(s));
  memset(&k, 0, sizeof(k));
  s.typing = true;
  s.line   = true;

  keymap_key(&s, KEYMAP_BACKSPACE, true, true, &r);
  assert_int_equal(r.action, UI_ACT_DELETE);
  assert_int_equal(r.hold, UI_ACT_NONE);
  assert_true(r.repeats);
  keymap_key(&s, KEYMAP_BACKSPACE, true, false, &r);

  hold(&s, KEYMAP_ALT, true);
  keymap_key(&s, KEYMAP_BACKSPACE, true, true, &r);
  assert_int_equal(r.action, UI_ACT_CLEAR);
  assert_int_equal(r.hold, UI_ACT_HOME);
  assert_false(r.repeats);

  /* Tapped: Clear, owed when let go */

  keyrepeat_press(&k, 0, &r);
  assert_false(keyrepeat_fire(&k, 100));
  assert_int_equal(keyrepeat_release(&k), UI_ACT_CLEAR);

  /* Held: Home, once, nothing owed */

  keyrepeat_press(&k, 1000, &r);
  assert_true(keyrepeat_fire(&k, 1500));
  assert_int_equal(k.action, UI_ACT_HOME);
  assert_int_equal(keyrepeat_release(&k), UI_ACT_NONE);

  /* Another text field: Delete, as the owner wants it there */

  s.line = false;
  keymap_key(&s, KEYMAP_BACKSPACE, true, true, &r);
  assert_int_equal(r.action, UI_ACT_DELETE);
  assert_int_equal(r.hold, UI_ACT_NONE);

  /* A line not typed in (no field has the keys): as outside one */

  s.line   = true;
  s.typing = false;
  keymap_key(&s, KEYMAP_BACKSPACE, true, true, &r);
  assert_int_equal(r.action, UI_ACT_BACK);
  assert_int_equal(r.hold, UI_ACT_HOME);
  hold(&s, KEYMAP_ALT, false);

  /* The letter keys still give letters: the line maps them */

  s.typing = true;
  keymap_key(&s, 'w', false, true, &r);
  assert_int_equal(r.action, UI_ACT_CHAR);
  assert_int_equal(r.ch, 'w');
  keymap_key(&s, '0', false, true, &r);
  assert_int_equal(r.action, UI_ACT_CHAR);
  assert_int_equal(r.ch, '0');
}

/* In a Readout's line Enter tapped submits it, when let go; held half a
 * second, it submits it held, once (choice 2B, phone.md); with Alt, the
 * options at once.  Another text field, or none: Enter at once, no hold.
 */

static void test_line_enter(void **state)
{
  struct keymap_state_s s;
  struct keymap_result_s r;
  struct keyrepeat_s k;

  memset(&s, 0, sizeof(s));
  memset(&k, 0, sizeof(k));
  s.typing = true;
  s.line   = true;

  keymap_key(&s, KEYMAP_ENTER, true, true, &r);
  assert_int_equal(r.action, UI_ACT_CONFIRM);
  assert_int_equal(r.hold, UI_ACT_CONFIRM_HELD);
  assert_false(r.repeats);

  /* Tapped: Enter's own, owed when let go */

  keyrepeat_press(&k, 0, &r);
  assert_false(keyrepeat_fire(&k, KEYMAP_DELAY_MS - 1));
  assert_int_equal(keyrepeat_release(&k), UI_ACT_CONFIRM);

  /* Held: submitted held, once, nothing owed */

  keyrepeat_press(&k, 1000, &r);
  assert_true(keyrepeat_fire(&k, 1000 + KEYMAP_DELAY_MS));
  assert_int_equal(k.action, UI_ACT_CONFIRM_HELD);
  assert_false(keyrepeat_fire(&k, 3000));
  assert_int_equal(keyrepeat_release(&k), UI_ACT_NONE);

  /* With Alt: the options, no hold */

  hold(&s, KEYMAP_ALT, true);
  keymap_key(&s, KEYMAP_ENTER, true, true, &r);
  assert_int_equal(r.action, UI_ACT_OPTIONS);
  assert_int_equal(r.hold, UI_ACT_NONE);
  hold(&s, KEYMAP_ALT, false);

  /* Another text field: confirmed at once */

  s.line = false;
  keymap_key(&s, KEYMAP_ENTER, true, true, &r);
  assert_int_equal(r.action, UI_ACT_CONFIRM);
  assert_int_equal(r.hold, UI_ACT_NONE);

  /* A line not typed in (no field has the keys): as outside one */

  s.line   = true;
  s.typing = false;
  keymap_key(&s, KEYMAP_ENTER, true, true, &r);
  assert_int_equal(r.action, UI_ACT_ENTER);
  assert_int_equal(r.hold, UI_ACT_NONE);
}

/* The middle softkey (F2) in a Readout's line, as Enter there (choice
 * 2B: "Enter or the middle softkey held"): tapped, its own when let go;
 * held half a second, the line submitted held, once.  Elsewhere, at once,
 * no hold.
 */

static void test_line_f2(void **state)
{
  struct keymap_state_s s;
  struct keymap_result_s r;
  struct keyrepeat_s k;

  memset(&s, 0, sizeof(s));
  memset(&k, 0, sizeof(k));
  s.typing = true;
  s.line   = true;

  keymap_key(&s, KEYMAP_F2, true, true, &r);
  assert_int_equal(r.action, UI_ACT_SOFT_MIDDLE);
  assert_int_equal(r.hold, UI_ACT_CONFIRM_HELD);
  assert_false(r.repeats);

  keyrepeat_press(&k, 0, &r);
  assert_false(keyrepeat_fire(&k, KEYMAP_DELAY_MS - 1));
  assert_int_equal(keyrepeat_release(&k), UI_ACT_SOFT_MIDDLE);

  keyrepeat_press(&k, 1000, &r);
  assert_true(keyrepeat_fire(&k, 1000 + KEYMAP_DELAY_MS));
  assert_int_equal(k.action, UI_ACT_CONFIRM_HELD);
  assert_int_equal(keyrepeat_release(&k), UI_ACT_NONE);

  /* Another text field, or none: at once */

  s.line = false;
  keymap_key(&s, KEYMAP_F2, true, true, &r);
  assert_int_equal(r.action, UI_ACT_SOFT_MIDDLE);
  assert_int_equal(r.hold, UI_ACT_NONE);

  s.line   = true;
  s.typing = false;
  keymap_key(&s, KEYMAP_F2, true, true, &r);
  assert_int_equal(r.action, UI_ACT_SOFT_MIDDLE);
  assert_int_equal(r.hold, UI_ACT_NONE);
}

/* Outside a text field, the pickers' digits (Cat-Time, Cat-Date-Year):
 * a digit key types its digit; Alt and a letter key, the digit printed on
 * it (on the Q20); a letter alone still steers
 */

static void test_picker_digits(void **state)
{
  struct keymap_state_s s;
  struct keymap_result_s r;

  memset(&s, 0, sizeof(s));
  s.layout = "blackberry-q20";

  keymap_key(&s, '7', false, true, &r);
  assert_int_equal(r.action, UI_ACT_CHAR);
  assert_int_equal(r.ch, '7');

  keymap_key(&s, 'w', false, true, &r);
  assert_int_equal(r.action, UI_ACT_UP);

  hold(&s, KEYMAP_ALT, true);
  keymap_key(&s, 'w', false, true, &r);
  assert_int_equal(r.action, UI_ACT_CHAR);
  assert_int_equal(r.ch, '1');
  keymap_key(&s, 'q', false, true, &r);   /* No digit on it: Back */
  assert_int_equal(r.action, UI_ACT_BACK);
  hold(&s, KEYMAP_ALT, false);

  /* Another keyboard: Alt and a letter steer as before */

  s.layout = NULL;
  hold(&s, KEYMAP_ALT, true);
  keymap_key(&s, 'w', false, true, &r);
  assert_int_equal(r.action, UI_ACT_UP);
}

static void test_repeat(void **state)
{
  struct keymap_state_s s;
  struct keymap_result_s r;
  struct keyrepeat_s k;

  memset(&s, 0, sizeof(s));
  memset(&k, 0, sizeof(k));

  keymap_key(&s, 'w', false, true, &r);
  keyrepeat_press(&k, 0, &r);
  assert_false(keyrepeat_fire(&k, 499));
  assert_true(keyrepeat_fire(&k, 500));
  assert_int_equal(k.action, UI_ACT_UP);
  assert_false(keyrepeat_fire(&k, 549));
  assert_true(keyrepeat_fire(&k, 550));
  assert_false(keyrepeat_fire(&k, 560));
  assert_true(keyrepeat_fire(&k, 600));

  keyrepeat_release(&k);
  assert_false(keyrepeat_fire(&k, 1000));

  /* A key that does not repeat never fires */

  keymap_key(&s, 'q', false, true, &r);
  keyrepeat_press(&k, 2000, &r);
  assert_false(keyrepeat_fire(&k, 3000));
}

/* Home is Alt and Backspace held (RFC 0037), outside a text field: Back
 * on a short press, sent when the key is let go; Home once held 0.5 s,
 * once; Backspace alone is unchanged.  In a text field Alt and Backspace
 * is Delete, repeating, never Home (the owner, 2026-11-22).
 */

static void test_home_chord(void **state)
{
  struct keymap_state_s s;
  struct keymap_result_s r;
  struct keyrepeat_s k;

  memset(&s, 0, sizeof(s));
  memset(&k, 0, sizeof(k));

  keymap_key(&s, KEYMAP_BACKSPACE, true, true, &r);
  assert_int_equal(r.action, UI_ACT_BACK);
  assert_int_equal(r.hold, UI_ACT_NONE);
  assert_true(r.repeats);
  keymap_key(&s, KEYMAP_BACKSPACE, true, false, &r);

  hold(&s, KEYMAP_ALT, true);
  keymap_key(&s, KEYMAP_BACKSPACE, true, true, &r);
  assert_int_equal(r.action, UI_ACT_BACK);
  assert_int_equal(r.hold, UI_ACT_HOME);
  assert_false(r.repeats);

  keyrepeat_press(&k, 0, &r);
  assert_false(keyrepeat_fire(&k, 499));
  assert_true(keyrepeat_fire(&k, 500));
  assert_int_equal(k.action, UI_ACT_HOME);
  assert_false(keyrepeat_fire(&k, 1000));
  assert_int_equal(keyrepeat_release(&k), UI_ACT_NONE);

  /* Let go before: the short press's action, owed */

  keyrepeat_press(&k, 2000, &r);
  assert_false(keyrepeat_fire(&k, 2100));
  assert_int_equal(keyrepeat_release(&k), UI_ACT_BACK);
  assert_false(keyrepeat_fire(&k, 3000));

  /* In a text field */

  s.typing = true;
  keymap_key(&s, KEYMAP_BACKSPACE, true, true, &r);
  assert_int_equal(r.action, UI_ACT_DELETE);
  assert_int_equal(r.hold, UI_ACT_NONE);
  assert_true(r.repeats);
  hold(&s, KEYMAP_ALT, false);

  /* A repeating key owes nothing when let go */

  keymap_key(&s, KEYMAP_BACKSPACE, true, true, &r);
  keyrepeat_press(&k, 4000, &r);
  assert_int_equal(keyrepeat_release(&k), UI_ACT_NONE);
}

/* A screen that takes holds (the ringing screen): Enter and the middle
 * softkey, held a second, are its hold; let go sooner, their press, owed.
 * Alt and Enter stays the options, Enter in a text field confirms, and
 * nothing holds once the screen no longer takes holds.
 */

static void test_holding(void **state)
{
  struct keymap_state_s s;
  struct keymap_result_s r;
  struct keyrepeat_s k;

  memset(&s, 0, sizeof(s));
  memset(&k, 0, sizeof(k));

  keymap_key(&s, KEYMAP_ENTER, true, true, &r);
  assert_int_equal(r.action, UI_ACT_ENTER);
  assert_int_equal(r.hold, UI_ACT_NONE);

  s.holding = true;
  keymap_key(&s, KEYMAP_ENTER, true, true, &r);
  assert_int_equal(r.action, UI_ACT_ENTER);
  assert_int_equal(r.hold, UI_ACT_HOLD);
  assert_false(r.repeats);

  keyrepeat_press(&k, 0, &r);
  assert_false(keyrepeat_fire(&k, KEYMAP_DELAY_MS));
  assert_false(keyrepeat_fire(&k, KEYMAP_HOLD_MS - 1));
  assert_true(keyrepeat_fire(&k, KEYMAP_HOLD_MS));
  assert_int_equal(k.action, UI_ACT_HOLD);
  assert_int_equal(keyrepeat_release(&k), UI_ACT_NONE);

  /* Let go sooner: the primary action (Enter, as ui.c gives it) */

  keyrepeat_press(&k, 5000, &r);
  assert_false(keyrepeat_fire(&k, 5200));
  assert_int_equal(keyrepeat_release(&k), UI_ACT_ENTER);

  keymap_key(&s, KEYMAP_F2, true, true, &r);
  assert_int_equal(r.action, UI_ACT_SOFT_MIDDLE);
  assert_int_equal(r.hold, UI_ACT_HOLD);
  keyrepeat_press(&k, 8000, &r);
  assert_int_equal(keyrepeat_release(&k), UI_ACT_SOFT_MIDDLE);

  /* The other function keys and letters are as ever */

  keymap_key(&s, KEYMAP_F1, true, true, &r);
  assert_int_equal(r.action, UI_ACT_SOFT_LEFT);
  assert_int_equal(r.hold, UI_ACT_NONE);
  press(&s, 'w', false, UI_ACT_UP, true);

  hold(&s, KEYMAP_ALT, true);
  keymap_key(&s, KEYMAP_ENTER, true, true, &r);
  assert_int_equal(r.action, UI_ACT_OPTIONS);
  assert_int_equal(r.hold, UI_ACT_NONE);
  hold(&s, KEYMAP_ALT, false);

  s.typing = true;
  keymap_key(&s, KEYMAP_ENTER, true, true, &r);
  assert_int_equal(r.action, UI_ACT_CONFIRM);
  assert_int_equal(r.hold, UI_ACT_NONE);
  s.typing = false;

  s.holding = false;
  keymap_key(&s, KEYMAP_F2, true, true, &r);
  assert_int_equal(r.hold, UI_ACT_NONE);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_steering),
    cmocka_unit_test(test_command_letters),
    cmocka_unit_test(test_alt_enter),
    cmocka_unit_test(test_typing),
    cmocka_unit_test(test_find_steers),
    cmocka_unit_test(test_digits),
    cmocka_unit_test(test_printed),
    cmocka_unit_test(test_line_clear),
    cmocka_unit_test(test_line_enter),
    cmocka_unit_test(test_line_f2),
    cmocka_unit_test(test_picker_digits),
    cmocka_unit_test(test_repeat),
    cmocka_unit_test(test_home_chord),
    cmocka_unit_test(test_alt_n),
    cmocka_unit_test(test_alt_n_printed),
    cmocka_unit_test(test_board_line),
    cmocka_unit_test(test_holding),
  };

  return cmocka_run_group_tests_name("ui_keymap", tests, NULL, NULL);
}
