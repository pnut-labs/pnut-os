/****************************************************************************
 * pnut-os/tests/unit/test_ui_board.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Board template (tpl_board.c), catalogue level 7, shown by made-up
 * apps of three kinds: draughts, whose pieces are moved, reversi, whose
 * stones are placed (fake_games.h), and a puzzle's lamps on 6 by 5; each
 * with pictures of its own (pictures/).  What it draws: the pictures, every
 * mark on both kinds of square, the labels, the line, a board turned.  What
 * it tells: a square chosen, a move by two taps, by a drag or with the
 * cursor, one at a time by serial, the others waiting; when those are
 * dropped; "Waiting for".  What it draws again: only the squares that
 * changed.  The pictures go to SCREENS_DIR.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"
#include "fake_games.h"

#include "apptpl.h"
#include "blocks.h"
#include "keymap.h"
#include "squares.h"
#include "text.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define BOARD     7               /* The Board's screen id */
#define SHEET     8
#define OTHER     9
#define OPT_UNDO  1
#define OPT_NEW   2
#define AREA_Y    44

#define DOT       " \xc2\xb7 "
#define CHOSEN    PNUT_UI_INPUT_ACTION_SQUARE_CHOSEN
#define MOVED     PNUT_UI_INPUT_ACTION_PIECE_MOVED
#define CURSOR    PNUT_UI_INPUT_ACTION_CURSOR_MOVED

/* The squares, from 0, by their names on a board of 8 by 8 whose rows are
 * 8 to 1 from the top
 */

#define SQ(name)  ((8 - ((name)[1] - '0')) * 8 + (name)[0] - 'a')

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_templates[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_BOARD,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST
};

static bool g_seen[16];
static struct game_s g_game;
static int g_from;                /* The first event not looked at */
static int g_played;              /* The first the app has not taken */
static pnut_ui_show_request_t g_show;
static pnut_ui_update_request_t g_update;
static FAR const char *g_middle;
static uint16_t g_credit;
static char g_folder[96];         /* The app's own files' */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The app's manifest, with its three sets of pictures, and their files,
 * those the build made of pictures/
 */

static void install(void)
{
  static FAR const char * const names[] =
  {
    "men", "stones", "lamps"
  };

  static FAR const char * const files[] =
  {
    "draughts.pic", "reversi.pic", "lamps.pic"
  };

  static FAR const char * const letters[] =
  {
    "wWbB", "LD", "xX"
  };

  static const uint32_t sizes[] =
  {
    22, 20, 18
  };

  static pnut_app_manifest_t m;
  uint8_t buf[512];
  pb_ostream_t out = pb_ostream_from_buffer(buf, sizeof(buf));
  char cmd[512];
  char path[160];
  FILE *f;
  int i;

  memset(&m, 0, sizeof(m));
  strcpy(m.icon, "twofold");
  strcpy(m.name, "Games");
  m.templates_count = sizeof(g_templates) / sizeof(g_templates[0]);
  for (i = 0; i < m.templates_count; i++)
    {
      m.templates[i] = g_templates[i];
    }

  m.pictures_count = 3;
  for (i = 0; i < 3; i++)
    {
      strcpy(m.pictures[i].name, names[i]);
      strcpy(m.pictures[i].file, files[i]);
      strcpy(m.pictures[i].letters, letters[i]);
      m.pictures[i].size = sizes[i];
    }

  assert_true(pb_encode(&out, PNUT_APP_MANIFEST_FIELDS, &m));
  snprintf(path, sizeof(path), "%s/%s.manifest", g_apps, FAKE_NOTES);
  f = fopen(path, "wb");
  assert_non_null(f);
  assert_int_equal(fwrite(buf, 1, out.bytes_written, f), out.bytes_written);
  fclose(f);

  snprintf(g_folder, sizeof(g_folder), "%s/files", g_dir);
  snprintf(cmd, sizeof(cmd), "mkdir -p %s/%s && cp %s/*.pic %s/%s/",
           g_folder, FAKE_NOTES, PICTURES_DIR, g_folder, FAKE_NOTES);
  assert_int_equal(system(cmd), 0);
  g_files = g_folder;
}

static FAR struct tpl_board_s *board(void)
{
  return &((FAR struct app_scr_s *)ui_top(&g_ui)->state)->t.board;
}

static bool shown_in(FAR lv_obj_t *obj, FAR const char *text)
{
  uint32_t i;

  if (obj == NULL || lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN))
    {
      return false;
    }

  if (lv_obj_check_type(obj, &lv_label_class) &&
      strcmp(lv_label_get_text(obj), text) == 0)
    {
      return true;
    }

  for (i = 0; i < lv_obj_get_child_count(obj); i++)
    {
      if (shown_in(lv_obj_get_child(obj, i), text))
        {
          return true;
        }
    }

  return false;
}

static bool shows(FAR const char *text)
{
  return shown_in(ui_top(&g_ui)->root, text);
}

/* The middle of a square on the screen */

static void square_at(int i, FAR int16_t *x, FAR int16_t *y)
{
  FAR struct squares_s *b = &board()->squares;

  *x = b->x + i % b->columns * b->side + b->side / 2;
  *y = AREA_Y + b->y + i / b->columns * b->side + b->side / 2;
}

static void tap_square(int i)
{
  int16_t x;
  int16_t y;

  square_at(i, &x, &y);
  tap(x, y);
}

static void drag(int from, int to)
{
  int16_t x0;
  int16_t y0;
  int16_t x1;
  int16_t y1;

  square_at(from, &x0, &y0);
  square_at(to, &x1, &y1);
  input_touch(&g_input, x0, y0, true);
  input_touch(&g_input, (x0 + x1) / 2, (y0 + y1) / 2, true);
  input_touch(&g_input, x1, y1, true);
  input_touch(&g_input, x1, y1, false);
}

static void connect_app(void)
{
  app_connect(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, NULL, g_credit);
}

static void mark(void)
{
  g_from = g_app.nevents;
}

/* The n-th event told since mark(), of those that are not the cursor's:
 * what it is, its squares by their numbers from 0, -1 for none
 */

static FAR const pnut_ui_input_t *told(int n)
{
  int i;

  for (i = g_from; i < g_app.nevents; i++)
    {
      if (g_app.events[i].which_kind == PNUT_UI_EVENT_INPUT_TAG &&
          g_app.events[i].kind.input.action != CURSOR && n-- == 0)
        {
          return &g_app.events[i].kind.input;
        }
    }

  return NULL;
}

static bool is_told(int n, int action, int from, int square)
{
  FAR const pnut_ui_input_t *in = told(n);

  return in != NULL && in->action == action && in->screen == BOARD &&
         (int)in->from - 1 == from && (int)in->square - 1 == square &&
         in->serial != 0;
}

/* A Show of the board, and an Update of it, of the game as it stands; and
 * of a board made by hand
 */

