/****************************************************************************
 * pnut-os/tests/unit/test_ui_board_line.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A Board's typed line (tpl_board.c), in a notation made up for the games
 * of fake_games.h: what each key types and what none does; each told at
 * once, in turn with the squares, the app's answer in the key's own redraw;
 * a text with two meanings, one with none; submitted, taken off once it is
 * played, kept to be mended; a slow app, and one that never answers; the
 * cursor and the line taking the keys from each other; what is told of it
 * under a sheet, the notification centre and a Show; a permission's sheet,
 * which waits for a line that holds text.  The pictures go to SCREENS_DIR.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_board.h"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static int g_at;                  /* Updates to the glass, then */
static FAR const char *g_accept;  /* In place of the notation's own */
static uint32_t g_max;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* What is typed as drawn, with its caret; "" for none */

static FAR const char *chip(void)
{
  FAR lv_obj_t *label = board()->chip;

  return lv_obj_has_flag(label, LV_OBJ_FLAG_HIDDEN) ?
         "" : lv_label_get_text(label);
}

/* Letters and digits typed as the Q20's driver gives them: a digit and "-"
 * with Alt, its layer applied
 */

static void type(FAR const char *text)
{
  for (; *text != '\0'; text++)
    {
      bool alt = !(*text >= 'a' && *text <= 'z') &&
                 !(*text >= 'A' && *text <= 'Z') && *text != ' ' &&
                 *text != '0';

      if (alt)
        {
          input_key(&g_input, KEYMAP_ALT, true, true);
        }

      key(*text, false);
      if (alt)
        {
          input_key(&g_input, KEYMAP_ALT, true, false);
        }
    }
}

static void find_key(uint32_t code)
{
  input_key(&g_input, KEYMAP_FIND, true, true);
  key(code, false);
  input_key(&g_input, KEYMAP_FIND, true, false);
}

static void clear_key(void)
{
  input_key(&g_input, KEYMAP_ALT, true, true);
  key(KEYMAP_BACKSPACE, true);
  input_key(&g_input, KEYMAP_ALT, true, false);
}

/* The game shown, taking typed moves; or what a test asks of its line */

static void show_line(void)
{
  FAR pnut_ui_show_request_t *in = show_begin();

  input_set_layout(&g_input, "blackberry-q20");
  g_game.notation = true;
  game_board(&g_game, &in->content.board, 0);
  if (g_accept != NULL)
    {
      strcpy(in->content.board.accept, g_accept);
    }

  in->content.board.max = g_max;
  g_played = g_app.nevents;
  app_send_show(&g_app, in);
  mark();
}

/* The app's answer to what it was last told, as the game stands, its line
 * emptied of what was told if asked
 */

static void answer_line(bool clear)
{
  FAR pnut_ui_update_request_t *out = update_begin();

  game_board(&g_game, &out->change.board, board()->asked);
  out->change.board.clear = clear;
  if (g_accept != NULL)
    {
      strcpy(out->change.board.accept, g_accept);
    }

  out->change.board.max = g_max;
  g_played = g_app.nevents;
  app_send_update(&g_app, out);
}

static void answer_kept(void)
{
  answer_line(false);
}

static void answer_clear(void)
{
  answer_line(true);
}

/****************************************************************************
 * Name: test_line_ambiguous
 *
 * Description:
 *   The board opens with its cursor hidden, the line taking the keys and
 *   nothing typed in it: the softkeys read Options, the app's label, Back.
 *   "d4", which two men could play: each key is told as it is typed, and
 *   the app's answer, both men dashed, their square boxed and the words, is
 *   drawn with the keys, in one refresh; the right softkey reads Clear,
 *   and the middle one as the app has it now.
 *   The letter that decides, Enter, and the move is played, the line empty
 *   and the softkey as it was.
 ****************************************************************************/

static void ambiguous_open(void)
{
  g_seen[0] = !board()->shown && strcmp(chip(), "") == 0 &&
              shows("Moves") && shows(UI_T_BACK) && shows("0 moves") &&
              g_app.nevents == g_from;
  g_at = g_updates;
  type("d");
}

static void ambiguous_more(void)
{
  g_seen[1] = is_typed(0, "d", false) && typed(0)->by_hand &&
              strcmp(chip(), "d|") == 0;
  type("4");
}

static void ambiguous_look(void)
{
  FAR const pnut_ui_board_t *b = &board()->in;

  g_seen[2] = is_typed(1, "d4", false) && typed(2) == NULL &&
              g_updates == g_at + 1 && strcmp(chip(), "d4|") == 0 &&
              shows("Move") && !shows("Moves");
  g_seen[3] = b->marks.bytes[SQ("c3")] == PNUT_UI_BOARD_MARK_DASHED &&
              b->marks.bytes[SQ("e3")] == PNUT_UI_BOARD_MARK_DASHED &&
              b->marks.bytes[SQ("d4")] == PNUT_UI_BOARD_MARK_BOX &&
              shows("c3 or e3? Type c or e") && shows(UI_T_CLEAR) &&
              !shows(UI_T_BACK);
  save("app-board-typed");
  type("c");
}

static void ambiguous_enter(void)
{
  g_seen[4] = is_typed(2, "d4c", false) &&
              board()->in.marks.bytes[SQ("e3")] == 0;
  key(KEYMAP_ENTER, true);
}

static void ambiguous_played(void)
{
  g_seen[5] = is_typed(3, "d4c", true) && typed(3)->by_hand &&
              typed(4) == NULL && told(0) == NULL;
  g_seen[6] = strcmp(chip(), "") == 0 && g_game.at[SQ("d4")] == 'w' &&
              g_game.at[SQ("c3")] == '.' && shows("1 moves") &&
              shows(UI_T_BACK) && !shows(UI_T_CLEAR) &&
              board()->asked == 0 && ui_top(&g_ui)->typing;
}

