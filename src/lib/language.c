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
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <pnut/language.h>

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

  strlcpy(lang, code, size);
  return 0;
}

void pnut_language_apply(FAR const char *dir)
{
  char lang[PNUT_LANGUAGE_MAX];

  if (pnut_language_load(dir, lang, sizeof(lang)) == 0)
    {
      setenv("LANG", lang, 1);
    }
  else
    {
      unsetenv("LANG");
    }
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

int pnut_language_installed(FAR const char *dir, FAR char *lang,
                            size_t size, FAR char *name, size_t nsize)
{
  FAR struct dirent *de;
  char path[PATH_MAX];
  int ret = -ENOENT;
  DIR *d;

  lang[0] = '\0';
  name[0] = '\0';
  d = opendir(dir);
  if (d == NULL)
    {
      return -ENOENT;
    }

  while ((de = readdir(d)) != NULL)
    {
      if (!language_code(de->d_name) || strlen(de->d_name) >= size ||
          !language_pack(dir, de->d_name))
        {
          continue;
        }

      strlcpy(lang, de->d_name, size);
      snprintf(path, sizeof(path), "%s/%s/name", dir, de->d_name);
      if (language_line(path, name, nsize) <= 0)
        {
          strlcpy(name, de->d_name, nsize);   /* Unnamed: its code */
        }

      ret = 0;
      break;                      /* One pack: the slot's */
    }

  closedir(d);
  return ret;
}
