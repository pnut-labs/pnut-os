/****************************************************************************
 * pnut-os/src/apps/files/filelist.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Files' listing: a folder read with POSIX calls (RFC 0011), its names
 * kept in one pool and sorted with a Shell sort (qsort has no way to name
 * the pool); a page's sizes and dates read with stat.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include <pnut/worker.h>

#include "filelist.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int files_lower(int c)
{
  return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c;
}

/* Folders first, then names, letters' case aside, then as they are */

static int files_order(FAR const struct files_s *f,
                       FAR const struct files_entry_s *a,
                       FAR const struct files_entry_s *b)
{
  FAR const uint8_t *x = (FAR const uint8_t *)f->names + a->name;
  FAR const uint8_t *y = (FAR const uint8_t *)f->names + b->name;
  int d;

  if (a->kind != b->kind)
    {
      return a->kind == FILES_DIR ? -1 : 1;
    }

  for (; ; x++, y++)
    {
      d = files_lower(*x) - files_lower(*y);
      if (d != 0 || *x == '\0')
        {
          break;
        }
    }

  return d != 0 ? d : strcmp(f->names + a->name, f->names + b->name);
}

static void files_sort(FAR struct files_s *f)
{
  static const uint16_t gaps[] =
  {
    701, 301, 132, 57, 23, 10, 4, 1
  };

  struct files_entry_s e;
  size_t g;
  int gap;
  int i;
  int j;

  for (g = 0; g < sizeof(gaps) / sizeof(gaps[0]); g++)
    {
      gap = gaps[g];
      for (i = gap; i < f->count; i++)
        {
          e = f->entries[i];
          for (j = i; j >= gap &&
                      files_order(f, &f->entries[j - gap], &e) > 0;
               j -= gap)
            {
              f->entries[j] = f->entries[j - gap];
            }

          f->entries[j] = e;
        }
    }
}

/* A path in f: the folder and a name */

static int files_path(FAR const char *dir, FAR const char *name,
                      FAR char *out)
{
  size_t len = strlen(dir);
  int ret;

  ret = snprintf(out, FILES_PATH_MAX, "%s%s%s", dir,
                 len > 0 && dir[len - 1] == '/' ? "" : "/", name);
  return ret < FILES_PATH_MAX ? OK : -ENAMETOOLONG;
}

/* A UTF-8 character's length, or 0 for a byte that starts none (FAT
 * without CONFIG_FAT_LFN_UTF8 gives each letter's low byte, which may
 * be a control: e-ogonek's is 0x19)
 */

