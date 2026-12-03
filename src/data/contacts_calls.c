/****************************************************************************
 * pnut-os/src/data/contacts_calls.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The call history (RFC 0038): the calls of the last 90 days, by the
 * device's clock once Time has set it, 5000 at most.  A file for each
 * month, of records appended: a call, or a call of that month forgotten.
 * A month wholly older than 90 days goes whole; the calls inside the
 * oldest month left are passed over.  Memory holds the calls kept.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "contacts_calls.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CCALLS_DAY        86400
#define CCALLS_PAGE(out)  (sizeof((out)->calls) / sizeof((out)->calls[0]))
#define CCALLS_FRAME_MAX  (PNUT_CONTACTS_CALL_RECORD_SIZE + \
                           CSTORE_FRAME_EXTRA)

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: ccalls_month
 *
 * Description:
 *   The month a time falls in, YYYYMM, UTC; the first month of 1970 for
 *   a time before it.
 *
 ****************************************************************************/

static uint32_t ccalls_month(int64_t t)
{
  struct tm tm;
  time_t tt;

  if (t < 0)
    {
      return 197001;
    }

  tt = (time_t)t;
  if (gmtime_r(&tt, &tm) == NULL)
    {
      return 197001;
    }

  return (uint32_t)(tm.tm_year + 1900) * 100 + (uint32_t)(tm.tm_mon + 1);
}

/****************************************************************************
 * Name: ccalls_is_month
 ****************************************************************************/

static bool ccalls_is_month(FAR const char *name, FAR uint32_t *month)
{
  FAR char *end;
  unsigned long v;

  if (strlen(name) != 6)
    {
      return false;
    }

  v = strtoul(name, &end, 10);
  if (*end != '\0' || v < 197001 || v % 100 < 1 || v % 100 > 12)
    {
      return false;
    }

  *month = (uint32_t)v;
  return true;
}

/****************************************************************************
 * Name: ccalls_path
 ****************************************************************************/

static void ccalls_path(FAR char *path, size_t size, FAR const char *dir,
                        uint32_t month)
{
  snprintf(path, size, "%s/%06" PRIu32, dir, month);
}

/****************************************************************************
 * Name: ccalls_grow
 ****************************************************************************/

static int ccalls_grow(FAR struct ccalls_s *c, uint32_t n)
{
  FAR struct ccalls_entry_s *e;
  uint32_t cap;

  if (n <= c->cap)
    {
      return OK;
    }

  cap = c->cap > 0 ? c->cap : 32;
  while (cap < n)
    {
      cap *= 2;
    }

  e = realloc(c->calls, (size_t)cap * sizeof(*e));
  if (e == NULL)
    {
      return -ENOMEM;
    }

  c->calls = e;
  c->cap   = cap;
  return OK;
}

/****************************************************************************
 * Name: ccalls_index_of, ccalls_remove
 ****************************************************************************/

static int ccalls_index_of(FAR const struct ccalls_s *c, uint32_t id)
{
  uint32_t i;

  for (i = c->count; i > 0; i--)
    {
      if (c->calls[i - 1].id == id)
        {
          return (int)(i - 1);
        }
    }

  return -ENOENT;
}

static void ccalls_remove(FAR struct ccalls_s *c, uint32_t id)
{
  int i = ccalls_index_of(c, id);

  if (i >= 0)
    {
      memmove(&c->calls[i], &c->calls[i + 1],
              (c->count - (uint32_t)i - 1) * sizeof(c->calls[0]));
      c->count--;
    }
}

/****************************************************************************
 * Name: ccalls_trim
 *
 * Description:
 *   Calls older than the cutoff out of memory, and the oldest past the
 *   limit.
 *
 ****************************************************************************/

static void ccalls_trim(FAR struct ccalls_s *c, int64_t cutoff)
{
  uint32_t kept = 0;
  uint32_t i;

  for (i = 0; i < c->count; i++)
    {
      if (c->calls[i].began >= cutoff)
        {
          c->calls[kept++] = c->calls[i];
        }
    }

  c->count = kept;
  if (c->count > c->max)
    {
      memmove(c->calls, &c->calls[c->count - c->max],
              c->max * sizeof(c->calls[0]));
      c->count = c->max;
    }
}

