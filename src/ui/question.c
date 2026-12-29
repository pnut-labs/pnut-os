/****************************************************************************
 * pnut-os/src/ui/question.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The words of a question of the system's own (question.h), measured and
 * drawn: the permissions' sheets' (perm.c).  Its options, its keys and its
 * place over the screen are the options' (ui.c).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>

#include "blocks.h"
#include "question.h"
#include "theme.h"
#include "ui.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A question's words: as far from the frame as its answers' (X), a gap
 * under the heading and one between the reasons and the system's words;
 * the reasons' bullet, and how far they start after it
 */

#define QUESTION_X          6
#define QUESTION_Y          4
#define QUESTION_GAP_HEAD   2
#define QUESTION_GAP_TEXT   3
#define QUESTION_W          (UI_OPTIONS_W - 4 - 2 * QUESTION_X)
#define QUESTION_INDENT     10
#define QUESTION_BULLET     4
#define QUESTION_BULLET_Y   7

/* The list: over and under each item, to the rule; and how tall a page
 * gets, under the status bar
 */

#define QUESTION_GAP_ITEM   4
#define QUESTION_LIST_H     (320 - UI_OPTIONS_FOOT - UI_QUESTION_TOP - 4)

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A piece of a question's text, from line to end, as wide as it is drawn */

static int32_t question_width(FAR const char *line, FAR const char *end)
{
  return lv_text_get_width(line, end - line, &g_ui_text, 0);
}

/* Where a word wider than a line is broken: after as much as fits, inside
 * a label, not beside a dot or a hyphen, where a host's name would seem to
 * end.  NULL for nowhere.
 */

static FAR char *question_break(FAR char *line, FAR char *end,
                                int32_t width)
{
  FAR char *p;

  for (p = end - 1; p > line; p--)
    {
      if ((p[0] & 0xc0) != 0x80 && p[0] != '.' && p[0] != '-' &&
          *(p - 1) != '.' && *(p - 1) != '-' &&
          question_width(line, p) <= width)
        {
          return p;
        }
    }

  return NULL;
}

/* One of a question's words, drawn in head if there is one: its height */

static int32_t question_label(FAR lv_obj_t *head, FAR const char *text,
                              FAR const lv_font_t *font, int32_t x,
                              int32_t y, int32_t width)
{
  FAR lv_obj_t *label;
  lv_point_t size;

  if (head != NULL)
    {
      label = lv_label_create(head);
      theme_label(label, font);
      lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
      lv_obj_set_width(label, width);
      lv_obj_set_pos(label, x, y);
      lv_label_set_text(label, text);
    }

  lv_text_get_size(&size, text, font, 0, 0, width, LV_TEXT_FLAG_NONE);
  return size.y;
}

/* A title's width: the narrowest that takes no more lines than the whole
 * width does, so that none ends with a word alone ("for:")
 */

static int32_t question_even(FAR const char *title)
{
  int32_t width = QUESTION_W;
  lv_point_t size;
  int32_t lines;

  lv_text_get_size(&size, title, &g_ui_text_bold, 0, 0, width,
                   LV_TEXT_FLAG_NONE);
  for (lines = size.y; size.y == lines && width > QUESTION_W / 2; width -= 2)
    {
      lv_text_get_size(&size, title, &g_ui_text_bold, 0, 0, width - 2,
                       LV_TEXT_FLAG_NONE);
    }

  return size.y == lines ? width : width + 2;
}

/* The heading, in capitals, and the title under it, drawn in head if there
 * is one: where what follows starts
 */

static int32_t question_head(FAR lv_obj_t *head, FAR const char *heading,
                             FAR const char *title)
{
  FAR lv_obj_t *label;
  int32_t y = QUESTION_Y;

  if (head != NULL)
    {
      label = lv_label_create(head);
      theme_caps(label);
      lv_label_set_text(label, heading);
      lv_obj_set_pos(label, QUESTION_X, y);
    }

  y += lv_font_get_line_height(&g_ui_small) + QUESTION_GAP_HEAD;
  return y + question_label(head, title, &g_ui_text_bold, QUESTION_X, y,
                            question_even(title));
}

/* A small text at the right end, as an option's letter is */

static void question_right(FAR lv_obj_t *obj, FAR const char *text,
                           lv_align_t align, int32_t y)
{
  FAR lv_obj_t *label = lv_label_create(obj);

  theme_label(label, &g_ui_small);
  lv_label_set_text(label, text);
  lv_obj_align(label, align, -UI_OPTIONS_LETTER, y);
}

/* The line that counts what the text has no room for, its letter at its
 * end
 */

