/****************************************************************************
 * pnut-os/tests/unit/test_ui_grid.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Grid template (tpl_grid.c), catalogue level 5, shown by a fake app:
 * boards of 4 by 4, 5 by 5 and 8 by 8, the cells' four styles, the status
 * line; the moves the steering keys and swipes make, one unanswered at
 * most, a key held one move; a cell tapped; the primary action, an
 * option's letter; the app's grid drawn again for the cells that changed
 * alone.  The pictures go to SCREENS_DIR.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include "apptpl.h"
#include "blocks.h"
#include "keymap.h"
#include "text.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define GRID      7               /* The Grid's screen id */
#define OPT_NEW   1
#define OPT_UNDO  2

/* The area under the header, the status line over the board */

#define AREA_Y    44
#define STATUS_H  20

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_templates[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_GRID
};

static bool g_seen[12];
static int g_from;
static uint32_t g_size = 4;       /* The Show's rows and columns */
static bool g_plain;              /* The Show's cells plain, 4 characters */
static bool g_tiles;              /* The Show's cells Game-2048's tiles */
static bool g_off;                /* The Show's primary action off */
static int g_bads;
static int g_at;                  /* g_updates, g_fulls at a step */
static int g_fulls_at;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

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

static FAR struct tpl_grid_s *grid(void)
{
  return &((FAR struct app_scr_s *)ui_top(&g_ui)->state)->t.grid;
}

/* A cell's text as drawn */

static FAR const char *cell_text(int i)
{
  return lv_label_get_text(lv_obj_get_child(grid()->cells[i], 0));
}

/* A cell's font as drawn */

static FAR const lv_font_t *cell_font(int i)
{
  return lv_obj_get_style_text_font(lv_obj_get_child(grid()->cells[i], 0),
                                    0);
}

/* A cell's middle on the screen */

static void cell_at(int i, FAR int16_t *x, FAR int16_t *y)
{
  FAR struct tpl_grid_s *g = grid();

  *x = g->x + (i % g->columns) * (g->side + g->gap) + g->side / 2;
  *y = AREA_Y + g->y + (i / g->columns) * (g->side + g->gap) +
       g->side / 2;
}

/* A finger down at one point, moved, up at another */

static void swipe(int16_t x0, int16_t y0, int16_t x1, int16_t y1)
{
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
  app_open(&g_app, NULL, 32);
}

static void mark(void)
{
  g_from = g_app.nevents;
}

static void cell(FAR pnut_ui_grid_t *g, int i, FAR const char *text,
                 int style)
{
  strcpy(g->cells[i].text, text);
  g->cells[i].style = style;
  if (g->cells_count <= i)
    {
      g->cells_count = i + 1;
    }
}

/* A game's board: levels bold, 6 and up inverted, the rest empty */

static void board(FAR pnut_ui_grid_t *g, uint32_t size)
{
  static const uint8_t levels[] =
  {
    1, 0, 0, 2,  0, 3, 1, 0,  5, 6, 0, 0,  9, 12, 4, 1,
    0, 0, 7, 2,  1, 3, 0, 0,  0
  };

  char text[8];
  int i;

  memset(g, 0, sizeof(*g));
  g->rows    = size;
  g->columns = size;
  for (i = 0; i < size * size && i < sizeof(levels); i++)
    {
      snprintf(text, sizeof(text), "%u", levels[i]);
      cell(g, i, levels[i] == 0 ? "" : text,
           levels[i] == 0 ? PNUT_UI_GRID_CELL_STYLE_EMPTY :
           levels[i] >= 6 ? PNUT_UI_GRID_CELL_STYLE_INVERTED :
                            PNUT_UI_GRID_CELL_STYLE_BOLD);
    }

  strcpy(g->status, "Score 12 \xc2\xb7 Best 57");
}

/* A table of short values, 1 to 64: plain, a few bold, a few inverted,
 * every ninth empty; a cell of 4 characters, cut at its sides
 */

