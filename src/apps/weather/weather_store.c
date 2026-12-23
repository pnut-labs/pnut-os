/****************************************************************************
 * pnut-os/src/apps/weather/weather_store.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Weather's files (weather_store.h).  Each is four bytes ("pW", what it
 * is, its version), its values one after the other, least significant byte
 * first, texts by their length, and a CRC-32 of all of it.  A layout is
 * written down once, as one walk over the values that writes them or
 * reads them, so that the two cannot differ.  A change to it raises the
 * version.  Nothing is logged: the files hold positions.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <pnut/file.h>

#include "weather_store.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define STORE_FORECAST          'F'
#define STORE_FORECAST_VERSION  1
#define STORE_PREFS             'P'
#define STORE_PREFS_VERSION     1

#define STORE_HEAD              4
#define STORE_CRC               4

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A walk over a file's bytes: written, or read back into the values */

struct store_walk_s
{
  FAR uint8_t *buf;
  size_t size;                    /* The room, or the bytes there are */
  size_t at;
  bool reading;
  bool bad;                       /* Past the end, or a value that cannot
                                   * be */
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint32_t store_crc(FAR const uint8_t *p, size_t len)
{
  uint32_t crc = 0xffffffff;
  int bit;

  for (; len > 0; len--)
    {
      crc ^= *p++;
      for (bit = 0; bit < 8; bit++)
        {
          crc = (crc >> 1) ^ (crc & 1 ? 0xedb88320 : 0);
        }
    }

  return ~crc;
}

/* A number of so many bytes: v written, or one read */

static uint64_t walk_number(FAR struct store_walk_s *k, uint64_t v,
                            int bytes)
{
  int i;

  if (k->bad || k->size - k->at < (size_t)bytes)
    {
      k->bad = true;
      return 0;
    }

  if (k->reading)
    {
      v = 0;
    }

  for (i = 0; i < bytes; i++)
    {
      if (k->reading)
        {
          v |= (uint64_t)k->buf[k->at++] << (8 * i);
        }
      else
        {
          k->buf[k->at++] = (uint8_t)(v >> (8 * i));
        }
    }

  return v;
}

static void walk_i64(FAR struct store_walk_s *k, FAR int64_t *v)
{
  *v = (int64_t)walk_number(k, (uint64_t)*v, 8);
}

static void walk_i32(FAR struct store_walk_s *k, FAR int32_t *v)
{
  *v = (int32_t)(uint32_t)walk_number(k, (uint32_t)*v, 4);
}

static void walk_u32(FAR struct store_walk_s *k, FAR uint32_t *v)
{
  *v = (uint32_t)walk_number(k, *v, 4);
}

static void walk_i16(FAR struct store_walk_s *k, FAR int16_t *v)
{
  *v = (int16_t)(uint16_t)walk_number(k, (uint16_t)*v, 2);
}

static void walk_u16(FAR struct store_walk_s *k, FAR uint16_t *v)
{
  *v = (uint16_t)walk_number(k, *v, 2);
}

static void walk_u8(FAR struct store_walk_s *k, FAR uint8_t *v)
{
  *v = (uint8_t)walk_number(k, *v, 1);
}

static void walk_bool(FAR struct store_walk_s *k, FAR bool *v)
{
  *v = walk_number(k, *v ? 1 : 0, 1) != 0;
}

/* A text of size bytes at most, with its NUL */

static void walk_text(FAR struct store_walk_s *k, FAR char *text,
                      size_t size)
{
  uint8_t len = k->reading ? 0 : (uint8_t)strlen(text);

  walk_u8(k, &len);
  if (k->bad || len >= size || k->size - k->at < len)
    {
      k->bad = true;
      return;
    }

  if (k->reading)
    {
      memset(text, 0, size);
      memcpy(text, k->buf + k->at, len);
    }
  else
    {
      memcpy(k->buf + k->at, text, len);
    }

  k->at += len;
}

/* A forecast's layout */

static void walk_weather(FAR struct store_walk_s *k, FAR struct weather_s *w)
{
  FAR struct weather_hour_s *h;
  FAR struct weather_day_s *d;
  int i;

  walk_i64(k, &w->fetched);
  walk_i16(k, &w->lat);
  walk_i16(k, &w->lon);
  walk_i16(k, &w->height);
  walk_u8(k, &w->source);
  walk_i32(k, &w->offset);
  walk_text(k, w->zone, sizeof(w->zone));
  walk_i64(k, &w->start);
  walk_u32(k, &w->date);

  walk_i64(k, &w->now.at);
  walk_i16(k, &w->now.temp);
  walk_i16(k, &w->now.feels);
  walk_u16(k, &w->now.wind);
  walk_u16(k, &w->now.gust);
  walk_u16(k, &w->now.dir);
  walk_u8(k, &w->now.code);
  walk_bool(k, &w->now.day);

  for (i = 0; i < WEATHER_HOURS; i++)
    {
      h = &w->hours[i];
      walk_i16(k, &h->temp);
      walk_i16(k, &h->feels);
      walk_u16(k, &h->rain);
      walk_u16(k, &h->wind);
      walk_u16(k, &h->gust);
      walk_u16(k, &h->dir);
      walk_u8(k, &h->chance);
      walk_u8(k, &h->code);
    }

  for (i = 0; i < WEATHER_DAYS; i++)
    {
      d = &w->days[i];
      walk_i64(k, &d->sunrise);
      walk_i64(k, &d->sunset);
      walk_i16(k, &d->high);
      walk_i16(k, &d->low);
      walk_u16(k, &d->rain);
      walk_u16(k, &d->snow);
      walk_u16(k, &d->wind);
      walk_u16(k, &d->gust);
      walk_u16(k, &d->dir);
      walk_u8(k, &d->chance);
      walk_u8(k, &d->code);
    }
}

/* The places' and the settings' */

static void walk_prefs(FAR struct store_walk_s *k,
                       FAR struct weather_prefs_s *prefs)
{
  FAR struct weather_place_s *p;
  uint8_t count = (uint8_t)prefs->count;
  uint8_t unit;
  int i;

  walk_bool(k, &prefs->here);
  walk_bool(k, &prefs->height);
  walk_u8(k, &prefs->widget);
  for (i = 0; i < WEATHER_MEASURES; i++)
    {
      unit = prefs->units[i];
      walk_u8(k, &unit);
      k->bad = k->bad || weather_prefs_unit(prefs, i, unit) < 0;
    }

  walk_u8(k, &count);
  if (k->bad || count > WEATHER_PLACES)
    {
      k->bad = true;
      return;
    }

  prefs->count = count;
  for (i = 0; i < count; i++)
    {
      p = &prefs->places[i];
      walk_u8(k, &p->id);
      walk_i16(k, &p->lat);
      walk_i16(k, &p->lon);
      walk_i16(k, &p->height);
      walk_text(k, p->name, sizeof(p->name));
      walk_text(k, p->region, sizeof(p->region));
      k->bad = k->bad || p->id < 1 || p->id > WEATHER_PLACES;
    }
}

static int store_path(FAR const char *dir, FAR const char *name,
                      FAR char *path)
{
  int n = snprintf(path, WEATHER_PATH_MAX, "%s/%s", dir, name);

  return n < 0 || n >= WEATHER_PATH_MAX ? -ENAMETOOLONG : OK;
}

static int store_forecast_path(FAR const char *dir, uint8_t id,
                               FAR char *path)
{
  char name[16];

  snprintf(name, sizeof(name), "forecast-%u", (unsigned int)id);
  return store_path(dir, name, path);
}

/* A walk to write kind, its head there; ended, written over path */

static void store_begin(FAR struct store_walk_s *k, FAR uint8_t *buf,
                        char kind, uint8_t version)
{
  memset(k, 0, sizeof(*k));
  k->buf  = buf;
  k->size = WEATHER_FILE_MAX - STORE_CRC;
  walk_number(k, 'p', 1);
  walk_number(k, 'W', 1);
  walk_number(k, (uint8_t)kind, 1);
  walk_number(k, version, 1);
}

static int store_end(FAR struct store_walk_s *k, FAR const char *path)
{
  uint32_t crc;

  if (k->bad)
    {
      return -EINVAL;
    }

  k->size = WEATHER_FILE_MAX;
  crc = store_crc(k->buf, k->at);
  walk_u32(k, &crc);
  return pnut_file_replace(path, k->buf, k->at);
}

/* A file's bytes, up to WEATHER_FILE_MAX: the file, or the one written
 * beside it when it is gone, as NuttX removes the old before it renames
 * the new over it, and the power may go between the two
 */

static ssize_t store_bytes(FAR const char *path, FAR uint8_t *buf)
{
  char temp[WEATHER_PATH_MAX + sizeof(PNUT_FILE_NEW)];
  size_t len = 0;
  ssize_t n;
  int fd;

  fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0 && errno == ENOENT)
    {
      snprintf(temp, sizeof(temp), "%s" PNUT_FILE_NEW, path);
      fd = open(temp, O_RDONLY | O_CLOEXEC);
    }

