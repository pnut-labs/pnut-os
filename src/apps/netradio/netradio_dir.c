/****************************************************************************
 * pnut-os/src/apps/netradio/netradio_dir.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Radio Browser directory's client (netradio_dir.h): its servers, its
 * most voted stations and a search by name, over plain HTTP, read as they
 * come into station records.  It logs nothing: stations' names and URLs
 * are its caller's to show, or to log at debug.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "netradio_dir.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The search the directory is asked: MP3 over http://, 128 kbps at most,
 * working when it last checked, most voted first
 */

#define DIR_SEARCH "/json/stations/search?codec=MP3&is_https=false" \
                   "&hidebroken=true&bitrateMax=128&order=votes" \
                   "&reverse=true&limit=%d"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A space, or a control character, which is shown as one */

static bool dir_blank(char c)
{
  return c == ' ' || (uint8_t)c < 0x20 || c == 0x7f;
}

/* Copy a value, its control characters as spaces, its spaces at either
 * end trimmed, cut short at a whole UTF-8 character
 */

static void dir_copy(FAR char *dst, size_t size, FAR const char *src,
                     size_t len)
{
  size_t i;

  while (len > 0 && dir_blank(*src))
    {
      src++;
      len--;
    }

  while (len > 0 && dir_blank(src[len - 1]))
    {
      len--;
    }

  if (len >= size)
    {
      len = size - 1;
      while (len > 0 && ((uint8_t)src[len] & 0xc0) == 0x80)
        {
          len--;
        }
    }

  for (i = 0; i < len; i++)
    {
      dst[i] = dir_blank(src[i]) ? ' ' : src[i];
    }

  dst[len] = '\0';
}

static void dir_reset(FAR struct netradio_dir_s *dir)
{
  memset(&dir->cur, 0, sizeof(dir->cur));
  dir->alt[0] = '\0';
  dir->bad = false;
}

/* A server's name of the list, once: letters, digits, '.', '-' (and a
 * port, for the tests' servers)
 */

static void dir_add_server(FAR struct netradio_dir_s *dir,
                           FAR const char *name, size_t len)
{
  size_t i;
  int n;

  if (len == 0 || len >= NETRADIO_SERVER_MAX ||
      dir->nservers == NETRADIO_SERVERS)
    {
      return;
    }

  for (i = 0; i < len; i++)
    {
      if (!((name[i] >= 'a' && name[i] <= 'z') ||
            (name[i] >= 'A' && name[i] <= 'Z') ||
            (name[i] >= '0' && name[i] <= '9') ||
            name[i] == '.' || name[i] == '-' || name[i] == ':'))
        {
          return;
        }
    }

  for (n = 0; n < dir->nservers; n++)
    {
      if (strcasecmp(dir->names[n], name) == 0)
        {
          return;
        }
    }

  memcpy(dir->names[dir->nservers], name, len);
  dir->names[dir->nservers][len] = '\0';
  dir->nservers++;
}

/* A field of an object of the list: its key, and its value, a string
 * decoded or a number, true, false or null as written.  cut: the key or
 * the value was longer than the reader's buffer.
 */

static void dir_field(FAR struct netradio_dir_s *dir, FAR const char *key,
                      FAR const char *value, size_t len, bool string,
                      bool cut)
{
  FAR struct netradio_station_s *st = &dir->cur;
  FAR char *end;
  long n;

  if (dir->servers)
    {
      if (strcmp(key, "name") == 0 && string && !cut)
        {
          dir_add_server(dir, value, len);
        }

      return;
    }

  if (strcmp(key, "stationuuid") == 0 && string)
    {
      dir_copy(st->uuid, sizeof(st->uuid), value, len);
    }
  else if (strcmp(key, "name") == 0 && string)
    {
      dir_copy(st->name, sizeof(st->name), value, len);
    }
  else if (strcmp(key, "url_resolved") == 0 && string)
    {
      if (cut || len >= sizeof(st->url))
        {
          dir->bad = true;
        }
      else
        {
          dir_copy(st->url, sizeof(st->url), value, len);
        }
    }
  else if (strcmp(key, "url") == 0 && string)
    {
      if (!cut && len < sizeof(dir->alt))
        {
          dir_copy(dir->alt, sizeof(dir->alt), value, len);
        }
    }
  else if (strcmp(key, "tags") == 0 && string)
    {
      dir_copy(st->tags, sizeof(st->tags), value, len);
    }
  else if (strcmp(key, "countrycode") == 0 && string)
    {
      if (len < sizeof(st->country))
        {
          dir_copy(st->country, sizeof(st->country), value, len);
        }
    }
  else if (strcmp(key, "codec") == 0 && string)
    {
      if (strcasecmp(value, "MP3") != 0)
        {
          dir->bad = true;
        }
    }
  else if (strcmp(key, "bitrate") == 0 && !string)
    {
      n = strtol(value, &end, 10);
      if (*end == '\0' && n > 0 && n <= UINT16_MAX)
        {
          st->bitrate = (uint16_t)n;
        }
    }
}

