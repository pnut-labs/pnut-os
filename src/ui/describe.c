/****************************************************************************
 * pnut-os/src/ui/describe.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* What the system UI says of the device's state, in a line or a word: the
 * text Settings shows under Wi-Fi and Cellular, the header's meters, the
 * date.  The words are text.h's; the days' and months' names the
 * library's, which the apps share (pnut/daynames.h).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include <pnut/daynames.h>
#include <pnut/msg.h>

#include "describe.h"
#include "text.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A network's strength: strong from -60 dBm, fair from -75 */

#define DESCRIBE_STRONG  (-60)
#define DESCRIBE_FAIR    (-75)

/* 2024, as a struct tm's year: a time before it was taken before the clock
 * was set (NOTIF_TIME_KNOWN), so its weekday says nothing
 */

#define DESCRIBE_YEAR    124

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static size_t describe_put(FAR char *buf, size_t size, FAR const char *a,
                           FAR const char *b, FAR const char *c)
{
  int n = snprintf(buf, size, "%s%s%s", a, b != NULL ? b : "",
                   c != NULL ? c : "");

  return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}

/* A weekday's (0, Sunday) and a month's (0, January) short name */

static FAR const char *describe_weekday(int wday)
{
  return pnut_weekday_name(wday, PNUT_DAYNAME_SHORT);
}

static FAR const char *describe_month(int mon)
{
  return pnut_month_name(mon, PNUT_DAYNAME_SHORT);
}

/* Whether a time was on one of the six days before now's, where its
 * weekday alone says which day it was: the seventh has today's.  The days
 * are the calendar's, over New Year too, never 86400 s each: a day when
 * the clocks change has 23 or 25 hours.  A time to come is on none of
 * them.
 */

static bool describe_week(FAR const struct tm *now, FAR const struct tm *at)
{
  int days = now->tm_yday - at->tm_yday;

  if (at->tm_year < DESCRIBE_YEAR || at->tm_year > now->tm_year ||
      now->tm_year - at->tm_year > 1)
    {
      return false;
    }

  if (at->tm_year != now->tm_year)
    {
      /* The year before's own days: 366 with a 29 February */

      days += 337 + describe_days_in((unsigned int)at->tm_year + 1900, 2);
    }

  return days >= 1 && days <= 6;
}

/* Whether a time was in the year before now's and less than twelve months
 * ago, so that its day and month alone say which day it was; today's own
 * date, a year ago, would read as today.  The month and the day are
 * compared, never the day of the year, which a 29 February moves by one.
 */

static bool describe_past_year(FAR const struct tm *now,
                               FAR const struct tm *at)
{
  if (at->tm_year < DESCRIBE_YEAR || now->tm_year - at->tm_year != 1)
    {
      return false;
    }

  return at->tm_mon > now->tm_mon ||
         (at->tm_mon == now->tm_mon && at->tm_mday > now->tm_mday);
}

/* A day without its year, with its clock ("25 Dec 23:59") and without
 * ("25 Dec")
 */

static size_t describe_day_clock(FAR const struct tm *at, FAR char *buf,
                                 size_t size)
{
  int n;

  n = snprintf(buf, size, UI_T_STAMP_TIME, at->tm_mday,
               describe_month(at->tm_mon), at->tm_hour, at->tm_min);
  return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}

static size_t describe_day_month(FAR const struct tm *at, FAR char *buf,
                                 size_t size)
{
  int n;

  n = snprintf(buf, size, UI_T_DAY, at->tm_mday,
               describe_month(at->tm_mon));
  return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}

static FAR const char *describe_data(pnut_telephony_info_data_t data)
{
  switch (data)
    {
      case PNUT_TELEPHONY_INFO_DATA_DATA_ON:
        return UI_T_DATA_ON;

      case PNUT_TELEPHONY_INFO_DATA_CONNECTING:
        return UI_T_DATA_CONNECTING;

      case PNUT_TELEPHONY_INFO_DATA_DATA_FAILED:
        return UI_T_DATA_FAILED;

      case PNUT_TELEPHONY_INFO_DATA_DATA_STANDBY:
        return UI_T_DATA_STANDBY;

      default:
        return UI_T_DATA_OFF;
    }
}

