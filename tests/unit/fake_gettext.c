/****************************************************************************
 * pnut-os/tests/unit/fake_gettext.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* gettext for the tests on the computer, as NuttX's reads the packs (#88):
 * CONFIG_LIBC_LOCALE_PATH/<LANG>/LC_MESSAGES/<domain>.mo, LANG read at
 * each call, the originals searched in two halves (sorted bytewise,
 * compared up to their first NUL), a plural's form chosen by the header's
 * plural= expression and counted through the file as NuttX's counts it.
 * The computer's own gettext translates nothing in the C locale, and
 * other locales may be missing.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <libintl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pnut/compiler.h>

/* The computer's libintl.h makes gettext() dcgettext() when optimising:
 * these are the ones called then
 */

#undef gettext
#undef dgettext
#undef dcgettext
#undef ngettext
#undef dngettext
#undef dcngettext

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* A catalogue loaded: its domain, its file, its bytes */

struct mo_s
{
  char domain[64];
  char path[256];
  FAR uint8_t *mo;
  size_t size;
};

/* The set domain's catalogue, loaded again whenever its file changes; one
 * of each other domain (dgettext()'s, the library's names), kept beside
 * it, as NuttX keeps every catalogue mapped, so that a text of one stays
 * as one of the other is read; the one read last
 */

#define MO_OTHERS  4

static char g_domain[64] = "messages";
static struct mo_s g_set;
static struct mo_s g_others[MO_OTHERS];
static FAR struct mo_s *g_cur = &g_set;

/* The binary operators, each with its level: the lower binds less */

static FAR const char * const g_ops[] =
{
  "||", "&&", "==", "!=", "<=", ">=", "<", ">", "+", "-", "*", "/", "%"
};

