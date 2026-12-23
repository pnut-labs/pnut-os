/****************************************************************************
 * pnut-os/src/ui/ui.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The system UI's module (RFC 0019).  It starts LVGL on the loop, asks
 * Board for the screen and the input devices, opens the screen and hands
 * the input devices to Input (RFC 0027), which alone reads them.  It is
 * ready as it starts: it serves no one, and the screen comes when Board
 * answers (a program never ready would keep a firmware update on trial
 * from being confirmed, RFC 0013).
 *
 * It keeps the stack of screens, Home at its foot: each a screen of
 * LVGL's, built by its class (scr_*.c), the only object with the keys'
 * focus while on top.  Keys reach the top screen as the UI's actions,
 * taps on its blocks as their ids; Back pops it unless it says otherwise.
 * The header of the screen on top follows the device's state (status.c).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/param.h>
#include <time.h>
#include <unistd.h>

#include <pnut/log.h>
#include <pnut/timer.h>

#include "app.h"
#include "glue.h"
#include "keymap.h"
#include "blocks.h"
#include "text.h"
#include "theme.h"
#include "ui.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Asking Board again after a call that could not be made */

#define UI_RETRY_MS  1000
#define UI_WIFI      "wifi"
#define UI_TELEPHONY "telephony"
#define UI_POWER     "power"

/* The options' frame, over the screen above its softkeys; their rows' ids,
 * and the id of a tap outside them
 */

#define UI_OPTIONS_X        6
#define UI_OPTIONS_W        (240 - 6 - 10)
#define UI_OPTIONS_HEAD     20
#define UI_OPTIONS_ROW      30
#define UI_OPTIONS_FOOT     40

/* A question's words: as far from the frame as its answers' (X), a gap
 * under the heading and one between the reasons and the system's words;
 * the reasons' bullet, and how far they start after it
 */

#define UI_ASKED_X          6
#define UI_ASKED_Y          4
#define UI_ASKED_GAP_HEAD   2
#define UI_ASKED_GAP_TEXT   3
#define UI_ASKED_W          (UI_OPTIONS_W - 4 - 2 * UI_ASKED_X)
#define UI_ASKED_INDENT     10
#define UI_ASKED_BULLET     4
#define UI_ASKED_BULLET_Y   7

/* The header's title row, between the status bar's icons: covered by a
 * question so tall that its top would cut the title through
 */

#define UI_TITLE_X          16
#define UI_TITLE_Y          17
#define UI_OPTIONS_ID       0xfe00
#define UI_OPTIONS_OUTSIDE  (UI_OPTIONS_ID + UI_OPTIONS)

/* A question's options, a full screen, or the screen beneath one gone,
 * take no input before: not yet drawn
 */

#define UI_ARMED_UNDRAWN    UINT64_MAX

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* LVGL places objects lazily, at the next draw, which may wait for the
 * keys' half second: what a handler built is placed at once, so that a tap
 * meanwhile finds it
 */

void ui_place(FAR struct ui_s *ui)
{
  FAR struct screen_s *s = ui_top(ui);

  if (s != NULL)
    {
      lv_obj_update_layout(s->root);
    }
}

static void ui_header_update(FAR struct ui_s *ui, FAR struct screen_s *s)
{
  struct tm tm;

  if (s->header != NULL)
    {
      ui_local(ui, &tm);
      block_header_status(s->header, &ui->status, &tm);
      block_header_notes(s->header, &ui->notif.view);
    }
}

/* A text field has the keys, or no longer: Input, and Notifications (no
 * banner, no vibration while the owner types)
 */

static void ui_input_typing(FAR struct ui_s *ui, bool typing)
{
  if (ui->config.input != NULL)
    {
      input_typing(ui->config.input, typing);
    }

  if (ui->notif_open)
    {
      notif_typing(&ui->notif, typing);
    }

  if (ui->perm_open && !typing)
    {
      perm_later(&ui->perm);
    }
}

void ui_notes_changed(FAR struct ui_s *ui, bool full)
{
  FAR struct screen_s *s = ui_top(ui);

  if (s == NULL || s->header == NULL)
    {
      return;
    }

  block_header_notes(s->header, &ui->notif.view);
  ui_place(ui);
  if (full && ui->shown)
    {
      display_flash(&ui->display);  /* The screen the same: no switch */
    }
}

/* The device's state changed: the top screen's header, and the screen */

/* The SIM asks for its PIN or PUK: the SIM PIN screen over any screen,
 * unless skipped since it began to ask
 */

static void ui_pin_check(FAR struct ui_s *ui)
{
  FAR const struct ui_status_s *st = &ui->status;
  int i;

  if (!st->has_tel || st->tel.modem != PNUT_TELEPHONY_INFO_MODEM_ON ||
      (st->tel.sim != PNUT_TELEPHONY_INFO_SIM_NEEDS_PIN &&
       st->tel.sim != PNUT_TELEPHONY_INFO_SIM_NEEDS_PUK))
    {
      ui->pin_skipped = false;
      return;
    }

  if (ui->pin_skipped || ui->depth == 0)
    {
      return;
    }

  for (i = 0; i < ui->depth; i++)
    {
      if (ui->stack[i]->cls == &g_scr_pin)
        {
          return;
        }
    }

  /* Beneath the full screens (an alarm ringing, a call), shown once they
   * go
   */

  if (ui_top(ui)->cls->full)
    {
      ui_insert(ui, ui_under(ui), &g_scr_pin, NULL);
      return;
    }

  ui_push(ui, &g_scr_pin, NULL);
}

static void ui_status_changed(FAR void *arg, uint8_t what)
{
  FAR struct ui_s *ui = arg;
  FAR struct screen_s *s = ui_top(ui);

  if (s == NULL)
    {
      return;
    }

  ui_header_update(ui, s);
  if (s->cls->status != NULL)
    {
      s->cls->status(s, what);
    }

  if (what & STATUS_TEL)
    {
      ui_pin_check(ui);
    }

  ui_place(ui);
}

void ui_notifs_changed(FAR struct ui_s *ui)
{
  ui_status_changed(ui, UI_NOTIFS);
}

static void ui_typing_off(FAR struct ui_s *ui)
{
  ui_input_typing(ui, false);
}

/* Wi-Fi's service came (back): the top screen reads its state again */

static void ui_wifi_state(FAR struct pnut_wifi_client_s *client,
                          bool connected, FAR void *arg)
{
  FAR struct ui_s *ui = arg;
  FAR struct screen_s *s = ui_top(ui);

  if (connected && s != NULL && s->cls->status != NULL)
    {
      s->cls->status(s, UI_WIFI_SERVICE);
      ui_place(ui);
    }
}

static void ui_options_tapped(FAR lv_event_t *e)
{
  FAR lv_obj_t *obj = lv_event_get_current_target(e);

  lv_obj_send_event(lv_obj_get_screen(obj), g_ui_event_block,
                    lv_event_get_user_data(e));
}

static uint64_t ui_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* A question still new: its input not taken */

static bool ui_options_arming(FAR struct ui_s *ui)
{
  return ui->options.armed != 0 && ui_ms() < ui->options.armed;
}

