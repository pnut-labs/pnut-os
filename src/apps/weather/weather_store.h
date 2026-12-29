/****************************************************************************
 * pnut-os/src/apps/weather/weather_store.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_WEATHER_WEATHER_STORE_H
#define __PNUT_OS_APPS_WEATHER_WEATHER_STORE_H

/* Weather's files, in its data folder, not the cache, which Storage may
 * clear: the last good forecast of each place, which is what the owner has
 * with no connection; and the saved places with the settings.  Each is
 * small, in a form of its own with a version and a checksum, and written
 * whole beside the old one (pnut/file.h).
 *
 * Every function here blocks on the file system: call it from a job on the
 * loop's worker, or before the loop runs.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

#include "weather.h"
#include "weather_prefs.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define WEATHER_DATA       "/var/lib/apps/" WEATHER_APP_ID "/data"

#define WEATHER_PATH_MAX   96     /* A file's path, with its NUL */

/* The largest file: a forecast's (the places' and settings' is some 550
 * bytes at most)
 */

#define WEATHER_FILE_MAX   1152

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: weather_store_write
 *
 * Description:
 *   Keep a forecast as the place's last good one, in place of the one
 *   before.
 *
 * Input Parameters:
 *   dir - The folder, WEATHER_DATA; made if it is not there.
 *   id  - The place's (WEATHER_HERE, or a saved place's).
 *   w   - The forecast, checked (weather_check()).
 *
 * Returned Value:
 *   Zero (OK), or a negated errno value, the old file then as it was.
 *
 ****************************************************************************/

int weather_store_write(FAR const char *dir, uint8_t id,
                        FAR const struct weather_s *w);

/****************************************************************************
 * Name: weather_store_read
 *
 * Description:
 *   The last good forecast of a place.  A file that is damaged, cut short
 *   or of another version is as good as none: the next forecast replaces
 *   it.
 *
 * Input Parameters:
 *   dir   - The folder.
 *   place - The place.  A saved place's forecast must be for its position
 *           and height: a file left from another place is not shown as
 *           this one's.  Here's is for wherever Here last was (w->lat,
 *           w->lon).
 *   w     - Where to read it; weather_clear()ed on failure.
 *
 * Returned Value:
 *   Zero (OK); -ENOENT for none, -EBADMSG for one not good, -ESTALE for
 *   one of another place; the file system's.
 *
 ****************************************************************************/

int weather_store_read(FAR const char *dir,
                       FAR const struct weather_place_s *place,
                       FAR struct weather_s *w);

/* A place's forecast removed, with the place; zero (OK) if there was none */

int weather_store_remove(FAR const char *dir, uint8_t id);

/* The saved places and the settings, read and written the same way; the
 * defaults (weather_prefs_default()) when they cannot be read
 */

int weather_store_read_prefs(FAR const char *dir,
                             FAR struct weather_prefs_s *prefs);
int weather_store_write_prefs(FAR const char *dir,
                              FAR const struct weather_prefs_s *prefs);

#endif /* __PNUT_OS_APPS_WEATHER_WEATHER_STORE_H */
