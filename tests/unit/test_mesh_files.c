/****************************************************************************
 * pnut-os/tests/unit/test_mesh_files.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The mesh layer's files (RFC 0039), on a real loop and its worker, in a
 * folder of the test's own: what is written is read; damaged anywhere, cut
 * short, or of a newer system; a write that fails, a table that changes
 * while it is written, and a program that stops in the middle.  fsync(),
 * rename() and read() are the test's (__wrap_fsync() and so on), to fail as
 * a disk does.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include <cmocka.h>
#include <pb_encode.h>

#include <pnut/loop.h>
#include <pnut/timer.h>
#include <pnut/worker.h>

#include "mesh_files.h"
#include "mesh_nodes.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define ONE          "org.example.mesh.one"
#define ONE_DIGITS   "10dbde11"
#define TWO          "org.example.mesh.two"
#define TWO_DIGITS   "730e258b"

/* Two made-up ids with the same digits */

#define SAME_A       "org.example.mesh.n60951"
#define SAME_B       "org.example.mesh.n73770"
#define SAME_DIGITS  "acfbf165"

#define NODES        400
#define FILE_MAX     80000

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct files_s
{
  FAR struct pnut_loop_s *loop;
  struct mesh_files_s files;
  char dir[64];

  int waiting;                    /* Calls not answered yet */
  int answers;
  int table_at;                   /* The table's write was answered then */
  int ret[8];                     /* Theirs, in their order */

  int nabouts;
  struct
  {
    char digits[MESH_FILES_DIGITS];
    int ret;
    pnut_mesh_about_record_t about;
  }
  abouts[MESH_FILES_MESHES + 1];

  /* The nodes to write, and those read */

  pnut_mesh_node_record_t give[NODES];
  uint32_t ngive;
  int asked;                      /* Pieces asked for */
  int shrink;                     /* At this piece the table is shorter */
  int grow;                       /* At this one, longer */
  pnut_mesh_node_record_t got[NODES];
  uint32_t ngot;
  int pieces;

  struct mesh_nodes_s table;
  uint8_t bytes[FILE_MAX];        /* A file's */
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static int g_fsync_err;
static int g_fsyncs;
static int g_rename_err;
static bool g_rename_removes;     /* The old file is gone all the same */
static int g_read_err;
static bool g_read_little;        /* A few bytes at a time, after a signal */
static int g_reads;

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

int __real_fsync(int fd);
int __wrap_fsync(int fd);
int __real_rename(const char *from, const char *to);
int __wrap_rename(const char *from, const char *to);
ssize_t __real_read(int fd, void *buf, size_t count);
ssize_t __wrap_read(int fd, void *buf, size_t count);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

int __wrap_fsync(int fd)
{
  g_fsyncs++;
  if (g_fsync_err != 0)
    {
      errno = g_fsync_err;
      return -1;
    }

  return __real_fsync(fd);
}

int __wrap_rename(const char *from, const char *to)
{
  if (g_rename_err != 0)
    {
      if (g_rename_removes)
        {
          unlink(to);
        }

      errno = g_rename_err;
      return -1;
    }

  return __real_rename(from, to);
}

/* A file's alone: the loop reads its own descriptors as ever */

ssize_t __wrap_read(int fd, void *buf, size_t count)
{
  struct stat st;

  if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode))
    {
      return __real_read(fd, buf, count);
    }

  if (g_read_err != 0)
    {
      errno = g_read_err;
      return -1;
    }

  if (g_read_little && g_reads++ % 2 == 0)
    {
      errno = EINTR;
      return -1;
    }

  return __real_read(fd, buf, g_read_little && count > 7 ? 7 : count);
}

static FAR const char *path_of(FAR struct files_s *t, FAR const char *name)
{
  static char path[4][128];
  static int at;

  at = (at + 1) % 4;
  snprintf(path[at], sizeof(path[at]), "%s/%s", t->dir, name);
  return path[at];
}

static size_t read_all(FAR struct files_s *t, FAR const char *name)
{
  FAR FILE *file = fopen(path_of(t, name), "r");
  size_t n;

  assert_non_null(file);
  n = fread(t->bytes, 1, sizeof(t->bytes), file);
  assert_true(n < sizeof(t->bytes));
  fclose(file);
  return n;
}

static void write_all(FAR struct files_s *t, FAR const char *name,
                      FAR const void *data, size_t len)
{
  FAR FILE *file = fopen(path_of(t, name), "w");

  assert_non_null(file);
  assert_int_equal(fwrite(data, 1, len, file), len);
  assert_int_equal(fclose(file), 0);
}

static bool there(FAR struct files_s *t, FAR const char *name)
{
  return access(path_of(t, name), F_OK) == 0;
}

/* The handlers */

static void on_done(FAR void *arg, int ret)
{
  FAR struct files_s *t = arg;

  assert_true(t->waiting > 0);
  assert_true(t->answers < 8);
  t->ret[t->answers++] = ret;
  if (--t->waiting == 0)
    {
      pnut_loop_stop(t->loop, 0);
    }
}

static void on_table(FAR void *arg, int ret)
{
  FAR struct files_s *t = arg;

  t->table_at = t->answers;
  on_done(t, ret);
}

static void on_about(FAR void *arg, FAR const char *digits, int ret,
                     FAR const pnut_mesh_about_record_t *about)
{
  FAR struct files_s *t = arg;

  assert_true(t->nabouts <= MESH_FILES_MESHES);
  assert_int_equal(strlen(digits), 8);
  strcpy(t->abouts[t->nabouts].digits, digits);
  t->abouts[t->nabouts].ret = ret;
  assert_int_equal(about != NULL, ret == 0);
  if (about != NULL)
    {
      t->abouts[t->nabouts].about = *about;
    }

  t->nabouts++;
}

static void on_nodes(FAR void *arg, FAR const pnut_mesh_node_record_t *nodes,
                     size_t count)
{
  FAR struct files_s *t = arg;

  assert_in_range(count, 1, 32);
  assert_true(t->ngot + count <= NODES);
  memcpy(&t->got[t->ngot], nodes, count * sizeof(*nodes));
  t->ngot += count;
  t->pieces++;
}

static size_t next_nodes(FAR void *arg, FAR uint32_t *place,
                         FAR pnut_mesh_node_record_t *nodes, size_t max)
{
  FAR struct files_s *t = arg;
  size_t n = 0;

  assert_in_range(max, 1, 32);
  t->asked++;
  if (t->asked == t->shrink)
    {
      t->ngive--;
    }

  if (t->asked == t->grow)
    {
      t->ngive++;
    }

  while (*place < t->ngive && n < max)
    {
      nodes[n++] = t->give[(*place)++];
    }

  return n;
}

static void on_timeout(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_loop_stop(loop, -ETIMEDOUT);
}

/* Until every call made has its answer, the last one's returned */

static int answered(FAR struct files_s *t)
{
  FAR struct pnut_timer_s *timer;

  assert_int_equal(pnut_timer_start(t->loop, 10000, 0, on_timeout, NULL,
                                    &timer), 0);
  assert_int_equal(pnut_loop_run(t->loop), 0);
  pnut_timer_cancel(t->loop, timer);
  assert_int_equal(t->waiting, 0);
  return t->ret[t->answers - 1];
}

