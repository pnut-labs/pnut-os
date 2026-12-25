/****************************************************************************
 * pnut-os/src/lib/file.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A file replaced safely (pnut/file.h, RFC 0011): written beside the old
 * one, flushed, renamed over it.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include <pnut/file.h>

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The folders above a file, made as needed */

static int file_mkdirs(FAR char *path)
{
  FAR char *p;

  for (p = path + 1; (p = strchr(p, '/')) != NULL; p++)
    {
      *p = '\0';
      if (mkdir(path, 0700) < 0 && errno != EEXIST)
        {
          *p = '/';
          return -errno;
        }

      *p = '/';
    }

  return OK;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int pnut_file_open_new(FAR const char *path, FAR char *temp, size_t size)
{
  FAR const char *name;
  int ret;
  int fd;

  name = strrchr(path, '/');
  name = name != NULL ? name + 1 : path;
  if (name[0] == '\0')
    {
      return -EINVAL;
    }

  ret = snprintf(temp, size, "%s" PNUT_FILE_NEW, path);
  if (ret < 0 || (size_t)ret >= size ||
      strlen(name) + sizeof(PNUT_FILE_NEW) - 1 > NAME_MAX)
    {
      return -ENAMETOOLONG;
    }

  ret = file_mkdirs(temp);
  if (ret < 0)
    {
      return ret;
    }

  fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  return fd < 0 ? -errno : fd;
}

int pnut_file_write(int fd, FAR const void *data, size_t len)
{
  FAR const uint8_t *p = data;
  ssize_t n;

  while (len > 0)
    {
      n = write(fd, p, len);
      if (n < 0 && errno == EINTR)
        {
          continue;
        }

      if (n < 0)
        {
          return -errno;
        }

      p   += n;
      len -= n;
    }

  return OK;
}

int pnut_file_close_new(int fd)
{
  int ret = OK;

  if (fsync(fd) < 0 && errno != EINVAL && errno != ENOSYS)
    {
      ret = -errno;
    }

  if (close(fd) < 0 && ret == OK)
    {
      ret = -errno;
    }

  return ret;
}

int pnut_file_replace(FAR const char *path, FAR const void *data,
                      size_t len)
{
  char temp[PATH_MAX];
  int ret;
  int fd;

  fd = pnut_file_open_new(path, temp, sizeof(temp));
  if (fd < 0)
    {
      return fd;
    }

  ret = pnut_file_write(fd, data, len);
  if (ret < 0)
    {
      close(fd);
    }
  else
    {
      ret = pnut_file_close_new(fd);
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
