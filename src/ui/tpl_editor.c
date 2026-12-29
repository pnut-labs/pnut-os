/****************************************************************************
 * pnut-os/src/ui/tpl_editor.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* An app's Editor (RFC 0037, the canvas's Cat-Editor; Notes' Note-Edit and
 * Note-Read): a long text, up to 32 KB of UTF-8, typed or read.
 *
 * Its Show gives the text's size alone; the text comes after it in chunks
 * (Text), and is shown once all of it came, cleaned for LVGL (a NUL, or a
 * byte of no character, becomes "?").  No key is taken meanwhile.
 *
 * Typed, in LVGL's text area framed under the header, the line under it:
 * letters type, Enter makes a new line, Backspace deletes, Find held with
 * W A S D moves the cursor (keymap.c), whole lines kept in sight at once
 * (the text area scrolls itself animated, which e-paper would draw step by
 * step).  Done, the middle softkey or Find+E, sends the text up; Cancel,
 * the right softkey or Find+Q, is Back, with whether it was typed into.
 * The text goes up to the app (Edited, kept by host.c for its ReadText)
 * after a pause in typing, at most so often, on Done, and before Back, an
 * option chosen, the screen replaced, or the app hidden or stopped.  A live
 * one's goes up as it is typed, as a live field's does, at most every
 * 0.5 s, the first 0.5 s after the first key.  A character past 32 KB is
 * refused, and the line says the text is full.
 *
 * Read-only, without frame or cursor: whole lines in pages, Space and
 * Shift+Space or W and S turning them, the page in the header from two
 * pages on (Note-Spec); the primary action is the app's (Middle).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pnut/timer.h>

#include "apptpl.h"
#include "blocks.h"
#include "keymap.h"
#include "text.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Cat-Editor: the box 6 px under the header and 8 px in from the sides,
 * its 2 px frame, the text 6 px and 8 px inside it, in the text; the line
 * under it 24 px, 8 px in.  Note-Read: no frame, the text 8 px down and
 * 10 px in, in the text; its line 26 px under a hairline, 10 px in.
 */

#define EDITOR_TOP       6
#define EDITOR_SIDE      8
#define EDITOR_FRAME     2
#define EDITOR_PAD_V     6
#define EDITOR_PAD_H     8
#define EDITOR_LINE_H    24
#define READER_TOP       8
#define READER_SIDE      10
#define READER_LINE_H    26
#define EDITOR_CONTENT   (320 - BLOCK_HEADER_H - BLOCK_FOOTER_H)

/* A live text's echo to the app */

#define EDITOR_ECHO_MS   500

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR struct tpl_editor_s *editor_of(FAR struct screen_s *s)
{
  return &((FAR struct app_scr_s *)s->state)->t.editor;
}

static uint64_t editor_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* The bytes of a well-formed UTF-8 character at p, n bytes left, or 0 */

static size_t editor_utf8(FAR const uint8_t *p, size_t n)
{
  size_t len;
  size_t i;

  len = p[0] < 0x80 ? 1 : p[0] >= 0xc2 && p[0] <= 0xdf ? 2 :
        (p[0] & 0xf0) == 0xe0 ? 3 : p[0] >= 0xf0 && p[0] <= 0xf4 ? 4 : 0;
  if (len == 0 || len > n)
    {
      return 0;
    }

  for (i = 1; i < len; i++)
    {
      if ((p[i] & 0xc0) != 0x80)
        {
          return 0;
        }
    }

  if ((len == 3 && p[0] == 0xe0 && p[1] < 0xa0) ||   /* Overlong */
      (len == 3 && p[0] == 0xed && p[1] >= 0xa0) ||  /* Surrogate */
      (len == 4 && p[0] == 0xf0 && p[1] < 0x90) ||   /* Overlong */
      (len == 4 && p[0] == 0xf4 && p[1] >= 0x90))    /* Over U+10FFFF */
    {
      return 0;
    }

  return len;
}

/* The text as LVGL can take it: a NUL, or a byte of no character, made
 * "?" (the rest kept byte for byte: it goes back to the app as it is)
 */

