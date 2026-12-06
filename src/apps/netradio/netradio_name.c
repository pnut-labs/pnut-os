/****************************************************************************
 * pnut-os/src/apps/netradio/netradio_name.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Stations' words as the system UI's fonts draw them (netradio_name.h).
 * The fonts hold Latin (ASCII, Latin-1, Latin Extended-A) and some
 * punctuation; the system UI shows any other character of an app's text as
 * its bytes, \xNN, so the Radio app sends only those it draws.  The
 * directory's popular stations have names in Cyrillic, which are spelled in
 * Latin letters (a plain English scheme: Zh, Kh, Ts, Ch, Sh, Shch, Yu, Ya),
 * and in Arabic, which no scheme spells well without its vowels: those
 * characters are dropped, and a name with nothing left is told by its
 * country and its tags.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "netradio_name.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NAME_ELLIPSIS   "\xe2\x80\xa6"
#define NAME_DOT        " \xc2\xb7 "      /* Between the parts of a title */
#define NAME_WORK       256               /* Twice a name, spelled out */

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* Cyrillic's capitals in Latin letters: U+0400 to U+042F, its small
 * letters (U+0430 to U+045F) the same in small ones; the hard and soft
 * signs as nothing
 */

static const char g_name_cyrillic[48][5] =
{
  "E", "Yo", "Dj", "Gj", "Ye", "Dz", "I", "Yi",           /* U+0400 */
  "J", "Lj", "Nj", "C", "Kj", "I", "U", "Dz",             /* U+0408 */
  "A", "B", "V", "G", "D", "E", "Zh", "Z",                /* U+0410 */
  "I", "Y", "K", "L", "M", "N", "O", "P",                 /* U+0418 */
  "R", "S", "T", "U", "F", "Kh", "Ts", "Ch",              /* U+0420 */
  "Sh", "Shch", "", "Y", "", "E", "Yu", "Ya",             /* U+0428 */
};

/* The punctuation, past ASCII, that the fonts draw (tools/mkfont.py's
 * TEXT, as describe.c's describe_drawn() lets a name's through)
 */

