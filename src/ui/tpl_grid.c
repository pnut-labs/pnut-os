/****************************************************************************
 * pnut-os/src/ui/tpl_grid.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Grid template, catalogue level 5 (ui.proto's UiGrid): rows by
 * columns of square cells, up to 8 by 8, each up to 4 characters in a
 * style, under a status line.  The cells are the app's: a steering key or
 * a swipe is a move, sent to the app (MOVE, one unanswered at most), and
 * the app owes the grid in answer (host.c), of which only the cells that
 * changed are drawn again, so that a move costs e-paper one partial
 * refresh.  A steering key held is one move: its repeats are not moves.  A
 * tap on a cell sends it, and is owed nothing; an option's letter typed on
 * the board chooses it.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "apptpl.h"
#include "blocks.h"
#include "describe.h"
#include "keymap.h"
#include "text.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The measures: the status line under the header, its text in from the
 * left; the board at least this far in from the sides and above the
 * softkeys, its cells at most 52 px (Twofold's squares), 4 px apart, 2 for
 * boards of more than 5; the outlines, thin (empty, plain) and thick
 * (bold, inverted); the room around a cell's text
 */

#define GRID_AREA_H     (320 - BLOCK_HEADER_H - BLOCK_FOOTER_H)
#define GRID_STATUS_H   20
#define GRID_PAD        8
#define GRID_MARGIN     4
#define GRID_SIDE_MAX   52
#define GRID_GAP        4
#define GRID_GAP_SMALL  2
#define GRID_THIN       1
#define GRID_THICK      2
#define GRID_INNER      1

/* A touch that moved this far between its press and its release is a
 * swipe; less, a tap
 */

#define GRID_SWIPE      24

/* A cell's characters, at most; its blocks' ids (its index added) */

#define GRID_CHARS      4
#define GRID_TAP_CELL   0x500

/* A cell's fonts, largest first (grid_font()): a bold one's four, a
 * plain one's two; the most characters the Numerals and large take, as
 * Game-2048 draws its tiles (2 to 64 in the Numerals, 128 and 512 in
 * large, 1024 in the text)
 */

#define GRID_FONTS      4
#define GRID_FONTS_PLAIN 2
#define GRID_NUM_CHARS  2
#define GRID_LARGE_CHARS 3

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR struct tpl_grid_s *grid_state(FAR struct screen_s *s)
{
  return &((FAR struct app_scr_s *)s->state)->t.grid;
}

static FAR lv_obj_t *grid_box(FAR lv_obj_t *parent, int32_t w, int32_t h)
{
  FAR lv_obj_t *box = lv_obj_create(parent);

  theme_box(box);
  lv_obj_set_size(box, w, h);
  return box;
}

/* A text's characters (UTF-8), counting each lead byte */

static size_t grid_chars(FAR const char *text)
{
  size_t n = 0;

  for (; *text != '\0'; text++)
    {
      n += ((uint8_t)*text & 0xc0) != 0x80;
    }

  return n;
}

/* Whether a grid holds together: 1 to 8 rows and columns, no more cells
 * than they make, each of a style and up to 4 characters
 */

static int grid_valid(FAR const pnut_ui_grid_t *g)
{
  pb_size_t i;

  if (g->rows < 1 || g->rows > TPL_GRID_SIDE || g->columns < 1 ||
      g->columns > TPL_GRID_SIDE ||
      g->cells_count > g->rows * g->columns)
    {
      return -EINVAL;
    }

  for (i = 0; i < g->cells_count; i++)
    {
      if ((uint32_t)g->cells[i].style > PNUT_UI_GRID_CELL_STYLE_INVERTED ||
          grid_chars(g->cells[i].text) > GRID_CHARS)
        {
          return -EINVAL;
        }
    }

  return 0;
}

/* Whether the Numerals draw every character of text, as app_text() gave
 * it (UTF-8)
 */

