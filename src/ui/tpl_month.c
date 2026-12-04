/****************************************************************************
 * pnut-os/src/ui/tpl_month.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Month template (RFC 0037's Month; Cal-Month), catalogue level 4: a
 * month's grid, the Date sheet's days (tpl_pick.c moves them) with the
 * app's marks under each day, and under the grid the day focused and its
 * events.  The grid and its moves are the system UI's; the marks and the
 * events the app's, given for the day it was told (ui.proto's UiMonth).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "apptpl.h"
#include "blocks.h"
#include "describe.h"
#include "full.h"
#include "keymap.h"
#include "text.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Cal-Month's measures: the weekdays' row, a week, a day's cell (the grid
 * 4 px in from the left), the rule under the grid; under a day's number
 * the today line, the dots (3 px, 2 apart, three at most) and the bar
 * (3 px, 3 in from the side where it ends); the heading; an event's rows,
 * all day and timed, and its time's column
 */

#define MONTH_DAYS_H    16
#define MONTH_WEEK_H    24
#define MONTH_CELL_W    33
#define MONTH_LEFT      4
#define MONTH_FOOT      4
#define MONTH_RULE      2
#define MONTH_LINE_Y    13
#define MONTH_DOTS_Y    16
#define MONTH_DOT       3
#define MONTH_DOT_GAP   2
#define MONTH_DOTS      3
#define MONTH_BAR_Y     21
#define MONTH_BAR_H     3
#define MONTH_BAR_IN    3
#define MONTH_HEAD_H    20
#define MONTH_ALL_H     28
#define MONTH_ROW_H     40
#define MONTH_TIME_W    36
#define MONTH_PAD       8
#define MONTH_AREA_H    (320 - BLOCK_HEADER_H - BLOCK_FOOTER_H)

/* Its blocks' ids: a day's (its number added), an event's (its index) */

#define MONTH_TAP_DAY   0x300
#define MONTH_TAP_EVENT 0x340

#define MONTH_CAPS      48

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR struct tpl_month_s *month_state(FAR struct screen_s *s)
{
  return &((FAR struct app_scr_s *)s->state)->t.month;
}

/* A box of the area, positioned by its parent's layout or by hand */

static FAR lv_obj_t *month_box(FAR lv_obj_t *parent, int32_t w, int32_t h)
{
  FAR lv_obj_t *box = lv_obj_create(parent);

  theme_box(box);
  lv_obj_set_size(box, w, h);
  return box;
}

static FAR lv_obj_t *month_label(FAR lv_obj_t *parent,
                                 FAR const lv_font_t *font,
                                 FAR const char *text)
{
  FAR lv_obj_t *label = lv_label_create(parent);

  theme_label(label, font);
  lv_label_set_text(label, text);
  return label;
}

/* The column of the first of the month shown, from Monday */

static int month_offset(FAR const struct tpl_month_s *m)
{
  return (describe_weekday_of(m->date.year, m->date.month, 1) + 6) % 7;
}

static bool month_same(FAR const pnut_ui_day_t *a,
                       FAR const pnut_ui_day_t *b)
{
  return a->year == b->year && a->month == b->month && a->day == b->day;
}

static bool month_today(FAR const struct tpl_month_s *m, int day)
{
  return m->date.year == m->date.today_year &&
         m->date.month == m->date.today_month && day == m->date.today_day;
}

/* A day's cell drawn as it stands: its number, today's line, its dots and
 * its bar, inverted when focused
 */