static void table(FAR pnut_ui_grid_t *g)
{
  char text[8];
  int i;

  memset(g, 0, sizeof(*g));
  g->rows    = 8;
  g->columns = 8;
  for (i = 0; i < 64; i++)
    {
      snprintf(text, sizeof(text), "%d", i == 61 ? 1234 : i + 1);
      cell(g, i, i % 9 == 0 ? "" : text,
           i % 9 == 0 ? PNUT_UI_GRID_CELL_STYLE_EMPTY :
           i % 11 == 0 ? PNUT_UI_GRID_CELL_STYLE_INVERTED :
           i % 5 == 0 ? PNUT_UI_GRID_CELL_STYLE_BOLD :
                        PNUT_UI_GRID_CELL_STYLE_PLAIN);
    }

  strcpy(g->status, "64 cells \xc2\xb7 plain, bold, inverted");
}

/* Game-2048's board: its tiles' numbers, 2 to 1024, those of 3 and 4
 * digits inverted, as it draws them
 */

static FAR const char * const g_numbers[16] =
{
  "2", "8", "32", "4",
  "", "16", "128", "8",
  "", "4", "512", "64",
  "2", "", "1024", "2"
};

static void tiles(FAR pnut_ui_grid_t *g)
{
  int i;

  memset(g, 0, sizeof(*g));
  g->rows    = 4;
  g->columns = 4;
  for (i = 0; i < 16; i++)
    {
      cell(g, i, g_numbers[i],
           g_numbers[i][0] == '\0' ? PNUT_UI_GRID_CELL_STYLE_EMPTY :
           strlen(g_numbers[i]) > 2 ? PNUT_UI_GRID_CELL_STYLE_INVERTED :
                                      PNUT_UI_GRID_CELL_STYLE_BOLD);
    }

  strcpy(g->status, "5 304 \xc2\xb7 best 9 880");
}

static void show_grid(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = GRID;
  strcpy(in.title, "Twofold");
  strcpy(in.middle, "Undo");
  in.middle_off = g_off;
  in.options_count = 2;
  in.options[0].id = OPT_NEW;
  strcpy(in.options[0].label, "New game");
  strcpy(in.options[0].letter, "n");
  in.options[1].id = OPT_UNDO;
  strcpy(in.options[1].label, "Undo");
  strcpy(in.options[1].letter, "u");
  in.which_content = PNUT_UI_SHOW_REQUEST_GRID_TAG;
  if (g_plain)
    {
      table(&in.content.grid);
    }
  else if (g_tiles)
    {
      tiles(&in.content.grid);
    }
  else
    {
      board(&in.content.grid, g_size);
    }

  app_send_show(&g_app, &in);
}

/* The app's answer to a move: the board with two cells changed, the
 * status line's score
 */

static void answer(void)
{
  static pnut_ui_update_request_t in;
  FAR pnut_ui_grid_t *g = &in.change.grid;

  memset(&in, 0, sizeof(in));
  in.screen = GRID;
  in.which_change = PNUT_UI_UPDATE_REQUEST_GRID_TAG;
  in.now = true;
  board(g, g_size);
  cell(g, 1, "1", PNUT_UI_GRID_CELL_STYLE_BOLD);
  cell(g, 0, "", PNUT_UI_GRID_CELL_STYLE_EMPTY);
  strcpy(g->status, "Score 14 \xc2\xb7 Best 57");
  app_send_update(&g_app, &in);
}

/* The MOVE events since g_from: how many, the last one's direction */

static int moved(FAR int *direction)
{
  FAR const pnut_ui_input_t *in;
  int n = app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_MOVE, &in);

  *direction = -1;
  if (in != NULL)
    {
      assert_int_equal(in->screen, GRID);
      assert_int_equal(in->which_value, PNUT_UI_INPUT_DIRECTION_TAG);
      *direction = in->value.direction;
    }

  return n;
}

/****************************************************************************
 * Name: test_grid_shown
 *
 * Description:
 *   A board of 4 by 4: the status line under the header, squares of
 *   52 px, levels bold in thick outlines, 6 and up inverted, empty ones a
 *   thin outline; Options, the app's primary action, Back.
 ****************************************************************************/

