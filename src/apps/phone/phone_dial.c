/****************************************************************************
 * pnut-os/src/apps/phone/phone_dial.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Phone's Dial (P4; the canvas's PH1): a Readout whose line the owner
 * types a number in, letter keys typing their digits, drawn in threes.
 * Under it the Call row, then the contacts whose numbers hold what is
 * typed (Contacts' MatchPart), asked as the line is echoed.  Enter calls
 * the row focused: the Call row the number as submitted, never an older
 * echo; a contact's row the number it showed.  The Call row says why no
 * call can be made now (Telephony's topic: no SIM, SIM locked, no
 * network, airplane mode, the phone off), and Enter then does nothing; a
 * code ending in # waits for USSD.
 *
 * An emergency number (112, 911) is asked for whatever the state:
 * Telephony decides.  With the modem on it makes no SIM, network or
 * airplane check and leaves the call to the modem; with the modem off (no
 * SIM turns it off, as do its setting and its failures) it places none,
 * so 112 cannot reach anyone without a SIM yet.  One key must not reach
 * it (choice 2B, phone.md): on a row that would call one, the Readout
 * asks for Enter held and its hint says so; Enter tapped there calls no
 * one (the line then marked, if no echo had told it), Enter (or the
 * middle softkey's key, F2) held 0.5 s calls it at once; the other rows
 * call as ever.  From a row of Recent or a contact, with no line to
 * hold, it is asked first, a Confirm (phoneapp_call()).  Its Call row
 * says the state it may fail in (Phone-Spec, emergency 07), or, with the
 * modem off, that it can't call.  Called, while another call is under
 * way (Telephony's IN_CALL), that call is hung up, its end (ENDED on the
 * call topic) waited for, 10 s at most, and the number dialled again,
 * once.  A call Telephony does not place is never only logged: Dial comes
 * up with the number in the line, its Call row saying "Couldn't call" and
 * why.  Numbers are never logged (RFC 0026).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>

#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/msg.h>
#include <pnut/timer.h>

#include "phoneapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define PHONEAPP_TIMEOUT  5000

/* What the line takes from the letter keys' printed symbols */