/* A call made: to be answered, never at once */

static void called(FAR struct files_s *t, int ret)
{
  assert_int_equal(ret, 0);
  if (t->waiting++ == 0)
    {
      t->answers = 0;
    }
}

static void ask_abouts(FAR struct files_s *t)
{
  t->nabouts = 0;
  called(t, mesh_files_read_abouts(&t->files, on_about, on_done, t));
}

static int read_abouts(FAR struct files_s *t)
{
  ask_abouts(t);
  assert_int_equal(t->nabouts, 0);
  return answered(t);
}

static void ask_about(FAR struct files_s *t,
                      FAR const pnut_mesh_about_record_t *about)
{
  called(t, mesh_files_write_about(&t->files, about, on_done, t));
}

static int write_about(FAR struct files_s *t,
                       FAR const pnut_mesh_about_record_t *about)
{
  ask_about(t, about);
  return answered(t);
}

static void ask_nodes(FAR struct files_s *t, FAR const char *mesh)
{
  t->ngot   = 0;
  t->pieces = 0;
  called(t, mesh_files_read_nodes(&t->files, mesh, on_nodes, on_done, t));
}

static int read_nodes(FAR struct files_s *t, FAR const char *mesh)
{
  ask_nodes(t, mesh);
  assert_int_equal(t->ngot, 0);
  return answered(t);
}

static void ask_write(FAR struct files_s *t, FAR const char *mesh,
                      uint32_t count)
{
  t->ngive = count;
  t->asked = 0;
  called(t, mesh_files_write_nodes(&t->files, mesh, count, next_nodes,
                                   on_table, t));
}

static int write_nodes(FAR struct files_s *t, FAR const char *mesh,
                       uint32_t count)
{
  ask_write(t, mesh, count);
  return answered(t);
}

/* An about record with everything in it, as long as it may be or not */

static void make_about(FAR pnut_mesh_about_record_t *about,
                       FAR const char *mesh, bool longest)
{
  int i;

  memset(about, 0, sizeof(*about));
  strcpy(about->mesh, mesh);
  strcpy(about->network, "Example");
  strcpy(about->tag, "EX");
  about->direct_max     = 160;
  about->direct_receipt = 1;
  about->group_max      = 152;
  about->channels_max   = 32;
  strcpy(about->id, "0123456789abcdef");
  strcpy(about->node, "0123");
  strcpy(about->name, "M-0123");
  about->advert_last    = 1800000000;
  about->advert_mesh    = 1799990000;
  about->text_last      = 1800000100;
  about->channels_count = 2;
  strcpy(about->channels[0].id, "ch:0123456789abcdef");
  strcpy(about->channels[0].name, "Made up");
  strcpy(about->channels[1].id, "ch:fedcba9876543210");
  strcpy(about->channels[1].name, "#example");
  about->channels[1].kind = PNUT_MESH_CHANNEL_KIND_NAMED;

  if (longest)
    {
      memset(about->id, 'e', sizeof(about->id) - 1);
      memset(about->name, 'n', sizeof(about->name) - 1);
      memset(about->own_name, 'o', sizeof(about->own_name) - 1);
      about->channels_count = 32;
      for (i = 0; i < 32; i++)
        {
          memset(about->channels[i].id, 'a' + i % 26,
                 sizeof(about->channels[i].id) - 1);
          memset(about->channels[i].name, 'A' + i % 26,
                 sizeof(about->channels[i].name) - 1);
          about->channels[i].kind = PNUT_MESH_CHANNEL_KIND_PRIVATE;
        }
    }
}

static void assert_about(FAR const pnut_mesh_about_record_t *got,
                         FAR const pnut_mesh_about_record_t *wrote)
{
  pnut_mesh_about_record_t want = *wrote;

  want.version = 1;
  assert_memory_equal(got, &want, sizeof(want));
}

static void assert_got(FAR struct files_s *t, uint32_t count)
{
  assert_int_equal(t->ngot, count);
  assert_memory_equal(t->got, t->give, count * sizeof(t->got[0]));
}

/* A frame as the files have it, by another way than theirs: the length in
 * 2 bytes, the record, a CRC-32 of both, the least byte first; extra bytes
 * may follow the record's fields within it
 */

static uint32_t crc_of(FAR const uint8_t *p, size_t len)
{
  uint32_t table[256];
  uint32_t crc = UINT32_MAX;
  uint32_t c;
  int i;
  int k;

  for (i = 0; i < 256; i++)
    {
      c = (uint32_t)i;
      for (k = 0; k < 8; k++)
        {
          c = c & 1 ? UINT32_C(0xedb88320) ^ (c >> 1) : c >> 1;
        }

      table[i] = c;
    }

  while (len-- > 0)
    {
      crc = table[(crc ^ *p++) & 0xff] ^ (crc >> 8);
    }

  return ~crc;
}

static size_t frame(FAR uint8_t *out, FAR const pb_msgdesc_t *fields,
                    FAR const void *msg, FAR const void *extra, size_t len)
{
  pb_ostream_t stream = pb_ostream_from_buffer(out + 2, 4096);
  uint32_t crc;
  size_t n;

  assert_true(pb_encode(&stream, fields, msg));
  n = stream.bytes_written;
  if (len > 0)
    {
      memcpy(out + 2 + n, extra, len);
      n += len;
    }

  out[0] = (uint8_t)n;
  out[1] = (uint8_t)(n >> 8);
  crc    = crc_of(out, n + 2);
  out[n + 2] = (uint8_t)crc;
  out[n + 3] = (uint8_t)(crc >> 8);
  out[n + 4] = (uint8_t)(crc >> 16);
  out[n + 5] = (uint8_t)(crc >> 24);
  return n + 6;
}

/* A field no message has, its number 200, of size bytes */

static size_t strange_field(FAR uint8_t *out, uint16_t size)
{
  out[0] = 0xc2;
  out[1] = 0x0c;
  out[2] = (uint8_t)(size & 0x7f) | 0x80;
  out[3] = (uint8_t)(size >> 7) | 0x80;
  out[4] = (uint8_t)(size >> 14);
  memset(out + 5, 'x', size);
  return size + 5;
}

static int files_setup(void **state)
{
  FAR struct files_s *t = calloc(1, sizeof(*t));
  FAR pnut_mesh_node_record_t *r;
  struct pnut_loop_config_s config;
  int i;

  assert_non_null(t);
  strcpy(t->dir, "/tmp/pnut-meshfiles-XXXXXX");
  assert_non_null(mkdtemp(t->dir));

  pnut_loop_defaults(&config);
  config.rundir  = t->dir;
  config.workers = 1;
  assert_int_equal(pnut_loop_create(&config, &t->loop), 0);
  mesh_files_init(&t->files, t->loop, t->dir);

  for (i = 0; i < NODES; i++)
    {
      r = &t->give[i];
      r->has_node = true;
      snprintf(r->node.id, sizeof(r->node.id), "%064x", i + 1);
      snprintf(r->node.name, sizeof(r->node.name), "Node %d", i + 1);
      r->node.kind         = i % 5;
      r->node.heard        = 1800000000 + i;
      r->node.has_hops     = i % 2 != 0;
      r->node.hops         = i % 2 != 0 ? i % 7 : 0;
      r->node.has_rssi_dbm = true;
      r->node.rssi_dbm     = -30 - i % 90;
      r->node.has_snr_cdb  = i % 3 != 0;
      r->node.snr_cdb      = i % 3 != 0 ? 25 * (i % 60) - 1000 : 0;
      r->node.contact      = i % 10 == 0;
      r->node.key_changed  = i % 50 == 0;
      r->node.order        = 0x01000001 + i;
      r->announced         = 1700000000 + i;
      r->talked            = i % 4 == 0 ? 1790000000 + i : 0;
    }

  g_fsync_err   = 0;
  g_fsyncs      = 0;
  g_rename_err  = 0;
  g_read_err    = 0;
  g_read_little = false;
  *state = t;
  return 0;
}

