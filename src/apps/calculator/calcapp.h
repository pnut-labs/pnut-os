/****************************************************************************
 * pnut-os/src/apps/calculator/calcapp.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_CALCULATOR_CALCAPP_H
#define __PNUT_OS_APPS_CALCULATOR_CALCAPP_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/module.h>

#include "pnut/ui.pnut.h"

#include "calc.h"

#ifdef CONFIG_LIBC_LOCALE_GETTEXT   /* The configuration: pnut/module.h's */
#  include <libintl.h>
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The app's id (its service's name), and the service it uses: the system
 * UI alone
 */

#define CALCAPP_ID        "org.pnut.calculator"
#define CALCAPP_UI        "ui"

/* Its strings, English, translated in its own domain, its id (RFC 0037);
 * without gettext (the tests), the English
 */

#ifdef CONFIG_LIBC_LOCALE_GETTEXT
#  define _(s)            gettext(s)
#else
#  define _(s)            (s)
#endif

/* Its screen, and the sheet over it (Clear history's Confirm) */

#define CALCAPP_SCREEN    1
#define CALCAPP_SHEET     2

/* Options' ids */

#define CALCAPP_OPT_CLEAR 1       /* Clear history (Confirm) */

/* The history's lines kept and shown: a Readout's at most */

#define CALCAPP_LINES     6

/* A sum's text, as typed: 64 characters, up to 3 bytes each (the touch
 * row's times, divide and minus signs), as a Readout's typed line holds
 */

#define CALCAPP_TYPED     193

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A line of the history: the sum, tidied, and its result ("= 29,8") */

struct calcapp_line_s
{
  char left[sizeof(((FAR pnut_ui_readout_line_t *)0)->left)];
  char right[sizeof(((FAR pnut_ui_readout_line_t *)0)->right)];
};

/* The app: its connection, what it shows, the requests it makes (large,
 * so in this state, which main() takes from the heap)
 */

struct calcapp_s
{
  struct pnut_module_s module;    /* First */
  struct pnut_ui_client_s ui;
  bool ui_open;
  bool welcomed;                  /* Welcome came: its screen shown */
  bool leaving;
  uint16_t stream;
  int ret;                        /* The program's exit */

  /* The language's decimal separator, and the header's words for it
   * ("PL · 1,5")
   */

  char sep;
  char tag[sizeof(((FAR pnut_ui_readout_t *)0)->tag)];

  /* The sum as the owner last typed it (its echo, or the one submitted),
   * the history, oldest first, the large line ("0", "= 15,9333333333",
   * or empty) and the small one under it (why there is no result)
   */

  char typed[CALCAPP_TYPED];

  /* The last result carried on into the line: its text, as the line
   * shows it, and its value, which that text rounds; empty once the line
   * no longer starts with it
   */

  char carried[CALC_TEXT_MAX];
  double carried_value;

  struct calcapp_line_s lines[CALCAPP_LINES];
  uint8_t nlines;
  char result[sizeof(((FAR pnut_ui_readout_t *)0)->result)];
  char note[sizeof(((FAR pnut_ui_readout_t *)0)->note)];
  bool asking;                    /* Clear history's Confirm is open */

  pnut_ui_show_request_t show;
  pnut_ui_update_request_t update;
  pnut_ui_resume_request_t resume;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The app's module, to add to a loop: it connects to the system UI, opens
 * and shows its screen
 */

void calcapp_init(FAR struct calcapp_s *d);

/* The separator and the header's words for a language's code ("pl",
 * "en-GB"); NULL or empty: English's
 */

void calcapp_language(FAR struct calcapp_s *d, FAR const char *language);

/* The screen, built into d->show from the state (so that the screens'
 * tests draw it as the app sends it); the Readout alone, for an Update;
 * Clear history's Confirm
 */

void calcapp_build(FAR struct calcapp_s *d);
void calcapp_readout(FAR struct calcapp_s *d, FAR pnut_ui_readout_t *r);
void calcapp_build_clear(FAR struct calcapp_s *d);

#endif /* __PNUT_OS_APPS_CALCULATOR_CALCAPP_H */
