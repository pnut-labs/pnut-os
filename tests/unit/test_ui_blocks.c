/****************************************************************************
 * pnut-os/tests/unit/test_ui_blocks.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The system UI's blocks (blocks.c): the header with the device's state,
 * the softkeys, tiles; a tap on one reaches its screen as its key would.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <cmocka.h>

#include <lvgl/lvgl.h>

#include "blocks.h"
#include "describe.h"
#include "icons.h"
#include "keymap.h"
#include "list.h"
#include "status.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define WIDTH    240
#define HEIGHT   320
#define PALETTE  8

/* 2026-09-22 12:06:59 UTC */

#define BLOCKS_NOW   1790078819

/****************************************************************************
 * Private Data
 ****************************************************************************/

static uint8_t g_buf[PALETTE + WIDTH / 8 * HEIGHT];
static int g_invalidated;
static int32_t g_top;             /* The rows of it since drawn_none() */
static int32_t g_bottom;
static uint32_t g_keys[8];
static int g_nkeys;
static uint16_t g_ids[8];
static int g_nids;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void flush(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
  lv_display_flush_ready(disp);
}

static void invalidated(lv_event_t *e)
{
  const lv_area_t *area = lv_event_get_param(e);

  g_invalidated++;
  g_top    = LV_MIN(g_top, area->y1);
  g_bottom = LV_MAX(g_bottom, area->y2);
}

/* All drawn, and nothing changed since */

static void drawn_none(void)
{
  lv_refr_now(NULL);
  g_invalidated = 0;
  g_top    = HEIGHT;
  g_bottom = -1;
}

static void on_key(lv_event_t *e)
{
  g_keys[g_nkeys++] = lv_event_get_key(e);
}

static void on_block(lv_event_t *e)
{
  g_ids[g_nids++] = (uint16_t)(uintptr_t)lv_event_get_param(e);
}

