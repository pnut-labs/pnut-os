/****************************************************************************
 * pnut-os/src/apps/netradio/netradio_store.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_NETRADIO_NETRADIO_STORE_H
#define __PNUT_OS_APPS_NETRADIO_NETRADIO_STORE_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdint.h>

#include <pnut/compiler.h>

#include "netradio_dir.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The Radio app's files, in its data folder: its favourites, and the
 * station it last asked Audio to play
 */

#define NETRADIO_DATA         "/var/lib/apps/org.pnut.netradio/data"
#define NETRADIO_FAVS_PATH    NETRADIO_DATA "/favourites"
#define NETRADIO_LAST_PATH    NETRADIO_DATA "/last"

#define NETRADIO_FAVOURITES   50    /* Favourites kept, at most */

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* The station last asked for: Audio's handle for its stream (0 before
 * Audio answered), and when it was asked, in ms of the monotonic clock (0
 * for not known)
 */

struct netradio_last_s
{
  struct netradio_station_s station;
  uint32_t handle;
  int64_t asked;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: netradio_store_read
 *
 * Description:
 *   Read a file of stations, as netradio_store_write() wrote it: a line of
 *   its kind, then a station a line, its fields apart by tabs (bitrate,
 *   country, uuid, URL, tags, name).  A line that does not hold (a field
 *   too long, a URL not http://) is left out.  A file not found is looked
 *   for as written beside it, path.new: NuttX removes the old file before
 *   it renames the new over it.
 *
 * Returned Value:
 *   The stations read, up to max; a negated errno value: -ENOENT for no
 *   file, -EINVAL for one of another kind.
 *
 ****************************************************************************/

int netradio_store_read(FAR const char *path,
                        FAR struct netradio_station_s *out, int max);

/* Write a file of stations whole: beside the old, renamed over it, its
 * folders made first; zero (OK) or a negated errno value
 */

int netradio_store_write(FAR const char *path,
                         FAR const struct netradio_station_s *list,
                         int count);

/* The station last asked for, read and written as above: a line of its
 * kind, a line of its handle and when, the station's line
 */

int netradio_store_read_last(FAR const char *path,
                             FAR struct netradio_last_s *last);
int netradio_store_write_last(FAR const char *path,
                              FAR const struct netradio_last_s *last);

/* The station of a list with that URL: its index, or -1 */

int netradio_store_find(FAR const struct netradio_station_s *list,
                        int count, FAR const char *url);

#endif /* __PNUT_OS_APPS_NETRADIO_NETRADIO_STORE_H */