/****************************************************************************
 * Name: ccalls_entry
 ****************************************************************************/

static void ccalls_entry(FAR const pnut_contacts_call_t *call,
                         FAR struct ccalls_entry_s *e)
{
  memset(e, 0, sizeof(*e));
  e->id        = call->id;
  e->contact   = call->contact;
  e->began     = call->began;
  e->seconds   = call->seconds;
  e->direction = (uint8_t)call->direction;
  e->result    = (uint8_t)call->result;
  strlcpy(e->number, call->number, sizeof(e->number));
}

static int ccalls_id_cmp(FAR const void *a, FAR const void *b)
{
  uint32_t ia = ((FAR const struct ccalls_entry_s *)a)->id;
  uint32_t ib = ((FAR const struct ccalls_entry_s *)b)->id;

  return ia < ib ? -1 : ia > ib;
}

/****************************************************************************
 * Name: ccalls_next_read, ccalls_next_write
 *
 * Description:
 *   The next id, written before months go, since the newest calls may be
 *   in them: no id is given twice, so that an id an app still shows never
 *   names another call.
 *
 ****************************************************************************/

static uint32_t ccalls_next_read(FAR const char *dir)
{
  char path[CSTORE_PATH_MAX];
  char line[32];
  uint32_t next;
  ssize_t n;
  int fd;

  snprintf(path, sizeof(path), "%s/" CCALLS_NEXT, dir);
  fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    {
      return 1;
    }

  n = read(fd, line, sizeof(line) - 1);
  close(fd);
  if (n <= 0)
    {
      return 1;
    }

  line[n] = '\0';
  if (sscanf(line, "pnut-calls 1 %" SCNu32, &next) != 1 || next == 0)
    {
      return 1;
    }

  return next;
}

static int ccalls_next_write(FAR const char *dir, uint32_t next)
{
  char path[CSTORE_PATH_MAX];
  char line[32];
  int len;

  snprintf(path, sizeof(path), "%s/" CCALLS_NEXT, dir);
  len = snprintf(line, sizeof(line), "pnut-calls 1 %" PRIu32 "\n", next);
  return cstore_write_file(path, (FAR const uint8_t *)line, (size_t)len);
}

/****************************************************************************
 * Name: ccalls_prune
 *
 * Description:
 *   Months removed: every one, or those before a month; the next id
 *   written first, when any goes.
 *
 ****************************************************************************/

static int ccalls_prune(FAR const char *dir, uint32_t next, bool all,
                        uint32_t before)
{
  char path[CSTORE_PATH_MAX];
  FAR struct dirent *de;
  bool written = false;
  uint32_t month;
  FAR DIR *d;
  int ret = OK;

  d = opendir(dir);
  if (d == NULL)
    {
      return -errno;
    }

  while ((de = readdir(d)) != NULL)
    {
      if (!ccalls_is_month(de->d_name, &month) ||
          (!all && month >= before))
        {
          continue;
        }

      if (!written)
        {
          ret = ccalls_next_write(dir, next);
          if (ret < 0)
            {
              break;
            }

          written = true;
        }

      ccalls_path(path, sizeof(path), dir, month);
      if (unlink(path) < 0 && errno != ENOENT)
        {
          ret = -errno;
        }
    }

  closedir(d);
  return ret;
}

/****************************************************************************
 * Name: ccalls_load_month
 *
 * Description:
 *   A month's records into memory; a record cut short or damaged ends the
 *   file, which is cut back to the records before it, so that what is
 *   appended after can be read.
 *
 ****************************************************************************/

