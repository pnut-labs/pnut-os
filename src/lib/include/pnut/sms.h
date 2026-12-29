/****************************************************************************
 * pnut-os/src/lib/include/pnut/sms.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_LIB_PNUT_SMS_H
#define __PNUT_OS_LIB_PNUT_SMS_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* What a text takes as SMS, for a counter ("54/160") and for a limit in
 * parts (RFC 0029).  A text whose every character is in GSM 03.38's
 * alphabet takes septets: 160 in one part, 153 in each of several.  One
 * letter outside it (a Polish letter, any Cyrillic) and the whole text
 * takes UTF-16 units: 70, or 67.  The alphabet's extension (the euro sign,
 * the brackets) takes two septets a character.  A character is never split
 * between two parts, so several may hold a little less than their sum.
 */

struct pnut_sms_count_s
{
  uint32_t used;                  /* Septets, or UTF-16 units */
  uint32_t limit;                 /* What its parts hold together */
  uint32_t parts;                 /* From 1, an empty text's too */
  bool ucs2;                      /* UTF-16 units, not septets */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: pnut_sms_count
 *
 * Description:
 *   Count a UTF-8 text as SMS.  It only counts: the text is sent as it is.
 *   A byte that is no UTF-8 counts as one character.
 *
 ****************************************************************************/

void pnut_sms_count(FAR const char *text,
                    FAR struct pnut_sms_count_s *count);

#endif /* __PNUT_OS_LIB_PNUT_SMS_H */
