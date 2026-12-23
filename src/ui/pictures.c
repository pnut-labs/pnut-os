/****************************************************************************
 * pnut-os/src/ui/pictures.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* An app's sets of pictures (RFC 0037, Pictures): named in its manifest,
 * each one file of the app's folder, which the system UI reads itself when
 * a Board names the set, and keeps while the app is there.  The file is
 * the app's, so nothing in it is trusted: one that is not exactly the
 * bytes its entry says, or that holds a pixel of no kind, gives no
 * pictures, and the Board is drawn without them.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "pictures.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A set's file: the folder of the apps' files, an id, a file's name */

#define PICTURES_PATH  (32 + MANIFEST_ID_MAX + 33 + 32)

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Whether a set's entry can be used: a plain file name, so that it never
 * leaves the app's folder; a side, and letters each naming one cell
 */

static bool pictures_entry_ok(FAR const pnut_app_pictures_t *e)
{
  FAR const char *p;

  if (e->size < PICTURES_SIZE_MIN || e->size > PICTURES_SIZE_MAX ||
      e->letters[0] == '\0' || e->file[0] == '\0' || e->file[0] == '.' ||
      strchr(e->file, '/') != NULL)
    {
      return false;
    }

  for (p = e->letters; *p != '\0'; p++)
    {
      if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z')) ||
          strchr(p + 1, *p) != NULL)
        {
          return false;
        }
    }

  return true;
}

/* An error of the phone's for now, not of the file: tried again when asked
 * again, where any other is kept
 */

static bool pictures_for_now(int error)
{
  return error == -ENOMEM || error == -EMFILE || error == -ENFILE;
}

static int pictures_read(int fd, FAR uint8_t *buf, size_t len)
{
  size_t got = 0;
  ssize_t n;

  while (got < len)
    {
      n = read(fd, buf + got, len - got);
      if (n < 0 && errno == EINTR)
        {
          continue;
        }

      if (n <= 0)
        {
          return n < 0 ? -errno : -EIO;
        }

      got += n;
    }

  return 0;
}

/* The set's cells from its file.  Its length is checked before anything is
 * taken from the heap for it: a file too long is never read.
 */

static int pictures_load(FAR struct pictures_s *set, FAR const char *files)
{
  FAR const pnut_app_pictures_t *e = &set->set;
  uint8_t head[PICTURES_HEAD];
  char path[PICTURES_PATH];
  struct stat st;
  FAR uint8_t *cells;
  size_t count = strlen(e->letters);
  size_t len = count * e->size * PICTURES_ROW(e->size);
  size_t i;
  int ret;
  int fd;
  int n;

  if (files == NULL || !pictures_entry_ok(e))
    {
      return -EINVAL;
    }

  n = snprintf(path, sizeof(path), "%s/%s/%s", files, set->app, e->file);
  if (n < 0 || n >= (int)sizeof(path))
    {
      return -ENAMETOOLONG;
    }

  /* Never waiting: a pipe in place of the file opens all the same */

  fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
  if (fd < 0)
    {
      return -errno;
    }

  cells = NULL;
  if (fstat(fd, &st) < 0)
    {
      ret = -errno;
      goto errout;
    }

  if (!S_ISREG(st.st_mode) || st.st_size != (off_t)(PICTURES_HEAD + len))
    {
      ret = -EINVAL;
      goto errout;
    }

  cells = malloc(len);
  if (cells == NULL)
    {
      ret = -ENOMEM;
      goto errout;
    }

  ret = pictures_read(fd, head, sizeof(head));
  if (ret == 0)
    {
      ret = pictures_read(fd, cells, len);
    }

  if (ret < 0)
    {
      goto errout;
    }

  if (memcmp(head, PICTURES_MAGIC, 4) != 0 || head[4] != e->size ||
      head[5] != count || head[6] != 0 || head[7] != 0)
    {
      ret = -EINVAL;
      goto errout;
    }

  /* No pixel of a fourth kind (both its bits set) */

  for (i = 0; i < len; i++)
    {
      if ((cells[i] & (cells[i] >> 1) & 0x55) != 0)
        {
          ret = -EINVAL;
          goto errout;
        }
    }

  close(fd);
  set->cells = cells;
  return 0;

errout:
  free(cells);
  close(fd);
  return ret;
}

/* What the app's manifest lists, read unless it is known: an app without
 * one, or with one that is no manifest, lists none
 */

