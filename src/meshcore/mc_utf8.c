/****************************************************************************
 * pnut-os/src/meshcore/mc_utf8.c
 *
 * SPDX-License-Identifier: MIT
 *
 * The two functions here are ported to C from MeshCore
 * (https://github.com/meshcore-dev/MeshCore, src/helpers/UTF8Helpers.h),
 * whose licence is:
 *
 * MIT License
 *
 * Copyright (c) 2025 Scott Powell / rippleradios.com
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 *
 ****************************************************************************/

/* MeshCore's rules for UTF-8 (mc_utf8.h).  They are kept exactly: they
 * decide whether another node takes a text.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include "mc_utf8.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The bytes of a character that starts with this one; 0 when none does */

static size_t utf8_sequence(uint8_t first)
{
  if (first <= 0x7f)
    {
      return 1;
    }

  if (first >= 0xc2 && first <= 0xdf)
    {
      return 2;
    }

  if (first >= 0xe0 && first <= 0xef)
    {
      return 3;
    }

  return first >= 0xf0 && first <= 0xf4 ? 4 : 0;
}

static bool utf8_continuation(uint8_t byte)
{
  return (byte & 0xc0) == 0x80;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mc_utf8_text
 ****************************************************************************/

bool mc_utf8_text(FAR const uint8_t *data, size_t len)
{
  size_t offset = 0;
  size_t sequence;
  size_t null_pos;
  size_t i;

  while (offset < len && data[offset] != 0)
    {
      if (data[offset] < 0x20 && data[offset] != '\t' &&
          data[offset] != '\n' && data[offset] != '\r')
        {
          return false;
        }

      sequence = utf8_sequence(data[offset]);
      if (sequence == 0 || offset + sequence > len)
        {
          return false;
        }

      for (i = 1; i < sequence; i++)
        {
          if (!utf8_continuation(data[offset + i]))
            {
              return false;
            }
        }

      offset += sequence;
    }

  null_pos = offset;
  for (offset++; offset < len; offset++)
    {
      if (data[offset] != 0 &&
          (offset != null_pos + 1 || data[offset] < 4 ||
           data[offset] == 0xff))
        {
          return false;
        }
    }

  return true;
}

/****************************************************************************
 * Name: mc_utf8_prefix
 ****************************************************************************/

size_t mc_utf8_prefix(FAR const char *text, size_t max)
{
  FAR const uint8_t *data = (FAR const uint8_t *)text;
  size_t offset = 0;
  size_t sequence;
  uint8_t second;
  size_t i;

  while (offset < max && data[offset] != 0)
    {
      sequence = utf8_sequence(data[offset]);
      if (sequence == 0 || offset + sequence > max)
        {
          break;
        }

      for (i = 1; i < sequence; i++)
        {
          if (!utf8_continuation(data[offset + i]))
            {
              return offset;
            }
        }

      /* Forms longer than they need be, surrogates, over U+10FFFF */

      second = sequence > 2 ? data[offset + 1] : 0;
      if ((data[offset] == 0xe0 && second < 0xa0) ||
          (data[offset] == 0xed && second > 0x9f) ||
          (data[offset] == 0xf0 && second < 0x90) ||
          (data[offset] == 0xf4 && second > 0x8f))
        {
          break;
        }

      offset += sequence;
    }

  return offset;
}
