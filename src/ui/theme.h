/****************************************************************************
 * pnut-os/src/ui/theme.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_UI_THEME_H
#define __PNUT_OS_UI_THEME_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <lvgl/lvgl.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Public Data
 ****************************************************************************/

/* The theme built in: the owner's canvas ("E-ink Softkey Phone") at 1 bit,
 * in its type, the Pnut fonts.  Its fonts and its icons are made at build
 * time (tools/mkfont.py, tools/mkicons.py) in build/ui: the icons' names
 * are in icons.h there.
 */

/* A font pack (Settings › Font, Proto-Settings-Font): a font for each of
 * the boards' roles.  Each line is its font's whole cell, which a label
 * clips to.  Pnut Pixel, the owner's, is the default; DINish Condensed and
 * ttyp0 change the text and large, what they lack drawn by the Pnut face
 * of the role (each font's fallback); Small, the Numerals and big are
 * Pnut's in every pack.  The pack in use is chosen once, at the start,
 * before theme_init(), so a screen's fonts never change under it.
 */

#define THEME_PACKS     3
#define THEME_PACK_MAX  16        /* An id's room, its NUL too */

struct theme_pack_s
{
  FAR const char *id;             /* "dinish": what the choice's file holds */
  FAR const char *name;           /* "DINish Condensed": never translated */
  FAR const char *about;          /* Settings › Font's line on it, N_() */

  /* The text, 13 px, on a line of 16 in every pack (Pnut Pixel's): a
   * title, bold; a row's title and detail; a softkey, bold
   */

  FAR const lv_font_t *text;
  FAR const lv_font_t *text_bold;

  /* 16 px, on a line of 20 in every pack (Pnut Large's): a result
   * shrunk to fit, a grid's cell
   */

  FAR const lv_font_t *large;
  FAR const lv_font_t *large_bold;

  /* Pnut Small, 10 px (its line 13): the status bar, a header's tag, a
   * heading in capitals (THEME_CAPS_SPACE), a row's meta, a key's letter
   */

  FAR const lv_font_t *small;

  /* The Numerals, the characters of a clock, a PIN's dots and a number
   * alone: 19 px, a PIN's dots and a dialled number; 32, Home's clock and
   * the time picker; 55, an alarm ringing
   */

  FAR const lv_font_t *num_s;
  FAR const lv_font_t *num_m;
  FAR const lv_font_t *num_l;

  /* Pnut Pixel Bold doubled, 26 px (its line 32): a big name, a result, a
   * typed number, the time picker's colon
   */

  FAR const lv_font_t *big;
};

extern const struct theme_pack_s g_theme_packs[THEME_PACKS];
extern FAR const struct theme_pack_s *g_theme_pack;   /* The one in use */

/* The fonts, the pack's in use: each screen names them by their role */

#define g_ui_text        (*g_theme_pack->text)
#define g_ui_text_bold   (*g_theme_pack->text_bold)
#define g_ui_large       (*g_theme_pack->large)
#define g_ui_large_bold  (*g_theme_pack->large_bold)
#define g_ui_small       (*g_theme_pack->small)
#define g_ui_num_s       (*g_theme_pack->num_s)
#define g_ui_num_m       (*g_theme_pack->num_m)
#define g_ui_num_l       (*g_theme_pack->num_l)
#define g_ui_big         (*g_theme_pack->big)

/* A heading in capitals, Small, its letters this far apart (Cat-Detail's
 * labels, theme_caps())
 */

#define THEME_CAPS_SPACE  1

extern const lv_font_t g_ui_icons_11;
extern const lv_font_t g_ui_icons_12;
extern const lv_font_t g_ui_icons_14;
extern const lv_font_t g_ui_icons_16;
extern const lv_font_t g_ui_icons_18;
extern const lv_font_t g_ui_icons_20;
extern const lv_font_t g_ui_icons_44;     /* A headline's (RFC 0037) */

/* The text with the icons' glyphs of icons 11: a detail with a mark in its
 * text (a private notification's lock); theme_init() makes it
 */

extern lv_font_t g_ui_text_marks;

/* The event a block sends its screen when tapped: its id, as the event's
 * parameter (theme_init() registers it)
 */

extern uint32_t g_ui_event_block;

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The pack the file at path names: its index in g_theme_packs; 0 (Pnut
 * Pixel) when path is NULL, the file is missing or unreadable, or
 * names no pack
 */

int theme_pack_load(FAR const char *path);

/* The pack with this id written to path (beside it, then renamed over
 * it; its folder made if missing): 0, or a negated errno (-EINVAL for an
 * id no pack has)
 */

int theme_pack_save(FAR const char *path, FAR const char *id);

/* The pack in use from now on: before theme_init(), never after (tests
 * put it back between cases, theme_init() again); an index out of range,
 * Pnut Pixel
 */

void theme_pack_use(int index);

/* The canvas's colours at 1 bit: #EEEDE8 white, #161616 black; text the
 * canvas greys (#4A4A48) black; the light grey (#B4B3AE) as dotted
 * hairlines and outlined fills; no text on grey.  Once, after lv_init()
 * and theme_pack_use().
 */

void theme_init(void);

/* A screen: white, its text black, not scrolled, no padding */

void theme_screen(FAR lv_obj_t *scr);

/* A plain box: transparent, no border, padding, scrolling or taps */

void theme_box(FAR lv_obj_t *obj);

/* A label in a font, its colour its parent's */

void theme_label(FAR lv_obj_t *label, FAR const lv_font_t *font);

/* A label of a heading in capitals: Small, its letters THEME_CAPS_SPACE
 * apart
 */

void theme_caps(FAR lv_obj_t *label);

/* Inverted, or not: the current item (black, its text white) */

void theme_inverted(FAR lv_obj_t *obj, bool inverted);

#endif /* __PNUT_OS_UI_THEME_H */
