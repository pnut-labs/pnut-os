/****************************************************************************
 * pnut-os/src/ui/tpl_board.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Board template, catalogue level 7 (ui.proto's UiBoard): a game of
 * pieces on squares, up to 8 by 8, over a line of the app's words.  It
 * knows no game: the app says what each square shows, and gets the squares
 * the owner chooses, by a tap, a drag or the cursor, which is the system
 * UI's own.
 *
 * One square chosen, or move, is with the app at a time.  The next goes
 * once the app's board names the serial of the one before, and is read
 * against that board: a square chosen while another is marked picked up is
 * a move from it.  So two quick taps reach the app as a piece picked up and
 * its move, however late the app marks the piece.
 *
 * A board that takes typed moves (UiBoard's accept) gives the keys to its
 * line while its cursor is hidden.  What is typed is told the same way, in
 * turn with the squares: the line's text at each key, or, while an answer is
 * owed, once it comes, all of it by then.
 *
 * squares.c puts the squares together in pixels, and says which changed:
 * only those are drawn again.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pnut/log.h>

#include "app.h"
#include "apptpl.h"
#include "blocks.h"
#include "describe.h"
#include "keymap.h"
#include "text.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The measures: the line under the squares, its rule 2 px, its words in
 * from the sides; the most of it the words at its right take; what is
 * between them, and between the words and the icon, 11 px
 */

#define BOARD_AREA_H    (320 - BLOCK_HEADER_H - BLOCK_FOOTER_H)
#define BOARD_LINE_H    (BOARD_AREA_H - SQUARES_H)
#define BOARD_RULE_H    2
#define BOARD_PAD       8
#define BOARD_RIGHT_MAX 112
#define BOARD_GAP       8
#define BOARD_ICON      11
#define BOARD_ICON_GAP  4

/* What is typed: in from its frame's sides, before the words; its caret, in
 * the font's own characters
 */

#define BOARD_CHIP_PAD  4
#define BOARD_CHIP_GAP  6
#define BOARD_CARET     "|"

/* Its blocks' ids: a square tapped, its number from 0 added; a drag, whose
 * squares are in the state
 */

#define BOARD_ID_SQUARE 0x500
#define BOARD_ID_DRAG   0x600

/* Every mark there is; no picture on a square */

#define BOARD_MARKS     (PNUT_UI_BOARD_MARK_BOX | \
                         PNUT_UI_BOARD_MARK_TRIANGLES | \
                         PNUT_UI_BOARD_MARK_BRACKETS | \
                         PNUT_UI_BOARD_MARK_PICKED_UP | \
                         PNUT_UI_BOARD_MARK_DASHED)
#define BOARD_NONE      '.'

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR struct tpl_board_s *board_state(FAR struct screen_s *s)
{
  return &((FAR struct app_scr_s *)s->state)->t.board;
}

/* Labels, a character each (UTF-8): how many; and, with out, each as a
 * code point, 0 for a space and for one the phone does not draw
 * (describe_text() gives those back as other than they are)
 */

static int board_labels(FAR const char *text, FAR uint32_t *out)
{
  char one[8];
  char shown[4 * sizeof(one)];
  uint32_t cp;
  size_t len;
  size_t i;
  int n;

  if (out != NULL)
    {
      memset(out, 0, SQUARES_SIDE * sizeof(*out));
    }

  for (n = 0; *text != '\0'; text += len, n++)
    {
      cp = (uint8_t)*text;
      cp = cp < 0x80 ? cp : cp < 0xe0 ? cp & 0x1f : cp < 0xf0 ? cp & 0x0f :
                                                               cp & 0x07;
      for (len = 1; ((uint8_t)text[len] & 0xc0) == 0x80; len++)
        {
          cp = cp << 6 | ((uint8_t)text[len] & 0x3f);
        }

      if (out != NULL && n < SQUARES_SIDE && *text != ' ' &&
          len < sizeof(one))
        {
          for (i = 0; i < len; i++)
            {
              one[i] = text[i];
            }

          one[len] = '\0';
          describe_text(one, shown, sizeof(shown));
          out[n] = strcmp(one, shown) == 0 ? cp : 0;
        }
    }

  return n;
}

/* Whether a board holds together (UiBoard's MALFORMED) */

static int board_valid(FAR const pnut_ui_board_t *in)
{
  uint32_t squares = in->rows * in->columns;
  FAR const char *p;
  int picked = 0;
  pb_size_t i;

  if (in->rows < 1 || in->rows > SQUARES_SIDE || in->columns < 1 ||
      in->columns > SQUARES_SIDE || strlen(in->squares) > squares ||
      in->marks.size > squares ||
      (uint32_t)in->shade > PNUT_UI_BOARD_SHADE_SHADED_FIRST ||
      board_labels(in->row_labels, NULL) > in->rows ||
      board_labels(in->column_labels, NULL) > in->columns)
    {
      return -EINVAL;
    }

  for (p = in->accept; *p != '\0'; p++)
    {
      if (*p <= ' ' || *p > '~')
        {
          return -EINVAL;
        }
    }

  for (p = in->squares; *p != '\0'; p++)
    {
      if (*p != BOARD_NONE && !(*p >= 'A' && *p <= 'Z') &&
          !(*p >= 'a' && *p <= 'z'))
        {
          return -EINVAL;
        }
    }

  for (i = 0; i < in->marks.size; i++)
    {
      picked += (in->marks.bytes[i] & PNUT_UI_BOARD_MARK_PICKED_UP) != 0;
      if ((in->marks.bytes[i] & ~BOARD_MARKS) != 0 || picked > 1)
        {
          return -EINVAL;
        }
    }

  return 0;
}

