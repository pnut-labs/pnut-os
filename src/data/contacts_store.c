/****************************************************************************
 * pnut-os/src/data/contacts_store.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The contacts' files (RFC 0038): one for each contact, encoded as
 * ContactsContact, in 32 folders by the id's last bits; an index for each
 * folder, read at start, so that List and Match work from memory; the
 * next id.  A change writes the contact beside its old file and renames
 * it over it, with the folder's index removed meanwhile: a change cut
 * short leaves the index missing, and it is made again from the folder's
 * files at the next start.
 *
 * A LoRa node's mesh is its provider's id, a string.  Files written until
 * 2026-12 have a number for it, one of two; they are read as they are, and
 * have the string once the contact is changed.  The index of then has no
 * nodes, so its older format is made again, once.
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
#include <unistd.h>

#include <pb_decode.h>
#include <pb_encode.h>

#include <pnut/node.h>

#include "contacts_store.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A key of fewer than 9 digits: apart from every 9-digit one, and from
 * those of another length
 */

#define CSTORE_SHORT(len, value) \
  (1000000000u + (uint32_t)(len) * 100000000u + (value))

#define CSTORE_ROWS(page) (sizeof((page)->rows) / sizeof((page)->rows[0]))

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The meshes a file written until 2026-12 gives by a number */

