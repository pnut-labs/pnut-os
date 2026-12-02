/****************************************************************************
 * pnut-os/src/lib/language.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The language a program uses (RFC 0017, #88): English, built in, or the
 * pack in the slot, as the slot's language file says.  Read as a program's
 * loop is made, before anything is drawn or asked, so no Settings call is
 * waited for; a change takes effect at the next start (RFC 0037: changing
 * the language restarts the device).
 *
 * A pack comes from outside, and its translations are printf formats (a
 * date, "Opening %s..."): it is checked as it is loaded, every catalogue
 * read whole.  One malformed (NuttX's gettext trusts the sizes inside, and
 * searches a catalogue of no strings forever) or a translation taking
 * other arguments than its English refuses the pack: English is used.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <pnut/language.h>

#ifdef CONFIG_LIBC_LOCALE_GETTEXT /* The configuration: pnut/compiler.h's */
#  include <libintl.h>
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define LANGUAGE_MO_MAGIC  0x950412de
#define LANGUAGE_MO_HEAD   28           /* Its header's bytes */
#define LANGUAGE_MO_MAX    (1024 * 1024)
#define LANGUAGE_ARGS      16           /* A format's arguments at most */
#define LANGUAGE_NUM       254          /* A width or precision at most */

/* An argument's class, as the device's printf reads it: an int (any
 * conversion of an int's size: d, u, x, c, and of a short or a char's),
 * a long, a long long, a size_t or ptrdiff_t, a double, a pointer, a
 * string, a "*" width or precision's int
 */

#define LANGUAGE_INT       'i'
#define LANGUAGE_LONG      'l'
#define LANGUAGE_LLONG     'L'
#define LANGUAGE_SIZE      'z'
#define LANGUAGE_DOUBLE    'e'
#define LANGUAGE_POINTER   'p'
#define LANGUAGE_STRING    's'
#define LANGUAGE_STAR      '*'

/* A conversion's state as printf reads it, its FL_* flags: a width (or a
 * "*") or a precision begun; a long's, a short's modifier, either twice;
 * and, the check's own, a size's, a "*" in the width or precision read
 */

#define LANGUAGE_WIDTH     0x01
#define LANGUAGE_PREC      0x02
#define LANGUAGE_L         0x04
#define LANGUAGE_H         0x08
#define LANGUAGE_TWICE     0x10
#define LANGUAGE_Z         0x20
#define LANGUAGE_STARRED   0x40
#define LANGUAGE_LENGTH    (LANGUAGE_L | LANGUAGE_H | LANGUAGE_TWICE)

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* The arguments a format takes, each one's class as the device's printf
 * reads it (LANGUAGE_INT...)
 */

