/****************************************************************************
 * pnut-os/src/ui/tpl_number.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Number sheet (RFC 0037, the canvas's Cat-Form-Number): a whole
 * number in a range, over the screen in the sheet's frame: NUMBER, the
 * title, the value in its box with the unit, the range (or the app's
 * hint).  Digits are typed, and letter keys type them where the keyboard
 * prints digits on them (the SIM PIN screen's); a value outside the range
 * is not set.  app.c opens it, gives it the keys, and sends value set.
 * The value sits at the box's right, as the board's; the box grows with
 * it as far as the unit lets it, and past that shows its end, the digits
 * typed, after an ellipsis that says it is cut (and after the minus of a
 * negative value, which is kept), as the sheet opens and while typing.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apptpl.h"
#include "blocks.h"
#include "input.h"
#include "keymap.h"
#include "text.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NUMBER_BOX_W  90          /* Cat-Form-Number's value box, at least */
#define NUMBER_BOX_H  36
#define NUMBER_BORDER 2
#define NUMBER_PAD    8
#define NUMBER_CUT    "\xe2\x80\xa6"   /* An ellipsis: the start cut */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The keyboard's layout, for its letters' digits; NULL: none known */

static FAR const char *number_layout(FAR struct screen_s *s)
{
  return s->ui->config.input != NULL ?
         input_layout(s->ui->config.input) : NULL;
}

/* The value's box as wide as the value, from the board's width to what
 * the row leaves beside the unit.  Past that the value is cut at its
 * start, and says so: the minus if any, an ellipsis, then as much of its
 * end as the box holds (the digits typed), one digit at least.
 */