static void editor_clean(FAR char *text, size_t len)
{
  FAR uint8_t *p = (FAR uint8_t *)text;
  size_t i = 0;
  size_t n;

  while (i < len)
    {
      n = p[i] != 0 ? editor_utf8(&p[i], len - i) : 0;
      if (n == 0)
        {
          p[i] = '?';
          n = 1;
        }

      i += n;
    }
}

/* The byte offset of the character at index i, in a well-formed text
 * (LVGL counts its cursor in characters); and the index of the character
 * a byte offset is in, or after
 */

static uint32_t editor_byte(FAR const char *text, uint32_t i)
{
  FAR const uint8_t *p = (FAR const uint8_t *)text;
  uint32_t b = 0;

  for (; i > 0 && p[b] != '\0'; i--)
    {
      for (b++; (p[b] & 0xc0) == 0x80; b++)
        {
        }
    }

  return b;
}

static uint32_t editor_index(FAR const char *text, uint32_t byte)
{
  FAR const uint8_t *p = (FAR const uint8_t *)text;
  uint32_t n = 0;
  uint32_t b;

  for (b = 0; b < byte && p[b] != '\0'; b++)
    {
      n += (p[b] & 0xc0) != 0x80;
    }

  return n;
}

/* The character at p, of a well-formed text: its code point */

static uint32_t editor_point(FAR const char *text)
{
  FAR const uint8_t *p = (FAR const uint8_t *)text;
  size_t len = editor_utf8(p, 4);
  uint32_t cp;
  size_t i;

  if (len <= 1)
    {
      return p[0];
    }

  cp = p[0] & (0x7f >> len);
  for (i = 1; i < len; i++)
    {
      cp = cp << 6 | (p[i] & 0x3f);
    }

  return cp;
}

/* A character typed as UTF-8 into out: its bytes, or 0 for one that is
 * not text (Enter's new line is)
 */

static size_t editor_encode(uint32_t ch, FAR char *out)
{
  if ((ch < 0x20 && ch != '\n') || ch == 0x7f ||
      (ch >= 0x80 && ch < 0xa0) || (ch >= 0xd800 && ch < 0xe000) ||
      ch > 0x10ffff)
    {
      return 0;
    }

  if (ch < 0x80)
    {
      out[0] = (char)ch;
      return 1;
    }

  if (ch < 0x800)
    {
      out[0] = (char)(0xc0 | (ch >> 6));
      out[1] = (char)(0x80 | (ch & 0x3f));
      return 2;
    }

  if (ch < 0x10000)
    {
      out[0] = (char)(0xe0 | (ch >> 12));
      out[1] = (char)(0x80 | ((ch >> 6) & 0x3f));
      out[2] = (char)(0x80 | (ch & 0x3f));
      return 3;
    }

  out[0] = (char)(0xf0 | (ch >> 18));
  out[1] = (char)(0x80 | ((ch >> 12) & 0x3f));
  out[2] = (char)(0x80 | ((ch >> 6) & 0x3f));
  out[3] = (char)(0x80 | (ch & 0x3f));
  return 4;
}

/* The line under the text: the text full, the app's line, or the keys
 * (typed)
 */

static void editor_line_show(FAR struct screen_s *s)
{
  FAR struct tpl_editor_s *t = editor_of(s);
  FAR const char *line;

  if (t->line == NULL)
    {
      return;
    }

  if (t->full)
    {
      line = UI_T_EDITOR_FULL;
    }
  else if (t->app_line[0] != '\0')
    {
      line = app_text(t->app_line, s->ui->texts[0], UI_TEXT_MAX);
    }
  else
    {
      line = t->read_only ? "" : UI_T_EDITOR_KEYS;
    }

  block_set_text(t->line, line);
}

/* The line's label at y, h px high, x px in */

static FAR lv_obj_t *editor_line(FAR struct screen_s *s, int32_t x,
                                 int32_t y, int32_t h)
{
  FAR lv_obj_t *box;
  FAR lv_obj_t *label;

  box = lv_obj_create(s->root);
  theme_box(box);
  lv_obj_set_pos(box, x, y);
  lv_obj_set_size(box, 240 - 2 * x, h);

  label = lv_label_create(box);
  theme_label(label, &g_ui_small);
  lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
  lv_obj_set_width(label, lv_pct(100));
  lv_obj_align(label, LV_ALIGN_LEFT_MID, 0, 0);
  return label;
}

