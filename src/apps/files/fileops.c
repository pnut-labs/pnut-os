/****************************************************************************
 * pnut-os/src/apps/files/fileops.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Files' changes to the card with POSIX calls (RFC 0011): a rename that
 * never replaces a name, and a delete of a folder walked without
 * recursion: a folder's files go as it is read, then the first folder
 * found in it is entered; a folder found empty goes, and its parent is
 * read again.  Also a text file read whole, for the Editor.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <pnut/worker.h>

#include "fileops.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A name as a folder gives it: longer than the listing's, which leaves
 * out those over FILES_NAME_MAX, but a folder deleted holds them too
 */

#define FILES_DNAME  sizeof(((FAR struct dirent *)0)->d_name)

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A name's start in a path */

static FAR const char *files_base(FAR const char *path)
{
  FAR const char *slash = strrchr(path, '/');

  return slash != NULL ? slash + 1 : path;
}

/* path, a slash and name into out (FILES_PATH_MAX bytes) */

static int files_cat(FAR const char *path, size_t len, FAR const char *name,
                     FAR char *out)
{
  int ret = snprintf(out, FILES_PATH_MAX, "%.*s/%s", (int)len, path, name);

  return ret >= 0 && ret < FILES_PATH_MAX ? OK : -ENAMETOOLONG;
}

/* A rename to o->to, from o->path: refused for a name taken by another */

static int files_rename_to(FAR struct files_op_s *o)
{
  struct stat from;
  struct stat to;

  if (stat(o->path, &from) < 0)
    {
      return -errno;
    }

  if (strcmp(o->path, o->to) == 0)
    {
      return OK;                  /* The same name: nothing to do */
    }

  /* A name found is taken, even the name's own with its case changed,
   * which FAT finds as the same file: NuttX's rename() would remove it
   * first, and then have nothing to rename
   */

  if (stat(o->to, &to) == 0)
    {
      return -EEXIST;
    }
  else if (errno != ENOENT)
    {
      return -errno;
    }

  return rename(o->path, o->to) < 0 ? -errno : OK;
}

/* The kind of a name read in a folder: a folder or not */

