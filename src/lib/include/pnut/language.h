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
 * the language names itself), copied in from outside; <dir>/language
 * names the one in use, none for English.  It is gettext's own path.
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
 * Public Function Prototypes
 ****************************************************************************/

#ifdef __cplusplus
extern "C"
{
#endif

/* The language in use: its code in lang (size bytes), "" for English.
 * -ENOENT for English (no choice, or no pack of the language chosen);
 * -EINVAL for a choice that is no language's code.
 */

int pnut_language_load(FAR const char *dir, FAR char *lang, size_t size);

/* LANG for gettext, from the language in use, or unset for English: done
 * as every program's loop is made
 */

void pnut_language_apply(FAR const char *dir);

/* The language to use from the next start: a code, or NULL for English.
 * -EINVAL for a code that is no language's.
 */

int pnut_language_choose(FAR const char *dir, FAR const char *lang);

/* The pack in the slot: its code and name.  -ENOENT for none. */

int pnut_language_installed(FAR const char *dir, FAR char *lang,
                            size_t size, FAR char *name, size_t nsize);

#ifdef __cplusplus
}
#endif

#endif /* __PNUT_OS_LIB_PNUT_LANGUAGE_H */
