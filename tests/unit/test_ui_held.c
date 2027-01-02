/****************************************************************************
 * pnut-os/tests/unit/test_ui_held.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A key that closed a screen, a sheet or a menu of the system UI's does
 * nothing more until it is let go (RFC 0037, Typing, keys and back).  Back
 * is held down a second over each of them, with an app that counts its
 * Backs beneath, or Menu, which a Back would close: none reaches it.  Let
 * go and pressed again, it works at once, by hand.  From page to page of
 * Settings Back held goes on, to the last of them; and so does a key that
 * closes nothing, S in the options.
 *
 * Elsewhere: a permission's question over an app (test_ui_perm), the
 * shake's screen (test_ui_shake), the ringing screen (test_ui_ring), a
 * call's (test_ui_callscr).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include "app.h"
#include "apps.h"
#include "blocks.h"
#include "keymap.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define RECENT     7              /* A List's screen id */
#define THREAD     10             /* A Conversation's */
#define OPT_CALL   41
#define OPTIONS    4              /* So many, and the views after them */

/* Held so long: its first repeat, and ten more */

#define HELD       (KEYMAP_DELAY_MS + 10 * KEYMAP_PERIOD_MS)

/* When what is over the app's List is open; then Back goes down, up, and is
 * pressed again
 */

#define DOWN       400
#define UP         (DOWN + HELD)
#define AGAIN      (UP + 100)

/* When a question asked at 300 is new no more: the glass shows it, and
 * then some (test_held_question sets both short)
 */

#define ASKED      700

/* A run over the app's List: what opens over it, and what is checked when
 * Back is let go
 */

#define OVER_THE_LIST(open, up) \
  { 20, connect_app }, \
  { 60, open_app }, \
  { 200, show_list }, \
  { 300, open }, \
  { DOWN, back_down }, \
  { UP, up }, \
  { AGAIN, again }, \
  { AGAIN + 20, NULL }

#define STEPS(s)   (s), sizeof(s) / sizeof((s)[0])

/* The right softkey: Back */

#define SOFT_RIGHT_X  200
#define SOFT_RIGHT_Y  (320 - BLOCK_FOOTER_H / 2)

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_all[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONVERSATION
};

static bool g_shell;              /* The held key is the shell's */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR const char *top(void)
{
  return ui_top(&g_ui)->cls->name;
}

/* How many Backs the app was told, and the last one's */

static int backs(FAR const pnut_ui_input_t **last)
{
  return app_inputs(&g_app, 0, PNUT_UI_INPUT_ACTION_BACK, last);
}

static void connect_app(void)
{
  app_connect(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, NULL, 32);
}

/* A List with options and two views, no field */

static void show_list(void)
{
  static pnut_ui_show_request_t in;
  static FAR const char * const labels[OPTIONS] =
  {
    "Call", "Message", "Copy number", "Remove"
  };

  FAR pnut_ui_row_t *row;
  int i;

  memset(&in, 0, sizeof(in));
  in.screen = RECENT;
  strcpy(in.title, "Recent");
  in.options_count = OPTIONS;
  for (i = 0; i < OPTIONS; i++)
    {
      in.options[i].id = OPT_CALL + i;
      strcpy(in.options[i].label, labels[i]);
    }

  strcpy(in.options[0].letter, "c");
  in.has_views = true;
  in.views.views_count = 2;
  in.views.view = 1;
  in.views.views[0].id = 1;
  strcpy(in.views.views[0].label, "Recent");
  in.views.views[1].id = 2;
  strcpy(in.views.views[1].label, "Contacts");
  in.which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  in.content.list.count = 1;
  in.content.list.rows_count = 1;
  row = &in.content.list.rows[0];
  row->id = 101;
  strcpy(row->title, "Ada Example");
  app_send_show(&g_app, &in);
}

/* A thread, its composer live */

