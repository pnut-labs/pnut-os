/****************************************************************************
 * pnut-os/src/ui/tpl_readout.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* An app's Readout (RFC 0037, #142): the calculator's (the canvas's CA1)
 * and the dialler's (PH1).  From the top: the history's lines, a sum at
 * the left and its result at the right, as many of the newest as fit; the
 * typed line; the large line, the app's result, with a small line under it
 * (why there is none); the app's rows; the hint; the touch keys, four a
 * row, the one that submits inverted.  With a large line the typed line is
 * small, at the right above it, under a hairline (CA1); without, the typed
 * line is the large one, at the top and the left, a rule under it, the
 * rows after it, the hint at the foot (PH1).
 *
 * The typed line has the keys while the screen is on top: a letter key
 * types what is printed on it (keymap_printed(), the Q20's Alt layer),
 * taken when the line accepts it or a touch key names it as its printed
 * symbol (the key's label is typed instead: * as x); Delete takes the last
 * character off, Alt and Backspace tapped clears it (held, Home), and any
 * edit takes the small line off.  Enter, the primary action and the enter
 * key submit it with the row focused (an empty line only with a row); a
 * tap on a row focuses it and submits; W and S with Find held move the
 * focus.  Enter or the middle softkey's key (F2) held half a second
 * submits it held (keymap.c), let go sooner as ever; with a row the app
 * marks (hold: Dial's row of an emergency number, one key must not reach
 * it) focused, only so, until the next edit takes the marks off.
 * A live line echoes its text at most every 0.5 s, the first 0.5 s after
 * the first key.  An Update replaces all but the typed line, the
 * focus kept on the row of the same id, or replaces the typed line alone.
 * Grouped, a line of digits alone is drawn in threes from its start (PH1's
 * "601 234 5"), drawn so only: echoed and submitted as typed.
 *
 * The history, the typed and large lines and the keys are drawn as the
 * Calc board draws them: the history in Small, the typed line and the
 * keys in the text's bold, the large line in big.  PH1's typed line is in
 * Numerals S, as Proto-Dialer draws a number, while they draw all of it
 * and it fits; else in big, as Phone-USSD-Dial draws a code (the
 * Numerals have no * nor #).  A character a line's font lacks is shown as
 * its bytes, \xNN, as an app's other text is.  A typed or large line
 * too long for its place shows its end after an ellipsis; a large line
 * too wide steps down to large, then the text, before it is cut so.  The
 * typed line is never logged, and is wiped when the screen goes.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <pnut/timer.h>

#include "apptpl.h"
#include "blocks.h"
#include "describe.h"
#include "input.h"
#include "keymap.h"
#include "status.h"
#include "text.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* CA1: the upper part 10 px in, 6 from its ends, its lines 4 apart; the
 * typed line 6 px under its hairline; the keys 30 px high, 4 apart, their
 * row 8 px in, 6 under its rule and 8 above the softkeys.  PH1: the typed
 * line 48 px high, 10 in, a 2 px rule under it; the hint 10 px in and over
 * the foot.
 */

#define READOUT_W         240
#define READOUT_H         (320 - BLOCK_HEADER_H - BLOCK_FOOTER_H)
#define READOUT_PAD       10
#define READOUT_GAP       4
#define READOUT_RULE_GAP  6
#define READOUT_BIG_H     48
#define READOUT_KEY_H     30
#define READOUT_KEY_GAP   4
#define READOUT_KEYS_X    8
#define READOUT_KEYS_TOP  6
#define READOUT_KEYS_FOOT 8
#define READOUT_KEYS_ROW  4
#define READOUT_KEY_W \
  ((READOUT_W - 2 * READOUT_KEYS_X - \
    (READOUT_KEYS_ROW - 1) * READOUT_KEY_GAP) / READOUT_KEYS_ROW)

#define READOUT_CARET_W   2
#define READOUT_MAX       64      /* Characters typed at most */
#define READOUT_ECHO_MS   500

/* Its blocks' ids: a row's, a key's */

#define READOUT_ROW_ID    1
#define READOUT_KEY_ID    0x20

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR struct tpl_readout_s *readout_of(FAR struct screen_s *s)
{
  return &((FAR struct app_scr_s *)s->state)->t.readout;
}

/* Bytes of the UTF-8 character starting with c */

static size_t readout_utf8_len(uint8_t c)
{
  return c < 0x80 ? 1 : c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc0 ? 2 : 1;
}

/* Bytes of the character at p: a lead byte its sequence does not follow
 * (not UTF-8) is one alone
 */