static int files_teardown(void **state)
{
  FAR struct files_s *t = *state;
  FAR struct dirent *entry;
  FAR DIR *dir;

  if (t->loop != NULL)
    {
      pnut_loop_destroy(t->loop);
    }

  dir = opendir(t->dir);
  assert_non_null(dir);
  while ((entry = readdir(dir)) != NULL)
    {
      if (entry->d_name[0] != '.')
        {
          unlink(path_of(t, entry->d_name));
        }
    }

  closedir(dir);
  assert_int_equal(rmdir(t->dir), 0);
  free(t);
  return 0;
}

/****************************************************************************
 * Name: test_files_digits
 *
 * Description:
 *   The first 8 digits of the id's SHA-256, as sha256sum gives them.
 *
 ****************************************************************************/

static void test_files_digits(void **state)
{
  char digits[MESH_FILES_DIGITS];

  mesh_files_digits(ONE, digits);
  assert_string_equal(digits, ONE_DIGITS);
  mesh_files_digits(TWO, digits);
  assert_string_equal(digits, TWO_DIGITS);
  mesh_files_digits(SAME_A, digits);
  assert_string_equal(digits, SAME_DIGITS);
  mesh_files_digits(SAME_B, digits);
  assert_string_equal(digits, SAME_DIGITS);
}

/****************************************************************************
 * Name: test_files_about
 *
 * Description:
 *   About records written, and read all of them at a start; the longest
 *   there is among them; written again, the new one is read.
 *
 ****************************************************************************/

static void test_files_about(void **state)
{
  FAR struct files_s *t = *state;
  pnut_mesh_about_record_t one;
  pnut_mesh_about_record_t two;
  struct stat st;
  int i;

  /* Nothing there yet */

  assert_int_equal(read_abouts(t), 0);
  assert_int_equal(t->nabouts, 0);

  make_about(&one, ONE, false);
  make_about(&two, TWO, true);
  assert_int_equal(write_about(t, &one), 0);
  assert_int_equal(write_about(t, &two), 0);
  assert_int_equal(stat(path_of(t, ONE_DIGITS ".about"), &st), 0);
  assert_int_equal(st.st_mode & 0777, 0600);
  assert_true(there(t, TWO_DIGITS ".about"));
  assert_false(there(t, ONE_DIGITS ".about.new"));

  assert_int_equal(read_abouts(t), 0);
  assert_int_equal(t->nabouts, 2);
  for (i = 0; i < 2; i++)
    {
      assert_int_equal(t->abouts[i].ret, 0);
      if (strcmp(t->abouts[i].digits, ONE_DIGITS) == 0)
        {
          assert_about(&t->abouts[i].about, &one);
        }
      else
        {
          assert_string_equal(t->abouts[i].digits, TWO_DIGITS);
          assert_about(&t->abouts[i].about, &two);
        }
    }

  unlink(path_of(t, TWO_DIGITS ".about"));
  strcpy(one.name, "M-4567");
  assert_int_equal(write_about(t, &one), 0);
  assert_int_equal(read_abouts(t), 0);
  assert_int_equal(t->nabouts, 1);
  assert_about(&t->abouts[0].about, &one);

  one.mesh[0] = '\0';
  assert_int_equal(mesh_files_write_about(&t->files, &one, on_done, t),
                   -EINVAL);
}

/****************************************************************************
 * Name: test_files_others
 *
 * Description:
 *   What else is in the folder is not taken for an about record; and a
 *   folder that is not there has none.
 *
 ****************************************************************************/

static void test_files_others(void **state)
{
  FAR struct files_s *t = *state;
  struct mesh_files_s gone;
  char dir[96];
  int i;

  static FAR const char *const names[] =
  {
    "keys", "keys.new", ONE_DIGITS ".nodes", ONE_DIGITS, "10dbde1.about",
    "010dbde11.about", "10DBDE11.about", "10dbdeg1.about",
    ONE_DIGITS ".about.old", ONE_DIGITS ".aboutx",
    ONE_DIGITS ".about.new.new"
  };

  for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
    {
      write_all(t, names[i], "x", 1);
    }

  assert_int_equal(read_abouts(t), 0);
  assert_int_equal(t->nabouts, 0);

  snprintf(dir, sizeof(dir), "%s/none", t->dir);
  mesh_files_init(&gone, t->loop, dir);
  called(t, mesh_files_read_abouts(&gone, on_about, on_done, t));
  assert_int_equal(answered(t), 0);
  assert_int_equal(t->nabouts, 0);
  called(t, mesh_files_read_nodes(&gone, ONE, on_nodes, on_done, t));
  assert_int_equal(answered(t), -ENOENT);

  /* A folder whose name leaves no room for a file's */

  mesh_files_init(&gone, t->loop,
                  "/tmp/01234567890123456789012345678901234567890123456789"
                  "0123456789012345678901234567890123456789012345678901234");
  assert_int_equal(mesh_files_read_abouts(&gone, on_about, on_done, t),
                   -ENAMETOOLONG);
  assert_int_equal(mesh_files_read_nodes(&gone, ONE, on_nodes, on_done, t),
                   -ENAMETOOLONG);
}

/****************************************************************************
 * Name: test_files_too_many
 *
 * Description:
 *   As many about records as there is room for, one of them beside its place
 *   too, are all there are; of one more the caller hears, and has the
 *   others.
 *
 ****************************************************************************/

static void test_files_too_many(void **state)
{
  FAR struct files_s *t = *state;
  pnut_mesh_about_record_t about;
  char name[32];
  char mesh[32];
  int i;

  for (i = 0; i < MESH_FILES_MESHES; i++)
    {
      snprintf(mesh, sizeof(mesh), "org.example.mesh.n%d", i);
      make_about(&about, mesh, false);
      assert_int_equal(write_about(t, &about), 0);
    }

  mesh_files_digits(mesh, name);
  strcat(name, ".about.new");
  write_all(t, name, "x", 1);
  assert_int_equal(read_abouts(t), 0);
  assert_int_equal(t->nabouts, MESH_FILES_MESHES);

  make_about(&about, ONE, false);
  assert_int_equal(write_about(t, &about), 0);
  assert_int_equal(read_abouts(t), -E2BIG);
  assert_int_equal(t->nabouts, MESH_FILES_MESHES);
  for (i = 0; i < MESH_FILES_MESHES; i++)
    {
      assert_int_equal(t->abouts[i].ret, 0);
    }
}

/****************************************************************************
 * Name: test_files_format
 *
 * Description:
 *   The bytes on flash, which every later firmware reads: worked out by
 *   hand, their checksums by another program (Python's zlib).
 *
 ****************************************************************************/