static void test_line_ambiguous(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 1500, ambiguous_open },
    { 1540, play },
    { 1600, ambiguous_more },
    { 1640, play },
    { 2300, ambiguous_look },
    { 2340, play },
    { 2400, ambiguous_enter },
    { 2440, play },
    { 2500, ambiguous_played },
    { 2600, NULL },
  };

  int i;

  run(steps, 13);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  for (i = 0; i < 7; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_line_wrong
 *
 * Description:
 *   A move there is not, submitted: the app says so, and what was typed
 *   stays to be mended: a Backspace, another number, and it is played.  The
 *   words change at the next key.  A reversi move typed is a square chosen,
 *   its rows numbered from the top.
 ****************************************************************************/

static void wrong_type(void)
{
  type("b5");
  key(KEYMAP_ENTER, true);
}

static void wrong_look(void)
{
  g_seen[0] = is_typed(1, "b5", true) && strcmp(chip(), "b5|") == 0 &&
              shows("No such move") && g_game.moves == 0;
  save("app-board-typed-wrong");
  key(KEYMAP_BACKSPACE, true);
}

static void wrong_mend(void)
{
  g_seen[1] = is_typed(2, "b", false) && !shows("No such move");
  type("4a");
  key(KEYMAP_F2, true);           /* The middle softkey, as Enter */
}

static void wrong_played(void)
{
  g_seen[2] = is_typed(4, "b4a", true) && g_game.moves == 1 &&
              g_game.at[SQ("b4")] == 'w' && strcmp(chip(), "") == 0;
}

static void wrong_reversi(void)
{
  game_start(&g_game, true);
  show_line();
}

static void wrong_place(void)
{
  type("d3");
  key(KEYMAP_ENTER, true);
}

static void wrong_placed(void)
{
  g_seen[3] = is_typed(1, "d3", true) && g_game.at[19] == 'D' &&
              g_game.at[27] == 'D' && g_game.moves == 1;
}

static void test_line_wrong(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 300, wrong_type },
    { 340, play },
    { 380, play },
    { 420, play },
    { 1100, wrong_look },
    { 1140, play },
    { 1200, wrong_mend },
    { 1240, play },
    { 1280, play },
    { 1320, play },
    { 1400, wrong_played },
    { 1420, wrong_reversi },
    { 1500, wrong_place },
    { 1540, play },
    { 1580, play },
    { 1620, play },
    { 1700, wrong_placed },
    { 1800, NULL },
  };

  int i;

  run(steps, 21);
  for (i = 0; i < 4; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_line_keys
 *
 * Description:
 *   What the line takes, of the characters the app names: letters as they
 *   come, W, A, S, D, Q and E too, small apart from capital, never the digit
 *   printed on their key; digits and "-" with Alt.  What it does not take is
 *   not drawn and not told: a letter not named, a letter of another
 *   alphabet, an option's letter, which chooses nothing either.  It holds
 *   as many as the app says.
 ****************************************************************************/

static void keys_type(void)
{
  key('w', false);
  key('N', false);
  key('n', false);                /* Named as a capital only */
  key('u', false);                /* Undo's */
  key('z', false);
  key(0x0119, false);             /* An e with a tail */
  key(0x0161, false);             /* An s with a caron: its low byte an a */
  type("asd3-qe");
}

static void keys_look(void)
{
  FAR const pnut_ui_input_t *in;

  g_seen[0] = strcmp(board()->typed.text, "wNasd3-q") == 0 &&
              is_typed(0, "w", false) && typed(1) == NULL &&
              app_inputs(&g_app, g_from,
                         PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, &in) == 0 &&
              g_app.nevents == g_from + 1;
}

static void test_line_keys(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 300, keys_type },
    { 900, keys_look },
    { 1000, NULL },
  };

  g_accept = "wasdqeN3-1";
  g_max = 8;
  run(steps, 6);
  assert_true(g_seen[0]);
}

/****************************************************************************
 * Name: test_line_full
 *
 * Description:
 *   An app that lets its line hold more than there is room for, 300, which
 *   is 44 in a byte: 16 characters are typed, and no more.
 ****************************************************************************/

static void full_type(void)
{
  type("abcdabcdabcdabcdabcd");
}

static void full_look(void)
{
  g_seen[0] = board()->max == TPL_BOARD_TYPED &&
              board()->typed.len == TPL_BOARD_TYPED &&
              strcmp(chip(), "abcdabcdabcdabcd|") == 0;
}

static void test_line_full(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 300, full_type },
    { 900, full_look },
    { 1000, NULL },
  };

  g_accept = "abcd";
  g_max = 300;
  run(steps, 6);
  assert_true(g_seen[0]);
}

/****************************************************************************
 * Name: test_line_centre
 *
 * Description:
 *   A comma named among the characters is not typed all the same: with Alt
 *   it is the notification centre's chord on a Q20, which opens over the
 *   board, the letters typed there; without, nothing.  Back from it, what
 *   was typed is there, and the keys type on.
 ****************************************************************************/

static void centre_type(void)
{
  type("c");
  key(',', false);
}

static void centre_open(void)
{
  g_seen[0] = strcmp(chip(), "c|") == 0;
  type(",");
}

static void centre_close(void)
{
  g_seen[1] = ui_top(&g_ui)->cls == &g_scr_notifs;
  key(KEYMAP_F3, true);
}

static void centre_shown(void)
{
  g_seen[2] = app_events_of(&g_app, PNUT_UI_EVENT_SHOWN_TAG) == 1;
  show_line();
}

static void centre_on(void)
{
  g_seen[3] = strcmp(chip(), "c|") == 0;
  type("3");
}

static void centre_look(void)
{
  g_seen[4] = strcmp(chip(), "c3|") == 0 && is_typed(0, "c3", false);
}