/* A station read: kept if it plays from an http:// URL that can be asked
 * for
 */

static void dir_end_object(FAR struct netradio_dir_s *dir)
{
  FAR struct netradio_station_s *st = &dir->cur;
  struct pnut_http_url_s parts;

  if (dir->servers)
    {
      return;
    }

  if (!dir->bad && st->url[0] == '\0')
    {
      strcpy(st->url, dir->alt);
    }

  if (dir->bad || pnut_http_parse_url(st->url, &parts) < 0)
    {
      dir->dropped++;
    }
  else if (dir->count < dir->max)
    {
      dir->out[dir->count++] = *st;
    }

  dir_reset(dir);
}

/* The reader's events.  The answer is a list: each member of an object of
 * it is a field, each such object's end a station's; elements that are
 * not objects, and values nested in a field, are passed over.
 */

static int dir_event(FAR void *arg, FAR const struct pnut_json_s *json,
                     enum pnut_json_event_e event)
{
  FAR struct netradio_dir_s *dir = arg;

  if (json->depth == 0)
    {
      return json->type == PNUT_JSON_ARRAY ? OK : -EPROTO;
    }

  if (event == PNUT_JSON_VALUE && pnut_json_match(json, "#/*"))
    {
      dir_field(dir, json->path[1].key, json->value, json->len,
                json->type == PNUT_JSON_STRING,
                json->path[1].cut || json->cut);
    }
  else if (event == PNUT_JSON_END && json->depth == 1 &&
           json->type == PNUT_JSON_OBJECT)
    {
      dir_end_object(dir);
    }

  return OK;
}

/* Read the next bytes of an answer: 1 once the list has ended, 0 when
 * more are wanted, -EPROTO when it is not a list, from then on
 */

static int dir_read(FAR struct netradio_dir_s *dir, FAR const char *data,
                    size_t len)
{
  int ret = pnut_json_feed(&dir->json, data, len);

  return ret < 0 ? -EPROTO : ret;
}

/* GET a URL of the directory, its answer fed to the reader */

static int dir_get(FAR struct netradio_dir_s *dir)
{
  ssize_t n;
  int ret;

  ret = pnut_http_get(&dir->http, dir->url);
  if (ret < 0)
    {
      return ret;
    }

  dir->status = dir->http.status;
  if (dir->status != 200)
    {
      return -EIO;
    }

  for (; ; )
    {
      n = pnut_http_read(&dir->http, dir->buf, sizeof(dir->buf));
      if (n <= 0)
        {
          return n < 0 ? (int)n : -EPROTO;
        }

      ret = dir_read(dir, dir->buf, n);
      if (ret != 0)
        {
          return ret < 0 ? ret : OK;
        }

      if (!dir->servers && dir->count >= dir->max)
        {
          return OK;
        }
    }
}