static void test_files_format(void **state)
{
  static const uint8_t bytes[] =
  {
    0x1a, 0x00, 0x08, 0x01, 0x12, 0x14, 'o', 'r', 'g', '.', 'e', 'x', 'a',
    'm', 'p', 'l', 'e', '.', 'm', 'e', 's', 'h', '.', 'o', 'n', 'e', 0x18,
    0x01, 0xfa, 0x6f, 0x2b, 0xb0,

    0x0c, 0x00, 0x0a, 0x08, 0x0a, 0x02, 'a', 'b', 0x20, 0x05, 0x50, 0x07,
    0x10, 0x09, 0xfc, 0x9d, 0x16, 0xa0
  };

  FAR struct files_s *t = *state;

  memset(&t->give[0], 0, sizeof(t->give[0]));
  t->give[0].has_node = true;
  strcpy(t->give[0].node.id, "ab");
  t->give[0].node.heard = 5;
  t->give[0].node.order = 7;
  t->give[0].announced  = 9;
  assert_int_equal(write_nodes(t, ONE, 1), 0);
  assert_int_equal(read_all(t, ONE_DIGITS ".nodes"), sizeof(bytes));
  assert_memory_equal(t->bytes, bytes, sizeof(bytes));
}

/****************************************************************************
 * Name: test_files_nodes
 *
 * Description:
 *   Tables written and read, of no node to 350, in pieces of 32; another
 *   mesh's stays as it was.
 *
 ****************************************************************************/

static void test_files_nodes(void **state)
{
  static const int sizes[] =
  {
    0, 1, 31, 32, 33, 64, 350
  };

  FAR struct files_s *t = *state;
  struct stat st;
  int i;

  assert_int_equal(read_nodes(t, ONE), -ENOENT);
  assert_int_equal(write_nodes(t, TWO, 40), 0);

  for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
    {
      g_fsyncs = 0;
      assert_int_equal(write_nodes(t, ONE, sizes[i]), 0);
      assert_int_equal(t->asked, sizes[i] / 32 + 1);
      assert_int_equal(g_fsyncs, 1);
      assert_false(there(t, ONE_DIGITS ".nodes.new"));
      assert_int_equal(read_nodes(t, ONE), 0);
      assert_got(t, sizes[i]);
      assert_int_equal(t->pieces, (sizes[i] + 31) / 32);
    }

  /* 350 nodes in 64 KB at most, for the owner alone */

  assert_int_equal(stat(path_of(t, ONE_DIGITS ".nodes"), &st), 0);
  assert_true(st.st_size < 65536);
  assert_int_equal(st.st_mode & 0777, 0600);

  assert_int_equal(read_nodes(t, TWO), 0);
  assert_got(t, 40);
}

/****************************************************************************
 * Name: test_files_table
 *
 * Description:
 *   The layer's own table to the file and into another, through the calls
 *   made for it; and one in which a new node takes a free place while it is
 *   written: every node there is in the file, the last one too.
 *
 ****************************************************************************/

static size_t next_of_table(FAR void *arg, FAR uint32_t *place,
                            FAR pnut_mesh_node_record_t *nodes, size_t max)
{
  FAR struct files_s *t = arg;

  return mesh_nodes_records(&t->table, place, nodes, max);
}

/* At the second piece a node is heard that nobody knew */

static size_t next_and_hear(FAR void *arg, FAR uint32_t *place,
                            FAR pnut_mesh_node_record_t *nodes, size_t max)
{
  static const struct mesh_when_s when =
  {
    1800009000, 5000
  };

  FAR struct files_s *t = arg;
  pnut_mesh_provider_heard_request_t heard;

  if (++t->asked == 2)
    {
      memset(&heard, 0, sizeof(heard));
      snprintf(heard.id, sizeof(heard.id), "%064x", 1000);
      assert_int_equal(mesh_nodes_heard(&t->table, &heard, &when),
                       MESH_NODES_NEW);
    }

  return next_of_table(arg, place, nodes, max);
}

static void test_files_table(void **state)
{
  static const struct mesh_when_s when =
  {
    1800008000, 4000
  };

  FAR struct files_s *t = *state;
  pnut_mesh_node_record_t unheard;
  uint32_t place = 0;
  uint32_t i;

  assert_int_equal(mesh_nodes_init(&t->table, 350), 0);
  for (i = 0; i < 100; i++)
    {
      assert_int_equal(mesh_nodes_load(&t->table, &t->give[i]), 0);
    }

  called(t, mesh_files_write_nodes(&t->files, ONE, t->table.count,
                                   next_of_table, on_done, t));
  assert_int_equal(answered(t), 0);
  mesh_nodes_free(&t->table);

  assert_int_equal(read_nodes(t, ONE), 0);
  assert_got(t, 100);

  /* A contact's node never heard goes, before 20 others */

  memset(&unheard, 0, sizeof(unheard));
  unheard.has_node = true;
  snprintf(unheard.node.id, sizeof(unheard.node.id), "%064x", 2000);
  unheard.node.contact = true;
  unheard.node.order   = 1;
  assert_int_equal(mesh_nodes_init(&t->table, 350), 0);
  for (i = 0; i < 100; i++)
    {
      if (i == 80)
        {
          assert_int_equal(mesh_nodes_load(&t->table, &unheard), 0);
        }

      assert_int_equal(mesh_nodes_load(&t->table, &t->give[i]), 0);
    }

  assert_int_equal(mesh_nodes_contact(&t->table, unheard.node.id, false,
                                      &when),
                   MESH_NODES_CHANGED | MESH_NODES_GONE);
  assert_int_equal(t->table.count, 100);
  t->asked = 0;
  called(t, mesh_files_write_nodes(&t->files, ONE, 100, next_and_hear,
                                   on_done, t));
  assert_int_equal(answered(t), 0);
  assert_int_equal(t->table.count, 101);
  assert_int_equal(mesh_nodes_records(&t->table, &place, t->give, NODES),
                   101);
  mesh_nodes_free(&t->table);
  assert_int_equal(read_nodes(t, ONE), 0);
  assert_got(t, 101);
}

/****************************************************************************
 * Name: test_files_cut
 *
 * Description:
 *   A file cut at every byte: an about record is damaged; of the nodes,
 *   those whole before the cut are given, and it is told that there were
 *   more.  Either may be written over.
 *
 ****************************************************************************/

