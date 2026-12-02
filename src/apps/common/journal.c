/****************************************************************************
 * pnut-os/src/apps/common/journal.c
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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <pb_decode.h>
#include <pb_encode.h>

#include "pnut/journal.pb.h"

#include "journal.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A frame: its length, the record, its CRC-32 */

#define JOURNAL_FRAME(n)    (2 + (n) + 4)

/* A record's fields besides the item: version, next and removed, each a
 * tag and a varint; the item's tag and length
 */

#define JOURNAL_ENVELOPE    (1 + 5 + 1 + 10 + 1 + 10 + 1 + 3)
#define JOURNAL_SMALL       JOURNAL_FRAME(JOURNAL_ENVELOPE)

/* Load reads the file this much at a time, at least */

#define JOURNAL_READ        4096

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* An item to encode, or a place to decode one into */

struct journal_cb_s
{
  FAR const pb_msgdesc_t *fields;
  FAR void *item;
  bool got;
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: journal_crc
 *
 * Description:
 *   CRC-32 (IEEE 802.3, as zlib's), as Messages' store frames.
 *
 ****************************************************************************/

static uint32_t journal_crc(FAR const uint8_t *p, size_t n)
{
  uint32_t crc = 0xffffffff;
  int k;

  while (n-- > 0)
    {
      crc ^= *p++;
      for (k = 0; k < 8; k++)
        {
          crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1)));
        }
    }

  return ~crc;
}

static bool journal_encode_item(FAR pb_ostream_t *stream,
                                FAR const pb_field_t *field,
                                FAR void * const *arg)
{
  FAR const struct journal_cb_s *cb = *arg;

  return pb_encode_tag_for_field(stream, field) &&
         pb_encode_submessage(stream, cb->fields, cb->item);
}

static bool journal_decode_item(FAR pb_istream_t *stream,
                                FAR const pb_field_t *field,
                                FAR void **arg)
{
  FAR struct journal_cb_s *cb = *arg;

  cb->got = pb_decode(stream, cb->fields, cb->item);
  return cb->got;
}

static size_t journal_recmax(FAR const struct journal_s *j)
{
  return JOURNAL_ENVELOPE + j->encmax;
}

/****************************************************************************
 * Name: journal_frame
 *
 * Description:
 *   A record framed into buf: a head (version), a removal (removed), or
 *   an item whole (item).
 *
 * Returned Value:
 *   The frame's size; -E2BIG when it does not fit; -EINVAL when it does
 *   not encode.
 *
 ****************************************************************************/

static int journal_frame(FAR const struct journal_s *j, FAR uint8_t *buf,
                         size_t size, uint32_t version, uint64_t next,
                         uint64_t removed, FAR const void *item)
{
  pnut_journal_record_t rec;
  struct journal_cb_s cb;
  pb_ostream_t stream;
  uint32_t crc;
  size_t n;

  if (size < JOURNAL_FRAME(0))
    {
      return -E2BIG;
    }

  memset(&rec, 0, sizeof(rec));
  rec.version = version;
  rec.next    = next;
  rec.removed = removed;
  if (item != NULL)
    {
      cb.fields            = j->fields;
      cb.item              = (FAR void *)item;
      rec.item.funcs.encode = journal_encode_item;
      rec.item.arg         = &cb;
    }

  stream = pb_ostream_from_buffer(buf + 2, size - JOURNAL_FRAME(0));
  if (!pb_encode(&stream, PNUT_JOURNAL_RECORD_FIELDS, &rec))
    {
      return stream.bytes_written >= size - JOURNAL_FRAME(0) ?
             -E2BIG : -EINVAL;
    }

  n = stream.bytes_written;
  if (n > 0xffff)
    {
      return -E2BIG;
    }

  buf[0] = (uint8_t)n;
  buf[1] = (uint8_t)(n >> 8);
  crc = journal_crc(buf, n + 2);
  buf[n + 2] = (uint8_t)crc;
  buf[n + 3] = (uint8_t)(crc >> 8);
  buf[n + 4] = (uint8_t)(crc >> 16);
  buf[n + 5] = (uint8_t)(crc >> 24);
  return (int)JOURNAL_FRAME(n);
}

