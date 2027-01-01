/****************************************************************************
 * pnut-os/src/apps/phone/phoneapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Phone and Contacts app (RFC 0037, RFC 0038; the canvas's Phone-*
 * boards), org.pnut.phone: one app behind two tiles, each naming its view
 * in Welcome.  Dial: a Readout, the number typed and the contacts that
 * match it (phone_dial.c); Contacts: the list, a contact (Detail), Edit
 * and New (a Form), a LoRa node's key (an Editor); Recent: the calls
 * Contacts keeps, a number not in contacts (Detail).  The views switch by
 * the header's view menu (U-V, the title's ▾) on each view's first screen.
 * A call is asked of Telephony, and the system UI shows it (P3).  The app's
 * place is its resume token: the view, the screen, the contact or call.
 * Names, numbers, addresses and nodes' ids are never logged (RFC 0026).
 *
 * This file: the connections, the events, the views and the screens'
 * order; phone_contacts.c, phone_edit.c, phone_node.c and phone_recent.c
 * have each part's screens, phone_words.c and ../common/words.c the words.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/msg.h>

#include "phoneapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define PHONEAPP_CREDIT   8
#define PHONEAPP_TIMEOUT  5000
#define PHONEAPP_LEVEL    7       /* Readout and the Editor are catalogue
                                   * level 4; Edit's Form, which may have
                                   * more than 12 rows, 7 */

/* The resume token: its form's version, then the view, the screen, the
 * screen a contact goes back to, the contact's id and the call's (least
 * significant byte first), a number's screen's number, or Dial's as typed
 */

#define PHONEAPP_TOKEN    1
#define PHONEAPP_TOKEN_HEAD  12

/* A missed call's notification (src/data/contacts_notify.c): its action,
 * the call's id in 4 bytes, least significant first
 */

#define PHONEAPP_ACTION   "recent"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The system UI answered a request: a refusal is logged */

static void phoneapp_done(FAR struct pnut_ui_client_s *client, int status,
                          FAR const pnut_ui_reply_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct phoneapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "ui refused: %d, %u", status,
               err != NULL ? (unsigned)err->code : 0);
    }
}

/* Leave: the app is done; its loop stops once the system UI answers */

static void phoneapp_left(FAR struct pnut_ui_client_s *client, int status,
                          FAR const pnut_ui_reply_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct phoneapp_s *d = arg;

  pnut_loop_stop(d->module.loop, d->ret);
}

