/****************************************************************************
 * pnut-os/src/apps/common/words.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_COMMON_WORDS_H
#define __PNUT_OS_APPS_COMMON_WORDS_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stddef.h>
#include <time.h>

#include <pnut/compiler.h>
#include <pnut/tz.h>

#include "pnut/contacts.pnut.h"

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* People's names and numbers as Phone and Messages say them, so that one
 * person is called the same in both.  Each writes into out, size bytes,
 * ended, and returns its length there.  None logs a name or a number.
 */

/****************************************************************************
 * Name: words_initials
 *
 * Description:
 *   A name's initials, two letters, by character: "Ada Example" AE, "Mama"
 *   MA; empty for a number, whose lead is an icon.
 *
 ****************************************************************************/

size_t words_initials(FAR const char *name, FAR char *out, size_t size);

/****************************************************************************
 * Name: words_group
 *
 * Description:
 *   A number grouped in threes from its end, a country code first
 *   ("+48 221 234 567"); one with spaces or other marks as it is.
 *
 ****************************************************************************/

size_t words_group(FAR const char *number, FAR char *out, size_t size);

/****************************************************************************
 * Name: words_dialable
 *
 * Description:
 *   A number as Telephony dials it: digits, '*', '#', a '+' first; empty
 *   for none.
 *
 ****************************************************************************/

size_t words_dialable(FAR const char *number, FAR char *out, size_t size);

/****************************************************************************
 * Name: words_kind
 *
 * Description:
 *   What a contact's number is, by its kind: "Mobile", "Home".
 *
 ****************************************************************************/

FAR const char *words_kind(int kind);

/****************************************************************************
 * Name: words_stamp
 *
 * Description:
 *   A time, in full: "12:41" today, "22.09 12:41", "22.09.2025".
 *
 ****************************************************************************/

size_t words_stamp(FAR const struct pnut_tz_s *tz, time_t now, time_t at,
                   FAR char *out, size_t size);

/****************************************************************************
 * Name: words_name
 *
 * Description:
 *   The name a contact shows: Show as, else the first and last names, else
 *   its default number, its first address or its first node's id, short.
 *
 ****************************************************************************/

size_t words_name(FAR const pnut_contacts_contact_t *c, FAR char *out,
                  size_t size);

/****************************************************************************
 * Name: words_cut
 *
 * Description:
 *   A text copied, cut at a whole character when it is longer.
 *
 ****************************************************************************/

size_t words_cut(FAR const char *text, FAR char *out, size_t size);

#endif /* __PNUT_OS_APPS_COMMON_WORDS_H */
