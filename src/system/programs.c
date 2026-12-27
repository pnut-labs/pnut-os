/****************************************************************************
 * pnut-os/src/system/programs.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include "programs.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: programs_name
 *
 * Description:
 *   Whether a word is a good name, of max letters at most.
 *
 ****************************************************************************/

static bool programs_name(FAR const char *word, size_t max)
{
  size_t len = strlen(word);
  size_t i;

  if (len == 0 || len > max)
    {
      return false;
    }

  for (i = 0; i < len; i++)
    {
      char c = word[i];

      if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.'))
        {
          return false;
        }
    }

  return true;
}

/****************************************************************************
 * Name: programs_find
 ****************************************************************************/

static FAR const struct programs_entry_s *
programs_find(FAR const struct programs_s *programs,
              FAR const char *program)
{
  uint8_t i;

  for (i = 0; i < programs->nprograms; i++)
    {
      if (strcmp(programs->programs[i].name, program) == 0)
        {
          return &programs->programs[i];
        }
    }

  return NULL;
}

/****************************************************************************
 * Name: programs_word
 *
 * Description:
 *   Whether a program's line has a service, or a permission.
 *
 ****************************************************************************/

static bool programs_word(FAR const struct programs_s *programs,
                          FAR const char *program, FAR const char *name,
                          bool permission)
{
  FAR const struct programs_entry_s *entry;
  FAR const char *word;
  uint8_t i;

  entry = programs_find(programs, program);
  if (entry == NULL)
    {
      return false;
    }

  for (i = 0; i < entry->count; i++)
    {
      word = programs->services[entry->first + i];
      if ((*word == '+') == permission &&
          strcmp(permission ? word + 1 : word, name) == 0)
        {
          return true;
        }
    }

  return false;
}

/****************************************************************************
 * Name: programs_line
 *
 * Description:
 *   Take one line, NUL-terminated in the table's text: its words become
 *   names in place.
 *
 ****************************************************************************/

static int programs_line(FAR struct programs_s *programs, FAR char *line)
{
  FAR struct programs_entry_s *entry = NULL;
  bool permission;
  FAR char *word;
  FAR char *save;
  FAR char *hash;
  uint8_t i;

  hash = strchr(line, '#');
  if (hash != NULL)
    {
      *hash = '\0';
    }

  for (word = strtok_r(line, " \t\r", &save); word != NULL;
       word = strtok_r(NULL, " \t\r", &save))
    {
      permission = entry != NULL && *word == '+';
      if (!programs_name(permission ? word + 1 : word,
                         permission ? PROGRAMS_PERMISSION_MAX :
                         PROGRAMS_NAME_MAX))
        {
          return -EINVAL;
        }

      if (entry == NULL)
        {
          if (programs_find(programs, word) != NULL)
            {
              return -EINVAL;
            }

          if (programs->nprograms == PROGRAMS_MAX)
            {
              return -E2BIG;
            }

          entry        = &programs->programs[programs->nprograms++];
          entry->name  = word;
          entry->first = programs->nservices;
          entry->count = 0;
          continue;
        }

      /* A service is one program's (RFC 0007), a permission any's */

      for (i = permission ? entry->first : 0; i < programs->nservices; i++)
        {
          if (strcmp(programs->services[i], word) == 0)
            {
              return -EINVAL;
            }
        }

      if (programs->nservices == PROGRAMS_SERVICES_MAX)
        {
          return -E2BIG;
        }

      programs->services[programs->nservices++] = word;
      entry->count++;
    }

  return OK;
}

/****************************************************************************
 * Name: programs_text
 *
 * Description:
 *   Read the table from its own text, len bytes already in
 *   programs->text: a file is read there, with no copy on the stack.
 *
 ****************************************************************************/

static int programs_text(FAR struct programs_s *programs, size_t len,
                         FAR int *linep)
{
  FAR char *line;
  FAR char *next;
  int number = 0;
  int ret = OK;

  programs->text[len] = '\0';

  for (line = programs->text; line != NULL && ret == OK; line = next)
    {
      next = strchr(line, '\n');
      if (next != NULL)
        {
          *next++ = '\0';
        }

      number++;
      ret = programs_line(programs, line);
    }

  if (ret < 0)
    {
      if (linep != NULL)
        {
          *linep = number;
        }

      memset(programs, 0, sizeof(*programs));
    }

  return ret;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int programs_parse(FAR struct programs_s *programs, FAR const char *text,
                   size_t len, FAR int *linep)
{
  memset(programs, 0, sizeof(*programs));

  if (len >= sizeof(programs->text))
    {
      return -E2BIG;
    }

  memcpy(programs->text, text, len);
  return programs_text(programs, len, linep);
}

int programs_load(FAR struct programs_s *programs, FAR const char *path,
                  FAR int *linep)
{
  FAR char *text = programs->text;
  ssize_t n;
  size_t len = 0;
  int fd;

  memset(programs, 0, sizeof(*programs));

  fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    {
      return -errno;
    }

  /* Read into the table's own text; filling it whole, with no room for
   * the NUL, tells a text too long
   */

  while (len < sizeof(programs->text))
    {
      n = read(fd, text + len, sizeof(programs->text) - len);
      if (n < 0 && errno == EINTR)
        {
          continue;
        }

      if (n < 0)
        {
          n = -errno;
          close(fd);
          memset(programs, 0, sizeof(*programs));
          return n;
        }

      if (n == 0)
        {
          break;
        }

      len += n;
    }

  close(fd);
  if (len >= sizeof(programs->text))
    {
      memset(programs, 0, sizeof(*programs));
      return -E2BIG;
    }

  return programs_text(programs, len, linep);
}

/****************************************************************************
 * Name: programs_runs, programs_permits
 ****************************************************************************/

bool programs_runs(FAR const struct programs_s *programs,
                   FAR const char *program, FAR const char *service)
{
  return programs_word(programs, program, service, false);
}

bool programs_permits(FAR const struct programs_s *programs,
                      FAR const char *program, FAR const char *permission)
{
  return programs_word(programs, program, permission, true);
}

/****************************************************************************
 * Name: programs_listed
 *
 * Description:
 *   Whether a program is among names separated by spaces.
 *
 ****************************************************************************/

bool programs_listed(FAR const char *list, FAR const char *program)
{
  size_t len = strlen(program);
  FAR const char *end;

  while (*list != '\0')
    {
      while (*list == ' ')
        {
          list++;
        }

      end = list;
      while (*end != '\0' && *end != ' ')
        {
          end++;
        }

      if (end > list && (size_t)(end - list) == len &&
          strncmp(list, program, len) == 0)
        {
          return true;
        }

      list = end;
    }

  return false;
}

/****************************************************************************
 * Name: programs_has
 ****************************************************************************/

bool programs_has(FAR const struct programs_s *programs,
                  FAR const char *program)
{
  return programs_find(programs, program) != NULL;
}
