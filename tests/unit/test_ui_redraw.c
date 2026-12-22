/****************************************************************************
 * pnut-os/tests/unit/test_ui_redraw.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* When the system UI draws on its e-paper screen (redraw.c): key presses
 * gathered for half a second into one redraw, other changes at once, and a
 * full refresh after five partial ones, at a change of screen, or with the
 * answer to the owner's action on a screen changed in place, never while
 * typing.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include <cmocka.h>

#include "redraw.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void test_redraw_gathers_input(void **state)
{
  struct redraw_s r;

  redraw_init(&r);
  assert_true(redraw_next(&r) == UINT64_MAX);

  redraw_input(&r, 1000);
  assert_int_equal(redraw_next(&r), 1500);

  /* Later presses do not push the redraw back */

  redraw_input(&r, 1200);
  assert_int_equal(redraw_next(&r), 1500);

  /* Nor does a change they caused: it joins */

  redraw_changed(&r, 1300);
  assert_int_equal(redraw_next(&r), 1500);

  assert_int_equal(redraw_take(&r, 1499), REDRAW_NONE);
  assert_int_equal(redraw_take(&r, 1500), REDRAW_PARTIAL);
  redraw_done(&r, false);
  assert_true(redraw_next(&r) == UINT64_MAX);
  assert_int_equal(redraw_take(&r, 1600), REDRAW_NONE);
}

static void test_redraw_change_at_once(void **state)
{
  struct redraw_s r;

  redraw_init(&r);

  /* A change no key caused (a topic, the clock) is drawn at once */

  redraw_changed(&r, 2000);
  assert_int_equal(redraw_next(&r), 2000);
  redraw_changed(&r, 2001);
  assert_int_equal(redraw_next(&r), 2000);

  /* A key pressed before it is drawn opens the window: both wait */

  redraw_input(&r, 2002);
  assert_int_equal(redraw_next(&r), 2502);
  assert_int_equal(redraw_take(&r, 2502), REDRAW_PARTIAL);
}

static void test_redraw_full(void **state)
{
  struct redraw_s r;
  int i;

  redraw_init(&r);
  for (i = 0; i < 5; i++)
    {
      redraw_screen(&r);
      redraw_changed(&r, 100 * i);
      assert_int_equal(redraw_take(&r, 100 * i), REDRAW_PARTIAL);
      redraw_done(&r, false);
    }

  /* Due now, but only at a change of screen */

  redraw_changed(&r, 1000);
  assert_int_equal(redraw_take(&r, 1000), REDRAW_PARTIAL);
  redraw_done(&r, false);

  /* Never while typing */

  redraw_screen(&r);
  redraw_typing(&r, true);
  redraw_changed(&r, 1100);
  assert_int_equal(redraw_take(&r, 1100), REDRAW_PARTIAL);
  redraw_done(&r, false);

  redraw_typing(&r, false);
  redraw_screen(&r);
  redraw_changed(&r, 1200);
  assert_int_equal(redraw_take(&r, 1200), REDRAW_FULL);
  redraw_done(&r, true);

  /* The count starts again */

  redraw_screen(&r);
  redraw_changed(&r, 1300);
  assert_int_equal(redraw_take(&r, 1300), REDRAW_PARTIAL);
}

/* The app's screen drawn again, whole: of its own, changed in place, no
 * full refresh; in a key's window, another screen
 */

static void test_redraw_again(void **state)
{
  struct redraw_s r;
  uint64_t t;
  int i;

  redraw_init(&r);
  for (i = 0; i < REDRAW_FULL_AFTER; i++)
    {
      redraw_changed(&r, i);
      assert_int_equal(redraw_take(&r, i), REDRAW_PARTIAL);
      redraw_done(&r, false);
    }

  t = 1000;
  redraw_app(&r, t, REDRAW_APP_NOW, 1000, 2000);
  redraw_again(&r);
  assert_int_equal(redraw_take(&r, t), REDRAW_PARTIAL);
  redraw_done(&r, false);

  t = 2000;
  redraw_input(&r, t);
  redraw_app(&r, t + 30, REDRAW_APP_NOW, 1000, 2000);
  redraw_again(&r);
  assert_int_equal(redraw_take(&r, t + REDRAW_GATHER_MS), REDRAW_FULL);
  redraw_done(&r, true);
}

