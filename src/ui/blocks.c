/****************************************************************************
 * pnut-os/src/ui/blocks.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The system UI's building blocks (RFC 0019), placed as the owner's canvas
 * places them on its 240 x 320 pages (Proto-Home, Proto-Menu): a 44 px
 * header, a 32 px row of softkeys, a 30 px row of pages, tiles.  At 1 bit:
 * the light grey's rules dotted, its fills white with a black outline.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>

#include "blocks.h"
#include "describe.h"
#include "full.h"
#include "icons.h"
#include "notif.h"
#include "keymap.h"
#include "text.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define BLOCK_W          240
#define BLOCK_H          320

/* The header: 3 px down, 5 px in, a meter 10 px wide each side, 6 px from
 * the middle; the status row 13 px, the title row 26 px
 */

#define BLOCK_TOP        3
#define BLOCK_SIDE       5
#define BLOCK_METER_W    10
#define BLOCK_GAP        6
#define BLOCK_MID_X      (BLOCK_SIDE + BLOCK_METER_W + BLOCK_GAP)
#define BLOCK_MID_W      (BLOCK_W - 2 * BLOCK_MID_X)
#define BLOCK_ROW1_H     13
#define BLOCK_ROW2_H     26

/* A meter's five steps, top to bottom: 3 px high, 2 px apart */

#define BLOCK_STEPS      5
#define BLOCK_STEP_H     3

/* The softkeys: the middle one 72 px wide, its box 24 px high */

#define BLOCK_KEY_MID_W  72
#define BLOCK_KEY_PAD    9
#define BLOCK_BOX_H      24

/* The pages' row: the arrows 56 px wide */

#define BLOCK_ARROW_W    56
#define BLOCK_DOT        6

/* A row: 8 px in, its parts 8 px apart; a row is told from a tile by its
 * flag, so that focus makes its title bold, not its name
 */

#define BLOCK_PAD        8
#define BLOCK_ROW_FLAG   LV_OBJ_FLAG_USER_1
#define BLOCK_FIELD_FLAG LV_OBJ_FLAG_USER_2
#define BLOCK_ITEM_FLAG  LV_OBJ_FLAG_USER_3
#define BLOCK_TEXTROW_FLAG LV_OBJ_FLAG_USER_4   /* A Form's text row */
#define BLOCK_MARKED_FLAG LV_OBJ_FLAG_WIDGET_1  /* Shows its own focus */
#define BLOCK_BOX_PAD    6

/* A row with a sample under its detail: 54 px high, or as its lines need
 * (Proto-Settings-Font)
 */

#define BLOCK_SAMPLE_H   54

/* A level's steps (Cat-Busy's bar): 10 px high, 2 px apart, outlined, the
 * filled ones solid; its number in Settings' values' font, as wide as two
 * digits, so that the bar keeps its width
 */

#define BLOCK_LEVEL_STEP_H  10
#define BLOCK_LEVEL_GAP     2

/* A headline (block_headline()): the icon 8 px in and down, the texts
 * beside it, 62 px in, or 8 without it; the value's line 32 px, the bold
 * line under it, then the lines, each as high as the text's; a 1 px rule
 * at its foot
 */

#define BLOCK_HEADLINE_X     62
#define BLOCK_HEADLINE_BOLD  34
#define BLOCK_HEADLINE_FOOT  4        /* Under the value's baseline: a
                                       * comma's tail */

/* ... its parts, its children by their index; then its rule */

#define BLOCK_HEAD_VALUE     0
#define BLOCK_HEAD_ICON      1
#define BLOCK_HEAD_BOLD      2
#define BLOCK_HEAD_LINES     3        /* BLOCK_HEADLINE_LINES of them */

/* The header's title and tag: what the title keeps at least, beside a tag
 * and a page as wide as they may be; its text whole, every byte perhaps
 * \xNN (app.c)
 */

#define BLOCK_TITLE_MIN  48
#define BLOCK_TITLE_MAX  (64 * 4 + 1)
#define BLOCK_TAG_MAX    (16 * 4 + 1)

/* A label in capitals: an app's 32 bytes, each perhaps \xNN */

#define BLOCK_CAPS_MAX   (32 * 4 + 1)

/* The field's dot: U+2022 */