static FAR pnut_ui_show_request_t *show_begin(void)
{
  FAR pnut_ui_show_request_t *in = &g_show;

  memset(in, 0, sizeof(*in));
  in->screen = BOARD;
  strcpy(in->title, "You vs Rowan");
  strcpy(in->middle, g_middle);
  in->options_count = 2;
  in->options[0].id = OPT_UNDO;
  strcpy(in->options[0].label, "Undo");
  strcpy(in->options[0].letter, "u");
  in->options[1].id = OPT_NEW;
  strcpy(in->options[1].label, "New game");
  strcpy(in->options[1].letter, "n");
  in->has_tag = true;
  strcpy(in->tag.text, "7" DOT "white");
  in->which_content = PNUT_UI_SHOW_REQUEST_BOARD_TAG;
  return in;
}

static FAR pnut_ui_update_request_t *update_begin(void)
{
  FAR pnut_ui_update_request_t *in = &g_update;

  memset(in, 0, sizeof(*in));
  in->screen = BOARD;
  in->which_change = PNUT_UI_UPDATE_REQUEST_BOARD_TAG;
  return in;
}

static void show_game(void)
{
  FAR pnut_ui_show_request_t *in = show_begin();

  game_board(&g_game, &in->content.board, 0);
  g_played = g_app.nevents;
  app_send_show(&g_app, in);
}

/* The app takes the squares told since it last did, and answers each */

static void play(void)
{
  FAR const pnut_ui_input_t *in;
  FAR pnut_ui_update_request_t *out;

  for (; g_played < g_app.nevents; g_played++)
    {
      in = &g_app.events[g_played].kind.input;
      if (g_app.events[g_played].which_kind == PNUT_UI_EVENT_INPUT_TAG &&
          (in->action == CHOSEN || in->action == MOVED))
        {
          game_take(&g_game, in);
          out = update_begin();
          game_board(&g_game, &out->change.board, in->serial);
          app_send_update(&g_app, out);
        }
    }
}

/* The serial of the square told and not answered, 0 for none, or with no
 * board on screen; the square drawn picked up, from 0
 */

static uint32_t board_asked(void)
{
  return ui_top(&g_ui)->cls == &g_scr_app ? board()->asked : 0;
}

static int board_picked_up(void)
{
  int i;

  for (i = 0; i < board()->in.marks.size; i++)
    {
      if ((board()->in.marks.bytes[i] &
           PNUT_UI_BOARD_MARK_PICKED_UP) != 0)
        {
          return i;
        }
    }

  return GAME_NONE;
}

/* The board as it is, naming a serial, or none */

static void answer(uint32_t serial)
{
  FAR pnut_ui_update_request_t *out = update_begin();

  game_board(&g_game, &out->change.board, serial);
  app_send_update(&g_app, out);
}

/****************************************************************************
 * Name: test_board_draughts
 *
 * Description:
 *   A draughts app's board as it starts: squares of 28 px at the screen's
 *   right edge, the rows' numbers at their left, every other square shaded,
 *   the men the app ships; the line, the header's tag; the cursor on its
 *   first square; Options, Moves, Back.
 ****************************************************************************/

static void draughts_look(void)
{
  FAR struct tpl_board_s *b = board();

  g_seen[0] = b->squares.side == 28 && b->squares.x == 16 &&
              b->squares.y == 0 && b->squares.scale == 1 && b->shown &&
              b->cursor == 0;
  g_seen[1] = b->set != NULL && b->set->cells != NULL &&
              b->set->set.size == 22;
  g_seen[2] = shows("0 moves") && shows("your move") &&
              shows("7" DOT "white");
  g_seen[3] = shows(UI_T_OPTIONS) && shows("Moves") && shows(UI_T_BACK);
  save("app-board-draughts");
}

static void test_board_draughts(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_game },
    { 350, draughts_look },
    { 450, NULL },
  };

  int i;

  run(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  for (i = 0; i < 4; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_board_marks
 *
 * Description:
 *   Every mark on a plain and on a shaded square, without a piece, on a
 *   light one and on a dark one; two marks together, the triangles with the
 *   brackets in paper on them, the picked-up frame with the cursor on it;
 *   the bottom row's letters beside each.  A second board has the other
 *   kind of square picked up, and no letters left out.
 ****************************************************************************/

static void marks_board(FAR pnut_ui_board_t *b, int picked)
{
  static const uint8_t rows[8] =
  {
    PNUT_UI_BOARD_MARK_BOX,
    PNUT_UI_BOARD_MARK_TRIANGLES,
    PNUT_UI_BOARD_MARK_BRACKETS,
    PNUT_UI_BOARD_MARK_DASHED,
    PNUT_UI_BOARD_MARK_TRIANGLES | PNUT_UI_BOARD_MARK_BRACKETS,
    PNUT_UI_BOARD_MARK_BOX | PNUT_UI_BOARD_MARK_BRACKETS,
    0,
    0
  };

  static const uint8_t last[8] =
  {
    PNUT_UI_BOARD_MARK_BOX, PNUT_UI_BOARD_MARK_DASHED,
    PNUT_UI_BOARD_MARK_TRIANGLES, PNUT_UI_BOARD_MARK_BRACKETS,
    PNUT_UI_BOARD_MARK_DASHED, PNUT_UI_BOARD_MARK_BRACKETS,
    PNUT_UI_BOARD_MARK_BRACKETS, 0
  };

  int i;

  memset(b, 0, sizeof(*b));
  b->rows    = 8;
  b->columns = 8;
  b->shade   = PNUT_UI_BOARD_SHADE_SHADED;
  strcpy(b->pictures, "men");
  strcpy(b->squares, "..wwbbWB..wwbbWB..wwbbWB..wwbbWB..wwbbWB..wwbbWB"
                     "..wwbbWBwb..wwBb");
  strcpy(b->row_labels, "87654321");
  strcpy(b->column_labels, "abcdefgh");
  b->marks.size = 64;
  for (i = 0; i < 64; i++)
    {
      b->marks.bytes[i] = i < 56 ? rows[i / 8] : last[i - 56];
    }

  b->marks.bytes[picked] |= PNUT_UI_BOARD_MARK_PICKED_UP;
  b->has_line = true;
  strcpy(b->line.left, "Every mark, on both squares");
}

static void show_marks(void)
{
  FAR pnut_ui_show_request_t *in = show_begin();

  marks_board(&in->content.board, 50);
  in->focus = 53;
  app_send_show(&g_app, in);
}

static void marks_look(void)
{
  save("app-board-marks");
}

/* ... the one picked up a shaded square's, the cursor on it */

static void marks_other(void)
{
  FAR pnut_ui_show_request_t *in = show_begin();

  marks_board(&in->content.board, 53);
  in->focus = 54;
  app_send_show(&g_app, in);
}

static void marks_other_look(void)
{
  save("app-board-marks-picked");
}

static void test_board_marks(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_marks },
    { 350, marks_look },
    { 400, marks_other },
    { 500, marks_other_look },
    { 600, NULL },
  };

  run(steps, 7);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_board_turned
 *
 * Description:
 *   A board seen from the other side, as the app sends it, labels too: a at
 *   the right, 1 at the top.  The other side to play: the line inverted,
 *   its icon between two texts.  A long line cut, the words at its right
 *   whole.
 ****************************************************************************/

static void turn(FAR pnut_ui_board_t *b)
{
  int i;

  for (i = 0; i < 32; i++)
    {
      char c = b->squares[i];
      uint8_t m = b->marks.bytes[i];

      b->squares[i] = b->squares[63 - i];
      b->squares[63 - i] = c;
      b->marks.bytes[i] = b->marks.bytes[63 - i];
      b->marks.bytes[63 - i] = m;
    }

  strcpy(b->row_labels, "12345678");
  strcpy(b->column_labels, "hgfedcba");
}

static void show_turned(void)
{
  FAR pnut_ui_show_request_t *in = show_begin();
  FAR pnut_ui_board_t *b = &in->content.board;

  g_game.at[SQ("c3")] = '.';
  g_game.at[SQ("d4")] = 'w';
  g_game.at[SQ("h2")] = 'W';
  g_game.at[SQ("b8")] = 'B';
  g_game.from = SQ("c3");
  g_game.to   = SQ("d4");
  g_game.side = 'b';
  game_board(&g_game, b, 0);
  turn(b);
  strcpy(b->line.left, "5. c3-d4");
  strcpy(b->line.icon, "tick");
  strcpy(b->line.after, "delivered 10:52");
  strcpy(b->line.right, "their move");
  b->line.inverted = true;
  strcpy(in->tag.text, "5" DOT "black");
  strcpy(in->title, "Ridge hut");
  in->focus = 1;
  app_send_show(&g_app, in);
}

static void turned_hide(void)
{
  tap_square(0);                  /* The cursor hidden, nothing there */
}

static void turned_look(void)
{
  g_seen[0] = shows("5. c3-d4") && shows("delivered 10:52") &&
              shows("their move") && !board()->shown;
  save("app-board-turned");
}

static void turned_long(void)
{
  FAR pnut_ui_update_request_t *out = update_begin();
  FAR pnut_ui_board_t *b = &out->change.board;

  game_board(&g_game, b, board()->asked);
  turn(b);
  strcpy(b->line.left, "A line far too long for the room it has got");
  strcpy(b->line.icon, "tick");
  strcpy(b->line.after, "after it");
  strcpy(b->line.right, "their move");
  app_send_update(&g_app, out);
}

static void turned_long_look(void)
{
  FAR struct tpl_board_s *b = board();
  FAR const char *left = lv_label_get_text(b->left);

  g_seen[1] = strlen(left) > 20 &&
              strcmp(left + strlen(left) - 3, "\xe2\x80\xa6") == 0 &&
              shows("their move") &&
              lv_obj_get_x(b->left) + lv_obj_get_width(b->left) <=
              lv_obj_get_x(b->icon) &&
              lv_obj_get_x(b->icon) + 11 <= lv_obj_get_x(b->right);
}

static void test_board_turned(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_turned },
    { 300, turned_hide },
    { 900, turned_look },
    { 1000, turned_long },
    { 1100, turned_long_look },
    { 1200, NULL },
  };

  run(steps, 8);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
}