/* A board as the app gave it, made whole and the same whatever way it was
 * said: every square with a letter and marks, no serial, nothing of what
 * its line takes, no byte left over from before, so that two boards that
 * show the same are the same bytes
 */

static void board_take(FAR pnut_ui_board_t *out,
                       FAR const pnut_ui_board_t *in)
{
  size_t squares = in->rows * in->columns;
  size_t i;

  memset(out, 0, sizeof(*out));
  out->rows    = in->rows;
  out->columns = in->columns;
  out->shade   = in->shade;
  strlcpy(out->pictures, in->pictures, sizeof(out->pictures));
  strlcpy(out->squares, in->squares, sizeof(out->squares));
  for (i = strlen(out->squares); i < squares; i++)
    {
      out->squares[i] = BOARD_NONE;
    }

  out->marks.size = squares;
  memcpy(out->marks.bytes, in->marks.bytes, in->marks.size);
  strlcpy(out->row_labels, in->row_labels, sizeof(out->row_labels));
  strlcpy(out->column_labels, in->column_labels,
          sizeof(out->column_labels));
  strlcpy(out->right, in->right, sizeof(out->right));
  out->has_line = true;
  if (in->has_line)
    {
      strlcpy(out->line.left, in->line.left, sizeof(out->line.left));
      strlcpy(out->line.icon, in->line.icon, sizeof(out->line.icon));
      strlcpy(out->line.after, in->line.after, sizeof(out->line.after));
      strlcpy(out->line.right, in->line.right, sizeof(out->line.right));
      out->line.inverted = in->line.inverted;
    }
}

/* Whether two boards' squares differ: their pictures or their marks.  The
 * words of the line alone ("Nothing to play there") are no move.
 */

static bool board_differs(FAR const pnut_ui_board_t *a,
                          FAR const pnut_ui_board_t *b)
{
  return a->rows != b->rows || a->columns != b->columns ||
         strcmp(a->pictures, b->pictures) != 0 ||
         strcmp(a->squares, b->squares) != 0 ||
         memcmp(a->marks.bytes, b->marks.bytes, sizeof(a->marks.bytes)) != 0;
}

/* The square marked picked up, from 1; 0: none */

static int board_picked(FAR const pnut_ui_board_t *in)
{
  int i;

  for (i = 0; i < in->marks.size; i++)
    {
      if ((in->marks.bytes[i] & PNUT_UI_BOARD_MARK_PICKED_UP) != 0)
        {
          return i + 1;
        }
    }

  return 0;
}

/* A part of the squares to draw again */

static void board_again(FAR struct tpl_board_s *b, FAR lv_area_t *area)
{
  lv_area_t at;

  lv_obj_get_coords(b->pic, &at);
  lv_area_move(area, at.x1, at.y1);
  lv_obj_invalidate_area(b->pic, area);
}

/* A square as the board has it now, drawn again only if a pixel of it
 * changed
 */

static void board_square(FAR struct tpl_board_s *b, int i)
{
  FAR const pnut_ui_board_t *in = &b->in;
  struct square_s sq;
  lv_area_t area;
  int row = i / in->columns;
  int column = i % in->columns;

  memset(&sq, 0, sizeof(sq));
  sq.shaded = in->shade != PNUT_UI_BOARD_SHADE_PLAIN &&
              (row + column) % 2 ==
              (in->shade == PNUT_UI_BOARD_SHADE_SHADED ? 1 : 0);
  sq.marks  = in->marks.bytes[i];
  sq.set    = b->set;
  sq.cell   = pictures_cell(b->set, in->squares[i]);
  sq.cursor = b->shown && i == b->cursor;
  sq.label  = row == in->rows - 1 ? b->column_labels[column] : 0;
  if (squares_square(&b->squares, i, &sq))
    {
      squares_area(&b->squares, i, &area);
      board_again(b, &area);
    }
}

static void board_squares(FAR struct tpl_board_s *b)
{
  lv_area_t area;
  int i;

  for (i = 0; i < b->in.rows * b->in.columns; i++)
    {
      board_square(b, i);
    }

  for (i = 0; b->squares.labelled && i < b->in.rows; i++)
    {
      if (squares_label(&b->squares, i, b->row_labels[i]))
        {
          squares_label_area(&b->squares, i, &area);
          board_again(b, &area);
        }
    }
}

/* The squares, as LVGL draws them: a mask of ink, in the colour the
 * screen's text has, over the screen's own
 */

static void board_draw(FAR lv_event_t *e)
{
  FAR struct tpl_board_s *b = lv_event_get_user_data(e);
  FAR lv_obj_t *pic = lv_event_get_current_target(e);
  lv_draw_image_dsc_t dsc;
  lv_area_t area;

  if (b->squares.px == NULL)
    {
      return;                     /* The screen is going */
    }

  lv_draw_image_dsc_init(&dsc);
  dsc.src     = &b->image;
  dsc.recolor = lv_obj_get_style_text_color(pic, LV_PART_MAIN);
  lv_obj_get_coords(pic, &area);
  lv_draw_image(lv_event_get_layer(e), &dsc, &area);
}

/* Some words of the line at x, cut to room; the pixels they take */