static const uint8_t g_levels[] =
{
  0, 1, 2, 2, 3, 3, 3, 3, 4, 4, 5, 5, 5
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint32_t mo_word(size_t at)
{
  uint32_t w;

  memcpy(&w, g_cur->mo + at, 4);  /* Little-endian, as the tool writes */
  return w;
}

/* The catalogue of LANG and a domain (dgettext()'s; NULL, as gettext()
 * gives it when optimised, the one set), loaded once, and again for
 * another; NULL for none
 */

static FAR const uint8_t *mo_load(FAR const char *domain)
{
  FAR const char *lang = getenv("LANG");
  char path[256];
  FILE *f;
  long n;
  int i;

  if (lang == NULL || lang[0] == '\0')
    {
      return NULL;
    }

  /* The domain's slot: the set one's, or its own, or a free one */

  g_cur = &g_set;
  if (domain != NULL && strcmp(domain, g_domain) != 0)
    {
      for (i = 0; i < MO_OTHERS - 1; i++)
        {
          if (g_others[i].domain[0] == '\0' ||
              strcmp(g_others[i].domain, domain) == 0)
            {
              break;
            }
        }

      g_cur = &g_others[i];
      if (strcmp(g_cur->domain, domain) != 0)
        {
          free(g_cur->mo);
          memset(g_cur, 0, sizeof(*g_cur));
          snprintf(g_cur->domain, sizeof(g_cur->domain), "%s", domain);
        }
    }
  else
    {
      domain = g_domain;
    }

  snprintf(path, sizeof(path), "%s/%s/LC_MESSAGES/%s.mo",
           CONFIG_LIBC_LOCALE_PATH, lang, domain);
  if (g_cur->mo != NULL && strcmp(path, g_cur->path) == 0)
    {
      return g_cur->mo;
    }

  free(g_cur->mo);
  g_cur->mo = NULL;
  f = fopen(path, "rb");
  if (f == NULL)
    {
      return NULL;
    }

  fseek(f, 0, SEEK_END);
  n = ftell(f);
  fseek(f, 0, SEEK_SET);
  g_cur->mo = malloc(n > 0 ? n : 1);
  if (g_cur->mo == NULL || fread(g_cur->mo, 1, n, f) != (size_t)n ||
      n < 28 || mo_word(0) != 0x950412de)
    {
      free(g_cur->mo);
      g_cur->mo = NULL;
    }
  else
    {
      g_cur->size = n;
      strcpy(g_cur->path, path);
    }

  fclose(f);
  return g_cur->mo;
}

/* The translation of key (its forms, NUL-separated), and its length */

static FAR const char *mo_find(FAR const char *domain,
                               FAR const char *key, FAR size_t *len)
{
  uint32_t count;
  uint32_t lo = 0;
  uint32_t hi;
  uint32_t mid;
  int cmp;

  if (mo_load(domain) == NULL)
    {
      return NULL;
    }

  count = mo_word(8);
  hi = count;
  while (lo < hi)
    {
      mid = lo + (hi - lo) / 2;
      cmp = strcmp(key, (FAR const char *)g_cur->mo +
                        mo_word(mo_word(12) + 8 * mid + 4));
      if (cmp == 0)
        {
          *len = mo_word(mo_word(16) + 8 * mid);
          return (FAR const char *)g_cur->mo +
                 mo_word(mo_word(16) + 8 * mid + 4);
        }

      if (cmp < 0)
        {
          hi = mid;
        }
      else
        {
          lo = mid + 1;
        }
    }

  return NULL;
}

/* The header's plural= expression, C's: ?:, ||, &&, == !=, < > <= >=,
 * + -, * / %, !, (), n and numbers
 */

static unsigned long plural_ternary(FAR const char **s, unsigned long n);

static void plural_space(FAR const char **s)
{
  while (**s == ' ')
    {
      (*s)++;
    }
}

static unsigned long plural_primary(FAR const char **s, unsigned long n)
{
  unsigned long v = 0;

  plural_space(s);
  if (**s == '!')
    {
      (*s)++;
      return !plural_primary(s, n);
    }

  if (**s == '(')
    {
      (*s)++;
      v = plural_ternary(s, n);
      plural_space(s);
      if (**s == ')')
        {
          (*s)++;
        }

      return v;
    }

  if (**s == 'n')
    {
      (*s)++;
      return n;
    }

  while (**s >= '0' && **s <= '9')
    {
      v = v * 10 + (unsigned long)(*(*s)++ - '0');
    }

  return v;
}

static unsigned long plural_binary(FAR const char **s, unsigned long n,
                                   int level)
{
  unsigned long a;
  unsigned long b;
  FAR const char *op;
  int i;

  if (level == 6)
    {
      return plural_primary(s, n);
    }

  a = plural_binary(s, n, level + 1);
  for (; ; )
    {
      plural_space(s);
      op = NULL;
      for (i = 0; i < (int)(sizeof(g_ops) / sizeof(g_ops[0])); i++)
        {
          if (g_levels[i] == level &&
              strncmp(*s, g_ops[i], strlen(g_ops[i])) == 0)
            {
              op = g_ops[i];
              break;
            }
        }

      if (op == NULL)
        {
          return a;
        }

      *s += strlen(op);
      b = plural_binary(s, n, level + 1);
      a = strcmp(op, "||") == 0 ? (a || b) : strcmp(op, "&&") == 0 ?
          (a && b) : strcmp(op, "==") == 0 ? a == b :
          strcmp(op, "!=") == 0 ? a != b : strcmp(op, "<=") == 0 ?
          a <= b : strcmp(op, ">=") == 0 ? a >= b :
          strcmp(op, "<") == 0 ? a < b : strcmp(op, ">") == 0 ? a > b :
          strcmp(op, "+") == 0 ? a + b : strcmp(op, "-") == 0 ? a - b :
          strcmp(op, "*") == 0 ? a * b : b == 0 ? 0 :
          strcmp(op, "/") == 0 ? a / b : a % b;
    }
}

static unsigned long plural_ternary(FAR const char **s, unsigned long n)
{
  unsigned long c = plural_binary(s, n, 0);
  unsigned long a;
  unsigned long b;

  plural_space(s);
  if (**s != '?')
    {
      return c;
    }

  (*s)++;
  a = plural_ternary(s, n);
  plural_space(s);
  if (**s == ':')
    {
      (*s)++;
    }

  b = plural_ternary(s, n);
  return c ? a : b;
}

/* The form of n: the header's rule, else English's */

static unsigned long plural_form(FAR const char *domain, unsigned long n)
{
  FAR const char *head;
  FAR const char *rule;
  size_t len;

  head = mo_find(domain, "", &len);
  rule = head != NULL ? strstr(head, "plural=") : NULL;
  if (rule == NULL)
    {
      return n != 1;
    }

  rule += 7;
  return plural_ternary(&rule, n);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

FAR char *textdomain(FAR const char *domain)
{
  if (domain != NULL)
    {
      snprintf(g_domain, sizeof(g_domain), "%s", domain);
    }

  return g_domain;
}

FAR char *gettext(FAR const char *msgid)
{
  return dgettext(g_domain, msgid);
}

FAR char *ngettext(FAR const char *msgid1, FAR const char *msgid2,
                   unsigned long n)
{
  return dngettext(g_domain, msgid1, msgid2, n);
}

/* The same in a domain: its own catalogue (the library's names, in a
 * program of another domain)
 */

FAR char *dgettext(FAR const char *domain, FAR const char *msgid)
{
  FAR const char *t;
  size_t len;

  t = mo_find(domain, msgid, &len);
  return (FAR char *)(t != NULL ? t : msgid);
}

FAR char *dcgettext(FAR const char *domain, FAR const char *msgid,
                    int category)
{
  return dgettext(domain, msgid);
}

FAR char *dngettext(FAR const char *domain, FAR const char *msgid1,
                    FAR const char *msgid2, unsigned long n)
{
  FAR const char *notrans = n == 1 ? msgid1 : msgid2;
  FAR const char *end;
  FAR const char *t;
  unsigned long form;
  size_t len;
  size_t l;

  t = mo_find(domain, msgid1, &len);
  if (t == NULL)
    {
      return (FAR char *)notrans;
    }

  /* The form counted as NuttX's gettext counts it (lib_gettext.c): from
   * the translation on through the file, not the entry's strings alone,
   * so that a pack keying a plural as a singular gives the next string
   * in the file; the English where the file ends first
   */

  form = plural_form(domain, n);
  end = (FAR const char *)g_cur->mo + g_cur->size;
  for (; form > 0; form--)
    {
      l = strnlen(t, end - t);
      if (l + 1 >= (size_t)(end - t))
        {
          return (FAR char *)notrans;
        }

      t += l + 1;
    }

  return (FAR char *)t;
}

FAR char *dcngettext(FAR const char *domain, FAR const char *msgid1,
                     FAR const char *msgid2, unsigned long n, int category)
{
  return dngettext(domain, msgid1, msgid2, n);
}
