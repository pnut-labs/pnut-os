/****************************************************************************
 * pnut-os/src/system/notifs_store.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Notifications' store (RFC 0020): the notifications posted, each in a
 * file of its own, so that they live through a restart; the history of
 * the dismissed ones, its records appended to one file and compacted now
 * and then; the next ids, reserved on flash a few at a time.  Files are
 * written beside and renamed over; one that does not decode is passed
 * over.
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
#include <unistd.h>
#include <sys/stat.h>

#include <pb_decode.h>
#include <pb_encode.h>

#include "notifs_store.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A history record: the time dismissed (8 bytes, little-endian), the
 * line's length (2 bytes), the line encoded
 */

#define NOTIFS_SILENT        PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_SILENT
#define NOTIFS_QUIET         PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_QUIET

/* The files a write may fail for (notifs_store_s's failing) */

#define NOTIFS_FILE_NOW      0x01
#define NOTIFS_FILE_NEXT     0x02
#define NOTIFS_FILE_HISTORY  0x04

#define NOTIFS_RECORD_HEAD   10
#define NOTIFS_RECORD_MAX    (NOTIFS_RECORD_HEAD + \
                              PNUT_NOTIFICATION_LINE_SIZE)

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void notifs_path(FAR const struct notifs_store_s *s,
                        FAR const char *name, FAR char *path, size_t size)
{
  snprintf(path, size, "%s/%s", s->dir, name);
}

static void notifs_now_path(FAR const struct notifs_store_s *s, uint32_t id,
                            FAR char *path, size_t size)
{
  snprintf(path, size, "%s/now/%lu.pb", s->dir, (unsigned long)id);
}

/* A whole file written beside path and renamed over it */

static int notifs_write(FAR const char *path, FAR const uint8_t *data,
                        size_t len)
{
  char temp[128];
  ssize_t n;
  size_t done = 0;
  int ret = OK;
  int fd;

  snprintf(temp, sizeof(temp), "%s.new", path);
  fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0)
    {
      return -errno;
    }

  while (done < len && ret == OK)
    {
      n = write(fd, data + done, len - done);
      if (n < 0 && errno == EINTR)
        {
          continue;
        }

      if (n <= 0)
        {
          ret = n < 0 ? -errno : -EIO;
          break;
        }

      done += (size_t)n;
    }

  if (ret == OK && fsync(fd) < 0)
    {
      ret = -errno;
    }

  close(fd);
  if (ret == OK && rename(temp, path) < 0)
    {
      ret = -errno;
    }

  if (ret < 0)
    {
      unlink(temp);
    }

  return ret;
}

/* A write's outcome kept: a file's failure is told (notifs_failure) once
 * while its writes fail, again only after one of them was written; one
 * failure waiting to be told at a time (the first of a call)
 */

static void notifs_wrote(FAR struct notifs_store_s *s, uint8_t file,
                         int ret)
{
  if (ret >= 0)
    {
      s->failing &= ~file;
      return;
    }

  if ((s->failing & file) == 0 && s->failed == 0)
    {
      s->failed = ret;
    }

  s->failing |= file;
}

/* A file whole into a buffer of at most max bytes: its length, or a
 * negated errno (-EFBIG: longer)
 */

static ssize_t notifs_read(FAR const char *path, FAR uint8_t *buf,
                           size_t max)
{
  ssize_t n;
  size_t done = 0;
  int fd;

  fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    {
      return -errno;
    }

  for (; ; )
    {
      n = read(fd, buf + done, max - done);
      if (n < 0 && errno == EINTR)
        {
          continue;
        }

      if (n <= 0)
        {
          break;
        }

      done += (size_t)n;
      if (done == max)
        {
          uint8_t extra;

          n = read(fd, &extra, 1);
          close(fd);
          return n > 0 ? -EFBIG : (ssize_t)done;
        }
    }

  close(fd);
  return n < 0 ? -errno : (ssize_t)done;
}

/* The ids: below s->reserved may be given; past it, reserved anew.  When
 * the reservation cannot be written, given from memory meanwhile, and
 * reserved again at the next: one given so is never on flash unless its
 * notification's file is, which a restart reads past.
 */

static void notifs_reserve(FAR struct notifs_store_s *s)
{
  char path[96];
  uint8_t data[4];
  uint32_t upto = s->next + NOTIFS_IDS_AHEAD;
  int ret;

  data[0] = (uint8_t)upto;
  data[1] = (uint8_t)(upto >> 8);
  data[2] = (uint8_t)(upto >> 16);
  data[3] = (uint8_t)(upto >> 24);
  notifs_path(s, "next", path, sizeof(path));
  ret = notifs_write(path, data, sizeof(data));
  notifs_wrote(s, NOTIFS_FILE_NEXT, ret);
  if (ret == OK)
    {
      s->reserved = upto;
    }
}

