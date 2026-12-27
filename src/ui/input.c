/****************************************************************************
 * pnut-os/src/ui/input.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Input (RFC 0027): the keys and touches of the devices Board's
 * description names, as the system UI's actions.
 *
 * A key goes through the key map (keymap.c) and reaches the object with
 * the keypad group's focus as LV_EVENT_KEY: UI_KEY(action), or the
 * character typed.  LVGL's keypad is fed a press and a release at once, so
 * that LVGL's own long press and repeat never happen: repeat is Input's,
 * from a timer of the loop, which reads the keys already waiting on the
 * keyboards before it judges a key held; each repeat is marked one, for a
 * screen that takes a key held as one press (input_repeated: a Grid).
 * Touches reach LVGL as a pointer, read when they come (event mode: no
 * polling).  Each key opens the redraw's gathering window first, so what
 * it changes is drawn with the keys that follow it within half a second.
 *
 * A key from the developer shell's virtual keyboard is marked (RFC 0027),
 * and so are its hold, its repeats and its short press owed, which Input
 * sends later: the mark is kept with the queued key and the held one, and
 * screens read it while LVGL hands the key out (input_injected).  The
 * shell's keys have modifiers and a held key of their own, apart from the
 * keyboards' (input_src_s).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>
#include <unistd.h>

#include "glue.h"
#include "input.h"

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void input_arm(FAR struct input_src_s *src);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void input_read_keypad(FAR lv_indev_t *indev,
                              FAR lv_indev_data_t *data)
{
  FAR struct input_s *in = lv_indev_get_user_data(indev);
  FAR struct input_key_s *k;

  if (in->count == 0)
    {
      data->key    = in->last;
      data->state  = LV_INDEV_STATE_RELEASED;
      in->repeated = false;
      in->injected = false;
      return;
    }

  k = &in->queue[in->head];
  in->head = (in->head + 1) % INPUT_QUEUE;
  in->count--;
  in->last     = k->key;
  in->repeated = k->repeat;
  in->injected = k->injected;
  data->key    = k->key;
  data->state  = k->pressed ? LV_INDEV_STATE_PRESSED :
                              LV_INDEV_STATE_RELEASED;
}

static void input_read_pointer(FAR lv_indev_t *indev,
                               FAR lv_indev_data_t *data)
{
  FAR struct input_s *in = lv_indev_get_user_data(indev);

  data->point.x = in->x;
  data->point.y = in->y;
  data->state   = in->down ? LV_INDEV_STATE_PRESSED :
                             LV_INDEV_STATE_RELEASED;
}

/* The keys queued, given to LVGL.  LVGL may not read at all (the keypad
 * disabled, a screen loading with an animation): what it does not take is
 * dropped.
 */

static void input_drain(FAR struct input_s *in)
{
  uint8_t count;

  while (in->count > 0)
    {
      count = in->count;
      lv_indev_read(in->keypad);
      if (in->count == count)
        {
          in->count = 0;
        }
    }
}

/* A key for LVGL, pressed and released, and LVGL told of it; repeat, a
 * held key's repeat; injected, from the developer's shell.  Each queued
 * key keeps its own marks.  A key sent while LVGL handles input (from a
 * key's or a tap's handler) is queued, and delivered once that is over:
 * LVGL's input processing is not re-entrant.
 */

static void input_send(FAR struct input_s *in, uint8_t action, uint32_t ch,
                       bool repeat, bool injected)
{
  uint32_t key = action == UI_ACT_CHAR ? ch : UI_KEY(action);
  FAR struct input_key_s *k;
  int i;

  if (in->keypad == NULL || in->count + 2 > INPUT_QUEUE)
    {
      return;
    }

  for (i = 0; i < 2; i++)
    {
      k = &in->queue[(in->head + in->count) % INPUT_QUEUE];
      k->key      = key;
      k->pressed  = i == 0;
      k->repeat   = repeat;
      k->injected = injected;
      in->count++;
    }

  if (!in->sending)
    {
      in->sending = true;
      display_input(in->config.display);
      input_drain(in);
      in->repeated = false;
      in->injected = false;
      in->sending = false;
    }
}

/* A source's held key let go, nothing sent for it; every source's */

static void input_stop_repeat(FAR struct input_src_s *src)
{
  keyrepeat_release(&src->repeat);
  if (src->timer != NULL)
    {
      pnut_timer_cancel(src->in->loop, src->timer);
      src->timer = NULL;
    }
}

static void input_stop_repeats(FAR struct input_s *in)
{
  int i;

  for (i = 0; i < INPUT_SOURCES; i++)
    {
      input_stop_repeat(&in->src[i]);
    }
}

