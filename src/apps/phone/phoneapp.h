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
#include <pnut/node.h>
#include <pnut/tz.h>

#include "pnut/contacts.pnut.h"
#include "pnut/contacts.topics.h"
#include "pnut/telephony.pnut.h"
#include "pnut/telephony.topics.h"
#include "pnut/time.topics.h"
#include "pnut/ui.pnut.h"

#include "edtext.h"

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
 * "dial", the Contacts tile's "contacts" (and "recent"); their ids in the
 * header's view menu (U-V)
 */

#define PHONEAPP_VIEW_RECENT    1
#define PHONEAPP_VIEW_CONTACTS  2
#define PHONEAPP_VIEW_DIAL      3

/* Its screens' ids */

#define PHONEAPP_LIST     1       /* Contacts: a List, or Empty */
#define PHONEAPP_CONTACT  2       /* A contact: Detail */
#define PHONEAPP_EDIT     3       /* Edit or New contact: a Form */
#define PHONEAPP_RECENT   4       /* Recent: a List, or Empty */
#define PHONEAPP_NUMBER   5       /* A number not in contacts: Detail */
#define PHONEAPP_SHEET    6       /* A Confirm or a Choice over any */
#define PHONEAPP_DIAL     7       /* Dial: a Readout (PH1) */
#define PHONEAPP_NODE     8       /* Edit's LoRa node: an Editor */
#define PHONEAPP_KEY      9       /* A contact's whole keys: an Editor,
                                   * read-only */

/* Options' ids */

#define PHONEAPP_OPT_NEW        1   /* New contact */
#define PHONEAPP_OPT_CALL       2   /* Call (back) */
#define PHONEAPP_OPT_EDIT       3   /* Edit contact */
#define PHONEAPP_OPT_FAVOURITE  4   /* A favourite, or no longer */
#define PHONEAPP_OPT_DELETE     5   /* Delete contact (Confirm) */
#define PHONEAPP_OPT_OPEN       8   /* Recent: the contact or the number */
#define PHONEAPP_OPT_FORGET     9   /* Remove from Recent */
#define PHONEAPP_OPT_CLEAR      10  /* Recent: Clear all (Confirm) */
#define PHONEAPP_OPT_ADD        11  /* Add to contacts */
#define PHONEAPP_OPT_KIND       12  /* Edit: a number's kind (Choice) */
#define PHONEAPP_OPT_DEFAULT    13  /* Edit: the number called */
#define PHONEAPP_OPT_REMOVE     14  /* Edit: a number or an address */
#define PHONEAPP_OPT_DISCARD    15  /* Edit: Discard changes (Confirm) */
#define PHONEAPP_OPT_EMERGENCY  16  /* An emergency number (Confirm) */
#define PHONEAPP_OPT_KEY        17  /* A contact's LoRa nodes' whole keys */

/* Edit's rows: the names, each number, email address and LoRa node by its
 * index, the rows that add one, Favourite
 */

#define PHONEAPP_ROW_FIRST       1
#define PHONEAPP_ROW_LAST        2
#define PHONEAPP_ROW_SHOW_AS     3
#define PHONEAPP_ROW_NUMBER      10
#define PHONEAPP_ROW_ADD_NUMBER  20
#define PHONEAPP_ROW_EMAIL       30
#define PHONEAPP_ROW_ADD_EMAIL   40
#define PHONEAPP_ROW_FAVOURITE   50
#define PHONEAPP_ROW_NODE        60
#define PHONEAPP_ROW_ADD_NODE    70

/* A contact's items that take the focus: its numbers, by index */

#define PHONEAPP_ITEM_NUMBER     100

/* A number's screen: its own item */

#define PHONEAPP_ITEM_DIAL       1

/* Dial's rows: the Call row; a contact's, its id and this */

#define PHONEAPP_ROW_CALL        1
#define PHONEAPP_ROW_CONTACT     1

/* Limits: contacts in the list (Contacts keeps 1000), calls in Recent; a
 * page of rows to the system UI; what Edit shows this week (contacts.md:
 * 4 numbers and 2 addresses; the others are kept as they are) and every
 * LoRa node a contact can have; the calls on a number's screen
 */

#define PHONEAPP_CONTACTS_MAX   1000
#define PHONEAPP_CALLS_MAX      200
#define PHONEAPP_ROWS           20
#define PHONEAPP_EDIT_NUMBERS   4
#define PHONEAPP_EDIT_EMAILS    2
#define PHONEAPP_NODES \
  ((int)(sizeof(((FAR pnut_contacts_contact_t *)0)->nodes) / \
         sizeof(((FAR pnut_contacts_contact_t *)0)->nodes[0])))
#define PHONEAPP_NUMBER_CALLS   5

/* Dial: the characters typed (phone.md: 32 bytes), its rows (the Call row
 * and three contacts, a Readout's four), how long an emergency number
 * waits for the call under way to end once hung up
 */