/* The options off: after LVGL is done with the key or tap that may be
 * going through them, or at once (now) for an app's request, so that what
 * they leave is drawn as the request asks
 */

static void ui_options_end(FAR struct ui_s *ui, bool now)
{
  FAR struct ui_options_s *o = &ui->options;
  CODE void (*closed)(FAR struct screen_s *s, bool back) = o->closed;

  o->closed = NULL;
  if (o->box != NULL)
    {
      if (now)
        {
          lv_obj_delete(o->catcher);
          lv_obj_delete(o->shadow);
          lv_obj_delete(o->box);
        }
      else
        {
          lv_obj_delete_async(o->catcher);
          lv_obj_delete_async(o->shadow);
          lv_obj_delete_async(o->box);
        }

      o->box     = NULL;
      o->shadow  = NULL;
      o->catcher = NULL;
      if (closed != NULL)
        {
          closed(o->screen, false);
        }

      /* A question that waited for them is asked now */

      if (ui->notif_open)
        {
          notif_options_closed(&ui->notif);
        }

      if (ui->perm_open)
        {
          perm_later(&ui->perm);
        }
    }
}

static void ui_options_close(FAR struct ui_s *ui)
{
  ui_options_end(ui, false);
}

/* The owner closed them, nothing chosen */

static void ui_options_dismiss(FAR struct ui_s *ui)
{
  FAR struct ui_options_s *o = &ui->options;
  CODE void (*closed)(FAR struct screen_s *s, bool back) = o->closed;
  bool open = o->box != NULL;

  o->closed = NULL;
  ui_options_close(ui);
  if (open && closed != NULL)
    {
      closed(o->screen, true);
    }
}

static void ui_options_focus(FAR struct ui_options_s *o, uint8_t focus)
{
  lv_obj_t *label;
  int i;

  o->focus = focus;
  for (i = 0; i < o->count; i++)
    {
      theme_inverted(o->rows[i], i == focus);
      label = lv_obj_get_child(o->rows[i], 0);
      lv_obj_set_style_text_font(label, i == focus ? &g_ui_text_bold :
                                                     &g_ui_text, 0);
    }
}

/* The option above the one highlighted, or below it.  With none yet, S
 * comes in at the first and W at the last.
 */

static void ui_options_move(FAR struct ui_options_s *o, bool down)
{
  if (o->focus == UI_OPTIONS_NONE)
    {
      ui_options_focus(o, down ? 0 : o->count - 1);
    }
  else if (down ? o->focus + 1 < o->count : o->focus > 0)
    {
      ui_options_focus(o, down ? o->focus + 1 : o->focus - 1);
    }
}

static void ui_options_choose(FAR struct ui_s *ui, uint8_t index)
{
  FAR struct ui_options_s *o = &ui->options;
  FAR struct screen_s *s = o->screen;

  if (index == UI_OPTIONS_NONE)
    {
      return;                     /* A question, none highlighted yet */
    }

  /* On a screen of the system UI's own, its answer is this key's redraw;
   * an app is told the option, and answers it (host.c)
   */

  if (s->cls != &g_scr_app)
    {
      display_action(&ui->display);
      display_answer(&ui->display);
    }

  o->closed = NULL;
  ui_options_close(ui);
  if (o->chosen != NULL && index < o->count)
    {
      o->chosen(s, index);
    }
}

/* A key while the options are open: theirs */

static void ui_options_key(FAR struct ui_s *ui, uint8_t action,
                           uint32_t ch)
{
  FAR struct ui_options_s *o = &ui->options;
  int i;

  if (ui_options_arming(ui))
    {
      return;                     /* Meant for the screen beneath */
    }

  switch (action)
    {
      case UI_ACT_CHAR:
        for (i = 0; i < o->count; i++)
          {
            if (o->letters[i] != '\0' && (uint32_t)o->letters[i] == ch)
              {
                ui_options_choose(ui, i);
                return;
              }
          }

        /* Over a text field, whose letters come as letters: one that
         * steers, never an option's, steers them as it would elsewhere
         */

        switch (ch | 0x20)
          {
            case 'w':
              ui_options_move(o, false);
              break;

            case 's':
              ui_options_move(o, true);
              break;

            case 'e':
              ui_options_choose(ui, o->focus);
              break;

            case 'q':
              ui_options_dismiss(ui);
              break;
          }

        break;

      case UI_ACT_UP:
        ui_options_move(o, false);
        break;

      case UI_ACT_DOWN:
        ui_options_move(o, true);
        break;

      case UI_ACT_OPEN:
      case UI_ACT_CONFIRM:
      case UI_ACT_CONFIRM_HELD:   /* Over a Readout's line: as tapped */
      case UI_ACT_SOFT_MIDDLE:
        ui_options_choose(ui, o->focus);
        break;

      case UI_ACT_BACK:
      case UI_ACT_SOFT_RIGHT:
      case UI_ACT_SOFT_LEFT:
      case UI_ACT_OPTIONS:
        ui_options_dismiss(ui);
        break;

      default:
        break;
    }
}

static void ui_key_handle(FAR lv_event_t *e)
{
  FAR struct screen_s *s = lv_event_get_user_data(e);
  uint32_t key = lv_event_get_key(e);
  uint8_t action = UI_KEY_IS_ACTION(key) ? UI_KEY_ACTION(key) : UI_ACT_CHAR;

  if (s != ui_top(s->ui))
    {
      return;
    }

  /* Enter is the primary action, as E, but on an app's List (app.c) and
   * on a full screen (a call's: E flips a tile, Enter opens the keypad)
   */

  if (action == UI_ACT_ENTER && !s->cls->full &&
      (s->cls != &g_scr_app || ui_options_open(s->ui)))
    {
      action = UI_ACT_OPEN;
    }

  /* A full screen (an alarm ringing) takes every key, Home and the
   * centre's too, once it is no longer new
   */

  if (s->cls->full)
    {
      if (ui_ms() >= s->armed && s->cls->key != NULL)
        {
          s->cls->key(s, action, action == UI_ACT_CHAR ? key : 0);
        }

      ui_place(s->ui);
      return;
    }

  /* A full screen just went: the glass still shows it, the key was meant
   * for it (another sleepy press after the snooze)
   */

  if (ui_ms() < s->ui->armed)
    {
      return;
    }

  if (action == UI_ACT_HOME)
    {
      ui_home(s->ui);             /* Never the screen's, nor the app's */
      ui_place(s->ui);
      return;
    }

  /* Alt+N, or a tap on the header: the notification centre, over what
   * is open (Cat-Notify); once: from the history, the centre under it.
   * Never over the SIM PIN screen, which only its own keys leave.
   */

  if (action == UI_ACT_NOTIFS)
    {
      if (s->cls == &g_scr_history && s->ui->depth >= 2 &&
          s->ui->stack[s->ui->depth - 2]->cls == &g_scr_notifs)
        {
          ui_pop(s->ui);
          ui_place(s->ui);
        }
      else if (s->cls != &g_scr_notifs && s->cls != &g_scr_pin)
        {
          ui_options_close(s->ui);
          ui_push(s->ui, &g_scr_notifs, NULL);
          ui_place(s->ui);
        }

      return;
    }

  if (ui_options_open(s->ui))
    {
      ui_options_key(s->ui, action, action == UI_ACT_CHAR ? key : 0);
      ui_place(s->ui);
      return;
    }

  if ((s->cls->key == NULL ||
       !s->cls->key(s, action, action == UI_ACT_CHAR ? key : 0)) &&
      (action == UI_ACT_BACK || action == UI_ACT_SOFT_RIGHT))
    {
      ui_pop(s->ui);
    }

  ui_place(s->ui);
}