void phoneapp_leave(FAR struct phoneapp_s *d)
{
  pnut_ui_leave_request_t in;

  if (d->leaving)
    {
      return;
    }

  d->leaving = true;
  memset(&in, 0, sizeof(in));
  if (pnut_ui_leave(&d->ui, &in, PHONEAPP_TIMEOUT, phoneapp_left, d) < 0)
    {
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static void phoneapp_put32(FAR uint8_t *p, uint32_t v)
{
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16);
  p[3] = (uint8_t)(v >> 24);
}

static uint32_t phoneapp_get32(FAR const uint8_t *p)
{
  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
         (uint32_t)p[3] << 24;
}

/* A view's first screen */

static uint8_t phoneapp_root(FAR struct phoneapp_s *d)
{
  return d->view == PHONEAPP_VIEW_CONTACTS ? PHONEAPP_LIST :
         d->view == PHONEAPP_VIEW_DIAL ? PHONEAPP_DIAL : PHONEAPP_RECENT;
}

static bool phoneapp_view_valid(uint32_t view)
{
  return view == PHONEAPP_VIEW_RECENT || view == PHONEAPP_VIEW_CONTACTS ||
         view == PHONEAPP_VIEW_DIAL;
}

/* A view by its word in Welcome; 0 for none or one not known */

static uint8_t phoneapp_view_of(FAR const char *word)
{
  if (strcmp(word, "contacts") == 0)
    {
      return PHONEAPP_VIEW_CONTACTS;
    }

  if (strcmp(word, "dial") == 0)
    {
      return PHONEAPP_VIEW_DIAL;
    }

  if (strcmp(word, "recent") == 0)
    {
      return PHONEAPP_VIEW_RECENT;
    }

  return 0;
}

/* A place from the resume token: false for one that does not hold */

static bool phoneapp_unplace(FAR struct phoneapp_s *d)
{
  FAR const pnut_ui_welcome_token_t *t = &d->token;
  FAR const char *number = (FAR const char *)t->bytes + PHONEAPP_TOKEN_HEAD;
  size_t len;

  if (t->size <= PHONEAPP_TOKEN_HEAD || t->bytes[0] != PHONEAPP_TOKEN ||
      !phoneapp_view_valid(t->bytes[1]))
    {
      return false;
    }

  len = strnlen(number, t->size - PHONEAPP_TOKEN_HEAD);
  if (len == t->size - PHONEAPP_TOKEN_HEAD || len >= sizeof(d->number))
    {
      return false;
    }

  switch (t->bytes[2])
    {
      case PHONEAPP_LIST:
      case PHONEAPP_RECENT:
      case PHONEAPP_NUMBER:
        break;

      case PHONEAPP_DIAL:
        if (len >= sizeof(d->dial))
          {
            return false;
          }

        strlcpy(d->dial, number, sizeof(d->dial));
        break;

      case PHONEAPP_CONTACT:
        if (t->bytes[3] != PHONEAPP_LIST && t->bytes[3] != PHONEAPP_RECENT)
          {
            return false;
          }

        break;

      default:
        return false;
    }

  d->view           = t->bytes[1];
  d->screen         = t->bytes[2];
  d->contact_from   = t->bytes[3];
  d->contact.id     = phoneapp_get32(t->bytes + 4);
  d->focus_contact  = d->contact.id;
  d->number_call    = phoneapp_get32(t->bytes + 8);
  d->focus_call     = d->number_call;
  if (t->bytes[2] != PHONEAPP_DIAL)
    {
      strlcpy(d->number, number, sizeof(d->number));
    }

  return true;
}

/* Edit with changes, or with a node's page open over it: what the owner is
 * in the middle of, which another view or a notification does not take away
 */

static bool phoneapp_editing(FAR struct phoneapp_s *d)
{
  return d->screen == PHONEAPP_NODE ||
         (d->screen == PHONEAPP_EDIT && phoneapp_edit_changed(d));
}

/* A missed call's notification: Recent, on that call */

static bool phoneapp_action(FAR struct phoneapp_s *d,
                            FAR const char *action,
                            FAR const uint8_t *data, size_t len)
{
  if (strcmp(action, PHONEAPP_ACTION) != 0 || len != 4)
    {
      return false;
    }

  d->view = PHONEAPP_VIEW_RECENT;
  d->focus_call = phoneapp_get32(data);
  return true;
}

/* The first screen, once both the system UI and Contacts are there: the
 * one a notification names, or the place it was in, or the view's first
 */

static void phoneapp_begin(FAR struct phoneapp_s *d)
{
  uint8_t screen;

  /* Dial needs no Contacts: its matches come once they are there */

  if (!d->welcomed || d->screen != 0 || d->leaving ||
      (!d->contacts_open && d->view != PHONEAPP_VIEW_DIAL))
    {
      return;
    }

  screen = phoneapp_root(d);
  if (d->resumed)
    {
      d->resumed = false;
      if (phoneapp_unplace(d))
        {
          screen = d->screen;
        }
    }

  phoneapp_go(d, screen);
}

/* Welcome: the first, or again for a tile naming a view while warm (the
 * Shown after it shows that view's first screen).  The view it is in
 * keeps its place; Edit with changes stays.
 */

static void phoneapp_welcome(FAR struct phoneapp_s *d,
                             FAR const pnut_ui_welcome_t *w)
{
  uint8_t view = phoneapp_view_of(w->view);

  if (d->welcomed)
    {
      if (view != 0 && view != d->view && !phoneapp_editing(d))
        {
          d->view   = view;
          d->screen = 0;
          d->asking = 0;
        }

      return;
    }

  d->welcomed = true;
  d->view     = view != 0 ? view : PHONEAPP_VIEW_RECENT;
  if (w->reason == PNUT_UI_WELCOME_REASON_NOTIFIED)
    {
      phoneapp_action(d, w->action, w->action_data.bytes,
                      w->action_data.size);
    }
  else if (w->reason == PNUT_UI_WELCOME_REASON_RESUMED)
    {
      d->resumed = true;
      d->token   = w->token;

      /* A tile's view other than the token's: the view, not the place */

      if (view != 0 && w->token.size > 1 && w->token.bytes[1] != view)
        {
          d->resumed = false;
        }
    }

  phoneapp_begin(d);
}

/* The sheet's answer */

static void phoneapp_sheet_input(FAR struct phoneapp_s *d,
                                 FAR const pnut_ui_input_t *in)
{
  uint32_t asking = d->asking;

  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_CONFIRMED:
        d->asking = 0;
        if (asking == PHONEAPP_OPT_EMERGENCY)
          {
            phoneapp_emergency_confirmed(d);
          }
        else if (asking == PHONEAPP_OPT_DELETE)
          {
            phoneapp_contact_confirmed(d);
          }
        else if (asking == PHONEAPP_OPT_DISCARD)
          {
            phoneapp_edit_confirmed(d);
          }
        else if (asking == PHONEAPP_OPT_CLEAR)
          {
            phoneapp_recent_confirmed(d);
          }

        break;

      case PNUT_UI_INPUT_ACTION_CHOICE_MADE:
        if (asking == PHONEAPP_OPT_KIND)
          {
            phoneapp_edit_input(d, in);
          }

        d->asking = 0;
        break;

      case PNUT_UI_INPUT_ACTION_CANCELLED:
        if (asking == PHONEAPP_OPT_EMERGENCY)
          {
            d->emergency = PHONEAPP_EMERGENCY_NONE;
          }

        d->asking = 0;
        break;

      default:
        break;
    }
}