static void test_line_centre(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 300, centre_type },
    { 340, answer_kept },
    { 400, centre_open },
    { 500, centre_close },
    { 600, centre_shown },
    { 700, centre_on },
    { 800, centre_look },
    { 900, NULL },
  };

  int i;

  g_accept = "abcdefgh12345678,";
  run(steps, 11);
  for (i = 0; i < 5; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_line_slow
 *
 * Description:
 *   An app that answers late: each key is drawn at once all the same, one
 *   text is with the app, and those typed meanwhile go in one, whole, once
 *   it answers.  Enter waits too, in place of the text not yet told; a
 *   second Enter does nothing.  What is typed after it waits its turn, and
 *   stays when what was submitted is taken off.
 ****************************************************************************/

static void slow_type(void)
{
  type("c3-d");
}

static void slow_look(void)
{
  g_seen[0] = strcmp(chip(), "c3-d|") == 0 && is_typed(0, "c", false) &&
              typed(1) == NULL;
  answer_kept();
}

static void slow_enter(void)
{
  g_seen[1] = is_typed(1, "c3-d", false) && typed(2) == NULL;
  type("4");
  key(KEYMAP_ENTER, true);
  key(KEYMAP_ENTER, true);
  type("e5");
}

static void slow_waits(void)
{
  g_seen[2] = typed(2) == NULL && strcmp(chip(), "c3-d4e5|") == 0 &&
              board()->nwaiting == 2;
  answer_kept();
}

static void slow_submitted(void)
{
  g_seen[3] = is_typed(2, "c3-d4", true) && typed(3) == NULL;
  key(KEYMAP_ENTER, true);        /* The first is still unanswered */
  answer_clear();
}

static void slow_after(void)
{
  g_seen[4] = is_typed(3, "e5", false) && typed(4) == NULL &&
              strcmp(chip(), "e5|") == 0;
}

static void test_line_slow(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 300, slow_type },
    { 600, slow_look },
    { 700, slow_enter },
    { 1000, slow_waits },
    { 1100, slow_submitted },
    { 1200, slow_after },
    { 1300, NULL },
  };

  int i;

  run(steps, 10);
  for (i = 0; i < 5; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_line_mended
 *
 * Description:
 *   A text submitted that waits and is then cut into is not submitted: the
 *   owner thought again.  One that is with the app already is, and when the
 *   app takes it off all of the line goes, what mended it too, submitted
 *   again or not: a letter left of it would mean nothing.
 ****************************************************************************/

static void mended_type(void)
{
  type("c3");
  key(KEYMAP_ENTER, true);
  key(KEYMAP_BACKSPACE, true);
}

static void mended_look(void)
{
  g_seen[0] = is_typed(0, "c", false) && is_typed(1, "c", false) &&
              typed(2) == NULL && board()->nwaiting == 0;
  answer_kept();
}

static void mended_late(void)
{
  type("3");
}

static void mended_enter(void)
{
  key(KEYMAP_ENTER, true);
}

static void mended_cut(void)
{
  g_seen[1] = is_typed(3, "c3", true);
  key(KEYMAP_BACKSPACE, true);
  type("5");
  answer_clear();
}

static void mended_gone(void)
{
  g_seen[2] = strcmp(chip(), "") == 0 && typed(4) == NULL &&
              board()->asked == 0 && board()->nwaiting == 0;
  mark();
  type("c3");
}

static void mended_again(void)
{
  key(KEYMAP_ENTER, true);
}

static void mended_resubmit(void)
{
  key(KEYMAP_BACKSPACE, true);
  type("5");
  key(KEYMAP_ENTER, true);
  answer_clear();
}

/* Told again, the line is whole: what is typed after it stays */

static void mended_whole(void)
{
  g_seen[3] = strcmp(chip(), "") == 0 && is_typed(2, "c3", true) &&
              typed(3) == NULL && board()->nwaiting == 0;
  mark();
  type("cd");
  key(KEYMAP_BACKSPACE, true);
}

static void mended_after(void)
{
  g_seen[4] = is_typed(1, "c", false);
  type("5");
  answer_clear();
}

static void mended_left(void)
{
  g_seen[5] = strcmp(chip(), "5|") == 0 && is_typed(2, "5", false);
}

static void test_line_mended(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 300, mended_type },
    { 340, answer_kept },
    { 400, mended_look },
    { 440, mended_late },
    { 480, answer_kept },
    { 520, mended_enter },
    { 560, mended_cut },
    { 620, mended_gone },
    { 660, answer_kept },
    { 700, answer_kept },
    { 740, mended_again },
    { 780, mended_resubmit },
    { 840, mended_whole },
    { 880, answer_kept },
    { 920, mended_after },
    { 980, mended_left },
    { 1060, NULL },
  };

  int i;

  run(steps, 20);
  for (i = 0; i < 6; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_line_taken
 *
 * Description:
 *   The app takes off what it was told while more waits: of a text
 *   submitted the rest is, and nothing when none is left; nor is an empty
 *   line told, which the app made so.
 ****************************************************************************/

static void taken_rest(void)
{
  type("c3");
  key(KEYMAP_ENTER, true);
  answer_clear();
}

static void taken_all(void)
{
  g_seen[0] = is_typed(1, "3", true) && strcmp(chip(), "3|") == 0;
  answer_clear();
}

static void taken_enter(void)
{
  mark();
  type("a");
  key(KEYMAP_ENTER, true);
  answer_clear();
}

static void taken_none(void)
{
  g_seen[1] = is_typed(0, "a", false) && typed(1) == NULL &&
              strcmp(chip(), "") == 0 && board()->asked == 0 &&
              board()->nwaiting == 0;
  mark();
  type("ab");
  key(KEYMAP_BACKSPACE, true);
  answer_clear();
}

static void taken_empty(void)
{
  g_seen[2] = is_typed(0, "a", false) && typed(1) == NULL &&
              strcmp(chip(), "") == 0 && board()->nwaiting == 0;
}

static void test_line_taken(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 300, taken_rest },
    { 360, taken_all },
    { 420, taken_enter },
    { 480, taken_none },
    { 540, taken_empty },
    { 600, NULL },
  };

  int i;

  run(steps, 9);
  for (i = 0; i < 3; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_line_order
 *
 * Description:
 *   Texts and squares go in the order they were made, one at a time: a
 *   square, a text, a square, each once the one before is answered; a key
 *   typed after the last square puts the text after it.  Behind a text
 *   submitted and one more, 8 squares have room, and a ninth none.
 ****************************************************************************/

static void order_make(void)
{
  tap_square(20);
  type("a");
  tap_square(21);
  tap_square(22);
  type("4");
  tap_square(23);
}

static void order_look(void)
{
  g_seen[0] = is_told(0, CHOSEN, GAME_NONE, 20) &&
              is_told(1, CHOSEN, GAME_NONE, 21) &&
              is_told(2, CHOSEN, GAME_NONE, 22) && told(3) == NULL &&
              is_typed(0, "a4", false) && typed(1) == NULL &&
              g_app.events[g_app.nevents - 1].which_kind ==
              PNUT_UI_EVENT_TEXT_TAG;
}

static void order_full(void)
{
  int i;

  g_seen[1] = is_told(3, CHOSEN, GAME_NONE, 23) && board()->asked != 0;
  type("b");
  key(KEYMAP_ENTER, true);
  type("c");
  for (i = 0; i < 9; i++)
    {
      tap_square(30 + i);
    }
}

static void order_waits(void)
{
  g_seen[2] = board()->nwaiting == TPL_BOARD_ACTS && told(4) == NULL &&
              board()->waiting[0].kind == TPL_BOARD_SUBMIT &&
              board()->waiting[1].kind == TPL_BOARD_LIVE &&
              board()->waiting[9].square == 38;
}

static void test_line_order(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 300, order_make },
    { 340, answer_kept },
    { 380, answer_kept },
    { 420, answer_kept },
    { 460, order_look },
    { 480, answer_kept },
    { 520, order_full },
    { 560, order_waits },
    { 600, NULL },
  };

  int i;

  run(steps, 12);
  for (i = 0; i < 3; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_line_clear
 *
 * Description:
 *   The right softkey, by its key and by a tap, and Alt and Backspace let go
 *   at once, delete all that is typed, told as an empty text, and are not
 *   Back; with nothing typed the softkey is Back again, and Backspace
 *   deletes nothing and is no Back.  Find held with Q is Back, the text
 *   kept.  Alt and Backspace held goes Home.
 ****************************************************************************/

static int g_backs;

static void clear_type(void)
{
  FAR const pnut_ui_input_t *in;

  g_backs = app_inputs(&g_app, 0, PNUT_UI_INPUT_ACTION_BACK, &in);
  mark();
  type("c");
}

static void clear_softkey(void)
{
  g_seen[0] = shows(UI_T_CLEAR);
  key(KEYMAP_F3, true);
}

static void clear_tap(void)
{
  g_seen[1] = is_typed(1, "", false) && strcmp(chip(), "") == 0 &&
              shows(UI_T_BACK);
  clear_type();
  g_seen[2] = g_backs == 0;
}

static void clear_tapped(void)
{
  tap(210, 305);
}

static void clear_chord(void)
{
  g_seen[3] = is_typed(1, "", false) && strcmp(chip(), "") == 0;
  clear_type();
  g_seen[4] = g_backs == 0;
}

static void clear_back(void)
{
  g_seen[5] = is_typed(1, "", false) && strcmp(chip(), "") == 0;
  key(KEYMAP_BACKSPACE, true);    /* Nothing to delete */
  g_seen[6] = typed(2) == NULL && told(0) == NULL;
  key(KEYMAP_F3, true);
}

static void clear_find(void)
{
  g_seen[7] = told(0) != NULL && told(1) == NULL &&
              told(0)->action == PNUT_UI_INPUT_ACTION_BACK;
  answer(0);
  clear_type();
}

static void clear_find_q(void)
{
  g_seen[8] = g_backs == 1;
  find_key('q');
}

static void clear_hold(void)
{
  g_seen[9] = told(0) != NULL &&
              told(0)->action == PNUT_UI_INPUT_ACTION_BACK &&
              strcmp(chip(), "c|") == 0;
  input_key(&g_input, KEYMAP_ALT, true, true);
  input_key(&g_input, KEYMAP_BACKSPACE, true, true);
}

static void clear_home(void)
{
  g_seen[10] = ui_top(&g_ui)->cls == &g_scr_home;
  input_key(&g_input, KEYMAP_BACKSPACE, true, false);
  input_key(&g_input, KEYMAP_ALT, true, false);
}

static void test_line_clear(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 300, clear_type },
    { 340, answer_kept },
    { 380, clear_softkey },
    { 420, answer_kept },
    { 460, clear_tap },
    { 500, answer_kept },
    { 540, clear_tapped },
    { 580, answer_kept },
    { 620, clear_chord },
    { 660, answer_kept },
    { 700, clear_key },
    { 740, answer_kept },
    { 780, clear_back },
    { 820, clear_find },
    { 860, answer_kept },
    { 900, clear_find_q },
    { 940, clear_hold },
    { 1540, clear_home },
    { 1600, NULL },
  };

  int i;

  run(steps, 22);
  for (i = 0; i < 11; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_line_cursor
 *
 * Description:
 *   Space shows the cursor, told, once however long it is held; the keys
 *   then steer: D steps, an option's letter chooses nothing, Enter chooses
 *   the square, though something is typed, which stays, without its caret.
 *   The middle softkey submits it all the same.  Space hides the cursor and
 *   the keys type again; so does a tap on a square.  Find held with D shows
 *   it too.  With nothing typed, Enter is the app's own action.
 ****************************************************************************/

static void cursor_type(void)
{
  type("c");
}

static void cursor_space(void)
{
  mark();
  input_key(&g_input, ' ', false, true);
}

static void cursor_keys(void)
{
  g_seen[0] = board()->shown && g_app.nevents == g_from + 1 &&
              cursor_last()->square == 1 && strcmp(chip(), "c") == 0;
  input_key(&g_input, ' ', false, false);
  mark();
  key('d', false);
  key('u', false);
  key('c', false);
  key('s', false);
  key(KEYMAP_ENTER, true);
}

static void cursor_chosen(void)
{
  g_seen[1] = is_told(0, CHOSEN, GAME_NONE, 9) && told(1) == NULL &&
              typed(0) == NULL && cursor_last()->square == 10 &&
              shows(UI_T_CLEAR);
  save("app-board-typed-cursor");
  answer(board()->asked);
  key(KEYMAP_F2, true);
}

static void cursor_submitted(void)
{
  g_seen[2] = is_typed(0, "c", true) && told(1) == NULL;
  answer_clear();
}

static void cursor_hide(void)
{
  g_seen[3] = strcmp(chip(), "") == 0 && board()->shown;
  mark();
  key(' ', false);
  type("d");
}

static void cursor_hidden(void)
{
  g_seen[4] = !board()->shown && cursor_last()->square == 0 &&
              is_typed(0, "d", false) && strcmp(chip(), "d|") == 0;
  answer_clear();
  mark();
  find_key('d');
  key('d', false);
}

static void cursor_found(void)
{
  g_seen[5] = board()->shown && cursor_last()->square == 11 &&
              g_cursors == 2 && typed(0) == NULL;
  tap_square(40);
  type("e");
}

static void cursor_tapped(void)
{
  g_seen[6] = !board()->shown && is_told(0, CHOSEN, GAME_NONE, 40) &&
              strcmp(chip(), "e|") == 0;
  answer_kept();
}

static void cursor_enter(void)
{
  g_seen[7] = is_typed(0, "e", false) && strcmp(chip(), "") == 0;
  key(KEYMAP_ENTER, true);
}

static void cursor_action(void)
{
  FAR const pnut_ui_input_t *in;

  g_seen[8] = app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_MIDDLE,
                         &in) == 1 && in->square == 0 && typed(1) == NULL;
}

