/****************************************************************************
 * pnut-os/src/ui/app.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_UI_APP_H
#define __PNUT_OS_UI_APP_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <pnut/compiler.h>

#include "pnut/ui.pb.h"

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

struct ui_s;
struct host_app_s;
struct screen_s;
struct ui_app_s;

/* The open app's screens (RFC 0037), as host.c hands them over once it
 * has checked who sends them.  0, or -EINVAL for a description that does
 * not hold together; an Update or Rows for a screen not on top is
 * dropped, and is 0.  Rows is 1 when its page is taken: only that
 * answers the page owed; one not from the row asked is dropped too.
 */

int app_show(FAR struct ui_s *ui, FAR const pnut_ui_show_request_t *in);
int app_update(FAR struct ui_s *ui, FAR const pnut_ui_update_request_t *in);
int app_rows(FAR struct ui_s *ui, FAR const pnut_ui_rows_request_t *in);
int app_bubbles(FAR struct ui_s *ui,
                FAR const pnut_ui_bubbles_request_t *in);

/* A chunk of an Editor's text (Text): 0, dropped for a screen not on top
 * too; -EINVAL at another offset, past its size, or for no Editor's
 * screen
 */

int app_text_chunk(FAR struct ui_s *ui,
                   FAR const pnut_ui_text_request_t *in);

/* Whether s, which took old's place, is the app's same screen shown again,
 * changed in place: of the same id, in the same template.  Not when it
 * answers Back: to the owner that is another one, such as a folder's
 * parent.
 */

bool app_again(FAR struct screen_s *old, FAR struct screen_s *s);

/* Whether the field with the keys, on the app's screen s, holds text being
 * typed (RFC 0019: no full refresh then)
 */

bool app_filled(FAR struct screen_s *s);

/* A draw went out with the app's screen s: answers new on it (a Confirm's)
 * take a key or a tap from armed on (ms)
 */

void app_drawn(FAR struct screen_s *s, uint64_t armed);

/* The app's screen is no longer in view, under "Waiting for" or a screen of
 * the system UI's own: a Board's squares that wait are dropped, and a
 * Grid's move, made for a board the owner does not see
 */

void app_unseen(FAR struct ui_s *ui);

/* The app's Editor sends its text up (Edited), if typed into since it
 * last did: before the app goes behind, is covered, or is told to stop
 * (host.c), while its screen is still there
 */

void app_editor_out(FAR struct ui_s *ui, FAR struct host_app_s *app);

/* The app is gone: its screen and its sheet off.  Back from it (it left,
 * crashed, was taken off or closed; not another app brought up), its
 * screen drawn, the screen beneath takes a switch's full refresh (the
 * owner, L51).  Two gaps, for a developer's shell program alone, are
 * accepted (L60): a program that opens over an app's drawn screen and
 * goes before its first Show leaves the screen beneath a partial
 * refresh; and the switch still to be drawn is one flag for all, so such
 * a program gone beneath the SIM PIN can take back the switch an app
 * gone before it left for when the PIN goes.
 */

void app_gone(FAR struct ui_s *ui, bool back);

/* Whether the app's screen is covered (R36): 1 when a screen other than
 * its own Busy is over it, 0 when it is on top (or only its Busy is over
 * it), -1 with no screen of it on the stack.  Its sheets and options are
 * in its screen, and a banner is in the header: none covers it.
 */

int app_covered(FAR struct ui_s *ui, FAR const struct host_app_s *app);

/* Whether the app's screen on top waits for the owner's answer to
 * something of its own, whose keys (Enter among them) a question of the
 * system's would take: its sheet, or its views' menu.  Not a Busy's sheet,
 * which asks nothing: an app may ask for a permission while one is up.
 */

bool app_answering(FAR struct ui_s *ui);

/* The views' menu open over the app's screen s, or NULL: the system UI's, as
 * the options are (ui.c: a key that closed it)
 */

FAR const void *app_menu(FAR struct screen_s *s);

/* The UI's Busy over an app (scr_opening.c), saying what its wait is:
 * drawn, drawn again as the wait changes (or drawn), taken off, and found
 * (any app's for NULL)
 */

void app_opening(FAR struct ui_s *ui, FAR struct host_app_s *app);
void app_opening_mode(FAR struct ui_s *ui, FAR struct host_app_s *app);
void app_opening_gone(FAR struct ui_s *ui, FAR const struct host_app_s *app);

/* A tile's start failed: "Couldn't open <app>" in the UI's own Busy, with
 * an icon and a name as it is shown (the owner, L52), in place of the
 * app's Busy if it is up (app NULL: none), else as that would be; gone at
 * the next key
 */

void app_failed(FAR struct ui_s *ui, FAR const struct host_app_s *app,
                FAR const char *icon, FAR const char *name);

/* The UI's Busy of one app now another's: an app waiting to start, which
 * is given a slot
 */

void app_opening_move(FAR struct ui_s *ui, FAR const struct host_app_s *from,
                      FAR struct host_app_s *to);
FAR struct screen_s *app_opening_screen(FAR struct ui_s *ui,
                                        FAR const struct host_app_s *app);

/* Open an app of Menu or Home: Settings, a native app (started through
 * Service states), or the placeholder of one that is not there yet
 */

void app_launch(FAR struct ui_s *ui, FAR const struct ui_app_s *a);

#endif /* __PNUT_OS_UI_APP_H */
