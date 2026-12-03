/****************************************************************************
 * pnut-os/src/apps/notes/notestore.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Notes' store: Markdown files in one folder, read and written with POSIX
 * calls (RFC 0011).  A note's head (its front matter and first lines) is
 * read into the store's buffer; front matter is "---" lines at the very
 * start, within NOTES_FRONT_MAX bytes.  Nothing here logs: a file's name
 * is a note's first line.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <pnut/worker.h>

#include "notestore.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NOTES_PIN_LINE   "pinned: true\n"
#define NOTES_FENCE      "---\n"
#define NOTES_SUFFIXES   99       /* " 2" to " 99" */

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A note's front matter, by offsets in its head: its lines, from start to
 * end, where the closing --- is; the text from body (0: none)
 */

struct notes_front_s
{
  size_t start;
  size_t end;
  size_t body;
  bool pinned;
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool notes_space(char c)
{
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/* A UTF-8 character's length from its first byte, or 0 for a byte that
 * cannot start one
 */

static size_t notes_char(FAR const char *s, size_t left)
{
  uint8_t c = (uint8_t)s[0];
  size_t len;
  size_t i;

  if (c < 0x80)
    {
      return 1;
    }

  len = (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 :
        (c & 0xf8) == 0xf0 ? 4 : 0;
  if (len == 0 || len > left)
    {
      return 0;
    }

  for (i = 1; i < len; i++)
    {
      if (((uint8_t)s[i] & 0xc0) != 0x80)
        {
          return 0;
        }
    }

  return len;
}

/* A name a note's file can have: no path, not hidden, .md */

static bool notes_valid(FAR const char *name)
{
  size_t len = strlen(name);

  return len > sizeof(NOTES_EXT) - 1 && len <= NOTES_NAME_MAX &&
         name[0] != '.' && strchr(name, '/') == NULL &&
         strcmp(name + len - (sizeof(NOTES_EXT) - 1), NOTES_EXT) == 0;
}

static void notes_path(FAR const struct notes_s *n, FAR const char *name,
                       FAR char *path)
{
  snprintf(path, NOTES_PATH_MAX, "%s/%s", n->dir, name);
}

static int notes_write(int fd, FAR const char *buf, size_t len)
{
  ssize_t ret;

  while (len > 0)
    {
      ret = write(fd, buf, len);
      if (ret < 0)
        {
          if (errno == EINTR)
            {
              continue;
            }

          return -errno;
        }

      buf += ret;
      len -= ret;
    }

  return OK;
}

static ssize_t notes_readn(int fd, FAR char *buf, size_t len)
{
  size_t got = 0;
  ssize_t ret;

  while (got < len)
    {
      ret = read(fd, buf + got, len - got);
      if (ret < 0)
        {
          if (errno == EINTR)
            {
              continue;
            }

          return -errno;
        }

      if (ret == 0)
        {
          break;
        }

      got += ret;
    }

  return got;
}

/* A line, from p: its length without its end ("\n", "\r\n") */

static size_t notes_line_len(FAR const char *p, FAR const char *end)
{
  FAR const char *q = p;

  while (q < end && *q != '\n')
    {
      q++;
    }

  if (q > p && *(q - 1) == '\r')
    {
      q--;
    }

  return q - p;
}

static FAR const char *notes_next_line(FAR const char *p,
                                       FAR const char *end)
{
  while (p < end && *p != '\n')
    {
      p++;
    }

  return p < end ? p + 1 : end;
}

/* "pinned: ..." as a front matter line, and whether it says true */

static bool notes_pin_key(FAR const char *p, size_t len, FAR bool *on)
{
  FAR const char *end = p + len;

  while (p < end && (*p == ' ' || *p == '\t'))
    {
      p++;
    }

  if ((size_t)(end - p) < 7 || strncmp(p, "pinned", 6) != 0)
    {
      return false;
    }

  p += 6;
  while (p < end && (*p == ' ' || *p == '\t'))
    {
      p++;
    }

  if (p >= end || *p++ != ':')
    {
      return false;
    }

  while (p < end && (*p == ' ' || *p == '\t'))
    {
      p++;
    }

  while (end > p && (*(end - 1) == ' ' || *(end - 1) == '\t'))
    {
      end--;
    }

  *on = end - p == 4 && strncmp(p, "true", 4) == 0;
  return true;
}

/* A line of markup alone: a rule, an underline, an empty heading */

static bool notes_markup(FAR const char *p, size_t len)
{
  size_t i;

  for (i = 0; i < len; i++)
    {
      if (strchr("-=*_# \t", p[i]) == NULL)
        {
          return false;
        }
    }

  return true;
}

/* Text that begins with a --- line: as front matter does */

static bool notes_dashes(FAR const char *p, size_t len)
{
  return len >= 3 && strncmp(p, "---", 3) == 0 &&
         notes_line_len(p, p + len) == 3;
}

/* The front matter at the start of head, len bytes of the file; whole
 * when they are all of it
 */

static void notes_front(FAR const char *head, size_t len, bool whole,
                        FAR struct notes_front_s *fm)
{
  FAR const char *end = head + len;
  FAR const char *p;
  size_t n;
  bool on;

  memset(fm, 0, sizeof(*fm));
  if (!notes_dashes(head, len) || notes_next_line(head, end) == end)
    {
      return;
    }

  fm->start = notes_next_line(head, end) - head;
  for (p = head + fm->start; p < end && p - head < NOTES_FRONT_MAX;
       p = notes_next_line(p, end))
    {
      n = notes_line_len(p, end);
      if (n == 3 && strncmp(p, "---", 3) == 0)
        {
          if (notes_next_line(p, end) == end && !whole &&
              *(end - 1) != '\n')
            {
              break;                /* Cut by the head: unsure */
            }

          fm->end  = p - head;
          fm->body = notes_next_line(p, end) - head;
          return;
        }

      if (notes_pin_key(p, n, &on) && on)
        {
          fm->pinned = true;
        }
    }

  fm->pinned = false;               /* Not front matter */
}

static int notes_out(int fd, FAR const char *s, size_t len,
                     FAR ssize_t *total)
{
  *total += len;
  return fd >= 0 ? notes_write(fd, s, len) : OK;
}

/* Write (fd >= 0) or count the front matter of a file: pinned, the old
 * one's other lines (in n->head, as fm found them), and a fence when the
 * text begins as front matter does; nothing when none of these
 */

static ssize_t notes_front_out(FAR struct notes_s *n,
                               FAR const struct notes_front_s *fm,
                               bool pinned, bool dashes, int fd)
{
  FAR const char *end = n->head + fm->end;
  FAR const char *p;
  ssize_t total = 0;
  bool keep = false;
  bool on;
  int ret;

  for (p = n->head + fm->start; fm->body > 0 && p < end;
       p = notes_next_line(p, end))
    {
      if (!notes_pin_key(p, notes_line_len(p, end), &on))
        {
          keep = true;
        }
    }

  if (!pinned && !keep && !dashes)
    {
      return 0;
    }

  ret = notes_out(fd, NOTES_FENCE, sizeof(NOTES_FENCE) - 1, &total);
  if (ret == OK && pinned)
    {
      ret = notes_out(fd, NOTES_PIN_LINE, sizeof(NOTES_PIN_LINE) - 1,
                      &total);
    }

  for (p = n->head + fm->start; ret == OK && fm->body > 0 && p < end;
       p = notes_next_line(p, end))
    {
      if (!notes_pin_key(p, notes_line_len(p, end), &on))
        {
          ret = notes_out(fd, p, notes_next_line(p, end) - p, &total);
        }
    }

  if (ret == OK)
    {
      ret = notes_out(fd, NOTES_FENCE, sizeof(NOTES_FENCE) - 1, &total);
    }

  return ret < 0 ? ret : total;
}

/* Open a note and read its head into n->head: its descriptor, the bytes
 * read, its front matter, and its size and times
 */

static int notes_open(FAR struct notes_s *n, FAR const char *name,
                      FAR size_t *got, FAR struct notes_front_s *fm,
                      FAR struct stat *st)
{
  char path[NOTES_PATH_MAX];
  ssize_t ret;
  int fd;

  if (!notes_valid(name))
    {
      return -EINVAL;
    }

  notes_path(n, name, path);
  fd = open(path, O_RDONLY);
  if (fd < 0)
    {
      return -errno;
    }

  if (fstat(fd, st) < 0)
    {
      ret = -errno;
      close(fd);
      return ret;
    }

  ret = notes_readn(fd, n->head, sizeof(n->head));
  if (ret < 0)
    {
      close(fd);
      return ret;
    }

  *got = ret;
  notes_front(n->head, ret, (size_t)ret < sizeof(n->head), fm);
  return fd;
}

/* The next line with text from p, as a row shows it: # marks and spaces
 * left out, controls as spaces, cut to NOTES_LINE_MAX bytes
 */

static FAR const char *notes_row_line(FAR const char *p,
                                      FAR const char *end, FAR char *out)
{
  FAR const char *q;
  size_t len = 0;
  size_t c;
  size_t n;

  out[0] = '\0';
  for (; p < end; p = notes_next_line(p, end))
    {
      n = notes_line_len(p, end);
      if (notes_markup(p, n))
        {
          continue;
        }

      q = p;
      while (q < p + n && (*q == '#' || *q == ' ' || *q == '\t'))
        {
          q++;
        }

      while (q < p + n)
        {
          c = notes_char(q, p + n - q);
          if (c == 0 || len + c > NOTES_LINE_MAX)
            {
              break;
            }

          memcpy(out + len, q, c);
          if (c == 1 && (uint8_t)*q < 0x20)
            {
              out[len] = ' ';
            }

          len += c;
          q += c;
        }

      while (len > 0 && out[len - 1] == ' ')
        {
          len--;
        }

      out[len] = '\0';
      return notes_next_line(p, end);
    }

  return end;
}

static int notes_order(FAR const void *a, FAR const void *b)
{
  FAR const struct notes_entry_s *x = a;
  FAR const struct notes_entry_s *y = b;

  if (x->pinned != y->pinned)
    {
      return x->pinned ? -1 : 1;
    }

  if (x->modified != y->modified)
    {
      return x->modified > y->modified ? -1 : 1;
    }

  return strcmp(x->name, y->name);
}

/* Keep an entry: the list is full, the one that comes last goes if this
 * one comes before it
 */

static void notes_keep(FAR struct notes_s *n,
                       FAR const struct notes_entry_s *e)
{
  uint16_t last = 0;
  uint16_t i;

  if (n->count < NOTES_MAX)
    {
      n->entries[n->count++] = *e;
      return;
    }

  for (i = 1; i < n->count; i++)
    {
      if (notes_order(&n->entries[i], &n->entries[last]) > 0)
        {
          last = i;
        }
    }

  if (notes_order(e, &n->entries[last]) < 0)
    {
      n->entries[last] = *e;
    }
}

/* Go through the folder: count the notes, and list them when asked */

static int notes_scan(FAR struct notes_s *n, bool list)
{
  struct notes_entry_s e;
  struct notes_front_s fm;
  struct stat st;
  char path[NOTES_PATH_MAX];
  FAR struct dirent *de;
  FAR const char *p;
  FAR DIR *dir;
  size_t got;
  int ret = OK;
  int fd;

  n->all   = 0;
  n->bytes = 0;
  if (list)
    {
      n->count = 0;
    }

  dir = opendir(n->dir);
  if (dir == NULL)
    {
      if (errno != ENOENT)
        {
          return -errno;
        }

      n->counted = true;
      return OK;                    /* No folder yet: no notes */
    }

  for (; ; )
    {
      errno = 0;
      de = readdir(dir);
      if (de == NULL)
        {
          ret = -errno;
          break;
        }

      if (!notes_valid(de->d_name))
        {
          continue;
        }

      notes_path(n, de->d_name, path);
      if (stat(path, &st) < 0 || !S_ISREG(st.st_mode))
        {
          continue;
        }

      n->all++;
      n->bytes += st.st_size;
      if (!list)
        {
          continue;
        }

      fd = notes_open(n, de->d_name, &got, &fm, &st);
      if (fd < 0)
        {
          continue;
        }

      close(fd);
      memset(&e, 0, sizeof(e));
      strlcpy(e.name, de->d_name, sizeof(e.name));
      e.modified = (int64_t)st.st_mtime;
      e.size     = st.st_size;
      e.pinned   = fm.pinned;
      p = notes_row_line(n->head + fm.body, n->head + got, e.title);
      notes_row_line(p, n->head + got, e.preview);
      notes_keep(n, &e);
    }

  closedir(dir);
  if (ret < 0)
    {
      return ret;
    }

  if (list)
    {
      qsort(n->entries, n->count, sizeof(n->entries[0]), notes_order);
    }

  n->counted = true;
  return OK;
}

static int notes_mkdirs(FAR const char *dir)
{
  char path[NOTES_DIR_MAX + 1];
  FAR char *p;

  strlcpy(path, dir, sizeof(path));
  for (p = path + 1; ; p++)
    {
      if (*p == '/' || *p == '\0')
        {
          char c = *p;

          *p = '\0';
          if (mkdir(path, 0700) < 0 && errno != EEXIST)
            {
              return -errno;
            }

          if (c == '\0')
            {
              return OK;
            }

          *p = c;
        }
    }
}

/* A name for a note's file: base.md, else base 2.md and on; the note's
 * own name, old, is not taken
 */

static int notes_pick(FAR struct notes_s *n, FAR const char *base,
                      FAR const char *old, FAR char *name)
{
  char path[NOTES_PATH_MAX];
  char suffix[8];
  struct stat st;
  size_t room;
  size_t len;
  size_t c;
  int i;

  for (i = 1; i <= NOTES_SUFFIXES; i++)
    {
      suffix[0] = '\0';
      if (i > 1)
        {
          snprintf(suffix, sizeof(suffix), " %d", i);
        }

      /* The base, cut to leave room for the number */

      room = NOTES_NAME_MAX - (sizeof(NOTES_EXT) - 1) - strlen(suffix);
      for (len = 0; base[len] != '\0'; len += c)
        {
          c = notes_char(base + len, strlen(base + len));
          if (c == 0 || len + c > room)
            {
              break;
            }
        }

      while (len > 1 && (base[len - 1] == ' ' || base[len - 1] == '.'))
        {
          len--;
        }

      snprintf(name, NOTES_NAME_MAX + 1, "%.*s%s" NOTES_EXT, (int)len,
               base, suffix);
      if (old != NULL && strcmp(name, old) == 0)
        {
          return OK;
        }

      notes_path(n, name, path);
      if (stat(path, &st) < 0)
        {
          if (errno == ENOENT)
            {
              return OK;
            }

          return -errno;
        }
    }

  return -EEXIST;
}

/* Write a note to NOTES_TEMP: the front matter, then its text from buf,
 * or from the old file's src (from its offset) when buf is NULL, with the
 * old one's times when given; then rename it to name, and give its size
 */

static int notes_put(FAR struct notes_s *n,
                     FAR const struct notes_front_s *fm, bool pinned,
                     bool dashes, FAR const char *buf, size_t len, int src,
                     FAR const struct stat *times, FAR const char *name,
                     FAR uint32_t *size)
{
  char temp[NOTES_PATH_MAX];
  char path[NOTES_PATH_MAX];
  struct timespec ts[2];
  struct stat st;
  ssize_t front;
  ssize_t got;
  bool replace;
  int ret = OK;
  int fd;

  notes_path(n, NOTES_TEMP, temp);
  fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0)
    {
      return -errno;
    }

  front = notes_front_out(n, fm, pinned, dashes, fd);
  if (front < 0)
    {
      ret = front;
    }

  *size = front;
  if (ret == OK && buf != NULL)
    {
      ret = notes_write(fd, buf, len);
      *size += len;
    }

  /* The text after the old front matter, through n->head, which the
   * front matter is written from already
   */

  while (ret == OK && buf == NULL)
    {
      got = notes_readn(src, n->head, sizeof(n->head));
      if (got <= 0)
        {
          ret = got;
          break;
        }

      ret = notes_write(fd, n->head, got);
      *size += got;
    }

  if (ret == OK && times != NULL)
    {
      ts[0] = times->st_atim;
      ts[1] = times->st_mtim;
      futimens(fd, ts);
    }

  if (close(fd) < 0 && ret == OK)
    {
      ret = -errno;
    }

  /* On NuttX a rename removes the file it replaces first: when it fails
   * after that, the save's file is the note's only copy, kept for
   * notes_recover(), and the folder counted again
   */

  notes_path(n, name, path);
  if (ret == OK)
    {
      replace = stat(path, &st) == 0;
      if (rename(temp, path) < 0)
        {
          ret = -errno;
          if (replace && stat(path, &st) < 0)
            {
              n->recovered = false;
              n->counted   = false;
              return ret;
            }
        }
    }

  if (ret < 0)
    {
      unlink(temp);
    }

  return ret;
}

/* A save's file left by a restart, or by a rename that failed.  On NuttX
 * a rename removes the file it replaces first, so it may be a note's
 * only copy: it is put in place under a free name from its first line,
 * beside the old note when that is still there; with nothing in it, it
 * goes.  No save writes that file until this is done.
 */

static int notes_recover(FAR struct notes_s *n)
{
  struct notes_front_s fm;
  struct stat st;
  char temp[NOTES_PATH_MAX];
  char path[NOTES_PATH_MAX];
  char base[NOTES_BASE_MAX + 1];
  char name[NOTES_NAME_MAX + 1];
  ssize_t got;
  ssize_t i;
  int ret;
  int fd;

  notes_path(n, NOTES_TEMP, temp);
  fd = open(temp, O_RDONLY);
  if (fd < 0)
    {
      if (errno != ENOENT)
        {
          return -errno;
        }

      n->recovered = true;
      return OK;
    }

  got = fstat(fd, &st) < 0 ? -errno :
        notes_readn(fd, n->head, sizeof(n->head));
  close(fd);
  if (got < 0)
    {
      return got;                   /* Left as it is */
    }

  notes_front(n->head, got, (size_t)got < sizeof(n->head), &fm);
  i = fm.body;
  while (i < got && notes_space(n->head[i]))
    {
      i++;
    }

  if (i == got && got >= st.st_size)
    {
      unlink(temp);                 /* No text: nothing to lose */
      n->recovered = true;
      return OK;
    }

  notes_base(n->head + fm.body, got - fm.body, base, NOTES_BASE_MAX);
  ret = notes_pick(n, base, NULL, name);
  if (ret < 0)
    {
      return ret;
    }

  notes_path(n, name, path);
  if (rename(temp, path) < 0)
    {
      return -errno;
    }

  if (n->counted)
    {
      n->all++;
      n->bytes += st.st_size;
    }

  n->recovered = true;
  return OK;
}

static void notes_job_run(FAR void *arg)
{
  FAR struct notes_s *n = arg;
  FAR struct notes_job_s *job = &n->job;
  char saved[NOTES_NAME_MAX + 1];

  switch (job->op)
    {
      case NOTES_LIST:
        job->ret = notes_list(n);
        break;

      case NOTES_READ:
        job->ret = notes_read(n, job->name, job->text, job->size,
                              &job->len);
        break;

      case NOTES_SAVE:
        job->ret = notes_save(n, job->name[0] != '\0' ? job->name : NULL,
                              job->text, job->len, saved);
        if (job->ret == OK)
          {
            strlcpy(job->name, saved, sizeof(job->name));
          }
        break;

      case NOTES_PIN:
        job->ret = notes_pin(n, job->name, job->pinned);
        break;

      case NOTES_DELETE:
        job->ret = notes_delete(n, job->name);
        break;
    }
}

static void notes_job_done(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct notes_s *n = arg;

  n->busy = false;
  n->job.done(n, n->job.ret, n->job.arg);
}

static int notes_submit(FAR struct pnut_loop_s *loop,
                        FAR struct notes_s *n, uint8_t op,
                        FAR const char *name, notes_done_t done,
                        FAR void *arg)
{
  FAR struct notes_job_s *job = &n->job;
  int ret;

  if (n->busy)
    {
      return -EBUSY;
    }

  if (name != NULL && strlen(name) > NOTES_NAME_MAX)
    {
      return -EINVAL;
    }

  job->op   = op;
  job->done = done;
  job->arg  = arg;
  job->ret  = OK;
  strlcpy(job->name, name != NULL ? name : "", sizeof(job->name));

  ret = pnut_job_submit(loop, notes_job_run, notes_job_done, n);
  if (ret == OK)
    {
      n->busy = true;
    }

  return ret;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int notes_init(FAR struct notes_s *n, FAR const char *dir)
{
  if (dir == NULL)
    {
      dir = NOTES_DIR;
    }

  memset(n, 0, sizeof(*n));
  if (strlen(dir) > NOTES_DIR_MAX)
    {
      return -ENAMETOOLONG;
    }

  strlcpy(n->dir, dir, sizeof(n->dir));
  return OK;
}

int notes_list(FAR struct notes_s *n)
{
  notes_recover(n);                 /* Failed: listed all the same */
  return notes_scan(n, true);
}

int notes_read(FAR struct notes_s *n, FAR const char *name,
               FAR char *text, size_t size, FAR size_t *len)
{
  struct notes_front_s fm;
  struct stat st;
  size_t got;
  ssize_t ret;
  int fd;

  fd = notes_open(n, name, &got, &fm, &st);
  if (fd < 0)
    {
      return fd;
    }

  if ((size_t)st.st_size - fm.body >= size)
    {
      close(fd);
      return -EFBIG;
    }

  ret = lseek(fd, fm.body, SEEK_SET) < 0 ? -errno :
        notes_readn(fd, text, size - 1);
  close(fd);
  if (ret < 0)
    {
      return ret;
    }

  text[ret] = '\0';
  *len = ret;
  return OK;
}

int notes_save(FAR struct notes_s *n, FAR const char *name,
               FAR const char *text, size_t len, FAR char *saved)
{
  struct notes_front_s fm;
  struct stat st;
  char base[NOTES_BASE_MAX + 1];
  char file[NOTES_NAME_MAX + 1];
  char path[NOTES_PATH_MAX];
  uint32_t old = 0;
  uint32_t size;
  ssize_t front;
  size_t got;
  size_t i;
  int ret;
  int fd;

  if (len > NOTES_TEXT_MAX)
    {
      return -EFBIG;
    }

  i = 0;
  while (i < len && notes_space(text[i]))
    {
      i++;
    }

  if (i == len)
    {
      return -ENODATA;
    }

  if (!n->recovered && (ret = notes_recover(n)) < 0)
    {
      return ret;
    }

  if (!n->counted && (ret = notes_scan(n, false)) < 0)
    {
      return ret;
    }

  /* The old file's front matter, read into n->head */

  memset(&fm, 0, sizeof(fm));
  if (name != NULL)
    {
      fd = notes_open(n, name, &got, &fm, &st);
      if (fd < 0)
        {
          return fd;
        }

      close(fd);
      old = st.st_size;
    }
  else if (n->all >= NOTES_MAX)
    {
      return -ENOSPC;
    }

  front = notes_front_out(n, &fm, fm.pinned, notes_dashes(text, len), -1);
  if ((int64_t)n->bytes - old + front + len > NOTES_ALL_MAX)
    {
      return -ENOSPC;
    }

  notes_base(text, len, base, NOTES_BASE_MAX);
  ret = notes_pick(n, base, name, file);
  if (ret == OK && name == NULL)
    {
      ret = notes_mkdirs(n->dir);
    }

  if (ret == OK)
    {
      ret = notes_put(n, &fm, fm.pinned, notes_dashes(text, len), text,
                      len, -1, NULL, file, &size);
    }

  if (ret < 0)
    {
      return ret;
    }

  if (name != NULL && strcmp(name, file) != 0)
    {
      notes_path(n, name, path);
      unlink(path);
    }

  n->bytes = n->bytes - old + size;
  n->all  += name == NULL;
  strlcpy(saved, file, NOTES_NAME_MAX + 1);
  return OK;
}

int notes_pin(FAR struct notes_s *n, FAR const char *name, bool pinned)
{
  struct notes_front_s fm;
  struct stat st;
  uint32_t size;
  size_t got;
  int ret;
  int fd;

  if (!n->recovered && (ret = notes_recover(n)) < 0)
    {
      return ret;
    }

  fd = notes_open(n, name, &got, &fm, &st);
  if (fd < 0)
    {
      return fd;
    }

  if (fm.pinned == pinned)
    {
      close(fd);
      return OK;
    }

  ret = lseek(fd, fm.body, SEEK_SET) < 0 ? -errno :
        notes_put(n, &fm, pinned, notes_dashes(n->head + fm.body,
                                               got - fm.body),
                  NULL, 0, fd, &st, name, &size);
  close(fd);
  if (ret == OK && n->counted)
    {
      n->bytes = n->bytes - st.st_size + size;
    }

  return ret;
}

int notes_delete(FAR struct notes_s *n, FAR const char *name)
{
  char path[NOTES_PATH_MAX];
  struct stat st;

  if (!notes_valid(name))
    {
      return -EINVAL;
    }

  notes_path(n, name, path);
  if (stat(path, &st) < 0 || unlink(path) < 0)
    {
      return -errno;
    }

  if (n->counted)
    {
      n->bytes -= st.st_size;
      n->all--;
    }

  return OK;
}

int notes_start_list(FAR struct pnut_loop_s *loop, FAR struct notes_s *n,
                     notes_done_t done, FAR void *arg)
{
  return notes_submit(loop, n, NOTES_LIST, NULL, done, arg);
}

int notes_start_read(FAR struct pnut_loop_s *loop, FAR struct notes_s *n,
                     FAR const char *name, FAR char *text, size_t size,
                     notes_done_t done, FAR void *arg)
{
  if (n->busy)
    {
      return -EBUSY;
    }

  n->job.text = text;
  n->job.size = size;
  n->job.len  = 0;
  return notes_submit(loop, n, NOTES_READ, name, done, arg);
}

int notes_start_save(FAR struct pnut_loop_s *loop, FAR struct notes_s *n,
                     FAR const char *name, FAR const char *text,
                     size_t len, notes_done_t done, FAR void *arg)
{
  if (n->busy)
    {
      return -EBUSY;
    }

  n->job.text = (FAR char *)text;
  n->job.len  = len;
  return notes_submit(loop, n, NOTES_SAVE, name, done, arg);
}

int notes_start_pin(FAR struct pnut_loop_s *loop, FAR struct notes_s *n,
                    FAR const char *name, bool pinned, notes_done_t done,
                    FAR void *arg)
{
  if (n->busy)
    {
      return -EBUSY;
    }

  n->job.pinned = pinned;
  return notes_submit(loop, n, NOTES_PIN, name, done, arg);
}

int notes_start_delete(FAR struct pnut_loop_s *loop, FAR struct notes_s *n,
                       FAR const char *name, notes_done_t done,
                       FAR void *arg)
{
  return notes_submit(loop, n, NOTES_DELETE, name, done, arg);
}

int notes_find(FAR const struct notes_s *n, FAR const char *name)
{
  int i;

  for (i = 0; i < n->count; i++)
    {
      if (strcmp(n->entries[i].name, name) == 0)
        {
          return i;
        }
    }

  return -1;
}

void notes_title(FAR const char *text, size_t len, FAR char *title)
{
  notes_row_line(text, text + len, title);
}

void notes_base(FAR const char *text, size_t len, FAR char *base,
                size_t max)
{
  FAR const char *end = text + len;
  FAR const char *p;
  FAR const char *q;
  size_t out = 0;
  size_t n;
  size_t c;

  for (p = text; p < end && out == 0; p = notes_next_line(p, end))
    {
      n = notes_line_len(p, end);
      if (notes_markup(p, n))
        {
          continue;
        }

      q = p;
      while (q < p + n && (*q == '#' || *q == ' ' || *q == '\t' ||
                           *q == '.'))
        {
          q++;
        }

      while (q < p + n)
        {
          c = notes_char(q, p + n - q);
          if (out + (c == 0 ? 1 : c) > max)
            {
              break;
            }

          if (c == 0 || (c == 1 && ((uint8_t)*q < 0x20 || *q == 0x7f ||
                                    strchr("/\\:*?\"<>|", *q) != NULL)))
            {
              base[out++] = '-';
              q++;
              continue;
            }

          memcpy(base + out, q, c);
          out += c;
          q += c;
        }

      while (out > 0 && (base[out - 1] == ' ' || base[out - 1] == '.'))
        {
          out--;
        }
    }

  if (out == 0)
    {
      strlcpy(base, "Note", max + 1);
      return;
    }

  base[out] = '\0';
}