static int dir_list(FAR struct netradio_dir_s *dir, FAR const char *words,
                    FAR struct netradio_station_s *out, int max)
{
  FAR const char *server;
  size_t n;
  int ret;

  if (max > NETRADIO_STATIONS)
    {
      max = NETRADIO_STATIONS;
    }

  server = dir->server[0] != '\0' ? dir->server : NETRADIO_FALLBACK;
  n = snprintf(dir->url, sizeof(dir->url), "http://%s" DIR_SEARCH, server,
               max > 0 ? max : 1);
  if (words != NULL)
    {
      if (n + 7 > sizeof(dir->url))
        {
          return -ENAMETOOLONG;
        }

      memcpy(dir->url + n, "&name=", 7);
      n += 6;
      ret = netradio_dir_escape(dir->url + n, sizeof(dir->url) - n, words);
      if (ret < 0)
        {
          return ret;
        }
    }

  netradio_dir_begin(dir, out, max);
  return netradio_dir_end(dir, max > 0 ? dir_get(dir) : OK);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int netradio_dir_init(FAR struct netradio_dir_s *dir)
{
  memset(dir, 0, sizeof(*dir));
  return pnut_http_init(&dir->http, NETRADIO_AGENT, NETRADIO_CONNECT_MS,
                        NETRADIO_READ_MS);
}

void netradio_dir_deinit(FAR struct netradio_dir_s *dir)
{
  pnut_http_deinit(&dir->http);
}

void netradio_dir_cancel(FAR struct netradio_dir_s *dir)
{
  pnut_http_cancel(&dir->http);
}

int netradio_dir_server(FAR struct netradio_dir_s *dir,
                        FAR const char *lookup, FAR const char *fallback,
                        unsigned int seed)
{
  int ret;

  dir->servers = true;
  dir->nservers = 0;
  pnut_json_init(&dir->json, dir_event, dir);

  ret = snprintf(dir->url, sizeof(dir->url), "http://%s/json/servers",
                 lookup);
  ret = (size_t)ret < sizeof(dir->url) ? dir_get(dir) : -ENAMETOOLONG;
  dir->servers = false;

  if (ret == -ECANCELED)
    {
      return ret;
    }

  if (dir->nservers > 0)
    {
      strcpy(dir->server, dir->names[seed % dir->nservers]);
      return 0;
    }

  dir_copy(dir->server, sizeof(dir->server), fallback, strlen(fallback));
  return 1;
}

int netradio_dir_popular(FAR struct netradio_dir_s *dir,
                         FAR struct netradio_station_s *out, int max)
{
  return dir_list(dir, NULL, out, max);
}

int netradio_dir_search(FAR struct netradio_dir_s *dir,
                        FAR const char *words,
                        FAR struct netradio_station_s *out, int max)
{
  if (strlen(words) > NETRADIO_SEARCH_MAX)
    {
      return -ENAMETOOLONG;
    }

  return dir_list(dir, words, out, max);
}

void netradio_dir_begin(FAR struct netradio_dir_s *dir,
                        FAR struct netradio_station_s *out, int max)
{
  dir->servers = false;
  dir->out = out;
  dir->max = max < 0 ? 0 : max > NETRADIO_STATIONS ? NETRADIO_STATIONS :
                                                     max;
  dir->count = 0;
  dir->dropped = 0;
  dir->truncated = false;
  dir_reset(dir);
  pnut_json_init(&dir->json, dir_event, dir);
}

int netradio_dir_feed(FAR struct netradio_dir_s *dir,
                      FAR const char *data, size_t len)
{
  return dir_read(dir, data, len);
}

int netradio_dir_end(FAR struct netradio_dir_s *dir, int ret)
{
  if (ret == -ECANCELED)
    {
      return ret;
    }

  if (ret < 0)
    {
      dir->truncated = true;
      return dir->count > 0 ? dir->count : ret;
    }

  return dir->count;
}

int netradio_dir_escape(FAR char *dst, size_t size, FAR const char *words)
{
  static const char hex[] = "0123456789ABCDEF";
  size_t n = 0;
  uint8_t c;

  for (; *words != '\0'; words++)
    {
      c = (uint8_t)*words;
      if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' ||
          c == '~')
        {
          if (n + 1 >= size)
            {
              return -ENAMETOOLONG;
            }

          dst[n++] = (char)c;
        }
      else
        {
          if (n + 3 >= size)
            {
              return -ENAMETOOLONG;
            }

          dst[n++] = '%';
          dst[n++] = hex[c >> 4];
          dst[n++] = hex[c & 0xf];
        }
    }

  if (size == 0)
    {
      return -ENAMETOOLONG;
    }

  dst[n] = '\0';
  return (int)n;
}