static FAR const char *describe_sim(pnut_telephony_info_sim_t sim)
{
  switch (sim)
    {
      case PNUT_TELEPHONY_INFO_SIM_ABSENT:
        return UI_T_NO_SIM;

      case PNUT_TELEPHONY_INFO_SIM_NEEDS_PIN:
        return UI_T_SIM_LOCKED;

      case PNUT_TELEPHONY_INFO_SIM_NEEDS_PUK:
        return UI_T_SIM_PUK;

      case PNUT_TELEPHONY_INFO_SIM_BLOCKED:
        return UI_T_SIM_BLOCKED;

      case PNUT_TELEPHONY_INFO_SIM_SIM_FAILED:
        return UI_T_SIM_FAILED;

      case PNUT_TELEPHONY_INFO_SIM_SIM_UNKNOWN:
        return UI_T_STARTING;

      default:
        return NULL;
    }
}

/* A UTF-8 sequence's length, if it is one: the shortest form of a code
 * point up to U+10FFFF, no surrogate; 0 if not
 */

static int describe_utf8(FAR const uint8_t *p)
{
  int len;
  int i;

  len = p[0] < 0x80 ? 1 : p[0] >= 0xc2 && p[0] <= 0xdf ? 2 :
        (p[0] & 0xf0) == 0xe0 ? 3 : p[0] >= 0xf0 && p[0] <= 0xf4 ? 4 : 0;
  for (i = 1; i < len; i++)
    {
      if ((p[i] & 0xc0) != 0x80)
        {
          return 0;
        }
    }

  if ((len == 3 && p[0] == 0xe0 && p[1] < 0xa0) ||   /* Overlong */
      (len == 3 && p[0] == 0xed && p[1] >= 0xa0) ||  /* Surrogate */
      (len == 4 && p[0] == 0xf0 && p[1] < 0x90) ||   /* Overlong */
      (len == 4 && p[0] == 0xf4 && p[1] >= 0x90))    /* Over U+10FFFF */
    {
      return 0;
    }

  return len;
}

/* The length of a text snprintf() wrote into size bytes, n what it
 * returned: cut short, a character it cut in two taken off
 */

static size_t describe_whole(FAR char *buf, size_t size, int n)
{
  size_t len;
  size_t at;

  if (n < 0 || (size_t)n < size)
    {
      return n < 0 ? 0 : (size_t)n;
    }

  len = size - 1;
  at  = len;
  while (at > 0 && (buf[at - 1] & 0xc0) == 0x80)
    {
      at--;
    }

  if (at > 0 && describe_utf8((FAR const uint8_t *)buf + at - 1) == 0)
    {
      len = at - 1;
      buf[len] = '\0';
    }

  return len;
}

static uint32_t describe_point(FAR const uint8_t *p, int len)
{
  uint32_t cp = len == 1 ? p[0] : len == 2 ? p[0] & 0x1f :
                len == 3 ? p[0] & 0x0f : p[0] & 0x07;
  int i;

  for (i = 1; i < len; i++)
    {
      cp = cp << 6 | (p[i] & 0x3f);
    }

  return cp;
}

/* The Cyrillic of Russian, Ukrainian and Belarusian: U+0410-U+044F, and
 * Yo, Ukrainian Ie, I and Yi, Short U and Ghe with upturn, capital and
 * small
 */

static bool describe_cyrillic(uint32_t cp)
{
  return (cp >= 0x410 && cp <= 0x44f) || cp == 0x401 || cp == 0x451 ||
         cp == 0x404 || cp == 0x454 || cp == 0x406 || cp == 0x456 ||
         cp == 0x407 || cp == 0x457 || cp == 0x40e || cp == 0x45e ||
         cp == 0x490 || cp == 0x491;
}

/* A Latin letter: A-Z, a-z, and the letters of Latin-1 and Latin
 * Extended-A
 */

