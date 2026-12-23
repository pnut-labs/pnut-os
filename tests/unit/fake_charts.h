/****************************************************************************
 * pnut-os/tests/unit/fake_charts.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The headlines and charts of made-up apps, for the tests that show them:
 * their descriptions alone, as an app fills them.  Every place, song and
 * figure is invented.
 */

#ifndef __PNUT_OS_TESTS_UNIT_FAKE_CHARTS_H
#define __PNUT_OS_TESTS_UNIT_FAKE_CHARTS_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdint.h>
#include <string.h>

#include "pnut/ui.pb.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Tue, 22 Sep 2026, 12:00 UTC: 14:00 in Warsaw, 7 min before the tests' now
 */

#define CHARTS_HOUR   1790078400
#define CHARTS_DAY    86400

/* The last time an app may give (ui.proto): the year 9999's last second */

#define CHARTS_LAST   253402300799LL

/****************************************************************************
 * Inline Functions
 ****************************************************************************/

static inline void charts_text(FAR pnut_ui_item_t *item, uint32_t id,
                               FAR const char *label, FAR const char *value,
                               FAR const char *icon)
{
  memset(item, 0, sizeof(*item));
  item->id = id;
  strcpy(item->label, label);
  item->which_value = PNUT_UI_ITEM_TEXT_TAG;
  strcpy(item->value.text, value);
  strcpy(item->icon, icon);
}

static inline void charts_headline(FAR pnut_ui_headline_t *h,
                                   FAR const char *icon,
                                   FAR const char *bold,
                                   FAR const char *one,
                                   FAR const char *two,
                                   FAR const char *three)
{
  memset(h, 0, sizeof(*h));
  strcpy(h->icon, icon);
  strcpy(h->bold, bold);
  h->lines_count = 3;
  strcpy(h->lines[0], one);
  strcpy(h->lines[1], two);
  strcpy(h->lines[2], three);
}

static inline void charts_series(FAR pnut_ui_series_t *s,
                                 FAR const int32_t *values, int count,
                                 uint32_t decimals, FAR const char *unit)
{
  memset(s, 0, sizeof(*s));
  memcpy(s->values, values, count * sizeof(values[0]));
  s->values_count = count;
  s->decimals = decimals;
  strcpy(s->unit, unit);
}

static inline void charts_note(FAR pnut_ui_chart_t *c, int group,
                               uint32_t window, FAR const char *label,
                               FAR const char *value)
{
  FAR pnut_ui_chart_notes_t *g = &c->notes[group];

  c->notes_count = c->notes_count > group ? c->notes_count : group + 1;
  g->window = window;
  strcpy(g->notes[g->notes_count].label, label);
  strcpy(g->notes[g->notes_count].value, value);
  g->notes_count++;
}

/* A forecast's 48 hours, 24 at a time: a temperature, and the rain, in
 * tenths of a millimetre
 */

static inline void charts_forecast(FAR pnut_ui_chart_t *c, uint32_t id)
{
  static const int32_t temps[48] =
  {
    4, 4, 4, 3, 3, 3, 2, 2, 2, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 2, 4, 5, 6, 6,
    6, 5, 5, 4, 3, 2, 1, 0, -1, -1, -2, -2, -3, -3, -3, -4, -4, -3, -2, 0,
    1, 2, 3, 3
  };

  static const int32_t rain[48] =
  {
    0, 0, 2, 5, 8, 10, 7, 5, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 3, 4, 2, 0, 0, 0, 0, 0
  };

  memset(c, 0, sizeof(*c));
  c->id = id;
  c->start = CHARTS_HOUR;
  c->step = 3600;
  c->has_line = true;
  charts_series(&c->line, temps, 48, 0, "\xc2\xb0");
  c->has_bars = true;
  charts_series(&c->bars, rain, 48, 1, " mm");
  c->window = 24;
  c->label_every = 3;
  strcpy(c->source, "Example data");
}

/* The battery each half hour of the last 24, all of it at once: a line
 * alone
 */

static inline void charts_battery(FAR pnut_ui_chart_t *c, uint32_t id)
{
  static const int32_t level[48] =
  {
    81, 80, 80, 79, 77, 74, 73, 73, 72, 70, 66, 61, 58, 57, 56, 56, 55, 55,
    55, 54, 54, 53, 53, 53, 52, 52, 52, 51, 51, 51, 60, 72, 84, 93, 98, 100,
    100, 99, 97, 95, 92, 90, 88, 83, 79, 76, 74, 72
  };

  memset(c, 0, sizeof(*c));
  c->id = id;
  c->start = CHARTS_HOUR - 47 * 1800;
  c->step = 1800;
  c->has_line = true;
  charts_series(&c->line, level, 48, 0, " %");
  c->label_every = 8;
}

#endif /* __PNUT_OS_TESTS_UNIT_FAKE_CHARTS_H */