/****************************************************************************
 * Name: test_board_reversi
 *
 * Description:
 *   Another game on the same template: reversi, its stones placed.  Its
 *   squares come as chosen, never as moves; the app turns the stones and
 *   marks where the next may go.
 ****************************************************************************/

static void reversi_start(void)
{
  game_start(&g_game, true);
  show_game();
  mark();
}

static void reversi_place(void)
{
  tap_square(19);
}

static void reversi_nowhere(void)
{
  g_seen[0] = is_told(0, CHOSEN, GAME_NONE, 19) && g_game.at[27] == 'D';
  tap_square(0);                  /* No stone to turn there */
}

static void reversi_answer(void)
{
  g_seen[1] = is_told(1, CHOSEN, GAME_NONE, 0) && g_game.at[0] == '.' &&
              board()->asked == 0;
  tap_square(18);
}

static void reversi_look(void)
{
  g_seen[2] = is_told(2, CHOSEN, GAME_NONE, 18) && told(3) == NULL &&
              g_game.at[27] == 'L' && shows("2 moves");
  save("app-board-reversi");
}

static void test_board_reversi(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, reversi_start },
    { 300, reversi_place },
    { 350, play },
    { 400, reversi_nowhere },
    { 450, play },
    { 500, reversi_answer },
    { 550, play },
    { 1200, reversi_look },
    { 1300, NULL },
  };

  int i;

  run(steps, 11);
  for (i = 0; i < 3; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_board_lamps
 *
 * Description:
 *   A puzzle's lamps, 6 rows of 5: squares of 37 px in the middle of the
 *   screen, a frame round them, no labels; pictures of 18 px drawn twice as
 *   big.  An Update of 3 by 3 makes the squares 74 px, and the pictures 3
 *   times as big; the cursor, off it, goes to its first square.
 ****************************************************************************/

static void lamps(FAR pnut_ui_board_t *b, int rows, int columns)
{
  int i;

  memset(b, 0, sizeof(*b));
  b->rows    = rows;
  b->columns = columns;
  strcpy(b->pictures, "lamps");
  for (i = 0; i < rows * columns; i++)
    {
      b->squares[i] = i % 3 == 1 || i % 7 == 2 ? 'X' : 'x';
    }

  b->has_line = true;
  strcpy(b->line.left, "12 presses");
  strcpy(b->line.right, "11 to go");
}

static void show_lamps(void)
{
  FAR pnut_ui_show_request_t *in = show_begin();

  lamps(&in->content.board, 6, 5);
  in->content.board.marks.size = 14;
  in->content.board.marks.bytes[13] = PNUT_UI_BOARD_MARK_BRACKETS;
  in->focus = 18;
  strcpy(in->title, "Lamps");
  in->has_tag = false;
  g_middle = "";
  in->middle[0] = '\0';
  app_send_show(&g_app, in);
}

static void lamps_look(void)
{
  FAR struct squares_s *b = &board()->squares;

  g_seen[0] = b->side == 37 && b->x == 27 && b->y == 1 && b->scale == 1 &&
              board()->cursor == 17 && shows(UI_T_SELECT);
  save("app-board-6x5");
}

static void lamps_small(void)
{
  FAR pnut_ui_update_request_t *out = update_begin();

  lamps(&out->change.board, 3, 3);
  app_send_update(&g_app, out);
}

static void lamps_small_look(void)
{
  FAR struct squares_s *b = &board()->squares;

  g_seen[1] = b->side == 74 && b->x == 9 && b->scale == 2 &&
              board()->cursor == 0;
  save("app-board-3x3");
}

static void test_board_lamps(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_lamps },
    { 350, lamps_look },
    { 400, lamps_small },
    { 500, lamps_small_look },
    { 600, NULL },
  };

  run(steps, 7);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
}

/****************************************************************************
 * Name: test_board_taps
 *
 * Description:
 *   A piece tapped, then its square, before the app has answered the first:
 *   told one after the other, the first as a square chosen, the second,
 *   once the app marks the piece picked up, as one move from it.  A drag is
 *   the same move at once.  Picked up and let go on its own square, a
 *   square chosen again.  Another piece tapped: a move to it, which the app
 *   reads as another pick.
 ****************************************************************************/

static void taps_two(void)
{
  mark();
  tap_square(SQ("c3"));
  tap_square(SQ("d4"));
}

static void taps_waiting(void)
{
  g_seen[0] = is_told(0, CHOSEN, GAME_NONE, SQ("c3")) && told(1) == NULL &&
              board()->nwaiting == 1 && board()->asked == told(0)->serial;
}