static void show_thread(void)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_conversation_t *c = &in.content.conversation;

  memset(&in, 0, sizeof(in));
  in.screen = THREAD;
  strcpy(in.title, "Ola");
  strcpy(in.middle, "Send");
  in.options_count = 1;
  in.options[0].id = OPT_CALL;
  strcpy(in.options[0].label, "Call");
  in.which_content = PNUT_UI_SHOW_REQUEST_CONVERSATION_TAG;
  c->bubbles_count = 1;
  c->bubbles[0].id = 1;
  strcpy(c->bubbles[0].text, "Are we still on for Thursday?");
  c->bubbles[0].at = FAKE_NOW - 15 * 60;
  strcpy(c->bubbles[0].icon, "messages");
  c->has_field = true;
  strcpy(c->field.placeholder, "Message");
  strcpy(c->field.via, "SMS");
  strcpy(c->field.via_icon, "messages");
  c->field.live = true;
  app_send_show(&g_app, &in);
}

/* The notification centre, by a tap on the header: in a text field too */

static void open_centre(void)
{
  tap(120, 8);
  assert_string_equal(top(), "notifications");
}

static void open_history(void)
{
  open_centre();
  ui_push(&g_ui, &g_scr_history, NULL);
}

static void open_menu(void)
{
  ui_push(&g_ui, &g_scr_menu, NULL);
}

static void back_down(void)
{
  input_key_from(&g_input, KEYMAP_BACKSPACE, true, true, g_shell);
}

static void back_up(void)
{
  input_key_from(&g_input, KEYMAP_BACKSPACE, true, false, g_shell);
}

static void back(void)
{
  key(KEYMAP_BACKSPACE, true);
}

static void s_down(void)
{
  input_key(&g_input, 's', false, true);
}

static void s_up(void)
{
  input_key(&g_input, 's', false, false);
}

/* Back held: the app's screen is on top, and no Back reached it.  Let go,
 * and at once pressed again: it does.
 */

static void nothing_told(void)
{
  FAR const pnut_ui_input_t *last;

  assert_string_equal(top(), "app");
  assert_false(ui_options_open(&g_ui));
  assert_int_equal(backs(&last), 0);
  back_up();
  assert_int_equal(backs(&last), 0);
  back();
}

static void again(void)
{
  FAR const pnut_ui_input_t *last;

  assert_int_equal(backs(&last), 1);
  assert_true(last->by_hand);
}

/****************************************************************************
 * Name: test_held_centre
 *
 * Description:
 *   Over an app: the notification centre, and the centre with its history
 *   over it, where Back held goes on from the one to the other.  So with a
 *   key that the developer's shell holds.
 ****************************************************************************/

static void test_held_centre(void **state)
{
  static const struct step_s centre[] =
  {
    OVER_THE_LIST(open_centre, nothing_told),
  };

  static const struct step_s history[] =
  {
    OVER_THE_LIST(open_history, nothing_told),
  };

  run(STEPS(centre));
  run(STEPS(history));

  g_shell = true;
  run(STEPS(centre));
}

/****************************************************************************
 * Name: test_held_menu
 *
 * Description:
 *   The centre over Menu, which Back held leaves open, and over Home, which
 *   is sent no key; Back pressed again closes Menu.
 ****************************************************************************/

static void menu_stays(void)
{
  assert_string_equal(top(), "menu");
  back_up();
  assert_string_equal(top(), "menu");
  back();
  assert_string_equal(top(), "home");
}

static void home_still(void)
{
  assert_string_equal(top(), "home");
  assert_false(g_input.src[0].repeat.held);
  back_up();
}

static void test_held_menu(void **state)
{
  static const struct step_s menu[] =
  {
    { 20, open_menu },
    { 300, open_centre },
    { DOWN, back_down },
    { UP, menu_stays },
    { AGAIN, NULL },
  };

  static const struct step_s home[] =
  {
    { 300, open_centre },
    { DOWN, back_down },
    { UP, home_still },
    { AGAIN, NULL },
  };

  run(STEPS(menu));
  run(STEPS(home));
}

/****************************************************************************
 * Name: test_held_typed
 *
 * Description:
 *   The centre over a thread with a message half typed: Back held takes no
 *   letter of it.  Pressed again, Backspace takes one.
 ****************************************************************************/

static void type_message(void)
{
  FAR const char *text;

  for (text = "See you"; *text != '\0'; text++)
    {
      key((unsigned char)*text, false);
    }
}