#define DIAL_ACCEPT       "0123456789*#+"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A number as Dial's Call row shows it: digits alone in threes from the
 * start, as the line draws them (PH1's "601 234 5"); else as typed
 */

static void dial_grouped(FAR const char *typed, FAR char *out, size_t size)
{
  size_t len = strlen(typed);
  size_t o = 0;
  size_t i;

  for (i = 0; i < len; i++)
    {
      if (typed[i] < '0' || typed[i] > '9')
        {
          strlcpy(out, typed, size);
          return;
        }
    }

  for (i = 0; i < len && o + 2 < size; i++)
    {
      if (i > 0 && i % 3 == 0)
        {
          out[o++] = ' ';
        }

      out[o++] = typed[i];
    }

  out[o] = '\0';
}

/* Whether what is typed is a code (USSD, the network's services): one
 * ending in #, which comes later
 */

static bool dial_code(FAR const char *dialable)
{
  size_t len = strlen(dialable);

  return len > 0 && dialable[len - 1] == '#';
}

static void dial_row(FAR pnut_ui_row_t *row, uint32_t id,
                     FAR const char *title, FAR const char *detail)
{
  memset(row, 0, sizeof(*row));
  row->id = id;
  phoneapp_cut(title, row->title, sizeof(row->title));
  phoneapp_cut(detail, row->detail, sizeof(row->detail));
}

/* The contacts that match: up to three, as MatchPart gave them */

static void dial_matched(FAR struct pnut_contacts_client_s *client,
                         int status, FAR const pnut_contacts_page_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct phoneapp_s *d = arg;
  FAR struct phoneapp_row_s *m;
  int i;

  d->match_out = false;
  if (d->screen != PHONEAPP_DIAL)
    {
      return;
    }

  /* The line moved meanwhile: asked again, for what it holds now */

  if (strcmp(d->matching, d->dial) != 0)
    {
      phoneapp_dial_match(d);
      return;
    }

  d->nmatches = 0;
  if (status == PNUT_STATUS_OK && out != NULL)
    {
      for (i = 0; i < out->rows_count &&
                  d->nmatches < PHONEAPP_DIAL_ROWS - 1; i++)
        {
          if (out->rows[i].number[0] == '\0' ||
              out->rows[i].id == UINT32_MAX)
            {
              continue;           /* Nothing to call, or no row id */
            }

          m = &d->matches[d->nmatches++];
          m->id = out->rows[i].id;
          m->favourite = out->rows[i].favourite;
          strlcpy(m->name, out->rows[i].name, sizeof(m->name));
          strlcpy(m->number, out->rows[i].number, sizeof(m->number));
        }
    }
  else
    {
      phoneapp_log(d, PNUT_LOG_WARNING, "match", status);
    }

  phoneapp_dial_refresh(d);
}

static void dial_emergency_over(FAR struct phoneapp_s *d)
{
  if (d->emergency_timer != NULL)
    {
      pnut_timer_cancel(d->module.loop, d->emergency_timer);
      d->emergency_timer = NULL;
    }

  d->emergency = PHONEAPP_EMERGENCY_NONE;
  explicit_bzero(d->emergency_number, sizeof(d->emergency_number));
}

/* The emergency number's call not placed: Dial with the number in the
 * line, its Call row saying why, on top, or once on top again (Shown);
 * Edit with changes is not left (Dial says it once opened)
 */

static void dial_refused(FAR struct phoneapp_s *d, uint8_t why)
{
  if (strcmp(d->dial, d->emergency_number) != 0)
    {
      strlcpy(d->dial, d->emergency_number, sizeof(d->dial));
      d->nmatches = 0;            /* Another line's */
    }

  d->refused = why;
  dial_emergency_over(d);
  pnut_log(&d->module, PNUT_LOG_WARNING, "emergency call not placed: %u",
           (unsigned)why);
  if (d->leaving ||
      (d->screen == PHONEAPP_EDIT && phoneapp_edit_changed(d)))
    {
      return;
    }

  d->view   = PHONEAPP_VIEW_DIAL;
  d->asking = 0;                  /* A sheet goes with the screen */
  if (d->hidden)
    {
      d->screen = PHONEAPP_DIAL;
      phoneapp_place(d);
      return;
    }

  phoneapp_go(d, PHONEAPP_DIAL);
}

/* The emergency number dialled, or dialled again; a try's Call row no
 * longer says the last was not placed
 */

static void dial_emergency(FAR struct phoneapp_s *d)
{
  d->emergency = d->emergency == PHONEAPP_EMERGENCY_HANGING_UP ?
                 PHONEAPP_EMERGENCY_AGAIN : PHONEAPP_EMERGENCY_DIALING;
  d->dialing = false;
  phoneapp_dial(d, d->emergency_number);
  if (!d->dialing)
    {
      dial_refused(d, PHONEAPP_REFUSED_OTHER);    /* Not asked */
      return;
    }

  if (d->refused != PHONEAPP_REFUSED_NONE)
    {
      d->refused = PHONEAPP_REFUSED_NONE;
      phoneapp_dial_refresh(d);
    }
}

/* The call under way's end not told in time: the emergency number
 * dialled anyway, the last time (Telephony refuses it if the call is
 * still there)
 */

static void dial_hang_up_late(FAR struct pnut_loop_s *loop,
                              FAR struct pnut_timer_s *timer,
                              FAR void *arg)
{
  FAR struct phoneapp_s *d = arg;

  d->emergency_timer = NULL;
  pnut_log(&d->module, PNUT_LOG_WARNING,
           "emergency call: no end told for the call under way");
  dial_emergency(d);
}

static void dial_hung_up(FAR struct pnut_telephony_client_s *client,
                         int status, FAR const pnut_telephony_reply_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct phoneapp_s *d = arg;

  if (d->emergency != PHONEAPP_EMERGENCY_HANGING_UP)
    {
      return;
    }

  /* No call any more (it ended meanwhile): dialled at once */

  if (status != PNUT_STATUS_OK && err != NULL &&
      err->code == PNUT_TELEPHONY_ERROR_CODE_NO_CALL)
    {
      if (d->emergency_timer != NULL)
        {
          pnut_timer_cancel(d->module.loop, d->emergency_timer);
          d->emergency_timer = NULL;
        }

      dial_emergency(d);
      return;
    }

  /* Refused (Telephony busy) or not answered: the wait goes on, and its
   * end, or the call's, dials the number the last time
   */

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING,
               "emergency call: hang-up refused: %d", status);
    }
}