struct language_args_s
{
  int n;
  char kind[LANGUAGE_ARGS];
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A language's code: two or three lowercase letters, then perhaps "_"
 * and two capitals ("pl", "pt_BR")
 */

static bool language_code(FAR const char *s)
{
  size_t n = 0;

  while (s[n] >= 'a' && s[n] <= 'z')
    {
      n++;
    }

  if (n < 2 || n > 3)
    {
      return false;
    }

  if (s[n] == '\0')
    {
      return true;
    }

  return s[n] == '_' && s[n + 1] >= 'A' && s[n + 1] <= 'Z' &&
         s[n + 2] >= 'A' && s[n + 2] <= 'Z' && s[n + 3] == '\0';
}

/* A pack of a code in the slot: its catalogues' folder */

static bool language_pack(FAR const char *dir, FAR const char *lang)
{
  char path[PATH_MAX];
  struct stat st;

  snprintf(path, sizeof(path), "%s/%s/LC_MESSAGES", dir, lang);
  return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* One more argument of a format; false past the most */

static bool language_arg(FAR struct language_args_s *args, char kind)
{
  if (args->n >= LANGUAGE_ARGS)
    {
      return false;
    }

  args->kind[args->n++] = kind;
  return true;
}

/* The arguments a printf format takes, read as the device's printf reads
 * it (NuttX's lib_libvsprintf.c): false for a format it would read other
 * arguments for than a format's grammar says, or none to be trusted.
 *
 * After a "%" ("%%" alone is text): flags while no width, precision or
 * modifier came; digits, "*" (each an int) and "." while no modifier
 * came, a second "." where printf stops; modifiers in any number, l and
 * L, z and t (a size, as long here) the same, h, and j a long long's,
 * the same twice making it a long long's or a char's.  Then any other
 * character is the conversion, and printf takes an argument for it: one
 * it does not know (any but d i u o x X c s S e E f F g G p) is refused,
 * as is the format's end there (printf would read past it).  A size's
 * modifier with another, a "%p" followed by B, V, S or s (the device's
 * CONFIG_LIBC_PRINT_EXTENSION reads its argument as another format, a
 * symbol's), are refused too.  Numbered arguments ("%1$s") are not taken
 * (CONFIG_LIBC_NUMBERED_ARGS is off): "$" is an unknown conversion.
 *
 * Nor what makes printf run on: a width or precision written past 254
 * (an integer's pad is counted in a char, and never reaches a width
 * past 255; a double's digits are, up to one past the precision, never
 * reaching 256), or a digit after a "*" (printf makes it the star's
 * value times ten, and more).
 */

static bool language_args(FAR const char *s,
                          FAR struct language_args_s *args)
{
  uint8_t st;
  char kind;
  char c;
  int mods;
  int num;

  args->n = 0;
  while ((c = *s++) != '\0')
    {
      if (c != '%' || (c = *s++) == '%')
        {
          continue;
        }

      for (st = 0, mods = 0, num = 0; c != '\0'; c = *s++)
        {
          if ((st & (LANGUAGE_WIDTH | LANGUAGE_PREC | LANGUAGE_LENGTH)) ==
              0 && strchr("0+ -#", c) != NULL)
            {
              continue;
            }

          if ((st & LANGUAGE_LENGTH) == 0)
            {
              if (isdigit((unsigned char)c) || c == '*')
                {
                  if ((st & LANGUAGE_PREC) == 0)
                    {
                      st |= LANGUAGE_WIDTH;
                    }

                  if (c == '*')
                    {
                      st |= LANGUAGE_STARRED;
                      if (!language_arg(args, LANGUAGE_STAR))
                        {
                          return false;
                        }
                    }
                  else
                    {
                      num = 10 * num + c - '0';
                      if ((st & LANGUAGE_STARRED) != 0 ||
                          num > LANGUAGE_NUM)
                        {
                          return false;
                        }
                    }

                  continue;
                }

              if (c == '.')
                {
                  if ((st & LANGUAGE_PREC) != 0)
                    {
                      return false;
                    }

                  st = (st | LANGUAGE_PREC) & ~LANGUAGE_STARRED;
                  num = 0;
                  continue;
                }
            }

          if (c == 'z' || c == 't')
            {
              st |= LANGUAGE_Z;
              c = 'l';
            }

          if (c == 'j')
            {
              st = (st | LANGUAGE_L | LANGUAGE_TWICE) & ~LANGUAGE_H;
            }
          else if (c == 'l' || c == 'L')
            {
              st |= (st & LANGUAGE_L) != 0 ? LANGUAGE_TWICE : LANGUAGE_L;
              st &= ~LANGUAGE_H;
            }
          else if (c == 'h')
            {
              st |= (st & LANGUAGE_H) != 0 ? LANGUAGE_TWICE : LANGUAGE_H;
              st &= ~LANGUAGE_L;
            }
          else
            {
              break;
            }

          mods++;
        }

      if (c == '\0')
        {
          return false;
        }
      else if (c == 'p')
        {
          if (*s != '\0' && strchr("BVSs", *s) != NULL)
            {
              return false;
            }

          kind = LANGUAGE_POINTER;
        }
      else if ((c >= 'e' && c <= 'g') || (c >= 'E' && c <= 'G'))
        {
          kind = LANGUAGE_DOUBLE;
        }
      else if (c == 's' || c == 'S')
        {
          kind = LANGUAGE_STRING;
        }
      else if (c == 'c')
        {
          kind = LANGUAGE_INT;
        }
      else if (strchr("diouxX", c) == NULL)
        {
          return false;
        }
      else if ((st & LANGUAGE_Z) != 0)
        {
          if (mods != 1)
            {
              return false;
            }

          kind = LANGUAGE_SIZE;
        }
      else
        {
          kind = (st & LANGUAGE_L) == 0 ? LANGUAGE_INT :
                 (st & LANGUAGE_TWICE) != 0 ? LANGUAGE_LLONG : LANGUAGE_LONG;
        }

      if (!language_arg(args, kind))
        {
          return false;
        }
    }

  return true;
}

/* Whether a translation takes its English's arguments, all of them, in
 * their order
 */

static bool language_same(FAR const char *english, FAR const char *trans)
{
  struct language_args_s a;
  struct language_args_s b;

  return language_args(english, &a) && language_args(trans, &b) &&
         a.n == b.n && memcmp(a.kind, b.kind, a.n) == 0;
}

static uint32_t language_word(FAR const uint8_t *mo, size_t at, bool swap)
{
  uint32_t w;

  memcpy(&w, mo + at, sizeof(w));
  if (swap)
    {
      w = (w >> 24) | ((w >> 8) & 0xff00) | ((w & 0xff00) << 8) | (w << 24);
    }

  return w;
}

/* A catalogue's string, by its entry in a table: in the file, its NUL
 * there (as NuttX's gettext asks of the strings it reads); NULL if not
 */

static FAR const char *language_string(FAR const uint8_t *mo, size_t size,
                                       size_t at, bool swap,
                                       FAR uint32_t *len)
{
  uint32_t l = language_word(mo, at, swap);
  uint32_t o = language_word(mo, at + 4, swap);

  if (l >= size || o >= size - l || mo[o + l] != '\0')
    {
      return NULL;
    }

  *len = l;
  return (FAR const char *)mo + o;
}

/* The plural forms a catalogue's header gives, read as NuttX's gettext
 * reads them: 2 where it gives none
 */

static unsigned long language_nplurals(FAR const char *header)
{
  while (header != NULL && strncmp(header, "Plural-Forms:", 13) != 0)
    {
      header = strchr(header, '\n');
      if (header != NULL)
        {
          header++;
        }
    }

  if (header == NULL)
    {
      return 2;
    }

  header += 13;
  while (isspace((unsigned char)*header))
    {
      header++;
    }

  return strncmp(header, "nplurals=", 9) == 0 ?
         strtoul(header + 9, NULL, 10) : 2;
}

/* A catalogue (GNU gettext's .mo), whole in memory: 0, or -EBADMSG for
 * one gettext could read past its end or loop in, one not ending in a
 * NUL, or with a translation taking other arguments than its English
 */

static int language_mo(FAR const uint8_t *mo, size_t size)
{
  FAR const char *english;
  FAR const char *trans;
  FAR const char *orig;
  FAR const char *prev;
  FAR const char *form;
  unsigned long nplurals = 2;
  unsigned long forms;
  uint32_t olen;
  uint32_t tlen;
  uint32_t n;
  uint32_t o;
  uint32_t t;
  uint32_t i;
  bool swap;

  if (size < LANGUAGE_MO_HEAD || mo[size - 1] != '\0')
    {
      return -EBADMSG;            /* See pnut_language_ngettext() */
    }

  n = language_word(mo, 0, false);
  swap = n != LANGUAGE_MO_MAGIC;
  if (swap && language_word(mo, 0, true) != LANGUAGE_MO_MAGIC)
    {
      return -EBADMSG;
    }

  /* A string at least (gettext searches none forever), the tables in the
   * file, as gettext reads them
   */

  n = language_word(mo, 8, swap);
  o = language_word(mo, 12, swap);
  t = language_word(mo, 16, swap);
  if (n == 0 || n > size / 8 || o > size - 8 * (size_t)n ||
      t > size - 8 * (size_t)n || (o | t) % 4 != 0)
    {
      return -EBADMSG;
    }

  /* Every string in the file; the originals in order, each after the one
   * before (up to its first NUL), as gettext searches them in two halves:
   * so the header, the original "", is first or missing, as gettext finds
   * it, and gives the plural forms
   */

  for (i = 0, prev = NULL; i < n; i++, prev = orig)
    {
      orig  = language_string(mo, size, o + 8 * (size_t)i, swap, &olen);
      trans = language_string(mo, size, t + 8 * (size_t)i, swap, &tlen);
      if (orig == NULL || trans == NULL ||
          (prev != NULL && strcmp(prev, orig) >= 0))
        {
          return -EBADMSG;
        }

      if (orig[0] == '\0')
        {
          nplurals = language_nplurals(trans);
        }
    }

  /* Every translation's arguments, each form's, as its English's: the
   * original up to its first NUL (a context's text after its context),
   * the key gettext finds it by and the code's msgid.  A plural's second
   * original is the pack's own, not trusted.  A plural's forms as many
   * as the header gives, for gettext takes the next string in the file
   * for a form past them.
   */

  for (i = 0; i < n; i++)
    {
      orig  = language_string(mo, size, o + 8 * (size_t)i, swap, &olen);
      trans = language_string(mo, size, t + 8 * (size_t)i, swap, &tlen);
      if (orig[0] == '\0')
        {
          continue;
        }

      english = strchr(orig, '\004');
      english = english != NULL ? english + 1 : orig;
      forms = 0;
      for (form = trans; form <= trans + tlen; form += strlen(form) + 1)
        {
          if (!language_same(english, form))
            {
              return -EBADMSG;
            }

          forms++;
        }

      if (strlen(orig) < olen && forms != (nplurals > 0 ? nplurals : 1))
        {
          return -EBADMSG;
        }
    }

  return 0;
}

/* A catalogue file, read whole and checked */

static int language_mo_file(FAR const char *path)
{
  FAR uint8_t *mo;
  struct stat st;
  size_t size;
  size_t got;
  ssize_t n;
  int ret;
  int fd;

  fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    {
      return -EBADMSG;
    }

  if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) ||
      st.st_size < LANGUAGE_MO_HEAD || st.st_size > LANGUAGE_MO_MAX)
    {
      close(fd);
      return -EBADMSG;
    }

