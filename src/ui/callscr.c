/****************************************************************************
 * pnut-os/src/ui/callscr.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A call (RFC 0030; RFC 0037, layer 5; the design note's 8.2 and the
 * boards T15, PH17, PH18 and PH6): Telephony's call topic read, the call
 * under way shown full screen over every other screen, the alarm's ringing
 * screen too, until it ends.  Ringing here, Enter (or the middle softkey)
 * answers and Q (or the right softkey) declines.  In a call, the tiles
 * Mute, Volume and Hold: A and D move the focus, E (or a tap) flips Mute
 * or Hold as Telephony's topic says they are, never as pressed; Hold only
 * once answered, drawn grey ("Not yet") before; W and S step the call
 * volume, Audio's setting volume.call, 2 of its 10 at a time, shown in
 * fives; Q (or the right softkey) ends the call.  Once answered, Enter (or
 * the middle softkey) opens the keypad over the call (PH21): each letter
 * key sends its digit as Phone's Dial types it (A is *, Q is #), as does a
 * tap on one of its 12 keys, one tone at a time; Enter hides it and the
 * right softkey ends the call.  The tones sent show until the call ends,
 * and are never logged nor kept.  The screen keeps one layout and is
 * changed in place as the call moves on (Calling, Ringing, In a call),
 * never built again.  A call ringing here rings (the design note's 8.3):
 * Audio's "ring" played at once and again every 2.5 s, never looped, and
 * Haptics' ring effect, until it stops ringing, unless Do not disturb is
 * on; an alarm ringing then is snoozed, as a key on its screen would.  Once
 * a call shown ends, Call ended (PH19) says how it ended, who, when and
 * how long, for 5 s or until a key, taking none in its first 500 ms on the
 * glass (UI_ARMED_MS); a call missed or declined shows nothing more.  The
 * other end's number is CallInfo's, asked at each new call and again once
 * the topic says Telephony has it; its name is Contacts' Match on that
 * number; the first draw of a call waits up to 0.3 s for the name.  An
 * answer that comes for another call, or after the call ended, changes
 * nothing.  Numbers and names are never logged above debug (RFC 0026).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/msg.h>

#include "blocks.h"
#include "callscr.h"
#include "describe.h"
#include "display.h"
#include "full.h"
#include "icons.h"
#include "keymap.h"
#include "text.h"
#include "theme.h"
#include "ui.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Contacts' service, in the data program: the name of a number; Audio's
 * and Haptics', in the media program: the ring; the ring's sound
 */

#define CALLSCR_CONTACTS  "contacts"
#define CALLSCR_AUDIO     "audio"
#define CALLSCR_HAPTICS   "haptics"
#define CALLSCR_SOUND     "ring"

/* PH6's measures: the column's sides and top, its foot, the gap between
 * its lines; T15's gap, its column in the middle
 */

#define CALLSCR_SIDE      14
#define CALLSCR_TOP       14
#define CALLSCR_FOOT      10
#define CALLSCR_GAP       4
#define CALLSCR_GAP_IN    6
#define CALLSCR_MAIN_H    (320 - BLOCK_HEADER_H - BLOCK_FOOTER_H)

/* The minute's tick a little after the minute, so that it shows the new
 * one
 */

#define CALLSCR_TICK_LATE 50

/* PH6's tiles, in order, their blocks' ids (the index or'ed in), their
 * measures
 */

#define CALLSCR_MUTE      0
#define CALLSCR_VOLUME    1
#define CALLSCR_HOLD      2
#define CALLSCR_TILES     3
#define CALLSCR_TILE_ID   0x0c00
#define CALLSCR_TILE_W    70
#define CALLSCR_TILE_H    54
#define CALLSCR_TILE_GAP  6

/* The call volume: Audio's setting (RFC 0032), 0 to 10, 6 by default; a
 * key steps it by 2, a fifth of it, as the tile shows it
 */

#define CALLSCR_VOL_OWNER "audio"
#define CALLSCR_VOL_KEY   "volume.call"
#define CALLSCR_VOL_MAX   10
#define CALLSCR_VOL_STEP  2
#define CALLSCR_VOL_DEF   6

/* A part drawn grey (Hold before the call is answered, the Keypad
 * softkey): at 1 bit, its frame dotted
 */

#define CALLSCR_GREY      LV_OBJ_FLAG_USER_1

/* The Keypad softkey's dots (PH6): three rows of three, 2 px each, 4 px
 * apart, in a 14 px square
 */

#define CALLSCR_DOTS      14
#define CALLSCR_DOT       2

/* PH21's keypad: its 12 keys, their blocks' ids (the index or'ed in),
 * their measures; the tones shown, the last so many
 */

#define CALLSCR_KEYS      12
#define CALLSCR_KEY_ID    0x0d00
#define CALLSCR_KEY_W     72
#define CALLSCR_KEY_H     26
#define CALLSCR_KEY_GAP   4
#define CALLSCR_SHOWN     10

/* A Telephony request's call id, carried as its answer's argument */

#define CALLSCR_ID_ARG(id)  ((FAR void *)(uintptr_t)(id))

/* What a tone may be: the keypad's keys */

#define CALLSCR_TONE_KEYS "0123456789*#"

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A key of PH21's keypad: its tone, the letters printed under it */

struct callscr_key_s
{
  char tone;
  FAR const char *letters;
};

/* The call screen's parts: the column (the label in capitals, the name,
 * the number, the line of the call's state), the softkeys' labels
 */

struct callscr_scr_s
{
  FAR lv_obj_t *main;
  FAR lv_obj_t *col;
  FAR lv_obj_t *label;
  FAR lv_obj_t *name;
  FAR lv_obj_t *number;
  FAR lv_obj_t *status;
  FAR lv_obj_t *tiles;
  FAR lv_obj_t *tile[CALLSCR_TILES];
  FAR lv_obj_t *value[CALLSCR_TILES];
  FAR lv_obj_t *keys;
  FAR lv_obj_t *middle;           /* The middle softkey's box */
  FAR lv_obj_t *middle_label;
  FAR lv_obj_t *dots;             /* ... or the Keypad's dots in it */
  FAR lv_obj_t *right_label;

  /* The keypad (PH21): the number and "in a call", the tones sent */

