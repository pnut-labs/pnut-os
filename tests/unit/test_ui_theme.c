/****************************************************************************
 * pnut-os/tests/unit/test_ui_theme.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The system UI's fonts and icons, made at build time (tools/mkfont.py,
 * tools/mkicons.py): each font pack's font for every role; the letters
 * the UI needs, in every pack, what a pack's font lacks drawn by the Pnut
 * face of its role; each Pnut face's line its whole cell; the pack
 * chosen in Settings › Font kept and read back; and every icon an app
 * may name drawn at every size, a name the set lacks drawing nothing.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cmocka.h>

#include <lvgl/lvgl.h>
#include "apptpl.h"
#include "host.h"
#include "theme.h"
#include "icons.h"

/****************************************************************************
 * Public Data
 ****************************************************************************/

/* The fonts made in build/ui (the top-level Makefile's UI_FONTS) */

extern const lv_font_t g_ui_pnut_text;
extern const lv_font_t g_ui_pnut_text_bold;
extern const lv_font_t g_ui_pnut_large;
extern const lv_font_t g_ui_pnut_large_bold;
extern const lv_font_t g_ui_pnut_small;
extern const lv_font_t g_ui_pnut_num_s;
extern const lv_font_t g_ui_pnut_num_m;
extern const lv_font_t g_ui_pnut_num_l;
extern const lv_font_t g_ui_pnut_big;
extern const lv_font_t g_ui_dinish_text;
extern const lv_font_t g_ui_dinish_text_bold;
extern const lv_font_t g_ui_dinish_large;
extern const lv_font_t g_ui_dinish_large_bold;
extern const lv_font_t g_ui_ttyp0_text;
extern const lv_font_t g_ui_ttyp0_text_bold;

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* A pack's fonts of text (text_fonts()), which carry Latin and Cyrillic */

#define TEXT_FONTS  6

static const lv_font_t * const g_icons[] =
{
  &g_ui_icons_11, &g_ui_icons_12, &g_ui_icons_14, &g_ui_icons_16,
  &g_ui_icons_18, &g_ui_icons_20, &g_ui_icons_44,
};

static const int g_icon_sizes[] =
{
  11, 12, 14, 16, 18, 20, 44
};

/* Every icon an app may name, as the system UI looks them up (app.c) */

struct icon_s
{
  const char *name;
  const char *glyph;
};

static const struct icon_s g_icon_table[] =
{
  UI_ICON_TABLE
};

/* The set's size at each number of it (ui.proto's UiWelcome.icon_set):
 * an icon added raises HOST_ICON_SET, and gets a line here
 */

#define ICONS_BEFORE    50        /* The set before the number, 0 */
#define ICONS_SET_1     64        /* 1: the weather conditions */
#define ICONS_SET_2     65        /* 2: plus */
#define ICONS_SET_3     66        /* 3: shake */

/* The weather conditions (set 1), by the names apps use (RFC 0037) */

static const char * const g_weather[] =
{
  "wx-clear-day", "wx-clear-night", "wx-partly-day", "wx-partly-night",
  "wx-cloudy", "wx-fog", "wx-drizzle", "wx-rain", "wx-showers-day",
  "wx-showers-night", "wx-freezing", "wx-snow", "wx-thunder",
  "wx-unknown"
};

/* Each Pnut face's cell: its line and its baseline (the Makefile's
 * cells: Pnut Pixel's ink, 13 up and 3 down, in 16; Large 15 and 5;
 * Small 11 and 2; big Pnut Pixel's doubled; the Numerals as declared)
 */

struct cell_s
{
  const lv_font_t *font;
  int line;
  int base;
};

static const struct cell_s g_cells[] =
{
  { &g_ui_pnut_text, 16, 3 },
  { &g_ui_pnut_text_bold, 16, 3 },
  { &g_ui_pnut_large, 20, 5 },
  { &g_ui_pnut_large_bold, 20, 5 },
  { &g_ui_pnut_small, 13, 2 },
  { &g_ui_pnut_big, 32, 6 },
  { &g_ui_pnut_num_s, 19, 3 },
  { &g_ui_pnut_num_m, 32, 4 },
  { &g_ui_pnut_num_l, 55, 7 },
};

