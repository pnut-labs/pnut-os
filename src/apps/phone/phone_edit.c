/****************************************************************************
 * pnut-os/src/apps/phone/phone_edit.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Edit and New contact (PH5, a Form of two pages; the mesh mockups' 4c and
 * 4d): the names, Show as, up to four LoRa nodes, up to four numbers
 * labelled by their kind, Add number, Add node, up to two email addresses,
 * Add email, Favourite.  A node, or Add node, opens a page of its own
 * (phone_node.c).  The contact Get gave is changed in place and Put whole,
 * so what Edit does not show (more numbers or addresses, an address past
 * 64 bytes) is kept.  Back is PH5's Done: changes are saved; Options'
 * Discard changes asks first.  New with nothing typed saves nothing, though
 * Add to contacts filled in the number.  Options on a number: Change kind
 * (a Choice sheet), Make default, Remove; on an address or a node, Remove.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include <pnut/log.h>
#include <pnut/msg.h>

#include "phoneapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define PHONE_TIMEOUT  5000
#define PHONE_KINDS    4          /* Mobile, Home, Work, Other */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR pnut_ui_form_row_t *phone_form_row(FAR pnut_ui_show_request_t *in,
                                              uint32_t id, int kind,
                                              FAR const char *label)
{
  FAR pnut_ui_form_row_t *r =
    &in->content.form.rows[in->content.form.rows_count++];

  r->id = id;
  r->kind = kind;
  strlcpy(r->label, label, sizeof(r->label));
  return r;
}

static void phone_form_text(FAR pnut_ui_show_request_t *in, uint32_t id,
                            FAR const char *label, FAR const char *text)
{
  FAR pnut_ui_form_row_t *r =
    phone_form_row(in, id, PNUT_UI_FORM_ROW_KIND_TEXT, label);

  r->which_value = PNUT_UI_FORM_ROW_TEXT_TAG;
  phoneapp_cut(text, r->value.text, sizeof(r->value.text));
}

static void phone_option(FAR pnut_ui_show_request_t *in, uint32_t id,
                         FAR const char *label, FAR const char *letter)
{
  FAR pnut_ui_option_t *o = &in->options[in->options_count++];

  o->id = id;
  strlcpy(o->label, label, sizeof(o->label));
  strlcpy(o->letter, letter, sizeof(o->letter));
}

/* A row that opens a LoRa node's page */

static void phone_form_node(FAR pnut_ui_show_request_t *in, uint32_t id,
                            FAR const char *label, FAR const char *text)
{
  FAR pnut_ui_form_row_t *r =
    phone_form_row(in, id, PNUT_UI_FORM_ROW_KIND_CHOICE, label);

  r->which_value = PNUT_UI_FORM_ROW_TEXT_TAG;
  strlcpy(r->value.text, text, sizeof(r->value.text));
}

/* A number's label: its kind, and which is called when it has others */

static void phone_number_label(FAR const pnut_contacts_contact_t *c, int i,
                               FAR char *out, size_t size)
{
  if (c->numbers_count > 1 && (uint32_t)i == c->default_number)
    {
      snprintf(out, size, _("%s \xc2\xb7 default"),
               phoneapp_kind(c->numbers[i].kind));
    }
  else
    {
      strlcpy(out, phoneapp_kind(c->numbers[i].kind), size);
    }
}

/* Whether a contact has anything to keep */

static bool phone_has_any(FAR const pnut_contacts_contact_t *c)
{
  return c->first[0] != '\0' || c->last[0] != '\0' ||
         c->show_as[0] != '\0' || c->numbers_count > 0 ||
         c->emails_count > 0 || c->nodes_count > 0;
}

/* Whether Edit has anything to save: a change, and for a new contact
 * something left in it.  A number New was given (Add to contacts) is no
 * change: Done with nothing typed saves nothing (contacts.md 6).
 */

static bool phone_to_save(FAR const struct phoneapp_s *d)
{
  return d->changed && (d->edit.id != 0 || phone_has_any(&d->edit));
}

/* Shown again: rows came or went, labels changed */

