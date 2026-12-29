/****************************************************************************
 * pnut-os/src/lib/include/pnut/units.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_LIB_PNUT_UNITS_H
#define __PNUT_OS_LIB_PNUT_UNITS_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Measures in an app's own text ("Feels 1° · wind 5 m/s"), written in the
 * owner's units (RFC 0017, RFC 0037).  A program keeps and sends measures
 * in metric units, as whole numbers with their decimals: 124 with 1
 * decimal is 12.4.  To write one:
 *
 *   to = pnut_units_for(&units, PNUT_UNIT_MPS);
 *   v  = pnut_unit_convert(wind, 1, PNUT_UNIT_MPS, 0, to);
 *   pnut_unit_format(buf, sizeof(buf), v, 0, to, units.decimal);
 *
 * units are the owner's; or an app's own, for a setting of its own
 * (RFC 0017).  Without floating point.
 */

/* The largest value converted, as given, with its decimals or without */

#define PNUT_UNIT_VALUE_MAX  10000000

/* A measure written, with its NUL, at most: the number, a space and the
 * unit's name in any language
 */

#define PNUT_UNIT_TEXT_MAX   32

/****************************************************************************
 * Public Types
 ****************************************************************************/

enum pnut_unit_e
{
  PNUT_UNIT_C = 0,                /* A temperature: degrees Celsius */
  PNUT_UNIT_F,                    /* ... Fahrenheit */
  PNUT_UNIT_MPS,                  /* A speed: metres a second */
  PNUT_UNIT_KMH,                  /* ... kilometres an hour */
  PNUT_UNIT_MPH,                  /* ... miles an hour */
  PNUT_UNIT_KN,                   /* ... knots */
  PNUT_UNIT_MM,                   /* A length: millimetres (rain) */
  PNUT_UNIT_CM,                   /* ... centimetres (snow) */
  PNUT_UNIT_M,                    /* ... metres (a height) */
  PNUT_UNIT_IN,                   /* ... inches */
  PNUT_UNIT_FT,                   /* ... feet */
  PNUT_UNIT_HPA,                  /* A pressure: hectopascals */
  PNUT_UNIT_MMHG,                 /* ... millimetres of mercury */
  PNUT_UNIT_INHG,                 /* ... inches of mercury */
  PNUT_UNITS
};

/* The units measures are shown in: one for each kind of measure, and the
 * decimal sign.  length is PNUT_UNIT_MM for millimetres, centimetres and
 * metres, or PNUT_UNIT_IN for inches and feet.
 */

struct pnut_units_s
{
  uint8_t temperature;            /* PNUT_UNIT_C or _F */
  uint8_t speed;                  /* PNUT_UNIT_MPS, _KMH, _MPH or _KN */
  uint8_t length;                 /* PNUT_UNIT_MM or _IN */
  uint8_t pressure;               /* PNUT_UNIT_HPA, _MMHG or _INHG */
  char decimal;                   /* '.' or ',' */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

#ifdef __cplusplus
extern "C"
{
#endif

/* Metric units and a '.': an app's until the system UI's Welcome gives
 * the owner's (RFC 0037)
 */

void pnut_units_metric(FAR struct pnut_units_s *units);

/* The unit to show a measure in, given the metric unit it is kept in:
 * PNUT_UNIT_C, _MPS, _MM, _CM, _M or _HPA (any other is itself).  In
 * inches and feet, millimetres and centimetres show in inches, metres in
 * feet.
 */

int pnut_units_for(FAR const struct pnut_units_s *units, int metric);

/****************************************************************************
 * Name: pnut_unit_convert
 *
 * Description:
 *   A measure in another unit of its kind, rounded to the nearest, half
 *   away from zero.
 *
 * Input Parameters:
 *   value - In unit from, times 10 to the power decimals: up to
 *           PNUT_UNIT_VALUE_MAX either side of zero; a larger one counts
 *           as that.
 *   in    - Its decimals, 0 to 3.
 *   from  - Its unit (enum pnut_unit_e).
 *   out   - The answer's decimals, 0 to 3.
 *   to    - The answer's unit.
 *
 * Returned Value:
 *   The measure in unit to, with out decimals; 0 for units of different
 *   kinds, or none such.
 *
 ****************************************************************************/

int32_t pnut_unit_convert(int32_t value, int in, int from, int out,
                          int to);

/* A unit's short name in the owner's language ("°C", "km/h"), from the
 * library's catalogue (PNUT_DAYNAMES_DOMAIN); never freed; "" for none
 * such
 */

FAR const char *pnut_unit_name(int unit);

/****************************************************************************
 * Name: pnut_unit_format
 *
 * Description:
 *   A measure as the owner reads it: "12.5 m/s", "4 mm"; a temperature
 *   with its degree sign alone, as the system's boards write one, "4°".
 *   Below zero it has a minus (U+2212); a zero never.
 *
 * Input Parameters:
 *   buf      - PNUT_UNIT_TEXT_MAX holds any.
 *   value    - The measure in unit, with its decimals, 0 to 3.
 *   decimal  - The decimal sign.
 *
 * Returned Value:
 *   buf.
 *
 ****************************************************************************/

FAR char *pnut_unit_format(FAR char *buf, size_t size, int32_t value,
                           int decimals, int unit, char decimal);

#ifdef __cplusplus
}
#endif

#endif /* __PNUT_OS_LIB_PNUT_UNITS_H */
