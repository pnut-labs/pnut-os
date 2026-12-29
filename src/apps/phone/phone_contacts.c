/****************************************************************************
 * pnut-os/src/apps/phone/phone_contacts.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Phone app's contacts (PH3, PH4; contacts.md's choice 2B): one list,
 * favourites first, as Contacts gives it, read whole when shown; a
 * contact's screen, a Detail of its numbers (E calls one), addresses,
 * LoRa nodes and names, with Options: Call, Edit contact, its nodes' whole
 * keys, Favourite, Delete contact, which asks first.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>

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

static void phone_list_read(FAR struct phoneapp_s *d);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A contact of the list by its id, or NULL */

static FAR const struct phoneapp_row_s *
phone_row_of(FAR struct phoneapp_s *d, uint32_t id)
{
  uint16_t i;

  for (i = 0; id != 0 && i < d->nrows; i++)
    {
      if (d->rows[i].id == id)
        {
          return &d->rows[i];
        }
    }

  return NULL;
}

/* A row of the list: the contact's initials (a phone for a name that is a
 * number, LoRa's icon for one that is a node's id), its name, its default
 * number; for a contact with a node and no number, that
 */

static void phone_row(FAR const struct phoneapp_row_s *c,
                      FAR pnut_ui_row_t *row)
{
  bool node = c->number[0] == '\0' && c->nodes > 0;

  memset(row, 0, sizeof(*row));
  row->id = c->id;
  if (phoneapp_initials(c->name, row->lead, sizeof(row->lead)) > 0)
    {
      row->initials = true;
    }
  else
    {
      strlcpy(row->lead, node ? "lora" : "phone", sizeof(row->lead));
    }

  phoneapp_cut(c->name, row->title, sizeof(row->title));
  phoneapp_cut(node ? _("LoRa node") : c->number, row->detail,
               sizeof(row->detail));
}

static void phone_option(FAR pnut_ui_show_request_t *in, uint32_t id,
                         FAR const char *label, FAR const char *letter)
{
  FAR pnut_ui_option_t *o = &in->options[in->options_count++];

  o->id = id;
  strlcpy(o->label, label, sizeof(o->label));
  strlcpy(o->letter, letter, sizeof(o->letter));
}

/* The list read whole: shown, if it is still the screen */

static void phone_list_read_done(FAR struct phoneapp_s *d)
{
  d->listing = false;
  if (d->list_again)
    {
      d->list_again = false;
      phoneapp_list_load(d);
      return;
    }

  if (d->screen == PHONEAPP_LIST)
    {
      phoneapp_build_list(d);
      phoneapp_show(d);
      phoneapp_place(d);
    }
}

static void phone_listed(FAR struct pnut_contacts_client_s *client,
                         int status, FAR const pnut_contacts_page_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct phoneapp_s *d = arg;
  FAR const pnut_contacts_row_t *r;
  FAR struct phoneapp_row_s *mine;
  int i;

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      phoneapp_log(d, PNUT_LOG_WARNING, "contacts", status);
      d->list_failed = true;
      d->nrows = 0;
      phone_list_read_done(d);
      return;
    }

  for (i = 0; i < out->rows_count && d->nrows < PHONEAPP_CONTACTS_MAX; i++)
    {
      r = &out->rows[i];
      mine = &d->rows[d->nrows++];
      mine->id = r->id;
      mine->favourite = r->favourite;
      mine->nodes = r->nodes;
      strlcpy(mine->name, r->name, sizeof(mine->name));
      strlcpy(mine->number, r->number, sizeof(mine->number));
    }

  d->count = out->count;
  if (out->more && out->rows_count > 0 &&
      d->nrows < PHONEAPP_CONTACTS_MAX)
    {
      phone_list_read(d);
      return;
    }

  phone_list_read_done(d);
}

/* The next page, after the last row read */

