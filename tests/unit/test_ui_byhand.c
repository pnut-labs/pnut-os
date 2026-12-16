/****************************************************************************
 * pnut-os/tests/unit/test_ui_byhand.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Whether a person's own key or tap made an event (RFC 0037): every
 * UiInput and UiText an app gets says so, by_hand.  Each test does the
 * same twice, first with the keyboard's keys, then with keys from the
 * developer's shell (marked by Input, RFC 0027), and reads by_hand on what
 * the fake app got: true, then false.  A tap is by hand; an event the
 * system UI makes with no key in hand (an echo from its timer) is not.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include "blocks.h"
#include "keymap.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define RECENT     7              /* A List's screen id */
#define SHEET      8              /* A Confirm's */
#define NUMBER     9              /* A Detail's */
#define THREAD     10             /* A Conversation's */
#define DIAL       11             /* A Readout's */
#define OPT_CALL   41
#define ITEM_DIAL  1
#define ROW_CALL   21             /* The Readout's row to be held */

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_all[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_DETAIL,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONVERSATION,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_READOUT
};

static bool g_shell;              /* The keys are the shell's */
static int g_hand;                /* The events from the keys by hand on */
static int g_marked;              /* ... from the shell's on */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A key, by hand or from the shell as the test is at */

static void press(uint32_t code, bool special)
{
  if (g_shell)
    {
      key_injected(code, special);
    }
  else
    {
      key(code, special);
    }
}

static void type(FAR const char *text)
{
  for (; *text != '\0'; text++)
    {
      press((unsigned char)*text, false);
    }
}

/* Enter held 0.6 s, as `keys hold+enter` holds it: its press now, its
 * release a step later
 */

static void hold_enter(void)
{
  input_key_from(&g_input, KEYMAP_ENTER, true, true, g_shell);
}

static void let_go_enter(void)
{
  input_key_from(&g_input, KEYMAP_ENTER, true, false, g_shell);
}

static void by_hand(void)
{
  g_shell = false;
  g_hand  = g_app.nevents;
}

static void from_shell(void)
{
  g_shell  = true;
  g_marked = g_app.nevents;
}

/* The last input of an action among the events from index from to to
 * (-1: the last), or NULL
 */

static FAR const pnut_ui_input_t *input_of(int from, int to, int action)
{
  FAR const pnut_ui_input_t *last = NULL;
  int i;

  for (i = from; i < (to < 0 ? g_app.nevents : to); i++)
    {
      if (g_app.events[i].which_kind == PNUT_UI_EVENT_INPUT_TAG &&
          g_app.events[i].kind.input.action == action)
        {
          last = &g_app.events[i].kind.input;
        }
    }

  return last;
}

/* The last text, live or not, among the events from index from to to */

static FAR const pnut_ui_text_t *text_of(int from, int to, bool live)
{
  FAR const pnut_ui_text_t *last = NULL;
  int i;

  for (i = from; i < (to < 0 ? g_app.nevents : to); i++)
    {
      if (g_app.events[i].which_kind == PNUT_UI_EVENT_TEXT_TAG &&
          g_app.events[i].kind.text.live == live)
        {
          last = &g_app.events[i].kind.text;
        }
    }

  return last;
}

/* By hand, then from the shell: an input of the action each time, by
 * hand only the first
 */

static void check_input(int action)
{
  FAR const pnut_ui_input_t *in;

  in = input_of(g_hand, g_marked, action);
  assert_non_null(in);
  assert_true(in->by_hand);
  in = input_of(g_marked, -1, action);
  assert_non_null(in);
  assert_false(in->by_hand);
}

static void check_text(void)
{
  FAR const pnut_ui_text_t *t;

  t = text_of(g_hand, g_marked, false);
  assert_non_null(t);
  assert_true(t->by_hand);
  t = text_of(g_marked, -1, false);
  assert_non_null(t);
  assert_false(t->by_hand);
}

/* Recent's calls: a row of its own action (Call), opened by E */