static int32_t board_words(FAR lv_obj_t *label, FAR const char *text,
                           int32_t x, int32_t room, bool right)
{
  char words[4 * sizeof(((FAR pnut_ui_board_line_t *)0)->left)];
  int32_t w;

  block_cut(text, &g_ui_small, 0, room, words, sizeof(words));
  w = lv_text_get_width(words, strlen(words), &g_ui_small, 0);
  block_set_text(label, words);
  lv_obj_set_pos(label, right ? x - w : x,
                 (BOARD_LINE_H - BOARD_RULE_H -
                  lv_font_get_line_height(&g_ui_small)) / 2);
  return w;
}

/* What is typed, at the line's left, the other way round than the line, a
 * caret after it while the keys type.  Whole: TPL_BOARD_TYPED characters
 * are less than half the line.  The pixels it takes, with the gap after it;
 * 0 for nothing typed.
 */

static int32_t board_chip(FAR struct tpl_board_s *b)
{
  bool inverted = b->in.line.inverted;
  char words[TPL_BOARD_TYPED + sizeof(BOARD_CARET)];

  if (b->typed.len == 0)
    {
      lv_obj_add_flag(b->chip, LV_OBJ_FLAG_HIDDEN);
      return 0;
    }

  snprintf(words, sizeof(words), "%s%s", b->typed.text,
           b->shown ? "" : BOARD_CARET);
  block_set_text(b->chip, words);
  lv_obj_set_style_bg_color(b->chip, inverted ? lv_color_white() :
                                                lv_color_black(), 0);
  lv_obj_set_style_text_color(b->chip, inverted ? lv_color_black() :
                                                  lv_color_white(), 0);
  lv_obj_remove_flag(b->chip, LV_OBJ_FLAG_HIDDEN);
  return lv_text_get_width(words, strlen(words), &g_ui_small, 0) +
         2 * BOARD_CHIP_PAD + BOARD_CHIP_GAP;
}

/* The line: the words at its right whole, up to about half of it; what is
 * typed; the words at the left, the icon and those after it in what is left
 */

static void board_line(FAR struct screen_s *s, FAR struct tpl_board_s *b)
{
  FAR const pnut_ui_board_line_t *l = &b->in.line;
  FAR const char *icon = app_icon(l->icon);
  FAR char *text = s->ui->texts[0];
  int32_t x = BOARD_PAD;
  int32_t end;
  int32_t w;

  theme_inverted(b->line, l->inverted);
  w = board_words(b->right, app_text(l->right, text, UI_TEXT_MAX),
                  240 - BOARD_PAD, BOARD_RIGHT_MAX, true);
  end = 240 - BOARD_PAD - (w > 0 ? w + BOARD_GAP : 0);
  x  += board_chip(b);
  if (x + BOARD_ICON > end)
    {
      icon = NULL;                /* No room left */
    }

  w = board_words(b->left, app_text(l->left, text, UI_TEXT_MAX), x,
                  end - x - (icon != NULL ? BOARD_ICON + BOARD_ICON_GAP :
                                            0), false);
  x += w > 0 ? w + BOARD_ICON_GAP : 0;
  block_set_text(b->icon, icon != NULL ? icon : "");
  lv_obj_set_pos(b->icon, x, (BOARD_LINE_H - BOARD_RULE_H - BOARD_ICON) / 2);
  x += icon != NULL ? BOARD_ICON + BOARD_ICON_GAP : 0;
  board_words(b->after, app_text(l->after, text, UI_TEXT_MAX), x, end - x,
              false);
}

/* The squares in the screen's colours, whatever the theme makes them; or,
 * for a set that keeps its own (the manifest's keep_colours), ink on paper
 * always.  Drawn again only when that changes: not on e-paper's one theme.
 */

static void board_colours(FAR struct tpl_board_s *b)
{
  bool keep = b->set != NULL && b->set->set.keep_colours;

  if (keep == b->keep)
    {
      return;
    }

  b->keep = keep;
  if (keep)
    {
      lv_obj_set_style_bg_color(b->pic, lv_color_white(), 0);
      lv_obj_set_style_bg_opa(b->pic, LV_OPA_COVER, 0);
      lv_obj_set_style_text_color(b->pic, lv_color_black(), 0);
    }
  else
    {
      lv_obj_set_style_bg_opa(b->pic, LV_OPA_TRANSP, 0);
      lv_obj_remove_local_style_prop(b->pic, LV_STYLE_TEXT_COLOR, 0);
    }
}

/* The pictures the board names.  Its app's manifest lists them (host.c has
 * asked); a file that gives none is logged once, for the app's developer,
 * and the board drawn without.  A set that cannot be read for now (no
 * memory) is asked for again with the app's next board, the same one too.
 */

static void board_set(FAR struct screen_s *s, FAR struct tpl_board_s *b)
{
  FAR struct ui_s *ui = s->ui;
  FAR struct pictures_s *set = NULL;

  if (b->in.pictures[0] != '\0' &&
      host_pictures(&ui->host, b->in.pictures, &set) < 0)
    {
      set = NULL;
    }

  pictures_put(b->set);
  b->set = set;
  board_colours(b);
}

/* The board as the app gives it now (it holds together): drawn where it
 * differs.  Whether its squares do.
 */