static void test_redraw_nothing_drawn(void **state)
{
  struct redraw_s r;
  int i;

  /* A redraw that drew nothing (no update went out) is not counted */

  redraw_init(&r);
  for (i = 0; i < 10; i++)
    {
      redraw_changed(&r, i);
      assert_int_equal(redraw_take(&r, i), REDRAW_PARTIAL);
    }

  redraw_screen(&r);
  redraw_changed(&r, 20);
  assert_int_equal(redraw_take(&r, 20), REDRAW_PARTIAL);
}

/* An app's change nobody's key caused (RFC 0037, E-paper): gathered for
 * 1 s, the app's screen drawn at most every 2 s
 */

static void test_redraw_app_gathers(void **state)
{
  struct redraw_s r;

  redraw_init(&r);
  redraw_app(&r, 1000, REDRAW_APP_GATHER, 1000, 2000);
  assert_int_equal(redraw_next(&r), 2000);
  redraw_app(&r, 1500, REDRAW_APP_GATHER, 1000, 2000);
  assert_int_equal(redraw_next(&r), 2000);
  assert_int_equal(redraw_take(&r, 1999), REDRAW_NONE);
  assert_int_equal(redraw_take(&r, 2000), REDRAW_PARTIAL);
  redraw_done(&r, false);

  /* The next no sooner than 2 s after that one */

  redraw_app(&r, 2100, REDRAW_APP_GATHER, 1000, 2000);
  assert_int_equal(redraw_next(&r), 4000);
  assert_int_equal(redraw_take(&r, 4000), REDRAW_PARTIAL);
  redraw_done(&r, false);

  /* Long after: 1 s again */

  redraw_app(&r, 9000, REDRAW_APP_GATHER, 1000, 2000);
  assert_int_equal(redraw_next(&r), 10000);
}

/* One that comes in a key's window joins its redraw */

static void test_redraw_app_joins_key(void **state)
{
  struct redraw_s r;

  redraw_init(&r);
  redraw_input(&r, 0);
  redraw_app(&r, 100, REDRAW_APP_GATHER, 1000, 2000);
  assert_int_equal(redraw_next(&r), 500);
  redraw_app(&r, 200, REDRAW_APP_NOW, 1000, 2000);
  assert_int_equal(redraw_next(&r), 500);

  /* A key while one is gathered: both in the key's redraw */

  assert_int_equal(redraw_take(&r, 500), REDRAW_PARTIAL);
  redraw_done(&r, false);
  redraw_app(&r, 3000, REDRAW_APP_GATHER, 1000, 2000);
  redraw_input(&r, 3100);
  assert_int_equal(redraw_next(&r), 3600);
}

/* Now: at once, a gathered one with it; quiet: with the next redraw */

static void test_redraw_app_now_quiet(void **state)
{
  struct redraw_s r;

  redraw_init(&r);
  redraw_app(&r, 1000, REDRAW_APP_GATHER, 1000, 2000);
  redraw_app(&r, 1200, REDRAW_APP_NOW, 1000, 2000);
  assert_int_equal(redraw_next(&r), 1200);
  assert_int_equal(redraw_take(&r, 1200), REDRAW_PARTIAL);
  redraw_done(&r, false);
  assert_true(redraw_next(&r) == UINT64_MAX);

  redraw_app(&r, 5000, REDRAW_APP_QUIET, 1000, 2000);
  assert_true(redraw_next(&r) == UINT64_MAX);
  assert_true(r.quiet);
  redraw_changed(&r, 6000);
  assert_int_equal(redraw_take(&r, 6000), REDRAW_PARTIAL);
  assert_false(r.quiet);
}

/* Switching apps and going Home: a full refresh on the draw that shows
 * the app's screen or Home, not on one before it; none once the switch is
 * taken back.  The switch's is taken even when a text field has the keys
 * on that screen (the owner, L21), once: the draws while typing after it
 * are partial, a change of screen among them too, and the count of
 * partial ones does not bring a full one while typing.
 */

