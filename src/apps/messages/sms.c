/****************************************************************************
 * pnut-os/src/apps/messages/sms.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* An SMS's length as Msg-Spec counts it (M11): 160 characters of GSM
 * 03.38's alphabet, or 70 UTF-16 units once the text has a letter
 * outside it (Polish letters, any Cyrillic); longer texts split into
 * parts of 153 or 67.  The extension table's characters take two
 * septets.  Text is always sent as typed: this only counts.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>

#include "msgapp.h"

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* GSM 03.38's basic alphabet beyond printable ASCII, as code points, ESC
 * (0x1b) left out
 */

static const uint16_t g_msgapp_gsm[] =
{
  0x40, 0xa3, 0x24, 0xa5, 0xe8, 0xe9, 0xf9, 0xec,
  0xf2, 0xc7, 0x0a, 0xd8, 0xf8, 0x0d, 0xc5, 0xe5,
  0x394, 0x5f, 0x3a6, 0x393, 0x39b, 0x3a9, 0x3a0, 0x3a8,
  0x3a3, 0x398, 0x39e, 0xc6, 0xe6, 0xdf, 0xc9, 0xa4,
  0xa1, 0xc4, 0xd6, 0xd1, 0xdc, 0xa7, 0xbf, 0xe4,
  0xf6, 0xf1, 0xfc, 0xe0
};

/* Its extension table: two septets each */

static const uint16_t g_msgapp_gsm_ext[] =
{
  0x0c, 0x5e, 0x7b, 0x7d, 0x5c, 0x5b, 0x7e, 0x5d, 0x7c, 0x20ac
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool msgapp_in(FAR const uint16_t *set, size_t n, uint32_t cp)
{
  size_t i;

  for (i = 0; i < n; i++)
    {
      if (set[i] == cp)
        {
          return true;
        }
    }

  return false;
}

/* Septets for a code point in GSM's alphabet: 1, 2, or 0 for none.
 * Printable ASCII is in it, but for the backtick; its extension's
 * characters take two.
 */

static int msgapp_septets(uint32_t cp)
{
  if (msgapp_in(g_msgapp_gsm_ext, sizeof(g_msgapp_gsm_ext) /
                sizeof(g_msgapp_gsm_ext[0]), cp))
    {
      return 2;
    }

  if (cp >= 0x20 && cp <= 0x7e)
    {
      return cp == 0x60 ? 0 : 1;
    }

  return msgapp_in(g_msgapp_gsm, sizeof(g_msgapp_gsm) /
                   sizeof(g_msgapp_gsm[0]), cp) ? 1 : 0;
}

/* The next code point of UTF-8 text; an invalid byte counts as itself */

static uint32_t msgapp_utf8(FAR const char **p)
{
  FAR const uint8_t *s = (FAR const uint8_t *)*p;
  uint32_t cp = s[0];
  int n = cp < 0x80 ? 0 : cp >= 0xf0 ? 3 : cp >= 0xe0 ? 2 :
          cp >= 0xc0 ? 1 : 0;
  int i;

  cp &= n == 3 ? 0x07 : n == 2 ? 0x0f : n == 1 ? 0x1f : 0xff;
  for (i = 1; i <= n; i++)
    {
      if ((s[i] & 0xc0) != 0x80)
        {
          *p += 1;
          return s[0];
        }

      cp = (cp << 6) | (s[i] & 0x3f);
    }

  *p += n + 1;
  return cp;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

size_t msgapp_sms_count(FAR const char *text, FAR char *buf, size_t size)
{
  uint32_t septets = 0;
  uint32_t units = 0;
  uint32_t used;
  uint32_t limit;
  bool gsm = true;
  uint32_t cp;
  int s;
  int n;

  while (*text != '\0')
    {
      cp = msgapp_utf8(&text);
      s = msgapp_septets(cp);
      if (s == 0)
        {
          gsm = false;
        }

      septets += s;
      units += cp > 0xffff ? 2 : 1;
    }

  used  = gsm ? septets : units;
  limit = gsm ? 160 : 70;
  if (used > limit)
    {
      limit = gsm ? 153 : 67;
      limit = (used + limit - 1) / limit * limit;
    }

  n = snprintf(buf, size, "%lu/%lu", (unsigned long)used,
               (unsigned long)limit);
  return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}