static void taps_moving(void)
{
  g_seen[1] = is_told(1, MOVED, SQ("c3"), SQ("d4")) &&
              told(1)->serial != told(0)->serial && told(2) == NULL &&
              board()->nwaiting == 0;
}

static void taps_moved(void)
{
  g_seen[2] = g_game.at[SQ("d4")] == 'w' && g_game.at[SQ("c3")] == '.' &&
              board()->asked == 0 && shows("1 moves");
  g_game.side = 'w';
  mark();
  drag(SQ("e3"), SQ("f4"));
}

static void taps_dragged(void)
{
  g_seen[3] = is_told(0, MOVED, SQ("e3"), SQ("f4")) && told(1) == NULL &&
              g_game.at[SQ("f4")] == 'w';
  g_game.side = 'w';
  mark();
  tap_square(SQ("g3"));
}

static void taps_down(void)
{
  g_seen[4] = g_game.picked == SQ("g3") && shows("Cancel");
  tap_square(SQ("g3"));
}

static void taps_change(void)
{
  g_seen[5] = is_told(1, CHOSEN, GAME_NONE, SQ("g3")) &&
              g_game.picked == GAME_NONE && shows(UI_T_BACK);
  mark();
  tap_square(SQ("g3"));
  tap_square(SQ("a3"));
}

static void taps_changed(void)
{
  g_seen[6] = is_told(0, CHOSEN, GAME_NONE, SQ("g3")) &&
              is_told(1, MOVED, SQ("g3"), SQ("a3")) &&
              g_game.picked == SQ("a3");
}

static void test_board_taps(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_game },
    { 300, taps_two },
    { 350, taps_waiting },
    { 400, play },
    { 450, taps_moving },
    { 500, play },
    { 550, taps_moved },
    { 600, play },
    { 650, taps_dragged },
    { 700, play },
    { 750, taps_down },
    { 800, play },
    { 850, taps_change },
    { 900, play },
    { 950, play },
    { 1000, taps_changed },
    { 1100, NULL },
  };

  int i;

  run(steps, 19);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  for (i = 0; i < 7; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_board_run
 *
 * Description:
 *   A draughts run by three quick taps: the man, and the two squares it
 *   goes to, taking a piece each time.  Each jump comes as a move of its
 *   own, the second from the square the first ended on, as the app still
 *   marks the man picked up there.
 ****************************************************************************/

static void run_show(void)
{
  memset(g_game.at, '.', 64);
  g_game.at[SQ("a1")] = 'w';
  g_game.at[SQ("b2")] = 'b';
  g_game.at[SQ("d4")] = 'b';
  g_game.at[SQ("h8")] = 'b';
  show_game();
  mark();
}

static void run_taps(void)
{
  tap_square(SQ("a1"));
  tap_square(SQ("c3"));
  tap_square(SQ("e5"));
}

static void run_look(void)
{
  g_seen[0] = is_told(0, CHOSEN, GAME_NONE, SQ("a1")) &&
              is_told(1, MOVED, SQ("a1"), SQ("c3")) &&
              is_told(2, MOVED, SQ("c3"), SQ("e5")) && told(3) == NULL;
  g_seen[1] = g_game.at[SQ("e5")] == 'w' && g_game.at[SQ("b2")] == '.' &&
              g_game.at[SQ("d4")] == '.' && g_game.side == 'b' &&
              g_game.moves == 1;
}

static void test_board_run(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, run_show },
    { 300, run_taps },
    { 350, play },
    { 400, play },
    { 450, play },
    { 500, run_look },
    { 600, NULL },
  };

  run(steps, 9);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
}

/****************************************************************************
 * Name: test_board_cursor
 *
 * Description:
 *   W, A, S and D move the cursor a square, told each time, never past the
 *   edge, a held key on and on; Enter and E choose its square, paired as
 *   taps are.  A tap hides it, told as no square; the next steering key
 *   shows it on the square tapped.  Space does nothing, and with the cursor
 *   hidden Enter is the app's own action.
 ****************************************************************************/

static int g_cursors;

static FAR const pnut_ui_input_t *cursor_last(void)
{
  FAR const pnut_ui_input_t *in;

  g_cursors = app_inputs(&g_app, g_from, CURSOR, &in);
  return in;
}

static void cursor_edge(void)
{
  mark();
  key('w', false);
  key('a', false);
  key(' ', false);
}

static void cursor_right(void)
{
  g_seen[0] = cursor_last() == NULL && g_app.nevents == g_from;
  key('d', false);
  key('s', false);
}

static void cursor_moved(void)
{
  FAR const pnut_ui_input_t *in = cursor_last();

  g_seen[1] = g_cursors == 2 && in->square == 8 + 1 + 1 &&
              in->serial == 0 && board()->cursor == 9 && told(0) == NULL;
  mark();
  input_key(&g_input, 's', false, true);
}

static void cursor_held(void)
{
  input_key(&g_input, 's', false, false);
}

/* On b1, b7's file's last square; up to c3 by A and D and W, then chosen */

static void cursor_down(void)
{
  g_seen[2] = board()->cursor == 57 && cursor_last()->square == 58 &&
              g_cursors == 6;
  key('w', false);
  key('w', false);
  key('d', false);
  mark();
  key(KEYMAP_ENTER, true);
  key('w', false);
  key('d', false);
  key('e', false);
}

static void cursor_look(void)
{
  save("app-board-cursor");
}

static void cursor_chosen(void)
{
  g_seen[3] = is_told(0, CHOSEN, GAME_NONE, SQ("c3")) &&
              is_told(1, MOVED, SQ("c3"), SQ("d4")) && told(2) == NULL &&
              g_game.at[SQ("d4")] == 'w' && board()->shown;
  mark();
  tap_square(SQ("h4"));
}

static void cursor_hidden(void)
{
  g_seen[4] = !board()->shown && g_cursors >= 0 &&
              cursor_last()->square == 0 && g_cursors == 1;
  mark();
  key(KEYMAP_ENTER, true);
}

static void cursor_middle(void)
{
  g_seen[5] = told(0) != NULL && told(1) == NULL &&
              told(0)->action == PNUT_UI_INPUT_ACTION_MIDDLE &&
              told(0)->square == 0 && told(0)->serial == 0;
  mark();
  key('a', false);
}

static void cursor_again(void)
{
  g_seen[6] = board()->shown && cursor_last()->square == SQ("h4") + 1 &&
              g_cursors == 1;
  mark();
  key(KEYMAP_F2, true);
}

static void cursor_action(void)
{
  g_seen[7] = told(0) != NULL && told(1) == NULL &&
              told(0)->action == PNUT_UI_INPUT_ACTION_MIDDLE &&
              told(0)->square == SQ("h4") + 1;
}