static int ccalls_load_month(FAR struct ccalls_s *c, uint32_t month)
{
  pnut_contacts_call_record_t rec;
  char path[CSTORE_PATH_MAX];
  FAR uint8_t *data;
  size_t pos = 0;
  size_t len;
  int ret;
  int fd;

  ccalls_path(path, sizeof(path), c->dir, month);
  ret = cstore_read_file(path, &data, &len);
  if (ret < 0)
    {
      return ret == -ENOMEM ? ret : OK;
    }

  while (pos < len)
    {
      memset(&rec, 0, sizeof(rec));
      ret = cstore_unframe(PNUT_CONTACTS_CALL_RECORD_FIELDS,
                           PNUT_CONTACTS_CALL_RECORD_SIZE, data + pos,
                           len - pos, &rec);
      if (ret < 0)
        {
          break;
        }

      pos += (size_t)ret;
      ret = OK;
      if (rec.which_kind == PNUT_CONTACTS_CALL_RECORD_FORGET_TAG)
        {
          ccalls_remove(c, rec.kind.forget);
          continue;
        }

      if (rec.which_kind != PNUT_CONTACTS_CALL_RECORD_CALL_TAG ||
          rec.kind.call.id == 0)
        {
          c->bad++;
          continue;
        }

      if (ccalls_grow(c, c->count + 1) < 0)
        {
          ret = -ENOMEM;
          break;
        }

      ccalls_entry(&rec.kind.call, &c->calls[c->count++]);
      if (rec.kind.call.id >= c->next && rec.kind.call.id < UINT32_MAX)
        {
          c->next = rec.kind.call.id + 1;
        }
    }

  free(data);
  if (ret == -ENOMEM)
    {
      return ret;
    }

  if (pos < len)
    {
      c->bad++;
      fd = open(path, O_WRONLY | O_CLOEXEC);
      if (fd >= 0)
        {
          if (ftruncate(fd, (off_t)pos) == 0)
            {
              fsync(fd);
            }

          close(fd);
        }
    }

  return OK;
}

/****************************************************************************
 * Name: ccalls_month_cmp
 ****************************************************************************/

static int ccalls_month_cmp(FAR const void *a, FAR const void *b)
{
  uint32_t ma = *(FAR const uint32_t *)a;
  uint32_t mb = *(FAR const uint32_t *)b;

  return ma < mb ? -1 : ma > mb;
}

/****************************************************************************
 * Name: ccalls_wanted
 *
 * Description:
 *   Whether a page gives a call: not older than the cutoff, and every
 *   call, the hidden numbers', or the number's of a key.
 *
 ****************************************************************************/

