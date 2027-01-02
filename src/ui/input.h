/****************************************************************************
 * pnut-os/src/ui/input.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_UI_INPUT_H
#define __PNUT_OS_UI_INPUT_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <lvgl/lvgl.h>

#include <pnut/compiler.h>
#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/timer.h>

#include "display.h"
#include "keymap.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Keys given to LVGL and not read yet: a press and a release each */

#define INPUT_QUEUE  16

/* The input devices Board's description names (RFC 0024), at most */

#define INPUT_DEVICES  4

/* The sources of keys, each with its own modifiers, hold and repeat: the
 * keyboards (0) and the developer shell's virtual keyboard (1)
 */

#define INPUT_SOURCES  2

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct input_config_s
{
  FAR struct display_s *display;  /* Told of every key */
};

struct input_key_s
{
  uint32_t key;                   /* LVGL's: UI_KEY(action), a character */
  bool pressed;
  bool repeat;                    /* A held key's repeat, not a press */
  bool injected;                  /* From the developer's shell */
};

/* What a device read by input_dev.c is: a keyboard (the keys, the
 * function keys), a touch screen, or the virtual keyboard the developer
 * shell's keys come through (RFC 0027, Testing), whose keys Input marks
 * as the shell's
 */

enum input_dev_kind_e
{
  INPUT_DEV_KEYS = 0,
  INPUT_DEV_TOUCH,
  INPUT_DEV_INJECTED
};

struct input_dev_s
{
  int fd;
  enum input_dev_kind_e kind;
};

/* What a source of keys holds down and repeats: the keyboards', and the
 * developer shell's virtual keyboard's (RFC 0027), kept apart, so that
 * neither's Shift, Alt or Find changes what the other's keys mean, and a
 * key of the shell's never ends, nor turns into a tap, a key the owner
 * holds
 */

struct input_s;

struct input_src_s
{
  FAR struct input_s *in;
  bool injected;                  /* The shell's: its keys are marked */
  bool shift;                     /* Its modifiers held */
  bool alt;
  bool find;
  struct keyrepeat_s repeat;
  uint32_t held;                  /* Its repeating key's code */
  bool held_special;
  FAR struct pnut_timer_s *timer; /* Its next repeat */
};

/* Input (RFC 0027): a module of the system UI's program, the only reader
 * of the input devices.  Keys become the UI's actions (keymap.c) and reach
 * the object with LVGL's focus as LV_EVENT_KEY; held keys repeat; touches
 * reach LVGL as a pointer.  Every key opens the redraw's gathering window.
 */

struct input_s
{
  struct pnut_module_s module;    /* First: "input" */
  struct input_config_s config;
  FAR struct pnut_loop_s *loop;
  struct keymap_state_s state;    /* The UI's: typing, a line, holds,
                                   * the layout (the modifiers are each
                                   * source's) */
  struct input_src_s src[INPUT_SOURCES];
  struct input_key_s queue[INPUT_QUEUE];
  uint8_t head;
  uint8_t count;
  bool repeated;                  /* The key LVGL handles is a repeat */
  bool injected;                  /* ... is from the developer's shell */
  uint32_t last;                  /* The key LVGL read last */
  FAR lv_group_t *group;
  FAR lv_indev_t *keypad;
  FAR lv_indev_t *pointer;
  int16_t x;                      /* The touch, as last read */
  int16_t y;
  int16_t finger;                 /* The finger followed, or -1 */
  bool down;
  bool sending;                   /* Keys going to LVGL */
  char layout[33];                /* The keyboard's, from Board */
  struct input_dev_s devs[INPUT_DEVICES];
  uint8_t ndevs;

  /* The keys already waiting on the keyboards, read at once (input_dev.c
   * sets it; a test may): before a held key's timer acts, so that a key
   * let go while the loop was busy is let go first, never taken as held.
   * NULL: none to read.
   */