static void test_line_cursor(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 300, cursor_type },
    { 340, answer_kept },
    { 380, cursor_space },
    { 1280, cursor_keys },
    { 1900, cursor_chosen },
    { 1940, cursor_submitted },
    { 1980, cursor_hide },
    { 2020, cursor_hidden },
    { 2060, cursor_found },
    { 2100, cursor_tapped },
    { 2140, answer_clear },
    { 2180, cursor_enter },
    { 2220, cursor_action },
    { 2300, NULL },
  };

  int i;

  run(steps, 17);
  for (i = 0; i < 9; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_line_space
 *
 * Description:
 *   Space held hides the cursor once: its repeats do not bring it back, nor
 *   the keys from the line.  Pressed twice at once, before the keys have
 *   changed hands, it shows the cursor and hides it.
 ****************************************************************************/

static void space_show(void)
{
  key(' ', false);
}

static void space_hold(void)
{
  g_seen[0] = board()->shown;
  mark();
  input_key(&g_input, ' ', false, true);
}

static void space_held(void)
{
  g_seen[1] = !board()->shown && cursor_last()->square == 0 &&
              g_app.nevents == g_from + 1 && ui_top(&g_ui)->typing;
  input_key(&g_input, ' ', false, false);
  mark();
  key(' ', false);
  key(' ', false);
}

static void space_twice(void)
{
  g_seen[2] = !board()->shown && cursor_last()->square == 0 &&
              ui_top(&g_ui)->typing;
}

static void test_line_space(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 300, space_show },
    { 340, space_hold },
    { 1200, space_held },
    { 1240, space_twice },
    { 1300, NULL },
  };

  int i;

  run(steps, 8);
  for (i = 0; i < 3; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_line_waiting
 *
 * Description:
 *   An app that never answers what is typed: "Waiting for" after its time,
 *   as for a square; the text that waited is dropped.  It answers, and the
 *   board is back with all that was typed; the next key tells it whole.
 ****************************************************************************/

static void waits_type(void)
{
  type("c3");
}

static void waits_not_yet(void)
{
  g_seen[0] = !waiting_up() && board()->nwaiting == 1;
}

static void waits_up(void)
{
  g_seen[1] = waiting_up();
  answer(typed(0)->serial);
}

static void waits_gone(void)
{
  g_seen[2] = !waiting_up() && typed(1) == NULL && board()->asked == 0 &&
              strcmp(chip(), "c3|") == 0 && ui_top(&g_ui)->typing;
  type("-");
}

static void waits_next(void)
{
  g_seen[3] = is_typed(1, "c3-", false);
}

static void test_line_waiting(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 300, waits_type },
    { 750, waits_not_yet },
    { 900, waits_up },
    { 1000, waits_gone },
    { 1040, waits_next },
    { 1100, NULL },
  };

  int i;

  ui_times_default(&g_times);
  g_times.busy = 500;
  run(steps, 9);
  for (i = 0; i < 4; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_line_sheet
 *
 * Description:
 *   A sheet that answers the text submitted (a piece to promote to): the
 *   answer owed ends, though the sheet names no serial, and what waits is
 *   dropped; the sheet's keys are its own, none typed under it, though a
 *   board that names the text's serial takes what was submitted off
 *   meanwhile, and one that names none takes nothing.  Closed, the line has
 *   the keys again, and what was typed since; the same board come late,
 *   once that is told, takes nothing of it.
 ****************************************************************************/

static void sheet_submit(void)
{
  type("e8");
  key(KEYMAP_ENTER, true);
}

static void sheet_show(void)
{
  FAR pnut_ui_show_request_t *in = &g_show;

  type("a");
  memset(in, 0, sizeof(*in));
  in->screen = SHEET;
  in->sheet  = true;
  in->which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  strcpy(in->content.confirm.question, "A king?");
  app_send_show(&g_app, in);
}

/* The text submitted taken off, by its serial or by none */

static void sheet_clear(uint32_t serial)
{
  FAR pnut_ui_update_request_t *out = update_begin();

  game_board(&g_game, &out->change.board, serial);
  out->change.board.clear = true;
  app_send_update(&g_app, out);
}

static void sheet_type(void)
{
  g_seen[0] = is_typed(1, "e8", true) && board()->asked == 0 &&
              board()->nwaiting == 0 && !ui_top(&g_ui)->typing;
  sheet_clear(0);
}

static void sheet_named(void)
{
  g_seen[4] = strcmp(chip(), "e8a|") == 0;
  sheet_clear(typed(1)->serial);
}

static void sheet_close(void)
{
  type("b");
  g_seen[1] = strcmp(chip(), "a|") == 0 && typed(2) == NULL &&
              !ui_top(&g_ui)->typing;
  key(KEYMAP_ENTER, true);
}

static void sheet_played(void)
{
  g_seen[2] = told(0) != NULL &&
              told(0)->action == PNUT_UI_INPUT_ACTION_CONFIRMED &&
              ui_top(&g_ui)->typing && ui_top(&g_ui)->board;
  type("3");
}

static void sheet_left(void)
{
  g_seen[3] = strcmp(chip(), "a3|") == 0 && is_typed(2, "a3", false);
  sheet_clear(typed(1)->serial);
}

static void sheet_late(void)
{
  g_seen[5] = strcmp(chip(), "a3|") == 0 && board()->asked != 0;
}

static void test_line_sheet(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 300, sheet_submit },
    { 340, answer_kept },
    { 380, sheet_show },
    { 440, sheet_type },
    { 470, sheet_named },
    { 500, sheet_close },
    { 560, sheet_played },
    { 620, sheet_left },
    { 680, sheet_late },
    { 760, NULL },
  };

  int i;

  run(steps, 13);
  for (i = 0; i < 6; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_line_permission
 *
 * Description:
 *   A permission's sheet over the board (RFC 0019): with nothing typed in
 *   the line, though that has the keys, it comes at once, and takes them:
 *   none of its letters is typed, and N answers it.  While the line holds
 *   text it waits, and comes once the text is off the line.  Answered, the
 *   line has the keys again.
 ****************************************************************************/

static void perm_asked(FAR struct pnut_ui_client_s *client, int status,
                       FAR const pnut_ui_ask_reply_t *out,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  g_seen[0] = status == PNUT_STATUS_OK && out != NULL && out->coming;
}

static void perm_ask_internet(void)
{
  pnut_ui_ask_request_t in;

  memset(&in, 0, sizeof(in));
  in.kind = PERM_INTERNET;
  g_seen[0] = false;
  assert_int_equal(pnut_ui_ask(&g_app.client, &in, 3000, perm_asked, NULL),
                   0);
}

static bool perm_has_keys(void)
{
  return ui_top(&g_ui)->typing && ui_top(&g_ui)->board;
}

static void perm_empty(void)
{
  g_seen[1] = g_seen[0] && ui_options_open(&g_ui) && perm_has_keys() &&
              shows("Games wants to use the internet for:");
  save("board-line-permission");
}

static void perm_letters(void)
{
  type("gn");
}

static void perm_answered(void)
{
  g_seen[2] = !ui_options_open(&g_ui) && perm_has_keys() &&
              strcmp(chip(), "") == 0 && typed(0) == NULL &&
              perm_answer(&g_ui.perm, FAKE_NOTES, PERM_INTERNET) ==
              PERM_DENIED;
  perm_set(&g_ui.perm, FAKE_NOTES, PERM_INTERNET, PERM_ASK, NULL);
  type("e8");
  perm_ask_internet();
}

static void perm_waits(void)
{
  g_seen[3] = g_seen[0] && !ui_options_open(&g_ui) &&
              strcmp(chip(), "e8|") == 0;
  key(KEYMAP_BACKSPACE, true);
}

static void perm_still(void)
{
  g_seen[4] = !ui_options_open(&g_ui) && strcmp(chip(), "e|") == 0;
  key(KEYMAP_BACKSPACE, true);
}

static void perm_comes(void)
{
  g_seen[5] = ui_options_open(&g_ui) && perm_has_keys() &&
              strcmp(chip(), "") == 0;
}

static void test_line_permission(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 400, perm_ask_internet },
    { 700, perm_empty },
    { 3000, perm_letters },
    { 3200, perm_answered },
    { 3500, perm_waits },
    { 3700, perm_still },
    { 3900, perm_comes },
    { 4000, NULL },
  };

  int i;

  g_question_armed = 50;
  run(steps, 11);
  for (i = 0; i < 6; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_line_views
 *
 * Description:
 *   The header's menu of views over the board: its keys are its own.
 *   Closed, the line has them again, as a Board's with nothing typed in it.
 ****************************************************************************/

static void views_show(void)
{
  FAR pnut_ui_show_request_t *in = show_begin();

  g_game.notation = true;
  game_board(&g_game, &in->content.board, 0);
  in->has_views = true;
  in->views.views_count = 2;
  in->views.views[0].id = 1;
  strcpy(in->views.views[0].label, "Board");
  in->views.views[1].id = 2;
  strcpy(in->views.views[1].label, "Moves");
  in->views.view = 1;
  app_send_show(&g_app, in);
  mark();
}

static void views_open(void)
{
  key(KEYMAP_F1, true);
  key('v', false);
  g_seen[0] = ((FAR struct app_scr_s *)
               ui_top(&g_ui)->state)->menu.box != NULL;
  key('c', false);
}

static void views_close(void)
{
  g_seen[1] = strcmp(chip(), "") == 0 && !ui_top(&g_ui)->typing;
  key(KEYMAP_F3, true);
  g_seen[3] = ui_top(&g_ui)->board && ui_top(&g_ui)->idle;
  key('c', false);
  key(' ', false);
}

static void views_look(void)
{
  g_seen[2] = is_typed(0, "c", false) && board()->shown;
}

static void test_line_views(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, views_show },
    { 300, views_open },
    { 400, views_close },
    { 500, views_look },
    { 600, NULL },
  };

  int i;

  run(steps, 7);
  for (i = 0; i < 4; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_line_shown
 *
 * Description:
 *   The same screen shown again keeps what is typed, and answers the text
 *   told when it names it, the next going after it; it takes the text off
 *   when it says so.  Another screen of the app's keeps nothing.
 ****************************************************************************/

static bool g_clear;
static uint32_t g_screen;

static void shown_again(void)
{
  FAR pnut_ui_show_request_t *in = show_begin();

  game_board(&g_game, &in->content.board, board()->asked);
  in->screen = g_screen;
  in->content.board.clear = g_clear;
  app_send_show(&g_app, in);
}

static void shown_type(void)
{
  type("c3");
  shown_again();
}

static void shown_kept(void)
{
  g_seen[0] = strcmp(chip(), "c3|") == 0 && is_typed(1, "c3", false) &&
              ui_top(&g_ui)->typing && ui_top(&g_ui)->board;
  g_clear = true;
  type("-");
  shown_again();
}

static void shown_cleared(void)
{
  g_seen[1] = strcmp(chip(), "-|") == 0 && is_typed(2, "-", false);
  g_clear  = false;
  g_screen = OTHER;
  shown_again();
}

static void shown_other(void)
{
  g_seen[2] = strcmp(chip(), "") == 0 && shows(UI_T_BACK) &&
              board()->asked == 0 && ui_top(&g_ui)->typing;
}

static void test_line_shown(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 300, shown_type },
    { 400, shown_kept },
    { 500, shown_cleared },
    { 600, shown_other },
    { 700, NULL },
  };

  int i;

  g_clear  = false;
  g_screen = BOARD;
  run(steps, 8);
  for (i = 0; i < 3; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_line_home
 *
 * Description:
 *   Home with a move half typed, and the app opened again: its board, shown
 *   anew, has an empty line, which takes the keys from its start.
 ****************************************************************************/

static void home_type(void)
{
  type("d4");
}

static void home_hold(void)
{
  input_key(&g_input, KEYMAP_ALT, true, true);
  input_key(&g_input, KEYMAP_BACKSPACE, true, true);
}

static void home_let_go(void)
{
  input_key(&g_input, KEYMAP_BACKSPACE, true, false);
  input_key(&g_input, KEYMAP_ALT, true, false);
}

static void home_open(void)
{
  g_seen[0] = ui_top(&g_ui)->cls == &g_scr_home &&
              app_events_of(&g_app, PNUT_UI_EVENT_HIDDEN_TAG) == 1;
  assert_int_equal(host_start(&g_ui.host, FAKE_NOTES), 0);
}

static void home_show(void)
{
  g_seen[1] = app_events_of(&g_app, PNUT_UI_EVENT_SHOWN_TAG) == 1;
  show_line();
}

static void home_look(void)
{
  g_seen[2] = strcmp(chip(), "") == 0 && ui_top(&g_ui)->typing;
  type("c");
}

static void home_typed(void)
{
  g_seen[3] = is_typed(0, "c", false);
}

static void test_line_home(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 300, home_type },
    { 340, play },
    { 380, play },
    { 420, home_hold },
    { 1600, home_let_go },
    { 1700, home_open },
    { 1800, home_show },
    { 1900, home_look },
    { 1950, home_typed },
    { 2050, NULL },
  };

  int i;

  run(steps, 13);
  for (i = 0; i < 4; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_line_none
 *
 * Description:
 *   A board that takes no typed moves any more (the game is over): what was
 *   typed goes, waiting or not, the letters choose options again, and Space
 *   still shows the cursor.  With the line, the options' letters work in
 *   their menu alone.  With no action of the app's, the middle softkey reads
 *   nothing, OK while something is typed, and Select with the cursor shown.
 ****************************************************************************/

static int chosen(void)
{
  FAR const pnut_ui_input_t *in;

  return app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN,
                    &in);
}