static bool ccalls_wanted(FAR const struct ccalls_entry_s *e,
                          FAR const pnut_contacts_calls_request_t *in,
                          FAR const char *country, uint32_t key,
                          int64_t cutoff)
{
  uint32_t k;

  if (e->began < cutoff)
    {
      return false;
    }

  if (in->hidden)
    {
      return e->number[0] == '\0';
    }

  return in->number[0] == '\0' ||
         (cstore_key(e->number, country, &k) == OK && k == key);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int64_t ccalls_cutoff(int64_t now, bool clock_set)
{
  return clock_set ? now - (int64_t)CCALLS_DAYS * CCALLS_DAY : CCALLS_ALL;
}

void ccalls_init(FAR struct ccalls_s *c, FAR const char *dir, uint32_t max)
{
  memset(c, 0, sizeof(*c));
  snprintf(c->dir, sizeof(c->dir), "%s/" CCALLS_DIR, dir);
  c->max  = max;
  c->next = 1;
}

void ccalls_free(FAR struct ccalls_s *c)
{
  free(c->calls);
  c->calls = NULL;
  c->count = 0;
  c->cap   = 0;
}

void ccalls_move(FAR struct ccalls_s *to, FAR struct ccalls_s *from)
{
  ccalls_free(to);
  *to = *from;
  from->calls = NULL;
  from->count = 0;
  from->cap   = 0;
}

int ccalls_load(FAR struct ccalls_s *c, int64_t cutoff)
{
  FAR uint32_t *months = NULL;
  FAR struct dirent *de;
  FAR uint32_t *more;
  uint32_t before;
  uint32_t month;
  uint32_t n = 0;
  uint32_t cap = 0;
  uint32_t next;
  uint32_t i;
  FAR DIR *d;
  int ret = OK;

  if (mkdir(c->dir, 0700) < 0 && errno != EEXIST)
    {
      return -errno;
    }

  d = opendir(c->dir);
  if (d == NULL)
    {
      return -errno;
    }

  while ((de = readdir(d)) != NULL)
    {
      if (!ccalls_is_month(de->d_name, &month))
        {
          continue;
        }

      if (n == cap)
        {
          cap  = cap > 0 ? cap * 2 : 8;
          more = realloc(months, cap * sizeof(*months));
          if (more == NULL)
            {
              ret = -ENOMEM;
              break;
            }

          months = more;
        }

      months[n++] = month;
    }

  closedir(d);
  if (ret < 0)
    {
      free(months);
      return ret;
    }

  if (n > 1)
    {
      qsort(months, n, sizeof(*months), ccalls_month_cmp);
    }

  /* The oldest first, so that a call is in memory before a record that
   * forgets it, which is in the same month's file, after it
   */

  next    = ccalls_next_read(c->dir);
  c->next = 1;
  before  = cutoff == CCALLS_ALL ? 0 : ccalls_month(cutoff);
  for (i = 0; i < n && ret == OK; i++)
    {
      if (months[i] >= before)
        {
          ret = ccalls_load_month(c, months[i]);
        }
    }

  free(months);
  if (ret < 0)
    {
      return ret;
    }

  if (next > c->next)
    {
      c->next = next;
    }

  if (c->count > 1)
    {
      qsort(c->calls, c->count, sizeof(c->calls[0]), ccalls_id_cmp);
    }

  ccalls_trim(c, cutoff);
  if (before > 0)
    {
      ccalls_prune(c->dir, c->next, false, before);
    }

  return OK;
}

FAR const struct ccalls_entry_s *ccalls_find(FAR const struct ccalls_s *c,
                                             uint32_t id)
{
  int i = ccalls_index_of(c, id);

  return i >= 0 ? &c->calls[i] : NULL;
}

int ccalls_page(FAR const struct ccalls_s *c,
                FAR const pnut_contacts_calls_request_t *in,
                FAR const char *country, int64_t cutoff,
                FAR pnut_contacts_calls_t *out)
{
  FAR const struct ccalls_entry_s *e;
  FAR pnut_contacts_call_t *call;
  uint32_t i = c->count;
  uint32_t key = 0;

  memset(out, 0, sizeof(*out));
  if (in->number[0] != '\0' &&
      (in->hidden || cstore_key(in->number, country, &key) < 0))
    {
      return -EINVAL;
    }

  if (in->after != 0)
    {
      while (i > 0 && c->calls[i - 1].id >= in->after)
        {
          i--;
        }
    }

  for (; i > 0 && out->calls_count < CCALLS_PAGE(out); i--)
    {
      e = &c->calls[i - 1];
      if (!ccalls_wanted(e, in, country, key, cutoff))
        {
          continue;
        }

      call = &out->calls[out->calls_count++];
      call->id        = e->id;
      call->contact   = e->contact;
      call->began     = e->began;
      call->seconds   = e->seconds;
      call->direction = (pnut_contacts_call_direction_t)e->direction;
      call->result    = (pnut_contacts_call_result_t)e->result;
      strlcpy(call->number, e->number, sizeof(call->number));
    }

  for (; i > 0 && !out->more; i--)
    {
      out->more = ccalls_wanted(&c->calls[i - 1], in, country, key,
                                cutoff);
    }

  return OK;
}

int ccalls_plan_call(FAR struct ccalls_s *c,
                     FAR const pnut_contacts_call_t *call, int64_t cutoff,
                     FAR struct ccalls_add_s *add)
{
  if (c->next == UINT32_MAX)
    {
      return -ENOSPC;
    }

  /* Room in memory now, so that the commit cannot fail */

  if (ccalls_grow(c, c->count + 1) < 0)
    {
      return -ENOMEM;
    }

  memset(add, 0, sizeof(*add));
  strlcpy(add->dir, c->dir, sizeof(add->dir));
  add->rec.which_kind      = PNUT_CONTACTS_CALL_RECORD_CALL_TAG;
  add->rec.kind.call       = *call;
  add->rec.kind.call.id    = c->next++;
  add->rec.kind.call.name[0] = '\0';
  add->month  = ccalls_month(call->began);
  add->next   = c->next;
  add->cutoff = cutoff;
  return OK;
}

void ccalls_add_run(FAR struct ccalls_add_s *add)
{
  uint8_t buf[CCALLS_FRAME_MAX];
  char path[CSTORE_PATH_MAX];
  size_t done = 0;
  ssize_t n;
  int len;
  int ret = OK;
  int fd;

  /* Months wholly older than 90 days first, best effort */

  if (add->cutoff != CCALLS_ALL)
    {
      ccalls_prune(add->dir, add->next, false, ccalls_month(add->cutoff));
    }

  len = cstore_frame(PNUT_CONTACTS_CALL_RECORD_FIELDS, &add->rec, buf,
                     sizeof(buf));
  if (len < 0)
    {
      add->ret = len;
      return;
    }

  ccalls_path(path, sizeof(path), add->dir, add->month);
  fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
  if (fd < 0)
    {
      add->ret = -errno;
      return;
    }

  while (done < (size_t)len && ret == OK)
    {
      n = write(fd, buf + done, (size_t)len - done);
      if (n > 0)
        {
          done += (size_t)n;
        }
      else if (n < 0 && errno != EINTR)
        {
          ret = -errno;
        }
      else if (n == 0)
        {
          ret = -EIO;
        }
    }

  if (ret == OK && fsync(fd) < 0)
    {
      ret = -errno;
    }

  close(fd);
  add->ret = ret;
}

void ccalls_call_commit(FAR struct ccalls_s *c,
                        FAR const struct ccalls_add_s *add)
{
  ccalls_entry(&add->rec.kind.call, &c->calls[c->count++]);
  ccalls_trim(c, add->cutoff);
}

int ccalls_plan_forget(FAR struct ccalls_s *c, uint32_t id,
                       FAR struct ccalls_add_s *add)
{
  FAR const struct ccalls_entry_s *e = ccalls_find(c, id);

  if (id == 0 || e == NULL)
    {
      return -ENOENT;
    }

  memset(add, 0, sizeof(*add));
  strlcpy(add->dir, c->dir, sizeof(add->dir));
  add->rec.which_kind  = PNUT_CONTACTS_CALL_RECORD_FORGET_TAG;
  add->rec.kind.forget = id;
  add->month  = ccalls_month(e->began);
  add->next   = c->next;
  add->cutoff = CCALLS_ALL;
  return OK;
}

void ccalls_forget_commit(FAR struct ccalls_s *c, uint32_t id)
{
  ccalls_remove(c, id);
}

void ccalls_plan_clear(FAR struct ccalls_s *c, bool all, int64_t cutoff,
                       FAR struct ccalls_clear_s *clear)
{
  memset(clear, 0, sizeof(*clear));
  strlcpy(clear->dir, c->dir, sizeof(clear->dir));
  clear->next   = c->next;
  clear->all    = all;
  clear->cutoff = cutoff;
}

void ccalls_clear_run(FAR struct ccalls_clear_s *clear)
{
  if (!clear->all && clear->cutoff == CCALLS_ALL)
    {
      clear->ret = OK;
      return;
    }

  clear->ret = ccalls_prune(clear->dir, clear->next, clear->all,
                            clear->all ? 0 : ccalls_month(clear->cutoff));
}

void ccalls_clear_commit(FAR struct ccalls_s *c,
                         FAR const struct ccalls_clear_s *clear)
{
  if (clear->all)
    {
      c->count = 0;
    }
  else
    {
      ccalls_trim(c, clear->cutoff);
    }
}
