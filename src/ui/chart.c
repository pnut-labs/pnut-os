/****************************************************************************
 * pnut-os/src/ui/chart.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A Detail's chart (UiChart, RFC 0037; the Weather note's Next 24 h): a
 * line, bars or both over time, one window of points at once.
 *
 * It is drawn by hand, in whole pixels, so that a 1-bit screen and any
 * other show the same: each segment of the line is stamped with a pen of
 * 2 by 2 px, never smoothed.  From the top: the days the window spans and
 * the app's few words; the line, over the bars when it has both; the axis,
 * the times under it.  At the left, the highest and the lowest value of
 * each, over every point, so that two windows compare.  A window has a
 * place for each of its points, the point in its middle; a chart that ends
 * inside its last window leaves the rest of it empty.
 *
 * Its times and its days are the owner's clock's, or another place's, where
 * the app names its zone or gives its offset (chart_local()): all of them,
 * so that a day starts at midnight there.  Now is the same instant in
 * either.
 *
 * The window moves without the app (tpl_detail.c): what depends on it is
 * worked out once, as it is shown (chart_show()), and only drawn after.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "blocks.h"
#include "chart.h"
#include "describe.h"
#include "full.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The plot, from its top: the frame of the focus, 2 px in and 2 wide; the
 * days' line; the line's highest value, a day's name beside its dotted
 * line; with bars under it, the line's lowest and the bars' highest; the
 * axis, its ticks, the times
 */

#define CHART_FRAME     2
#define CHART_HEAD_Y    5
#define CHART_DAY_Y     16
#define CHART_TOP       20
#define CHART_LINE_LOW  64
#define CHART_BARS_TOP  75
#define CHART_BARS_ONLY 30        /* The highest, room above for the dot */
#define CHART_AXIS      96
#define CHART_TICK      3
#define CHART_TIMES_Y   101

/* The texts 8 px in; the scales' column, the plot 4 px after it; the
 * plot's end at the right; between two texts, at least
 */

#define CHART_PAD       8
#define CHART_LEFT      30
#define CHART_SCALE_MAX 78        /* "−99999.9999" */
#define CHART_RIGHT     6
#define CHART_GAP       3

#define CHART_PEN       2
#define CHART_DOT       3         /* The dot's radius, at now */
#define CHART_BAR_MAX   12

/* The values an app may give: what is past them may mean something later
 * (a point missing), so it is refused, never drawn as a number
 */

#define CHART_VALUE_MAX 999999999

#define CHART_HOUR      3600
#define CHART_DAY       86400

/* The offsets real zones have: UTC-12 to UTC+14, in quarters of an hour,
 * so that minutes given for seconds are refused too
 */

#define CHART_WEST_MAX  (12 * CHART_HOUR)
#define CHART_EAST_MAX  (14 * CHART_HOUR)
#define CHART_QUARTER   900

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A draw of the plot: LVGL's layer, the plot's area, its ink, the plot's
 * first and last column, relative to the area
 */