#define PHONEAPP_DIAL_MAX       32
#define PHONEAPP_DIAL_ROWS      4
#define PHONEAPP_HANG_UP_MS     10000

/* A text as a Form's row or a Detail's item holds it: 64 bytes */

#define PHONEAPP_TEXT           65

/* A node's key as it is typed, or a link with one, whose name another
 * phone's owner chose; or a contact's keys, whole, each under its mesh
 */

#define PHONEAPP_NODE_TEXT      513

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A contact in the list, as List gave it */

struct phoneapp_row_s
{
  uint32_t id;
  bool favourite;
  uint8_t nodes;                  /* How many LoRa nodes it has */
  char name[sizeof(((FAR pnut_contacts_row_t *)0)->name)];
  char number[sizeof(((FAR pnut_contacts_row_t *)0)->number)];
};

/* A row of Dial, as last sent: its id, the number it calls */

struct phoneapp_dial_row_s
{
  uint32_t id;
  char number[sizeof(((FAR pnut_telephony_dial_request_t *)0)->number)];
};

/* An emergency number (choice 2B, phone.md): dialled once Enter is held
 * in Dial, or asked first from a row (a Confirm); while a call is under
 * way (IN_CALL), that call hung up and its end waited for, then dialled
 * again, once
 */

enum phoneapp_emergency_e
{
  PHONEAPP_EMERGENCY_NONE = 0,
  PHONEAPP_EMERGENCY_ASKED,       /* A row's Confirm open */
  PHONEAPP_EMERGENCY_DIALING,     /* Dial asked */
  PHONEAPP_EMERGENCY_HANGING_UP,  /* The call under way being ended */
  PHONEAPP_EMERGENCY_AGAIN        /* Dial asked again, the last time */
};

/* Why an emergency number's call was not placed, as Dial's Call row says
 * it: the state Telephony's topic tells, else these
 */

enum phoneapp_refused_e
{
  PHONEAPP_REFUSED_NONE = 0,
  PHONEAPP_REFUSED_IN_CALL,       /* Another call still under way */
  PHONEAPP_REFUSED_OTHER          /* Telephony busy, or no answer */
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

  /* The event being handled was made by a person's own key or tap (its
   * by_hand, RFC 0037): set while phoneapp_event() handles it, false
   * otherwise, so that no call is placed on the developer shell's keys,
   * nor with no event in hand
   */

  bool by_hand;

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

  /* Edit's LoRa node: the index of the one changed, or the count to add
   * one; its key as typed (or a contact's keys, on their own screen), the
   * cursor in it, a buffer it is read back into; the line under it and
   * whether Next is on, as last sent; an Editor owed while another's text
   * is still written down
   */

  struct edtext_s ed;
  int node;
  char node_text[PHONEAPP_NODE_TEXT];
  char node_up[PHONEAPP_NODE_TEXT];
  uint32_t node_cursor;
  char node_line[sizeof(((FAR pnut_ui_editor_t *)0)->line)];
  bool node_whole;
  bool text_owed;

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

  /* Dial: the number as typed (the last echo, or the one submitted), the
   * rows last sent; the contacts that match it (MatchPart: one out at a
   * time, for the number it was asked for; asked again once answered if
   * the line moved)
   */

  char dial[PHONEAPP_DIAL_MAX + 1];
  struct phoneapp_dial_row_s dial_rows[PHONEAPP_DIAL_ROWS];
  uint8_t ndial_rows;
  struct phoneapp_row_s matches[PHONEAPP_DIAL_ROWS - 1];
  uint8_t nmatches;
  char matching[PHONEAPP_DIAL_MAX + 1];
  bool match_out;

  /* Telephony's state (its topic), for Dial's "can't call"; the call
   * under way or the last one (the call topic)
   */

  struct pnut_telephony_info_reader_s info;
  bool info_open;
  bool info_known;
  pnut_telephony_info_t tel_info;
  struct pnut_telephony_call_reader_s call;
  bool call_open;
  uint32_t call_id;
  uint8_t call_state;

  /* An emergency number being called (enum phoneapp_emergency_e), the
   * call it hung up, the wait for that call's end; its last call not
   * placed (enum phoneapp_refused_e), told on Dial while the line holds
   * that number
   */

  uint8_t emergency;
  char emergency_number[PHONEAPP_DIAL_MAX + 1];
  uint32_t emergency_call;
  FAR struct pnut_timer_s *emergency_timer;
  uint32_t hang_up_ms;            /* The wait: PHONEAPP_HANG_UP_MS */
  uint8_t refused;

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
 * its default number, its first address or its first node's id, short)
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
 * a contact's screen (d->contact), Edit (d->edit), Edit's LoRa node and a
 * contact's whole keys (their text apart, in d->node_text), Recent, a
 * number's screen (d->number, d->number_calls), at the time now; a Confirm
 * sheet, and the Choice of a number's kind (Edit's number of that index)
 */