static bool grid_numerals(FAR const char *text)
{
  FAR const uint8_t *p = (FAR const uint8_t *)text;
  uint32_t cp;
  int n;

  while (*p != '\0')
    {
      if ((*p & 0xc0) == 0x80)
        {
          return false;           /* Not a character's first byte */
        }

      n  = *p < 0x80 ? 0 : *p < 0xe0 ? 1 : *p < 0xf0 ? 2 : 3;
      cp = *p & (n == 0 ? 0x7f : 0x3f >> n);
      for (p++; n > 0 && (*p & 0xc0) == 0x80; n--, p++)
        {
          cp = cp << 6 | (*p & 0x3f);
        }

      if (n > 0 || !describe_font_draws(&g_ui_num_s, cp))
        {
          return false;
        }
    }

  return true;
}

/* The font a cell's text is drawn in: the largest of its style's whose
 * line and text fit inside the outline, else the smallest (a text wider
 * than that is cut at the cell's sides).  A bold one's, as Game-2048's
 * tiles: the Numerals S (every character theirs, 2 at most), large's bold
 * (3 at most), the text's bold, Small; a plain one's: the text, Small.
 * The pack's, so listed here.
 */

static FAR const lv_font_t *grid_font(FAR struct tpl_grid_s *g,
                                      FAR const char *text, uint8_t style)
{
  FAR const lv_font_t * const plain[GRID_FONTS_PLAIN] =
  {
    &g_ui_text, &g_ui_small
  };

  FAR const lv_font_t * const bold[GRID_FONTS] =
  {
    &g_ui_num_s, &g_ui_large_bold, &g_ui_text_bold, &g_ui_small
  };

  FAR const lv_font_t * const *fonts;
  int32_t edge = style >= PNUT_UI_GRID_CELL_STYLE_BOLD ? GRID_THICK :
                                                         GRID_THIN;
  size_t chars = grid_chars(text);
  int n;
  int i;

  if (style == PNUT_UI_GRID_CELL_STYLE_PLAIN)
    {
      fonts = plain;
      n = GRID_FONTS_PLAIN;
    }
  else
    {
      fonts = bold;
      n = GRID_FONTS;
    }

  for (i = 0; i < n - 1; i++)
    {
      if ((fonts[i] == &g_ui_num_s &&
           (chars > GRID_NUM_CHARS || !grid_numerals(text))) ||
          (fonts[i] == &g_ui_large_bold && chars > GRID_LARGE_CHARS))
        {
          continue;
        }

      if (lv_font_get_line_height(fonts[i]) <= g->side - 2 * edge &&
          lv_text_get_width(text, strlen(text), fonts[i], 0) <=
          g->side - 2 * (edge + GRID_INNER))
        {
          break;
        }
    }

  return fonts[i];
}

/* A cell drawn as given, only if its text or its style changed: the same
 * cell again invalidates nothing
 */

static void grid_cell(FAR struct screen_s *s, FAR struct tpl_grid_s *g,
                      int i, FAR const pnut_ui_grid_cell_t *c)
{
  FAR char *text = s->ui->texts[2];
  FAR lv_obj_t *cell = g->cells[i];
  FAR lv_obj_t *label = lv_obj_get_child(cell, 0);
  uint8_t style = c != NULL ? (uint8_t)c->style :
                              PNUT_UI_GRID_CELL_STYLE_EMPTY;

  if (style == PNUT_UI_GRID_CELL_STYLE_EMPTY || c->text[0] == '\0')
    {
      text[0] = '\0';
    }
  else
    {
      app_text(c->text, text, UI_TEXT_MAX);
    }

  if (style == g->styles[i] && strcmp(lv_label_get_text(label), text) == 0)
    {
      return;
    }

  if (style != g->styles[i])
    {
      g->styles[i] = style;
      lv_obj_set_style_border_width(cell,
                                    style >= PNUT_UI_GRID_CELL_STYLE_BOLD ?
                                    GRID_THICK : GRID_THIN, 0);
      theme_inverted(cell, style == PNUT_UI_GRID_CELL_STYLE_INVERTED);
    }

  lv_obj_set_style_text_font(label, grid_font(g, text, style), 0);
  block_set_text(label, text);
}