static FAR const char *const g_cstore_meshes[] =
{
  PNUT_NODE_MESHCORE, "org.pnut.mesh.mt"
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: cstore_crc
 *
 * Description:
 *   CRC-32 (IEEE), bit by bit: frames are small and written seldom.
 *
 ****************************************************************************/

static uint32_t cstore_crc(uint32_t crc, FAR const uint8_t *p, size_t n)
{
  int k;

  crc = ~crc;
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

/****************************************************************************
 * Name: cstore_cut
 *
 * Description:
 *   A text copied, cut at a character's start to fit.
 *
 ****************************************************************************/

static void cstore_cut(FAR char *dst, FAR const char *src, size_t size)
{
  size_t n = strlen(src);

  if (n >= size)
    {
      n = size - 1;
      while (n > 0 && ((uint8_t)src[n] & 0xc0) == 0x80)
        {
          n--;
        }
    }

  memcpy(dst, src, n);
  dst[n] = '\0';
}

/****************************************************************************
 * Name: cstore_cmp
 *
 * Description:
 *   The list's order: favourites first, then by name, ASCII letters
 *   folded, then by id.
 *
 ****************************************************************************/

static int cstore_namecmp(FAR const char *a, FAR const char *b)
{
  int ca;
  int cb;

  for (; ; a++, b++)
    {
      ca = (uint8_t)*a;
      cb = (uint8_t)*b;
      ca = ca >= 'A' && ca <= 'Z' ? ca - 'A' + 'a' : ca;
      cb = cb >= 'A' && cb <= 'Z' ? cb - 'A' + 'a' : cb;
      if (ca != cb || ca == 0)
        {
          return ca - cb;
        }
    }
}

static int cstore_cmp(bool fa, FAR const char *na, uint32_t ia,
                      bool fb, FAR const char *nb, uint32_t ib)
{
  int ret;

  if (fa != fb)
    {
      return fa ? -1 : 1;
    }

  ret = cstore_namecmp(na, nb);
  if (ret != 0)
    {
      return ret;
    }

  return ia < ib ? -1 : ia > ib;
}

static int cstore_entry_cmp(FAR const void *a, FAR const void *b)
{
  FAR const struct cstore_entry_s *ea = a;
  FAR const struct cstore_entry_s *eb = b;

  return cstore_cmp(ea->favourite, ea->name, ea->id,
                    eb->favourite, eb->name, eb->id);
}

/****************************************************************************
 * Name: cstore_after
 *
 * Description:
 *   The first entry that comes after a place in the list's order.
 *
 ****************************************************************************/

static uint32_t cstore_after(FAR const struct cstore_s *s, bool favourite,
                             FAR const char *name, uint32_t id)
{
  FAR const struct cstore_entry_s *e;
  uint32_t lo = 0;
  uint32_t hi = s->count;
  uint32_t mid;

  while (lo < hi)
    {
      mid = lo + (hi - lo) / 2;
      e = &s->entries[mid];
      if (cstore_cmp(e->favourite, e->name, e->id, favourite, name,
                     id) <= 0)
        {
          lo = mid + 1;
        }
      else
        {
          hi = mid;
        }
    }

  return lo;
}

/****************************************************************************
 * Name: cstore_grow
 ****************************************************************************/

static int cstore_grow(FAR struct cstore_s *s, uint32_t n)
{
  FAR struct cstore_entry_s *e;
  uint32_t cap;

  if (n <= s->cap)
    {
      return OK;
    }

  cap = s->cap > 0 ? s->cap : 32;
  while (cap < n)
    {
      cap *= 2;
    }

  e = realloc(s->entries, (size_t)cap * sizeof(*e));
  if (e == NULL)
    {
      return -ENOMEM;
    }

  s->entries = e;
  s->cap     = cap;
  return OK;
}

/****************************************************************************
 * Name: cstore_index_of, cstore_remove, cstore_insert
 ****************************************************************************/

static int cstore_index_of(FAR const struct cstore_s *s, uint32_t id)
{
  uint32_t i;

  for (i = 0; i < s->count; i++)
    {
      if (s->entries[i].id == id)
        {
          return (int)i;
        }
    }

  return -ENOENT;
}

static void cstore_remove(FAR struct cstore_s *s, uint32_t id)
{
  int i = cstore_index_of(s, id);

  if (i >= 0)
    {
      memmove(&s->entries[i], &s->entries[i + 1],
              (s->count - (uint32_t)i - 1) * sizeof(s->entries[0]));
      s->count--;
    }
}

static int cstore_insert(FAR struct cstore_s *s,
                         FAR const struct cstore_entry_s *e)
{
  uint32_t i;

  if (cstore_grow(s, s->count + 1) < 0)
    {
      return -ENOMEM;
    }

  i = cstore_after(s, e->favourite, e->name, e->id);
  memmove(&s->entries[i + 1], &s->entries[i],
          (s->count - i) * sizeof(s->entries[0]));
  s->entries[i] = *e;
  s->count++;
  return OK;
}

/****************************************************************************
 * Name: cstore_folder, cstore_path
 *
 * Description:
 *   A folder's path, <dir>/NN; a file's in it: a contact's by its id in
 *   hex, or the folder's index; with the temporary suffix or not.
 *
 ****************************************************************************/

static void cstore_folder(FAR char *path, size_t size, FAR const char *dir,
                          uint32_t f)
{
  snprintf(path, size, "%s/%02" PRIu32, dir, f);
}

static void cstore_path(FAR char *path, size_t size, FAR const char *dir,
                        uint32_t id, bool temp)
{
  snprintf(path, size, "%s/%02" PRIu32 "/%08" PRIx32 "%s", dir,
           id & (CSTORE_FOLDERS - 1), id, temp ? CSTORE_TEMP : "");
}

static void cstore_index_path(FAR char *path, size_t size,
                              FAR const char *dir, uint32_t f)
{
  snprintf(path, size, "%s/%02" PRIu32 "/" CSTORE_INDEX, dir, f);
}

/****************************************************************************
 * Name: cstore_write_temp
 *
 * Description:
 *   A whole file written and synced, to be renamed after.
 *
 ****************************************************************************/

static int cstore_write_temp(FAR const char *temp, FAR const uint8_t *data,
                             size_t len)
{
  size_t done = 0;
  ssize_t n;
  int ret = OK;
  int fd;

  fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0)
    {
      return -errno;
    }

  while (done < len && ret == OK)
    {
      n = write(fd, data + done, len - done);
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
  if (ret < 0)
    {
      unlink(temp);
    }

  return ret;
}

/****************************************************************************
 * Name: cstore_next_read, cstore_next_write
 *
 * Description:
 *   The next id, in a small file: written before an id is first given,
 *   read at start as a floor, so that no id is given twice.
 *
 ****************************************************************************/

static uint32_t cstore_next_read(FAR const char *dir)
{
  char path[CSTORE_PATH_MAX];
  char line[32];
  uint32_t next;
  ssize_t n;
  int fd;

  snprintf(path, sizeof(path), "%s/" CSTORE_NEXT, dir);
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
  if (sscanf(line, "pnut-contacts 1 %" SCNu32, &next) != 1 || next == 0)
    {
      return 1;
    }

  return next;
}

static int cstore_next_write(FAR const char *dir, uint32_t next)
{
  char path[CSTORE_PATH_MAX];
  char line[32];
  int len;

  snprintf(path, sizeof(path), "%s/" CSTORE_NEXT, dir);
  len = snprintf(line, sizeof(line), "pnut-contacts 1 %" PRIu32 "\n",
                 next);
  return cstore_write_file(path, (FAR const uint8_t *)line, (size_t)len);
}

/****************************************************************************
 * Name: cstore_index_entry
 *
 * Description:
 *   A contact's entry in its folder's index.
 *
 ****************************************************************************/

static void cstore_index_entry(FAR const pnut_contacts_contact_t *c,
                               FAR const char *country,
                               FAR pnut_contacts_index_record_t *rec)
{
  struct cstore_entry_s e;

  cstore_entry(c, country, &e);
  memset(rec, 0, sizeof(*rec));
  rec->which_kind = PNUT_CONTACTS_INDEX_RECORD_ENTRY_TAG;
  rec->kind.entry.id         = e.id;
  rec->kind.entry.favourite  = e.favourite;
  rec->kind.entry.keys_count = e.nkeys;
  memcpy(rec->kind.entry.keys, e.keys, sizeof(e.keys));
  rec->kind.entry.nodes_count = e.nnodes;
  memcpy(rec->kind.entry.nodes, e.nodes, sizeof(e.nodes));
  strlcpy(rec->kind.entry.name, e.name, sizeof(rec->kind.entry.name));
  strlcpy(rec->kind.entry.first, c->first, sizeof(rec->kind.entry.first));
  strlcpy(rec->kind.entry.last, c->last, sizeof(rec->kind.entry.last));
  strlcpy(rec->kind.entry.number, e.number,
          sizeof(rec->kind.entry.number));
}

/****************************************************************************
 * Name: cstore_head
 *
 * Description:
 *   An index's first frame, into buf.
 *
 ****************************************************************************/

static int cstore_head(FAR const char *country, FAR uint8_t *buf,
                       size_t size)
{
  pnut_contacts_index_record_t rec;

  memset(&rec, 0, sizeof(rec));
  rec.which_kind = PNUT_CONTACTS_INDEX_RECORD_HEAD_TAG;
  rec.kind.head.version = CSTORE_VERSION;
  strlcpy(rec.kind.head.country, country, sizeof(rec.kind.head.country));
  return cstore_frame(PNUT_CONTACTS_INDEX_RECORD_FIELDS, &rec, buf, size);
}

/****************************************************************************
 * Name: cstore_buf_add
 *
 * Description:
 *   Room for a frame more at the end of a growing buffer.
 *
 ****************************************************************************/

static FAR uint8_t *cstore_buf_add(FAR uint8_t **bufp, FAR size_t *capp,
                                   size_t len)
{
  FAR uint8_t *buf;
  size_t cap = *capp;

  if (len + PNUT_CONTACTS_INDEX_RECORD_SIZE + CSTORE_FRAME_EXTRA <= cap)
    {
      return *bufp;
    }

  cap = cap > 0 ? cap * 2 : 2048;
  buf = realloc(*bufp, cap);
  if (buf == NULL)
    {
      return NULL;
    }

  *bufp = buf;
  *capp = cap;
  return buf;
}

/****************************************************************************
 * Name: cstore_is_contact
 *
 * Description:
 *   Whether a file's name is a contact's: its id in 8 hex digits.
 *
 ****************************************************************************/

static bool cstore_is_contact(FAR const char *name, FAR uint32_t *id)
{
  FAR char *end;
  unsigned long v;

  if (strlen(name) != 8)
    {
      return false;
    }

  v = strtoul(name, &end, 16);
  if (*end != '\0' || v == 0 || v > UINT32_MAX)
    {
      return false;
    }

  *id = (uint32_t)v;
  return true;
}

/****************************************************************************
 * Name: cstore_nodes
 *
 * Description:
 *   A contact's nodes as they are kept now, from a file of len bytes: a
 *   mesh the file has as a number, by its provider's id; each id in its
 *   mesh's form.  One that has not that form, as an older image kept any,
 *   is left as it is, and matches nothing.
 *
 ****************************************************************************/

static void cstore_nodes(FAR pnut_contacts_contact_t *c,
                         FAR const uint8_t *data, size_t len)
{
  pnut_contacts_old_nodes_t old;
  pb_istream_t stream;
  FAR pnut_contacts_node_t *node;
  uint32_t mesh;
  pb_size_t i;

  memset(&old, 0, sizeof(old));
  for (i = 0; i < c->nodes_count; i++)
    {
      node = &c->nodes[i];
      if (node->mesh[0] == '\0')
        {
          if (old.nodes_count == 0)
            {
              stream = pb_istream_from_buffer(data, len);
              pb_decode(&stream, PNUT_CONTACTS_OLD_NODES_FIELDS, &old);
            }

          mesh = i < old.nodes_count ? old.nodes[i].mesh : 0;
          if (mesh < sizeof(g_cstore_meshes) / sizeof(g_cstore_meshes[0]))
            {
              strlcpy(node->mesh, g_cstore_meshes[mesh],
                      sizeof(node->mesh));
            }
        }

      pnut_node_id(node->mesh, node->id, node->id, sizeof(node->id));
    }
}

/****************************************************************************
 * Name: cstore_decode
 *
 * Description:
 *   A contact's file read and decoded, an older image's too.
 *
 * Returned Value:
 *   Zero (OK); -ENOENT; -EINVAL for a file that does not decode, or is
 *   another contact's.
 *
 ****************************************************************************/

static int cstore_decode(FAR const char *path, uint32_t id,
                         FAR pnut_contacts_contact_t *c)
{
  pb_istream_t stream;
  FAR uint8_t *data;
  size_t len;
  int ret;

  ret = cstore_read_file(path, &data, &len);
  if (ret < 0)
    {
      return ret;
    }

  memset(c, 0, sizeof(*c));
  stream = pb_istream_from_buffer(data, len);
  ret = pb_decode(&stream, PNUT_CONTACTS_CONTACT_FIELDS, c) && c->id == id ?
        OK : -EINVAL;
  if (ret == OK)
    {
      cstore_nodes(c, data, len);
    }

  free(data);
  return ret;
}

/****************************************************************************
 * Name: cstore_rebuild
 *
 * Description:
 *   A folder's index made again from its files, and its entries added to
 *   the store when one is given (at load).  Files a change left half
 *   done go; a file that cannot be read is left, and counted.
 *
 ****************************************************************************/

static int cstore_rebuild(FAR const char *dir, FAR const char *country,
                          uint32_t f, FAR struct cstore_s *s)
{
  FAR pnut_contacts_index_record_t *rec;
  FAR pnut_contacts_contact_t *c;
  char path[CSTORE_PATH_MAX];
  struct cstore_entry_s e;
  FAR struct dirent *de;
  FAR uint8_t *buf = NULL;
  size_t cap = 0;
  size_t len = 0;
  uint32_t id;
  size_t n;
  FAR DIR *d;
  int ret = OK;

  c   = malloc(sizeof(*c));
  rec = malloc(sizeof(*rec));
  if (c == NULL || rec == NULL || cstore_buf_add(&buf, &cap, 0) == NULL)
    {
      ret = -ENOMEM;
      goto out;
    }

  ret = cstore_head(country, buf, cap);
  if (ret < 0)
    {
      goto out;
    }

  len = (size_t)ret;
  ret = OK;
  cstore_folder(path, sizeof(path), dir, f);
  d = opendir(path);
  if (d == NULL)
    {
      ret = -errno;
      goto out;
    }

  while ((de = readdir(d)) != NULL)
    {
      n = strlen(de->d_name);
      if (n > sizeof(CSTORE_TEMP) - 1 &&
          strcmp(de->d_name + n - (sizeof(CSTORE_TEMP) - 1),
                 CSTORE_TEMP) == 0)
        {
          if (snprintf(path, sizeof(path), "%s/%02" PRIu32 "/%s", dir, f,
                       de->d_name) < (int)sizeof(path))
            {
              unlink(path);
            }

          continue;
        }

      if (!cstore_is_contact(de->d_name, &id) ||
          (id & (CSTORE_FOLDERS - 1)) != f)
        {
          continue;
        }

      cstore_path(path, sizeof(path), dir, id, false);
      if (cstore_decode(path, id, c) < 0)
        {
          if (s != NULL)
            {
              s->bad++;
            }

          continue;
        }

      if (cstore_buf_add(&buf, &cap, len) == NULL)
        {
          ret = -ENOMEM;
          break;
        }

      cstore_index_entry(c, country, rec);
      ret = cstore_frame(PNUT_CONTACTS_INDEX_RECORD_FIELDS, rec, buf + len,
                         cap - len);
      if (ret < 0)
        {
          break;
        }

      len += (size_t)ret;
      ret = OK;
      if (s != NULL)
        {
          cstore_entry(c, country, &e);
          if (cstore_grow(s, s->count + 1) < 0)
            {
              ret = -ENOMEM;
              break;
            }

          s->entries[s->count++] = e;
        }
    }

  closedir(d);
  if (ret == OK)
    {
      /* Best effort: without it, the folder is read again next time */

      cstore_index_path(path, sizeof(path), dir, f);
      cstore_write_file(path, buf, len);
    }

out:
  free(buf);
  free(rec);
  free(c);
  return ret;
}

/****************************************************************************
 * Name: cstore_keys_ok
 *
 * Description:
 *   Whether keys read back are ones cstore_key can make: 9 digits, or a
 *   short key of fewer than 9.
 *
 ****************************************************************************/

static bool cstore_keys_ok(FAR const uint32_t *keys, pb_size_t n)
{
  pb_size_t k;

  for (k = 0; k < n; k++)
    {
      if (keys[k] >= CSTORE_SHORT(CSTORE_DIGITS, 0))
        {
          return false;
        }
    }

  return true;
}

/****************************************************************************
 * Name: cstore_index_read
 *
 * Description:
 *   A folder's index into the store's memory.
 *
 * Returned Value:
 *   Zero (OK); -ENOENT for none; -EINVAL for one damaged, of another
 *   format, or made for another country; -ENOMEM.
 *
 ****************************************************************************/

static int cstore_index_read(FAR struct cstore_s *s, uint32_t f)
{
  FAR pnut_contacts_index_record_t *rec;
  FAR struct cstore_entry_s *e;
  char path[CSTORE_PATH_MAX];
  FAR uint8_t *data;
  size_t pos = 0;
  size_t len;
  int ret;

  cstore_index_path(path, sizeof(path), s->dir, f);
  ret = cstore_read_file(path, &data, &len);
  if (ret < 0)
    {
      return ret;
    }

  rec = malloc(sizeof(*rec));
  if (rec == NULL)
    {
      free(data);
      return -ENOMEM;
    }

  while (pos < len)
    {
      ret = cstore_unframe(PNUT_CONTACTS_INDEX_RECORD_FIELDS,
                           PNUT_CONTACTS_INDEX_RECORD_SIZE, data + pos,
                           len - pos, rec);
      if (ret < 0)
        {
          ret = -EINVAL;
          break;
        }

      if (pos == 0)
        {
          if (rec->which_kind != PNUT_CONTACTS_INDEX_RECORD_HEAD_TAG ||
              rec->kind.head.version != CSTORE_VERSION ||
              strcmp(rec->kind.head.country, s->country) != 0)
            {
              ret = -EINVAL;
              break;
            }
        }
      else if (rec->which_kind != PNUT_CONTACTS_INDEX_RECORD_ENTRY_TAG ||
               rec->kind.entry.id == 0 ||
               (rec->kind.entry.id & (CSTORE_FOLDERS - 1)) != f ||
               rec->kind.entry.keys_count > CSTORE_KEYS ||
               rec->kind.entry.nodes_count > CSTORE_NODES ||
               !cstore_keys_ok(rec->kind.entry.keys,
                               rec->kind.entry.keys_count))
        {
          ret = -EINVAL;
          break;
        }
      else
        {
          if (cstore_grow(s, s->count + 1) < 0)
            {
              ret = -ENOMEM;
              break;
            }

          e = &s->entries[s->count++];
          memset(e, 0, sizeof(*e));
          e->id        = rec->kind.entry.id;
          e->favourite = rec->kind.entry.favourite;
          e->nkeys     = (uint8_t)rec->kind.entry.keys_count;
          memcpy(e->keys, rec->kind.entry.keys, sizeof(e->keys));
          e->nnodes    = (uint8_t)rec->kind.entry.nodes_count;
          memcpy(e->nodes, rec->kind.entry.nodes, sizeof(e->nodes));
          strlcpy(e->name, rec->kind.entry.name, sizeof(e->name));
          strlcpy(e->number, rec->kind.entry.number, sizeof(e->number));
        }

      pos += (size_t)ret;
      ret = OK;
    }

  if (ret == OK && len == 0)
    {
      ret = -EINVAL;              /* Not even its head */
    }

  free(rec);
  free(data);
  return ret;
}

/****************************************************************************
 * Name: cstore_index_put
 *
 * Description:
 *   A folder's index written after a change, on a worker: the old one's
 *   frames but the contact's, and its new entry, if any; or, the old one
 *   missing or damaged, made again from the folder's files.
 *
 ****************************************************************************/

static void cstore_index_put(FAR const char *dir, FAR const char *country,
                             uint32_t id,
                             FAR const pnut_contacts_contact_t *c,
                             FAR const uint8_t *old, size_t oldlen)
{
  FAR pnut_contacts_index_record_t *rec;
  char path[CSTORE_PATH_MAX];
  uint32_t f = id & (CSTORE_FOLDERS - 1);
  FAR uint8_t *buf = NULL;
  size_t cap = 0;
  size_t len = 0;
  size_t pos = 0;
  int ret = -EINVAL;

  rec = malloc(sizeof(*rec));
  if (rec == NULL || old == NULL)
    {
      goto rebuild;
    }

  while (pos < oldlen)
    {
      ret = cstore_unframe(PNUT_CONTACTS_INDEX_RECORD_FIELDS,
                           PNUT_CONTACTS_INDEX_RECORD_SIZE, old + pos,
                           oldlen - pos, rec);
      if (ret < 0 ||
          (pos == 0 &&
           (rec->which_kind != PNUT_CONTACTS_INDEX_RECORD_HEAD_TAG ||
            rec->kind.head.version != CSTORE_VERSION ||
            strcmp(rec->kind.head.country, country) != 0)) ||
          (pos > 0 &&
           rec->which_kind != PNUT_CONTACTS_INDEX_RECORD_ENTRY_TAG))
        {
          ret = -EINVAL;
          goto rebuild;
        }

      if (pos == 0 || rec->kind.entry.id != id)
        {
          if (cstore_buf_add(&buf, &cap, len) == NULL)
            {
              goto rebuild;
            }

          memcpy(buf + len, old + pos, (size_t)ret);
          len += (size_t)ret;
        }

      pos += (size_t)ret;
    }

  if (len == 0)
    {
      goto rebuild;
    }

  if (c != NULL)
    {
      if (cstore_buf_add(&buf, &cap, len) == NULL)
        {
          goto rebuild;
        }

      cstore_index_entry(c, country, rec);
      ret = cstore_frame(PNUT_CONTACTS_INDEX_RECORD_FIELDS, rec, buf + len,
                         cap - len);
      if (ret < 0)
        {
          goto rebuild;
        }

      len += (size_t)ret;
    }

  cstore_index_path(path, sizeof(path), dir, f);
  if (cstore_write_file(path, buf, len) == OK)
    {
      goto out;
    }

rebuild:

  /* Best effort: without an index, the folder is read at the next start */

  cstore_rebuild(dir, country, f, NULL);

out:
  free(buf);
  free(rec);
}

/****************************************************************************
 * Name: cstore_index_back
 *
 * Description:
 *   A folder's index put back as it was, after a change that failed; or,
 *   none read before it, made again from the folder's files.
 *
 ****************************************************************************/

static void cstore_index_back(FAR const char *dir, FAR const char *country,
                              uint32_t f, FAR const uint8_t *old,
                              size_t oldlen)
{
  char path[CSTORE_PATH_MAX];

  cstore_index_path(path, sizeof(path), dir, f);
  if (old == NULL || cstore_write_file(path, old, oldlen) < 0)
    {
      cstore_rebuild(dir, country, f, NULL);
    }
}

/****************************************************************************
 * Name: cstore_index_take
 *
 * Description:
 *   A folder's index read whole, then removed, before a change: if the
 *   change is cut short, the index is missing, and made again at start.
 *
 * Returned Value:
 *   Zero (OK); a negated errno value when the index cannot be removed.
 *
 ****************************************************************************/

static int cstore_index_take(FAR const char *dir, uint32_t f,
                             FAR uint8_t **datap, FAR size_t *lenp)
{
  char path[CSTORE_PATH_MAX];

  *datap = NULL;
  *lenp  = 0;
  cstore_index_path(path, sizeof(path), dir, f);
  if (cstore_read_file(path, datap, lenp) < 0)
    {
      *datap = NULL;
      *lenp  = 0;
    }

  if (unlink(path) < 0 && errno != ENOENT)
    {
      free(*datap);
      *datap = NULL;
      return -errno;
    }

  return OK;
}

/****************************************************************************
 * Name: cstore_uid
 *
 * Description:
 *   A new contact's vCard UID: a random UUID, as RFC 6350 suggests.
 *
 ****************************************************************************/

static void cstore_uid(FAR char *uid, size_t size)
{
  uint8_t b[16];

  arc4random_buf(b, sizeof(b));
  b[6] = (b[6] & 0x0f) | 0x40;
  b[8] = (b[8] & 0x3f) | 0x80;
  snprintf(uid, size, "urn:uuid:%02x%02x%02x%02x-%02x%02x-%02x%02x-"
           "%02x%02x-%02x%02x%02x%02x%02x%02x", b[0], b[1], b[2], b[3],
           b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13],
           b[14], b[15]);
}

/****************************************************************************
 * Name: cstore_digits
 *
 * Description:
 *   A number's digits, and whether it begins with +.
 *
 * Returned Value:
 *   The digits' count, at most CSTORE_NUMBER_MAX - 1.
 *
 ****************************************************************************/

static size_t cstore_digits(FAR const char *number, FAR char *digits,
                            FAR bool *plus)
{
  FAR const char *p = number;
  size_t n = 0;

  while (*p == ' ')
    {
      p++;
    }

  *plus = *p == '+';
  for (; *p != '\0' && n < CSTORE_NUMBER_MAX - 1; p++)
    {
      if (*p >= '0' && *p <= '9')
        {
          digits[n++] = *p;
        }
    }

  digits[n] = '\0';
  return n;
}

/****************************************************************************
 * Name: cstore_node_key
 *
 * Description:
 *   A node's key in memory and in the index: its mesh and its id told
 *   apart from most others', in 4 bytes and not 128.
 *
 ****************************************************************************/

static uint32_t cstore_node_key(FAR const pnut_contacts_node_t *node)
{
  uint32_t crc;

  crc = cstore_crc(0, (FAR const uint8_t *)node->mesh,
                   strlen(node->mesh) + 1);
  return cstore_crc(crc, (FAR const uint8_t *)node->id, strlen(node->id));
}

/****************************************************************************
 * Name: cstore_has_node
 *
 * Description:
 *   Whether a contact holds a node, both as they are kept.
 *
 ****************************************************************************/

static bool cstore_has_node(FAR const pnut_contacts_contact_t *c,
                            FAR const pnut_contacts_node_t *node)
{
  pb_size_t i;

  for (i = 0; i < c->nodes_count; i++)
    {
      if (strcmp(c->nodes[i].mesh, node->mesh) == 0 &&
          strcmp(c->nodes[i].id, node->id) == 0)
        {
          return true;
        }
    }

  return false;
}

/****************************************************************************
 * Name: cstore_put_nodes
 *
 * Description:
 *   A contact's nodes, to be written, in the form they are kept in; old is
 *   the contact as it is kept, or NULL for a new one.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL for an id that is not its mesh's, and that the
 *   contact did not hold before.
 *
 ****************************************************************************/

static int cstore_put_nodes(FAR pnut_contacts_contact_t *c,
                            FAR const pnut_contacts_contact_t *old)
{
  FAR pnut_contacts_node_t *node;
  pb_size_t i;

  for (i = 0; i < c->nodes_count; i++)
    {
      node = &c->nodes[i];
      if (pnut_node_id(node->mesh, node->id, node->id,
                       sizeof(node->id)) < 0 &&
          (old == NULL || !cstore_has_node(old, node)))
        {
          return -EINVAL;
        }
    }

  return OK;
}

/****************************************************************************
 * Name: cstore_part
 *
 * Description:
 *   The digits typed so far that count for MatchPart: an international
 *   prefix (+ or 00) and the home country's code after it dropped.
 *
 * Returned Value:
 *   Their count: zero for no digit, or for a prefix with part or all of
 *   the home country's code, still being typed.
 *
 ****************************************************************************/

static size_t cstore_part(FAR const char *typed, FAR const char *country,
                          FAR char *part)
{
  char digits[CSTORE_NUMBER_MAX];
  size_t cc = strlen(country);
  size_t start = 0;
  size_t n;
  bool intl;

  n = cstore_digits(typed, digits, &intl);
  if (!intl && n >= 2 && digits[0] == '0' && digits[1] == '0')
    {
      intl  = true;
      start = 2;
    }

  if (intl && cc > 0)
    {
      if (n - start <= cc)
        {
          if (memcmp(digits + start, country, n - start) == 0)
            {
              start = n;
            }
        }
      else if (memcmp(digits + start, country, cc) == 0)
        {
          start += cc;
        }
    }

  memcpy(part, digits + start, n - start + 1);
  return n - start;
}

/****************************************************************************
 * Name: cstore_holds
 *
 * Description:
 *   Whether a key holds the digits that count: the same key for 9 digits
 *   or more; else them anywhere in its digits, a leading 0 kept.
 *
 ****************************************************************************/

static bool cstore_holds(FAR const struct cstore_part_s *w, uint32_t key)
{
  char d[CSTORE_DIGITS + 1];
  uint32_t len = CSTORE_DIGITS;
  int i;

  if (w->len >= CSTORE_DIGITS)
    {
      return key == w->whole;
    }

  if (key >= CSTORE_SHORT(0, 0))
    {
      key -= CSTORE_SHORT(0, 0);
      len  = key / 100000000u;
      key %= 100000000u;
      if (len >= CSTORE_DIGITS)
        {
          return false;           /* No number gives it */
        }
    }

  d[len] = '\0';
  for (i = (int)len - 1; i >= 0; i--)
    {
      d[i] = (char)('0' + key % 10);
      key /= 10;
    }

  return strstr(d, w->part) != NULL;
}

/****************************************************************************
 * Name: cstore_holder
 *
 * Description:
 *   Whether a contact's numbers hold the digits that count, and whether
 *   its default does.
 *
 ****************************************************************************/

static bool cstore_holder(FAR const struct cstore_part_s *w,
                          FAR const struct cstore_entry_s *e,
                          FAR bool *def)
{
  uint32_t key;
  uint8_t k;

  *def = false;
  for (k = 0; k < e->nkeys; k++)
    {
      if (cstore_holds(w, e->keys[k]))
        {
          *def = cstore_key(e->number, w->country, &key) == OK &&
                 cstore_holds(w, key);
          return true;
        }
    }

  return false;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int cstore_key(FAR const char *number, FAR const char *country,
               FAR uint32_t *key)
{
  char digits[CSTORE_NUMBER_MAX];
  uint32_t value = 0;
  size_t start = 0;
  size_t cc = strlen(country);
  size_t n;
  size_t len;
  size_t i;
  bool intl;

  n = cstore_digits(number, digits, &intl);
  if (n == 0)
    {
      return -EINVAL;
    }

  /* 00 is the international prefix, as + is; the home country's code
   * after it goes
   */

  if (!intl && n > 2 && digits[0] == '0' && digits[1] == '0')
    {
      intl  = true;
      start = 2;
    }

  if (intl && cc > 0 && n - start > cc &&
      memcmp(digits + start, country, cc) == 0)
    {
      start += cc;
    }

  len = n - start;
  for (i = len > CSTORE_DIGITS ? n - CSTORE_DIGITS : start; i < n; i++)
    {
      value = value * 10 + (uint32_t)(digits[i] - '0');
    }

  *key = len >= CSTORE_DIGITS ? value : CSTORE_SHORT(len, value);
  return OK;
}

void cstore_name(FAR const pnut_contacts_contact_t *c, FAR char *name,
                 size_t size)
{
  char both[2 * CSTORE_NAME_MAX];
  uint32_t d;

  if (c->show_as[0] != '\0')
    {
      cstore_cut(name, c->show_as, size);
    }
  else if (c->first[0] != '\0' || c->last[0] != '\0')
    {
      snprintf(both, sizeof(both), "%s%s%s", c->first,
               c->first[0] != '\0' && c->last[0] != '\0' ? " " : "",
               c->last);
      cstore_cut(name, both, size);
    }
  else if (c->numbers_count > 0)
    {
      d = c->default_number < c->numbers_count ? c->default_number : 0;
      cstore_cut(name, c->numbers[d].number, size);
    }
  else if (c->emails_count > 0)
    {
      cstore_cut(name, c->emails[0].address, size);
    }
  else if (c->nodes_count > 0)
    {
      pnut_node_short(c->nodes[0].mesh, c->nodes[0].id, name, size);
    }
  else
    {
      name[0] = '\0';
    }
}

int cstore_check(FAR const pnut_contacts_contact_t *c)
{
  uint32_t key;
  pb_size_t i;

  if (c->show_as[0] == '\0' && c->first[0] == '\0' && c->last[0] == '\0' &&
      c->numbers_count == 0 && c->emails_count == 0 && c->nodes_count == 0)
    {
      return -EINVAL;
    }

  for (i = 0; i < c->numbers_count; i++)
    {
      if (cstore_key(c->numbers[i].number, "", &key) < 0)
        {
          return -EINVAL;
        }
    }

  for (i = 0; i < c->emails_count; i++)
    {
      if (c->emails[i].address[0] == '\0')
        {
          return -EINVAL;
        }
    }

  for (i = 0; i < c->nodes_count; i++)
    {
      if (c->nodes[i].id[0] == '\0' || c->nodes[i].mesh[0] == '\0')
        {
          return -EINVAL;
        }
    }

  if (c->numbers_count > 0 ? c->default_number >= c->numbers_count :
      c->default_number != 0)
    {
      return -EINVAL;
    }

  return OK;
}

void cstore_entry(FAR const pnut_contacts_contact_t *c,
                  FAR const char *country, FAR struct cstore_entry_s *e)
{
  pb_size_t i;

  memset(e, 0, sizeof(*e));
  e->id        = c->id;
  e->favourite = c->favourite;
  for (i = 0; i < c->numbers_count && e->nkeys < CSTORE_KEYS; i++)
    {
      if (cstore_key(c->numbers[i].number, country,
                     &e->keys[e->nkeys]) == OK)
        {
          e->nkeys++;
        }
    }

  for (i = 0; i < c->nodes_count && e->nnodes < CSTORE_NODES; i++)
    {
      e->nodes[e->nnodes++] = cstore_node_key(&c->nodes[i]);
    }

  cstore_name(c, e->name, sizeof(e->name));
  if (c->numbers_count > 0 && c->default_number < c->numbers_count)
    {
      strlcpy(e->number, c->numbers[c->default_number].number,
              sizeof(e->number));
    }
}

void cstore_init(FAR struct cstore_s *s, FAR const char *dir,
                 FAR const char *country, uint32_t max)
{
  memset(s, 0, sizeof(*s));
  strlcpy(s->dir, dir, sizeof(s->dir));
  strlcpy(s->country, country != NULL ? country : "", sizeof(s->country));
  s->max  = max;
  s->next = 1;
}

void cstore_free(FAR struct cstore_s *s)
{
  free(s->entries);
  s->entries = NULL;
  s->count   = 0;
  s->cap     = 0;
}

void cstore_move(FAR struct cstore_s *to, FAR struct cstore_s *from)
{
  cstore_free(to);
  *to = *from;
  from->entries = NULL;
  from->count   = 0;
  from->cap     = 0;
}

int cstore_load(FAR struct cstore_s *s)
{
  char path[CSTORE_PATH_MAX];
  uint32_t start;
  uint32_t next;
  uint32_t f;
  uint32_t i;
  int ret;

  if (mkdir(s->dir, 0700) < 0 && errno != EEXIST)
    {
      return -errno;
    }

  next = cstore_next_read(s->dir);
  for (f = 0; f < CSTORE_FOLDERS; f++)
    {
      cstore_folder(path, sizeof(path), s->dir, f);
      if (mkdir(path, 0700) < 0 && errno != EEXIST)
        {
          return -errno;
        }

      start = s->count;
      ret = cstore_index_read(s, f);
      if (ret == -ENOMEM)
        {
          return ret;
        }

      if (ret < 0)
        {
          s->count = start;
          s->rebuilt++;
          ret = cstore_rebuild(s->dir, s->country, f, s);
          if (ret < 0)
            {
              return ret;
            }
        }
    }

  for (i = 0; i < s->count; i++)
    {
      if (s->entries[i].id >= next && s->entries[i].id < UINT32_MAX)
        {
          next = s->entries[i].id + 1;
        }
    }

  s->next = next;
  if (s->count > 1)
    {
      qsort(s->entries, s->count, sizeof(s->entries[0]), cstore_entry_cmp);
    }

  return OK;
}

FAR const struct cstore_entry_s *cstore_find(FAR const struct cstore_s *s,
                                             uint32_t id)
{
  int i = cstore_index_of(s, id);

  return i >= 0 ? &s->entries[i] : NULL;
}

void cstore_list(FAR const struct cstore_s *s,
                 FAR const pnut_contacts_list_request_t *in,
                 FAR pnut_contacts_page_t *out)
{
  FAR const struct cstore_entry_s *e;
  FAR pnut_contacts_row_t *row;
  uint32_t first;
  uint32_t i;

  memset(out, 0, sizeof(*out));
  first = in->after == 0 ? 0 :
          cstore_after(s, in->after_favourite, in->after_name, in->after);
  for (i = 0; i < s->count; i++)
    {
      e = &s->entries[i];
      if (in->nodes && e->nnodes == 0)
        {
          continue;
        }

      out->count++;
      if (i < first)
        {
          continue;
        }

      if (out->rows_count == CSTORE_ROWS(out))
        {
          out->more = true;
          continue;
        }

      row = &out->rows[out->rows_count++];
      row->id        = e->id;
      row->favourite = e->favourite;
      row->nodes     = e->nnodes;
      strlcpy(row->name, e->name, sizeof(row->name));
      strlcpy(row->number, e->number, sizeof(row->number));
    }
}

void cstore_match(FAR const struct cstore_s *s, FAR const char *number,
                  FAR pnut_contacts_match_t *out)
{
  FAR const struct cstore_entry_s *best = NULL;
  FAR const struct cstore_entry_s *e;
  uint32_t holders = 0;
  uint32_t key;
  uint32_t i;
  uint8_t k;

  memset(out, 0, sizeof(*out));
  if (cstore_key(number, s->country, &key) < 0)
    {
      return;
    }

  for (i = 0; i < s->count; i++)
    {
      e = &s->entries[i];
      for (k = 0; k < e->nkeys; k++)
        {
          if (e->keys[k] == key)
            {
              holders++;
              if (best == NULL ||
                  cstore_cmp(false, e->name, e->id, false, best->name,
                             best->id) < 0)
                {
                  best = e;
                }

              break;
            }
        }
    }

  if (best != NULL)
    {
      out->id   = best->id;
      out->more = holders > 1;
      strlcpy(out->name, best->name, sizeof(out->name));
    }
}

int cstore_plan_node(FAR const struct cstore_s *s,
                     FAR const pnut_contacts_node_t *node,
                     FAR struct cstore_node_s *w)
{
  FAR const struct cstore_entry_s *held[CSTORE_HOLDERS];
  FAR const struct cstore_entry_s *e;
  uint32_t key;
  uint32_t i;
  uint8_t n;

  if (node->mesh[0] == '\0' || node->id[0] == '\0')
    {
      return -EINVAL;
    }

  memset(w, 0, sizeof(*w));
  strlcpy(w->dir, s->dir, sizeof(w->dir));
  strlcpy(w->node.mesh, node->mesh, sizeof(w->node.mesh));
  if (pnut_node_id(node->mesh, node->id, w->node.id,
                   sizeof(w->node.id)) < 0)
    {
      return 0;                   /* Not a whole id: nobody's */
    }

  /* Those that may hold it, the first ones by name */

  key = cstore_node_key(&w->node);
  for (i = 0; i < s->count; i++)
    {
      e = &s->entries[i];
      for (n = 0; n < e->nnodes && e->nodes[n] != key; n++)
        {
        }

      if (n == e->nnodes)
        {
          continue;
        }

      w->rest = w->count == CSTORE_HOLDERS;
      for (n = w->count; n > 0 &&
           cstore_cmp(false, e->name, e->id, false, held[n - 1]->name,
                      held[n - 1]->id) < 0; n--)
        {
          if (n < CSTORE_HOLDERS)
            {
              held[n] = held[n - 1];
            }
        }

      if (n < CSTORE_HOLDERS)
        {
          held[n] = e;
          w->count += w->count < CSTORE_HOLDERS ? 1 : 0;
        }
    }

  for (n = 0; n < w->count; n++)
    {
      w->ids[n] = held[n]->id;
    }

  return w->count;
}

void cstore_node_run(FAR struct cstore_node_s *w)
{
  char path[CSTORE_PATH_MAX];
  FAR pnut_contacts_contact_t *c;
  uint8_t n;

  /* A contact is too big to keep beside the work, or for a stack */

  c = malloc(sizeof(*c));
  if (c == NULL)
    {
      w->ret = -ENOMEM;
      return;
    }

  /* The first that holds it, and whether another does.  A file that
   * cannot be read fails the Match: "nobody" could be wrong.
   */

  for (n = 0; n < w->count && !w->match.more; n++)
    {
      cstore_path(path, sizeof(path), w->dir, w->ids[n], false);
      w->ret = cstore_decode(path, w->ids[n], c);
      if (w->ret < 0)
        {
          w->ret = -EIO;
          break;
        }

      if (!cstore_has_node(c, &w->node))
        {
          continue;
        }

      if (w->match.id != 0)
        {
          w->match.more = true;
        }
      else
        {
          w->match.id = w->ids[n];
          cstore_name(c, w->match.name, sizeof(w->match.name));
        }
    }

  if (w->ret == OK && w->rest && !w->match.more)
    {
      w->ret = -EOVERFLOW;
    }

  free(c);
}

int cstore_plan_part(FAR const struct cstore_s *s,
                     FAR const pnut_contacts_match_part_request_t *in,
                     FAR struct cstore_part_s *w)
{
  FAR const struct cstore_entry_s *e;
  FAR pnut_contacts_row_t *row;
  uint32_t first;
  uint32_t i;
  bool def;
  int reads = 0;

  memset(&w->page, 0, sizeof(w->page));
  strlcpy(w->dir, s->dir, sizeof(w->dir));
  strlcpy(w->country, s->country, sizeof(w->country));
  w->read  = 0;
  w->whole = 0;
  w->len   = cstore_part(in->digits, s->country, w->part);
  if (w->len == 0 || (w->len >= CSTORE_DIGITS &&
                      cstore_key(in->digits, s->country, &w->whole) < 0))
    {
      return 0;
    }

  first = in->after == 0 ? 0 :
          cstore_after(s, in->after_favourite, in->after_name, in->after);
  for (i = 0; i < s->count; i++)
    {
      e = &s->entries[i];
      if (!cstore_holder(w, e, &def))
        {
          continue;
        }

      w->page.count++;
      if (i < first)
        {
          continue;
        }

      if (w->page.rows_count == CSTORE_ROWS(&w->page))
        {
          w->page.more = true;
          continue;
        }

      row = &w->page.rows[w->page.rows_count];
      row->id        = e->id;
      row->favourite = e->favourite;
      strlcpy(row->name, e->name, sizeof(row->name));
      if (def)
        {
          strlcpy(row->number, e->number, sizeof(row->number));
        }
      else
        {
          w->read |= 1u << w->page.rows_count;
          reads++;
        }

      w->page.rows_count++;
    }

  return reads;
}

void cstore_part_run(FAR struct cstore_part_s *w)
{
  char path[CSTORE_PATH_MAX];
  FAR pnut_contacts_contact_t *c;
  FAR pnut_contacts_row_t *row;
  uint32_t key;
  pb_size_t r;
  pb_size_t i;

  /* A contact is too big to keep beside the page, or for a stack */

  c = malloc(sizeof(*c));
  if (c == NULL)
    {
      return;
    }

  for (r = 0; r < w->page.rows_count; r++)
    {
      if ((w->read & (1u << r)) == 0)
        {
          continue;
        }

      row = &w->page.rows[r];
      cstore_path(path, sizeof(path), w->dir, row->id, false);
      if (cstore_decode(path, row->id, c) < 0)
        {
          continue;
        }

      for (i = 0; i < c->numbers_count; i++)
        {
          if (cstore_key(c->numbers[i].number, w->country, &key) == OK &&
              cstore_holds(w, key))
            {
              strlcpy(row->number, c->numbers[i].number,
                      sizeof(row->number));
              break;
            }
        }
    }

  free(c);
}

int cstore_plan_put(FAR struct cstore_s *s,
                    FAR const pnut_contacts_contact_t *c, int64_t now,
                    FAR struct cstore_put_s *put)
{
  int ret;

  ret = cstore_check(c);
  if (ret < 0)
    {
      return ret;
    }

  if (c->id == 0)
    {
      if (s->count >= s->max || s->next == UINT32_MAX)
        {
          return -ENOSPC;
        }

      /* Room in memory now, so that the commit cannot fail */

      if (cstore_grow(s, s->count + 1) < 0)
        {
          return -ENOMEM;
        }
    }
  else if (cstore_find(s, c->id) == NULL)
    {
      return -ENOENT;
    }

  memset(put, 0, sizeof(*put));
  strlcpy(put->dir, s->dir, sizeof(put->dir));
  strlcpy(put->country, s->country, sizeof(put->country));
  put->contact  = *c;
  put->now      = now;
  put->revision = c->revision;
  if (c->id == 0)
    {
      /* A new one's nodes are checked now: refused, it takes no id */

      ret = cstore_put_nodes(&put->contact, NULL);
      if (ret < 0)
        {
          return ret;
        }

      put->add        = true;
      put->contact.id = s->next++;
      put->next       = s->next;
    }

  return OK;
}

void cstore_put_run(FAR struct cstore_put_s *w)
{
  FAR pnut_contacts_contact_t *c = &w->contact;
  FAR pnut_contacts_contact_t *old = NULL;
  char path[CSTORE_PATH_MAX];
  char temp[CSTORE_PATH_MAX];
  FAR uint8_t *index = NULL;
  FAR uint8_t *buf = NULL;
  size_t ilen = 0;
  pb_ostream_t stream;
  bool taken = false;
  int ret;

  cstore_path(path, sizeof(path), w->dir, c->id, false);
  cstore_path(temp, sizeof(temp), w->dir, c->id, true);
  buf = malloc(PNUT_CONTACTS_CONTACT_SIZE);
  old = calloc(1, sizeof(*old));
  if (buf == NULL || old == NULL)
    {
      ret = -ENOMEM;
      goto out;
    }

  if (w->add)
    {
      /* The next id first: this one is never given again */

      ret = cstore_next_write(w->dir, w->next);
      if (ret < 0)
        {
          goto out;
        }

      cstore_uid(c->uid, sizeof(c->uid));
      c->revision = w->now > 0 ? w->now : 1;
    }
  else
    {
      ret = cstore_decode(path, c->id, old);
      if (ret < 0)
        {
          ret = ret == -ENOENT ? -ENOENT : -EIO;
          goto out;
        }

      if (old->revision != w->revision)
        {
          ret = -ESTALE;
          goto out;
        }

      ret = cstore_put_nodes(c, old);
      if (ret < 0)
        {
          goto out;
        }

      strlcpy(c->uid, old->uid, sizeof(c->uid));
      if (c->uid[0] == '\0')
        {
          cstore_uid(c->uid, sizeof(c->uid));
        }

      c->revision = w->now > old->revision ? w->now : old->revision + 1;
    }

  stream = pb_ostream_from_buffer(buf, PNUT_CONTACTS_CONTACT_SIZE);
  if (!pb_encode(&stream, PNUT_CONTACTS_CONTACT_FIELDS, c))
    {
      ret = -EIO;
      goto out;
    }

  ret = cstore_index_take(w->dir, c->id & (CSTORE_FOLDERS - 1), &index,
                          &ilen);
  if (ret < 0)
    {
      goto out;
    }

  taken = true;
  ret = cstore_write_temp(temp, buf, stream.bytes_written);
  if (ret == OK && rename(temp, path) < 0)
    {
      ret = -errno;
      unlink(temp);
    }

out:
  if (taken && ret == OK)
    {
      cstore_index_put(w->dir, w->country, c->id, c, index, ilen);
    }
  else if (taken)
    {
      cstore_index_back(w->dir, w->country, c->id & (CSTORE_FOLDERS - 1),
                        index, ilen);
    }

  if (ret == OK)
    {
      cstore_entry(c, w->country, &w->entry);
    }

  w->ret = ret;
  free(index);
  free(old);
  free(buf);
}

void cstore_put_commit(FAR struct cstore_s *s,
                       FAR const struct cstore_put_s *put)
{
  cstore_remove(s, put->entry.id);
  cstore_insert(s, &put->entry);  /* Room kept: cannot fail */
}

int cstore_plan_delete(FAR struct cstore_s *s, uint32_t id,
                       FAR struct cstore_del_s *del)
{
  if (id == 0 || cstore_find(s, id) == NULL)
    {
      return -ENOENT;
    }

  memset(del, 0, sizeof(*del));
  strlcpy(del->dir, s->dir, sizeof(del->dir));
  strlcpy(del->country, s->country, sizeof(del->country));
  del->id = id;
  return OK;
}

void cstore_delete_run(FAR struct cstore_del_s *w)
{
  char path[CSTORE_PATH_MAX];
  FAR uint8_t *index;
  size_t ilen;
  int ret;

  ret = cstore_index_take(w->dir, w->id & (CSTORE_FOLDERS - 1), &index,
                          &ilen);
  if (ret == OK)
    {
      cstore_path(path, sizeof(path), w->dir, w->id, false);
      if (unlink(path) < 0 && errno != ENOENT)
        {
          ret = -errno;
          cstore_index_back(w->dir, w->country,
                            w->id & (CSTORE_FOLDERS - 1), index, ilen);
        }
      else
        {
          cstore_index_put(w->dir, w->country, w->id, NULL, index, ilen);
        }

      free(index);
    }

  w->ret = ret;
}

void cstore_delete_commit(FAR struct cstore_s *s, uint32_t id)
{
  cstore_remove(s, id);
}

int cstore_plan_get(FAR struct cstore_s *s, uint32_t id,
                    FAR struct cstore_get_s *get)
{
  if (id == 0 || cstore_find(s, id) == NULL)
    {
      return -ENOENT;
    }

  memset(get, 0, sizeof(*get));
  strlcpy(get->dir, s->dir, sizeof(get->dir));
  get->id = id;
  return OK;
}

void cstore_get_run(FAR struct cstore_get_s *w)
{
  char path[CSTORE_PATH_MAX];

  cstore_path(path, sizeof(path), w->dir, w->id, false);
  w->ret = cstore_decode(path, w->id, &w->contact);
}

int cstore_frame(FAR const pb_msgdesc_t *fields, FAR const void *msg,
                 FAR uint8_t *buf, size_t size)
{
  pb_ostream_t stream;
  uint32_t crc;
  size_t n;

  if (size < CSTORE_FRAME_EXTRA)
    {
      return -E2BIG;
    }

  stream = pb_ostream_from_buffer(buf + 2, size - CSTORE_FRAME_EXTRA);
  if (!pb_encode(&stream, fields, msg) || stream.bytes_written > 0xffff)
    {
      return -E2BIG;
    }

  n = stream.bytes_written;
  buf[0] = (uint8_t)n;
  buf[1] = (uint8_t)(n >> 8);
  crc = cstore_crc(0, buf, n + 2);
  buf[n + 2] = (uint8_t)crc;
  buf[n + 3] = (uint8_t)(crc >> 8);
  buf[n + 4] = (uint8_t)(crc >> 16);
  buf[n + 5] = (uint8_t)(crc >> 24);
  return (int)(n + CSTORE_FRAME_EXTRA);
}

int cstore_unframe(FAR const pb_msgdesc_t *fields, size_t max,
                   FAR const uint8_t *buf, size_t len, FAR void *msg)
{
  pb_istream_t stream;
  uint32_t crc;
  size_t n;

  if (len < CSTORE_FRAME_EXTRA)
    {
      return -EAGAIN;
    }

  n = (size_t)buf[0] | ((size_t)buf[1] << 8);
  if (n > max)
    {
      return -EINVAL;
    }

  if (n + CSTORE_FRAME_EXTRA > len)
    {
      return -EAGAIN;
    }

  crc = (uint32_t)buf[n + 2] | ((uint32_t)buf[n + 3] << 8) |
        ((uint32_t)buf[n + 4] << 16) | ((uint32_t)buf[n + 5] << 24);
  if (crc != cstore_crc(0, buf, n + 2))
    {
      return -EINVAL;
    }

  stream = pb_istream_from_buffer(buf + 2, n);
  if (!pb_decode(&stream, fields, msg))
    {
      return -EINVAL;
    }

  return (int)(n + CSTORE_FRAME_EXTRA);
}

int cstore_read_file(FAR const char *path, FAR uint8_t **datap,
                     FAR size_t *lenp)
{
  struct stat st;
  FAR uint8_t *data;
  size_t done = 0;
  ssize_t n;
  int fd;

  fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    {
      return -errno;
    }

  if (fstat(fd, &st) < 0)
    {
      n = -errno;
      close(fd);
      return (int)n;
    }

  data = malloc(st.st_size > 0 ? (size_t)st.st_size : 1);
  if (data == NULL)
    {
      close(fd);
      return -ENOMEM;
    }

  while (done < (size_t)st.st_size)
    {
      n = read(fd, data + done, (size_t)st.st_size - done);
      if (n < 0 && errno == EINTR)
        {
          continue;
        }

      if (n <= 0)
        {
          break;
        }

      done += (size_t)n;
    }

  close(fd);
  if (done < (size_t)st.st_size)
    {
      free(data);
      return -EIO;
    }

  *datap = data;
  *lenp  = done;
  return OK;
}

int cstore_write_file(FAR const char *path, FAR const uint8_t *data,
                      size_t len)
{
  char temp[CSTORE_PATH_MAX + sizeof(CSTORE_TEMP)];
  int ret;

  snprintf(temp, sizeof(temp), "%s" CSTORE_TEMP, path);
  ret = cstore_write_temp(temp, data, len);
  if (ret == OK && rename(temp, path) < 0)
    {
      ret = -errno;
      unlink(temp);
    }

  return ret;
}