/* A key: by hand while it is handled if Input says a person's own key or
 * touch is in hand (never a key of the developer shell's, RFC 0027), for
 * every event an app gets meanwhile; with no Input, never.  What it was
 * before is put back after (a key sent from another's handler), so that
 * no event sent later, with nothing in hand, is by hand.
 */

static void ui_key_event(FAR lv_event_t *e)
{
  FAR struct screen_s *s = lv_event_get_user_data(e);
  FAR struct ui_s *ui = s->ui;
  bool was = ui->by_hand;

  ui->by_hand = ui->config.input != NULL &&
                input_by_hand(ui->config.input);
  ui_key_handle(e);
  ui->by_hand = was;
}

static void ui_block_handle(FAR lv_event_t *e)
{
  FAR struct screen_s *s = lv_event_get_user_data(e);
  uint16_t id = (uint16_t)(uintptr_t)lv_event_get_param(e);

  /* A full screen just went: the tap was meant for it, the glass still
   * shows it
   */

  if (s == ui_top(s->ui) && !s->cls->full && ui_ms() < s->ui->armed)
    {
      return;
    }

  /* While the options are open a tap is theirs, or closes them */

  if (s == ui_top(s->ui) && ui_options_open(s->ui))
    {
      if (ui_options_arming(s->ui))
        {
          return;                 /* Meant for the screen beneath */
        }

      if (id >= UI_OPTIONS_ID && id < UI_OPTIONS_ID + UI_OPTIONS)
        {
          ui_options_choose(s->ui, id - UI_OPTIONS_ID);
        }
      else
        {
          ui_options_dismiss(s->ui);
        }

      ui_place(s->ui);
      return;
    }

  if (s == ui_top(s->ui) && s->cls->full && ui_ms() < s->armed)
    {
      return;                     /* New: meant for the screen beneath */
    }

  if (s == ui_top(s->ui) && s->cls->event != NULL)
    {
      s->cls->event(s, (uint16_t)(uintptr_t)lv_event_get_param(e));
      ui_place(s->ui);
    }
}

/* A tap on a block: by hand while it is handled, as Input says (a tap
 * being handled is a person's own)
 */

static void ui_block_event(FAR lv_event_t *e)
{
  FAR struct screen_s *s = lv_event_get_user_data(e);
  FAR struct ui_s *ui = s->ui;
  bool was = ui->by_hand;

  ui->by_hand = ui->config.input != NULL &&
                input_by_hand(ui->config.input);
  ui_block_handle(e);
  ui->by_hand = was;
}

/* Show a screen of the stack: loaded, with the keys, its header as the
 * device is; the display is told by the caller which change it is
 */

static void ui_load(FAR struct ui_s *ui, FAR struct screen_s *s)
{
  if (ui->config.input != NULL)
    {
      input_holding(ui->config.input, s->cls->full);
    }

  if (s->cls->full)
    {
      ui_arm(s);
    }

  ui_header_update(ui, s);
  lv_group_focus_obj(s->root);
  lv_screen_load(s->root);
  lv_obj_update_layout(s->root);
}

/* Let go of the framebuffer */

static void ui_close_screen(FAR struct ui_s *ui)
{
  if (ui->map != NULL)
    {
      munmap(ui->map, ui->maplen);
      ui->map = NULL;
    }

  if (ui->fd >= 0)
    {
      close(ui->fd);
      ui->fd = -1;
    }
}

/* A draw went to the screen: the glass shows it a refresh later, after
 * the refresh running if there is one (with the others sent meanwhile),
 * or once the refreshes under way end if nothing was sent.  A question
 * drawn takes input UI_ARMED_MS after that; a banner drawn (in the top
 * screen's header) goes at a key or a tap after that.
 */

static void ui_drawn(FAR void *arg, bool full, bool sent)
{
  FAR struct ui_s *ui = arg;
  FAR struct screen_s *s = ui_top(ui);
  uint64_t now = ui_ms();
  uint32_t refresh = full ? (ui->config.glass_full != 0 ?
                             ui->config.glass_full : UI_GLASS_FULL_MS) :
                            (ui->config.glass != 0 ?
                             ui->config.glass : UI_GLASS_MS);
  uint64_t glass;

  if (ui->panel_next != 0 && now >= ui->panel_end)
    {
      ui->panel_end  = ui->panel_next;      /* The one waiting began */
      ui->panel_next = 0;
    }

  if (!sent)
    {
      glass = MAX(now, MAX(ui->panel_end, ui->panel_next));
    }
  else if (now >= ui->panel_end)
    {
      ui->panel_end = now + refresh;
      glass = ui->panel_end;
    }
  else
    {
      ui->panel_next = MAX(ui->panel_next, ui->panel_end + refresh);
      glass = ui->panel_next;
    }

  if (ui->options.box != NULL && ui->options.armed == UI_ARMED_UNDRAWN)
    {
      ui->options.armed = glass + (ui->config.armed != 0 ?
                                   ui->config.armed : UI_ARMED_MS);
    }

  if (s != NULL && s->cls->full && s->armed == UI_ARMED_UNDRAWN)
    {
      s->armed = glass + (ui->config.armed != 0 ? ui->config.armed :
                                                  UI_ARMED_MS);
    }

  if (ui->armed == UI_ARMED_UNDRAWN)
    {
      ui->armed = glass + (ui->config.armed != 0 ? ui->config.armed :
                                                   UI_ARMED_MS);
    }

  if (ui->notif_open && s != NULL && s->header != NULL)
    {
      notif_drawn(&ui->notif, glass);
    }
}

/* The owner's key or tap, anywhere: the banner goes, if shown */

static void ui_input_came(FAR void *arg)
{
  FAR struct ui_s *ui = arg;

  if (ui->notif_open)
    {
      notif_key(&ui->notif);
    }
}

/* Before a draw: whether the field with the keys holds text being typed.
 * The system UI's own fields are taken as so.
 */

static bool ui_filled(FAR void *arg)
{
  FAR struct ui_s *ui = arg;
  FAR struct screen_s *s = ui_top(ui);

  return s != NULL && s->typing && (s->cls != &g_scr_app || app_filled(s));
}

/* The screen is open: Input's devices, then the screens */