static void phone_reshow(FAR struct phoneapp_s *d, uint32_t focus)
{
  d->edit_focus = focus;
  if (d->screen == PHONEAPP_EDIT)
    {
      phoneapp_build_edit(d);
      phoneapp_show(d);
    }
}

/* A row put back as it was (a number with no digit, an address emptied
 * into nothing new)
 */

static void phone_restore(FAR struct phoneapp_s *d, uint32_t id,
                          FAR const char *label, FAR const char *text)
{
  FAR pnut_ui_form_row_t *r = &d->update.change.form_row;

  memset(&d->update, 0, sizeof(d->update));
  d->update.screen = PHONEAPP_EDIT;
  d->update.which_change = PNUT_UI_UPDATE_REQUEST_FORM_ROW_TAG;
  r->id = id;
  r->kind = PNUT_UI_FORM_ROW_KIND_TEXT;
  strlcpy(r->label, label, sizeof(r->label));
  r->which_value = PNUT_UI_FORM_ROW_TEXT_TAG;
  phoneapp_cut(text, r->value.text, sizeof(r->value.text));
  phoneapp_change(d);
}

static void phone_remove_number(FAR pnut_contacts_contact_t *c, int i)
{
  memmove(&c->numbers[i], &c->numbers[i + 1],
          (c->numbers_count - i - 1) * sizeof(c->numbers[0]));
  c->numbers_count--;
  if ((uint32_t)i < c->default_number)
    {
      c->default_number--;
    }
  else if ((uint32_t)i == c->default_number ||
           c->default_number >= c->numbers_count)
    {
      c->default_number = 0;
    }
}

static void phone_remove_email(FAR pnut_contacts_contact_t *c, int i)
{
  memmove(&c->emails[i], &c->emails[i + 1],
          (c->emails_count - i - 1) * sizeof(c->emails[0]));
  c->emails_count--;
}

/* A new number's kind: the first of Mobile, Home and Work it has not got,
 * else Other
 */

static int phone_new_kind(FAR const pnut_contacts_contact_t *c)
{
  int kind;
  int i;

  for (kind = PNUT_CONTACTS_NUMBER_KIND_MOBILE;
       kind <= PNUT_CONTACTS_NUMBER_KIND_WORK; kind++)
    {
      for (i = 0; i < c->numbers_count && c->numbers[i].kind != kind; i++)
        {
        }

      if (i == c->numbers_count)
        {
          return kind;
        }
    }

  return PNUT_CONTACTS_NUMBER_KIND_OTHER;
}

/* Leave Edit unsaved: the contact's screen, or for a new one the screen
 * it came from
 */

static void phone_edit_leave(FAR struct phoneapp_s *d)
{
  d->changed = false;
  d->putting = false;
  if (d->edit.id != 0)
    {
      phoneapp_go(d, PHONEAPP_CONTACT);
    }
  else
    {
      phoneapp_go(d, d->edit_from);
    }
}

/* Stopped while saving: its place (a new contact saved: its screen, by
 * the id Contacts gave), then the app leaves
 */

static void phone_stopped(FAR struct phoneapp_s *d)
{
  phoneapp_place(d);
  phoneapp_leave(d);
}

/* Saving failed: the Form shown again as typed, its title saying so
 * (which answers the Back that saved); stopped, the app leaves
 */

static void phone_not_saved(FAR struct phoneapp_s *d)
{
  d->putting = false;
  if (d->stopping)
    {
      phone_stopped(d);
      return;
    }

  if (d->screen != PHONEAPP_EDIT)
    {
      return;
    }

  phoneapp_build_edit(d);
  strlcpy(d->show.title, _("Couldn\xe2\x80\x99t save"),
          sizeof(d->show.title));
  phoneapp_show(d);
}

static void phone_put(FAR struct phoneapp_s *d);

