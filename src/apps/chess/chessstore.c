/****************************************************************************
 * pnut-os/src/apps/chess/chessstore.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Chess's games on flash (chessstore.h) */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <pnut/file.h>

#include "chessstore.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define STORE_PATH_MAX  128
#define STORE_NAME      ".game"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A game's file, or the one written beside it: 0, or -ENAMETOOLONG */

static int store_path(FAR char *path, FAR const char *dir, uint16_t number,
                      bool fresh)
{
  int n = snprintf(path, STORE_PATH_MAX, "%s/%u" STORE_NAME "%s", dir,
                   (unsigned int)number, fresh ? PNUT_FILE_NEW : "");

  return n < 0 || n >= STORE_PATH_MAX ? -ENAMETOOLONG : 0;
}

/* The number a file's name gives, as store_path() writes it; 0 for any
 * other name
 */

static uint16_t store_number(FAR const char *name)
{
  uint32_t number = 0;
  FAR const char *p;

  for (p = name; *p >= '0' && *p <= '9'; p++)
    {
      number = number * 10 + (*p - '0');
      if (number == 0 || number > CHESSSTORE_NUMBERS)
        {
          return 0;               /* "007" is none of ours either */
        }
    }

  return strcmp(p, STORE_NAME) == 0 ||
         strcmp(p, STORE_NAME PNUT_FILE_NEW) == 0 ? number : 0;
}

static bool store_taken(FAR const uint8_t *taken, uint16_t number)
{
  return (taken[number / 8] & (1 << (number % 8))) != 0;
}

/* A file read, up to CHESSSTORE_BUF bytes: its length, or an error */

static int store_read(FAR const char *path, FAR uint8_t *buf)
{
  size_t got = 0;
  ssize_t n;
  int fd;

  fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    {
      return -errno;
    }

  while (got < CHESSSTORE_BUF)
    {
      n = read(fd, buf + got, CHESSSTORE_BUF - got);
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

      got += n;
    }

  close(fd);
  return (int)got;
}

static void store_describe(FAR struct chessstore_game_s *e, uint16_t number,
                           FAR const struct chess_saved_s *s)
{
  memset(e, 0, sizeof(*e));
  e->number = number;
  e->last   = s->meta.last;
  e->level  = s->meta.level;
  e->colour = s->meta.colour;
  e->side   = s->side;
  e->result = s->result;
  e->moves  = s->result == CHESS_ONGOING ? s->move : (s->plies + 1) / 2;
}

/* A game's file looked at, and put right if replacing it was cut short:
 * whether there is a game
 */