/* Telephony answered IN_CALL to an emergency number: the call under way
 * hung up, its end waited for
 */

static void dial_hang_up(FAR struct phoneapp_s *d)
{
  pnut_telephony_call_request_t in;

  d->emergency = PHONEAPP_EMERGENCY_HANGING_UP;
  d->emergency_call = d->call_state != PNUT_TELEPHONY_CALL_STATE_ENDED &&
                      d->call_state != PNUT_TELEPHONY_CALL_STATE_IDLE ?
                      d->call_id : 0;
  memset(&in, 0, sizeof(in));             /* The call under way */
  if (pnut_telephony_hang_up(&d->tel, &in, PHONEAPP_TIMEOUT, dial_hung_up,
                             d) < 0 ||
      pnut_timer_start(d->module.loop, d->hang_up_ms, 0,
                       dial_hang_up_late, d, &d->emergency_timer) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING,
               "emergency call: no hang-up");
      dial_refused(d, PHONEAPP_REFUSED_IN_CALL);
      return;
    }

  pnut_log(&d->module, PNUT_LOG_INFO,
           "emergency call: the call under way hung up first");
}

/* The line submitted with the row focused: what that row calls; an
 * emergency number only with Enter held.  Whether it was refused for want
 * of the hold.
 */

static bool dial_submit(FAR struct phoneapp_s *d, uint32_t row,
                        FAR const char *text, bool held)
{
  char number[sizeof(d->dial_rows[0].number)];
  FAR const char *called = NULL;
  int i;

  if (row == PHONEAPP_ROW_CALL || row == 0)
    {
      called = text;              /* As the owner saw it, not an echo */
    }
  else
    {
      for (i = 0; i < d->ndial_rows; i++)
        {
          if (d->dial_rows[i].id == row)
            {
              called = d->dial_rows[i].number;
            }
        }
    }

  if (called == NULL ||
      phoneapp_dialable(called, number, sizeof(number)) == 0)
    {
      return false;               /* A row it never sent, or no digit */
    }

  /* An emergency number whatever the state, but only held (the system
   * UI's mark may not have come yet, or an edit took it off)
   */

  if (phoneapp_emergency_number(number))
    {
      if (!held)
        {
          return true;
        }

      phoneapp_emergency_call(d, number);
      return false;
    }

  /* Any other only when a call can be made, and no code yet: the Call
   * row says why
   */

  if (phoneapp_cant_call(d) == NULL && !dial_code(number))
    {
      phoneapp_call(d, number);
    }

  return false;
}

/* What the Call row says of an emergency number: its last call not
 * placed and why; with the modem off, that Telephony places no call
 * (NO_MODEM); the state it may fail in; else that it is one
 */

