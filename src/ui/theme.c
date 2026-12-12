/****************************************************************************
 * pnut-os/src/ui/theme.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The theme built in: the owner's canvas ("E-ink Softkey Phone") at 1 bit.
 * Its fonts and icons are made at build time; here are the rules every
 * block follows (theme.h).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "text.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The fonts, made in build/ui from the Makefile's UI_FONTS: the Pnut
 * faces, and each pack's text and large
 */

#define THEME_FONT(name)  extern const lv_font_t g_ui_##name

/****************************************************************************
 * Private Data
 ****************************************************************************/

THEME_FONT(pnut_text);
THEME_FONT(pnut_text_bold);
THEME_FONT(pnut_large);
THEME_FONT(pnut_large_bold);
THEME_FONT(pnut_small);
THEME_FONT(pnut_num_s);
THEME_FONT(pnut_num_m);
THEME_FONT(pnut_num_l);
THEME_FONT(pnut_big);
THEME_FONT(dinish_text);
THEME_FONT(dinish_text_bold);
THEME_FONT(dinish_large);
THEME_FONT(dinish_large_bold);
THEME_FONT(ttyp0_text);
THEME_FONT(ttyp0_text_bold);

/* The marks' icons, falling back to the text's own fallback: the text
 * (theme.h's marks font) falls back to them
 */

static lv_font_t g_theme_marks_icons;

/****************************************************************************
 * Public Data
 ****************************************************************************/

uint32_t g_ui_event_block;
lv_font_t g_ui_text_marks;

/* The packs, Settings › Font's rows: what each role is drawn in */

const struct theme_pack_s g_theme_packs[THEME_PACKS] =
{
  {
    "pnutpixel", "Pnut Pixel", UI_T_FONT_ABOUT_PNUT,
    &g_ui_pnut_text, &g_ui_pnut_text_bold,
    &g_ui_pnut_large, &g_ui_pnut_large_bold,
    &g_ui_pnut_small,
    &g_ui_pnut_num_s, &g_ui_pnut_num_m, &g_ui_pnut_num_l,
    &g_ui_pnut_big
  },
  {
    "dinish", "DINish Condensed", UI_T_FONT_ABOUT_DINISH,
    &g_ui_dinish_text, &g_ui_dinish_text_bold,
    &g_ui_dinish_large, &g_ui_dinish_large_bold,
    &g_ui_pnut_small,
    &g_ui_pnut_num_s, &g_ui_pnut_num_m, &g_ui_pnut_num_l,
    &g_ui_pnut_big
  },
  {
    "ttyp0", "ttyp0", UI_T_FONT_ABOUT_TTYP0,
    &g_ui_ttyp0_text, &g_ui_ttyp0_text_bold,
    &g_ui_pnut_large, &g_ui_pnut_large_bold,
    &g_ui_pnut_small,
    &g_ui_pnut_num_s, &g_ui_pnut_num_m, &g_ui_pnut_num_l,
    &g_ui_pnut_big
  }
};

FAR const struct theme_pack_s *g_theme_pack = &g_theme_packs[0];

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int theme_pack_load(FAR const char *path)
{
  char id[THEME_PACK_MAX + 1];
  FAR FILE *f;
  size_t n;
  int i;

  if (path == NULL || (f = fopen(path, "r")) == NULL)
    {
      return 0;
    }

  n = fread(id, 1, sizeof(id) - 1, f);
  fclose(f);
  id[n] = '\0';
  id[strcspn(id, "\n")] = '\0';
  for (i = 0; i < THEME_PACKS; i++)
    {
      if (strcmp(id, g_theme_packs[i].id) == 0)
        {
          return i;
        }
    }

  return 0;
}

int theme_pack_save(FAR const char *path, FAR const char *id)
{
  char tmp[PATH_MAX];
  char dir[PATH_MAX];
  FAR char *slash;
  FAR FILE *f;
  bool failed;
  int i;

  for (i = 0; i < THEME_PACKS; i++)
    {
      if (strcmp(id, g_theme_packs[i].id) == 0)
        {
          break;
        }
    }

  if (i == THEME_PACKS || path == NULL)
    {
      return -EINVAL;
    }

  if (snprintf(tmp, sizeof(tmp), "%s.new", path) >= (int)sizeof(tmp))
    {
      return -ENAMETOOLONG;
    }

  strlcpy(dir, path, sizeof(dir));
  slash = strrchr(dir, '/');
  if (slash != NULL && slash != dir)
    {
      *slash = '\0';
      if (mkdir(dir, 0755) < 0 && errno != EEXIST)
        {
          return -errno;
        }
    }

  f = fopen(tmp, "w");
  if (f == NULL)
    {
      return -errno;
    }

  failed = fprintf(f, "%s\n", id) < 0;
  if (fclose(f) != 0 || failed)
    {
      unlink(tmp);
      return -EIO;
    }

  return rename(tmp, path) < 0 ? -errno : 0;
}

void theme_pack_use(int index)
{
  g_theme_pack = &g_theme_packs[index >= 0 && index < THEME_PACKS ?
                                index : 0];
}

void theme_init(void)
{
  g_ui_event_block = lv_event_register_id();

  /* The text, then the icons, then what the text falls back to: one
   * chain, LVGL's
   */

  g_theme_marks_icons = g_ui_icons_11;
  g_theme_marks_icons.fallback = g_ui_text.fallback;
  g_ui_text_marks = g_ui_text;
  g_ui_text_marks.fallback = &g_theme_marks_icons;
}

void theme_screen(FAR lv_obj_t *scr)
{
  lv_obj_set_style_bg_color(scr, lv_color_white(), 0);
  lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
  lv_obj_set_style_text_color(scr, lv_color_black(), 0);
  lv_obj_set_style_pad_all(scr, 0, 0);
  lv_obj_set_style_border_width(scr, 0, 0);
  lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
}

void theme_box(FAR lv_obj_t *obj)
{
  lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, 0);
  lv_obj_set_style_pad_all(obj, 0, 0);
  lv_obj_set_style_border_width(obj, 0, 0);
  lv_obj_set_style_radius(obj, 0, 0);
  lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
}

void theme_label(FAR lv_obj_t *label, FAR const lv_font_t *font)
{
  lv_obj_set_style_text_font(label, font, 0);
  lv_obj_remove_flag(label, LV_OBJ_FLAG_CLICKABLE);
}

void theme_caps(FAR lv_obj_t *label)
{
  theme_label(label, &g_ui_small);
  lv_obj_set_style_text_letter_space(label, THEME_CAPS_SPACE, 0);
}

void theme_inverted(FAR lv_obj_t *obj, bool inverted)
{
  lv_obj_set_style_bg_color(obj, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(obj, inverted ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
  lv_obj_set_style_text_color(obj, inverted ? lv_color_white() :
                                            lv_color_black(), 0);
}