static void none_menu(void)
{
  g_seen[0] = !shows(UI_T_SELECT) && !shows(UI_T_OK);
  key('u', false);
  g_seen[1] = chosen() == 0 && !ui_options_open(&g_ui);
  key(KEYMAP_F1, true);
  key('u', false);
}

static void none_labels(void)
{
  g_seen[2] = chosen() == 1 && !ui_options_open(&g_ui);
  key(' ', false);
}

static void none_type(void)
{
  g_seen[3] = shows(UI_T_SELECT) && !shows(UI_T_OK);
  key(' ', false);
  type("c");
}

static void none_typed(void)
{
  g_seen[4] = shows(UI_T_OK) && !shows(UI_T_SELECT);
  type("3");
}

static void none_over(void)
{
  g_accept = "";
  answer_kept();
}

static void none_look(void)
{
  g_seen[5] = strcmp(chip(), "") == 0 && typed(1) == NULL &&
              board()->nwaiting == 0 && !ui_top(&g_ui)->typing &&
              shows(UI_T_BACK);
  key(' ', false);
  key('u', false);
}

static void none_chosen(void)
{
  g_seen[6] = chosen() == 2 && board()->shown;
}

static void test_line_none(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 300, none_menu },
    { 400, none_labels },
    { 440, none_type },
    { 480, none_typed },
    { 520, none_over },
    { 600, none_look },
    { 700, none_chosen },
    { 800, NULL },
  };

  int i;

  g_middle = "";
  run(steps, 11);
  for (i = 0; i < 7; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_line_sheet_back
 *
 * Description:
 *   Backspace closes the options and a question over the line, as it goes
 *   back where nothing is typed; held on, it takes nothing off the line
 *   beneath, until it is let go and pressed again.
 ****************************************************************************/

static void sheet_open(void)
{
  key(KEYMAP_F1, true);
}

static void sheet_back(void)
{
  g_seen[0] = ui_options_open(&g_ui);
  key(KEYMAP_BACKSPACE, true);
  g_seen[1] = !ui_options_open(&g_ui) && perm_has_keys() && chosen() == 0;
  type("e8");
}

static void sheet_typed(void)
{
  g_seen[2] = strcmp(chip(), "e8|") == 0;
  key(KEYMAP_F1, true);
  g_seen[3] = ui_options_open(&g_ui);
  input_key(&g_input, KEYMAP_BACKSPACE, true, true);
}

static void sheet_held(void)
{
  g_seen[4] = !ui_options_open(&g_ui) && strcmp(chip(), "e8|") == 0;
  input_key(&g_input, KEYMAP_BACKSPACE, true, false);
  key(KEYMAP_BACKSPACE, true);
  g_seen[5] = strcmp(chip(), "e|") == 0;
}

static void sheet_asked(void)
{
  g_seen[1] = g_seen[0] && ui_options_open(&g_ui);
  key(KEYMAP_BACKSPACE, true);
  g_seen[2] = !ui_options_open(&g_ui) && perm_has_keys() &&
              perm_answer(&g_ui.perm, FAKE_NOTES, PERM_INTERNET) == PERM_ASK;
}

static void test_line_sheet_back(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 400, sheet_open },
    { 600, sheet_back },
    { 800, sheet_typed },
    { 1600, sheet_held },
    { 1700, NULL },
  };

  static const struct step_s question[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 400, perm_ask_internet },
    { 3000, sheet_asked },
    { 3100, NULL },
  };

  int i;

  run(steps, 8);
  for (i = 0; i < 6; i++)
    {
      assert_true(g_seen[i]);
    }

  memset(g_seen, 0, sizeof(g_seen));
  g_question_armed = 50;
  run(question, 6);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
}