  size = st.st_size;
  mo = malloc(size);
  if (mo == NULL)
    {
      close(fd);
      return -ENOMEM;
    }

  for (got = 0; got < size; got += n)
    {
      n = read(fd, mo + got, size - got);
      if (n <= 0)
        {
          break;
        }
    }

  close(fd);
  ret = got == size ? language_mo(mo, size) : -EBADMSG;
  free(mo);
  return ret;
}

/* A pack's catalogues, every domain's (a program may translate in
 * another's, as Messages' service does in its app's): 0 if all may be
 * used
 */

static int language_check(FAR const char *dir, FAR const char *lang)
{
  FAR struct dirent *de;
  char path[PATH_MAX];
  size_t len;
  int ret = 0;
  DIR *d;

  snprintf(path, sizeof(path), "%s/%s/LC_MESSAGES", dir, lang);
  d = opendir(path);
  if (d == NULL)
    {
      return -ENOENT;
    }

  while (ret == 0 && (de = readdir(d)) != NULL)
    {
      len = strlen(de->d_name);
      if (len <= 3 || strcmp(de->d_name + len - 3, ".mo") != 0)
        {
          continue;
        }

      snprintf(path, sizeof(path), "%s/%s/LC_MESSAGES/%s", dir, lang,
               de->d_name);
      ret = language_mo_file(path);
    }

  closedir(d);
  return ret;
}

