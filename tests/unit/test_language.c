/****************************************************************************
 * pnut-os/tests/unit/test_language.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The language a program uses (RFC 0017, #88): English, or the pack in
 * the slot that the slot's language file names; set as LANG for gettext.
 * The packs in the slot, to offer.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <limits.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cmocka.h>
#include <libintl.h>

#include <pnut/language.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A catalogue's entry: its original (context, then the text, then a
 * plural's, NUL-separated) and its translation (a plural's forms), each
 * with its length, NULs inside
 */

#define E(k, v)    { k, sizeof(k) - 1, v, sizeof(v) - 1 }

/* Polish's header: three forms; its rule full of "%" */

#define PL_HEADER  E("", "Content-Type: text/plain; charset=UTF-8\n" \
                     "Plural-Forms: nplurals=3; plural=(n==1 ? 0 : " \
                     "n%10>=2 && n%10<=4 && (n%100<10 || n%100>=20) " \
                     "? 1 : 2);\n")

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct entry_s
{
  FAR const char *key;
  size_t klen;
  FAR const char *value;
  size_t vlen;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[] = "/tmp/pnut-language-XXXXXX";

/* A catalogue the device takes: formats as their English's, a plural's
 * forms as many as the header says
 */

static const struct entry_s g_good[] =
{
  PL_HEADER,
  E("%02d:%02d", "%02d.%02d"),
  E("%lu message\0%lu messages",
    "%lu wiadomo\xc5\x9b\xc4\x87\0%lu wiadomo\xc5\x9b\x63i\0"
    "%lu wiadomo\xc5\x9b\x63i"),
  E("%u app\0%u apps", "%u aplikacja\0%u aplikacje\0%u aplikacji"),
  E("100%% of %s", "%s w 100%%"),
  E("Cancel", "Anuluj"),
  E("Opening %s\xe2\x80\xa6", "Otwieranie %s\xe2\x80\xa6"),
  E("Saved at %x", "Zapisano %u"),
  E("network\004Open", "Otwarta"),
};

/* Translations the device's printf (NuttX's lib_libvsprintf.c) reads
 * otherwise than their English, a check reading a format by a grammar of
 * its own would take: after a "%", flags, widths, stars, precisions and
 * modifiers in any order printf takes them, and any other character
 * after them a conversion that takes an argument; "%%" the only "%"
 * written.  tests/tools/test_i18n.py has the same.
 */

static const struct entry_s g_misread[] =
{
  E("%s", "%y%s"),                /* An unknown conversion: an int */
  E("%s", "%5%%s"),               /* "%5%" too: "%%" alone is text */
  E("%s", "%-%%s"),
  E("%d %s", "%S%d %s"),          /* %S is %s: a string */
  E("%d", "%F%d"),                /* %F a double */
  E("%s", "%lhd%s"),              /* Modifiers in another order */
  E("%s", "%l5d%s"),              /* A width after them: a conversion */
  E("%d", "%5-d%d"),              /* A flag after the width: too */
  E("%s", "%**d%s"),              /* Two stars, two ints */
  E("%lld %s", "%'lld %s"),       /* "'" a conversion, of an int */
  E("%d", "%.5.d%d"),             /* A second ".": printf stops there */
  E("%s", "%s%"),                 /* A format ending in a conversion: */
  E("%s", "%s%l"),                /* printf reads past its end */
  E("%p", "%pV"),                 /* The argument read as a va_format */
  E("%n", "%n"),                  /* Unknown to printf, though both */

  /* And what makes printf run on: an integer's width past 255 (its pad
   * counted in a char, it loops forever), a double's precision of 255
   * (its digits counted in a char up to one more), a number after a star
   * (the star's value times ten), a precision of a billion zeros
   */

  E("%d", "%256d"),
  E("%e", "%.255e"),
  E("%*d", "%*5d"),
  E("%d", "%.999999999d"),
};

/* Plurals whose forms take other arguments than the key gettext finds
 * them by, their first original (the code's English, ngettext()'s msgid,
 * the same arguments as its plural): the pack's second original is its
 * own to choose.  A text the code translates as a singular, keyed as a
 * plural; a plural's second original made to fit its forms; a form that
 * leaves its number out ("one message")
 */

static const struct entry_s g_misplural[] =
{
  E("Opening %s\xe2\x80\xa6\0%d", "%d\0x\0y"),
  E("%u new\0%s%s%s", "%s%s%s\0%s%s%s\0%s%s%s"),
  E("%lu message\0%lu messages",
    "jedna wiadomo\xc5\x9b\xc4\x87\0%lu wiadomo\xc5\x9b\x63i\0"
    "%lu wiadomo\xc5\x9b\x63i"),
};

/* Translations the device's printf reads alike their English, written
 * otherwise: a size's modifier z or t; flags, widths and precisions; an
 * int's conversions; a long long's modifiers; a modifier after the same
 * (a long long's) or the other (it alone counts)
 */

static const struct entry_s g_alike[] =
{
  E("%zu", "%tx"),
  E("%-+ #08.3ld", "%ld"),
  E("%*.*f", "%-*.*G"),
  E("%c%u", "%d%x"),
  E("%jd", "%lld"),
  E("%lld", "%hhld"),
  E("%d", "%llhd"),
  E("%p %S", "%p %s"),
};

/* A plural of the code's ("%u new") keyed as a singular, its one string
 * followed in the file by others' translations, each of a string:
 * nothing in the pack says the code asks for it as a plural
 */

static const struct entry_s g_as_singular[] =
{
  PL_HEADER,
  E("%u app\0%u apps", "%u aplikacja\0%u aplikacje\0%u aplikacji"),
  E("%u new", "%u"),
  E("Opening %s\xe2\x80\xa6", "Otwieranie %s\xe2\x80\xa6"),
  E("Restart in %s", "Uruchom ponownie: %s"),
};

/* Catalogues out of order: a header last, one form as it says; two */

static const struct entry_s g_late[] =
{
  E("%u app\0%u apps", "%u aplikacji"),
  E("", "Plural-Forms: nplurals=1; plural=0;\n"),
};

static const struct entry_s g_twice[] =
{
  PL_HEADER,
  PL_HEADER,
  E("Cancel", "Anuluj"),
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void put(FAR const char *rel, FAR const char *text)
{
  char path[160];
  FILE *f;

  snprintf(path, sizeof(path), "%s/%s", g_dir, rel);
  f = fopen(path, "w");
  assert_non_null(f);
  fputs(text, f);
  fclose(f);
}

static void pack(FAR const char *lang, FAR const char *name)
{
  char path[160];

  snprintf(path, sizeof(path), "%s/%s", g_dir, lang);
  assert_int_equal(mkdir(path, 0755), 0);
  snprintf(path, sizeof(path), "%s/%s/LC_MESSAGES", g_dir, lang);
  assert_int_equal(mkdir(path, 0755), 0);
  if (name != NULL)
    {
      snprintf(path, sizeof(path), "%s/name", lang);
      put(path, name);
    }
}

/* A catalogue, as tools/i18n.py writes one, into buf: its size */

static size_t mo_build(FAR uint8_t *buf, size_t size,
                       FAR const struct entry_s *e, int n)
{
  uint32_t words[7];
  uint32_t data = 28 + 16 * n;
  uint32_t at = data;
  uint32_t w[2];
  int i;

  words[0] = 0x950412de;
  words[1] = 0;
  words[2] = n;
  words[3] = 28;
  words[4] = 28 + 8 * n;
  words[5] = 0;
  words[6] = data;
  memcpy(buf, words, sizeof(words));
  for (i = 0; i < n; i++)
    {
      w[0] = e[i].klen;
      w[1] = at;
      memcpy(buf + 28 + 8 * i, w, 8);
      assert_true(at + e[i].klen + 1 <= size);
      memcpy(buf + at, e[i].key, e[i].klen + 1);
      at += e[i].klen + 1;
    }

  for (i = 0; i < n; i++)
    {
      w[0] = e[i].vlen;
      w[1] = at;
      memcpy(buf + 28 + 8 * (n + i), w, 8);
      assert_true(at + e[i].vlen + 1 <= size);
      memcpy(buf + at, e[i].value, e[i].vlen + 1);
      at += e[i].vlen + 1;
    }

  return at;
}

/* A catalogue, its bytes as given, at a path; in a pack, of a domain */

static void mo_put_at(FAR const char *path, FAR const uint8_t *mo,
                      size_t size)
{
  FILE *f;

  f = fopen(path, "wb");
  assert_non_null(f);
  assert_int_equal(fwrite(mo, 1, size, f), size);
  fclose(f);
}

static void mo_put(FAR const char *lang, FAR const char *domain,
                   FAR const uint8_t *mo, size_t size)
{
  char path[160];

  snprintf(path, sizeof(path), "%s/%s/LC_MESSAGES/%s", g_dir, lang,
           domain);
  mo_put_at(path, mo, size);
}

static void mo_write(FAR const char *lang, FAR const char *domain,
                     FAR const struct entry_s *e, int n)
{
  uint8_t buf[2048];

  mo_put(lang, domain, buf, mo_build(buf, sizeof(buf), e, n));
}

/* The pack of pl, chosen, refused: English, LANG unset */

static void refused(void)
{
  char lang[PNUT_LANGUAGE_MAX];
  struct pnut_language_s packs[2];

  assert_int_equal(pnut_language_load(g_dir, lang, sizeof(lang)),
                   -EBADMSG);
  assert_string_equal(lang, "");
  setenv("LANG", "xx", 1);
  assert_int_equal(pnut_language_apply(g_dir), -EBADMSG);
  assert_null(getenv("LANG"));
  assert_int_equal(pnut_language_list(g_dir, packs, 2), 0);
}

/* The pack of pl with one catalogue: the header and one entry */

static void refused_one(struct entry_s e)
{
  struct entry_s two[2] =
  {
    PL_HEADER
  };

  two[1] = e;
  mo_write("pl", "pnut-ui.mo", two, 2);
  refused();
}

/* Each entry alone in the pack of pl after the header, the pack loaded:
 * how many were not as wanted (0, or -EBADMSG for refused), each named
 */

static int verdicts(FAR const struct entry_s *e, size_t n, int want)
{
  char lang[PNUT_LANGUAGE_MAX];
  int wrong = 0;
  size_t i;

  for (i = 0; i < n; i++)
    {
      struct entry_s two[2] =
      {
        PL_HEADER
      };

      two[1] = e[i];
      mo_write("pl", "pnut-ui.mo", two, 2);
      if (pnut_language_load(g_dir, lang, sizeof(lang)) != want)
        {
          print_message("%s: \"%s\" for \"%s\"\n",
                        want == 0 ? "refused" : "taken", e[i].value,
                        e[i].key);
          wrong++;
        }
    }

  return wrong;
}

static int setup(void **state)
{
  strcpy(g_dir, "/tmp/pnut-language-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  unsetenv("LANG");
  return 0;
}

static int teardown(void **state)
{
  char cmd[64];

  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
  assert_int_equal(system(cmd), 0);
  unsetenv("LANG");
  return 0;
}

/****************************************************************************
 * Name: test_language_english
 *
 * Description:
 *   No choice, a choice of a language not in the slot, a name that is no
 *   language's: English, LANG unset.
 ****************************************************************************/

static void test_language_english(void **state)
{
  char lang[PNUT_LANGUAGE_MAX];

  assert_int_equal(pnut_language_load(g_dir, lang, sizeof(lang)), -ENOENT);
  assert_string_equal(lang, "");
  pnut_language_apply(g_dir);
  assert_null(getenv("LANG"));

  put("language", "pl\n");                /* No pack */
  assert_int_equal(pnut_language_load(g_dir, lang, sizeof(lang)), -ENOENT);
  pnut_language_apply(g_dir);
  assert_null(getenv("LANG"));

  pack("pl", "Polski\n");
  put("language", "../pl\n");             /* Not a language's code */
  assert_int_equal(pnut_language_load(g_dir, lang, sizeof(lang)), -EINVAL);
  pnut_language_apply(g_dir);
  assert_null(getenv("LANG"));
}

/****************************************************************************
 * Name: test_language_pack
 *
 * Description:
 *   The choice of the pack in the slot: LANG is its code; chosen anew,
 *   written; English chosen, the file goes.
 ****************************************************************************/

static void test_language_pack(void **state)
{
  char lang[PNUT_LANGUAGE_MAX];
  char path[160];

  pack("pl", "Polski\n");
  assert_int_equal(pnut_language_choose(g_dir, "pl"), 0);
  assert_int_equal(pnut_language_load(g_dir, lang, sizeof(lang)), 0);
  assert_string_equal(lang, "pl");
  pnut_language_apply(g_dir);
  assert_string_equal(getenv("LANG"), "pl");

  assert_int_equal(pnut_language_choose(g_dir, "x/y"), -EINVAL);
  assert_int_equal(pnut_language_choose(g_dir, NULL), 0);
  snprintf(path, sizeof(path), "%s/language", g_dir);
  assert_int_not_equal(access(path, F_OK), 0);
  pnut_language_apply(g_dir);
  assert_null(getenv("LANG"));

  pack("pt_BR", NULL);
  put("language", "pt_BR");
  assert_int_equal(pnut_language_load(g_dir, lang, sizeof(lang)), 0);
  assert_string_equal(lang, "pt_BR");
}

/****************************************************************************
 * Name: test_language_list
 *
 * Description:
 *   The packs in the slot, in the order of their codes whatever order the
 *   directory gives, each by the name it gives itself or by its code;
 *   none in an empty slot; a directory that is no pack's is passed over;
 *   a list too short keeps the first.
 ****************************************************************************/

static void test_language_list(void **state)
{
  struct pnut_language_s packs[4];
  char name[PNUT_LANGUAGE_NAME_MAX];
  char path[160];

  assert_int_equal(pnut_language_list(g_dir, packs, 4), 0);
  snprintf(path, sizeof(path), "%s/notes", g_dir);
  assert_int_equal(mkdir(path, 0755), 0);
  put("language", "pl");
  assert_int_equal(pnut_language_list(g_dir, packs, 4), 0);

  pack("pl", "Polski\n");
  pack("pt_BR", NULL);
  pack("fr", "Fran\xc3\xa7" "ais\n");
  assert_int_equal(pnut_language_list(g_dir, packs, 4), 3);
  assert_string_equal(packs[0].code, "fr");
  assert_string_equal(packs[0].name, "Fran\xc3\xa7" "ais");
  assert_string_equal(packs[1].code, "pl");
  assert_string_equal(packs[1].name, "Polski");
  assert_string_equal(packs[2].code, "pt_BR");
  assert_string_equal(packs[2].name, "pt_BR");

  assert_int_equal(pnut_language_list(g_dir, packs, 2), 2);
  assert_string_equal(packs[0].code, "fr");
  assert_string_equal(packs[1].code, "pl");

  pnut_language_name(g_dir, "pl", name, sizeof(name));
  assert_string_equal(name, "Polski");
  pnut_language_name(g_dir, "pt_BR", name, sizeof(name));
  assert_string_equal(name, "pt_BR");
}

/****************************************************************************
 * Name: test_language_check
 *
 * Description:
 *   A pack is checked as it is loaded: its catalogues taken, each one
 *   whole and every translation taking its English's printf arguments.
 ****************************************************************************/

static void test_language_check(void **state)
{
  char lang[PNUT_LANGUAGE_MAX];
  char path[160];

  pack("pl", "Polski\n");
  put("language", "pl\n");
  put("pl/LC_MESSAGES/notes.txt", "Not a catalogue");
  mo_write("pl", "pnut-ui.mo", g_good, sizeof(g_good) / sizeof(g_good[0]));
  mo_write("pl", "org.pnut.messages.mo", g_good, 2);
  assert_int_equal(pnut_language_load(g_dir, lang, sizeof(lang)), 0);
  assert_string_equal(lang, "pl");
  assert_int_equal(pnut_language_apply(g_dir), 0);
  assert_string_equal(getenv("LANG"), "pl");

  /* Another catalogue of the pack broken: the whole pack refused */

  mo_write("pl", "org.pnut.messages.mo", g_good, 0);
  refused();
  snprintf(path, sizeof(path), "%s/pl/LC_MESSAGES/org.pnut.messages.mo",
           g_dir);
  assert_int_equal(unlink(path), 0);

  /* An argument of another type, one more, one fewer */

  refused_one((struct entry_s)E("%d left", "%s zosta\xc5\x82o"));
  refused_one((struct entry_s)E("Cancel", "Anuluj %s"));
  refused_one((struct entry_s)E("%s and %s", "%s i"));
  refused_one((struct entry_s)E("%u apps", "%lu aplikacji"));
  refused_one((struct entry_s)E("%lu B", "%zu B"));     /* A size */
  refused_one((struct entry_s)E("%u", "%Lu"));          /* A long, here */
  refused_one((struct entry_s)E("%zu", "%zlu"));        /* Size and long */

  /* What the device's printf would read otherwise: a numbered argument,
   * a "*" width
   */

  refused_one((struct entry_s)E("%s", "%1$s"));
  refused_one((struct entry_s)E("%d", "%*d"));

  /* A plural: a form of other arguments; fewer forms than the header's,
   * past which gettext would take the next string
   */

  refused_one((struct entry_s)E("%u app\0%u apps",
                                "%u aplikacja\0%s aplikacje\0%u aplikacji"));
  refused_one((struct entry_s)E("%u app\0%u apps",
                                "%u aplikacja\0%u aplikacje"));

  /* A context's text checked as the text */

  refused_one((struct entry_s)E("network\004Open", "Otwarta %s"));
}

/****************************************************************************
 * Name: test_language_misread
 *
 * Description:
 *   A format is read as the device's printf reads it: a translation it
 *   would read other arguments of than its English's, or a conversion it
 *   does not know, refuses the pack; one it reads alike is taken, however
 *   written.
 ****************************************************************************/

static void test_language_misread(void **state)
{
  pack("pl", "Polski\n");
  put("language", "pl\n");
  assert_int_equal(verdicts(g_misread, sizeof(g_misread) /
                                      sizeof(g_misread[0]), -EBADMSG), 0);
  assert_int_equal(verdicts(g_alike, sizeof(g_alike) / sizeof(g_alike[0]),
                            0), 0);
}

/****************************************************************************
 * Name: test_language_plurals
 *
 * Description:
 *   Each form of a plural takes the arguments of the key gettext finds it
 *   by, whatever second original the pack gives it.
 ****************************************************************************/

static void test_language_plurals(void **state)
{
  pack("pl", "Polski\n");
  put("language", "pl\n");
  assert_int_equal(verdicts(g_misplural, sizeof(g_misplural) /
                                         sizeof(g_misplural[0]),
                            -EBADMSG), 0);
}

/****************************************************************************
 * Name: test_language_plural_used
 *
 * Description:
 *   A plural is translated with pnut_language_ngettext(): a plural's form
 *   from the pack, the English where the pack has none.  A pack keying a
 *   plural of the code's as a singular is taken (no check of the pack can
 *   know), but gettext, counting forms on from the entry's one string,
 *   finds the next string in the file for a plural form: the English is
 *   given where what gettext finds takes other arguments.
 ****************************************************************************/

static void test_language_plural_used(void **state)
{
  char path[PATH_MAX];
  char cmd[PATH_MAX];
  uint8_t mo[1024];

  snprintf(cmd, sizeof(cmd), "mkdir -p %s/pl/LC_MESSAGES",
           CONFIG_LIBC_LOCALE_PATH);
  assert_int_equal(system(cmd), 0);
  snprintf(path, sizeof(path), "%s/pl/LC_MESSAGES/pnut-ui.mo",
           CONFIG_LIBC_LOCALE_PATH);
  unlink(path);
  assert_int_equal(pnut_language_choose(CONFIG_LIBC_LOCALE_PATH, "pl"), 0);
  assert_int_equal(pnut_language_apply(CONFIG_LIBC_LOCALE_PATH), 0);
  textdomain("pnut-ui");

  assert_string_equal(pnut_language_ngettext("%u app", "%u apps", 3),
                      "%u apps");               /* No catalogue: English */

  mo_put_at(path, mo, mo_build(mo, sizeof(mo), g_as_singular,
                               sizeof(g_as_singular) /
                               sizeof(g_as_singular[0])));
  assert_int_equal(pnut_language_apply(CONFIG_LIBC_LOCALE_PATH), 0);

  assert_string_equal(pnut_language_ngettext("%u app", "%u apps", 1),
                      "%u aplikacja");
  assert_string_equal(pnut_language_ngettext("%u app", "%u apps", 3),
                      "%u aplikacje");
  assert_string_equal(pnut_language_ngettext("%u app", "%u apps", 5),
                      "%u aplikacji");
  assert_string_equal(pnut_language_ngettext("%u bird", "%u birds", 5),
                      "%u birds");

  /* Keyed as a singular: its one string for the first form; for the
   * others, gettext's next strings in the file, strings', and so the
   * English
   */

  assert_string_equal(pnut_language_ngettext("%u new", "%u news", 1), "%u");
  assert_string_equal(ngettext("%u new", "%u news", 3),
                      "Otwieranie %s\xe2\x80\xa6");
  assert_string_equal(ngettext("%u new", "%u news", 5),
                      "Uruchom ponownie: %s");
  assert_string_equal(pnut_language_ngettext("%u new", "%u news", 3),
                      "%u news");
  assert_string_equal(pnut_language_ngettext("%u new", "%u news", 5),
                      "%u news");

  assert_int_equal(pnut_language_choose(CONFIG_LIBC_LOCALE_PATH, NULL), 0);
  unlink(path);
}

/****************************************************************************
 * Name: test_language_malformed
 *
 * Description:
 *   A catalogue malformed is refused: shorter than its header, not a
 *   catalogue, no strings (gettext's search never ends), its tables or a
 *   string past its end, a string without its NUL, its originals out of
 *   order.
 ****************************************************************************/

static void test_language_malformed(void **state)
{
  uint8_t good[2048];
  uint8_t bad[2048];
  uint32_t w;
  size_t size;
  size_t i;

  pack("pl", "Polski\n");
  put("language", "pl\n");
  size = mo_build(good, sizeof(good), g_good, 3);

  mo_put("pl", "pnut-ui.mo", good, 20);             /* Short */
  refused();

  mo_put("pl", "pnut-ui.mo", good, 0);              /* Empty */
  refused();

  memcpy(bad, good, size);                          /* Not a catalogue */
  bad[0] = 'x';
  mo_put("pl", "pnut-ui.mo", bad, size);
  refused();

  memcpy(bad, good, 28);                            /* No strings */
  w = 0;
  memcpy(bad + 8, &w, 4);
  mo_put("pl", "pnut-ui.mo", bad, 28);
  refused();

  memcpy(bad, good, size);                          /* Too many */
  w = size / 8 + 1;
  memcpy(bad + 8, &w, 4);
  mo_put("pl", "pnut-ui.mo", bad, size);
  refused();

  memcpy(bad, good, size);                          /* A table past */
  w = (size - 8) & ~3u;
  memcpy(bad + 16, &w, 4);
  mo_put("pl", "pnut-ui.mo", bad, size);
  refused();

  memcpy(bad, good, size);                          /* A string past */
  w = size;
  memcpy(bad + 28 + 8 * 1 + 4, &w, 4);
  mo_put("pl", "pnut-ui.mo", bad, size);
  refused();

  memcpy(bad, good, size);                          /* Its length past */
  w = 0xfffffff0;
  memcpy(bad + 28 + 8 * 4, &w, 4);
  mo_put("pl", "pnut-ui.mo", bad, size);
  refused();

  memcpy(bad, good, size);                          /* No NUL */
  memcpy(&w, bad + 28 + 8 * 1, 4);
  w--;
  memcpy(bad + 28 + 8 * 1, &w, 4);
  mo_put("pl", "pnut-ui.mo", bad, size);
  refused();

  mo_put("pl", "pnut-ui.mo", good, size - 1);       /* Cut short */
  refused();

  /* Not ending in a NUL: a form gettext counts past an entry's strings
   * (a plural keyed as a singular) would have no end in the file
   */

  memcpy(bad, good, size);
  bad[size] = 'x';
  mo_put("pl", "pnut-ui.mo", bad, size + 1);
  refused();

  /* Out of order: gettext, searching in two halves, would not find this
   * header and would take two forms of a plural that has its one
   */

  mo_write("pl", "pnut-ui.mo", g_late, 2);
  refused();
  mo_write("pl", "pnut-ui.mo", g_twice, 3);         /* Two headers */
  refused();

  mo_put("pl", "pnut-ui.mo", good, size);           /* Whole: taken */
  assert_int_equal(pnut_language_apply(g_dir), 0);
  assert_string_equal(getenv("LANG"), "pl");

  memcpy(bad, good, size);                          /* Big-endian */
  for (i = 0; i < 28 + 16 * 3; i += 4)
    {
      memcpy(&w, bad + i, 4);
      w = (w >> 24) | ((w >> 8) & 0xff00) | ((w & 0xff00) << 8) | (w << 24);
      memcpy(bad + i, &w, 4);
    }

  mo_put("pl", "pnut-ui.mo", bad, size);
  assert_int_equal(pnut_language_apply(g_dir), 0);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_language_english, setup, teardown),
    cmocka_unit_test_setup_teardown(test_language_pack, setup, teardown),
    cmocka_unit_test_setup_teardown(test_language_list, setup, teardown),
    cmocka_unit_test_setup_teardown(test_language_check, setup, teardown),
    cmocka_unit_test_setup_teardown(test_language_misread, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_language_plurals, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_language_plural_used, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_language_malformed, setup,
                                    teardown),
  };

  return cmocka_run_group_tests_name("language", tests, NULL, NULL);
}