static void test_redraw_switch(void **state)
{
  struct redraw_s r;

  redraw_init(&r);
  redraw_switch(&r);
  redraw_changed(&r, 50);
  assert_int_equal(redraw_take(&r, 50), REDRAW_PARTIAL);
  redraw_done(&r, false);
  redraw_screen(&r);
  redraw_changed(&r, 100);
  assert_int_equal(redraw_take(&r, 100), REDRAW_FULL);
  redraw_done(&r, true);
  redraw_screen(&r);
  redraw_changed(&r, 200);
  assert_int_equal(redraw_take(&r, 200), REDRAW_PARTIAL);
  redraw_done(&r, false);

  /* The app went before its screen was drawn */

  redraw_switch(&r);
  redraw_unswitch(&r);
  redraw_screen(&r);
  redraw_changed(&r, 250);
  assert_int_equal(redraw_take(&r, 250), REDRAW_PARTIAL);
  redraw_done(&r, false);

  redraw_typing(&r, true);
  redraw_switch(&r);
  redraw_screen(&r);
  redraw_changed(&r, 300);
  assert_int_equal(redraw_take(&r, 300), REDRAW_FULL);
  redraw_done(&r, true);

  /* The next keys typed, though one changes the screen: partial */

  redraw_input(&r, 400);
  redraw_screen(&r);
  assert_int_equal(redraw_take(&r, 400 + REDRAW_GATHER_MS), REDRAW_PARTIAL);
  redraw_done(&r, false);
}

/* An Urgent banner (RFC 0020): the next draw a full refresh, though the
 * screen stays the same; a switch taken back leaves it; never while
 * typing (no banner shows then), the next draw after typing full
 */

static void test_redraw_flash(void **state)
{
  struct redraw_s r;

  redraw_init(&r);
  redraw_flash(&r);
  redraw_unswitch(&r);
  redraw_changed(&r, 50);
  assert_int_equal(redraw_take(&r, 50), REDRAW_FULL);
  redraw_done(&r, true);
  redraw_changed(&r, 100);
  assert_int_equal(redraw_take(&r, 100), REDRAW_PARTIAL);
  redraw_done(&r, false);

  redraw_typing(&r, true);
  redraw_flash(&r);
  redraw_input(&r, 200);
  assert_int_equal(redraw_take(&r, 200 + REDRAW_GATHER_MS),
                   REDRAW_PARTIAL);
  redraw_done(&r, false);
  redraw_typing(&r, false);
  redraw_changed(&r, 1000);
  assert_int_equal(redraw_take(&r, 1000), REDRAW_FULL);
  redraw_done(&r, true);
}

static void test_redraw_typing_count(void **state)
{
  struct redraw_s r;
  int i;

  redraw_init(&r);
  redraw_typing(&r, true);
  redraw_switch(&r);
  redraw_screen(&r);
  redraw_changed(&r, 0);
  assert_int_equal(redraw_take(&r, 0), REDRAW_FULL);
  redraw_done(&r, true);

  /* Typing: the partial ones counted, a full one waits for the end */

  for (i = 0; i <= REDRAW_FULL_AFTER; i++)
    {
      redraw_input(&r, 1000 * (i + 1));
      redraw_screen(&r);
      assert_int_equal(redraw_take(&r, 1000 * (i + 1) + REDRAW_GATHER_MS),
                       REDRAW_PARTIAL);
      redraw_done(&r, false);
    }

  redraw_typing(&r, false);
  redraw_screen(&r);
  redraw_changed(&r, 20000);
  assert_int_equal(redraw_take(&r, 20000), REDRAW_FULL);
}

/* Five partial refreshes, from now on every 1 s: a full one is due */

static uint64_t redraw_make_due(FAR struct redraw_s *r)
{
  uint64_t now = 0;
  int i;

  redraw_init(r);
  for (i = 0; i < REDRAW_FULL_AFTER; i++, now += 1000)
    {
      redraw_changed(r, now);
      assert_int_equal(redraw_take(r, now), REDRAW_PARTIAL);
      redraw_done(r, false);
    }

  return now;
}