  FAR lv_obj_t *pad;
  FAR lv_obj_t *pad_number;
  FAR lv_obj_t *tones;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct callscr_key_s g_callscr_keys[CALLSCR_KEYS] =
{
  { '1', "" },
  { '2', "ABC" },
  { '3', "DEF" },
  { '4', "GHI" },
  { '5', "JKL" },
  { '6', "MNO" },
  { '7', "PQRS" },
  { '8', "TUV" },
  { '9', "WXYZ" },
  { '*', "" },
  { '0', "+" },
  { '#', "" },
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void callscr_ask(FAR struct callscr_s *cs);
static void callscr_match(FAR struct callscr_s *cs);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint64_t callscr_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Whether a state is a call under way: ringing here, dialled, ringing
 * there, answered
 */

static bool callscr_live(int state)
{
  return state >= PNUT_TELEPHONY_CALL_STATE_INCOMING &&
         state <= PNUT_TELEPHONY_CALL_STATE_ACTIVE;
}

/* Whether the owner's own hand pressed the key that acts (ui_by_hand():
 * a key of a real keyboard, a tap; not one of the developer shell's
 * virtual keyboard, RFC 0027): an answer, the keypad opened, a tone, Mute
 * or Hold flipped.  A shell's key may only end or decline a call: Decline
 * and End never ask, nor do the volume, the focus, Hide and Close, which
 * reach no one.
 */

static bool callscr_by_hand(FAR struct callscr_s *cs)
{
  return ui_by_hand(cs->ui);
}

/* The call screen on the stack, or NULL */

static FAR struct screen_s *callscr_screen(FAR struct ui_s *ui)
{
  int i;

  for (i = ui->depth - 1; i >= 0; i--)
    {
      if (ui->stack[i]->cls == &g_scr_call)
        {
          return ui->stack[i];
        }
    }

  return NULL;
}

/* Whether an answer about the call (its number, its name) is still
 * wanted: the call is the one seen under way, and it still is, or its
 * screen is still up
 */

static bool callscr_wanted(FAR struct callscr_s *cs)
{
  return cs->call.id == cs->live &&
         (callscr_live(cs->call.state) || callscr_screen(cs->ui) != NULL);
}

/* A number as the boards show it: a country code, taken as two digits,
 * then the rest in threes from its end ("+48 600 000 000"); one with
 * other marks, or short, as it is (the Phone app's rule)
 */

static void callscr_spaced(FAR const char *number, FAR char *out,
                           size_t size)
{
  FAR const char *p = number[0] == '+' ? number + 1 : number;
  size_t n = strspn(p, "0123456789");
  size_t o = 0;
  size_t len;
  size_t i;

  if (p[n] != '\0' || n < 5 || 2 * n + 4 >= size)
    {
      strlcpy(out, number, size);
      return;
    }

  if (number[0] == '+')
    {
      o = snprintf(out, size, "+%.2s ", p);
      p += 2;
    }

  len = strlen(p);
  for (i = 0; i < len; i++)
    {
      if (i > 0 && (len - i) % 3 == 0)
        {
          out[o++] = ' ';
        }

      out[o++] = p[i];
    }

  out[o] = '\0';
}

/* How long, as the boards say it: "under 1 min", "4 min", "1 h 12 min" */

static void callscr_length(uint64_t ms, FAR char *out, size_t size)
{
  unsigned int minutes = (unsigned int)(ms / 60000);

  if (minutes == 0)
    {
      strlcpy(out, UI_T_CALL_UNDER, size);
    }
  else if (minutes < 60)
    {
      snprintf(out, size, UI_T_CALL_MINUTES, minutes);
    }
  else
    {
      snprintf(out, size, UI_T_CALL_HOURS, minutes / 60, minutes % 60);
    }
}

/* A time of the call as the clock showed it then: "14:05" (the clock not
 * known yet, "—")
 */

static void callscr_clock(FAR struct ui_s *ui, time_t t, FAR char *out,
                          size_t size)
{
  struct tm tm;

  if (!ui->status.has_time)
    {
      strlcpy(out, UI_T_UNKNOWN, size);
      return;
    }

  status_local(&ui->status, t, &tm);
  describe_clock(&tm, out, size);
}

/* An answered call's time so far (ms), and when it was answered by the
 * wall clock: the topic's answered is the monotonic clock's
 */

static uint64_t callscr_so_far(FAR const struct callscr_s *cs)
{
  uint64_t now = callscr_ms();

  return cs->call.answered != 0 && now > cs->call.answered ?
         now - cs->call.answered : 0;
}

/* Worked out once for the call's answered time (the topic's), as soon as
 * the clock is known, and kept: worked out at each draw it could flip a
 * minute as the clocks drift
 */

static time_t callscr_answered_at(FAR struct callscr_s *cs)
{
  time_t at = status_now(&cs->ui->status) -
              (time_t)((callscr_so_far(cs) + 500) / 1000);

  if (cs->answered_for == cs->call.answered && cs->answered_wall != 0)
    {
      return cs->answered_wall;
    }

  if (cs->ui->status.has_time)
    {
      cs->answered_for  = cs->call.answered;
      cs->answered_wall = at;
    }

  return at;
}

/* PH6's line: "Started 14:05 · 2 min" */

static void callscr_started(FAR struct callscr_s *cs, FAR char *out,
                            size_t size)
{
  char at[16];
  char length[32];

  callscr_clock(cs->ui, callscr_answered_at(cs), at, sizeof(at));
  callscr_length(callscr_so_far(cs), length, sizeof(length));
  snprintf(out, size, UI_T_CALL_STARTED, at);
  strlcat(out, UI_DOT, size);
  strlcat(out, length, size);
}

/* The minute's tick: the line changes once a minute (PH23 rule 04), at
 * the minute of the call, not of the clock
 */

static void callscr_ticked(FAR struct pnut_loop_s *loop,
                           FAR struct pnut_timer_s *timer, FAR void *arg)
{
  callscr_check(arg);
}

/* The tick on, at the minutes of the call's answered time, or off: a
 * periodic timer, so that it never needs a second place in the pool to
 * start its successor (pnut_timer_start()); started again only if the
 * answered time changed
 */

static void callscr_tick(FAR struct callscr_s *cs, bool on)
{
  FAR struct pnut_loop_s *loop = cs->ui->module.loop;
  uint32_t due;

  if (on && cs->minute != NULL && cs->minute_for == cs->call.answered)
    {
      return;
    }

  if (cs->minute != NULL)
    {
      pnut_timer_cancel(loop, cs->minute);
      cs->minute = NULL;
    }

  if (!on)
    {
      return;
    }

  due = 60000 - (uint32_t)(callscr_so_far(cs) % 60000) + CALLSCR_TICK_LATE;
  if (pnut_timer_start(loop, due, 60000, callscr_ticked, cs,
                       &cs->minute) < 0)
    {
      pnut_log(&cs->ui->module, PNUT_LOG_WARNING, "No minute's tick");
      cs->minute = NULL;          /* The minutes stay as they are */
      return;
    }

  cs->minute_for = cs->call.answered;
}

/* A grey part's dotted frame, drawn over it (at 1 bit the canvas's light
 * grey is a dotted hairline)
 */

static void callscr_dotted(FAR lv_event_t *e)
{
  FAR lv_obj_t *obj = lv_event_get_current_target(e);
  FAR lv_layer_t *layer = lv_event_get_layer(e);
  lv_draw_line_dsc_t dsc;
  lv_area_t a;

  if (!lv_obj_has_flag(obj, CALLSCR_GREY))
    {
      return;
    }

  lv_obj_get_coords(obj, &a);
  lv_draw_line_dsc_init(&dsc);
  dsc.color      = lv_color_black();
  dsc.width      = 1;
  dsc.dash_width = 1;
  dsc.dash_gap   = 1;
  dsc.p1.x = a.x1;
  dsc.p1.y = a.y1;
  dsc.p2.x = a.x2;
  dsc.p2.y = a.y1;
  lv_draw_line(layer, &dsc);
  dsc.p1.y = a.y2;
  dsc.p2.y = a.y2;
  lv_draw_line(layer, &dsc);
  dsc.p1.x = a.x1;
  dsc.p1.y = a.y1;
  dsc.p2.x = a.x1;
  dsc.p2.y = a.y2;
  lv_draw_line(layer, &dsc);
  dsc.p1.x = a.x2;
  dsc.p2.x = a.x2;
  lv_draw_line(layer, &dsc);
}

/* A framed part drawn grey, its frame dotted, or plain, its frame 2 px
 * black
 */

static void callscr_grey(FAR lv_obj_t *obj, bool grey)
{
  if (lv_obj_has_flag(obj, CALLSCR_GREY) == grey)
    {
      return;
    }

  if (grey)
    {
      lv_obj_add_flag(obj, CALLSCR_GREY);
    }
  else
    {
      lv_obj_remove_flag(obj, CALLSCR_GREY);
    }

  lv_obj_set_style_border_width(obj, grey ? 0 : 2, 0);
  lv_obj_invalidate(obj);
}

/* The call volume as known, or the setting's default before it is */

static int callscr_volume_now(FAR const struct callscr_s *cs)
{
  return cs->volume >= 0 ? cs->volume : CALLSCR_VOL_DEF;
}

/* PH6's tiles, in a call: Mute and Hold as the topic says (Hold grey,
 * "Not yet", until answered), the volume in fives; the focused one
 * inverted.  None ringing here.
 */

static void callscr_draw_tiles(FAR struct callscr_s *cs,
                               FAR struct callscr_scr_s *st)
{
  int state = cs->call.state;
  bool active = state == PNUT_TELEPHONY_CALL_STATE_ACTIVE;
  char steps[16];
  int i;

  if (state == PNUT_TELEPHONY_CALL_STATE_INCOMING)
    {
      lv_obj_add_flag(st->tiles, LV_OBJ_FLAG_HIDDEN);
      return;
    }

  lv_obj_remove_flag(st->tiles, LV_OBJ_FLAG_HIDDEN);
  block_set_text(st->value[CALLSCR_MUTE], cs->call.muted ? UI_T_ON :
                                                           UI_T_OFF);
  snprintf(steps, sizeof(steps), UI_T_CALL_STEPS,
           (unsigned int)(callscr_volume_now(cs) + 1) / 2);
  block_set_text(st->value[CALLSCR_VOLUME], steps);
  block_set_text(st->value[CALLSCR_HOLD], !active ? UI_T_NOT_YET :
                 cs->call.held ? UI_T_ON : UI_T_OFF);
  callscr_grey(st->tile[CALLSCR_HOLD], !active);
  for (i = 0; i < CALLSCR_TILES; i++)
    {
      theme_inverted(st->tile[i], i == cs->focus);
    }
}

/* The other end as a title: the name, else the number, else "Private
 * number"
 */

static void callscr_who(FAR struct callscr_s *cs, FAR char *out,
                        FAR char *tmp)
{
  if (cs->name[0] != '\0')
    {
      describe_name(cs->name, out, UI_TEXT_MAX);
    }
  else if (cs->number[0] != '\0')
    {
      callscr_spaced(cs->number, tmp, UI_TEXT_MAX);
      describe_text(tmp, out, UI_TEXT_MAX);
    }
  else
    {
      strlcpy(out, UI_T_CALL_PRIVATE, UI_TEXT_MAX);
    }
}

/* PH21, the keypad over the call: in the header the name and the
 * minutes; the number, "in a call", the tones sent so far (the last
 * CALLSCR_SHOWN), the 12 keys; Hide and End
 */

static void callscr_draw_pad(FAR struct callscr_s *cs,
                             FAR struct screen_s *s)
{
  FAR struct callscr_scr_s *st = s->state;
  FAR char *text = s->ui->texts[0];
  FAR char *tmp = s->ui->texts[1];
  char shown[2 * CALLSCR_SHOWN + 1];
  size_t len = strlen(cs->tones);
  size_t i = len > CALLSCR_SHOWN ? len - CALLSCR_SHOWN : 0;
  size_t o = 0;

  lv_obj_add_flag(st->col, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(st->tiles, LV_OBJ_FLAG_HIDDEN);
  lv_obj_remove_flag(st->pad, LV_OBJ_FLAG_HIDDEN);
  lv_obj_set_flex_align(st->main, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                        LV_FLEX_ALIGN_START);

  callscr_who(cs, text, tmp);
  block_header_title(s->header, text);
  callscr_length(callscr_so_far(cs), text, UI_TEXT_MAX);
  block_header_tag(s->header, text);
  callscr_tick(cs, true);

  if (cs->number[0] != '\0')
    {
      callscr_spaced(cs->number, tmp, UI_TEXT_MAX);
      describe_text(tmp, text, UI_TEXT_MAX);
      block_set_text(st->pad_number, text);
    }
  else
    {
      block_set_text(st->pad_number, UI_T_CALL_PRIVATE);
    }

  /* The tones a space apart, as PH21 draws them ("2 1 #") */

  for (; i < len; i++)
    {
      shown[o++] = cs->tones[i];
      shown[o++] = ' ';
    }

  shown[o > 0 ? o - 1 : 0] = '\0';
  block_set_text(st->tones, shown);
  explicit_bzero(shown, sizeof(shown));

  lv_obj_remove_flag(st->middle, LV_OBJ_FLAG_HIDDEN);
  block_set_text(st->middle_label, UI_T_HIDE);
  lv_obj_remove_flag(st->middle_label, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(st->dots, LV_OBJ_FLAG_HIDDEN);
  callscr_grey(st->middle, false);
  block_set_text(st->right_label, UI_T_END);
}

/* PH19's line: answered, "14:05 – 14:09 · 4 min" (by the wall clock,
 * from the monotonic times the topic gives); never answered, when it rang
 * or was dialled, "14:05"
 */

static void callscr_span(FAR struct callscr_s *cs, FAR char *out,
                         size_t size)
{
  FAR const pnut_telephony_call_t *c = &cs->call;
  uint64_t length;
  time_t from;
  char a[16];
  char b[16];
  char len[32];

  if (c->answered == 0)
    {
      callscr_clock(cs->ui, (time_t)c->began, out, size);
      return;
    }

  length = c->ended > c->answered ? c->ended - c->answered : 0;
  from   = callscr_answered_at(cs);
  callscr_clock(cs->ui, from, a, sizeof(a));
  callscr_clock(cs->ui, from + (time_t)((length + 500) / 1000), b,
                sizeof(b));
  callscr_length(length, len, sizeof(len));
  snprintf(out, size, UI_T_CALL_SPAN, a, b);
  strlcat(out, UI_DOT, size);
  strlcat(out, len, size);
}

/* PH19, Call ended: how it ended (or why it never connected), who, when
 * and how long; no tiles; Close.  The rows (Call again, Message) are
 * later.
 */

static void callscr_draw_ended(FAR struct callscr_s *cs,
                               FAR struct screen_s *s)
{
  FAR struct callscr_scr_s *st = s->state;
  FAR char *text = s->ui->texts[0];
  FAR char *caps = s->ui->texts[1];
  FAR const char *label;
  bool answered = cs->call.answered != 0;

  switch (cs->call.reason)
    {
      case PNUT_TELEPHONY_CALL_REASON_BUSY:
        label = UI_T_CALL_BUSY;
        break;

      case PNUT_TELEPHONY_CALL_REASON_NO_ANSWER:
        label = UI_T_CALL_NO_ANSWER;
        break;

      case PNUT_TELEPHONY_CALL_REASON_FAILED:
        label = UI_T_CALL_FAILED;
        break;

      case PNUT_TELEPHONY_CALL_REASON_LOST:
        label = answered ? UI_T_CALL_ENDED : UI_T_CALL_FAILED;
        break;

      default:
        label = UI_T_CALL_ENDED;
        break;
    }

  full_caps(caps, UI_TEXT_MAX, label);
  block_set_text(st->label, caps);
  callscr_span(cs, text, UI_TEXT_MAX);
  lv_obj_set_style_text_font(st->status, &g_ui_text_bold, 0);
  block_set_text(st->status, text);
  lv_obj_remove_flag(st->status, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(st->tiles, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(st->middle, LV_OBJ_FLAG_HIDDEN);
  block_set_text(st->right_label, UI_T_CLOSE);
  callscr_tick(cs, false);
}

/* The keypad opened over the call, or hidden: its keys typed (a letter as
 * it is, never repeated) while it is open
 */

static void callscr_keypad(FAR struct callscr_s *cs, FAR struct screen_s *s,
                           bool open)
{
  FAR struct callscr_scr_s *st = s->state;

  if (cs->keypad != open)
    {
      cs->keypad = open;
      ui_typing(s, open);
      if (!open)
        {
          block_set_text(st->tones, "");  /* Not kept hidden either */
        }
    }
}

/* The screen's texts and softkeys from the call as it stands, changed in
 * place
 */

static void callscr_draw(FAR struct callscr_s *cs, FAR struct screen_s *s)
{
  FAR struct callscr_scr_s *st = s->state;
  FAR char *text = s->ui->texts[0];
  FAR char *caps = s->ui->texts[1];
  FAR const char *label;
  int state = cs->call.state;
  bool incoming = state == PNUT_TELEPHONY_CALL_STATE_INCOMING;

  /* The keypad only over a call answered */

  if (state != PNUT_TELEPHONY_CALL_STATE_ACTIVE)
    {
      callscr_keypad(cs, s, false);
    }

  if (cs->keypad)
    {
      callscr_draw_pad(cs, s);
      return;
    }

  lv_obj_add_flag(st->pad, LV_OBJ_FLAG_HIDDEN);
  lv_obj_remove_flag(st->col, LV_OBJ_FLAG_HIDDEN);
  block_header_tag(s->header, "");

  /* T15: "Incoming call", the column in the middle; PH17, PH18, PH6:
   * "Call", the column at the top
   */

  block_header_title(s->header, incoming ? UI_T_CALL_INCOMING : UI_T_CALL);
  lv_obj_set_flex_align(st->main, incoming ? LV_FLEX_ALIGN_CENTER :
                        LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                        LV_FLEX_ALIGN_START);
  lv_obj_set_style_pad_top(st->col, incoming ? 0 : CALLSCR_TOP, 0);
  lv_obj_set_style_pad_bottom(st->col, incoming ? 0 : CALLSCR_FOOT, 0);
  lv_obj_set_style_pad_row(st->col, incoming ? CALLSCR_GAP_IN : CALLSCR_GAP,
                           0);

  switch (state)
    {
      case PNUT_TELEPHONY_CALL_STATE_INCOMING:
        label = UI_T_CALL_CELLULAR;
        break;

      case PNUT_TELEPHONY_CALL_STATE_DIALING:
        label = UI_T_CALL_DIALING;
        break;

      case PNUT_TELEPHONY_CALL_STATE_ALERTING:
        label = UI_T_CALL_ALERTING;
        break;

      default:
        label = UI_T_CALL_ACTIVE;
        break;
    }

  full_caps(caps, UI_TEXT_MAX, label);
  block_set_text(st->label, caps);

  /* The name, and the number under it; with no name, the number in its
   * place; with no number, "Private number"
   */

  if (cs->name[0] != '\0')
    {
      describe_name(cs->name, text, UI_TEXT_MAX);
      block_set_text(st->name, text);
      callscr_spaced(cs->number, caps, UI_TEXT_MAX);
      describe_text(caps, text, UI_TEXT_MAX);
      block_set_text(st->number, text);
      lv_obj_remove_flag(st->number, LV_OBJ_FLAG_HIDDEN);
    }
  else
    {
      if (cs->number[0] != '\0')
        {
          callscr_spaced(cs->number, caps, UI_TEXT_MAX);
          describe_text(caps, text, UI_TEXT_MAX);
          block_set_text(st->name, text);
        }
      else
        {
          block_set_text(st->name, UI_T_CALL_PRIVATE);
        }

      lv_obj_add_flag(st->number, LV_OBJ_FLAG_HIDDEN);
    }

  if (state == PNUT_TELEPHONY_CALL_STATE_ENDED)
    {
      callscr_draw_ended(cs, s);
      return;
    }

  /* The state's line: none ringing here; "Calling…" and "Ringing…" bold;
   * answered, when and how long, changed once a minute
   */

  if (incoming)
    {
      lv_obj_add_flag(st->status, LV_OBJ_FLAG_HIDDEN);
    }
  else if (state == PNUT_TELEPHONY_CALL_STATE_ACTIVE)
    {
      callscr_started(cs, text, UI_TEXT_MAX);
      lv_obj_set_style_text_font(st->status, &g_ui_text, 0);
      block_set_text(st->status, text);
      lv_obj_remove_flag(st->status, LV_OBJ_FLAG_HIDDEN);
    }
  else
    {
      lv_obj_set_style_text_font(st->status, &g_ui_text_bold, 0);
      block_set_text(st->status,
                     state == PNUT_TELEPHONY_CALL_STATE_DIALING ?
                     UI_T_CALL_CALLING : UI_T_CALL_RINGING);
      lv_obj_remove_flag(st->status, LV_OBJ_FLAG_HIDDEN);
    }

  callscr_tick(cs, state == PNUT_TELEPHONY_CALL_STATE_ACTIVE);
  callscr_draw_tiles(cs, st);

  /* The softkeys: the left one blank (V10); Answer and Decline ringing
   * here; in a call the Keypad, grey until answered, and End
   */

  lv_obj_remove_flag(st->middle, LV_OBJ_FLAG_HIDDEN);
  if (incoming)
    {
      block_set_text(st->middle_label, UI_T_ANSWER);
      lv_obj_remove_flag(st->middle_label, LV_OBJ_FLAG_HIDDEN);
      lv_obj_add_flag(st->dots, LV_OBJ_FLAG_HIDDEN);
      callscr_grey(st->middle, false);
      block_set_text(st->right_label, UI_T_DECLINE);
    }
  else
    {
      lv_obj_add_flag(st->middle_label, LV_OBJ_FLAG_HIDDEN);
      lv_obj_remove_flag(st->dots, LV_OBJ_FLAG_HIDDEN);
      callscr_grey(st->middle, state != PNUT_TELEPHONY_CALL_STATE_ACTIVE);
      block_set_text(st->right_label, UI_T_END);
    }
}

/* Telephony's answers: a failure logged with the call it was asked for
 * (each request's own, carried as its answer's argument: the call shown
 * may be another by then); the topic says what became of the call
 */

static void callscr_done(FAR struct pnut_telephony_client_s *client,
                         int status, FAR const pnut_error_t *err,
                         FAR void *arg, FAR const char *what)
{
  FAR struct callscr_s *cs = (FAR struct callscr_s *)
                             ((FAR char *)client -
                              offsetof(struct callscr_s, tel));

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&cs->ui->module, PNUT_LOG_WARNING, "Call %" PRIu32
               ": %s refused: %d (%" PRIu32 ")", (uint32_t)(uintptr_t)arg,
               what, status, err != NULL ? err->code : 0);
    }
}

static void callscr_answered(FAR struct pnut_telephony_client_s *client,
                             int status,
                             FAR const pnut_telephony_reply_t *out,
                             FAR const pnut_error_t *err, FAR void *arg)
{
  callscr_done(client, status, err, arg, "Answer");
}

static void callscr_hung_up(FAR struct pnut_telephony_client_s *client,
                            int status,
                            FAR const pnut_telephony_reply_t *out,
                            FAR const pnut_error_t *err, FAR void *arg)
{
  callscr_done(client, status, err, arg, "HangUp");
}

/* Answer the call ringing here (the owner's own key only) */

static void callscr_answer(FAR struct callscr_s *cs)
{
  pnut_telephony_call_request_t in;
  int ret;

  if (!callscr_by_hand(cs))
    {
      return;
    }

  memset(&in, 0, sizeof(in));
  in.id = cs->call.id;
  ret = pnut_telephony_answer(&cs->tel, &in, CALLSCR_TIMEOUT_MS,
                              callscr_answered, CALLSCR_ID_ARG(in.id));
  if (ret < 0)
    {
      pnut_log(&cs->ui->module, PNUT_LOG_WARNING,
               "Call %" PRIu32 ": cannot answer: %d", cs->call.id, ret);
    }
}

/* End the call, or decline it: any key that asks, marked or not */

static void callscr_hang_up(FAR struct callscr_s *cs)
{
  pnut_telephony_call_request_t in;
  int ret;

  memset(&in, 0, sizeof(in));
  in.id = cs->call.id;
  ret = pnut_telephony_hang_up(&cs->tel, &in, CALLSCR_TIMEOUT_MS,
                               callscr_hung_up, CALLSCR_ID_ARG(in.id));
  if (ret < 0)
    {
      pnut_log(&cs->ui->module, PNUT_LOG_WARNING,
               "Call %" PRIu32 ": cannot hang up: %d", cs->call.id, ret);
    }
}

static void callscr_muted(FAR struct pnut_telephony_client_s *client,
                          int status, FAR const pnut_telephony_reply_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  callscr_done(client, status, err, arg, "Mute");
}

static void callscr_held(FAR struct pnut_telephony_client_s *client,
                         int status, FAR const pnut_telephony_reply_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  callscr_done(client, status, err, arg, "Hold");
}

/* A tile flipped (E, a tap; the owner's own only): Mute, as the topic
 * says it is, the other way; Hold the same, once answered; Volume
 * nothing (W and S step it)
 */

static void callscr_flip(FAR struct callscr_s *cs, int tile)
{
  pnut_telephony_mute_request_t mute;
  pnut_telephony_hold_request_t hold;
  int ret;

  if (tile == CALLSCR_VOLUME ||
      (tile == CALLSCR_HOLD &&
       cs->call.state != PNUT_TELEPHONY_CALL_STATE_ACTIVE) ||
      !callscr_by_hand(cs))
    {
      return;
    }

  if (tile == CALLSCR_MUTE)
    {
      memset(&mute, 0, sizeof(mute));
      mute.id    = cs->call.id;
      mute.muted = !cs->call.muted;
      ret = pnut_telephony_mute(&cs->tel, &mute, CALLSCR_TIMEOUT_MS,
                                callscr_muted, CALLSCR_ID_ARG(mute.id));
    }
  else
    {
      memset(&hold, 0, sizeof(hold));
      hold.id   = cs->call.id;
      hold.held = !cs->call.held;
      ret = pnut_telephony_hold(&cs->tel, &hold, CALLSCR_TIMEOUT_MS,
                                callscr_held, CALLSCR_ID_ARG(hold.id));
    }

  if (ret < 0)
    {
      pnut_log(&cs->ui->module, PNUT_LOG_WARNING, "Call %" PRIu32
               ": cannot ask Telephony: %d", cs->call.id, ret);
    }
}

static void callscr_toned(FAR struct pnut_telephony_client_s *client,
                          int status, FAR const pnut_telephony_reply_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  callscr_done(client, status, err, arg, "SendTones");
}

/* A key of the keypad: its tone sent, once answered (the owner's own key
 * only), and kept with those sent before for the call.  The tone is
 * never logged.
 */

static void callscr_tone(FAR struct callscr_s *cs, char tone)
{
  pnut_telephony_tones_request_t in;
  size_t len = strlen(cs->tones);
  int ret;

  if (cs->call.state != PNUT_TELEPHONY_CALL_STATE_ACTIVE ||
      !callscr_by_hand(cs))
    {
      return;
    }

  memset(&in, 0, sizeof(in));
  in.id       = cs->call.id;
  in.tones[0] = tone;
  ret = pnut_telephony_send_tones(&cs->tel, &in, CALLSCR_TIMEOUT_MS,
                                  callscr_toned, CALLSCR_ID_ARG(in.id));
  explicit_bzero(&in, sizeof(in));
  if (ret < 0)
    {
      pnut_log(&cs->ui->module, PNUT_LOG_WARNING, "Call %" PRIu32
               ": cannot send a tone: %d", cs->call.id, ret);
      return;
    }

  if (len == CALLSCR_TONES)
    {
      memmove(cs->tones, cs->tones + 1, --len);
    }

  cs->tones[len]     = tone;
  cs->tones[len + 1] = '\0';
}

/* The call volume as the setting says, once no change is out */

static void callscr_volume_known(FAR struct callscr_s *cs)
{
  int64_t v;

  if (cs->volume_out > 0)
    {
      return;
    }

  if (!cs->setting.known ||
      cs->setting.value.which_value != PNUT_SETTING_VALUE_INTEGER_TAG)
    {
      cs->volume = -1;
      return;
    }

  v = cs->setting.value.value.integer;
  cs->volume = (int8_t)(v < 0 ? 0 : v > CALLSCR_VOL_MAX ? CALLSCR_VOL_MAX :
                        v);
}

static void callscr_volume_changed(FAR void *arg, int index)
{
  FAR struct callscr_s *cs = arg;

  callscr_volume_known(cs);
  if (callscr_screen(cs->ui) != NULL)
    {
      callscr_check(cs);
    }
}

/* Settings' answer to a change: taken, the value asked stays shown (the
 * watch reads the setting again after, which says the same); refused,
 * the setting's value as it stands, once no other change is out
 */

static void callscr_volume_set(FAR void *arg, int status, uint32_t code)
{
  FAR struct callscr_s *cs = arg;

  cs->volume_out--;
  if (status == PNUT_STATUS_OK)
    {
      return;
    }

  pnut_log(&cs->ui->module, PNUT_LOG_WARNING,
           "Call volume not set: %d (%" PRIu32 ")", status, code);
  callscr_volume_known(cs);
  if (callscr_screen(cs->ui) != NULL)
    {
      callscr_check(cs);
    }
}

/* W and S: the call volume a step up or down, 0 to 10, written through
 * Settings, so that the next call keeps it (Telephony sets the modem's
 * level from it); shown at once as asked
 */

static void callscr_volume(FAR struct callscr_s *cs, int step)
{
  int v = callscr_volume_now(cs) + step;
  int ret;

  v = v < 0 ? 0 : v > CALLSCR_VOL_MAX ? CALLSCR_VOL_MAX : v;
  if (!cs->watch_open || v == callscr_volume_now(cs))
    {
      return;
    }

  ret = setting_set_int(&cs->watch, 0, v, callscr_volume_set, cs);
  if (ret < 0)
    {
      pnut_log(&cs->ui->module, PNUT_LOG_WARNING,
               "Call volume not set: %d", ret);
      return;
    }

  cs->volume_out++;
  cs->volume = (int8_t)v;
}

/* Do not disturb, as Notifications' topic says (the header's moon) */

static bool callscr_dnd(FAR struct ui_s *ui)
{
  return ui->notif_open && ui->notif.has_info && ui->notif.info.dnd;
}

static void callscr_audio_done(FAR struct pnut_audio_client_s *client,
                               int status, FAR const pnut_audio_reply_t *out,
                               FAR const pnut_error_t *err, FAR void *arg)
{
}

/* The ring's sound stopped by its handle, if one plays */

static void callscr_hush(FAR struct callscr_s *cs, uint32_t sound)
{
  pnut_audio_stop_request_t in;

  if (sound == 0)
    {
      return;
    }

  memset(&in, 0, sizeof(in));
  in.handle = sound;
  if (pnut_audio_stop(&cs->audio, &in, CALLSCR_TIMEOUT_MS,
                      callscr_audio_done, cs) < 0)
    {
      pnut_log(&cs->ui->module, PNUT_LOG_WARNING, "Ring not stopped");
    }
}

/* Play's answer: the sound's handle, to stop it by; stopped at once if
 * the call stopped ringing meanwhile
 */

static void callscr_played(FAR struct pnut_audio_client_s *client,
                           int status,
                           FAR const pnut_audio_play_reply_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct callscr_s *cs = arg;

  cs->playing = false;
  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&cs->ui->module, PNUT_LOG_WARNING, "No ring: %d (%" PRIu32
               ")", status, err != NULL ? err->code : 0);
      return;
    }

  if (!cs->ringing)
    {
      callscr_hush(cs, out->handle);
      return;
    }

  cs->sound = out->handle;
}

/* The ring's sound, once: "ring" of the use RING, never looped */

static void callscr_play(FAR struct callscr_s *cs)
{
  pnut_audio_play_request_t in;

  if (cs->playing)
    {
      return;                     /* Audio has not answered the last */
    }

  memset(&in, 0, sizeof(in));
  strlcpy(in.name, CALLSCR_SOUND, sizeof(in.name));
  in.use  = PNUT_AUDIO_USE_AUDIO_USE_RING;
  in.loop = false;
  if (pnut_audio_play(&cs->audio, &in, CALLSCR_TIMEOUT_MS, callscr_played,
                      cs) < 0)
    {
      return;                     /* Audio not reached: the next time */
    }

  cs->playing = true;
}

static void callscr_haptics_done(FAR struct pnut_haptics_client_s *client,
                                 int status,
                                 FAR const pnut_haptics_reply_t *out,
                                 FAR const pnut_error_t *err, FAR void *arg)
{
}

/* The ring's vibration on (Haptics' ring effect, until stopped) or off
 * (its use stopped); on owed until Haptics is reached
 */

static void callscr_buzz(FAR struct callscr_s *cs, bool on)
{
  pnut_haptics_effect_request_t effect;
  pnut_haptics_stop_request_t stop;
  int ret;

  cs->buzz_owed = false;
  if (on)
    {
      memset(&effect, 0, sizeof(effect));
      effect.effect = PNUT_HAPTICS_EFFECT_NAME_HAPTICS_EFFECT_RING;
      effect.use    = PNUT_HAPTICS_USE_HAPTICS_USE_RING;
      ret = pnut_haptics_effect(&cs->haptics, &effect, CALLSCR_TIMEOUT_MS,
                                callscr_haptics_done, cs);
      cs->buzz_owed = ret < 0;
      return;
    }

  memset(&stop, 0, sizeof(stop));
  stop.use = PNUT_HAPTICS_USE_HAPTICS_USE_RING;
  pnut_haptics_stop(&cs->haptics, &stop, CALLSCR_TIMEOUT_MS,
                    callscr_haptics_done, cs);
}

static void callscr_ring_on(FAR struct callscr_s *cs, bool on);

/* Every CALLSCR_RING_MS while it rings: the sound again, unless Do not
 * disturb came on meanwhile
 */

static void callscr_ring_tick(FAR struct pnut_loop_s *loop,
                              FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct callscr_s *cs = arg;

  if (callscr_dnd(cs->ui))
    {
      callscr_ring_on(cs, false);
      return;
    }

  callscr_play(cs);
}

static void callscr_ring_on(FAR struct callscr_s *cs, bool on)
{
  FAR struct pnut_loop_s *loop = cs->ui->module.loop;

  if (cs->ringing == on)
    {
      return;
    }

  cs->ringing = on;
  if (on)
    {
      pnut_log(&cs->ui->module, PNUT_LOG_DEBUG, "Call %" PRIu32
               ": ringing", cs->call.id);
      callscr_play(cs);
      if (pnut_timer_start(loop, CALLSCR_RING_MS, CALLSCR_RING_MS,
                           callscr_ring_tick, cs, &cs->ring) < 0)
        {
          cs->ring = NULL;        /* Rung once only */
        }

      callscr_buzz(cs, true);
      return;
    }

  if (cs->ring != NULL)
    {
      pnut_timer_cancel(loop, cs->ring);
      cs->ring = NULL;
    }

  callscr_hush(cs, cs->sound);    /* One out stops as it is answered */
  cs->sound = 0;
  callscr_buzz(cs, false);
}

/* The ring as the call stands: on while the call seen rings here, Do not
 * disturb off
 */

static void callscr_ring(FAR struct callscr_s *cs)
{
  callscr_ring_on(cs, cs->call.id != 0 && cs->call.id == cs->live &&
                  cs->call.state == PNUT_TELEPHONY_CALL_STATE_INCOMING &&
                  !callscr_dnd(cs->ui));
}

/* Haptics reached: the ring's vibration if owed; else a stop, should a
 * system UI before this one have left it on
 */

static void callscr_haptics_state(FAR struct pnut_haptics_client_s *client,
                                  bool connected, FAR void *arg)
{
  FAR struct callscr_s *cs = arg;

  if (connected)
    {
      callscr_buzz(cs, cs->ringing);
    }
}

/* Nothing more owed for the name of the call shown: its first draw waits
 * no longer
 */

static void callscr_settle(FAR struct callscr_s *cs)
{
  if (cs->asking || cs->ask_owed || cs->matching || cs->match_owed)
    {
      return;
    }

  if (cs->wait != NULL)
    {
      pnut_timer_cancel(cs->ui->module.loop, cs->wait);
      cs->wait = NULL;
    }

  cs->waiting = false;
}

static void callscr_waited(FAR struct pnut_loop_s *loop,
                           FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct callscr_s *cs = arg;

  cs->wait    = NULL;
  cs->waiting = false;
  callscr_check(cs);
}

/* Contacts' answer: the name of the number asked, if it is still the
 * call's; none for a number no contact holds
 */

static void callscr_matched(FAR struct pnut_contacts_client_s *client,
                            int status, FAR const pnut_contacts_match_t *out,
                            FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct callscr_s *cs = arg;

  cs->matching = false;
  if (cs->matched_call != cs->calls ||
      strcmp(cs->matched, cs->number) != 0)
    {
      cs->match_owed = true;      /* Another call or number since */
    }
  else if (!callscr_wanted(cs))
    {
      return;                     /* The call ended meanwhile */
    }
  else if (status == PNUT_STATUS_OK)
    {
      strlcpy(cs->name, out->id != 0 ? out->name : "", sizeof(cs->name));
    }
  else
    {
      /* The connection going fails the calls out before its state is
       * told: asked again once Contacts is back
       */

      pnut_log(&cs->ui->module, PNUT_LOG_WARNING, "Call %" PRIu32
               ": no name: %d", cs->call.id, status);
      cs->match_owed = status == PNUT_STATUS_UNAVAILABLE;
    }

  if (cs->match_owed)
    {
      callscr_match(cs);
    }

  callscr_settle(cs);
  callscr_check(cs);
}

/* Ask Contacts for the number's name: once Contacts is reached, once a
 * Match out ends
 */

static void callscr_match(FAR struct callscr_s *cs)
{
  pnut_contacts_match_request_t in;
  int ret;

  cs->match_owed = false;
  if (cs->number[0] == '\0')
    {
      return;                     /* No number, no name */
    }

  if (cs->matching || !cs->contacts_up)
    {
      cs->match_owed = true;
      return;
    }

  memset(&in, 0, sizeof(in));
  strlcpy(in.number, cs->number, sizeof(in.number));
  strlcpy(cs->matched, cs->number, sizeof(cs->matched));
  cs->matched_call = cs->calls;
  ret = pnut_contacts_match(&cs->contacts, &in, CALLSCR_TIMEOUT_MS,
                            callscr_matched, cs);
  if (ret < 0)
    {
      pnut_log(&cs->ui->module, PNUT_LOG_WARNING, "Call %" PRIu32
               ": cannot ask for the name: %d", cs->call.id, ret);
      cs->match_owed = true;      /* Once Contacts is reached again */
      return;
    }

  cs->matching = true;
}

/* CallInfo's answer: the other end's number, if it is of the call live;
 * a new one is matched to a name
 */

static void callscr_info(FAR struct pnut_telephony_client_s *client,
                         int status,
                         FAR const pnut_telephony_call_info_t *out,
                         FAR void *arg)
{
  FAR struct callscr_s *cs = arg;

  cs->asking = false;
  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&cs->ui->module, PNUT_LOG_WARNING, "Call %" PRIu32
               ": no number: %d", cs->call.id, status);
      cs->ask_owed = cs->ask_owed || status == PNUT_STATUS_UNAVAILABLE;
    }
  else if (out->id == cs->call.id && callscr_wanted(cs) &&
           strcmp(out->number, cs->number) != 0)
    {
      pnut_log(&cs->ui->module, PNUT_LOG_DEBUG, "Call %" PRIu32 ": %s",
               out->id, out->number);
      strlcpy(cs->number, out->number, sizeof(cs->number));
      cs->name[0] = '\0';
      callscr_match(cs);
    }