static void phone_saved(FAR struct pnut_contacts_client_s *client,
                        int status, FAR const pnut_contacts_put_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct phoneapp_s *d = arg;

  if (status == PNUT_STATUS_OK && out != NULL)
    {
      d->putting = false;
      d->changed = false;
      pnut_log(&d->module, PNUT_LOG_INFO, "contact %" PRIu32 " saved",
               out->id);

      /* Its screen; a new one's goes back where New came from */

      if (d->edit.id == 0)
        {
          d->contact_from = d->edit_from == PHONEAPP_LIST ? PHONEAPP_LIST :
                                                            PHONEAPP_RECENT;
        }

      memset(&d->contact, 0, sizeof(d->contact));
      d->contact.id    = out->id;
      d->focus_contact = out->id;
      d->edit.id       = out->id;     /* Saved: never added twice */
      d->edit.revision = out->revision;
      if (d->stopping)
        {
          phone_stopped(d);
        }
      else if (d->screen == PHONEAPP_EDIT)
        {
          phoneapp_go(d, PHONEAPP_CONTACT);
        }

      return;
    }

  /* Changed elsewhere since Get (the shell, the system UI): its revision
   * read, and saved over it once
   */

  if (status != PNUT_STATUS_OK && err != NULL &&
      err->code == PNUT_CONTACTS_ERROR_CODE_CHANGED && !d->retried &&
      d->edit.id != 0)
    {
      d->retried = true;
      phoneapp_contact_get(d, PHONEAPP_GET_RETRY);
      return;
    }

  phoneapp_log(d, PNUT_LOG_WARNING, "save", status);
  phone_not_saved(d);
}