/* A file's first line, without its end, into buf: its length, or -1 */

static int language_line(FAR const char *path, FAR char *buf, size_t size)
{
  ssize_t n;
  int fd;

  fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    {
      return -1;
    }

  n = read(fd, buf, size - 1);
  close(fd);
  if (n < 0)
    {
      return -1;
    }

  buf[n] = '\0';
  buf[strcspn(buf, "\r\n")] = '\0';
  return (int)strlen(buf);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int pnut_language_load(FAR const char *dir, FAR char *lang, size_t size)
{
  char path[PATH_MAX];
  char code[PNUT_LANGUAGE_MAX + 1];
  int ret;

  lang[0] = '\0';
  snprintf(path, sizeof(path), "%s/language", dir);
  if (language_line(path, code, sizeof(code)) <= 0)
    {
      return -ENOENT;
    }

  if (!language_code(code) || strlen(code) >= size)
    {
      return -EINVAL;
    }

  if (!language_pack(dir, code))
    {
      return -ENOENT;             /* Its pack is not here: English */
    }

  ret = language_check(dir, code);
  if (ret < 0)
    {
      return ret;                 /* Refused: English */
    }

  strlcpy(lang, code, size);
  return 0;
}

int pnut_language_apply(FAR const char *dir)
{
  char lang[PNUT_LANGUAGE_MAX];
  int ret;

  ret = pnut_language_load(dir, lang, sizeof(lang));
  if (ret == 0)
    {
      setenv("LANG", lang, 1);
    }
  else
    {
      unsetenv("LANG");
    }

  return ret;
}

int pnut_language_choose(FAR const char *dir, FAR const char *lang)
{
  char path[PATH_MAX];
  char tmp[PATH_MAX];
  FILE *f;

  snprintf(path, sizeof(path), "%s/language", dir);
  if (lang == NULL || lang[0] == '\0')
    {
      return unlink(path) < 0 && errno != ENOENT ? -errno : 0;
    }

  if (!language_code(lang))
    {
      return -EINVAL;
    }

  snprintf(tmp, sizeof(tmp), "%s/language.new", dir);
  f = fopen(tmp, "w");
  if (f == NULL)
    {
      return -errno;
    }

  if (fprintf(f, "%s\n", lang) < 0 || fclose(f) != 0)
    {
      unlink(tmp);
      return -EIO;
    }

  return rename(tmp, path) < 0 ? -errno : 0;
}

void pnut_language_name(FAR const char *dir, FAR const char *lang,
                        FAR char *name, size_t size)
{
  char path[PATH_MAX];

  snprintf(path, sizeof(path), "%s/%s/name", dir, lang);
  if (language_line(path, name, size) <= 0)
    {
      strlcpy(name, lang, size);  /* Unnamed: its code */
    }
}

int pnut_language_list(FAR const char *dir,
                       FAR struct pnut_language_s *packs, int max)
{
  FAR struct dirent *de;
  int n = 0;
  int i;
  DIR *d;

  d = opendir(dir);
  if (d == NULL)
    {
      return 0;
    }

  while ((de = readdir(d)) != NULL)
    {
      if (!language_code(de->d_name) ||
          strlen(de->d_name) >= sizeof(packs->code) ||
          !language_pack(dir, de->d_name) ||
          language_check(dir, de->d_name) < 0)
        {
          continue;               /* No pack, or one refused */
        }

      /* Its place among those kept, by its code; the last falls off a
       * full list
       */

      i = n;
      while (i > 0 && strcmp(packs[i - 1].code, de->d_name) > 0)
        {
          i--;
        }

      if (i >= max)
        {
          continue;
        }

      if (n < max)
        {
          n++;
        }

      memmove(&packs[i + 1], &packs[i], (n - 1 - i) * sizeof(*packs));
      strlcpy(packs[i].code, de->d_name, sizeof(packs[i].code));
      pnut_language_name(dir, packs[i].code, packs[i].name,
                         sizeof(packs[i].name));
    }

  closedir(d);
  return n;
}

/* A pack's entry is checked against the key it is found by, but nothing
 * in a pack says which keys the code asks for as plurals: one keyed as a
 * singular is taken, and gettext then counts a plural form on from its
 * one string into the next strings in the file (lib_gettext.c).  So what
 * it finds is checked here, as it is used: the English where it takes
 * other arguments than the singular.  The file ends in a NUL (checked as
 * the pack is loaded), so what it finds ends in it.
 */

FAR const char *pnut_language_ngettext(FAR const char *singular,
                                       FAR const char *plural,
                                       unsigned long n)
{
  FAR const char *english = n == 1 ? singular : plural;
#ifdef CONFIG_LIBC_LOCALE_GETTEXT
  FAR const char *trans = ngettext(singular, plural, n);

  if (trans != english && !language_same(singular, trans))
    {
      return english;
    }

  return trans;
#else
  return english;
#endif
}