static int ui_show(FAR struct ui_s *ui,
                   FAR const struct display_config_s *screen)
{
  struct display_hooks_s hooks;
  int ret;

  ret = display_open(&ui->display, ui->module.loop, screen);
  if (ret < 0)
    {
      pnut_log(&ui->module, PNUT_LOG_ERROR, "No display: %d", ret);
      return ret;
    }

  memset(&hooks, 0, sizeof(hooks));
  hooks.drawn = ui_drawn;
  hooks.input = ui_input_came;
  hooks.filled = ui_filled;
  hooks.arg   = ui;
  display_hooks(&ui->display, &hooks);

  /* The screen shows without input rather than not at all */

  ui->shown = true;
  ret = input_attach(ui->config.input);
  if (ret < 0)
    {
      pnut_log(&ui->module, PNUT_LOG_ERROR, "No input: %d", ret);
    }

  /* The first draw is a full refresh, as a switch is: the glass shows the
   * boot screen (src/boot), or what this program drew before it was
   * started again, and a partial refresh over it would leave its ghost on
   * Home.  Before the boot screen the driver's clear, its first refresh
   * after a reset, hid that.
   */

  display_switch(&ui->display);
  ret = ui_push(ui, &g_scr_home, NULL);
  ui_pin_check(ui);
  if (ui->ring_open)
    {
      ring_check(&ui->ring);      /* An alarm rang before the screen */
    }

  if (ui->calls_open)
    {
      callscr_check(&ui->calls);  /* A call came before the screen */
    }

  return ret;
}

static FAR const pnut_board_part_t *
ui_part(FAR const pnut_board_description_t *description,
        pnut_board_part_kind_t kind)
{
  pb_size_t i;

  for (i = 0; i < description->parts_count; i++)
    {
      if (description->parts[i].kind == kind &&
          description->parts[i].device[0] != '\0')
        {
          return &description->parts[i];
        }
    }

  return NULL;
}

static void ui_open_input(FAR struct ui_s *ui,
                          FAR const pnut_board_description_t *out,
                          pnut_board_part_kind_t kind,
                          enum input_dev_kind_e dev)
{
  FAR const pnut_board_part_t *part = ui_part(out, kind);
  int ret;

  if (part == NULL)
    {
      return;
    }

  ret = ui->config.open_input(ui->config.input, part->device, dev);
  if (ret < 0)
    {
      pnut_log(&ui->module, PNUT_LOG_WARNING, "Cannot open %s: %d",
               part->device, ret);
    }
}

static void ui_board(FAR struct pnut_board_client_s *client,
                     bool connected, FAR void *arg);

static void ui_ask_again(FAR struct pnut_loop_s *loop,
                         FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct ui_s *ui = arg;

  ui->retry = NULL;
  if (ui->board_open)
    {
      ui_board(&ui->board, true, ui);
    }
}

static void ui_described(FAR struct pnut_board_client_s *client,
                         int status,
                         FAR const pnut_board_description_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct ui_s *ui = arg;
  FAR const pnut_board_part_t *part;
  struct display_config_s screen;
  int ret;

  if (status == PNUT_STATUS_TIMEOUT ||
      (status == PNUT_STATUS_UNAVAILABLE && err == NULL))
    {
      pnut_log(&ui->module, PNUT_LOG_WARNING,
               "No answer from Board: status %d; asking again", status);
      if (status == PNUT_STATUS_TIMEOUT)
        {
          ui_board(client, true, ui);
        }

      return;
    }

  pnut_board_disconnect(&ui->board);
  ui->board_open = false;
  if (status != PNUT_STATUS_OK || out == NULL)
    {
      pnut_log(&ui->module, PNUT_LOG_ERROR,
               "No description from Board: status %d; no screen", status);
      return;
    }

  part = ui_part(out, PNUT_BOARD_PART_KIND_SCREEN);
  if (part == NULL || ui->config.open_screen == NULL)
    {
      pnut_log(&ui->module, PNUT_LOG_ERROR, "The device has no screen");
      return;
    }

  memset(&screen, 0, sizeof(screen));
  ret = ui->config.open_screen(part->device, &screen, &ui->maplen);
  if (ret < 0)
    {
      pnut_log(&ui->module, PNUT_LOG_ERROR, "Cannot open %s: %d",
               part->device, ret);
      return;
    }

  ui->fd  = ret;
  ui->map = screen.frame;
  if (ui_show(ui, &screen) < 0)
    {
      ui_close_screen(ui);
      return;
    }

  if (ui->config.open_input == NULL)
    {
      return;
    }

  /* The touch controller's first open (the function keys' device on the
   * T-Deck Max) resets and wakes it: about 60 ms of the loop, once
   */

  ui_open_input(ui, out, PNUT_BOARD_PART_KIND_KEYBOARD, INPUT_DEV_KEYS);
  ui_open_input(ui, out, PNUT_BOARD_PART_KIND_FUNCTION_KEYS,
                INPUT_DEV_KEYS);
  ui_open_input(ui, out, PNUT_BOARD_PART_KIND_TOUCH, INPUT_DEV_TOUCH);

  /* The shell's virtual keyboard, which an image may not have: the UI
   * goes on without it, and keys says so
   */

  if (ui->config.injected != NULL)
    {
      ret = ui->config.open_input(ui->config.input, ui->config.injected,
                                  INPUT_DEV_INJECTED);
      if (ret < 0)
        {
          pnut_log(&ui->module, PNUT_LOG_DEBUG, "No virtual keyboard: %d",
                   ret);
        }
    }

  part = ui_part(out, PNUT_BOARD_PART_KIND_KEYBOARD);
  if (part != NULL && part->which_detail == PNUT_BOARD_PART_KEYBOARD_TAG)
    {
      input_set_layout(ui->config.input, part->detail.keyboard.layout);
    }
}

static void ui_board(FAR struct pnut_board_client_s *client,
                     bool connected, FAR void *arg)
{
  FAR struct ui_s *ui = arg;
  pnut_board_describe_request_t req;
  int ret;

  if (!connected)
    {
      return;
    }

  memset(&req, 0, sizeof(req));
  ret = pnut_board_describe(client, &req, 0, ui_described, ui);

  /* Not connected: the library connects again, and calls this again */

  if (ret < 0 && ret != -ENOTCONN && ui->retry == NULL)
    {
      pnut_log(&ui->module, PNUT_LOG_WARNING,
               "Cannot ask Board: %d; again in %d ms", ret, UI_RETRY_MS);
      pnut_timer_start(ui->module.loop, UI_RETRY_MS, 0, ui_ask_again, ui,
                       &ui->retry);
    }
}

/* A screen's state lives as long as its LVGL screen */

static void ui_root_deleted(FAR lv_event_t *e)
{
  lv_free(lv_event_get_user_data(e));
}

/* The top screen gone, without loading the one below.  A screen popped by
 * its own key or tap is still in LVGL's hands: it is deleted once LVGL is
 * done with it (async), its handlers left in place (LVGL is still going
 * through them) but no longer the top's.
 */

static void ui_drop_screen(FAR struct ui_s *ui, FAR struct screen_s *s,
                           bool async)
{
  if (s->cls->leave != NULL)
    {
      s->cls->leave(s);
    }

  lv_group_remove_obj(s->root);
  if (async)
    {
      lv_obj_delete_async(s->root);
    }
  else
    {
      lv_obj_delete(s->root);
    }
}