static void phoneapp_input(FAR struct phoneapp_s *d,
                           FAR const pnut_ui_input_t *in)
{
  if (in->screen == PHONEAPP_SHEET)
    {
      phoneapp_sheet_input(d, in);
      return;
    }

  if (in->screen != d->screen)
    {
      return;                     /* About a screen it has left */
    }

  /* Another view, from the header's view menu: its first screen */

  if (in->action == PNUT_UI_INPUT_ACTION_VIEW_CHOSEN)
    {
      if (phoneapp_view_valid(in->view))
        {
          d->view = in->view;
          phoneapp_go(d, phoneapp_root(d));
        }

      return;
    }

  if (in->action == PNUT_UI_INPUT_ACTION_BACK)
    {
      switch (d->screen)
        {
          case PHONEAPP_CONTACT:
            phoneapp_go(d, d->contact_from);
            break;

          case PHONEAPP_NUMBER:
            d->focus_call = d->number_call;
            phoneapp_go(d, PHONEAPP_RECENT);
            break;

          case PHONEAPP_EDIT:
            phoneapp_edit_done(d);
            break;

          case PHONEAPP_NODE:
            phoneapp_go(d, PHONEAPP_EDIT);    /* Cancel: as it was */
            break;

          case PHONEAPP_KEY:
            phoneapp_go(d, PHONEAPP_CONTACT);
            break;

          default:
            phoneapp_leave(d);
            break;
        }

      return;
    }

  switch (d->screen)
    {
      case PHONEAPP_LIST:
      case PHONEAPP_CONTACT:
        phoneapp_contact_input(d, in);
        break;

      case PHONEAPP_EDIT:
        phoneapp_edit_input(d, in);
        break;

      case PHONEAPP_RECENT:
      case PHONEAPP_NUMBER:
        phoneapp_recent_input(d, in);
        break;

      default:
        break;
    }
}

/* A page of rows asked: from memory, always answered */

static void phoneapp_page(FAR struct phoneapp_s *d,
                          FAR const pnut_ui_page_needed_t *p)
{
  if (p->screen == PHONEAPP_RECENT)
    {
      phoneapp_recent_rows(d, p->first);
    }
  else
    {
      phoneapp_list_rows(d, p->first);
    }
}