static void shown_look(void)
{
  FAR struct tpl_grid_s *g = grid();

  g_seen[0] = shows("Twofold") && shows("Score 12 \xc2\xb7 Best 57");
  g_seen[1] = g->rows == 4 && g->columns == 4 && g->side == 52 &&
              g->gap == 4 && g->x == 10;
  g_seen[2] = strcmp(cell_text(0), "1") == 0 &&
              strcmp(cell_text(1), "") == 0 &&
              strcmp(cell_text(13), "12") == 0 &&
              g->styles[9] == PNUT_UI_GRID_CELL_STYLE_INVERTED &&
              g->styles[8] == PNUT_UI_GRID_CELL_STYLE_BOLD &&
              g->styles[2] == PNUT_UI_GRID_CELL_STYLE_EMPTY &&
              lv_obj_get_style_border_width(g->cells[8], 0) == 2 &&
              lv_obj_get_style_border_width(g->cells[2], 0) == 1;
  g_seen[3] = shows(UI_T_OPTIONS) && shows("Undo") && shows(UI_T_BACK);
  save("app-grid-4");
}

static void test_grid_shown(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_grid },
    { 350, shown_look },
    { 450, NULL },
  };

  write_manifest(FAKE_NOTES, "calendar", 1, g_templates);
  run(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_true(g_seen[3]);
}

/****************************************************************************
 * Name: test_grid_sizes
 *
 * Description:
 *   5 by 5: squares of 40 px, 4 apart, levels in the Numerals S.  8 by 8
 *   of plain values, some bold, some inverted, some empty: squares of
 *   25 px, 2 apart, the plain ones in the text, a bold digit still in the
 *   Numerals S, two in large's bold (the Numerals too wide), one of 4
 *   characters in Small, cut at its sides.
 ****************************************************************************/

static void five_look(void)
{
  FAR struct tpl_grid_s *g = grid();

  g_seen[0] = g->rows == 5 && g->side == 40 && g->gap == 4 &&
              strcmp(cell_text(24), "") == 0 &&
              strcmp(cell_text(18), "7") == 0 &&
              strcmp(cell_text(13), "12") == 0 &&
              cell_font(0) == &g_ui_num_s && cell_font(18) == &g_ui_num_s &&
              cell_font(13) == &g_ui_num_s;
  save("app-grid-5");
}

static void eight_look(void)
{
  FAR struct tpl_grid_s *g = grid();

  g_seen[1] = g->rows == 8 && g->columns == 8 && g->side == 25 &&
              g->gap == 2 && strcmp(cell_text(1), "2") == 0 &&
              strcmp(cell_text(62), "63") == 0 &&
              g->styles[11] == PNUT_UI_GRID_CELL_STYLE_INVERTED &&
              strcmp(cell_text(11), "12") == 0 &&
              cell_font(11) == &g_ui_large_bold &&
              g->styles[1] == PNUT_UI_GRID_CELL_STYLE_PLAIN &&
              cell_font(1) == &g_ui_text &&
              g->styles[5] == PNUT_UI_GRID_CELL_STYLE_BOLD &&
              cell_font(5) == &g_ui_num_s &&
              strcmp(cell_text(61), "1234") == 0 &&
              cell_font(61) == &g_ui_small &&
              shows("64 cells \xc2\xb7 plain, bold, inverted");
  save("app-grid-8");
}

static void test_grid_sizes(void **state)
{
  static const struct step_s five[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_grid },
    { 350, five_look },
    { 450, NULL },
  };

  static const struct step_s eight[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_grid },
    { 350, eight_look },
    { 450, NULL },
  };

  write_manifest(FAKE_NOTES, "calendar", 1, g_templates);
  g_size = 5;
  run(five, 5);
  g_plain = true;
  run(eight, 5);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
}

/****************************************************************************
 * Name: test_grid_tiles
 *
 * Description:
 *   Game-2048's board on 4 by 4, as Twofold's, squares of 52 px: the
 *   numbers in the fonts it draws them in, the Numerals S up to 64, 128
 *   and 512 in large's bold, 1024 in the text's bold.  Fit alone would
 *   not choose so: 128 fits the Numerals S (36 px of 46) and 1024 large
 *   (32 px), so the Numerals take 2 characters at most and large 3.
 ****************************************************************************/

