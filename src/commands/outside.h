/****************************************************************************
 * pnut-os/src/commands/outside.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 * What came from outside the phone, as a command prints it.
 *
 ****************************************************************************/

#ifndef __PNUT_OS_COMMANDS_OUTSIDE_H
#define __PNUT_OS_COMMANDS_OUTSIDE_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/****************************************************************************
 * Inline Functions
 ****************************************************************************/

/* How many bytes the character at text takes, at most size: 0 where they
 * are no UTF-8, cut short, overlong, a surrogate or past U+10FFFF
 */

static inline size_t outside_whole(FAR const char *text, size_t size)
{
  FAR const uint8_t *p = (FAR const uint8_t *)text;
  size_t n = p[0] < 0x80 ? 1 :
             p[0] >= 0xc2 && p[0] <= 0xdf ? 2 :
             p[0] >= 0xe0 && p[0] <= 0xef ? 3 :
             p[0] >= 0xf0 && p[0] <= 0xf4 ? 4 : 0;
  size_t i;

  for (i = 1; i < n; i++)
    {
      if (i >= size || (p[i] & 0xc0) != 0x80)
        {
          return 0;
        }
    }

  return (p[0] == 0xe0 && p[1] < 0xa0) || (p[0] == 0xed && p[1] >= 0xa0) ||
         (p[0] == 0xf0 && p[1] < 0x90) || (p[0] == 0xf4 && p[1] >= 0x90) ?
         0 : n;
}

/* A name or a text that a stranger may have written, of at most size bytes:
 * a terminal would obey the control characters in it (its escapes begin
 * with one), so each is shown as '?', U+0080 to U+009F too, and so is every
 * byte that is no UTF-8, as some terminals take one for such a character.
 * Letters of any language stay.  With newline, what a line's end is shown
 * as; NULL where the text is one line.
 */

static inline void outside_print(FAR const char *text, size_t size,
                                 FAR const char *newline)
{
  uint8_t c;
  size_t i;
  size_t n;

  for (i = 0; i < size && text[i] != '\0'; i += n == 0 ? 1 : n)
    {
      c = (uint8_t)text[i];
      n = outside_whole(&text[i], size - i);
      if (c == '\n' && newline != NULL)
        {
          printf("%s", newline);
        }
      else if (n == 0 || c < 0x20 || c == 0x7f ||
               (c == 0xc2 && (uint8_t)text[i + 1] < 0xa0))
        {
          printf("?");
        }
      else
        {
          printf("%.*s", (int)n, &text[i]);
        }
    }
}

#endif /* __PNUT_OS_COMMANDS_OUTSIDE_H */