/****************************************************************************
 * Name: test_line_hand
 *
 * Description:
 *   A text is by hand as the key that made it was, though it waited and no
 *   key is in hand as it is told: typed from the developer's shell it is
 *   not, and submitted by a person's Enter it is.
 ****************************************************************************/

static void hand_type(void)
{
  key_injected('c', false);
  key_injected('d', false);
  key(KEYMAP_ENTER, true);
}

static void hand_look(void)
{
  g_seen[0] = is_typed(0, "c", false) && !typed(0)->by_hand &&
              is_typed(1, "cd", true) && typed(1)->by_hand;
}

static void test_line_hand(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 300, hand_type },
    { 340, answer_kept },
    { 400, hand_look },
    { 500, NULL },
  };

  run(steps, 7);
  assert_true(g_seen[0]);
}

/****************************************************************************
 * Name: test_line_off
 *
 * Description:
 *   The app's action turned off: Enter submits nothing.  Turned on again,
 *   it does.
 ****************************************************************************/

static void off_set(bool off)
{
  FAR pnut_ui_update_request_t *out = update_begin();

  out->which_change = PNUT_UI_UPDATE_REQUEST_MIDDLE_TAG;
  strcpy(out->change.middle.label, "Move");
  out->change.middle.off = off;
  app_send_update(&g_app, out);
}