/* A request of the app's, begun and handled at now */

static void answer(FAR struct redraw_s *r, uint64_t now)
{
  if (redraw_request(r, now))
    {
      redraw_answer(r);
    }
}

/* The screen changed in place (RFC 0019, Clearing ghosts on e-paper): a
 * full refresh due comes with the redraw that holds the app's answer to
 * the owner's action, once; with none when none is due
 */

static void test_redraw_answer(void **state)
{
  struct redraw_s r;
  uint64_t t = redraw_make_due(&r);

  redraw_input(&r, t);
  redraw_action(&r, t);
  redraw_app(&r, t + 30, REDRAW_APP_NOW, 1000, 2000);
  answer(&r, t + 30);
  assert_int_equal(redraw_take(&r, t + REDRAW_GATHER_MS), REDRAW_FULL);
  redraw_done(&r, true);

  /* The next action: not due */

  t += 1000;
  redraw_input(&r, t);
  redraw_action(&r, t);
  answer(&r, t + 30);
  assert_int_equal(redraw_take(&r, t + REDRAW_GATHER_MS), REDRAW_PARTIAL);
}

/* Due, and never taken: a key that is no action (a cursor's step), what
 * the app draws of its own, now or gathered, before the action or after
 * its answer, joined to a step's redraw too
 */

static void test_redraw_no_action(void **state)
{
  struct redraw_s r;
  uint64_t t = redraw_make_due(&r);

  /* A step, answered in its window */

  redraw_input(&r, t);
  redraw_app(&r, t + 30, REDRAW_APP_GATHER, 1000, 2000);
  answer(&r, t + 30);
  assert_int_equal(redraw_take(&r, t + REDRAW_GATHER_MS), REDRAW_PARTIAL);
  redraw_done(&r, false);

  /* The app's own, no key pressed */

  t += 5000;
  redraw_app(&r, t, REDRAW_APP_NOW, 1000, 2000);
  answer(&r, t);
  assert_int_equal(redraw_take(&r, t), REDRAW_PARTIAL);
  redraw_done(&r, false);

  /* An action answered takes it; the reply that comes 100 ms after that
   * redraw does not take another, however long none was
   */

  t += 5000;
  redraw_input(&r, t);
  redraw_action(&r, t + 400);
  answer(&r, t + 410);
  r.partials = 0;                 /* Not due: a partial one */
  assert_int_equal(redraw_take(&r, t + REDRAW_GATHER_MS), REDRAW_PARTIAL);
  redraw_done(&r, false);
  r.partials = REDRAW_FULL_AFTER;
  redraw_app(&r, t + 520, REDRAW_APP_NOW, 1000, 2000);
  answer(&r, t + 520);
  assert_int_equal(redraw_take(&r, t + 520), REDRAW_PARTIAL);
}

/* An app that answers late, or never: the full refresh stays due, and what
 * the app draws later takes none.  In time is within the key's window, or
 * 200 ms after the action, whichever is later.
 */

static void test_redraw_answer_late(void **state)
{
  struct redraw_s r;
  uint64_t t = redraw_make_due(&r);

  /* Never answered: the redraw shows what the system UI drew (the
   * options closed)
   */

  redraw_input(&r, t);
  redraw_action(&r, t);
  assert_int_equal(redraw_take(&r, t + REDRAW_GATHER_MS), REDRAW_PARTIAL);
  redraw_done(&r, false);

  /* Late: its redraw partial, and a step's that it joins */

  redraw_app(&r, t + 700, REDRAW_APP_GATHER, 1000, 2000);
  answer(&r, t + 700);
  redraw_input(&r, t + 900);
  assert_int_equal(redraw_take(&r, t + 900 + REDRAW_GATHER_MS),
                   REDRAW_PARTIAL);
  redraw_done(&r, false);

  /* Slow, but in the key's window: in time */

  t += 5000;
  redraw_input(&r, t);
  redraw_action(&r, t);
  redraw_app(&r, t + 400, REDRAW_APP_GATHER, 1000, 2000);
  answer(&r, t + 400);
  assert_int_equal(redraw_take(&r, t + REDRAW_GATHER_MS), REDRAW_FULL);
  redraw_done(&r, true);
  r.partials = REDRAW_FULL_AFTER;

  /* The window's last key an action: answered 150 ms after it, the
   * window closed, it is in time
   */

  t += 5000;
  redraw_input(&r, t);
  redraw_action(&r, t + 450);
  assert_int_equal(redraw_take(&r, t + REDRAW_GATHER_MS), REDRAW_PARTIAL);
  redraw_done(&r, false);
  redraw_app(&r, t + 600, REDRAW_APP_NOW, 1000, 2000);
  answer(&r, t + 600);
  assert_int_equal(redraw_take(&r, t + 600), REDRAW_FULL);
  redraw_done(&r, true);
}