/* The glyphs of Small that leave its cell, mkfont.py says: the Latvian
 * letters with a comma below, 1 px under it (the note's question 4)
 */

static const uint32_t g_small_out[] =
{
  0x0122, 0x0136, 0x0137, 0x013b, 0x013c, 0x0145, 0x0146
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool has(const lv_font_t *font, uint32_t cp)
{
  lv_font_glyph_dsc_t dsc;

  return lv_font_get_glyph_dsc(font, &dsc, cp, 0) && dsc.adv_w > 0;
}

/* Whether the font itself has the glyph, not a font it falls back to */

static bool own(const lv_font_t *font, uint32_t cp)
{
  lv_font_glyph_dsc_t dsc;

  memset(&dsc, 0, sizeof(dsc));
  return font->get_glyph_dsc(font, &dsc, cp, 0);
}

/* A pack's fonts of text */

static void text_fonts(const struct theme_pack_s *p,
                       const lv_font_t *fonts[TEXT_FONTS])
{
  fonts[0] = p->text;
  fonts[1] = p->text_bold;
  fonts[2] = p->large;
  fonts[3] = p->large_bold;
  fonts[4] = p->small;
  fonts[5] = p->big;
}

static void test_theme_text_glyphs(void **state)
{
  const lv_font_t *text[TEXT_FONTS];
  size_t i;
  size_t j;

  for (i = 0; i < THEME_PACKS; i++)
    {
      text_fonts(&g_theme_packs[i], text);
      for (j = 0; j < TEXT_FONTS; j++)
        {
          assert_non_null(text[j]);
          assert_true(has(text[j], 'A'));
          assert_true(has(text[j], 0x0105));   /* ą */
          assert_true(has(text[j], 0x00b7));   /* · */
          assert_true(has(text[j], 0x2022));   /* • */
          assert_true(has(text[j], 0x2026));   /* … */
          assert_true(has(text[j], 0x2190));   /* ← */
          assert_true(has(text[j], 0x2192));   /* → */
          assert_true(has(text[j], 0x2212));   /* − */
          assert_true(has(text[j], 0x00d7));   /* × */
          assert_true(has(text[j], 0x0407));   /* Ї */
          assert_true(has(text[j], 0x0436));   /* ж */
          assert_true(has(text[j], 0x202f));   /* Narrow no-break space */
        }
    }
}

/* The packs: Pnut Pixel first and in use by default, each id its own, in
 * Settings › Font's order; each role's font
 */

/* The Pnut faces a name may be drawn in, and big, have one character set:
 * describe_name() asks each of them, and the Readout's result ladder
 * checks against big alone
 */

static void test_theme_pnut_one_set(void **state)
{
  static const lv_font_t *const faces[] =
  {
    &g_ui_pnut_text_bold, &g_ui_pnut_large, &g_ui_pnut_large_bold,
    &g_ui_pnut_small, &g_ui_pnut_big
  };

  uint32_t cp;
  size_t i;
  int n = 0;

  for (cp = 0x20; cp < 0x3000; cp++)
    {
      bool in = own(&g_ui_pnut_text, cp);

      n += in;
      for (i = 0; i < sizeof(faces) / sizeof(faces[0]); i++)
        {
          if (own(faces[i], cp) != in)
            {
              fail_msg("U+%04X: face %zu differs from the text", cp, i);
            }
        }
    }

  assert_true(n > 300);
}

static void test_theme_packs(void **state)
{
  const struct theme_pack_s *p;
  size_t i;
  size_t j;

  assert_ptr_equal(g_theme_pack, &g_theme_packs[0]);
  assert_string_equal(g_theme_packs[0].id, "pnutpixel");
  assert_string_equal(g_theme_packs[0].name, "Pnut Pixel");
  assert_string_equal(g_theme_packs[1].id, "dinish");
  assert_string_equal(g_theme_packs[1].name, "DINish Condensed");
  assert_string_equal(g_theme_packs[2].id, "ttyp0");
  assert_string_equal(g_theme_packs[2].name, "ttyp0");

  /* Pnut Pixel: the Pnut faces, all of them */

  p = &g_theme_packs[0];
  assert_ptr_equal(p->text, &g_ui_pnut_text);
  assert_ptr_equal(p->text_bold, &g_ui_pnut_text_bold);
  assert_ptr_equal(p->large, &g_ui_pnut_large);
  assert_ptr_equal(p->large_bold, &g_ui_pnut_large_bold);

  /* DINish Condensed: its own text and large */

  p = &g_theme_packs[1];
  assert_ptr_equal(p->text, &g_ui_dinish_text);
  assert_ptr_equal(p->text_bold, &g_ui_dinish_text_bold);
  assert_ptr_equal(p->large, &g_ui_dinish_large);
  assert_ptr_equal(p->large_bold, &g_ui_dinish_large_bold);

  /* ttyp0: its own text, Pnut Large until its 16 px is built */

  p = &g_theme_packs[2];
  assert_ptr_equal(p->text, &g_ui_ttyp0_text);
  assert_ptr_equal(p->text_bold, &g_ui_ttyp0_text_bold);
  assert_ptr_equal(p->large, &g_ui_pnut_large);
  assert_ptr_equal(p->large_bold, &g_ui_pnut_large_bold);

  /* Small, the Numerals and big: Pnut's in every pack.  One line in
   * every pack: the text and its bold on Pnut Pixel's, 16; large and its
   * bold on Pnut Large's, 20.
   */

  for (i = 0; i < THEME_PACKS; i++)
    {
      p = &g_theme_packs[i];
      assert_int_equal(lv_font_get_line_height(p->text), 16);
      assert_int_equal(lv_font_get_line_height(p->text_bold), 16);
      assert_int_equal(lv_font_get_line_height(p->large), 20);
      assert_int_equal(lv_font_get_line_height(p->large_bold), 20);
      assert_ptr_equal(p->small, &g_ui_pnut_small);
      assert_ptr_equal(p->num_s, &g_ui_pnut_num_s);
      assert_ptr_equal(p->num_m, &g_ui_pnut_num_m);
      assert_ptr_equal(p->num_l, &g_ui_pnut_num_l);
      assert_ptr_equal(p->big, &g_ui_pnut_big);
      assert_true(strlen(p->id) < THEME_PACK_MAX);
      assert_true(p->name[0] != '\0');
      assert_true(p->about[0] != '\0');
      for (j = 0; j < i; j++)
        {
          assert_string_not_equal(p->id, g_theme_packs[j].id);
          assert_ptr_not_equal(p->text, g_theme_packs[j].text);
        }
    }

  /* In use: the roles' names are the pack's; out of range, Pnut Pixel */

  theme_pack_use(1);
  assert_ptr_equal(g_theme_pack, &g_theme_packs[1]);
  assert_ptr_equal(&g_ui_text, &g_ui_dinish_text);
  assert_ptr_equal(&g_ui_text_bold, &g_ui_dinish_text_bold);
  assert_ptr_equal(&g_ui_large, &g_ui_dinish_large);
  assert_ptr_equal(&g_ui_large_bold, &g_ui_dinish_large_bold);
  assert_ptr_equal(&g_ui_small, &g_ui_pnut_small);
  assert_ptr_equal(&g_ui_num_s, &g_ui_pnut_num_s);
  assert_ptr_equal(&g_ui_num_m, &g_ui_pnut_num_m);
  assert_ptr_equal(&g_ui_num_l, &g_ui_pnut_num_l);
  assert_ptr_equal(&g_ui_big, &g_ui_pnut_big);
  theme_pack_use(2);
  assert_ptr_equal(&g_ui_text, &g_ui_ttyp0_text);
  assert_ptr_equal(&g_ui_large, &g_ui_pnut_large);
  theme_pack_use(THEME_PACKS);
  assert_ptr_equal(g_theme_pack, &g_theme_packs[0]);
  assert_ptr_equal(&g_ui_text, &g_ui_pnut_text);
  theme_pack_use(-1);
  assert_ptr_equal(g_theme_pack, &g_theme_packs[0]);
}

/* What a pack's font lacks, the Pnut face of its role draws, at run time
 * (its fallback): DINish has no arrows, which its own glyphs do not hold
 * (nothing merged), yet a label draws them, from Pnut Pixel
 */

static void check_fallback(const lv_font_t *font, const lv_font_t *pnut,
                           uint32_t cp)
{
  lv_font_glyph_dsc_t dsc;
  lv_draw_buf_t *buf;
  const uint8_t *px;
  uint32_t stride;
  int ink = 0;
  int i;

  assert_false(own(font, cp));
  assert_true(lv_font_get_glyph_dsc(font, &dsc, cp, 0));
  assert_ptr_equal(dsc.resolved_font, pnut);
  assert_true(dsc.box_w > 0 && dsc.box_h > 0);

  buf = lv_draw_buf_create(dsc.box_w, dsc.box_h, LV_COLOR_FORMAT_A8,
                           LV_STRIDE_AUTO);
  assert_non_null(buf);
  assert_ptr_equal(lv_font_get_glyph_bitmap(&dsc, buf), buf);
  px = buf->data;
  stride = lv_draw_buf_width_to_stride(dsc.box_w, LV_COLOR_FORMAT_A8);
  for (i = 0; i < dsc.box_w * dsc.box_h; i++)
    {
      ink += px[(i / dsc.box_w) * stride + i % dsc.box_w] != 0;
    }

  assert_true(ink > 0);
  lv_draw_buf_destroy(buf);
}

static void test_theme_fallback(void **state)
{
  lv_init();

  assert_ptr_equal(g_ui_dinish_text.fallback, &g_ui_pnut_text);
  assert_ptr_equal(g_ui_dinish_text_bold.fallback, &g_ui_pnut_text_bold);
  assert_ptr_equal(g_ui_dinish_large.fallback, &g_ui_pnut_large);
  assert_ptr_equal(g_ui_dinish_large_bold.fallback, &g_ui_pnut_large_bold);
  assert_ptr_equal(g_ui_ttyp0_text.fallback, &g_ui_pnut_text);
  assert_ptr_equal(g_ui_ttyp0_text_bold.fallback, &g_ui_pnut_text_bold);
  assert_null(g_ui_pnut_text.fallback);

  check_fallback(&g_ui_dinish_text, &g_ui_pnut_text, 0x2190);
  check_fallback(&g_ui_dinish_text, &g_ui_pnut_text, 0x2192);
  check_fallback(&g_ui_dinish_text_bold, &g_ui_pnut_text_bold, 0x2192);
  check_fallback(&g_ui_dinish_large, &g_ui_pnut_large, 0x2190);
  check_fallback(&g_ui_dinish_large_bold, &g_ui_pnut_large_bold, 0x2192);

  /* The narrow no-break space too, which has no ink: its own advance,
   * from Pnut Pixel
   */

  assert_false(own(&g_ui_dinish_text, 0x202f));
  assert_true(has(&g_ui_dinish_text, 0x202f));

  /* A character the Pnut faces lack too is drawn by none (œ in Pnut
   * Pixel); one DINish has is its own
   */

  assert_false(has(&g_ui_pnut_text, 0x0153));
  assert_true(own(&g_ui_dinish_text, 0x0153));

  lv_deinit();
}

/* The marks' text: the pack's text, then the icons, then what the text
 * falls back to
 */

static void test_theme_marks(void **state)
{
  size_t i;

  for (i = 0; i < THEME_PACKS; i++)
    {
      lv_init();
      theme_pack_use(i);
      theme_init();
      assert_int_equal(g_ui_text_marks.line_height, g_ui_text.line_height);
      assert_true(has(&g_ui_text_marks, 'A'));
      assert_true(has(&g_ui_text_marks, 0xe014));   /* The lock */
      assert_true(has(&g_ui_text_marks, 0x2192));   /* → */
      lv_deinit();
    }

  theme_pack_use(0);
}

static void write_file(const char *path, const char *text)
{
  FILE *f = fopen(path, "w");

  assert_non_null(f);
  assert_int_equal(fputs(text, f) >= 0, 1);
  assert_int_equal(fclose(f), 0);
}

/* The choice's file: written (its folder made), read back; anything else
 * in it, or none, is Pnut Pixel
 */

static void test_theme_pack_file(void **state)
{
  char dir[] = "/tmp/test_ui_theme.XXXXXX";
  char sub[64];
  char path[96];
  char tmp[104];

  assert_non_null(mkdtemp(dir));
  snprintf(sub, sizeof(sub), "%s/ui", dir);
  snprintf(path, sizeof(path), "%s/font", sub);
  snprintf(tmp, sizeof(tmp), "%s.new", path);

  assert_int_equal(theme_pack_load(NULL), 0);
  assert_int_equal(theme_pack_load(path), 0);   /* None yet */
  assert_int_equal(theme_pack_save(NULL, "dinish"), -EINVAL);

  assert_int_equal(theme_pack_save(path, "dinish"), 0);
  assert_int_equal(theme_pack_load(path), 1);
  assert_int_equal(access(tmp, F_OK), -1);
  assert_int_equal(theme_pack_save(path, "ttyp0"), 0);
  assert_int_equal(theme_pack_load(path), 2);
  assert_int_equal(theme_pack_save(path, "pnutpixel"), 0);
  assert_int_equal(theme_pack_load(path), 0);

  /* An id no pack has is refused, and the file kept */

  assert_int_equal(theme_pack_save(path, "dinish"), 0);
  assert_int_equal(theme_pack_save(path, "comic"), -EINVAL);
  assert_int_equal(theme_pack_load(path), 1);

  /* Written by hand: no newline, another word, nothing */

  write_file(path, "ttyp0");
  assert_int_equal(theme_pack_load(path), 2);
  write_file(path, "dinishx\n");
  assert_int_equal(theme_pack_load(path), 0);
  write_file(path, "");
  assert_int_equal(theme_pack_load(path), 0);
  write_file(path, "a much longer word than any id\n");
  assert_int_equal(theme_pack_load(path), 0);

  assert_int_equal(unlink(path), 0);
  assert_int_equal(rmdir(sub), 0);
  assert_int_equal(rmdir(dir), 0);
}

/* The Numerals: a clock's, a PIN's dots, a number's; nothing else */

static void test_theme_numerals(void **state)
{
  static const uint32_t more[] =
  {
    ' ', '+', ',', '-', '.', ':', 0x00b0, 0x2212, 0x25cf
  };

  const lv_font_t *num[3] =
  {
    &g_ui_num_s, &g_ui_num_m, &g_ui_num_l
  };

  size_t i;
  size_t j;
  uint32_t c;

  for (i = 0; i < 3; i++)
    {
      for (c = '0'; c <= '9'; c++)
        {
          assert_true(has(num[i], c));
        }

      for (j = 0; j < sizeof(more) / sizeof(more[0]); j++)
        {
          assert_true(has(num[i], more[j]));
        }

      assert_false(has(num[i], 'A'));
      assert_false(has(num[i], 0x2022));
      assert_null(num[i]->fallback);
    }
}

static void test_theme_icons(void **state)
{
  size_t i;

  for (i = 0; i < sizeof(g_icons) / sizeof(g_icons[0]); i++)
    {
      assert_true(has(g_icons[i], 0xe000));
      assert_int_equal(g_icons[i]->line_height, g_icon_sizes[i]);
    }

  /* The names are UTF-8 strings of the icons' code points, in the order of
   * the SVGs' names: the first and the last (a dropped SVG shows here),
   * and the lock the marks' text draws
   */

  assert_string_equal(UI_ICON_AI_CHAT, "\xee\x80\x80");
  assert_string_equal(UI_ICON_LOCK, "\xee\x80\x94");
  assert_string_equal(UI_ICON_WIFI, "\xee\x80\xb3");
  assert_string_equal(UI_ICON_WX_UNKNOWN, "\xee\x81\x81");
}

/* An icon's code point, from its UTF-8 string (three bytes, U+E000 on) */

static uint32_t icon_cp(const char *glyph)
{
  const uint8_t *b = (const uint8_t *)glyph;

  assert_int_equal(strlen(glyph), 3);
  assert_int_equal(b[0] & 0xf0, 0xe0);
  return ((uint32_t)(b[0] & 0x0f) << 12) | ((uint32_t)(b[1] & 0x3f) << 6) |
         (b[2] & 0x3f);
}

/* Every icon of the table, the weather conditions among them, found by
 * its name and drawn at every size, 44 px included: a glyph with ink,
 * a whole cell wide; its name fits an app's 16 bytes; and the set's size
 * is its number's, so an icon added without raising the number fails
 */

static void test_theme_icon_names(void **state)
{
  lv_font_glyph_dsc_t dsc;
  size_t n = sizeof(g_icon_table) / sizeof(g_icon_table[0]);
  size_t i;
  size_t j;
  uint32_t cp;

  assert_int_equal(HOST_ICON_SET, 3);
  assert_int_equal(n, ICONS_SET_3);
  assert_true(ICONS_BEFORE + sizeof(g_weather) / sizeof(g_weather[0]) ==
              ICONS_SET_1);

  for (i = 0; i < n; i++)
    {
      assert_true(strlen(g_icon_table[i].name) <= 16);
      assert_string_equal(app_icon(g_icon_table[i].name),
                          g_icon_table[i].glyph);
      cp = icon_cp(g_icon_table[i].glyph);
      for (j = 0; j < sizeof(g_icons) / sizeof(g_icons[0]); j++)
        {
          memset(&dsc, 0, sizeof(dsc));
          assert_true(lv_font_get_glyph_dsc(g_icons[j], &dsc, cp, 0));
          assert_true(dsc.box_w > 0 && dsc.box_h > 0);
          assert_int_equal(dsc.adv_w, g_icon_sizes[j]);
        }
    }

  for (i = 0; i < sizeof(g_weather) / sizeof(g_weather[0]); i++)
    {
      assert_non_null(app_icon(g_weather[i]));
    }

  assert_true(ICONS_SET_1 + 1 == ICONS_SET_2);
  assert_non_null(app_icon("plus"));
  assert_true(ICONS_SET_2 + 1 == ICONS_SET_3);
  assert_non_null(app_icon("shake"));

  assert_string_equal(app_icon("wx-rain"), UI_ICON_WX_RAIN);
  assert_string_equal(app_icon("wx-showers-night"),
                      UI_ICON_WX_SHOWERS_NIGHT);
}

/* A name the set lacks gives no icon, so nothing is drawn: a newer one,
 * a near miss, an empty name
 */

static void test_theme_icon_unknown(void **state)
{
  assert_null(app_icon("wx-hail"));
  assert_null(app_icon("WX-RAIN"));
  assert_null(app_icon("wx-rain "));
  assert_null(app_icon("wx"));
  assert_null(app_icon(""));
  assert_null(app_icon(NULL));
}

/* The mark of what failed is a solid disc with its "!" cut out, at every
 * size: down its middle ink, the "!"'s stroke, ink, its dot, ink, the
 * stroke the longer; across the stroke, ink on both sides, from the edge
 * to it.  As a ring it loses its dot at the small sizes, and is the clock.
 */

static void check_alert(const lv_font_t *font, int size)
{
  lv_font_glyph_dsc_t dsc;
  lv_draw_buf_t *buf;
  const uint8_t *px;
  uint32_t stride;
  int from[6];                    /* Where each run down the middle begins */
  int ink = 0;
  int runs = 0;
  int x;
  int y;

  memset(&dsc, 0, sizeof(dsc));
  assert_true(lv_font_get_glyph_dsc(font, &dsc, icon_cp(UI_ICON_ALERT), 0));
  buf = lv_draw_buf_create(dsc.box_w, dsc.box_h, LV_COLOR_FORMAT_A8,
                           LV_STRIDE_AUTO);
  assert_non_null(buf);
  assert_ptr_equal(lv_font_get_glyph_bitmap(&dsc, buf), buf);
  px = buf->data;
  stride = lv_draw_buf_width_to_stride(dsc.box_w, LV_COLOR_FORMAT_A8);

  x = dsc.box_w / 2;
  for (y = 0; y < dsc.box_h; y++)
    {
      if (y == 0 || (px[y * stride + x] != 0) !=
                    (px[(y - 1) * stride + x] != 0))
        {
          assert_true(runs < 5);
          from[runs++] = y;
        }
    }

  from[runs] = dsc.box_h;
  if (runs != 5 || from[2] - from[1] <= from[4] - from[3])
    {
      print_message("%d px: no \"!\" in it\n", size);
      fail();
    }

  y = (from[1] + from[2]) / 2;
  runs = 0;
  for (x = 0; x < dsc.box_w; x++)
    {
      ink  += px[y * stride + x] != 0;
      runs += px[y * stride + x] != 0 &&
              (x == 0 || px[y * stride + x - 1] == 0);
    }

  if (runs != 2 || ink * 3 < dsc.box_w * 2)
    {
      print_message("%d px: not solid\n", size);
      fail();
    }

  lv_draw_buf_destroy(buf);
}

static void test_theme_icon_alert(void **state)
{
  size_t i;

  lv_init();
  for (i = 0; i < sizeof(g_icons) / sizeof(g_icons[0]); i++)
    {
      check_alert(g_icons[i], g_icon_sizes[i]);
    }

  lv_deinit();
}

/* Whether cp may leave font's cell (Small's comma-below letters) */

static bool may_leave(const lv_font_t *font, uint32_t cp)
{
  size_t i;

  if (font != &g_ui_pnut_small)
    {
      return false;
    }

  for (i = 0; i < sizeof(g_small_out) / sizeof(g_small_out[0]); i++)
    {
      if (cp == g_small_out[i])
        {
          return true;
        }
    }

  return false;
}

/* Every glyph of a font, decoded by LVGL as it draws it: the tools trim a
 * glyph's box to its ink, so a right decode touches the box's four edges;
 * and the box lies within the font's line, which labels clip to (Small's
 * comma-below letters, 1 px under it, apart).  Its own glyphs only, not
 * its fallback's.
 */

static void check_glyphs(const lv_font_t *font)
{
  lv_font_glyph_dsc_t dsc;
  lv_draw_buf_t *buf;
  const uint8_t *px;
  uint32_t stride;
  uint32_t cp;
  int x;
  int y;
  bool top;
  bool bottom;
  bool left;
  bool right;
  int n = 0;

  for (cp = 0x20; cp < 0xe100; cp++)
    {
      if (!own(font, cp) || !lv_font_get_glyph_dsc(font, &dsc, cp, 0) ||
          dsc.box_w == 0 || dsc.box_h == 0)
        {
          continue;
        }

      if (dsc.ofs_y < -font->base_line ||
          dsc.ofs_y + dsc.box_h > font->line_height - font->base_line)
        {
          if (may_leave(font, cp))
            {
              assert_int_equal(dsc.ofs_y, -font->base_line - 1);
              assert_true(dsc.ofs_y + dsc.box_h <=
                          font->line_height - font->base_line);
            }
          else
            {
              print_message("U+%04lx: outside its line\n",
                            (unsigned long)cp);
              fail();
            }
        }

      buf = lv_draw_buf_create(dsc.box_w, dsc.box_h, LV_COLOR_FORMAT_A8,
                               LV_STRIDE_AUTO);
      assert_non_null(buf);
      assert_ptr_equal(lv_font_get_glyph_bitmap(&dsc, buf), buf);
      px = buf->data;
      stride = lv_draw_buf_width_to_stride(dsc.box_w, LV_COLOR_FORMAT_A8);

      top = bottom = left = right = false;
      for (y = 0; y < dsc.box_h; y++)
        {
          for (x = 0; x < dsc.box_w; x++)
            {
              if (px[y * stride + x] != 0)
                {
                  top    |= y == 0;
                  bottom |= y == dsc.box_h - 1;
                  left   |= x == 0;
                  right  |= x == dsc.box_w - 1;
                }
            }
        }

      if (!(top && bottom && left && right))
        {
          print_message("U+%04lx: ink off its box\n", (unsigned long)cp);
        }

      assert_true(top && bottom && left && right);
      lv_draw_buf_destroy(buf);
      n++;
    }

  assert_true(n > 0);
}

/* A letter's counter stays open in every pack's text and large, regular
 * and bold: the middle row of n, u, m and o has ink, then none, then ink
 * again (FreeType's auto-hinter fills DINish Condensed Bold's at 13 px)
 */

static bool open_counter(const lv_font_t *font, uint32_t cp)
{
  lv_font_glyph_dsc_t dsc;
  lv_draw_buf_t *buf;
  const uint8_t *row;
  uint32_t stride;
  int runs = 0;
  bool ink = false;
  int x;

  assert_true(own(font, cp));
  assert_true(lv_font_get_glyph_dsc(font, &dsc, cp, 0));
  assert_true(dsc.box_w > 0 && dsc.box_h > 0);

  buf = lv_draw_buf_create(dsc.box_w, dsc.box_h, LV_COLOR_FORMAT_A8,
                           LV_STRIDE_AUTO);
  assert_non_null(buf);
  assert_ptr_equal(lv_font_get_glyph_bitmap(&dsc, buf), buf);
  stride = lv_draw_buf_width_to_stride(dsc.box_w, LV_COLOR_FORMAT_A8);
  row = (const uint8_t *)buf->data + (dsc.box_h / 2) * stride;
  for (x = 0; x < dsc.box_w; x++)
    {
      if (row[x] != 0 && !ink)
        {
          runs++;
        }

      ink = row[x] != 0;
    }

  lv_draw_buf_destroy(buf);
  return runs >= 2;
}

static void test_theme_counters(void **state)
{
  static const char letters[] = "numo";
  const lv_font_t *fonts[4];
  size_t i;
  size_t j;
  size_t k;

  for (i = 0; i < THEME_PACKS; i++)
    {
      fonts[0] = g_theme_packs[i].text;
      fonts[1] = g_theme_packs[i].text_bold;
      fonts[2] = g_theme_packs[i].large;
      fonts[3] = g_theme_packs[i].large_bold;
      for (j = 0; j < 4; j++)
        {
          for (k = 0; letters[k] != '\0'; k++)
            {
              if (!open_counter(fonts[j], (uint8_t)letters[k]))
                {
                  print_message("%s, font %zu: '%c' filled\n",
                                g_theme_packs[i].id, j, letters[k]);
                  fail();
                }
            }
        }
    }
}

/* Each Pnut face's line is its cell, and no glyph of it leaves it (but
 * Small's comma-below letters); big is Pnut Pixel Bold doubled
 */

static void test_theme_cells(void **state)
{
  lv_font_glyph_dsc_t dsc;
  lv_font_glyph_dsc_t twice;
  size_t i;
  uint32_t cp;

  lv_init();
  for (i = 0; i < sizeof(g_cells) / sizeof(g_cells[0]); i++)
    {
      assert_int_equal(g_cells[i].font->line_height, g_cells[i].line);
      assert_int_equal(g_cells[i].font->base_line, g_cells[i].base);
      check_glyphs(g_cells[i].font);
    }

  for (cp = 0x20; cp < 0x2200; cp++)
    {
      if (!own(&g_ui_pnut_text_bold, cp))
        {
          assert_false(own(&g_ui_pnut_big, cp));
          continue;
        }

      assert_true(lv_font_get_glyph_dsc(&g_ui_pnut_text_bold, &dsc, cp, 0));
      assert_true(lv_font_get_glyph_dsc(&g_ui_pnut_big, &twice, cp, 0));
      assert_int_equal(twice.adv_w, 2 * dsc.adv_w);
      assert_int_equal(twice.box_w, 2 * dsc.box_w);
      assert_int_equal(twice.box_h, 2 * dsc.box_h);
      assert_int_equal(twice.ofs_x, 2 * dsc.ofs_x);
      assert_int_equal(twice.ofs_y, 2 * dsc.ofs_y);
    }

  lv_deinit();
}

static void test_theme_glyphs_decode(void **state)
{
  const lv_font_t *text[TEXT_FONTS];
  size_t i;
  size_t j;

  lv_init();
  for (i = 0; i < THEME_PACKS; i++)
    {
      text_fonts(&g_theme_packs[i], text);
      for (j = 0; j < TEXT_FONTS; j++)
        {
          check_glyphs(text[j]);
        }
    }

  for (i = 0; i < sizeof(g_icons) / sizeof(g_icons[0]); i++)
    {
      check_glyphs(g_icons[i]);
    }

  lv_deinit();
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_theme_text_glyphs),
    cmocka_unit_test(test_theme_pnut_one_set),
    cmocka_unit_test(test_theme_packs),
    cmocka_unit_test(test_theme_fallback),
    cmocka_unit_test(test_theme_marks),
    cmocka_unit_test(test_theme_pack_file),
    cmocka_unit_test(test_theme_numerals),
    cmocka_unit_test(test_theme_icons),
    cmocka_unit_test(test_theme_icon_names),
    cmocka_unit_test(test_theme_icon_unknown),
    cmocka_unit_test(test_theme_icon_alert),
    cmocka_unit_test(test_theme_cells),
    cmocka_unit_test(test_theme_counters),
    cmocka_unit_test(test_theme_glyphs_decode),
  };

  return cmocka_run_group_tests_name("ui_theme", tests, NULL, NULL);
}
