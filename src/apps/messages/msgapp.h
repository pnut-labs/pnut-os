/****************************************************************************
 * pnut-os/src/apps/messages/msgapp.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_MESSAGES_MSGAPP_H
#define __PNUT_OS_APPS_MESSAGES_MSGAPP_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/language.h>
#include <pnut/module.h>

#include "pnut/messages.pnut.h"
#include "pnut/messages.topics.h"
#include "pnut/ui.pnut.h"

#include "edtext.h"
#include "words.h"

#ifdef CONFIG_LIBC_LOCALE_GETTEXT   /* The configuration: pnut/module.h's */
#  include <libintl.h>
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The app's id (its service's name), and the services it uses */

#define MSGAPP_ID        "org.pnut.messages"
#define MSGAPP_UI        "ui"
#define MSGAPP_MESSAGES  "messages"

/* Its strings, English, translated in its own domain, its id (RFC 0037:
 * an app translates its own; tools/i18n.py finds the marks): _() a text,
 * NG_() a plural (what gettext finds checked as it is used: a pack may
 * key a plural as a singular).  Without gettext (the tests), the
 * English.
 */

#ifdef CONFIG_LIBC_LOCALE_GETTEXT
#  define _(s)          gettext(s)
#else
#  define _(s)          (s)
#endif

#define NG_(s, p, n)    pnut_language_ngettext(s, p, n)

#define MSGAPP_TIMEOUT   5000     /* A call's, ms */

/* The inbox's conversations, at most: the rows the system UI keeps
 * (RFC 0037); a page of bubbles; a bubble's text as sent to the system
 * UI (ui.proto's UiBubble.text)
 */

#define MSGAPP_CONVS     200
#define MSGAPP_ROWS      20
#define MSGAPP_BUBBLES   6
#define MSGAPP_TEXT      320

/* The bubbles the system UI keeps of a thread (tpl_conversation.c's
 * TPL_CONV_KEPT); a bubble's first words, kept for the Confirm that names
 * it: 80 bytes, an ellipsis, the end
 */

#define MSGAPP_KEPT      30
#define MSGAPP_GIST      84

/* Its screens' ids */

#define MSGAPP_INBOX     1
#define MSGAPP_THREAD    2
#define MSGAPP_SHEET     3        /* A Confirm over either */
#define MSGAPP_MESSAGE   4        /* A message read whole, in the Editor */

/* The pages of a thread read for a message to read whole, at most: one,
 * but for the newest bubble held when new messages came since it was
 * shown (2 messages a page: 40 messages)
 */

#define MSGAPP_WHOLE_PAGES  20

/* What a page of messages is read for */

#define MSGAPP_READ_SHOW   1      /* The thread's first screen */
#define MSGAPP_READ_OLDER  2      /* An older page the system UI asked */
#define MSGAPP_READ_FRESH  3      /* The newest again: something changed */
#define MSGAPP_READ_MARK   4      /* The newest's id, to mark read */
#define MSGAPP_READ_WHOLE  5      /* A message to read whole */

/* Options' ids */

#define MSGAPP_OPT_READ    1      /* Inbox: mark the conversation read */
#define MSGAPP_OPT_DELETE  2      /* Inbox: delete the conversation */
#define MSGAPP_OPT_REMOVE  3      /* Thread: delete the message */

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A conversation as the inbox shows it: named by its title, or its peer */

struct msgapp_conv_s
{
  uint64_t id;
  char transport[sizeof(((FAR pnut_messages_conversation_t *)0)->transport)];
  char peer[sizeof(((FAR pnut_messages_conversation_t *)0)->peer)];
  char title[sizeof(((FAR pnut_messages_conversation_t *)0)->title)];
  char latest[sizeof(((FAR pnut_messages_conversation_t *)0)->latest)];
  bool group;                     /* A channel, not a peer */
  bool read_only;                 /* Its transport was removed */
  int64_t stored;
  uint32_t count;
  uint32_t unread;
};

/* A bubble on screen: its message's id, its first words */

struct msgapp_seen_s
{
  uint64_t id;
  char gist[MSGAPP_GIST];
};

/* The app: its connections, the screen shown, the inbox's conversations
 * loaded, the thread open and a page of its messages being read, and the
 * requests (large, so in this state, which main() takes from the heap)
 */

