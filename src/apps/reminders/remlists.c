/****************************************************************************
 * pnut-os/src/apps/reminders/remlists.c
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

#include <pb_decode.h>
#include <pb_encode.h>

#include "journal.h"

#include "remlists.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A name trimmed of the spaces around it, and cut to REMLISTS_NAME bytes
 * at a whole character
 */

static void remlists_name(FAR const char *in, FAR char *out)
{
  size_t n;

  while (*in == ' ')
    {
      in++;
    }

  n = strlen(in);
  while (n > 0 && in[n - 1] == ' ')
    {
      n--;
    }

  if (n > REMLISTS_NAME)
    {
      n = REMLISTS_NAME;
      while (n > 0 && ((unsigned char)in[n] & 0xc0) == 0x80)
        {
          n--;
        }
    }

  memcpy(out, in, n);
  out[n] = '\0';
}

/* Whether another list than id has the name */

static bool remlists_taken(FAR const pnut_reminders_lists_t *lists,
                           uint32_t id, FAR const char *name)
{
  pb_size_t i;

  for (i = 0; i < lists->lists_count; i++)
    {
      if (lists->lists[i].id != id &&
          strcmp(lists->lists[i].name, name) == 0)
        {
          return true;
        }
    }

  return false;
}

/* Inbox first, no id twice, none 0, and the next id past them all */

static void remlists_fix(FAR pnut_reminders_lists_t *lists)
{
  pnut_reminders_lists_t in = *lists;
  pb_size_t i;
  uint32_t id;

  remlists_init(lists);
  if (in.lists_count > REMLISTS_MAX)
    {
      in.lists_count = REMLISTS_MAX;
    }

  for (i = 0; i < in.lists_count; i++)
    {
      id = in.lists[i].id;
      if (id == 0 || id == REMLISTS_INBOX ||
          remlists_find(lists, id) != NULL ||
          lists->lists_count >= REMLISTS_MAX)
        {
          continue;
        }

      lists->lists[lists->lists_count++] = in.lists[i];
      if (id >= lists->next)
        {
          lists->next = id + 1;
        }
    }

  if (in.next > lists->next)
    {
      lists->next = in.next;
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void remlists_init(FAR pnut_reminders_lists_t *lists)
{
  memset(lists, 0, sizeof(*lists));
  lists->lists_count = 1;
  lists->lists[0].id = REMLISTS_INBOX;
  lists->next        = REMLISTS_INBOX + 1;
}

int remlists_load(FAR pnut_reminders_lists_t *lists, FAR const char *path)
{
  uint8_t buf[PNUT_REMINDERS_LISTS_SIZE + 1];
  pb_istream_t stream;
  size_t len = 0;
  ssize_t n;
  int fd;

  remlists_init(lists);
  n = journal_recover(path);
  if (n < 0)
    {
      return (int)n;
    }

  fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    {
      return errno == ENOENT ? OK : -errno;
    }

  while (len < sizeof(buf))
    {
      n = read(fd, buf + len, sizeof(buf) - len);
      if (n < 0 && errno == EINTR)
        {
          continue;
        }

      if (n < 0)
        {
          n = -errno;
          close(fd);
          return (int)n;
        }

      if (n == 0)
        {
          break;
        }

      len += (size_t)n;
    }

  close(fd);
  if (len > PNUT_REMINDERS_LISTS_SIZE)
    {
      return -EINVAL;
    }

  stream = pb_istream_from_buffer(buf, len);
  if (!pb_decode(&stream, PNUT_REMINDERS_LISTS_FIELDS, lists))
    {
      remlists_init(lists);
      return -EINVAL;
    }

  remlists_fix(lists);
  return OK;
}

int remlists_save(FAR const pnut_reminders_lists_t *lists,
                  FAR const char *path)
{
  uint8_t buf[PNUT_REMINDERS_LISTS_SIZE];
  pb_ostream_t stream;

  stream = pb_ostream_from_buffer(buf, sizeof(buf));
  if (!pb_encode(&stream, PNUT_REMINDERS_LISTS_FIELDS, lists))
    {
      return -EINVAL;
    }

  return journal_save(path, buf, stream.bytes_written);
}

FAR pnut_reminders_list_t *remlists_find(FAR pnut_reminders_lists_t *lists,
                                         uint32_t id)
{
  pb_size_t i;

  for (i = 0; i < lists->lists_count; i++)
    {
      if (lists->lists[i].id == id)
        {
          return &lists->lists[i];
        }
    }

  return NULL;
}

int remlists_add(FAR pnut_reminders_lists_t *lists, FAR const char *name,
                 FAR uint32_t *id)
{
  FAR pnut_reminders_list_t *list;
  char clean[REMLISTS_NAME + 1];

  remlists_name(name, clean);
  if (clean[0] == '\0')
    {
      return -EINVAL;
    }

  if (remlists_taken(lists, 0, clean))
    {
      return -EEXIST;
    }

  if (lists->lists_count >= REMLISTS_MAX)
    {
      return -ENOSPC;
    }

  list = &lists->lists[lists->lists_count++];
  memset(list, 0, sizeof(*list));
  list->id = lists->next++;
  strlcpy(list->name, clean, sizeof(list->name));
  *id = list->id;
  return OK;
}

int remlists_rename(FAR pnut_reminders_lists_t *lists, uint32_t id,
                    FAR const char *name)
{
  FAR pnut_reminders_list_t *list;
  char clean[REMLISTS_NAME + 1];

  if (id == REMLISTS_INBOX)
    {
      return -EPERM;
    }

  list = remlists_find(lists, id);
  if (list == NULL)
    {
      return -ENOENT;
    }

  remlists_name(name, clean);
  if (clean[0] == '\0')
    {
      return -EINVAL;
    }

  if (remlists_taken(lists, id, clean))
    {
      return -EEXIST;
    }

  strlcpy(list->name, clean, sizeof(list->name));
  return OK;
}

int remlists_remove(FAR pnut_reminders_lists_t *lists, uint32_t id)
{
  FAR pnut_reminders_list_t *list;
  pb_size_t i;

  if (id == REMLISTS_INBOX)
    {
      return -EPERM;
    }

  list = remlists_find(lists, id);
  if (list == NULL)
    {
      return -ENOENT;
    }

  i = (pb_size_t)(list - lists->lists);
  memmove(list, list + 1,
          (lists->lists_count - i - 1) * sizeof(lists->lists[0]));
  lists->lists_count--;
  return OK;
}