static void test_files_cut(void **state)
{
  FAR struct files_s *t = *state;
  pnut_mesh_about_record_t about;
  FAR uint8_t *whole;
  size_t ends[4];
  size_t len;
  size_t cut;
  uint32_t n;

  make_about(&about, ONE, false);
  assert_int_equal(write_about(t, &about), 0);
  len   = read_all(t, ONE_DIGITS ".about");
  whole = malloc(len);
  assert_non_null(whole);
  memcpy(whole, t->bytes, len);
  for (cut = 0; cut < len; cut++)
    {
      write_all(t, ONE_DIGITS ".about", whole, cut);
      assert_int_equal(read_abouts(t), 0);
      assert_int_equal(t->nabouts, 1);
      assert_string_equal(t->abouts[0].digits, ONE_DIGITS);
      assert_int_equal(t->abouts[0].ret, -EBADMSG);
    }

  assert_int_equal(write_about(t, &about), 0);
  assert_int_equal(read_abouts(t), 0);
  assert_int_equal(t->abouts[0].ret, 0);
  free(whole);

  assert_int_equal(write_nodes(t, ONE, 3), 0);
  len   = read_all(t, ONE_DIGITS ".nodes");
  whole = malloc(len);
  assert_non_null(whole);
  memcpy(whole, t->bytes, len);
  for (n = 0, cut = 0; n < 4; n++)
    {
      cut    += (whole[cut] | whole[cut + 1] << 8) + 6;
      ends[n] = cut;                          /* The head's, then nodes' */
    }

  assert_int_equal(cut, len);
  for (cut = 0; cut < len; cut++)
    {
      write_all(t, ONE_DIGITS ".nodes", whole, cut);
      assert_int_equal(read_nodes(t, ONE), -EBADMSG);
      for (n = 0; n < 3 && cut >= ends[n + 1]; n++)
        {
        }

      assert_got(t, n);
    }

  assert_int_equal(write_nodes(t, ONE, 3), 0);
  assert_int_equal(read_nodes(t, ONE), 0);
  assert_got(t, 3);
  free(whole);
}

/****************************************************************************
 * Name: test_files_damaged
 *
 * Description:
 *   Each byte changed once: the checksum finds it, whatever it was, a
 *   version made higher too; nodes before it are given as they were
 *   written.  Either may be written over.
 *
 ****************************************************************************/

static void test_files_damaged(void **state)
{
  FAR struct files_s *t = *state;
  pnut_mesh_about_record_t about;
  pnut_mesh_nodes_head_t none;
  uint32_t crc;
  size_t len;
  size_t i;

  make_about(&about, ONE, false);
  assert_int_equal(write_about(t, &about), 0);
  len = read_all(t, ONE_DIGITS ".about");
  for (i = 0; i < len; i++)
    {
      t->bytes[i] ^= 0x02;
      write_all(t, ONE_DIGITS ".about", t->bytes, len);
      t->bytes[i] ^= 0x02;
      assert_int_equal(read_abouts(t), 0);
      assert_int_equal(t->nabouts, 1);
      assert_int_equal(t->abouts[0].ret, -EBADMSG);
    }

  assert_int_equal(write_about(t, &about), 0);
  assert_int_equal(read_abouts(t), 0);
  assert_int_equal(t->abouts[0].ret, 0);

  assert_int_equal(write_nodes(t, ONE, 3), 0);
  len = read_all(t, ONE_DIGITS ".nodes");
  for (i = 0; i < len; i++)
    {
      t->bytes[i] ^= 0x02;
      write_all(t, ONE_DIGITS ".nodes", t->bytes, len);
      t->bytes[i] ^= 0x02;
      assert_int_equal(read_nodes(t, ONE), -EBADMSG);
      assert_true(t->ngot < 3);
      assert_got(t, t->ngot);
    }

  assert_int_equal(write_nodes(t, ONE, 3), 0);
  assert_int_equal(read_nodes(t, ONE), 0);

  /* A checksum of the record without its length is none */

  about.version = 1;
  len = frame(t->bytes, PNUT_MESH_ABOUT_RECORD_FIELDS, &about, NULL, 0);
  write_all(t, ONE_DIGITS ".about", t->bytes, len);
  assert_int_equal(read_abouts(t), 0);
  assert_int_equal(t->abouts[0].ret, 0);
  crc = crc_of(t->bytes + 2, len - 6);
  for (i = 0; i < 4; i++)
    {
      t->bytes[len - 4 + i] = (uint8_t)(crc >> (8 * i));
    }

  write_all(t, ONE_DIGITS ".about", t->bytes, len);
  assert_int_equal(read_abouts(t), 0);
  assert_int_equal(t->abouts[0].ret, -EBADMSG);

  /* More after the nodes that the head tells of, and it is no node */

  len = read_all(t, ONE_DIGITS ".nodes");
  t->bytes[len] = 'x';
  write_all(t, ONE_DIGITS ".nodes", t->bytes, len + 1);
  assert_int_equal(read_nodes(t, ONE), -EBADMSG);
  assert_got(t, 3);

  /* No version, or zero: no system of ours wrote it */

  about.version = 0;
  len = frame(t->bytes, PNUT_MESH_ABOUT_RECORD_FIELDS, &about, NULL, 0);
  write_all(t, ONE_DIGITS ".about", t->bytes, len);
  assert_int_equal(read_abouts(t), 0);
  assert_int_equal(t->abouts[0].ret, -EBADMSG);

  memset(&none, 0, sizeof(none));
  len = frame(t->bytes, PNUT_MESH_NODES_HEAD_FIELDS, &none, "\x08\x00", 2);
  write_all(t, ONE_DIGITS ".nodes", t->bytes, len);
  assert_int_equal(read_nodes(t, ONE), -EBADMSG);
}

/****************************************************************************
 * Name: test_files_newer
 *
 * Description:
 *   A file of a higher version, with a layout this system does not know: it
 *   is not read, a write is refused, and it stays as it is, byte for byte;
 *   also where only the file written beside it is left.
 *
 ****************************************************************************/

static void newer_nodes(FAR struct files_s *t, FAR const char *name)
{
  size_t len = read_all(t, name);
  FAR uint8_t *kept = malloc(len);

  assert_non_null(kept);
  memcpy(kept, t->bytes, len);
  assert_int_equal(read_nodes(t, ONE), -ENOTSUP);
  assert_int_equal(t->ngot, 0);
  assert_int_equal(write_nodes(t, ONE, 40), -ENOTSUP);
  assert_int_equal(read_all(t, name), len);
  assert_memory_equal(t->bytes, kept, len);
  free(kept);
}

static void newer_about(FAR struct files_s *t, FAR const char *name)
{
  pnut_mesh_about_record_t about;
  size_t len = read_all(t, name);
  FAR uint8_t *kept = malloc(len);

  assert_non_null(kept);
  memcpy(kept, t->bytes, len);
  assert_int_equal(read_abouts(t), 0);
  assert_int_equal(t->nabouts, 1);
  assert_string_equal(t->abouts[0].digits, ONE_DIGITS);
  assert_int_equal(t->abouts[0].ret, -ENOTSUP);
  make_about(&about, ONE, false);
  assert_int_equal(write_about(t, &about), -ENOTSUP);
  assert_int_equal(read_all(t, name), len);
  assert_memory_equal(t->bytes, kept, len);
  free(kept);
}

static void test_files_newer(void **state)
{
  static const uint8_t record[] =
  {
    0x08, 0x02, 0x10, 0x07          /* Version 2, a number for the mesh */
  };

  FAR struct files_s *t = *state;
  pnut_mesh_nodes_head_t none;
  size_t len;

  memset(&none, 0, sizeof(none));
  len = frame(t->bytes, PNUT_MESH_NODES_HEAD_FIELDS, &none, record,
              sizeof(record));
  write_all(t, ONE_DIGITS ".nodes", t->bytes, len);
  newer_nodes(t, ONE_DIGITS ".nodes");
  assert_false(there(t, ONE_DIGITS ".nodes.new"));
  assert_int_equal(rename(path_of(t, ONE_DIGITS ".nodes"),
                          path_of(t, ONE_DIGITS ".nodes.new")), 0);
  newer_nodes(t, ONE_DIGITS ".nodes.new");

  len = frame(t->bytes, PNUT_MESH_NODES_HEAD_FIELDS, &none, record,
              sizeof(record));
  write_all(t, ONE_DIGITS ".about", t->bytes, len);
  newer_about(t, ONE_DIGITS ".about");
  assert_false(there(t, ONE_DIGITS ".about.new"));
  assert_int_equal(rename(path_of(t, ONE_DIGITS ".about"),
                          path_of(t, ONE_DIGITS ".about.new")), 0);
  newer_about(t, ONE_DIGITS ".about.new");
}

