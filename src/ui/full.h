/****************************************************************************
 * pnut-os/src/ui/full.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_UI_FULL_H
#define __PNUT_OS_UI_FULL_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <lvgl/lvgl.h>

#include <pnut/compiler.h>
#include <pnut/timer.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A tap on the screen outside its softkeys: the block's id its screen is
 * told
 */

#define FULL_TAP  0xfd00

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct screen_s;

/* The system UI's own full screen of layer 5 (RFC 0037), as the canvas
 * draws an alarm ringing (Clock-Ringing) and a call on a locked phone
 * (Cat-Call-Locked): no header, so that no app's screen can pass for it,
 * but a line of the device's state (Focus's moon and Wi-Fi's icon; the
 * time and the battery's level); in the middle, a label in capitals, a
 * large line, a line and a note; the softkeys, the middle one boxed and
 * held: a touch on it held a second is the screen's UI_ACT_HOLD, let go
 * sooner its UI_ACT_SOFT_MIDDLE, as the keys are on a screen that takes
 * holds (keymap.h).  A tap anywhere else above the softkeys is a block of
 * FULL_TAP.  Its screen class is full (ui.h), and keeps this in its
 * state.
 */

struct full_s
{
  FAR struct screen_s *screen;
  FAR lv_obj_t *icons;
  FAR lv_obj_t *clock;
  FAR lv_obj_t *label;
  FAR lv_obj_t *big;
  FAR lv_obj_t *line;
  FAR lv_obj_t *note;
  FAR lv_obj_t *keys;
  FAR struct pnut_timer_s *hold;  /* The middle softkey touched, held */
  bool held;                      /* ... long enough: its release nothing */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* Its parts on the screen, the large line in font; the softkeys (empty:
 * none), the middle one held
 */

void full_build(FAR struct screen_s *s, FAR struct full_s *f,
                FAR const lv_font_t *font);
void full_keys(FAR struct full_s *f, FAR const char *left,
               FAR const char *middle, FAR const char *right);

/* Its texts: the label (shown in capitals), the large line, the line, the
 * note; NULL or empty takes no room
 */

void full_set(FAR struct full_s *f, FAR const char *label,
              FAR const char *big, FAR const char *line,
              FAR const char *note);

/* The line of the device's state, as it is now; the screen's status() */

void full_status(FAR struct full_s *f);

/* Its touch let go of: the screen's leave() */

void full_leave(FAR struct full_s *f);

/* Text in capitals, as the canvas's small labels (the full screen's
 * label, the Month's day): ASCII, Latin-1 and Latin Extended-A, the
 * letters the fonts' text holds (Polish, French); other characters as
 * they are.  Cut to size at a character's end, never inside it.
 */

void full_caps(FAR char *out, size_t size, FAR const char *in);

/* For tests: the texts drawn, the status line's ("06:30 84%") */

FAR const char *full_clock(FAR const struct full_s *f);

#endif /* __PNUT_OS_UI_FULL_H */