static void show_list(void)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_row_t *row;

  memset(&in, 0, sizeof(in));
  in.screen = RECENT;
  strcpy(in.title, "Recent");
  strcpy(in.middle, "Call");
  in.options_count = 1;
  in.options[0].id = OPT_CALL;
  strcpy(in.options[0].label, "Call");
  strcpy(in.options[0].letter, "c");
  in.which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  in.content.list.count = 1;
  in.content.list.rows_count = 1;
  row = &in.content.list.rows[0];
  row->id = 101;
  strcpy(row->title, "Ada Example");
  strcpy(row->detail, "Missed \xc2\xb7 mobile");
  row->acts = true;
  app_send_show(&g_app, &in);
}

/* A number's screen: its Call item, Call in Options too */

static void show_detail(void)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_item_t *item;

  memset(&in, 0, sizeof(in));
  in.screen = NUMBER;
  strcpy(in.title, "+1 000 555 0100");
  strcpy(in.middle, "Call");
  in.options_count = 1;
  in.options[0].id = OPT_CALL;
  strcpy(in.options[0].label, "Call");
  strcpy(in.options[0].letter, "c");
  in.which_content = PNUT_UI_SHOW_REQUEST_DETAIL_TAG;
  in.content.detail.items_count = 1;
  item = &in.content.detail.items[0];
  item->id = ITEM_DIAL;
  strcpy(item->label, "Call");
  item->which_value = PNUT_UI_ITEM_TEXT_TAG;
  strcpy(item->value.text, "+1 000 555 0100");
  strcpy(item->icon, "phone");
  app_send_show(&g_app, &in);
}

static void show_confirm(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = SHEET;
  in.sheet  = true;
  in.which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  strcpy(in.content.confirm.question, "Call 112?");
  strcpy(in.content.confirm.confirm, "Call");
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

/* Dial with 112 typed: its Call row submits only with Enter held */

static void show_hold(void)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_readout_t *r = &in.content.readout;

  memset(&in, 0, sizeof(in));
  in.screen = DIAL;
  in.focus  = ROW_CALL;
  strcpy(in.title, "Dial");
  strcpy(in.middle_icon, "phone");
  in.which_content = PNUT_UI_SHOW_REQUEST_READOUT_TAG;
  strcpy(r->accept, "0123456789*#+");
  r->max = 32;
  r->live = true;
  r->hold_count = 1;
  r->hold[0] = ROW_CALL;
  r->rows_count = 1;
  r->rows[0].id = ROW_CALL;
  strcpy(r->rows[0].lead, "phone");
  strcpy(r->rows[0].title, "Call 112");
  strcpy(r->typed, "112");
  app_send_show(&g_app, &in);
}

static void connect_app(void)
{
  app_connect(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, NULL, 32);
}

static void e_key(void)
{
  press('e', false);
}

static void enter(void)
{
  press(KEYMAP_ENTER, true);
}

/* The options, then Call's letter */

static void option_call(void)
{
  press(KEYMAP_F1, true);
  press('c', false);
}

static void type_send(void)
{
  type("See you");
  press(KEYMAP_ENTER, true);
}

static void tap_row(void)
{
  tap(120, BLOCK_HEADER_H + BLOCK_ROW_H / 2);
}

static void tap_middle(void)
{
  tap(120, 320 - BLOCK_FOOTER_H / 2);
}

/****************************************************************************
 * Name: test_byhand_list_row_opened
 *
 * Description:
 *   E on a List's row: ROW_OPENED, by hand only from the keyboard.
 ****************************************************************************/

static void test_byhand_list_row_opened(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_list },
    { 300, by_hand },
    { 310, e_key },
    { 400, from_shell },
    { 410, e_key },
    { 500, NULL },
  };

  write_manifest(FAKE_NOTES, "phone", 5, g_all);
  run(steps, 8);
  check_input(PNUT_UI_INPUT_ACTION_ROW_OPENED);
}

/****************************************************************************
 * Name: test_byhand_list_middle
 *
 * Description:
 *   Enter on a row of its own action (a call back): MIDDLE.
 ****************************************************************************/

static void test_byhand_list_middle(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_list },
    { 300, by_hand },
    { 310, enter },
    { 400, from_shell },
    { 410, enter },
    { 500, NULL },
  };

  write_manifest(FAKE_NOTES, "phone", 5, g_all);
  run(steps, 8);
  check_input(PNUT_UI_INPUT_ACTION_MIDDLE);
}