/****************************************************************************
 * Name: test_files_unknown_field
 *
 * Description:
 *   A newer system added fields and did not raise the version: they are
 *   passed over, however long they make a record.
 *
 ****************************************************************************/

static void test_files_unknown_field(void **state)
{
  FAR struct files_s *t = *state;
  pnut_mesh_about_record_t about;
  pnut_mesh_nodes_head_t head;
  FAR uint8_t *more;
  size_t len;
  int i;

  static const uint16_t sizes[] =
  {
    1, 300, 9000
  };

  more = malloc(9100);
  assert_non_null(more);

  make_about(&about, ONE, false);
  about.version = 1;
  len = strange_field(more, 9000);
  len = frame(t->bytes, PNUT_MESH_ABOUT_RECORD_FIELDS, &about, more, len);
  write_all(t, ONE_DIGITS ".about", t->bytes, len);
  assert_int_equal(read_abouts(t), 0);
  assert_int_equal(t->nabouts, 1);
  assert_int_equal(t->abouts[0].ret, 0);
  assert_about(&t->abouts[0].about, &about);

  memset(&head, 0, sizeof(head));
  head.version = 1;
  strcpy(head.mesh, ONE);
  head.count = 3;
  len = strange_field(more, 200);
  len = frame(t->bytes, PNUT_MESH_NODES_HEAD_FIELDS, &head, more, len);
  for (i = 0; i < 3; i++)
    {
      len += frame(t->bytes + len, PNUT_MESH_NODE_RECORD_FIELDS,
                   &t->give[i], more, strange_field(more, sizes[i]));
    }

  write_all(t, ONE_DIGITS ".nodes", t->bytes, len);
  assert_int_equal(read_nodes(t, ONE), 0);
  assert_got(t, 3);
  free(more);
}

/****************************************************************************
 * Name: test_files_same_digits
 *
 * Description:
 *   Another id with the same digits: its nodes are not given to this one,
 *   and its about record says whose it is.  A record under another file's
 *   name is nobody's.
 *
 ****************************************************************************/

static void test_files_same_digits(void **state)
{
  FAR struct files_s *t = *state;
  pnut_mesh_about_record_t about;

  assert_int_equal(write_nodes(t, SAME_A, 5), 0);
  assert_int_equal(read_nodes(t, SAME_B), -ESTALE);
  assert_int_equal(t->ngot, 0);
  assert_int_equal(read_nodes(t, SAME_A), 0);
  assert_got(t, 5);

  make_about(&about, SAME_A, false);
  assert_int_equal(write_about(t, &about), 0);
  assert_int_equal(read_abouts(t), 0);
  assert_int_equal(t->nabouts, 1);
  assert_string_equal(t->abouts[0].digits, SAME_DIGITS);
  assert_string_equal(t->abouts[0].about.mesh, SAME_A);

  assert_int_equal(rename(path_of(t, SAME_DIGITS ".about"),
                          path_of(t, ONE_DIGITS ".about")), 0);
  assert_int_equal(read_abouts(t), 0);
  assert_int_equal(t->nabouts, 1);
  assert_int_equal(t->abouts[0].ret, -EBADMSG);
}

/****************************************************************************
 * Name: test_files_write_fails
 *
 * Description:
 *   The disk fails: the caller hears of it, the old file is as it was, and
 *   nothing is left beside it.  The next write goes through.
 *
 ****************************************************************************/

static void test_files_write_fails(void **state)
{
  FAR struct files_s *t = *state;
  pnut_mesh_about_record_t about;
  pnut_mesh_about_record_t other;

  make_about(&about, ONE, false);
  assert_int_equal(write_about(t, &about), 0);
  assert_int_equal(write_nodes(t, ONE, 40), 0);

  g_fsync_err = EIO;
  other = about;
  strcpy(other.name, "M-4567");
  assert_int_equal(write_about(t, &other), -EIO);
  assert_int_equal(write_nodes(t, ONE, 100), -EIO);
  assert_false(there(t, ONE_DIGITS ".about.new"));
  assert_false(there(t, ONE_DIGITS ".nodes.new"));
  assert_int_equal(read_abouts(t), 0);
  assert_about(&t->abouts[0].about, &about);
  assert_int_equal(read_nodes(t, ONE), 0);
  assert_got(t, 40);

  g_fsync_err = 0;
  assert_int_equal(write_about(t, &other), 0);
  assert_int_equal(write_nodes(t, ONE, 100), 0);
  assert_int_equal(read_abouts(t), 0);
  assert_about(&t->abouts[0].about, &other);
  assert_int_equal(read_nodes(t, ONE), 0);
  assert_got(t, 100);

  /* No file can be made: a folder in its place */

  assert_int_equal(mkdir(path_of(t, TWO_DIGITS ".nodes.new"), 0700), 0);
  assert_true(write_nodes(t, TWO, 40) < 0);
  assert_int_equal(rmdir(path_of(t, TWO_DIGITS ".nodes.new")), 0);
  assert_int_equal(read_nodes(t, TWO), -ENOENT);
}

/****************************************************************************
 * Name: test_files_reads
 *
 * Description:
 *   A few bytes at each read, and a signal before every one: the files are
 *   read whole.  A disk that does not read: the caller hears why, and what
 *   cannot be looked at is not written over.
 *
 ****************************************************************************/

static void test_files_reads(void **state)
{
  FAR struct files_s *t = *state;
  pnut_mesh_about_record_t about;
  pnut_mesh_about_record_t other;

  make_about(&about, ONE, true);
  assert_int_equal(write_about(t, &about), 0);
  assert_int_equal(write_nodes(t, ONE, 40), 0);

  g_read_little = true;
  assert_int_equal(read_abouts(t), 0);
  assert_int_equal(t->nabouts, 1);
  assert_int_equal(t->abouts[0].ret, 0);
  assert_about(&t->abouts[0].about, &about);
  assert_int_equal(read_nodes(t, ONE), 0);
  assert_got(t, 40);

  g_read_little = false;
  g_read_err    = EIO;
  other = about;
  strcpy(other.name, "M-4567");
  assert_int_equal(read_abouts(t), 0);
  assert_int_equal(t->nabouts, 1);
  assert_int_equal(t->abouts[0].ret, -EIO);
  assert_int_equal(read_nodes(t, ONE), -EIO);
  assert_int_equal(t->ngot, 0);
  assert_int_equal(write_about(t, &other), -EIO);
  assert_int_equal(write_nodes(t, ONE, 100), -EIO);

  g_read_err = 0;
  assert_int_equal(read_abouts(t), 0);
  assert_about(&t->abouts[0].about, &about);
  assert_int_equal(read_nodes(t, ONE), 0);
  assert_got(t, 40);
}