static bool board_show(FAR struct screen_s *s, FAR struct tpl_board_s *b,
                       FAR const pnut_ui_board_t *in)
{
  bool labelled = in->row_labels[0] != '\0';
  bool first = b->in.rows == 0;
  bool differs;
  bool again;
  bool right;

  board_take(&b->next, in);
  again = b->set == NULL && b->next.pictures[0] != '\0';
  if (!first && !again && memcmp(&b->next, &b->in, sizeof(b->in)) == 0)
    {
      return false;
    }

  /* A board of another size is another board: the squares that wait, and
   * the one under a finger, were of the one that goes
   */

  if (b->next.rows != b->in.rows || b->next.columns != b->in.columns)
    {
      b->nwaiting = 0;
      b->pressed  = false;
    }

  differs = board_differs(&b->next, &b->in);
  right = strcmp(b->in.right, b->next.right) != 0;
  again = again || strcmp(b->in.pictures, b->next.pictures) != 0;
  b->in = b->next;
  if (again)
    {
      board_set(s, b);
    }

  board_labels(b->in.row_labels, b->row_labels);
  board_labels(b->in.column_labels, b->column_labels);
  if (b->in.rows != b->squares.rows || b->in.columns != b->squares.columns ||
      labelled != b->squares.labelled)
    {
      squares_place(&b->squares, b->in.rows, b->in.columns, labelled);
      lv_obj_invalidate(b->pic);
      if (b->cursor >= b->in.rows * b->in.columns)
        {
          b->cursor = 0;
        }
    }

  board_squares(b);
  board_line(s, b);
  if (right)
    {
      app_right_changed(s);
    }

  return differs;
}

/* A square chosen, or a drag, told the app: read against the board as it
 * stands
 */

static void board_tell_square(FAR struct screen_s *s,
                              FAR struct tpl_board_s *b,
                              FAR const struct tpl_board_act_s *act)
{
  int picked = board_picked(&b->in);
  pnut_ui_input_t in;

  memset(&in, 0, sizeof(in));
  in.action = PNUT_UI_INPUT_ACTION_PIECE_MOVED;
  in.square = act->square;
  if (act->from != 0)
    {
      in.from = act->from;
    }
  else if (picked != 0 && picked != act->square)
    {
      in.from = picked;
    }
  else
    {
      in.action = PNUT_UI_INPUT_ACTION_SQUARE_CHOSEN;
    }

  in.serial = b->asked;
  app_send_input(s, &in);
}

/* The next of those that wait told, once nothing told is unanswered: its
 * answer is owed (host.c).  One that waited was made by the owner's hand all
 * the same, though no key or touch is in hand as it goes.
 */

static void board_next(FAR struct screen_s *s, FAR struct tpl_board_s *b)
{
  FAR struct ui_s *ui = s->ui;
  bool was = ui->by_hand;
  struct tpl_board_act_s act;

  if (b->asked != 0 || b->nwaiting == 0)
    {
      return;
    }

  act = b->waiting[0];
  b->nwaiting--;
  memmove(&b->waiting[0], &b->waiting[1],
          b->nwaiting * sizeof(b->waiting[0]));

  b->asked     = host_serial(&ui->host);
  b->sent      = act.kind;
  b->answer_by = display_answer_by(&ui->display);
  ui->by_hand  = act.by_hand;
  if (act.kind == TPL_BOARD_SQUARE)
    {
      board_tell_square(s, b, &act);
    }
  else
    {
      b->typed.told   = act.kind == TPL_BOARD_SUBMIT ? act.square :
                                                       b->typed.len;
      b->typed.cut    = false;
      b->typed.serial = b->asked;
      app_text_board(s, b->typed.text, b->typed.told,
                     act.kind == TPL_BOARD_SUBMIT, b->asked);
    }

  ui->by_hand = was;
}

/* Those of a kind that wait: how many; where the first is, or -1 */

static int board_waiting(FAR const struct tpl_board_s *b, uint8_t kind,
                         FAR int *first)
{
  int count = 0;
  int i;

  *first = -1;
  for (i = b->nwaiting - 1; i >= 0; i--)
    {
      if (b->waiting[i].kind == kind)
        {
          *first = i;
          count++;
        }
    }

  return count;
}

/* The text of a kind that waits (one at most) taken back */

static void board_unwait(FAR struct tpl_board_s *b, uint8_t kind)
{
  int i;

  if (board_waiting(b, kind, &i) > 0)
    {
      b->nwaiting--;
      memmove(&b->waiting[i], &b->waiting[i + 1],
              (b->nwaiting - i) * sizeof(b->waiting[0]));
    }
}

/* One more made, by the hand that is at work: told now, or after those
 * before it
 */

static void board_wait(FAR struct screen_s *s, FAR struct tpl_board_s *b,
                       uint8_t kind, int from, int square)
{
  FAR struct tpl_board_act_s *act = &b->waiting[b->nwaiting++];

  act->kind    = kind;
  act->from    = from;
  act->square  = square;
  act->by_hand = ui_by_hand(s->ui);
  board_next(s, b);
}

/* Whether another may be chosen: past those that wait it does nothing */

static bool board_room(FAR const struct tpl_board_s *b)
{
  int i;

  return b->asked == 0 ||
         board_waiting(b, TPL_BOARD_SQUARE, &i) < TPL_BOARD_WAITING;
}

/* A square chosen (from 0), or a drag to it */

static void board_choose(FAR struct screen_s *s, FAR struct tpl_board_s *b,
                         int from, int square)
{
  if (board_room(b))
    {
      board_wait(s, b, TPL_BOARD_SQUARE, from, square);
    }
}

/* Whether the board takes typed moves */

static bool board_takes(FAR const struct tpl_board_s *b)
{
  return b->accept[0] != '\0';
}

