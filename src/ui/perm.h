/****************************************************************************
 * pnut-os/src/ui/perm.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_UI_PERM_H
#define __PNUT_OS_UI_PERM_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/timer.h>

#include "pnut/manifest.pb.h"
#include "pnut/ui.pb.h"

#include "manifest.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The permissions an app asks with the Ask method (pnut/ui.proto): the
 * internet and approximate location, in that order
 */

#define PERM_KINDS     2

/* Apps whose answers are kept, as many as Notifications keeps (its
 * slots); asks waiting for their sheet, two for each app connected
 */

#define PERM_APPS      64
#define PERM_PENDING   8

/* A sheet's title, the app's name in it (up to DESCRIBE_NAME_MAX); the
 * app's reasons, each; the system's own words, the hosts among them; those
 * counted; what it says after them
 */

#define PERM_TITLE_MAX  224
#define PERM_REASONS    3
#define PERM_REASON_MAX (64 * 4 + 1)
#define PERM_TEXT_MAX   640
#define PERM_MORE_MAX   64
#define PERM_AFTER_MAX  160

/* An app's hosts, at most, each in as much with its comma or NUL
 * (pnut/manifest.proto)
 */

#define PERM_HOSTS      8
#define PERM_HOST_MAX   64

/* The answers' file, the system UI's own (RFC 0010), as the font's */

#define PERM_FILE      "/var/lib/ui/permissions"

#define PERM_ASK       PNUT_UI_ANSWER_UI_ANSWER_ASK
#define PERM_ALLOWED   PNUT_UI_ANSWER_UI_ANSWER_ALLOWED
#define PERM_DENIED    PNUT_UI_ANSWER_UI_ANSWER_DENIED

#define PERM_INTERNET  PNUT_UI_PERMISSION_KIND_UI_PERMISSION_INTERNET
#define PERM_LOCATION  PNUT_UI_PERMISSION_KIND_UI_PERMISSION_LOCATION

/* Notifications' sheet: asked by Notifications, whose the answer is
 * (notif.c), in the same form
 */

#define PERM_NOTIFY    (PERM_INTERNET + PERM_KINDS)

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct ui_s;
struct screen_s;
struct host_app_s;
struct ui_question_s;

/* What the owner said about an app, by kind less one; an empty id: a free
 * slot.  Kept in the file: the answers, and the hosts the app's manifest
 * named when the internet was allowed, a comma between them, since an
 * Allow is for those alone (RFC 0015).  For the run alone: the sheets
 * closed with Back since the owner last opened the app, a bit each,
 * notifications' too, not asked again until they next open it (RFC 0037).
 */

struct perm_app_s
{
  char app[MANIFEST_ID_MAX + 1];
  uint8_t answer[PERM_KINDS];
  uint8_t away;
  FAR char *hosts;                /* From the heap; NULL: none known */
};

/* An app's ask, waiting for its sheet: by its slot (host.h), not its id,
 * of which a second task, told to stop, has a slot of its own
 */

struct perm_ask_s
{
  FAR struct host_app_s *app;     /* NULL: none, or gone */
  uint8_t kind;
};

/* A sheet's words, in the system's language: "Notes wants to use the
 * internet for:", the app's reasons, and what the system says itself: a
 * text; of the hosts, those the text has room for, the others counted
 * ("and 3 more"); and a text after them.  Every host, a line each, is what
 * the sheet's H lists, and what an Allow is for; "any" is one of them.
 */

struct perm_words_s
{
  char title[PERM_TITLE_MAX];
  char reasons[PERM_REASONS][PERM_REASON_MAX];
  uint8_t nreasons;
  char text[PERM_TEXT_MAX];
  char more[PERM_MORE_MAX];       /* Empty: the text names every host */
  char after[PERM_AFTER_MAX];     /* Or empty */
  char list[PERM_HOSTS * PERM_HOST_MAX];
  uint8_t nhosts;                 /* 0: no hosts, or any */
  uint8_t shown;                  /* ... named in the text, the first */
  char named[PERM_TEXT_MAX];      /* As the text is made */
};

/* The system UI's own permission sheets (RFC 0019, RFC 0015, RFC 0035):
 * the owner's answers, kept in a file, and the asks waiting for a sheet
 */