static void off_type(void)
{
  type("c");
  off_set(true);
}

static void off_enter(void)
{
  key(KEYMAP_ENTER, true);
  off_set(false);
}

static void off_on(void)
{
  g_seen[0] = typed(1) == NULL && told(0) == NULL;
  key(KEYMAP_ENTER, true);
}

static void off_look(void)
{
  g_seen[1] = is_typed(1, "c", true);
}

static void test_line_off(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 300, off_type },
    { 340, answer_kept },
    { 400, off_enter },
    { 440, off_on },
    { 480, off_look },
    { 500, NULL },
  };

  run(steps, 9);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
}

/****************************************************************************
 * Name: test_line_look
 *
 * Description:
 *   As long a text as there is, of the widest letters, beside long words
 *   on an inverted line, for the other side's turn: what is typed whole, the
 *   other way round than the line; the words at the right whole, those at
 *   the left cut to what is left; nothing over another.
 ****************************************************************************/

static void look_type(void)
{
  type("QMWNHWMQWMHNQW-A");
}

static void look_answer(void)
{
  FAR pnut_ui_update_request_t *out = update_begin();

  game_board(&g_game, &out->change.board, board()->asked);
  strcpy(out->change.board.accept, g_accept);
  out->change.board.line.inverted = true;
  strcpy(out->change.board.line.left, "five jumps in all");
  strcpy(out->change.board.line.right, "their move");
  app_send_update(&g_app, out);
}

