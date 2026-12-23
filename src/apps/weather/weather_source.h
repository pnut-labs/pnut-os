/****************************************************************************
 * pnut-os/src/apps/weather/weather_source.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_WEATHER_WEATHER_SOURCE_H
#define __PNUT_OS_APPS_WEATHER_WEATHER_SOURCE_H

/* Where forecasts come from: a service behind this table, so that another
 * takes over by a new file and a new row in weather_source.c, and no
 * screen, rule or stored file changes.  A source says what to ask for (a
 * URL) and reads the answer, as it comes, into weather.h's record;
 * weather_fetch.h does the asking.  It logs nothing, and keeps the
 * service's format, its units and its habits to itself.
 *
 * A reading: begin, then feed for each piece, then end once the body has
 * ended whole.  They run on the loop's worker (pnut_fetch_piece_t), so
 * they touch the reader and what begin was given, and nothing else.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

#include "weather.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The sources' ids, kept in each forecast's file: never reused */

#define WEATHER_SOURCE_OPENMETEO  1

/* A place search: the matches asked for, the fewest letters words have,
 * and the most bytes
 */

#define WEATHER_MATCHES           5
#define WEATHER_WORDS_MIN         2
#define WEATHER_WORDS_MAX         48

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* The places a search found, best first */

struct weather_matches_s
{
  struct weather_place_s places[WEATHER_MATCHES];
  int count;
};

struct weather_source_s
{
  uint8_t id;                     /* WEATHER_SOURCE_* */

  /* The credits its licence asks for, names shown as they are in every
   * language: the service, its data's licence, where its places' names
   * come from
   */

  FAR const char *credit;
  FAR const char *licence;
  FAR const char *places;

  /* The hosts it reaches: the manifest's [internet] names the same */

  FAR const char *const *hosts;
  size_t nhosts;

  /* The memory one reading needs, which the caller provides */

  size_t reader_size;

  /* The URL of a place's forecast, and of a search for words (trimmed,
   * within the limits above), its places' names wanted in lang ("en", "pl",
   * "fr"); zero (OK), or -ENAMETOOLONG
   */

  CODE int (*forecast_url)(FAR const struct weather_place_s *place,
                           FAR char *url, size_t size);
  CODE int (*search_url)(FAR const char *words, FAR const char *lang,
                         FAR char *url, size_t size);

  /* An answer to be read: a forecast into w, all of it but what it is for
   * (fetched, lat, lon, height); or a search's places into m
   */

  CODE void (*forecast_begin)(FAR void *reader, FAR struct weather_s *w);
  CODE void (*search_begin)(FAR void *reader,
                            FAR struct weather_matches_s *m);

  /* Its next bytes: zero (OK), or a negated errno value once they cannot
   * be this service's answer (a login page's first)
   */

  CODE int (*feed)(FAR void *reader, FAR const uint8_t *data, size_t len);

  /* Its end: zero (OK) for a whole answer, w or m filled in (a forecast is
   * then weather_check()'s to judge); -EBADMSG or the reading's error for
   * one cut short, or that says it failed
   */

  CODE int (*end)(FAR void *reader);
};

/****************************************************************************
 * Public Data
 ****************************************************************************/

extern const struct weather_source_s g_weather_openmeteo;

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The source in use; and the source by its id, for the credit of a
 * forecast kept from it: the one in use for an id not known
 */

FAR const struct weather_source_s *weather_source(void);
FAR const struct weather_source_s *weather_source_find(uint8_t id);

#endif /* __PNUT_OS_APPS_WEATHER_WEATHER_SOURCE_H */