static uint32_t notifs_new_id(FAR struct notifs_store_s *s)
{
  if (s->next >= s->reserved)
    {
      notifs_reserve(s);
    }

  return s->next++;
}

/* A notification's file */

static int notifs_save_now(FAR struct notifs_store_s *s,
                           FAR const pnut_notification_t *n)
{
  FAR uint8_t *buf = malloc(PNUT_NOTIFICATION_SIZE);
  pb_ostream_t stream;
  char path[96];
  int ret;

  if (buf == NULL)
    {
      return -ENOMEM;
    }

  stream = pb_ostream_from_buffer(buf, PNUT_NOTIFICATION_SIZE);
  ret    = pb_encode(&stream, PNUT_NOTIFICATION_FIELDS, n) ? OK : -EINVAL;
  if (ret == OK)
    {
      notifs_now_path(s, n->id, path, sizeof(path));
      ret = notifs_write(path, buf, stream.bytes_written);
    }

  free(buf);
  return ret;
}

static void notifs_remove_now(FAR struct notifs_store_s *s, uint32_t id)
{
  char path[96];

  notifs_now_path(s, id, path, sizeof(path));
  unlink(path);
}

/* A history record into buf: its length, or 0 */

static size_t notifs_record(FAR const struct notifs_kept_s *k,
                            FAR uint8_t *buf)
{
  pb_ostream_t stream = pb_ostream_from_buffer(buf + NOTIFS_RECORD_HEAD,
                                               PNUT_NOTIFICATION_LINE_SIZE);
  uint64_t t = (uint64_t)k->dismissed;
  int i;

  if (!pb_encode(&stream, PNUT_NOTIFICATION_LINE_FIELDS, &k->line))
    {
      return 0;
    }

  for (i = 0; i < 8; i++)
    {
      buf[i] = (uint8_t)(t >> (8 * i));
    }

  buf[8] = (uint8_t)stream.bytes_written;
  buf[9] = (uint8_t)(stream.bytes_written >> 8);
  return NOTIFS_RECORD_HEAD + stream.bytes_written;
}

/* The history's file anew, from what is kept.  One that cannot be
 * written leaves the file behind what is kept (stale): the next history
 * write writes it whole.
 */

static void notifs_save_history(FAR struct notifs_store_s *s)
{
  FAR uint8_t *data;
  char path[96];
  size_t len = 0;
  int ret = -ENOMEM;
  int i;

  notifs_path(s, "history", path, sizeof(path));
  data = malloc((size_t)NOTIFS_HISTORY_MAX * NOTIFS_RECORD_MAX + 1);
  if (data != NULL)
    {
      for (i = 0; i < s->nhistory; i++)
        {
          len += notifs_record(&s->history[i], data + len);
        }

      ret = notifs_write(path, data, len);
      free(data);
    }

  notifs_wrote(s, NOTIFS_FILE_HISTORY, ret);
  s->history_stale = ret < 0;
  if (ret == OK)
    {
      s->history_records = s->nhistory;
    }
}

/* One record appended to the history's file; the file written whole
 * instead when it is stale or holds NOTIFS_HISTORY_FILE (compacted)
 */

static void notifs_append_history(FAR struct notifs_store_s *s,
                                  FAR const struct notifs_kept_s *k)
{
  uint8_t buf[NOTIFS_RECORD_MAX];
  char path[96];
  size_t len;
  int ret = OK;
  int fd;

  if (s->history_stale || s->history_records + 1 >= NOTIFS_HISTORY_FILE)
    {
      notifs_save_history(s);
      return;
    }

  len = notifs_record(k, buf);
  notifs_path(s, "history", path, sizeof(path));
  fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
  if (fd < 0)
    {
      ret = -errno;
    }
  else
    {
      if (len == 0 || write(fd, buf, len) != (ssize_t)len)
        {
          ret = -EIO;
        }
      else if (fsync(fd) < 0)
        {
          ret = -errno;
        }

      close(fd);
    }

  /* One that did not go whole leaves the file behind what is kept */

  notifs_wrote(s, NOTIFS_FILE_HISTORY, ret);
  if (ret == OK)
    {
      s->history_records++;
    }
  else
    {
      s->history_stale = true;
    }
}