static void phone_list_read(FAR struct phoneapp_s *d)
{
  FAR const struct phoneapp_row_s *last;
  pnut_contacts_list_request_t in;
  int ret;

  memset(&in, 0, sizeof(in));
  if (d->nrows > 0)
    {
      last = &d->rows[d->nrows - 1];
      in.after = last->id;
      in.after_favourite = last->favourite;
      strlcpy(in.after_name, last->name, sizeof(in.after_name));
    }

  ret = pnut_contacts_list(&d->contacts, &in, PHONE_TIMEOUT, phone_listed,
                           d);
  if (ret < 0)
    {
      phone_listed(&d->contacts, PNUT_STATUS_UNAVAILABLE, NULL, NULL, d);
    }
}

/* A contact's Put answered: Favourite changed, its screen read again */

static void phone_favoured(FAR struct pnut_contacts_client_s *client,
                           int status, FAR const pnut_contacts_put_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct phoneapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      phoneapp_log(d, PNUT_LOG_WARNING, "favourite", status);
    }

  if (d->screen == PHONEAPP_CONTACT)
    {
      phoneapp_go(d, PHONEAPP_CONTACT);
    }
}

static void phone_favourite(FAR struct phoneapp_s *d)
{
  d->edit = d->contact;
  d->edit.favourite = !d->contact.favourite;
  if (pnut_contacts_put(&d->contacts, &d->edit, PHONE_TIMEOUT,
                        phone_favoured, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "favourite not asked");
    }
}

static void phone_deleted(FAR struct pnut_contacts_client_s *client,
                          int status, FAR const pnut_contacts_reply_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct phoneapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      phoneapp_log(d, PNUT_LOG_WARNING, "delete", status);
    }

  if (d->screen == PHONEAPP_LIST || d->screen == PHONEAPP_RECENT)
    {
      phoneapp_go(d, d->screen);
    }
}

/* Delete contact: asks first, naming the contact (T7) */

static void phone_ask_delete(FAR struct phoneapp_s *d, uint32_t id,
                             FAR const char *name)
{
  char question[sizeof(((FAR pnut_ui_confirm_t *)0)->question)];

  snprintf(question, sizeof(question), _("Delete %s?"), name);
  phoneapp_confirm(d, PHONEAPP_OPT_DELETE, id, question,
                   _("Numbers and addresses go from this phone. Calls "
                     "stay in Recent."), _("Delete"));
}

/* A contact's Get answered: its screen, or Edit; gone, the screen it came
 * from
 */