static FAR const char *dial_emergency_why(FAR struct phoneapp_s *d,
                                          FAR char *buf, size_t size)
{
  FAR const char *state = phoneapp_cant_call(d);

  if (d->refused != PHONEAPP_REFUSED_NONE)
    {
      snprintf(buf, size, _("Couldn\xe2\x80\x99t call \xc2\xb7 %s"),
               state != NULL ? state :
               d->refused == PHONEAPP_REFUSED_IN_CALL ?
               _("In a call") : _("Try again"));
      return buf;
    }

  if (phoneapp_modem_off(d))
    {
      snprintf(buf, size, _("%s \xc2\xb7 can\xe2\x80\x99t call"), state);
      return buf;
    }

  if (state != NULL)
    {
      snprintf(buf, size, _("%s, the call may fail"), state);
      return buf;
    }

  return _("Emergency number");
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

bool phoneapp_modem_off(FAR struct phoneapp_s *d)
{
  return d->info_known &&
         d->tel_info.modem != PNUT_TELEPHONY_INFO_MODEM_ON;
}

bool phoneapp_emergency_number(FAR const char *dialable)
{
  return strcmp(dialable, "112") == 0 || strcmp(dialable, "911") == 0;
}

FAR const char *phoneapp_cant_call(FAR struct phoneapp_s *d)
{
  FAR const pnut_telephony_info_t *t = &d->tel_info;

  if (!d->info_known)
    {
      return NULL;                /* Telephony decides */
    }

  /* Airplane mode: the modem on, off the air (AT+CFUN=4), its SIM still
   * read; Telephony tells it with the modem on, never off
   */

  if (t->reason == PNUT_TELEPHONY_INFO_REASON_AIRPLANE)
    {
      return _("Airplane mode");
    }

  if (t->modem != PNUT_TELEPHONY_INFO_MODEM_ON)
    {
      return t->reason == PNUT_TELEPHONY_INFO_REASON_NO_SIM ?
             _("No SIM") : _("Phone off");
    }

  switch (t->sim)
    {
      case PNUT_TELEPHONY_INFO_SIM_ABSENT:
      case PNUT_TELEPHONY_INFO_SIM_SIM_FAILED:
        return _("No SIM");

      case PNUT_TELEPHONY_INFO_SIM_NEEDS_PIN:
      case PNUT_TELEPHONY_INFO_SIM_NEEDS_PUK:
      case PNUT_TELEPHONY_INFO_SIM_BLOCKED:
        return _("SIM locked");

      default:
        break;
    }

  if (t->registration != PNUT_TELEPHONY_INFO_REGISTRATION_HOME &&
      t->registration != PNUT_TELEPHONY_INFO_REGISTRATION_ROAMING)
    {
      return _("No network");
    }

  return NULL;
}

void phoneapp_dial_readout(FAR struct phoneapp_s *d,
                           FAR pnut_ui_readout_t *r)
{
  char text[sizeof(r->rows[0].title)];
  char detail[sizeof(r->rows[0].detail)];
  char number[PHONEAPP_DIAL_MAX + PHONEAPP_DIAL_MAX / 3 + 1];
  FAR struct phoneapp_dial_row_s *kept;
  FAR const struct phoneapp_row_s *m;
  FAR pnut_ui_row_t *row;
  FAR const char *why;
  int i;

  memset(r, 0, sizeof(*r));
  strlcpy(r->accept, DIAL_ACCEPT, sizeof(r->accept));
  r->max   = PHONEAPP_DIAL_MAX;
  r->live  = true;
  r->group = true;
  strlcpy(r->hint, _("Letter keys type their digit."), sizeof(r->hint));
  d->ndial_rows = 0;
  if (d->dial[0] == '\0')
    {
      return;                     /* Nothing typed: no rows */
    }

  /* The Call row: the number as typed, or why it cannot be called */

  kept = &d->dial_rows[d->ndial_rows++];
  kept->id = PHONEAPP_ROW_CALL;
  phoneapp_dialable(d->dial, kept->number, sizeof(kept->number));
  dial_grouped(d->dial, number, sizeof(number));
  snprintf(text, sizeof(text), _("Call %s"), number);
  why = phoneapp_emergency_number(kept->number) ?
        dial_emergency_why(d, detail, sizeof(detail)) :
        dial_code(kept->number) ? _("Codes come later") :
        phoneapp_cant_call(d);
  row = &r->rows[r->rows_count++];
  dial_row(row, PHONEAPP_ROW_CALL, text,
           why != NULL ? why : _("Number as typed"));
  strlcpy(row->lead, "phone", sizeof(row->lead));

  /* The contacts that hold it, by name, their number grouped */

  for (i = 0; i < d->nmatches && r->rows_count < PHONEAPP_DIAL_ROWS; i++)
    {
      m = &d->matches[i];
      kept = &d->dial_rows[d->ndial_rows++];
      kept->id = m->id + PHONEAPP_ROW_CONTACT;
      strlcpy(kept->number, m->number, sizeof(kept->number));
      phoneapp_group(m->number, number, sizeof(number));
      row = &r->rows[r->rows_count++];
      dial_row(row, kept->id, m->name, number);
      if (phoneapp_initials(m->name, row->lead, sizeof(row->lead)) > 0)
        {
          row->initials = true;
        }
      else
        {
          strlcpy(row->lead, "phone", sizeof(row->lead));
        }
    }

  /* A row that would call an emergency number: Enter held for that row
   * alone, and the hint says so (choice 2B); the others call as ever
   */

  for (i = 0; i < d->ndial_rows; i++)
    {
      if (phoneapp_emergency_number(d->dial_rows[i].number))
        {
          r->hold[r->hold_count++] = d->dial_rows[i].id;
          strlcpy(r->hint, _("Hold Enter to call."), sizeof(r->hint));
        }
    }
}

void phoneapp_build_dial(FAR struct phoneapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = PHONEAPP_DIAL;
  strlcpy(in->title, _("Dial"), sizeof(in->title));
  strlcpy(in->middle_icon, "phone", sizeof(in->middle_icon));
  in->which_content = PNUT_UI_SHOW_REQUEST_READOUT_TAG;
  phoneapp_dial_readout(d, &in->content.readout);
  strlcpy(in->content.readout.typed, d->dial,
          sizeof(in->content.readout.typed));
  phoneapp_views(d, in);
}

/* Dial shown, as the owner left it; its contacts asked again */

void phoneapp_dial_go(FAR struct phoneapp_s *d)
{
  d->screen = PHONEAPP_DIAL;
  phoneapp_build_dial(d);
  phoneapp_show(d);
  phoneapp_place(d);
  phoneapp_dial_match(d);
}

/* The contacts that match the line asked, one ask at a time; nothing
 * typed, or Contacts not there: none
 */

void phoneapp_dial_match(FAR struct phoneapp_s *d)
{
  pnut_contacts_match_part_request_t in;

  if (d->screen != PHONEAPP_DIAL || d->match_out)
    {
      return;                     /* Asked again once answered */
    }

  if (d->dial[0] == '\0' || !d->contacts_open)
    {
      if (d->nmatches > 0)
        {
          d->nmatches = 0;
          phoneapp_dial_refresh(d);
        }

      return;
    }

  memset(&in, 0, sizeof(in));
  strlcpy(in.digits, d->dial, sizeof(in.digits));
  strlcpy(d->matching, d->dial, sizeof(d->matching));
  if (pnut_contacts_match_part(&d->contacts, &in, PHONEAPP_TIMEOUT,
                               dial_matched, d) < 0)
    {
      d->nmatches = 0;
      phoneapp_dial_refresh(d);
      return;
    }

  d->match_out = true;
}

/* Dial's rows replaced, the line as the owner typed it */

void phoneapp_dial_refresh(FAR struct phoneapp_s *d)
{
  if (d->screen != PHONEAPP_DIAL || d->hidden || d->asking != 0)
    {
      return;
    }

  memset(&d->update, 0, sizeof(d->update));
  d->update.screen = PHONEAPP_DIAL;
  d->update.which_change = PNUT_UI_UPDATE_REQUEST_READOUT_TAG;
  phoneapp_dial_readout(d, &d->update.change.readout);
  phoneapp_change(d);
}

/* The line: echoed as typed, its contacts asked; submitted, the row
 * focused called.  An emergency number submitted with Enter tapped: the
 * line marked again at once (no echo may have told it, or an edit took
 * the mark off), then its contacts asked for the line as submitted.
 */

void phoneapp_dial_text(FAR struct phoneapp_s *d,
                        FAR const pnut_ui_text_t *t)
{
  bool changed = strcmp(d->dial, t->text) != 0;

  strlcpy(d->dial, t->text, sizeof(d->dial));
  if (changed)
    {
      d->refused = PHONEAPP_REFUSED_NONE;     /* Another number's line */
    }

  if (!t->live)
    {
      if (!dial_submit(d, t->row, t->text, t->held))
        {
          return;                 /* Called, or nothing to call */
        }

      phoneapp_dial_refresh(d);   /* Not waiting on Contacts */
      if (!changed)
        {
          return;
        }
    }

  if (changed)
    {
      if (d->dial[0] == '\0' || !d->contacts_open)
        {
          d->nmatches = 0;
          phoneapp_dial_refresh(d);
          return;
        }

      phoneapp_dial_match(d);
    }
}

/* An emergency number confirmed (a row's Confirm): dialled whatever the
 * state, Telephony deciding (it places none with the modem off)
 */

void phoneapp_emergency_confirmed(FAR struct phoneapp_s *d)
{
  if (d->emergency != PHONEAPP_EMERGENCY_ASKED)
    {
      return;
    }

  /* Confirmed by the developer shell's keys: not called, and no longer
   * asked (its sheet is gone), as if cancelled
   */

  if (!d->by_hand)
    {
      pnut_log(&d->module, PNUT_LOG_INFO, "call refused: not by hand");
      d->emergency = PHONEAPP_EMERGENCY_NONE;
      return;
    }

  pnut_log(&d->module, PNUT_LOG_INFO, "emergency call asked");
  dial_emergency(d);
}

/* An emergency number called at once (Dial's Enter held), whatever the
 * state; not while one is already on its way
 */

void phoneapp_emergency_call(FAR struct phoneapp_s *d,
                             FAR const char *dialable)
{
  /* Enter held from the developer's shell: nothing latched, so nothing
   * hung up or dialled later either
   */

  if (!d->by_hand)
    {
      pnut_log(&d->module, PNUT_LOG_INFO, "call refused: not by hand");
      return;
    }

  if (d->emergency > PHONEAPP_EMERGENCY_ASKED)
    {
      return;
    }

  strlcpy(d->emergency_number, dialable, sizeof(d->emergency_number));
  d->emergency = PHONEAPP_EMERGENCY_NONE;
  pnut_log(&d->module, PNUT_LOG_INFO, "emergency call held");
  dial_emergency(d);
}

/* Dial answered for an emergency number: refused while another call is
 * under way, that call hung up first; refused otherwise, or the last
 * time, the owner told; placed, its call is the system UI's
 */

void phoneapp_dial_done(FAR struct phoneapp_s *d, int status,
                        FAR const pnut_error_t *err)
{
  bool in_call = status != PNUT_STATUS_OK && err != NULL &&
                 err->code == PNUT_TELEPHONY_ERROR_CODE_IN_CALL;

  if (d->emergency != PHONEAPP_EMERGENCY_DIALING &&
      d->emergency != PHONEAPP_EMERGENCY_AGAIN)
    {
      return;
    }

  if (d->emergency == PHONEAPP_EMERGENCY_DIALING && in_call)
    {
      dial_hang_up(d);
      return;
    }

  if (status != PNUT_STATUS_OK)
    {
      dial_refused(d, in_call ? PHONEAPP_REFUSED_IN_CALL :
                                PHONEAPP_REFUSED_OTHER);
      return;
    }

  dial_emergency_over(d);
}

/* The call topic: the call under way, or the last; the one hung up for
 * an emergency number ended: that number dialled again.  The topic keeps
 * its last call: an end it told before the hang-up is not this one.
 */

void phoneapp_call_changed(FAR struct phoneapp_s *d,
                           FAR const pnut_telephony_call_t *msg)
{
  d->call_id    = msg->id;
  d->call_state = msg->state;
  if (d->emergency != PHONEAPP_EMERGENCY_HANGING_UP ||
      msg->state != PNUT_TELEPHONY_CALL_STATE_ENDED ||
      (d->emergency_call != 0 && msg->id != d->emergency_call))
    {
      return;
    }

  if (d->emergency_timer != NULL)
    {
      pnut_timer_cancel(d->module.loop, d->emergency_timer);
      d->emergency_timer = NULL;
    }

  dial_emergency(d);
}

void phoneapp_dial_stop(FAR struct phoneapp_s *d)
{
  dial_emergency_over(d);
}