static size_t files_char(FAR const char *s)
{
  uint8_t c = (uint8_t)s[0];
  size_t len;
  size_t i;

  if (c < 0x80)
    {
      return 1;
    }

  len = (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 :
        (c & 0xf8) == 0xf0 ? 4 : 0;
  for (i = 1; i < len; i++)
    {
      if (((uint8_t)s[i] & 0xc0) != 0x80)
        {
          return 0;
        }
    }

  return len;
}

static void files_job_run(FAR void *arg)
{
  FAR struct files_s *f = arg;

  f->ret = f->op == FILES_LIST ? files_list(f, f->want) :
           files_details(f, f->want_first, f->want_count);
}

static void files_job_done(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct files_s *f = arg;

  f->busy = false;
  f->done(f, f->ret, f->arg);
}

static int files_submit(FAR struct pnut_loop_s *loop,
                        FAR struct files_s *f, uint8_t op,
                        files_done_t done, FAR void *arg)
{
  int ret;

  f->op   = op;
  f->done = done;
  f->arg  = arg;
  f->ret  = OK;
  ret = pnut_job_submit(loop, files_job_run, files_job_done, f);
  if (ret == OK)
    {
      f->busy = true;
    }

  return ret;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int files_list(FAR struct files_s *f, FAR const char *path)
{
  FAR struct dirent *de;
  FAR DIR *dir;
  struct stat st;
  char full[FILES_PATH_MAX];
  size_t len = strlen(path);
  uint8_t kind;
  int ret = OK;

  if (len >= FILES_PATH_MAX)
    {
      return -ENAMETOOLONG;
    }

  /* The folder, without a slash at its end but for the root */

  memmove(f->path, path, len + 1);
  while (len > 1 && f->path[len - 1] == '/')
    {
      f->path[--len] = '\0';
    }

  f->count = 0;
  f->used  = 0;
  f->more  = false;
  f->npage = 0;
  f->first = 0;

  dir = opendir(f->path);
  if (dir == NULL)
    {
      return -errno;
    }

  for (; ; )
    {
      errno = 0;
      de = readdir(dir);
      if (de == NULL)
        {
          ret = -errno;
          break;
        }

      len = strlen(de->d_name);
      if (de->d_name[0] == '.' || len > FILES_NAME_MAX)
        {
          continue;                 /* ., .., hidden; none on the phone */
        }

      if (de->d_type == DT_DIR)
        {
          kind = FILES_DIR;
        }
      else if (de->d_type != DT_UNKNOWN)
        {
          kind = FILES_FILE;
        }
      else
        {
          kind = files_path(f->path, de->d_name, full) == OK &&
                 stat(full, &st) == 0 && S_ISDIR(st.st_mode) ?
                 FILES_DIR : FILES_FILE;
        }

      if (f->count >= FILES_NAMES_MAX || f->used + len + 1 > FILES_POOL)
        {
          f->more = true;
          break;
        }

      memcpy(f->names + f->used, de->d_name, len + 1);
      f->entries[f->count].name = f->used;
      f->entries[f->count].kind = kind;
      f->count++;
      f->used += len + 1;
    }

  closedir(dir);
  if (ret < 0)
    {
      f->count = 0;
      return ret;
    }

  files_sort(f);
  return OK;
}

int files_details(FAR struct files_s *f, uint16_t first, uint8_t count)
{
  FAR struct files_detail_s *d;
  char full[FILES_PATH_MAX];
  struct stat st;
  int ret = OK;
  uint8_t i;

  if (count > FILES_PAGE_MAX || (first >= f->count && first > 0))
    {
      return -EINVAL;
    }

  if (count > f->count - first)
    {
      count = f->count - first;
    }

  f->first = first;
  f->npage = count;
  for (i = 0; i < count; i++)
    {
      d = &f->page[i];
      memset(d, 0, sizeof(*d));
      if (files_path(f->path, files_name(f, first + i), full) != OK)
        {
          continue;
        }

      if (stat(full, &st) == 0)
        {
          d->size     = st.st_size;
          d->modified = (int64_t)st.st_mtime;
          d->ok       = true;
        }
      else if (files_failed(-errno, false) == FILES_NOCARD)
        {
          ret = -errno;             /* The card, not the name, is gone */
        }
    }

  return ret;
}

int files_start_list(FAR struct pnut_loop_s *loop, FAR struct files_s *f,
                     FAR const char *path, files_done_t done,
                     FAR void *arg)
{
  if (f->busy)
    {
      return -EBUSY;
    }

  if (strlen(path) >= sizeof(f->want))
    {
      return -ENAMETOOLONG;
    }

  strlcpy(f->want, path, sizeof(f->want));
  return files_submit(loop, f, FILES_LIST, done, arg);
}

int files_start_details(FAR struct pnut_loop_s *loop,
                        FAR struct files_s *f, uint16_t first,
                        uint8_t count, files_done_t done, FAR void *arg)
{
  if (f->busy)
    {
      return -EBUSY;
    }

  f->want_first = first;
  f->want_count = count;
  return files_submit(loop, f, FILES_DETAILS, done, arg);
}

FAR const char *files_name(FAR const struct files_s *f, uint16_t i)
{
  return i < f->count ? f->names + f->entries[i].name : NULL;
}

FAR const struct files_detail_s *files_detail(FAR const struct files_s *f,
                                              uint16_t i)
{
  if (i < f->first || i - f->first >= f->npage)
    {
      return NULL;
    }

  return &f->page[i - f->first];
}

void files_row_name(FAR const struct files_s *f, uint16_t i,
                    FAR char *out)
{
  FAR const char *name = files_name(f, i);
  size_t len = 0;
  size_t c;

  while (name != NULL && name[len] != '\0')
    {
      c = files_char(name + len);
      if (len + (c == 0 ? 1 : c) > FILES_ROW_NAME)
        {
          break;
        }

      if (c == 0 || (c == 1 && ((uint8_t)name[len] < 0x20 ||
                                name[len] == 0x7f)))
        {
          out[len++] = '?';         /* Not a character: shown as one */
          continue;
        }

      memcpy(out + len, name + len, c);
      len += c;
    }

  out[len] = '\0';
}

int files_join(FAR const struct files_s *f, uint16_t i, FAR char *out)
{
  if (i >= f->count)
    {
      return -EINVAL;
    }

  return files_path(f->path, files_name(f, i), out);
}

int files_state(FAR const pnut_storage_info_t *info, FAR const char *name)
{
  pb_size_t i;

  for (i = 0; i < info->volumes_count; i++)
    {
      if (strcmp(info->volumes[i].name, name) != 0)
        {
          continue;
        }

      switch (info->volumes[i].state)
        {
          case PNUT_STORAGE_VOLUME_STATE_MOUNTED:
            return FILES_READY;

          case PNUT_STORAGE_VOLUME_STATE_UNSUPPORTED:
          case PNUT_STORAGE_VOLUME_STATE_FAILED:
            return FILES_CANTREAD;

          default:
            return FILES_NOCARD;
        }
    }

  return FILES_NOCARD;
}

int files_failed(int ret, bool root)
{
  switch (ret)
    {
      case -ENOENT:                 /* The root: its mount gone */
        return root ? FILES_NOCARD : FILES_CANTOPEN;

      case -ENODEV:
      case -ENXIO:
      case -EIO:
        return FILES_NOCARD;

      default:
        return root ? FILES_CANTREAD : FILES_CANTOPEN;
    }
}

void files_size_text(uint64_t bytes, char sep, FAR char *buf, size_t size)
{
  static const char *const units[] =
  {
    "kB", "MB", "GB", "TB"
  };

  uint64_t unit = 1000;
  uint64_t tenths;
  uint64_t whole;
  size_t i;

  if (bytes < 1000)
    {
      snprintf(buf, size, "%lu B", (unsigned long)bytes);
      return;
    }

  for (i = 0; ; i++, unit *= 1000)
    {
      tenths = bytes / (unit / 10) + (bytes % (unit / 10) >= unit / 20);
      if (tenths < 100)
        {
          if (tenths % 10 != 0)
            {
              snprintf(buf, size, "%lu%c%lu %s",
                       (unsigned long)(tenths / 10), sep,
                       (unsigned long)(tenths % 10), units[i]);
            }
          else
            {
              snprintf(buf, size, "%lu %s", (unsigned long)(tenths / 10),
                       units[i]);
            }

          return;
        }

      whole = bytes / unit + (bytes % unit >= unit / 2);
      if (whole < 1000 || i == sizeof(units) / sizeof(units[0]) - 1)
        {
          snprintf(buf, size, "%lu %s", (unsigned long)whole, units[i]);
          return;
        }
    }
}