static void tiles_look(void)
{
  FAR struct tpl_grid_s *g = grid();
  FAR const lv_font_t *want;
  int i;

  g_seen[0] = g->rows == 4 && g->side == 52 &&
              lv_text_get_width("128", 3, &g_ui_num_s, 0) == 36 &&
              lv_text_get_width("1024", 4, &g_ui_num_s, 0) == 48 &&
              lv_text_get_width("1024", 4, &g_ui_large_bold, 0) == 32 &&
              lv_text_get_width("1024", 4, &g_ui_text_bold, 0) == 28;
  g_seen[1] = true;
  for (i = 0; i < 16; i++)
    {
      want = strlen(g_numbers[i]) == 4 ? &g_ui_text_bold :
             strlen(g_numbers[i]) == 3 ? &g_ui_large_bold : &g_ui_num_s;
      if (strcmp(cell_text(i), g_numbers[i]) != 0 ||
          (g_numbers[i][0] != '\0' && cell_font(i) != want))
        {
          g_seen[1] = false;
        }
    }

  save("app-grid-2048");
}

static void test_grid_tiles(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_grid },
    { 350, tiles_look },
    { 450, NULL },
  };

  write_manifest(FAKE_NOTES, "calendar", 1, g_templates);
  g_tiles = true;
  run(steps, 5);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
}

/****************************************************************************
 * Name: test_grid_moves
 *
 * Description:
 *   W, A, S, D each a move, told the app with its direction.  A move made
 *   before the app answers is not told, nor a second one; the last one is
 *   told once the answer comes.  The answer draws the two cells that
 *   changed and the status line, in one partial refresh.
 ****************************************************************************/

static void moves_w(void)
{
  mark();
  key('w', false);
}

static void moves_told(void)
{
  int dir;

  g_seen[0] = moved(&dir) == 1 && dir == PNUT_UI_INPUT_DIRECTION_UP &&
              grid()->asked;
  key('a', false);
  key('s', false);
}

static void moves_held(void)
{
  int dir;

  g_seen[1] = moved(&dir) == 1 && grid()->pending ==
              PNUT_UI_INPUT_DIRECTION_DOWN;
  g_at = g_updates;
  g_fulls_at = g_fulls;
  answer();
}

static void moves_answered(void)
{
  int dir;

  g_seen[2] = moved(&dir) == 2 && dir == PNUT_UI_INPUT_DIRECTION_DOWN &&
              grid()->pending == 0 && strcmp(cell_text(1), "1") == 0 &&
              strcmp(cell_text(0), "") == 0 &&
              shows("Score 14 \xc2\xb7 Best 57");
  answer();                       /* The same grid again */
}

static void moves_drawn(void)
{
  g_seen[3] = g_updates == g_at + 1 && g_fulls == g_fulls_at &&
              !grid()->asked;
  key('d', false);
}

static void moves_right(void)
{
  int dir;

  g_seen[4] = moved(&dir) == 3 && dir == PNUT_UI_INPUT_DIRECTION_RIGHT;
}

static void test_grid_moves(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_grid },
    { 1500, moves_w },
    { 1600, moves_told },
    { 1700, moves_held },
    { 1800, moves_answered },
    { 2600, moves_drawn },
    { 2700, moves_right },
    { 2800, NULL },
  };

  int i;

  write_manifest(FAKE_NOTES, "calendar", 1, g_templates);
  run(steps, 10);
  for (i = 0; i < 5; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_grid_touch
 *
 * Description:
 *   A swipe left across the board, and one down from the status line, are
 *   moves; a tap on a cell sends it (its number from 1); a tap in a gap
 *   sends nothing; a short slide is a tap.
 ****************************************************************************/

static void touch_left(void)
{
  mark();
  swipe(200, 150, 60, 160);
}

static void touch_down(void)
{
  int dir;

  g_seen[0] = moved(&dir) == 1 && dir == PNUT_UI_INPUT_DIRECTION_LEFT;
  answer();
  swipe(120, 50, 125, 200);
}

static void touch_tap(void)
{
  int dir;
  int16_t x;
  int16_t y;

  g_seen[1] = moved(&dir) == 2 && dir == PNUT_UI_INPUT_DIRECTION_DOWN;
  answer();
  mark();
  cell_at(6, &x, &y);
  tap(x, y);
  tap(grid()->x + grid()->side + 1, y);   /* The gap after column 0 */
  cell_at(15, &x, &y);
  swipe(x - 5, y - 5, x + 5, y + 5);
}

static void touch_told(void)
{
  FAR const pnut_ui_input_t *in;
  int dir;

  g_seen[2] = app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_CELL_CHOSEN,
                         &in) == 2 && in->row == 16 &&
              in->screen == GRID && moved(&dir) == 0;
  g_seen[3] = g_app.events[g_from].kind.input.row == 7;
}