static bool files_is_dir(FAR const struct dirent *de, FAR const char *path)
{
  struct stat st;

  if (de->d_type != DT_UNKNOWN)
    {
      return de->d_type == DT_DIR;
    }

  return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* One pass over the folder o->path: its files deleted, and the first
 * folder in it named in sub (FILES_DNAME bytes; empty: none)
 */

static int files_clear(FAR struct files_op_s *o, FAR char *sub)
{
  FAR struct dirent *de;
  FAR DIR *dir;
  char full[FILES_PATH_MAX];
  size_t len = strlen(o->path);
  int ret = OK;

  sub[0] = '\0';
  dir = opendir(o->path);
  if (dir == NULL)
    {
      return -errno;
    }

  for (; ; )
    {
      if (o->cancel)
        {
          ret = -ECANCELED;
          break;
        }

      errno = 0;
      de = readdir(dir);
      if (de == NULL)
        {
          ret = -errno;
          break;
        }

      if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
        {
          continue;
        }

      ret = files_cat(o->path, len, de->d_name, full);
      if (ret < 0)
        {
          break;
        }

      if (files_is_dir(de, full))
        {
          if (sub[0] == '\0')
            {
              strlcpy(sub, de->d_name, FILES_DNAME);
            }

          continue;
        }

      if (unlink(full) < 0)
        {
          ret = -errno;
          break;
        }

      o->removed++;
    }

  closedir(dir);
  return ret;
}

static void files_op_run(FAR void *arg)
{
  FAR struct files_op_s *o = arg;

  o->ret = o->op == FILES_RENAME ? files_rename_to(o) : files_remove(o);
}

static void files_op_done(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct files_op_s *o = arg;

  o->busy = false;
  o->done(o, o->ret, o->arg);
}

static int files_op_submit(FAR struct pnut_loop_s *loop,
                           FAR struct files_op_s *o, uint8_t op,
                           files_op_done_t done, FAR void *arg)
{
  int ret;

  o->op      = op;
  o->done    = done;
  o->arg     = arg;
  o->ret     = OK;
  o->removed = 0;
  ret = pnut_job_submit(loop, files_op_run, files_op_done, o);
  if (ret == OK)
    {
      o->busy = true;
    }

  return ret;
}

/* A text file read on the worker */

static void files_text_run(FAR void *arg)
{
  FAR struct files_text_s *t = arg;

  t->ret = files_read_text(t->path, t->buf, t->size, &t->len);
}

static void files_text_done(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct files_text_s *t = arg;

  t->busy = false;
  t->done(t, t->ret, t->arg);
}

/* The path a name is renamed to: in from's folder */

static int files_target(FAR struct files_op_s *o, FAR const char *from,
                        FAR const char *name)
{
  FAR const char *base;

  if (strlen(from) >= sizeof(o->path))
    {
      return -ENAMETOOLONG;
    }

  if (!files_name_ok(name))
    {
      return -EINVAL;
    }

  strlcpy(o->path, from, sizeof(o->path));
  base = files_base(o->path);
  return files_cat(o->path, base > o->path ? base - o->path - 1 : 0, name,
                   o->to);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

bool files_name_ok(FAR const char *name)
{
  size_t len = strlen(name);
  size_t i;

  if (len == 0 || len > FILES_NAME_MAX || name[0] == '.' ||
      name[0] == ' ' || name[len - 1] == '.' || name[len - 1] == ' ')
    {
      return false;
    }

  for (i = 0; i < len; i++)
    {
      if ((uint8_t)name[i] < 0x20 || name[i] == 0x7f ||
          strchr("/\\:*?\"<>|", name[i]) != NULL)
        {
          return false;
        }
    }

  return true;
}

bool files_is_text(FAR const char *name)
{
  static FAR const char * const exts[] =
  {
    FILES_TEXT_EXTS
  };

  size_t len = strlen(name);
  size_t n;
  size_t i;

  for (i = 0; i < sizeof(exts) / sizeof(exts[0]); i++)
    {
      n = strlen(exts[i]);
      if (len > n && strcasecmp(name + len - n, exts[i]) == 0)
        {
          return true;
        }
    }

  return false;
}

int files_read_text(FAR const char *path, FAR char *buf, size_t size,
                    FAR size_t *len)
{
  struct stat st;
  size_t got = 0;
  ssize_t n;
  char more;
  int ret = OK;
  int fd;

  *len = 0;
  fd = open(path, O_RDONLY);
  if (fd < 0)
    {
      return -errno;
    }

  if (fstat(fd, &st) < 0)
    {
      ret = -errno;
    }
  else if (!S_ISREG(st.st_mode))
    {
      ret = -EISDIR;
    }
  else if ((uint64_t)st.st_size >= size)
    {
      ret = -EFBIG;
    }

  /* Read to its end, which may have come nearer or gone further since:
   * with the buffer full, one byte more says it grew past it
   */

  while (ret == OK)
    {
      n = got < size - 1 ? read(fd, buf + got, size - 1 - got) :
                           read(fd, &more, 1);
      if (n < 0 && errno == EINTR)
        {
          continue;
        }

      if (n < 0)
        {
          ret = -errno;
        }
      else if (n == 0)
        {
          break;
        }
      else if (got == size - 1)
        {
          ret = -EFBIG;
        }
      else
        {
          got += n;
        }
    }

  close(fd);
  buf[ret == OK ? got : 0] = '\0';
  *len = ret == OK ? got : 0;
  return ret;
}

size_t files_text_lines(FAR char *text, size_t len)
{
  size_t out = 0;
  size_t i;

  for (i = 0; i < len; i++)
    {
      if (text[i] == '\r')
        {
          text[out++] = '\n';
          i += i + 1 < len && text[i + 1] == '\n';
        }
      else
        {
          text[out++] = text[i];
        }
    }

  text[out] = '\0';
  return out;
}

int files_rename(FAR struct files_op_s *o, FAR const char *from,
                 FAR const char *name)
{
  int ret = files_target(o, from, name);

  return ret < 0 ? ret : files_rename_to(o);
}

int files_remove(FAR struct files_op_s *o)
{
  char sub[FILES_DNAME];
  struct stat st;
  size_t base = strlen(o->path);
  FAR char *slash;
  int ret;

  if (o->cancel)
    {
      return -ECANCELED;
    }

  if (stat(o->path, &st) < 0)
    {
      return -errno;
    }

  if (!S_ISDIR(st.st_mode))
    {
      if (unlink(o->path) < 0)
        {
          return -errno;
        }

      o->removed++;
      return OK;
    }

  /* A folder: its files, then each folder in it the same way, deepest
   * first; the path extended as a folder is entered, cut as it goes
   */

  for (; ; )
    {
      ret = files_clear(o, sub);
      if (ret < 0)
        {
          return ret;
        }

      if (sub[0] != '\0')
        {
          ret = files_cat(o->path, strlen(o->path), sub, o->to);
          if (ret < 0)
            {
              return ret;
            }

          strlcpy(o->path, o->to, sizeof(o->path));
          continue;
        }

      if (rmdir(o->path) < 0)
        {
          return -errno;
        }

      o->removed++;
      if (strlen(o->path) <= base)
        {
          return OK;
        }

      slash = strrchr(o->path, '/');
      *slash = '\0';
    }
}

int files_start_rename(FAR struct pnut_loop_s *loop,
                       FAR struct files_op_s *o, FAR const char *from,
                       FAR const char *name, files_op_done_t done,
                       FAR void *arg)
{
  int ret;

  if (o->busy)
    {
      return -EBUSY;
    }

  ret = files_target(o, from, name);
  return ret < 0 ? ret : files_op_submit(loop, o, FILES_RENAME, done, arg);
}

int files_start_remove(FAR struct pnut_loop_s *loop,
                       FAR struct files_op_s *o, FAR const char *path,
                       files_op_done_t done, FAR void *arg)
{
  if (o->busy)
    {
      return -EBUSY;
    }

  if (strlen(path) >= sizeof(o->path))
    {
      return -ENAMETOOLONG;
    }

  strlcpy(o->path, path, sizeof(o->path));
  o->cancel = false;
  return files_op_submit(loop, o, FILES_REMOVE, done, arg);
}

int files_start_read_text(FAR struct pnut_loop_s *loop,
                          FAR struct files_text_s *t, FAR const char *path,
                          FAR char *buf, size_t size,
                          files_text_done_t done, FAR void *arg)
{
  int ret;

  if (t->busy)
    {
      return -EBUSY;
    }

  if (strlen(path) >= sizeof(t->path))
    {
      return -ENAMETOOLONG;
    }

  strlcpy(t->path, path, sizeof(t->path));
  t->buf  = buf;
  t->size = size;
  t->len  = 0;
  t->ret  = OK;
  t->done = done;
  t->arg  = arg;
  ret = pnut_job_submit(loop, files_text_run, files_text_done, t);
  if (ret == OK)
    {
      t->busy = true;
    }

  return ret;
}
