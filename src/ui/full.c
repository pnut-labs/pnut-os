/****************************************************************************
 * pnut-os/src/ui/full.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The system UI's own full screen of layer 5 (RFC 0037), as the canvas
 * draws an alarm ringing (Clock-Ringing) and a call on a locked phone
 * (Cat-Call-Locked): its parts, its line of the device's state, its held
 * middle softkey.  The ringing screen (ring.c) is the first to use it; a
 * call's screens are to.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>

#include <pnut/loop.h>

#include "blocks.h"
#include "describe.h"
#include "full.h"
#include "icons.h"
#include "keymap.h"
#include "text.h"
#include "theme.h"
#include "ui.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Clock-Ringing's measures: the status line, the column's sides and gap,
 * the middle softkey's box
 */

#define FULL_STATUS_H  26
#define FULL_SIDE      16
#define FULL_GAP       6
#define FULL_BOX_H     24
#define FULL_CAPS      96

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A letter's capital, of those the fonts' text holds (Latin-1, Latin
 * Extended-A), as long in UTF-8 as the letter; any other as it is (the
 * dotless i, the kra, the long s, the sharp s)
 */

static uint32_t full_upper(uint32_t cp)
{
  if (cp >= 0xe0 && cp <= 0xfe && cp != 0xf7)
    {
      return cp - 0x20;
    }

  if (cp == 0xff)
    {
      return 0x178;               /* Y with diaeresis */
    }

  /* Extended-A's pairs: capital first, then from the L with acute and
   * from the Z with acute capital second
   */

  if ((cp >= 0x100 && cp <= 0x137 && cp != 0x130 && cp != 0x131) ||
      (cp >= 0x14a && cp <= 0x177))
    {
      return cp & ~(uint32_t)1;
    }

  if ((cp >= 0x139 && cp <= 0x148) || (cp >= 0x179 && cp <= 0x17e))
    {
      return (cp & 1) != 0 ? cp : cp - 1;
    }

  return cp;
}

static FAR lv_obj_t *full_text(FAR lv_obj_t *parent,
                               FAR const lv_font_t *font, bool wrap)
{
  FAR lv_obj_t *label = lv_label_create(parent);

  theme_label(label, font);
  if (wrap)
    {
      lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
      lv_obj_set_width(label, lv_pct(100));
    }
  else
    {
      lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
      lv_obj_set_width(label, lv_pct(100));
    }

  lv_label_set_text(label, "");
  return label;
}

/* A part shown with its text, or hidden without */

static void full_part(FAR lv_obj_t *label, FAR const char *text)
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

/* A key to the screen, as a function key would send it */

static void full_send(FAR struct full_s *f, uint8_t action)
{
  uint32_t key = UI_KEY(action);

  lv_obj_send_event(f->screen->root, LV_EVENT_KEY, &key);
}

/* The middle softkey touched a second: the screen's hold */

static void full_held(FAR struct pnut_loop_s *loop,
                      FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct full_s *f = arg;

  f->hold = NULL;
  f->held = true;
  full_send(f, UI_ACT_HOLD);
}

static void full_touched(FAR lv_event_t *e)
{
  FAR struct full_s *f = lv_event_get_user_data(e);
  FAR struct pnut_loop_s *loop = f->screen->ui->module.loop;

  if (lv_event_get_code(e) == LV_EVENT_PRESSED)
    {
      f->held = false;
      if (f->hold == NULL &&
          pnut_timer_start(loop, KEYMAP_HOLD_MS, 0, full_held, f,
                           &f->hold) < 0)
        {
          f->hold = NULL;         /* No timer: a tap, never a hold */
        }

      return;
    }

  /* Let go (or slid off): sooner, a tap; after the hold, nothing */

  if (f->hold != NULL)
    {
      pnut_timer_cancel(loop, f->hold);
      f->hold = NULL;
      full_send(f, UI_ACT_SOFT_MIDDLE);
    }

  f->held = false;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void full_build(FAR struct screen_s *s, FAR struct full_s *f,
                FAR const lv_font_t *font)
{
  FAR lv_obj_t *bar;
  FAR lv_obj_t *col;

  memset(f, 0, sizeof(*f));
  f->screen = s;

  /* The status line: Focus's moon and Wi-Fi's icon; the time and the
   * battery's level
   */

  bar = lv_obj_create(s->root);
  theme_box(bar);
  lv_obj_set_pos(bar, 0, 0);
  lv_obj_set_size(bar, 240, FULL_STATUS_H);
  f->icons = lv_label_create(bar);
  theme_label(f->icons, &g_ui_icons_12);
  lv_label_set_text(f->icons, "");
  lv_obj_align(f->icons, LV_ALIGN_LEFT_MID, 12, 0);
  f->clock = lv_label_create(bar);
  theme_label(f->clock, &g_ui_mono_bold_11);
  lv_label_set_text(f->clock, "");
  lv_obj_align(f->clock, LV_ALIGN_RIGHT_MID, -12, 0);

  /* The column, in the middle of what is left above the softkeys: a tap
   * on it is the screen's FULL_TAP
   */

  col = lv_obj_create(s->root);
  theme_box(col);
  lv_obj_set_pos(col, 0, FULL_STATUS_H);
  lv_obj_set_size(col, 240, 320 - FULL_STATUS_H - BLOCK_FOOTER_H);
  lv_obj_set_style_pad_hor(col, FULL_SIDE, 0);
  lv_obj_set_style_pad_row(col, FULL_GAP, 0);
  lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START,
                        LV_FLEX_ALIGN_START);
  block_tappable(col, FULL_TAP);

  f->label = full_text(col, &g_ui_mono_bold_10, false);
  f->big   = full_text(col, font, false);
  f->line  = full_text(col, &g_ui_sans_14, false);
  f->note  = full_text(col, &g_ui_sans_12, true);
  lv_obj_set_style_text_line_space(f->note, 3, 0);
  full_status(f);
}