/* The cursor kept in sight, at once and by whole lines: the line it is
 * drawn on (the next one past a full line's end, as LVGL draws it)
 */

static void editor_snap(FAR struct tpl_editor_s *t)
{
  FAR lv_obj_t *label = lv_textarea_get_label(t->area);
  FAR const lv_font_t *font = lv_obj_get_style_text_font(t->area, 0);
  FAR const char *text = lv_label_get_text(label);
  int32_t lh = lv_font_get_line_height(font);
  uint32_t pos = lv_textarea_get_cursor_pos(t->area);
  uint32_t letter;
  lv_point_t p;
  int32_t y;
  int32_t h;

  /* Its own scroll, animated, never runs */

  lv_anim_delete(t->area, NULL);
  lv_obj_update_layout(t->area);
  lv_label_get_letter_pos(label, pos, &p);
  letter = editor_point(&text[editor_byte(text, pos)]);
  if (letter == '\0' || letter == '\n' || letter == '\r')
    {
      letter = ' ';
    }

  if (p.x + lv_font_get_glyph_width(font, letter, 0) >=
      lv_obj_get_width(label))
    {
      p.y += lh;
    }

  y = lv_obj_get_scroll_y(t->area);
  h = lv_obj_get_content_height(t->area);
  if (p.y < y)
    {
      y = p.y;
    }
  else if (p.y + lh > y + h)
    {
      y = p.y + lh - h;
    }

  lv_obj_scroll_to(t->area, 0, y, LV_ANIM_OFF);
}

/* Whether the owner's Done is off: the app's, or required and empty */

static bool editor_off(FAR struct tpl_editor_s *t)
{
  return t->app_off ||
         (t->required && lv_textarea_get_text(t->area)[0] == '\0');
}

static void editor_pause_due(FAR struct pnut_loop_s *loop,
                             FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct screen_s *s = arg;
  FAR struct tpl_editor_s *t = editor_of(s);
  FAR struct host_app_s *app = host_app(&s->ui->host);
  uint32_t saves = s->ui->config.times.saves != 0 ?
                   s->ui->config.times.saves : UI_TIME_SAVES;
  uint64_t since = editor_ms() - t->sent;

  t->pause = NULL;
  if (!t->live && t->sent != 0 && since < saves)
    {
      /* Sent up not long ago: again once that is long enough */

      if (pnut_timer_start(loop, saves - (uint32_t)since, 0,
                           editor_pause_due, s, &t->pause) < 0)
        {
          t->pause = NULL;        /* At the next key, or Done, or leaving */
        }

      return;
    }

  if (app != NULL)
    {
      tpl_editor_out(s, app, PNUT_UI_EDITED_WHY_PAUSE, false);
    }
}

/* Typed into: the pause before it is sent up starts again; a live one's
 * echo is due as it was, however fast the owner types
 */

static void editor_typed(FAR struct screen_s *s)
{
  FAR struct tpl_editor_s *t = editor_of(s);
  uint32_t pause = s->ui->config.times.pause != 0 ?
                   s->ui->config.times.pause : UI_TIME_PAUSE;

  t->edited = true;
  t->dirty  = true;
  t->full   = false;
  if (t->pause != NULL && !t->live)
    {
      pnut_timer_cancel(s->ui->module.loop, t->pause);
      t->pause = NULL;
    }

  if (t->pause == NULL &&
      pnut_timer_start(s->ui->module.loop, t->live ? EDITOR_ECHO_MS : pause,
                       0, editor_pause_due, s, &t->pause) < 0)
    {
      t->pause = NULL;            /* Sent at Done, or leaving */
    }

  editor_snap(t);
  editor_line_show(s);
  if (t->required)
    {
      app_primary_off(s, editor_off(t));
    }
}

/* A character typed at the cursor, if the text has room */

