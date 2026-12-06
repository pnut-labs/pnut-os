/****************************************************************************
 * pnut-os/src/apps/netradio/netradio_name.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_NETRADIO_NETRADIO_NAME_H
#define __PNUT_OS_APPS_NETRADIO_NETRADIO_NAME_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>

#include <pnut/compiler.h>

#include "netradio_dir.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Tags a row shows, at most */

#define NETRADIO_NAME_TAGS  3

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: netradio_name_drawn
 *
 * Description:
 *   A station's words as the system UI's fonts draw them, into out (size
 *   bytes): the characters they have (tools/mkfont.py's TEXT, as
 *   src/ui/describe.c lets a name's through) kept, Cyrillic letters
 *   spelled in Latin ones ("Радио" is "Radio"), any other character
 *   dropped (Arabic, Greek, CJK, emoji), a no-break space a space; then
 *   runs of spaces made one, brackets left empty taken out, spaces and
 *   separators at either end trimmed and one pair of brackets round the
 *   whole taken off.  Longer than out, it is cut at a whole character,
 *   its end an ellipsis.
 *
 * Returned Value:
 *   The letters and digits it holds.
 *
 ****************************************************************************/

int netradio_name_drawn(FAR const char *in, FAR char *out, size_t size);

/****************************************************************************
 * Name: netradio_name_tags
 *
 * Description:
 *   A station's tags ("jazz,smooth jazz,lounge"), each drawn as above,
 *   the empty ones left out, joined by ", ": as many whole tags as fit
 *   in out, NETRADIO_NAME_TAGS at most; a first one longer than out cut,
 *   its end an ellipsis.
 *
 ****************************************************************************/

void netradio_name_tags(FAR const char *tags, FAR char *out, size_t size);

/****************************************************************************
 * Name: netradio_name_title
 *
 * Description:
 *   A station's title, a row's or a screen's: its name drawn, if that
 *   holds two letters or digits at least; else, for a name the fonts
 *   cannot draw, its country's code and its tags ("SA \xc2\xb7 news,
 *   talk"), or without tags the word given for a station and the code
 *   ("Station \xc2\xb7 SA"), or the word alone.
 *
 * Returned Value:
 *   true when the title is the name's; false when it is made of the
 *   country and the tags (a row's second line then leaves them out).
 *
 ****************************************************************************/

bool netradio_name_title(FAR const struct netradio_station_s *st,
                         FAR const char *station, FAR char *out,
                         size_t size);

/* Text into out (size bytes), cut at a whole character, its end an
 * ellipsis, when it is longer
 */

void netradio_name_cut(FAR const char *in, FAR char *out, size_t size);

#endif /* __PNUT_OS_APPS_NETRADIO_NETRADIO_NAME_H */