static const uint16_t g_name_more[] =
{
  0x2013, 0x2014, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2026,
  0x20ac, 0x2190, 0x2192
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The code point at p, and its bytes in *len; for a byte that starts
 * none, or a sequence broken, U+FFFD over one byte
 */

static uint32_t name_point(FAR const char *s, FAR int *len)
{
  FAR const uint8_t *p = (FAR const uint8_t *)s;
  uint32_t cp;
  int n;
  int i;

  n = p[0] < 0x80 ? 1 : (p[0] & 0xe0) == 0xc0 ? 2 :
      (p[0] & 0xf0) == 0xe0 ? 3 : (p[0] & 0xf8) == 0xf0 ? 4 : 0;
  if (n == 0)
    {
      *len = 1;
      return 0xfffd;
    }

  cp = n == 1 ? p[0] : n == 2 ? p[0] & 0x1f : n == 3 ? p[0] & 0x0f :
       p[0] & 0x07;
  for (i = 1; i < n; i++)
    {
      if ((p[i] & 0xc0) != 0x80)
        {
          *len = 1;
          return 0xfffd;
        }

      cp = cp << 6 | (p[i] & 0x3f);
    }

  *len = n;
  return cp;
}

/* Whether the fonts draw a character as it is */

static bool name_drawn(uint32_t cp)
{
  size_t i;

  if ((cp >= 0x20 && cp < 0x7f && cp != '\\') ||
      (cp > 0xa0 && cp <= 0x17f && cp != 0xad))
    {
      return true;
    }

  for (i = 0; i < sizeof(g_name_more) / sizeof(g_name_more[0]); i++)
    {
      if (cp == g_name_more[i])
        {
          return true;
        }
    }

  return false;
}

/* A Cyrillic letter's place in the table, and whether it is a capital;
 * -1 for none spelled (Ґ apart)
 */

static int name_cyrillic(uint32_t cp, FAR bool *capital)
{
  *capital = cp < 0x430 || cp == 0x490;
  if (cp >= 0x400 && cp < 0x430)
    {
      return cp - 0x400;
    }

  if (cp >= 0x430 && cp < 0x450)
    {
      return cp - 0x430 + 16;
    }

  if (cp >= 0x450 && cp < 0x460)
    {
      return cp - 0x450;
    }

  return -1;
}

static bool name_cyrillic_capital(uint32_t cp)
{
  return (cp >= 0x400 && cp < 0x430) || cp == 0x490;
}

static bool name_cyrillic_letter(uint32_t cp)
{
  return (cp >= 0x400 && cp < 0x460) || cp == 0x490 || cp == 0x491;
}

/* Append bytes to the work buffer, if they fit */

static void name_put(FAR char *buf, FAR size_t *n, FAR const char *s,
                     size_t len)
{
  if (*n + len < NAME_WORK)
    {
      memcpy(buf + *n, s, len);
      *n += len;
    }
}

/* A Cyrillic letter spelled: a small one in small letters; a capital of
 * two letters or more all capitals in a word of capitals (SHANS), else
 * its first alone (Shum)
 */

static void name_spell(FAR char *buf, FAR size_t *n, uint32_t cp,
                       uint32_t prev, uint32_t next)
{
  FAR const char *latin;
  char out[5];
  bool capital;
  bool caps;
  size_t len;
  size_t i;
  int at;

  if (cp == 0x490 || cp == 0x491)
    {
      name_put(buf, n, cp == 0x490 ? "G" : "g", 1);
      return;
    }

  at = name_cyrillic(cp, &capital);
  if (at < 0)
    {
      return;
    }

  latin = g_name_cyrillic[at];
  len   = strlen(latin);
  caps  = capital && (name_cyrillic_capital(next) ||
                      (!name_cyrillic_letter(next) &&
                       name_cyrillic_capital(prev)));
  for (i = 0; i < len; i++)
    {
      out[i] = latin[i];
      if (!capital || (i > 0 && !caps))
        {
          out[i] = (char)(out[i] | 0x20);   /* ASCII's small letter */
        }
      else if (caps)
        {
          out[i] = (char)(out[i] & ~0x20);  /* ... and its capital */
        }
    }

  name_put(buf, n, out, len);
}

/* Whether the work buffer's text at p is a separator to trim at an end,
 * and its bytes
 */

static int name_separator(FAR const char *p)
{
  static const char *const marks[] =
  {
    "\xc2\xb7", "\xe2\x80\xa2", "\xe2\x80\x93", "\xe2\x80\x94"
  };

  size_t i;

  if (strchr(" -|/:;,*~_+=", *p) != NULL && *p != '\0')
    {
      return 1;
    }

  for (i = 0; i < sizeof(marks) / sizeof(marks[0]); i++)
    {
      if (strncmp(p, marks[i], strlen(marks[i])) == 0)
        {
          return strlen(marks[i]);
        }
    }

  return 0;
}

/* The separator ending text of len bytes: its bytes, or 0 */

static int name_separator_end(FAR const char *buf, size_t len)
{
  int k;

  for (k = 1; k <= 3 && (size_t)k <= len; k++)
    {
      if (((uint8_t)buf[len - k] & 0xc0) != 0x80 &&
          name_separator(buf + len - k) == k)
        {
          return k;
        }
    }

  return 0;
}

/* Brackets with nothing but spaces between them taken out */

static size_t name_unbracket(FAR char *buf, size_t len)
{
  size_t i;
  size_t j;

  for (i = 0; i < len; i++)
    {
      if (buf[i] != '(' && buf[i] != '[')
        {
          continue;
        }

      for (j = i + 1; j < len && buf[j] == ' '; j++)
        {
        }

      if (j < len && buf[j] == (buf[i] == '(' ? ')' : ']'))
        {
          memmove(buf + i, buf + j + 1, len - j - 1);
          len -= j + 1 - i;
          buf[len] = '\0';
          i = (size_t)-1;         /* Again from the start */
        }
    }

  return len;
}

/* Runs of spaces made one */

static size_t name_squeeze(FAR char *buf, size_t len)
{
  size_t i;
  size_t o = 0;

  for (i = 0; i < len; i++)
    {
      if (buf[i] == ' ' && o > 0 && buf[o - 1] == ' ')
        {
          continue;
        }

      buf[o++] = buf[i];
    }

  buf[o] = '\0';
  return o;
}

/* Spaces and separators at either end taken off */

static size_t name_trim(FAR char *buf, size_t len)
{
  size_t start = 0;
  int k;

  while (start < len && (k = name_separator(buf + start)) > 0)
    {
      start += k;
    }

  while (len > start && (k = name_separator_end(buf, len)) > 0)
    {
      len -= k;
    }

  memmove(buf, buf + start, len - start);
  len -= start;
  buf[len] = '\0';
  return len;
}

/* One pair of brackets round the whole taken off: "(Palm FM)" */

static size_t name_unwrap(FAR char *buf, size_t len)
{
  char close;
  size_t i;
  int depth = 0;

  if (len < 2 || (buf[0] != '(' && buf[0] != '['))
    {
      return len;
    }

  close = buf[0] == '(' ? ')' : ']';
  for (i = 0; i < len; i++)
    {
      depth += buf[i] == buf[0] ? 1 : buf[i] == close ? -1 : 0;
      if (depth == 0)
        {
          break;
        }
    }

  if (i != len - 1)
    {
      return len;                 /* Its bracket closes before the end */
    }

  memmove(buf, buf + 1, len - 2);
  len -= 2;
  buf[len] = '\0';
  return name_trim(buf, len);
}

/* The letters and digits of text the fonts draw: ASCII's, and Latin-1's
 * and Latin Extended-A's letters
 */

static int name_letters(FAR const char *s)
{
  uint32_t cp;
  int count = 0;
  int len;

  while (*s != '\0')
    {
      cp = name_point(s, &len);
      if ((cp >= '0' && cp <= '9') || (cp >= 'a' && cp <= 'z') ||
          (cp >= 'A' && cp <= 'Z') ||
          (cp >= 0xc0 && cp <= 0x17f && cp != 0xd7 && cp != 0xf7))
        {
          count++;
        }

      s += len;
    }

  return count;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void netradio_name_cut(FAR const char *in, FAR char *out, size_t size)
{
  size_t len = strlen(in);
  size_t n;

  if (size == 0)
    {
      return;
    }

  if (len < size)
    {
      memmove(out, in, len + 1);
      return;
    }

  if (size < 4)
    {
      out[0] = '\0';
      return;
    }

  n = size - 4;                   /* Room for the ellipsis and the NUL */
  while (n > 0 && ((uint8_t)in[n] & 0xc0) == 0x80)
    {
      n--;
    }

  memmove(out, in, n);
  memcpy(out + n, NAME_ELLIPSIS, 4);
}

int netradio_name_drawn(FAR const char *in, FAR char *out, size_t size)
{
  FAR const char *next_at;
  char buf[NAME_WORK];
  uint32_t prev = 0;
  uint32_t next;
  uint32_t cp;
  size_t n = 0;
  int nlen = 0;
  int len = 0;

  cp = in[0] != '\0' ? name_point(in, &len) : 0;
  while (*in != '\0')
    {
      next_at = in + len;
      next = *next_at != '\0' ? name_point(next_at, &nlen) : 0;

      if (name_drawn(cp))
        {
          name_put(buf, &n, in, len);
        }
      else if (cp == '\\')
        {
          name_put(buf, &n, "/", 1);
        }
      else if (cp < 0x20 || cp == 0xa0 || (cp >= 0x2000 && cp <= 0x200a) ||
               cp == 0x202f || cp == 0x3000)
        {
          name_put(buf, &n, " ", 1);
        }
      else if (cp == 0x201a)
        {
          name_put(buf, &n, ",", 1);
        }
      else if (cp == 0x201e)
        {
          name_put(buf, &n, "\xe2\x80\x9c", 3);
        }
      else if (name_cyrillic_letter(cp))
        {
          name_spell(buf, &n, cp, prev, next);
        }

      /* Anything else is dropped */

      prev = cp;
      cp   = next;
      len  = nlen;
      in   = next_at;
    }

  buf[n] = '\0';
  n = name_unbracket(buf, n);
  n = name_squeeze(buf, n);
  n = name_trim(buf, n);
  name_unwrap(buf, n);
  netradio_name_cut(buf, out, size);
  return name_letters(buf);
}

void netradio_name_tags(FAR const char *tags, FAR char *out, size_t size)
{
  char tag[NETRADIO_TAGS_MAX];
  char drawn[NETRADIO_TAGS_MAX];
  FAR const char *end;
  size_t used = 0;
  size_t len;
  int count = 0;

  if (size == 0)
    {
      return;
    }

  out[0] = '\0';
  while (*tags != '\0' && count < NETRADIO_NAME_TAGS)
    {
      end = strchr(tags, ',');
      len = end != NULL ? (size_t)(end - tags) : strlen(tags);
      if (len >= sizeof(tag))
        {
          len = sizeof(tag) - 1;
        }

      memcpy(tag, tags, len);
      tag[len] = '\0';
      tags = end != NULL ? end + 1 : tags + strlen(tags);

      netradio_name_drawn(tag, drawn, sizeof(drawn));
      len = strlen(drawn);
      if (len == 0)
        {
          continue;
        }

      if (count == 0)
        {
          netradio_name_cut(drawn, out, size);
          used = strlen(out);
        }
      else if (used + 2 + len < size)
        {
          memcpy(out + used, ", ", 2);
          memcpy(out + used + 2, drawn, len + 1);
          used += 2 + len;
        }
      else
        {
          break;                  /* Whole tags only */
        }

      count++;
    }
}

bool netradio_name_title(FAR const struct netradio_station_s *st,
                         FAR const char *station, FAR char *out,
                         size_t size)
{
  char tags[NETRADIO_TAGS_MAX];
  char text[NETRADIO_TAGS_MAX + 16];
  char code[NETRADIO_COUNTRY_MAX];

  if (netradio_name_drawn(st->name, out, size) >= 2)
    {
      return true;
    }

  netradio_name_tags(st->tags, tags, sizeof(tags));
  netradio_name_drawn(st->country, code, sizeof(code));
  if (tags[0] != '\0')
    {
      snprintf(text, sizeof(text), "%s%s%s", code,
               code[0] != '\0' ? NAME_DOT : "", tags);
    }
  else
    {
      snprintf(text, sizeof(text), "%s%s%s", station,
               code[0] != '\0' ? NAME_DOT : "", code);
    }

  netradio_name_cut(text, out, size);
  return false;
}