  if (cs->ask_owed)
    {
      callscr_ask(cs);
    }

  callscr_settle(cs);
  callscr_check(cs);
}

static void callscr_info_done(FAR struct pnut_telephony_client_s *client,
                              int status,
                              FAR const pnut_telephony_call_info_t *out,
                              FAR const pnut_error_t *err, FAR void *arg)
{
  callscr_info(client, status, out, arg);
}

/* Ask Telephony for the other end's number: once Telephony is reached,
 * once a CallInfo out ends
 */

static void callscr_ask(FAR struct callscr_s *cs)
{
  pnut_telephony_call_info_request_t in;
  int ret;

  cs->ask_owed = false;
  if (cs->asking || !cs->tel_up)
    {
      cs->ask_owed = true;
      return;
    }

  memset(&in, 0, sizeof(in));
  ret = pnut_telephony_call_info(&cs->tel, &in, CALLSCR_TIMEOUT_MS,
                                 callscr_info_done, cs);
  if (ret < 0)
    {
      pnut_log(&cs->ui->module, PNUT_LOG_WARNING, "Call %" PRIu32
               ": cannot ask for the number: %d", cs->call.id, ret);
      cs->ask_owed = true;        /* Once Telephony is reached again */
      return;
    }

  cs->asking = true;
}

