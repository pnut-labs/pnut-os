/****************************************************************************
 * pnut-os/src/apps/netradio/netradio_store.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Radio app's files (netradio_store.h): text, a station a line, so
 * that a file of fifty is about 8 KB as stations' fields usually run, and
 * read a line at a time.  Each is written whole, beside the old one, and
 * renamed over it, as RFC 0011's whole files are.  Nothing is logged here:
 * stations' names and URLs are the caller's, to log at debug.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <pnut/http.h>

#include "netradio_store.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define STORE_FAVS      "pnut-radio favourites 1"
#define STORE_LAST      "pnut-radio last 1"
#define STORE_FIELDS    6
#define STORE_LINE      (NETRADIO_UUID_MAX + NETRADIO_NAME_MAX + \
                         NETRADIO_URL_MAX + NETRADIO_TAGS_MAX + \
                         NETRADIO_COUNTRY_MAX + 16)
#define STORE_PATH_MAX  128

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The file, or the one written beside it when it is gone */

static FAR FILE *store_open(FAR const char *path)
{
  char temp[STORE_PATH_MAX];
  FAR FILE *f;

  f = fopen(path, "r");
  if (f == NULL && errno == ENOENT &&
      snprintf(temp, sizeof(temp), "%s.new", path) < (int)sizeof(temp))
    {
      f = fopen(temp, "r");
      if (f == NULL)
        {
          errno = ENOENT;
        }
    }

  return f;
}

/* A line read whole, its end taken off: false at the file's end; a line
 * too long is read past and given empty
 */

static bool store_line(FAR FILE *f, FAR char *line, size_t size)
{
  size_t len;
  int c;

  if (fgets(line, size, f) == NULL)
    {
      return false;
    }

  len = strlen(line);
  if (len > 0 && line[len - 1] == '\n')
    {
      line[len - 1] = '\0';
      return true;
    }

  if (len + 1 == size)
    {
      while ((c = fgetc(f)) != EOF && c != '\n')
        {
        }

      line[0] = '\0';
    }

  return true;
}

/* A field into dst, if it fits */

static bool store_field(FAR char *dst, size_t size, FAR const char *src)
{
  size_t len = strlen(src);

  if (len >= size)
    {
      return false;
    }

  memcpy(dst, src, len + 1);
  return true;
}

/* A station's line taken apart: false for one that does not hold */

static bool store_parse(FAR char *line, FAR struct netradio_station_s *st)
{
  FAR char *field[STORE_FIELDS];
  struct pnut_http_url_s parts;
  FAR char *end;
  long rate;
  int n;

  for (n = 0; n < STORE_FIELDS; n++)
    {
      field[n] = line;
      line = strchr(line, '\t');
      if (line == NULL)
        {
          break;
        }

      *line++ = '\0';
    }

  if (n != STORE_FIELDS - 1)
    {
      return false;               /* Six fields */
    }

  memset(st, 0, sizeof(*st));
  rate = strtol(field[0], &end, 10);
  if (end == field[0] || *end != '\0' || rate < 0 || rate > UINT16_MAX)
    {
      return false;
    }

  st->bitrate = (uint16_t)rate;
  return store_field(st->country, sizeof(st->country), field[1]) &&
         store_field(st->uuid, sizeof(st->uuid), field[2]) &&
         store_field(st->url, sizeof(st->url), field[3]) &&
         store_field(st->tags, sizeof(st->tags), field[4]) &&
         store_field(st->name, sizeof(st->name), field[5]) &&
         pnut_http_parse_url(st->url, &parts) == 0;
}

/* A field written, a tab or a new line in it a space */

static void store_put(FAR FILE *f, FAR const char *s, bool last)
{
  for (; *s != '\0'; s++)
    {
      fputc(*s == '\t' || *s == '\n' || *s == '\r' ? ' ' : *s, f);
    }

  fputc(last ? '\n' : '\t', f);
}

static void store_station(FAR FILE *f,
                          FAR const struct netradio_station_s *st)
{
  fprintf(f, "%u\t", (unsigned int)st->bitrate);
  store_put(f, st->country, false);
  store_put(f, st->uuid, false);
  store_put(f, st->url, false);
  store_put(f, st->tags, false);
  store_put(f, st->name, true);
}

/* The folders of a path made, those that are not there yet */