/****************************************************************************
 * Name: test_byhand_detail_row_opened
 *
 * Description:
 *   E on a Detail's item (Phone's number screen, a contact's): ROW_OPENED.
 ****************************************************************************/

static void test_byhand_detail_row_opened(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_detail },
    { 300, by_hand },
    { 310, e_key },
    { 400, from_shell },
    { 410, e_key },
    { 500, NULL },
  };

  write_manifest(FAKE_NOTES, "phone", 5, g_all);
  run(steps, 8);
  check_input(PNUT_UI_INPUT_ACTION_ROW_OPENED);
}

/****************************************************************************
 * Name: test_byhand_option
 *
 * Description:
 *   An option chosen by its letter, on a List and on a Detail:
 *   OPTION_CHOSEN.
 ****************************************************************************/

static void test_byhand_option(void **state)
{
  static const struct step_s list[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_list },
    { 300, by_hand },
    { 310, option_call },
    { 400, from_shell },
    { 410, option_call },
    { 500, NULL },
  };

  static const struct step_s detail[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_detail },
    { 300, by_hand },
    { 310, option_call },
    { 400, from_shell },
    { 410, option_call },
    { 500, NULL },
  };

  write_manifest(FAKE_NOTES, "phone", 5, g_all);
  run(list, 8);
  check_input(PNUT_UI_INPUT_ACTION_OPTION_CHOSEN);
  assert_int_equal(input_of(g_marked, -1,
                            PNUT_UI_INPUT_ACTION_OPTION_CHOSEN)->option,
                   OPT_CALL);

  run(detail, 8);
  check_input(PNUT_UI_INPUT_ACTION_OPTION_CHOSEN);
}

/****************************************************************************
 * Name: test_byhand_confirm
 *
 * Description:
 *   E on a Confirm: CONFIRMED; the sheet asked again for the shell's.
 ****************************************************************************/

static void test_byhand_confirm(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_list },
    { 250, show_confirm },
    { 300, by_hand },
    { 310, e_key },
    { 350, show_confirm },
    { 400, from_shell },
    { 410, e_key },
    { 500, NULL },
  };

  write_manifest(FAKE_NOTES, "phone", 5, g_all);
  run(steps, 10);
  check_input(PNUT_UI_INPUT_ACTION_CONFIRMED);
}

/****************************************************************************
 * Name: test_byhand_conversation_submit
 *
 * Description:
 *   Text typed in a Conversation's composer, then Enter: a submitted
 *   UiText (not live).
 ****************************************************************************/

static void test_byhand_conversation_submit(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_thread },
    { 300, by_hand },
    { 310, type_send },
    { 400, show_thread },
    { 500, from_shell },
    { 510, type_send },
    { 600, NULL },
  };

  write_manifest(FAKE_NOTES, "messages", 5, g_all);
  run(steps, 9);
  check_text();
  assert_true(text_of(g_marked, -1, false)->submitted);
}

/****************************************************************************
 * Name: test_byhand_readout_held
 *
 * Description:
 *   Enter held 0.6 s on a Readout's row to be held: the line submitted
 *   held, sent from Input's timer, by hand only when the press was.
 ****************************************************************************/

static void test_byhand_readout_held(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_hold },
    { 300, by_hand },
    { 310, hold_enter },
    { 910, let_go_enter },
    { 1000, show_hold },
    { 1100, from_shell },
    { 1110, hold_enter },
    { 1710, let_go_enter },
    { 1800, NULL },
  };

  write_manifest(FAKE_NOTES, "phone", 5, g_all);
  run(steps, 11);
  check_text();
  assert_true(text_of(g_hand, g_marked, false)->held);
  assert_true(text_of(g_marked, -1, false)->held);
}

/****************************************************************************
 * Name: test_byhand_tap
 *
 * Description:
 *   After a key from the shell, a tap on a List's row (ROW_OPENED) and on
 *   the middle softkey (MIDDLE) are by hand.
 ****************************************************************************/