/* An answer that changes nothing, with no redraw due, is not kept for a
 * later one nobody's action caused
 */

static void test_redraw_answer_nothing(void **state)
{
  struct redraw_s r;
  uint64_t t = redraw_make_due(&r);

  redraw_input(&r, t);
  redraw_action(&r, t + 450);
  assert_int_equal(redraw_take(&r, t + REDRAW_GATHER_MS), REDRAW_PARTIAL);
  answer(&r, t + 600);     /* No redraw_app(): nothing changed */
  redraw_app(&r, t + 5000, REDRAW_APP_NOW, 1000, 2000);
  answer(&r, t + 5000);
  assert_int_equal(redraw_take(&r, t + 5000), REDRAW_PARTIAL);
}

/* A request that tells the app the next action as it is handled (a Grid's
 * waiting move): late for the first, it is not in time by the second's.
 * The second's answer then is, by its own.
 */

static void test_redraw_answer_waiting(void **state)
{
  struct redraw_s r;
  uint64_t t = redraw_make_due(&r);

  redraw_action(&r, t);
  t += 1600;
  assert_false(redraw_request(&r, t));
  redraw_app(&r, t, REDRAW_APP_NOW, 1000, 2000);
  redraw_action(&r, t);
  assert_int_equal(redraw_take(&r, t), REDRAW_PARTIAL);
  redraw_done(&r, false);

  redraw_app(&r, t + 60, REDRAW_APP_NOW, 1000, 2000);
  answer(&r, t + 60);
  assert_int_equal(redraw_take(&r, t + 60), REDRAW_FULL);
}

/* An action after the answer to the last, both in one window: its own
 * answer, just after that redraw, is one too.  What comes after it is not.
 */

static void test_redraw_answer_again(void **state)
{
  struct redraw_s r;
  uint64_t t = redraw_make_due(&r);

  r.partials--;                   /* Due with the window's redraw */
  redraw_input(&r, t);
  redraw_action(&r, t);
  answer(&r, t + 30);
  redraw_action(&r, t + 450);
  assert_int_equal(redraw_take(&r, t + REDRAW_GATHER_MS), REDRAW_PARTIAL);
  redraw_done(&r, false);

  redraw_app(&r, t + 560, REDRAW_APP_NOW, 1000, 2000);
  answer(&r, t + 560);
  assert_int_equal(redraw_take(&r, t + 560), REDRAW_FULL);
  redraw_done(&r, true);

  r.partials = REDRAW_FULL_AFTER;
  redraw_app(&r, t + 600, REDRAW_APP_NOW, 1000, 2000);
  answer(&r, t + 600);
  assert_int_equal(redraw_take(&r, t + 600), REDRAW_PARTIAL);
}

/* The app's own change between the key and the answer: one redraw, which
 * holds the answer
 */

static void test_redraw_answer_between(void **state)
{
  struct redraw_s r;
  uint64_t t = redraw_make_due(&r);

  redraw_app(&r, t, REDRAW_APP_GATHER, 1000, 2000);
  answer(&r, t);
  redraw_input(&r, t + 100);
  redraw_action(&r, t + 100);
  redraw_app(&r, t + 110, REDRAW_APP_GATHER, 1000, 2000);
  answer(&r, t + 110);
  redraw_app(&r, t + 200, REDRAW_APP_NOW, 1000, 2000);
  answer(&r, t + 200);
  assert_int_equal(redraw_next(&r), t + 100 + REDRAW_GATHER_MS);
  assert_int_equal(redraw_take(&r, t + 100 + REDRAW_GATHER_MS),
                   REDRAW_FULL);
  redraw_done(&r, true);
  assert_true(redraw_next(&r) == UINT64_MAX);
}