static void test_grid_touch(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_grid },
    { 300, touch_left },
    { 400, touch_down },
    { 500, touch_tap },
    { 600, touch_told },
    { 700, NULL },
  };

  int i;

  write_manifest(FAKE_NOTES, "calendar", 1, g_templates);
  run(steps, 8);
  for (i = 0; i < 4; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_grid_keys
 *
 * Description:
 *   Enter and E are the primary action (MIDDLE); an option's letter typed
 *   on the board chooses it (U, Undo), another letter nothing; with the
 *   primary action off, Enter sends nothing.
 ****************************************************************************/

static void keys_press(void)
{
  mark();
  key(KEYMAP_ENTER, true);
  key('e', false);
  key('u', false);
  key('x', false);
}

static void keys_told(void)
{
  FAR const pnut_ui_input_t *in;

  g_seen[0] = app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_MIDDLE,
                         &in) == 2;
  g_seen[1] = app_inputs(&g_app, g_from,
                         PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, &in) == 1 &&
              in->option == OPT_UNDO && g_app.nevents == g_from + 3;
}

static void keys_off(void)
{
  mark();
  key(KEYMAP_ENTER, true);
  key('n', false);
}

static void keys_off_told(void)
{
  FAR const pnut_ui_input_t *in;

  g_seen[2] = app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_MIDDLE,
                         &in) == 0 &&
              app_inputs(&g_app, g_from,
                         PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, &in) == 1 &&
              in->option == OPT_NEW;
}

static void test_grid_keys(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_grid },
    { 300, keys_press },
    { 400, keys_told },
    { 500, NULL },
  };

  static const struct step_s off[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_grid },
    { 300, keys_off },
    { 400, keys_off_told },
    { 500, NULL },
  };

  write_manifest(FAKE_NOTES, "calendar", 1, g_templates);
  run(steps, 6);
  g_off = true;
  run(off, 6);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
}

/****************************************************************************
 * Name: test_grid_resized
 *
 * Description:
 *   An Update of another size makes the board anew (4 by 4 to 5 by 5).
 ****************************************************************************/

static void resized_update(void)
{
  g_size = 5;
  answer();
}

static void resized_look(void)
{
  g_seen[0] = grid()->rows == 5 && grid()->side == 40 &&
              strcmp(cell_text(18), "7") == 0;
}

static void test_grid_resized(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_grid },
    { 300, resized_update },
    { 400, resized_look },
    { 500, NULL },
  };

  write_manifest(FAKE_NOTES, "calendar", 1, g_templates);
  run(steps, 6);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_true(g_seen[0]);
}

/****************************************************************************
 * Name: test_grid_held
 *
 * Description:
 *   D held a second, the app answering nothing: the app is told once and
 *   stays on (its events never pile up past its queue).
 ****************************************************************************/

static void held_down(void)
{
  mark();
  input_key(&g_input, 'd', false, true);
}

static void held_up(void)
{
  int dir;

  input_key(&g_input, 'd', false, false);
  g_seen[0] = moved(&dir) == 1 && dir == PNUT_UI_INPUT_DIRECTION_RIGHT &&
              g_app.up;
}