static void month_cell(FAR struct tpl_month_s *m, int day)
{
  FAR lv_obj_t *cell = m->cells[day - 1];
  FAR lv_obj_t *part;
  lv_color_t ink;
  char num[12];                  /* Any int, so GCC sees no cut */
  int32_t x;
  int32_t w;
  int n;
  int i;

  if (cell == NULL)
    {
      return;
    }

  lv_obj_clean(cell);
  theme_inverted(cell, day == m->date.day);
  ink = day == m->date.day ? lv_color_white() : lv_color_black();

  snprintf(num, sizeof(num), "%d", day);
  part = month_label(cell, &g_ui_mono_bold_11, num);
  lv_obj_align(part, LV_ALIGN_TOP_MID, 0, -1);

  if (month_today(m, day))
    {
      part = month_box(cell, lv_text_get_width(num, strlen(num),
                                               &g_ui_mono_bold_11, 0), 2);
      lv_obj_set_style_bg_color(part, ink, 0);
      lv_obj_set_style_bg_opa(part, LV_OPA_COVER, 0);
      lv_obj_align(part, LV_ALIGN_TOP_MID, 0, MONTH_LINE_Y);
    }

  n = m->dots[day - 1] > MONTH_DOTS ? MONTH_DOTS : m->dots[day - 1];
  x = (MONTH_CELL_W - (n * MONTH_DOT + (n - 1) * MONTH_DOT_GAP)) / 2;
  for (i = 0; i < n; i++)
    {
      part = month_box(cell, MONTH_DOT, MONTH_DOT);
      lv_obj_set_style_bg_color(part, ink, 0);
      lv_obj_set_style_bg_opa(part, LV_OPA_COVER, 0);
      lv_obj_set_pos(part, x + i * (MONTH_DOT + MONTH_DOT_GAP),
                     MONTH_DOTS_Y);
    }

  if (m->bars[day - 1] != PNUT_UI_MONTH_DAY_BAR_NONE)
    {
      x = m->bars[day - 1] == PNUT_UI_MONTH_DAY_BAR_ONE ||
          m->bars[day - 1] == PNUT_UI_MONTH_DAY_BAR_FIRST ? MONTH_BAR_IN : 0;
      w = MONTH_CELL_W - x -
          (m->bars[day - 1] == PNUT_UI_MONTH_DAY_BAR_ONE ||
           m->bars[day - 1] == PNUT_UI_MONTH_DAY_BAR_LAST ?
           MONTH_BAR_IN : 0);
      part = month_box(cell, w, MONTH_BAR_H);
      lv_obj_set_style_bg_color(part, ink, 0);
      lv_obj_set_style_bg_opa(part, LV_OPA_COVER, 0);
      lv_obj_set_pos(part, x, MONTH_BAR_Y);
    }
}

/* The header: the month's name, its year at the right */

static void month_title(FAR struct screen_s *s, FAR struct tpl_month_s *m)
{
  char year[8];

  if (s->header == NULL)
    {
      return;
    }

  block_header_title(s->header,
                     describe_month_name(m->date.month - 1, true));
  snprintf(year, sizeof(year), "%u", (unsigned int)m->date.year);
  block_header_tag(s->header, year);
}

/* The month's weeks, made again (another month, other marks) */

static void month_grid(FAR struct screen_s *s, FAR struct tpl_month_s *m)
{
  FAR lv_obj_t *row = NULL;
  FAR lv_obj_t *cell;
  int offset = month_offset(m);
  int days = describe_days_in(m->date.year, m->date.month);
  int i;

  lv_obj_clean(m->grid);
  memset(m->cells, 0, sizeof(m->cells));
  m->weeks = (offset + days + 6) / 7;
  lv_obj_set_height(m->grid, m->weeks * MONTH_WEEK_H + MONTH_FOOT +
                             MONTH_RULE);

  for (i = 0; i < m->weeks * 7; i++)
    {
      if (i % 7 == 0)
        {
          row = month_box(m->grid, 240, MONTH_WEEK_H);
          lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
          lv_obj_set_style_pad_left(row, MONTH_LEFT, 0);
        }

      cell = month_box(row, MONTH_CELL_W, MONTH_WEEK_H);
      if (i < offset || i >= offset + days)
        {
          continue;
        }

      m->cells[i - offset] = cell;
      block_tappable(cell, MONTH_TAP_DAY + i - offset + 1);
      month_cell(m, i - offset + 1);
    }

  month_title(s, m);
}

/* The heading: the day focused, the events of it that do not fit */

static void month_heading(FAR struct screen_s *s, FAR struct tpl_month_s *m,
                          uint32_t hidden)
{
  FAR char *text = s->ui->texts[1];
  char caps[MONTH_CAPS];
  struct tm tm;
  char count[12];

  memset(&tm, 0, sizeof(tm));
  tm.tm_year = m->date.year - 1900;
  tm.tm_mon  = m->date.month - 1;
  tm.tm_mday = m->date.day;
  tm.tm_wday = describe_weekday_of(m->date.year, m->date.month,
                                   m->date.day);
  describe_heading(&tm, text, UI_TEXT_MAX);
  full_caps(caps, sizeof(caps), text);
  block_set_text(lv_obj_get_child(m->heading, 0), caps);

  count[0] = '\0';
  if (hidden > 0)
    {
      snprintf(count, sizeof(count), "+%" PRIu32, hidden);
    }

  block_set_text(m->count, count);
}

/* An event's row: all day, its label in the time's column, its title in
 * bold, its value at the right; timed, its start over its end, its title
 * over its detail.  Its height.
 */