/* The index an id has, or would have, among the items */

static uint32_t journal_index(FAR const struct journal_s *j, uint64_t id,
                              FAR bool *found)
{
  uint32_t lo = 0;
  uint32_t hi = j->n;
  uint32_t mid;
  uint64_t at;

  while (lo < hi)
    {
      mid = lo + (hi - lo) / 2;
      at  = journal_id(j, j->items + (size_t)mid * j->size);
      if (at == id)
        {
          *found = true;
          return mid;
        }

      if (at < id)
        {
          lo = mid + 1;
        }
      else
        {
          hi = mid;
        }
    }

  *found = false;
  return lo;
}

/* An item taken in, new or changed, with its record's framed size */

static int journal_take(FAR struct journal_s *j, FAR const void *item,
                        uint16_t frame)
{
  uint64_t id = journal_id(j, item);
  uint32_t i;
  bool found;

  i = journal_index(j, id, &found);
  if (found)
    {
      j->live -= j->frames[i];
    }
  else
    {
      if (j->n >= j->max)
        {
          return -ENOSPC;
        }

      memmove(j->items + (size_t)(i + 1) * j->size,
              j->items + (size_t)i * j->size,
              (size_t)(j->n - i) * j->size);
      memmove(&j->frames[i + 1], &j->frames[i],
              (size_t)(j->n - i) * sizeof(j->frames[0]));
      j->n++;
    }

  memcpy(j->items + (size_t)i * j->size, item, j->size);
  j->frames[i] = frame;
  j->live += frame;
  if (id >= j->next)
    {
      j->next = id + 1;
    }

  return OK;
}

static void journal_drop(FAR struct journal_s *j, uint64_t id)
{
  uint32_t i;
  bool found;

  i = journal_index(j, id, &found);
  if (!found)
    {
      return;
    }

  j->live -= j->frames[i];
  j->n--;
  memmove(j->items + (size_t)i * j->size,
          j->items + (size_t)(i + 1) * j->size,
          (size_t)(j->n - i) * j->size);
  memmove(&j->frames[i], &j->frames[i + 1],
          (size_t)(j->n - i) * sizeof(j->frames[0]));
}

/****************************************************************************
 * Name: journal_record
 *
 * Description:
 *   A whole frame read at load, checked, applied to the items.
 *
 * Returned Value:
 *   Zero (OK), whether applied or skipped; -EINVAL for a frame that does
 *   not check.
 *
 ****************************************************************************/

static int journal_record(FAR struct journal_s *j, FAR const uint8_t *buf,
                          size_t n)
{
  pnut_journal_record_t rec;
  struct journal_cb_s cb;
  pb_istream_t stream;
  uint32_t crc;
  uint64_t id;

  crc = (uint32_t)buf[n + 2] | ((uint32_t)buf[n + 3] << 8) |
        ((uint32_t)buf[n + 4] << 16) | ((uint32_t)buf[n + 5] << 24);
  if (crc != journal_crc(buf, n + 2))
    {
      return -EINVAL;
    }

  memset(&rec, 0, sizeof(rec));
  memset(j->scratch, 0, j->size);
  cb.fields             = j->fields;
  cb.item               = j->scratch;
  cb.got                = false;
  rec.item.funcs.decode = journal_decode_item;
  rec.item.arg          = &cb;

  stream = pb_istream_from_buffer(buf + 2, n);
  if (!pb_decode(&stream, PNUT_JOURNAL_RECORD_FIELDS, &rec))
    {
      j->skipped++;
      return OK;
    }

  if (rec.next > j->next)
    {
      j->next = rec.next;
    }

  if (rec.version != 0)
    {
      return OK;                  /* The head */
    }

  if (rec.removed != 0)
    {
      journal_drop(j, rec.removed);
      if (rec.removed >= j->next)
        {
          j->next = rec.removed + 1;
        }

      return OK;
    }

  id = journal_id(j, j->scratch);
  if (!cb.got || id == 0 ||
      journal_take(j, j->scratch, (uint16_t)JOURNAL_FRAME(n)) < 0)
    {
      j->skipped++;
    }

  return OK;
}