void full_keys(FAR struct full_s *f, FAR const char *left,
               FAR const char *middle, FAR const char *right)
{
  FAR lv_obj_t *cell;
  FAR lv_obj_t *box;
  FAR lv_obj_t *label;

  if (f->keys != NULL)
    {
      lv_obj_delete(f->keys);
    }

  /* The middle one is the screen's own: drawn as block_softkeys() draws
   * one, but held, not tapped
   */

  f->keys = block_softkeys(f->screen->root, left, "", right);
  if (middle == NULL || middle[0] == '\0')
    {
      return;
    }

  cell = block_softkey(f->keys, 1);
  lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(cell, full_touched, LV_EVENT_PRESSED, f);
  lv_obj_add_event_cb(cell, full_touched, LV_EVENT_RELEASED, f);
  lv_obj_add_event_cb(cell, full_touched, LV_EVENT_PRESS_LOST, f);

  box = lv_obj_create(cell);
  theme_box(box);
  lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_border_width(box, 2, 0);
  lv_obj_set_style_border_color(box, lv_color_black(), 0);
  lv_obj_set_style_pad_hor(box, 6, 0);
  lv_obj_set_size(box, LV_SIZE_CONTENT, FULL_BOX_H);
  lv_obj_set_style_min_width(box, 32, 0);
  lv_obj_center(box);
  label = lv_label_create(box);
  theme_label(label, &g_ui_sans_bold_12);
  lv_label_set_text(label, middle);
  lv_obj_center(label);
}

void full_set(FAR struct full_s *f, FAR const char *label,
              FAR const char *big, FAR const char *line,
              FAR const char *note)
{
  char caps[FULL_CAPS];

  full_caps(caps, sizeof(caps), label != NULL ? label : "");
  full_part(f->label, caps);
  full_part(f->big, big);
  full_part(f->line, line);
  full_part(f->note, note);
}

void full_status(FAR struct full_s *f)
{
  FAR struct ui_s *ui = f->screen->ui;
  FAR const struct ui_status_s *st = &ui->status;
  struct tm local;
  char icons[16];
  char text[32];
  size_t n;

  icons[0] = '\0';
  if (ui->notif_open && strstr(ui->notif.view.notes, UI_ICON_MOON) != NULL)
    {
      strlcat(icons, UI_ICON_MOON " ", sizeof(icons));
    }

  if (st->has_wifi && st->wifi.state == PNUT_WIFI_INFO_STATE_JOINED)
    {
      strlcat(icons, UI_ICON_WIFI, sizeof(icons));
    }

  block_set_text(f->icons, icons);

  if (st->has_time)
    {
      ui_local(ui, &local);
      n = describe_clock(&local, text, sizeof(text));
    }
  else
    {
      n = strlcpy(text, UI_T_UNKNOWN, sizeof(text));
    }

  if (n < sizeof(text))
    {
      if (st->has_battery)
        {
          snprintf(text + n, sizeof(text) - n, " %u%%%s", st->battery,
                   st->charging ? "+" : "");
        }
      else
        {
          snprintf(text + n, sizeof(text) - n, " %s", UI_T_UNKNOWN);
        }
    }

  block_set_text(f->clock, text);
  lv_obj_align(f->clock, LV_ALIGN_RIGHT_MID, -12, 0);
}

void full_leave(FAR struct full_s *f)
{
  if (f->hold != NULL)
    {
      pnut_timer_cancel(f->screen->ui->module.loop, f->hold);
      f->hold = NULL;
    }
}

FAR const char *full_clock(FAR const struct full_s *f)
{
  return lv_label_get_text(f->clock);
}

void full_caps(FAR char *out, size_t size, FAR const char *in)
{
  FAR const uint8_t *p = (FAR const uint8_t *)in;
  uint32_t cp;
  size_t len = 0;
  size_t n;
  size_t i;

  if (size == 0)
    {
      return;
    }

  while (*p != '\0')
    {
      /* A character's bytes; a stray one alone */

      n = *p < 0x80 ? 1 : (*p & 0xe0) == 0xc0 ? 2 :
          (*p & 0xf0) == 0xe0 ? 3 : (*p & 0xf8) == 0xf0 ? 4 : 1;
      for (i = 1; i < n; i++)
        {
          if ((p[i] & 0xc0) != 0x80)
            {
              n = 1;
              break;
            }
        }

      if (len + n >= size)
        {
          break;                  /* Never cut inside a character */
        }

      if (n == 1)
        {
          out[len] = *p >= 'a' && *p <= 'z' ? *p - 'a' + 'A' : *p;
        }
      else if (n == 2)
        {
          cp = full_upper(((uint32_t)(p[0] & 0x1f) << 6) | (p[1] & 0x3f));
          out[len]     = (char)(0xc0 | (cp >> 6));
          out[len + 1] = (char)(0x80 | (cp & 0x3f));
        }
      else
        {
          memcpy(&out[len], p, n);
        }

      len += n;
      p   += n;
    }

  out[len] = '\0';
}