/* A notification into the history, the oldest going past its limit */

static void notifs_keep(FAR struct notifs_store_s *s,
                        FAR const pnut_notification_t *n, int64_t now)
{
  FAR struct notifs_kept_s *k;

  if (s->nhistory == NOTIFS_HISTORY_MAX)
    {
      memmove(&s->history[0], &s->history[1],
              (NOTIFS_HISTORY_MAX - 1) * sizeof(s->history[0]));
      s->nhistory--;
    }

  k = &s->history[s->nhistory++];
  notifs_line(n, &k->line);
  k->dismissed = now;
  notifs_append_history(s, k);
}

/* The posted one at i goes: to the history if keep */

static void notifs_drop(FAR struct notifs_store_s *s, int i, bool keep,
                        int64_t now)
{
  if (keep)
    {
      notifs_keep(s, &s->now[i], now);
    }

  notifs_remove_now(s, s->now[i].id);
  memmove(&s->now[i], &s->now[i + 1],
          (s->nnow - i - 1) * sizeof(s->now[0]));
  s->nnow--;
}

/* The oldest posted that is not ongoing, of a level (-1: any); or -1 */

static int notifs_oldest(FAR struct notifs_store_s *s, int level)
{
  int i;

  for (i = 0; i < s->nnow; i++)
    {
      if (!s->now[i].ongoing &&
          (level < 0 || (int)s->now[i].level == level))
        {
          return i;
        }
    }

  return -1;
}

/* The one to give up for room, never an ongoing one: the oldest Silent,
 * else Quiet, else the oldest; or -1
 */

static int notifs_victim(FAR struct notifs_store_s *s)
{
  int i = notifs_oldest(s, NOTIFS_SILENT);

  if (i < 0)
    {
      i = notifs_oldest(s, NOTIFS_QUIET);
    }

  return i >= 0 ? i : notifs_oldest(s, -1);
}

/* The posted one of the same app, channel and non-empty group, or -1 */

static int notifs_same(FAR struct notifs_store_s *s,
                       FAR const pnut_notification_t *n)
{
  int i;

  for (i = 0; n->group[0] != '\0' && i < s->nnow; i++)
    {
      if (strcmp(s->now[i].app, n->app) == 0 &&
          strcmp(s->now[i].channel, n->channel) == 0 &&
          strcmp(s->now[i].group, n->group) == 0)
        {
          return i;
        }
    }

  return -1;
}

/* An app's posted ones: how many, and the place of the oldest that is
 * not ongoing (-1: none)
 */

static int notifs_of_app(FAR struct notifs_store_s *s, FAR const char *app,
                         FAR int *oldest)
{
  int count = 0;
  int i;

  *oldest = -1;
  for (i = s->nnow - 1; i >= 0; i--)
    {
      if (strcmp(s->now[i].app, app) == 0)
        {
          if (!s->now[i].ongoing)
            {
              *oldest = i;
            }

          count++;
        }
    }

  return count;
}

/* A text whose last character was cut (a poster cutting at a byte): the
 * part of it left goes, so that the text ends on a whole character
 */

static void notifs_whole(FAR char *text, size_t size)
{
  size_t len = strnlen(text, size - 1);
  size_t i = len;
  size_t need;
  uint8_t lead;

  text[len] = '\0';
  while (i > 0 && len - i < 3 && ((uint8_t)text[i - 1] & 0xc0) == 0x80)
    {
      i--;
    }

  if (i == 0)
    {
      return;
    }

  lead = (uint8_t)text[i - 1];
  need = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : lead >= 0xc0 ? 2 : 1;
  if (len - (i - 1) < need)
    {
      text[i - 1] = '\0';
    }
}

static int notifs_by_time(FAR const void *a, FAR const void *b)
{
  FAR const pnut_notification_t *x = a;
  FAR const pnut_notification_t *y = b;

  if (x->time != y->time)
    {
      return x->time < y->time ? -1 : 1;
    }

  return x->id < y->id ? -1 : (x->id > y->id ? 1 : 0);
}

/* Where one of time and id goes among the posted, oldest first, as a
 * reload orders them (notifs_by_time)
 */

static int notifs_place(FAR struct notifs_store_s *s, int64_t time,
                        uint32_t id)
{
  int i;

  for (i = s->nnow; i > 0; i--)
    {
      if (s->now[i - 1].time < time ||
          (s->now[i - 1].time == time && s->now[i - 1].id < id))
        {
          break;
        }
    }

  return i;
}

