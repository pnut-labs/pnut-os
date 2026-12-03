/****************************************************************************
 * pnut-os/src/apps/phone/phone_recent.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Recent (PH2): the calls Contacts keeps, newest first, a missed one bold,
 * read whole when shown.  E or a tap opens a call (its contact, or the
 * number's screen), Enter too until a List tells them apart (U-E): a tap
 * never calls.  A call's own action, U-E's Enter, calls back; Options:
 * Call back, Open, Add to contacts, Remove from Recent, Clear all, which
 * asks first.  A number not in contacts (no board yet): a Detail titled with
 * the number grouped, the number (E calls it) and its last calls, with
 * Options: Call, Add to contacts, Remove from Recent; a hidden number's is
 * "Unknown caller", with nothing to call or add.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>
#include <time.h>

#include <pnut/log.h>
#include <pnut/msg.h>

#include "phoneapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define PHONE_TIMEOUT  5000

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void phone_calls_read(FAR struct phoneapp_s *d);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR const pnut_contacts_call_t *
phone_call_of(FAR struct phoneapp_s *d, uint32_t id)
{
  uint16_t i;

  for (i = 0; id != 0 && i < d->ncalls; i++)
    {
      if (d->calls[i].id == id)
        {
          return &d->calls[i];
        }
    }

  return NULL;
}

static void phone_option(FAR pnut_ui_show_request_t *in, uint32_t id,
                         FAR const char *label, FAR const char *letter)
{
  FAR pnut_ui_option_t *o = &in->options[in->options_count++];

  o->id = id;
  strlcpy(o->label, label, sizeof(o->label));
  strlcpy(o->letter, letter, sizeof(o->letter));
}

/* Who a call was with: the contact's name, the number grouped, or
 * "Unknown caller"
 */

static void phone_who(FAR const pnut_contacts_call_t *c, FAR char *out,
                      size_t size)
{
  if (c->contact != 0 && c->name[0] != '\0')
    {
      phoneapp_cut(c->name, out, size);
    }
  else if (c->number[0] != '\0')
    {
      phoneapp_group(c->number, out, size);
    }
  else
    {
      strlcpy(out, _("Unknown caller"), size);
    }
}

static void phone_call_row(FAR const pnut_contacts_call_t *c,
                           FAR pnut_ui_row_t *row)
{
  memset(row, 0, sizeof(*row));
  row->id = c->id;
  phone_who(c, row->title, sizeof(row->title));
  if (c->contact != 0 && c->name[0] != '\0' &&
      phoneapp_initials(c->name, row->lead, sizeof(row->lead)) > 0)
    {
      row->initials = true;
    }
  else
    {
      strlcpy(row->lead, "phone", sizeof(row->lead));
    }

  phoneapp_describe(c, row->detail, sizeof(row->detail));
  row->which_value = PNUT_UI_ROW_AT_TAG;
  row->value.at = c->began;
  row->unread = c->result == PNUT_CONTACTS_CALL_RESULT_MISSED;
}

static void phone_calls_done(FAR struct phoneapp_s *d)
{
  d->reading = false;
  if (d->read_again)
    {
      d->read_again = false;
      phoneapp_recent_load(d);
      return;
    }

  if (d->screen == PHONEAPP_RECENT)
    {
      phoneapp_build_recent(d);
      phoneapp_show(d);
      phoneapp_place(d);
    }
}

static void phone_calls(FAR struct pnut_contacts_client_s *client,
                        int status, FAR const pnut_contacts_calls_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct phoneapp_s *d = arg;
  int i;

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      phoneapp_log(d, PNUT_LOG_WARNING, "calls", status);
      d->read_failed = true;
      d->ncalls = 0;
      phone_calls_done(d);
      return;
    }

  for (i = 0; i < out->calls_count && d->ncalls < PHONEAPP_CALLS_MAX; i++)
    {
      d->calls[d->ncalls++] = out->calls[i];
    }

  if (out->more && out->calls_count > 0 && d->ncalls < PHONEAPP_CALLS_MAX)
    {
      phone_calls_read(d);
      return;
    }

  phone_calls_done(d);
}

