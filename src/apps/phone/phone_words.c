/****************************************************************************
 * pnut-os/src/apps/phone/phone_words.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Phone app's own words: a call as Recent says it.  Those that Messages
 * says too are in ../common/words.c.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>

#include "phoneapp.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static size_t phone_done(int n, size_t size)
{
  return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

size_t phoneapp_describe(FAR const pnut_contacts_call_t *call,
                         FAR char *out, size_t size)
{
  char length[24];
  bool in = call->direction == PNUT_CONTACTS_CALL_DIRECTION_IN;

  switch (call->result)
    {
      case PNUT_CONTACTS_CALL_RESULT_MISSED:
        return phone_done(snprintf(out, size, "%s", _("Missed")), size);

      case PNUT_CONTACTS_CALL_RESULT_DECLINED:
        return phone_done(snprintf(out, size, "%s", _("Declined")), size);

      case PNUT_CONTACTS_CALL_RESULT_UNANSWERED:
        return phone_done(snprintf(out, size, "%s",
                                   _("Outgoing \xc2\xb7 no answer")),
                          size);

      default:
        break;
    }

  if (call->seconds < 60)
    {
      snprintf(length, sizeof(length), _("%u s"),
               (unsigned int)call->seconds);
    }
  else
    {
      snprintf(length, sizeof(length), _("%u min"),
               (unsigned int)((call->seconds + 30) / 60));
    }

  return phone_done(snprintf(out, size, in ? _("Incoming \xc2\xb7 %s") :
                             _("Outgoing \xc2\xb7 %s"), length), size);
}