static void phone_put(FAR struct phoneapp_s *d)
{
  d->putting = true;
  if (pnut_contacts_put(&d->contacts, &d->edit, PHONE_TIMEOUT, phone_saved,
                        d) < 0)
    {
      phone_not_saved(d);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* A number's kind chosen on the Choice sheet */

void phoneapp_build_kind(FAR struct phoneapp_s *d, int i)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_choice_t *ch = &in->content.choice;
  int k;

  d->asking  = PHONEAPP_OPT_KIND;
  d->subject = i;
  memset(in, 0, sizeof(*in));
  in->screen = PHONEAPP_SHEET;
  in->sheet  = true;
  strlcpy(in->title, _("Kind"), sizeof(in->title));
  in->which_content = PNUT_UI_SHOW_REQUEST_CHOICE_TAG;
  for (k = 0; k < PHONE_KINDS; k++)
    {
      ch->items[k].id = k + 1;
      strlcpy(ch->items[k].title, phoneapp_kind(k),
              sizeof(ch->items[k].title));
    }

  ch->items_count = PHONE_KINDS;
  ch->chosen = d->edit.numbers[i].kind + 1;
}

void phoneapp_edit_new(FAR struct phoneapp_s *d, FAR const char *number,
                       uint8_t from)
{
  memset(&d->edit, 0, sizeof(d->edit));
  if (number != NULL && number[0] != '\0')
    {
      strlcpy(d->edit.numbers[0].number, number,
              sizeof(d->edit.numbers[0].number));
      d->edit.numbers[0].kind = PNUT_CONTACTS_NUMBER_KIND_MOBILE;
      d->edit.numbers_count = 1;
    }

  d->changed    = false;
  d->retried    = false;
  d->putting    = false;
  d->edit_from  = from;
  d->edit_focus = PHONEAPP_ROW_FIRST;
  phoneapp_go(d, PHONEAPP_EDIT);
}

void phoneapp_edit_start(FAR struct phoneapp_s *d)
{
  d->edit       = d->contact;
  d->changed    = false;
  d->retried    = false;
  d->putting    = false;
  d->edit_from  = PHONEAPP_CONTACT;
  d->edit_focus = PHONEAPP_ROW_FIRST;
  phoneapp_go(d, PHONEAPP_EDIT);
}

bool phoneapp_edit_changed(FAR struct phoneapp_s *d)
{
  return d->changed;
}

/* Stopped behind (another app warm, RFC 0008's Stop): Edit's changes (a
 * new one's: anything typed, not just the number it was given) saved as
 * Back saves them, the app leaving once they are, saved or not; true
 * while that Put is out.  Nothing to save: false, and the app leaves at
 * once.  A node's page over Edit goes as Cancel would have it go.
 */

bool phoneapp_edit_stop(FAR struct phoneapp_s *d)
{
  if ((d->screen != PHONEAPP_EDIT && d->screen != PHONEAPP_NODE) ||
      (!d->putting && !phone_to_save(d)))
    {
      return false;
    }

  d->stopping = true;
  if (!d->putting)
    {
      d->retried = false;
      phone_put(d);
    }

  return true;
}

void phoneapp_build_edit(FAR struct phoneapp_s *d)
{
  FAR const pnut_contacts_contact_t *c = &d->edit;
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_form_row_t *r;
  char label[sizeof(r->label)];
  char text[sizeof(r->value.text)];
  int i;

  memset(in, 0, sizeof(*in));
  in->screen = PHONEAPP_EDIT;
  strlcpy(in->title, c->id != 0 ? _("Edit contact") : _("New contact"),
          sizeof(in->title));
  in->which_content = PNUT_UI_SHOW_REQUEST_FORM_TAG;
  phone_form_text(in, PHONEAPP_ROW_FIRST, _("First name"), c->first);
  phone_form_text(in, PHONEAPP_ROW_LAST, _("Last name"), c->last);
  phone_form_text(in, PHONEAPP_ROW_SHOW_AS, _("Show as"), c->show_as);

  /* Its LoRa nodes, by their meshes (4c) */

  for (i = 0; i < c->nodes_count; i++)
    {
      phoneapp_node_label(c->nodes[i].mesh, label, sizeof(label));
      pnut_node_short(c->nodes[i].mesh, c->nodes[i].id, text,
                      sizeof(text));
      phone_form_node(in, PHONEAPP_ROW_NODE + i, label, text);
    }

  /* Page 2: more numbers, by their kinds, and addresses; no Add row at
   * this week's limits, nor for a node more than a contact holds
   */

  for (i = 0; i < c->numbers_count && i < PHONEAPP_EDIT_NUMBERS; i++)
    {
      phone_number_label(c, i, label, sizeof(label));
      phone_form_text(in, PHONEAPP_ROW_NUMBER + i, label,
                      c->numbers[i].number);
    }

  if (c->numbers_count < PHONEAPP_EDIT_NUMBERS)
    {
      phone_form_row(in, PHONEAPP_ROW_ADD_NUMBER,
                     PNUT_UI_FORM_ROW_KIND_TEXT, _("Add number"));
    }

  if (c->nodes_count < PHONEAPP_NODES)
    {
      snprintf(text, sizeof(text), _("%s \xc2\xb7 by key or link"),
               pnut_node_mesh(PNUT_NODE_MESHCORE));
      phone_form_node(in, PHONEAPP_ROW_ADD_NODE, _("Add node"), text);
    }

  for (i = 0; i < c->emails_count && i < PHONEAPP_EDIT_EMAILS; i++)
    {
      phone_form_text(in, PHONEAPP_ROW_EMAIL + i, _("Email"),
                      c->emails[i].address);
    }

  if (c->emails_count < PHONEAPP_EDIT_EMAILS)
    {
      phone_form_row(in, PHONEAPP_ROW_ADD_EMAIL, PNUT_UI_FORM_ROW_KIND_TEXT,
                     _("Add email"));
    }

  r = phone_form_row(in, PHONEAPP_ROW_FAVOURITE,
                     PNUT_UI_FORM_ROW_KIND_SWITCH, _("Favourite"));
  r->which_value = PNUT_UI_FORM_ROW_ON_TAG;
  r->value.on = c->favourite;

  for (i = 0; i < in->content.form.rows_count; i++)
    {
      if (in->content.form.rows[i].id == d->edit_focus)
        {
          in->focus = d->edit_focus;
        }
    }

  phone_option(in, PHONEAPP_OPT_KIND, _("Change kind"), "k");
  phone_option(in, PHONEAPP_OPT_DEFAULT, _("Make default"), "m");
  phone_option(in, PHONEAPP_OPT_REMOVE, _("Remove"), "x");
  phone_option(in, PHONEAPP_OPT_DISCARD, _("Discard changes"), "");
}

void phoneapp_edit_text(FAR struct phoneapp_s *d,
                        FAR const pnut_ui_text_t *t)
{
  FAR pnut_contacts_contact_t *c = &d->edit;
  char shown[PHONEAPP_TEXT];
  char label[sizeof(((FAR pnut_ui_form_row_t *)0)->label)];
  char digits[sizeof(c->numbers[0].number)];
  FAR char *field = NULL;
  size_t size = 0;
  int kind;
  int i;

  d->edit_focus = t->row;
  switch (t->row)
    {
      case PHONEAPP_ROW_FIRST:
        field = c->first;
        size  = sizeof(c->first);
        break;

      case PHONEAPP_ROW_LAST:
        field = c->last;
        size  = sizeof(c->last);
        break;

      case PHONEAPP_ROW_SHOW_AS:
        field = c->show_as;
        size  = sizeof(c->show_as);
        break;

      case PHONEAPP_ROW_ADD_NUMBER:
        if (t->text[0] == '\0' ||
            c->numbers_count >= sizeof(c->numbers) / sizeof(c->numbers[0]))
          {
            return;
          }

        if (phoneapp_dialable(t->text, digits, sizeof(digits)) == 0)
          {
            phone_restore(d, t->row, _("Add number"), "");
            return;
          }

        kind = phone_new_kind(c);
        i = c->numbers_count++;
        memset(&c->numbers[i], 0, sizeof(c->numbers[i]));
        strlcpy(c->numbers[i].number, t->text, sizeof(c->numbers[i].number));
        c->numbers[i].kind = kind;
        d->changed = true;
        phone_reshow(d, PHONEAPP_ROW_NUMBER + i);
        return;

      case PHONEAPP_ROW_ADD_EMAIL:
        if (t->text[0] == '\0' ||
            c->emails_count >= sizeof(c->emails) / sizeof(c->emails[0]))
          {
            return;
          }

        i = c->emails_count++;
        memset(&c->emails[i], 0, sizeof(c->emails[i]));
        strlcpy(c->emails[i].address, t->text, sizeof(c->emails[i].address));
        d->changed = true;
        phone_reshow(d, PHONEAPP_ROW_EMAIL + i);
        return;

      default:
        break;
    }

  if (field != NULL)
    {
      if (strcmp(field, t->text) != 0)
        {
          strlcpy(field, t->text, size);
          d->changed = true;
        }

      return;
    }

  /* A number: emptied, removed; with no digit, put back as it was */

  i = t->row - PHONEAPP_ROW_NUMBER;
  if (t->row >= PHONEAPP_ROW_NUMBER &&
      t->row < PHONEAPP_ROW_NUMBER + PHONEAPP_EDIT_NUMBERS &&
      i < c->numbers_count)
    {
      if (t->text[0] == '\0')
        {
          phone_remove_number(c, i);
          d->changed = true;
          phone_reshow(d, PHONEAPP_ROW_FIRST);
        }
      else if (phoneapp_dialable(t->text, digits, sizeof(digits)) == 0)
        {
          phone_number_label(c, i, label, sizeof(label));
          phone_restore(d, t->row, label, c->numbers[i].number);
        }
      else if (strcmp(c->numbers[i].number, t->text) != 0)
        {
          strlcpy(c->numbers[i].number, t->text,
                  sizeof(c->numbers[i].number));
          d->changed = true;
        }

      return;
    }

  /* An address: emptied, removed; as it was shown (cut at 64 bytes),
   * kept whole
   */

  i = t->row - PHONEAPP_ROW_EMAIL;
  if (t->row >= PHONEAPP_ROW_EMAIL &&
      t->row < PHONEAPP_ROW_EMAIL + PHONEAPP_EDIT_EMAILS &&
      i < c->emails_count)
    {
      phoneapp_cut(c->emails[i].address, shown, sizeof(shown));
      if (t->text[0] == '\0')
        {
          phone_remove_email(c, i);
          d->changed = true;
          phone_reshow(d, PHONEAPP_ROW_FIRST);
        }
      else if (strcmp(shown, t->text) != 0)
        {
          strlcpy(c->emails[i].address, t->text,
                  sizeof(c->emails[i].address));
          d->changed = true;
        }
    }
}

void phoneapp_edit_input(FAR struct phoneapp_s *d,
                         FAR const pnut_ui_input_t *in)
{
  FAR pnut_contacts_contact_t *c = &d->edit;
  int number = (int)in->row - PHONEAPP_ROW_NUMBER;
  int email = (int)in->row - PHONEAPP_ROW_EMAIL;
  int node = (int)in->row - PHONEAPP_ROW_NODE;
  bool on_number = number >= 0 && number < PHONEAPP_EDIT_NUMBERS &&
                   number < c->numbers_count;
  bool on_email = email >= 0 && email < PHONEAPP_EDIT_EMAILS &&
                  email < c->emails_count;
  bool on_node = node >= 0 && node < c->nodes_count;

  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_ROW_OPENED:
        if (on_node || (in->row == PHONEAPP_ROW_ADD_NODE &&
                        c->nodes_count < PHONEAPP_NODES))
          {
            d->edit_focus = in->row;
            phoneapp_node_open(d, on_node ? node : c->nodes_count);
          }

        break;

      case PNUT_UI_INPUT_ACTION_VALUE_CHANGED:
        if (in->row == PHONEAPP_ROW_FAVOURITE &&
            in->which_value == PNUT_UI_INPUT_ON_TAG)
          {
            c->favourite = in->value.on;
            d->changed = true;
            d->edit_focus = in->row;
          }

        break;

      case PNUT_UI_INPUT_ACTION_CHOICE_MADE:
        if (d->subject < c->numbers_count && in->row >= 1 &&
            in->row <= PHONE_KINDS)
          {
            c->numbers[d->subject].kind = in->row - 1;
            d->changed = true;
            phone_reshow(d, PHONEAPP_ROW_NUMBER + d->subject);
          }

        break;

      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
        switch (in->option)
          {
            case PHONEAPP_OPT_KIND:
              if (on_number)
                {
                  phoneapp_build_kind(d, number);
                  phoneapp_show(d);
                }

              break;

            case PHONEAPP_OPT_DEFAULT:
              if (on_number && (uint32_t)number != c->default_number)
                {
                  c->default_number = number;
                  d->changed = true;
                  phone_reshow(d, in->row);
                }

              break;

            case PHONEAPP_OPT_REMOVE:
              if (on_number)
                {
                  phone_remove_number(c, number);
                }
              else if (on_email)
                {
                  phone_remove_email(c, email);
                }
              else if (on_node)
                {
                  phoneapp_node_remove(c, node);
                }

              if (on_number || on_email || on_node)
                {
                  d->changed = true;
                  phone_reshow(d, PHONEAPP_ROW_FIRST);
                }

              break;

            case PHONEAPP_OPT_DISCARD:
              if (d->changed)
                {
                  phoneapp_confirm(d, PHONEAPP_OPT_DISCARD, 0,
                                   _("Discard your changes?"), "",
                                   _("Discard"));
                }
              else
                {
                  phone_edit_leave(d);
                }

              break;

            default:
              break;
          }

        break;

      default:
        break;
    }
}

/* Back, PH5's Done: saved if anything changed (a new one: if it has
 * anything left), then the contact's screen
 */

void phoneapp_edit_done(FAR struct phoneapp_s *d)
{
  if (d->putting)
    {
      return;                     /* Answered as the Put is */
    }

  if (!phone_to_save(d))
    {
      phone_edit_leave(d);
      return;
    }

  d->retried = false;
  phone_put(d);
}

void phoneapp_edit_confirmed(FAR struct phoneapp_s *d)
{
  if (d->screen == PHONEAPP_EDIT)
    {
      phone_edit_leave(d);
    }
}

/* The contact read again after CHANGED: saved over, with its revision */

void phoneapp_edit_got(FAR struct phoneapp_s *d,
                       FAR const pnut_contacts_contact_t *c)
{
  if (c == NULL || !d->putting)
    {
      phone_not_saved(d);
      return;
    }

  d->edit.revision = c->revision;
  phone_put(d);
}