  if (fd < 0)
    {
      return -errno;
    }

  while (len < WEATHER_FILE_MAX)
    {
      n = read(fd, buf + len, WEATHER_FILE_MAX - len);
      if (n < 0 && errno == EINTR)
        {
          continue;
        }

      if (n <= 0)
        {
          n = n < 0 ? -errno : 0;
          break;
        }

      len += n;
      n = 0;
    }

  close(fd);
  return n < 0 ? n : (ssize_t)len;
}

/* A walk to read a file of kind, past its head: only one of this version,
 * its checksum right
 */

static int store_open(FAR struct store_walk_s *k, FAR uint8_t *buf,
                      FAR const char *path, char kind, uint8_t version)
{
  ssize_t len;

  memset(k, 0, sizeof(*k));
  k->buf     = buf;
  k->reading = true;

  len = store_bytes(path, buf);
  if (len < 0)
    {
      return (int)len;
    }

  if (len < STORE_HEAD + STORE_CRC || buf[0] != 'p' || buf[1] != 'W' ||
      buf[2] != (uint8_t)kind || buf[3] != version)
    {
      return -EBADMSG;
    }

  k->size = len;
  k->at   = len - STORE_CRC;
  if ((uint32_t)walk_number(k, 0, 4) != store_crc(buf, len - STORE_CRC))
    {
      return -EBADMSG;
    }

  k->size = len - STORE_CRC;
  k->at   = STORE_HEAD;
  return OK;
}