/****************************************************************************
 * Name: test_files_beside
 *
 * Description:
 *   NuttX removes the old file before it renames the new one: the power
 *   goes between the two, and the new one is there under its first name
 *   alone.  It is read, and a write that fails afterwards does not lose it.
 *
 ****************************************************************************/

static void test_files_beside(void **state)
{
  FAR struct files_s *t = *state;
  pnut_mesh_about_record_t about;
  pnut_mesh_about_record_t other;

  make_about(&about, ONE, false);
  assert_int_equal(write_about(t, &about), 0);
  assert_int_equal(write_nodes(t, ONE, 40), 0);
  assert_int_equal(rename(path_of(t, ONE_DIGITS ".about"),
                          path_of(t, ONE_DIGITS ".about.new")), 0);
  assert_int_equal(rename(path_of(t, ONE_DIGITS ".nodes"),
                          path_of(t, ONE_DIGITS ".nodes.new")), 0);

  assert_int_equal(read_abouts(t), 0);
  assert_int_equal(t->nabouts, 1);
  assert_about(&t->abouts[0].about, &about);
  assert_int_equal(read_nodes(t, ONE), 0);
  assert_got(t, 40);

  g_fsync_err = EIO;
  other = about;
  strcpy(other.name, "M-4567");
  assert_int_equal(write_about(t, &other), -EIO);
  assert_int_equal(write_nodes(t, ONE, 100), -EIO);
  g_fsync_err = 0;
  assert_int_equal(read_abouts(t), 0);
  assert_int_equal(t->nabouts, 1);
  assert_about(&t->abouts[0].about, &about);
  assert_int_equal(read_nodes(t, ONE), 0);
  assert_got(t, 40);

  /* With both there, the one beside is a write that never ended */

  write_all(t, ONE_DIGITS ".about.new", "x", 1);
  write_all(t, ONE_DIGITS ".nodes.new", "x", 1);
  assert_int_equal(read_abouts(t), 0);
  assert_int_equal(t->nabouts, 1);
  assert_about(&t->abouts[0].about, &about);
  assert_int_equal(read_nodes(t, ONE), 0);
  assert_got(t, 40);
}

/****************************************************************************
 * Name: test_files_rename_fails
 *
 * Description:
 *   The new file cannot be put in the old one's place.  With the old one
 *   there still, it stays and the new one goes.  With the old one gone, as
 *   NuttX removes it first, the new one is the only copy: it is read, no
 *   write destroys it, and the next that goes through replaces it.
 *
 ****************************************************************************/

static void test_files_rename_fails(void **state)
{
  FAR struct files_s *t = *state;
  pnut_mesh_about_record_t about;
  pnut_mesh_about_record_t other;

  make_about(&about, ONE, false);
  other = about;
  strcpy(other.name, "M-4567");
  assert_int_equal(write_about(t, &about), 0);
  assert_int_equal(write_nodes(t, ONE, 40), 0);

  g_rename_err     = EIO;
  g_rename_removes = false;
  assert_int_equal(write_about(t, &other), -EIO);
  assert_int_equal(write_nodes(t, ONE, 100), -EIO);
  assert_false(there(t, ONE_DIGITS ".about.new"));
  assert_false(there(t, ONE_DIGITS ".nodes.new"));
  assert_int_equal(read_abouts(t), 0);
  assert_about(&t->abouts[0].about, &about);
  assert_int_equal(read_nodes(t, ONE), 0);
  assert_got(t, 40);

  g_rename_removes = true;
  assert_int_equal(write_about(t, &other), -EIO);
  assert_int_equal(write_nodes(t, ONE, 100), -EIO);
  assert_false(there(t, ONE_DIGITS ".about"));
  assert_false(there(t, ONE_DIGITS ".nodes"));
  assert_int_equal(write_about(t, &about), -EIO);
  assert_int_equal(write_nodes(t, ONE, 60), -EIO);
  assert_int_equal(read_abouts(t), 0);
  assert_int_equal(t->nabouts, 1);
  assert_about(&t->abouts[0].about, &other);
  assert_int_equal(read_nodes(t, ONE), 0);
  assert_got(t, 100);

  g_rename_err = 0;
  assert_int_equal(write_about(t, &about), 0);
  assert_int_equal(write_nodes(t, ONE, 60), 0);
  assert_int_equal(read_abouts(t), 0);
  assert_about(&t->abouts[0].about, &about);
  assert_int_equal(read_nodes(t, ONE), 0);
  assert_got(t, 60);
}

/****************************************************************************
 * Name: test_files_table_changes
 *
 * Description:
 *   The table changes between two pieces.  Longer: all of it is written,
 *   and read, also where the longer end begins with a piece of its own.
 *   Shorter: the old file stays, and the caller is told to begin again.
 *
 ****************************************************************************/

static void test_files_table_changes(void **state)
{
  FAR struct files_s *t = *state;

  t->grow = 3;
  assert_int_equal(write_nodes(t, ONE, 64), 0);
  assert_int_equal(read_nodes(t, ONE), 0);
  assert_got(t, 65);

  t->grow = 2;
  assert_int_equal(write_nodes(t, ONE, 39), 0);
  assert_int_equal(read_nodes(t, ONE), 0);
  assert_got(t, 40);

  t->grow   = 0;
  t->shrink = 3;
  assert_int_equal(write_nodes(t, ONE, 100), -EAGAIN);
  assert_false(there(t, ONE_DIGITS ".nodes.new"));
  assert_int_equal(read_nodes(t, ONE), 0);
  assert_got(t, 40);

  /* Right at the start, before anything was written */

  t->shrink = 1;
  assert_int_equal(write_nodes(t, ONE, 20), -EAGAIN);
  assert_int_equal(read_nodes(t, ONE), 0);
  assert_got(t, 40);
}

/****************************************************************************
 * Name: test_files_in_order
 *
 * Description:
 *   Calls for one file while another runs: each has its answer, in the
 *   order made, and a read after a write reads what it wrote.  One file
 *   does not wait for another.
 *
 ****************************************************************************/

/* Its answer makes a call for the same file */

static void on_done_ask(FAR void *arg, int ret)
{
  FAR struct files_s *t = arg;

  assert_int_equal(ret, 0);
  ask_nodes(t, ONE);
  on_done(arg, ret);
}

/* A table of 20 nodes, beside the test's own */

static size_t next_of_20(FAR void *arg, FAR uint32_t *place,
                         FAR pnut_mesh_node_record_t *nodes, size_t max)
{
  assert_int_equal(*place, 0);
  return next_nodes(arg, place, nodes, 20);
}

