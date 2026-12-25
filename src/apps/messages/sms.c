/****************************************************************************
 * pnut-os/src/apps/messages/sms.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* An SMS's length as Msg-Spec counts it (M11), by libpnut's count
 * (pnut/sms.h).  Text is always sent as typed: this only counts.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>

#include <pnut/sms.h>

#include "msgapp.h"

/****************************************************************************
 * Public Functions
 ****************************************************************************/

size_t msgapp_sms_count(FAR const char *text, FAR char *buf, size_t size)
{
  struct pnut_sms_count_s count;
  int n;

  pnut_sms_count(text, &count);
  n = snprintf(buf, size, "%lu/%lu", (unsigned long)count.used,
               (unsigned long)count.limit);
  return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}