static void number_fit(FAR struct tpl_number_s *n)
{
  FAR lv_obj_t *label = n->field.label;
  FAR lv_obj_t *frame = lv_obj_get_parent(label);
  FAR lv_obj_t *row = lv_obj_get_parent(frame);
  FAR const lv_font_t *font = lv_obj_get_style_text_font(label, 0);
  int32_t space = lv_obj_get_style_text_letter_space(label, 0);
  FAR const char *p = n->field.shown;
  FAR const char *shown = p;
  size_t len = strlen(p);
  size_t sign = p[0] == '-' ? 1 : 0;
  size_t i;
  int32_t room;
  int32_t w;

  lv_obj_update_layout(row);
  room = lv_obj_get_content_width(row) -
         lv_obj_get_style_pad_column(row, 0) -
         lv_obj_get_width(lv_obj_get_child(row, 1));
  w = lv_text_get_width(p, len, font, space) +
      2 * (NUMBER_BORDER + NUMBER_PAD);
  if (w > room)
    {
      w = room;
    }

  if (w < NUMBER_BOX_W)
    {
      w = NUMBER_BOX_W;
    }

  lv_obj_set_width(frame, w);
  lv_obj_update_layout(frame);
  room = lv_obj_get_content_width(label);

  if (lv_text_get_width(p, len, font, space) > room && len > sign + 1)
    {
      for (i = sign + 1; ; i++)
        {
          snprintf(n->cut, sizeof(n->cut), "%.*s%s%s", (int)sign, p,
                   NUMBER_CUT, p + i);
          if (i + 1 >= len ||
              lv_text_get_width(n->cut, strlen(n->cut), font, space) <=
              room)
            {
              break;
            }
        }

      shown = n->cut;
    }

  lv_label_set_text_static(label, shown);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int tpl_number_check(FAR const pnut_ui_show_request_t *in)
{
  FAR const pnut_ui_number_t *n = &in->content.number;

  return n->min <= n->max && n->value >= n->min && n->value <= n->max ?
         0 : -EINVAL;
}

void tpl_number_parts(FAR struct screen_s *s, FAR struct tpl_number_s *n,
                      FAR lv_obj_t *box,
                      FAR const pnut_ui_show_request_t *in)
{
  FAR const pnut_ui_number_t *c = &in->content.number;
  FAR char *text = s->ui->text_long;
  FAR lv_obj_t *label;
  FAR lv_obj_t *row;
  FAR lv_obj_t *frame;
  FAR const char *layout = number_layout(s);
  int len;

  memset(n, 0, sizeof(*n));
  n->min = c->min;
  n->max = c->max;
  n->field.max = TPL_NUMBER_MAX;        /* No cursor: the board has none */
  n->field.len = snprintf(n->field.text, sizeof(n->field.text), "%lld",
                          (long long)c->value);

  label = lv_label_create(box);
  theme_label(label, &g_ui_mono_bold_10);
  lv_label_set_text(label, UI_T_NUMBER_HEAD);

  label = lv_label_create(box);
  theme_label(label, &g_ui_sans_bold_16);
  lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(label, lv_pct(100));
  lv_label_set_text(label, app_text(in->title, text, UI_TEXT_LONG));

  /* The value in its box, the unit beside it */

  row = lv_obj_create(box);
  theme_box(row);
  lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(row, 8, 0);

  frame = lv_obj_create(row);
  theme_box(frame);
  lv_obj_set_size(frame, NUMBER_BOX_W, NUMBER_BOX_H);
  lv_obj_set_style_border_width(frame, NUMBER_BORDER, 0);
  lv_obj_set_style_border_color(frame, lv_color_black(), 0);
  lv_obj_set_style_pad_hor(frame, NUMBER_PAD, 0);
  n->field.label = lv_label_create(frame);
  theme_label(n->field.label, &g_ui_mono_bold_26);
  lv_label_set_long_mode(n->field.label, LV_LABEL_LONG_CLIP);
  lv_obj_set_style_text_align(n->field.label, LV_TEXT_ALIGN_RIGHT, 0);
  lv_obj_set_width(n->field.label, lv_pct(100));
  lv_obj_align(n->field.label, LV_ALIGN_LEFT_MID, 0, 0);
  block_field_show(&n->field);

  label = lv_label_create(row);
  theme_label(label, &g_ui_mono_bold_12);
  lv_label_set_text(label, app_text(c->unit, s->ui->texts[0],
                                    UI_TEXT_MAX));
  number_fit(n);

  /* The app's hint, or the range, and how the keyboard types digits */

  if (c->hint[0] != '\0')
    {
      app_text(c->hint, text, UI_TEXT_LONG);
    }
  else
    {
      len = snprintf(text, UI_TEXT_LONG, UI_T_NUMBER_RANGE,
                     (long long)c->min, (long long)c->max);
      if (len > 0 && len < UI_TEXT_LONG &&
          keymap_digit(layout, 'w') == '1')
        {
          snprintf(text + len, UI_TEXT_LONG - len, "%s%s", UI_DOT,
                   UI_T_LETTERS_TYPE);
        }
    }

  label = lv_label_create(box);
  theme_label(label, &g_ui_sans_12);
  lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(label, lv_pct(100));
  lv_label_set_text(label, text);
}

bool tpl_number_key(FAR struct screen_s *s, FAR struct tpl_number_s *n,
                    uint8_t action, uint32_t ch)
{
  uint32_t digit;

  if (action == UI_ACT_DELETE)
    {
      block_field_key(&n->field, action, 0);
      number_fit(n);
      return true;
    }

  if (action != UI_ACT_CHAR)
    {
      return false;
    }

  digit = ch >= '0' && ch <= '9' ? ch : keymap_digit(number_layout(s), ch);
  if (digit != 0 ||
      (ch == '-' && n->field.len == 0 && n->min < 0))
    {
      block_field_key(&n->field, UI_ACT_CHAR, digit != 0 ? digit : '-');
      number_fit(n);
    }

  return true;                    /* Other letters: nothing, still taken */
}

bool tpl_number_value(FAR const struct tpl_number_s *n,
                      FAR int64_t *value)
{
  FAR char *end;
  long long v;

  if (n->field.len == 0)
    {
      return false;
    }

  /* Past what a whole number holds, strtoll gives its end: out of any
   * range, as the one typed is
   */

  errno = 0;
  v = strtoll(n->field.text, &end, 10);
  if (*end != '\0' || errno == ERANGE || v < n->min || v > n->max)
    {
      return false;
    }

  *value = v;
  return true;
}