static void typed_whole(void)
{
  FAR const pnut_ui_text_t *last;

  assert_string_equal(top(), "app");
  assert_true(app_texts(&g_app, 0, true, &last) > 0);
  assert_string_equal(last->text, "See you");
  back_up();
  back();
}

static void typed_less(void)
{
  FAR const pnut_ui_text_t *last;
  FAR const pnut_ui_input_t *none;

  assert_true(app_texts(&g_app, 0, true, &last) > 0);
  assert_string_equal(last->text, "See yo");
  assert_int_equal(backs(&none), 0);
}

static void test_held_typed(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_thread },
    { 250, type_message },
    { 1000, open_centre },
    { 1100, back_down },
    { 1100 + HELD, typed_whole },
    { 2000 + HELD, typed_less },
    { 2020 + HELD, NULL },
  };

  run(STEPS(steps));
}

/****************************************************************************
 * Name: test_held_options
 *
 * Description:
 *   The options over an app's screen, and its views' menu, which are the
 *   system UI's.  The options over the centre are the centre's own: Back
 *   held goes on to it, and ends there.  Over a message half typed
 *   Backspace closes them too, and held on takes no letter of it.  S held
 *   in the options closes nothing: it goes on, to the last of them.
 ****************************************************************************/

static void open_options(void)
{
  key(KEYMAP_F1, true);
  assert_true(ui_options_open(&g_ui));
}

static void open_views(void)
{
  open_options();
  key('v', false);
  assert_true(app_answering(&g_ui));
}

static void views_closed(void)
{
  assert_false(app_answering(&g_ui));
  nothing_told();
}

static void open_centre_options(void)
{
  open_centre();
  open_options();
}

static void options_typed(void)
{
  assert_false(ui_options_open(&g_ui));
  typed_whole();
}

static void at_the_last(void)
{
  assert_true(ui_options_open(&g_ui));
  assert_int_equal(g_ui.options.focus, OPTIONS);
  s_up();
}

static void test_held_options(void **state)
{
  static const struct step_s options[] =
  {
    OVER_THE_LIST(open_options, nothing_told),
  };

  static const struct step_s views[] =
  {
    OVER_THE_LIST(open_views, views_closed),
  };

  static const struct step_s centre[] =
  {
    OVER_THE_LIST(open_centre_options, nothing_told),
  };

  static const struct step_s typed[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_thread },
    { 250, type_message },
    { 1000, open_options },
    { 1100, back_down },
    { 1100 + HELD, options_typed },
    { 2000 + HELD, typed_less },
    { 2020 + HELD, NULL },
  };

  static const struct step_s moves[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_list },
    { 300, open_options },
    { DOWN, s_down },
    { UP, at_the_last },
    { AGAIN, NULL },
  };

  run(STEPS(options));
  run(STEPS(views));
  run(STEPS(centre));
  run(STEPS(typed));
  run(STEPS(moves));
}

/****************************************************************************
 * Name: test_held_settings
 *
 * Description:
 *   Settings with a page over it: Back held goes on from the page to
 *   Settings, as ever, and ends at the Menu beneath; and at an app beneath.
 *   Over such a page the centre is not Settings': closed, the page stays.
 ****************************************************************************/

static void open_settings(void)
{
  ui_push(&g_ui, &g_scr_settings, NULL);
  ui_push(&g_ui, &g_scr_font, NULL);
}

/* Closed by the press; the next with its first repeat */

static void settings_next(void)
{
  assert_string_equal(top(), "settings");
}

static void open_centre_settings(void)
{
  open_settings();
  open_centre();
}

static void page_stays(void)
{
  assert_string_equal(top(), "font");
  back_up();
  back();
  assert_string_equal(top(), "settings");
}

static void test_held_settings(void **state)
{
  static const struct step_s menu[] =
  {
    { 20, open_menu },
    { 300, open_settings },
    { DOWN, back_down },
    { DOWN + KEYMAP_DELAY_MS / 2, settings_next },
    { UP, menu_stays },
    { AGAIN, NULL },
  };

  static const struct step_s app[] =
  {
    OVER_THE_LIST(open_settings, nothing_told),
  };

  static const struct step_s centre[] =
  {
    { 300, open_centre_settings },
    { DOWN, back_down },
    { UP, page_stays },
    { AGAIN, NULL },
  };

  run(STEPS(menu));
  run(STEPS(app));
  run(STEPS(centre));
}