static void editor_insert(FAR struct screen_s *s, uint32_t ch)
{
  FAR struct tpl_editor_s *t = editor_of(s);
  char utf8[5];
  size_t n;

  n = editor_encode(ch, utf8);
  if (n == 0)
    {
      return;                     /* Not text */
    }

  if (strlen(lv_textarea_get_text(t->area)) + n > TPL_EDITOR_MAX)
    {
      t->full = true;
      editor_line_show(s);
      return;
    }

  utf8[n] = '\0';
  lv_textarea_add_text(t->area, utf8);
  editor_typed(s);
}

static void editor_cursor(FAR struct tpl_editor_s *t, uint8_t action)
{
  switch (action)
    {
      case UI_ACT_LEFT:
        lv_textarea_cursor_left(t->area);
        break;

      case UI_ACT_RIGHT:
        lv_textarea_cursor_right(t->area);
        break;

      case UI_ACT_UP:
        lv_textarea_cursor_up(t->area);
        break;

      default:
        lv_textarea_cursor_down(t->area);
        break;
    }

  editor_snap(t);
}

/* Read-only: a page shown, and its number in the header */

static void reader_page(FAR struct screen_s *s, int page)
{
  FAR struct tpl_editor_s *t = editor_of(s);

  if (page < 0 || page >= t->pages)
    {
      return;
    }

  t->page = (uint16_t)page;
  lv_obj_scroll_to_y(t->area, (int32_t)page * t->page_h, LV_ANIM_OFF);
  if (s->header != NULL)
    {
      block_header_page(s->header, t->page, t->pages);
    }
}

/* ... its pages counted, the last one made whole so that it scrolls to
 * its top like the others
 */

static void reader_lay(FAR struct screen_s *s)
{
  FAR struct tpl_editor_s *t = editor_of(s);
  int32_t h;

  lv_obj_update_layout(t->area);
  h = lv_obj_get_height(t->text);
  t->pages = h <= t->page_h ? 1 : (uint16_t)((h + t->page_h - 1) /
                                             t->page_h);
  lv_obj_set_style_min_height(t->text, (int32_t)t->pages * t->page_h, 0);
  lv_obj_update_layout(t->area);
  reader_page(s, 0);
}

/* All of the text came: shown, cleaned; typing goes to it */

static void editor_loaded(FAR struct screen_s *s)
{
  FAR struct tpl_editor_s *t = editor_of(s);
  FAR const char *text = "";
  uint32_t pos;

  if (t->buf != NULL)
    {
      t->buf[t->size] = '\0';
      editor_clean(t->buf, t->size);
      text = t->buf;
    }

  t->loaded = true;
  if (t->read_only)
    {
      lv_label_set_text(t->text, text);
      reader_lay(s);
    }
  else
    {
      lv_textarea_set_text(t->area, text);
      pos = t->start >= t->size ? (uint32_t)LV_TEXTAREA_CURSOR_LAST :
            editor_index(text, t->start);
      lv_textarea_set_cursor_pos(t->area, (int32_t)pos);
      editor_snap(t);
    }

  if (t->buf != NULL)
    {
      explicit_bzero(t->buf, t->size + 1);
      free(t->buf);
      t->buf = NULL;
    }

  tpl_editor_typing(s);
}

/* Typed: the frame, and the text area in it as high as whole lines, so
 * that none shows cut (LVGL draws a child over its parent's padding); 1 px
 * in, for the cursor at a line's start
 */

