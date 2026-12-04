/****************************************************************************
 * pnut-os/src/boot/boot.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The boot screen's picture: read, checked and drawn into a frame, without
 * the screen itself (main.c's), so that the tests run it on the computer.
 * The picture is a PBM (P4), as the screens' tests write them: a set bit
 * black, where the frame's set bit is white.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "boot.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A side of a picture at most: more than any screen this draws on */

#define BOOT_SIDE_MAX  4096

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool boot_space(uint8_t c)
{
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' ||
         c == '\f';
}

/* A number of the header, after white space: its value, at *pos the
 * character after it; 0 for none, or one too large
 */

static unsigned int boot_number(FAR const uint8_t *data, size_t len,
                                FAR size_t *pos)
{
  unsigned int value = 0;
  size_t i = *pos;

  if (i >= len || !boot_space(data[i]))
    {
      return 0;
    }

  while (i < len && boot_space(data[i]))
    {
      i++;
    }

  if (i >= len || data[i] < '0' || data[i] > '9')
    {
      return 0;
    }

  while (i < len && data[i] >= '0' && data[i] <= '9')
    {
      value = value * 10 + (data[i] - '0');
      if (value > BOOT_SIDE_MAX)
        {
          return 0;
        }

      i++;
    }

  *pos = i;
  return value;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

ssize_t boot_load(FAR const char *path, size_t max, FAR uint8_t **data)
{
  FAR uint8_t *buf;
  size_t len = 0;
  ssize_t n;
  int ret;
  int fd;

  fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    {
      return -errno;
    }

  /* One byte more than max: a longer file is found by reading it */

  buf = malloc(max + 1);
  if (buf == NULL)
    {
      close(fd);
      return -ENOMEM;
    }

  for (; ; )
    {
      n = read(fd, buf + len, max + 1 - len);
      if (n < 0 && errno == EINTR)
        {
          continue;
        }

      if (n <= 0)
        {
          break;
        }

      len += n;
      if (len > max)
        {
          break;
        }
    }

  ret = n < 0 ? -errno : len > max ? -EFBIG : 0;
  close(fd);
  if (ret < 0)
    {
      free(buf);
      return ret;
    }

  *data = buf;
  return len;
}

int boot_parse(FAR const uint8_t *data, size_t len,
               FAR struct boot_picture_s *pic)
{
  unsigned int width;
  unsigned int height;
  size_t pos = 2;
  size_t stride;

  if (len < 2 || data[0] != 'P' || data[1] != '4')
    {
      return -EINVAL;
    }

  width  = boot_number(data, len, &pos);
  height = boot_number(data, len, &pos);
  if (width == 0 || height == 0 || pos >= len || !boot_space(data[pos]))
    {
      return -EINVAL;
    }

  pos++;
  stride = (width + 7) / 8;
  if (len - pos != stride * height)
    {
      return -EINVAL;
    }

  pic->width  = width;
  pic->height = height;
  pic->stride = stride;
  pic->bits   = data + pos;
  return 0;
}

int boot_draw(FAR const struct boot_picture_s *pic, FAR uint8_t *frame,
              size_t stride, uint16_t width, uint16_t height)
{
  FAR const uint8_t *src;
  FAR uint8_t *row;
  uint16_t y;
  size_t x;

  if (pic->width != width || pic->height != height || stride < pic->stride)
    {
      return -EINVAL;
    }

  for (y = 0; y < height; y++)
    {
      src = pic->bits + y * pic->stride;
      row = frame + y * stride;
      for (x = 0; x < pic->stride; x++)
        {
          row[x] = (uint8_t)~src[x];
        }
    }

  return 0;
}