static FAR lv_obj_t *question_more(FAR lv_obj_t *head, FAR const char *text,
                                   int32_t y)
{
  static const char letter[2] =
  {
    UI_QUESTION_LIST - 'a' + 'A', '\0'
  };

  FAR lv_obj_t *line = lv_obj_create(head);
  FAR lv_obj_t *label;

  theme_box(line);
  lv_obj_set_pos(line, 0, y);
  lv_obj_set_size(line, UI_OPTIONS_W - 4,
                  lv_font_get_line_height(&g_ui_text));
  label = lv_label_create(line);
  theme_label(label, &g_ui_text);
  lv_label_set_text(label, text);
  lv_obj_align(label, LV_ALIGN_LEFT_MID, QUESTION_X, 0);
  question_right(line, letter, LV_ALIGN_RIGHT_MID, 0);
  return line;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void question_wrap(FAR char *text, size_t size, bool reason)
{
  int32_t width = QUESTION_W - (reason ? QUESTION_INDENT : 0);
  FAR char *line = text;
  FAR char *space = NULL;         /* The line's last space that fits */
  FAR char *p = text;
  FAR char *cut;

  for (; ; )
    {
      if (*p != ' ' && *p != '\n' && *p != '\0')
        {
          p++;
          continue;
        }

      /* A word's end: past the edge, the line ends at the space before it */

      if (space != NULL && question_width(line, p) > width)
        {
          *space = '\n';
          line   = space + 1;
          space  = NULL;
        }

      /* A word wider than a line, on one of its own by now: broken where
       * the line is full
       */

      if (question_width(line, p) > width)
        {
          cut = question_break(line, p, width);
          if (cut == NULL || strlen(text) + 1 >= size)
            {
              return;             /* Left for LVGL to break */
            }

          memmove(cut + 1, cut, strlen(cut) + 1);
          *cut = '\n';
          line = cut + 1;
          p    = line;
          continue;
        }

      if (*p == '\0')
        {
          return;
        }

      space = p;
      if (*p == '\n')
        {
          line  = p + 1;
          space = NULL;
        }

      p++;
    }
}

int question_lines(FAR const char *reason)
{
  lv_point_t size;

  if (reason[0] == '\0')
    {
      return 0;
    }

  lv_text_get_size(&size, reason, &g_ui_text, 0, 0,
                   QUESTION_W - QUESTION_INDENT, LV_TEXT_FLAG_NONE);
  return size.y / lv_font_get_line_height(&g_ui_text);
}

int32_t question_lay(FAR const struct ui_question_s *q, FAR lv_obj_t *head,
                     FAR lv_obj_t **more)
{
  FAR lv_obj_t *line = NULL;
  FAR lv_obj_t *bullet;
  int32_t y = question_head(head, q->heading, q->title);
  int i;

  for (i = 0; i < UI_REASONS && q->reasons[i] != NULL; i++)
    {
      if (head != NULL)
        {
          bullet = lv_obj_create(head);
          theme_box(bullet);
          lv_obj_set_style_bg_color(bullet, lv_color_black(), 0);
          lv_obj_set_style_bg_opa(bullet, LV_OPA_COVER, 0);
          lv_obj_set_pos(bullet, QUESTION_X, y + QUESTION_BULLET_Y);
          lv_obj_set_size(bullet, QUESTION_BULLET, QUESTION_BULLET);
        }

      y += question_label(head, q->reasons[i], &g_ui_text,
                          QUESTION_X + QUESTION_INDENT, y,
                          QUESTION_W - QUESTION_INDENT);
    }

  y += QUESTION_GAP_TEXT;
  y += question_label(head, q->text, &g_ui_text, QUESTION_X, y,
                      QUESTION_W);
  if (q->more != NULL)
    {
      if (head != NULL)
        {
          line = question_more(head, q->more, y);
        }

      y += lv_font_get_line_height(&g_ui_text);
    }

  if (q->after != NULL)
    {
      y += question_label(head, q->after, &g_ui_text, QUESTION_X, y,
                          QUESTION_W);
    }

  if (more != NULL)
    {
      *more = line;
    }

  return y + QUESTION_Y;
}

int32_t question_top(FAR const struct ui_question_s *q, uint8_t count)
{
  return 320 - UI_OPTIONS_FOOT -
         (2 + question_lay(q, NULL, NULL) + count * UI_OPTIONS_ROW + 2);
}

int32_t question_list(FAR const char *heading, FAR const char *title,
                      FAR const char *list, int page, FAR lv_obj_t *head,
                      FAR int *npages)
{
  FAR const char *end;
  char item[UI_TEXT_MAX + 8];     /* With its line feeds */
  char number[32];
  int32_t top = question_head(head, heading, title) + QUESTION_GAP_ITEM;
  int32_t bottom = top;
  int32_t y = top;
  int32_t h;
  size_t len;
  int n = 0;

  for (; list != NULL && *list != '\0'; list = *end != '\0' ? end + 1 : end)
    {
      end = strchr(list, '\n');
      end = end != NULL ? end : list + strlen(list);
      len = end - list < (ptrdiff_t)UI_TEXT_MAX - 1 ? (size_t)(end - list) :
                                                      UI_TEXT_MAX - 1;
      memcpy(item, list, len);
      item[len] = '\0';
      question_wrap(item, sizeof(item), false);
      h = question_label(NULL, item, &g_ui_text, 0, 0, QUESTION_W) +
          2 * QUESTION_GAP_ITEM;
      if (y > top && y + h > QUESTION_LIST_H)
        {
          n++;
          y = top;
        }

      if (n == page)
        {
          if (head != NULL)
            {
              block_rule(head, 0, y, UI_OPTIONS_W - 4, true);
              question_label(head, item, &g_ui_text, QUESTION_X,
                             y + QUESTION_GAP_ITEM, QUESTION_W);
            }

          bottom = y + h;
        }

      y += h;
    }

  /* More than a page: each as tall, which one it is, and beside that the
   * letters that turn them, as the hints of other sheets have them
   */

  if (n > 0)
    {
      bottom = QUESTION_LIST_H;
      if (head != NULL)
        {
          snprintf(number, sizeof(number), "W / S \xc2\xb7 %d/%d", page + 1,
                   n + 1);
          question_right(head, number, LV_ALIGN_TOP_RIGHT, QUESTION_Y);
        }
    }

  *npages = n + 1;
  return bottom;
}