/* Telephony or Contacts reached (again): what was owed asked (a request
 * out as the connection went was failed first, and owed then)
 */

/* A call under way that Telephony can no longer say anything about (it
 * went, or was never reached since the UI started): lost with it, shown
 * as Call ended, never left up over everything
 */

static void callscr_lost(FAR struct callscr_s *cs, FAR const char *why)
{
  if (cs->call.id == 0 || cs->call.id != cs->live ||
      !callscr_live(cs->call.state))
    {
      return;
    }

  pnut_log(&cs->ui->module, PNUT_LOG_WARNING, "Call %" PRIu32 ": %s",
           cs->call.id, why);
  cs->call.state  = PNUT_TELEPHONY_CALL_STATE_ENDED;
  cs->call.reason = PNUT_TELEPHONY_CALL_REASON_LOST;
  cs->call.ended  = callscr_ms();
  explicit_bzero(cs->tones, sizeof(cs->tones));
  callscr_ring(cs);
  callscr_check(cs);
}

/* Telephony not reached in CALLSCR_REACH_MS since the UI started: a call
 * the topic's last event left under way is lost (Telephony may never
 * come back to end it)
 */

static void callscr_unreached(FAR struct pnut_loop_s *loop,
                              FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct callscr_s *cs = arg;

  cs->reach = NULL;
  if (!cs->tel_up)
    {
      callscr_lost(cs, "Telephony not reached");
    }
}