/* The notifications posted, back from their files, oldest first */

static void notifs_load_now(FAR struct notifs_store_s *s)
{
  FAR uint8_t *buf = malloc(PNUT_NOTIFICATION_SIZE);
  FAR struct dirent *e;
  pb_istream_t stream;
  FAR char *end;
  char path[96];
  unsigned long id;
  ssize_t len;
  FAR DIR *d;

  if (buf == NULL)
    {
      return;
    }

  notifs_path(s, "now", path, sizeof(path));
  d = opendir(path);
  while (d != NULL && (e = readdir(d)) != NULL && s->nnow < NOTIFS_NOW_MAX)
    {
      id = strtoul(e->d_name, &end, 10);
      if (id == 0 || strcmp(end, ".pb") != 0)
        {
          continue;
        }

      notifs_now_path(s, (uint32_t)id, path, sizeof(path));
      len = notifs_read(path, buf, PNUT_NOTIFICATION_SIZE);
      if (len < 0)
        {
          continue;
        }

      memset(&s->now[s->nnow], 0, sizeof(s->now[0]));
      stream = pb_istream_from_buffer(buf, (size_t)len);
      if (!pb_decode(&stream, PNUT_NOTIFICATION_FIELDS, &s->now[s->nnow]) ||
          s->now[s->nnow].id != (uint32_t)id)
        {
          continue;               /* Damaged: passed over */
        }

      if ((uint32_t)id >= s->next)
        {
          s->next = (uint32_t)id + 1;
        }

      s->nnow++;
    }

  if (d != NULL)
    {
      closedir(d);
    }

  free(buf);
  qsort(s->now, s->nnow, sizeof(s->now[0]), notifs_by_time);
}

/* The history, back from its file: what decodes, up to the first record
 * that does not; the newest NOTIFS_HISTORY_MAX
 */

static void notifs_load_history(FAR struct notifs_store_s *s)
{
  FAR struct notifs_kept_s *k;
  FAR uint8_t *data;
  pb_istream_t stream;
  struct stat st;
  char path[96];
  uint64_t t;
  size_t pos = 0;
  size_t len;
  ssize_t n;
  bool damaged = false;
  int i;

  notifs_path(s, "history", path, sizeof(path));
  if (stat(path, &st) < 0 || st.st_size <= 0)
    {
      return;
    }

  data = malloc((size_t)st.st_size);
  if (data == NULL)
    {
      return;
    }

  n = notifs_read(path, data, (size_t)st.st_size);
  while (n > 0 && pos + NOTIFS_RECORD_HEAD <= (size_t)n)
    {
      len = data[pos + 8] | ((size_t)data[pos + 9] << 8);
      if (len > PNUT_NOTIFICATION_LINE_SIZE ||
          pos + NOTIFS_RECORD_HEAD + len > (size_t)n)
        {
          damaged = true;
          break;
        }

      if (s->nhistory == NOTIFS_HISTORY_MAX)
        {
          memmove(&s->history[0], &s->history[1],
                  (NOTIFS_HISTORY_MAX - 1) * sizeof(s->history[0]));
          s->nhistory--;
        }

      k = &s->history[s->nhistory];
      memset(k, 0, sizeof(*k));
      stream = pb_istream_from_buffer(data + pos + NOTIFS_RECORD_HEAD, len);
      if (!pb_decode(&stream, PNUT_NOTIFICATION_LINE_FIELDS, &k->line))
        {
          damaged = true;
          break;
        }

      for (t = 0, i = 7; i >= 0; i--)
        {
          t = (t << 8) | data[pos + i];
        }

      k->dismissed = (int64_t)t;
      if (k->line.id >= s->next)
        {
          s->next = k->line.id + 1;
        }

      s->nhistory++;
      s->history_records++;
      pos += NOTIFS_RECORD_HEAD + len;
    }

  free(data);

  /* A damaged end, or too many records: the file anew from what was
   * read
   */

  if (damaged || n < 0 || pos != (size_t)n ||
      s->history_records > s->nhistory)
    {
      notifs_save_history(s);
    }
}

