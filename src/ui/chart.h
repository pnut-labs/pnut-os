/****************************************************************************
 * pnut-os/src/ui/chart.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_UI_CHART_H
#define __PNUT_OS_UI_CHART_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <lvgl/lvgl.h>
#include <pnut/compiler.h>

#include "pnut/ui.pb.h"

#include "status.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A chart's points and a window's notes, at most (ui.proto); its height
 * without the notes under it
 */

#define CHART_POINTS \
  (sizeof(((FAR pnut_ui_series_t *)0)->values) / \
   sizeof(((FAR pnut_ui_series_t *)0)->values[0]))
#define CHART_NOTES \
  (sizeof(((FAR pnut_ui_chart_notes_t *)0)->notes) / \
   sizeof(((FAR pnut_ui_chart_notes_t *)0)->notes[0]))
#define CHART_H         122

/* The most decimals of a number an app gives (UiQuantity, UiSeries) */

#define CHART_DECIMALS  4

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A series' scale: its lowest and highest value over every point, and
 * both as they are written; none without points
 */

struct chart_scale_s
{
  bool any;
  int32_t lo;
  int32_t hi;
  char lo_text[48];
  char hi_text[48];
};

/* A chart of an app's Detail (UiChart, RFC 0037): as the app last gave it;
 * another place's clock, where the app gives one (placed), else the
 * owner's, the status's; the window shown, from 0, the windows, the points
 * each shows; the time the points are counted from (chart_first()); its
 * line's and its bars' scale; the window's days as named, the source as
 * shown; each place's time, in minutes of its day, or its day of the month
 * (daily); the place at now, or -1; its parts: the block, the plot in it,
 * and the notes under that.
 */

struct chart_s
{
  pnut_ui_chart_t in;
  FAR const struct ui_status_s *status;
  struct pnut_tz_s tz;
  bool placed;
  uint8_t window;
  uint8_t windows;
  uint8_t per;
  int64_t first;
  bool daily;
  int8_t now;
  struct chart_scale_s line;
  struct chart_scale_s bars;
  char days[48];
  char source[sizeof(((FAR pnut_ui_chart_t *)0)->source) * 4];
  int16_t times[CHART_POINTS];
  uint64_t starts;                /* The places on another day than the
                                   * one before, a bit each */
  FAR lv_obj_t *block;
  FAR lv_obj_t *plot;
  FAR lv_obj_t *notes[CHART_NOTES];
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* Whether an app's chart holds together (ui.proto's UiChart) */

bool chart_ok(FAR const pnut_ui_chart_t *in);

/* The chart's block, made last in parent: a chart, with a block's id, no
 * window drawn yet (chart_set())
 */

void chart_make(FAR struct chart_s *ch, FAR lv_obj_t *parent, uint16_t id,
                FAR const struct ui_status_s *status);

/* Show a chart that holds together, from its window of that number (from
 * 1; 0: the app's own, past the last: the last)
 */

void chart_set(FAR struct chart_s *ch, FAR const pnut_ui_chart_t *in,
               uint32_t window);

/* The window moved by one, back (-1) or on (1): whether there is one */

bool chart_move(FAR struct chart_s *ch, int by);

/* A minute passed, or the owner's zone changed: drawn again only where the
 * dot at now, or the times, moved
 */

void chart_tick(FAR struct chart_s *ch);

#endif /* __PNUT_OS_UI_CHART_H */