struct chart_draw_s
{
  FAR const struct chart_s *ch;
  FAR lv_layer_t *layer;
  lv_area_t area;
  lv_color_t ink;
  int32_t left;
  int32_t right;
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint32_t chart_count(FAR const pnut_ui_chart_t *in)
{
  uint32_t line = in->has_line ? in->line.values_count : 0;
  uint32_t bars = in->has_bars ? in->bars.values_count : 0;

  return line > bars ? line : bars;
}

static bool chart_series_ok(FAR const pnut_ui_series_t *series)
{
  int i;

  for (i = 0; i < series->values_count; i++)
    {
      if (series->values[i] < -CHART_VALUE_MAX ||
          series->values[i] > CHART_VALUE_MAX)
        {
          return false;
        }
    }

  return series->decimals <= CHART_DECIMALS;
}

/* The clock an app gives a chart, another place's: by the name of its zone,
 * whose summer time it follows, or by an offset that stays; none, the
 * owner's (tz not used).  false for a zone the phone does not know, or an
 * offset no zone has.
 */

static bool chart_clock(FAR const pnut_ui_chart_t *in,
                        FAR struct pnut_tz_s *tz)
{
  FAR const char *rule;

  memset(tz, 0, sizeof(*tz));
  switch (in->which_clock)
    {
      case PNUT_UI_CHART_ZONE_TAG:
        rule = pnut_tz_find(in->clock.zone);
        return rule != NULL && pnut_tz_parse(rule, tz) == 0;

      case PNUT_UI_CHART_UTC_OFFSET_TAG:
        tz->std_off = in->clock.utc_offset;
        return tz->std_off >= -CHART_WEST_MAX &&
               tz->std_off <= CHART_EAST_MAX &&
               tz->std_off % CHART_QUARTER == 0;

      default:
        return true;
    }
}

/* The clock a chart is in, and a time in it */

static FAR const struct pnut_tz_s *chart_tz(FAR const struct chart_s *ch)
{
  return ch->placed ? &ch->tz : &ch->status->tz;
}

static void chart_local(FAR const struct chart_s *ch, int64_t at,
                        FAR struct tm *tm)
{
  pnut_tz_local(chart_tz(ch), (time_t)at, tm, NULL);
}

static int32_t chart_width(FAR const char *text, FAR const lv_font_t *font,
                           int32_t space)
{
  return lv_text_get_width(text, strlen(text), font, space);
}

/* A series' lowest and highest, written with its unit, or both without
 * where it has no room: a number is never cut
 */

static void chart_scale(FAR struct chart_scale_s *scale, bool has,
                        FAR const pnut_ui_series_t *series,
                        FAR const lv_font_t *font)
{
  char unit[sizeof(series->unit) * 4];
  int i;

  memset(scale, 0, sizeof(*scale));
  if (!has || series->values_count == 0)
    {
      return;
    }

  scale->any = true;
  scale->lo  = series->values[0];
  scale->hi  = series->values[0];
  for (i = 1; i < series->values_count; i++)
    {
      scale->lo = series->values[i] < scale->lo ? series->values[i] :
                                                  scale->lo;
      scale->hi = series->values[i] > scale->hi ? series->values[i] :
                                                  scale->hi;
    }

  describe_text(series->unit, unit, sizeof(unit));
  for (i = 0; i < 2; i++)
    {
      describe_number(scale->lo, series->decimals, unit, scale->lo_text,
                      sizeof(scale->lo_text));
      describe_number(scale->hi, series->decimals, unit, scale->hi_text,
                      sizeof(scale->hi_text));
      if (chart_width(scale->lo_text, font, 0) <= CHART_SCALE_MAX &&
          chart_width(scale->hi_text, font, 0) <= CHART_SCALE_MAX)
        {
          break;
        }

      unit[0] = '\0';
    }
}

/* Whether each point is a day, or some whole days: named by the calendar,
 * whatever the clock does between them
 */

static bool chart_whole_days(FAR const struct chart_s *ch)
{
  return ch->in.step % CHART_DAY == 0;
}

/* The noon of the day a time is in: an hour off it on the day the clock
 * changes, never in another day
 */

static int64_t chart_noon(FAR const struct chart_s *ch, int64_t at)
{
  struct tm tm;

  chart_local(ch, at, &tm);
  return at - tm.tm_hour * CHART_HOUR - tm.tm_min * 60 - tm.tm_sec +
         CHART_DAY / 2;
}

/* The time the points are counted from: the start; for whole days, the
 * noon of the first one, from which 86400 s at a time stay in their days
 * as the clock goes an hour on or back.  A start in a day's last hour is
 * the midnight after it, as an app gets that counting back from a midnight
 * the other side of such a change.
 */

static int64_t chart_first(FAR const struct chart_s *ch)
{
  return chart_whole_days(ch) ?
         chart_noon(ch, ch->in.start + CHART_HOUR) : ch->in.start;
}

/* A point's time, counted from the window's first */

static int64_t chart_time(FAR const struct chart_s *ch, int i)
{
  return ch->first + (int64_t)ch->in.step * (ch->window * ch->per + i);
}

/* The place of the window at now: its last point not later, while the
 * next is not yet due; for whole days, today's, from its midnight; or -1
 */

static int chart_now(FAR const struct chart_s *ch)
{
  int64_t at = (int64_t)status_now(ch->status);
  int64_t i;

  if (chart_whole_days(ch))
    {
      /* From noon to noon, and half a day over for the hour they are off */

      at = chart_noon(ch, at) + CHART_DAY / 2;
    }

  at -= ch->first;
  if (at < 0)
    {
      return -1;
    }

  i = at / ch->in.step;
  if (i >= chart_count(&ch->in) || i / ch->per != ch->window)
    {
      return -1;
    }

  return (int)(i % ch->per);
}

/* The notes of the window shown, under the plot; none, for a window that
 * has none
 */

static void chart_notes(FAR struct chart_s *ch)
{
  char label[sizeof(((FAR pnut_ui_note_t *)0)->label) * 4];
  char value[sizeof(((FAR pnut_ui_note_t *)0)->value) * 4];
  FAR const pnut_ui_chart_notes_t *group = NULL;
  FAR const pnut_ui_note_t *note;
  int i;

  for (i = 0; i < ch->in.notes_count; i++)
    {
      if (ch->in.notes[i].window == ch->window + 1)
        {
          group = &ch->in.notes[i];
        }
    }

  for (i = 0; i < CHART_NOTES; i++)
    {
      if (group == NULL || i >= group->notes_count)
        {
          lv_obj_add_flag(ch->notes[i], LV_OBJ_FLAG_HIDDEN);
          continue;
        }

      note = &group->notes[i];
      describe_text(note->label, label, sizeof(label));
      describe_text(note->value, value, sizeof(value));
      block_info_label(ch->notes[i], label);
      block_info_set(ch->notes[i], value);
      lv_obj_remove_flag(ch->notes[i], LV_OBJ_FLAG_HIDDEN);
    }
}

/* The window shown: its places' times, the days it spans, the place at
 * now, its notes; the plot drawn again
 */

static void chart_show(FAR struct chart_s *ch)
{
  uint32_t left = chart_count(&ch->in) - ch->window * ch->per;
  struct tm from;
  struct tm to;
  struct tm tm;
  int day = 0;
  int i;

  /* Another day than the place before: told by its date, never by its
   * clock, which goes back an hour as summer time ends
   */

  ch->starts = 0;
  for (i = 0; i < ch->per; i++)
    {
      chart_local(ch, chart_time(ch, i), &tm);
      ch->times[i] = ch->daily ? tm.tm_mday : tm.tm_hour * 60 + tm.tm_min;
      if (i > 0 && !ch->daily && tm.tm_mday != day)
        {
          ch->starts |= 1ull << i;
        }

      day = tm.tm_mday;
    }

  chart_local(ch, chart_time(ch, 0), &from);
  chart_local(ch, chart_time(ch, (left < ch->per ? left : ch->per) - 1),
              &to);
  describe_days(&from, &to,
                ch->daily || (int64_t)ch->in.step * (ch->per - 1) >=
                             7 * CHART_DAY, ch->days, sizeof(ch->days));
  ch->now = chart_now(ch);
  chart_notes(ch);
  lv_obj_invalidate(ch->plot);
}

/* Whether a box is in the part of the screen LVGL draws now */

static bool chart_drawn(FAR const struct chart_draw_s *d,
                        FAR const lv_area_t *box)
{
  FAR const lv_area_t *clip = &d->layer->_clip_area;

  return box->x1 <= clip->x2 && box->x2 >= clip->x1 &&
         box->y1 <= clip->y2 && box->y2 >= clip->y1;
}

/* A box filled with the ink, its corners relative to the plot */

static void chart_box(FAR const struct chart_draw_s *d, int32_t x1,
                      int32_t y1, int32_t x2, int32_t y2)
{
  lv_draw_rect_dsc_t dsc;
  lv_area_t box;

  box.x1 = d->area.x1 + x1;
  box.y1 = d->area.y1 + y1;
  box.x2 = d->area.x1 + x2;
  box.y2 = d->area.y1 + y2;
  if (x2 < x1 || y2 < y1 || !chart_drawn(d, &box))
    {
      return;
    }

  lv_draw_rect_dsc_init(&dsc);
  dsc.bg_color = d->ink;
  lv_draw_rect(d->layer, &dsc, &box);
}

/* A text on a line of its font, its cell's top left at x and y */

static void chart_text(FAR const struct chart_draw_s *d,
                       FAR const lv_font_t *font, int32_t space, int32_t x,
                       int32_t y, FAR const char *text)
{
  lv_draw_label_dsc_t dsc;
  lv_area_t box;

  box.x1 = d->area.x1 + x;
  box.y1 = d->area.y1 + y;
  box.x2 = d->area.x2;
  box.y2 = box.y1 + lv_font_get_line_height(font) - 1;
  if (!chart_drawn(d, &box))
    {
      return;
    }

  lv_draw_label_dsc_init(&dsc);
  dsc.color        = d->ink;
  dsc.font         = font;
  dsc.letter_space = space;
  dsc.text         = text;
  dsc.text_local   = true;        /* Its caller's: LVGL copies it */
  dsc.flag         = LV_TEXT_FLAG_EXPAND;
  lv_draw_label(d->layer, &dsc, &box);
}

/* a * b / c rounded to the nearest whole pixel; c more than 0 */

static int32_t chart_round(int64_t a, int64_t b, int64_t c)
{
  int64_t twice = 2 * a * b;

  return (int32_t)((twice >= 0 ? twice + c : twice - c) / (2 * c));
}

/* The middle of a place, or of num / den of one after it */

static int32_t chart_x(FAR const struct chart_draw_s *d, int i, int64_t num,
                       int64_t den)
{
  int32_t w = d->right - d->left + 1;

  return d->left + (int32_t)((((2 * i + 1) * den + 2 * num) * w) /
                             (2 * den * d->ch->per));
}

/* A value's row between that of the highest and that of the lowest; in
 * the middle where all are equal
 */

static int32_t chart_y(FAR const struct chart_scale_s *scale, int32_t value,
                       int32_t top, int32_t low)
{
  if (scale->hi == scale->lo)
    {
      return (top + low) / 2;
    }

  return low - chart_round((int64_t)value - scale->lo, low - top,
                           (int64_t)scale->hi - scale->lo);
}

/* From one point to the next: the pixels between them, each stamped with
 * the pen, those of one row or column in one box
 */

static void chart_segment(FAR const struct chart_draw_s *d, int32_t x1,
                          int32_t y1, int32_t x2, int32_t y2)
{
  int32_t dx = x2 - x1;
  int32_t dy = y2 - y1;
  int32_t n = dx > LV_ABS(dy) ? dx : LV_ABS(dy);
  int32_t from = 0;
  int32_t at;
  int32_t next;
  int32_t i;

  if (dx > LV_ABS(dy))
    {
      for (i = 0; i <= n; i++)
        {
          at   = y1 + chart_round(from, dy, n);
          next = i < n ? y1 + chart_round(i + 1, dy, n) : at + 1;
          if (next != at)
            {
              chart_box(d, x1 + from, at, x1 + i + CHART_PEN - 1,
                        at + CHART_PEN - 1);
              from = i + 1;
            }
        }

      return;
    }

  for (i = 0; i <= n; i++)
    {
      at   = n > 0 ? x1 + chart_round(from, dx, n) : x1;
      next = i < n ? x1 + chart_round(i + 1, dx, n) : at + 1;
      if (next != at)
        {
          chart_box(d, at, dy < 0 ? y1 - i : y1 + from,
                    at + CHART_PEN - 1,
                    (dy < 0 ? y1 - from : y1 + i) + CHART_PEN - 1);
          from = i + 1;
        }
    }
}

/* A point of the line in the window: where, or false for none */

static bool chart_point(FAR const struct chart_draw_s *d, int i, int32_t low,
                        FAR int32_t *x, FAR int32_t *y)
{
  FAR const struct chart_s *ch = d->ch;
  int at = ch->window * ch->per + i;

  if (!ch->line.any || i < 0 || i >= ch->per ||
      at >= ch->in.line.values_count)
    {
      return false;
    }

  *x = chart_x(d, i, 0, 1);
  *y = chart_y(&ch->line, ch->in.line.values[at], CHART_TOP, low);
  return true;
}

/* The line through the window's points, one alone as a square, with its
 * highest and lowest value at the left
 */

static void chart_line(FAR const struct chart_draw_s *d, int32_t low)
{
  FAR const struct chart_s *ch = d->ch;
  int32_t line = lv_font_get_line_height(&g_ui_text);
  int32_t px;
  int32_t py;
  int32_t x;
  int32_t y;
  int i;

  for (i = 0; chart_point(d, i, low, &x, &y); i++)
    {
      if (i > 0)
        {
          chart_segment(d, px, py, x, y);
        }
      else if (!chart_point(d, 1, low, &px, &py))
        {
          chart_box(d, x - 1, y - 1, x + CHART_PEN, y + CHART_PEN);
        }

      px = x;
      py = y;
    }

  y = chart_y(&ch->line, ch->line.hi, CHART_TOP, low);
  chart_text(d, &g_ui_text, 0, CHART_PAD, y + 2 - line / 2,
             ch->line.hi_text);
  if (ch->line.lo != ch->line.hi)
    {
      chart_text(d, &g_ui_text, 0, CHART_PAD, low + 2 - line / 2,
                 ch->line.lo_text);
    }
}

/* The bars' zero, and the pixels from it to the highest or the lowest */

static int32_t chart_zero(FAR const struct chart_scale_s *bars, int32_t top,
                          FAR int32_t *room)
{
  int64_t hi = bars->hi > 0 ? bars->hi : 0;
  int64_t lo = bars->lo < 0 ? bars->lo : 0;

  *room = CHART_AXIS - top;
  if (lo == 0)
    {
      return CHART_AXIS;          /* All of them above it: the axis */
    }

  /* A row for the zero's own line, one above the axis */

  *room -= 2;
  return top + chart_round(hi, *room, hi - lo);
}

/* A bar's pixels, up or down; one that is not 0 has one at least */

static int32_t chart_bar(FAR const struct chart_scale_s *bars, int32_t value,
                         int32_t room)
{
  int64_t hi = bars->hi > 0 ? bars->hi : 0;
  int64_t lo = bars->lo < 0 ? bars->lo : 0;
  int32_t h;

  if (value == 0)
    {
      return 0;
    }

  h = chart_round(value, room, hi - lo);
  return h != 0 ? h : value > 0 ? 1 : -1;
}

/* The window's bars, above and below their zero, and at the left the
 * highest, when any is above it, and the lowest, when any is below; 0,
 * when all are
 */

static void chart_bars(FAR const struct chart_draw_s *d, int32_t top)
{
  FAR const struct chart_s *ch = d->ch;
  FAR const struct chart_scale_s *bars = &ch->bars;
  int32_t w = (d->right - d->left + 1) * 3 / (4 * ch->per);
  int32_t room;
  int32_t zero = chart_zero(bars, top, &room);
  int32_t line = lv_font_get_line_height(&g_ui_small);
  int32_t x;
  int32_t h;
  int at;
  int i;

  w = w < 1 ? 1 : w > CHART_BAR_MAX ? CHART_BAR_MAX : w;
  for (i = 0; i < ch->per; i++)
    {
      at = ch->window * ch->per + i;
      if (at >= ch->in.bars.values_count)
        {
          break;
        }

      x = chart_x(d, i, 0, 1) - w / 2;
      h = chart_bar(bars, ch->in.bars.values[at], room);
      if (h > 0)
        {
          chart_box(d, x, zero - h, x + w - 1, zero - 1);
        }
      else if (h < 0)
        {
          chart_box(d, x, zero + 1, x + w - 1, zero - h);
        }
    }

  if (bars->lo < 0)
    {
      chart_box(d, d->left, zero, d->right, zero);
      chart_text(d, &g_ui_small, 0, CHART_PAD, CHART_AXIS - 5 - line / 2,
                 bars->lo_text);
    }

  if (bars->hi > 0 || bars->lo == 0)
    {
      chart_text(d, &g_ui_small, 0, CHART_PAD,
                 (bars->hi > 0 ? top + 1 : CHART_AXIS - 5) - line / 2,
                 bars->hi_text);
    }
}

/* Where the dot at now is: on the line, or over the bar at that place */

static bool chart_dot(FAR const struct chart_draw_s *d, int32_t low,
                      int32_t top, FAR int32_t *x, FAR int32_t *y)
{
  FAR const struct chart_s *ch = d->ch;
  int32_t room;
  int32_t zero;
  int32_t h;

  if (ch->now < 0)
    {
      return false;
    }

  if (chart_point(d, ch->now, low, x, y))
    {
      return true;
    }

  if (!ch->bars.any)
    {
      return false;
    }

  zero = chart_zero(&ch->bars, top, &room);
  h = ch->window * ch->per + ch->now < ch->in.bars.values_count ?
      chart_bar(&ch->bars, ch->in.bars.values[ch->window * ch->per +
                                              ch->now], room) : 0;
  *x = chart_x(d, ch->now, 0, 1);
  *y = zero - (h > 0 ? h : 0) - CHART_DOT - 2;
  return true;
}

/* Whether the line, or the dot at now, comes into the columns from x1 to
 * x2 above the row y
 */

static bool chart_above(FAR const struct chart_draw_s *d, int32_t low,
                        int32_t top, int32_t x1, int32_t x2, int32_t y)
{
  int32_t ax;
  int32_t ay;
  int32_t bx;
  int32_t by;
  int32_t l;
  int32_t r;
  int i;

  if (chart_dot(d, low, top, &ax, &ay) && ax + CHART_DOT >= x1 &&
      ax - CHART_DOT <= x2 && ay - CHART_DOT <= y)
    {
      return true;
    }

  for (i = 0; chart_point(d, i, low, &ax, &ay); i++)
    {
      if (!chart_point(d, i + 1, low, &bx, &by))
        {
          bx = ax;
          by = ay;
        }

      /* The segment's part in those columns, its higher end */

      l = ax > x1 ? ax : x1;
      r = bx < x2 ? bx : x2;
      if (l <= r)
        {
          l = bx > ax ? ay + chart_round(by - ay, l - ax, bx - ax) : ay;
          r = bx > ax ? ay + chart_round(by - ay, r - ax, bx - ax) : ay;
          if ((l < r ? l : r) <= y)
            {
              return true;
            }
        }
    }

  return false;
}

/* Where the day of a place starts: at its midnight, or, on a day whose
 * midnight the clock skips as summer time starts, as that day begins
 */

static int32_t chart_day_x(FAR const struct chart_draw_s *d, int i)
{
  int64_t at = chart_time(d->ch, i);
  int64_t step = d->ch->in.step;
  int64_t before;
  struct tm tm;

  chart_local(d->ch, at, &tm);
  tm.tm_hour = 0;
  tm.tm_min  = 0;
  tm.tm_sec  = 0;
  before = at - pnut_tz_utc(chart_tz(d->ch), &tm);
  return chart_x(d, i, before < step ? -before : -step, step);
}

/* A dotted line where a day starts inside the window, the day's name
 * beside it where nothing is drawn there
 */

static void chart_day_starts(FAR const struct chart_draw_s *d, int32_t low,
                             int32_t top)
{
  FAR const struct chart_s *ch = d->ch;
  FAR const char *name;
  int32_t foot = CHART_DAY_Y + lv_font_get_line_height(&g_ui_small) - 1;
  int32_t end;
  int32_t x;
  int32_t y;
  int32_t w;
  struct tm tm;
  int i;
  int j;

  for (i = 1; i < ch->per; i++)
    {
      if ((ch->starts & 1ull << i) == 0)
        {
          continue;
        }

      x = chart_day_x(d, i);
      for (y = CHART_DAY_Y + 2; y < CHART_AXIS; y += 2)
        {
          chart_box(d, x, y, x, y);
        }

      /* Up to the next day's line, or the plot's end */

      for (j = i + 1; j < ch->per && (ch->starts & 1ull << j) == 0; j++)
        {
        }

      end = j < ch->per ? chart_day_x(d, j) - CHART_GAP : d->right;
      chart_local(ch, chart_time(ch, i), &tm);
      name = describe_weekday_name(tm.tm_wday);
      w = CHART_GAP + chart_width(name, &g_ui_small, 0);
      if (x + w <= end && !chart_above(d, low, top, x, x + w, foot))
        {
          chart_text(d, &g_ui_small, 0, x + CHART_GAP, CHART_DAY_Y, name);
        }
    }
}

/* The times under the axis, one at every so many places from the first, the
 * hours alone where all of those are whole: whether each has room after the
 * one before it; drawn, if asked
 */

static bool chart_times(FAR const struct chart_draw_s *d, uint32_t every,
                        bool draw)
{
  FAR const struct chart_s *ch = d->ch;
  int32_t last = lv_area_get_width(&d->area) - CHART_RIGHT;
  int32_t after = 0;
  bool whole = true;
  char text[12];
  int32_t x;
  int32_t w;
  uint32_t i;

  for (i = 0; i < ch->per; i += every)
    {
      whole = whole && ch->times[i] % 60 == 0;
    }

  for (i = 0; i < ch->per; i += every)
    {
      if (ch->daily)
        {
          snprintf(text, sizeof(text), "%d", ch->times[i]);
        }
      else if (whole)
        {
          snprintf(text, sizeof(text), "%02d", ch->times[i] / 60);
        }
      else
        {
          snprintf(text, sizeof(text), "%02d:%02d", ch->times[i] / 60,
                   ch->times[i] % 60);
        }

      w = chart_width(text, &g_ui_small, 0);
      x = chart_x(d, i, 0, 1) - w / 2;
      x = x + w > last ? last - w : x;
      if (x < after)
        {
          return false;
        }

      if (draw)
        {
          chart_text(d, &g_ui_small, 0, x, CHART_TIMES_Y, text);
        }

      after = x + w + CHART_GAP;
    }

  return true;
}

/* The axis, and under it a tick at every label_every places and a time at
 * each; where they do not all have room, at every second tick, or third and
 * so on, never at some and not at others
 */

static void chart_axis(FAR const struct chart_draw_s *d)
{
  FAR const struct chart_s *ch = d->ch;
  uint32_t every = ch->in.label_every;
  uint32_t step;
  uint32_t i;
  int32_t x;

  chart_box(d, d->left, CHART_AXIS, d->right, CHART_AXIS);
  every = every == 0 || every > ch->per ? ch->per : every;
  for (i = 0; i < ch->per; i += every)
    {
      x = chart_x(d, i, 0, 1);
      chart_box(d, x, CHART_AXIS + 1, x, CHART_AXIS + CHART_TICK);
    }

  for (step = every; step < ch->per && !chart_times(d, step, false);
       step += every)
    {
    }

  chart_times(d, step, true);
}

/* The days at the left, in capitals, and the app's words at the right, in
 * the room left
 */

static void chart_head(FAR const struct chart_draw_s *d)
{
  FAR const struct chart_s *ch = d->ch;
  char days[sizeof(ch->days)];
  char source[sizeof(ch->source)];
  int32_t w = lv_area_get_width(&d->area) - CHART_PAD - CHART_PAD;
  int32_t x;

  full_caps(days, sizeof(days), ch->days);
  x = chart_width(days, &g_ui_small, THEME_CAPS_SPACE);
  chart_text(d, &g_ui_small, THEME_CAPS_SPACE, CHART_PAD, CHART_HEAD_Y,
             days);
  block_cut(ch->source, &g_ui_small, 0, w - x - 4 * CHART_GAP, source,
            sizeof(source));
  chart_text(d, &g_ui_small, 0,
             CHART_PAD + w - chart_width(source, &g_ui_small, 0),
             CHART_HEAD_Y, source);
}

/* The scales' column: as wide as their widest text */

static int32_t chart_left(FAR const struct chart_s *ch)
{
  int32_t w = 0;
  int32_t t;

  t = chart_width(ch->line.hi_text, &g_ui_text, 0);
  w = t > w ? t : w;
  t = chart_width(ch->line.lo_text, &g_ui_text, 0);
  w = t > w ? t : w;
  t = chart_width(ch->bars.hi_text, &g_ui_small, 0);
  w = t > w ? t : w;
  t = chart_width(ch->bars.lo_text, &g_ui_small, 0);
  w = (t > w && ch->bars.lo < 0 ? t : w) + CHART_PAD + 4;
  return w > CHART_LEFT ? w : CHART_LEFT;
}

static void chart_draw(FAR lv_event_t *e)
{
  FAR struct chart_s *ch = lv_event_get_user_data(e);
  FAR lv_obj_t *plot = lv_event_get_current_target(e);
  lv_draw_rect_dsc_t frame;
  struct chart_draw_s d;
  lv_area_t box;
  int32_t low;
  int32_t top;
  int32_t x;
  int32_t y;

  if (ch->windows == 0)
    {
      return;                     /* Not set yet */
    }

  d.ch    = ch;
  d.layer = lv_event_get_layer(e);
  d.ink   = lv_obj_get_style_text_color(plot, LV_PART_MAIN);
  lv_obj_get_coords(plot, &d.area);
  d.left  = chart_left(ch);
  d.right = lv_area_get_width(&d.area) - 1 - CHART_RIGHT;

  /* With both, the line over the bars; one alone has the height */

  low = ch->bars.any ? CHART_LINE_LOW : CHART_AXIS - 4;
  top = ch->line.any ? CHART_BARS_TOP : CHART_BARS_ONLY;

  chart_head(&d);
  chart_axis(&d);
  chart_day_starts(&d, low, top);
  if (ch->bars.any)
    {
      chart_bars(&d, top);
    }

  if (ch->line.any)
    {
      chart_line(&d, low);
    }

  if (chart_dot(&d, low, top, &x, &y))
    {
      /* 7 px across, its corners off: of whole boxes, never smoothed */

      chart_box(&d, x - CHART_DOT + 1, y - CHART_DOT, x + CHART_DOT - 1,
                y + CHART_DOT);
      chart_box(&d, x - CHART_DOT, y - CHART_DOT + 1, x + CHART_DOT,
                y + CHART_DOT - 1);
    }

  /* The focus: a frame, never inverted, as the line would be lost; else
   * the dotted rule at an item's foot
   */

  if (lv_obj_has_state(ch->block, BLOCK_STATE_FOCUSED))
    {
      lv_draw_rect_dsc_init(&frame);
      frame.bg_opa       = LV_OPA_TRANSP;
      frame.border_color = d.ink;
      frame.border_width = CHART_FRAME;
      box = d.area;
      box.x1 += CHART_FRAME;
      box.y1 += CHART_FRAME;
      box.x2 -= CHART_FRAME;
      box.y2 -= CHART_FRAME;
      lv_draw_rect(d.layer, &frame, &box);
    }
  else
    {
      block_dotted(d.layer, &d.area, d.area.y2, d.ink);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

bool chart_ok(FAR const pnut_ui_chart_t *in)
{
  uint32_t count = chart_count(in);
  uint32_t per = in->window != 0 ? in->window : count;
  uint32_t windows;
  struct pnut_tz_s tz;
  int64_t last;
  int i;
  int j;

  if (in->id == 0 || count == 0 || in->step == 0 || per > CHART_POINTS ||
      !chart_clock(in, &tz) ||
      (in->has_line && !chart_series_ok(&in->line)) ||
      (in->has_bars && !chart_series_ok(&in->bars)))
    {
      return false;
    }

  /* The time of each place of its windows is written, of those past the
   * last point too; of whole days, up to an hour later (chart_first())
   */

  windows = (count + per - 1) / per;
  last = (int64_t)in->step * (windows * per - 1);
  if (in->step % CHART_DAY == 0)
    {
      last += CHART_HOUR;
    }

  if (in->start < 0 || in->start > DESCRIBE_TIME_MAX - last ||
      in->shown > windows)
    {
      return false;
    }

  for (i = 0; i < in->notes_count; i++)
    {
      if (in->notes[i].window == 0 || in->notes[i].window > windows)
        {
          return false;
        }

      for (j = 0; j < i; j++)
        {
          if (in->notes[j].window == in->notes[i].window)
            {
              return false;
            }
        }
    }

  return true;
}

void chart_make(FAR struct chart_s *ch, FAR lv_obj_t *parent, uint16_t id,
                FAR const struct ui_status_s *status)
{
  int i;

  memset(ch, 0, sizeof(*ch));
  ch->status = status;
  ch->block  = lv_obj_create(parent);
  theme_box(ch->block);
  lv_obj_set_size(ch->block, lv_pct(100), LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(ch->block, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_user_data(ch->block, (FAR void *)(uintptr_t)id);
  block_marked(ch->block);

  ch->plot = lv_obj_create(ch->block);
  theme_box(ch->plot);
  lv_obj_set_size(ch->plot, lv_pct(100), CHART_H);
  lv_obj_add_event_cb(ch->plot, chart_draw, LV_EVENT_DRAW_MAIN, ch);
  block_halves(ch->plot, id);

  for (i = 0; i < CHART_NOTES; i++)
    {
      ch->notes[i] = block_info(ch->block, "", "");
      block_tappable(ch->notes[i], id);
      lv_obj_add_flag(ch->notes[i], LV_OBJ_FLAG_HIDDEN);
    }
}

void chart_set(FAR struct chart_s *ch, FAR const pnut_ui_chart_t *in,
               uint32_t window)
{
  uint32_t count = chart_count(in);

  ch->in      = *in;
  ch->per     = in->window != 0 ? in->window : count;
  ch->windows = (count + ch->per - 1) / ch->per;
  ch->daily   = in->step >= CHART_DAY;
  ch->placed  = in->which_clock != 0;
  chart_clock(in, &ch->tz);
  ch->first   = chart_first(ch);
  window      = window != 0 ? window : in->shown != 0 ? in->shown : 1;
  ch->window  = (window < ch->windows ? window : ch->windows) - 1;
  chart_scale(&ch->line, in->has_line, &in->line, &g_ui_text);
  chart_scale(&ch->bars, in->has_bars, &in->bars, &g_ui_small);
  describe_text(in->source, ch->source, sizeof(ch->source));
  chart_show(ch);
}

bool chart_move(FAR struct chart_s *ch, int by)
{
  if ((by < 0 && ch->window == 0) ||
      (by > 0 && ch->window + 1 >= ch->windows))
    {
      return false;
    }

  ch->window += by;
  chart_show(ch);
  return true;
}

void chart_tick(FAR struct chart_s *ch)
{
  struct tm tm;
  int at;

  ch->first = chart_first(ch);    /* In the zone as it is now */
  chart_local(ch, chart_time(ch, 0), &tm);
  at = ch->daily ? tm.tm_mday : tm.tm_hour * 60 + tm.tm_min;
  if (at != ch->times[0] || chart_now(ch) != ch->now)
    {
      chart_show(ch);
    }
}