static void test_files_in_order(void **state)
{
  FAR struct files_s *t = *state;
  pnut_mesh_about_record_t about;
  pnut_mesh_about_record_t two;
  int i;

  make_about(&about, ONE, false);
  assert_int_equal(write_about(t, &about), 0);
  assert_int_equal(write_nodes(t, ONE, 5), 0);

  ask_write(t, ONE, 100);
  strcpy(about.name, "M-1111");
  ask_about(t, &about);
  strcpy(about.name, "M-2222");
  ask_about(t, &about);
  strcpy(about.name, "M-3333");
  ask_about(t, &about);
  assert_int_equal(answered(t), 0);
  assert_int_equal(t->answers, 4);
  assert_int_equal(t->table_at, 3);

  assert_int_equal(read_abouts(t), 0);
  assert_about(&t->abouts[0].about, &about);

  /* All about records are in one line: one that is written while they are
   * read, each in a job of its own, is read as it was
   */

  make_about(&two, TWO, false);
  assert_int_equal(write_about(t, &two), 0);
  ask_abouts(t);
  strcpy(about.name, "M-4444");
  ask_about(t, &about);
  strcpy(two.name, "M-4444");
  ask_about(t, &two);
  assert_int_equal(answered(t), 0);
  assert_int_equal(t->answers, 3);
  assert_int_equal(t->nabouts, 2);
  for (i = 0; i < 2; i++)
    {
      assert_int_equal(t->abouts[i].ret, 0);
      assert_string_not_equal(t->abouts[i].about.name, "M-4444");
    }

  /* A write that fails between two that wait for it */

  ask_nodes(t, ONE);
  ask_write(t, ONE, 60);
  ask_nodes(t, ONE);
  assert_int_equal(answered(t), 0);
  assert_int_equal(t->answers, 3);
  assert_int_equal(t->ngot, 160);
  assert_memory_equal(t->got, t->give, 100 * sizeof(t->got[0]));
  assert_memory_equal(&t->got[100], t->give, 60 * sizeof(t->got[0]));

  /* A call from a handler comes after those that wait already */

  t->ngive = 100;
  t->asked = 0;
  called(t, mesh_files_write_nodes(&t->files, ONE, 100, next_nodes,
                                   on_done_ask, t));
  called(t, mesh_files_write_nodes(&t->files, ONE, 20, next_of_20, on_done,
                                   t));
  assert_int_equal(answered(t), 0);
  assert_int_equal(t->answers, 3);
  assert_got(t, 20);
}

/****************************************************************************
 * Name: test_files_stop
 *
 * Description:
 *   The loop goes while a table is written and other calls wait: nobody is
 *   answered, the old file is whole, and nothing is left beside it.  (Run
 *   under a checker of memory, nothing is lost either.)
 *
 ****************************************************************************/

static size_t next_then_stop(FAR void *arg, FAR uint32_t *place,
                             FAR pnut_mesh_node_record_t *nodes, size_t max)
{
  FAR struct files_s *t = arg;
  size_t n = next_nodes(arg, place, nodes, max);

  if (t->asked == 3)
    {
      pnut_loop_stop(t->loop, 0);
    }

  return n;
}

static void test_files_stop(void **state)
{
  FAR struct files_s *t = *state;
  struct pnut_loop_config_s config;
  pnut_mesh_about_record_t about;

  assert_int_equal(write_nodes(t, ONE, 40), 0);

  t->ngive = 350;
  t->asked = 0;
  called(t, mesh_files_write_nodes(&t->files, ONE, 350, next_then_stop,
                                   on_done, t));
  ask_nodes(t, ONE);
  ask_nodes(t, ONE);
  assert_int_equal(pnut_loop_run(t->loop), 0);
  make_about(&about, ONE, false);
  ask_about(t, &about);
  pnut_loop_destroy(t->loop);
  t->loop = NULL;
  assert_int_equal(t->answers, 0);
  assert_false(there(t, ONE_DIGITS ".nodes.new"));

  pnut_loop_defaults(&config);
  config.rundir  = t->dir;
  config.workers = 1;
  assert_int_equal(pnut_loop_create(&config, &t->loop), 0);
  mesh_files_init(&t->files, t->loop, t->dir);
  t->waiting = 0;
  assert_int_equal(read_nodes(t, ONE), 0);
  assert_got(t, 40);
}

/****************************************************************************
 * Name: test_files_busy
 *
 * Description:
 *   The worker has all the jobs it takes: a call is refused at once, and
 *   not answered; one that was under way ends with it, and the old file
 *   stays.
 *
 ****************************************************************************/

static void no_job(FAR void *arg)
{
}

static size_t next_then_busy(FAR void *arg, FAR uint32_t *place,
                             FAR pnut_mesh_node_record_t *nodes, size_t max)
{
  FAR struct files_s *t = arg;
  size_t n = next_nodes(arg, place, nodes, max);

  if (t->asked == 2)
    {
      while (pnut_job_submit(t->loop, no_job, NULL, NULL) == 0)
        {
        }
    }

  return n;
}

/* The jobs that filled the queue done first; then what is on flash */

static void on_idle(FAR struct pnut_loop_s *loop,
                    FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_loop_stop(loop, 0);
}

static void still_there(FAR struct files_s *t)
{
  assert_int_equal(pnut_timer_start(t->loop, 50, 0, on_idle, NULL, NULL),
                   0);
  assert_int_equal(pnut_loop_run(t->loop), 0);
  assert_int_equal(read_nodes(t, ONE), 0);
  assert_got(t, 40);
}

static void test_files_busy(void **state)
{
  FAR struct files_s *t = *state;
  pnut_mesh_about_record_t about;
  int n = 0;

  assert_int_equal(write_nodes(t, ONE, 40), 0);
  while (pnut_job_submit(t->loop, no_job, NULL, NULL) == 0)
    {
      n++;
    }

  assert_true(n > 0);
  make_about(&about, ONE, false);
  assert_int_equal(mesh_files_write_about(&t->files, &about, on_done, t),
                   -EBUSY);
  assert_int_equal(mesh_files_read_abouts(&t->files, on_about, on_done, t),
                   -EBUSY);
  assert_int_equal(mesh_files_read_nodes(&t->files, ONE, on_nodes, on_done,
                                         t), -EBUSY);
  assert_int_equal(mesh_files_write_nodes(&t->files, ONE, 40, next_nodes,
                                          on_done, t), -EBUSY);
  assert_int_equal(t->waiting, 0);
  still_there(t);

  t->ngive = 100;
  t->asked = 0;
  called(t, mesh_files_write_nodes(&t->files, ONE, 100, next_then_busy,
                                   on_done, t));
  assert_int_equal(answered(t), -EBUSY);
  assert_false(there(t, ONE_DIGITS ".nodes.new"));
  still_there(t);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
#define FILES_TEST(name) \
  cmocka_unit_test_setup_teardown(name, files_setup, files_teardown)

  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_files_digits),
    FILES_TEST(test_files_about),
    FILES_TEST(test_files_others),
    FILES_TEST(test_files_too_many),
    FILES_TEST(test_files_format),
    FILES_TEST(test_files_nodes),
    FILES_TEST(test_files_table),
    FILES_TEST(test_files_cut),
    FILES_TEST(test_files_damaged),
    FILES_TEST(test_files_newer),
    FILES_TEST(test_files_unknown_field),
    FILES_TEST(test_files_same_digits),
    FILES_TEST(test_files_write_fails),
    FILES_TEST(test_files_reads),
    FILES_TEST(test_files_beside),
    FILES_TEST(test_files_rename_fails),
    FILES_TEST(test_files_table_changes),
    FILES_TEST(test_files_in_order),
    FILES_TEST(test_files_stop),
    FILES_TEST(test_files_busy),
  };

  return cmocka_run_group_tests_name("mesh_files", tests, NULL, NULL);
}