static void test_board_cursor(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_game },
    { 300, cursor_edge },
    { 350, cursor_right },
    { 400, cursor_moved },
    { 1600, cursor_held },
    { 1650, cursor_down },
    { 1700, play },
    { 1710, cursor_look },
    { 1750, play },
    { 1800, cursor_chosen },
    { 1850, play },
    { 1900, cursor_hidden },
    { 1950, cursor_middle },
    { 2000, cursor_again },
    { 2050, cursor_action },
    { 2100, NULL },
  };

  int i;

  run(steps, 18);
  for (i = 0; i < 8; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_board_select
 *
 * Description:
 *   An app that gives its primary action no label has none of its own: the
 *   middle softkey reads Select and chooses the cursor's square, as Enter
 *   does; hidden, it does nothing.  An option's letter typed on the board
 *   chooses it.  A primary action that is off sends nothing.
 ****************************************************************************/

static void select_middle(void)
{
  mark();
  key(KEYMAP_F2, true);
}

static void select_hidden(void)
{
  g_seen[0] = is_told(0, CHOSEN, GAME_NONE, 0) && shows(UI_T_SELECT);
  answer(board()->asked);
  tap_square(1);
}

static void select_none(void)
{
  answer(board()->asked);
  mark();
  key(KEYMAP_F2, true);
  key(KEYMAP_ENTER, true);
  key('u', false);
}

static void select_option(void)
{
  g_seen[1] = told(0) != NULL && told(1) == NULL &&
              told(0)->action == PNUT_UI_INPUT_ACTION_OPTION_CHOSEN &&
              told(0)->option == OPT_UNDO;
}

static void select_off(void)
{
  FAR pnut_ui_update_request_t *out = update_begin();

  out->which_change = PNUT_UI_UPDATE_REQUEST_MIDDLE_TAG;
  strcpy(out->change.middle.label, "Moves");
  out->change.middle.off = true;
  app_send_update(&g_app, out);
}

static void select_off_key(void)
{
  mark();
  key(KEYMAP_F2, true);
}

static void select_off_look(void)
{
  g_seen[2] = told(0) == NULL;
}

static void test_board_select(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_game },
    { 300, select_middle },
    { 350, select_hidden },
    { 400, select_none },
    { 450, select_option },
    { 500, select_off },
    { 550, select_off_key },
    { 600, select_off_look },
    { 700, NULL },
  };

  int i;

  g_middle = "";
  run(steps, 11);
  for (i = 0; i < 3; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_board_touch
 *
 * Description:
 *   A touch that slides less than half a square is a tap on the square it
 *   was pressed on, over its edge too; one let go off the squares, or
 *   pressed off them, is nothing.
 ****************************************************************************/

static void touch(int x0, int y0, int x1, int y1)
{
  input_touch(&g_input, x0, y0, true);
  input_touch(&g_input, x1, y1, true);
  input_touch(&g_input, x1, y1, false);
}

static void touch_all(void)
{
  int16_t x;
  int16_t y;

  mark();
  square_at(SQ("c3"), &x, &y);
  touch(x + 10, y, x + 20, y + 5);          /* Over its right edge */
  touch(x, y, x, 300);                      /* Onto the softkeys */
  touch(x, y, 5, y);                        /* Onto the rows' labels */
  touch(5, y, x, y);
}

static void touch_look(void)
{
  g_seen[0] = is_told(0, CHOSEN, GAME_NONE, SQ("c3")) && told(1) == NULL &&
              board()->nwaiting == 0;
}

static void test_board_touch(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_game },
    { 300, touch_all },
    { 350, touch_look },
    { 450, NULL },
  };

  run(steps, 6);
  assert_true(g_seen[0]);
}

/****************************************************************************
 * Name: test_board_order
 *
 * Description:
 *   Ten squares tapped while the app answers none: one is told, 8 wait, the
 *   tenth is lost.  A board that names no serial, or another, is drawn and
 *   lets nothing go; one that names it lets the next go, in order, each
 *   with a serial of its own.
 ****************************************************************************/

static void order_taps(void)
{
  int i;

  mark();
  for (i = 0; i < 10; i++)
    {
      tap_square(20 + i);
    }
}

static void order_waiting(void)
{
  g_seen[0] = is_told(0, CHOSEN, GAME_NONE, 20) && told(1) == NULL &&
              board()->nwaiting == TPL_BOARD_WAITING;
  g_game.moves = 5;
  answer(0);
  answer(told(0)->serial + 1);
}

static void order_nothing(void)
{
  g_seen[1] = told(1) == NULL && shows("5 moves") &&
              board()->nwaiting == TPL_BOARD_WAITING;
}

static void order_answer(void)
{
  if (board()->asked != 0)
    {
      answer(board()->asked);
    }
}

static void order_all(void)
{
  int i;

  g_seen[2] = told(9) == NULL && board()->asked == 0;
  for (i = 0; i < 9; i++)
    {
      g_seen[2] = g_seen[2] && is_told(i, CHOSEN, GAME_NONE, 20 + i) &&
                  (i == 0 || told(i)->serial != told(i - 1)->serial);
    }
}

static void test_board_order(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_game },
    { 300, order_taps },
    { 350, order_waiting },
    { 400, order_nothing },
    { 420, order_answer },
    { 440, order_answer },
    { 460, order_answer },
    { 480, order_answer },
    { 500, order_answer },
    { 520, order_answer },
    { 540, order_answer },
    { 560, order_answer },
    { 580, order_answer },
    { 600, order_answer },
    { 650, order_all },
    { 700, NULL },
  };

  int i;

  run(steps, 18);
  for (i = 0; i < 3; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_board_dropped
 *
 * Description:
 *   A square told and two waiting; then the app opens a sheet, shows
 *   another screen, or shows the board again naming no serial: those that
 *   wait are gone and the answer owed is over, so the next square is told
 *   at once.  The board shown again naming the serial answers it, and the
 *   next that waits goes; its cursor stays where it was.
 ****************************************************************************/

static CODE void (*g_then)(void);

static void dropped_taps(void)
{
  mark();
  key('d', false);
  tap_square(20);
  tap_square(21);
  tap_square(22);
}

static void dropped_then(void)
{
  g_seen[0] = is_told(0, CHOSEN, GAME_NONE, 20) && told(1) == NULL &&
              board()->nwaiting == 2;
  g_then();
}

static void dropped_sheet(void)
{
  FAR pnut_ui_show_request_t *in = &g_show;

  memset(in, 0, sizeof(*in));
  in->screen = SHEET;
  in->sheet = true;
  in->which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  strcpy(in->content.confirm.question, "Rowan resigns");
  app_send_show(&g_app, in);
}

static void dropped_other(void)
{
  FAR pnut_ui_show_request_t *in = &g_show;

  memset(in, 0, sizeof(*in));
  in->screen = OTHER;
  in->which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  app_send_show(&g_app, in);
}

static void dropped_again(void)
{
  FAR pnut_ui_show_request_t *in = show_begin();

  game_board(&g_game, &in->content.board, 0);
  app_send_show(&g_app, in);
}

static void dropped_named(void)
{
  FAR pnut_ui_show_request_t *in = show_begin();

  game_board(&g_game, &in->content.board, told(0)->serial);
  app_send_show(&g_app, in);
}

/* The sheet cancelled, or the board shown again: then a tap */

static void dropped_back(void)
{
  g_seen[1] = told(1) == NULL;
  if (g_then == dropped_sheet)
    {
      key(KEYMAP_F3, true);
    }
  else if (g_then == dropped_other)
    {
      dropped_again();
    }
}

static void dropped_tap(void)
{
  g_seen[2] = board()->asked == 0 && board()->nwaiting == 0;
  mark();
  tap_square(30);
}

static void dropped_look(void)
{
  g_seen[3] = is_told(0, CHOSEN, GAME_NONE, 30) && told(1) == NULL;
}

static void dropped_kept(void)
{
  g_seen[1] = is_told(1, CHOSEN, GAME_NONE, 21) && told(2) == NULL &&
              board()->nwaiting == 1 && board()->cursor == 22 &&
              !board()->shown;
  answer(board()->asked);
}

static void dropped_kept_look(void)
{
  g_seen[2] = is_told(2, CHOSEN, GAME_NONE, 22) && board()->nwaiting == 0;
}

static void test_board_dropped(void **state)
{
  static CODE void (* const thens[])(void) =
  {
    dropped_sheet, dropped_other, dropped_again
  };

  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_game },
    { 300, dropped_taps },
    { 350, dropped_then },
    { 400, dropped_back },
    { 450, dropped_tap },
    { 500, dropped_look },
    { 600, NULL },
  };

  static const struct step_s kept[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_game },
    { 300, dropped_taps },
    { 350, dropped_then },
    { 400, dropped_kept },
    { 450, dropped_kept_look },
    { 600, NULL },
  };

  int i;
  int j;

  for (i = 0; i < 3; i++)
    {
      memset(g_seen, 0, sizeof(g_seen));
      g_then = thens[i];
      run(steps, 9);
      for (j = 0; j < 4; j++)
        {
          assert_true(g_seen[j]);
        }
    }

  memset(g_seen, 0, sizeof(g_seen));
  g_then = dropped_named;
  run(kept, 8);
  for (j = 0; j < 3; j++)
    {
      assert_true(g_seen[j]);
    }
}