static void callscr_tel_state(FAR struct pnut_telephony_client_s *client,
                              bool connected, FAR void *arg)
{
  FAR struct callscr_s *cs = arg;

  cs->tel_up = connected;
  if (!connected)
    {
      callscr_lost(cs, "Telephony gone");
      return;
    }

  if (cs->reach != NULL)
    {
      pnut_timer_cancel(cs->ui->module.loop, cs->reach);
      cs->reach = NULL;
    }

  if (cs->ask_owed)
    {
      callscr_ask(cs);
    }
}

static void callscr_contacts_state(FAR struct pnut_contacts_client_s *client,
                                   bool connected, FAR void *arg)
{
  FAR struct callscr_s *cs = arg;

  cs->contacts_up = connected;
  if (connected && cs->match_owed)
    {
      callscr_match(cs);
    }
}

/* Whether the topic's call is another than the one seen under way:
 * another id, or the same id under way again after Telephony started
 * again (its ids start from 1 each time): after it ended, or ringing
 * here or dialled after it had moved on
 */

static bool callscr_new(FAR const struct callscr_s *cs,
                        FAR const pnut_telephony_call_t *msg)
{
  int was = cs->call.state;

  if (msg->id != cs->live || cs->call.id != msg->id)
    {
      return true;
    }

  return was == PNUT_TELEPHONY_CALL_STATE_ENDED ||
         (msg->state == PNUT_TELEPHONY_CALL_STATE_INCOMING &&
          was != PNUT_TELEPHONY_CALL_STATE_INCOMING) ||
         (msg->state == PNUT_TELEPHONY_CALL_STATE_DIALING &&
          was != PNUT_TELEPHONY_CALL_STATE_DIALING);
}