static void phone_calls_read(FAR struct phoneapp_s *d)
{
  pnut_contacts_calls_request_t in;

  memset(&in, 0, sizeof(in));
  in.after = d->ncalls > 0 ? d->calls[d->ncalls - 1].id : 0;
  if (pnut_contacts_calls(&d->contacts, &in, PHONE_TIMEOUT, phone_calls,
                          d) < 0)
    {
      phone_calls(&d->contacts, PNUT_STATUS_UNAVAILABLE, NULL, NULL, d);
    }
}

/* A number's last calls read: its screen */

static void phone_number_calls(FAR struct pnut_contacts_client_s *client,
                               int status,
                               FAR const pnut_contacts_calls_t *out,
                               FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct phoneapp_s *d = arg;
  int i;

  d->number_reading = false;
  d->nnumber_calls = 0;
  if (status != PNUT_STATUS_OK || out == NULL)
    {
      phoneapp_log(d, PNUT_LOG_WARNING, "a number's calls", status);
    }
  else
    {
      for (i = 0; i < out->calls_count && i < PHONEAPP_NUMBER_CALLS; i++)
        {
          d->number_calls[d->nnumber_calls++] = out->calls[i];
        }
    }

  if (d->screen == PHONEAPP_NUMBER)
    {
      phoneapp_build_number(d, d->now != NULL ? d->now() : time(NULL));
      phoneapp_show(d);
      phoneapp_place(d);
    }
}

static void phone_forgotten(FAR struct pnut_contacts_client_s *client,
                            int status, FAR const pnut_contacts_reply_t *out,
                            FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct phoneapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      phoneapp_log(d, PNUT_LOG_WARNING, "forget", status);
    }

  if (d->screen == PHONEAPP_RECENT)
    {
      phoneapp_go(d, PHONEAPP_RECENT);
    }
}

/* Remove from Recent (X), or Clear all: Recent read again once done */

static void phone_forget(FAR struct phoneapp_s *d, uint32_t call, bool all)
{
  pnut_contacts_forget_request_t in;

  memset(&in, 0, sizeof(in));
  in.call = call;
  in.all  = all;
  if (pnut_contacts_forget_call(&d->contacts, &in, PHONE_TIMEOUT,
                                phone_forgotten, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "not forgotten");
    }
}

/* The call after the one forgotten keeps the focus */