static size_t readout_char_len(FAR const char *p)
{
  size_t n = readout_utf8_len((uint8_t)*p);
  size_t i;

  for (i = 1; i < n; i++)
    {
      if (((uint8_t)p[i] & 0xc0) != 0x80)
        {
          return 1;
        }
    }

  return n;
}

/* Whether font draws the character of n bytes at p: one it has, visible
 * (not a control, U+00A0 nor U+00AD), not the backslash, and written as
 * UTF-8 writes it (no longer than it needs, no surrogate)
 */

static bool readout_drawn(FAR const lv_font_t *font, FAR const char *p,
                          size_t n)
{
  static const uint32_t least[5] =
  {
    0, 0, 0x80, 0x800, 0x10000
  };

  uint32_t cp = (uint8_t)p[0] & (n == 1 ? 0x7f : 0x3f >> (n - 1));
  size_t i;

  if (n == 1 && (uint8_t)p[0] >= 0x80)
    {
      return false;
    }

  for (i = 1; i < n; i++)
    {
      cp = cp << 6 | ((uint8_t)p[i] & 0x3f);
    }

  return cp >= least[n] && cp <= 0x10ffff &&
         (cp < 0xd800 || cp > 0xdfff) && cp >= 0x20 && cp != '\\' &&
         (cp < 0x7f || cp > 0x9f) && cp != 0xa0 && cp != 0xad &&
         describe_font_draws(font, cp);
}

/* An app's text as font draws it, into out of size bytes: any other
 * character as its bytes, \xNN each
 */

static FAR const char *readout_text(FAR const lv_font_t *font,
                                    FAR const char *in, FAR char *out,
                                    size_t size)
{
  size_t o = 0;
  size_t n;
  size_t i;

  while (*in != '\0')
    {
      n = readout_char_len(in);

      if (readout_drawn(font, in, n))
        {
          if (o + n + 1 > size)
            {
              break;
            }

          memcpy(out + o, in, n);
          o += n;
          in += n;
          continue;
        }

      if (o + 4 * n + 1 > size)
        {
          break;
        }

      for (i = 0; i < n; i++)
        {
          o += snprintf(out + o, size - o, "\\x%02x", (uint8_t)*in++);
        }
    }

  out[o] = '\0';
  return out;
}

static FAR lv_obj_t *readout_label(FAR lv_obj_t *parent,
                                   FAR const lv_font_t *font)
{
  FAR lv_obj_t *label = lv_label_create(parent);

  theme_label(label, font);
  lv_label_set_text(label, "");
  return label;
}

static FAR lv_obj_t *readout_box(FAR lv_obj_t *parent, int32_t w,
                                 int32_t h, lv_flex_flow_t flow)
{
  FAR lv_obj_t *box = lv_obj_create(parent);

  theme_box(box);
  lv_obj_set_size(box, w, h);
  lv_obj_set_flex_flow(box, flow);
  return box;
}

/* A one-line label's text, as wide as it is; too wide for room, its end
 * after an ellipsis that says the start is cut (as a Number's), written
 * in cut of size bytes
 */

static void readout_fit_text(FAR lv_obj_t *label, FAR const char *text,
                             int32_t room, FAR char *cut, size_t size)
{
  FAR const lv_font_t *font = lv_obj_get_style_text_font(label, 0);
  FAR const char *p = text;
  int32_t w = lv_text_get_width(text, strlen(text), font, 0);

  if (w > room)
    {
      do
        {
          p += readout_char_len(p);
          snprintf(cut, size, "\xe2\x80\xa6%s", p);
          w = lv_text_get_width(cut, strlen(cut), font, 0);
        }
      while (*p != '\0' && w > room);

      text = cut;
    }

  block_set_text(label, text);
  lv_obj_set_width(label, w);
}

/* The typed line as drawn, in buf of size bytes: grouped, a line of
 * digits alone in threes from its start (PH1's "601 234 5"); else, or
 * too long for buf, as typed
 */

static FAR const char *readout_grouped(FAR struct tpl_readout_s *t,
                                       FAR char *buf, size_t size)
{
  size_t n = 0;
  size_t i;

  if (!t->group || t->len == 0 || t->len + (t->len - 1) / 3 >= size)
    {
      return t->typed;
    }

  for (i = 0; i < t->len; i++)
    {
      if (t->typed[i] < '0' || t->typed[i] > '9')
        {
          return t->typed;        /* A +, *, #: drawn as typed */
        }
    }

  for (i = 0; i < t->len; i++)
    {
      if (i > 0 && i % 3 == 0)
        {
          buf[n++] = ' ';
        }

      buf[n++] = t->typed[i];
    }

  buf[n] = '\0';
  return buf;
}

/* Whether the Numerals S draw all of text, and it fits in room */