/* The board made anew, its cells as the grid gives them: as large as the
 * area under the status line allows, centred
 */

static void grid_board(FAR struct screen_s *s, FAR struct tpl_grid_s *g,
                       FAR const pnut_ui_grid_t *in)
{
  int32_t room_h = GRID_AREA_H - GRID_STATUS_H - GRID_MARGIN;
  int32_t room_w = 240 - 2 * GRID_MARGIN;
  FAR lv_obj_t *cell;
  FAR lv_obj_t *label;
  int32_t w;
  int32_t h;
  int i;

  if (g->board != NULL)
    {
      lv_obj_delete(g->board);
    }

  memset(g->cells, 0, sizeof(g->cells));
  memset(g->styles, 0xff, sizeof(g->styles));    /* None drawn yet */
  g->rows    = in->rows;
  g->columns = in->columns;
  g->gap     = g->rows > 5 || g->columns > 5 ? GRID_GAP_SMALL : GRID_GAP;
  w = (room_w - (g->columns - 1) * g->gap) / g->columns;
  h = (room_h - (g->rows - 1) * g->gap) / g->rows;
  g->side = w < h ? w : h;
  if (g->side > GRID_SIDE_MAX)
    {
      g->side = GRID_SIDE_MAX;
    }

  w = g->columns * g->side + (g->columns - 1) * g->gap;
  h = g->rows * g->side + (g->rows - 1) * g->gap;
  g->board = grid_box(g->area, w, h);
  g->x = (240 - w) / 2;
  g->y = GRID_STATUS_H + (room_h - h) / 2;
  lv_obj_set_pos(g->board, g->x, g->y);

  for (i = 0; i < g->rows * g->columns; i++)
    {
      cell = grid_box(g->board, g->side, g->side);
      lv_obj_set_pos(cell, (i % g->columns) * (g->side + g->gap),
                     (i / g->columns) * (g->side + g->gap));
      lv_obj_set_style_border_color(cell, lv_color_black(), 0);
      label = lv_label_create(cell);
      theme_label(label, &g_ui_text);
      lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
      lv_label_set_text(label, "");
      lv_obj_center(label);
      g->cells[i] = cell;
      grid_cell(s, g, i, i < in->cells_count ? &in->cells[i] : NULL);
    }
}

static void grid_status(FAR struct screen_s *s, FAR struct tpl_grid_s *g,
                        FAR const char *status)
{
  block_set_text(g->status, app_text(status, s->ui->texts[1],
                                     UI_TEXT_MAX));
}

/* A move told the app, which answers with the grid; one made while
 * another is unanswered is kept, the last, and told once the answer comes
 */

static void grid_tell(FAR struct screen_s *s, FAR struct tpl_grid_s *g,
                      uint8_t direction)
{
  pnut_ui_input_t in;

  g->asked = true;
  memset(&in, 0, sizeof(in));
  in.action = PNUT_UI_INPUT_ACTION_MOVE;
  in.which_value = PNUT_UI_INPUT_DIRECTION_TAG;
  in.value.direction = direction;
  app_send_input(s, &in);
}

static void grid_move(FAR struct screen_s *s, FAR struct tpl_grid_s *g,
                      uint8_t direction)
{
  if (g->asked)
    {
      g->pending = direction;
      return;
    }

  grid_tell(s, g, direction);
}

/* A steering key: a move, but not its repeats while it is held.  Each
 * would be played, and the screen, which shows a move half a second after
 * its key, would show only where they ended: a key held is one move.
 */