/* The topic: a call came, moved on or ended.  A call first seen under way
 * is the one shown: its number asked, its first draw waiting for the
 * name; once Telephony has the number (number_known), asked again.
 */

static void callscr_event(FAR struct pnut_telephony_call_reader_s *reader,
                          FAR const pnut_telephony_call_t *msg,
                          FAR void *arg)
{
  FAR struct callscr_s *cs = arg;
  FAR struct screen_s *s;
  bool known = msg->id == cs->call.id && cs->call.number_known;
  bool fresh = msg->id != 0 && callscr_live(msg->state) &&
               callscr_new(cs, msg);
  int ret;

  pnut_log(&cs->ui->module, PNUT_LOG_DEBUG, "Call %" PRIu32 ": %d, %d",
           msg->id, (int)msg->state, (int)msg->reason);
  cs->call = *msg;
  if (fresh)
    {
      cs->calls++;
      cs->live   = msg->id;
      cs->over   = 0;
      cs->ended  = 0;
      cs->answered_for  = 0;
      cs->answered_wall = 0;
      cs->focus  = CALLSCR_MUTE;  /* PH6: Mute focused from the first */
      explicit_bzero(cs->tones, sizeof(cs->tones));
      explicit_bzero(cs->number, sizeof(cs->number));
      explicit_bzero(cs->name, sizeof(cs->name));
      cs->matched[0] = '\0';
      if (cs->wait != NULL)
        {
          pnut_timer_cancel(cs->ui->module.loop, cs->wait);
          cs->wait = NULL;
        }

      if (cs->close != NULL)
        {
          pnut_timer_cancel(cs->ui->module.loop, cs->close);
          cs->close = NULL;       /* The last call's Call ended */
        }

      /* An alarm ringing is snoozed, as a key on its screen would; the
       * call's screen shows and rings (the design note's 8.6)
       */

      if (msg->state == PNUT_TELEPHONY_CALL_STATE_INCOMING &&
          cs->ui->ring_open)
        {
          ring_snooze(&cs->ui->ring);
        }

      /* The screen still up (the last call's): new again, as the ringing
       * screen is for another alarm, so that a key meant for the last
       * call (Enter as its other end hung up) never acts on this one
       */

      s = callscr_screen(cs->ui);
      if (s != NULL)
        {
          callscr_keypad(cs, s, false);   /* Its typing off with it */
          ui_arm(s);
        }

      cs->keypad = false;

      cs->waiting = true;
      ret = pnut_timer_start(cs->ui->module.loop, CALLSCR_NAME_MS, 0,
                             callscr_waited, cs, &cs->wait);
      if (ret < 0)
        {
          cs->wait    = NULL;
          cs->waiting = false;    /* Drawn at once, the name after */
        }

      callscr_ask(cs);
    }
  else if (msg->id == cs->live && msg->number_known && !known)
    {
      callscr_ask(cs);            /* The number came: asked again */
    }

  if (!callscr_live(msg->state))
    {
      explicit_bzero(cs->tones, sizeof(cs->tones));
    }

  callscr_ring(cs);
  callscr_settle(cs);
  callscr_check(cs);
}

/* Take the screen off, if it is up */

static void callscr_close(FAR struct callscr_s *cs, FAR struct screen_s *s)
{
  FAR struct ui_s *ui = cs->ui;

  cs->keypad = false;             /* Its typing goes with the screen */
  callscr_tick(cs, false);
  if (cs->close != NULL)
    {
      pnut_timer_cancel(ui->module.loop, cs->close);
      cs->close = NULL;
    }

  if (s != NULL)
    {
      display_switch(&ui->display);
      ui_remove(ui, s);
      ui_place(ui);
    }
}

/* Call ended's time is up, or a key closed it: the screen is over for
 * that call
 */

static void callscr_over(FAR struct callscr_s *cs)
{
  cs->over = cs->call.id;
  callscr_check(cs);
}

static void callscr_closed(FAR struct pnut_loop_s *loop,
                           FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct callscr_s *cs = arg;

  cs->close = NULL;
  callscr_over(cs);
}

/****************************************************************************
 * The call screen
 ****************************************************************************/

static FAR lv_obj_t *callscr_text(FAR lv_obj_t *parent,
                                  FAR const lv_font_t *font)
{
  FAR lv_obj_t *label = lv_label_create(parent);

  theme_label(label, font);
  lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
  lv_obj_set_width(label, lv_pct(100));
  lv_label_set_text(label, "");
  return label;
}

/* A tile (PH6): an icon over its name over its value, framed, tapped as
 * a block of CALLSCR_TILE_ID and its index
 */

