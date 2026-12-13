/****************************************************************************
 * pnut-os/src/ui/callscr.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A call (RFC 0030; RFC 0037, layer 5; the design note's 8.2 and the
 * boards T15, PH17, PH18 and PH6): Telephony's call topic read, the call
 * under way shown full screen over every other screen, the alarm's
 * ringing screen too, until it ends.  Ringing here, Enter (or the middle
 * softkey) answers and Q (or the right softkey) declines; in a call Q (or
 * the right softkey) ends it.  The screen keeps one layout and is changed
 * in place as the call moves on (Calling, Ringing, In a call), never built
 * again.  The other end's number is CallInfo's, asked at each new call and
 * again once the topic says Telephony has it; its name is Contacts' Match
 * on that number; the first draw of a call waits up to 0.3 s for the
 * name.  An answer that comes for another call, or after the call ended,
 * changes nothing.  Numbers and names are never logged above debug
 * (RFC 0026).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <inttypes.h>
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

/* Contacts' service, in the data program: the name of a number */

#define CALLSCR_CONTACTS  "contacts"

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

/****************************************************************************
 * Private Types
 ****************************************************************************/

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
  FAR lv_obj_t *keys;
  FAR lv_obj_t *middle;           /* The middle softkey's box */
  FAR lv_obj_t *middle_label;
  FAR lv_obj_t *right_label;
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

/* Whether the owner's own hand pressed the key that acts: an answer, a
 * tone, Mute or Hold flipped.  Every key is, for now; Decline and End
 * never ask.
 */

static bool callscr_by_hand(FAR struct callscr_s *cs)
{
  return true;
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

static time_t callscr_answered_at(FAR struct callscr_s *cs)
{
  return status_now(&cs->ui->status) -
         (time_t)((callscr_so_far(cs) + 500) / 1000);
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
  FAR struct callscr_s *cs = arg;

  cs->minute = NULL;
  callscr_check(cs);
}

static void callscr_tick(FAR struct callscr_s *cs, bool on)
{
  FAR struct pnut_loop_s *loop = cs->ui->module.loop;
  uint32_t due;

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
  if (pnut_timer_start(loop, due, 0, callscr_ticked, cs, &cs->minute) < 0)
    {
      cs->minute = NULL;          /* The minutes stay as they are */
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

  /* The softkeys: the left one blank (V10); Answer and Decline ringing
   * here, End in a call
   */

  if (incoming)
    {
      block_set_text(st->middle_label, UI_T_ANSWER);
      lv_obj_remove_flag(st->middle, LV_OBJ_FLAG_HIDDEN);
      block_set_text(st->right_label, UI_T_DECLINE);
    }
  else
    {
      lv_obj_add_flag(st->middle, LV_OBJ_FLAG_HIDDEN);
      block_set_text(st->right_label, UI_T_END);
    }
}

/* Telephony's answers: a failure logged (the topic says what became of
 * the call)
 */

static void callscr_done(FAR struct callscr_s *cs, int status,
                         FAR const pnut_error_t *err, FAR const char *what)
{
  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&cs->ui->module, PNUT_LOG_WARNING, "Call %" PRIu32
               ": %s refused: %d (%" PRIu32 ")", cs->call.id, what, status,
               err != NULL ? err->code : 0);
    }
}

static void callscr_answered(FAR struct pnut_telephony_client_s *client,
                             int status,
                             FAR const pnut_telephony_reply_t *out,
                             FAR const pnut_error_t *err, FAR void *arg)
{
  callscr_done(arg, status, err, "Answer");
}