static void grid_steer(FAR struct screen_s *s, FAR struct tpl_grid_s *g,
                       uint8_t direction)
{
  FAR struct input_s *in = s->ui->config.input;

  if (in == NULL || !input_repeated(in))
    {
      grid_move(s, g, direction);
    }
}

/* The cell under a point of the screen, or -1 (a gap, outside) */

static int grid_cell_at(FAR struct tpl_grid_s *g, FAR const lv_point_t *p)
{
  int32_t x = p->x - g->x;
  int32_t y = p->y - BLOCK_HEADER_H - g->y;
  int32_t step = g->side + g->gap;

  if (x < 0 || y < 0 || x % step >= g->side || y % step >= g->side ||
      x / step >= g->columns || y / step >= g->rows)
    {
      return -1;
    }

  return (y / step) * g->columns + x / step;
}

/* A touch on the area: let go where it was pressed, a tap on the cell
 * there (as a numbered block's, to its screen); moved far, a swipe its
 * way, unless a sheet or the views' menu is over the board
 */

static void grid_touched(FAR lv_event_t *e)
{
  FAR struct screen_s *s = lv_event_get_user_data(e);
  FAR struct app_scr_s *st = s->state;
  FAR struct tpl_grid_s *g = grid_state(s);
  lv_event_code_t code = lv_event_get_code(e);
  lv_point_t p;
  int32_t dx;
  int32_t dy;
  int i;

  lv_indev_get_point(lv_indev_active(), &p);
  if (code == LV_EVENT_PRESSED)
    {
      g->press   = p;
      g->pressed = true;
      return;
    }

  if (code != LV_EVENT_RELEASED || !g->pressed)
    {
      g->pressed = false;         /* Lost: the screen went */
      return;
    }

  g->pressed = false;
  dx = p.x - g->press.x;
  dy = p.y - g->press.y;
  if (abs(dx) < GRID_SWIPE && abs(dy) < GRID_SWIPE)
    {
      i = grid_cell_at(g, &g->press);
      if (i >= 0)
        {
          lv_obj_send_event(s->root, g_ui_event_block,
                            (FAR void *)(uintptr_t)(GRID_TAP_CELL + i));
        }

      return;
    }

  if (st->sheet.screen != 0 || st->menu.box != NULL)
    {
      return;
    }

  if (abs(dx) > abs(dy))
    {
      grid_move(s, g, dx > 0 ? PNUT_UI_INPUT_DIRECTION_RIGHT :
                               PNUT_UI_INPUT_DIRECTION_LEFT);
    }
  else
    {
      grid_move(s, g, dy > 0 ? PNUT_UI_INPUT_DIRECTION_DOWN :
                               PNUT_UI_INPUT_DIRECTION_UP);
    }
}

static int grid_check(FAR const pnut_ui_show_request_t *in)
{
  return grid_valid(&in->content.grid);
}