/* Every folder of a file's path made, those missing */

static int journal_mkdirs(FAR const char *path)
{
  char dir[JOURNAL_PATH_MAX];
  size_t i;

  for (i = 1; path[i] != '\0' && i < sizeof(dir); i++)
    {
      if (path[i] != '/')
        {
          continue;
        }

      memcpy(dir, path, i);
      dir[i] = '\0';
      if (mkdir(dir, 0700) < 0 && errno != EEXIST)
        {
          return -errno;
        }
    }

  return OK;
}

/* Whole, however the writes come */

static int journal_writeall(int fd, FAR const uint8_t *data, size_t len)
{
  size_t done = 0;
  ssize_t n;

  while (done < len)
    {
      n = write(fd, data + done, len - done);
      if (n < 0 && errno == EINTR)
        {
          continue;
        }

      if (n <= 0)
        {
          return n < 0 ? -errno : -EIO;
        }

      done += (size_t)n;
    }

  return OK;
}

static int journal_reserve(FAR struct journal_change_s *c, size_t more)
{
  FAR uint8_t *data;
  size_t cap;

  if (c->len + more <= c->cap)
    {
      return OK;
    }

  cap = c->cap > 0 ? c->cap : 256;
  while (cap < c->len + more)
    {
      cap *= 2;
    }

  data = realloc(c->data, cap);
  if (data == NULL)
    {
      return -ENOMEM;
    }

  c->data = data;
  c->cap  = cap;
  return OK;
}

/* A record framed onto the end of the change */

static int journal_add(FAR struct journal_s *j, uint32_t version,
                       uint64_t next, uint64_t removed,
                       FAR const void *item)
{
  FAR struct journal_change_s *c = &j->change;
  size_t more;
  int ret;

  more = item != NULL ? JOURNAL_FRAME(journal_recmax(j)) : JOURNAL_SMALL;
  ret  = journal_reserve(c, more);
  if (ret < 0)
    {
      return ret;
    }

  ret = journal_frame(j, c->data + c->len, c->cap - c->len, version,
                      next, removed, item);
  if (ret >= 0)
    {
      c->len += (size_t)ret;
    }

  return ret;
}

/* The change begun, if it is not: a new file starts with a head */

static int journal_begin(FAR struct journal_s *j)
{
  FAR struct journal_change_s *c = &j->change;
  int ret;

  if (c->planned)
    {
      return OK;
    }

  strlcpy(c->path, j->path, sizeof(c->path));
  strlcpy(c->temp, j->path, sizeof(c->temp));
  strlcat(c->temp, JOURNAL_TEMP, sizeof(c->temp));
  c->rewrite  = false;
  c->create   = j->bytes == 0;
  c->expect   = j->bytes;
  c->len      = 0;
  c->next     = j->next;
  c->nputs    = 0;
  c->nremoved = 0;
  c->ret      = OK;
  if (c->create)
    {
      ret = journal_add(j, JOURNAL_VERSION, j->next, 0, NULL);
      if (ret < 0)
        {
          return ret;
        }
    }

  c->planned = true;
  return OK;
}

/* Whether the change touches the item already */