static void phoneapp_event(FAR struct pnut_ui_client_s *client, int status,
                           FAR const pnut_ui_event_t *ev, FAR void *arg)
{
  FAR struct phoneapp_s *d = arg;

  if (ev == NULL)
    {
      pnut_log(&d->module, PNUT_LOG_INFO, "the system UI ended it: %d",
               status);
      d->ui_open = false;
      pnut_loop_stop(d->module.loop, d->ret);
      return;
    }

  pnut_ui_open_credit(client, d->stream, 1);

  /* Whether a person's own key or tap made it (RFC 0037), for the calls
   * it leads to, this event alone
   */

  d->by_hand = (ev->which_kind == PNUT_UI_EVENT_INPUT_TAG &&
                ev->kind.input.by_hand) ||
               (ev->which_kind == PNUT_UI_EVENT_TEXT_TAG &&
                ev->kind.text.by_hand);
  switch (ev->which_kind)
    {
      case PNUT_UI_EVENT_WELCOME_TAG:
        phoneapp_welcome(d, &ev->kind.welcome);
        break;

      case PNUT_UI_EVENT_INPUT_TAG:
        phoneapp_input(d, &ev->kind.input);
        break;

      case PNUT_UI_EVENT_PAGE_TAG:
        phoneapp_page(d, &ev->kind.page);
        break;

      case PNUT_UI_EVENT_TEXT_TAG:
        if (ev->kind.text.screen == PHONEAPP_EDIT &&
            d->screen == PHONEAPP_EDIT)
          {
            phoneapp_edit_text(d, &ev->kind.text);
          }
        else if (ev->kind.text.screen == PHONEAPP_DIAL &&
                 d->screen == PHONEAPP_DIAL)
          {
            phoneapp_dial_text(d, &ev->kind.text);
          }

        break;

      case PNUT_UI_EVENT_EDITED_TAG:
        if (ev->kind.edited.screen == PHONEAPP_NODE &&
            d->screen == PHONEAPP_NODE)
          {
            phoneapp_node_edited(d, &ev->kind.edited);
          }

        break;

      case PNUT_UI_EVENT_NOTIFIED_TAG:
        if (!phoneapp_editing(d) &&
            phoneapp_action(d, ev->kind.notified.action,
                            ev->kind.notified.action_data.bytes,
                            ev->kind.notified.action_data.size))
          {
            d->asking = 0;
            if (d->emergency == PHONEAPP_EMERGENCY_ASKED)
              {
                d->emergency = PHONEAPP_EMERGENCY_NONE;
              }

            phoneapp_go(d, PHONEAPP_RECENT);
          }

        break;

      case PNUT_UI_EVENT_HIDDEN_TAG:
        d->hidden = true;
        if (d->screen == PHONEAPP_DIAL)
          {
            phoneapp_place(d);    /* The number as last echoed */
          }

        break;

      case PNUT_UI_EVENT_SHOWN_TAG:

        /* On top again: its screen read again and shown (a sheet over
         * it is gone); after a tile's Welcome, the view's first
         */

        d->hidden = false;
        d->asking = 0;
        if (d->emergency == PHONEAPP_EMERGENCY_ASKED)
          {
            d->emergency = PHONEAPP_EMERGENCY_NONE;   /* Its sheet gone */
          }

        phoneapp_go(d, d->screen != 0 ? d->screen : phoneapp_root(d));
        break;

      case PNUT_UI_EVENT_STOP_TAG:

        /* Its place given as it changed; Edit's changes saved first, as
         * Back saves them, and it leaves once they are
         */

        phoneapp_dial_stop(d);
        if (d->screen == PHONEAPP_DIAL)
          {
            phoneapp_place(d);
          }

        if (!phoneapp_edit_stop(d))
          {
            phoneapp_leave(d);
          }

        break;

      default:
        break;
    }

  d->by_hand = false;
}

