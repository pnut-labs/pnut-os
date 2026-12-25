/****************************************************************************
 * pnut-os/src/ui/blocks.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_UI_BLOCKS_H
#define __PNUT_OS_UI_BLOCKS_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include <lvgl/lvgl.h>

#include <pnut/compiler.h>

#include "status.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The canvas's geometry, 240 x 320 */

#define BLOCK_HEADER_H   44
#define BLOCK_FOOTER_H   32
#define BLOCK_PAGES_H    30
#define BLOCK_ROW_H      40
#define BLOCK_TILE_W     76       /* A tile's, and its name's at most */
#define BLOCK_TILE_TEXT_W (BLOCK_TILE_W - 4)
#define BLOCK_HEADING_H  20
#define BLOCK_LEAD_W     24      /* A row's lead: an icon, or initials */

/* A text field's text, at most, and as shown (a password's dots) */

#define BLOCK_FIELD_MAX    64
#define BLOCK_FIELD_SHOWN  (BLOCK_FIELD_MAX * 3 + 2)

/* The ids of the blocks a screen does not number itself */

#define BLOCK_ID_PAGE_PREV  0xff01
#define BLOCK_ID_PAGE_NEXT  0xff02
#define BLOCK_ID_VIEWS      0xff03    /* The header's title, with views */

/* An app row's lead tapped, a box (block_app_row_box()): this, or'ed with
 * the row's id
 */

#define BLOCK_ID_LEAD       0x4000

/* A level's bar, or a chart's plot, tapped (block_halves()): on its left
 * half this, on its right half the other, or'ed with the row's id
 */

#define BLOCK_ID_LESS       0x1000
#define BLOCK_ID_MORE       0x2000

/* A level's steps, at most */

#define BLOCK_LEVEL_MAX     20

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* The header's parts with text, for block_header_text() */

enum block_header_part_e
{
  BLOCK_HEADER_TIME = 0,
  BLOCK_HEADER_BATTERY,
  BLOCK_HEADER_TITLE,
  BLOCK_HEADER_PAGE,
  BLOCK_HEADER_ICON,
  BLOCK_HEADER_NOTES,             /* The indicator: apps' icons, moon */
  BLOCK_HEADER_BANNER,            /* "Sender: text", or "" when none */
  BLOCK_HEADER_VIEWS,             /* The title's mark ▾, or "" */
  BLOCK_HEADER_TITLE_CUT          /* The title as drawn */
};

struct notif_view_s;

/* A one-line text field: its text in a fixed buffer, shown as a label of
 * that buffer (LVGL keeps no copy), wiped when done.  max: the most
 * characters; masked: shown as dots; digits: only digits taken; focused:
 * the end typed kept in sight.
 */

struct block_field_s
{
  char text[BLOCK_FIELD_MAX + 1];
  char shown[BLOCK_FIELD_SHOWN];
  uint8_t len;
  uint8_t max;
  bool masked;
  bool digits;
  bool focused;                   /* Shows where typing goes */
  FAR lv_obj_t *label;
};

/* A composer's field (Cat-Conversation): UTF-8 text in the caller's
 * buffer, up to max bytes; its frame and its label; the placeholder shown
 * when empty and not focused, the caret when focused, the end of a text
 * too long for the frame
 */