/****************************************************************************
 * Name: test_board_waiting
 *
 * Description:
 *   A square told and one waiting, the app silent: after the time an answer
 *   may take, "Waiting for" over the board, and the one that waits is
 *   dropped.  The answer takes it off and nothing more is told.  One
 *   answered in time, the next is owed an answer of its own from when it
 *   was told.
 ****************************************************************************/

static bool waiting_up(void)
{
  return ui_top(&g_ui)->cls == &g_scr_opening;
}

static void waiting_taps(void)
{
  mark();
  tap_square(SQ("c3"));
  tap_square(SQ("d4"));
}

static void waiting_not_yet(void)
{
  g_seen[0] = !waiting_up() && board()->nwaiting == 1;
}

static void waiting_look(void)
{
  g_seen[1] = waiting_up() && shows("Waiting for Games\xe2\x80\xa6") &&
              told(1) == NULL;
  save("app-board-waiting");
  play();
}

static void waiting_gone(void)
{
  g_seen[2] = !waiting_up() && told(1) == NULL &&
              board()->nwaiting == 0 && board()->asked == 0 &&
              board_picked_up() == SQ("c3");
  mark();
  tap_square(SQ("d4"));
  tap_square(SQ("e3"));
}

/* Answered 300 ms on, of the 500 there are: the next has 500 of its own */

static void waiting_answered(void)
{
  play();
}

static void waiting_afresh(void)
{
  g_seen[3] = !waiting_up() && is_told(0, MOVED, SQ("c3"), SQ("d4")) &&
              told(1) != NULL;
}

static void waiting_again(void)
{
  g_seen[4] = waiting_up();
}

static void test_board_waiting(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_game },
    { 300, waiting_taps },
    { 750, waiting_not_yet },
    { 900, waiting_look },
    { 1000, waiting_gone },
    { 1300, waiting_answered },
    { 1700, waiting_afresh },
    { 1900, waiting_again },
    { 2000, NULL },
  };

  int i;

  ui_times_default(&g_times);
  g_times.busy = 500;
  run(steps, 11);
  for (i = 0; i < 5; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_board_waiting_shown
 *
 * Description:
 *   The first of two squares answered with the board shown again, whole:
 *   the second, told as it is drawn, is owed an answer all the same.
 ****************************************************************************/

static void waiting_told(void)
{
  g_seen[0] = !waiting_up() && told(1) != NULL && told(2) == NULL;
}

static void waiting_shown(void)
{
  g_seen[1] = waiting_up();
}

static void test_board_waiting_shown(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_game },
    { 300, waiting_taps },
    { 400, dropped_named },
    { 800, waiting_told },
    { 1000, waiting_shown },
    { 1100, NULL },
  };

  ui_times_default(&g_times);
  g_times.busy = 500;
  run(steps, 8);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
}

/****************************************************************************
 * Name: test_board_covered
 *
 * Description:
 *   The notification centre opened over the board: the square that waits is
 *   dropped, though the one told is still answered.
 ****************************************************************************/

static void covered_open(void)
{
  waiting_taps();
  input_key(&g_input, KEYMAP_ALT, true, true);
  key('n', false);
  input_key(&g_input, KEYMAP_ALT, true, false);
}

static void covered_close(void)
{
  g_seen[0] = ui_top(&g_ui)->cls == &g_scr_notifs;
  key(KEYMAP_F3, true);
}

static void covered_look(void)
{
  g_seen[1] = is_told(0, CHOSEN, GAME_NONE, SQ("c3")) && told(1) == NULL &&
              board()->nwaiting == 0 && board()->asked == 0;
}

static void test_board_covered(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_game },
    { 300, covered_open },
    { 350, play },
    { 400, covered_close },
    { 500, covered_look },
    { 600, NULL },
  };

  run(steps, 8);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
}

/****************************************************************************
 * Name: test_board_back
 *
 * Description:
 *   The right softkey reads the app's label while a piece is picked up, and
 *   sends Back, which a board answers: no "Waiting for" after it.  Pressed
 *   with a square unanswered, the board that names that square is not
 *   Back's answer, whose time goes on.
 ****************************************************************************/

static int back_count(void)
{
  FAR const pnut_ui_input_t *in;

  return app_inputs(&g_app, 0, PNUT_UI_INPUT_ACTION_BACK, &in);
}

static void back_pick(void)
{
  tap_square(SQ("c3"));
}

static void back_press(void)
{
  g_seen[0] = shows("Cancel") && !shows(UI_T_BACK);
  key(KEYMAP_F3, true);
}

static void back_answer(void)
{
  g_seen[1] = back_count() == 1;
  g_game.picked = GAME_NONE;
  answer(0);
}

static void back_done(void)
{
  g_seen[2] = !waiting_up() && shows(UI_T_BACK);
}

static void back_both(void)
{
  tap_square(SQ("c3"));
  key(KEYMAP_F3, true);
}

static void back_owed(void)
{
  g_seen[3] = back_count() == 2 && waiting_up();
}