static void editor_make(FAR struct screen_s *s,
                        FAR const pnut_ui_editor_t *e)
{
  FAR struct tpl_editor_s *t = editor_of(s);
  FAR lv_obj_t *frame;
  FAR lv_obj_t *ta;
  int32_t h = EDITOR_CONTENT - EDITOR_TOP - EDITOR_LINE_H;
  int32_t w = 240 - 2 * EDITOR_SIDE;
  int32_t lh = lv_font_get_line_height(&g_ui_text);
  int32_t inner = h - 2 * EDITOR_FRAME - 2 * EDITOR_PAD_V;

  frame = lv_obj_create(s->root);
  theme_box(frame);
  lv_obj_set_pos(frame, EDITOR_SIDE, BLOCK_HEADER_H + EDITOR_TOP);
  lv_obj_set_size(frame, w, h);
  lv_obj_set_style_border_width(frame, EDITOR_FRAME, 0);
  lv_obj_set_style_border_color(frame, lv_color_black(), 0);

  ta = lv_textarea_create(frame);
  t->area = ta;
  lv_obj_set_pos(ta, EDITOR_PAD_H - 1, EDITOR_PAD_V);
  lv_obj_set_size(ta, w - 2 * EDITOR_FRAME - 2 * (EDITOR_PAD_H - 1),
                  inner / lh * lh);
  lv_obj_set_style_bg_opa(ta, LV_OPA_TRANSP, 0);
  lv_obj_set_style_radius(ta, 0, 0);
  lv_obj_set_style_border_width(ta, 0, 0);
  lv_obj_set_style_pad_all(ta, 0, 0);
  lv_obj_set_style_pad_hor(ta, 1, 0);
  lv_obj_set_style_text_font(ta, &g_ui_text, 0);
  lv_obj_set_style_text_color(ta, lv_color_black(), 0);
  lv_obj_set_scrollbar_mode(ta, LV_SCROLLBAR_MODE_OFF);
  lv_obj_set_scroll_dir(ta, LV_DIR_VER);
  lv_obj_remove_flag(ta, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLL_ELASTIC |
                     LV_OBJ_FLAG_SCROLL_MOMENTUM |
                     LV_OBJ_FLAG_SCROLL_ON_FOCUS |
                     LV_OBJ_FLAG_SCROLL_CHAIN_VER);

  /* Note-Edit's cursor: a 2 px bar before the character, never blinking
   * (no animation's duration)
   */

  lv_obj_set_style_border_side(ta, LV_BORDER_SIDE_LEFT, LV_PART_CURSOR);
  lv_obj_set_style_border_width(ta, 2, LV_PART_CURSOR);
  lv_obj_set_style_border_color(ta, lv_color_black(), LV_PART_CURSOR);
  lv_obj_set_style_pad_left(ta, -1, LV_PART_CURSOR);
  lv_obj_set_style_anim_duration(ta, 0, LV_PART_CURSOR);

  lv_obj_set_style_text_font(ta, &g_ui_text,
                             LV_PART_TEXTAREA_PLACEHOLDER);
  lv_obj_set_style_text_color(ta, lv_color_black(),
                              LV_PART_TEXTAREA_PLACEHOLDER);
  if (e->placeholder[0] != '\0')
    {
      lv_textarea_set_placeholder_text(ta, app_text(e->placeholder,
                                                    s->ui->texts[1],
                                                    UI_TEXT_MAX));
    }

  t->line = editor_line(s, EDITOR_SIDE,
                        BLOCK_HEADER_H + EDITOR_CONTENT - EDITOR_LINE_H,
                        EDITOR_LINE_H);
  lv_anim_delete(ta, NULL);
}

/* Read-only: the pages' box and the text's label in it; the line under a
 * hairline, if the app gave one
 */

