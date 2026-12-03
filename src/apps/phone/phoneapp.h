/****************************************************************************
 * pnut-os/src/apps/phone/phoneapp.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_PHONE_PHONEAPP_H
#define __PNUT_OS_APPS_PHONE_PHONEAPP_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include <pnut/language.h>
#include <pnut/module.h>
#include <pnut/tz.h>

#include "pnut/contacts.pnut.h"
#include "pnut/contacts.topics.h"
#include "pnut/telephony.pnut.h"
#include "pnut/time.topics.h"
#include "pnut/ui.pnut.h"

#ifdef CONFIG_LIBC_LOCALE_GETTEXT   /* The configuration: pnut/module.h's */
#  include <libintl.h>
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The app's id (its service's name), and the services it uses: the
 * system UI, Contacts (RFC 0038), Telephony (RFC 0030) for a call
 */

#define PHONEAPP_ID         "org.pnut.phone"
#define PHONEAPP_UI         "ui"
#define PHONEAPP_CONTACTS   "contacts"
#define PHONEAPP_TELEPHONY  "telephony"

/* Its strings, English, translated in its own domain, its id (RFC 0037);
 * without gettext (the tests), the English
 */

#ifdef CONFIG_LIBC_LOCALE_GETTEXT
#  define _(s)          gettext(s)
#else
#  define _(s)          (s)
#endif

#define NG_(s, p, n)    pnut_language_ngettext(s, p, n)

/* Its views, as the Menu's tiles name them in Welcome: the Phone tile's
 * "dial" (Dial comes with P4: Recent until then), the Contacts tile's
 * "contacts"
 */

#define PHONEAPP_VIEW_RECENT    1
#define PHONEAPP_VIEW_CONTACTS  2

/* Its screens' ids */

#define PHONEAPP_LIST     1       /* Contacts: a List, or Empty */
#define PHONEAPP_CONTACT  2       /* A contact: Detail */
#define PHONEAPP_EDIT     3       /* Edit or New contact: a Form */
#define PHONEAPP_RECENT   4       /* Recent: a List, or Empty */
#define PHONEAPP_NUMBER   5       /* A number not in contacts: Detail */
#define PHONEAPP_SHEET    6       /* A Confirm or a Choice over any */

/* Options' ids */

#define PHONEAPP_OPT_NEW        1   /* New contact */
#define PHONEAPP_OPT_CALL       2   /* Call (back) */
#define PHONEAPP_OPT_EDIT       3   /* Edit contact */
#define PHONEAPP_OPT_FAVOURITE  4   /* A favourite, or no longer */
#define PHONEAPP_OPT_DELETE     5   /* Delete contact (Confirm) */
#define PHONEAPP_OPT_RECENT     6   /* The view: Recent */
#define PHONEAPP_OPT_CONTACTS   7   /* The view: Contacts */
#define PHONEAPP_OPT_OPEN       8   /* Recent: the contact or the number */
#define PHONEAPP_OPT_FORGET     9   /* Remove from Recent */
#define PHONEAPP_OPT_CLEAR      10  /* Recent: Clear all (Confirm) */
#define PHONEAPP_OPT_ADD        11  /* Add to contacts */
#define PHONEAPP_OPT_KIND       12  /* Edit: a number's kind (Choice) */
#define PHONEAPP_OPT_DEFAULT    13  /* Edit: the number called */
#define PHONEAPP_OPT_REMOVE     14  /* Edit: a number or an address */
#define PHONEAPP_OPT_DISCARD    15  /* Edit: Discard changes (Confirm) */

/* Edit's rows: the names, each number and email address by its index,
 * the rows that add one, Favourite
 */

#define PHONEAPP_ROW_FIRST       1
#define PHONEAPP_ROW_LAST        2
#define PHONEAPP_ROW_SHOW_AS     3
#define PHONEAPP_ROW_NUMBER      10
#define PHONEAPP_ROW_ADD_NUMBER  20
#define PHONEAPP_ROW_EMAIL       30
#define PHONEAPP_ROW_ADD_EMAIL   40
#define PHONEAPP_ROW_FAVOURITE   50

/* A contact's items that take the focus: its numbers, by index */

#define PHONEAPP_ITEM_NUMBER     100

/* A number's screen: its own item */

#define PHONEAPP_ITEM_DIAL       1

/* Limits: contacts in the list (Contacts keeps 1000), calls in Recent; a
 * page of rows to the system UI; what Edit shows this week (contacts.md:
 * 4 numbers and 2 addresses; the others are kept as they are); the calls
 * on a number's screen
 */

#define PHONEAPP_CONTACTS_MAX   1000
#define PHONEAPP_CALLS_MAX      200
#define PHONEAPP_ROWS           20
#define PHONEAPP_EDIT_NUMBERS   4
#define PHONEAPP_EDIT_EMAILS    2
#define PHONEAPP_NUMBER_CALLS   5

/* A text as a Form's row or a Detail's item holds it: 64 bytes */