static lv_obj_t *start(void)
{
  lv_display_t *disp;
  lv_obj_t *scr;

  lv_init();
  disp = lv_display_create(WIDTH, HEIGHT);
  lv_display_set_color_format(disp, LV_COLOR_FORMAT_I1);
  lv_display_set_buffers(disp, g_buf, NULL, sizeof(g_buf),
                         LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_flush_cb(disp, flush);
  lv_display_add_event_cb(disp, invalidated, LV_EVENT_INVALIDATE_AREA,
                          NULL);
  theme_init();

  scr = lv_screen_active();
  theme_screen(scr);
  lv_obj_add_event_cb(scr, on_key, LV_EVENT_KEY, NULL);
  lv_obj_add_event_cb(scr, on_block, g_ui_event_block, NULL);
  g_nkeys = 0;
  g_nids  = 0;
  return scr;
}

static void test_blocks_header(void **state)
{
  struct ui_status_s st;
  lv_obj_t *header;
  struct tm tm;

  header = block_header(start(), UI_ICON_MENU, "Menu");

  /* Before any topic: nothing known, nothing lit */

  memset(&st, 0, sizeof(st));
  pnut_tz_parse("CET-1CEST,M3.5.0,M10.5.0/3", &st.tz);
  status_local(&st, BLOCKS_NOW, &tm);
  block_header_status(header, &st, &tm);
  assert_string_equal(block_header_text(header, BLOCK_HEADER_TIME),
                      "\xe2\x80\x94");
  assert_string_equal(block_header_text(header, BLOCK_HEADER_BATTERY),
                      "\xe2\x80\x94");
  assert_int_equal(block_header_lit(header, false), 0);
  assert_int_equal(block_header_lit(header, true), 0);
  assert_false(block_header_wifi(header));

  /* Known: Telephony's 3 bars light 4 steps; 84 % charging */

  st.has_time  = true;
  st.has_tel   = true;
  st.tel.modem = PNUT_TELEPHONY_INFO_MODEM_ON;
  st.tel.bars  = 3;
  st.has_wifi  = true;
  st.wifi.state = PNUT_WIFI_INFO_STATE_JOINED;
  st.has_battery = true;
  st.battery   = 84;
  st.charging  = true;
  block_header_status(header, &st, &tm);
  assert_string_equal(block_header_text(header, BLOCK_HEADER_TIME),
                      "14:06");
  assert_string_equal(block_header_text(header, BLOCK_HEADER_BATTERY),
                      "84%+");
  assert_int_equal(block_header_lit(header, false), 4);
  assert_int_equal(block_header_lit(header, true), 5);
  assert_true(block_header_wifi(header));

  /* The modem off: no signal lit */

  st.tel.modem = PNUT_TELEPHONY_INFO_MODEM_OFF;
  block_header_status(header, &st, &tm);
  assert_int_equal(block_header_lit(header, false), 0);

  /* The page, shown from two pages */

  block_header_page(header, 0, 1);
  assert_string_equal(block_header_text(header, BLOCK_HEADER_PAGE), "");
  block_header_page(header, 1, 4);
  assert_string_equal(block_header_text(header, BLOCK_HEADER_PAGE), "2/4");
  lv_deinit();
}

/* The title and what is at its right: the title whole while it has room,
 * else cut at a character with an ellipsis, spaces before it off, and kept
 * whole for block_header_text(); room given back once the tag goes; with
 * the views' mark, the mark's too.  A tag's words are cut before its time
 * and the page.  The same tag again draws nothing.
 */

static int32_t cut_width(FAR lv_obj_t *header)
{
  FAR const char *cut = block_header_text(header, BLOCK_HEADER_TITLE_CUT);

  return lv_text_get_width(cut, strlen(cut), &g_ui_text_bold, 0);
}

static void test_blocks_header_tag(void **state)
{
  static const char title[] =
    "Prze\xc5\x82\xc4\x99" "cz Przyk\xc5\x82" "adowa";

  static const char dots[] = "\xe2\x80\xa6";
  FAR const char *text;
  lv_obj_t *header;
  char whole[48];
  int32_t w;
  size_t i;

  header = block_header(start(), UI_ICON_WEATHER, title);
  assert_string_equal(block_header_text(header, BLOCK_HEADER_TITLE_CUT),
                      title);

  block_header_tag_at(header, "as of", "13:40");
  assert_string_equal(block_header_text(header, BLOCK_HEADER_PAGE),
                      "as of 13:40");
  block_header_page(header, 0, 2);
  assert_string_equal(block_header_text(header, BLOCK_HEADER_PAGE),
                      "as of 13:40 \xc2\xb7 1/2");
  text = block_header_text(header, BLOCK_HEADER_TITLE_CUT);
  assert_string_equal(text + strlen(text) - 3, dots);
  assert_string_equal(block_header_text(header, BLOCK_HEADER_TITLE), title);

  /* 240 less the edges, the icon, the tag and the gaps: in that room */

  text = block_header_text(header, BLOCK_HEADER_PAGE);
  w = lv_text_get_width(text, strlen(text), &g_ui_small, 0);
  assert_true(cut_width(header) <= 240 - 2 * 21 - 22 - 6 - w);
  assert_true(cut_width(header) > 240 - 2 * 21 - 22 - 6 - w - 16);
  i = cut_width(header);
  block_header_views(header, true);
  assert_true(cut_width(header) <= (int32_t)i - 8);
  block_header_views(header, false);
  assert_int_equal(cut_width(header), i);

  lv_refr_now(NULL);
  g_invalidated = 0;
  block_header_tag_at(header, "as of", "13:40");
  block_header_title(header, title);
  assert_int_equal(g_invalidated, 0);

  block_header_page_text(header, "2026");
  block_header_tag(header, "WWWWWWWWWWWWWWWW");
  text = block_header_text(header, BLOCK_HEADER_PAGE);
  assert_non_null(strstr(text, "W\xe2\x80\xa6 \xc2\xb7 2026"));
  assert_true(cut_width(header) > 0);

  block_header_tag(header, "");
  assert_string_equal(block_header_text(header, BLOCK_HEADER_PAGE), "2026");
  block_header_page_text(header, "");
  assert_string_equal(block_header_text(header, BLOCK_HEADER_TITLE_CUT),
                      title);

  /* Cut at every width: a character whole, or nothing */

  for (w = 0; w < 200; w++)
    {
      block_cut("\xc5\x81\xc3\xb3" "d\xc5\xba i \xc5\x81", &g_ui_text, 0, w,
                whole, sizeof(whole));
      assert_true(lv_text_get_width(whole, strlen(whole), &g_ui_text, 0) <=
                  w);
      assert_true(describe_text_draws(&g_ui_text, whole));
      assert_null(strstr(whole, " \xe2\x80\xa6"));
    }

  assert_string_equal(whole, "\xc5\x81\xc3\xb3" "d\xc5\xba i \xc5\x81");
  block_cut("ab\xc5\x81", &g_ui_text, 0, 200, whole, 4);
  assert_string_equal(whole, "");         /* No room for the dots */
  block_cut("abcdef", &g_ui_text, 0, 200, whole, 6);
  assert_string_equal(whole, "ab\xe2\x80\xa6");
  block_cut("ab\xc5\x81" "def", &g_ui_text, 0, 200, whole, 7);
  assert_string_equal(whole, "ab\xe2\x80\xa6");      /* None of its half */
  lv_deinit();
}

/* A headline (block_headline()) set again in place: the same one draws
 * nothing; another line, the bold one or the value, its own rows alone.
 * Without an icon the texts are 8 px in, with one 62; the same value then
 * has another room, and so another font.
 */

static void test_blocks_headline(void **state)
{
  static const char * const one[BLOCK_HEADLINE_LINES] =
  {
    "Feels colder", "", ""
  };

  static const char * const three[BLOCK_HEADLINE_LINES] =
  {
    "Feels colder", "Example data", "Snow above 1200 m"
  };

  static const char longer[] = "Nothing until tomorrow, 7";
  lv_obj_t *head = block_headline(start());
  lv_obj_t *label;
  int32_t line = lv_font_get_line_height(&g_ui_text);
  int32_t over = line / 4;        /* What LVGL draws round a label */
  int i;

  block_headline_set(head, UI_ICON_WEATHER, "4\xc2\xb0", "Rain", one);
  drawn_none();
  block_headline_set(head, UI_ICON_WEATHER, "4\xc2\xb0", "Rain", one);
  block_headline_value(head, "4\xc2\xb0");
  assert_int_equal(g_invalidated, 0);

  block_headline_set(head, UI_ICON_WEATHER, "4\xc2\xb0", "Rain", three);
  assert_true(g_invalidated > 0);
  assert_int_equal(g_top, 34 + 2 * line - over);
  assert_true(g_bottom >= 34 + 4 * line - 1);

  drawn_none();
  block_headline_set(head, UI_ICON_WEATHER, "4\xc2\xb0", "Snow", three);
  assert_int_equal(g_top, 34 - over);
  assert_true(g_bottom <= 34 + line + over);

  drawn_none();
  block_headline_value(head, "5\xc2\xb0");
  assert_true(g_invalidated > 0 && g_bottom < 34 + line);
  assert_int_equal(lv_obj_get_height(head), BLOCK_HEADLINE_H);

  /* The icon gone, then back: every text moves, the value's font fits */

  block_headline_set(head, NULL, longer, "Snow", three);
  drawn_none();
  assert_string_equal(lv_label_get_text(lv_obj_get_child(head, 1)), "");
  for (i = 0; i < 6; i++)
    {
      assert_true(i == 1 || lv_obj_get_x(lv_obj_get_child(head, i)) == 8);
    }

  label = lv_obj_get_child(head, 0);
  assert_string_equal(lv_label_get_text(label), longer);
  assert_ptr_equal(lv_obj_get_style_text_font(label, 0), &g_ui_large_bold);

  block_headline_set(head, UI_ICON_WEATHER, longer, "Snow", three);
  drawn_none();
  for (i = 0; i < 6; i++)
    {
      assert_true(i == 1 || lv_obj_get_x(lv_obj_get_child(head, i)) == 62);
    }

  assert_string_equal(lv_label_get_text(label), longer);
  assert_ptr_equal(lv_obj_get_style_text_font(label, 0), &g_ui_text_bold);
  assert_int_equal(lv_obj_get_height(label),
                   lv_font_get_line_height(&g_ui_text_bold));
  lv_deinit();
}

/* Text wrapped and cut to so many lines: whole where it fits; else as much
 * as leaves the ellipsis room, a character more taking a line more, never
 * inside a character, no space before the ellipsis; within its buffer; none
 * where not even a line fits but the ellipsis
 */

static void test_blocks_cut_lines(void **state)
{
  static const char words[] = "Pr\xc3\xb3" "ba ch\xc3\xb3ru jest "
                              "odwo\xc5\x82" "ana, \xc5\x9bwietlica "
                              "zamkni\xc4\x99ta";
  static const char dots[] = "\xe2\x80\xa6";
  int32_t line;
  char more[96];
  char text[96];
  size_t len;
  int lines;
  int w;

  start();
  line = lv_font_get_line_height(&g_ui_text);
  strcpy(text, words);
  assert_int_equal(block_cut_lines(text, sizeof(text), &g_ui_text, 200,
                                   LV_COORD_MAX), 2 * line);
  assert_string_equal(text, words);
  text[0] = '\0';
  assert_int_equal(block_cut_lines(text, sizeof(text), &g_ui_text, 200,
                                   line), 0);

  for (w = 60; w < 140; w += 7)
    {
      for (lines = 1; lines <= 2; lines++)
        {
          strcpy(text, words);
          assert_int_equal(block_cut_lines(text, sizeof(text), &g_ui_text, w,
                                           lines * line + 3), lines * line);
          len = strlen(text) - strlen(dots);
          assert_string_equal(text + len, dots);
          assert_memory_equal(text, words, len);
          assert_true(((uint8_t)words[len] & 0xc0) != 0x80);
          assert_int_not_equal(text[len - 1], ' ');

          /* The next character that is no space does not fit */

          for (len++; words[len - 1] == ' ' ||
                      ((uint8_t)words[len] & 0xc0) == 0x80; len++);
          memcpy(more, words, len);
          strcpy(more + len, dots);
          assert_true(block_cut_lines(more, sizeof(more), &g_ui_text, w,
                                      LV_COORD_MAX) > lines * line);
        }
    }

  /* Only the last letter does not fit, in a buffer with no byte to spare:
   * the ellipsis takes the place of as many as it needs
   */

  memset(text, '#', sizeof(text));
  strcpy(text, "iiiiiiW");
  w = lv_text_get_width(text, 7, &g_ui_text, 0) - 1;
  assert_int_equal(block_cut_lines(text, 8, &g_ui_text, w, line), line);
  assert_string_equal(text, "iiii\xe2\x80\xa6");
  assert_int_equal(text[8], '#');
  lv_deinit();
}

static void test_blocks_same_text(void **state)
{
  lv_obj_t *label;

  label = lv_label_create(start());
  block_set_text(label, "pnut");
  lv_refr_now(NULL);

  g_invalidated = 0;
  block_set_text(label, "pnut");
  assert_int_equal(g_invalidated, 0);
  block_set_text(label, "nut");
  assert_true(g_invalidated > 0);
  lv_deinit();
}

/* A tile's name fits its tile, focused or not, in the text if it fits
 * (#88: "Przypomnienia" in Polish, 72 px in Pnut Pixel, too wide in its
 * bold), else in Small; a short one keeps the text and its bold; one too
 * long even in Small is cut on one line (LVGL's ellipsis)
 */

static FAR const lv_font_t *name_font(FAR lv_obj_t *tile)
{
  return lv_obj_get_style_text_font(lv_obj_get_child(tile, 1), 0);
}

static int32_t width_in(FAR const char *text, FAR lv_obj_t *tile)
{
  return lv_text_get_width(text, strlen(text), name_font(tile), 0);
}

static void test_blocks_tile_fits(void **state)
{
  static const char pl_reminders[] = "Przypomnienia";
  static const char pl_sync[] = "Synchronizacja";
  static const char longer[] = "Przypomnienia i listy";

  lv_obj_t *scr = start();
  lv_obj_t *tile;

  tile = block_tile(scr, 1, UI_ICON_PHONE, "Phone");
  assert_ptr_equal(name_font(tile), &g_ui_text);
  block_focus(tile, true);
  assert_ptr_equal(name_font(tile), &g_ui_text_bold);

  tile = block_tile(scr, 2, UI_ICON_PHONE, pl_reminders);
  assert_ptr_equal(name_font(tile), &g_ui_text);
  assert_true(width_in(pl_reminders, tile) <= BLOCK_TILE_TEXT_W);
  block_focus(tile, true);
  assert_ptr_equal(name_font(tile), &g_ui_text);
  assert_true(lv_text_get_width(pl_reminders, strlen(pl_reminders),
                                &g_ui_text_bold, 0) > BLOCK_TILE_TEXT_W);

  tile = block_tile(scr, 3, UI_ICON_PHONE, pl_sync);
  lv_obj_set_size(tile, BLOCK_TILE_W, 50);
  assert_ptr_equal(name_font(tile), &g_ui_small);
  assert_true(lv_text_get_width(pl_sync, strlen(pl_sync), &g_ui_text, 0) >
              BLOCK_TILE_TEXT_W);
  assert_true(width_in(pl_sync, tile) <= BLOCK_TILE_TEXT_W);
  block_focus(tile, true);
  block_focus(tile, false);
  block_focus(tile, true);
  assert_ptr_equal(name_font(tile), &g_ui_small);
  lv_obj_update_layout(scr);
  assert_int_equal(lv_obj_get_height(lv_obj_get_child(tile, 1)),
                   lv_font_get_line_height(&g_ui_small));

  /* Too long even in Small: cut, on one line */

  tile = block_tile(scr, 4, UI_ICON_PHONE, longer);
  assert_ptr_equal(name_font(tile), &g_ui_small);
  assert_true(width_in(longer, tile) > BLOCK_TILE_TEXT_W);
  lv_obj_update_layout(scr);
  assert_int_equal(lv_obj_get_height(lv_obj_get_child(tile, 1)),
                   lv_font_get_line_height(&g_ui_small));
}

/* A taller row's rule at its foot (Cat-Choice's 52 px rows), not across
 * its detail
 */

static void test_blocks_row_height(void **state)
{
  lv_obj_t *scr = start();
  lv_obj_t *row;

  row = block_row(scr, 1, NULL, "Quality", "4 greys");
  block_row_height(row, 52);
  assert_int_equal(lv_obj_get_style_height(row, 0), 52);
  assert_int_equal(lv_obj_get_style_y(lv_obj_get_child(row, -1), 0), 51);
}

static void test_blocks_softkeys_tapped(void **state)
{
  lv_obj_t *scr = start();
  lv_obj_t *keys;
  lv_obj_t *tile;

  keys = block_softkeys(scr, "Calendar", UI_ICON_MENU, "Contacts");
  tile = block_tile(scr, 7, UI_ICON_PHONE, "Phone");

  lv_obj_send_event(block_softkey(keys, 0), LV_EVENT_CLICKED, NULL);
  lv_obj_send_event(block_softkey(keys, 1), LV_EVENT_CLICKED, NULL);
  lv_obj_send_event(block_softkey(keys, 2), LV_EVENT_CLICKED, NULL);
  assert_int_equal(g_nkeys, 3);
  assert_int_equal(g_keys[0], UI_KEY(UI_ACT_SOFT_LEFT));
  assert_int_equal(g_keys[1], UI_KEY(UI_ACT_SOFT_MIDDLE));
  assert_int_equal(g_keys[2], UI_KEY(UI_ACT_SOFT_RIGHT));

  /* A tile: its id, as an event of the screen's */

  lv_obj_send_event(tile, LV_EVENT_CLICKED, NULL);
  assert_int_equal(g_nids, 1);
  assert_int_equal(g_ids[0], 7);
  assert_int_equal(block_id(tile), 7);

  /* A blank softkey takes no tap */

  keys = block_softkeys(scr, "", "Open", "Back");
  lv_obj_send_event(block_softkey(keys, 0), LV_EVENT_CLICKED, NULL);
  assert_int_equal(g_nkeys, 3);
  lv_deinit();
}

static void test_blocks_header_same(void **state)
{
  struct ui_status_s st;
  lv_obj_t *header;
  struct tm tm;

  header = block_header(start(), UI_ICON_MENU, "Menu");
  memset(&st, 0, sizeof(st));
  pnut_tz_parse("UTC0", &st.tz);
  status_local(&st, BLOCKS_NOW, &tm);
  st.has_time   = true;
  st.has_tel    = true;
  st.tel.modem  = PNUT_TELEPHONY_INFO_MODEM_ON;
  st.tel.bars   = 2;
  st.has_wifi   = true;
  st.wifi.state = PNUT_WIFI_INFO_STATE_JOINED;
  block_header_status(header, &st, &tm);
  lv_refr_now(NULL);

  /* What the header shows is the same (another dBm, the same bars):
   * nothing to draw
   */

  st.tel.dbm = -71;
  g_invalidated = 0;
  block_header_status(header, &st, &tm);
  assert_int_equal(g_invalidated, 0);

  st.tel.bars = 3;
  block_header_status(header, &st, &tm);
  assert_true(g_invalidated > 0);
  lv_deinit();
}

static void test_blocks_field(void **state)
{
  struct block_field_s f;
  lv_obj_t *scr = start();
  int i;

  memset(&f, 0, sizeof(f));
  f.max = 63;
  block_field(scr, 3, "Password", &f);

  /* 63 characters, not 64 */

  for (i = 0; i < 64; i++)
    {
      assert_true(block_field_key(&f, UI_ACT_CHAR, 'a' + i % 26));
    }

  assert_int_equal(f.len, 63);
  assert_int_equal(strlen(f.text), 63);

  /* Delete takes the last; in an empty field it does nothing, and is
   * taken (never Back)
   */

  assert_true(block_field_key(&f, UI_ACT_DELETE, 0));
  assert_int_equal(f.len, 62);
  while (f.len > 0)
    {
      block_field_key(&f, UI_ACT_DELETE, 0);
    }

  assert_true(block_field_key(&f, UI_ACT_DELETE, 0));
  assert_int_equal(f.len, 0);

  /* A text the app gave in UTF-8 (a Form's, #139): Delete takes a whole
   * character, never half of one
   */

  strcpy(f.text, "Zo\xc5\xbc");          /* "Zoż" */
  f.len = strlen(f.text);
  assert_true(block_field_key(&f, UI_ACT_DELETE, 0));
  assert_string_equal(f.text, "Zo");
  assert_int_equal(f.len, 2);
  f.text[0] = '\0';
  f.len = 0;

  /* Steering is not the field's */

  assert_false(block_field_key(&f, UI_ACT_UP, 0));

  /* Masked: a dot for each */

  f.masked = true;
  block_field_key(&f, UI_ACT_CHAR, 's');
  block_field_key(&f, UI_ACT_CHAR, 'e');
  block_field_key(&f, UI_ACT_CHAR, 'c');
  assert_string_equal(block_field_shown(&f),
                      "\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2");

  /* Wiped: nothing left of it */

  block_field_wipe(&f);
  assert_int_equal(f.len, 0);
  for (i = 0; i < (int)sizeof(f.text); i++)
    {
      assert_int_equal(f.text[i], 0);
    }

  /* Digits only: a letter is refused */

  f.digits = true;
  f.masked = false;
  assert_true(block_field_key(&f, UI_ACT_CHAR, '7'));
  assert_true(block_field_key(&f, UI_ACT_CHAR, 'x'));
  assert_string_equal(f.text, "7");
  lv_deinit();
}

/* A focused field typed past its box shows the end of its text, the
 * cursor last, as a text field scrolls: the characters that fit, each
 * whole, a password's dots (three bytes each) and an app's UTF-8 text cut
 * on a character's start.  Not focused, it shows its start.
 */

static bool field_fits(lv_obj_t *label)
{
  const char *text = lv_label_get_text(label);

  lv_obj_update_layout(label);
  return lv_text_get_width(text, strlen(text),
                           lv_obj_get_style_text_font(label, 0), 0) <=
         lv_obj_get_content_width(label);
}

static bool field_tail(struct block_field_s *f)
{
  const char *shown = lv_label_get_text(f->label);
  size_t n = strlen(shown);
  size_t m = strlen(f->shown);

  return n > 0 && n < m && strcmp(f->shown + m - n, shown) == 0 &&
         ((uint8_t)shown[0] & 0xc0) != 0x80 && field_fits(f->label);
}

static void test_blocks_field_end(void **state)
{
  struct block_field_s f;
  lv_obj_t *scr = start();
  int i;

  memset(&f, 0, sizeof(f));
  f.max     = 63;
  f.masked  = true;
  f.focused = true;
  block_field(scr, 3, "Password", &f);
  for (i = 0; i < 40; i++)
    {
      block_field_key(&f, UI_ACT_CHAR, 'a' + i % 26);
    }

  assert_true(field_tail(&f));
  assert_int_equal((strlen(lv_label_get_text(f.label)) - 1) % 3, 0);

  /* An app's text, of two-byte letters */

  f.masked = false;
  strcpy(f.text, "Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 "
                 "g\xc4\x99\xc5\x9bl\xc4\x85 ja\xc5\xba\xc5\x84, "
                 "za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 "
                 "g\xc4\x99\xc5\x9bl\xc4\x85");
  f.len = strlen(f.text);
  block_field_show(&f);
  assert_true(field_tail(&f));

  /* Not focused: from its start */

  f.focused = false;
  block_field_show(&f);
  assert_string_equal(lv_label_get_text(f.label), f.shown);
  lv_deinit();
}

/* A composer's field (Cat-Conversation): UTF-8 text in the caller's
 * buffer, up to max bytes, never a character cut; Delete takes the last
 * character, whole; the placeholder when empty and not focused; the caret
 * when focused; the end of the text shown when it is too long
 */

static void test_blocks_text(void **state)
{
  struct block_text_s t;
  char buf[16];
  lv_obj_t *scr = start();
  lv_obj_t *box;
  int i;

  box = block_text(scr, &t, buf, sizeof(buf), 10, "Message");
  assert_non_null(box);
  assert_string_equal(lv_label_get_text(t.label), "Message");

  block_text_focus(&t, true);
  assert_string_equal(lv_label_get_text(t.label), "_");

  assert_true(block_text_key(&t, UI_ACT_CHAR, 'z'));
  assert_true(block_text_key(&t, UI_ACT_CHAR, 0x0105));      /* a ogonek */
  assert_true(block_text_key(&t, UI_ACT_CHAR, 0x0107));      /* c acute */
  assert_string_equal(buf, "z\xc4\x85\xc4\x87");
  assert_int_equal(t.len, 5);
  assert_string_equal(lv_label_get_text(t.label), "z\xc4\x85\xc4\x87_");

  /* Delete: one character, both its bytes */

  assert_true(block_text_key(&t, UI_ACT_DELETE, 0));
  assert_string_equal(buf, "z\xc4\x85");

  /* Full at 10 bytes: a two-byte character that would pass it is
   * refused, a one-byte one still fits
   */

  for (i = 0; i < 6; i++)
    {
      block_text_key(&t, UI_ACT_CHAR, 'a');
    }

  assert_int_equal(t.len, 9);
  assert_true(block_text_key(&t, UI_ACT_CHAR, 0x0105));
  assert_int_equal(t.len, 9);
  assert_true(block_text_key(&t, UI_ACT_CHAR, 'b'));
  assert_int_equal(t.len, 10);
  assert_true(block_text_key(&t, UI_ACT_CHAR, 'c'));
  assert_int_equal(t.len, 10);

  /* Control characters are not text; steering is not the field's */

  block_text_set(&t, "");
  assert_true(block_text_key(&t, UI_ACT_CHAR, 0x07));
  assert_int_equal(t.len, 0);
  assert_false(block_text_key(&t, UI_ACT_UP, 0));
  assert_true(block_text_key(&t, UI_ACT_DELETE, 0));

  /* Set by the app: cut at max bytes on a character's start */

  block_text_set(&t, "abcdefghi\xc4\x85");
  assert_string_equal(buf, "abcdefghi");
  block_text_focus(&t, false);
  assert_string_equal(lv_label_get_text(t.label), "abcdefghi");
  lv_deinit();
}

static void test_blocks_rows(void **state)
{
  lv_obj_t *scr = start();
  lv_obj_t *row;
  lv_obj_t *title;

  row = block_row(scr, 1, NULL,
                  "A network name of thirty-two bytes, and more", "Secured");
  lv_obj_set_width(row, 240);
  lv_obj_update_layout(row);
  title = block_row_title(row);
  assert_int_equal(lv_obj_get_height(title),
                   lv_font_get_line_height(&g_ui_text));
  assert_true(lv_obj_get_width(title) < 240);

  row = block_switch_row(scr, 2, "Wi-Fi", true);
  assert_string_equal(block_row_value(row), "On");
  block_switch_set(row, false);
  assert_string_equal(block_row_value(row), "Off");

  /* A tap on a row: its id */

  lv_obj_send_event(row, LV_EVENT_CLICKED, NULL);
  assert_int_equal(g_nids, 1);
  assert_int_equal(g_ids[0], 2);
  lv_deinit();
}

/* An app's row (Cat-Rows): initials or an icon as its lead, the title
 * bold while unread whatever the focus, the value at the right in the
 * meta's Small, the trailer
 */

static void test_blocks_app_row(void **state)
{
  lv_obj_t *scr = start();
  lv_obj_t *row;
  lv_obj_t *lead;
  lv_obj_t *value;
  lv_obj_t *trailer;

  row = block_app_row(scr, 3);
  block_app_row_set(row, "OL", true, "Ola", "Are we still on for Thursday?",
                    "13:52", true, BLOCK_TRAILER_NONE);
  lead    = lv_obj_get_child(row, 0);
  value   = lv_obj_get_child(row, 2);
  trailer = lv_obj_get_child(row, 3);

  assert_string_equal(lv_label_get_text(lead), "OL");
  assert_ptr_equal(lv_obj_get_style_text_font(lead, 0), &g_ui_small);
  assert_ptr_equal(lv_obj_get_style_text_font(block_row_title(row), 0),
                   &g_ui_text_bold);
  assert_string_equal(lv_label_get_text(value), "13:52");
  assert_ptr_equal(lv_obj_get_style_text_font(value, 0), &g_ui_small);
  assert_true(lv_obj_has_flag(trailer, LV_OBJ_FLAG_HIDDEN));

  /* Unread stays bold as the focus comes and goes; read is bold only
   * while focused
   */

  block_focus(row, true);
  block_focus(row, false);
  assert_ptr_equal(lv_obj_get_style_text_font(block_row_title(row), 0),
                   &g_ui_text_bold);

  block_app_row_set(row, UI_ICON_NOTES, false, "Shopping", NULL, "", false,
                    BLOCK_TRAILER_CHEVRON);
  assert_ptr_equal(lv_obj_get_style_text_font(lead, 0), &g_ui_icons_18);
  assert_ptr_equal(lv_obj_get_style_text_font(block_row_title(row), 0),
                   &g_ui_text);
  block_focus(row, true);
  assert_ptr_equal(lv_obj_get_style_text_font(block_row_title(row), 0),
                   &g_ui_text_bold);
  block_focus(row, false);
  assert_ptr_equal(lv_obj_get_style_text_font(block_row_title(row), 0),
                   &g_ui_text);
  assert_false(lv_obj_has_flag(trailer, LV_OBJ_FLAG_HIDDEN));
  assert_string_equal(lv_label_get_text(trailer), UI_ICON_CHEVRON_RIGHT);
  assert_true(lv_obj_has_flag(lv_obj_get_child(lv_obj_get_child(row, 1), 1),
                              LV_OBJ_FLAG_HIDDEN));

  /* No lead: none shown; a switch's trailer */

  block_app_row_set(row, NULL, false, "Relay", NULL, NULL, false,
                    BLOCK_TRAILER_ON);
  assert_true(lv_obj_has_flag(lead, LV_OBJ_FLAG_HIDDEN));
  assert_string_equal(lv_label_get_text(trailer), "On");
  block_app_row_set(row, NULL, false, "Relay", NULL, NULL, false,
                    BLOCK_TRAILER_OFF);
  assert_string_equal(lv_label_get_text(trailer), "Off");

  /* A tap: its id */

  lv_obj_send_event(row, LV_EVENT_CLICKED, NULL);
  assert_int_equal(g_nids, 1);
  assert_int_equal(g_ids[0], 3);
  lv_deinit();
}

static void test_blocks_list(void **state)
{
  struct list_s l;
  lv_obj_t *scr = start();
  lv_obj_t *rows[4];

  /* Headings and hidden rows are passed over */

  list_init(&l, scr);
  rows[0] = block_switch_row(l.box, 1, "Wi-Fi", true);
  block_heading(l.box, "Nearby");
  rows[1] = block_row(l.box, 2, NULL, "Home", "Secured");
  rows[2] = block_row(l.box, 3, NULL, "Gone", NULL);
  lv_obj_add_flag(rows[2], LV_OBJ_FLAG_HIDDEN);
  rows[3] = block_row(l.box, 4, NULL, "Cafe", "Open");

  assert_true(list_move(&l, 1));
  assert_ptr_equal(l.focus, rows[0]);
  assert_true(list_move(&l, 1));
  assert_ptr_equal(l.focus, rows[1]);
  assert_true(list_move(&l, 1));
  assert_ptr_equal(l.focus, rows[3]);
  assert_false(list_move(&l, 1));
  assert_ptr_equal(l.focus, rows[3]);
  assert_true(list_move(&l, -1));
  assert_ptr_equal(l.focus, rows[1]);

  assert_ptr_equal(list_find(&l, 4), rows[3]);
  assert_null(list_find(&l, 9));

  /* The focused row hidden: the focus goes to the next shown */

  lv_obj_add_flag(rows[1], LV_OBJ_FLAG_HIDDEN);
  list_check(&l);
  assert_ptr_equal(l.focus, rows[3]);
  lv_deinit();
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_blocks_header),
    cmocka_unit_test(test_blocks_header_tag),
    cmocka_unit_test(test_blocks_headline),
    cmocka_unit_test(test_blocks_cut_lines),
    cmocka_unit_test(test_blocks_same_text),
    cmocka_unit_test(test_blocks_header_same),
    cmocka_unit_test(test_blocks_field),
    cmocka_unit_test(test_blocks_field_end),
    cmocka_unit_test(test_blocks_text),
    cmocka_unit_test(test_blocks_rows),
    cmocka_unit_test(test_blocks_app_row),
    cmocka_unit_test(test_blocks_list),
    cmocka_unit_test(test_blocks_softkeys_tapped),
    cmocka_unit_test(test_blocks_tile_fits),
    cmocka_unit_test(test_blocks_row_height),
  };

  return cmocka_run_group_tests_name("ui_blocks", tests, NULL, NULL);
}