struct block_text_s
{
  FAR char *text;
  size_t size;                    /* The buffer's */
  size_t max;                     /* Bytes taken at most, < size */
  size_t len;
  FAR const char *placeholder;
  bool focused;
  FAR lv_obj_t *box;
  FAR lv_obj_t *label;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The system UI's building blocks (RFC 0019), as the owner's canvas draws
 * them.  A screen is a tree of them; a block a screen numbers carries its
 * id, and a tap on it sends the screen g_ui_event_block with the id.  The
 * softkeys send their keys instead, as the function keys would.
 */

/* The header: the signal and battery meters, Wi-Fi's icon, the time and
 * the battery's level, an icon (or NULL) and a title, the page.  Before
 * the state is known its parts show "—" and nothing lit.
 */

FAR lv_obj_t *block_header(FAR lv_obj_t *scr, FAR const char *icon,
                           FAR const char *title);
void block_header_status(FAR lv_obj_t *header,
                         FAR const struct ui_status_s *st,
                         FAR const struct tm *local);
void block_header_title(FAR lv_obj_t *header, FAR const char *title);
void block_header_icon(FAR lv_obj_t *header, FAR const char *icon);
void block_header_page(FAR lv_obj_t *header, uint16_t page,
                       uint16_t npages);    /* Shown from two pages */

/* ... or, in the page's place, what a template puts there (a Month's
 * year)
 */

void block_header_page_text(FAR lv_obj_t *header, FAR const char *text);

/* The header's tag, a few words, before the page: "tag · 1/2".  With a
 * time after its words: too wide, the words are cut, never the time nor
 * the page.  The title is cut to the room both leave it.
 */

void block_header_tag(FAR lv_obj_t *header, FAR const char *text);
void block_header_tag_at(FAR lv_obj_t *header, FAR const char *text,
                         FAR const char *time);

/* The screen's views (Cat-Chrome): the title marked ▾, and a tap on it
 * the screen's, BLOCK_ID_VIEWS (the rest of the header's stays the
 * centre's, and the banner's over it); or not
 */

void block_header_views(FAR lv_obj_t *header, bool on);

/* The header's state, for tests: a part's text (the title's whole, or as
 * drawn, cut to its room), a meter's lit steps (the battery's or the
 * signal's), whether Wi-Fi's icon shows
 */

FAR const char *block_header_text(FAR lv_obj_t *header, int part);

/* The notifications in the header (Cat-Notify): the indicator after
 * Wi-Fi's icon, and the banner over the title row while there is one
 */

void block_header_notes(FAR lv_obj_t *header,
                        FAR const struct notif_view_s *view);
uint8_t block_header_lit(FAR lv_obj_t *header, bool battery);
bool block_header_wifi(FAR lv_obj_t *header);

/* The softkeys, at the screen's foot: the options (or another action),
 * the primary action (text, or an icon from icons.h), back (or another).
 * An empty one is blank and takes no tap.
 */

FAR lv_obj_t *block_softkeys(FAR lv_obj_t *scr, FAR const char *left,
                             FAR const char *middle,
                             FAR const char *right);
FAR lv_obj_t *block_softkey(FAR lv_obj_t *keys, int i);

/* A grid's pages, above the softkeys: the arrows, a dot for each page,
 * the page's number
 */

FAR lv_obj_t *block_pages(FAR lv_obj_t *scr, uint16_t page,
                          uint16_t npages);

/* A tile of a grid: an icon over a name */

FAR lv_obj_t *block_tile(FAR lv_obj_t *parent, uint16_t id,
                         FAR const char *icon, FAR const char *name);

/* A shortcut: an icon alone (Home's) */

FAR lv_obj_t *block_shortcut(FAR lv_obj_t *parent, uint16_t id,
                             FAR const char *icon);

/* A row of a list, 40 px: an icon (or NULL), a title, a detail (or
 * NULL) under it, cut to one line each; a value at the right
 */

FAR lv_obj_t *block_row(FAR lv_obj_t *parent, uint16_t id,
                        FAR const char *icon, FAR const char *title,
                        FAR const char *detail);
void block_row_set(FAR lv_obj_t *row, FAR const char *title,
                   FAR const char *detail);
void block_row_set_value(FAR lv_obj_t *row, FAR const char *value);
void block_row_chevron(FAR lv_obj_t *row);  /* The value: an arrow */

/* The title's and the detail's fonts, in place of the text (Settings ›
 * Font: the title bold for the pack in use, the detail in Small);
 * focused, the row is inverted only, its texts keeping these
 */

void block_row_fonts(FAR lv_obj_t *row, FAR const lv_font_t *title,
                     FAR const lv_font_t *detail);

/* A line under the detail in its own font, the row made as high as its
 * lines need (Settings › Font's sample, Proto-Settings-Font)
 */

void block_row_sample(FAR lv_obj_t *row, FAR const lv_font_t *font,
                      FAR const char *text);

FAR lv_obj_t *block_row_title(FAR lv_obj_t *row);
FAR const char *block_row_value(FAR lv_obj_t *row);

/* A row of an app's list (Cat-Rows), 40 px: its lead, an icon's glyph
 * (18 px) or up to two initials (Small, no frame); the title, bold while
 * unread or focused; the detail under it; the value at the right in the
 * meta's Small (a time, a count); a trailer.  A part without text
 * takes no room.  Child 0 is the lead, 2 the value, 3 the trailer.
 */

enum block_trailer_e
{
  BLOCK_TRAILER_NONE = 0,
  BLOCK_TRAILER_CHEVRON,
  BLOCK_TRAILER_ON,
  BLOCK_TRAILER_OFF,
  BLOCK_TRAILER_IN,               /* Arrows in and out (Phone-Recent) */
  BLOCK_TRAILER_OUT
};

FAR lv_obj_t *block_app_row(FAR lv_obj_t *parent, uint16_t id);
void block_app_row_set(FAR lv_obj_t *row, FAR const char *lead,
                       bool initials, FAR const char *title,
                       FAR const char *detail, FAR const char *value,
                       bool unread, int trailer);

/* An app row's lead a box (Rem-Today), empty or ticked, tapped apart from
 * the row (BLOCK_ID_LEAD); or no box, the lead as block_app_row_set() set
 * it: after it
 */

enum block_box_e
{
  BLOCK_BOX_NONE = 0,
  BLOCK_BOX_EMPTY,
  BLOCK_BOX_TICKED
};

void block_app_row_box(FAR lv_obj_t *row, int box);

/* A switch: a row whose value says On or Off */

FAR lv_obj_t *block_switch_row(FAR lv_obj_t *parent, uint16_t id,
                               FAR const char *title, bool on);
void block_switch_set(FAR lv_obj_t *row, bool on);

/* A list's heading, 20 px, in capitals; and a row that only tells: a
 * label in capitals over a value
 */

FAR lv_obj_t *block_heading(FAR lv_obj_t *parent, FAR const char *text);
void block_heading_set(FAR lv_obj_t *heading, FAR const char *text);
FAR lv_obj_t *block_info(FAR lv_obj_t *parent, FAR const char *label,
                         FAR const char *value);
void block_info_label(FAR lv_obj_t *info, FAR const char *label);
void block_info_set(FAR lv_obj_t *info, FAR const char *value);

/* An item of an app's detail (Cat-Detail), 40 px: a label in capitals
 * over a value, an icon of the set at the right or NULL; it takes the
 * focus and a tap when numbered (id not 0)
 */

FAR lv_obj_t *block_item(FAR lv_obj_t *parent, uint16_t id,
                         FAR const char *label, FAR const char *value,
                         FAR const char *icon);

/* A headline of an app's detail (UiHeadline), BLOCK_HEADLINE_H high
 * whatever it holds: an icon's glyph (44 px) or NULL, a large value, a bold
 * line under it, and BLOCK_HEADLINE_LINES lines of text, each cut to one
 * line; an empty part leaves its room, but the icon's, which the texts
 * take.  The value is in the largest font that draws all of it whole: the
 * Numerals M, big, large's bold, the text's bold, cut in the last.  It
 * takes no focus.  Made empty, then set, and set again in place, all of it
 * or its value alone: drawn only where it changed.
 */

#define BLOCK_HEADLINE_H      100
#define BLOCK_HEADLINE_LINES  3

FAR lv_obj_t *block_headline(FAR lv_obj_t *parent);
void block_headline_set(FAR lv_obj_t *head, FAR const char *icon,
                        FAR const char *value, FAR const char *bold,
                        FAR const char * const *lines);
void block_headline_value(FAR lv_obj_t *head, FAR const char *value);

/* A level of an app's detail (UiLevel), 40 px: a label in capitals over a
 * bar of max steps (1 to BLOCK_LEVEL_MAX), value of them filled, and the
 * value's number at its right; drawn in the row's ink, so that the focus
 * inverts it.  Numbered (id not 0), it takes the focus and a tap, a tap on
 * its bar's halves apart (BLOCK_ID_LESS, BLOCK_ID_MORE).  Set: its label
 * (NULL: kept), value and max, drawn again only where they changed.
 */

FAR lv_obj_t *block_level(FAR lv_obj_t *parent, uint16_t id,
                          FAR const char *label, uint8_t value,
                          uint8_t max);
void block_level_set(FAR lv_obj_t *row, FAR const char *label,
                     uint8_t value, uint8_t max);

/* A text field's row: its title, the text in a box */

FAR lv_obj_t *block_field(FAR lv_obj_t *parent, uint16_t id,
                          FAR const char *title,
                          FAR struct block_field_s *f);

/* A Form's text row (Cat-Form): its title, its text in a box, shown as it
 * is; focused, it inverts like a row (a field's focus is its cursor).  Its
 * box's label, for a field typed over it.
 */

FAR lv_obj_t *block_form_text(FAR lv_obj_t *parent, uint16_t id,
                              FAR const char *title, FAR const char *text);
FAR lv_obj_t *block_form_text_label(FAR lv_obj_t *row);

/* Any object tapped as a block of an id: its screen is told */

void block_tappable(FAR lv_obj_t *obj, uint16_t id);

/* ... its halves told apart: the id with BLOCK_ID_LESS or BLOCK_ID_MORE */

void block_halves(FAR lv_obj_t *obj, uint16_t id);

/* A row's height other than 40 px, its rule moved to its foot
 * (Cat-Choice's 52 px)
 */

void block_row_height(FAR lv_obj_t *row, int32_t h);

/* A row whose texts keep their weights when it is focused: inverted only
 * (Cat-Form's rows)
 */

void block_keep_weights(FAR lv_obj_t *row);

/* A row's value at the right, an arrow after it (Cat-Form: a value that
 * opens a picker)
 */

void block_row_more(FAR lv_obj_t *row, FAR const char *value);

/* A key typed into the field: a character, Delete (the last character,
 * nothing in an empty field, and still taken: never Back).  Whether it was
 * the field's.
 */

bool block_field_key(FAR struct block_field_s *f, uint8_t action,
                     uint32_t ch);
void block_field_show(FAR struct block_field_s *f);
FAR const char *block_field_shown(FAR struct block_field_s *f);
void block_field_wipe(FAR struct block_field_s *f);

/* The end of what the field shows that its label's width holds, as a text
 * field scrolls: from the first whole character after which the rest
 * fits; all of it when it fits, or before the label has its width.  A
 * focused field shows it.
 */

FAR const char *block_field_end(FAR struct block_field_s *f);

/* A composer's field in parent, over buf (size bytes, emptied), taking
 * max bytes; its frame
 */

FAR lv_obj_t *block_text(FAR lv_obj_t *parent, FAR struct block_text_s *t,
                         FAR char *buf, size_t size, size_t max,
                         FAR const char *placeholder);

/* A key typed into it: a character, as UTF-8 (refused whole when it does
 * not fit), Delete (the last character, nothing when empty, and still
 * taken).  Whether it was the field's.
 */

bool block_text_key(FAR struct block_text_s *t, uint8_t action, uint32_t ch);

/* Its text replaced (cut at max bytes on a character's start); typing
 * goes to it, or not
 */

void block_text_set(FAR struct block_text_s *t, FAR const char *text);
void block_text_focus(FAR struct block_text_s *t, bool focused);

/* A rule: 2 px black, or a dotted hairline (the canvas's light grey) */

FAR lv_obj_t *block_rule(FAR lv_obj_t *parent, int32_t x, int32_t y,
                         int32_t w, bool dotted);

/* ... a dotted one drawn by an object that draws itself: across an area,
 * at y
 */

void block_dotted(FAR lv_layer_t *layer, FAR const lv_area_t *area,
                  int32_t y, lv_color_t ink);

uint16_t block_id(FAR lv_obj_t *item);

/* Text as wide as room in a font, its letters space apart, into out of
 * size bytes: whole, or cut after a character, an ellipsis after it; ""
 * where not even that has room.  out is returned.
 */

FAR const char *block_cut(FAR const char *text, FAR const lv_font_t *font,
                          int32_t space, int32_t room, FAR char *out,
                          size_t size);

/* Text wrapped to width in a font, in place in its buffer of size bytes:
 * whole if its lines are height at most, or cut, an ellipsis after what is
 * left.  The height its lines take.
 */

int32_t block_cut_lines(FAR char *text, size_t size,
                        FAR const lv_font_t *font, int32_t width,
                        int32_t height);

/* The current item: inverted, its name bold; one that shows it itself
 * (block_marked(): a chart, by a frame) only has this state, and is drawn
 * again
 */

#define BLOCK_STATE_FOCUSED  LV_STATE_USER_2

void block_marked(FAR lv_obj_t *item);
void block_focus(FAR lv_obj_t *item, bool focused);

/* A label's text, changed only if it differs: the same text again draws
 * nothing.  Whether it changed.
 */

bool block_set_text(FAR lv_obj_t *label, FAR const char *text);

#endif /* __PNUT_OS_UI_BLOCKS_H */
