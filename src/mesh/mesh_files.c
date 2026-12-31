/****************************************************************************
 * pnut-os/src/mesh/mesh_files.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The mesh layer's files but for the keys (mesh_files.h).
 *
 * Each call is an op: one job on the worker (run), then a step on the loop
 * that hands on what was read, or takes what to write next, and so on until
 * the step says it is the end.  So no job holds the whole table, and other
 * work has its turn between two.  Between its jobs an op is the loop's;
 * while one runs it is the worker's, but for next, after and the handlers.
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
#include <unistd.h>

#include <pb_decode.h>
#include <pb_encode.h>

#include <pnut/crypto.h>
#include <pnut/file.h>
#include <pnut/worker.h>

#include "mesh_files.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FILES_VERSION    1

#define FILES_ABOUT      ".about"
#define FILES_NODES      ".nodes"
#define FILES_PATH_MAX   (MESH_FILES_DIR_MAX + MESH_FILES_DIGITS + 8)
#define FILES_TEMP_MAX   (FILES_PATH_MAX + sizeof(PNUT_FILE_NEW))

/* A frame: the record's length (2 bytes), the record, a CRC-32 of both (4),
 * the least byte first.  A record may be longer than any this system knows:
 * a newer one may have added fields.
 */

#define FILES_LENGTH     2
#define FILES_EXTRA      6

/* A file is read by this much at a time, or a frame, if that is longer */

#define FILES_READ       4096

#define FILES_ROOM       (PNUT_MESH_NODES_HEAD_SIZE + FILES_EXTRA + \
                          MESH_FILES_PIECE * \
                          (PNUT_MESH_NODE_RECORD_SIZE + FILES_EXTRA))

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A file being read */

struct files_reader_s
{
  int fd;
  bool beside;                    /* It is <path>.new: the file itself is
                                   * not there */
  FAR uint8_t *buf;
  size_t size;
  size_t at;                      /* The next frame's start */
  size_t have;
};

struct mesh_files_op_s
{
  FAR struct mesh_files_op_s *next;   /* Another under way */
  FAR struct mesh_files_op_s *after;  /* It waits for this one */
  FAR struct mesh_files_s *files;
  char key[MESH_FILES_DIGITS];    /* Whose file: ops with the same one wait
                                   * for each other */

  pnut_job_run_t run;
  CODE bool (*step)(FAR struct mesh_files_op_s *op);  /* False at the end */

  mesh_files_done_t done;
  mesh_files_about_t on_about;
  mesh_files_nodes_t on_nodes;
  mesh_files_next_t on_next;
  FAR void *arg;
  int ret;

  char mesh[64];
  char path[FILES_PATH_MAX];
  char temp[FILES_TEMP_MAX];      /* The new file, while it is there */

  /* About records read */

  bool listed;
  bool more;                      /* There are others than those found */
  uint8_t nfound;
  uint8_t at;
  char found[MESH_FILES_MESHES + 1][MESH_FILES_DIGITS];
  int about_ret;
  FAR pnut_mesh_about_record_t *about;

  /* Nodes */

  struct files_reader_s reader;
  FAR pnut_mesh_node_record_t *nodes;
  size_t n;                       /* In this piece */
  uint32_t passed;                /* Up to it, and with it */
  uint32_t count;                 /* In the whole file, at least */
  uint32_t place;
  bool last;                      /* This piece is the file's last */

  /* A file written */