static bool describe_latin(uint32_t cp)
{
  return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') ||
         (cp >= 0xc0 && cp <= 0x17f && cp != 0xd7 && cp != 0xf7);
}

/* The characters a name may show, whatever the fonts have: printable
 * ASCII but the backslash that \xNN starts with; Latin-1 and Latin
 * Extended-A but the invisible U+00A0 and U+00AD; the Cyrillic above; and
 * a few marks.  Everything else is left out: controls, invisible and
 * direction-changing characters, other scripts, and marks that in a name
 * look like others (the minus sign like a hyphen, the translations' low
 * quotes like commas, their narrow no-break space like a space, #88).
 * An app's text may show those four as well (#227).
 */

static bool describe_allowed(uint32_t cp, bool text)
{
  static const uint16_t marks[] =
  {
    0x2013, 0x2014, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2026,
    0x20ac, 0x2190, 0x2192
  };

  size_t i;

  if ((cp >= 0x20 && cp < 0x7f && cp != '\\') ||
      (cp > 0xa0 && cp <= 0x17f && cp != 0xad) || describe_cyrillic(cp))
    {
      return true;
    }

  if (text && (cp == 0x201a || cp == 0x201e || cp == 0x202f ||
               cp == 0x2212))
    {
      return true;
    }

  for (i = 0; i < sizeof(marks) / sizeof(marks[0]); i++)
    {
      if (cp == marks[i])
        {
          return true;
        }
    }

  return false;
}

/* Whether a character is drawn as it is: an allowed one that every font
 * a name or a text may be drawn in has (the pack's text, bold and large,
 * Small for a sender or the status bar, big), itself or through its
 * fallback.  One a font lacks would draw as nothing there, and one name
 * could look like another's.
 */

static bool describe_drawn(uint32_t cp, bool text)
{
  return describe_allowed(cp, text) &&
         describe_font_draws(&g_ui_text, cp) &&
         describe_font_draws(&g_ui_text_bold, cp) &&
         describe_font_draws(&g_ui_large, cp) &&
         describe_font_draws(&g_ui_large_bold, cp) &&
         describe_font_draws(&g_ui_small, cp) &&
         describe_font_draws(&g_ui_big, cp);
}

/* The Cyrillic letters drawn as a Latin letter or a digit is, pixel for
 * pixel, in a Pnut face: most in all of them, Ze only in Pnut Large and
 * its bold, Em not in the bolds of the text and big, i not in Pnut Large
 * Bold.  One list for every pack, so that a name reads the same in each.
 * The capitals A, Ve, Ie, Ze, Ka, Em, En, O, Er, Es, Te and Ha
 * look like A B E 3 K M H O P C T X, and Io, I and Yi like E-diaeresis,
 * I and I-diaeresis; the small a, ie, o, er, es, u and ha like
 * a e o p c y x, and io, i and yi like e-diaeresis, i and i-diaeresis.
 * DINish Condensed draws two more so, its small ghe and pe (r and n):
 * left as they are, as its other look-alikes are.
 * tests/unit/test_ui_describe.c checks the fonts against this list.
 */

static bool describe_twin(uint32_t cp)
{
  static const uint16_t twins[] =
  {
    0x401, 0x406, 0x407, 0x410, 0x412, 0x415, 0x417, 0x41a, 0x41c, 0x41d,
    0x41e, 0x420, 0x421, 0x422, 0x425, 0x430, 0x435, 0x43e, 0x440, 0x441,
    0x443, 0x445, 0x451, 0x456, 0x457
  };

  size_t i;

  for (i = 0; i < sizeof(twins) / sizeof(twins[0]); i++)
    {
      if (cp == twins[i])
        {
          return true;
        }
    }

  return false;
}

/* What parts a name's words: a space, a tab, a line's end */