static void test_grid_held(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_grid },
    { 300, held_down },
    { 1800, held_up },
    { 1900, NULL },
  };

  write_manifest(FAKE_NOTES, "calendar", 1, g_templates);
  run(steps, 6);
  assert_true(g_seen[0]);
}

/****************************************************************************
 * Name: test_grid_held_answered
 *
 * Description:
 *   D held 1.5 s, the app answering each move as it comes: one move, the
 *   key's repeats none (one a move would play many, the screen showing
 *   only where they ended); D pressed again, a second move.
 ****************************************************************************/

static void answered_down(void)
{
  mark();
  input_key(&g_input, 'd', false, true);
}

/* The app answers the move told, if one is */

static void answered_answer(void)
{
  if (grid()->asked)
    {
      answer();
    }
}

static void answered_up(void)
{
  int dir;

  input_key(&g_input, 'd', false, false);
  g_seen[0] = moved(&dir) == 1 && dir == PNUT_UI_INPUT_DIRECTION_RIGHT &&
              grid()->pending == 0;
}

static void answered_again(void)
{
  key('d', false);
}

static void answered_twice(void)
{
  int dir;

  g_seen[1] = moved(&dir) == 2 && dir == PNUT_UI_INPUT_DIRECTION_RIGHT;
}

static void test_grid_held_answered(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_grid },
    { 300, answered_down },
    { 400, answered_answer },
    { 900, answered_answer },
    { 1200, answered_answer },
    { 1500, answered_answer },
    { 1800, answered_up },
    { 1900, answered_answer },
    { 2000, answered_again },
    { 2100, answered_twice },
    { 2200, NULL },
  };

  write_manifest(FAKE_NOTES, "calendar", 1, g_templates);
  run(steps, 13);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
}

/****************************************************************************
 * Name: test_grid_owed
 *
 * Description:
 *   A move the app does not answer, another made meanwhile: after the time
 *   an answer may take, "Waiting for" over the board, and the one that
 *   waits is dropped.  The app's grid takes it off, and nothing more is
 *   told.  A move answered in time, the next is owed one of its own; Back
 *   too, which no grid answers.  A cell tapped is owed none.
 ****************************************************************************/

static bool waiting_up(void)
{
  return ui_top(&g_ui)->cls == &g_scr_opening;
}

static void owed_moves(void)
{
  mark();
  key('w', false);
  key('a', false);
}

static void owed_look(void)
{
  g_seen[0] = waiting_up();
  answer();
}

static void owed_gone(void)
{
  int dir;

  g_seen[1] = !waiting_up() && moved(&dir) == 1 && !grid()->asked &&
              grid()->pending == 0;
  owed_moves();
}

/* 300 ms on, of the 500 there are: the next has 500 of its own */

static void owed_answered(void)
{
  answer();
}

static void owed_afresh(void)
{
  int dir;

  g_seen[2] = !waiting_up() && moved(&dir) == 2 &&
              dir == PNUT_UI_INPUT_DIRECTION_LEFT;
  answer();
}

static void owed_cell(void)
{
  int16_t x;
  int16_t y;

  cell_at(6, &x, &y);
  tap(x, y);
}

static void owed_back(void)
{
  FAR const pnut_ui_input_t *in;

  g_seen[3] = !waiting_up() &&
              app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_CELL_CHOSEN,
                         &in) == 1;
  key('w', false);
  key(KEYMAP_F3, true);
}

static void owed_back_look(void)
{
  g_seen[4] = waiting_up();
}

