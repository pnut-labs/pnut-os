/****************************************************************************
 * pnut-os/src/lib/include/pnut/language.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_LIB_PNUT_LANGUAGE_H
#define __PNUT_OS_LIB_PNUT_LANGUAGE_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stddef.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The slot (RFC 0017, #88): English is built in; one language pack sits
 * here, <dir>/<code>/LC_MESSAGES/<domain>.mo and <dir>/<code>/name (how
 * the language names itself), copied in from outside (nothing stops more
 * than one being copied in); <dir>/language names the one in use, none
 * for English.  It is gettext's own path.
 */

#ifdef CONFIG_LIBC_LOCALE_PATH
#  define PNUT_LANGUAGE_DIR       CONFIG_LIBC_LOCALE_PATH
#else
#  define PNUT_LANGUAGE_DIR       "/var/lib/locale"
#endif

/* A language's code ("pl", "pt_BR") and name, with their NULs */

#define PNUT_LANGUAGE_MAX       8
#define PNUT_LANGUAGE_NAME_MAX  33

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A pack in the slot: its code, and how the language names itself */

struct pnut_language_s
{
  char code[PNUT_LANGUAGE_MAX];
  char name[PNUT_LANGUAGE_NAME_MAX];
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

#ifdef __cplusplus
extern "C"
{
#endif

/* The language in use: its code in lang (size bytes), "" for English.
 * -ENOENT for English (no choice, or no pack of the language chosen);
 * -EINVAL for a choice that is no language's code; -EBADMSG for a pack
 * refused, every catalogue in it read whole: one malformed, or with a
 * translation taking other printf arguments than its English.
 */

int pnut_language_load(FAR const char *dir, FAR char *lang, size_t size);

/* LANG for gettext, from the language in use, or unset for English: done
 * as every program's loop is made.  pnut_language_load()'s result.
 */

int pnut_language_apply(FAR const char *dir);

/* The language to use from the next start: a code, or NULL for English.
 * -EINVAL for a code that is no language's.
 */

int pnut_language_choose(FAR const char *dir, FAR const char *lang);

/* The packs in the slot, those refused left out, in the order of their
 * codes: the first max of them into packs; how many
 */

int pnut_language_list(FAR const char *dir,
                       FAR struct pnut_language_s *packs, int max);

/* A pack's name, as it gives it; its code where it gives none */

void pnut_language_name(FAR const char *dir, FAR const char *lang,
                        FAR char *name, size_t size);

/* A plural translated, ngettext()'s, in the program's domain: the
 * English (singular for n of 1, else plural) where the pack has none or
 * without gettext.  singular and plural take the same printf arguments
 * (tools/i18n.py makes sure of it).
 */

FAR const char *pnut_language_ngettext(FAR const char *singular,
                                       FAR const char *plural,
                                       unsigned long n)
  format_like(1) format_like(2);

#ifdef __cplusplus
}
#endif

#endif /* __PNUT_OS_LIB_PNUT_LANGUAGE_H */