static void test_byhand_tap(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_list },
    { 300, from_shell },
    { 310, e_key },
    { 400, by_hand },
    { 410, tap_row },
    { 500, tap_middle },
    { 600, NULL },
  };

  FAR const pnut_ui_input_t *in;

  write_manifest(FAKE_NOTES, "phone", 5, g_all);
  run(steps, 9);
  in = input_of(g_marked, g_hand, PNUT_UI_INPUT_ACTION_ROW_OPENED);
  assert_non_null(in);
  assert_false(in->by_hand);
  in = input_of(g_hand, -1, PNUT_UI_INPUT_ACTION_ROW_OPENED);
  assert_non_null(in);
  assert_true(in->by_hand);
  in = input_of(g_hand, -1, PNUT_UI_INPUT_ACTION_MIDDLE);
  assert_non_null(in);
  assert_true(in->by_hand);
}

/****************************************************************************
 * Name: test_byhand_no_key
 *
 * Description:
 *   Text typed by hand: the composer's echo, which the system UI sends
 *   from its timer half a second later with no key in hand, is not by
 *   hand; Enter, by hand, submits by hand.
 ****************************************************************************/

static void type_by_hand(void)
{
  type("See you");
}

static void test_byhand_no_key(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_thread },
    { 300, by_hand },
    { 310, type_by_hand },
    { 1000, enter },
    { 1100, NULL },
  };

  FAR const pnut_ui_text_t *t;

  write_manifest(FAKE_NOTES, "messages", 5, g_all);
  run(steps, 7);
  t = text_of(g_hand, -1, true);
  assert_non_null(t);
  assert_string_equal(t->text, "See you");
  assert_false(t->by_hand);
  t = text_of(g_hand, -1, false);
  assert_non_null(t);
  assert_true(t->by_hand);
}

/****************************************************************************
 * Name: test_byhand_find_apart
 *
 * Description:
 *   Text typed by the shell in a Conversation's composer, Find left held
 *   there by the shell: the owner's E types an e, and submits nothing (the
 *   shell's Find never makes it the primary action, by hand).
 ****************************************************************************/

static void shell_types_finds(void)
{
  g_shell = true;
  type("See you");
  input_key_from(&g_input, KEYMAP_FIND, true, true, true);
}

static void owner_e(void)
{
  g_shell = false;
  g_hand  = g_app.nevents;
  key('e', false);
}

static void test_byhand_find_apart(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_thread },
    { 300, shell_types_finds },
    { 400, owner_e },
    { 1200, NULL },
  };

  FAR const pnut_ui_text_t *t;

  write_manifest(FAKE_NOTES, "messages", 5, g_all);
  run(steps, 6);
  assert_null(text_of(0, -1, false));
  t = text_of(g_hand, -1, true);
  assert_non_null(t);
  assert_string_equal(t->text, "See youe");
}

/****************************************************************************
 * Name: test_byhand_key_no_hand
 *
 * Description:
 *   A key sent straight to a List's screen with no key or touch in hand
 *   (as a screen's timer could): the row opened is not by hand; E by hand
 *   after it is.
 ****************************************************************************/

static void open_straight(void)
{
  uint32_t key = UI_KEY(UI_ACT_OPEN);

  g_marked = g_app.nevents;
  lv_obj_send_event(ui_top(&g_ui)->root, LV_EVENT_KEY, &key);
}

static void test_byhand_key_no_hand(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_list },
    { 300, open_straight },
    { 400, by_hand },
    { 410, e_key },
    { 500, NULL },
  };

  FAR const pnut_ui_input_t *in;

  write_manifest(FAKE_NOTES, "phone", 5, g_all);
  run(steps, 7);
  in = input_of(g_marked, g_hand, PNUT_UI_INPUT_ACTION_ROW_OPENED);
  assert_non_null(in);
  assert_false(in->by_hand);
  in = input_of(g_hand, -1, PNUT_UI_INPUT_ACTION_ROW_OPENED);
  assert_non_null(in);
  assert_true(in->by_hand);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_byhand_list_row_opened,
                                    fake_setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_byhand_list_middle, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_byhand_detail_row_opened,
                                    fake_setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_byhand_option, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_byhand_confirm, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_byhand_conversation_submit,
                                    fake_setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_byhand_readout_held, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_byhand_tap, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_byhand_no_key, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_byhand_find_apart, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_byhand_key_no_hand, fake_setup,
                                    fake_teardown),
  };

  return cmocka_run_group_tests_name("ui_byhand", tests, NULL, NULL);
}