#define BLOCK_DOT_UTF8   "\xe2\x80\xa2"

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct block_header_s
{
  FAR lv_obj_t *steps[2][BLOCK_STEPS];  /* The signal's, the battery's */
  uint8_t lit[2];
  FAR lv_obj_t *wifi;
  FAR lv_obj_t *time;
  FAR lv_obj_t *level;
  FAR lv_obj_t *icon;
  FAR lv_obj_t *title;
  FAR lv_obj_t *page;
  FAR lv_obj_t *views;            /* The title's mark ▾ */
  FAR lv_obj_t *hit;              /* The title and its mark, tapped */

  /* The notifications: the indicator, and the banner over the title row
   * (its icon, sender, a lock for a private one, its text)
   */

  FAR lv_obj_t *notes;
  FAR lv_obj_t *banner;
  FAR lv_obj_t *b_icon;
  FAR lv_obj_t *b_sender;
  FAR lv_obj_t *b_lock;
  FAR lv_obj_t *b_text;
  char banner_text[300];          /* As block_header_text() gives it */

  /* The title whole, its label cut to its room; the page's text, the
   * tag's words and its time, which the page's label shows together
   */

  char title_text[BLOCK_TITLE_MAX];
  char page_text[16];
  char tag_text[BLOCK_TAG_MAX];
  char tag_time[24];
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const uint8_t g_block_widths[BLOCK_STEPS] =
{
  10, 8, 7, 5, 4
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR lv_obj_t *block_box(FAR lv_obj_t *parent, int32_t x, int32_t y,
                               int32_t w, int32_t h)
{
  FAR lv_obj_t *obj = lv_obj_create(parent);

  theme_box(obj);
  lv_obj_set_pos(obj, x, y);
  lv_obj_set_size(obj, w, h);
  return obj;
}

static FAR lv_obj_t *block_label(FAR lv_obj_t *parent,
                                 FAR const lv_font_t *font,
                                 FAR const char *text)
{
  FAR lv_obj_t *label = lv_label_create(parent);

  theme_label(label, font);
  lv_label_set_text(label, text);
  return label;
}

static FAR struct block_header_s *block_header_of(FAR lv_obj_t *header)
{
  return lv_obj_get_user_data(header);
}

static void block_header_deleted(FAR lv_event_t *e)
{
  lv_free(lv_event_get_user_data(e));
}

/* A meter: five steps top to bottom, the widest on top, against the left
 * edge (the signal's) or the right (the battery's)
 */

static void block_meter(FAR lv_obj_t *header,
                        FAR struct block_header_s *h, int which)
{
  FAR lv_obj_t *step;
  int32_t x;
  int i;

  for (i = 0; i < BLOCK_STEPS; i++)
    {
      x = which == 0 ? BLOCK_SIDE :
          BLOCK_W - BLOCK_SIDE - g_block_widths[i];
      step = block_box(header, x, BLOCK_TOP + 2 + i * (BLOCK_STEP_H + 2),
                       g_block_widths[i], BLOCK_STEP_H);
      lv_obj_set_style_border_color(step, lv_color_black(), 0);
      lv_obj_set_style_bg_color(step, lv_color_black(), 0);
      h->steps[which][i] = step;
    }
}

/* Light a meter's bottom n steps; the others outlined */

static void block_light(FAR struct block_header_s *h, int which, uint8_t n)
{
  FAR lv_obj_t *step;
  bool lit;
  int i;

  if (h->lit[which] == n)
    {
      return;
    }

  h->lit[which] = n;
  for (i = 0; i < BLOCK_STEPS; i++)
    {
      step = h->steps[which][i];
      lit  = i >= BLOCK_STEPS - n;
      lv_obj_set_style_bg_opa(step, lit ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
      lv_obj_set_style_border_width(step, lit ? 0 : 1, 0);
    }
}

/* A text's width in a font */

static int32_t block_width(FAR const char *text, FAR const lv_font_t *font)
{
  return lv_text_get_width(text, strlen(text), font, 0);
}

/* Place the title row: the icon, then the title, cut to the room the page
 * and the views' mark leave it, the mark 4 px after it, and the area
 * tapped for them over both, the row's height
 */

static void block_header_place(FAR struct block_header_s *h)
{
  char title[BLOCK_TITLE_MAX];
  int32_t y = BLOCK_TOP + BLOCK_ROW1_H;
  int32_t room;
  int32_t x;
  bool views = !lv_obj_has_flag(h->views, LV_OBJ_FLAG_HIDDEN);

  lv_obj_align(h->icon, LV_ALIGN_TOP_LEFT, BLOCK_MID_X,
               y + (BLOCK_ROW2_H - 16) / 2);
  lv_obj_update_layout(h->icon);
  x = BLOCK_MID_X + (lv_label_get_text(h->icon)[0] != '\0' ?
                     16 + BLOCK_GAP : 0);
  room = block_width(lv_label_get_text(h->page), &g_ui_small);
  room = BLOCK_W - BLOCK_MID_X - x - (room > 0 ? room + BLOCK_GAP : 0) -
         (views ? 4 + 12 : 0);
  block_set_text(h->title, block_cut(h->title_text, &g_ui_text_bold, 0,
                                     room, title, sizeof(title)));
  lv_obj_align(h->title, LV_ALIGN_TOP_LEFT, x,
               y + (BLOCK_ROW2_H - lv_font_get_line_height(
                                      &g_ui_text_bold)) / 2);

  if (views)
    {
      lv_obj_update_layout(h->title);
      lv_obj_align(h->views, LV_ALIGN_TOP_LEFT,
                   x + lv_obj_get_width(h->title) + 4,
                   y + (BLOCK_ROW2_H - 12) / 2);
      lv_obj_set_pos(h->hit, x, y);
      lv_obj_set_size(h->hit, lv_obj_get_width(h->title) + 4 + 12,
                      BLOCK_ROW2_H);
    }
}

/* The page's label: the tag, its words and its time, then the page, a dot
 * between; the words cut where the whole would leave the title less than
 * BLOCK_TITLE_MIN
 */

static void block_header_right(FAR struct block_header_s *h)
{
  char right[BLOCK_TAG_MAX + sizeof(h->tag_time) + sizeof(h->page_text) +
             8];
  char words[BLOCK_TAG_MAX];
  char rest[sizeof(h->tag_time) + sizeof(h->page_text) + 8];
  int32_t room = BLOCK_MID_W - 16 - 2 * BLOCK_GAP - BLOCK_TITLE_MIN;

  snprintf(rest, sizeof(rest), "%s%s%s%s",
           h->tag_text[0] != '\0' && h->tag_time[0] != '\0' ? " " : "",
           h->tag_time,
           (h->tag_text[0] != '\0' || h->tag_time[0] != '\0') &&
           h->page_text[0] != '\0' ? UI_DOT : "", h->page_text);
  snprintf(right, sizeof(right), "%s%s",
           block_cut(h->tag_text, &g_ui_small, 0,
                     room - block_width(rest, &g_ui_small), words,
                     sizeof(words)), rest);
  if (block_set_text(h->page, right))
    {
      block_header_place(h);      /* The title's room */
    }
}

/* A tap on the title with views: the screen's; while a banner covers the
 * title row, the banner's, the centre (as a tap on the header)
 */

static void block_views_tapped(FAR lv_event_t *e)
{
  FAR struct block_header_s *h = lv_event_get_user_data(e);
  FAR lv_obj_t *obj = lv_event_get_current_target(e);
  uint32_t key = UI_KEY(UI_ACT_NOTIFS);

  if (!lv_obj_has_flag(h->banner, LV_OBJ_FLAG_HIDDEN))
    {
      lv_obj_send_event(lv_obj_get_screen(obj), LV_EVENT_KEY, &key);
      return;
    }

  lv_obj_send_event(lv_obj_get_screen(obj), g_ui_event_block,
                    (FAR void *)(uintptr_t)BLOCK_ID_VIEWS);
}

/* A tap on a numbered block: its id to its screen */

static void block_tapped(FAR lv_event_t *e)
{
  FAR lv_obj_t *obj = lv_event_get_current_target(e);
  uintptr_t id = (uintptr_t)lv_event_get_user_data(e);

  lv_obj_send_event(lv_obj_get_screen(obj), g_ui_event_block,
                    (FAR void *)id);
}

/* A tap on a softkey: its key to its screen */

static void block_key_tapped(FAR lv_event_t *e)
{
  FAR lv_obj_t *obj = lv_event_get_current_target(e);
  uint32_t key = (uint32_t)(uintptr_t)lv_event_get_user_data(e);

  lv_obj_send_event(lv_obj_get_screen(obj), LV_EVENT_KEY, &key);
}

static void block_rule_draw(FAR lv_event_t *e)
{
  FAR lv_obj_t *obj = lv_event_get_current_target(e);
  lv_area_t area;

  lv_obj_get_coords(obj, &area);
  block_dotted(lv_event_get_layer(e), &area, area.y1, lv_color_black());
}

/* A row's frame: a flex row 40 px high, 8 px in, a dotted rule at its
 * foot
 */

static FAR lv_obj_t *block_row_frame(FAR lv_obj_t *parent, uint16_t id,
                                     int32_t h)
{
  FAR lv_obj_t *row = lv_obj_create(parent);

  theme_box(row);
  lv_obj_set_size(row, BLOCK_W, h);
  lv_obj_set_user_data(row, (FAR void *)(uintptr_t)id);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_hor(row, BLOCK_PAD, 0);
  lv_obj_set_style_pad_column(row, BLOCK_PAD, 0);
  return row;
}

/* The row's dotted rule, its last child: the others keep their places */

static void block_row_rule(FAR lv_obj_t *row)
{
  FAR lv_obj_t *rule;

  rule = block_rule(row, -BLOCK_PAD, lv_obj_get_style_height(row, 0) - 1,
                    BLOCK_W, true);
  lv_obj_add_flag(rule, LV_OBJ_FLAG_IGNORE_LAYOUT);
}

/* A label cut to one line at its width */

static FAR lv_obj_t *block_line(FAR lv_obj_t *parent,
                                FAR const lv_font_t *font,
                                FAR const char *text)
{
  FAR lv_obj_t *label = block_label(parent, font, text);

  lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
  lv_obj_set_size(label, lv_pct(100), lv_font_get_line_height(font));
  return label;
}

/* A row's title: in the text, its line the bold's too, which the focus
 * and an unread mark put it in (every pack's text and bold share a line)
 */

static FAR lv_obj_t *block_title(FAR lv_obj_t *parent,
                                 FAR const char *text)
{
  return block_line(parent, &g_ui_text, text);
}

/* A heading's line in capitals (block_caps), as the canvas's labels:
 * Small, its letters apart
 */

static FAR lv_obj_t *block_caps_line(FAR lv_obj_t *parent)
{
  FAR lv_obj_t *label = block_line(parent, &g_ui_small, "");

  theme_caps(label);
  return label;
}

static void block_row_tapped(FAR lv_obj_t *row, uint16_t id)
{
  lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(row, block_tapped, LV_EVENT_CLICKED,
                      (FAR void *)(uintptr_t)id);
}

/* Text in capitals, as the canvas's small labels */

static void block_caps(FAR lv_obj_t *label, FAR const char *text)
{
  char caps[BLOCK_CAPS_MAX];

  full_caps(caps, sizeof(caps), text);
  block_set_text(label, caps);
}

/* A part of a row shown with its text, or hidden without */

static void block_part(FAR lv_obj_t *label, FAR const char *text)
{
  if (text == NULL || text[0] == '\0')
    {
      lv_obj_add_flag(label, LV_OBJ_FLAG_HIDDEN);
      block_set_text(label, "");
      return;
    }

  block_set_text(label, text);
  lv_obj_remove_flag(label, LV_OBJ_FLAG_HIDDEN);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

FAR lv_obj_t *block_header(FAR lv_obj_t *scr, FAR const char *icon,
                           FAR const char *title)
{
  FAR struct block_header_s *h;
  FAR lv_obj_t *header;
  FAR lv_obj_t *row;

  h = lv_malloc_zeroed(sizeof(*h));
  LV_ASSERT_MALLOC(h);

  header = block_box(scr, 0, 0, BLOCK_W, BLOCK_HEADER_H);
  lv_obj_set_user_data(header, h);
  lv_obj_add_event_cb(header, block_header_deleted, LV_EVENT_DELETE, h);
  block_rule(header, 0, BLOCK_HEADER_H - 2, BLOCK_W, false);

  block_meter(header, h, 0);
  block_meter(header, h, 1);
  h->lit[0] = UINT8_MAX;
  h->lit[1] = UINT8_MAX;
  block_light(h, 0, 0);
  block_light(h, 1, 0);

  /* The status row: Wi-Fi's icon; the time and the battery's level */

  row = block_box(header, BLOCK_MID_X, BLOCK_TOP, BLOCK_MID_W,
                  BLOCK_ROW1_H);
  h->wifi = block_label(row, &g_ui_icons_11, UI_ICON_WIFI);
  lv_obj_align(h->wifi, LV_ALIGN_LEFT_MID, 0, 0);
  lv_obj_add_flag(h->wifi, LV_OBJ_FLAG_HIDDEN);
  h->notes = block_label(row, &g_ui_icons_11, "");
  lv_obj_align(h->notes, LV_ALIGN_LEFT_MID, 0, 0);
  h->level = block_label(row, &g_ui_small, UI_T_UNKNOWN);
  lv_obj_align(h->level, LV_ALIGN_RIGHT_MID, 0, 0);
  h->time = block_label(row, &g_ui_small, UI_T_UNKNOWN);
  lv_obj_align_to(h->time, h->level, LV_ALIGN_OUT_LEFT_MID, -8, 0);

  /* The title row: an icon and the title; the page at the right */

  h->icon  = block_label(header, &g_ui_icons_16, icon != NULL ? icon : "");
  strlcpy(h->title_text, title, sizeof(h->title_text));
  h->title = block_label(header, &g_ui_text_bold, "");
  h->page  = block_label(header, &g_ui_small, "");
  lv_obj_align(h->page, LV_ALIGN_TOP_RIGHT, -BLOCK_MID_X,
               BLOCK_TOP + BLOCK_ROW1_H +
               (BLOCK_ROW2_H - lv_font_get_line_height(&g_ui_small)) / 2);

  /* The views' mark and tap, hidden until the screen has views: under
   * the banner
   */

  h->views = block_label(header, &g_ui_icons_12, UI_ICON_CHEVRON_DOWN);
  lv_obj_add_flag(h->views, LV_OBJ_FLAG_HIDDEN);
  h->hit = block_box(header, 0, 0, 1, 1);
  lv_obj_add_flag(h->hit, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(h->hit, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(h->hit, block_views_tapped, LV_EVENT_CLICKED, h);
  block_header_place(h);

  /* The banner: 24 high, a 2 px outline, paper inside; hidden until a
   * notification comes
   */

  h->banner = block_box(header, BLOCK_MID_X, BLOCK_TOP + BLOCK_ROW1_H + 1,
                        BLOCK_MID_W, 24);
  lv_obj_set_style_border_width(h->banner, 2, 0);
  lv_obj_set_style_border_color(h->banner, lv_color_black(), 0);
  lv_obj_set_style_pad_hor(h->banner, 4, 0);
  lv_obj_set_style_pad_column(h->banner, 4, 0);
  lv_obj_set_flex_flow(h->banner, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(h->banner, LV_FLEX_ALIGN_START,
                        LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  h->b_icon   = block_label(h->banner, &g_ui_icons_14, "");
  h->b_sender = block_label(h->banner, &g_ui_text_bold, "");
  lv_label_set_long_mode(h->b_sender, LV_LABEL_LONG_DOT);
  lv_obj_set_height(h->b_sender,
                    lv_font_get_line_height(&g_ui_text_bold));
  h->b_lock = block_label(h->banner, &g_ui_icons_11, UI_ICON_LOCK);
  h->b_text = block_label(h->banner, &g_ui_text, "");
  lv_label_set_long_mode(h->b_text, LV_LABEL_LONG_DOT);
  lv_obj_set_flex_grow(h->b_text, 1);
  lv_obj_set_height(h->b_text, lv_font_get_line_height(&g_ui_text));
  lv_obj_add_flag(h->banner, LV_OBJ_FLAG_HIDDEN);
  return header;
}

/* The indicator follows Wi-Fi's icon, or stands in its place */

static void block_header_notes_place(FAR struct block_header_s *h)
{
  if (lv_obj_has_flag(h->wifi, LV_OBJ_FLAG_HIDDEN))
    {
      lv_obj_align(h->notes, LV_ALIGN_LEFT_MID, 0, 0);
    }
  else
    {
      lv_obj_align_to(h->notes, h->wifi, LV_ALIGN_OUT_RIGHT_MID, 6, 0);
    }
}

void block_header_notes(FAR lv_obj_t *header,
                        FAR const struct notif_view_s *view)
{
  FAR struct block_header_s *h = block_header_of(header);
  FAR lv_obj_t *title[3];
  char sender[sizeof(view->sender) + 4];
  lv_point_t size;
  int i;

  if (block_set_text(h->notes, view->notes))
    {
      block_header_notes_place(h);
    }

  title[0] = h->icon;
  title[1] = h->title;
  title[2] = h->page;
  h->banner_text[0] = '\0';
  if (!view->banner)
    {
      if (!lv_obj_has_flag(h->banner, LV_OBJ_FLAG_HIDDEN))
        {
          lv_obj_add_flag(h->banner, LV_OBJ_FLAG_HIDDEN);
          for (i = 0; i < 3; i++)
            {
              lv_obj_remove_flag(title[i], LV_OBJ_FLAG_HIDDEN);
            }
        }

      return;
    }

  /* "Sender:", then the text (a private one's public text, after a
   * lock); a count alone has no sender
   */

  snprintf(sender, sizeof(sender), "%s:", view->sender);
  block_set_text(h->b_icon, view->icon);
  block_set_text(h->b_sender, sender);

  /* As wide as the sender, 96 px at most, cut with dots past it (a dot
   * label sized by its content would shrink to the dots)
   */

  lv_text_get_size(&size, sender, &g_ui_text_bold, 0, 0, LV_COORD_MAX,
                   LV_TEXT_FLAG_NONE);
  lv_obj_set_width(h->b_sender, size.x < 96 ? size.x : 96);
  block_set_text(h->b_text, view->text);
  if (view->sender[0] == '\0')
    {
      lv_obj_add_flag(h->b_sender, LV_OBJ_FLAG_HIDDEN);
    }
  else
    {
      lv_obj_remove_flag(h->b_sender, LV_OBJ_FLAG_HIDDEN);
    }

  if (view->private)
    {
      lv_obj_remove_flag(h->b_lock, LV_OBJ_FLAG_HIDDEN);
    }
  else
    {
      lv_obj_add_flag(h->b_lock, LV_OBJ_FLAG_HIDDEN);
    }

  snprintf(h->banner_text, sizeof(h->banner_text), "%s%s%s%s",
           view->sender, view->sender[0] != '\0' ? ": " : "",
           view->private ? UI_ICON_LOCK : "", view->text);
  lv_obj_remove_flag(h->banner, LV_OBJ_FLAG_HIDDEN);
  for (i = 0; i < 3; i++)
    {
      lv_obj_add_flag(title[i], LV_OBJ_FLAG_HIDDEN);
    }
}

void block_header_status(FAR lv_obj_t *header,
                         FAR const struct ui_status_s *st,
                         FAR const struct tm *local)
{
  FAR struct block_header_s *h = block_header_of(header);
  char text[16];
  bool joined;
  bool moved;

  block_light(h, 0, st->has_tel &&
                    st->tel.modem == PNUT_TELEPHONY_INFO_MODEM_ON ?
                    describe_signal_steps(st->tel.bars) : 0);
  block_light(h, 1, st->has_battery ?
                    describe_battery_steps(st->battery) : 0);

  /* Only what changes is touched: LVGL redraws whatever is */

  joined = st->has_wifi && st->wifi.state == PNUT_WIFI_INFO_STATE_JOINED;
  if (joined == lv_obj_has_flag(h->wifi, LV_OBJ_FLAG_HIDDEN))
    {
      if (joined)
        {
          lv_obj_remove_flag(h->wifi, LV_OBJ_FLAG_HIDDEN);
        }
      else
        {
          lv_obj_add_flag(h->wifi, LV_OBJ_FLAG_HIDDEN);
        }

      block_header_notes_place(h);
    }

  if (st->has_battery)
    {
      snprintf(text, sizeof(text), "%u%%%s", st->battery,
               st->charging ? "+" : "");
    }
  else
    {
      strlcpy(text, UI_T_UNKNOWN, sizeof(text));
    }

  moved = block_set_text(h->level, text);

  if (st->has_time)
    {
      describe_clock(local, text, sizeof(text));
    }
  else
    {
      strlcpy(text, UI_T_UNKNOWN, sizeof(text));
    }

  /* The time sits left of the level, which may have grown */

  if (block_set_text(h->time, text) || moved)
    {
      lv_obj_align_to(h->time, h->level, LV_ALIGN_OUT_LEFT_MID, -8, 0);
    }
}

void block_header_title(FAR lv_obj_t *header, FAR const char *title)
{
  FAR struct block_header_s *h = block_header_of(header);

  if (strcmp(h->title_text, title) != 0)
    {
      strlcpy(h->title_text, title, sizeof(h->title_text));
      block_header_place(h);      /* Its room, the mark after it */
    }
}

void block_header_views(FAR lv_obj_t *header, bool on)
{
  FAR struct block_header_s *h = block_header_of(header);

  if (on)
    {
      lv_obj_remove_flag(h->views, LV_OBJ_FLAG_HIDDEN);
      lv_obj_remove_flag(h->hit, LV_OBJ_FLAG_HIDDEN);
      block_header_place(h);
    }
  else
    {
      lv_obj_add_flag(h->views, LV_OBJ_FLAG_HIDDEN);
      lv_obj_add_flag(h->hit, LV_OBJ_FLAG_HIDDEN);
      block_header_place(h);      /* The title has the mark's room */
    }
}

void block_header_icon(FAR lv_obj_t *header, FAR const char *icon)
{
  FAR struct block_header_s *h = block_header_of(header);

  block_set_text(h->icon, icon != NULL ? icon : "");
  block_header_place(h);
}

void block_header_page(FAR lv_obj_t *header, uint16_t page,
                       uint16_t npages)
{
  char text[12];

  text[0] = '\0';
  if (npages > 1)
    {
      snprintf(text, sizeof(text), "%u/%u", page + 1, npages);
    }

  block_header_page_text(header, text);
}

void block_header_page_text(FAR lv_obj_t *header, FAR const char *text)
{
  FAR struct block_header_s *h = block_header_of(header);

  strlcpy(h->page_text, text, sizeof(h->page_text));
  block_header_right(h);
}

void block_header_tag(FAR lv_obj_t *header, FAR const char *text)
{
  block_header_tag_at(header, text, "");
}

void block_header_tag_at(FAR lv_obj_t *header, FAR const char *text,
                         FAR const char *time)
{
  FAR struct block_header_s *h = block_header_of(header);

  strlcpy(h->tag_text, text, sizeof(h->tag_text));
  strlcpy(h->tag_time, time, sizeof(h->tag_time));
  block_header_right(h);
}

FAR const char *block_header_text(FAR lv_obj_t *header, int part)
{
  FAR struct block_header_s *h = block_header_of(header);

  if (part == BLOCK_HEADER_BANNER)
    {
      return h->banner_text;
    }

  if (part == BLOCK_HEADER_TITLE)
    {
      return h->title_text;
    }

  if (part == BLOCK_HEADER_VIEWS)
    {
      return lv_obj_has_flag(h->views, LV_OBJ_FLAG_HIDDEN) ? "" :
             lv_label_get_text(h->views);
    }

  return lv_label_get_text(part == BLOCK_HEADER_NOTES ? h->notes :
                           part == BLOCK_HEADER_TIME ? h->time :
                           part == BLOCK_HEADER_BATTERY ? h->level :
                           part == BLOCK_HEADER_TITLE_CUT ? h->title :
                           part == BLOCK_HEADER_ICON ? h->icon : h->page);
}

uint8_t block_header_lit(FAR lv_obj_t *header, bool battery)
{
  return block_header_of(header)->lit[battery ? 1 : 0];
}

bool block_header_wifi(FAR lv_obj_t *header)
{
  return !lv_obj_has_flag(block_header_of(header)->wifi,
                          LV_OBJ_FLAG_HIDDEN);
}

FAR lv_obj_t *block_softkeys(FAR lv_obj_t *scr, FAR const char *left,
                             FAR const char *middle,
                             FAR const char *right)
{
  FAR const char *texts[3];
  FAR lv_obj_t *keys;
  FAR lv_obj_t *cell;
  FAR lv_obj_t *box;
  FAR lv_obj_t *label;
  int32_t side = (BLOCK_W - BLOCK_KEY_MID_W) / 2;
  int i;

  texts[0] = left;
  texts[1] = middle;
  texts[2] = right;

  keys = block_box(scr, 0, BLOCK_H - BLOCK_FOOTER_H, BLOCK_W,
                   BLOCK_FOOTER_H);
  block_rule(keys, 0, 0, BLOCK_W, false);
  block_rule(keys, 0, 1, BLOCK_W, false);

  for (i = 0; i < 3; i++)
    {
      cell = block_box(keys, i == 0 ? 0 : i == 1 ? side :
                       side + BLOCK_KEY_MID_W, 2,
                       i == 1 ? BLOCK_KEY_MID_W : side,
                       BLOCK_FOOTER_H - 2);
      if (texts[i] == NULL || texts[i][0] == '\0')
        {
          continue;
        }

      lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
      lv_obj_add_event_cb(cell, block_key_tapped, LV_EVENT_CLICKED,
                          (FAR void *)(uintptr_t)
                          UI_KEY(UI_ACT_SOFT_LEFT + i));
      if (i != 1)
        {
          label = block_label(cell, &g_ui_text_bold, texts[i]);
          lv_obj_align(label, i == 0 ? LV_ALIGN_LEFT_MID :
                       LV_ALIGN_RIGHT_MID,
                       i == 0 ? BLOCK_KEY_PAD : -BLOCK_KEY_PAD, 0);
          continue;
        }

      /* The primary action in a box: text, or an icon */

      box = lv_obj_create(cell);
      theme_box(box);
      lv_obj_set_style_border_width(box, 2, 0);
      lv_obj_set_style_border_color(box, lv_color_black(), 0);
      lv_obj_set_style_pad_hor(box, 6, 0);
      lv_obj_set_size(box, LV_SIZE_CONTENT, BLOCK_BOX_H);
      lv_obj_set_style_min_width(box, 32, 0);
      lv_obj_center(box);
      label = block_label(box, (uint8_t)texts[i][0] == 0xee ?
                          &g_ui_icons_14 : &g_ui_text_bold, texts[i]);
      lv_obj_center(label);
    }

  return keys;
}

FAR lv_obj_t *block_softkey(FAR lv_obj_t *keys, int i)
{
  /* The two rules first, then the three cells */

  return lv_obj_get_child(keys, 2 + i);
}

FAR lv_obj_t *block_pages(FAR lv_obj_t *scr, uint16_t page,
                          uint16_t npages)
{
  FAR lv_obj_t *row;
  FAR lv_obj_t *arrow;
  FAR lv_obj_t *mid;
  FAR lv_obj_t *dot;
  FAR lv_obj_t *label;
  char text[12];
  uint16_t i;
  int a;

  row = block_box(scr, 0, BLOCK_H - BLOCK_FOOTER_H - BLOCK_PAGES_H,
                  BLOCK_W, BLOCK_PAGES_H);
  block_rule(row, 0, 0, BLOCK_W, true);

  /* The arrows: one with no page that way is left out */

  for (a = 0; a < 2; a++)
    {
      arrow = block_box(row, a == 0 ? 0 : BLOCK_W - BLOCK_ARROW_W, 1,
                        BLOCK_ARROW_W, BLOCK_PAGES_H - 1);
      if (a == 0 ? page == 0 : page + 1 >= npages)
        {
          continue;
        }

      label = block_label(arrow, &g_ui_icons_16, a == 0 ?
                          UI_ICON_CHEVRON_LEFT : UI_ICON_CHEVRON_RIGHT);
      lv_obj_center(label);
      lv_obj_add_flag(arrow, LV_OBJ_FLAG_CLICKABLE);
      lv_obj_add_event_cb(arrow, block_tapped, LV_EVENT_CLICKED,
                          (FAR void *)(uintptr_t)(a == 0 ?
                          BLOCK_ID_PAGE_PREV : BLOCK_ID_PAGE_NEXT));
    }

  /* A dot for each page, the page's filled, then its number */

  mid = block_box(row, BLOCK_ARROW_W, 1, BLOCK_W - 2 * BLOCK_ARROW_W,
                  BLOCK_PAGES_H - 1);
  lv_obj_set_flex_flow(mid, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(mid, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(mid, BLOCK_GAP, 0);
  for (i = 0; i < npages; i++)
    {
      dot = lv_obj_create(mid);
      theme_box(dot);
      lv_obj_set_size(dot, BLOCK_DOT, BLOCK_DOT);
      lv_obj_set_style_border_color(dot, lv_color_black(), 0);
      lv_obj_set_style_border_width(dot, i == page ? 0 : 1, 0);
      lv_obj_set_style_bg_color(dot, lv_color_black(), 0);
      lv_obj_set_style_bg_opa(dot, i == page ? LV_OPA_COVER :
                                               LV_OPA_TRANSP, 0);
    }

  snprintf(text, sizeof(text), "%u/%u", page + 1, npages);
  label = block_label(mid, &g_ui_small, text);
  lv_obj_set_style_margin_left(label, 4, 0);
  return row;
}

/* A tile's name in the text if it fits, bold when focused if it fits so,
 * else in Small: a translation may be longer than the English (#88:
 * "Przypomnienia").  Both fonts are chosen once, from the text as given
 * (LVGL's ellipsis rewrites a label's text), and kept in the label's user
 * data: the focused one's index, then the other's.  One too long even in
 * the smallest is cut with an ellipsis, on one line.
 */

static FAR const lv_font_t *block_tile_font(uintptr_t i)
{
  return i == 0 ? &g_ui_text_bold : i == 1 ? &g_ui_text : &g_ui_small;
}

static uintptr_t block_tile_fit(FAR const char *text, int first)
{
  int i;

  for (i = first; i < 2; i++)
    {
      if (lv_text_get_width(text, strlen(text), block_tile_font(i),
                            0) <= BLOCK_TILE_TEXT_W)
        {
          break;
        }
    }

  return (uintptr_t)i;
}

static void block_tile_name(FAR lv_obj_t *name, bool focused)
{
  uintptr_t fits = (uintptr_t)lv_obj_get_user_data(name);
  FAR const lv_font_t *font;

  font = block_tile_font(focused ? fits >> 4 : fits & 15);
  lv_obj_set_style_text_font(name, font, 0);
  lv_obj_set_height(name, lv_font_get_line_height(font));
}

FAR lv_obj_t *block_tile(FAR lv_obj_t *parent, uint16_t id,
                         FAR const char *icon, FAR const char *name)
{
  FAR lv_obj_t *tile = lv_obj_create(parent);
  FAR lv_obj_t *label;

  theme_box(tile);
  lv_obj_set_user_data(tile, (FAR void *)(uintptr_t)id);
  lv_obj_set_flex_flow(tile, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(tile, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_row(tile, 4, 0);
  block_label(tile, &g_ui_icons_20, icon);
  label = block_label(tile, &g_ui_text, name);
  lv_obj_set_user_data(label, (FAR void *)(block_tile_fit(name, 0) << 4 |
                                           block_tile_fit(name, 1)));
  lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_width(label, BLOCK_TILE_TEXT_W);
  block_tile_name(label, false);
  lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(tile, block_tapped, LV_EVENT_CLICKED,
                      (FAR void *)(uintptr_t)id);
  return tile;
}

FAR lv_obj_t *block_shortcut(FAR lv_obj_t *parent, uint16_t id,
                             FAR const char *icon)
{
  FAR lv_obj_t *cell = lv_obj_create(parent);

  theme_box(cell);
  lv_obj_set_user_data(cell, (FAR void *)(uintptr_t)id);
  lv_obj_center(block_label(cell, &g_ui_icons_18, icon));
  lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(cell, block_tapped, LV_EVENT_CLICKED,
                      (FAR void *)(uintptr_t)id);
  return cell;
}

FAR lv_obj_t *block_row(FAR lv_obj_t *parent, uint16_t id,
                        FAR const char *icon, FAR const char *title,
                        FAR const char *detail)
{
  FAR lv_obj_t *row = block_row_frame(parent, id, BLOCK_ROW_H);
  FAR lv_obj_t *glyph;
  FAR lv_obj_t *col;
  FAR lv_obj_t *line;

  lv_obj_add_flag(row, BLOCK_ROW_FLAG);

  /* Child 0, the icon; 1, the title over the detail; 2, the value */

  glyph = block_label(row, &g_ui_icons_16, icon != NULL ? icon : "");
  if (icon == NULL)
    {
      lv_obj_add_flag(glyph, LV_OBJ_FLAG_HIDDEN);
    }

  col = block_box(row, 0, 0, 10, LV_SIZE_CONTENT);
  lv_obj_set_flex_grow(col, 1);
  lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(col, 2, 0);
  block_title(col, title);
  line = block_line(col, &g_ui_text, detail != NULL ? detail : "");
  if (detail == NULL)
    {
      lv_obj_add_flag(line, LV_OBJ_FLAG_HIDDEN);
    }

  block_label(row, &g_ui_text_bold, "");
  block_row_rule(row);
  block_row_tapped(row, id);
  return row;
}

void block_row_set(FAR lv_obj_t *row, FAR const char *title,
                   FAR const char *detail)
{
  FAR lv_obj_t *col = lv_obj_get_child(row, 1);
  FAR lv_obj_t *line = lv_obj_get_child(col, 1);

  if (title != NULL)
    {
      block_set_text(lv_obj_get_child(col, 0), title);
    }

  if (detail != NULL)
    {
      block_set_text(line, detail);
      if (lv_obj_has_flag(line, LV_OBJ_FLAG_HIDDEN))
        {
          lv_obj_remove_flag(line, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void block_row_set_value(FAR lv_obj_t *row, FAR const char *value)
{
  block_set_text(lv_obj_get_child(row, 2), value);
}

void block_row_chevron(FAR lv_obj_t *row)
{
  FAR lv_obj_t *value = lv_obj_get_child(row, 2);

  lv_obj_set_style_text_font(value, &g_ui_icons_14, 0);
  block_set_text(value, UI_ICON_CHEVRON_RIGHT);
}

void block_row_fonts(FAR lv_obj_t *row, FAR const lv_font_t *title,
                     FAR const lv_font_t *detail)
{
  FAR lv_obj_t *col = lv_obj_get_child(row, 1);
  FAR lv_obj_t *line;
  int i;

  /* Focused, it is inverted only: its texts keep their fonts */

  lv_obj_remove_flag(row, BLOCK_ROW_FLAG);
  lv_obj_add_flag(row, BLOCK_ITEM_FLAG);

  for (i = 0; i < 2; i++)
    {
      line = lv_obj_get_child(col, i);
      lv_obj_set_style_text_font(line, i == 0 ? title : detail, 0);
      lv_obj_set_height(line, lv_font_get_line_height(i == 0 ? title :
                                                                detail));
    }
}

void block_row_sample(FAR lv_obj_t *row, FAR const lv_font_t *font,
                      FAR const char *text)
{
  FAR lv_obj_t *col = lv_obj_get_child(row, 1);
  int32_t h = 0;
  uint32_t i;

  block_line(col, font, text);
  for (i = 0; i < lv_obj_get_child_count(col); i++)
    {
      h += lv_obj_get_style_height(lv_obj_get_child(col, i), 0) +
           (i > 0 ? lv_obj_get_style_pad_row(col, 0) : 0);
    }

  block_row_height(row, h > BLOCK_SAMPLE_H ? h : BLOCK_SAMPLE_H);
}

FAR lv_obj_t *block_row_title(FAR lv_obj_t *row)
{
  return lv_obj_get_child(lv_obj_get_child(row, 1), 0);
}

FAR const char *block_row_value(FAR lv_obj_t *row)
{
  return lv_label_get_text(lv_obj_get_child(row, 2));
}

FAR lv_obj_t *block_app_row(FAR lv_obj_t *parent, uint16_t id)
{
  FAR lv_obj_t *row = block_row_frame(parent, id, BLOCK_ROW_H);
  FAR lv_obj_t *lead;
  FAR lv_obj_t *col;
  FAR lv_obj_t *trailer;

  lv_obj_add_flag(row, BLOCK_ROW_FLAG);

  /* Child 0, the lead in its 24 px slot; 1, the title over the detail;
   * 2, the value; 3, the trailer
   */

  lead = block_label(row, &g_ui_small, "");
  lv_label_set_long_mode(lead, LV_LABEL_LONG_CLIP);
  lv_obj_set_width(lead, BLOCK_LEAD_W);
  lv_obj_set_style_text_align(lead, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_add_flag(lead, LV_OBJ_FLAG_HIDDEN);

  /* A box's tap, apart from the row's: taken only while it is one, over
   * the row's height and the padding beside it
   */

  lv_obj_add_event_cb(lead, block_tapped, LV_EVENT_CLICKED,
                      (FAR void *)(uintptr_t)(BLOCK_ID_LEAD | id));
  lv_obj_set_ext_click_area(lead, BLOCK_PAD);

  col = block_box(row, 0, 0, 10, LV_SIZE_CONTENT);
  lv_obj_set_flex_grow(col, 1);
  lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(col, 2, 0);
  block_title(col, "");
  lv_obj_add_flag(block_line(col, &g_ui_text, ""), LV_OBJ_FLAG_HIDDEN);

  block_label(row, &g_ui_small, "");
  trailer = block_label(row, &g_ui_icons_14, "");
  lv_obj_add_flag(trailer, LV_OBJ_FLAG_HIDDEN);
  block_row_rule(row);
  block_row_tapped(row, id);
  return row;
}

void block_app_row_set(FAR lv_obj_t *row, FAR const char *lead,
                       bool initials, FAR const char *title,
                       FAR const char *detail, FAR const char *value,
                       bool unread, int trailer)
{
  FAR lv_obj_t *col = lv_obj_get_child(row, 1);
  FAR lv_obj_t *mark = lv_obj_get_child(row, 3);
  bool focused = lv_obj_get_style_bg_opa(row, 0) == LV_OPA_COVER;

  lv_obj_set_style_text_font(lv_obj_get_child(row, 0), initials ?
                             &g_ui_small : &g_ui_icons_18, 0);
  block_part(lv_obj_get_child(row, 0), lead);
  block_set_text(lv_obj_get_child(col, 0), title != NULL ? title : "");
  block_part(lv_obj_get_child(col, 1), detail);
  block_part(lv_obj_get_child(row, 2), value);

  if (unread)
    {
      lv_obj_add_state(row, LV_STATE_USER_1);
    }
  else
    {
      lv_obj_remove_state(row, LV_STATE_USER_1);
    }

  lv_obj_set_style_text_font(block_row_title(row), focused || unread ?
                             &g_ui_text_bold : &g_ui_text, 0);

  switch (trailer)
    {
      case BLOCK_TRAILER_CHEVRON:
        lv_obj_set_style_text_font(mark, &g_ui_icons_14, 0);
        block_part(mark, UI_ICON_CHEVRON_RIGHT);
        break;

      case BLOCK_TRAILER_ON:
      case BLOCK_TRAILER_OFF:
        lv_obj_set_style_text_font(mark, &g_ui_text_bold, 0);
        block_part(mark, trailer == BLOCK_TRAILER_ON ? UI_T_ON : UI_T_OFF);
        break;

      case BLOCK_TRAILER_IN:
      case BLOCK_TRAILER_OUT:
        lv_obj_set_style_text_font(mark, &g_ui_icons_14, 0);
        block_part(mark, trailer == BLOCK_TRAILER_IN ? UI_ICON_ARROW_IN :
                                                       UI_ICON_ARROW_OUT);
        break;

      default:
        block_part(mark, NULL);
        break;
    }
}

void block_app_row_box(FAR lv_obj_t *row, int box)
{
  FAR lv_obj_t *lead = lv_obj_get_child(row, 0);

  if (box == BLOCK_BOX_NONE)
    {
      lv_obj_remove_flag(lead, LV_OBJ_FLAG_CLICKABLE);
      return;
    }

  /* The icon takes the row's ink: inverted with the focus */

  lv_obj_set_style_text_font(lead, &g_ui_icons_18, 0);
  block_part(lead, box == BLOCK_BOX_TICKED ? UI_ICON_BOX_TICKED :
                                             UI_ICON_BOX);
  lv_obj_add_flag(lead, LV_OBJ_FLAG_CLICKABLE);
}

FAR lv_obj_t *block_switch_row(FAR lv_obj_t *parent, uint16_t id,
                               FAR const char *title, bool on)
{
  FAR lv_obj_t *row = block_row(parent, id, NULL, title, NULL);

  block_switch_set(row, on);
  return row;
}

void block_switch_set(FAR lv_obj_t *row, bool on)
{
  block_row_set_value(row, on ? UI_T_ON : UI_T_OFF);
}

FAR lv_obj_t *block_heading(FAR lv_obj_t *parent, FAR const char *text)
{
  FAR lv_obj_t *heading = block_row_frame(parent, 0, BLOCK_HEADING_H);

  block_caps_line(heading);
  block_heading_set(heading, text);
  block_row_rule(heading);
  return heading;
}

void block_heading_set(FAR lv_obj_t *heading, FAR const char *text)
{
  block_caps(lv_obj_get_child(heading, 0), text);
}

FAR lv_obj_t *block_info(FAR lv_obj_t *parent, FAR const char *label,
                         FAR const char *value)
{
  FAR lv_obj_t *row = block_row_frame(parent, 0, BLOCK_ROW_H);
  FAR lv_obj_t *col;

  col = block_box(row, 0, 0, 10, LV_SIZE_CONTENT);
  lv_obj_set_flex_grow(col, 1);
  lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(col, 3, 0);
  block_caps(block_caps_line(col), label);
  block_line(col, &g_ui_text, value);
  block_row_rule(row);
  return row;
}

FAR lv_obj_t *block_item(FAR lv_obj_t *parent, uint16_t id,
                         FAR const char *label, FAR const char *value,
                         FAR const char *icon)
{
  FAR lv_obj_t *row = block_row_frame(parent, id, BLOCK_ROW_H);
  FAR lv_obj_t *col;

  lv_obj_add_flag(row, BLOCK_ITEM_FLAG);
  col = block_box(row, 0, 0, 10, LV_SIZE_CONTENT);
  lv_obj_set_flex_grow(col, 1);
  lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(col, 3, 0);
  block_caps(block_caps_line(col), label);
  block_line(col, &g_ui_text, value);
  if (icon != NULL)
    {
      block_label(row, &g_ui_icons_16, icon);
    }

  block_row_rule(row);
  if (id != 0)
    {
      block_row_tapped(row, id);
    }

  return row;
}

/* A headline's value: the largest font that draws all of it whole, else
 * the last, cut
 */

static FAR const lv_font_t *block_headline_font(FAR const char *text,
                                                int32_t room)
{
  FAR const lv_font_t * const fonts[] =
  {
    &g_ui_num_m, &g_ui_big, &g_ui_large_bold
  };

  size_t i;

  for (i = 0; i < sizeof(fonts) / sizeof(fonts[0]); i++)
    {
      if (describe_text_draws(fonts[i], text) &&
          block_width(text, fonts[i]) <= room)
        {
          return fonts[i];
        }
    }

  return &g_ui_text_bold;
}

/* A text of a headline's, cut to its label's width */

static void block_headline_line(FAR lv_obj_t *label,
                                FAR const lv_font_t *font,
                                FAR const char *text)
{
  char cut[BLOCK_TITLE_MAX];

  block_set_text(label, block_cut(text, font, 0,
                                  lv_obj_get_style_width(label,
                                                         LV_PART_MAIN),
                                  cut, sizeof(cut)));
}

FAR lv_obj_t *block_headline(FAR lv_obj_t *parent)
{
  FAR lv_obj_t *head = block_box(parent, 0, 0, BLOCK_W, BLOCK_HEADLINE_H);
  int32_t line = lv_font_get_line_height(&g_ui_text);
  int i;

  /* In the order of BLOCK_HEAD_VALUE and the others */

  block_line(head, &g_ui_text_bold, "");
  lv_obj_set_pos(block_label(head, &g_ui_icons_44, ""), BLOCK_PAD,
                 BLOCK_PAD);
  lv_obj_set_y(block_line(head, &g_ui_text_bold, ""), BLOCK_HEADLINE_BOLD);
  for (i = 0; i < BLOCK_HEADLINE_LINES; i++)
    {
      lv_obj_set_y(block_line(head, &g_ui_text, ""),
                   BLOCK_HEADLINE_BOLD + (i + 1) * line);
    }

  lv_obj_set_height(block_rule(head, 0, BLOCK_HEADLINE_H - 1, BLOCK_W,
                               false), 1);
  return head;
}

void block_headline_set(FAR lv_obj_t *head, FAR const char *icon,
                        FAR const char *value, FAR const char *bold,
                        FAR const char * const *lines)
{
  int32_t x = icon != NULL ? BLOCK_HEADLINE_X : BLOCK_PAD;
  FAR lv_obj_t *label;
  int i;

  block_set_text(lv_obj_get_child(head, BLOCK_HEAD_ICON),
                 icon != NULL ? icon : "");

  /* Every text's place first: an icon that comes or goes moves them, and
   * their width decides the value's font and where each is cut
   */

  for (i = 0; i < BLOCK_HEAD_LINES + BLOCK_HEADLINE_LINES; i++)
    {
      if (i != BLOCK_HEAD_ICON)
        {
          label = lv_obj_get_child(head, i);
          lv_obj_set_x(label, x);
          lv_obj_set_width(label, BLOCK_W - BLOCK_PAD - x);
        }
    }

  block_headline_value(head, value);
  block_headline_line(lv_obj_get_child(head, BLOCK_HEAD_BOLD),
                      &g_ui_text_bold, bold);
  for (i = 0; i < BLOCK_HEADLINE_LINES; i++)
    {
      block_headline_line(lv_obj_get_child(head, BLOCK_HEAD_LINES + i),
                          &g_ui_text, lines[i]);
    }
}

void block_headline_value(FAR lv_obj_t *head, FAR const char *value)
{
  FAR lv_obj_t *label = lv_obj_get_child(head, BLOCK_HEAD_VALUE);
  int32_t w = lv_obj_get_style_width(label, LV_PART_MAIN);
  FAR const lv_font_t *font = block_headline_font(value, w);

  if (lv_obj_get_style_text_font(label, LV_PART_MAIN) != font)
    {
      lv_obj_set_style_text_font(label, font, LV_PART_MAIN);
    }

  /* Above the bold line, on one baseline in every font */

  lv_obj_set_height(label, lv_font_get_line_height(font));
  lv_obj_set_y(label, BLOCK_HEADLINE_BOLD - BLOCK_HEADLINE_FOOT -
                      (lv_font_get_line_height(font) - font->base_line));
  block_headline_line(label, font, value);
}

/* A level's bar: its steps across its width, those up to the value
 * filled, in its ink (the row's text colour, white while focused).  Its
 * value and max are its user data, the max shifted by 8.
 */

static void block_level_draw(FAR lv_event_t *e)
{
  FAR lv_obj_t *bar = lv_event_get_current_target(e);
  uintptr_t data = (uintptr_t)lv_obj_get_user_data(bar);
  int32_t value = data & 0xff;
  int32_t max = (data >> 8) & 0xff;
  lv_draw_rect_dsc_t dsc;
  lv_area_t area;
  lv_area_t step;
  int32_t w;
  int32_t i;

  if (max == 0)
    {
      return;
    }

  lv_obj_get_coords(bar, &area);
  w = lv_area_get_width(&area) + BLOCK_LEVEL_GAP;
  lv_draw_rect_dsc_init(&dsc);
  dsc.radius       = 0;
  dsc.bg_color     = lv_obj_get_style_text_color(bar, LV_PART_MAIN);
  dsc.border_color = dsc.bg_color;
  dsc.border_width = 1;
  step.y1 = area.y1 + (lv_area_get_height(&area) - BLOCK_LEVEL_STEP_H) / 2;
  step.y2 = step.y1 + BLOCK_LEVEL_STEP_H - 1;
  for (i = 0; i < max; i++)
    {
      step.x1 = area.x1 + i * w / max;
      step.x2 = area.x1 + (i + 1) * w / max - BLOCK_LEVEL_GAP - 1;
      dsc.bg_opa = i < value ? LV_OPA_COVER : LV_OPA_TRANSP;
      lv_draw_rect(lv_event_get_layer(e), &dsc, &step);
    }
}

/* A tap told by its half: on the left one, or the right, to its screen */

static void block_half_tapped(FAR lv_event_t *e)
{
  FAR lv_obj_t *obj = lv_event_get_current_target(e);
  FAR lv_indev_t *indev = lv_indev_active();
  uintptr_t id = (uintptr_t)lv_event_get_user_data(e);
  lv_area_t area;
  lv_point_t p;

  if (indev == NULL)
    {
      return;
    }

  lv_indev_get_point(indev, &p);
  lv_obj_get_coords(obj, &area);
  id |= p.x < area.x1 + lv_area_get_width(&area) / 2 ? BLOCK_ID_LESS :
                                                      BLOCK_ID_MORE;
  lv_obj_send_event(lv_obj_get_screen(obj), g_ui_event_block,
                    (FAR void *)id);
}

FAR lv_obj_t *block_level(FAR lv_obj_t *parent, uint16_t id,
                          FAR const char *label, uint8_t value,
                          uint8_t max)
{
  FAR lv_obj_t *row = block_row_frame(parent, id, BLOCK_ROW_H);
  FAR lv_obj_t *col;
  FAR lv_obj_t *line;
  FAR lv_obj_t *bar;
  FAR lv_obj_t *number;

  /* Child 0 of the column, the label; 1, the bar and the number */

  lv_obj_add_flag(row, BLOCK_ITEM_FLAG);
  col = block_box(row, 0, 0, 10, LV_SIZE_CONTENT);
  lv_obj_set_flex_grow(col, 1);
  lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(col, 3, 0);
  block_caps_line(col);

  line = block_box(col, 0, 0, lv_pct(100),
                   lv_font_get_line_height(&g_ui_text));
  lv_obj_set_flex_flow(line, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(line, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(line, BLOCK_PAD, 0);

  bar = block_box(line, 0, 0, 10, lv_pct(100));
  lv_obj_set_flex_grow(bar, 1);
  lv_obj_add_event_cb(bar, block_level_draw, LV_EVENT_DRAW_MAIN, NULL);

  number = block_label(line, &g_ui_text_bold, "");
  lv_obj_set_width(number,
                   2 * lv_font_get_glyph_width(&g_ui_text_bold, '0', '0'));
  lv_obj_set_style_text_align(number, LV_TEXT_ALIGN_RIGHT, 0);

  block_row_rule(row);
  if (id != 0)
    {
      block_row_tapped(row, id);
      block_halves(bar, id);
    }

  block_level_set(row, label, value, max);
  return row;
}

void block_level_set(FAR lv_obj_t *row, FAR const char *label,
                     uint8_t value, uint8_t max)
{
  FAR lv_obj_t *col = lv_obj_get_child(row, 0);
  FAR lv_obj_t *line = lv_obj_get_child(col, 1);
  FAR lv_obj_t *bar = lv_obj_get_child(line, 0);
  uintptr_t data = (uintptr_t)max << 8 | value;
  char number[4];

  if (label != NULL)
    {
      block_caps(lv_obj_get_child(col, 0), label);
    }

  if ((uintptr_t)lv_obj_get_user_data(bar) != data)
    {
      lv_obj_set_user_data(bar, (FAR void *)data);
      lv_obj_invalidate(bar);
    }

  snprintf(number, sizeof(number), "%u", (unsigned int)value);
  block_set_text(lv_obj_get_child(line, 1), number);
}

void block_info_label(FAR lv_obj_t *info, FAR const char *label)
{
  block_caps(lv_obj_get_child(lv_obj_get_child(info, 0), 0), label);
}

void block_info_set(FAR lv_obj_t *info, FAR const char *value)
{
  block_set_text(lv_obj_get_child(lv_obj_get_child(info, 0), 1), value);
}

/* A field's row: the title, the box, its label (f's, when given) */

static FAR lv_obj_t *block_field_row(FAR lv_obj_t *parent, uint16_t id,
                                     FAR const char *title,
                                     FAR struct block_field_s *f,
                                     lv_obj_flag_t flag)
{
  FAR lv_obj_t *row = block_row_frame(parent, id, BLOCK_ROW_H);
  FAR lv_obj_t *box;
  FAR lv_obj_t *label;

  lv_obj_add_flag(row, flag);
  block_label(row, &g_ui_text, title);
  box = lv_obj_create(row);
  theme_box(box);
  lv_obj_set_flex_grow(box, 1);
  lv_obj_set_height(box, BLOCK_BOX_H);
  lv_obj_set_style_border_width(box, 2, 0);
  lv_obj_set_style_border_color(box, lv_color_black(), 0);
  lv_obj_set_style_pad_hor(box, BLOCK_BOX_PAD, 0);

  label = lv_label_create(box);
  theme_label(label, &g_ui_text);
  lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
  lv_obj_set_width(label, lv_pct(100));
  lv_obj_align(label, LV_ALIGN_LEFT_MID, 0, 0);
  if (f != NULL)
    {
      f->label = label;
      block_field_show(f);
    }

  block_row_rule(row);
  block_row_tapped(row, id);
  return row;
}

FAR lv_obj_t *block_field(FAR lv_obj_t *parent, uint16_t id,
                          FAR const char *title, FAR struct block_field_s *f)
{
  return block_field_row(parent, id, title, f, BLOCK_FIELD_FLAG);
}

FAR lv_obj_t *block_form_text(FAR lv_obj_t *parent, uint16_t id,
                              FAR const char *title, FAR const char *text)
{
  FAR lv_obj_t *row = block_field_row(parent, id, title, NULL,
                                      BLOCK_TEXTROW_FLAG);

  lv_label_set_text(block_form_text_label(row), text);
  return row;
}

FAR lv_obj_t *block_form_text_label(FAR lv_obj_t *row)
{
  return lv_obj_get_child(lv_obj_get_child(row, 1), 0);
}

void block_tappable(FAR lv_obj_t *obj, uint16_t id)
{
  lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(obj, block_tapped, LV_EVENT_CLICKED,
                      (FAR void *)(uintptr_t)id);
}

void block_halves(FAR lv_obj_t *obj, uint16_t id)
{
  lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(obj, block_half_tapped, LV_EVENT_CLICKED,
                      (FAR void *)(uintptr_t)id);
}

void block_row_height(FAR lv_obj_t *row, int32_t h)
{
  lv_obj_set_height(row, h);
  lv_obj_set_y(lv_obj_get_child(row, -1), h - 1);   /* Its rule, last */
}

void block_keep_weights(FAR lv_obj_t *row)
{
  lv_obj_add_flag(row, BLOCK_ITEM_FLAG);
}

void block_row_more(FAR lv_obj_t *row, FAR const char *value)
{
  FAR lv_obj_t *arrow;

  block_row_set_value(row, value);
  arrow = block_label(row, &g_ui_icons_14, UI_ICON_CHEVRON_RIGHT);
  lv_obj_move_to_index(arrow, 3);         /* Before the rule, the last */
}

bool block_field_key(FAR struct block_field_s *f, uint8_t action,
                     uint32_t ch)
{
  switch (action)
    {
      case UI_ACT_CHAR:

        /* One byte a character so far: what the keyboard types */

        if (ch >= 0x20 && ch < 0x7f && f->len < f->max &&
            f->len < BLOCK_FIELD_MAX && (!f->digits ||
                                         (ch >= '0' && ch <= '9')))
          {
            f->text[f->len++] = (char)ch;
            f->text[f->len]   = '\0';
            block_field_show(f);
          }

        return true;

      case UI_ACT_DELETE:

        /* A whole character, as the text may hold UTF-8 the app gave */

        while (f->len > 0 &&
               ((uint8_t)f->text[--f->len] & 0xc0) == 0x80)
          {
          }

        f->text[f->len] = '\0';
        block_field_show(f);
        return true;

      default:
        return false;
    }
}

void block_field_show(FAR struct block_field_s *f)
{
  size_t o = 0;
  uint8_t i;

  for (i = 0; i < f->len; i++)
    {
      if (f->masked)
        {
          memcpy(f->shown + o, BLOCK_DOT_UTF8, 3);
          o += 3;
        }
      else
        {
          f->shown[o++] = f->text[i];
        }
    }

  if (f->focused)
    {
      f->shown[o++] = '_';
    }

  f->shown[o] = '\0';
  if (f->label != NULL)
    {
      lv_label_set_text_static(f->label, f->focused ?
                                         block_field_end(f) : f->shown);
    }
}

FAR const char *block_field_end(FAR struct block_field_s *f)
{
  FAR const lv_font_t *font = lv_obj_get_style_text_font(f->label, 0);
  int32_t space = lv_obj_get_style_text_letter_space(f->label, 0);
  FAR const char *p = f->shown;
  int32_t room;
  int32_t w;
  size_t n;

  lv_obj_update_layout(f->label);
  room = lv_obj_get_content_width(f->label);
  w = lv_text_get_width(p, strlen(p), font, space);

  /* The first character off while the rest is too wide, never the last;
   * its width as LVGL counts it in the whole, with the next one's kerning
   */

  while (room > 0 && w > room)
    {
      for (n = 1; ((uint8_t)p[n] & 0xc0) == 0x80; n++)
        {
        }

      if (p[n] == '\0')
        {
          break;
        }

      w -= lv_text_get_width(p, n, font, 0) + space;
      p += n;
    }

  return p;
}

FAR const char *block_field_shown(FAR struct block_field_s *f)
{
  return f->shown;
}

/* What a composer's field shows: its text and the caret, or the
 * placeholder; the end of a text too long for the frame
 */

static void block_text_show(FAR struct block_text_s *t)
{
  FAR const lv_font_t *font;
  int32_t w;

  if (t->len == 0 && !t->focused)
    {
      lv_label_set_text(t->label, t->placeholder != NULL ?
                                  t->placeholder : "");
    }
  else
    {
      lv_label_set_text_fmt(t->label, "%s%s", t->text,
                            t->focused ? "_" : "");
    }

  font = lv_obj_get_style_text_font(t->label, 0);
  lv_obj_update_layout(t->box);
  w = lv_text_get_width(lv_label_get_text(t->label),
                        strlen(lv_label_get_text(t->label)), font, 0);
  lv_obj_set_style_text_align(t->label,
                              w > lv_obj_get_content_width(t->box) ?
                              LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_LEFT, 0);
}

/* Bytes of the UTF-8 character starting with c */

static size_t block_utf8_len(uint8_t c)
{
  return c < 0x80 ? 1 : c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc0 ? 2 : 1;
}

FAR lv_obj_t *block_text(FAR lv_obj_t *parent, FAR struct block_text_s *t,
                         FAR char *buf, size_t size, size_t max,
                         FAR const char *placeholder)
{
  memset(t, 0, sizeof(*t));
  t->text = buf;
  t->size = size;
  t->max  = max < size ? max : size - 1;
  t->placeholder = placeholder;
  buf[0] = '\0';

  t->box = lv_obj_create(parent);
  theme_box(t->box);
  lv_obj_set_height(t->box, BLOCK_BOX_H);
  lv_obj_set_style_border_width(t->box, 2, 0);
  lv_obj_set_style_border_color(t->box, lv_color_black(), 0);
  lv_obj_set_style_pad_hor(t->box, BLOCK_BOX_PAD, 0);

  t->label = lv_label_create(t->box);
  theme_label(t->label, &g_ui_text);
  lv_label_set_long_mode(t->label, LV_LABEL_LONG_CLIP);
  lv_obj_set_width(t->label, lv_pct(100));
  lv_obj_align(t->label, LV_ALIGN_LEFT_MID, 0, 0);
  block_text_show(t);
  return t->box;
}

bool block_text_key(FAR struct block_text_s *t, uint8_t action, uint32_t ch)
{
  char utf8[4];
  size_t n;

  switch (action)
    {
      case UI_ACT_CHAR:
        if (ch < 0x20 || ch == 0x7f || (ch >= 0x80 && ch < 0xa0) ||
            (ch >= 0xd800 && ch < 0xe000) || ch > 0x10ffff)
          {
            return true;          /* Not text */
          }

        if (ch < 0x80)
          {
            utf8[0] = (char)ch;
            n = 1;
          }
        else if (ch < 0x800)
          {
            utf8[0] = (char)(0xc0 | (ch >> 6));
            utf8[1] = (char)(0x80 | (ch & 0x3f));
            n = 2;
          }
        else if (ch < 0x10000)
          {
            utf8[0] = (char)(0xe0 | (ch >> 12));
            utf8[1] = (char)(0x80 | ((ch >> 6) & 0x3f));
            utf8[2] = (char)(0x80 | (ch & 0x3f));
            n = 3;
          }
        else
          {
            utf8[0] = (char)(0xf0 | (ch >> 18));
            utf8[1] = (char)(0x80 | ((ch >> 12) & 0x3f));
            utf8[2] = (char)(0x80 | ((ch >> 6) & 0x3f));
            utf8[3] = (char)(0x80 | (ch & 0x3f));
            n = 4;
          }

        if (t->len + n <= t->max)
          {
            memcpy(t->text + t->len, utf8, n);
            t->len += n;
            t->text[t->len] = '\0';
            block_text_show(t);
          }

        return true;

      case UI_ACT_DELETE:
        if (t->len > 0)
          {
            do
              {
                t->len--;
              }
            while (t->len > 0 &&
                   ((uint8_t)t->text[t->len] & 0xc0) == 0x80);

            t->text[t->len] = '\0';
            block_text_show(t);
          }

        return true;

      default:
        return false;
    }
}

void block_text_set(FAR struct block_text_s *t, FAR const char *text)
{
  size_t len = 0;
  size_t n;

  /* Whole characters, up to max bytes */

  while (text[len] != '\0')
    {
      n = block_utf8_len((uint8_t)text[len]);
      if (len + n > t->max || strnlen(text + len, n) < n)
        {
          break;
        }

      len += n;
    }

  memmove(t->text, text, len);
  t->text[len] = '\0';
  t->len = len;
  block_text_show(t);
}

void block_text_focus(FAR struct block_text_s *t, bool focused)
{
  t->focused = focused;
  block_text_show(t);
}

void block_field_wipe(FAR struct block_field_s *f)
{
  explicit_bzero(f->text, sizeof(f->text));
  explicit_bzero(f->shown, sizeof(f->shown));
  f->len = 0;
  block_field_show(f);
}

FAR lv_obj_t *block_rule(FAR lv_obj_t *parent, int32_t x, int32_t y,
                         int32_t w, bool dotted)
{
  FAR lv_obj_t *rule = block_box(parent, x, y, w, dotted ? 1 : 2);

  if (dotted)
    {
      lv_obj_add_event_cb(rule, block_rule_draw, LV_EVENT_DRAW_MAIN, NULL);
    }
  else
    {
      lv_obj_set_style_bg_color(rule, lv_color_black(), 0);
      lv_obj_set_style_bg_opa(rule, LV_OPA_COVER, 0);
    }

  return rule;
}

FAR const char *block_cut(FAR const char *text, FAR const lv_font_t *font,
                          int32_t space, int32_t room, FAR char *out,
                          size_t size)
{
  static const char dots[] = "\xe2\x80\xa6";
  int32_t w;
  size_t len = 0;
  size_t n;

  if (lv_text_get_width(text, strlen(text), font, space) <= room &&
      strlen(text) < size)
    {
      strlcpy(out, text, size);
      return out;
    }

  /* The characters that leave the ellipsis its room, less the spaces
   * before it
   */

  room -= lv_text_get_width(dots, sizeof(dots) - 1, font, space);
  while (text[len] != '\0')
    {
      n = block_utf8_len((uint8_t)text[len]);
      if (len + n + sizeof(dots) > size || strnlen(text + len, n) < n)
        {
          break;
        }

      w = lv_text_get_width(text + len, n, font, space) + space;
      if (w > room)
        {
          break;
        }

      room -= w;
      len  += n;
    }

  while (len > 0 && text[len - 1] == ' ')
    {
      len--;
    }

  memcpy(out, text, len);
  strlcpy(out + len, len > 0 ? dots : "", size - len);
  return out;
}

int32_t block_cut_lines(FAR char *text, size_t size,
                        FAR const lv_font_t *font, int32_t width,
                        int32_t height)
{
  static const char dots[] = "\xe2\x80\xa6";
  lv_point_t wrapped;
  char kept[sizeof(dots)];
  size_t least = 0;
  size_t most = strlen(text);
  size_t half;
  size_t cut;

  lv_text_get_size(&wrapped, text, font, 0, 0, width, LV_TEXT_FLAG_NONE);
  if (wrapped.y <= height)
    {
      return text[0] != '\0' ? wrapped.y : 0;
    }

  /* The longest start that leaves the ellipsis its room, by halves: text
   * wrapped is measured whole each time, and a longer start is no lower
   */

  most = LV_MIN(most, size - sizeof(dots));
  while (least < most)
    {
      half = (least + most + 1) / 2;
      for (cut = half; ((uint8_t)text[cut] & 0xc0) == 0x80; cut++);
      if (cut > most)             /* Never inside a character */
        {
          most = half - 1;
          continue;
        }

      memcpy(kept, text + cut, sizeof(dots));
      memcpy(text + cut, dots, sizeof(dots));
      lv_text_get_size(&wrapped, text, font, 0, 0, width,
                       LV_TEXT_FLAG_NONE);
      memcpy(text + cut, kept, sizeof(dots));
      if (wrapped.y <= height)
        {
          least = cut;
        }
      else
        {
          most = half - 1;
        }
    }

  while (least > 0 && text[least - 1] == ' ')
    {
      least--;
    }

  memcpy(text + least, dots, sizeof(dots));
  lv_text_get_size(&wrapped, text, font, 0, 0, width, LV_TEXT_FLAG_NONE);
  return wrapped.y;
}

void block_dotted(FAR lv_layer_t *layer, FAR const lv_area_t *area,
                  int32_t y, lv_color_t ink)
{
  lv_draw_line_dsc_t dsc;

  lv_draw_line_dsc_init(&dsc);
  dsc.color      = ink;
  dsc.width      = 1;
  dsc.dash_width = 1;
  dsc.dash_gap   = 1;
  dsc.p1.x       = area->x1;
  dsc.p1.y       = y;
  dsc.p2.x       = area->x2;
  dsc.p2.y       = y;
  lv_draw_line(layer, &dsc);
}

uint16_t block_id(FAR lv_obj_t *item)
{
  return (uint16_t)(uintptr_t)lv_obj_get_user_data(item);
}

void block_marked(FAR lv_obj_t *item)
{
  lv_obj_add_flag(item, BLOCK_MARKED_FLAG);
}

void block_focus(FAR lv_obj_t *item, bool focused)
{
  FAR lv_obj_t *name;

  if (lv_obj_has_flag(item, BLOCK_MARKED_FLAG))
    {
      if (focused)
        {
          lv_obj_add_state(item, BLOCK_STATE_FOCUSED);
        }
      else
        {
          lv_obj_remove_state(item, BLOCK_STATE_FOCUSED);
        }

      lv_obj_invalidate(item);
      return;
    }

  /* A field shows its focus by its cursor (the screen's) */

  if (lv_obj_has_flag(item, BLOCK_FIELD_FLAG))
    {
      return;
    }

  theme_inverted(item, focused);
  if (lv_obj_has_flag(item, BLOCK_TEXTROW_FLAG))
    {
      /* Its box shows on the inverted row */

      lv_obj_set_style_border_color(lv_obj_get_child(item, 1),
                                    focused ? lv_color_white() :
                                    lv_color_black(), 0);
      return;
    }

  if (lv_obj_has_flag(item, BLOCK_ITEM_FLAG))
    {
      return;                     /* Its texts keep their weights */
    }

  if (lv_obj_has_flag(item, BLOCK_ROW_FLAG))
    {
      /* An app's row marked unread stays bold */

      lv_obj_set_style_text_font(block_row_title(item),
                                 focused ||
                                 lv_obj_has_state(item, LV_STATE_USER_1) ?
                                 &g_ui_text_bold : &g_ui_text, 0);
      return;
    }

  name = lv_obj_get_child(item, 1);
  if (name != NULL)
    {
      block_tile_name(name, focused);
    }
}

bool block_set_text(FAR lv_obj_t *label, FAR const char *text)
{
  if (strcmp(lv_label_get_text(label), text) == 0)
    {
      return false;
    }

  lv_label_set_text(label, text);
  return true;
}
