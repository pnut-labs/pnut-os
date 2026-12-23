/****************************************************************************
 * pnut-os/src/ui/display.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_UI_DISPLAY_H
#define __PNUT_OS_UI_DISPLAY_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <lvgl/lvgl.h>

#include <pnut/compiler.h>
#include <pnut/loop.h>
#include <pnut/timer.h>

#include "redraw.h"

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* The screen: send the frame's area to the glass, a full refresh or a
 * partial one.  A negated errno value on failure.
 */

struct display_ops_s
{
  CODE int (*update)(FAR void *arg, int16_t x, int16_t y, int16_t w,
                     int16_t h, bool full);
};

/* A 1-bit frame, a set bit white, the leftmost pixel the byte's top bit:
 * the e-paper's (RFC 0024: Board's screen, depth 1)
 */

struct display_config_s
{
  FAR uint8_t *frame;
  uint32_t stride;                /* Bytes from a row to the next */
  uint16_t width;                 /* A multiple of 8 */
  uint16_t height;
  FAR const struct display_ops_s *ops;
  FAR void *arg;
};

/* What the display tells its owner: a draw went out and the screen took
 * it (full or not; sent: false when nothing changed, nothing sent), or
 * the owner's key or tap came; and what it asks before a draw: whether the
 * field with the keys holds text being typed (redraw_filled()).  Any may be
 * NULL.
 */

struct display_hooks_s
{
  CODE void (*drawn)(FAR void *arg, bool full, bool sent);
  CODE void (*input)(FAR void *arg);
  CODE bool (*filled)(FAR void *arg);
  FAR void *arg;
};

/* LVGL's display over the frame.  LVGL draws what changed into the frame
 * when the redraw rule says (redraw.h); the screen is updated with the
 * area whose pixels differ, and not at all when none do.
 */

struct display_s
{
  FAR struct pnut_loop_s *loop;
  struct display_config_s config;
  FAR lv_display_t *disp;
  FAR uint8_t *buf;               /* LVGL's: a palette, then the pixels */
  struct redraw_s redraw;
  FAR struct pnut_timer_s *timer; /* The next draw, once */
  int16_t x1;                     /* What differs in this draw, if dirty */
  int16_t y1;
  int16_t x2;
  int16_t y2;
  bool dirty;
  bool stale;                     /* The screen refused an update: the
                                   * next one is the whole frame */
  bool full;                      /* This draw's kind */
  bool sent;                      /* An update went out in this draw */
  bool tried;                     /* One was tried in this draw */
  bool drawing;
  bool app;                       /* Changes now are an app's (how) */
  uint8_t how;                    /* A redraw_app_e */
  uint32_t gather;                /* ... gathered this long */
  uint32_t spacing;               /* ... the app's screen spaced so */
  uint64_t began;                 /* ... since when */
  bool answers;                   /* ... in time after the owner's action:
                                   * its answer */
  struct display_hooks_s hooks;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* Make LVGL's display over the frame, after glue_start() */

int display_open(FAR struct display_s *d, FAR struct pnut_loop_s *loop,
                 FAR const struct display_config_s *config);
void display_close(FAR struct display_s *d);

/* Its owner told of draws and input, from now on */

void display_hooks(FAR struct display_s *d,
                   FAR const struct display_hooks_s *hooks);

/* A key or a tap arrived: changes are gathered for REDRAW_GATHER_MS, and
 * the owner told
 */

void display_input(FAR struct display_s *d);

/* The next draw shows another screen */

void display_screen(FAR struct display_s *d);

/* A text field has the keys, or no longer */

void display_typing(FAR struct display_s *d, bool typing);

/* The owner's own action, told an app, or run on the system UI's own
 * screen, which answers it at once (redraw_action(), redraw_answer())
 */

void display_action(FAR struct display_s *d);
void display_answer(FAR struct display_s *d);

/* An action whose answer tells whether it counts (redraw_answer_by()):
 * until when that is in time, asked as it is told the app; and, between
 * display_app() and its end, that answer: whether it counts, if in time.
 * It alone decides for that request.
 */

uint64_t display_answer_by(FAR const struct display_s *d);
void display_judge(FAR struct display_s *d, uint64_t by, bool counts);

/* What changes between display_app() and display_app_end() is an app's,
 * nobody's key's: drawn as how says (redraw_app(), RFC 0037 E-paper),
 * LVGL's layout done before the end so all of it is counted.  Begun in
 * time after the owner's action, it is the app's answer to it
 * (redraw_request()).  A quiet change is no answer: the app asks no redraw
 * for it.
 */

void display_app(FAR struct display_s *d, int how, uint32_t gather,
                 uint32_t spacing);
void display_app_end(FAR struct display_s *d);

/* Apps switched, or Home: the redraw that changes the screen is a full
 * one (redraw_switch()); taken back; and whether one is told, not drawn
 * yet
 */

void display_switch(FAR struct display_s *d);
void display_unswitch(FAR struct display_s *d);
bool display_switching(FAR const struct display_s *d);

/* An Urgent banner: the next redraw is a full one, the screen changed or
 * not (redraw_flash())
 */

void display_flash(FAR struct display_s *d);

/* Draw what is pending now, not when the rule says: before the frame is
 * read back (the screen command, tests)
 */

void display_draw_now(FAR struct display_s *d);

#endif /* __PNUT_OS_UI_DISPLAY_H */
