/****************************************************************************
 * pnut-os/src/ui/question.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_UI_QUESTION_H
#define __PNUT_OS_UI_QUESTION_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <lvgl/lvgl.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The options' frame, over the screen above its softkeys, a question's
 * too, and an app's Confirm's with answers (app.c): its rows, and the
 * letters at their right end
 */

#define UI_OPTIONS_X        6
#define UI_OPTIONS_W        (240 - 6 - 10)
#define UI_OPTIONS_ROW      30
#define UI_OPTIONS_FOOT     40
#define UI_OPTIONS_LETTER   8

/* A tall one may cover the header's title, a question naming the app
 * itself, but not the status bar's icons, which end 2 px above this
 */

#define UI_QUESTION_TOP     30

/* A question's list, at most: the app's reasons; and the letter that lists
 * what its words only count, drawn beside the count
 */

#define UI_REASONS          3
#define UI_QUESTION_LIST    'h'

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A question of the system's own (the permissions' sheets, perm.c): a
 * heading in capitals; a title, in bold; the app's reasons, a list under
 * it, each with a bullet, its lines after the first indented as far
 * (NULL after the last); and the system's own words, a text.  So tall that
 * it reaches the header, it hides the header's title, never cut through.
 *
 * What the text has no room for is counted on a line of its own under it
 * (more, "and 3 more"), with the letter H at its end: H, or a tap on the
 * line, opens the whole list, from where Back returns to the question.
 */

struct ui_question_s
{
  FAR const char *heading;
  FAR const char *title;
  FAR const char *reasons[UI_REASONS];
  FAR const char *text;
  FAR const char *more;           /* Or NULL: the text says it all */
  FAR const char *after;          /* A text under them, or NULL */
  FAR const char *list_title;     /* Over the whole list */
  FAR const char *list;           /* An item a line, shown whole */

  /* The options that only a person's own key or tap chooses, a bit each
   * (ui_by_hand()): what a key from the developer's shell cannot allow
   */

  uint8_t by_hand;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* A question's text, or a reason of its list, wrapped at its spaces alone,
 * each a line feed where a line ends: LVGL starts a line with the space it
 * had no room for, and breaks after a dot or a hyphen too, which
 * would cut a host's name in two.  A word wider than the line is broken
 * inside a label, never beside its dot or hyphen, so that a line's end
 * never looks like the name's: a line feed more, while text's size holds
 * it.
 */

void question_wrap(FAR char *text, size_t size, bool reason);

/* The lines a reason takes in the list; 0 for none */

int question_lines(FAR const char *reason);

/* A question's words laid out one under the other, drawn in head if there
 * is one: how tall they are, their margins with them.  more: the line that
 * opens the list, for its taps, or NULL (it may be NULL itself).
 */

int32_t question_lay(FAR const struct ui_question_s *q, FAR lv_obj_t *head,
                     FAR lv_obj_t **more);

/* Where the top of a question with count options comes on the screen,
 * measured in the system's fonts: what a sheet's words are cut to (perm.c)
 */

int32_t question_top(FAR const struct ui_question_s *q, uint8_t count);

/* A page of a question's list, drawn in head if there is one: how tall it
 * is, and how many pages there are, 1 for a list that fits.  Each item is
 * whole, on as many lines as it takes, a dotted rule above it.
 */

int32_t question_list(FAR const char *heading, FAR const char *title,
                      FAR const char *list, int page, FAR lv_obj_t *head,
                      FAR int *npages);

#endif /* __PNUT_OS_UI_QUESTION_H */