static int store_mkdirs(FAR const char *path)
{
  char dir[STORE_PATH_MAX];
  size_t i;

  if (strlen(path) >= sizeof(dir))
    {
      return -ENAMETOOLONG;
    }

  strcpy(dir, path);
  for (i = 1; dir[i] != '\0'; i++)
    {
      if (dir[i] != '/')
        {
          continue;
        }

      dir[i] = '\0';
      if (mkdir(dir, 0700) < 0 && errno != EEXIST)
        {
          return -errno;
        }

      dir[i] = '/';
    }

  return OK;
}

/* The file to write beside the old, opened; its name in temp */

static FAR FILE *store_create(FAR const char *path, FAR char *temp,
                              FAR int *ret)
{
  FAR FILE *f;

  if (snprintf(temp, STORE_PATH_MAX, "%s.new", path) >= STORE_PATH_MAX)
    {
      *ret = -ENAMETOOLONG;
      return NULL;
    }

  *ret = store_mkdirs(path);
  if (*ret < 0)
    {
      return NULL;
    }

  f = fopen(temp, "w");
  if (f == NULL)
    {
      *ret = -errno;
    }

  return f;
}

/* The file written: closed, and renamed over the old */

static int store_close(FAR FILE *f, FAR const char *temp,
                       FAR const char *path)
{
  int ret = ferror(f) ? -EIO : OK;

  if (fclose(f) != 0 && ret == OK)
    {
      ret = -errno;
    }

  if (ret == OK && rename(temp, path) < 0)
    {
      ret = -errno;
    }

  if (ret < 0)
    {
      unlink(temp);
    }

  return ret;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int netradio_store_read(FAR const char *path,
                        FAR struct netradio_station_s *out, int max)
{
  char line[STORE_LINE];
  FAR FILE *f;
  int n = 0;

  f = store_open(path);
  if (f == NULL)
    {
      return -errno;
    }

  if (!store_line(f, line, sizeof(line)) || strcmp(line, STORE_FAVS) != 0)
    {
      fclose(f);
      return -EINVAL;
    }

  while (n < max && store_line(f, line, sizeof(line)))
    {
      if (store_parse(line, &out[n]))
        {
          n++;
        }
    }

  fclose(f);
  return n;
}

int netradio_store_write(FAR const char *path,
                         FAR const struct netradio_station_s *list,
                         int count)
{
  char temp[STORE_PATH_MAX];
  FAR FILE *f;
  int ret;
  int i;

  f = store_create(path, temp, &ret);
  if (f == NULL)
    {
      return ret;
    }

  fputs(STORE_FAVS "\n", f);
  for (i = 0; i < count; i++)
    {
      store_station(f, &list[i]);
    }

  return store_close(f, temp, path);
}

int netradio_store_read_last(FAR const char *path,
                             FAR struct netradio_last_s *last)
{
  char line[STORE_LINE];
  FAR char *end;
  FAR FILE *f;
  int ret = -EINVAL;

  f = store_open(path);
  if (f == NULL)
    {
      return -errno;
    }

  memset(last, 0, sizeof(*last));
  if (store_line(f, line, sizeof(line)) && strcmp(line, STORE_LAST) == 0 &&
      store_line(f, line, sizeof(line)))
    {
      last->handle = (uint32_t)strtoul(line, &end, 10);
      if (*end == '\t')
        {
          last->asked = strtoll(end + 1, &end, 10);
          if (*end == '\0' && store_line(f, line, sizeof(line)) &&
              store_parse(line, &last->station))
            {
              ret = OK;
            }
        }
    }

  fclose(f);
  if (ret < 0)
    {
      memset(last, 0, sizeof(*last));
    }

  return ret;
}

int netradio_store_write_last(FAR const char *path,
                              FAR const struct netradio_last_s *last)
{
  char temp[STORE_PATH_MAX];
  FAR FILE *f;
  int ret;

  f = store_create(path, temp, &ret);
  if (f == NULL)
    {
      return ret;
    }

  fprintf(f, STORE_LAST "\n%" PRIu32 "\t%" PRId64 "\n", last->handle,
          last->asked);
  store_station(f, &last->station);
  return store_close(f, temp, path);
}

int netradio_store_find(FAR const struct netradio_station_s *list,
                        int count, FAR const char *url)
{
  int i;

  for (i = 0; i < count; i++)
    {
      if (strcmp(list[i].url, url) == 0)
        {
          return i;
        }
    }

  return -1;
}
