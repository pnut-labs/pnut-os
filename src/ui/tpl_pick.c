/****************************************************************************
 * pnut-os/src/ui/tpl_pick.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The pickers drawn over the whole screen, as their boards are (RFC 0037:
 * sheets; ruling 2 of the step 3 plan): Time (Cat-Time), the hours and
 * the minutes in large boxes, the one changed inverted; Date (Cat-Date,
 * Cat-Date-Month, Cat-Date-Year), a month's days, a year's months, twelve
 * years.  app.c opens them
 * over the app's screen with the header's title and icon their own, gives
 * them the keys, and sends what is set.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "apptpl.h"
#include "blocks.h"
#include "describe.h"
#include "icons.h"
#include "keymap.h"
#include "text.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define TIME_BOX_W  68            /* Cat-Time's boxes */
#define TIME_BOX_H  56

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const uint8_t g_time_max[2] =
{
  24, 60
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The parts as they are: their digits, the one changed inverted */

static void time_show(FAR struct tpl_time_s *t)
{
  int i;

  for (i = 0; i < 2; i++)
    {
      lv_label_set_text_fmt(t->labels[i], "%02u", t->value[i]);
      lv_obj_set_style_bg_opa(t->boxes[i], i == t->part ? LV_OPA_COVER :
                                           LV_OPA_TRANSP, 0);
      lv_obj_set_style_text_color(t->boxes[i], i == t->part ?
                                  lv_color_white() : lv_color_black(), 0);
    }
}

static FAR lv_obj_t *time_box(FAR struct tpl_time_s *t, FAR lv_obj_t *row,
                              int i)
{
  t->boxes[i] = lv_obj_create(row);
  theme_box(t->boxes[i]);
  lv_obj_set_size(t->boxes[i], TIME_BOX_W, TIME_BOX_H);
  lv_obj_set_style_border_width(t->boxes[i], 2, 0);
  lv_obj_set_style_border_color(t->boxes[i], lv_color_black(), 0);
  lv_obj_set_style_bg_color(t->boxes[i], lv_color_black(), 0);
  t->labels[i] = lv_label_create(t->boxes[i]);
  theme_label(t->labels[i], &g_ui_num_m);
  lv_obj_center(t->labels[i]);
  return t->boxes[i];
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int tpl_time_check(FAR const pnut_ui_show_request_t *in)
{
  return in->content.time.minutes < 24 * 60 ? 0 : -EINVAL;
}

void tpl_time_parts(FAR struct screen_s *s, FAR struct tpl_time_s *t,
                    FAR lv_obj_t *area,
                    FAR const pnut_ui_show_request_t *in)
{
  FAR lv_obj_t *row;
  FAR lv_obj_t *label;

  memset(t, 0, sizeof(*t));
  t->value[0] = in->content.time.minutes / 60;
  t->value[1] = in->content.time.minutes % 60;

  lv_obj_set_flex_flow(area, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(area, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_row(area, 14, 0);

  row = lv_obj_create(area);
  theme_box(row);
  lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(row, 8, 0);
  time_box(t, row, 0);
  label = lv_label_create(row);
  theme_label(label, &g_ui_big);
  lv_label_set_text(label, ":");
  time_box(t, row, 1);

  label = lv_label_create(area);
  theme_label(label, &g_ui_small);
  lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
  lv_label_set_text(label, UI_T_TIME_HINT);

  time_show(t);
}

bool tpl_time_key(FAR struct tpl_time_s *t, uint8_t action, uint32_t ch)
{
  uint8_t max = g_time_max[t->part];
  uint8_t *v = &t->value[t->part];
  unsigned int d;

  switch (action)
    {
      case UI_ACT_UP:
      case UI_ACT_DOWN:
        *v = (uint8_t)((*v + (action == UI_ACT_UP ? 1 : max - 1)) % max);
        t->typed = false;
        break;

      case UI_ACT_LEFT:
      case UI_ACT_RIGHT:
        t->part  = action == UI_ACT_RIGHT;
        t->typed = false;
        break;

      case UI_ACT_CHAR:
        if (ch < '0' || ch > '9')
          {
            return true;
          }

        /* Two digits fill a part, the hours moving on to the minutes; a
         * digit no second one can follow (an hour of 3 to 9, minutes of 6
         * to 9) fills it alone; a digit that would pass the part's end
         * begins it again
         */

        d = ch - '0';
        if (t->typed && *v * 10 + d < max)
          {
            *v = (uint8_t)(*v * 10 + d);
            t->typed = false;
            t->part  = 1;
          }
        else if (d * 10 >= max)
          {
            *v = (uint8_t)d;
            t->typed = false;
            t->part  = 1;
          }
        else
          {
            *v = (uint8_t)d;
            t->typed = true;
          }

        break;

      default:
        return false;
    }

  time_show(t);
  return true;
}

uint32_t tpl_time_value(FAR const struct tpl_time_s *t)
{
  return t->value[0] * 60u + t->value[1];
}

/****************************************************************************
 * The Date sheet
 ****************************************************************************/

/* Cat-Date's measures: the bar, the weekdays' row, a week, a cell */

#define DATE_BAR_H     30
#define DATE_DAYS_H    18
#define DATE_WEEK_H    30
#define DATE_WEEK6_H   25         /* A month of six weeks: the line fits */
#define DATE_CELL_W    32
#define DATE_PAD       8
#define DATE_GRID_H    46         /* Months and years: a row of three */

#define DATE_PREV      (TPL_DATE_TAP + 60)
#define DATE_NAME      (TPL_DATE_TAP + 61)
#define DATE_NEXT      (TPL_DATE_TAP + 62)

#define DATE_FIRST     1900       /* UiDay's range, as a Form's */
#define DATE_LAST      9999

/* The column of the first of a month, from Monday */

static int date_offset(unsigned int year, unsigned int month)
{
  return (describe_weekday_of(year, month, 1) + 6) % 7;
}

/* The day moved by n days, across months and years */

static void date_add(FAR struct tpl_date_s *d, int n)
{
  int day = d->day + n;

  while (day < 1)
    {
      if (d->month == 1)
        {
          if (d->year == DATE_FIRST)
            {
              day = 1;
              break;
            }

          d->year--;
          d->month = 12;
        }
      else
        {
          d->month--;
        }

      day += describe_days_in(d->year, d->month);
    }

  while (day > (int)describe_days_in(d->year, d->month))
    {
      day -= describe_days_in(d->year, d->month);
      if (d->month == 12)
        {
          if (d->year == DATE_LAST)
            {
              day = 31;
              break;
            }

          d->year++;
          d->month = 1;
        }
      else
        {
          d->month++;
        }
    }

  d->day = day;
}

/* The month moved by n, the day kept within it */

static void date_months(FAR struct tpl_date_s *d, int n)
{
  int m = d->year * 12 + d->month - 1 + n;

  if (m < DATE_FIRST * 12 || m > DATE_LAST * 12 + 11)
    {
      return;
    }

  d->year  = m / 12;
  d->month = m % 12 + 1;
  if (d->day > describe_days_in(d->year, d->month))
    {
      d->day = describe_days_in(d->year, d->month);
    }
}

/* A box of the area, w by h, a flex of its own */

static FAR lv_obj_t *date_box(FAR lv_obj_t *parent, int32_t w, int32_t h,
                              lv_flex_flow_t flow)
{
  FAR lv_obj_t *box = lv_obj_create(parent);

  theme_box(box);
  lv_obj_set_size(box, w, h);
  lv_obj_set_flex_flow(box, flow);
  lv_obj_set_flex_align(box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);
  return box;
}

/* A cell of a grid: its text; the cursor's inverted, a mark (today) under
 * its text
 */

static void date_cell(FAR lv_obj_t *parent, uint16_t id, int32_t w,
                      int32_t h, FAR const char *text, bool cursor,
                      bool mark)
{
  FAR lv_obj_t *cell = date_box(parent, w, h, LV_FLEX_FLOW_COLUMN);
  FAR const lv_font_t *font = cursor ? &g_ui_text_bold : &g_ui_text;
  FAR lv_obj_t *label;
  FAR lv_obj_t *under;

  lv_obj_set_style_pad_row(cell, 1, 0);
  theme_inverted(cell, cursor);
  label = lv_label_create(cell);
  theme_label(label, font);
  lv_label_set_text(label, text);
  if (mark)
    {
      under = lv_obj_create(cell);
      theme_box(under);
      lv_obj_set_size(under, lv_text_get_width(text, strlen(text), font,
                                               0), 2);
      lv_obj_set_style_bg_color(under, cursor ? lv_color_white() :
                                lv_color_black(), 0);
      lv_obj_set_style_bg_opa(under, LV_OPA_COVER, 0);
    }

  block_tappable(cell, id);
}

/* The bar: the arrows either side of the name, which takes the focus */

static void date_bar(FAR struct tpl_date_s *d, FAR const char *name)
{
  FAR lv_obj_t *bar = date_box(d->area, 240, DATE_BAR_H,
                               LV_FLEX_FLOW_ROW);
  FAR lv_obj_t *part;
  FAR lv_obj_t *label;

  part = date_box(bar, 40, DATE_BAR_H, LV_FLEX_FLOW_ROW);
  label = lv_label_create(part);
  theme_label(label, &g_ui_icons_16);
  lv_label_set_text(label, UI_ICON_CHEVRON_LEFT);
  block_tappable(part, DATE_PREV);

  part = date_box(bar, 240 - 80, DATE_BAR_H, LV_FLEX_FLOW_ROW);
  theme_inverted(part, d->head);
  label = lv_label_create(part);
  theme_label(label, &g_ui_text_bold);
  lv_label_set_text(label, name);
  block_tappable(part, DATE_NAME);

  part = date_box(bar, 40, DATE_BAR_H, LV_FLEX_FLOW_ROW);
  label = lv_label_create(part);
  theme_label(label, &g_ui_icons_16);
  lv_label_set_text(label, UI_ICON_CHEVRON_RIGHT);
  block_tappable(part, DATE_NEXT);

  block_rule(bar, 0, DATE_BAR_H - 1, 240, true);
  lv_obj_add_flag(lv_obj_get_child(bar, -1), LV_OBJ_FLAG_IGNORE_LAYOUT);
}

/* The line at the foot of the area */

static void date_line(FAR struct tpl_date_s *d, FAR const char *text)
{
  FAR lv_obj_t *spacer = lv_obj_create(d->area);
  FAR lv_obj_t *label;

  theme_box(spacer);
  lv_obj_set_width(spacer, 1);
  lv_obj_set_flex_grow(spacer, 1);

  label = lv_label_create(d->area);
  theme_label(label, &g_ui_text);
  lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(label, 240 - 20);
  lv_obj_set_style_pad_bottom(label, 8, 0);
  lv_label_set_text(label, text);
}

static void date_draw_days(FAR struct screen_s *s, FAR struct tpl_date_s *d)
{
  FAR char *text = s->ui->texts[0];
  FAR lv_obj_t *row;
  FAR lv_obj_t *label;
  char num[12];
  int offset = date_offset(d->year, d->month);
  int days = describe_days_in(d->year, d->month);
  int weeks = (offset + days + 6) / 7;
  int32_t h = weeks == 6 ? DATE_WEEK6_H : DATE_WEEK_H;
  size_t n;
  int i;

  snprintf(text, UI_TEXT_MAX, UI_T_MONTH_YEAR,
           describe_month_name(d->month - 1, true), (unsigned int)d->year);
  date_bar(d, text);

  row = date_box(d->area, 240, DATE_DAYS_H, LV_FLEX_FLOW_ROW);
  for (i = 0; i < 7; i++)
    {
      label = lv_label_create(date_box(row, DATE_CELL_W, DATE_DAYS_H,
                                       LV_FLEX_FLOW_ROW));
      theme_label(label, &g_ui_small);
      lv_label_set_text(label, describe_initial(i));
    }

  for (i = 0; i < weeks * 7; i++)
    {
      if (i % 7 == 0)
        {
          row = date_box(d->area, 240, h, LV_FLEX_FLOW_ROW);
        }

      if (i < offset || i >= offset + days)
        {
          date_box(row, DATE_CELL_W, h, LV_FLEX_FLOW_ROW);
          continue;
        }

      snprintf(num, sizeof(num), "%d", i - offset + 1);
      date_cell(row, TPL_DATE_TAP + 1 + i - offset, DATE_CELL_W, h, num,
                !d->head && i - offset + 1 == d->day,
                d->year == d->today_year && d->month == d->today_month &&
                i - offset + 1 == d->today_day);
    }

  n = describe_day(d->year, d->month, d->day, text, UI_TEXT_MAX);
  snprintf(text + n, UI_TEXT_MAX - n, "%s%s", UI_DOT, UI_T_DATE_TAP);
  date_line(d, text);
}

/* Months, or years: a grid of twelve, three to a row */

static void date_draw_twelve(FAR struct screen_s *s,
                             FAR struct tpl_date_s *d)
{
  FAR char *text = s->ui->texts[0];
  FAR lv_obj_t *grid;
  FAR lv_obj_t *row = NULL;
  bool months = d->view == TPL_DATE_MONTHS;
  char name[8];
  int i;

  if (months)
    {
      snprintf(text, UI_TEXT_MAX, "%u", (unsigned int)d->myear);
    }
  else
    {
      snprintf(text, UI_TEXT_MAX, UI_T_YEARS, (unsigned int)d->first,
               (unsigned int)d->first + 11);
    }

  date_bar(d, text);
  grid = date_box(d->area, 240 - 2 * DATE_PAD, 4 * DATE_GRID_H,
                  LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_top(grid, 6, 0);
  for (i = 0; i < 12; i++)
    {
      if (i % 3 == 0)
        {
          row = date_box(grid, 240 - 2 * DATE_PAD, DATE_GRID_H,
                         LV_FLEX_FLOW_ROW);
        }

      if (months)
        {
          date_cell(row, TPL_DATE_TAP + 1 + i, (240 - 2 * DATE_PAD) / 3,
                    DATE_GRID_H, describe_month_name(i, false),
                    !d->head && i + 1 == d->mmonth,
                    d->myear == d->today_year && i + 1 == d->today_month);
        }
      else
        {
          snprintf(name, sizeof(name), "%u", (unsigned int)d->first + i);
          date_cell(row, TPL_DATE_TAP + 1 + i, (240 - 2 * DATE_PAD) / 3,
                    DATE_GRID_H, name, !d->head && d->first + i == d->ypick,
                    d->first + i == d->today_year);
        }
    }

  date_line(d, months ? UI_T_DATE_MONTHS : UI_T_DATE_YEARS);
}

static void date_draw(FAR struct screen_s *s, FAR struct tpl_date_s *d)
{
  lv_obj_clean(d->area);
  if (d->view == TPL_DATE_DAYS)
    {
      date_draw_days(s, d);
    }
  else
    {
      date_draw_twelve(s, d);
    }
}

/* The years' twelve, from six before the one at the cursor, kept in the
 * range
 */

static void date_years_at(FAR struct tpl_date_s *d, int year)
{
  year = year < DATE_FIRST ? DATE_FIRST : year > DATE_LAST ? DATE_LAST :
         year;
  d->ypick = year;
  if (year < d->first || year > d->first + 11)
    {
      d->first = year - 6 < DATE_FIRST ? DATE_FIRST :
                 year - 6 > DATE_LAST - 11 ? DATE_LAST - 11 : year - 6;
    }
}

static void date_open_months(FAR struct tpl_date_s *d, uint16_t year)
{
  d->view   = TPL_DATE_MONTHS;
  d->head   = false;
  d->myear  = year;
  d->mmonth = d->month;
}

static int date_key_days(FAR struct tpl_date_s *d, uint8_t action)
{
  int row = (date_offset(d->year, d->month) + d->day - 1) / 7;

  if (d->head)
    {
      switch (action)
        {
          case UI_ACT_DOWN:
            d->head = false;
            return TPL_DATE_TAKEN;

          case UI_ACT_LEFT:
          case UI_ACT_RIGHT:
            date_months(d, action == UI_ACT_RIGHT ? 1 : -1);
            return TPL_DATE_TAKEN;

          case UI_ACT_OPEN:
          case UI_ACT_SOFT_MIDDLE:
            date_open_months(d, d->year);
            return TPL_DATE_TAKEN;

          case UI_ACT_UP:
            return TPL_DATE_TAKEN;

          default:
            break;
        }
    }

  switch (action)
    {
      case UI_ACT_LEFT:
      case UI_ACT_RIGHT:
        date_add(d, action == UI_ACT_RIGHT ? 1 : -1);
        return TPL_DATE_TAKEN;

      case UI_ACT_UP:
        if (row == 0)
          {
            d->head = true;       /* The month's name, to open the months */
          }
        else
          {
            date_add(d, -7);
          }

        return TPL_DATE_TAKEN;

      case UI_ACT_DOWN:
        date_add(d, 7);
        return TPL_DATE_TAKEN;

      case UI_ACT_PAGE_NEXT:
      case UI_ACT_PAGE_PREV:
        date_months(d, action == UI_ACT_PAGE_NEXT ? 1 : -1);
        return TPL_DATE_TAKEN;

      case UI_ACT_OPEN:
      case UI_ACT_SOFT_MIDDLE:
        return TPL_DATE_CHOSEN;

      default:
        return TPL_DATE_OTHER;
    }
}

/* A cursor in a grid of twelve, three to a row: moved, or up out of its
 * first row to the bar's name; whether it was a move
 */

static bool date_move12(FAR struct tpl_date_s *d, FAR int *at,
                        uint8_t action)
{
  switch (action)
    {
      case UI_ACT_LEFT:
        *at -= 1;
        return true;

      case UI_ACT_RIGHT:
        *at += 1;
        return true;

      case UI_ACT_UP:
        if (*at < 3 && d->view == TPL_DATE_MONTHS)
          {
            d->head = true;
          }
        else
          {
            *at -= 3;
          }

        return true;

      case UI_ACT_DOWN:
        *at += 3;
        return true;

      default:
        return false;
    }
}

static int date_key_months(FAR struct tpl_date_s *d, uint8_t action)
{
  int at = d->mmonth - 1;

  if (d->head)
    {
      switch (action)
        {
          case UI_ACT_DOWN:
            d->head = false;
            break;

          case UI_ACT_LEFT:
          case UI_ACT_RIGHT:
            d->myear = action == UI_ACT_RIGHT ?
                       (d->myear < DATE_LAST ? d->myear + 1 : d->myear) :
                       (d->myear > DATE_FIRST ? d->myear - 1 : d->myear);
            break;

          case UI_ACT_OPEN:
          case UI_ACT_SOFT_MIDDLE:
            d->view = TPL_DATE_YEARS;
            d->head = false;
            d->first = 0;
            date_years_at(d, d->myear);
            break;

          case UI_ACT_BACK:
          case UI_ACT_SOFT_RIGHT:
            d->view = TPL_DATE_DAYS;
            d->head = false;
            break;

          default:
            break;
        }

      return TPL_DATE_TAKEN;
    }

  if (date_move12(d, &at, action))
    {
      d->mmonth = at < 0 ? 1 : at > 11 ? 12 : at + 1;
      return TPL_DATE_TAKEN;
    }

  switch (action)
    {
      case UI_ACT_PAGE_NEXT:
      case UI_ACT_PAGE_PREV:
        d->myear = action == UI_ACT_PAGE_NEXT ?
                   (d->myear < DATE_LAST ? d->myear + 1 : d->myear) :
                   (d->myear > DATE_FIRST ? d->myear - 1 : d->myear);
        break;

      case UI_ACT_OPEN:
      case UI_ACT_SOFT_MIDDLE:

        /* The month opened: its days, the day kept within it */

        d->year  = d->myear;
        d->month = d->mmonth;
        if (d->day > describe_days_in(d->year, d->month))
          {
            d->day = describe_days_in(d->year, d->month);
          }

        d->view = TPL_DATE_DAYS;
        break;

      case UI_ACT_BACK:
      case UI_ACT_SOFT_RIGHT:
        d->view = TPL_DATE_DAYS;  /* Back a view: nothing changed */
        break;

      default:
        break;
    }

  return TPL_DATE_TAKEN;
}

static int date_key_years(FAR struct tpl_date_s *d, uint8_t action,
                          uint32_t ch)
{
  int at = d->ypick - d->first;

  if (action == UI_ACT_CHAR)
    {
      /* A year typed, four digits: the cursor jumps to it */

      if (ch >= '0' && ch <= '9')
        {
          d->typed = d->typed * 10 + (ch - '0');
          if (++d->ntyped == 4)
            {
              date_years_at(d, d->typed);
              d->typed  = 0;
              d->ntyped = 0;
            }
        }

      return TPL_DATE_TAKEN;
    }

  d->typed  = 0;
  d->ntyped = 0;
  if (d->head)
    {
      if (action == UI_ACT_DOWN)
        {
          d->head = false;
        }
      else if (action == UI_ACT_LEFT || action == UI_ACT_RIGHT)
        {
          d->first = 0;
          date_years_at(d, d->ypick + (action == UI_ACT_RIGHT ? 12 : -12));
        }
      else if (action == UI_ACT_BACK || action == UI_ACT_SOFT_RIGHT)
        {
          date_open_months(d, d->myear);
        }

      return TPL_DATE_TAKEN;
    }

  if (action == UI_ACT_UP && at < 3)
    {
      d->head = true;
      return TPL_DATE_TAKEN;
    }

  if (date_move12(d, &at, action))
    {
      date_years_at(d, d->first + at);
      return TPL_DATE_TAKEN;
    }

  switch (action)
    {
      case UI_ACT_PAGE_NEXT:
      case UI_ACT_PAGE_PREV:
        d->first = 0;
        date_years_at(d, d->ypick + (action == UI_ACT_PAGE_NEXT ? 12 :
                                                                 -12));
        break;

      case UI_ACT_OPEN:
      case UI_ACT_SOFT_MIDDLE:
        date_open_months(d, d->ypick);
        break;

      case UI_ACT_BACK:
      case UI_ACT_SOFT_RIGHT:
        date_open_months(d, d->myear);
        break;

      default:
        break;
    }

  return TPL_DATE_TAKEN;
}

int tpl_date_check(FAR const pnut_ui_show_request_t *in)
{
  FAR const pnut_ui_day_t *day = &in->content.date.day;

  return in->content.date.has_day &&
         day->year >= DATE_FIRST && day->year <= DATE_LAST &&
         day->month >= 1 && day->month <= 12 && day->day >= 1 &&
         day->day <= describe_days_in(day->year, day->month) ? 0 : -EINVAL;
}

void tpl_date_parts(FAR struct screen_s *s, FAR struct tpl_date_s *d,
                    FAR lv_obj_t *area,
                    FAR const pnut_ui_show_request_t *in)
{
  struct tm now;

  memset(d, 0, sizeof(*d));
  d->year  = in->content.date.day.year;
  d->month = in->content.date.day.month;
  d->day   = in->content.date.day.day;
  d->area  = area;
  ui_local(s->ui, &now);
  d->today_year  = now.tm_year + 1900;
  d->today_month = now.tm_mon + 1;
  d->today_day   = now.tm_mday;

  lv_obj_set_flex_flow(area, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(area, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);
  date_draw(s, d);
}

int tpl_date_key(FAR struct screen_s *s, FAR struct tpl_date_s *d,
                 uint8_t action, uint32_t ch)
{
  int ret;

  switch (d->view)
    {
      case TPL_DATE_DAYS:
        ret = date_key_days(d, action);
        break;

      case TPL_DATE_MONTHS:
        ret = date_key_months(d, action);
        break;

      default:
        ret = date_key_years(d, action, ch);
        break;
    }

  if (ret == TPL_DATE_TAKEN)
    {
      date_draw(s, d);
    }

  return ret;
}

int tpl_date_tap(FAR struct screen_s *s, FAR struct tpl_date_s *d,
                 uint16_t id)
{
  int i = id - TPL_DATE_TAP - 1;

  if (id == DATE_PREV || id == DATE_NEXT)
    {
      d->head = true;
      return tpl_date_key(s, d, id == DATE_NEXT ? UI_ACT_RIGHT :
                                                  UI_ACT_LEFT, 0);
    }

  if (id == DATE_NAME)
    {
      d->head = true;
      return tpl_date_key(s, d, UI_ACT_OPEN, 0);
    }

  if (i < 0 || i > 30)
    {
      return TPL_DATE_OTHER;
    }

  d->head = false;
  if (d->view == TPL_DATE_DAYS)
    {
      /* A day tapped: the cursor there; tapped again, chosen */

      if (i + 1 == d->day)
        {
          return TPL_DATE_CHOSEN;
        }

      d->day = i + 1;
      date_draw(s, d);
      return TPL_DATE_TAKEN;
    }

  if (d->view == TPL_DATE_MONTHS)
    {
      d->mmonth = i + 1;
    }
  else
    {
      d->ypick = d->first + i;
    }

  return tpl_date_key(s, d, UI_ACT_OPEN, 0);
}

bool tpl_date_days(FAR const struct tpl_date_s *d)
{
  return d->view == TPL_DATE_DAYS;
}

void tpl_date_value(FAR const struct tpl_date_s *d, FAR pnut_ui_day_t *out)
{
  out->year  = d->year;
  out->month = d->month;
  out->day   = d->day;
}

void tpl_date_step(FAR struct tpl_date_s *d, int days, int months)
{
  if (months != 0)
    {
      date_months(d, months);
    }

  if (days != 0)
    {
      date_add(d, days);
    }
}

bool tpl_date_valid(FAR const pnut_ui_day_t *day)
{
  return day->year >= DATE_FIRST && day->year <= DATE_LAST &&
         day->month >= 1 && day->month <= 12 && day->day >= 1 &&
         day->day <= describe_days_in(day->year, day->month);
}