static int grid_build(FAR struct screen_s *s,
                      FAR const pnut_ui_show_request_t *in)
{
  FAR struct tpl_grid_s *g = grid_state(s);

  memset(g, 0, sizeof(*g));
  g->area = grid_box(s->root, 240, GRID_AREA_H);
  lv_obj_set_pos(g->area, 0, BLOCK_HEADER_H);
  lv_obj_add_flag(g->area, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(g->area, grid_touched, LV_EVENT_PRESSED, s);
  lv_obj_add_event_cb(g->area, grid_touched, LV_EVENT_RELEASED, s);
  lv_obj_add_event_cb(g->area, grid_touched, LV_EVENT_PRESS_LOST, s);

  g->status = lv_label_create(g->area);
  theme_label(g->status, &g_ui_text_bold);
  lv_label_set_long_mode(g->status, LV_LABEL_LONG_DOT);
  lv_obj_set_width(g->status, 240 - 2 * GRID_PAD);
  lv_label_set_text(g->status, "");
  lv_obj_set_pos(g->status, GRID_PAD,
                 (GRID_STATUS_H -
                  lv_font_get_line_height(&g_ui_text_bold)) / 2);
  grid_status(s, g, in->content.grid.status);

  grid_board(s, g, &in->content.grid);
  return 0;
}

/* The steering keys a move (held, one); Enter, E and the primary action
 * the app's; an option's letter the option, as Options would choose it
 */

static bool grid_key(FAR struct screen_s *s, uint8_t action, uint32_t ch)
{
  FAR struct app_scr_s *st = s->state;
  FAR struct tpl_grid_s *g = grid_state(s);
  int i;

  switch (action)
    {
      case UI_ACT_UP:
        grid_steer(s, g, PNUT_UI_INPUT_DIRECTION_UP);
        return true;

      case UI_ACT_DOWN:
        grid_steer(s, g, PNUT_UI_INPUT_DIRECTION_DOWN);
        return true;

      case UI_ACT_LEFT:
        grid_steer(s, g, PNUT_UI_INPUT_DIRECTION_LEFT);
        return true;

      case UI_ACT_RIGHT:
        grid_steer(s, g, PNUT_UI_INPUT_DIRECTION_RIGHT);
        return true;

      case UI_ACT_OPEN:
      case UI_ACT_SOFT_MIDDLE:
        if (app_primary_on(s))
          {
            app_input(s, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
          }

        return true;

      case UI_ACT_CHAR:
        for (i = 0; i < st->noptions; i++)
          {
            if (st->letters[i] != '\0' && (uint32_t)st->letters[i] == ch)
              {
                app_input(s, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 0,
                          st->option_ids[i]);
                return true;
              }
          }

        return false;

      default:
        return false;
    }
}

/* A cell tapped: sent, its number from 1 */

static void grid_event(FAR struct screen_s *s, uint16_t id)
{
  FAR struct tpl_grid_s *g = grid_state(s);

  if (id >= GRID_TAP_CELL && id < GRID_TAP_CELL + g->rows * g->columns)
    {
      app_input(s, PNUT_UI_INPUT_ACTION_CELL_CHOSEN,
                id - GRID_TAP_CELL + 1, 0);
    }
}

/* The app's grid: an answer to the move told, the cells that changed
 * drawn again (a grid of another size made anew), the status line; a move
 * made meanwhile told now.  One that does not hold together still answers
 * the move.
 */

static int grid_update(FAR struct screen_s *s,
                       FAR const pnut_ui_update_request_t *in)
{
  FAR struct tpl_grid_s *g = grid_state(s);
  FAR const pnut_ui_grid_t *grid = &in->change.grid;
  uint8_t pending;
  int ret = -EINVAL;
  int i;

  if (in->which_change != PNUT_UI_UPDATE_REQUEST_GRID_TAG)
    {
      return -EINVAL;
    }

  if (grid_valid(grid) == 0)
    {
      if (grid->rows != g->rows || grid->columns != g->columns)
        {
          grid_board(s, g, grid);
        }
      else
        {
          for (i = 0; i < g->rows * g->columns; i++)
            {
              grid_cell(s, g, i, i < grid->cells_count ?
                                 &grid->cells[i] : NULL);
            }
        }

      grid_status(s, g, grid->status);
      ret = 0;
    }

  if (g->asked)
    {
      g->asked = false;
      host_answered(&s->ui->host, false);
    }

  if (g->pending != 0)
    {
      pending = g->pending;
      g->pending = 0;
      grid_tell(s, g, pending);
    }

  return ret;
}

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct app_tpl_s g_tpl_grid =
{
  grid_check,
  grid_build,
  grid_key,
  grid_event,
  grid_update,
  NULL,
  NULL,
  N_("Select")                    /* Translated where drawn */
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void tpl_grid_drop(FAR struct screen_s *s, bool ended)
{
  FAR struct tpl_grid_s *g = grid_state(s);

  g->pending = 0;
  if (ended)
    {
      g->asked = false;
    }
}