void phoneapp_build_list(FAR struct phoneapp_s *d);
void phoneapp_build_contact(FAR struct phoneapp_s *d);
void phoneapp_build_edit(FAR struct phoneapp_s *d);
void phoneapp_build_node(FAR struct phoneapp_s *d);
void phoneapp_build_key(FAR struct phoneapp_s *d);
void phoneapp_build_recent(FAR struct phoneapp_s *d);
void phoneapp_build_number(FAR struct phoneapp_s *d, time_t now);
void phoneapp_build_confirm(FAR struct phoneapp_s *d, uint32_t option,
                            uint32_t subject, FAR const char *question,
                            FAR const char *detail,
                            FAR const char *confirm);
void phoneapp_build_kind(FAR struct phoneapp_s *d, int number);

/* Dial (phone_dial.c): its screen, built into d->show (PH1), and its
 * Readout alone, for an Update; why a call cannot be made now (Dial's
 * Call row says it), NULL when it can; whether Telephony told the modem
 * not on, when it places no call, an emergency number's either; whether
 * a number, as dialled, is an emergency number (112, 911)
 */

void phoneapp_build_dial(FAR struct phoneapp_s *d);
void phoneapp_dial_readout(FAR struct phoneapp_s *d,
                           FAR pnut_ui_readout_t *r);
FAR const char *phoneapp_cant_call(FAR struct phoneapp_s *d);
bool phoneapp_modem_off(FAR struct phoneapp_s *d);
bool phoneapp_emergency_number(FAR const char *dialable);

/* Between the app's files (phoneapp.c, phone_contacts.c, phone_edit.c,
 * phone_node.c, phone_recent.c): sending a Show, an Update, a page of
 * rows; the header's views, on a view's first screen; a Confirm or a
 * Choice sheet; the place for the system UI to keep; a call from a
 * row (an emergency number's asked first, phone_dial.c); dialling; going
 * to a screen; leaving; each part's own work
 */

void phoneapp_show(FAR struct phoneapp_s *d);
void phoneapp_change(FAR struct phoneapp_s *d);
void phoneapp_views(FAR struct phoneapp_s *d,
                    FAR pnut_ui_show_request_t *in);
void phoneapp_rows(FAR struct phoneapp_s *d);
void phoneapp_confirm(FAR struct phoneapp_s *d, uint32_t option,
                      uint32_t subject, FAR const char *question,
                      FAR const char *detail, FAR const char *confirm);
void phoneapp_place(FAR struct phoneapp_s *d);
void phoneapp_call(FAR struct phoneapp_s *d, FAR const char *number);
void phoneapp_dial(FAR struct phoneapp_s *d, FAR const char *dialable);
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

/* LoRa nodes (phone_node.c): the Editor's side, once; a node's label by its
 * mesh ("MeshCore node", "LoRa node" for a mesh not known); one taken off a
 * contact; Edit's page for the node of an index, or past them for a new
 * one; its text sent up; either Editor shown
 */

void phoneapp_node_init(FAR struct phoneapp_s *d);
size_t phoneapp_node_label(FAR const char *mesh, FAR char *out,
                           size_t size);
void phoneapp_node_remove(FAR pnut_contacts_contact_t *c, int i);
void phoneapp_node_open(FAR struct phoneapp_s *d, int i);
void phoneapp_node_edited(FAR struct phoneapp_s *d,
                          FAR const pnut_ui_edited_t *ev);
void phoneapp_text_go(FAR struct phoneapp_s *d, uint8_t screen);

void phoneapp_recent_load(FAR struct phoneapp_s *d);
void phoneapp_recent_rows(FAR struct phoneapp_s *d, uint32_t first);
void phoneapp_recent_input(FAR struct phoneapp_s *d,
                           FAR const pnut_ui_input_t *in);
void phoneapp_recent_confirmed(FAR struct phoneapp_s *d);
void phoneapp_number_open(FAR struct phoneapp_s *d,
                          FAR const pnut_contacts_call_t *call);
void phoneapp_number_load(FAR struct phoneapp_s *d);

void phoneapp_dial_go(FAR struct phoneapp_s *d);
void phoneapp_dial_text(FAR struct phoneapp_s *d,
                        FAR const pnut_ui_text_t *t);
void phoneapp_dial_match(FAR struct phoneapp_s *d);
void phoneapp_dial_refresh(FAR struct phoneapp_s *d);
void phoneapp_emergency_confirmed(FAR struct phoneapp_s *d);
void phoneapp_emergency_call(FAR struct phoneapp_s *d,
                             FAR const char *dialable);
void phoneapp_dial_done(FAR struct phoneapp_s *d, int status,
                        FAR const pnut_error_t *err);
void phoneapp_call_changed(FAR struct phoneapp_s *d,
                           FAR const pnut_telephony_call_t *msg);
void phoneapp_dial_stop(FAR struct phoneapp_s *d);

#endif /* __PNUT_OS_APPS_PHONE_PHONEAPP_H */