/* The typed line, or who has the keys, changed: drawn, the softkeys that
 * follow it too, and the keys given.  As an app's request asks (now), or in
 * a key's or a tap's handler, which the old softkeys outlive.
 */

static void board_line_changed(FAR struct screen_s *s,
                               FAR struct tpl_board_s *b, bool now)
{
  board_line(s, b);
  if (now)
    {
      app_right_changed(s);
    }
  else
    {
      app_middle_changed(s);
    }

  tpl_board_typing(s);
}

/* The cursor on a square (from 0), shown or not, and the app told where
 * it is (0: hidden)
 */

static void board_cursor(FAR struct screen_s *s, FAR struct tpl_board_s *b,
                         int square, bool shown)
{
  FAR struct app_scr_s *st = s->state;
  int before = b->cursor;
  bool told = b->shown || shown;
  bool turned = b->shown != shown;
  bool own = st->middle[0] != '\0' || st->middle_icon != NULL;
  pnut_ui_input_t in;

  b->cursor = square;
  b->shown  = shown;
  if (told)
    {
      board_square(b, before);
      board_square(b, square);
      if (turned && board_takes(b))
        {
          board_line_changed(s, b, false);
        }
      else if (turned && !own)
        {
          app_middle_changed(s);      /* Select comes or goes with it */
        }

      memset(&in, 0, sizeof(in));
      in.action = PNUT_UI_INPUT_ACTION_CURSOR_MOVED;
      in.square = shown ? square + 1 : 0;
      app_send_input(s, &in);
    }
}

/* The typed line edited by the owner: drawn at once, and told, all of it,
 * after what waits already.  A text submitted that waits and was cut into
 * is no longer what the owner meant.
 */

static void board_edited(FAR struct screen_s *s, FAR struct tpl_board_s *b)
{
  FAR struct tpl_board_typed_s *t = &b->typed;
  int i;

  t->text[t->len] = '\0';
  if (t->told > t->len)
    {
      t->told = t->len;
      t->cut  = true;
    }

  if (board_waiting(b, TPL_BOARD_SUBMIT, &i) > 0 &&
      b->waiting[i].square > t->len)
    {
      board_unwait(b, TPL_BOARD_SUBMIT);
    }

  board_line_changed(s, b, false);
  board_unwait(b, TPL_BOARD_LIVE);
  board_wait(s, b, TPL_BOARD_LIVE, 0, 0);
}

/* A character typed, if the line takes it and has room.  The notification
 * centre's chord types one too, which is never the line's, however it came.
 */

static void board_type(FAR struct screen_s *s, FAR struct tpl_board_s *b,
                       uint32_t ch)
{
  FAR struct input_s *in = s->ui->config.input;

  if (ch > ' ' && ch <= '~' && strchr(b->accept, (int)ch) != NULL &&
      ch != keymap_centre(in != NULL ? input_layout(in) : NULL) &&
      b->typed.len < b->max)
    {
      b->typed.text[b->typed.len++] = (char)ch;
      board_edited(s, b);
    }
}

/* The typed line submitted, once until it is answered, and not while the
 * app's action is off
 */

static void board_submit(FAR struct screen_s *s, FAR struct tpl_board_s *b)
{
  int i;

  if (app_primary_on(s) &&
      (b->asked == 0 || b->sent != TPL_BOARD_SUBMIT) &&
      board_waiting(b, TPL_BOARD_SUBMIT, &i) == 0)
    {
      board_unwait(b, TPL_BOARD_LIVE);
      board_wait(s, b, TPL_BOARD_SUBMIT, 0, b->typed.len);
    }
}

/* The text the app was last told of, under this serial, taken off the line,
 * as it asks (clear): what was typed since stays.  Cut into since, all of it
 * goes: what stands there mends a text that is played.  Whether there was
 * any.
 */

static bool board_played(FAR struct tpl_board_s *b, uint32_t serial)
{
  FAR struct tpl_board_typed_s *t = &b->typed;
  uint8_t told = t->cut ? t->len : t->told;
  int i;

  if (t->told == 0 || serial != t->serial)
    {
      return false;
    }

  t->len -= told;
  t->told = 0;
  memmove(t->text, t->text + told, t->len + 1);
  if (board_waiting(b, TPL_BOARD_SUBMIT, &i) > 0)
    {
      if (b->waiting[i].square > told)
        {
          b->waiting[i].square -= told;
        }
      else
        {
          board_unwait(b, TPL_BOARD_SUBMIT);
        }
    }

  if (t->len == 0)
    {
      board_unwait(b, TPL_BOARD_LIVE);  /* Empty, as the app knows */
    }

  return true;
}

/* What the board's line takes now, and what the app has played of it, from
 * its Show or its Update; a board that takes typed moves no longer has
 * nothing typed.  Whether anything typed went.
 */

static bool board_line_set(FAR struct screen_s *s, FAR struct tpl_board_s *b,
                           FAR const pnut_ui_board_t *in)
{
  bool had = board_takes(b);
  bool went = in->clear && board_played(b, in->answers);

  strlcpy(b->accept, in->accept, sizeof(b->accept));
  b->max = in->max == 0 || in->max > TPL_BOARD_TYPED ? TPL_BOARD_TYPED :
                                                       in->max;
  if (!board_takes(b))
    {
      went = went || b->typed.len > 0;
      memset(&b->typed, 0, sizeof(b->typed));
      board_unwait(b, TPL_BOARD_LIVE);
      board_unwait(b, TPL_BOARD_SUBMIT);
    }

  if (went || board_takes(b) != had)
    {
      board_line_changed(s, b, true);
    }

  return went;
}