static void test_board_back(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_game },
    { 250, back_pick },
    { 300, play },
    { 350, back_press },
    { 400, back_answer },
    { 1100, back_done },
    { 1150, back_both },
    { 1200, play },
    { 1900, back_owed },
    { 2000, NULL },
  };

  int i;

  ui_times_default(&g_times);
  g_times.busy = 500;
  run(steps, 12);
  for (i = 0; i < 4; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_board_by_hand
 *
 * Description:
 *   A square that waited is by hand when a person's tap or key made it,
 *   though no key is in hand as it is told; one from the developer's shell
 *   is not.  So is a drag.
 ****************************************************************************/

static void hand_taps(void)
{
  mark();
  tap_square(20);
  tap_square(21);
  key_injected('d', false);       /* The cursor shown */
  key_injected(KEYMAP_ENTER, true);
  drag(30, 40);
}

static void hand_look(void)
{
  g_seen[0] = told(3) != NULL && told(4) == NULL && told(0)->by_hand &&
              told(1)->by_hand && !told(2)->by_hand && told(3)->by_hand &&
              told(2)->square == 22 && told(3)->from == 31;
}

static void test_board_by_hand(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_game },
    { 300, hand_taps },
    { 350, order_answer },
    { 400, order_answer },
    { 450, order_answer },
    { 500, order_answer },
    { 550, hand_look },
    { 600, NULL },
  };

  run(steps, 10);
  assert_true(g_seen[0]);
}

/****************************************************************************
 * Name: test_board_slow
 *
 * Description:
 *   An app that reads slowly: with no credit left for events, the cursor's
 *   places give way to the newest, so that a key held for 2 s neither fills
 *   its queue nor takes it off; it is told the last alone, after a square
 *   chosen before.
 ****************************************************************************/

static void slow_hold(void)
{
  mark();
  key(KEYMAP_ENTER, true);
  input_key(&g_input, 'd', false, true);
}

static void slow_turn(void)
{
  input_key(&g_input, 'd', false, false);
  input_key(&g_input, 's', false, true);
}

static void slow_let_go(void)
{
  FAR struct host_app_s *app = host_app(&g_ui.host);

  input_key(&g_input, 's', false, false);
  g_seen[0] = g_app.up && app != NULL && app->count <= 2;
  assert_int_equal(pnut_ui_open_credit(&g_app.client, g_app.stream, 8), 0);
}

static void slow_look(void)
{
  FAR const pnut_ui_input_t *in = cursor_last();

  g_seen[1] = g_app.up && is_told(0, CHOSEN, GAME_NONE, 0) &&
              g_cursors == 1 && in->square == 64 && board()->cursor == 63;
}

static void test_board_slow(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_game },
    { 300, slow_hold },
    { 1300, slow_turn },
    { 2300, slow_let_go },
    { 2400, slow_look },
    { 2500, NULL },
  };

  g_credit = 1;                   /* Welcome's */
  run(steps, 8);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
}

/****************************************************************************
 * Name: test_board_changed
 *
 * Description:
 *   A move's answer draws again only what changed: the two squares, and
 *   not the squares between; the line, the right softkey and the tag,
 *   which comes in an Update of its own, with it in one partial refresh.
 *   The same board again draws nothing.  The cursor's step draws the
 *   square it leaves and the one it comes to.
 ****************************************************************************/

static lv_area_t g_areas[64];
static int g_nareas;

static void changed_area(FAR lv_event_t *e)
{
  FAR const lv_area_t *area = lv_event_get_param(e);

  if (g_nareas < 64)
    {
      g_areas[g_nareas++] = *area;
    }
}

/* Whether a square was to be drawn again; whether any area over the
 * squares was more than one of them
 */

static bool changed_square(int i)
{
  int16_t x;
  int16_t y;
  int n;

  square_at(i, &x, &y);
  for (n = 0; n < g_nareas; n++)
    {
      if (g_areas[n].x1 <= x && g_areas[n].x2 >= x && g_areas[n].y1 <= y &&
          g_areas[n].y2 >= y)
        {
          return true;
        }
    }

  return false;
}

static int changed_squares(void)
{
  int total = 0;
  int i;

  for (i = 0; i < 64; i++)
    {
      total += changed_square(i);
    }

  return total;
}

static void changed_watch(void)
{
  tap_square(SQ("h4"));           /* The cursor hidden */
  answer(board()->asked);
  lv_display_add_event_cb(g_ui.display.disp, changed_area,
                          LV_EVENT_INVALIDATE_AREA, NULL);
}

static int g_at;
static int g_fulls_at;

static void changed_move(void)
{
  g_nareas = 0;
  g_at = g_updates;
  g_fulls_at = g_fulls;
  updates_mark();
  drag(SQ("a3"), SQ("b4"));
}

static void changed_answer(void)
{
  FAR pnut_ui_update_request_t *out;

  g_seen[0] = changed_squares() == 0;       /* Nothing until it answers */
  out = update_begin();
  out->which_change = PNUT_UI_UPDATE_REQUEST_TAG_TAG;
  strcpy(out->change.tag.text, "7" DOT "black");
  app_send_update(&g_app, out);
  play();
}

static void changed_look(void)
{
  g_seen[1] = g_updates == g_at + 1 && g_fulls == g_fulls_at &&
              shows("7" DOT "black") && shows("1 moves");
  g_seen[2] = changed_squares() == 2 && changed_square(SQ("a3")) &&
              changed_square(SQ("b4"));
  g_nareas = 0;
  g_at = g_updates;
  answer(0);
}

static void changed_same(void)
{
  g_seen[3] = g_nareas == 0 && g_updates == g_at;
  key('w', false);                /* The cursor shown on b4 */
}

static void changed_step(void)
{
  g_seen[4] = changed_squares() == 1 && changed_square(SQ("b4"));
  g_nareas = 0;
  key('d', false);
}

static void changed_stepped(void)
{
  g_seen[5] = changed_squares() == 2 && changed_square(SQ("b4")) &&
              changed_square(SQ("c4"));
}

static void test_board_changed(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_game },
    { 300, changed_watch },
    { 1500, changed_move },
    { 1550, changed_answer },
    { 2200, changed_look },
    { 2400, changed_same },
    { 2450, changed_step },
    { 2500, changed_stepped },
    { 2600, NULL },
  };

  int i;

  run(steps, 11);
  for (i = 0; i < 6; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_board_colours
 *
 * Description:
 *   Paper and ink are the screen's colours, whatever they are: on a screen
 *   of white ink on black, every pixel of the squares is the other way.
 ****************************************************************************/

static uint8_t g_before_frame[sizeof(g_frame)];

static void colours_swap(void)
{
  FAR lv_obj_t *root = ui_top(&g_ui)->root;

  display_draw_now(&g_ui.display);
  memcpy(g_before_frame, g_frame, sizeof(g_frame));
  lv_obj_set_style_bg_color(root, lv_color_black(), 0);
  lv_obj_set_style_text_color(root, lv_color_white(), 0);
  lv_obj_invalidate(root);
}

static void colours_look(void)
{
  int x;
  int y;

  display_draw_now(&g_ui.display);
  g_seen[0] = true;
  for (y = AREA_Y; y < AREA_Y + SQUARES_H; y++)
    {
      for (x = 0; x < FAKE_STRIDE; x++)
        {
          int i = y * FAKE_STRIDE + x;

          g_seen[0] = g_seen[0] &&
                      g_frame[i] == (uint8_t)~g_before_frame[i];
        }
    }
}

static void test_board_colours(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_marks },
    { 300, colours_swap },
    { 400, colours_look },
    { 500, NULL },
  };

  run(steps, 6);
  assert_true(g_seen[0]);
}

/****************************************************************************
 * Name: test_board_no_pictures
 *
 * Description:
 *   A set whose file is missing, or damaged, harms nothing: the board is
 *   shown without its pieces, its marks and its cursor as ever, and played
 *   on.
 ****************************************************************************/