/* While a field holds text: never, the full refresh due until an action
 * with none.  A field given the keys holds text until told otherwise; one
 * that holds none (an empty composer) is not typed into.
 */

static void test_redraw_answer_typing(void **state)
{
  struct redraw_s r;
  uint64_t t = redraw_make_due(&r);

  redraw_typing(&r, true);
  redraw_input(&r, t);
  redraw_action(&r, t);
  answer(&r, t + 30);
  assert_int_equal(redraw_take(&r, t + REDRAW_GATHER_MS), REDRAW_PARTIAL);
  redraw_done(&r, false);

  /* Submitted, then typed into again before the redraw */

  t += 1000;
  redraw_input(&r, t);
  redraw_filled(&r, false);
  redraw_action(&r, t);
  answer(&r, t + 30);
  redraw_filled(&r, true);
  assert_int_equal(redraw_take(&r, t + REDRAW_GATHER_MS), REDRAW_PARTIAL);
  redraw_done(&r, false);

  t += 1000;
  redraw_input(&r, t);
  redraw_filled(&r, false);
  redraw_action(&r, t);
  answer(&r, t + 30);
  assert_int_equal(redraw_take(&r, t + REDRAW_GATHER_MS), REDRAW_FULL);
  redraw_done(&r, true);
}

/* Fast steering: moves 300 ms apart, each answered at once.  Every move is
 * drawn within half a second of its key; the full refreshes come with
 * their redraws, five partial ones between two of them, no redraw added
 */

static void test_redraw_answer_burst(void **state)
{
  struct redraw_s r;
  uint64_t next = 0;
  uint64_t now;
  int partials = 0;
  int fulls = 0;
  int kind;

  redraw_init(&r);
  for (now = 0; now < 12000; now += 10)
    {
      if (now == next && now < 11000)
        {
          redraw_input(&r, now);
          redraw_action(&r, now);
          redraw_app(&r, now, REDRAW_APP_NOW, 1000, 2000);
          answer(&r, now);
          assert_true(redraw_next(&r) <= now + REDRAW_GATHER_MS);
          next += 300;
        }

      kind = redraw_take(&r, now);
      if (kind == REDRAW_FULL)
        {
          assert_int_equal(partials, REDRAW_FULL_AFTER);
          partials = 0;
          fulls++;
        }
      else if (kind == REDRAW_PARTIAL)
        {
          partials++;
        }

      if (kind != REDRAW_NONE)
        {
          redraw_done(&r, kind == REDRAW_FULL);
        }
    }

  assert_true(redraw_next(&r) == UINT64_MAX);
  assert_int_equal(fulls, 3);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_redraw_gathers_input),
    cmocka_unit_test(test_redraw_change_at_once),
    cmocka_unit_test(test_redraw_full),
    cmocka_unit_test(test_redraw_again),
    cmocka_unit_test(test_redraw_nothing_drawn),
    cmocka_unit_test(test_redraw_app_gathers),
    cmocka_unit_test(test_redraw_app_joins_key),
    cmocka_unit_test(test_redraw_app_now_quiet),
    cmocka_unit_test(test_redraw_switch),
    cmocka_unit_test(test_redraw_flash),
    cmocka_unit_test(test_redraw_typing_count),
    cmocka_unit_test(test_redraw_answer),
    cmocka_unit_test(test_redraw_no_action),
    cmocka_unit_test(test_redraw_answer_late),
    cmocka_unit_test(test_redraw_answer_nothing),
    cmocka_unit_test(test_redraw_answer_waiting),
    cmocka_unit_test(test_redraw_answer_again),
    cmocka_unit_test(test_redraw_answer_between),
    cmocka_unit_test(test_redraw_answer_typing),
    cmocka_unit_test(test_redraw_answer_burst),
  };

  return cmocka_run_group_tests_name("ui_redraw", tests, NULL, NULL);
}
