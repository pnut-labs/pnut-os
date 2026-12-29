/****************************************************************************
 * pnut-os/src/lib/units.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Measures in the owner's units (pnut/units.h): each unit as a fraction of
 * its kind's metric one, so that a conversion is one multiplication and
 * one division of whole numbers.  The names are in the library's own
 * catalogue, as the days' are (daynames.c), whatever the program's is.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <pnut/compiler.h>        /* First: the configuration, on NuttX */

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include <pnut/daynames.h>
#include <pnut/units.h>

#ifdef CONFIG_LIBC_LOCALE_GETTEXT
#  include <libintl.h>
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A name kept in a table, in its context: gettext's key; tools/i18n.py
 * finds the marks
 */

#define NC_(c, s)  c "\004" s

#define UNITS_DECIMALS  3         /* Of a value, at most */

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A unit: one of it is num/den of its kind's first (a kind is known by
 * that first unit)
 */

struct unit_s
{
  FAR const char *name;
  uint8_t kind;
  int32_t num;
  int32_t den;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The fractions multiply within 64 bits for PNUT_UNIT_VALUE_MAX and three
 * decimals: worst, mmHg to inHg, 10^7 x 66661 x 10^4 x 10^3.  mmHg is
 * 133.322 Pa and inHg 3386.39 Pa to as many digits as that leaves, more
 * than any barometer has.
 */

static const struct unit_s g_units[PNUT_UNITS] =
{
  { NC_("unit", "\xc2\xb0""C"), PNUT_UNIT_C, 1, 1 },
  { NC_("unit", "\xc2\xb0""F"), PNUT_UNIT_C, 5, 9 },
  { NC_("unit", "m/s"), PNUT_UNIT_MPS, 1, 1 },
  { NC_("unit", "km/h"), PNUT_UNIT_MPS, 5, 18 },
  { NC_("unit", "mph"), PNUT_UNIT_MPS, 1397, 3125 },
  { NC_("unit", "kn"), PNUT_UNIT_MPS, 463, 900 },
  { NC_("unit", "mm"), PNUT_UNIT_MM, 1, 1 },
  { NC_("unit", "cm"), PNUT_UNIT_MM, 10, 1 },
  { NC_("unit", "m"), PNUT_UNIT_MM, 1000, 1 },
  { NC_("unit", "in"), PNUT_UNIT_MM, 127, 5 },
  { NC_("unit", "ft"), PNUT_UNIT_MM, 1524, 5 },
  { NC_("unit", "hPa"), PNUT_UNIT_HPA, 1, 1 },
  { NC_("unit", "mmHg"), PNUT_UNIT_HPA, 66661, 50000 },
  { NC_("unit", "inHg"), PNUT_UNIT_HPA, 338639, 10000 }
};

static const int32_t g_ten[UNITS_DECIMALS + 1] =
{
  1, 10, 100, 1000
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool units_good(int unit)
{
  return unit >= 0 && unit < PNUT_UNITS;
}

static int units_decimals(int n)
{
  return n < 0 ? 0 : n > UNITS_DECIMALS ? UNITS_DECIMALS : n;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void pnut_units_metric(FAR struct pnut_units_s *units)
{
  units->temperature = PNUT_UNIT_C;
  units->speed       = PNUT_UNIT_MPS;
  units->length      = PNUT_UNIT_MM;
  units->pressure    = PNUT_UNIT_HPA;
  units->decimal     = '.';
}

int pnut_units_for(FAR const struct pnut_units_s *units, int metric)
{
  switch (metric)
    {
      case PNUT_UNIT_C:
        return units->temperature;

      case PNUT_UNIT_MPS:
        return units->speed;

      case PNUT_UNIT_MM:
      case PNUT_UNIT_CM:
        return units->length == PNUT_UNIT_IN ? PNUT_UNIT_IN : metric;

      case PNUT_UNIT_M:
        return units->length == PNUT_UNIT_IN ? PNUT_UNIT_FT : metric;

      case PNUT_UNIT_HPA:
        return units->pressure;

      default:
        return metric;
    }
}

int32_t pnut_unit_convert(int32_t value, int in, int from, int out,
                          int to)
{
  int64_t num;
  int64_t den;
  int64_t v;

  if (!units_good(from) || !units_good(to) ||
      g_units[from].kind != g_units[to].kind)
    {
      return 0;
    }

  in  = units_decimals(in);
  out = units_decimals(out);
  v   = value > PNUT_UNIT_VALUE_MAX ? PNUT_UNIT_VALUE_MAX :
        value < -PNUT_UNIT_VALUE_MAX ? -PNUT_UNIT_VALUE_MAX : value;

  /* 0 °C is 32 °F: the only units whose zeros differ */

  if (from == PNUT_UNIT_F && to == PNUT_UNIT_C)
    {
      v -= 32 * g_ten[in];
    }

  num = v * g_units[from].num * g_units[to].den * g_ten[out];
  den = (int64_t)g_units[from].den * g_units[to].num * g_ten[in];

  if (from == PNUT_UNIT_C && to == PNUT_UNIT_F)
    {
      num += 32 * g_ten[out] * den;
    }

  v = (num < 0 ? num - den / 2 : num + den / 2) / den;
  return v > INT32_MAX ? INT32_MAX : v < -INT32_MAX ? -INT32_MAX :
                                                      (int32_t)v;
}

FAR const char *pnut_unit_name(int unit)
{
  FAR const char *text;
#ifdef CONFIG_LIBC_LOCALE_GETTEXT
  FAR const char *t;
#endif

  if (!units_good(unit))
    {
      return "";
    }

  text = strchr(g_units[unit].name, '\004') + 1;
#ifdef CONFIG_LIBC_LOCALE_GETTEXT
  t = dgettext(PNUT_DAYNAMES_DOMAIN, g_units[unit].name);
  return t == g_units[unit].name ? text : t;
#else
  return text;
#endif
}

FAR char *pnut_unit_format(FAR char *buf, size_t size, int32_t value,
                           int decimals, int unit, char decimal)
{
  bool degree = units_good(unit) && g_units[unit].kind == PNUT_UNIT_C;
  FAR const char *minus = value < 0 ? "\xe2\x88\x92" : "";
  uint32_t v = value < 0 ? 0 - (uint32_t)value : (uint32_t)value;
  FAR const char *gap = degree ? "" : " ";
  FAR const char *name = degree ? "\xc2\xb0" : pnut_unit_name(unit);
  uint32_t ten;

  decimals = units_decimals(decimals);
  ten      = g_ten[decimals];
  if (decimals == 0)
    {
      snprintf(buf, size, "%s%" PRIu32 "%s%s", minus, v, gap, name);
    }
  else
    {
      snprintf(buf, size, "%s%" PRIu32 "%c%0*" PRIu32 "%s%s", minus,
               v / ten, decimal, decimals, v % ten, gap, name);
    }

  return buf;
}