struct msgapp_s
{
  struct pnut_module_s module;    /* First */
  struct pnut_ui_client_s ui;
  struct pnut_messages_client_s msgs;
  struct pnut_messages_change_reader_s changes;
  bool ui_open;
  bool msgs_open;
  bool changes_open;
  bool welcomed;                  /* Welcome came: the first screen owed */
  bool hidden;                    /* Kept warm behind (Hidden): nothing
                                   * marked read until Shown (R12) */
  bool leaving;
  uint16_t stream;
  uint8_t screen;                 /* MSGAPP_INBOX, _THREAD, _MESSAGE, 0 */
  int ret;                        /* The program's exit */

  /* What Welcome said: started again, its place */

  bool resumed;
  pnut_ui_welcome_t welcome;

  /* How messages travel, as Messages said last (Transports): what a
   * thread's composer goes by, and how it counts
   */

  pnut_messages_transports_t ways;

  /* The inbox */

  struct msgapp_conv_s convs[MSGAPP_CONVS];
  uint16_t nconvs;
  bool loading;                   /* Conversations being read */
  bool again;                     /* ... and read again once done */
  FAR struct pnut_timer_s *retry; /* ... or once they could not be */
  bool unreadable;                /* ... which is shown */
  uint64_t focus;                 /* The conversation to focus, or 0 */

  /* A notification's conversation (RFC 0020): opened once the inbox is
   * read, or 0
   */

  uint64_t notified;

  /* The thread open, and its messages loaded on screen */

  struct msgapp_conv_s thread;
  bool more;

  /* Its bubbles the system UI holds, as it holds them (oldest first; the
   * same rules as tpl_conversation.c's): the next older page reads after
   * the oldest; a Confirm names one by its words.  Newer: the newest were
   * dropped for older pages; none is added until the thread is shown
   * again.  Dropped: the last of them, just newer than those held (a
   * message read whole after it).
   */

  struct msgapp_seen_s seen[MSGAPP_KEPT];
  uint8_t nseen;
  bool newer;
  uint64_t dropped;

  /* The reply typed in a thread's composer, as its live echoes and its
   * submit gave it, and that conversation (0: none): given back in the
   * composer with every Show of that thread (R54)
   */

  uint64_t draft_of;
  char draft[sizeof(((FAR pnut_ui_text_t *)0)->text)];
  bool sending;                   /* A Send out: no other until answered */

  /* A page of messages being read: for what, newest first.  One Read is
   * out at a time: one for what went before (another thread, or the same
   * shown again) is dropped as its answer comes, and the read that
   * replaced it asked then, after the id in start
   */

  uint8_t reading;                /* MSGAPP_READ_*, 0: none */
  bool dropping;                  /* The Read out is dropped */
  uint64_t marking;               /* ... a Mark read's (Inbox > Options):
                                   * its conversation, marked read from
                                   * the answer all the same */
  uint64_t start;
  uint8_t ngot;
  uint32_t first;                 /* An older page's, as asked */
  pnut_messages_message_t got[MSGAPP_BUBBLES];

  /* What the Confirm sheet open asks about */

  uint32_t asking;                /* An option's id, 0: none */
  uint64_t subject;               /* Its conversation's or message's id */

  /* A message opened from its bubble (Enter), read whole (the bubble
   * holds 320 bytes): its bubble's id, the page it is read after (asked
   * once the read out is done: owed), the pages read for it; its text,
   * shown in the Editor's read-only mode and kept while it is (Shown
   * shows it again).  Found, or Shown, while the text before is still
   * being written: waiting for it (read again, or shown again, then).
   */

  uint32_t whole_row;
  uint64_t whole_after;
  bool whole_owed;
  bool whole_wait;
  uint8_t whole_pages;
  struct edtext_s ed;
  char whole[sizeof(((FAR pnut_messages_message_t *)0)->text)];