static void ui_drop(FAR struct ui_s *ui, bool async)
{
  ui_drop_screen(ui, ui->stack[--ui->depth], async);
}

/* A new screen of a class, with its LVGL screen and handlers, not built
 * yet; or NULL
 */

static FAR struct screen_s *ui_screen_new(FAR struct ui_s *ui,
                                          FAR const struct screen_class_s
                                          *cls, FAR const void *arg)
{
  FAR struct screen_s *s;

  s = lv_malloc_zeroed(sizeof(*s) + cls->size);
  if (s == NULL)
    {
      return NULL;
    }

  s->cls    = cls;
  s->ui     = ui;
  s->arg    = arg;
  s->state  = s + 1;
  s->serial = ++ui->serials;
  s->root  = lv_obj_create(NULL);
  theme_screen(s->root);
  lv_obj_add_event_cb(s->root, ui_key_event, LV_EVENT_KEY, s);
  lv_obj_add_event_cb(s->root, ui_block_event, g_ui_event_block, s);
  lv_obj_add_event_cb(s->root, ui_root_deleted, LV_EVENT_DELETE, s);
  if (input_group(ui->config.input) != NULL)
    {
      lv_group_add_obj(input_group(ui->config.input), s->root);
    }

  return s;
}

/* Where a screen is on the stack, or -1 */

static int ui_index(FAR struct ui_s *ui, FAR struct screen_s *s)
{
  int i;

  for (i = 0; i < ui->depth; i++)
    {
      if (ui->stack[i] == s)
        {
          return i;
        }
    }

  return -1;
}

static int ui_start(FAR struct pnut_module_s *module,
                    FAR struct pnut_loop_s *loop)
{
  FAR struct ui_s *ui = (FAR struct ui_s *)module;
  int ret;

  ret = glue_start(loop);
  if (ret < 0)
    {
      return ret;
    }

  theme_pack_use(theme_pack_load(ui->config.font));
  theme_init();
  ret = status_start(&ui->status, loop, ui->config.now, ui_status_changed,
                     ui);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_ERROR, "No device state: %d", ret);
    }
  else
    {
      ui->status_open = true;
    }

  if (ui->config.services != NULL && ui->config.apps != NULL)
    {
      ret = host_open(&ui->host, ui, loop, ui->config.apps,
                      ui->config.services);
      if (ret < 0)
        {
          pnut_log(module, PNUT_LOG_ERROR, "No apps: %d", ret);
        }
      else
        {
          ui->host_open = true;
        }
    }

  /* Apps' permissions: asked by apps hosted, shown in Settings */

  if (ui->config.apps != NULL)
    {
      ret = perm_start(&ui->perm, ui, ui->config.perms);
      if (ret < 0)
        {
          pnut_log(module, PNUT_LOG_ERROR, "No permission sheets: %d",
                   ret);
        }
      else
        {
          ui->perm_open = true;
        }
    }

  if (ui->config.notifications != NULL)
    {
      ret = notif_start(&ui->notif, ui, ui->config.notifications);
      if (ret < 0)
        {
          pnut_log(module, PNUT_LOG_WARNING, "No Notifications: %d", ret);
        }
      else
        {
          ui->notif_open = true;
        }
    }

  if (ui->config.alarms != NULL)
    {
      ret = ring_start(&ui->ring, ui, ui->config.alarms);
      if (ret < 0)
        {
          pnut_log(module, PNUT_LOG_WARNING, "No alarms: %d", ret);
        }
      else
        {
          ui->ring_open = true;
        }
    }

  if (ui->config.calls != NULL)
    {
      ret = callscr_start(&ui->calls, ui, ui->config.calls);
      if (ret < 0)
        {
          pnut_log(module, PNUT_LOG_WARNING, "No calls: %d", ret);
        }
      else
        {
          ui->calls_open = true;
        }
    }

  pnut_module_ready(module);
  if (ui->config.board == NULL)
    {
      return ui->config.screen != NULL ? ui_show(ui, ui->config.screen) :
                                         0;
    }

  ret = pnut_board_connect(loop, ui->config.board, ui_board, ui,
                           &ui->board);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_ERROR, "No Board: %d; no screen", ret);
      return 0;
    }

  ui->board_open = true;
  return 0;
}