static FAR lv_obj_t *callscr_tile(FAR struct callscr_scr_s *st, int i,
                                  FAR const char *icon,
                                  FAR const char *name)
{
  FAR lv_obj_t *tile = lv_obj_create(st->tiles);
  FAR lv_obj_t *label;

  theme_box(tile);
  lv_obj_set_size(tile, CALLSCR_TILE_W, CALLSCR_TILE_H);
  lv_obj_set_style_border_width(tile, 2, 0);
  lv_obj_set_style_border_color(tile, lv_color_black(), 0);
  lv_obj_set_flex_flow(tile, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(tile, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_row(tile, 2, 0);
  lv_obj_add_event_cb(tile, callscr_dotted, LV_EVENT_DRAW_MAIN_END, NULL);

  label = lv_label_create(tile);
  theme_label(label, &g_ui_icons_16);
  lv_label_set_text(label, icon);
  label = lv_label_create(tile);
  theme_label(label, &g_ui_text_bold);
  lv_label_set_text(label, name);
  st->value[i] = lv_label_create(tile);
  theme_label(st->value[i], &g_ui_small);
  lv_label_set_text(st->value[i], "");
  block_tappable(tile, CALLSCR_TILE_ID | i);
  st->tile[i] = tile;
  return tile;
}

/* The Keypad softkey's icon, PH6's nine dots, in the middle softkey's
 * box: drawn as squares, which at 1 bit read better than an icon's
 * strokes this small
 */

static FAR lv_obj_t *callscr_dots(FAR lv_obj_t *box)
{
  FAR lv_obj_t *dots = lv_obj_create(box);
  FAR lv_obj_t *dot;
  int i;

  theme_box(dots);
  lv_obj_remove_flag(dots, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_size(dots, CALLSCR_DOTS, CALLSCR_DOTS);
  lv_obj_center(dots);
  for (i = 0; i < 9; i++)
    {
      dot = lv_obj_create(dots);
      theme_box(dot);
      lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
      lv_obj_set_pos(dot, CALLSCR_DOT + (i % 3) * 2 * CALLSCR_DOT,
                     CALLSCR_DOT + (i / 3) * 2 * CALLSCR_DOT);
      lv_obj_set_size(dot, CALLSCR_DOT, CALLSCR_DOT);
      lv_obj_set_style_bg_color(dot, lv_color_black(), 0);
      lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    }

  return dots;
}

/* A key of the keypad (PH21): its digit and its letters side by side,
 * framed light grey (dotted), tapped as a block of CALLSCR_KEY_ID and its
 * index
 */

static void callscr_key_block(FAR lv_obj_t *parent, int i)
{
  FAR lv_obj_t *key = lv_obj_create(parent);
  FAR lv_obj_t *label;
  char tone[2];

  theme_box(key);
  lv_obj_set_size(key, CALLSCR_KEY_W, CALLSCR_KEY_H);
  lv_obj_add_flag(key, CALLSCR_GREY);
  lv_obj_add_event_cb(key, callscr_dotted, LV_EVENT_DRAW_MAIN_END, NULL);
  lv_obj_set_flex_flow(key, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(key, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(key, CALLSCR_KEY_GAP, 0);

  tone[0] = g_callscr_keys[i].tone;
  tone[1] = '\0';
  label = lv_label_create(key);
  theme_label(label, &g_ui_large_bold);
  lv_label_set_text(label, tone);
  if (g_callscr_keys[i].letters[0] != '\0')
    {
      label = lv_label_create(key);
      theme_label(label, &g_ui_small);
      lv_label_set_text(label, g_callscr_keys[i].letters);
    }

  block_tappable(key, CALLSCR_KEY_ID | i);
}

/* PH21's part: the number and "in a call", "TONES SENT" and how, the
 * tones, the keys
 */

static void callscr_build_pad(FAR struct callscr_scr_s *st)
{
  FAR lv_obj_t *row;
  FAR lv_obj_t *col;
  FAR lv_obj_t *label;
  FAR lv_obj_t *caret;
  char caps[64];
  int i;

  st->pad = lv_obj_create(st->main);
  theme_box(st->pad);
  lv_obj_set_size(st->pad, 240, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(st->pad, LV_FLEX_FLOW_COLUMN);
  lv_obj_add_flag(st->pad, LV_OBJ_FLAG_HIDDEN);

  row = lv_obj_create(st->pad);
  theme_box(row);
  lv_obj_set_size(row, 240, LV_SIZE_CONTENT);
  lv_obj_set_style_pad_top(row, 8, 0);
  lv_obj_set_style_pad_hor(row, 10, 0);
  st->pad_number = lv_label_create(row);
  theme_label(st->pad_number, &g_ui_text_bold);
  lv_label_set_text(st->pad_number, "");
  lv_obj_align(st->pad_number, LV_ALIGN_LEFT_MID, 0, 0);
  label = lv_label_create(row);
  theme_label(label, &g_ui_text);
  lv_label_set_text(label, UI_T_IN_A_CALL);
  lv_obj_align(label, LV_ALIGN_RIGHT_MID, 0, 0);

  col = lv_obj_create(st->pad);
  theme_box(col);
  lv_obj_set_size(col, 240, LV_SIZE_CONTENT);
  lv_obj_set_style_pad_top(col, 6, 0);
  lv_obj_set_style_pad_hor(col, 8, 0);
  lv_obj_set_style_pad_row(col, 6, 0);
  lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);

  row = lv_obj_create(col);
  theme_box(row);
  lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
  label = lv_label_create(row);
  theme_caps(label);
  full_caps(caps, sizeof(caps), UI_T_TONES_SENT);
  lv_label_set_text(label, caps);
  lv_obj_align(label, LV_ALIGN_LEFT_MID, 0, 0);
  label = lv_label_create(row);
  theme_label(label, &g_ui_small);
  lv_label_set_text(label, UI_T_TONES_HOW);
  lv_obj_align(label, LV_ALIGN_RIGHT_MID, 0, 0);

  /* The tones so far, the caret after them */

  row = lv_obj_create(col);
  theme_box(row);
  lv_obj_set_size(row, lv_pct(100), 30);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(row, 3, 0);
  st->tones = lv_label_create(row);
  theme_label(st->tones, &g_ui_big);
  lv_label_set_text(st->tones, "");
  caret = lv_obj_create(row);
  theme_box(caret);
  lv_obj_set_size(caret, 2, 20);
  lv_obj_set_style_bg_color(caret, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(caret, LV_OPA_COVER, 0);

  row = lv_obj_create(col);
  theme_box(row);
  lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW_WRAP);
  lv_obj_set_style_pad_column(row, CALLSCR_KEY_GAP, 0);
  lv_obj_set_style_pad_row(row, CALLSCR_KEY_GAP, 0);
  for (i = 0; i < CALLSCR_KEYS; i++)
    {
      callscr_key_block(row, i);
    }
}

static void callscr_build(FAR struct screen_s *s)
{
  FAR struct callscr_scr_s *st = s->state;
  FAR struct callscr_s *cs = &s->ui->calls;
  FAR lv_obj_t *cell;

  ui_header(s, UI_ICON_PHONE, UI_T_CALL);

  /* Between the header and the softkeys: the column, at the top or in the
   * middle
   */

  st->main = lv_obj_create(s->root);
  theme_box(st->main);
  lv_obj_set_pos(st->main, 0, BLOCK_HEADER_H);
  lv_obj_set_size(st->main, 240, CALLSCR_MAIN_H);
  lv_obj_set_flex_flow(st->main, LV_FLEX_FLOW_COLUMN);

  st->col = lv_obj_create(st->main);
  theme_box(st->col);
  lv_obj_set_size(st->col, 240, LV_SIZE_CONTENT);
  lv_obj_set_style_pad_hor(st->col, CALLSCR_SIDE, 0);
  lv_obj_set_flex_flow(st->col, LV_FLEX_FLOW_COLUMN);

  st->label = callscr_text(st->col, &g_ui_small);
  theme_caps(st->label);
  st->name   = callscr_text(st->col, &g_ui_big);
  st->number = callscr_text(st->col, &g_ui_text_bold);
  st->status = callscr_text(st->col, &g_ui_text);

  /* Under it, in a call, the tiles */

  st->tiles = lv_obj_create(st->main);
  theme_box(st->tiles);
  lv_obj_set_size(st->tiles, 240, CALLSCR_TILE_H);
  lv_obj_set_flex_flow(st->tiles, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(st->tiles, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(st->tiles, CALLSCR_TILE_GAP, 0);
  callscr_tile(st, CALLSCR_MUTE, UI_ICON_MIC_OFF, UI_T_MUTE);
  callscr_tile(st, CALLSCR_VOLUME, UI_ICON_VOLUME, UI_T_VOLUME);
  callscr_tile(st, CALLSCR_HOLD, UI_ICON_PAUSE, UI_T_CALL_HOLD);
  callscr_build_pad(st);

  /* The softkeys, their labels changed in place: the middle one boxed */

  st->keys = block_softkeys(s->root, "", UI_T_ANSWER, UI_T_DECLINE);
  cell = block_softkey(st->keys, 1);
  st->middle       = lv_obj_get_child(cell, 0);
  st->middle_label = lv_obj_get_child(st->middle, 0);
  st->dots         = callscr_dots(st->middle);
  st->right_label  = lv_obj_get_child(block_softkey(st->keys, 2), 0);
  lv_obj_add_event_cb(st->middle, callscr_dotted, LV_EVENT_DRAW_MAIN_END,
                      NULL);

  callscr_draw(cs, s);
}

/* Ringing here: Enter, the middle softkey (or either held) answers, Q and
 * the right softkey decline.  In a call: A and D move over the tiles, E
 * flips the focused one, W and S step the volume, Enter and the middle
 * softkey open the keypad once answered, Q and the right softkey end it.
 * Every other key does nothing (Home, the centre's keys too).  Answering,
 * the keypad's opening and tones, Mute and Hold take only the owner's own
 * keys (callscr_by_hand()); a key of the developer's shell may still end
 * or decline a call.
 */

static bool callscr_key(FAR struct screen_s *s, uint8_t action, uint32_t ch)
{
  FAR struct callscr_s *cs = &s->ui->calls;
  FAR struct input_s *in = s->ui->config.input;
  int state = cs->call.state;
  uint32_t tone;

  /* Call ended: any key closes it, once it took no key in its first
   * 500 ms on the glass (the UI's arming)
   */

  if (state == PNUT_TELEPHONY_CALL_STATE_ENDED && cs->ended == cs->call.id)
    {
      callscr_over(cs);
      return true;
    }

  if (!callscr_live(state))
    {
      return true;
    }

  /* The keypad: a letter its digit or symbol, as Dial types it (Q is #
   * here, not End); Enter or the middle softkey hides it, the right
   * softkey ends the call
   */

  if (cs->keypad)
    {
      switch (action)
        {
          case UI_ACT_CHAR:
            tone = keymap_printed(in != NULL ? input_layout(in) : NULL, ch);
            if (tone != 0 && tone < 0x80 &&
                strchr(CALLSCR_TONE_KEYS, (int)tone) != NULL)
              {
                callscr_tone(cs, (char)tone);
              }

            break;

          case UI_ACT_CONFIRM:
          case UI_ACT_ENTER:
          case UI_ACT_SOFT_MIDDLE:
          case UI_ACT_HOLD:
            callscr_keypad(cs, s, false);
            break;

          case UI_ACT_SOFT_RIGHT:
            callscr_hang_up(cs);
            return true;

          default:
            return true;
        }

      callscr_draw(cs, s);
      return true;
    }

  if (state == PNUT_TELEPHONY_CALL_STATE_INCOMING)
    {
      if (action == UI_ACT_ENTER || action == UI_ACT_SOFT_MIDDLE ||
          action == UI_ACT_HOLD)
        {
          callscr_answer(cs);
        }
      else if (action == UI_ACT_BACK || action == UI_ACT_SOFT_RIGHT)
        {
          callscr_hang_up(cs);
        }

      return true;
    }

  switch (action)
    {
      case UI_ACT_LEFT:
        cs->focus = cs->focus > 0 ? cs->focus - 1 : 0;
        break;

      case UI_ACT_RIGHT:
        cs->focus = cs->focus < CALLSCR_TILES - 1 ? cs->focus + 1 :
                    cs->focus;
        break;

      case UI_ACT_OPEN:
        callscr_flip(cs, cs->focus);
        break;

      case UI_ACT_UP:
        callscr_volume(cs, CALLSCR_VOL_STEP);
        break;

      case UI_ACT_DOWN:
        callscr_volume(cs, -CALLSCR_VOL_STEP);
        break;

      case UI_ACT_ENTER:
      case UI_ACT_SOFT_MIDDLE:
      case UI_ACT_HOLD:
        if (state != PNUT_TELEPHONY_CALL_STATE_ACTIVE ||
            !callscr_by_hand(cs))
          {
            return true;          /* The Keypad grey, a shell's key */
          }

        callscr_keypad(cs, s, true);
        break;

      case UI_ACT_BACK:
      case UI_ACT_SOFT_RIGHT:
        callscr_hang_up(cs);
        return true;

      default:
        return true;
    }

  callscr_draw(cs, s);
  return true;
}

/* A tile tapped, in a call: focused and flipped, as E would; a key of
 * the keypad: its tone sent
 */

static void callscr_tap(FAR struct screen_s *s, uint16_t id)
{
  FAR struct callscr_s *cs = &s->ui->calls;
  int tile = id & 0xff;

  if ((id & 0xff00) == CALLSCR_KEY_ID && tile < CALLSCR_KEYS &&
      cs->keypad)
    {
      callscr_tone(cs, g_callscr_keys[tile].tone);
      callscr_draw(cs, s);
      return;
    }

  if ((id & 0xff00) != CALLSCR_TILE_ID || tile >= CALLSCR_TILES ||
      !callscr_live(cs->call.state) ||
      cs->call.state == PNUT_TELEPHONY_CALL_STATE_INCOMING || cs->keypad)
    {
      return;
    }

  cs->focus = (uint8_t)tile;
  callscr_flip(cs, tile);
  callscr_draw(cs, s);
}

/* The device's state changed: Do not disturb, maybe; the ring as it now
 * stands
 */

static void callscr_status(FAR struct screen_s *s, uint8_t what)
{
  callscr_ring(&s->ui->calls);
}

static void callscr_leave(FAR struct screen_s *s)
{
  callscr_tick(&s->ui->calls, false);
}

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct screen_class_s g_scr_call =
{
  "call",
  callscr_build,
  callscr_key,
  callscr_tap,
  callscr_status,
  callscr_leave,
  sizeof(struct callscr_scr_s),
  true
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int callscr_start(FAR struct callscr_s *cs, FAR struct ui_s *ui,
                  FAR const char *service)
{
  int ret;

  memset(cs, 0, sizeof(*cs));
  cs->ui = ui;

  /* A call the topic left under way is lost if Telephony is not reached
   * soon (it would never say it ended)
   */

  if (pnut_timer_start(ui->module.loop, CALLSCR_REACH_MS, 0,
                       callscr_unreached, cs, &cs->reach) < 0)
    {
      cs->reach = NULL;
    }

  ret = pnut_telephony_connect(ui->module.loop, service, callscr_tel_state,
                               cs, &cs->tel);
  if (ret < 0)
    {
      return ret;
    }

  cs->tel_open = true;
  ret = pnut_contacts_connect(ui->module.loop, CALLSCR_CONTACTS,
                              callscr_contacts_state, cs, &cs->contacts);
  if (ret < 0)
    {
      callscr_stop(cs);
      return ret;
    }

  cs->contacts_open = true;
  ret = pnut_audio_connect(ui->module.loop, CALLSCR_AUDIO, NULL, NULL,
                           &cs->audio);
  if (ret < 0)
    {
      callscr_stop(cs);
      return ret;
    }

  cs->audio_open = true;
  ret = pnut_haptics_connect(ui->module.loop, CALLSCR_HAPTICS,
                             callscr_haptics_state, cs, &cs->haptics);
  if (ret < 0)
    {
      callscr_stop(cs);
      return ret;
    }

  cs->haptics_open = true;
  ret = pnut_telephony_call_subscribe(ui->module.loop, callscr_event, cs,
                                      &cs->reader);
  if (ret < 0)
    {
      callscr_stop(cs);
      return ret;
    }

  cs->reading = true;

  /* The call volume: read as Settings is reached, and as it changes; the
   * screen shows the default until then
   */

  cs->volume        = -1;
  cs->setting.owner = CALLSCR_VOL_OWNER;
  cs->setting.key   = CALLSCR_VOL_KEY;
  ret = setting_open(&cs->watch, ui->module.loop, &cs->setting, 1,
                     callscr_volume_changed, cs);
  if (ret < 0)
    {
      pnut_log(&ui->module, PNUT_LOG_WARNING, "No call volume: %d", ret);
    }
  else
    {
      cs->watch_open = true;
    }

  return OK;
}

void callscr_stop(FAR struct callscr_s *cs)
{
  FAR struct pnut_loop_s *loop = cs->ui->module.loop;

  if (cs->watch_open)
    {
      setting_close(&cs->watch);
      cs->watch_open = false;
    }

  if (cs->reading)
    {
      pnut_telephony_call_unsubscribe(&cs->reader);
      cs->reading = false;
    }

  if (cs->ringing)
    {
      callscr_ring_on(cs, false); /* Stopped, as the UI stops */
    }

  if (cs->haptics_open)
    {
      pnut_haptics_disconnect(&cs->haptics);
      cs->haptics_open = false;
    }

  if (cs->audio_open)
    {
      pnut_audio_disconnect(&cs->audio);
      cs->audio_open = false;
    }

  if (cs->contacts_open)
    {
      pnut_contacts_disconnect(&cs->contacts);
      cs->contacts_open = false;
    }

  if (cs->tel_open)
    {
      pnut_telephony_disconnect(&cs->tel);
      cs->tel_open = false;
    }

  if (cs->wait != NULL)
    {
      pnut_timer_cancel(loop, cs->wait);
      cs->wait = NULL;
    }

  if (cs->close != NULL)
    {
      pnut_timer_cancel(loop, cs->close);
      cs->close = NULL;
    }

  if (cs->reach != NULL)
    {
      pnut_timer_cancel(loop, cs->reach);
      cs->reach = NULL;
    }

  callscr_tick(cs, false);
  cs->tel_up      = false;
  cs->contacts_up = false;
  explicit_bzero(cs->tones, sizeof(cs->tones));
  explicit_bzero(cs->number, sizeof(cs->number));
  explicit_bzero(cs->name, sizeof(cs->name));
}

FAR const char *callscr_value(FAR struct screen_s *s, int tile)
{
  FAR struct callscr_scr_s *st = s->state;

  return lv_label_get_text(st->value[tile]);
}

bool callscr_tile_grey(FAR struct screen_s *s, int tile)
{
  FAR struct callscr_scr_s *st = s->state;

  return lv_obj_has_flag(st->tile[tile], CALLSCR_GREY);
}

bool callscr_keypad_grey(FAR struct screen_s *s)
{
  FAR struct callscr_scr_s *st = s->state;

  return lv_obj_has_flag(st->middle, CALLSCR_GREY);
}

void callscr_check(FAR struct callscr_s *cs)
{
  FAR struct ui_s *ui = cs->ui;
  FAR struct screen_s *s = callscr_screen(ui);
  int state = cs->call.state;
  bool ended = state == PNUT_TELEPHONY_CALL_STATE_ENDED;

  /* No call, one that ended before this screen saw it under way, one
   * missed or declined, one whose Call ended was closed: no screen
   */

  if (cs->call.id == 0 || cs->call.id != cs->live ||
      cs->call.id == cs->over || (!ended && !callscr_live(state)) ||
      (ended && (cs->call.reason == PNUT_TELEPHONY_CALL_REASON_MISSED ||
                 cs->call.reason == PNUT_TELEPHONY_CALL_REASON_DECLINED)))
    {
      callscr_close(cs, s);
      return;
    }

  /* Call ended, the first time: new again (no key in its first 500 ms on
   * the glass), closing after CALLSCR_ENDED_MS
   */

  if (ended && cs->ended != cs->call.id)
    {
      cs->ended = cs->call.id;
      if (cs->close != NULL)
        {
          pnut_timer_cancel(ui->module.loop, cs->close);
        }

      if (pnut_timer_start(ui->module.loop, CALLSCR_ENDED_MS, 0,
                           callscr_closed, cs, &cs->close) < 0)
        {
          cs->close = NULL;       /* Until a key closes it */
        }

      if (s != NULL)
        {
          ui_arm(s);
        }
    }

  if (s == NULL)
    {
      if (ui->depth == 0 || (cs->waiting && !ended))
        {
          return;                 /* Once Home is there; the name came */
        }

      display_switch(&ui->display);
      if (ui_push(ui, &g_scr_call, NULL) < 0)
        {
          pnut_log(&ui->module, PNUT_LOG_ERROR, "No call screen");
        }

      ui_place(ui);
      return;
    }

  callscr_draw(cs, s);
  ui_place(ui);
}