/****************************************************************************
 * Name: test_held_launch
 *
 * Description:
 *   Over Menu, what the system UI says of an app: that it opens, that it
 *   could not be opened, that it is not there, that it stopped working.
 *   Any key closes the second: S held does, and moves nothing in Menu.
 ****************************************************************************/

static void start_app(void)
{
  assert_true(host_start(&g_ui.host, FAKE_NOTES) >= 0);
}

static void opening_down(void)
{
  assert_string_equal(top(), "opening");
  back_down();
}

static void open_failed(void)
{
  app_failed(&g_ui, NULL, g_ui_menu.apps[0].icon, "Notes");
  assert_string_equal(top(), "failed");
}

static void menu_still(void)
{
  assert_string_equal(top(), "menu");
  assert_int_equal(ui_top(&g_ui)->focus, 0);
  s_up();
}

static void open_unavailable(void)
{
  ui_push(&g_ui, &g_scr_unavailable, &g_ui_menu.apps[0]);
}

static void open_stopped(void)
{
  ui_push(&g_ui, &g_scr_stopped, &g_ui_menu.apps[0]);
}

static void test_held_launch(void **state)
{
  static const struct step_s opening[] =
  {
    { 20, open_menu },
    { 50, start_app },
    { 50 + UI_TIME_OPENING + 100, opening_down },
    { 50 + UI_TIME_OPENING + 100 + HELD, menu_stays },
    { 50 + UI_TIME_OPENING + 200 + HELD, NULL },
  };

  static const struct step_s failed[] =
  {
    { 20, open_menu },
    { 300, open_failed },
    { DOWN, s_down },
    { UP, menu_still },
    { AGAIN, NULL },
  };

  static const struct step_s unavailable[] =
  {
    { 20, open_menu },
    { 300, open_unavailable },
    { DOWN, back_down },
    { UP, menu_stays },
    { AGAIN, NULL },
  };

  static const struct step_s stopped[] =
  {
    { 20, open_menu },
    { 300, open_stopped },
    { DOWN, back_down },
    { UP, menu_stays },
    { AGAIN, NULL },
  };

  run(STEPS(opening));
  run(STEPS(failed));
  run(STEPS(unavailable));
  run(STEPS(stopped));
}

/****************************************************************************
 * Name: test_held_pin
 *
 * Description:
 *   The SIM PIN screen over an app: with a code to type Backspace deletes;
 *   with the SIM blocked there is none, and Back leaves the screen.
 ****************************************************************************/

static void sim_puk(void)
{
  publish_sim(PNUT_TELEPHONY_INFO_SIM_NEEDS_PUK);
}

static void sim_blocked(void)
{
  assert_string_equal(top(), "pin");
  publish_sim(PNUT_TELEPHONY_INFO_SIM_BLOCKED);
}

static void test_held_pin(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_list },
    { 250, sim_puk },
    { 320, sim_blocked },
    { DOWN, back_down },
    { UP, nothing_told },
    { AGAIN, again },
    { AGAIN + 20, NULL },
  };

  run(STEPS(steps));
}

/****************************************************************************
 * Name: test_held_page
 *
 * Description:
 *   Over a page of Settings, screens that are none of its pages: the SIM
 *   PIN's, an app's "Opening", and that it could not be opened.  Back held
 *   closes the one on top, and the page stays.
 ****************************************************************************/

static void test_held_page(void **state)
{
  static const struct step_s pin[] =
  {
    { 200, open_settings },
    { 250, sim_puk },
    { 320, sim_blocked },
    { DOWN, back_down },
    { UP, page_stays },
    { AGAIN, NULL },
  };

  static const struct step_s opening[] =
  {
    { 200, open_settings },
    { 300, start_app },
    { 300 + UI_TIME_OPENING + 100, opening_down },
    { 300 + UI_TIME_OPENING + 100 + HELD, page_stays },
    { 300 + UI_TIME_OPENING + 200 + HELD, NULL },
  };

  static const struct step_s failed[] =
  {
    { 200, open_settings },
    { 300, open_failed },
    { DOWN, back_down },
    { UP, page_stays },
    { AGAIN, NULL },
  };

  run(STEPS(pin));
  run(STEPS(opening));
  run(STEPS(failed));
}

