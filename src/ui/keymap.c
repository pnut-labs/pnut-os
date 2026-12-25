/****************************************************************************
 * pnut-os/src/ui/keymap.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* What keys mean in the system UI: RFC 0019's suggested map.
 *
 *   W S A D      up, down, left, right; repeat when held
 *   Q, E         back, the primary action
 *   Backspace    back; while typing, deletes (never back)
 *   Alt Bksp     held, Home (RFC 0037); let go sooner, back; while
 *                typing, deletes as Backspace alone does; in a Readout's
 *                line and in a Board's, tapped clears it, held goes Home
 *   Enter        the primary action; while typing, confirms the field;
 *                apart from E on a List's row of its own action; in a
 *                Readout's line, held submits it held, let go sooner as
 *                ever (choice 2B, phone.md: an emergency number)
 *   Alt Enter    the options, while typing too
 *   Space        the next page; with Shift, the previous one; on a Board,
 *                either shows its cursor or hides it, once however long it
 *                is held; in its line, a character that does the same
 *   Alt N        the notification centre, in a Board's line too; the
 *                driver, its Alt layer applied, gives what N has printed
 *   Find held    W S A D steer, Q back, E the primary action, while typing
 *                too (Q leaves the field, its text kept; W S A D move an
 *                Editor's cursor)
 *   F1 F2 F3     the function keys: options, primary action, back; in a
 *                Readout's line F2 held submits it held, as Enter
 *   Enter, F2    on a screen that takes holds (the ringing screen), held a
 *                second: its hold (Stop); let go sooner, as ever
 *   A letter     another, a command letter, lowercase (RFC 0037): the
 *                options open choose by it
 *
 * The driver gives characters as printed, its layers already applied, and
 * reports Shift and Alt while they are in effect (RFC 0024); the letters
 * that steer are never given to commands.  Repeat (RFC 0027): the steering
 * keys, Space and Backspace, after half a second, then 20 times a second;
 * a letter being typed does not repeat.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <string.h>

#include "keymap.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The keyboard whose letter keys carry digits (Board's layout name) */

#define KEYMAP_Q20  "blackberry-q20"

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The Q20's letter keys, a to z, and what each has printed on it: its Alt
 * layer, as the board's keyboard driver gives it with Alt
 */

static const char g_keymap_q20_printed[] = "*!9526/:-;'\".,+@#34(_?18)7";

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void keymap_set(FAR struct keymap_result_s *out, uint8_t action,
                       bool repeats)
{
  out->action  = action;
  out->repeats = repeats;
}

static void keymap_special(FAR struct keymap_state_s *s, uint32_t code,
                           bool press, FAR struct keymap_result_s *out)
{
  switch (code)
    {
      case KEYMAP_SHIFT:
        s->shift = press;
        return;

      case KEYMAP_ALT:
        s->alt = press;
        return;

      case KEYMAP_FIND:
        s->find = press;
        return;
    }

  if (!press)
    {
      return;
    }

  switch (code)
    {
      case KEYMAP_F1:
        keymap_set(out, UI_ACT_SOFT_LEFT, false);
        break;

      case KEYMAP_F2:
        keymap_set(out, UI_ACT_SOFT_MIDDLE, false);
        if (s->holding)
          {
            out->hold = UI_ACT_HOLD;
          }

        /* In a Readout's line, as Enter there (choice 2B: Enter or the
         * middle softkey held): held, submitted held; tapped, once let go
         */

        if (s->typing && s->line)
          {
            out->hold = UI_ACT_CONFIRM_HELD;
          }

        break;

      case KEYMAP_F3:
        keymap_set(out, UI_ACT_SOFT_RIGHT, false);
        break;

      case KEYMAP_ENTER:
        keymap_set(out, s->alt ? UI_ACT_OPTIONS :
                        s->typing ? UI_ACT_CONFIRM : UI_ACT_ENTER, false);

        /* On a screen that takes holds (the ringing screen), held: its
         * hold; let go sooner, the primary action
         */

        if (s->holding && !s->alt && !s->typing)
          {
            out->hold = UI_ACT_HOLD;
          }

        /* In a Readout's line: held, submitted held, whether the app asks
         * for it or has not yet said so; tapped, as ever, once let go
         */

        if (s->typing && s->line && !s->alt)
          {
            out->hold = UI_ACT_CONFIRM_HELD;
          }

        break;

      case KEYMAP_BACKSPACE:

        /* In a Readout's line or a Board's, with Alt: tapped, the line
         * cleared; held, Home, as outside a text field
         */

        if (s->typing && (s->line || s->board) && s->alt)
          {
            keymap_set(out, UI_ACT_CLEAR, false);
            out->hold = UI_ACT_HOME;
            break;
          }

        /* With Alt held, Home (always the system's) outside a text field;
         * in one, Delete as ever
         */

        keymap_set(out, s->typing ? UI_ACT_DELETE : UI_ACT_BACK,
                   s->typing || !s->alt);
        if (s->alt && !s->typing)
          {
            out->hold = UI_ACT_HOME;
          }

        break;
    }
}

/* Whether a character is the notification centre's chord, Alt and N: the
 * driver gives what N has printed on it, its Alt layer applied; the
 * developer's shell may give the letter
 */

static bool keymap_chord(FAR const struct keymap_state_s *s, uint32_t code)
{
  return s->alt && (code == 'n' || code == 'N' ||
                    (code != 0 && code == keymap_centre(s->layout)));
}