static void reader_make(FAR struct screen_s *s)
{
  FAR struct tpl_editor_s *t = editor_of(s);
  int32_t lh = lv_font_get_line_height(&g_ui_text);
  int32_t line = t->app_line[0] != '\0' ? READER_LINE_H : 0;
  int32_t y = BLOCK_HEADER_H + EDITOR_CONTENT - READER_LINE_H;

  t->page_h = (EDITOR_CONTENT - READER_TOP - line) / lh * lh;
  t->area = lv_obj_create(s->root);
  theme_box(t->area);
  lv_obj_set_pos(t->area, READER_SIDE, BLOCK_HEADER_H + READER_TOP);
  lv_obj_set_size(t->area, 240 - 2 * READER_SIDE, t->page_h);
  lv_obj_add_flag(t->area, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_scroll_dir(t->area, LV_DIR_VER);
  lv_obj_set_scrollbar_mode(t->area, LV_SCROLLBAR_MODE_OFF);

  t->text = lv_label_create(t->area);
  theme_label(t->text, &g_ui_text);
  lv_label_set_long_mode(t->text, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(t->text, lv_pct(100));
  lv_label_set_text(t->text, "");

  if (line > 0)
    {
      block_rule(s->root, 0, y, 240, true);
      t->line = editor_line(s, READER_SIDE, y + 1, READER_LINE_H - 1);
    }
}

static int editor_check(FAR const pnut_ui_show_request_t *in)
{
  return in->content.editor.size > TPL_EDITOR_MAX ? -EINVAL : 0;
}

static int editor_build(FAR struct screen_s *s,
                        FAR const pnut_ui_show_request_t *in)
{
  FAR const pnut_ui_editor_t *e = &in->content.editor;
  FAR struct app_scr_s *st = s->state;
  FAR struct tpl_editor_s *t = editor_of(s);

  t->size      = e->size;
  t->read_only = e->read_only;
  t->required  = e->required && !e->read_only;
  t->live      = e->live;
  t->app_off   = in->middle_off;
  t->start     = e->has_cursor ? e->cursor : TPL_EDITOR_END;
  strlcpy(t->app_line, e->line, sizeof(t->app_line));

  if (t->size > 0)
    {
      t->buf = malloc(t->size + 1);
      if (t->buf == NULL)
        {
          return -ENOMEM;
        }
    }

  if (t->read_only)
    {
      reader_make(s);

      /* No label of the app's: no primary action (Done is not one) */

      st->middle_off = st->middle_off || in->middle[0] == '\0';
    }
  else
    {
      editor_make(s, e);
      st->middle_off = t->app_off || (t->required && t->size == 0);
    }

  editor_line_show(s);
  if (t->size == 0)
    {
      editor_loaded(s);
    }

  return 0;
}

/* Read-only: pages; the primary action, the app's */

static bool reader_key(FAR struct screen_s *s, uint8_t action)
{
  FAR struct tpl_editor_s *t = editor_of(s);

  switch (action)
    {
      case UI_ACT_PAGE_NEXT:
      case UI_ACT_DOWN:
        reader_page(s, t->page + 1);
        return true;

      case UI_ACT_PAGE_PREV:
      case UI_ACT_UP:
        reader_page(s, t->page - 1);
        return true;

      case UI_ACT_OPEN:
      case UI_ACT_SOFT_MIDDLE:
        if (app_primary_on(s))
          {
            app_input(s, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
          }

        return true;

      default:
        return false;
    }
}

static bool editor_key(FAR struct screen_s *s, uint8_t action, uint32_t ch)
{
  FAR struct tpl_editor_s *t = editor_of(s);
  FAR struct host_app_s *app;

  if (!t->loaded)
    {
      return true;                /* Nothing until all of it came */
    }

  if (t->read_only)
    {
      return reader_key(s, action);
    }

  switch (action)
    {
      case UI_ACT_CHAR:
        editor_insert(s, ch);
        return true;

      case UI_ACT_CONFIRM:
        editor_insert(s, '\n');   /* Enter: a new line, never Done */
        return true;

      case UI_ACT_DELETE:
        if (lv_textarea_get_cursor_pos(t->area) > 0)
          {
            lv_textarea_delete_char(t->area);
            editor_typed(s);
          }

        return true;

      case UI_ACT_LEFT:
      case UI_ACT_RIGHT:
      case UI_ACT_UP:
      case UI_ACT_DOWN:
        editor_cursor(t, action);
        return true;

      case UI_ACT_OPEN:
      case UI_ACT_SOFT_MIDDLE:
        app = host_app(&s->ui->host);
        if (app_primary_on(s) && app != NULL)
          {
            tpl_editor_out(s, app, PNUT_UI_EDITED_WHY_DONE, true);
          }

        return true;

      case UI_ACT_LEAVE_FIELD:
        tpl_editor_back(s);       /* Find+Q: Cancel */
        return true;

      default:
        return false;
    }
}

static int editor_update(FAR struct screen_s *s,
                         FAR const pnut_ui_update_request_t *in)
{
  FAR struct tpl_editor_s *t = editor_of(s);

  switch (in->which_change)
    {
      case PNUT_UI_UPDATE_REQUEST_LINE_TAG:
        strlcpy(t->app_line, in->change.line, sizeof(t->app_line));
        break;

      case PNUT_UI_UPDATE_REQUEST_HINT_TAG:
        strlcpy(t->app_line, in->change.hint, sizeof(t->app_line));
        break;

      default:
        return -EINVAL;
    }

  editor_line_show(s);
  return 0;
}

/* Going: what was typed sent up first, if the app is still the open one
 * (its screen replaced by another Show); the text wiped
 */

static void editor_leave(FAR struct screen_s *s)
{
  FAR struct tpl_editor_s *t = editor_of(s);
  FAR struct host_app_s *app = host_app(&s->ui->host);
  FAR lv_obj_t *label;
  FAR char *text;

  if (app != NULL)
    {
      tpl_editor_out(s, app, PNUT_UI_EDITED_WHY_LEAVING, false);
    }

  if (t->pause != NULL)
    {
      pnut_timer_cancel(s->ui->module.loop, t->pause);
      t->pause = NULL;
    }

  if (t->buf != NULL)
    {
      explicit_bzero(t->buf, t->size + 1);
      free(t->buf);
      t->buf = NULL;
    }

  /* The labels' copies, deleted with the screen next */

  label = t->read_only ? t->text :
          t->area != NULL ? lv_textarea_get_label(t->area) : NULL;
  text = label != NULL ? lv_label_get_text(label) : NULL;
  if (text != NULL)
    {
      explicit_bzero(text, strlen(text));
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int tpl_editor_text(FAR struct screen_s *s,
                    FAR const pnut_ui_text_request_t *in)
{
  FAR struct tpl_editor_s *t = editor_of(s);

  if (t->loaded || t->buf == NULL || in->offset != t->got ||
      in->text.size > t->size - t->got)
    {
      return -EINVAL;
    }

  memcpy(t->buf + t->got, in->text.bytes, in->text.size);
  t->got += in->text.size;
  if (t->got == t->size)
    {
      editor_loaded(s);
    }

  return 0;
}

int tpl_editor_out(FAR struct screen_s *s, FAR struct host_app_s *app,
                   int why, bool always)
{
  FAR struct tpl_editor_s *t = editor_of(s);
  FAR const char *text;
  pnut_ui_edited_t ev;
  int ret;

  if (!t->loaded || t->read_only || (!always && !t->dirty))
    {
      return 0;
    }

  text = lv_textarea_get_text(t->area);
  memset(&ev, 0, sizeof(ev));
  ev.screen = ((FAR struct app_scr_s *)s->state)->screen;
  ev.size   = strlen(text);
  ev.why    = why;
  ev.edited = t->edited;
  ev.cursor = editor_byte(text, lv_textarea_get_cursor_pos(t->area));
  ret = host_edited(app, &ev, text);
  if (ret == 0)
    {
      t->dirty = false;
      t->sent  = editor_ms();
      if (t->pause != NULL)
        {
          pnut_timer_cancel(s->ui->module.loop, t->pause);
          t->pause = NULL;
        }
    }

  return ret;
}

void tpl_editor_back(FAR struct screen_s *s)
{
  FAR struct tpl_editor_s *t = editor_of(s);
  FAR struct host_app_s *app = host_app(&s->ui->host);
  pnut_ui_input_t in;

  if (app != NULL)
    {
      tpl_editor_out(s, app, PNUT_UI_EDITED_WHY_LEAVING, false);
    }

  memset(&in, 0, sizeof(in));
  in.action = PNUT_UI_INPUT_ACTION_BACK;
  in.edited = t->edited && !t->read_only;
  app_send_input(s, &in);
}

void tpl_editor_typing(FAR struct screen_s *s)
{
  FAR struct app_scr_s *st = s->state;
  FAR struct tpl_editor_s *t = editor_of(s);

  ui_typing(s, t->loaded && !t->read_only && st->sheet.screen == 0);
}

FAR const char *tpl_editor_right(FAR struct screen_s *s)
{
  return editor_of(s)->read_only ? UI_T_BACK : UI_T_CANCEL;
}

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct app_tpl_s g_tpl_editor =
{
  editor_check,
  editor_build,
  editor_key,
  NULL,
  editor_update,
  NULL,
  editor_leave,
  N_("Done")                      /* Translated where drawn */
};
