/****************************************************************************
 * pnut-os/src/apps/netradio/netradio_dir.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_NETRADIO_NETRADIO_DIR_H
#define __PNUT_OS_APPS_NETRADIO_NETRADIO_DIR_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/http.h>

#include "netradio_json.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The Radio Browser directory (radio-browser.info): the name that lists
 * its servers, and the server asked when that list cannot be had
 */

#define NETRADIO_LOOKUP       "all.api.radio-browser.info"
#define NETRADIO_FALLBACK     "de1.api.radio-browser.info"

/* The client's name, as the directory's guidelines ask, and nothing else
 * about the device or its owner
 */

#define NETRADIO_AGENT        "pnut-radio/0.1"

#define NETRADIO_STATIONS     50    /* Stations of a list, at most */
#define NETRADIO_SERVERS      8     /* Servers chosen from */
#define NETRADIO_SEARCH_MAX   64    /* Search words, in bytes */

/* A station's fields, with their NUL: a name and tags longer are cut at a
 * whole character; a station whose URL is longer is left out
 */

#define NETRADIO_UUID_MAX     40
#define NETRADIO_NAME_MAX     96
#define NETRADIO_URL_MAX      256
#define NETRADIO_TAGS_MAX     64
#define NETRADIO_COUNTRY_MAX  4
#define NETRADIO_SERVER_MAX   64

/* The directory's timeouts, in milliseconds */

#define NETRADIO_CONNECT_MS   10000
#define NETRADIO_READ_MS      15000

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct netradio_station_s
{
  char uuid[NETRADIO_UUID_MAX];   /* stationuuid */
  char name[NETRADIO_NAME_MAX];
  char url[NETRADIO_URL_MAX];     /* url_resolved, else url: http:// */
  char tags[NETRADIO_TAGS_MAX];   /* Comma-separated */
  char country[NETRADIO_COUNTRY_MAX];
  uint16_t bitrate;               /* kbps; 0 when not known */
};

/* A client of the directory, for a worker thread (its calls block, as
 * pnut/http.h's): about 7 KB, on the heap.  It connects to public
 * addresses only, as pnut/http.h's client does unless told: the names of
 * the directory's servers come from the network.  A station's URL, which
 * anyone can add to the directory, is for a client that does the same.
 */

struct netradio_dir_s
{
  struct pnut_http_s http;
  struct netradio_json_s json;
  char server[NETRADIO_SERVER_MAX]; /* The server asked; "" for none yet */

  /* The last list's */

  int status;                     /* Its HTTP status */
  int count;                      /* Stations kept */
  int dropped;                    /* Stations left out: not MP3, not
                                   * http://, a URL too long */
  bool truncated;                 /* It ended early, cut or broken */

  /* The reading's, the client's */

  bool servers;                   /* Reading the servers' list */
  bool bad;                       /* The station read is left out */
  int max;
  int nservers;
  FAR struct netradio_station_s *out;
  struct netradio_station_s cur;
  char alt[NETRADIO_URL_MAX];     /* Its url, without url_resolved */
  char names[NETRADIO_SERVERS][NETRADIO_SERVER_MAX];
  char url[PNUT_HTTP_URL_MAX];
  char buf[1024];
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

int netradio_dir_init(FAR struct netradio_dir_s *dir);
void netradio_dir_deinit(FAR struct netradio_dir_s *dir);

/* Cancel what it does, from any thread, as pnut_http_cancel() */

void netradio_dir_cancel(FAR struct netradio_dir_s *dir);

/****************************************************************************
 * Name: netradio_dir_server
 *
 * Description:
 *   Choose the server to ask: one of those GET http://<lookup>/json/servers
 *   lists (each name once; the seed picks), or fallback when the list
 *   cannot be had or names none.
 *
 * Returned Value:
 *   0 with one of the list; 1 with the fallback; -ECANCELED.
 *
 ****************************************************************************/

int netradio_dir_server(FAR struct netradio_dir_s *dir,
                        FAR const char *lookup, FAR const char *fallback,
                        unsigned int seed);

/****************************************************************************
 * Name: netradio_dir_popular, netradio_dir_search
 *
 * Description:
 *   The stations most voted for, or those whose name has the words, that
 *   play MP3 over http:// at 128 kbps at most and still work, into out:
 *   up to max (at most NETRADIO_STATIONS).  The server is the one chosen,
 *   or NETRADIO_FALLBACK.
 *
 * Returned Value:
 *   The stations kept, from 0; those read before the answer broke off
 *   (dir->truncated), if any were; else a negated errno value, as
 *   pnut_http_get()'s (-EACCES: the server's addresses are not public),
 *   and -EIO for an answer other than 200, -EPROTO for one that is not a
 *   list, -ENAMETOOLONG for search words over NETRADIO_SEARCH_MAX bytes.
 *
 ****************************************************************************/

int netradio_dir_popular(FAR struct netradio_dir_s *dir,
                         FAR struct netradio_station_s *out, int max);

int netradio_dir_search(FAR struct netradio_dir_s *dir,
                        FAR const char *words,
                        FAR struct netradio_station_s *out, int max);

/* Read a list of stations from bytes at hand, as the answer's are: begin,
 * feed as they come, end; the stations kept, as netradio_dir_popular()
 */

void netradio_dir_begin(FAR struct netradio_dir_s *dir,
                        FAR struct netradio_station_s *out, int max);
int netradio_dir_feed(FAR struct netradio_dir_s *dir,
                      FAR const char *data, size_t len);
int netradio_dir_end(FAR struct netradio_dir_s *dir, int ret);

/* Words escaped for a URL's query (RFC 3986: all but its unreserved
 * characters); the length, or -ENAMETOOLONG when they do not fit
 */

int netradio_dir_escape(FAR char *dst, size_t size, FAR const char *words);

#endif /* __PNUT_OS_APPS_NETRADIO_NETRADIO_DIR_H */