static bool journal_planned(FAR const struct journal_s *j, uint64_t id)
{
  FAR const struct journal_change_s *c = &j->change;
  uint32_t i;

  for (i = 0; i < c->nputs; i++)
    {
      if (journal_id(j, c->puts + (size_t)i * j->size) == id)
        {
          return true;
        }
    }

  for (i = 0; i < c->nremoved; i++)
    {
      if (c->removed[i] == id)
        {
          return true;
        }
    }

  return false;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int journal_init(FAR struct journal_s *j, FAR const char *path,
                 FAR const pb_msgdesc_t *fields, size_t size, size_t idoff,
                 size_t encmax, uint32_t max)
{
  memset(j, 0, sizeof(*j));
  if (path == NULL || fields == NULL || max == 0 ||
      idoff + sizeof(uint64_t) > size ||
      JOURNAL_FRAME(JOURNAL_ENVELOPE + encmax) > 0xffff)
    {
      return -EINVAL;
    }

  if (strlen(path) + sizeof(JOURNAL_TEMP) > sizeof(j->path))
    {
      return -ENAMETOOLONG;
    }

  strlcpy(j->path, path, sizeof(j->path));
  j->fields         = fields;
  j->size           = size;
  j->idoff          = idoff;
  j->encmax         = encmax;
  j->max            = max;
  j->next           = 1;
  j->items          = malloc((size_t)max * size);
  j->frames         = malloc((size_t)max * sizeof(j->frames[0]));
  j->scratch        = malloc(size);
  j->change.puts    = malloc(JOURNAL_PUTS * size);
  j->change.removed = malloc((size_t)max * sizeof(uint64_t));
  if (j->items == NULL || j->frames == NULL || j->scratch == NULL ||
      j->change.puts == NULL || j->change.removed == NULL)
    {
      journal_free(j);
      return -ENOMEM;
    }

  return OK;
}

void journal_free(FAR struct journal_s *j)
{
  free(j->items);
  free(j->frames);
  free(j->scratch);
  free(j->change.puts);
  free(j->change.removed);
  free(j->change.data);
  j->items          = NULL;
  j->frames         = NULL;
  j->scratch        = NULL;
  j->change.puts    = NULL;
  j->change.removed = NULL;
  j->change.data    = NULL;
  j->change.cap     = 0;
  j->n              = 0;
  j->loaded         = false;
}

int journal_load(FAR struct journal_s *j)
{
  FAR uint8_t *buf;
  struct stat st;
  size_t bufsize;
  size_t have = 0;
  size_t off;
  size_t n;
  uint32_t good = 0;
  bool bad = false;
  ssize_t got;
  int ret = OK;
  int fd;

  j->n       = 0;
  j->next    = 1;
  j->bytes   = 0;
  j->live    = 0;
  j->cut     = 0;
  j->skipped = 0;
  j->loaded  = false;
  journal_cancel(j);

  ret = journal_recover(j->path);
  if (ret < 0)
    {
      return ret;
    }

  fd = open(j->path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    {
      if (errno != ENOENT)
        {
          return -errno;
        }

      j->loaded = true;
      return OK;
    }

  if (fstat(fd, &st) < 0)
    {
      ret = -errno;
      close(fd);
      return ret;
    }

  if ((uint64_t)st.st_size > UINT32_MAX)
    {
      close(fd);
      return -EFBIG;
    }

  bufsize = 2 * JOURNAL_FRAME(journal_recmax(j));
  if (bufsize < JOURNAL_READ)
    {
      bufsize = JOURNAL_READ;
    }

  buf = malloc(bufsize);
  if (buf == NULL)
    {
      close(fd);
      return -ENOMEM;
    }

  for (; ; )
    {
      got = read(fd, buf + have, bufsize - have);
      if (got < 0 && errno == EINTR)
        {
          continue;
        }

      if (got < 0)
        {
          ret = -errno;
          break;
        }

      have += (size_t)got;

      /* The whole frames read */

      off = 0;
      while (!bad && have - off >= 2)
        {
          n = (size_t)buf[off] | ((size_t)buf[off + 1] << 8);
          if (n > journal_recmax(j))
            {
              bad = true;
              break;
            }

          if (have - off < JOURNAL_FRAME(n))
            {
              break;
            }

          if (journal_record(j, buf + off, n) < 0)
            {
              bad = true;
              break;
            }

          off  += JOURNAL_FRAME(n);
          good += (uint32_t)JOURNAL_FRAME(n);
        }

      memmove(buf, buf + off, have - off);
      have -= off;
      if (got == 0 || bad)
        {
          break;
        }
    }

  free(buf);
  close(fd);
  if (ret < 0)
    {
      return ret;
    }

  /* Cut back to the last whole record: a frame cut short, or one that
   * does not check, and all after it
   */

  if ((uint32_t)st.st_size > good)
    {
      if (truncate(j->path, (off_t)good) < 0)
        {
          return -errno;
        }

      j->cut = (uint32_t)st.st_size - good;
    }

  j->bytes  = good;
  j->loaded = true;
  return OK;
}

void journal_move(FAR struct journal_s *to, FAR struct journal_s *from)
{
  journal_free(to);
  memcpy(to, from, sizeof(*to));
  memset(from, 0, sizeof(*from));
}

FAR void *journal_find(FAR struct journal_s *j, uint64_t id)
{
  uint32_t i;
  bool found;

  i = journal_index(j, id, &found);
  return found ? j->items + (size_t)i * j->size : NULL;
}

FAR void *journal_at(FAR struct journal_s *j, uint32_t index)
{
  return index < j->n ? j->items + (size_t)index * j->size : NULL;
}

uint64_t journal_id(FAR const struct journal_s *j, FAR const void *item)
{
  uint64_t id;

  memcpy(&id, (FAR const uint8_t *)item + j->idoff, sizeof(id));
  return id;
}

int journal_plan_put(FAR struct journal_s *j, FAR void *item)
{
  FAR struct journal_change_s *c = &j->change;
  FAR uint8_t *slot;
  uint64_t id = journal_id(j, item);
  uint32_t added = 0;
  uint32_t i;
  bool fresh = id == 0;
  int ret;

  if (!j->loaded)
    {
      return -EIO;
    }

  if (!fresh && journal_planned(j, id))
    {
      return -EINVAL;
    }

  for (i = 0; i < c->nputs && c->planned; i++)
    {
      added += journal_id(j, c->puts + (size_t)i * j->size) >= j->next;
    }

  if (fresh && j->n + added >= j->max)
    {
      return -ENOSPC;
    }

  if (!fresh && journal_find(j, id) == NULL)
    {
      return -ENOENT;
    }

  if (c->planned && c->nputs >= JOURNAL_PUTS)
    {
      return -E2BIG;
    }

  ret = journal_begin(j);
  if (ret < 0)
    {
      return ret;
    }

  slot = c->puts + (size_t)c->nputs * j->size;
  memcpy(slot, item, j->size);
  if (fresh)
    {
      id = c->next;
      memcpy(slot + j->idoff, &id, sizeof(id));
    }

  ret = journal_add(j, 0, 0, 0, slot);
  if (ret < 0)
    {
      return ret;
    }

  c->putframes[c->nputs++] = (uint16_t)ret;
  if (fresh)
    {
      c->next++;
      memcpy((FAR uint8_t *)item + j->idoff, &id, sizeof(id));
    }

  return OK;
}

int journal_plan_remove(FAR struct journal_s *j, uint64_t id)
{
  FAR struct journal_change_s *c = &j->change;
  int ret;

  if (!j->loaded)
    {
      return -EIO;
    }

  if (journal_find(j, id) == NULL)
    {
      return -ENOENT;
    }

  if (journal_planned(j, id))
    {
      return -EINVAL;
    }

  ret = journal_begin(j);
  if (ret < 0)
    {
      return ret;
    }

  ret = journal_add(j, 0, 0, id, NULL);
  if (ret < 0)
    {
      return ret;
    }

  c->removed[c->nremoved++] = id;
  return OK;
}

int journal_plan_rewrite(FAR struct journal_s *j, journal_drop_t drop,
                         FAR void *arg)
{
  FAR struct journal_change_s *c = &j->change;
  FAR const uint8_t *item;
  uint32_t i;
  int ret;

  journal_cancel(j);
  if (!j->loaded)
    {
      return -EIO;
    }

  strlcpy(c->path, j->path, sizeof(c->path));
  strlcpy(c->temp, j->path, sizeof(c->temp));
  strlcat(c->temp, JOURNAL_TEMP, sizeof(c->temp));
  c->rewrite = true;
  c->create  = true;
  c->next    = j->next;
  c->planned = true;

  ret = journal_add(j, JOURNAL_VERSION, j->next, 0, NULL);
  for (i = 0; ret >= 0 && i < j->n; i++)
    {
      item = j->items + (size_t)i * j->size;
      if (drop != NULL && drop(item, arg))
        {
          c->removed[c->nremoved++] = journal_id(j, item);
        }
      else
        {
          ret = journal_add(j, 0, 0, 0, item);
        }
    }

  if (ret < 0)
    {
      journal_cancel(j);
      return ret;
    }

  return OK;
}

/****************************************************************************
 * Name: journal_unrenamed
 *
 * Description:
 *   A rename that failed.  On NuttX a rename removes the file it replaces
 *   first (fs/vfs/fs_rename.c): with that gone, the new file, synced, is
 *   the only copy, kept for journal_recover().  Else it goes.
 *
 ****************************************************************************/

static void journal_unrenamed(FAR const char *temp, FAR const char *path)
{
  struct stat st;

  if (stat(path, &st) == 0)
    {
      unlink(temp);
    }
}

void journal_run(FAR struct journal_change_s *c)
{
  off_t end;
  int fd;

  if (!c->planned)
    {
      c->ret = OK;
      return;
    }

  /* A rewrite whose rename failed is put in place first: nothing writes
   * over it, or makes a file beside it, until it is
   */

  c->ret = c->create ? journal_mkdirs(c->path) : OK;
  if (c->ret == OK)
    {
      c->ret = journal_recover(c->path);
    }

  if (c->ret < 0)
    {
      return;
    }

  if (c->rewrite)
    {
      fd = open(c->temp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
      if (fd < 0)
        {
          c->ret = -errno;
          return;
        }

      c->ret = journal_writeall(fd, c->data, c->len);
      if (c->ret == OK && fsync(fd) < 0)
        {
          c->ret = -errno;
        }

      close(fd);
      if (c->ret == OK && rename(c->temp, c->path) < 0)
        {
          c->ret = -errno;
          journal_unrenamed(c->temp, c->path);
        }
      else if (c->ret < 0)
        {
          unlink(c->temp);
        }

      return;
    }

  /* A new file is new: one left by a write never committed is no part
   * of the journal
   */

  fd = open(c->path, O_WRONLY | O_CLOEXEC |
            (c->create ? O_CREAT | O_TRUNC : 0), 0600);
  if (fd < 0)
    {
      c->ret = -errno;
      return;
    }

  /* Longer than the items have it: a write that failed, and was not cut
   * back then.  Cut back now, or a record would follow a broken one, and
   * be lost with it at the next load.
   */

  end = lseek(fd, 0, SEEK_END);
  if (end < 0)
    {
      c->ret = -errno;
    }
  else if (end < (off_t)c->expect)
    {
      c->ret = -ESTALE;
    }
  else if (end > (off_t)c->expect &&
           ftruncate(fd, (off_t)c->expect) < 0)
    {
      c->ret = -errno;
    }
  else if (lseek(fd, (off_t)c->expect, SEEK_SET) < 0)
    {
      c->ret = -errno;
    }

  if (c->ret < 0)
    {
      close(fd);
      return;
    }

  c->ret = journal_writeall(fd, c->data, c->len);
  if (c->ret == OK && fsync(fd) < 0)
    {
      c->ret = -errno;
    }

  /* A write cut short leaves nothing behind it */

  if (c->ret < 0 && ftruncate(fd, (off_t)c->expect) == 0)
    {
      fsync(fd);
    }

  close(fd);
}

int journal_commit(FAR struct journal_s *j)
{
  FAR struct journal_change_s *c = &j->change;
  uint32_t i;
  int ret = c->ret;

  if (!c->planned)
    {
      return OK;
    }

  if (ret == OK)
    {
      for (i = 0; i < c->nputs; i++)
        {
          journal_take(j, c->puts + (size_t)i * j->size, c->putframes[i]);
        }

      for (i = 0; i < c->nremoved; i++)
        {
          journal_drop(j, c->removed[i]);
        }

      j->bytes = (c->rewrite ? 0 : c->expect) + (uint32_t)c->len;
      if (c->next > j->next)
        {
          j->next = c->next;
        }
    }

  journal_cancel(j);
  return ret;
}

void journal_cancel(FAR struct journal_s *j)
{
  FAR struct journal_change_s *c = &j->change;

  c->planned  = false;
  c->rewrite  = false;
  c->create   = false;
  c->len      = 0;
  c->nputs    = 0;
  c->nremoved = 0;
  c->ret      = OK;
}

bool journal_stale(FAR const struct journal_s *j)
{
  uint32_t stale;

  if (j->bytes <= j->live)
    {
      return false;
    }

  stale = j->bytes - j->live;
  return stale >= JOURNAL_COMPACT_MIN && stale >= j->live;
}

int journal_write(FAR struct journal_s *j)
{
  journal_run(&j->change);
  return journal_commit(j);
}

int journal_put(FAR struct journal_s *j, FAR void *item)
{
  int ret;

  journal_cancel(j);
  ret = journal_plan_put(j, item);
  if (ret < 0)
    {
      journal_cancel(j);
      return ret;
    }

  return journal_write(j);
}

int journal_remove(FAR struct journal_s *j, uint64_t id)
{
  int ret;

  journal_cancel(j);
  ret = journal_plan_remove(j, id);
  if (ret < 0)
    {
      journal_cancel(j);
      return ret;
    }

  return journal_write(j);
}

int journal_rewrite(FAR struct journal_s *j, journal_drop_t drop,
                    FAR void *arg)
{
  int ret;

  ret = journal_plan_rewrite(j, drop, arg);
  if (ret < 0)
    {
      return ret;
    }

  return journal_write(j);
}

int journal_save(FAR const char *path, FAR const void *data, size_t len)
{
  char temp[JOURNAL_PATH_MAX];
  int ret;
  int fd;

  if (strlen(path) + sizeof(JOURNAL_TEMP) > sizeof(temp))
    {
      return -ENAMETOOLONG;
    }

  strlcpy(temp, path, sizeof(temp));
  strlcat(temp, JOURNAL_TEMP, sizeof(temp));
  ret = journal_mkdirs(path);
  if (ret == OK)
    {
      ret = journal_recover(path);    /* A save whose rename failed */
    }

  if (ret < 0)
    {
      return ret;
    }

  fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0)
    {
      return -errno;
    }

  ret = journal_writeall(fd, data, len);
  if (ret == OK && fsync(fd) < 0)
    {
      ret = -errno;
    }

  close(fd);
  if (ret == OK && rename(temp, path) < 0)
    {
      ret = -errno;
      journal_unrenamed(temp, path);
    }
  else if (ret < 0)
    {
      unlink(temp);
    }

  return ret;
}

int journal_recover(FAR const char *path)
{
  char temp[JOURNAL_PATH_MAX];
  struct stat st;

  if (strlen(path) + sizeof(JOURNAL_TEMP) > sizeof(temp))
    {
      return -ENAMETOOLONG;
    }

  strlcpy(temp, path, sizeof(temp));
  strlcat(temp, JOURNAL_TEMP, sizeof(temp));
  if (stat(temp, &st) < 0)
    {
      return errno == ENOENT ? OK : -errno;
    }

  /* Both there: the rename never started, and the old file holds */

  if (stat(path, &st) == 0)
    {
      return unlink(temp) < 0 ? -errno : OK;
    }

  if (errno != ENOENT)
    {
      return -errno;
    }

  /* The old file gone, removed by rename() before it renames: the new
   * one was synced before, and takes its place
   */

  return rename(temp, path) < 0 ? -errno : OK;
}