static void test_grid_owed(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_grid },
    { 300, owed_moves },
    { 1000, owed_look },
    { 1100, owed_gone },
    { 1400, owed_answered },
    { 1800, owed_afresh },
    { 1850, owed_cell },
    { 2500, owed_back },
    { 2600, owed_answered },
    { 3300, owed_back_look },
    { 3400, NULL },
  };

  int i;

  ui_times_default(&g_times);
  g_times.busy = 500;
  write_manifest(FAKE_NOTES, "calendar", 1, g_templates);
  run(steps, 13);
  for (i = 0; i < 5; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_grid_sheet
 *
 * Description:
 *   The app asks something in place of its answer (no move left): the
 *   answer owed is over and the move that waited dropped.  The sheet
 *   closed, the next move is told at once.
 ****************************************************************************/

static void sheet_open(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = GRID + 1;
  in.sheet = true;
  in.which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  strcpy(in.content.confirm.question, "No moves left. Play again?");
  app_send_show(&g_app, &in);
}

static void sheet_look(void)
{
  g_seen[0] = !waiting_up() && !grid()->asked && grid()->pending == 0;
  key(KEYMAP_F3, true);
}

static void sheet_closed(void)
{
  mark();
  key('d', false);
}

static void sheet_told(void)
{
  int dir;

  g_seen[1] = moved(&dir) == 1 && dir == PNUT_UI_INPUT_DIRECTION_RIGHT;
}

static void test_grid_sheet(void **state)
{
  static const int templates[] =
  {
    PNUT_UI_TEMPLATE_UI_TEMPLATE_GRID, PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM
  };

  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_grid },
    { 300, owed_moves },
    { 400, sheet_open },
    { 1100, sheet_look },
    { 1200, sheet_closed },
    { 1300, sheet_told },
    { 1400, NULL },
  };

  ui_times_default(&g_times);
  g_times.busy = 500;
  write_manifest(FAKE_NOTES, "calendar", 2, templates);
  run(steps, 9);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
}

/****************************************************************************
 * Name: test_grid_invalid
 *
 * Description:
 *   Refused: no rows, 9 columns, more cells than the board holds, a style
 *   not of the four, 5 characters in a cell; as a sheet; an Update of
 *   another kind, or of a grid that does not hold together.
 ****************************************************************************/

static void show_bad(void)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_grid_t *g = &in.content.grid;

  memset(&in, 0, sizeof(in));
  in.screen = GRID;
  in.which_content = PNUT_UI_SHOW_REQUEST_GRID_TAG;
  board(g, 4);
  switch (g_bads)
    {
      case 0:
        g->rows = 0;
        break;

      case 1:
        g->columns = 9;
        break;

      case 2:
        g->rows = 3;
        break;

      case 3:
        g->cells[5].style = 4;
        break;

      case 4:
        strcpy(g->cells[5].text, "12345");
        break;

      default:
        in.sheet = true;
        break;
    }

  app_send_show(&g_app, &in);
}

static void update_bad(void)
{
  static pnut_ui_update_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = GRID;
  in.which_change = PNUT_UI_UPDATE_REQUEST_FORM_ROW_TAG;
  in.change.form_row.id = 1;
  app_send_update(&g_app, &in);
}

static void update_bad_grid(void)
{
  static pnut_ui_update_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = GRID;
  in.which_change = PNUT_UI_UPDATE_REQUEST_GRID_TAG;
  board(&in.change.grid, 4);
  in.change.grid.columns = 0;
  app_send_update(&g_app, &in);
}

static void test_grid_invalid(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_bad },
    { 300, NULL },
  };

  static const struct step_s update[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_grid },
    { 300, update_bad },
    { 400, NULL },
  };

  static const struct step_s update_grid[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_grid },
    { 300, update_bad_grid },
    { 400, NULL },
  };

  write_manifest(FAKE_NOTES, "calendar", 1, g_templates);
  for (g_bads = 0; g_bads < 6; g_bads++)
    {
      run(steps, 4);
      assert_int_equal(g_app.status, PNUT_STATUS_INVALID);
    }

  run(update, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_INVALID);
  run(update_grid, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_INVALID);
}

static int setup(void **state)
{
  fake_setup(state);
  memset(g_seen, 0, sizeof(g_seen));
  g_size = 4;
  g_plain = false;
  g_tiles = false;
  g_off = false;
  g_bads = 0;
  g_from = 0;
  return 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_grid_shown, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_grid_sizes, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_grid_tiles, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_grid_moves, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_grid_touch, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_grid_keys, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_grid_resized, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_grid_held, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_grid_held_answered, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_grid_owed, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_grid_sheet, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_grid_invalid, setup,
                                    fake_teardown),
  };

  return cmocka_run_group_tests_name("ui_grid", tests, NULL, NULL);
}