static bool readout_numerals(FAR const char *text, int32_t room)
{
  FAR const char *p;
  size_t n;

  for (p = text; *p != '\0'; p += n)
    {
      n = readout_char_len(p);
      if (!readout_drawn(&g_ui_num_s, p, n))
        {
          return false;
        }
    }

  return lv_text_get_width(text, strlen(text), &g_ui_num_s, 0) <= room;
}

/* The typed line in font, the caret as tall as its capitals */

static void readout_typed_font(FAR struct tpl_readout_s *t,
                               FAR const lv_font_t *font)
{
  lv_obj_set_style_text_font(t->text, font, 0);
  lv_obj_set_size(t->caret, READOUT_CARET_W,
                  lv_font_get_line_height(font) - font->base_line);
}

/* The typed line as it is: its text, its end in view; PH1's in Numerals
 * S or big
 */

static void readout_show_typed(FAR struct screen_s *s)
{
  FAR struct tpl_readout_s *t = readout_of(s);
  char grouped[READOUT_MAX + READOUT_MAX / 3 + 1];
  FAR const char *text;
  int32_t room;

  lv_obj_update_layout(t->line);
  room = lv_obj_get_content_width(t->line) - READOUT_CARET_W -
         lv_obj_get_style_pad_column(t->line, 0);
  text = readout_grouped(t, grouped, sizeof(grouped));
  if (t->big)
    {
      readout_typed_font(t, readout_numerals(text, room) ? &g_ui_num_s :
                                                           &g_ui_big);
    }

  readout_fit_text(t->text,
                   readout_text(lv_obj_get_style_text_font(t->text, 0),
                                text, s->ui->text_long, UI_TEXT_LONG),
                   room, s->ui->texts[3], UI_TEXT_MAX);
}

/* The large line's text in the largest of its fonts that holds it whole:
 * big, large's bold, the text's bold; in the last, its end after an
 * ellipsis.  The pack's, so listed here; their characters are the Pnut
 * faces', big's.
 */

static void readout_show_result(FAR struct screen_s *s, FAR const char *in)
{
  FAR const lv_font_t * const fonts[] =
  {
    &g_ui_big, &g_ui_large_bold, &g_ui_text_bold
  };

  FAR struct tpl_readout_s *t = readout_of(s);
  FAR const char *text = readout_text(fonts[0], in, s->ui->text_long,
                                      UI_TEXT_LONG);
  int32_t room = READOUT_W - 2 * READOUT_PAD;
  size_t i;

  for (i = 0; i < sizeof(fonts) / sizeof(fonts[0]) - 1; i++)
    {
      if (lv_text_get_width(text, strlen(text), fonts[i], 0) <= room)
        {
          break;
        }
    }

  lv_obj_set_style_text_font(t->result, fonts[i], 0);
  lv_obj_set_height(t->result, lv_font_get_line_height(fonts[0]));
  readout_fit_text(t->result, text, room, s->ui->texts[3], UI_TEXT_MAX);
}

/* A row's lead of initials, cut to its first two characters (UTF-8) */

static FAR const char *readout_initials(FAR const char *in, FAR char *out,
                                        size_t size)
{
  size_t i = 0;
  int chars = 0;

  while (in[i] != '\0' && i + 1 < size)
    {
      if (((uint8_t)in[i] & 0xc0) != 0x80 && ++chars > 2)
        {
          break;
        }

      out[i] = in[i];
      i++;
    }

  out[i] = '\0';
  return out;
}

static int readout_trailer(int trailer)
{
  switch (trailer)
    {
      case PNUT_UI_ROW_TRAILER_CHEVRON:
        return BLOCK_TRAILER_CHEVRON;

      case PNUT_UI_ROW_TRAILER_ON:
        return BLOCK_TRAILER_ON;

      case PNUT_UI_ROW_TRAILER_OFF:
        return BLOCK_TRAILER_OFF;

      default:
        return BLOCK_TRAILER_NONE;
    }
}

/* A row's block from the app's row, as the List draws one (Cat-Rows) */

