/****************************************************************************
 * pnut-os/src/ui/describe.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* What the system UI says of the device's state, in a line or a word: the
 * text Settings shows under Wi-Fi and Cellular, the header's meters, the
 * date.  The words are text.h's.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include <pnut/msg.h>

#include "describe.h"
#include "text.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A network's strength: strong from -60 dBm, fair from -75 */

#define DESCRIBE_STRONG  (-60)
#define DESCRIBE_FAIR    (-75)

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The short names, translated where they are used (RFC 0017) */

static FAR const char * const g_weekdays[7] =
{
  NC_("weekday-short", "Sun"), NC_("weekday-short", "Mon"),
  NC_("weekday-short", "Tue"), NC_("weekday-short", "Wed"),
  NC_("weekday-short", "Thu"), NC_("weekday-short", "Fri"),
  NC_("weekday-short", "Sat")
};

/* The months' names in full, as a calendar's heading (Cat-Date), and the
 * weekdays' initials, from Monday (Cat-Date's)
 */

static FAR const char * const g_months_long[12] =
{
  NC_("month-long", "January"), NC_("month-long", "February"),
  NC_("month-long", "March"), NC_("month-long", "April"),
  NC_("month-long", "May"), NC_("month-long", "June"),
  NC_("month-long", "July"), NC_("month-long", "August"),
  NC_("month-long", "September"), NC_("month-long", "October"),
  NC_("month-long", "November"), NC_("month-long", "December")
};

/* Each its own context: English's initials repeat (T, S), others' may
 * not
 */

static FAR const char * const g_initials[7] =
{
  NC_("initial-monday", "M"), NC_("initial-tuesday", "T"),
  NC_("initial-wednesday", "W"), NC_("initial-thursday", "T"),
  NC_("initial-friday", "F"), NC_("initial-saturday", "S"),
  NC_("initial-sunday", "S")
};

static FAR const char * const g_months[12] =
{
  NC_("month-short", "Jan"), NC_("month-short", "Feb"),
  NC_("month-short", "Mar"), NC_("month-short", "Apr"),
  NC_("month-short", "May"), NC_("month-short", "Jun"),
  NC_("month-short", "Jul"), NC_("month-short", "Aug"),
  NC_("month-short", "Sep"), NC_("month-short", "Oct"),
  NC_("month-short", "Nov"), NC_("month-short", "Dec")
};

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
  return ui_trk(g_weekdays[wday >= 0 && wday < 7 ? wday : 0]);
}

static FAR const char *describe_month(int mon)
{
  return ui_trk(g_months[mon >= 0 && mon < 12 ? mon : 0]);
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

/* Whether a name's character is drawn as it is: one the fonts have
 * (tools/mkfont.py's TEXT), visible (not U+00A0 nor U+00AD), and not the
 * backslash that \xNN starts with.  Anything else (controls, invisible
 * and direction-changing characters, letters the fonts lack and would draw
 * as nothing) could make one network's name look like another's.
 */

static bool describe_drawn(uint32_t cp)
{
  static const uint16_t more[] =
  {
    0x2013, 0x2014, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2026,
    0x20ac, 0x2190, 0x2192
  };

  size_t i;

  if ((cp >= 0x20 && cp < 0x7f && cp != '\\') ||
      (cp > 0xa0 && cp <= 0x17f && cp != 0xad))
    {
      return true;
    }

  for (i = 0; i < sizeof(more) / sizeof(more[0]); i++)
    {
      if (cp == more[i])
        {
          return true;
        }
    }

  return false;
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
  mon = mon >= 0 && mon < 12 ? mon : 0;
  return full ? ui_trk(g_months_long[mon]) : describe_month(mon);
}

FAR const char *describe_initial(int i)
{
  return ui_trk(g_initials[i >= 0 && i < 7 ? i : 0]);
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
  FAR const char *month = describe_month(at->tm_mon);
  int n;

  if (at->tm_year == now->tm_year && at->tm_yday == now->tm_yday)
    {
      return describe_clock(at, buf, size);
    }

  n = at->tm_year == now->tm_year ?
      snprintf(buf, size, UI_T_STAMP_TIME, at->tm_mday, month,
               at->tm_hour, at->tm_min) :
      snprintf(buf, size, UI_T_STAMP_YEAR, at->tm_mday, month,
               at->tm_year + 1900);
  return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}

size_t describe_when(FAR const struct tm *now, FAR const struct tm *at,
                     FAR char *buf, size_t size)
{
  int n;

  if (at->tm_year == now->tm_year && at->tm_yday == now->tm_yday)
    {
      return describe_clock(at, buf, size);
    }

  n = at->tm_year == now->tm_year ?
      snprintf(buf, size, UI_T_DAY, at->tm_mday,
               describe_month(at->tm_mon)) :
      snprintf(buf, size, "%d", at->tm_year + 1900);
  return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}

size_t describe_clock(FAR const struct tm *tm, FAR char *buf, size_t size)
{
  int n = snprintf(buf, size, "%02d:%02d", tm->tm_hour, tm->tm_min);

  return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}

size_t describe_name(FAR const char *name, FAR char *buf, size_t size)
{
  FAR const uint8_t *p = (FAR const uint8_t *)name;
  size_t o = 0;
  int len;
  int i;

  while (*p != '\0')
    {
      len = describe_utf8(p);
      if (len > 0 && describe_drawn(describe_point(p, len)))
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