/****************************************************************************
 * Name: test_held_question
 *
 * Description:
 *   A question is asked over what is on top, a screen of the system UI's
 *   too: over Menu, and over a page of Settings.  Back held closes it
 *   alone.
 ****************************************************************************/

static void ask(void)
{
  static FAR const char * const items[] =
  {
    "Allow", "Don't allow"
  };

  struct ui_question_s q;

  memset(&q, 0, sizeof(q));
  q.title = "Show notifications?";
  assert_int_equal(ui_options_asked(ui_top(&g_ui), &q, items, "yn", 2, NULL,
                                    NULL), 0);
}

static void asked_down(void)
{
  assert_true(ui_options_open(&g_ui));
  back_down();
  assert_false(ui_options_open(&g_ui));
}

static void test_held_question(void **state)
{
  static const struct step_s menu[] =
  {
    { 20, open_menu },
    { 300, ask },
    { ASKED, asked_down },
    { ASKED + HELD, menu_stays },
    { ASKED + HELD + 100, NULL },
  };

  static const struct step_s page[] =
  {
    { 20, open_settings },
    { 300, ask },
    { ASKED, asked_down },
    { ASKED + HELD, page_stays },
    { ASKED + HELD + 100, NULL },
  };

  g_glass          = 20;
  g_question_armed = 20;
  run(STEPS(menu));
  run(STEPS(page));
}

/****************************************************************************
 * Name: test_held_again
 *
 * Description:
 *   Nothing but the key held waits: the centre closed by Q, Q again at once
 *   is the app's; closed by a tap on its Back, the next tap is; closed by
 *   Back held, a tap is, the key still down.
 ****************************************************************************/

static void q_twice(void)
{
  FAR const pnut_ui_input_t *last;

  key('q', false);
  assert_string_equal(top(), "app");
  assert_int_equal(backs(&last), 0);
  key('q', false);
}

static void tap_back(void)
{
  tap(SOFT_RIGHT_X, SOFT_RIGHT_Y);
}

static void tap_twice(void)
{
  FAR const pnut_ui_input_t *last;

  tap_back();
  assert_string_equal(top(), "app");
  assert_int_equal(backs(&last), 0);
  tap_back();
}

static void held_tap(void)
{
  back_down();
  assert_string_equal(top(), "app");
  tap_back();
}

static void test_held_again(void **state)
{
  static const struct step_s q[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_list },
    { 300, open_centre },
    { DOWN, q_twice },
    { UP, again },
    { UP + 20, NULL },
  };

  static const struct step_s taps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_list },
    { 300, open_centre },
    { DOWN, tap_twice },
    { UP, again },
    { UP + 20, NULL },
  };

  static const struct step_s held[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_list },
    { 300, open_centre },
    { DOWN, held_tap },
    { UP, again },
    { UP + 20, NULL },
  };

  run(STEPS(q));
  run(STEPS(taps));
  run(STEPS(held));
}

/****************************************************************************
 * Name: test_held_app
 *
 * Description:
 *   Back held in the app's own screen is told as ever, its repeats too.
 ****************************************************************************/

static void told_on(void)
{
  FAR const pnut_ui_input_t *last;

  assert_true(backs(&last) > 1);
  back_up();
}

static void test_held_app(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_list },
    { DOWN, back_down },
    { UP, told_on },
    { AGAIN, NULL },
  };

  run(STEPS(steps));
}

static int setup(void **state)
{
  int ret = fake_setup(state);

  g_shell = false;
  write_manifest(FAKE_NOTES, "phone", sizeof(g_all) / sizeof(g_all[0]),
                 g_all);
  return ret;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_held_centre, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_held_menu, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_held_typed, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_held_options, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_held_settings, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_held_launch, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_held_pin, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_held_page, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_held_question, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_held_again, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_held_app, setup, fake_teardown),
  };

  return cmocka_run_group_tests_name("ui_held", tests, NULL, NULL);
}