  CODE void (*pending)(FAR struct input_s *in);
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

void input_init(FAR struct input_s *in, FAR const struct input_config_s *c);

/* A key pressed or released: a character, or with special set, a
 * keymap_special_e (keymap.h).  From a device, or a test.  With injected,
 * from the developer shell's virtual keyboard (RFC 0027): the key, its
 * hold, its repeats and its short press owed are marked so while LVGL
 * hands them out (input_injected()).  Each source has its own modifiers
 * and its own held key: a release ends a hold of its own source only.  A
 * key of a real keyboard ends a hold or repeat the shell left, sending
 * nothing for it.  input_key() is a key of a real keyboard.
 */

void input_key_from(FAR struct input_s *in, uint32_t code, bool special,
                    bool press, bool injected);
void input_key(FAR struct input_s *in, uint32_t code, bool special,
               bool press);

/* A touch at x, y, down or lifted */

void input_touch(FAR struct input_s *in, int16_t x, int16_t y, bool down);

/* A finger's point, of a sample of several: the first finger down is
 * followed until it lifts, the others are not.  A lift with no position
 * (valid false) is where the finger last was.
 */

void input_touch_point(FAR struct input_s *in, uint8_t id, bool down,
                       bool valid, int16_t x, int16_t y);

/* A text field has the keys, or no longer: letters type */

void input_typing(FAR struct input_s *in, bool typing);

/* The field typed is a Readout's line, or no longer (RFC 0037): Alt and
 * Backspace tapped clears it.  Only while typing: typing off ends it.
 */

void input_line(FAR struct input_s *in, bool line);

/* ... a Board's line, or no longer (RFC 0037): Alt and Backspace the same,
 * Alt+N the notification centre.  Only while typing, the same.
 */

void input_board(FAR struct input_s *in, bool board);

/* A screen on top takes holds (keymap.h's holding: the ringing screen),
 * or no longer
 */

void input_holding(FAR struct input_s *in, bool holding);

/* The key in flight forgotten, and the touch: a full screen new again
 * (ui_load(), ui_arm()) takes nothing pressed before it, neither the
 * short press of a key with a hold let go after it, nor its hold, nor a
 * repeat, nor a tap let go after it.  Without this a key pressed for the
 * screen beneath (Enter to snooze an alarm) and let go once the new one
 * is armed would act on it (answer a call).  So too what lies beneath a
 * screen or a sheet that a key closed (ui.c, ui_key_over()).
 */

void input_forget(FAR struct input_s *in);

/* Whether the key LVGL hands out now (LV_EVENT_KEY's) is a held key's
 * repeat rather than its press: for a screen that takes a key held as one
 * press (a Grid's move), the others repeating as ever.  Outside a key's
 * handling, false.
 */

bool input_repeated(FAR const struct input_s *in);

/* Whether the key LVGL hands out now came from the developer shell's
 * virtual keyboard (RFC 0027), as input_repeated() tells a repeat: the
 * system UI tells the apps so.  Outside a key's handling, and for a tap,
 * false.
 */

bool input_injected(FAR const struct input_s *in);

/* Whether a person's own key or touch is in hand now: a key of a real
 * keyboard LVGL hands out, a tap being handled, or a finger on the glass
 * (a key a screen sends itself while a touch is held, from its timer).
 * Never while a key from the developer's shell is handed out, and not
 * with nothing in hand (a timer, a draw, a key a screen sends with no key
 * or touch in hand).
 */

bool input_by_hand(FAR const struct input_s *in);

/* Make LVGL's keypad and pointer, once the screen is open: Input's start
 * does, if it is by then
 */

int input_attach(FAR struct input_s *in);

/* The group whose focused object gets the keys */

FAR lv_group_t *input_group(FAR struct input_s *in);

/* The keyboard's layout, as Board's description names it ("" for none):
 * which digits its letter keys carry
 */

void input_set_layout(FAR struct input_s *in, FAR const char *layout);
FAR const char *input_layout(FAR struct input_s *in);

/* input_dev.c, the device's alone: open one of the devices Board's
 * description names (the system UI's program asks Board), a keyboard (the
 * keyboard, the function keys) or a touch screen, or the shell's virtual
 * keyboard, and read it on the loop until Input stops
 */

int input_dev_open(FAR struct input_s *in, FAR const char *path,
                   enum input_dev_kind_e kind);
void input_dev_close(FAR struct input_s *in);

#endif /* __PNUT_OS_UI_INPUT_H */