static void input_repeat(FAR struct pnut_loop_s *loop,
                         FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct input_src_s *src = arg;
  FAR struct input_s *in = src->in;
  bool hold;

  src->timer = NULL;

  /* The keys waiting on the keyboards first.  The loop may come to this
   * timer late, the key's release already waiting (keyboard events carry
   * no time, and epoll may give the timer first): let go, it was not held
   * (choice 2B: a tap on Enter never calls 112 as held).  A key let go
   * just after its hold was due but read after it is taken as tapped:
   * the safe way, the owner holds it again.
   */

  if (in->pending != NULL)
    {
      in->pending(in);
    }

  /* A repeat, or a key's hold action, sent once: no repeat.  Marked as
   * its source's: no key is in hand here.
   */

  hold = src->repeat.hold != UI_ACT_NONE;
  if (keyrepeat_fire(&src->repeat, glue_now()))
    {
      input_send(in, src->repeat.action, src->repeat.ch, !hold,
                 src->injected);
    }

  input_arm(src);
}

/* A source's held key's next repeat */

static void input_arm(FAR struct input_src_s *src)
{
  uint64_t now = glue_now();

  if (src->timer != NULL)
    {
      pnut_timer_cancel(src->in->loop, src->timer);
      src->timer = NULL;
    }

  if (src->repeat.held)
    {
      pnut_timer_start(src->in->loop, src->repeat.due > now ?
                       (uint32_t)(src->repeat.due - now) : 0, 0,
                       input_repeat, src, &src->timer);
    }
}

/* LVGL's input devices and group gone, those made */

static void input_detach(FAR struct input_s *in)
{
  if (in->pointer != NULL)
    {
      lv_indev_delete(in->pointer);
      in->pointer = NULL;
    }

  if (in->keypad != NULL)
    {
      lv_indev_delete(in->keypad);
      in->keypad = NULL;
    }

  if (in->group != NULL)
    {
      lv_group_delete(in->group);
      in->group = NULL;
    }

  in->count = 0;
}

static int input_start(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct input_s *in = (FAR struct input_s *)module;
  int ret = 0;

  /* LVGL's input devices belong to a display: made now if the screen is
   * open, or by input_attach() once it is
   */

  in->loop = loop;
  if (lv_display_get_default() != NULL)
    {
      ret = input_attach(in);
    }

  pnut_module_ready(module);
  return ret;
}

