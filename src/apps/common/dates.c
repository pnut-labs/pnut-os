/****************************************************************************
 * pnut-os/src/apps/common/dates.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include "dates.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool dates_leap(int year)
{
  return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int dates_mdays(int year, int month)
{
  static const uint8_t mdays[12] =
  {
    31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
  };

  if (month < 1 || month > 12)
    {
      return 0;
    }

  return mdays[month - 1] + (month == 2 && dates_leap(year));
}

uint32_t dates_make(int year, int month, int day)
{
  if (year < 1 || year > 9999 || day < 1 ||
      day > dates_mdays(year, month))
    {
      return 0;
    }

  return (uint32_t)year * 10000 + (uint32_t)month * 100 + (uint32_t)day;
}

bool dates_valid(uint32_t date)
{
  return date != 0 &&
         dates_make(DATES_YEAR(date), DATES_MONTH(date),
                    DATES_DAY(date)) == date;
}

/* Howard Hinnant's days_from_civil() and civil_from_days() */

int32_t dates_days(uint32_t date)
{
  int32_t y = DATES_YEAR(date);
  int32_t m = DATES_MONTH(date);
  int32_t d = DATES_DAY(date);
  int32_t era;
  int32_t yoe;
  int32_t doy;
  int32_t doe;

  y  -= m <= 2;
  era = (y >= 0 ? y : y - 399) / 400;
  yoe = y - era * 400;
  doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

uint32_t dates_date(int32_t days)
{
  int32_t z = days + 719468;
  int32_t era;
  int32_t doe;
  int32_t yoe;
  int32_t doy;
  int32_t mp;
  int32_t y;
  int32_t m;
  int32_t d;

  era = (z >= 0 ? z : z - 146096) / 146097;
  doe = z - era * 146097;
  yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  mp  = (5 * doy + 2) / 153;
  d   = doy - (153 * mp + 2) / 5 + 1;
  m   = mp + (mp < 10 ? 3 : -9);
  y   = yoe + era * 400 + (m <= 2);
  return dates_make(y, m, d);
}

int dates_wday(int32_t days)
{
  /* 1970-01-01 was a Thursday */

  int32_t w = (days + 4) % 7;

  return w < 0 ? w + 7 : w;
}

uint32_t dates_add(uint32_t date, int32_t n)
{
  return dates_date(dates_days(date) + n);
}