#define PHONEAPP_TEXT           65

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A contact in the list, as List gave it */

struct phoneapp_row_s
{
  uint32_t id;
  bool favourite;
  char name[sizeof(((FAR pnut_contacts_row_t *)0)->name)];
  char number[sizeof(((FAR pnut_contacts_row_t *)0)->number)];
};

/* What a Get is for */

enum phoneapp_get_e
{
  PHONEAPP_GET_NONE = 0,
  PHONEAPP_GET_SHOW,              /* The contact's screen */
  PHONEAPP_GET_EDIT,              /* Edit, from its screen */
  PHONEAPP_GET_RETRY              /* Its revision, to Put again */
};

/* The app: its connections, the screen shown and where it goes back to,
 * what it has read, the request being made (large, so in this state,
 * which main() takes from the heap)
 */

struct phoneapp_s
{
  struct pnut_module_s module;    /* First */
  struct pnut_ui_client_s ui;
  struct pnut_contacts_client_s contacts;
  struct pnut_telephony_client_s tel;
  struct pnut_contacts_change_reader_s changes;
  struct pnut_time_change_reader_s time;
  bool ui_open;
  bool contacts_open;
  bool changes_open;
  bool time_open;
  bool seen;                      /* The contacts topic read once: */
  uint32_t seen_contacts;         /* its counts then */
  uint32_t seen_calls;
  bool welcomed;                  /* Welcome came: the first screen owed */
  bool hidden;                    /* Behind: nothing read again until
                                   * Shown */
  bool leaving;
  uint16_t stream;
  int ret;                        /* The program's exit */

  /* The view, and the screen on top (0: none yet, or a Show owed); a
   * contact's screen goes back to the one it came from, Edit to its own
   */

  uint8_t view;
  uint8_t screen;
  uint8_t contact_from;
  uint8_t edit_from;

  /* What Welcome said: started again, its token, which the first screen
   * takes once Contacts is there
   */

  bool resumed;
  pnut_ui_welcome_token_t token;

  /* The contacts' list, read whole, and the one to focus */

  struct phoneapp_row_s rows[PHONEAPP_CONTACTS_MAX];
  uint16_t nrows;
  uint32_t count;                 /* As List said: the contacts in all */
  bool listing;                   /* Pages being read */
  bool list_again;                /* ... and read again once done */
  bool list_failed;
  uint32_t focus_contact;

  /* The contact open (Get's, whole), and what the Get out is for */

  pnut_contacts_contact_t contact;
  uint8_t getting;                /* enum phoneapp_get_e */

  /* Edit or New: the contact as Get gave it, changed in place (Put takes
   * a contact whole: what Edit does not show is kept); whether it changed;
   * the row to focus when it is shown again
   */

  pnut_contacts_contact_t edit;
  bool changed;
  bool putting;
  bool retried;                   /* Put again once after CHANGED */
  bool stopping;                  /* Stopped: leaves once the Put is done */
  uint32_t edit_focus;

  /* Recent: the calls, newest first, and the one to focus */

  pnut_contacts_call_t calls[PHONEAPP_CALLS_MAX];
  uint16_t ncalls;
  bool reading;                   /* Pages being read */
  bool read_again;
  bool read_failed;
  uint32_t focus_call;

  /* A number's screen: the number (empty: hidden), the call it was
   * opened from, its last calls
   */

  char number[sizeof(((FAR pnut_contacts_call_t *)0)->number)];
  uint32_t number_call;
  pnut_contacts_call_t number_calls[PHONEAPP_NUMBER_CALLS];
  uint8_t nnumber_calls;
  bool number_reading;

  /* What the sheet open asks about: an option's id (0: none), a number's
   * index for a kind
   */

  uint32_t asking;
  uint32_t subject;

  /* A call asked of Telephony: one at a time */

  bool dialing;

  /* The owner's zone, from the time topic, for a number's calls; the
   * clock (NULL: time(), the tests' own otherwise)
   */

  struct pnut_tz_s tz;
  CODE time_t (*now)(void);