struct perm_s
{
  FAR struct ui_s *ui;
  FAR const char *path;           /* NULL: answers kept for this run */
  FAR struct perm_app_s *apps;    /* PERM_APPS of them, from the heap */
  struct perm_ask_s pending[PERM_PENDING];
  uint8_t npending;
  bool sheet;                     /* A sheet is up ... */
  struct perm_ask_s asking;       /* ... for this ask */
  FAR struct pnut_timer_s *later;
  struct perm_words_s words;      /* The last sheet's */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The answers read from path (NULL: none kept); a file that cannot be
 * read is an empty one.  0, or -ENOMEM.  Notifications' sheets come
 * through here too: started with no apps hosted as well.
 */

int perm_start(FAR struct perm_s *p, FAR struct ui_s *ui,
               FAR const char *path);
void perm_stop(FAR struct perm_s *p);

/* Whether a manifest names the permission: its internet entry, with its
 * hosts, each a domain, or "any" alone; or approximate location; each with
 * a reason.  An entry with any other host names nothing: it is never asked
 * about, and none of it kept.
 */

bool perm_names(FAR const pnut_app_manifest_t *m, int kind);

/* The owner's answer kept for app: PERM_ASK, PERM_ALLOWED or PERM_DENIED */

int perm_answer(FAR struct perm_s *p, FAR const char *app, int kind);

/* The same as it stands for app's manifest now: ASK for an Allow of the
 * internet given before an update of the app named another host, which the
 * owner has not seen (RFC 0015).  One that only drops hosts, or names one
 * under a domain allowed, changes nothing; nor does any after Don't allow.
 */

int perm_stands(FAR struct perm_s *p, FAR const char *app, int kind,
                FAR const pnut_app_manifest_t *m);

/* The owner's answer for app, from the sheet or from Settings: kept, and
 * written, the internet's Allow with the hosts its sheet had, one a line
 * (its words' list; NULL for none); an app connected is told
 * (Permission).  0, or a negated errno value: -ENOSPC with no slot left,
 * nor one of an app with no manifest any more to take (told all the same,
 * kept for nothing), the file's errors (kept for this run).
 */

int perm_set(FAR struct perm_s *p, FAR const char *app, int kind,
             int answer, FAR const char *hosts);

/* An app asks (the Ask method): out is the answer that stands; or, not
 * answered, ASK, and when it is open, the sheet to come once its screen is
 * on top (coming: a sheet is up or to come, and its answer after it), but
 * not in the visit in which the owner closed it with Back.  0; -ENOENT
 * for a permission its manifest does not name.
 */

int perm_ask(FAR struct perm_s *p, FAR struct host_app_s *app, int kind,
             FAR pnut_ui_ask_reply_t *out);

/* The owner closed app's sheet of a kind with Back, PERM_NOTIFY's too, and
 * whether they did since they last opened it: it is not asked meanwhile
 */

void perm_sent_away(FAR struct perm_s *p, FAR const char *app, int kind);
bool perm_away(FAR struct perm_s *p, FAR const char *app, int kind);

/* The owner opens app (host.c): it is brought to the screen from Home,
 * Menu, recent apps or a notification, started then or kept warm.  What
 * they sent away with Back may be asked again.
 */

void perm_opened(FAR struct perm_s *p, FAR const char *app);

/* The sheet asked again a moment later: something that kept it back went
 * (options, a layer 5 screen, typing, the app's own sheet), or the app's
 * screen came on top
 */

void perm_later(FAR struct perm_s *p);

/* An app's connection gone: its asks with it */

void perm_gone(FAR struct perm_s *p, FAR const struct host_app_s *app);

/* The sheet over a screen, for app's permission as its manifest has it,
 * the hosts an update added first: Allow, Don't allow; PERM_NOTIFY's
 * Allow, Allow quietly, Don't allow, for an app with no manifest too.
 * chosen is told the answer's index, closed (or NULL) that it went
 * unanswered, as ui_options_asked() does.  For an app's ask,
 * Notifications' question, and Settings.  0, or a negated errno value,
 * logged: no sheet.
 */

int perm_sheet(FAR struct perm_s *p, FAR struct screen_s *s,
               FAR const char *app, int kind,
               CODE void (*chosen)(FAR struct screen_s *s, int index),
               CODE void (*closed)(FAR struct screen_s *s, bool back));

/* A sheet's words for an app's manifest, PERM_NOTIFY's too, cut to what
 * fits (perm_fit()): the app's name and reasons in its own catalogue, the
 * rest the system's.  0, -ENOENT for a permission the manifest does not
 * name, or -E2BIG for a sheet that cannot show all the system has to say,
 * which is not asked.
 */

int perm_words(FAR const pnut_app_manifest_t *m, FAR const char *app,
               int kind, FAR struct perm_words_s *w);

/* A sheet's words cut to the screen, with count answers: too tall, the
 * last reason that takes more than a line is cut to one, then the one
 * before it; then the last reason is left out, all but the first; then
 * the last hosts, counted on a line of their own, all but the first.
 * What else the system says is never cut, nor any host shortened: -E2BIG
 * when it does not fit under the status bar, 0 otherwise.
 */

int perm_fit(FAR struct perm_words_s *w, uint8_t count);

/* The words as ui_options_asked() takes them with count answers, pointers
 * into them: only the last, Don't allow, may a key from the developer's
 * shell choose (RFC 0027)
 */

void perm_question(FAR const struct perm_words_s *w, uint8_t count,
                   FAR struct ui_question_s *q);

#endif /* __PNUT_OS_UI_PERM_H */