static void ui_stop(FAR struct pnut_module_s *module,
                    FAR struct pnut_loop_s *loop)
{
  FAR struct ui_s *ui = (FAR struct ui_s *)module;

  if (ui->host_open)
    {
      host_close(&ui->host);
      ui->host_open = false;
    }

  if (ui->notif_open)
    {
      notif_stop(&ui->notif);
      ui->notif_open = false;
    }

  if (ui->perm_open)
    {
      perm_stop(&ui->perm);
      ui->perm_open = false;
    }

  if (ui->ring_open)
    {
      ring_stop(&ui->ring);
      ui->ring_open = false;
    }

  if (ui->calls_open)
    {
      callscr_stop(&ui->calls);
      ui->calls_open = false;
    }

  if (ui->retry != NULL)
    {
      pnut_timer_cancel(loop, ui->retry);
      ui->retry = NULL;
    }

  if (ui->board_open)
    {
      pnut_board_disconnect(&ui->board);
      ui->board_open = false;
    }

  while (ui->depth > 0)
    {
      ui_drop(ui, false);
    }

  if (ui->wifi_open)
    {
      pnut_wifi_disconnect(&ui->wifi);
      ui->wifi_open = false;
    }

  if (ui->tel_open)
    {
      pnut_telephony_disconnect(&ui->tel);
      ui->tel_open = false;
    }

  if (ui->power_open)
    {
      pnut_power_disconnect(&ui->power);
      ui->power_open = false;
    }

  if (ui->status_open)
    {
      status_stop(&ui->status);
      ui->status_open = false;
    }

  if (ui->shown)
    {
      display_close(&ui->display);
      ui->shown = false;
    }

  ui_close_screen(ui);
  glue_stop();
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

bool ui_by_hand(FAR const struct ui_s *ui)
{
  return ui->by_hand;
}

void ui_times_default(FAR struct ui_times_s *t)
{
  t->who     = UI_TIME_WHO;
  t->opening = UI_TIME_OPENING;
  t->open    = UI_TIME_OPEN;
  t->busy    = UI_TIME_BUSY;
  t->hung    = UI_TIME_HUNG;
  t->stall   = UI_TIME_STALL;
  t->stop    = UI_TIME_STOP;
  t->gather  = UI_TIME_GATHER;
  t->spacing = UI_TIME_SPACING;
  t->pause   = UI_TIME_PAUSE;
  t->saves   = UI_TIME_SAVES;
}

void ui_init(FAR struct ui_s *ui, FAR const struct ui_config_s *config)
{
  memset(ui, 0, sizeof(*ui));
  ui->config       = *config;
  if (ui->config.times.who == 0)
    {
      ui_times_default(&ui->config.times);
    }

  ui->fd           = -1;
  ui->module.name  = "ui";
  ui->module.start = ui_start;
  ui->module.stop  = ui_stop;
}

int ui_push(FAR struct ui_s *ui, FAR const struct screen_class_s *cls,
            FAR const void *arg)
{
  FAR struct screen_s *s;

  ui_options_close(ui);

  if (ui->depth >= (cls->full ? UI_DEPTH + UI_DEPTH_OVER : UI_DEPTH))
    {
      return -ENOSPC;
    }

  ui_typing_off(ui);
  s = ui_screen_new(ui, cls, arg);
  if (s == NULL)
    {
      return -ENOMEM;
    }

  ui->stack[ui->depth++] = s;
  cls->build(s);

  /* Building it may have taken it off again (an app's screen whose app
   * went): then the screen below shows already
   */

  if (ui_index(ui, s) == ui->depth - 1)
    {
      ui_load(ui, s);
      display_screen(&ui->display);
    }

  host_top(&ui->host);            /* The open app covered (R36) */
  return 0;
}

void ui_home(FAR struct ui_s *ui)
{
  bool away;

  if (ui_over(ui))
    {
      return;                     /* The SIM PIN, an alarm ringing */
    }

  /* Home from any screen above it is a full refresh (the owner, L1), told
   * before the app's screen goes: an app opened from Home itself leaves
   * Home alone
   */

  away = ui->depth > 1;
  ui_options_close(ui);
  host_home(&ui->host);
  if (away)
    {
      display_switch(&ui->display);
    }

  /* The screens beneath the top go undrawn, then the top: Home is loaded
   * once
   */

  while (ui->depth > 2)
    {
      ui_remove(ui, ui->stack[1]);
    }

  ui_pop(ui);
}

void ui_pop(FAR struct ui_s *ui)
{
  FAR struct screen_s *below;
  bool over;

  if (ui->depth <= 1)
    {
      return;
    }

  /* A full one going: the screen beneath takes nothing until the glass
   * shows it (ui_drawn)
   */

  if (ui_top(ui)->cls->full)
    {
      ui->armed = UI_ARMED_UNDRAWN;
    }

  /* The one below on screen first: the top one is deleted after */

  over  = ui_over(ui);
  ui_options_close(ui);
  below = ui->stack[ui->depth - 2];
  ui_load(ui, below);
  display_screen(&ui->display);
  ui_drop(ui, true);
  ui_input_typing(ui, below->typing);
  if (ui->config.input != NULL)
    {
      input_line(ui->config.input, below->line);
    }

  if (below->cls->status != NULL)
    {
      below->cls->status(below, UI_STATUS_ALL);
    }

  host_top(&ui->host);            /* The open app on top again (R36) */

  /* Layer 5 gone (the SIM PIN, an alarm ringing): a question that waited
   * for it is asked now
   */

  if (over && !ui_over(ui) && ui->notif_open)
    {
      notif_options_closed(&ui->notif);
    }

  if (over && !ui_over(ui) && ui->perm_open)
    {
      perm_later(&ui->perm);
    }
}

FAR struct screen_s *ui_top(FAR struct ui_s *ui)
{
  return ui->depth > 0 ? ui->stack[ui->depth - 1] : NULL;
}

bool ui_over(FAR struct ui_s *ui)
{
  FAR struct screen_s *s = ui_top(ui);

  return s != NULL && (s->cls == &g_scr_pin || s->cls->full);
}

int ui_under(FAR struct ui_s *ui)
{
  int i = ui->depth;

  while (i > 1 && (ui->stack[i - 1]->cls == &g_scr_pin ||
                   ui->stack[i - 1]->cls->full))
    {
      i--;
    }

  return i;
}

void ui_arm(FAR struct screen_s *s)
{
  s->armed = UI_ARMED_UNDRAWN;
  if (s->ui->config.input != NULL)
    {
      input_forget(s->ui->config.input);  /* Pressed before: nothing */
    }
}

int ui_replace(FAR struct ui_s *ui, FAR struct screen_s *old,
               FAR const struct screen_class_s *cls, FAR const void *arg)
{
  FAR struct screen_s *s;
  int i = ui_index(ui, old);
  bool top;

  if (i < 0)
    {
      return -ENOENT;
    }

  top = i == ui->depth - 1;

  if (ui->options.box != NULL && ui->options.screen == old)
    {
      ui_options_close(ui);
    }

  if (top)
    {
      ui_typing_off(ui);
    }

  s = ui_screen_new(ui, cls, arg);
  if (s == NULL)
    {
      return -ENOMEM;
    }

  ui->stack[i] = s;
  cls->build(s);

  /* The old one is deleted after: LVGL may be going through its handlers.
   * Building may have taken the new one off again: then the screen below
   * shows already.
   */

  if (top && ui_index(ui, s) == ui->depth - 1)
    {
      ui_load(ui, s);
      if (!app_again(old, s))
        {
          display_screen(&ui->display);
        }
    }

  ui_drop_screen(ui, old, true);
  host_top(&ui->host);
  return 0;
}

int ui_insert(FAR struct ui_s *ui, int index,
              FAR const struct screen_class_s *cls, FAR const void *arg)
{
  FAR struct screen_s *s;

  if (index <= 0 || index >= ui->depth)
    {
      return ui_push(ui, cls, arg);
    }

  if (ui->depth >= UI_DEPTH + UI_DEPTH_OVER)
    {
      return -ENOSPC;
    }

  s = ui_screen_new(ui, cls, arg);
  if (s == NULL)
    {
      return -ENOMEM;
    }

  memmove(&ui->stack[index + 1], &ui->stack[index],
          (ui->depth - index) * sizeof(ui->stack[0]));
  ui->stack[index] = s;
  ui->depth++;
  cls->build(s);
  host_top(&ui->host);            /* An app's screen beneath the PIN */
  return 0;
}

void ui_remove(FAR struct ui_s *ui, FAR struct screen_s *s)
{
  int i = ui_index(ui, s);

  if (i <= 0)
    {
      return;                     /* Not on the stack, or Home */
    }

  if (i == ui->depth - 1)
    {
      ui_pop(ui);
      return;
    }

  if (ui->options.box != NULL && ui->options.screen == s)
    {
      ui_options_close(ui);
    }

  memmove(&ui->stack[i], &ui->stack[i + 1],
          (ui->depth - i - 1) * sizeof(ui->stack[0]));
  ui->depth--;
  ui_drop_screen(ui, s, true);
  host_top(&ui->host);
}

/* A tap on the header (its status row, its banner): the centre, as
 * Alt+N
 */

static void ui_header_tapped(FAR lv_event_t *e)
{
  FAR lv_obj_t *obj = lv_event_get_current_target(e);
  uint32_t key = UI_KEY(UI_ACT_NOTIFS);

  lv_obj_send_event(lv_obj_get_screen(obj), LV_EVENT_KEY, &key);
}

FAR lv_obj_t *ui_header(FAR struct screen_s *s, FAR const char *icon,
                        FAR const char *title)
{
  s->header = block_header(s->root, icon, title);
  lv_obj_add_flag(s->header, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(s->header, ui_header_tapped, LV_EVENT_CLICKED, NULL);
  ui_header_update(s->ui, s);
  return s->header;
}

void ui_local(FAR struct ui_s *ui, FAR struct tm *tm)
{
  status_local(&ui->status, status_now(&ui->status), tm);
}

int ui_options(FAR struct screen_s *s, FAR const char * const *items,
               uint8_t count,
               CODE void (*chosen)(FAR struct screen_s *s, int index))
{
  return ui_options_lettered(s, items, NULL, count, chosen);
}

void ui_options_shut(FAR struct ui_s *ui, FAR struct screen_s *s)
{
  if (ui->options.box != NULL && ui->options.screen == s)
    {
      ui_options_end(ui, true);
    }
}

/* A piece of a question's text, from line to end, as wide as it is drawn */

static int32_t ui_asked_width(FAR const char *line, FAR const char *end)
{
  return lv_text_get_width(line, end - line, &g_ui_text, 0);
}

/* Where a word wider than a line is broken: after as much as fits, inside
 * a label, not beside a dot or a hyphen, where a host's name would seem to
 * end.  NULL for nowhere.
 */

static FAR char *ui_asked_break(FAR char *line, FAR char *end,
                                int32_t width)
{
  FAR char *p;

  for (p = end - 1; p > line; p--)
    {
      if ((p[0] & 0xc0) != 0x80 && p[0] != '.' && p[0] != '-' &&
          *(p - 1) != '.' && *(p - 1) != '-' &&
          ui_asked_width(line, p) <= width)
        {
          return p;
        }
    }

  return NULL;
}

/* One of a question's words, drawn in head if there is one: its height */

static int32_t ui_asked_label(FAR lv_obj_t *head, FAR const char *text,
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

static int32_t ui_asked_even(FAR const char *title)
{
  int32_t width = UI_ASKED_W;
  lv_point_t size;
  int32_t lines;

  lv_text_get_size(&size, title, &g_ui_text_bold, 0, 0, width,
                   LV_TEXT_FLAG_NONE);
  for (lines = size.y; size.y == lines && width > UI_ASKED_W / 2; width -= 2)
    {
      lv_text_get_size(&size, title, &g_ui_text_bold, 0, 0, width - 2,
                       LV_TEXT_FLAG_NONE);
    }

  return size.y == lines ? width : width + 2;
}

/* A question's words laid out one under the other, drawn in head if there
 * is one: how tall they are, their margins with them
 */

static int32_t ui_asked_lay(FAR const struct ui_question_s *q,
                            FAR lv_obj_t *head)
{
  FAR lv_obj_t *label;            /* Or a bullet */
  int32_t y = UI_ASKED_Y;
  int i;

  if (head != NULL)
    {
      label = lv_label_create(head);
      theme_caps(label);
      lv_label_set_text(label, q->heading);
      lv_obj_set_pos(label, UI_ASKED_X, y);
    }

  y += lv_font_get_line_height(&g_ui_small) + UI_ASKED_GAP_HEAD;
  y += ui_asked_label(head, q->title, &g_ui_text_bold, UI_ASKED_X, y,
                      ui_asked_even(q->title));
  for (i = 0; i < UI_REASONS && q->reasons[i] != NULL; i++)
    {
      if (head != NULL)
        {
          label = lv_obj_create(head);
          theme_box(label);
          lv_obj_set_style_bg_color(label, lv_color_black(), 0);
          lv_obj_set_style_bg_opa(label, LV_OPA_COVER, 0);
          lv_obj_set_pos(label, UI_ASKED_X, y + UI_ASKED_BULLET_Y);
          lv_obj_set_size(label, UI_ASKED_BULLET, UI_ASKED_BULLET);
        }

      y += ui_asked_label(head, q->reasons[i], &g_ui_text,
                          UI_ASKED_X + UI_ASKED_INDENT, y,
                          UI_ASKED_W - UI_ASKED_INDENT);
    }

  y += UI_ASKED_GAP_TEXT;
  y += ui_asked_label(head, q->text, &g_ui_text, UI_ASKED_X, y, UI_ASKED_W);
  return y + UI_ASKED_Y;
}

/* The options' box, under the options' head, or under a question's words
 */

static int ui_options_make(FAR struct screen_s *s,
                           FAR const struct ui_question_s *q,
                           FAR const char * const *items,
                           FAR const char *letters, uint8_t count,
                           CODE void (*chosen)(FAR struct screen_s *s,
                                               int index),
                           CODE void (*closed)(FAR struct screen_s *s,
                                               bool back))
{
  FAR struct ui_options_s *o = &s->ui->options;
  char caps[2];
  FAR lv_obj_t *head;
  FAR lv_obj_t *label;
  int32_t top = UI_OPTIONS_HEAD;
  int32_t h;
  int32_t y;
  int i;

  if (count == 0 || count > UI_OPTIONS)
    {
      return -EINVAL;
    }

  /* Never over a full screen (an alarm ringing): its keys and taps are
   * its own
   */

  if (s->cls->full)
    {
      return -EPERM;
    }

  ui_options_close(s->ui);
  o->screen = s;
  o->chosen = chosen;
  o->count  = count;

  /* A tap outside them, above the softkeys, closes them (the softkeys still
   * take theirs); the canvas's offset shadow, then the frame
   */

  o->catcher = lv_obj_create(s->root);
  theme_box(o->catcher);
  lv_obj_set_pos(o->catcher, 0, 0);
  lv_obj_set_size(o->catcher, 240, 320 - BLOCK_FOOTER_H);
  lv_obj_add_flag(o->catcher, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(o->catcher, ui_options_tapped, LV_EVENT_CLICKED,
                      (FAR void *)(uintptr_t)UI_OPTIONS_OUTSIDE);

  o->shadow = lv_obj_create(s->root);
  theme_box(o->shadow);
  lv_obj_set_style_bg_color(o->shadow, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(o->shadow, LV_OPA_COVER, 0);

  o->box = lv_obj_create(s->root);
  theme_box(o->box);
  lv_obj_set_style_bg_color(o->box, lv_color_white(), 0);
  lv_obj_set_style_bg_opa(o->box, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(o->box, 2, 0);
  lv_obj_set_style_border_color(o->box, lv_color_black(), 0);
  lv_obj_add_flag(o->box, LV_OBJ_FLAG_CLICKABLE);

  if (q == NULL)
    {
      head = lv_label_create(o->box);
      theme_caps(head);
      lv_label_set_text(head, UI_T_OPTIONS_HEAD);
      lv_obj_set_pos(head, 6, (UI_OPTIONS_HEAD -
                               lv_font_get_line_height(&g_ui_small)) / 2);
    }
  else
    {
      /* The question's words, as tall as they need */

      top  = ui_asked_lay(q, NULL);
      head = lv_obj_create(o->box);
      theme_box(head);
      lv_obj_set_pos(head, 0, 0);
      lv_obj_set_size(head, UI_OPTIONS_W - 4, top);
      ui_asked_lay(q, head);
    }

  h = 2 + top + count * UI_OPTIONS_ROW + 2;
  y = 320 - UI_OPTIONS_FOOT - h;
  if (q != NULL && y < BLOCK_HEADER_H)
    {
      label = lv_obj_create(o->catcher);
      theme_box(label);
      lv_obj_set_style_bg_color(label, lv_color_white(), 0);
      lv_obj_set_style_bg_opa(label, LV_OPA_COVER, 0);
      lv_obj_set_pos(label, UI_TITLE_X, UI_TITLE_Y);
      lv_obj_set_size(label, 240 - 2 * UI_TITLE_X,
                      BLOCK_HEADER_H - 2 - UI_TITLE_Y);
    }

  lv_obj_set_pos(o->shadow, UI_OPTIONS_X + 4, y + 4);
  lv_obj_set_size(o->shadow, UI_OPTIONS_W, h);
  lv_obj_set_pos(o->box, UI_OPTIONS_X, y);
  lv_obj_set_size(o->box, UI_OPTIONS_W, h);

  for (i = 0; i < count; i++)
    {
      o->rows[i] = lv_obj_create(o->box);
      theme_box(o->rows[i]);
      lv_obj_set_pos(o->rows[i], 0, top + i * UI_OPTIONS_ROW);
      lv_obj_set_size(o->rows[i], UI_OPTIONS_W - 4, UI_OPTIONS_ROW);
      label = lv_label_create(o->rows[i]);
      theme_label(label, &g_ui_text);
      lv_label_set_text(label, items[i]);
      lv_obj_align(label, LV_ALIGN_LEFT_MID, 6, 0);

      o->letters[i] = letters != NULL ? letters[i] : '\0';
      if (o->letters[i] != '\0')
        {
          caps[0] = o->letters[i] >= 'a' && o->letters[i] <= 'z' ?
                    o->letters[i] - 'a' + 'A' : o->letters[i];
          caps[1] = '\0';
          label = lv_label_create(o->rows[i]);
          theme_label(label, &g_ui_small);
          lv_label_set_text(label, caps);
          lv_obj_align(label, LV_ALIGN_RIGHT_MID, -8, 0);
        }

      block_rule(o->rows[i], 0, 0, UI_OPTIONS_W - 4, true);
      lv_obj_add_flag(o->rows[i], LV_OBJ_FLAG_CLICKABLE);
      lv_obj_add_event_cb(o->rows[i], ui_options_tapped, LV_EVENT_CLICKED,
                          (FAR void *)(uintptr_t)(UI_OPTIONS_ID + i));
    }

  /* A question: no input until it was drawn, and a while after the glass
   * shows it (ui_drawn); and no answer highlighted, none being the one to
   * give
   */

  o->closed = closed;
  o->armed  = q != NULL ? UI_ARMED_UNDRAWN : 0;

  ui_options_focus(o, q != NULL ? UI_OPTIONS_NONE : 0);
  ui_place(s->ui);
  return 0;
}

int ui_options_lettered(FAR struct screen_s *s,
                        FAR const char * const *items,
                        FAR const char *letters, uint8_t count,
                        CODE void (*chosen)(FAR struct screen_s *s,
                                            int index))
{
  return ui_options_make(s, NULL, items, letters, count, chosen, NULL);
}

int ui_options_asked(FAR struct screen_s *s,
                     FAR const struct ui_question_s *q,
                     FAR const char * const *items,
                     FAR const char *letters, uint8_t count,
                     CODE void (*chosen)(FAR struct screen_s *s, int index),
                     CODE void (*closed)(FAR struct screen_s *s, bool back))
{
  return ui_options_make(s, q, items, letters, count, chosen, closed);
}

void ui_options_asked_wrap(FAR char *text, size_t size, bool reason)
{
  int32_t width = UI_ASKED_W - (reason ? UI_ASKED_INDENT : 0);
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

      if (space != NULL && ui_asked_width(line, p) > width)
        {
          *space = '\n';
          line   = space + 1;
          space  = NULL;
        }

      /* A word wider than a line, on one of its own by now: broken where
       * the line is full
       */

      if (ui_asked_width(line, p) > width)
        {
          cut = ui_asked_break(line, p, width);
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

int ui_options_asked_lines(FAR const char *reason)
{
  lv_point_t size;

  if (reason[0] == '\0')
    {
      return 0;
    }

  lv_text_get_size(&size, reason, &g_ui_text, 0, 0,
                   UI_ASKED_W - UI_ASKED_INDENT, LV_TEXT_FLAG_NONE);
  return size.y / lv_font_get_line_height(&g_ui_text);
}

int32_t ui_options_asked_top(FAR const struct ui_question_s *q,
                             uint8_t count)
{
  return 320 - UI_OPTIONS_FOOT -
         (2 + ui_asked_lay(q, NULL) + count * UI_OPTIONS_ROW + 2);
}

bool ui_options_open(FAR struct ui_s *ui)
{
  return ui->options.box != NULL;
}

FAR struct screen_s *ui_find(FAR struct ui_s *ui, uint32_t serial)
{
  int i;

  for (i = 0; i < ui->depth; i++)
    {
      if (ui->stack[i]->serial == serial)
        {
          return ui->stack[i];
        }
    }

  return NULL;
}

FAR struct pnut_wifi_client_s *ui_wifi(FAR struct ui_s *ui)
{
  int ret;

  if (!ui->wifi_open)
    {
      ret = pnut_wifi_connect(ui->module.loop, UI_WIFI, ui_wifi_state, ui,
                              &ui->wifi);
      if (ret < 0)
        {
          pnut_log(&ui->module, PNUT_LOG_ERROR, "No Wi-Fi client: %d",
                   ret);
          return NULL;
        }

      ui->wifi_open = true;
    }

  return &ui->wifi;
}

void ui_typing(FAR struct screen_s *s, bool typing)
{
  s->typing = typing;
  s->line   = false;
  if (s == ui_top(s->ui))
    {
      ui_input_typing(s->ui, typing);
    }
}

void ui_typing_line(FAR struct screen_s *s, bool line)
{
  ui_typing(s, line);
  s->line = line;
  if (s == ui_top(s->ui) && s->ui->config.input != NULL)
    {
      input_line(s->ui->config.input, line);
    }
}

FAR struct pnut_power_client_s *ui_power(FAR struct ui_s *ui)
{
  int ret;

  if (!ui->power_open)
    {
      ret = pnut_power_connect(ui->module.loop, UI_POWER, NULL, NULL,
                               &ui->power);
      if (ret < 0)
        {
          pnut_log(&ui->module, PNUT_LOG_ERROR, "No Power client: %d",
                   ret);
          return NULL;
        }

      ui->power_open = true;
    }

  return &ui->power;
}

FAR const char *ui_locale(FAR struct ui_s *ui)
{
  return ui->config.locale != NULL ? ui->config.locale :
                                     PNUT_LANGUAGE_DIR;
}

FAR struct pnut_telephony_client_s *ui_telephony(FAR struct ui_s *ui)
{
  int ret;

  if (!ui->tel_open)
    {
      ret = pnut_telephony_connect(ui->module.loop, UI_TELEPHONY, NULL, NULL,
                                   &ui->tel);
      if (ret < 0)
        {
          pnut_log(&ui->module, PNUT_LOG_ERROR, "No Telephony client: %d",
                   ret);
          return NULL;
        }

      ui->tel_open = true;
    }

  return &ui->tel;
}