static void input_stop(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct input_s *in = (FAR struct input_s *)module;

  input_stop_repeats(in);
  input_dev_close(in);
  input_detach(in);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void input_init(FAR struct input_s *in, FAR const struct input_config_s *c)
{
  int i;

  memset(in, 0, sizeof(*in));
  in->config       = *c;
  in->finger       = -1;
  in->module.name  = "input";
  in->module.start = input_start;
  in->module.stop  = input_stop;
  for (i = 0; i < INPUT_SOURCES; i++)
    {
      in->src[i].in       = in;
      in->src[i].injected = i == 1;
    }
}

void input_key_from(FAR struct input_s *in, uint32_t code, bool special,
                    bool press, bool injected)
{
  FAR struct input_src_s *src = &in->src[injected ? 1 : 0];
  struct keymap_state_s state;
  struct keymap_result_s r;
  uint8_t owed;

  /* Before LVGL's input devices exist (the screen not open yet) keys mean
   * nothing
   */

  if (in->keypad == NULL)
    {
      return;
    }

  /* The UI's state with this source's own modifiers: the shell's Find
   * never makes the owner's E an Open, nor the owner's Shift the shell's
   * Space a page back
   */

  state       = in->state;
  state.shift = src->shift;
  state.alt   = src->alt;
  state.find  = src->find;
  keymap_key(&state, code, special, press, &r);
  src->shift  = state.shift;
  src->alt    = state.alt;
  src->find   = state.find;

  if (!press)
    {
      /* A key with a hold action let go sooner: its short press now.  A
       * release of the other source's never ends it.
       */

      if (src->repeat.held && code == src->held &&
          special == src->held_special)
        {
          owed = keyrepeat_release(&src->repeat);
          input_stop_repeat(src);
          if (owed != UI_ACT_NONE)
            {
              input_send(in, owed, 0, false, src->injected);
            }
        }

      return;
    }

  /* Any key the owner presses, a modifier or one that sends nothing
   * included, ends what the shell holds or repeats, sending nothing for
   * it: a key the shell left held never repeats over the owner's.  The
   * shell's key never ends the owner's.
   */

  if (!injected)
    {
      input_stop_repeat(&in->src[1]);
    }

  /* A character LVGL takes for one of its keys (Tab, Enter, Esc...) is
   * never typed: the keyboard gives those as special keys.  Nor is a code
   * past Unicode, which LVGL would hand out as one of the UI's actions
   * (keymap.c refuses it already).
   */

  if (r.action == UI_ACT_NONE ||
      (r.action == UI_ACT_CHAR &&
       (r.ch < 0x20 || r.ch == 0x7f || r.ch >= UI_KEY(0))))
    {
      return;
    }

  /* Another key of the source ends its repeat; so does one a screen sends
   * from a key's or a tap's handler, as a real key would.  A key with a
   * hold action (Home) sends nothing yet: its hold, or its short press
   * when let go; another key pressed meanwhile drops both, but Enter in a
   * Readout's line: it was tapped, and is sent first (a sum's Enter typed
   * over by the next key is not lost).
   */

  if (src->repeat.held && src->repeat.hold == UI_ACT_CONFIRM_HELD)
    {
      owed = keyrepeat_release(&src->repeat);
      input_stop_repeat(src);
      input_send(in, owed, 0, false, src->injected);
    }

  keyrepeat_press(&src->repeat, glue_now(), &r);
  src->held         = code;
  src->held_special = special;
  input_arm(src);
  if (r.hold == UI_ACT_NONE)
    {
      input_send(in, r.action, r.ch, false, injected);
    }
}

void input_key(FAR struct input_s *in, uint32_t code, bool special,
               bool press)
{
  input_key_from(in, code, special, press, false);
}

void input_touch(FAR struct input_s *in, int16_t x, int16_t y, bool down)
{
  if (in->pointer == NULL || in->sending)
    {
      return;
    }

  in->sending = true;
  display_input(in->config.display);
  in->x    = x;
  in->y    = y;
  in->down = down;
  lv_indev_read(in->pointer);

  /* Keys a tap's handler sent */

  input_drain(in);
  in->repeated = false;
  in->injected = false;
  in->sending = false;
}

void input_touch_point(FAR struct input_s *in, uint8_t id, bool down,
                       bool valid, int16_t x, int16_t y)
{
  if (!valid)
    {
      x = in->x;
      y = in->y;
    }

  if (down)
    {
      if (in->finger < 0)
        {
          in->finger = id;
        }

      if (in->finger == id && valid)
        {
          input_touch(in, x, y, true);
        }
    }
  else if (in->finger == id)
    {
      in->finger = -1;
      input_touch(in, x, y, false);
    }
}

void input_typing(FAR struct input_s *in, bool typing)
{
  if (!typing)
    {
      in->state.line  = false;
      in->state.board = false;
    }

  if (in->state.typing != typing)
    {
      input_stop_repeats(in);
      in->state.typing = typing;
      if (in->config.display != NULL)
        {
          display_typing(in->config.display, typing);
        }
    }
}

void input_line(FAR struct input_s *in, bool line)
{
  in->state.line = line && in->state.typing;
}

void input_board(FAR struct input_s *in, bool board)
{
  in->state.board = board && in->state.typing;
}

void input_holding(FAR struct input_s *in, bool holding)
{
  if (in->state.holding != holding)
    {
      input_stop_repeats(in);
      in->state.holding = holding;
    }
}

void input_forget(FAR struct input_s *in)
{
  input_stop_repeats(in);         /* Every source's key in flight */

  /* A touch down: nothing more of it until it is lifted (none down, the
   * next touch is taken as ever)
   */

  if (in->pointer != NULL && in->down)
    {
      lv_indev_reset(in->pointer, NULL);
      lv_indev_wait_release(in->pointer);
    }
}

bool input_repeated(FAR const struct input_s *in)
{
  return in->repeated;
}

bool input_injected(FAR const struct input_s *in)
{
  return in->injected;
}

bool input_by_hand(FAR const struct input_s *in)
{
  return !in->injected && (in->sending || in->down);
}

int input_attach(FAR struct input_s *in)
{
  if (in->keypad != NULL)
    {
      return 0;
    }

  in->group   = lv_group_create();
  in->keypad  = lv_indev_create();
  in->pointer = lv_indev_create();
  if (in->group == NULL || in->keypad == NULL || in->pointer == NULL)
    {
      input_detach(in);
      return -ENOMEM;
    }

  lv_indev_set_type(in->keypad, LV_INDEV_TYPE_KEYPAD);
  lv_indev_set_user_data(in->keypad, in);
  lv_indev_set_read_cb(in->keypad, input_read_keypad);
  lv_indev_set_mode(in->keypad, LV_INDEV_MODE_EVENT);
  lv_indev_set_group(in->keypad, in->group);

  lv_indev_set_type(in->pointer, LV_INDEV_TYPE_POINTER);
  lv_indev_set_user_data(in->pointer, in);
  lv_indev_set_read_cb(in->pointer, input_read_pointer);
  lv_indev_set_mode(in->pointer, LV_INDEV_MODE_EVENT);
  return 0;
}

FAR lv_group_t *input_group(FAR struct input_s *in)
{
  return in->group;
}

void input_set_layout(FAR struct input_s *in, FAR const char *layout)
{
  strlcpy(in->layout, layout != NULL ? layout : "", sizeof(in->layout));
  in->state.layout = in->layout[0] != '\0' ? in->layout : NULL;
}

FAR const char *input_layout(FAR struct input_s *in)
{
  return in->layout;
}

void input_dev_close(FAR struct input_s *in)
{
  while (in->ndevs > 0)
    {
      in->ndevs--;
      pnut_loop_unwatch(in->loop, in->devs[in->ndevs].fd);
      close(in->devs[in->ndevs].fd);
    }
}