/* A steering letter, as a lowercase one, outside a text field or with Find
 * held: its action
 */

static void keymap_steer(FAR struct keymap_state_s *s, uint32_t lower,
                         FAR struct keymap_result_s *out)
{
  switch (lower)
    {
      case 'w':
        keymap_set(out, UI_ACT_UP, true);
        break;

      case 's':
        keymap_set(out, UI_ACT_DOWN, true);
        break;

      case 'a':
        keymap_set(out, UI_ACT_LEFT, true);
        break;

      case 'd':
        keymap_set(out, UI_ACT_RIGHT, true);
        break;

      case 'q':
        keymap_set(out, UI_ACT_BACK, false);
        break;

      case 'e':
        keymap_set(out, UI_ACT_OPEN, false);
        break;
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void keymap_key(FAR struct keymap_state_s *s, uint32_t code, bool special,
                bool press, FAR struct keymap_result_s *out)
{
  uint32_t lower;

  memset(out, 0, sizeof(*out));
  if (special)
    {
      keymap_special(s, code, press, out);
      return;
    }

  /* A code past Unicode is no character: typed, it would read as one of
   * the UI's actions (UI_KEY), which only the key map gives
   */

  if (!press || code >= UI_KEY(0))
    {
      return;
    }

  lower = code >= 'A' && code <= 'Z' ? code - 'A' + 'a' : code;
  if (s->typing && s->find)
    {
      /* Steering, left and right too (an Editor's cursor: Notes'
       * choice 2A, RFC 0019's Find held)
       */

      keymap_steer(s, lower, out);
      if (out->action == UI_ACT_BACK)
        {
          out->action = UI_ACT_LEAVE_FIELD;
        }
    }
  else if (s->typing && s->board && keymap_chord(s, code))
    {
      keymap_set(out, UI_ACT_NOTIFS, false);
    }
  else if (s->typing)
    {
      out->action  = UI_ACT_CHAR;
      out->ch      = code;
      out->repeats = code == ' ' && !s->board;
    }
  else if (code == ' ')
    {
      keymap_set(out, s->shift ? UI_ACT_PAGE_PREV : UI_ACT_PAGE_NEXT, true);
    }
  else if (keymap_chord(s, code))
    {
      keymap_set(out, UI_ACT_NOTIFS, false);  /* The centre (Cat-Notify) */
    }
  else if (code >= '0' && code <= '9')
    {
      /* A digit, for a picker's (Cat-Time, Cat-Date-Year) */

      out->action = UI_ACT_CHAR;
      out->ch     = code;
    }
  else if (s->alt && keymap_digit(s->layout, lower) != 0)
    {
      /* Alt and a letter key: the digit printed on it */

      out->action = UI_ACT_CHAR;
      out->ch     = keymap_digit(s->layout, lower);
    }
  else
    {
      keymap_steer(s, lower, out);

      /* Another letter: a command letter of the options open (RFC 0037) */

      if (out->action == UI_ACT_NONE && lower >= 'a' && lower <= 'z')
        {
          out->action = UI_ACT_CHAR;
          out->ch     = lower;
        }
    }
}

uint32_t keymap_digit(FAR const char *layout, uint32_t ch)
{
  ch = keymap_printed(layout, ch);
  return ch >= '0' && ch <= '9' ? ch : 0;
}

uint32_t keymap_printed(FAR const char *layout, uint32_t ch)
{
  if (ch >= 'A' && ch <= 'Z')
    {
      ch = ch - 'A' + 'a';
    }

  if (ch < 'a' || ch > 'z')
    {
      return ch;                  /* A digit, a symbol: itself */
    }

  if (layout == NULL || strcmp(layout, KEYMAP_Q20) != 0)
    {
      return 0;
    }

  return (uint8_t)g_keymap_q20_printed[ch - 'a'];
}

uint32_t keymap_centre(FAR const char *layout)
{
  return keymap_printed(layout, 'n');
}

void keyrepeat_press(FAR struct keyrepeat_s *k, uint64_t now,
                     FAR const struct keymap_result_s *r)
{
  k->held   = r->repeats || r->hold != UI_ACT_NONE;
  k->action = r->action;
  k->ch     = r->ch;
  k->hold   = r->hold;
  k->owed   = r->hold != UI_ACT_NONE ? r->action : UI_ACT_NONE;
  k->due    = now + (r->hold == UI_ACT_HOLD ? KEYMAP_HOLD_MS :
                                              KEYMAP_DELAY_MS);
}

uint8_t keyrepeat_release(FAR struct keyrepeat_s *k)
{
  uint8_t owed = k->held ? k->owed : UI_ACT_NONE;

  k->held = false;
  k->hold = UI_ACT_NONE;
  k->owed = UI_ACT_NONE;
  return owed;
}

bool keyrepeat_fire(FAR struct keyrepeat_s *k, uint64_t now)
{
  if (!k->held || now < k->due)
    {
      return false;
    }

  /* Held long enough: its hold action, once */

  if (k->hold != UI_ACT_NONE)
    {
      k->action = k->hold;
      k->ch     = 0;
      k->held   = false;
      k->hold   = UI_ACT_NONE;
      k->owed   = UI_ACT_NONE;
      return true;
    }

  /* Late (the loop was busy): no burst to catch up */

  k->due += KEYMAP_PERIOD_MS;
  if (k->due <= now)
    {
      k->due = now + KEYMAP_PERIOD_MS;
    }

  return true;
}