static void no_pictures_look(void)
{
  g_seen[0] = board()->set != NULL && board()->set->cells == NULL &&
              board()->squares.side == 28 && shows("0 moves");
  mark();
  tap_square(SQ("c3"));
}

static void no_pictures_play(void)
{
  g_seen[1] = is_told(0, CHOSEN, GAME_NONE, SQ("c3")) &&
              g_game.picked == SQ("c3") && board()->asked == 0;
}

static void test_board_no_pictures(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_game },
    { 300, no_pictures_look },
    { 350, play },
    { 400, no_pictures_play },
    { 500, NULL },
  };

  char path[160];

  snprintf(path, sizeof(path), "%s/%s/draughts.pic", g_folder, FAKE_NOTES);
  assert_int_equal(truncate(path, 100), 0);
  run(steps, 7);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);

  memset(g_seen, 0, sizeof(g_seen));
  game_start(&g_game, false);
  assert_int_equal(unlink(path), 0);
  run(steps, 7);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
}

/****************************************************************************
 * Name: test_board_refused
 *
 * Description:
 *   MALFORMED: no rows, 9 columns; more squares, marks or labels than there
 *   are; a character that is no letter; a mark there is none of; two
 *   squares picked up; a shade not of the three; a focus past the last
 *   square; as a sheet; an Update of the same, or of another kind.
 *   NOT_LISTED: pictures the manifest does not list, in a Show and in an
 *   Update.  An Update refused answers nothing: the square is still owed.
 ****************************************************************************/

enum refused_e
{
  REFUSED_PICTURES = 10,          /* After the boards' own faults */
  REFUSED_FOCUS,
  REFUSED_SHEET,
  REFUSED_KIND,
  REFUSED_LAST = REFUSED_KIND
};

static int g_bad;

static void refused_board(FAR pnut_ui_board_t *b)
{
  game_board(&g_game, b, board_asked());
  switch (g_bad)
    {
      case 0:
        b->rows = 0;
        break;

      case 1:
        b->columns = 9;
        break;

      case 2:
        b->rows = 7;              /* 64 letters for 56 squares */
        b->marks.size = 0;
        strcpy(b->row_labels, "");
        break;

      case 3:
        b->rows = 7;              /* 64 marks */
        b->squares[0] = '\0';
        strcpy(b->row_labels, "");
        break;

      case 4:
        b->rows = 7;              /* 8 rows' labels */
        b->squares[0] = '\0';
        b->marks.size = 0;
        break;

      case 5:
        strcpy(b->column_labels, "abcdefgh\xc4\x85");
        break;

      case 6:
        b->squares[5] = '1';
        break;

      case 7:
        b->marks.bytes[5] = 0x20;
        break;

      case 8:
        b->marks.bytes[5] = PNUT_UI_BOARD_MARK_PICKED_UP;
        b->marks.bytes[6] = PNUT_UI_BOARD_MARK_PICKED_UP;
        break;

      case 9:
        b->shade = PNUT_UI_BOARD_SHADE_SHADED_FIRST + 1;
        break;

      case REFUSED_PICTURES:
        strcpy(b->pictures, "kings");
        break;
    }
}

static void refused_show(void)
{
  FAR pnut_ui_show_request_t *in = show_begin();

  refused_board(&in->content.board);
  in->focus = g_bad == REFUSED_FOCUS ? 65 : 64;
  in->sheet = g_bad == REFUSED_SHEET;
  in->has_tag = !in->sheet;
  app_send_show(&g_app, in);
}

static void refused_update(void)
{
  FAR pnut_ui_update_request_t *out = update_begin();

  refused_board(&out->change.board);
  if (g_bad == REFUSED_KIND)
    {
      out->which_change = PNUT_UI_UPDATE_REQUEST_FORM_ROW_TAG;
      memset(&out->change, 0, sizeof(out->change));
      out->change.form_row.id = 1;
    }

  app_send_update(&g_app, out);
}

static void refused_look(void)
{
  g_seen[0] = board()->asked != 0;
}

static void refused_tap(void)
{
  tap_square(SQ("c3"));
}

static void test_board_refused(void **state)
{
  static const struct step_s show[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, refused_show },
    { 260, NULL },
  };

  static const struct step_s update[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_game },
    { 240, refused_tap },
    { 280, refused_update },
    { 320, refused_look },
    { 340, NULL },
  };

  bool shown;

  for (g_bad = 0; g_bad <= REFUSED_LAST; g_bad++)
    {
      shown = g_bad != REFUSED_KIND;
      if (shown)
        {
          run(show, 4);
          assert_int_equal(g_app.replies, 1);
          assert_int_equal(g_app.status, g_bad == REFUSED_PICTURES ?
                                         PNUT_STATUS_DENIED :
                                         PNUT_STATUS_INVALID);
          assert_int_equal(g_app.code, g_bad == REFUSED_PICTURES ?
                                       PNUT_UI_ERROR_CODE_NOT_LISTED :
                                       PNUT_UI_ERROR_CODE_MALFORMED);
        }

      if (g_bad == REFUSED_FOCUS || g_bad == REFUSED_SHEET)
        {
          continue;               /* A Show's alone */
        }

      g_seen[0] = false;
      run(update, 7);
      assert_int_equal(g_app.replies, 2);
      assert_int_equal(g_app.status, g_bad == REFUSED_PICTURES ?
                                     PNUT_STATUS_DENIED :
                                     PNUT_STATUS_INVALID);
      assert_int_equal(g_app.code, g_bad == REFUSED_PICTURES ?
                                   PNUT_UI_ERROR_CODE_NOT_LISTED :
                                   PNUT_UI_ERROR_CODE_MALFORMED);
      assert_true(g_seen[0]);
    }
}

/****************************************************************************
 * Name: test_board_level
 *
 * Description:
 *   Welcome gives level 7.  A full board, everything at its limit, is
 *   under half a KB, and takes its Show no nearer a message's end than a
 *   Conversation's.
 ****************************************************************************/

static void test_board_level(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, NULL },
  };

  run(steps, 3);
  assert_int_equal(g_app.events[0].which_kind, PNUT_UI_EVENT_WELCOME_TAG);
  assert_int_equal(g_app.events[0].kind.welcome.level, 7);
  assert_true(PNUT_UI_BOARD_SIZE < 480);
  assert_true(PNUT_UI_BOARD_SIZE < PNUT_UI_CONVERSATION_SIZE);
}

static int setup(void **state)
{
  fake_setup(state);
  memset(g_seen, 0, sizeof(g_seen));
  game_start(&g_game, false);
  g_middle = "Moves";
  g_credit = 48;
  g_from = 0;
  g_played = 0;
  install();
  return 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_board_draughts, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_marks, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_turned, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_reversi, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_lamps, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_taps, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_run, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_cursor, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_select, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_touch, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_order, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_dropped, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_waiting, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_waiting_shown, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_covered, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_back, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_by_hand, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_slow, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_changed, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_colours, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_no_pictures, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_refused, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_board_level, setup, fake_teardown),
  };

  return cmocka_run_group_tests_name("ui_board", tests, NULL, NULL);
}