/* A steering key: a step, or the cursor shown where it is; nothing at the
 * edge
 */

static void board_steer(FAR struct screen_s *s, FAR struct tpl_board_s *b,
                        int rows, int columns)
{
  int row = b->cursor / b->in.columns;
  int column = b->cursor % b->in.columns;

  if (!b->shown)
    {
      board_cursor(s, b, b->cursor, true);
      return;
    }

  row += rows;
  column += columns;
  if (row >= 0 && row < b->in.rows && column >= 0 &&
      column < b->in.columns)
    {
      board_cursor(s, b, row * b->in.columns + column, true);
    }
}

/* Space: the cursor shown where it is, or hidden, once however long the key
 * is held
 */

static void board_space(FAR struct screen_s *s, FAR struct tpl_board_s *b)
{
  FAR struct input_s *in = s->ui->config.input;

  if (in == NULL || !input_repeated(in))
    {
      board_cursor(s, b, b->cursor, !b->shown);
    }
}

/* The app's own action, told with the cursor's square */

static void board_middle(FAR struct screen_s *s, FAR struct tpl_board_s *b)
{
  pnut_ui_input_t in;

  if (app_primary_on(s))
    {
      memset(&in, 0, sizeof(in));
      in.action = PNUT_UI_INPUT_ACTION_MIDDLE;
      in.square = b->shown ? b->cursor + 1 : 0;
      app_send_input(s, &in);
    }
}

/* The square under a point of the screen, from 0, or -1 */

static int board_at(FAR struct tpl_board_s *b, FAR const lv_point_t *p)
{
  return squares_at(&b->squares, p->x, p->y - BLOCK_HEADER_H);
}

/* A touch on the squares: let go on the square it was pressed on, or less
 * than half a square away, a tap; on another, a drag; off them, nothing.
 * To its screen as a tapped block's are, so that a key's or a tap's rules
 * hold for a drag too.
 */

static void board_touched(FAR lv_event_t *e)
{
  FAR struct screen_s *s = lv_event_get_user_data(e);
  FAR struct tpl_board_s *b = board_state(s);
  lv_event_code_t code = lv_event_get_code(e);
  lv_point_t p;
  uint16_t id;
  int from;
  int to;

  lv_indev_get_point(lv_indev_active(), &p);
  if (code == LV_EVENT_PRESSED)
    {
      b->press   = p;
      b->pressed = true;
      return;
    }

  if (code != LV_EVENT_RELEASED || !b->pressed)
    {
      b->pressed = false;         /* Lost: the screen went */
      return;
    }

  b->pressed = false;
  from = board_at(b, &b->press);
  to   = board_at(b, &p);
  if (LV_ABS(p.x - b->press.x) < b->squares.side / 2 &&
      LV_ABS(p.y - b->press.y) < b->squares.side / 2)
    {
      to = from;
    }

  if (from < 0 || to < 0)
    {
      return;
    }

  id = BOARD_ID_SQUARE + to;
  if (to != from)
    {
      b->drag.from   = from + 1;
      b->drag.square = to + 1;
      id = BOARD_ID_DRAG;
    }

  lv_obj_send_event(s->root, g_ui_event_block, (FAR void *)(uintptr_t)id);
}

static int board_check(FAR const pnut_ui_show_request_t *in)
{
  FAR const pnut_ui_board_t *b = &in->content.board;

  return board_valid(b) < 0 || in->focus > b->rows * b->columns ? -EINVAL :
                                                                  0;
}

static FAR lv_obj_t *board_box(FAR lv_obj_t *parent, int32_t y, int32_t h)
{
  FAR lv_obj_t *box = lv_obj_create(parent);

  theme_box(box);
  lv_obj_set_pos(box, 0, y);
  lv_obj_set_size(box, 240, h);
  return box;
}

static FAR lv_obj_t *board_label(FAR lv_obj_t *parent,
                                 FAR const lv_font_t *font)
{
  FAR lv_obj_t *label = lv_label_create(parent);

  theme_label(label, font);
  lv_label_set_text(label, "");
  return label;
}