static void phone_focus_next(FAR struct phoneapp_s *d, uint32_t id)
{
  uint16_t i;

  for (i = 0; i < d->ncalls && d->calls[i].id != id; i++)
    {
    }

  d->focus_call = i + 1 < d->ncalls ? d->calls[i + 1].id :
                  i > 0 && i < d->ncalls ? d->calls[i - 1].id : 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void phoneapp_recent_load(FAR struct phoneapp_s *d)
{
  if (d->reading)
    {
      d->read_again = true;
      return;
    }

  d->reading = true;
  d->read_failed = false;
  d->ncalls = 0;
  phone_calls_read(d);
}

void phoneapp_build_recent(FAR struct phoneapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  uint16_t i;

  memset(in, 0, sizeof(*in));
  in->screen = PHONEAPP_RECENT;
  strlcpy(in->title, _("Recent"), sizeof(in->title));
  if (d->ncalls == 0)
    {
      /* Its middle softkey Dial's (T8), unless the calls were not read */

      if (d->read_failed)
        {
          in->middle_off = true;
        }
      else
        {
          strlcpy(in->middle, _("Dial"), sizeof(in->middle));
        }

      in->which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
      strlcpy(in->content.empty.icon, "phone",
              sizeof(in->content.empty.icon));
      strlcpy(in->content.empty.heading, d->read_failed ?
              _("Couldn\xe2\x80\x99t read calls") : _("No calls"),
              sizeof(in->content.empty.heading));
      strlcpy(in->content.empty.text, d->read_failed ?
              _("They are read again when you come back.") :
              _("Calls stay here for 90 days."),
              sizeof(in->content.empty.text));
      phoneapp_views(d, in);
      return;
    }

  /* The middle softkey the List's Open, what it does on a call: "Call"
   * once U-E has it run a call's own action
   */

  phone_option(in, PHONEAPP_OPT_CALL, _("Call back"), "c");
  phone_option(in, PHONEAPP_OPT_OPEN, _("Open"), "o");
  phone_option(in, PHONEAPP_OPT_ADD, _("Add to contacts"), "n");
  phone_option(in, PHONEAPP_OPT_FORGET, _("Remove from Recent"), "x");
  phone_option(in, PHONEAPP_OPT_CLEAR, _("Clear all"), "l");
  phoneapp_views(d, in);
  in->which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  in->content.list.count = d->ncalls;
  for (i = 0; i < d->ncalls && i < PHONEAPP_ROWS; i++)
    {
      phone_call_row(&d->calls[i], &in->content.list.rows[i]);
      if (d->calls[i].id == d->focus_call)
        {
          in->focus = d->calls[i].id;
        }
    }

  in->content.list.rows_count = i;
}

void phoneapp_recent_rows(FAR struct phoneapp_s *d, uint32_t first)
{
  FAR pnut_ui_rows_request_t *in = &d->page;
  uint32_t i;

  memset(in, 0, sizeof(*in));
  in->screen = PHONEAPP_RECENT;
  in->first = first;
  for (i = first; i < d->ncalls && in->rows_count < PHONEAPP_ROWS; i++)
    {
      phone_call_row(&d->calls[i], &in->rows[in->rows_count++]);
    }

  phoneapp_rows(d);
}

void phoneapp_number_open(FAR struct phoneapp_s *d,
                          FAR const pnut_contacts_call_t *call)
{
  strlcpy(d->number, call->number, sizeof(d->number));
  d->number_call = call->id;
  d->focus_call  = call->id;
  phoneapp_go(d, PHONEAPP_NUMBER);
}

void phoneapp_number_load(FAR struct phoneapp_s *d)
{
  pnut_contacts_calls_request_t in;

  memset(&in, 0, sizeof(in));
  strlcpy(in.number, d->number, sizeof(in.number));
  in.hidden = d->number[0] == '\0';
  d->number_reading = true;
  if (pnut_contacts_calls(&d->contacts, &in, PHONE_TIMEOUT,
                          phone_number_calls, d) < 0)
    {
      phone_number_calls(&d->contacts, PNUT_STATUS_UNAVAILABLE, NULL, NULL,
                         d);
    }
}

void phoneapp_build_number(FAR struct phoneapp_s *d, time_t now)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_detail_t *detail = &in->content.detail;
  FAR pnut_ui_item_t *item;
  bool hidden = d->number[0] == '\0';
  int i;

  memset(in, 0, sizeof(*in));
  in->screen = PHONEAPP_NUMBER;
  in->which_content = PNUT_UI_SHOW_REQUEST_DETAIL_TAG;
  if (hidden)
    {
      strlcpy(in->title, _("Unknown caller"), sizeof(in->title));
      in->middle_off = true;
    }
  else
    {
      phoneapp_group(d->number, in->title, sizeof(in->title));
      strlcpy(in->middle, _("Call"), sizeof(in->middle));
      item = &detail->items[detail->items_count++];
      item->id = PHONEAPP_ITEM_DIAL;
      strlcpy(item->label, _("Number"), sizeof(item->label));
      item->which_value = PNUT_UI_ITEM_TEXT_TAG;
      phoneapp_group(d->number, item->value.text, sizeof(item->value.text));
      strlcpy(item->icon, "phone", sizeof(item->icon));
      phone_option(in, PHONEAPP_OPT_CALL, _("Call"), "c");
      phone_option(in, PHONEAPP_OPT_ADD, _("Add to contacts"), "n");
    }

  phone_option(in, PHONEAPP_OPT_FORGET, _("Remove from Recent"), "x");

  /* Its last calls: what each was, when */

  for (i = 0; i < d->nnumber_calls; i++)
    {
      item = &detail->items[detail->items_count++];
      phoneapp_describe(&d->number_calls[i], item->label,
                        sizeof(item->label));
      item->which_value = PNUT_UI_ITEM_TEXT_TAG;
      phoneapp_stamp(&d->tz, now, (time_t)d->number_calls[i].began,
                     item->value.text, sizeof(item->value.text));
    }
}