static void readout_row(FAR struct screen_s *s, FAR lv_obj_t *block,
                        FAR const pnut_ui_row_t *row)
{
  char two[sizeof(row->lead)];
  FAR char *lead = s->ui->texts[0];
  FAR char *title = s->ui->texts[1];
  FAR char *detail = s->ui->texts[2];
  FAR char *value = s->ui->texts[3];
  FAR const char *shown = NULL;
  struct tm now;
  struct tm at;

  if (row->which_value == PNUT_UI_ROW_TEXT_TAG)
    {
      shown = app_text(row->value.text, value, UI_TEXT_MAX);
    }
  else if (row->which_value == PNUT_UI_ROW_AT_TAG)
    {
      status_local(&s->ui->status, status_now(&s->ui->status), &now);
      status_local(&s->ui->status, (time_t)row->value.at, &at);
      describe_when(&now, &at, value, UI_TEXT_MAX);
      shown = value;
    }

  block_app_row_set(block,
                    row->initials ?
                    app_text(readout_initials(row->lead, two, sizeof(two)),
                             lead, UI_TEXT_MAX) :
                    app_icon(row->lead),
                    row->initials,
                    app_text(row->title, title, UI_TEXT_MAX),
                    app_text(row->detail, detail, UI_TEXT_MAX),
                    shown, row->unread, readout_trailer(row->trailer));
}

/* The focus on the row at i (-1: none) */

static void readout_focus(FAR struct screen_s *s, int i)
{
  FAR struct tpl_readout_s *t = readout_of(s);
  int j;

  t->focus = i;
  for (j = 0; j < t->nrows; j++)
    {
      block_focus(t->rows[j], j == i);
    }

  s->focus = i < 0 ? 0 : i + 1;
}

/* What fits: the rows whole in their box, the newest of the history's
 * lines over the typed line (the oldest go first)
 */

static void readout_fit(FAR struct screen_s *s)
{
  FAR struct tpl_readout_s *t = readout_of(s);
  lv_area_t top;
  lv_area_t at;
  int32_t h;
  int i;

  lv_obj_update_layout(t->area);

  /* The rows' box takes what is left; a row cut is not shown */

  t->fit = t->nrows;
  if (t->nrows > 0)
    {
      h = lv_obj_get_content_height(t->box);
      t->fit = h / BLOCK_ROW_H < t->nrows ? h / BLOCK_ROW_H : t->nrows;
      for (i = 0; i < t->nrows; i++)
        {
          if (i < t->fit)
            {
              lv_obj_remove_flag(t->rows[i], LV_OBJ_FLAG_HIDDEN);
            }
          else
            {
              lv_obj_add_flag(t->rows[i], LV_OBJ_FLAG_HIDDEN);
            }
        }

      if (t->focus >= t->fit)
        {
          readout_focus(s, t->fit - 1);
        }
    }

  /* The upper part at the foot of its place: a line it pushes above the
   * top goes, the oldest first
   */

  lv_obj_get_coords(t->upper, &top);
  top.y1 += lv_obj_get_style_pad_top(t->upper, 0);
  for (i = 0; i < TPL_READOUT_LINES && t->lines[i] != NULL; i++)
    {
      lv_obj_get_coords(t->lines[i], &at);
      if (at.y1 >= top.y1)
        {
          break;
        }

      lv_obj_add_flag(t->lines[i], LV_OBJ_FLAG_HIDDEN);
      lv_obj_update_layout(t->area);
    }
}

/* Whether the app marks the row of that id: submitted only held */

static bool readout_marked(FAR const pnut_ui_readout_t *r, uint32_t id)
{
  int i;

  for (i = 0; i < r->hold_count; i++)
    {
      if (r->hold[i] == id)
        {
          return true;
        }
    }

  return false;
}

/* The parts, from the app's description, in the area: all but what the
 * typed line holds
 */