static void notifs_load_next(FAR struct notifs_store_s *s)
{
  uint8_t data[4];
  char path[96];
  uint32_t upto;

  notifs_path(s, "next", path, sizeof(path));
  if (notifs_read(path, data, sizeof(data)) == sizeof(data))
    {
      upto = data[0] | ((uint32_t)data[1] << 8) |
             ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
      if (upto > s->next)
        {
          s->next = upto;         /* The reserved ones are passed over */
        }
    }

  if (s->next == 0)
    {
      s->next = 1;
    }

  s->reserved = s->next;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int notifs_open(FAR struct notifs_store_s *s, FAR const char *dir)
{
  char path[96];

  memset(s, 0, sizeof(*s));
  strlcpy(s->dir, dir, sizeof(s->dir));
  s->now     = calloc(NOTIFS_NOW_MAX, sizeof(s->now[0]));
  s->history = calloc(NOTIFS_HISTORY_MAX, sizeof(s->history[0]));
  if (s->now == NULL || s->history == NULL)
    {
      notifs_close(s);
      return -ENOMEM;
    }

  mkdir(dir, 0700);
  notifs_path(s, "now", path, sizeof(path));
  mkdir(path, 0700);

  notifs_load_now(s);
  notifs_load_history(s);
  notifs_load_next(s);
  return OK;
}

void notifs_close(FAR struct notifs_store_s *s)
{
  free(s->now);
  free(s->history);
  s->now     = NULL;
  s->history = NULL;
  s->nnow    = 0;
}

int notifs_post(FAR struct notifs_store_s *s,
                FAR const pnut_notification_t *n,
                pnut_notification_level_t level, int64_t now, bool quiet,
                FAR uint32_t *id)
{
  FAR pnut_notification_t *slot;
  bool carried = quiet && n->time > 0;
  uint32_t kept = 0;
  int64_t time = now;
  int place = -1;
  int victim;
  int oldest;
  int i;

  /* A quiet post may carry when what it tells happened (Messages'
   * re-post: its conversation's newest message's time), never later than
   * now
   */

  if (carried)
    {
      time = n->time < now ? n->time : now;
    }

  /* One of the same app, channel and group: replaced, its id kept (no
   * copy on the stack: a notification is about 2 KB).  Quietly, it keeps
   * its level (what still holds, told again), and its time and place
   * unless it carries a time; else it becomes the newest.
   */

  i = notifs_same(s, n);
  if (i >= 0)
    {
      kept = s->now[i].id;
      if (quiet)
        {
          level = s->now[i].level;
          if (!carried)
            {
              time  = s->now[i].time;
              place = i;
            }
        }

      memmove(&s->now[i], &s->now[i + 1],
              (s->nnow - i - 1) * sizeof(s->now[0]));
      s->nnow--;
    }
  else
    {
      /* Room, ongoing ones spared: the app's own oldest past its share,
       * else the oldest Silent, Quiet or any past the whole; none, and the
       * post is refused before an id is taken
       */

      victim = notifs_of_app(s, n->app, &oldest) >= NOTIFS_APP_MAX ?
               oldest : s->nnow == NOTIFS_NOW_MAX ? notifs_victim(s) :
               NOTIFS_NOW_MAX;
      if (victim < 0)
        {
          return -ENOSPC;
        }

      kept = notifs_new_id(s);
      if (victim < NOTIFS_NOW_MAX)
        {
          notifs_drop(s, victim, true, now);
        }
    }

  /* Its place: one carrying its time among the others by it, as a reload
   * places them; a quiet replacement its own; else the newest
   */

  if (carried)
    {
      place = notifs_place(s, time, kept);
    }
  else if (place < 0)
    {
      place = s->nnow;
    }

  memmove(&s->now[place + 1], &s->now[place],
          (s->nnow - place) * sizeof(s->now[0]));
  s->nnow++;

  slot        = &s->now[place];
  *slot       = *n;
  slot->id    = kept;
  slot->time  = time;
  slot->level = level;
  notifs_whole(slot->title, sizeof(slot->title));
  notifs_whole(slot->text, sizeof(slot->text));
  notifs_whole(slot->public_text, sizeof(slot->public_text));
  notifs_whole(slot->lead, sizeof(slot->lead));
  *id = kept;

  /* Its file not written: posted for this run all the same, the failure
   * told
   */

  notifs_wrote(s, NOTIFS_FILE_NOW, notifs_save_now(s, slot));
  return OK;
}

int notifs_failure(FAR struct notifs_store_s *s)
{
  int ret = s->failed;

  s->failed = 0;
  return ret;
}

FAR const pnut_notification_t *notifs_find(FAR struct notifs_store_s *s,
                                           uint32_t id)
{
  int i;

  for (i = 0; i < s->nnow; i++)
    {
      if (s->now[i].id == id)
        {
          return &s->now[i];
        }
    }

  return NULL;
}

int notifs_cancel(FAR struct notifs_store_s *s, FAR const char *app,
                  uint32_t id, FAR const char *group, bool forget)
{
  FAR const pnut_notification_line_t *l;
  int gone = 0;
  int keep = 0;
  int i = 0;

  while (i < s->nnow)
    {
      if (strcmp(s->now[i].app, app) == 0 &&
          (id != 0 ? s->now[i].id == id :
           group[0] != '\0' && strcmp(s->now[i].group, group) == 0))
        {
          notifs_drop(s, i, false, 0);
          gone++;
          continue;
        }

      i++;
    }

  /* A group taken back for good: its lines in the history go too, the
   * file written anew only when one went
   */

  if (!forget || id != 0 || group[0] == '\0')
    {
      return gone;
    }

  for (i = 0; i < s->nhistory; i++)
    {
      l = &s->history[i].line;
      if (strcmp(l->app, app) != 0 || strcmp(l->group, group) != 0)
        {
          s->history[keep++] = s->history[i];
        }
    }

  if (keep != s->nhistory)
    {
      s->nhistory = keep;
      notifs_save_history(s);
    }

  return gone;
}

int notifs_forget(FAR struct notifs_store_s *s, FAR const char *app)
{
  int gone = 0;
  int i = 0;

  while (i < s->nnow)
    {
      if (strcmp(s->now[i].app, app) == 0)
        {
          notifs_drop(s, i, false, 0);
          gone++;
          continue;
        }

      i++;
    }

  return gone;
}

bool notifs_dismiss(FAR struct notifs_store_s *s, uint32_t id,
                    int64_t now)
{
  int i;

  for (i = 0; i < s->nnow; i++)
    {
      if (s->now[i].id == id)
        {
          if (s->now[i].ongoing)
            {
              return false;
            }

          notifs_drop(s, i, true, now);
          return true;
        }
    }

  return false;
}

void notifs_clear(FAR struct notifs_store_s *s, int64_t now)
{
  int i = 0;

  while (i < s->nnow)
    {
      if (s->now[i].ongoing)
        {
          i++;
          continue;
        }

      notifs_drop(s, i, true, now);
    }
}

void notifs_clear_history(FAR struct notifs_store_s *s)
{
  s->nhistory = 0;
  notifs_save_history(s);
}

void notifs_expire(FAR struct notifs_store_s *s, int64_t now,
                   bool clock_set)
{
  int keep = 0;
  int i;

  if (!clock_set)
    {
      return;
    }

  for (i = 0; i < s->nhistory; i++)
    {
      if (s->history[i].dismissed < NOTIFS_TIME_KNOWN ||
          now - s->history[i].dismissed <= NOTIFS_HISTORY_SECS)
        {
          s->history[keep++] = s->history[i];
        }
    }

  if (keep != s->nhistory)
    {
      s->nhistory = keep;
      notifs_save_history(s);
    }
}

void notifs_line(FAR const pnut_notification_t *n,
                 FAR pnut_notification_line_t *line)
{
  memset(line, 0, sizeof(*line));
  line->id = n->id;
  strlcpy(line->app, n->app, sizeof(line->app));
  strlcpy(line->channel, n->channel, sizeof(line->channel));
  notifs_cut(line->title, n->title, sizeof(line->title));
  notifs_cut(line->text, n->private ? n->public_text : n->text,
             sizeof(line->text));
  line->private = n->private;
  strlcpy(line->lead, n->lead, sizeof(line->lead));
  strlcpy(line->extra, n->extra.label, sizeof(line->extra));
  line->ongoing = n->ongoing;
  line->time    = n->time;
  line->level   = n->level;
  strlcpy(line->group, n->group, sizeof(line->group));
}

size_t notifs_cut(FAR char *dst, FAR const char *src, size_t size)
{
  size_t len = strnlen(src, size);

  if (len >= size)
    {
      /* Back to the start of the character the cut falls in */

      len = size - 1;
      while (len > 0 && ((uint8_t)src[len] & 0xc0) == 0x80)
        {
          len--;
        }
    }

  memcpy(dst, src, len);
  dst[len] = '\0';
  return len;
}

pnut_notification_level_t notifs_level(pnut_notification_level_t channel,
                                       pnut_notification_answer_t answer,
                                       bool dnd)
{
  if (dnd)
    {
      return NOTIFS_SILENT;
    }

  if (answer == PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_QUIETLY &&
      channel > NOTIFS_QUIET)
    {
      return NOTIFS_QUIET;
    }

  return channel;
}