/* A call opened: its contact, or the number's screen */

static void phone_open(FAR struct phoneapp_s *d,
                       FAR const pnut_contacts_call_t *c)
{
  if (c->contact != 0)
    {
      phoneapp_contact_open(d, c->contact, PHONEAPP_RECENT);
    }
  else
    {
      phoneapp_number_open(d, c);
    }
}

void phoneapp_recent_input(FAR struct phoneapp_s *d,
                           FAR const pnut_ui_input_t *in)
{
  FAR const pnut_contacts_call_t *c;

  if (d->screen == PHONEAPP_NUMBER)
    {
      if (in->action == PNUT_UI_INPUT_ACTION_ROW_OPENED &&
          in->row == PHONEAPP_ITEM_DIAL)
        {
          phoneapp_call(d, d->number);
        }
      else if (in->action == PNUT_UI_INPUT_ACTION_OPTION_CHOSEN)
        {
          switch (in->option)
            {
              case PHONEAPP_OPT_CALL:
                phoneapp_call(d, d->number);
                break;

              case PHONEAPP_OPT_ADD:
                if (d->number[0] != '\0')
                  {
                    phoneapp_edit_new(d, d->number, PHONEAPP_NUMBER);
                  }

                break;

              case PHONEAPP_OPT_FORGET:
                phone_focus_next(d, d->number_call);
                phone_forget(d, d->number_call, false);
                d->screen = PHONEAPP_RECENT;    /* Read once forgotten */
                break;

              default:
                break;
            }
        }

      return;
    }

  if (in->action == PNUT_UI_INPUT_ACTION_OPTION_CHOSEN &&
      in->option == PHONEAPP_OPT_CLEAR)
    {
      if (d->ncalls > 0)
        {
          phoneapp_confirm(d, PHONEAPP_OPT_CLEAR, 0, _("Clear all calls?"),
                           _("Recent is emptied on this phone. Contacts "
                             "stay."), _("Clear"));
        }

      return;
    }

  /* No calls: the middle softkey, Dial */

  if (in->action == PNUT_UI_INPUT_ACTION_MIDDLE && d->ncalls == 0)
    {
      d->view = PHONEAPP_VIEW_DIAL;
      phoneapp_go(d, PHONEAPP_DIAL);
      return;
    }

  c = phone_call_of(d, in->row);
  if (c == NULL)
    {
      return;
    }

  d->focus_call = c->id;
  if (in->action == PNUT_UI_INPUT_ACTION_ROW_OPENED)
    {
      /* E, a tap (and Enter, until U-E): opened, never called, so that a
       * stray touch calls no one
       */

      phone_open(d, c);
      return;
    }

  if (in->action == PNUT_UI_INPUT_ACTION_MIDDLE)
    {
      /* A call's own action (U-E's Enter): calls back; a hidden number's
       * has nothing to call: its screen
       */

      if (c->number[0] != '\0')
        {
          phoneapp_call(d, c->number);
        }
      else
        {
          phoneapp_number_open(d, c);
        }

      return;
    }

  if (in->action != PNUT_UI_INPUT_ACTION_OPTION_CHOSEN)
    {
      return;
    }

  switch (in->option)
    {
      case PHONEAPP_OPT_CALL:
        phoneapp_call(d, c->number);
        break;

      case PHONEAPP_OPT_OPEN:
        phone_open(d, c);
        break;

      case PHONEAPP_OPT_ADD:
        if (c->contact == 0 && c->number[0] != '\0')
          {
            phoneapp_edit_new(d, c->number, PHONEAPP_RECENT);
          }

        break;

      case PHONEAPP_OPT_FORGET:
        phone_focus_next(d, c->id);
        phone_forget(d, c->id, false);
        break;

      default:
        break;
    }
}

void phoneapp_recent_confirmed(FAR struct phoneapp_s *d)
{
  d->focus_call = 0;
  phone_forget(d, 0, true);
}