/* Whether a walk read the file to its end, no further and no less */

static int store_done(FAR const struct store_walk_s *k)
{
  return k->bad || k->at != k->size ? -EBADMSG : OK;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int weather_store_write(FAR const char *dir, uint8_t id,
                        FAR const struct weather_s *w)
{
  uint8_t buf[WEATHER_FILE_MAX];
  char path[WEATHER_PATH_MAX];
  struct store_walk_s k;
  int ret;

  ret = store_forecast_path(dir, id, path);
  if (ret < 0)
    {
      return ret;
    }

  /* A walk that writes leaves each value as it is */

  store_begin(&k, buf, STORE_FORECAST, STORE_FORECAST_VERSION);
  walk_weather(&k, (FAR struct weather_s *)w);
  return store_end(&k, path);
}

int weather_store_read(FAR const char *dir,
                       FAR const struct weather_place_s *place,
                       FAR struct weather_s *w)
{
  uint8_t buf[WEATHER_FILE_MAX];
  char path[WEATHER_PATH_MAX];
  struct store_walk_s k;
  int ret;

  weather_clear(w);
  ret = store_forecast_path(dir, place->id, path);
  if (ret == OK)
    {
      ret = store_open(&k, buf, path, STORE_FORECAST,
                       STORE_FORECAST_VERSION);
    }

  if (ret == OK)
    {
      walk_weather(&k, w);
      ret = store_done(&k);
    }

  if (ret == OK && place->id != WEATHER_HERE &&
      (w->lat != place->lat || w->lon != place->lon ||
       w->height != place->height))
    {
      ret = -ESTALE;
    }

  if (ret < 0)
    {
      weather_clear(w);
    }

  return ret;
}

int weather_store_remove(FAR const char *dir, uint8_t id)
{
  char path[WEATHER_PATH_MAX];
  char temp[WEATHER_PATH_MAX + sizeof(PNUT_FILE_NEW)];
  int ret;

  ret = store_forecast_path(dir, id, path);
  if (ret < 0)
    {
      return ret;
    }

  /* The one beside it too, which a read would take for it */

  snprintf(temp, sizeof(temp), "%s" PNUT_FILE_NEW, path);
  unlink(temp);
  return unlink(path) < 0 && errno != ENOENT ? -errno : OK;
}

int weather_store_read_prefs(FAR const char *dir,
                             FAR struct weather_prefs_s *prefs)
{
  uint8_t buf[WEATHER_FILE_MAX];
  char path[WEATHER_PATH_MAX];
  struct store_walk_s k;
  int ret;

  weather_prefs_default(prefs);
  ret = store_path(dir, "places", path);
  if (ret == OK)
    {
      ret = store_open(&k, buf, path, STORE_PREFS, STORE_PREFS_VERSION);
    }

  if (ret == OK)
    {
      walk_prefs(&k, prefs);
      ret = store_done(&k);
      if (ret < 0)
        {
          weather_prefs_default(prefs);
        }
    }

  return ret;
}

int weather_store_write_prefs(FAR const char *dir,
                              FAR const struct weather_prefs_s *prefs)
{
  uint8_t buf[WEATHER_FILE_MAX];
  char path[WEATHER_PATH_MAX];
  struct store_walk_s k;
  int ret;

  ret = store_path(dir, "places", path);
  if (ret < 0)
    {
      return ret;
    }

  store_begin(&k, buf, STORE_PREFS, STORE_PREFS_VERSION);
  walk_prefs(&k, (FAR struct weather_prefs_s *)prefs);
  return store_end(&k, path);
}