  int fd;
  FAR uint8_t *buf;               /* Frames */
  size_t size;
  size_t len;
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* CRC-32 (IEEE), bit by bit: the files are small and written seldom */

static uint32_t files_crc(FAR const uint8_t *p, size_t len)
{
  uint32_t crc = UINT32_MAX;
  int bit;

  for (; len > 0; len--)
    {
      crc ^= *p++;
      for (bit = 0; bit < 8; bit++)
        {
          crc = (crc >> 1) ^ (crc & 1 ? UINT32_C(0xedb88320) : 0);
        }
    }

  return ~crc;
}

static void files_path(FAR struct mesh_files_op_s *op,
                       FAR const char *digits, FAR const char *kind)
{
  snprintf(op->path, sizeof(op->path), "%s/%s%s", op->files->dir, digits,
           kind);
}

/****************************************************************************
 * Name: files_open, files_close
 *
 * Description:
 *   A file to read; the one beside it when it is gone: NuttX removes the
 *   old file before it renames the new one, and the power may go between
 *   the two.
 *
 ****************************************************************************/

static int files_open(FAR struct files_reader_s *r, FAR const char *path)
{
  char temp[FILES_TEMP_MAX];
  int ret;

  memset(r, 0, sizeof(*r));
  r->fd = open(path, O_RDONLY | O_CLOEXEC);
  if (r->fd < 0 && errno == ENOENT)
    {
      snprintf(temp, sizeof(temp), "%s" PNUT_FILE_NEW, path);
      r->beside = true;
      r->fd     = open(temp, O_RDONLY | O_CLOEXEC);
    }

  if (r->fd < 0)
    {
      return -errno;
    }

  r->size = FILES_READ;
  r->buf  = malloc(r->size);
  if (r->buf == NULL)
    {
      ret = -ENOMEM;
      close(r->fd);
      r->fd = -1;
      return ret;
    }

  return OK;
}

static void files_close(FAR struct files_reader_s *r)
{
  if (r->fd >= 0)
    {
      close(r->fd);
      r->fd = -1;
    }

  free(r->buf);
  r->buf = NULL;
}

/* So many bytes from r->at on, fewer only at the file's end: zero, or a
 * negated errno value
 */

static int files_fill(FAR struct files_reader_s *r, size_t need)
{
  FAR uint8_t *buf;
  ssize_t n;

  if (r->have - r->at >= need)
    {
      return OK;
    }

  memmove(r->buf, r->buf + r->at, r->have - r->at);
  r->have -= r->at;
  r->at    = 0;

  if (need > r->size)
    {
      buf = realloc(r->buf, need);
      if (buf == NULL)
        {
          return -ENOMEM;
        }

      r->buf  = buf;
      r->size = need;
    }

  while (r->have < need)
    {
      n = read(r->fd, r->buf + r->have, r->size - r->have);
      if (n < 0 && errno == EINTR)
        {
          continue;
        }

      if (n < 0)
        {
          return -errno;
        }

      if (n == 0)
        {
          break;
        }

      r->have += n;
    }

  return OK;
}

/****************************************************************************
 * Name: files_frame
 *
 * Description:
 *   The next frame's record, in the reader's buffer until the next call.
 *
 * Returned Value:
 *   Zero (OK); -ENODATA where the file ends; -EBADMSG for one damaged or
 *   cut short; another negated errno value.
 *
 ****************************************************************************/

static int files_frame(FAR struct files_reader_s *r,
                       FAR pb_istream_t *record)
{
  FAR const uint8_t *p;
  uint32_t crc;
  size_t len;
  int ret;

  ret = files_fill(r, FILES_LENGTH);
  if (ret < 0)
    {
      return ret;
    }

  if (r->have - r->at < FILES_LENGTH)
    {
      return r->have == r->at ? -ENODATA : -EBADMSG;
    }

  len = r->buf[r->at] | (size_t)r->buf[r->at + 1] << 8;
  ret = files_fill(r, len + FILES_EXTRA);
  if (ret < 0)
    {
      return ret;
    }

  if (r->have - r->at < len + FILES_EXTRA)
    {
      return -EBADMSG;
    }

  p   = r->buf + r->at + FILES_LENGTH + len;
  crc = p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
        (uint32_t)p[3] << 24;
  p   = r->buf + r->at;
  if (crc != files_crc(p, len + FILES_LENGTH))
    {
      return -EBADMSG;
    }

  *record = pb_istream_from_buffer(p + FILES_LENGTH, len);
  r->at  += len + FILES_EXTRA;
  return OK;
}

/****************************************************************************
 * Name: files_first
 *
 * Description:
 *   A file's first record, if this system may read it.  Its version is its
 *   first field, and is read by itself: the rest of a newer one may be
 *   anything.
 *
 * Returned Value:
 *   As files_frame(), but -EBADMSG for a file with nothing in it; -ENOTSUP
 *   for a higher version.
 *
 ****************************************************************************/

static int files_first(FAR struct files_reader_s *r,
                       FAR pb_istream_t *record)
{
  pb_istream_t stream;
  pb_wire_type_t type;
  uint32_t version = 0;
  uint32_t tag;
  bool eof;
  int ret;

  ret = files_frame(r, record);
  if (ret < 0)
    {
      return ret == -ENODATA ? -EBADMSG : ret;
    }

  stream = *record;
  if (!pb_decode_tag(&stream, &type, &tag, &eof) || type != PB_WT_VARINT ||
      tag != PNUT_MESH_NODES_HEAD_VERSION_TAG ||
      !pb_decode_varint32(&stream, &version) || version == 0)
    {
      return -EBADMSG;
    }

  return version > FILES_VERSION ? -ENOTSUP : OK;
}

/* A record's frame added to an op's buffer */

static int files_put(FAR struct mesh_files_op_s *op,
                     FAR const pb_msgdesc_t *fields, FAR const void *msg)
{
  FAR uint8_t *p = op->buf + op->len;
  pb_ostream_t stream;
  uint32_t crc;
  size_t len;

  if (op->size - op->len < FILES_EXTRA)
    {
      return -E2BIG;
    }

  stream = pb_ostream_from_buffer(p + FILES_LENGTH,
                                  op->size - op->len - FILES_EXTRA);
  if (!pb_encode(&stream, fields, msg))
    {
      return -E2BIG;
    }

  len  = stream.bytes_written;
  p[0] = (uint8_t)len;
  p[1] = (uint8_t)(len >> 8);
  crc  = files_crc(p, len + FILES_LENGTH);
  p   += len + FILES_LENGTH;
  p[0] = (uint8_t)crc;
  p[1] = (uint8_t)(crc >> 8);
  p[2] = (uint8_t)(crc >> 16);
  p[3] = (uint8_t)(crc >> 24);
  op->len += len + FILES_EXTRA;
  return OK;
}

/****************************************************************************
 * Name: files_begin
 *
 * Description:
 *   The new file opened, beside the old one, on the worker.  Not where the
 *   old one is a newer system's, or cannot be read to tell; and one that is
 *   there only beside its place is the last good one, and goes there first.
 *
 ****************************************************************************/

static int files_begin(FAR struct mesh_files_op_s *op)
{
  struct files_reader_s reader;
  char temp[FILES_TEMP_MAX];
  pb_istream_t record;
  int ret;

  ret = files_open(&reader, op->path);
  if (ret == OK)
    {
      ret = files_first(&reader, &record);
      files_close(&reader);
    }

  if (ret < 0 && ret != -ENOENT && ret != -EBADMSG)
    {
      return ret;
    }

  if (ret == OK && reader.beside)
    {
      snprintf(temp, sizeof(temp), "%s" PNUT_FILE_NEW, op->path);
      if (rename(temp, op->path) < 0)
        {
          return -errno;
        }
    }

  op->fd = pnut_file_open_new(op->path, op->temp, sizeof(op->temp));
  if (op->fd < 0)
    {
      op->temp[0] = '\0';
      return op->fd;
    }

  return OK;
}

/* The new file put in the old one's place.  Where that fails after NuttX
 * removed the old one, the new one is the only copy, and stays.
 */

static int files_commit(FAR struct mesh_files_op_s *op)
{
  int ret = pnut_file_close_new(op->fd);

  op->fd = -1;
  if (ret < 0)
    {
      return ret;
    }

  if (rename(op->temp, op->path) < 0)
    {
      ret = -errno;
      if (access(op->path, F_OK) == 0)
        {
          return ret;
        }
    }

  op->temp[0] = '\0';
  return ret;
}

/* What an op has open closed, and its new file, not whole, removed */

static void files_abandon(FAR struct mesh_files_op_s *op)
{
  files_close(&op->reader);
  if (op->fd >= 0)
    {
      close(op->fd);
      op->fd = -1;
    }

  if (op->temp[0] != '\0')
    {
      unlink(op->temp);
      op->temp[0] = '\0';
    }
}

/****************************************************************************
 * Name: files_list
 *
 * Description:
 *   The about records there are, by their files' names, as many as there is
 *   room for; one that is only beside its place too.
 *
 ****************************************************************************/

static int files_list(FAR struct mesh_files_op_s *op)
{
  FAR struct dirent *entry;
  FAR const char *rest;
  FAR DIR *dir;
  int ret = OK;
  int i;

  dir = opendir(op->files->dir);
  if (dir == NULL)
    {
      return errno == ENOENT ? OK : -errno;
    }

  while (op->nfound <= MESH_FILES_MESHES)
    {
      errno = 0;
      entry = readdir(dir);
      if (entry == NULL)
        {
          ret = -errno;
          break;
        }

      if (strspn(entry->d_name, "0123456789abcdef") != MESH_FILES_DIGITS - 1)
        {
          continue;
        }

      rest = entry->d_name + MESH_FILES_DIGITS - 1;
      if (strcmp(rest, FILES_ABOUT) != 0 &&
          strcmp(rest, FILES_ABOUT PNUT_FILE_NEW) != 0)
        {
          continue;
        }

      strlcpy(op->found[op->nfound], entry->d_name, MESH_FILES_DIGITS);
      for (i = 0; strcmp(op->found[i], op->found[op->nfound]) != 0; i++)
        {
        }

      if (i == op->nfound)
        {
          op->nfound++;
        }
    }

  closedir(dir);
  if (op->nfound > MESH_FILES_MESHES)
    {
      op->more   = true;
      op->nfound = MESH_FILES_MESHES;
    }

  return ret;
}

/* An about record, and that it is in its own file */

static int files_about(FAR struct mesh_files_op_s *op)
{
  char digits[MESH_FILES_DIGITS];
  struct files_reader_s reader;
  pb_istream_t record;
  int ret;

  memset(op->about, 0, sizeof(*op->about));
  files_path(op, op->found[op->at], FILES_ABOUT);
  ret = files_open(&reader, op->path);
  if (ret < 0)
    {
      return ret;
    }

  ret = files_first(&reader, &record);
  if (ret == OK &&
      !pb_decode(&record, PNUT_MESH_ABOUT_RECORD_FIELDS, op->about))
    {
      ret = -EBADMSG;
    }

  files_close(&reader);
  if (ret == OK)
    {
      mesh_files_digits(op->about->mesh, digits);
      ret = strcmp(digits, op->found[op->at]) == 0 ? OK : -EBADMSG;
    }

  return ret;
}

static void files_abouts_run(FAR void *arg)
{
  FAR struct mesh_files_op_s *op = arg;

  if (!op->listed)
    {
      op->listed = true;
      op->ret    = files_list(op);
    }

  if (op->ret == OK && op->at < op->nfound)
    {
      op->about_ret = files_about(op);
    }
}

static bool files_abouts_step(FAR struct mesh_files_op_s *op)
{
  if (op->ret == OK && op->at < op->nfound)
    {
      op->on_about(op->arg, op->found[op->at], op->about_ret,
                   op->about_ret == OK ? op->about : NULL);
      op->at++;
    }

  if (op->ret == OK && op->at < op->nfound)
    {
      return true;
    }

  if (op->ret == OK && op->more)
    {
      op->ret = -E2BIG;
    }

  return false;
}

/* The next piece of the nodes read, on the worker.  There may be more than
 * the head tells of (files_take()), never fewer.
 */

static void files_read_run(FAR void *arg)
{
  FAR struct mesh_files_op_s *op = arg;
  pnut_mesh_nodes_head_t head;
  pb_istream_t record;

  memset(op->nodes, 0, MESH_FILES_PIECE * sizeof(op->nodes[0]));
  op->n = 0;
  if (op->passed == 0)
    {
      op->ret = files_open(&op->reader, op->path);
      if (op->ret == OK)
        {
          op->ret = files_first(&op->reader, &record);
        }

      if (op->ret == OK)
        {
          if (!pb_decode(&record, PNUT_MESH_NODES_HEAD_FIELDS, &head))
            {
              op->ret = -EBADMSG;
            }
          else if (strcmp(head.mesh, op->mesh) != 0)
            {
              op->ret = -ESTALE;
            }
          else
            {
              op->count = head.count;
            }
        }
    }

  while (op->ret == OK && op->n < MESH_FILES_PIECE)
    {
      op->ret = files_frame(&op->reader, &record);
      if (op->ret == -ENODATA)
        {
          op->last = true;
          op->ret  = op->passed < op->count ? -EBADMSG : OK;
          break;
        }

      if (op->ret == OK && !pb_decode(&record, PNUT_MESH_NODE_RECORD_FIELDS,
                                      &op->nodes[op->n]))
        {
          op->ret = -EBADMSG;
        }

      if (op->ret == OK)
        {
          op->n++;
          op->passed++;
        }
    }

  if (op->ret < 0 || op->last)
    {
      files_close(&op->reader);
    }
}

static bool files_read_step(FAR struct mesh_files_op_s *op)
{
  if (op->n > 0)
    {
      op->on_nodes(op->arg, op->nodes, op->n);
    }

  return op->ret == OK && !op->last;
}

/* The next piece written, on the worker: what the buffer has already, the
 * head or an about record, and the nodes
 */

static void files_write_run(FAR void *arg)
{
  FAR struct mesh_files_op_s *op = arg;
  size_t i;

  if (op->ret == OK && op->fd < 0)
    {
      op->ret = files_begin(op);
    }

  for (i = 0; op->ret == OK && i < op->n; i++)
    {
      op->ret = files_put(op, PNUT_MESH_NODE_RECORD_FIELDS, &op->nodes[i]);
    }

  if (op->ret == OK)
    {
      op->ret = pnut_file_write(op->fd, op->buf, op->len);
      op->len = 0;
    }

  if (op->ret == OK && op->last)
    {
      op->ret = files_commit(op);
    }

  if (op->ret < 0)
    {
      files_abandon(op);
    }
}

/* The next piece's nodes taken, up to the table's end, wherever it is by
 * now: a node added meanwhile may have come before others.  The head is
 * written already and tells of so many, so fewer are an error, for the
 * worker to end with.
 */

static void files_take(FAR struct mesh_files_op_s *op)
{
  op->n       = op->on_next(op->arg, &op->place, op->nodes,
                            MESH_FILES_PIECE);
  op->passed += op->n;
  op->last    = op->n < MESH_FILES_PIECE;
  if (op->last && op->passed < op->count)
    {
      op->ret = -EAGAIN;
    }
}

static bool files_write_step(FAR struct mesh_files_op_s *op)
{
  if (op->ret < 0 || op->last)
    {
      return false;
    }

  files_take(op);
  return true;
}

/* An op given back, with those that wait for it */

static void files_free(FAR struct mesh_files_op_s *op)
{
  FAR struct mesh_files_op_s *after;

  for (; op != NULL; op = after)
    {
      after = op->after;
      files_abandon(op);
      free(op->about);
      free(op->nodes);
      free(op->buf);
      free(op);
    }
}

static void files_drop(FAR void *arg)
{
  files_free(arg);
}

static void files_ran(FAR struct pnut_loop_s *loop, FAR void *arg);

static int files_submit(FAR struct mesh_files_op_s *op)
{
  return pnut_job_submit_drop(op->files->loop, op->run, files_ran,
                              files_drop, op);
}

/****************************************************************************
 * Name: files_ran
 *
 * Description:
 *   An op's job has run.  At its end it is answered, and the one that waits
 *   for it begins; so on for one whose job is refused.  Its answer comes
 *   while it is still in the list, so that a call its handler makes for the
 *   same file waits behind those there.
 *
 ****************************************************************************/

static void files_ran(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct mesh_files_op_s *op = arg;
  FAR struct mesh_files_s *files = op->files;
  FAR struct mesh_files_op_s **p;
  FAR struct mesh_files_op_s *after;
  int ret;

  if (op->step(op))
    {
      ret = files_submit(op);
      if (ret == OK)
        {
          return;
        }

      op->ret = ret;
    }

  while (op != NULL)
    {
      files_abandon(op);
      op->done(op->arg, op->ret);

      for (p = &files->ops; *p != op; p = &(*p)->next)
        {
        }

      after     = op->after;
      op->after = NULL;
      if (after != NULL)
        {
          after->next = op->next;
          *p          = after;
        }
      else
        {
          *p = op->next;
        }

      files_free(op);
      op = after;
      if (op != NULL)
        {
          ret = files_submit(op);
          if (ret == OK)
            {
              return;
            }

          op->ret = ret;
        }
    }
}

/* An op begun, or put behind the last of the same file; it is freed where
 * it cannot be
 */

static int files_begin_op(FAR struct mesh_files_op_s *op)
{
  FAR struct mesh_files_s *files = op->files;
  FAR struct mesh_files_op_s *other;
  int ret;

  for (other = files->ops; other != NULL; other = other->next)
    {
      if (strcmp(other->key, op->key) == 0)
        {
          while (other->after != NULL)
            {
              other = other->after;
            }

          other->after = op;
          return OK;
        }
    }

  ret = files_submit(op);
  if (ret < 0)
    {
      files_free(op);
      return ret;
    }

  op->next   = files->ops;
  files->ops = op;
  return OK;
}

/****************************************************************************
 * Name: files_new
 *
 * Description:
 *   An op, with nothing open.
 *
 * Input Parameters:
 *   mesh - Whose file; NULL for all about records.
 *   kind - FILES_ABOUT or FILES_NODES.
 *   opp  - Where to return it.
 *
 ****************************************************************************/

static int files_new(FAR struct mesh_files_s *files, FAR const char *mesh,
                     FAR const char *kind, mesh_files_done_t done,
                     FAR void *arg, FAR struct mesh_files_op_s **opp)
{
  char digits[MESH_FILES_DIGITS] = "";
  FAR struct mesh_files_op_s *op;

  if (strlen(files->dir) >= MESH_FILES_DIR_MAX)
    {
      return -ENAMETOOLONG;
    }

  if (mesh != NULL && (mesh[0] == '\0' || strlen(mesh) >= sizeof(op->mesh)))
    {
      return -EINVAL;
    }

  op = calloc(1, sizeof(*op));
  if (op == NULL)
    {
      return -ENOMEM;
    }

  op->files     = files;
  op->done      = done;
  op->arg       = arg;
  op->fd        = -1;
  op->reader.fd = -1;
  if (mesh != NULL)
    {
      strlcpy(op->mesh, mesh, sizeof(op->mesh));
      mesh_files_digits(mesh, digits);
      files_path(op, digits, kind);
    }

  /* All about records are one file here: they are read together */

  strlcpy(op->key, strcmp(kind, FILES_NODES) == 0 ? digits : "about",
          sizeof(op->key));
  *opp = op;
  return OK;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void mesh_files_init(FAR struct mesh_files_s *files,
                     FAR struct pnut_loop_s *loop, FAR const char *dir)
{
  files->loop = loop;
  files->dir  = dir;
  files->ops  = NULL;
}

void mesh_files_digits(FAR const char *mesh, FAR char *digits)
{
  uint8_t hash[PNUT_SHA256_BYTES];

  pnut_sha256(mesh, strlen(mesh), hash);
  snprintf(digits, MESH_FILES_DIGITS, "%02x%02x%02x%02x", hash[0], hash[1],
           hash[2], hash[3]);
}

int mesh_files_read_abouts(FAR struct mesh_files_s *files,
                           mesh_files_about_t about, mesh_files_done_t done,
                           FAR void *arg)
{
  FAR struct mesh_files_op_s *op;
  int ret;

  ret = files_new(files, NULL, FILES_ABOUT, done, arg, &op);
  if (ret < 0)
    {
      return ret;
    }

  op->run      = files_abouts_run;
  op->step     = files_abouts_step;
  op->on_about = about;
  op->about    = malloc(sizeof(*op->about));
  if (op->about == NULL)
    {
      files_free(op);
      return -ENOMEM;
    }

  return files_begin_op(op);
}

int mesh_files_write_about(FAR struct mesh_files_s *files,
                           FAR const pnut_mesh_about_record_t *about,
                           mesh_files_done_t done, FAR void *arg)
{
  FAR struct mesh_files_op_s *op;
  int ret;

  ret = files_new(files, about->mesh, FILES_ABOUT, done, arg, &op);
  if (ret < 0)
    {
      return ret;
    }

  op->run   = files_write_run;
  op->step  = files_write_step;
  op->last  = true;
  op->size  = PNUT_MESH_ABOUT_RECORD_SIZE + FILES_EXTRA;
  op->buf   = malloc(op->size);
  op->about = malloc(sizeof(*op->about));
  if (op->buf == NULL || op->about == NULL)
    {
      files_free(op);
      return -ENOMEM;
    }

  *op->about         = *about;
  op->about->version = FILES_VERSION;
  ret = files_put(op, PNUT_MESH_ABOUT_RECORD_FIELDS, op->about);
  if (ret < 0)
    {
      files_free(op);
      return ret;
    }

  return files_begin_op(op);
}

int mesh_files_read_nodes(FAR struct mesh_files_s *files,
                          FAR const char *mesh, mesh_files_nodes_t nodes,
                          mesh_files_done_t done, FAR void *arg)
{
  FAR struct mesh_files_op_s *op;
  int ret;

  ret = files_new(files, mesh, FILES_NODES, done, arg, &op);
  if (ret < 0)
    {
      return ret;
    }

  op->run      = files_read_run;
  op->step     = files_read_step;
  op->on_nodes = nodes;
  op->nodes    = malloc(MESH_FILES_PIECE * sizeof(op->nodes[0]));
  if (op->nodes == NULL)
    {
      files_free(op);
      return -ENOMEM;
    }

  return files_begin_op(op);
}

int mesh_files_write_nodes(FAR struct mesh_files_s *files,
                           FAR const char *mesh, uint32_t count,
                           mesh_files_next_t next, mesh_files_done_t done,
                           FAR void *arg)
{
  FAR struct mesh_files_op_s *op;
  pnut_mesh_nodes_head_t head;
  int ret;

  ret = files_new(files, mesh, FILES_NODES, done, arg, &op);
  if (ret < 0)
    {
      return ret;
    }

  op->run     = files_write_run;
  op->step    = files_write_step;
  op->on_next = next;
  op->count   = count;
  op->nodes   = malloc(MESH_FILES_PIECE * sizeof(op->nodes[0]));
  op->size    = FILES_ROOM;
  op->buf     = malloc(op->size);
  if (op->nodes == NULL || op->buf == NULL)
    {
      files_free(op);
      return -ENOMEM;
    }

  memset(&head, 0, sizeof(head));
  head.version = FILES_VERSION;
  head.count   = count;
  strlcpy(head.mesh, mesh, sizeof(head.mesh));
  ret = files_put(op, PNUT_MESH_NODES_HEAD_FIELDS, &head);
  if (ret < 0)
    {
      files_free(op);
      return ret;
    }

  files_take(op);
  return files_begin_op(op);
}