  pnut_ui_show_request_t show;
  pnut_ui_update_request_t update;
  pnut_ui_rows_request_t page;
  pnut_ui_resume_request_t resume;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The app's module, to add to a loop: it connects to the system UI and
 * Contacts, opens, and shows the view a tile named, or the place it was
 * in, or Recent on a missed call
 */

void phoneapp_init(FAR struct phoneapp_s *d);

/* Words (phone_words.c): a name's initials, two letters, by character
 * ("Ada Example" AE, "Mama" MA), empty for a number; a number grouped in
 * threes from its end, a country code first ("+48 221 234 567"), one
 * with spaces or other marks as it is; a number as Telephony dials it
 * (digits, '*', '#', a '+' first), empty for none; a number's kind's name;
 * a call as Recent says it ("Missed", "Outgoing · 4 min"); a time as a
 * number's screen says it ("12:41" today, "22.09 12:41", "22.09.2025");
 * the name a contact shows (Show as, else the first and last names, else
 * its default number or first address)
 */

size_t phoneapp_initials(FAR const char *name, FAR char *out, size_t size);
size_t phoneapp_group(FAR const char *number, FAR char *out, size_t size);
size_t phoneapp_dialable(FAR const char *number, FAR char *out,
                         size_t size);
FAR const char *phoneapp_kind(int kind);
size_t phoneapp_describe(FAR const pnut_contacts_call_t *call,
                         FAR char *out, size_t size);
size_t phoneapp_stamp(FAR const struct pnut_tz_s *tz, time_t now,
                      time_t at, FAR char *out, size_t size);
size_t phoneapp_name(FAR const pnut_contacts_contact_t *c, FAR char *out,
                     size_t size);
size_t phoneapp_cut(FAR const char *text, FAR char *out, size_t size);

/* The screens, each built into d->show from what is read (so that the
 * screens' tests draw them as the app sends them): the contacts' list,
 * a contact's screen (d->contact), Edit (d->edit), Recent, a number's
 * screen (d->number, d->number_calls), at the time now; a Confirm sheet,
 * and the Choice of a number's kind (Edit's number of that index)
 */

void phoneapp_build_list(FAR struct phoneapp_s *d);
void phoneapp_build_contact(FAR struct phoneapp_s *d);
void phoneapp_build_edit(FAR struct phoneapp_s *d);
void phoneapp_build_recent(FAR struct phoneapp_s *d);
void phoneapp_build_number(FAR struct phoneapp_s *d, time_t now);
void phoneapp_build_confirm(FAR struct phoneapp_s *d, uint32_t option,
                            uint32_t subject, FAR const char *question,
                            FAR const char *detail,
                            FAR const char *confirm);
void phoneapp_build_kind(FAR struct phoneapp_s *d, int number);

/* Between the app's files (phoneapp.c, phone_contacts.c, phone_edit.c,
 * phone_recent.c): sending a Show, an Update, a page of rows; a Confirm
 * or a Choice sheet; the place for the system UI to keep; a call; going
 * to a screen; leaving; each part's own work
 */

void phoneapp_show(FAR struct phoneapp_s *d);
void phoneapp_change(FAR struct phoneapp_s *d);
void phoneapp_rows(FAR struct phoneapp_s *d);
void phoneapp_confirm(FAR struct phoneapp_s *d, uint32_t option,
                      uint32_t subject, FAR const char *question,
                      FAR const char *detail, FAR const char *confirm);
void phoneapp_place(FAR struct phoneapp_s *d);
void phoneapp_call(FAR struct phoneapp_s *d, FAR const char *number);
void phoneapp_go(FAR struct phoneapp_s *d, uint8_t screen);
void phoneapp_leave(FAR struct phoneapp_s *d);
void phoneapp_log(FAR struct phoneapp_s *d, int level,
                  FAR const char *what, int status);

void phoneapp_list_load(FAR struct phoneapp_s *d);
void phoneapp_list_rows(FAR struct phoneapp_s *d, uint32_t first);
void phoneapp_contact_open(FAR struct phoneapp_s *d, uint32_t id,
                           uint8_t from);
void phoneapp_contact_get(FAR struct phoneapp_s *d, uint8_t why);
void phoneapp_contact_input(FAR struct phoneapp_s *d,
                            FAR const pnut_ui_input_t *in);
void phoneapp_contact_confirmed(FAR struct phoneapp_s *d);

void phoneapp_edit_new(FAR struct phoneapp_s *d, FAR const char *number,
                       uint8_t from);
void phoneapp_edit_start(FAR struct phoneapp_s *d);
void phoneapp_edit_input(FAR struct phoneapp_s *d,
                         FAR const pnut_ui_input_t *in);
void phoneapp_edit_text(FAR struct phoneapp_s *d,
                        FAR const pnut_ui_text_t *t);
void phoneapp_edit_done(FAR struct phoneapp_s *d);
void phoneapp_edit_confirmed(FAR struct phoneapp_s *d);
void phoneapp_edit_got(FAR struct phoneapp_s *d,
                       FAR const pnut_contacts_contact_t *c);
bool phoneapp_edit_changed(FAR struct phoneapp_s *d);
bool phoneapp_edit_stop(FAR struct phoneapp_s *d);

void phoneapp_recent_load(FAR struct phoneapp_s *d);
void phoneapp_recent_rows(FAR struct phoneapp_s *d, uint32_t first);
void phoneapp_recent_input(FAR struct phoneapp_s *d,
                           FAR const pnut_ui_input_t *in);
void phoneapp_recent_confirmed(FAR struct phoneapp_s *d);
void phoneapp_number_open(FAR struct phoneapp_s *d,
                          FAR const pnut_contacts_call_t *call);
void phoneapp_number_load(FAR struct phoneapp_s *d);

#endif /* __PNUT_OS_APPS_PHONE_PHONEAPP_H */