static void phoneapp_opened(FAR struct pnut_ui_client_s *client,
                            int status, FAR const pnut_error_t *err,
                            FAR void *arg)
{
  FAR struct phoneapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      phoneapp_log(d, PNUT_LOG_ERROR, "open", status);
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static void phoneapp_ui_state(FAR struct pnut_ui_client_s *client,
                              bool connected, FAR void *arg)
{
  FAR struct phoneapp_s *d = arg;
  pnut_ui_open_request_t in;

  if (!connected)
    {
      if (d->ui_open)
        {
          pnut_log(&d->module, PNUT_LOG_INFO, "the system UI went");
          pnut_loop_stop(d->module.loop, 0);
        }

      return;
    }

  d->ui_open = true;
  memset(&in, 0, sizeof(in));
  in.level = PHONEAPP_LEVEL;
  if (pnut_ui_open(client, &in, PHONEAPP_CREDIT, PHONEAPP_TIMEOUT,
                   phoneapp_opened, phoneapp_event, d, &d->stream) < 0)
    {
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static void phoneapp_contacts_state(FAR struct pnut_contacts_client_s *c,
                                    bool connected, FAR void *arg)
{
  FAR struct phoneapp_s *d = arg;

  d->contacts_open = connected;
  if (connected)
    {
      phoneapp_begin(d);
      phoneapp_dial_match(d);     /* Dial's matches, once they can be */
    }
}

static void phoneapp_tel_state(FAR struct pnut_telephony_client_s *client,
                               bool connected, FAR void *arg)
{
}

/* Telephony's state: Dial's Call row says why no call can be made; an
 * emergency number's, also whether the modem is on (no SIM, the modem
 * on and then off for it, is one why)
 */

static void phoneapp_tel_info(FAR struct pnut_telephony_info_reader_s *r,
                              FAR const pnut_telephony_info_t *msg,
                              FAR void *arg)
{
  FAR struct phoneapp_s *d = arg;
  FAR const char *was = phoneapp_cant_call(d);
  bool was_off = phoneapp_modem_off(d);

  d->tel_info   = *msg;
  d->info_known = true;
  if ((was != phoneapp_cant_call(d) || was_off != phoneapp_modem_off(d)) &&
      d->dial[0] != '\0')
    {
      phoneapp_dial_refresh(d);
    }
}

/* The call under way, or the last (no number on the topic) */

static void phoneapp_call_topic(FAR struct pnut_telephony_call_reader_s *r,
                                FAR const pnut_telephony_call_t *msg,
                                FAR void *arg)
{
  phoneapp_call_changed(arg, msg);
}

/* Contacts or calls changed (the contacts topic's counts): the screen on
 * top read again; behind, not until Shown
 */

static void phoneapp_changed(FAR struct pnut_contacts_change_reader_s *r,
                             FAR const pnut_contacts_change_t *msg,
                             FAR void *arg)
{
  FAR struct phoneapp_s *d = arg;
  bool people = msg->contacts != d->seen_contacts;
  bool called = msg->calls != d->seen_calls;
  bool first = !d->seen;

  d->seen          = true;
  d->seen_contacts = msg->contacts;
  d->seen_calls    = msg->calls;
  if (first || d->hidden || !d->welcomed || d->asking != 0)
    {
      return;
    }

  /* Recent's rows name contacts too; Edit is never read again under the
   * owner's typing
   */

  switch (d->screen)
    {
      case PHONEAPP_LIST:
      case PHONEAPP_CONTACT:
        if (people)
          {
            phoneapp_go(d, d->screen);
          }

        break;

      case PHONEAPP_RECENT:
      case PHONEAPP_NUMBER:
        if (people || called)
          {
            phoneapp_go(d, d->screen);
          }

        break;

      case PHONEAPP_DIAL:
        if (people)
          {
            phoneapp_dial_match(d);
          }

        break;

      default:
        break;
    }
}

/* The owner's zone: a number's screen's times */

static void phoneapp_timed(FAR struct pnut_time_change_reader_s *reader,
                           FAR const pnut_time_change_t *msg,
                           FAR void *arg)
{
  FAR struct phoneapp_s *d = arg;
  struct pnut_tz_s tz;

  if (pnut_tz_parse(msg->rule, &tz) == 0)
    {
      d->tz = tz;
    }
}

static void phoneapp_dialed(FAR struct pnut_telephony_client_s *client,
                            int status,
                            FAR const pnut_telephony_call_reply_t *out,
                            FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct phoneapp_s *d = arg;

  d->dialing = false;
  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "call refused: %d, %u",
               status, err != NULL ? (unsigned)err->code : 0);
    }

  phoneapp_dial_done(d, status, err);
}

static int phoneapp_start(FAR struct pnut_module_s *module,
                          FAR struct pnut_loop_s *loop)
{
  FAR struct phoneapp_s *d = (FAR struct phoneapp_s *)module;
  int ret;

  ret = pnut_contacts_connect(loop, PHONEAPP_CONTACTS,
                              phoneapp_contacts_state, d, &d->contacts);
  if (ret >= 0)
    {
      ret = pnut_telephony_connect(loop, PHONEAPP_TELEPHONY,
                                   phoneapp_tel_state, d, &d->tel);
    }

  if (ret >= 0)
    {
      ret = pnut_ui_connect(loop, PHONEAPP_UI, phoneapp_ui_state, d,
                            &d->ui);
    }

  if (ret < 0)
    {
      return ret;
    }

  if (pnut_contacts_change_subscribe(loop, phoneapp_changed, d,
                                     &d->changes) >= 0)
    {
      d->changes_open = true;
    }

  if (pnut_time_change_subscribe(loop, phoneapp_timed, d, &d->time) >= 0)
    {
      d->time_open = true;
    }

  if (pnut_telephony_info_subscribe(loop, phoneapp_tel_info, d,
                                    &d->info) >= 0)
    {
      d->info_open = true;
    }

  if (pnut_telephony_call_subscribe(loop, phoneapp_call_topic, d,
                                    &d->call) >= 0)
    {
      d->call_open = true;
    }

  pnut_module_ready(module);
  return 0;
}

static void phoneapp_stop(FAR struct pnut_module_s *module,
                          FAR struct pnut_loop_s *loop)
{
  FAR struct phoneapp_s *d = (FAR struct phoneapp_s *)module;

  if (d->changes_open)
    {
      pnut_contacts_change_unsubscribe(&d->changes);
      d->changes_open = false;
    }

  if (d->time_open)
    {
      pnut_time_change_unsubscribe(&d->time);
      d->time_open = false;
    }

  if (d->info_open)
    {
      pnut_telephony_info_unsubscribe(&d->info);
      d->info_open = false;
    }

  if (d->call_open)
    {
      pnut_telephony_call_unsubscribe(&d->call);
      d->call_open = false;
    }

  phoneapp_dial_stop(d);

  pnut_ui_disconnect(&d->ui);
  pnut_telephony_disconnect(&d->tel);
  pnut_contacts_disconnect(&d->contacts);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void phoneapp_log(FAR struct phoneapp_s *d, int level, FAR const char *what,
                  int status)
{
  pnut_log(&d->module, level, "%s: %d", what, status);
}

void phoneapp_show(FAR struct phoneapp_s *d)
{
  int ret = pnut_ui_show(&d->ui, &d->show, PHONEAPP_TIMEOUT, phoneapp_done,
                         d);

  if (ret < 0)
    {
      phoneapp_log(d, PNUT_LOG_WARNING, "show", ret);
    }
}

void phoneapp_change(FAR struct phoneapp_s *d)
{
  int ret = pnut_ui_update(&d->ui, &d->update, PHONEAPP_TIMEOUT,
                           phoneapp_done, d);

  if (ret < 0)
    {
      phoneapp_log(d, PNUT_LOG_WARNING, "update", ret);
    }
}

/* The header's views (U-V): the title marked ▾, the view shown marked in
 * the menu; a view's first screen alone has them
 */

void phoneapp_views(FAR struct phoneapp_s *d,
                    FAR pnut_ui_show_request_t *in)
{
  FAR pnut_ui_views_t *v = &in->views;

  memset(v, 0, sizeof(*v));
  in->has_views = true;
  v->views[0].id = PHONEAPP_VIEW_DIAL;
  strlcpy(v->views[0].label, _("Dial"), sizeof(v->views[0].label));
  strlcpy(v->views[0].icon, "phone", sizeof(v->views[0].icon));
  v->views[1].id = PHONEAPP_VIEW_RECENT;
  strlcpy(v->views[1].label, _("Recent"), sizeof(v->views[1].label));
  strlcpy(v->views[1].icon, "clock", sizeof(v->views[1].icon));
  v->views[2].id = PHONEAPP_VIEW_CONTACTS;
  strlcpy(v->views[2].label, _("Contacts"), sizeof(v->views[2].label));
  strlcpy(v->views[2].icon, "contacts", sizeof(v->views[2].icon));
  v->views_count = 3;
  v->view = d->view;
}

void phoneapp_rows(FAR struct phoneapp_s *d)
{
  if (pnut_ui_rows(&d->ui, &d->page, PHONEAPP_TIMEOUT, phoneapp_done,
                   d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "rows not sent");
    }
}

void phoneapp_build_confirm(FAR struct phoneapp_s *d, uint32_t option,
                            uint32_t subject, FAR const char *question,
                            FAR const char *detail,
                            FAR const char *confirm)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  d->asking  = option;
  d->subject = subject;
  memset(in, 0, sizeof(*in));
  in->screen = PHONEAPP_SHEET;
  in->sheet  = true;
  in->which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  phoneapp_cut(question, in->content.confirm.question,
               sizeof(in->content.confirm.question));
  strlcpy(in->content.confirm.detail, detail,
          sizeof(in->content.confirm.detail));
  strlcpy(in->content.confirm.confirm, confirm,
          sizeof(in->content.confirm.confirm));
}

void phoneapp_confirm(FAR struct phoneapp_s *d, uint32_t option,
                      uint32_t subject, FAR const char *question,
                      FAR const char *detail, FAR const char *confirm)
{
  phoneapp_build_confirm(d, option, subject, question, detail, confirm);
  phoneapp_show(d);
}

/* Its place, for the system UI to give back if the app is stopped behind:
 * Edit's is its contact's screen (what was typed is saved as the app is
 * stopped, phoneapp_edit_stop()), or for a new one not saved the screen it
 * came from
 */

void phoneapp_place(FAR struct phoneapp_s *d)
{
  FAR pnut_ui_resume_request_t *in = &d->resume;
  uint8_t screen = d->screen;
  uint32_t contact = d->contact.id;
  size_t len;

  if (screen == PHONEAPP_EDIT || screen == PHONEAPP_NODE)
    {
      contact = d->edit.id;
      screen  = contact != 0 ? PHONEAPP_CONTACT : d->edit_from;
    }
  else if (screen == PHONEAPP_KEY)
    {
      screen = PHONEAPP_CONTACT;
    }

  if (screen == PHONEAPP_CONTACT && d->contact_from != PHONEAPP_LIST &&
      d->contact_from != PHONEAPP_RECENT)
    {
      screen = phoneapp_root(d);
    }

  memset(in, 0, sizeof(*in));
  in->token.bytes[0] = PHONEAPP_TOKEN;
  in->token.bytes[1] = d->view;
  in->token.bytes[2] = screen;
  in->token.bytes[3] = d->contact_from;
  phoneapp_put32(in->token.bytes + 4,
                 screen == PHONEAPP_LIST ? d->focus_contact : contact);
  phoneapp_put32(in->token.bytes + 8,
                 screen == PHONEAPP_NUMBER ? d->number_call :
                 d->focus_call);
  len = 0;
  if (screen == PHONEAPP_NUMBER)
    {
      len = strlen(d->number);
      memcpy(in->token.bytes + PHONEAPP_TOKEN_HEAD, d->number, len);
    }
  else if (screen == PHONEAPP_DIAL)
    {
      len = strlen(d->dial);
      memcpy(in->token.bytes + PHONEAPP_TOKEN_HEAD, d->dial, len);
    }

  in->token.bytes[PHONEAPP_TOKEN_HEAD + len] = '\0';
  in->token.size = PHONEAPP_TOKEN_HEAD + len + 1;
  if (pnut_ui_resume(&d->ui, in, PHONEAPP_TIMEOUT, phoneapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "place not kept");
    }
}

/* A number called from a row (Recent, a number's screen, a contact):
 * an emergency number asked first, a Confirm, since a row has no line to
 * hold Enter in (choice 2B, phone.md, holds Dial's; Dial's held Enter
 * calls through phoneapp_emergency_call()); a code ending in # not yet
 */

void phoneapp_call(FAR struct phoneapp_s *d, FAR const char *number)
{
  char question[sizeof(((FAR pnut_ui_confirm_t *)0)->question)];
  char dialable[sizeof(d->emergency_number)];
  size_t len = phoneapp_dialable(number, dialable, sizeof(dialable));

  /* Only on a person's own key or tap (RFC 0037), never the developer
   * shell's keys: nothing asked, nothing changed
   */

  if (!d->by_hand)
    {
      pnut_log(&d->module, PNUT_LOG_INFO, "call refused: not by hand");
      return;
    }

  /* An emergency number on its way (dialled, its call under way hung
   * up) holds the others back; one only asked is asked no more
   */

  if (len == 0 || dialable[len - 1] == '#' ||
      d->emergency > PHONEAPP_EMERGENCY_ASKED)
    {
      return;
    }

  d->emergency = PHONEAPP_EMERGENCY_NONE;

  if (phoneapp_emergency_number(dialable))
    {
      strlcpy(d->emergency_number, dialable, sizeof(d->emergency_number));
      d->emergency = PHONEAPP_EMERGENCY_ASKED;
      snprintf(question, sizeof(question), _("Call %s?"), dialable);
      phoneapp_confirm(d, PHONEAPP_OPT_EMERGENCY, 0, question,
                       _("This calls the emergency services."),
                       _("Call"));
      return;
    }

  phoneapp_dial(d, dialable);
}

/* A number dialled: one call asked at a time; Telephony, not the app,
 * decides what follows (the system UI shows the call)
 */

void phoneapp_dial(FAR struct phoneapp_s *d, FAR const char *dialable)
{
  pnut_telephony_dial_request_t in;
  int ret;

  memset(&in, 0, sizeof(in));
  if (d->dialing ||
      phoneapp_dialable(dialable, in.number, sizeof(in.number)) == 0)
    {
      return;
    }

  ret = pnut_telephony_dial(&d->tel, &in, PHONEAPP_TIMEOUT,
                            phoneapp_dialed, d);
  if (ret < 0)
    {
      phoneapp_log(d, PNUT_LOG_WARNING, "call", ret);
      return;
    }

  d->dialing = true;
  pnut_log(&d->module, PNUT_LOG_INFO, "call asked");
}

/* To a screen: read afresh, then shown */

void phoneapp_go(FAR struct phoneapp_s *d, uint8_t screen)
{
  switch (screen)
    {
      case PHONEAPP_DIAL:
        phoneapp_dial_go(d);
        break;

      case PHONEAPP_CONTACT:
        d->screen = PHONEAPP_CONTACT;
        phoneapp_contact_get(d, PHONEAPP_GET_SHOW);
        break;

      case PHONEAPP_EDIT:
        d->screen = PHONEAPP_EDIT;
        phoneapp_build_edit(d);
        phoneapp_show(d);
        phoneapp_place(d);
        break;

      case PHONEAPP_NODE:
      case PHONEAPP_KEY:
        phoneapp_text_go(d, screen);
        break;

      case PHONEAPP_RECENT:
        d->screen = PHONEAPP_RECENT;
        phoneapp_recent_load(d);
        break;

      case PHONEAPP_NUMBER:
        d->screen = PHONEAPP_NUMBER;
        phoneapp_number_load(d);
        break;

      case PHONEAPP_LIST:
        d->screen = PHONEAPP_LIST;
        phoneapp_list_load(d);
        break;

      default:
        phoneapp_go(d, phoneapp_root(d));
        break;
    }
}

void phoneapp_init(FAR struct phoneapp_s *d)
{
  memset(d, 0, sizeof(*d));
  d->module.name  = "phone-app";
  d->module.start = phoneapp_start;
  d->module.stop  = phoneapp_stop;
  d->view         = PHONEAPP_VIEW_RECENT;
  d->hang_up_ms   = PHONEAPP_HANG_UP_MS;
  pnut_tz_parse("UTC0", &d->tz);
  phoneapp_node_init(d);
}