static bool store_look(FAR const char *dir, uint16_t number,
                       FAR uint8_t *buf, FAR struct chessstore_game_s *e)
{
  struct chess_saved_s s;
  char path[STORE_PATH_MAX];
  char temp[STORE_PATH_MAX];
  bool newer;
  bool whole;
  int len;
  int ret;

  if (store_path(path, dir, number, false) < 0 ||
      store_path(temp, dir, number, true) < 0)
    {
      return false;
    }

  /* A whole new file was written after the old: it is the newer.  Half of
   * one goes; one that could not be read or renamed stays, for the next
   * time, and one of a later version of Chess's, for that one.
   */

  len   = store_read(temp, buf);
  ret   = len < 0 ? -EIO : chess_game_peek(&s, buf, len);
  whole = ret == 0;
  newer = ret == -ENOTSUP;
  if (whole)
    {
      rename(temp, path);
    }
  else if (len >= 0 && !newer)
    {
      unlink(temp);
    }

  len = store_read(path, buf);
  if (len == -ENOENT && !whole && !newer)
    {
      return false;
    }

  ret = len == -ENOENT && newer ? -ENOTSUP :
        len < 0 ? -EIO : chess_game_peek(&s, buf, len);
  if (ret == 0 && s.meta.opponent == CHESS_VS_PHONE)
    {
      store_describe(e, number, &s);
    }
  else
    {
      memset(e, 0, sizeof(*e));
      e->number = number;
      e->unread = ret == 0 || ret == -ENOTSUP ? CHESSSTORE_NEWER :
                                                CHESSSTORE_DAMAGED;
    }

  return true;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int chessstore_list(FAR const char *dir, FAR uint8_t *buf,
                    FAR struct chessstore_game_s *list, FAR uint8_t *taken)
{
  struct chessstore_game_s e;
  FAR struct dirent *entry;
  FAR DIR *d;
  uint16_t number;
  int count = 0;
  int last;
  int i;

  memset(taken, 0, CHESSSTORE_TAKEN);
  d = opendir(dir);
  if (d == NULL)
    {
      return errno == ENOENT ? 0 : -errno;
    }

  /* The numbers first: files are renamed only once the folder is closed */

  while ((entry = readdir(d)) != NULL)
    {
      number = store_number(entry->d_name);
      if (number != 0)
        {
          taken[number / 8] |= 1 << (number % 8);
        }
    }

  closedir(d);
  for (number = 1; number <= CHESSSTORE_NUMBERS; number++)
    {
      if (!store_taken(taken, number))
        {
          continue;
        }

      if (!store_look(dir, number, buf, &e))
        {
          chessstore_gone(taken, number);
          continue;
        }

      if (count < CHESSSTORE_MAX)
        {
          list[count++] = e;
          continue;
        }

      for (last = 0, i = 1; i < count; i++)
        {
          if (chessstore_compare(&list[i], &list[last]) > 0)
            {
              last = i;
            }
        }

      if (chessstore_compare(&e, &list[last]) < 0)
        {
          list[last] = e;
        }
    }

  qsort(list, count, sizeof(list[0]), chessstore_compare);
  return count;
}

void chessstore_of(FAR struct chessstore_game_s *e, uint16_t number,
                   FAR const struct chess_game_s *g)
{
  struct chess_saved_s s;

  s.meta   = g->meta;
  s.result = g->result;
  s.end    = g->end;
  s.side   = g->pos.side;
  s.plies  = g->plies;
  s.move   = g->pos.fullmove;
  store_describe(e, number, &s);
}

int chessstore_compare(FAR const void *a, FAR const void *b)
{
  FAR const struct chessstore_game_s *x = a;
  FAR const struct chessstore_game_s *y = b;

  if (x->unread != y->unread)
    {
      return (int)x->unread - (int)y->unread;
    }

  if (x->last != y->last)
    {
      return x->last < y->last ? 1 : -1;
    }

  return (int)y->number - (int)x->number;
}

uint16_t chessstore_free(FAR const struct chessstore_game_s *list, int count,
                         FAR const uint8_t *taken)
{
  uint16_t number;
  int i;

  for (number = 1; ; number++)
    {
      for (i = 0; i < count && list[i].number != number; i++)
        {
        }

      if (i == count && (number > CHESSSTORE_NUMBERS ||
                         !store_taken(taken, number)))
        {
          return number;
        }
    }
}

void chessstore_gone(FAR uint8_t *taken, uint16_t number)
{
  taken[number / 8] &= ~(1 << (number % 8));
}

int chessstore_read(FAR const char *dir, uint16_t number, FAR uint8_t *buf)
{
  char path[STORE_PATH_MAX];
  int ret = store_path(path, dir, number, false);

  return ret < 0 ? ret : store_read(path, buf);
}

int chessstore_write(FAR const char *dir, uint16_t number,
                     FAR const uint8_t *buf, size_t len)
{
  char path[STORE_PATH_MAX];
  int ret = store_path(path, dir, number, false);

  return ret < 0 ? ret : pnut_file_replace(path, buf, len);
}

int chessstore_delete(FAR const char *dir, uint16_t number)
{
  char path[STORE_PATH_MAX];
  int ret;

  /* The one beside it first: left alone, it would bring the game back */

  ret = store_path(path, dir, number, true);
  if (ret == 0 && unlink(path) < 0 && errno != ENOENT)
    {
      ret = -errno;
    }

  if (ret == 0)
    {
      store_path(path, dir, number, false);
      if (unlink(path) < 0 && errno != ENOENT)
        {
          ret = -errno;
        }
    }

  return ret;
}