static int pictures_list(FAR struct pictures_cache_s *cache,
                         FAR const char *apps, FAR const char *id)
{
  FAR struct pictures_list_s *list;
  FAR pnut_app_manifest_t *in;
  int ret;

  if (cache->list != NULL && strcmp(cache->list->app, id) == 0)
    {
      return 0;
    }

  list = calloc(1, sizeof(*list));
  in   = malloc(sizeof(*in));
  ret  = list == NULL || in == NULL ? -ENOMEM :
         apps == NULL ? -ENOENT : manifest_decode(apps, id, in);
  if (ret < 0 && pictures_for_now(ret))
    {
      free(in);
      free(list);
      return ret;
    }

  strlcpy(list->app, id, sizeof(list->app));
  if (ret == 0)
    {
      list->count = in->pictures_count;
      memcpy(list->sets, in->pictures, sizeof(list->sets));
    }

  free(in);
  free(cache->list);
  cache->list = list;
  return 0;
}

/* A set's entry in the app's manifest: 0, or pictures_listed()'s errors */

static int pictures_entry(FAR struct pictures_cache_s *cache,
                          FAR const char *apps, FAR const char *id,
                          FAR const char *name,
                          FAR const pnut_app_pictures_t **out)
{
  FAR const struct pictures_list_s *list;
  int ret = pictures_list(cache, apps, id);
  int i;

  if (ret < 0)
    {
      return ret;
    }

  list = cache->list;
  for (i = 0; i < list->count; i++)
    {
      if (strcmp(list->sets[i].name, name) == 0)
        {
          *out = &list->sets[i];
          return 0;
        }
    }

  return -ENOENT;
}

static void pictures_free(FAR struct pictures_s *set)
{
  free(set->cells);
  free(set);
}

/* Out of the cache: freed now, or once the last Board lets it go */

static void pictures_drop(FAR struct pictures_cache_s *cache, int i)
{
  FAR struct pictures_s *set = cache->kept[i];

  cache->kept[i] = NULL;
  if (set != NULL && set->users > 0)
    {
      set->stale = true;
    }
  else if (set != NULL)
    {
      pictures_free(set);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int pictures_listed(FAR struct pictures_cache_s *cache, FAR const char *apps,
                    FAR const char *id, FAR const char *name)
{
  FAR const pnut_app_pictures_t *entry;

  return pictures_entry(cache, apps, id, name, &entry);
}

int pictures_get(FAR struct pictures_cache_s *cache, FAR const char *apps,
                 FAR const char *files, FAR const char *id,
                 FAR const char *name, FAR struct pictures_s **set,
                 FAR bool *fresh)
{
  FAR const pnut_app_pictures_t *entry;
  FAR struct pictures_s *s;
  int ret;
  int i;

  *fresh = false;
  for (i = 0; i < PICTURES_KEPT; i++)
    {
      s = cache->kept[i];
      if (s != NULL && strcmp(s->set.name, name) == 0 &&
          strcmp(s->app, id) == 0)
        {
          break;
        }
    }

  if (i == PICTURES_KEPT)
    {
      ret = pictures_entry(cache, apps, id, name, &entry);
      if (ret < 0)
        {
          return ret;
        }

      s = calloc(1, sizeof(*s));
      if (s == NULL)
        {
          return -ENOMEM;
        }

      strlcpy(s->app, id, sizeof(s->app));
      s->set   = *entry;
      s->error = pictures_load(s, files);
      if (pictures_for_now(s->error))
        {
          ret = s->error;
          pictures_free(s);
          return ret;
        }

      *fresh = true;
      i--;                        /* The oldest gives it its place */
      pictures_drop(cache, i);
    }

  /* The newest first */

  for (; i > 0; i--)
    {
      cache->kept[i] = cache->kept[i - 1];
    }

  cache->kept[0] = s;
  s->users++;
  *set = s;
  return 0;
}

void pictures_put(FAR struct pictures_s *set)
{
  if (set != NULL && --set->users == 0 && set->stale)
    {
      pictures_free(set);
    }
}

void pictures_forget(FAR struct pictures_cache_s *cache, FAR const char *id)
{
  int i;

  if (cache->list != NULL &&
      (id == NULL || strcmp(cache->list->app, id) == 0))
    {
      free(cache->list);
      cache->list = NULL;
    }

  for (i = 0; i < PICTURES_KEPT; i++)
    {
      if (cache->kept[i] != NULL &&
          (id == NULL || strcmp(cache->kept[i]->app, id) == 0))
        {
          pictures_drop(cache, i);
        }
    }
}

int pictures_cell(FAR const struct pictures_s *set, char letter)
{
  FAR const char *p;

  if (set == NULL || set->cells == NULL || letter == '\0')
    {
      return -1;
    }

  p = strchr(set->set.letters, letter);
  return p != NULL ? p - set->set.letters : -1;
}

int pictures_pixel(FAR const struct pictures_s *set, int cell, int x, int y)
{
  size_t row = PICTURES_ROW(set->set.size);
  uint8_t four = set->cells[(cell * set->set.size + y) * row + x / 4];

  return (four >> (6 - 2 * (x % 4))) & 3;
}
