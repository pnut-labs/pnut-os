/****************************************************************************
 * pnut-os/src/lib/sms.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stddef.h>
#include <string.h>

#include <pnut/sms.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A part's septets and UTF-16 units: alone, and with the header that
 * joins it to others
 */

#define SMS_SEPTETS         160
#define SMS_SEPTETS_JOINED  153
#define SMS_UNITS           70
#define SMS_UNITS_JOINED    67

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* GSM 03.38's basic alphabet beyond printable ASCII, as code points, ESC
 * (0x1b) left out
 */

static const uint16_t g_sms_gsm[] =
{
  0x40, 0xa3, 0x24, 0xa5, 0xe8, 0xe9, 0xf9, 0xec,
  0xf2, 0xc7, 0x0a, 0xd8, 0xf8, 0x0d, 0xc5, 0xe5,
  0x394, 0x5f, 0x3a6, 0x393, 0x39b, 0x3a9, 0x3a0, 0x3a8,
  0x3a3, 0x398, 0x39e, 0xc6, 0xe6, 0xdf, 0xc9, 0xa4,
  0xa1, 0xc4, 0xd6, 0xd1, 0xdc, 0xa7, 0xbf, 0xe4,
  0xf6, 0xf1, 0xfc, 0xe0
};

/* Its extension table: two septets each */

static const uint16_t g_sms_ext[] =
{
  0x0c, 0x5e, 0x7b, 0x7d, 0x5c, 0x5b, 0x7e, 0x5d, 0x7c, 0x20ac
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool sms_in(FAR const uint16_t *set, size_t n, uint32_t cp)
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

/****************************************************************************
 * Name: sms_septets
 *
 * Description:
 *   Septets for a code point in GSM's alphabet: 1, 2, or 0 for none.
 *   Printable ASCII is in it, but for the backtick; its extension's
 *   characters take two.
 *
 ****************************************************************************/

static uint32_t sms_septets(uint32_t cp)
{
  if (sms_in(g_sms_ext, sizeof(g_sms_ext) / sizeof(g_sms_ext[0]), cp))
    {
      return 2;
    }

  if (cp >= 0x20 && cp <= 0x7e)
    {
      return cp == 0x60 ? 0 : 1;
    }

  return sms_in(g_sms_gsm, sizeof(g_sms_gsm) / sizeof(g_sms_gsm[0]), cp) ?
         1 : 0;
}

/****************************************************************************
 * Name: sms_utf8
 *
 * Description:
 *   The next code point of UTF-8 text; an invalid byte counts as itself.
 *   Invalid as for Telephony, which sends the text: overlong forms,
 *   surrogates and what Unicode does not have too.
 *
 ****************************************************************************/

static uint32_t sms_utf8(FAR const char **p)
{
  static const uint32_t least[4] =
  {
    0, 0x80, 0x800, 0x10000
  };

  FAR const uint8_t *s = (FAR const uint8_t *)*p;
  uint32_t cp = s[0];
  int n = cp < 0x80 || cp >= 0xf8 ? 0 : cp >= 0xf0 ? 3 : cp >= 0xe0 ? 2 :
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

  if (cp < least[n] || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
    {
      *p += 1;
      return s[0];
    }

  *p += n + 1;
  return cp;
}

/****************************************************************************
 * Name: sms_put
 *
 * Description:
 *   A character of n septets or units put into the last of the joined
 *   parts, or into one more when it does not fit there.
 *
 ****************************************************************************/

static void sms_put(uint32_t n, uint32_t room, FAR uint32_t *parts,
                    FAR uint32_t *last)
{
  if (*last + n > room)
    {
      (*parts)++;
      *last = 0;
    }

  *last += n;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void pnut_sms_count(FAR const char *text, FAR struct pnut_sms_count_s *count)
{
  uint32_t septets = 0;
  uint32_t sparts = 1;
  uint32_t slast = 0;
  uint32_t units = 0;
  uint32_t uparts = 1;
  uint32_t ulast = 0;
  uint32_t single;
  uint32_t joined;
  uint32_t cp;
  uint32_t s;
  uint32_t u;

  memset(count, 0, sizeof(*count));
  while (*text != '\0')
    {
      cp = sms_utf8(&text);
      s  = sms_septets(cp);
      u  = cp > 0xffff ? 2 : 1;
      count->ucs2 = count->ucs2 || s == 0;
      septets += s;
      units   += u;
      sms_put(s, SMS_SEPTETS_JOINED, &sparts, &slast);
      sms_put(u, SMS_UNITS_JOINED, &uparts, &ulast);
    }

  single = count->ucs2 ? SMS_UNITS : SMS_SEPTETS;
  joined = count->ucs2 ? SMS_UNITS_JOINED : SMS_SEPTETS_JOINED;
  count->used = count->ucs2 ? units : septets;
  if (count->used <= single)
    {
      count->parts = 1;
      count->limit = single;
    }
  else
    {
      count->parts = count->ucs2 ? uparts : sparts;
      count->limit = count->parts * joined;
    }
}