  pnut_ui_show_request_t show;
  pnut_ui_update_request_t update;
  pnut_ui_rows_request_t rows;
  pnut_ui_bubbles_request_t bubbles;
  pnut_ui_resume_request_t resume;
  pnut_messages_send_request_t send;
  pnut_messages_message_t sent;   /* What send's answer makes of it, for
                                   * its bubble (1.7 KB) */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The app's module, to add to a loop: it connects to the system UI and
 * Messages, opens, and shows the inbox or the thread it was in
 */

void msgapp_init(FAR struct msgapp_s *d);

/* A message read whole (the owner's decision, 2026-12): the Editor's
 * read-only mode, titled by the peer, d->whole's text written after its
 * Show
 */

void msgapp_build_whole(FAR struct msgapp_s *d);

/* An SMS's length against its limit, as Msg-Editor-SMS's counter shows it
 * ("54/70"): GSM 7-bit characters against 160, a text with any other
 * letter UTF-16 units against 70; longer, against its parts' 153 or 67
 * each (Msg-Spec)
 */

size_t msgapp_sms_count(FAR const char *text, FAR char *buf, size_t size);

/* The counter of the thread open: an SMS's, or, its transport counting
 * bytes, the text's against its limit ("54/160"); none without a limit
 */

void msgapp_count(FAR struct msgapp_s *d, FAR const char *text,
                  FAR char *buf, size_t size);

/* Between the app's files.  The core (msgapp.c): a status logged, never
 * what was sent; the answer to a request of the system UI, a refusal
 * logged; d->show and d->update sent; the place for the system UI to keep;
 * what a conversation is called; a Confirm sheet, for an option on a
 * conversation or a message
 */

void msgapp_log(FAR struct msgapp_s *d, int level, FAR const char *what,
                int status);
void msgapp_done(FAR struct pnut_ui_client_s *client, int status,
                 FAR const pnut_ui_reply_t *out, FAR const pnut_error_t *err,
                 FAR void *arg);
void msgapp_show(FAR struct msgapp_s *d);
void msgapp_change(FAR struct msgapp_s *d);
void msgapp_place(FAR struct msgapp_s *d);
FAR const char *msgapp_name(FAR const struct msgapp_conv_s *c);
void msgapp_confirm(FAR struct msgapp_s *d, uint32_t option,
                    uint64_t subject, FAR const char *question,
                    FAR const char *detail);

/* The inbox (msg_inbox.c): read again, then shown; a page of rows; its keys,
 * but for Back, which leaves the app
 */

void msgapp_inbox(FAR struct msgapp_s *d);
void msgapp_rows(FAR struct msgapp_s *d, uint32_t first);
void msgapp_inbox_input(FAR struct msgapp_s *d,
                        FAR const pnut_ui_input_t *in);

/* A thread (msg_thread.c): opened; its messages read, for MSGAPP_READ_*,
 * and the read out dropped; an older page; the composer's text, and the
 * reply kept forgotten; its bubbles on the screen, by a bubble's id, and one
 * of them gone; its keys
 */

void msgapp_open_thread(FAR struct msgapp_s *d,
                        FAR const struct msgapp_conv_s *c);
void msgapp_read(FAR struct msgapp_s *d, uint8_t what, uint64_t after);
void msgapp_read_page(FAR struct msgapp_s *d, uint64_t after);
void msgapp_drop_read(FAR struct msgapp_s *d);
void msgapp_older(FAR struct msgapp_s *d, uint32_t first);
void msgapp_text(FAR struct msgapp_s *d, FAR const pnut_ui_text_t *t);
void msgapp_undraft(FAR struct msgapp_s *d);
int msgapp_seen_find(FAR struct msgapp_s *d, uint32_t id);
void msgapp_seen_drop(FAR struct msgapp_s *d, int i);
void msgapp_thread_input(FAR struct msgapp_s *d,
                         FAR const pnut_ui_input_t *in);

/* A message read whole (msg_whole.c): asked for, by its bubble; read, once
 * no other read is out; a page read for it; shown; its text written down
 * (edtext.h's written); its keys
 */

void msgapp_open_whole(FAR struct msgapp_s *d, uint32_t row);
void msgapp_whole_next(FAR struct msgapp_s *d);
void msgapp_whole_page(FAR struct msgapp_s *d,
                       FAR const pnut_messages_page_t *out);
void msgapp_show_whole(FAR struct msgapp_s *d);
void msgapp_written(FAR struct edtext_s *ed, int status);
void msgapp_whole_input(FAR struct msgapp_s *d,
                        FAR const pnut_ui_input_t *in);

#endif /* __PNUT_OS_APPS_MESSAGES_MSGAPP_H */
