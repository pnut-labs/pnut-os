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

/* A sheet's title, the app's name in it; its text: the app's reason, its
 * hosts and the notice
 */

#define PERM_TITLE_MAX 192
#define PERM_TEXT_MAX  640

/* The answers' file, the system UI's own (RFC 0010), as the font's */

#define PERM_FILE      "/var/lib/ui/permissions"

#define PERM_ASK       PNUT_UI_ANSWER_UI_ANSWER_ASK
#define PERM_ALLOWED   PNUT_UI_ANSWER_UI_ANSWER_ALLOWED
#define PERM_DENIED    PNUT_UI_ANSWER_UI_ANSWER_DENIED

#define PERM_INTERNET  PNUT_UI_PERMISSION_KIND_UI_PERMISSION_INTERNET
#define PERM_LOCATION  PNUT_UI_PERMISSION_KIND_UI_PERMISSION_LOCATION

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct ui_s;
struct screen_s;
struct host_app_s;

/* An app's answers, by kind less one; an empty id: a free slot */

struct perm_app_s
{
  char app[MANIFEST_ID_MAX + 1];
  uint8_t answer[PERM_KINDS];
};

/* An app's ask, waiting for its sheet: by its slot (host.h), not its id,
 * of which a second task, told to stop, has a slot of its own
 */

struct perm_ask_s
{
  FAR struct host_app_s *app;     /* NULL: none, or gone */
  uint8_t kind;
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
  char title[PERM_TITLE_MAX];
  char text[PERM_TEXT_MAX];
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The answers read from path (NULL: none kept); a file that cannot be
 * read is an empty one.  0, or -ENOMEM.
 */

int perm_start(FAR struct perm_s *p, FAR struct ui_s *ui,
               FAR const char *path);
void perm_stop(FAR struct perm_s *p);

/* Whether a manifest names the permission: its internet entry, or its
 * approximate location's reason; and app's, read
 */

bool perm_names(FAR const pnut_app_manifest_t *m, int kind);
bool perm_named(FAR struct ui_s *ui, FAR const char *app, int kind);

/* The owner's answer kept for app: PERM_ASK, PERM_ALLOWED or PERM_DENIED */

int perm_answer(FAR struct perm_s *p, FAR const char *app, int kind);

/* The owner's answer for app, from the sheet or from Settings: kept, and
 * written; an app connected is told (Permission).  0, or a negated errno
 * value: -ENOSPC with no slot left, nor one of an app with no manifest any
 * more to take (told all the same, kept for nothing), the file's errors
 * (kept for this run).
 */

int perm_set(FAR struct perm_s *p, FAR const char *app, int kind,
             int answer);

/* An app asks (the Ask method): the answer kept; or, not answered, ASK,
 * and when it is open, the sheet to come once its screen is on top.
 * *coming: a sheet is up or to come, and its answer after it.
 */

int perm_ask(FAR struct perm_s *p, FAR struct host_app_s *app, int kind,
             FAR bool *coming);

/* The sheet asked again a moment later: something that kept it back went
 * (options, a layer 5 screen, typing, the app's own sheet), or the app's
 * screen came on top
 */

void perm_later(FAR struct perm_s *p);

/* An app's connection gone: its asks with it */

void perm_gone(FAR struct perm_s *p, FAR const struct host_app_s *app);

/* The sheet over a screen, for app's permission as its manifest has it:
 * chosen is told 0 (Allow) or 1 (Don't allow), closed (or NULL) that it
 * went unanswered, as ui_options_asked() does.  For an app's ask, and for
 * Settings.  0, or a negated errno value, logged: no sheet.
 */

int perm_sheet(FAR struct perm_s *p, FAR struct screen_s *s,
               FAR const char *app, int kind,
               CODE void (*chosen)(FAR struct screen_s *s, int index),
               CODE void (*closed)(FAR struct screen_s *s, bool back));

/* A sheet's title and text for an app's manifest, cut to what fits over
 * the screen: the app's reason to two lines, then fewer hosts named (the
 * rest counted, "and 3 more"), then the rest of the reason; how rough, or
 * that nothing is encrypted, never.  0, -ENOENT for a permission the
 * manifest does not name, or -ENOMEM.
 */

int perm_sheet_text(FAR const pnut_app_manifest_t *m, int kind,
                    FAR char *title, size_t tsize, FAR char *text,
                    size_t size);

#endif /* __PNUT_OS_UI_PERM_H */