static int board_build(FAR struct screen_s *s,
                       FAR const pnut_ui_show_request_t *in)
{
  FAR struct tpl_board_s *b = board_state(s);

  /* The pixels of the Board it takes the place of, if there was one */

  memset(b, 0, sizeof(*b));
  b->squares.px = s->ui->squares != NULL ? s->ui->squares :
                                           malloc(SQUARES_W * SQUARES_H);
  s->ui->squares = NULL;
  if (b->squares.px == NULL)
    {
      return -ENOMEM;
    }

  /* The one kind of screen there is so far has one bit; one with greys
   * takes the shade as a grey
   */

  b->squares.grey = LV_COLOR_DEPTH > 1;
  b->image.header.magic  = LV_IMAGE_HEADER_MAGIC;
  b->image.header.cf     = LV_COLOR_FORMAT_A8;
  b->image.header.w      = SQUARES_W;
  b->image.header.h      = SQUARES_H;
  b->image.header.stride = SQUARES_W;
  b->image.data_size     = SQUARES_W * SQUARES_H;
  b->image.data          = b->squares.px;

  b->area = board_box(s->root, BLOCK_HEADER_H, BOARD_AREA_H);
  b->pic  = board_box(b->area, 0, SQUARES_H);
  lv_obj_add_event_cb(b->pic, board_draw, LV_EVENT_DRAW_MAIN, b);
  lv_obj_add_flag(b->pic, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(b->pic, board_touched, LV_EVENT_PRESSED, s);
  lv_obj_add_event_cb(b->pic, board_touched, LV_EVENT_RELEASED, s);
  lv_obj_add_event_cb(b->pic, board_touched, LV_EVENT_PRESS_LOST, s);

  block_rule(b->area, 0, SQUARES_H, 240, false);
  b->line  = board_box(b->area, SQUARES_H + BOARD_RULE_H,
                       BOARD_LINE_H - BOARD_RULE_H);
  b->chip  = board_label(b->line, &g_ui_small);
  lv_obj_set_pos(b->chip, BOARD_PAD,
                 (BOARD_LINE_H - BOARD_RULE_H -
                  lv_font_get_line_height(&g_ui_small)) / 2);
  lv_obj_set_style_pad_hor(b->chip, BOARD_CHIP_PAD, 0);
  lv_obj_set_style_bg_opa(b->chip, LV_OPA_COVER, 0);
  b->left  = board_label(b->line, &g_ui_small);
  b->icon  = board_label(b->line, &g_ui_icons_11);
  b->after = board_label(b->line, &g_ui_small);
  b->right = board_label(b->line, &g_ui_small);

  b->cursor = in->focus != 0 ? in->focus - 1 : 0;
  b->shown  = in->content.board.accept[0] == '\0';
  board_show(s, b, &in->content.board);
  board_line_set(s, b, &in->content.board);
  return 0;
}

static void board_leave(FAR struct screen_s *s)
{
  FAR struct tpl_board_s *b = board_state(s);

  pictures_put(b->set);
  b->set = NULL;
  b->nwaiting = 0;
  free(b->squares.px);
  b->squares.px = NULL;
}

/* The steering keys move the cursor; Enter and E choose its square, and so
 * does the middle softkey when the app has no action of its own; hidden,
 * Enter is the app's action.  Space hides it and shows it, so that the
 * app's action has a key where the middle softkey has none.  An option's
 * letter the option.
 *
 * On a board that takes typed moves, the cursor hidden, the keys type; the
 * middle softkey, and Enter then, submit what is typed, if anything is.
 */

static bool board_key(FAR struct screen_s *s, uint8_t action, uint32_t ch)
{
  FAR struct app_scr_s *st = s->state;
  FAR struct tpl_board_s *b = board_state(s);
  bool own = st->middle[0] != '\0' || st->middle_icon != NULL;
  bool typed = b->typed.len > 0;
  int i;

  switch (action)
    {
      case UI_ACT_UP:
        board_steer(s, b, -1, 0);
        return true;

      case UI_ACT_DOWN:
        board_steer(s, b, 1, 0);
        return true;

      case UI_ACT_LEFT:
        board_steer(s, b, 0, -1);
        return true;

      case UI_ACT_RIGHT:
        board_steer(s, b, 0, 1);
        return true;

      case UI_ACT_OPEN:
      case UI_ACT_CONFIRM:
      case UI_ACT_SOFT_MIDDLE:
        if (b->shown && (action == UI_ACT_OPEN || (!own && !typed)))
          {
            board_choose(s, b, 0, b->cursor + 1);
          }
        else if (typed)
          {
            board_submit(s, b);
          }
        else if (own)
          {
            board_middle(s, b);
          }

        return true;

      case UI_ACT_PAGE_NEXT:
      case UI_ACT_PAGE_PREV:
        board_space(s, b);
        return true;

      case UI_ACT_DELETE:
        if (typed)
          {
            b->typed.len--;
            board_edited(s, b);
          }

        return true;

      case UI_ACT_CLEAR:
        tpl_board_clear(s);
        return true;

      case UI_ACT_LEAVE_FIELD:

        /* Find and Q: the line has no other place to leave to, so back */

        app_input(s, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
        return true;

      case UI_ACT_CHAR:
        if (board_takes(b))
          {
            if (ch == ' ')
              {
                board_space(s, b);
              }
            else if (s->typing)   /* Else the cursor has the keys */
              {
                board_type(s, b, ch);
              }

            return true;
          }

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

/* A square tapped, or a piece dragged: the cursor hides, on the square
 * where it ended, where the next steering key shows it
 */

static void board_event(FAR struct screen_s *s, uint16_t id)
{
  FAR struct tpl_board_s *b = board_state(s);
  int from = 0;
  int square;

  if (id == BOARD_ID_DRAG)
    {
      from   = b->drag.from;
      square = b->drag.square;
    }
  else if (id >= BOARD_ID_SQUARE &&
           id < BOARD_ID_SQUARE + b->in.rows * b->in.columns)
    {
      square = id - BOARD_ID_SQUARE + 1;
    }
  else
    {
      return;
    }

  if (board_room(b))
    {
      board_cursor(s, b, square - 1, false);
      board_choose(s, b, from, square);
    }
}

/* The app's board.  One that names what was told answers it: a full refresh
 * due may come with it, once it leaves no piece picked up (RFC 0019), but
 * never with a text's as it is typed; and the next that waits goes.  Any
 * other is the answer to Back, if that is owed, whatever else is: Back has
 * no serial for it to name, and an app that sends boards is not hung.  Else
 * it is the app's own.
 */

static int board_update(FAR struct screen_s *s,
                        FAR const pnut_ui_update_request_t *in)
{
  FAR struct tpl_board_s *b = board_state(s);
  FAR const pnut_ui_board_t *board = &in->change.board;
  bool changed;
  bool answers;

  if (in->which_change != PNUT_UI_UPDATE_REQUEST_BOARD_TAG ||
      board_valid(board) < 0)
    {
      return -EINVAL;
    }

  changed = board_show(s, b, board);
  changed = board_line_set(s, b, board) || changed;
  answers = b->asked != 0 && board->answers == b->asked;
  if (answers)
    {
      display_judge(&s->ui->display, b->answer_by,
                    changed && b->sent != TPL_BOARD_LIVE &&
                    board_picked(&b->in) == 0);
      b->asked = 0;
      host_answered(&s->ui->host, false);
      board_next(s, b);
    }
  else
    {
      host_answered(&s->ui->host, true);
    }

  return 0;
}

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct app_tpl_s g_tpl_board =
{
  board_check,
  board_build,
  board_key,
  board_event,
  board_update,
  NULL,
  board_leave,
  N_("Select")                    /* Translated where drawn */
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

FAR const char *tpl_board_middle(FAR struct screen_s *s)
{
  FAR struct tpl_board_s *b = board_state(s);

  return b->typed.len > 0 ? UI_T_OK :
         b->shown ? _(g_tpl_board.middle) : "";
}

FAR const char *tpl_board_right(FAR struct screen_s *s)
{
  FAR struct tpl_board_s *b = board_state(s);

  return b->typed.len > 0 ? UI_T_CLEAR :
         b->in.right[0] == '\0' ? UI_T_BACK :
         app_text(b->in.right, s->ui->texts[0], UI_TEXT_MAX);
}

void tpl_board_typing(FAR struct screen_s *s)
{
  FAR struct tpl_board_s *b = board_state(s);

  if (((FAR struct app_scr_s *)s->state)->sheet.screen == 0)
    {
      ui_typing_board(s, board_takes(b) && !b->shown, b->typed.len > 0);
    }
}

bool tpl_board_filled(FAR struct screen_s *s)
{
  return board_state(s)->typed.len > 0;
}

bool tpl_board_clear(FAR struct screen_s *s)
{
  FAR struct tpl_board_s *b = board_state(s);
  bool typed = b->typed.len > 0;

  if (typed)
    {
      b->typed.len = 0;
      board_edited(s, b);
    }

  return typed;
}

void tpl_board_drop(FAR struct screen_s *s, bool ended)
{
  FAR struct tpl_board_s *b = board_state(s);

  b->nwaiting = 0;
  if (ended)
    {
      b->asked = 0;
    }
}

bool tpl_board_keep(FAR struct screen_s *old,
                    FAR const pnut_ui_show_request_t *in,
                    FAR struct tpl_board_keep_s *keep)
{
  FAR struct app_scr_s *st = old->state;
  FAR struct tpl_board_s *b = board_state(old);
  FAR const pnut_ui_board_t *board = &in->content.board;

  memset(keep, 0, sizeof(*keep));
  if (st->tpl != &g_tpl_board ||
      in->which_content != PNUT_UI_SHOW_REQUEST_BOARD_TAG)
    {
      return false;
    }

  old->ui->squares = b->squares.px;
  b->squares.px = NULL;
  if (st->screen != in->screen)
    {
      return false;
    }

  keep->cursor = b->cursor;
  keep->shown  = b->shown;
  keep->line   = board_takes(b);
  keep->typed  = b->typed;
  if (b->asked != 0 && board->answers == b->asked)
    {
      board_take(&b->next, board);
      keep->answered  = true;
      keep->answer_by = b->answer_by;
      keep->counts    = b->sent != TPL_BOARD_LIVE &&
                        (board_differs(&b->next, &b->in) ||
                         (board->clear && b->typed.told > 0 &&
                          b->typed.serial == b->asked)) &&
                        board_picked(&b->next) == 0;
      if (b->next.rows == b->in.rows && b->next.columns == b->in.columns)
        {
          keep->nwaiting = b->nwaiting;
          memcpy(keep->waiting, b->waiting, sizeof(keep->waiting));
        }
    }

  return true;
}

void tpl_board_back(FAR struct screen_s *old)
{
  if (old->ui->squares != NULL)
    {
      board_state(old)->squares.px = old->ui->squares;
      old->ui->squares = NULL;
    }
}

void tpl_board_carry(FAR struct screen_s *s,
                     FAR const pnut_ui_show_request_t *in,
                     FAR const struct tpl_board_keep_s *keep)
{
  FAR struct tpl_board_s *b = board_state(s);
  int before = b->cursor;

  if (in->focus == 0 && keep->cursor < b->in.rows * b->in.columns)
    {
      b->cursor = keep->cursor;
    }

  b->shown = keep->shown;
  board_square(b, before);
  board_square(b, b->cursor);
  if (keep->answered)
    {
      display_judge(&s->ui->display, keep->answer_by, keep->counts);
      b->nwaiting = keep->nwaiting;
      memcpy(b->waiting, keep->waiting, sizeof(b->waiting));
    }

  /* What is typed, as the board before had it: this one takes what was
   * played off it, or all, if it has no line
   */

  if (keep->line || board_takes(b))
    {
      b->typed = keep->typed;
      board_line_set(s, b, &in->content.board);
      board_line_changed(s, b, true);
    }
  else if (!b->shown)
    {
      app_right_changed(s);           /* No Select: the cursor is hidden */
    }

  board_next(s, b);
}