static void phone_got(FAR struct pnut_contacts_client_s *client,
                      int status, FAR const pnut_contacts_contact_t *out,
                      FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct phoneapp_s *d = arg;
  uint8_t why = d->getting;

  if (status == PNUT_STATUS_OK && out != NULL && why == PHONEAPP_GET_RETRY &&
      out->id == d->edit.id)
    {
      d->getting = PHONEAPP_GET_NONE;
      phoneapp_edit_got(d, out);
      return;
    }

  if (status == PNUT_STATUS_OK && out != NULL && out->id != d->contact.id)
    {
      return;                     /* Another contact's, asked before */
    }

  d->getting = PHONEAPP_GET_NONE;
  if (status != PNUT_STATUS_OK || out == NULL)
    {
      phoneapp_log(d, PNUT_LOG_WARNING, "contact", status);
      if (why == PHONEAPP_GET_RETRY)
        {
          phoneapp_edit_got(d, NULL);
        }
      else if (d->screen == PHONEAPP_CONTACT)
        {
          phoneapp_go(d, d->contact_from);
        }

      return;
    }

  d->contact = *out;
  if (why == PHONEAPP_GET_EDIT)
    {
      phoneapp_edit_start(d);
    }
  else if (d->screen == PHONEAPP_CONTACT)
    {
      phoneapp_build_contact(d);
      phoneapp_show(d);
      phoneapp_place(d);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void phoneapp_list_load(FAR struct phoneapp_s *d)
{
  if (d->listing)
    {
      d->list_again = true;
      return;
    }

  d->listing = true;
  d->list_failed = false;
  d->nrows = 0;
  d->count = 0;
  phone_list_read(d);
}

void phoneapp_build_list(FAR struct phoneapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  uint16_t i;

  memset(in, 0, sizeof(*in));
  in->screen = PHONEAPP_LIST;
  strlcpy(in->title, _("Contacts"), sizeof(in->title));
  if (d->nrows == 0)
    {
      in->which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
      strlcpy(in->content.empty.icon, "contacts",
              sizeof(in->content.empty.icon));
      if (d->list_failed)
        {
          in->middle_off = true;
          strlcpy(in->content.empty.heading,
                  _("Couldn\xe2\x80\x99t read contacts"),
                  sizeof(in->content.empty.heading));
          strlcpy(in->content.empty.text,
                  _("They are read again when you come back."),
                  sizeof(in->content.empty.text));
        }
      else
        {
          strlcpy(in->middle, _("New"), sizeof(in->middle));
          strlcpy(in->content.empty.heading, _("No contacts"),
                  sizeof(in->content.empty.heading));
          strlcpy(in->content.empty.text,
                  _("New adds one. Recent offers Add to contacts for "
                    "numbers you called."),
                  sizeof(in->content.empty.text));
          phone_option(in, PHONEAPP_OPT_NEW, _("New contact"), "n");
        }

      phoneapp_views(d, in);
      return;
    }

  phone_option(in, PHONEAPP_OPT_NEW, _("New contact"), "n");
  phone_option(in, PHONEAPP_OPT_CALL, _("Call"), "c");
  phone_option(in, PHONEAPP_OPT_EDIT, _("Edit contact"), "t");
  phone_option(in, PHONEAPP_OPT_DELETE, _("Delete contact"), "x");
  phoneapp_views(d, in);
  in->which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  in->content.list.count = d->nrows;
  for (i = 0; i < d->nrows && i < PHONEAPP_ROWS; i++)
    {
      phone_row(&d->rows[i], &in->content.list.rows[i]);
      if (d->rows[i].id == d->focus_contact)
        {
          in->focus = d->rows[i].id;
        }
    }

  in->content.list.rows_count = i;
}

void phoneapp_list_rows(FAR struct phoneapp_s *d, uint32_t first)
{
  FAR pnut_ui_rows_request_t *in = &d->page;
  uint32_t i;

  memset(in, 0, sizeof(*in));
  in->screen = PHONEAPP_LIST;
  in->first = first;
  for (i = first; i < d->nrows && in->rows_count < PHONEAPP_ROWS; i++)
    {
      phone_row(&d->rows[i], &in->rows[in->rows_count++]);
    }

  phoneapp_rows(d);
}

void phoneapp_contact_open(FAR struct phoneapp_s *d, uint32_t id,
                           uint8_t from)
{
  memset(&d->contact, 0, sizeof(d->contact));
  d->contact.id    = id;
  d->contact_from  = from;
  d->focus_contact = id;
  phoneapp_go(d, PHONEAPP_CONTACT);
}

void phoneapp_contact_get(FAR struct phoneapp_s *d, uint8_t why)
{
  pnut_contacts_get_request_t in;

  memset(&in, 0, sizeof(in));
  in.id = why == PHONEAPP_GET_RETRY ? d->edit.id : d->contact.id;
  d->getting = why;
  if (pnut_contacts_get(&d->contacts, &in, PHONE_TIMEOUT, phone_got, d) < 0)
    {
      phone_got(&d->contacts, PNUT_STATUS_UNAVAILABLE, NULL, NULL, d);
    }
}

void phoneapp_build_contact(FAR struct phoneapp_s *d)
{
  FAR const pnut_contacts_contact_t *c = &d->contact;
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_detail_t *detail = &in->content.detail;
  FAR pnut_ui_item_t *item;
  int def = c->default_number < c->numbers_count ? c->default_number : 0;
  int max = sizeof(detail->items) / sizeof(detail->items[0]);
  char full[sizeof(c->first) + sizeof(c->last)];
  int i;
  int k;

  memset(in, 0, sizeof(*in));
  in->screen = PHONEAPP_CONTACT;
  phoneapp_name(c, in->title, sizeof(in->title));
  in->which_content = PNUT_UI_SHOW_REQUEST_DETAIL_TAG;

  /* Its numbers, the default first: E calls the one focused */

  for (k = 0; k < c->numbers_count && detail->items_count < max; k++)
    {
      i = k == 0 ? def : k <= def ? k - 1 : k;
      item = &detail->items[detail->items_count++];
      item->id = PHONEAPP_ITEM_NUMBER + i;
      strlcpy(item->label, phoneapp_kind(c->numbers[i].kind),
              sizeof(item->label));
      item->which_value = PNUT_UI_ITEM_TEXT_TAG;
      phoneapp_cut(c->numbers[i].number, item->value.text,
                   sizeof(item->value.text));
      strlcpy(item->icon, "phone", sizeof(item->icon));
    }

  for (i = 0; i < c->emails_count && detail->items_count < max; i++)
    {
      item = &detail->items[detail->items_count++];
      strlcpy(item->label, _("Email"), sizeof(item->label));
      item->which_value = PNUT_UI_ITEM_TEXT_TAG;
      phoneapp_cut(c->emails[i].address, item->value.text,
                   sizeof(item->value.text));
    }

  for (i = 0; i < c->nodes_count && detail->items_count < max; i++)
    {
      item = &detail->items[detail->items_count++];
      phoneapp_node_label(c->nodes[i].mesh, item->label,
                          sizeof(item->label));
      item->which_value = PNUT_UI_ITEM_TEXT_TAG;
      pnut_node_short(c->nodes[i].mesh, c->nodes[i].id, item->value.text,
                      sizeof(item->value.text));
    }

  if ((c->first[0] != '\0' || c->last[0] != '\0') &&
      detail->items_count < max)
    {
      item = &detail->items[detail->items_count++];
      strlcpy(item->label, _("Full name"), sizeof(item->label));
      item->which_value = PNUT_UI_ITEM_TEXT_TAG;
      snprintf(full, sizeof(full), "%s%s%s", c->first,
               c->first[0] != '\0' && c->last[0] != '\0' ? " " : "",
               c->last);
      phoneapp_cut(full, item->value.text, sizeof(item->value.text));
    }

  if (c->show_as[0] != '\0' && detail->items_count < max)
    {
      item = &detail->items[detail->items_count++];
      strlcpy(item->label, _("Show as"), sizeof(item->label));
      item->which_value = PNUT_UI_ITEM_TEXT_TAG;
      phoneapp_cut(c->show_as, item->value.text, sizeof(item->value.text));
    }

  /* No number: nothing to call.  With a node, the middle softkey is
   * Message (PH4b), off until Messages can open a conversation with a node
   * and this app can ask it to (#140); then a node's row opens it too, with
   * a chevron.
   */

  if (c->numbers_count > 0)
    {
      strlcpy(in->middle, _("Call"), sizeof(in->middle));
      phone_option(in, PHONEAPP_OPT_CALL, _("Call"), "c");
    }
  else
    {
      in->middle_off = true;
      if (c->nodes_count > 0)
        {
          strlcpy(in->middle, _("Message"), sizeof(in->middle));
        }
    }

  phone_option(in, PHONEAPP_OPT_EDIT, _("Edit contact"), "t");
  if (c->nodes_count > 0)
    {
      phone_option(in, PHONEAPP_OPT_KEY, _("Show whole key"), "k");
    }

  phone_option(in, PHONEAPP_OPT_FAVOURITE, c->favourite ?
               _("Remove from favourites") : _("Add to favourites"), "f");
  phone_option(in, PHONEAPP_OPT_DELETE, _("Delete contact"), "x");
}

void phoneapp_contact_input(FAR struct phoneapp_s *d,
                            FAR const pnut_ui_input_t *in)
{
  FAR const pnut_contacts_contact_t *c = &d->contact;
  FAR const struct phoneapp_row_s *row;
  uint32_t i;
  char name[sizeof(c->show_as)];

  if (d->screen == PHONEAPP_LIST)
    {
      row = phone_row_of(d, in->row);
      if (in->action == PNUT_UI_INPUT_ACTION_MIDDLE ||
          (in->action == PNUT_UI_INPUT_ACTION_OPTION_CHOSEN &&
           in->option == PHONEAPP_OPT_NEW))
        {
          phoneapp_edit_new(d, NULL, PHONEAPP_LIST);
        }
      else if (row == NULL)
        {
          return;
        }
      else if (in->action == PNUT_UI_INPUT_ACTION_ROW_OPENED)
        {
          phoneapp_contact_open(d, row->id, PHONEAPP_LIST);
        }
      else if (in->action == PNUT_UI_INPUT_ACTION_OPTION_CHOSEN)
        {
          d->focus_contact = row->id;
          switch (in->option)
            {
              case PHONEAPP_OPT_CALL:
                phoneapp_call(d, row->number);
                break;

              case PHONEAPP_OPT_EDIT:
                memset(&d->contact, 0, sizeof(d->contact));
                d->contact.id   = row->id;
                d->contact_from = PHONEAPP_LIST;
                phoneapp_contact_get(d, PHONEAPP_GET_EDIT);
                break;

              case PHONEAPP_OPT_DELETE:
                phone_ask_delete(d, row->id, row->name);
                break;

              default:
                break;
            }
        }

      return;
    }

  /* A contact's screen: E on a number calls it; Options */

  i = in->row >= PHONEAPP_ITEM_NUMBER ? in->row - PHONEAPP_ITEM_NUMBER :
      c->default_number;
  if (in->action == PNUT_UI_INPUT_ACTION_ROW_OPENED)
    {
      if (in->row >= PHONEAPP_ITEM_NUMBER && i < c->numbers_count)
        {
          phoneapp_call(d, c->numbers[i].number);
        }

      return;
    }

  if (in->action != PNUT_UI_INPUT_ACTION_OPTION_CHOSEN || c->id == 0)
    {
      return;
    }

  switch (in->option)
    {
      case PHONEAPP_OPT_CALL:
        if (i < c->numbers_count)
          {
            phoneapp_call(d, c->numbers[i].number);
          }

        break;

      case PHONEAPP_OPT_EDIT:
        phoneapp_edit_start(d);
        break;

      case PHONEAPP_OPT_KEY:
        if (c->nodes_count > 0)
          {
            phoneapp_go(d, PHONEAPP_KEY);
          }

        break;

      case PHONEAPP_OPT_FAVOURITE:
        phone_favourite(d);
        break;

      case PHONEAPP_OPT_DELETE:
        phoneapp_name(c, name, sizeof(name));
        phone_ask_delete(d, c->id, name);
        break;

      default:
        break;
    }
}

/* The owner confirmed: the contact deleted, its screen left */

void phoneapp_contact_confirmed(FAR struct phoneapp_s *d)
{
  pnut_contacts_delete_request_t in;

  memset(&in, 0, sizeof(in));
  in.id = d->subject;
  if (pnut_contacts_delete(&d->contacts, &in, PHONE_TIMEOUT, phone_deleted,
                           d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "not deleted");
      return;
    }

  /* Its screen left for the one it came from, read once it is deleted */

  if (d->screen == PHONEAPP_CONTACT)
    {
      d->screen = d->contact_from == PHONEAPP_RECENT ? PHONEAPP_RECENT :
                                                       PHONEAPP_LIST;
    }
}