static bool describe_space(uint8_t c)
{
  return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

/* Whether the word starting at p (all up to the next space: "T-Mobile"
 * is one) could pass for another name: one mixing Latin and Cyrillic
 * letters, as "lilygo" with a Cyrillic "o" would; or one whose Cyrillic
 * letters are all drawn as Latin ones are ("HOME" or "O2" in Cyrillic).
 * Such a word's Cyrillic letters are shown as their bytes.
 */

static bool describe_lookalike(FAR const uint8_t *p)
{
  bool latin = false;
  bool cyrillic = false;
  bool other = false;
  uint32_t cp;
  int len;

  for (; *p != '\0' && !describe_space(*p); p += len)
    {
      len = describe_utf8(p);
      if (len == 0)
        {
          len = 1;                /* Not UTF-8: a byte, still the word's */
          continue;
        }

      cp = describe_point(p, len);
      latin = latin || describe_latin(cp);
      if (describe_cyrillic(cp))
        {
          cyrillic = true;
          other = other || !describe_twin(cp);
        }
    }

  return cyrillic && (latin || !other);
}

/* A name or a text as shown (describe_name(), describe_text()) */

static size_t describe_shown(FAR const char *in, FAR char *buf, size_t size,
                             bool text)
{
  FAR const uint8_t *p = (FAR const uint8_t *)in;
  bool word = false;
  bool lookalike = false;
  uint32_t cp;
  size_t o = 0;
  int len;
  int i;

  if (size == 0)
    {
      return 0;                   /* No room, not even for the NUL */
    }

  while (*p != '\0')
    {
      /* A name's word starts: whether it could pass for another's */

      if (describe_space(*p))
        {
          word = false;
        }
      else if (!word)
        {
          word = true;
          lookalike = !text && describe_lookalike(p);
        }

      len = describe_utf8(p);
      cp = len > 0 ? describe_point(p, len) : 0;
      if (len > 0 && describe_drawn(cp, text) &&
          !(word && lookalike && describe_cyrillic(cp)))
        {
          if (o + len + 1 > size)
            {
              break;
            }

          memcpy(buf + o, p, len);
          o += len;
          p += len;
          continue;
        }

      /* Not to be drawn as it is: its bytes, each as \xNN */

      len = len > 0 ? len : 1;
      if (o + 4 * len + 1 > size)
        {
          break;
        }

      for (i = 0; i < len; i++)
        {
          o += snprintf(buf + o, size - o, "\\x%02x", *p++);
        }
    }

  buf[o] = '\0';
  return o;
}

/* How a letter of Latin-1 or Latin Extended-A, from U+00C0 on, sorts: as
 * this small letter; of a ligature, its first
 */

static const char g_describe_plain[] =
  "aaaaaaaceeeeiiiidnooooo*ouuuuyts"
  "aaaaaaaceeeeiiiidnooooo/ouuuuyty"
  "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiiijjkkkllllllllll"
  "nnnnnnnnnoooooooorrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";

/* The Polish alphabet's own letters: how far each comes after its plain
 * one, 0 for any other letter
 */

static uint32_t describe_polish(uint32_t cp)
{
  switch (cp)
    {
      case 0x104:                 /* A with ogonek */
      case 0x105:
      case 0x106:                 /* C with acute */
      case 0x107:
      case 0x118:                 /* E with ogonek */
      case 0x119:
      case 0x141:                 /* L with stroke */
      case 0x142:
      case 0x143:                 /* N with acute */
      case 0x144:
      case 0x0d3:                 /* O with acute */
      case 0x0f3:
      case 0x15a:                 /* S with acute */
      case 0x15b:
      case 0x179:                 /* Z with acute */
      case 0x17a:
        return 1;

      case 0x17b:                 /* Z with dot above */
      case 0x17c:
        return 2;

      default:
        return 0;
    }
}

/* What a name's next letter weighs in a list's order, past which p goes;
 * 0 at its end.  second: a ligature's second letter, still to come, or 0.
 */

static uint32_t describe_weight(FAR const uint8_t **p, FAR char *second)
{
  uint32_t cp = (uint8_t)*second;
  int len;

  if (cp != 0)
    {
      *second = '\0';
      return cp << 2;
    }

  if (**p == '\0')
    {
      return 0;
    }

  len = describe_utf8(*p);
  cp  = len > 0 ? describe_point(*p, len) : **p;   /* Not UTF-8: a byte */
  *p += len > 0 ? len : 1;
  if (cp >= 'A' && cp <= 'Z')
    {
      cp += 'a' - 'A';
    }

  if (cp < 0xc0 || cp > 0x17f)
    {
      return cp << 2;
    }

  *second = cp == 0xc6 || cp == 0xe6 || cp == 0x152 || cp == 0x153 ? 'e' :
            cp == 0x132 || cp == 0x133 ? 'j' :
            cp == 0xdf ? 's' : '\0';
  return ((uint32_t)g_describe_plain[cp - 0xc0] << 2) + describe_polish(cp);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

size_t describe_wifi(FAR const pnut_wifi_info_t *w, FAR char *buf,
                     size_t size)
{
  char name[DESCRIBE_NAME_MAX];

  switch (w->state)
    {
      case PNUT_WIFI_INFO_STATE_ON:
        return describe_put(buf, size, UI_T_ON, NULL, NULL);

      case PNUT_WIFI_INFO_STATE_JOINING:
        describe_name(w->name, name, sizeof(name));
        return describe_put(buf, size, UI_T_JOINING,
                            name[0] != '\0' ? " " : NULL, name);

      case PNUT_WIFI_INFO_STATE_JOINED:
        describe_name(w->name, name, sizeof(name));
        return describe_put(buf, size, UI_T_ON, UI_DOT, name);

      default:
        return describe_put(buf, size, UI_T_OFF, NULL, NULL);
    }
}

size_t describe_cell(FAR const pnut_telephony_info_t *t, FAR char *buf,
                     size_t size)
{
  FAR const char *line;
  FAR const char *tech;

  switch (t->modem)
    {
      case PNUT_TELEPHONY_INFO_MODEM_ON:
        break;

      case PNUT_TELEPHONY_INFO_MODEM_STARTING:
        return describe_put(buf, size, UI_T_STARTING, NULL, NULL);

      case PNUT_TELEPHONY_INFO_MODEM_FAILED:
        return describe_put(buf, size, UI_T_MODEM_FAILED, NULL, NULL);

      default:
        line = t->reason == PNUT_TELEPHONY_INFO_REASON_NO_MODEM ?
               UI_T_NO_MODEM :
               t->reason == PNUT_TELEPHONY_INFO_REASON_NO_SIM ?
               UI_T_NO_SIM : UI_T_MODEM_OFF;
        return describe_put(buf, size, line, NULL, NULL);
    }

  line = describe_sim(t->sim);
  if (line != NULL)
    {
      return describe_put(buf, size, line, NULL, NULL);
    }

  switch (t->registration)
    {
      case PNUT_TELEPHONY_INFO_REGISTRATION_HOME:
      case PNUT_TELEPHONY_INFO_REGISTRATION_ROAMING:
        break;

      case PNUT_TELEPHONY_INFO_REGISTRATION_SEARCHING:
        return describe_put(buf, size, UI_T_SEARCHING, NULL, NULL);

      case PNUT_TELEPHONY_INFO_REGISTRATION_DENIED:
        return describe_put(buf, size, UI_T_REFUSED, NULL, NULL);

      default:
        return describe_put(buf, size, UI_T_NO_NETWORK, NULL, NULL);
    }

  tech = t->tech == PNUT_TELEPHONY_INFO_TECH_LTE ? UI_T_LTE :
         t->tech == PNUT_TELEPHONY_INFO_TECH_GSM ? UI_T_GSM : UI_T_NETWORK;
  return describe_put(buf, size, tech, UI_DOT, describe_data(t->data));
}

FAR const char *describe_strength(int32_t dbm)
{
  return dbm >= DESCRIBE_STRONG ? UI_T_STRONG :
         dbm >= DESCRIBE_FAIR ? UI_T_FAIR : UI_T_WEAK;
}

uint8_t describe_signal_steps(uint32_t bars)
{
  return bars >= 4 ? DESCRIBE_STEPS : (uint8_t)((bars * 5 + 2) / 4);
}

uint8_t describe_battery_steps(uint32_t level)
{
  return level >= 100 ? DESCRIBE_STEPS : (uint8_t)((level + 19) / 20);
}

size_t describe_date(FAR const struct tm *tm, FAR char *buf, size_t size)
{
  int n;

  n = snprintf(buf, size, UI_T_DATE, describe_weekday(tm->tm_wday),
               tm->tm_mday, describe_month(tm->tm_mon));
  return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}

FAR const char *describe_month_name(int mon, bool full)
{
  return pnut_month_name(mon, full ? PNUT_DAYNAME_FULL :
                                     PNUT_DAYNAME_SHORT);
}

FAR const char *describe_weekday_name(int wday)
{
  return describe_weekday(wday);
}

FAR const char *describe_initial(int i)
{
  /* From Monday; the library's, as struct tm's, from Sunday */

  return pnut_weekday_name(i >= 0 && i < 7 ? (i + 1) % 7 : 1,
                           PNUT_DAYNAME_INITIAL);
}

unsigned int describe_days_in(unsigned int year, unsigned int month)
{
  static const uint8_t days[12] =
  {
    31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
  };

  if (month < 1 || month > 12)
    {
      return 0;
    }

  return days[month - 1] + (month == 2 && year % 4 == 0 &&
                            (year % 100 != 0 || year % 400 == 0));
}

int describe_weekday_of(unsigned int year, unsigned int month,
                        unsigned int day)
{
  static const uint8_t offsets[12] =
  {
    0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4
  };

  /* Sakamoto's: January and February count in the year before */

  if (month < 1 || month > 12)
    {
      return 0;
    }

  year -= month < 3;
  return (int)((year + year / 4 - year / 100 + year / 400 +
                offsets[month - 1] + day) % 7);
}

size_t describe_day(unsigned int year, unsigned int month, unsigned int day,
                    FAR char *buf, size_t size)
{
  int n;

  n = snprintf(buf, size, UI_T_DAY_YEAR,
               describe_weekday(describe_weekday_of(year, month, day)),
               (int)day, describe_month((int)month - 1), (int)year);
  return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}

size_t describe_stamp(FAR const struct tm *now, FAR const struct tm *at,
                      FAR char *buf, size_t size)
{
  int n;

  if (at->tm_year == now->tm_year)
    {
      return at->tm_yday == now->tm_yday ?
             describe_clock(at, buf, size) :
             describe_day_clock(at, buf, size);
    }

  n = snprintf(buf, size, UI_T_STAMP_YEAR, at->tm_mday,
               describe_month(at->tm_mon), at->tm_year + 1900);
  return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}

size_t describe_stamp_week(FAR const struct tm *now,
                           FAR const struct tm *at, FAR char *buf,
                           size_t size)
{
  int n;

  if (!describe_week(now, at))
    {
      return describe_past_year(now, at) ?
             describe_day_clock(at, buf, size) :
             describe_stamp(now, at, buf, size);
    }

  n = snprintf(buf, size, UI_T_STAMP_WEEKDAY, describe_weekday(at->tm_wday),
               at->tm_hour, at->tm_min);
  return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}

size_t describe_at(FAR const struct tm *now, FAR const struct tm *at,
                   FAR char *buf, size_t size)
{
  int n;

  if (at->tm_year == now->tm_year)
    {
      return at->tm_yday == now->tm_yday ?
             describe_clock(at, buf, size) :
             describe_day_month(at, buf, size);
    }

  n = snprintf(buf, size, "%d", at->tm_year + 1900);
  return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}

size_t describe_when(FAR const struct tm *now, FAR const struct tm *at,
                     FAR char *buf, size_t size)
{
  if (describe_week(now, at))
    {
      return describe_put(buf, size, describe_weekday(at->tm_wday), NULL,
                          NULL);
    }

  return describe_past_year(now, at) ?
         describe_day_month(at, buf, size) :
         describe_at(now, at, buf, size);
}

size_t describe_days(FAR const struct tm *from, FAR const struct tm *to,
                     bool dates, FAR char *buf, size_t size)
{
  FAR const struct tm *at = from;
  char days[2][24];
  int n;
  int i;

  for (i = 0; i < 2; i++, at = to)
    {
      if (dates)
        {
          n = snprintf(days[i], sizeof(days[i]), UI_T_DAY, at->tm_mday,
                       describe_month(at->tm_mon));
        }
      else
        {
          n = snprintf(days[i], sizeof(days[i]), UI_T_WEEKDAY_DAY,
                       describe_weekday(at->tm_wday), at->tm_mday);
        }

      describe_whole(days[i], sizeof(days[i]), n);
    }

  if (from->tm_year == to->tm_year && from->tm_yday == to->tm_yday)
    {
      return describe_put(buf, size, days[0], NULL, NULL);
    }

  n = snprintf(buf, size, UI_T_CALL_SPAN, days[0], days[1]);
  return describe_whole(buf, size, n);
}

size_t describe_number(int64_t value, unsigned int decimals,
                       FAR const char *unit, FAR char *buf, size_t size)
{
  uint64_t rest = value < 0 ? 0 - (uint64_t)value : (uint64_t)value;
  FAR const char *sign = value < 0 ? "\xe2\x88\x92" : "";
  uint64_t one = 1;
  unsigned int i;
  int n;

  for (i = 0; i < decimals && i < 9; i++)
    {
      one *= 10;
    }

  if (one == 1)
    {
      n = snprintf(buf, size, "%s%" PRIu64 "%s", sign, rest, unit);
    }
  else
    {
      n = snprintf(buf, size, "%s%" PRIu64 "%s%0*" PRIu64 "%s", sign,
                   rest / one, UI_T_DECIMAL, (int)i, rest % one, unit);
    }

  return describe_whole(buf, size, n);
}

size_t describe_duration(uint32_t seconds, FAR char *buf, size_t size)
{
  unsigned int h = seconds / 3600;
  unsigned int m = seconds / 60 % 60;
  unsigned int s = seconds % 60;
  int n = h > 0 ? snprintf(buf, size, "%u:%02u:%02u", h, m, s) :
                  snprintf(buf, size, "%u:%02u", m, s);

  return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}

bool describe_time_ok(int64_t at)
{
  return at >= 0 && at <= DESCRIBE_TIME_MAX;
}

size_t describe_clock(FAR const struct tm *tm, FAR char *buf, size_t size)
{
  int n = snprintf(buf, size, "%02d:%02d", tm->tm_hour, tm->tm_min);

  return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}

bool describe_font_draws(FAR const lv_font_t *font, uint32_t cp)
{
  lv_font_glyph_dsc_t dsc;

  return lv_font_get_glyph_dsc(font, &dsc, cp, 0);
}

bool describe_text_draws(FAR const lv_font_t *font, FAR const char *text)
{
  FAR const uint8_t *p = (FAR const uint8_t *)text;
  int len;

  for (; *p != '\0'; p += len)
    {
      len = describe_utf8(p);
      if (len == 0 || !describe_font_draws(font, describe_point(p, len)))
        {
          return false;
        }
    }

  return true;
}

size_t describe_name(FAR const char *name, FAR char *buf, size_t size)
{
  return describe_shown(name, buf, size, false);
}

size_t describe_text(FAR const char *text, FAR char *buf, size_t size)
{
  return describe_shown(text, buf, size, true);
}

size_t describe_cut(FAR const char *text, FAR char *buf, size_t size)
{
  return describe_whole(buf, size, snprintf(buf, size, "%s", text));
}

int describe_order(FAR const char *a, FAR const char *b)
{
  FAR const uint8_t *p = (FAR const uint8_t *)a;
  FAR const uint8_t *q = (FAR const uint8_t *)b;
  char second[2] =
  {
    '\0', '\0'
  };

  uint32_t x;
  uint32_t y;

  do
    {
      x = describe_weight(&p, &second[0]);
      y = describe_weight(&q, &second[1]);
    }
  while (x == y && x != 0);

  return x != y ? (x < y ? -1 : 1) : strcmp(a, b);
}

FAR const char *describe_wifi_failure(int status, uint32_t code)
{
  switch (code)
    {
      case PNUT_WIFI_ERROR_CODE_OFF:
        return UI_T_WIFI_OFF;

      case PNUT_WIFI_ERROR_CODE_NO_RADIO:
        return UI_T_WIFI_NO_RADIO;

      case PNUT_WIFI_ERROR_CODE_NOT_FOUND:
        return UI_T_WIFI_NOT_FOUND;

      case PNUT_WIFI_ERROR_CODE_REFUSED:
        return UI_T_WIFI_REFUSED;

      case PNUT_WIFI_ERROR_CODE_NO_ADDRESS:
        return UI_T_WIFI_NO_ADDRESS;

      case PNUT_WIFI_ERROR_CODE_CANCELLED:
        return UI_T_WIFI_CANCELLED;

      default:
        return status == PNUT_STATUS_TIMEOUT ||
               status == PNUT_STATUS_UNAVAILABLE ? UI_T_WIFI_NO_ANSWER :
                                                   UI_T_WIFI_FAILED;
    }
}

size_t describe_operator(FAR const pnut_telephony_info_t *t, FAR char *buf,
                         size_t size)
{
  char name[DESCRIBE_NAME_MAX];

  if (t->modem != PNUT_TELEPHONY_INFO_MODEM_ON ||
      (t->registration != PNUT_TELEPHONY_INFO_REGISTRATION_HOME &&
       t->registration != PNUT_TELEPHONY_INFO_REGISTRATION_ROAMING))
    {
      return describe_cell(t, buf, size);
    }

  /* The network's own name: shown as a scanned one is */

  describe_name(t->operator_name, name, sizeof(name));
  return describe_put(buf, size, name[0] != '\0' ? name : UI_T_NETWORK,
                      UI_DOT,
                      t->registration ==
                      PNUT_TELEPHONY_INFO_REGISTRATION_HOME ?
                      UI_T_HOME_NETWORK : UI_T_ROAMING);
}

size_t describe_signal(FAR const pnut_telephony_info_t *t, FAR char *buf,
                       size_t size)
{
  size_t len;

  if (t->modem != PNUT_TELEPHONY_INFO_MODEM_ON ||
      (t->registration != PNUT_TELEPHONY_INFO_REGISTRATION_HOME &&
       t->registration != PNUT_TELEPHONY_INFO_REGISTRATION_ROAMING))
    {
      return describe_put(buf, size, UI_T_UNKNOWN, NULL, NULL);
    }

  len = snprintf(buf, size, UI_T_BARS,
                 (unsigned int)(t->bars > 4 ? 4 : t->bars));
  if (t->dbm != 0 && len < size)
    {
      len += snprintf(buf + len, size - len, "%s", UI_DOT);
      len += len < size ? snprintf(buf + len, size - len, UI_T_DBM,
                                   (int)t->dbm) : 0;
    }

  return len < size ? len : size - 1;
}

FAR const char *describe_sim_state(FAR const pnut_telephony_info_t *t)
{
  FAR const char *line;

  /* The modem off: the SIM is not read */

  if (t->modem != PNUT_TELEPHONY_INFO_MODEM_ON)
    {
      return UI_T_UNKNOWN;
    }

  line = describe_sim(t->sim);
  return line != NULL ? line : UI_T_SIM_READY;
}

size_t describe_heading(FAR const struct tm *tm, FAR char *buf,
                        size_t size)
{
  int n;

  n = snprintf(buf, size, UI_T_DAY_HEAD, describe_weekday(tm->tm_wday),
               tm->tm_mday, describe_month(tm->tm_mon));
  return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}