static int32_t month_event(FAR struct screen_s *s, FAR struct tpl_month_s *m,
                           FAR const pnut_ui_month_event_t *ev, int i)
{
  FAR char *text = s->ui->texts[2];
  FAR lv_obj_t *row;
  FAR lv_obj_t *col;
  FAR lv_obj_t *label;
  char time[16];
  int32_t h = ev->all_day ? MONTH_ALL_H : MONTH_ROW_H;

  row = month_box(m->events, 240, h);
  lv_obj_set_style_pad_hor(row, MONTH_PAD, 0);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(row, 6, 0);
  block_tappable(row, MONTH_TAP_EVENT + i);

  col = month_box(row, MONTH_TIME_W, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(col, 2, 0);
  if (ev->all_day)
    {
      label = month_label(col, &g_ui_mono_bold_10, UI_T_ALL_DAY);
      lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
      lv_obj_set_width(label, MONTH_TIME_W);
    }
  else
    {
      snprintf(time, sizeof(time), "%02u:%02u",
               (unsigned int)(ev->start / 60),
               (unsigned int)(ev->start % 60));
      month_label(col, &g_ui_mono_bold_10, time);
      if (ev->has_end)
        {
          snprintf(time, sizeof(time), "%02u:%02u",
                   (unsigned int)(ev->end / 60),
                   (unsigned int)(ev->end % 60));
          month_label(col, &g_ui_mono_bold_10, time);
        }
    }

  col = month_box(row, 10, LV_SIZE_CONTENT);
  lv_obj_set_flex_grow(col, 1);
  lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(col, 2, 0);
  label = month_label(col, ev->all_day ? &g_ui_sans_bold_13 : &g_ui_sans_14,
                      app_text(ev->title, text, UI_TEXT_MAX));
  lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
  lv_obj_set_width(label, lv_pct(100));
  if (!ev->all_day && ev->detail[0] != '\0')
    {
      label = month_label(col, &g_ui_sans_12,
                          app_text(ev->detail, text, UI_TEXT_MAX));
      lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
      lv_obj_set_width(label, lv_pct(100));
    }

  if (ev->value[0] != '\0')
    {
      month_label(row, &g_ui_mono_bold_10,
                  app_text(ev->value, text, UI_TEXT_MAX));
    }

  block_rule(row, -MONTH_PAD, h - 1, 240, true);
  lv_obj_add_flag(lv_obj_get_child(row, -1), LV_OBJ_FLAG_IGNORE_LAYOUT);
  return h;
}

/* The day's events, as many as fit under the grid; the others counted at
 * the heading's right.  None: no rows (the day's not given yet, or
 * empty).
 */

static void month_events(FAR struct screen_s *s, FAR struct tpl_month_s *m,
                         FAR const pnut_ui_month_t *mo)
{
  int32_t room = MONTH_AREA_H - MONTH_DAYS_H -
                 (m->weeks * MONTH_WEEK_H + MONTH_FOOT + MONTH_RULE) -
                 MONTH_HEAD_H;
  uint32_t hidden = 0;
  int32_t h;
  pb_size_t i;

  lv_obj_clean(m->events);
  memset(m->ids, 0, sizeof(m->ids));
  if (mo != NULL)
    {
      hidden = mo->more;
      for (i = 0; i < mo->events_count; i++)
        {
          h = mo->events[i].all_day ? MONTH_ALL_H : MONTH_ROW_H;
          if (h > room)
            {
              hidden += mo->events_count - i;
              break;
            }

          m->ids[i] = mo->events[i].id;
          room -= month_event(s, m, &mo->events[i], i);
        }
    }

  month_heading(s, m, hidden);
}

/* The app told of a move, unless a move told before is not answered: the
 * day focused then is told once it is
 */

static void month_tell(FAR struct screen_s *s, FAR struct tpl_month_s *m)
{
  pnut_ui_input_t in;

  if (m->asked)
    {
      return;
    }

  m->asked = true;
  tpl_date_value(&m->date, &m->told);
  memset(&in, 0, sizeof(in));
  in.action = PNUT_UI_INPUT_ACTION_DAY_FOCUSED;
  in.which_value = PNUT_UI_INPUT_DAY_TAG;
  in.value.day = m->told;
  app_send_input(s, &in);
}

/* The focus moved by months, then days: drawn at once (the month's grid
 * anew, without marks, for another month), the day's events gone until
 * the app gives them, the app told
 */

static void month_move(FAR struct screen_s *s, FAR struct tpl_month_s *m,
                       int days, int months)
{
  uint16_t year = m->date.year;
  uint8_t month = m->date.month;
  uint8_t day = m->date.day;

  tpl_date_step(&m->date, days, months);
  if (m->date.year == year && m->date.month == month && m->date.day == day)
    {
      return;                     /* The range's end */
    }

  if (m->date.year != year || m->date.month != month)
    {
      memset(m->dots, 0, sizeof(m->dots));
      memset(m->bars, 0, sizeof(m->bars));
      month_grid(s, m);
    }
  else
    {
      month_cell(m, day);
      month_cell(m, m->date.day);
    }

  month_events(s, m, NULL);
  month_tell(s, m);
}

static void month_chosen(FAR struct screen_s *s, FAR struct tpl_month_s *m)
{
  pnut_ui_input_t in;

  if (!app_primary_on(s))
    {
      return;
    }

  memset(&in, 0, sizeof(in));
  in.action = PNUT_UI_INPUT_ACTION_DATE_CHOSEN;
  in.which_value = PNUT_UI_INPUT_DAY_TAG;
  tpl_date_value(&m->date, &in.value.day);
  app_send_input(s, &in);
}

/* The marks a Show or an Update gives, for the month shown; whether they
 * changed
 */

static bool month_marks(FAR struct tpl_month_s *m,
                        FAR const pnut_ui_month_t *mo)
{
  uint8_t dots[TPL_MONTH_DAYS];
  uint8_t bars[TPL_MONTH_DAYS];
  pb_size_t i;

  memset(dots, 0, sizeof(dots));
  memset(bars, 0, sizeof(bars));
  for (i = 0; i < mo->days_count; i++)
    {
      dots[mo->days[i].day - 1] = mo->days[i].dots > MONTH_DOTS ?
                                  MONTH_DOTS : mo->days[i].dots;
      bars[mo->days[i].day - 1] = mo->days[i].bar;
    }

  if (memcmp(dots, m->dots, sizeof(dots)) == 0 &&
      memcmp(bars, m->bars, sizeof(bars)) == 0)
    {
      return false;
    }

  memcpy(m->dots, dots, sizeof(dots));
  memcpy(m->bars, bars, sizeof(bars));
  return true;
}

static int month_valid(FAR const pnut_ui_month_t *mo)
{
  pb_size_t i;

  if (!mo->has_focus || !tpl_date_valid(&mo->focus))
    {
      return -EINVAL;
    }

  for (i = 0; i < mo->days_count; i++)
    {
      if (mo->days[i].day < 1 ||
          mo->days[i].day > describe_days_in(mo->focus.year,
                                             mo->focus.month) ||
          mo->days[i].bar > PNUT_UI_MONTH_DAY_BAR_LAST)
        {
          return -EINVAL;
        }
    }

  for (i = 0; i < mo->events_count; i++)
    {
      if (mo->events[i].start >= 24 * 60 ||
          (mo->events[i].has_end && mo->events[i].end >= 24 * 60))
        {
          return -EINVAL;
        }
    }

  return 0;
}

static int month_check(FAR const pnut_ui_show_request_t *in)
{
  return month_valid(&in->content.month);
}

static int month_build(FAR struct screen_s *s,
                       FAR const pnut_ui_show_request_t *in)
{
  FAR struct tpl_month_s *m = month_state(s);
  FAR const pnut_ui_month_t *mo = &in->content.month;
  FAR lv_obj_t *area;
  FAR lv_obj_t *row;
  FAR lv_obj_t *label;
  struct tm now;
  int i;

  memset(m, 0, sizeof(*m));
  m->date.year  = mo->focus.year;
  m->date.month = mo->focus.month;
  m->date.day   = mo->focus.day;
  m->told       = mo->focus;
  ui_local(s->ui, &now);
  m->date.today_year  = now.tm_year + 1900;
  m->date.today_month = now.tm_mon + 1;
  m->date.today_day   = now.tm_mday;
  month_marks(m, mo);

  area = month_box(s->root, 240, MONTH_AREA_H);
  lv_obj_set_pos(area, 0, BLOCK_HEADER_H);
  lv_obj_set_flex_flow(area, LV_FLEX_FLOW_COLUMN);

  /* The weekdays, from Monday */

  row = month_box(area, 240, MONTH_DAYS_H);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_style_pad_left(row, MONTH_LEFT, 0);
  for (i = 0; i < 7; i++)
    {
      label = month_label(month_box(row, MONTH_CELL_W, MONTH_DAYS_H),
                          &g_ui_mono_bold_10, describe_initial(i));
      lv_obj_center(label);
    }

  /* The weeks, a rule under them */

  m->grid = month_box(area, 240, MONTH_WEEK_H);
  lv_obj_set_flex_flow(m->grid, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_border_side(m->grid, LV_BORDER_SIDE_BOTTOM, 0);
  lv_obj_set_style_border_width(m->grid, MONTH_RULE, 0);
  lv_obj_set_style_border_color(m->grid, lv_color_black(), 0);
  month_grid(s, m);

  /* The day focused, a count at its right; its events */

  m->heading = month_box(area, 240, MONTH_HEAD_H);
  label = month_label(m->heading, &g_ui_mono_bold_10, "");
  lv_obj_align(label, LV_ALIGN_LEFT_MID, MONTH_PAD, 0);
  m->count = month_label(m->heading, &g_ui_mono_bold_10, "");
  lv_obj_align(m->count, LV_ALIGN_RIGHT_MID, -MONTH_PAD, 0);

  m->events = month_box(area, 240, LV_SIZE_CONTENT);
  lv_obj_set_flex_grow(m->events, 1);
  lv_obj_set_flex_flow(m->events, LV_FLEX_FLOW_COLUMN);
  month_events(s, m, mo);
  return 0;
}

/* A, D a day; W, S a week; Space, Shift+Space a month; Enter, E and the
 * primary action choose the day
 */

static bool month_key(FAR struct screen_s *s, uint8_t action, uint32_t ch)
{
  FAR struct tpl_month_s *m = month_state(s);

  switch (action)
    {
      case UI_ACT_LEFT:
      case UI_ACT_RIGHT:
        month_move(s, m, action == UI_ACT_RIGHT ? 1 : -1, 0);
        return true;

      case UI_ACT_UP:
      case UI_ACT_DOWN:
        month_move(s, m, action == UI_ACT_DOWN ? 7 : -7, 0);
        return true;

      case UI_ACT_PAGE_NEXT:
      case UI_ACT_PAGE_PREV:
        month_move(s, m, 0, action == UI_ACT_PAGE_NEXT ? 1 : -1);
        return true;

      case UI_ACT_OPEN:
      case UI_ACT_SOFT_MIDDLE:
        month_chosen(s, m);
        return true;

      default:
        return false;
    }
}

/* A day tapped: focused; tapped again, chosen.  An event tapped: opened. */

static void month_event_tap(FAR struct screen_s *s, uint16_t id)
{
  FAR struct tpl_month_s *m = month_state(s);
  int i;

  if (id > MONTH_TAP_DAY && id <= MONTH_TAP_DAY + TPL_MONTH_DAYS)
    {
      i = id - MONTH_TAP_DAY;
      if (i == m->date.day)
        {
          month_chosen(s, m);
        }
      else
        {
          month_move(s, m, i - m->date.day, 0);
        }

      return;
    }

  i = id - MONTH_TAP_EVENT;
  if (id >= MONTH_TAP_EVENT && i < (int)TPL_MONTH_EVENTS && m->ids[i] != 0)
    {
      app_input(s, PNUT_UI_INPUT_ACTION_ROW_OPENED, m->ids[i], 0);
    }
}

/* The app's answer to a move, or its marks and events anew: taken for the
 * month shown and the day focused, as its focus says; a move made
 * meanwhile told now
 */

static int month_update(FAR struct screen_s *s,
                        FAR const pnut_ui_update_request_t *in)
{
  FAR struct tpl_month_s *m = month_state(s);
  FAR const pnut_ui_month_t *mo = &in->change.month;
  pnut_ui_day_t day;

  if (in->which_change != PNUT_UI_UPDATE_REQUEST_MONTH_TAG ||
      month_valid(mo) < 0)
    {
      return -EINVAL;
    }

  m->asked = false;
  if (mo->focus.year == m->date.year && mo->focus.month == m->date.month)
    {
      if (month_marks(m, mo))
        {
          month_grid(s, m);
        }

      if (mo->focus.day == m->date.day)
        {
          month_events(s, m, mo);
        }
    }

  tpl_date_value(&m->date, &day);
  if (!month_same(&day, &m->told))
    {
      month_tell(s, m);
    }

  return 0;
}

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct app_tpl_s g_tpl_month =
{
  month_check,
  month_build,
  month_key,
  month_event_tap,
  month_update,
  NULL,
  NULL,
  N_("Select")                    /* Translated where drawn */
};