static void readout_draw(FAR struct screen_s *s,
                         FAR const pnut_ui_readout_t *r, uint32_t focus)
{
  FAR struct tpl_readout_s *t = readout_of(s);
  FAR char *text = s->ui->texts[0];
  FAR const lv_font_t *typed;
  FAR lv_obj_t *col;
  FAR lv_obj_t *obj;
  FAR lv_obj_t *label;
  FAR lv_obj_t *rule;
  int32_t keys_h = 0;
  int i;

  t->big   = !r->has_result;
  t->live  = r->live;
  t->group = r->group;
  t->max   = r->max == 0 || r->max > READOUT_MAX ? READOUT_MAX : r->max;
  t->nkeys = r->keys_count;
  t->nrows = r->rows_count;
  memset(t->holds, 0, sizeof(t->holds));
  for (i = 0; i < r->rows_count; i++)
    {
      t->holds[i] = readout_marked(r, r->rows[i].id);
    }

  memcpy(t->keys, r->keys, r->keys_count * sizeof(r->keys[0]));
  strlcpy(t->accept, r->accept[0] != '\0' ? r->accept : "0123456789",
          sizeof(t->accept));
  memset(t->lines, 0, sizeof(t->lines));
  memset(t->rows, 0, sizeof(t->rows));

  /* The keys, four a row, at the foot, under a 2 px rule */

  if (r->keys_count > 0)
    {
      keys_h = 2 + READOUT_KEYS_TOP + READOUT_KEYS_FOOT +
               ((r->keys_count + READOUT_KEYS_ROW - 1) / READOUT_KEYS_ROW) *
               (READOUT_KEY_H + READOUT_KEY_GAP) - READOUT_KEY_GAP;
      obj = readout_box(t->area, READOUT_W, keys_h, LV_FLEX_FLOW_ROW_WRAP);
      lv_obj_set_y(obj, READOUT_H - keys_h);
      lv_obj_set_style_border_side(obj, LV_BORDER_SIDE_TOP, 0);
      lv_obj_set_style_border_width(obj, 2, 0);
      lv_obj_set_style_border_color(obj, lv_color_black(), 0);
      lv_obj_set_style_pad_hor(obj, READOUT_KEYS_X, 0);
      lv_obj_set_style_pad_top(obj, READOUT_KEYS_TOP, 0);
      lv_obj_set_style_pad_row(obj, READOUT_KEY_GAP, 0);
      lv_obj_set_style_pad_column(obj, READOUT_KEY_GAP, 0);
      for (i = 0; i < r->keys_count; i++)
        {
          col = lv_obj_create(obj);
          theme_box(col);
          lv_obj_set_size(col, READOUT_KEY_W, READOUT_KEY_H);
          lv_obj_set_style_border_width(col, 2, 0);
          lv_obj_set_style_border_color(col, lv_color_black(), 0);
          theme_inverted(col, r->keys[i].enter);
          block_tappable(col, READOUT_KEY_ID + i);
          label = readout_label(col, &g_ui_text_bold);
          lv_label_set_text(label, readout_text(&g_ui_text_bold,
                                                r->keys[i].label, text,
                                                UI_TEXT_MAX));
          lv_obj_center(label);
        }
    }

  /* The column above them */

  col = readout_box(t->area, READOUT_W, READOUT_H - keys_h,
                    LV_FLEX_FLOW_COLUMN);

  /* The upper part: the history, the typed line, the large and small
   * lines; at the foot of what it is given in CA1
   */

  t->upper = readout_box(col, READOUT_W, LV_SIZE_CONTENT,
                         LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(t->upper, LV_FLEX_ALIGN_END,
                        t->big ? LV_FLEX_ALIGN_START : LV_FLEX_ALIGN_END,
                        LV_FLEX_ALIGN_START);
  lv_obj_set_style_pad_row(t->upper, READOUT_GAP, 0);
  if (!t->big)
    {
      lv_obj_set_style_pad_hor(t->upper, READOUT_PAD, 0);
      lv_obj_set_style_pad_ver(t->upper, READOUT_RULE_GAP, 0);
    }

  for (i = 0; i < r->lines_count; i++)
    {
      obj = readout_box(t->upper, lv_pct(100), LV_SIZE_CONTENT,
                        LV_FLEX_FLOW_ROW);
      lv_obj_set_style_pad_column(obj, READOUT_GAP, 0);
      if (t->big)
        {
          lv_obj_set_style_pad_hor(obj, READOUT_PAD, 0);
        }

      label = readout_label(obj, &g_ui_small);
      lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
      lv_obj_set_flex_grow(label, 1);
      lv_obj_set_height(label, lv_font_get_line_height(&g_ui_small));
      lv_label_set_text(label, readout_text(&g_ui_small, r->lines[i].left,
                                            text, UI_TEXT_MAX));
      label = readout_label(obj, &g_ui_small);
      lv_label_set_text(label, readout_text(&g_ui_small,
                                            r->lines[i].right, text,
                                            UI_TEXT_MAX));
      t->lines[i] = obj;
    }

  /* The typed line: its text and the caret, under a hairline at the right
   * (CA1), or over a rule at the left (PH1)
   */

  typed = t->big ? &g_ui_num_s : &g_ui_text_bold;
  t->line = readout_box(t->upper, t->big ? READOUT_W : lv_pct(100),
                        t->big ? READOUT_BIG_H :
                        READOUT_RULE_GAP + lv_font_get_line_height(typed),
                        LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(t->line, t->big ? LV_FLEX_ALIGN_START :
                                          LV_FLEX_ALIGN_END,
                        LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(t->line, 2, 0);
  if (t->big)
    {
      lv_obj_set_style_pad_hor(t->line, READOUT_PAD, 0);
      rule = block_rule(t->line, -READOUT_PAD, READOUT_BIG_H - 2, READOUT_W,
                        false);
    }
  else
    {
      lv_obj_set_style_pad_top(t->line, READOUT_RULE_GAP, 0);
      rule = block_rule(t->line, 0, -READOUT_RULE_GAP,
                        READOUT_W - 2 * READOUT_PAD, true);
    }

  lv_obj_add_flag(rule, LV_OBJ_FLAG_IGNORE_LAYOUT);
  t->text = readout_label(t->line, typed);
  lv_label_set_long_mode(t->text, LV_LABEL_LONG_CLIP);
  t->caret = lv_obj_create(t->line);
  theme_box(t->caret);
  readout_typed_font(t, typed);
  lv_obj_set_style_bg_color(t->caret, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(t->caret, LV_OPA_COVER, 0);

  /* The large line, and the small one under it */

  t->result = NULL;
  if (!t->big)
    {
      t->result = readout_label(t->upper, &g_ui_big);
      lv_label_set_long_mode(t->result, LV_LABEL_LONG_CLIP);
    }

  t->note = readout_label(t->upper, &g_ui_text);
  lv_label_set_long_mode(t->note, LV_LABEL_LONG_DOT);
  lv_obj_set_width(t->note, lv_pct(100));
  lv_obj_set_style_text_align(t->note, t->big ? LV_TEXT_ALIGN_LEFT :
                                                LV_TEXT_ALIGN_RIGHT, 0);
  if (t->big)
    {
      lv_obj_set_style_pad_hor(t->note, READOUT_PAD, 0);
    }

  block_set_text(t->note, app_text(r->note, text, UI_TEXT_MAX));
  if (r->note[0] == '\0')
    {
      lv_obj_add_flag(t->note, LV_OBJ_FLAG_HIDDEN);
    }

  /* The rows, in a box that takes what is left, at its top */

  t->box = readout_box(col, READOUT_W, LV_SIZE_CONTENT,
                       LV_FLEX_FLOW_COLUMN);
  for (i = 0; i < r->rows_count; i++)
    {
      t->ids[i]  = r->rows[i].id;
      t->rows[i] = block_app_row(t->box, READOUT_ROW_ID + i);
      readout_row(s, t->rows[i], &r->rows[i]);
    }

  /* What takes the room left: the upper part in CA1 with no rows (its
   * lines at its foot), else the rows' box; with neither, a spacer that
   * puts the hint at the foot
   */

  obj = readout_box(col, READOUT_W, 0, LV_FLEX_FLOW_COLUMN);
  if (r->rows_count > 0)
    {
      lv_obj_set_flex_grow(t->box, 1);
    }
  else if (!t->big)
    {
      lv_obj_set_flex_grow(t->upper, 1);
    }
  else
    {
      lv_obj_set_flex_grow(obj, 1);
    }

  /* The hint, at the foot */

  label = readout_label(col, &g_ui_text);
  lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(label, READOUT_W);
  lv_obj_set_style_pad_hor(label, READOUT_PAD, 0);
  lv_obj_set_style_pad_bottom(label, r->keys_count > 0 ? READOUT_RULE_GAP :
                                                         READOUT_PAD, 0);
  lv_label_set_text(label, app_text(r->hint, s->ui->text_long,
                                    UI_TEXT_LONG));
  if (r->hint[0] == '\0')
    {
      lv_obj_add_flag(label, LV_OBJ_FLAG_HIDDEN);
    }

  /* The header's right: a few words of the app's */

  if (s->header != NULL)
    {
      block_header_tag(s->header, app_text(r->tag, text, UI_TEXT_MAX));
    }

  /* The focus: on the row of that id, else the first */

  t->focus = r->rows_count > 0 ? 0 : -1;
  for (i = 0; focus != 0 && i < r->rows_count; i++)
    {
      if (r->rows[i].id == focus)
        {
          t->focus = i;
        }
    }

  readout_focus(s, t->focus);
  if (t->result != NULL)
    {
      readout_show_result(s, r->result);
    }

  readout_show_typed(s);
  readout_fit(s);
}

/* The live echo: the line as it is now, if it changed.  The next echo's
 * timer is started before the event is sent: a send may take the app off
 * (its events wait), the screen with it, whose leave then cancels the
 * timer; nothing of the screen is touched after the send.
 */

static void readout_echo_due(FAR struct pnut_loop_s *loop,
                             FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct screen_s *s = arg;
  FAR struct tpl_readout_s *t = readout_of(s);

  t->echo = NULL;
  if (t->typing)
    {
      t->typing = false;
      pnut_timer_start(loop, READOUT_ECHO_MS, 0, readout_echo_due, s,
                       &t->echo);
      app_text_event(s, t->typed, true);
    }
}

/* The line edited by the owner: drawn, its small line and the app's marks
 * for a held Enter off (the app marks again for the line as echoed, and
 * judges the line submitted), echoed
 */

static void readout_edited(FAR struct screen_s *s)
{
  FAR struct tpl_readout_s *t = readout_of(s);

  t->edited = true;
  memset(t->holds, 0, sizeof(t->holds));
  readout_show_typed(s);
  if (!lv_obj_has_flag(t->note, LV_OBJ_FLAG_HIDDEN))
    {
      lv_obj_add_flag(t->note, LV_OBJ_FLAG_HIDDEN);
      readout_fit(s);
    }

  if (t->live)
    {
      t->typing = true;
      if (t->echo == NULL)
        {
          pnut_timer_start(s->ui->module.loop, READOUT_ECHO_MS, 0,
                           readout_echo_due, s, &t->echo);
        }
    }
}

/* Text put at the end of the line, a whole character at a time, as long as
 * it holds them; whether any was
 */

static bool readout_put(FAR struct screen_s *s, FAR const char *text)
{
  FAR struct tpl_readout_s *t = readout_of(s);
  bool put = false;
  size_t n;

  while (*text != '\0' && t->chars < t->max)
    {
      n = readout_char_len(text);
      if (t->len + n >= sizeof(t->typed))
        {
          break;
        }

      memcpy(t->typed + t->len, text, n);
      t->len  += n;
      t->chars++;
      text    += n;
      put      = true;
    }

  t->typed[t->len] = '\0';
  return put;
}

/* The line's characters, counted as readout_put() counts them */

static uint8_t readout_count(FAR const char *text, size_t len)
{
  uint8_t chars = 0;
  size_t i;

  for (i = 0; i < len; i += readout_char_len(text + i))
    {
      chars++;
    }

  return chars;
}

/* The line's text replaced, cut to what it holds */

static void readout_set(FAR struct screen_s *s, FAR const char *text)
{
  FAR struct tpl_readout_s *t = readout_of(s);

  explicit_bzero(t->typed, sizeof(t->typed));
  t->len   = 0;
  t->chars = 0;
  readout_put(s, text);
}

/* A key's character typed: what is printed on it, when the line takes it,
 * or the label of the touch key it names
 */

static void readout_type(FAR struct screen_s *s, uint32_t ch)
{
  FAR struct tpl_readout_s *t = readout_of(s);
  FAR struct input_s *in = s->ui->config.input;
  char utf8[4];
  int i;

  ch = keymap_printed(in != NULL ? input_layout(in) : NULL, ch);
  if (ch == 0 || ch >= 0x80)
    {
      return;                     /* No symbol: the line takes ASCII */
    }

  for (i = 0; i < t->nkeys; i++)
    {
      if (!t->keys[i].enter && t->keys[i].printed[0] == (char)ch &&
          t->keys[i].printed[1] == '\0')
        {
          if (readout_put(s, t->keys[i].label))
            {
              readout_edited(s);
            }

          return;
        }
    }

  utf8[0] = (char)ch;
  utf8[1] = '\0';
  if (strstr(t->accept, utf8) != NULL && readout_put(s, utf8))
    {
      readout_edited(s);
    }
}

/* The line submitted, with the row focused, held or not: never empty
 * without a row, nor while the primary action is off, nor but held with a
 * row the app marks so
 */

static void readout_submit(FAR struct screen_s *s, bool held)
{
  FAR struct tpl_readout_s *t = readout_of(s);
  uint32_t row = t->focus >= 0 ? t->ids[t->focus] : 0;

  if (!app_primary_on(s) || (t->len == 0 && row == 0) ||
      (t->focus >= 0 && t->holds[t->focus] && !held))
    {
      return;
    }

  t->edited = false;
  t->typing = false;              /* Submitted: no echo owed */
  app_text_row(s, row, t->typed, held, true);
}

/* Whether a Readout holds together: its rows of ids, never two alike */

static int readout_valid(FAR const pnut_ui_readout_t *r)
{
  int i;
  int j;

  for (i = 0; i < r->rows_count; i++)
    {
      if (r->rows[i].id == 0)
        {
          return -EINVAL;
        }

      for (j = 0; j < i; j++)
        {
          if (r->rows[j].id == r->rows[i].id)
            {
              return -EINVAL;     /* Two rows of one id */
            }
        }
    }

  return 0;
}

static int readout_check(FAR const pnut_ui_show_request_t *in)
{
  return in->sheet ? -EINVAL : readout_valid(&in->content.readout);
}

static int readout_build(FAR struct screen_s *s,
                         FAR const pnut_ui_show_request_t *in)
{
  FAR struct tpl_readout_s *t = readout_of(s);

  t->area = lv_obj_create(s->root);
  theme_box(t->area);
  lv_obj_set_pos(t->area, 0, BLOCK_HEADER_H);
  lv_obj_set_size(t->area, READOUT_W, READOUT_H);

  t->max = READOUT_MAX;
  readout_draw(s, &in->content.readout, in->focus);
  readout_set(s, in->content.readout.typed);
  readout_show_typed(s);
  tpl_readout_typing(s, true);
  return 0;
}

static bool readout_key(FAR struct screen_s *s, uint8_t action, uint32_t ch)
{
  FAR struct tpl_readout_s *t = readout_of(s);

  switch (action)
    {
      case UI_ACT_CHAR:
        readout_type(s, ch);
        return true;

      case UI_ACT_DELETE:
        if (t->len > 0)
          {
            do
              {
                t->len--;
              }
            while (t->len > 0 &&
                   ((uint8_t)t->typed[t->len] & 0xc0) == 0x80);

            t->typed[t->len] = '\0';
            t->chars = readout_count(t->typed, t->len);
            readout_edited(s);
          }

        return true;

      case UI_ACT_CLEAR:
        if (t->len > 0)
          {
            readout_set(s, "");
            readout_edited(s);
          }

        return true;

      case UI_ACT_CONFIRM:
      case UI_ACT_OPEN:
      case UI_ACT_SOFT_MIDDLE:
        readout_submit(s, false);
        return true;

      case UI_ACT_CONFIRM_HELD:
        readout_submit(s, true);
        return true;

      case UI_ACT_UP:
        if (t->focus > 0)
          {
            readout_focus(s, t->focus - 1);
          }

        return true;

      case UI_ACT_DOWN:
        if (t->focus >= 0 && t->focus + 1 < t->fit)
          {
            readout_focus(s, t->focus + 1);
          }

        return true;

      case UI_ACT_LEAVE_FIELD:

        /* Find and Q: the line has no other place to leave to, so back */

        app_input(s, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
        return true;

      default:
        return false;
    }
}

/* A tap: a row focused and the line submitted with it; a touch key's
 * label typed, or the line submitted
 */

static void readout_event(FAR struct screen_s *s, uint16_t id)
{
  FAR struct tpl_readout_s *t = readout_of(s);
  int i;

  if (id >= READOUT_KEY_ID && id < READOUT_KEY_ID + t->nkeys)
    {
      i = id - READOUT_KEY_ID;
      if (t->keys[i].enter)
        {
          readout_submit(s, false);
        }
      else if (readout_put(s, t->keys[i].label))
        {
          readout_edited(s);
        }
    }
  else if (id >= READOUT_ROW_ID && id < READOUT_ROW_ID + t->fit)
    {
      readout_focus(s, id - READOUT_ROW_ID);
      readout_submit(s, false);
    }
}

static int readout_update(FAR struct screen_s *s,
                          FAR const pnut_ui_update_request_t *in)
{
  FAR struct tpl_readout_s *t = readout_of(s);
  uint32_t focus = t->focus >= 0 ? t->ids[t->focus] : 0;

  switch (in->which_change)
    {
      case PNUT_UI_UPDATE_REQUEST_READOUT_TAG:
        if (readout_valid(&in->change.readout) < 0)
          {
            return -EINVAL;
          }

        lv_obj_clean(t->area);
        readout_draw(s, &in->change.readout, focus);
        return 0;

      case PNUT_UI_UPDATE_REQUEST_TYPED_TAG:
        readout_set(s, in->change.typed);
        t->typing = false;
        readout_show_typed(s);
        return 0;

      default:
        return -EINVAL;
    }
}

static void readout_leave(FAR struct screen_s *s)
{
  FAR struct tpl_readout_s *t = readout_of(s);

  if (t->echo != NULL)
    {
      pnut_timer_cancel(s->ui->module.loop, t->echo);
      t->echo = NULL;
    }

  explicit_bzero(t->typed, sizeof(t->typed));
  t->len   = 0;
  t->chars = 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

uint32_t tpl_readout_focused(FAR struct screen_s *s)
{
  FAR struct tpl_readout_s *t = readout_of(s);

  return t->focus >= 0 ? t->ids[t->focus] : 0;
}

bool tpl_readout_filled(FAR struct screen_s *s)
{
  FAR struct tpl_readout_s *t = readout_of(s);

  return t->edited && t->len > 0;
}

void tpl_readout_typing(FAR struct screen_s *s, bool typing)
{
  ui_typing_line(s, typing);
}

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct app_tpl_s g_tpl_readout =
{
  readout_check,
  readout_build,
  readout_key,
  readout_event,
  readout_update,
  NULL,
  readout_leave,
  N_("OK")                        /* Translated where drawn */
};