static void callscr_hung_up(FAR struct pnut_telephony_client_s *client,
                            int status,
                            FAR const pnut_telephony_reply_t *out,
                            FAR const pnut_error_t *err, FAR void *arg)
{
  callscr_done(arg, status, err, "HangUp");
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
                              callscr_answered, cs);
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
                               callscr_hung_up, cs);
  if (ret < 0)
    {
      pnut_log(&cs->ui->module, PNUT_LOG_WARNING,
               "Call %" PRIu32 ": cannot hang up: %d", cs->call.id, ret);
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
  if (strcmp(cs->matched, cs->number) != 0)
    {
      cs->match_owed = true;      /* Another number since */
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
      pnut_log(&cs->ui->module, PNUT_LOG_WARNING, "Call %" PRIu32
               ": no name: %d", cs->call.id, status);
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
  ret = pnut_contacts_match(&cs->contacts, &in, CALLSCR_TIMEOUT_MS,
                            callscr_matched, cs);
  if (ret < 0)
    {
      pnut_log(&cs->ui->module, PNUT_LOG_WARNING, "Call %" PRIu32
               ": cannot ask for the name: %d", cs->call.id, ret);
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
      return;
    }

  cs->asking = true;
}

/* Telephony or Contacts reached (again): what was owed asked; lost, what
 * was out is gone with it
 */

static void callscr_tel_state(FAR struct pnut_telephony_client_s *client,
                              bool connected, FAR void *arg)
{
  FAR struct callscr_s *cs = arg;

  cs->tel_up = connected;
  if (!connected)
    {
      cs->ask_owed = cs->ask_owed || cs->asking;
      cs->asking   = false;
      return;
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
  if (!connected)
    {
      cs->match_owed = cs->match_owed || cs->matching;
      cs->matching   = false;
      return;
    }

  if (cs->match_owed)
    {
      callscr_match(cs);
    }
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
  bool known = msg->id == cs->call.id && cs->call.number_known;
  int ret;

  pnut_log(&cs->ui->module, PNUT_LOG_DEBUG, "Call %" PRIu32 ": %d, %d",
           msg->id, (int)msg->state, (int)msg->reason);
  cs->call = *msg;
  if (msg->id != 0 && msg->id != cs->live && callscr_live(msg->state))
    {
      cs->live = msg->id;
      explicit_bzero(cs->number, sizeof(cs->number));
      explicit_bzero(cs->name, sizeof(cs->name));
      cs->matched[0] = '\0';
      if (cs->wait != NULL)
        {
          pnut_timer_cancel(cs->ui->module.loop, cs->wait);
          cs->wait = NULL;
        }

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

  callscr_settle(cs);
  callscr_check(cs);
}

/* Take the screen off, if it is up */

static void callscr_close(FAR struct callscr_s *cs, FAR struct screen_s *s)
{
  FAR struct ui_s *ui = cs->ui;

  callscr_tick(cs, false);
  if (s != NULL)
    {
      display_switch(&ui->display);
      ui_remove(ui, s);
      ui_place(ui);
    }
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

  /* The softkeys, their labels changed in place: the middle one boxed */

  st->keys = block_softkeys(s->root, "", UI_T_ANSWER, UI_T_DECLINE);
  cell = block_softkey(st->keys, 1);
  st->middle       = lv_obj_get_child(cell, 0);
  st->middle_label = lv_obj_get_child(st->middle, 0);
  st->right_label  = lv_obj_get_child(block_softkey(st->keys, 2), 0);

  callscr_draw(cs, s);
}

/* Ringing here: Enter, the middle softkey (or either held) answers, Q and
 * the right softkey decline.  In a call Q and the right softkey end it.
 * Every other key does nothing (Home, the centre's keys too).
 */

static bool callscr_key(FAR struct screen_s *s, uint8_t action, uint32_t ch)
{
  FAR struct callscr_s *cs = &s->ui->calls;
  int state = cs->call.state;

  if (!callscr_live(state))
    {
      return true;
    }

  switch (action)
    {
      case UI_ACT_ENTER:
      case UI_ACT_OPEN:
      case UI_ACT_SOFT_MIDDLE:
      case UI_ACT_HOLD:
        if (state == PNUT_TELEPHONY_CALL_STATE_INCOMING &&
            action != UI_ACT_OPEN)
          {
            callscr_answer(cs);
          }

        break;

      case UI_ACT_BACK:
      case UI_ACT_SOFT_RIGHT:
        callscr_hang_up(cs);
        break;

      default:
        break;
    }

  return true;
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
  NULL,
  NULL,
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
  ret = pnut_telephony_call_subscribe(ui->module.loop, callscr_event, cs,
                                      &cs->reader);
  if (ret < 0)
    {
      callscr_stop(cs);
      return ret;
    }

  cs->reading = true;
  return OK;
}

void callscr_stop(FAR struct callscr_s *cs)
{
  FAR struct pnut_loop_s *loop = cs->ui->module.loop;

  if (cs->reading)
    {
      pnut_telephony_call_unsubscribe(&cs->reader);
      cs->reading = false;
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

  callscr_tick(cs, false);
  cs->tel_up      = false;
  cs->contacts_up = false;
  explicit_bzero(cs->number, sizeof(cs->number));
  explicit_bzero(cs->name, sizeof(cs->name));
}

void callscr_check(FAR struct callscr_s *cs)
{
  FAR struct ui_s *ui = cs->ui;
  FAR struct screen_s *s = callscr_screen(ui);

  /* No call, one that ended before this screen saw it under way, or one
   * that ended: no screen
   */

  if (cs->call.id == 0 || cs->call.id != cs->live ||
      !callscr_live(cs->call.state))
    {
      callscr_close(cs, s);
      return;
    }

  if (s == NULL)
    {
      if (ui->depth == 0 || cs->waiting)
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
