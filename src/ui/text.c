/****************************************************************************
 * pnut-os/src/ui/text.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The system UI's text translated (RFC 0017): gettext in the program's
 * domain, set by main(); the English where there is none
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <string.h>

#include "text.h"                 /* First: the configuration, on NuttX */

#include <pnut/language.h>

#ifdef CONFIG_LIBC_LOCALE_GETTEXT
#  include <libintl.h>
#endif

/****************************************************************************
 * Public Functions
 ****************************************************************************/

FAR const char *ui_tr(FAR const char *s)
{
#ifdef CONFIG_LIBC_LOCALE_GETTEXT
  return gettext(s);
#else
  return s;
#endif
}

/* A plural: what gettext finds checked as it is used (a pack may key a
 * plural as a singular)
 */

FAR const char *ui_trn(FAR const char *s, FAR const char *p, uint32_t n)
{
  return pnut_language_ngettext(s, p, n);
}

/* A context's key is "context\004text": gettext gives the key itself back
 * when it has no translation, and then the text is the English
 */

FAR const char *ui_trc(FAR const char *key, FAR const char *s)
{
#ifdef CONFIG_LIBC_LOCALE_GETTEXT
  FAR const char *t = gettext(key);

  return t == key ? s : t;
#else
  return s;
#endif
}

/* A table's text in a context, NC_()'s "context\004text" */

FAR const char *ui_trk(FAR const char *key)
{
  return ui_trc(key, strchr(key, '\004') + 1);
}

/* No text is not looked up: gettext has the catalogue's header for "" */

FAR const char *ui_trd(FAR const char *app, FAR const char *s)
{
#ifdef CONFIG_LIBC_LOCALE_GETTEXT
  return s[0] != '\0' ? dgettext(app, s) : s;
#else
  return s;
#endif
}