static void look_look(void)
{
  FAR struct tpl_board_s *b = board();
  lv_area_t chip_at;
  lv_area_t left;
  lv_area_t right;

  lv_obj_update_layout(b->line);
  lv_obj_get_coords(b->chip, &chip_at);
  lv_obj_get_coords(b->left, &left);
  lv_obj_get_coords(b->right, &right);
  g_seen[0] = strcmp(chip(), "QMWNHWMQWMHNQW-A|") == 0;
  g_seen[1] = chip_at.x1 == 8 && lv_area_get_width(&chip_at) <= 104 &&
              chip_at.x2 < left.x1 && left.x2 < right.x1 &&
              right.x2 <= 240 - 8;
  save("app-board-typed-inverted");
}

static void test_line_look(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 300, look_type },
    { 400, look_answer },
    { 1000, look_look },
    { 1100, NULL },
  };

  g_accept = "AHMNQW-";
  run(steps, 7);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
}

/****************************************************************************
 * Name: test_line_refused
 *
 * Description:
 *   MALFORMED: characters named that are no visible ASCII ones, a space
 *   and Delete's among them.  An Update refused answers nothing.
 ****************************************************************************/

static void refused_update(void)
{
  g_accept = "abc 123";
  answer_kept();
}

static void refused_look(void)
{
  g_seen[0] = board()->asked != 0 && strcmp(board()->accept, "abc") == 0;
}

static void refused_type(void)
{
  type("a");
}

static void test_line_refused(void **state)
{
  static FAR const char * const bad[] =
  {
    "abc\xc3\xa9", "abc\x7f", "abc\x1f"
  };

  static const struct step_s show[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 260, NULL },
  };

  static const struct step_s update[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_line },
    { 240, refused_type },
    { 280, refused_update },
    { 320, refused_look },
    { 340, NULL },
  };

  size_t i;

  for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
    {
      g_accept = bad[i];
      run(show, 4);
      assert_int_equal(g_app.status, PNUT_STATUS_INVALID);
      assert_int_equal(g_app.code, PNUT_UI_ERROR_CODE_MALFORMED);
    }

  g_accept = "abc";
  run(update, 7);
  assert_int_equal(g_app.status, PNUT_STATUS_INVALID);
  assert_int_equal(g_app.code, PNUT_UI_ERROR_CODE_MALFORMED);
  assert_true(g_seen[0]);
}

static int setup(void **state)
{
  g_accept = NULL;
  g_max = 0;
  return board_setup(state);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_line_ambiguous, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_wrong, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_keys, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_full, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_centre, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_slow, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_mended, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_taken, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_order, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_clear, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_cursor, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_space, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_waiting, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_sheet, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_permission, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_views, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_shown, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_home, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_none, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_sheet_back, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_hand, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_off, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_look, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_line_refused, setup, fake_teardown),
  };

  return cmocka_run_group_tests_name("ui_board_line", tests, NULL, NULL);
}
