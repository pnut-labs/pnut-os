/****************************************************************************
 * pnut-os/tests/unit/test_mesh_nets.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The meshes the layer knows (mesh_nets.c), with real files: when each is
 * read and written, on a clock of the test's; what waits for a write, and
 * what becomes of it when the write fails; files that are damaged, a newer
 * system's, or not to be read at all; and the last writes of a program that
 * stops.
 *
 * The loop runs only while the test waits for it (mesh_turns.h).  Every id
 * and name is made up.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <semaphore.h>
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

#include <pnut/file.h>
#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/node.h>
#include <pnut/worker.h>

#include "mesh_nets.h"
#include "mesh_turns.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MC          PNUT_NODE_MESHCORE
#define MC_DIGITS   "dd21daf1"
#define MT          "org.pnut.mesh.mt"
#define MT_DIGITS   "26be8362"
#define TWIN_A      "org.example.mesh60112"
#define TWIN_B      "org.example.mesh103803"

/* The waits, in ms: short enough for a test */

#define SOON        40
#define RETRY       60
#define READ        10

#define MINUTE      60000

#define UNTIL(b, so)  TURNS_UNTIL(&(b)->turns, so, (b)->said)

#define SAID(b, text) \
  do \
    { \
      UNTIL(b, strlen((b)->said) >= strlen(text)); \
      assert_string_equal((b)->said, text); \
      (b)->said[0] = '\0'; \
    } \
  while (0)

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct bench_s
{
  struct turns_s turns;
  char dir[64];
  char files[80];
  struct pnut_module_s module;
  FAR struct mesh_nets_s *nets;
  FAR struct mesh_nets_s *gone[8];
  int ngone;
  char said[512];
  sem_t hold;
  int held;
  FAR struct mesh_net_s *lists;   /* A list is given as done is called */
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static uint64_t g_ahead;          /* The clock's, over the test's */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint64_t bench_now(void)
{
  return turns_now() + g_ahead;
}

static void pass(FAR struct bench_s *b, uint32_t ms)
{
  turns_pass(&b->turns, ms);
}

/* What was called, in words */

static void said(FAR struct bench_s *b, FAR const char *format, ...)
{
  size_t len = strlen(b->said);
  va_list ap;

  va_start(ap, format);
  vsnprintf(b->said + len, sizeof(b->said) - len, format, ap);
  va_end(ap);
}

static void bench_known(FAR void *arg)
{
  said(arg, "known;");
}

static void bench_loaded(FAR void *arg, FAR struct mesh_net_s *net)
{
  assert_true(net->loaded);
  said(arg, "loaded %d;", (int)net->nodes.count);
}

static void bench_finished(FAR void *arg)
{
  said(arg, "finished;");
}

static const struct mesh_nets_ops_s g_ops =
{
  .known    = bench_known,
  .loaded   = bench_loaded,
  .finished = bench_finished
};

/* The channels by a letter for each */

static pnut_mesh_provider_channels_request_t list_of(FAR const char *which)
{
  pnut_mesh_provider_channels_request_t in;

  memset(&in, 0, sizeof(in));
  for (; *which != '\0'; which++)
    {
      sprintf(in.channels[in.channels_count++].id, "ch:%c", *which);
    }

  return in;
}

static void listed(FAR void *arg, FAR struct mesh_net_s *net, int ret)
{
  FAR struct bench_s *b = arg;
  pnut_mesh_provider_channels_request_t in = list_of("9");

  said(b, "listed %d, %d;", ret, (int)net->about.channels_count);
  if (b->lists == net)
    {
      b->lists = NULL;
      assert_int_equal(mesh_nets_list(net, &in, listed, b), 0);
    }
}

static void saved(FAR void *arg, FAR struct mesh_net_s *net, int ret)
{
  said(arg, "saved %d;", ret);
}

static int list(FAR struct bench_s *b, FAR struct mesh_net_s *net,
                FAR const char *which)
{
  pnut_mesh_provider_channels_request_t in = list_of(which);

  return mesh_nets_list(net, &in, listed, b);
}

/* The worker kept busy, so that nothing gets onto the flash */

static void hold_run(FAR void *arg)
{
  while (sem_wait(arg) < 0)
    {
    }
}

static void hold(FAR struct bench_s *b)
{
  b->held++;
  assert_int_equal(pnut_job_submit(b->turns.loop, hold_run, NULL, &b->hold),
                   0);
}

static void let_go(FAR struct bench_s *b)
{
  b->held--;
  sem_post(&b->hold);
}

static void nets_comes(FAR struct bench_s *b)
{
  struct mesh_nets_config_s config;

  memset(&config, 0, sizeof(config));
  config.dir   = b->files;
  config.nodes = 40;
  config.ops   = &g_ops;
  config.arg   = b;
  config.now   = bench_now;
  config.soon  = SOON;
  config.retry = RETRY;
  config.read  = READ;
  b->nets = calloc(1, sizeof(*b->nets));
  assert_non_null(b->nets);
  mesh_nets_start(b->nets, &b->module, &config);
}

static void nets_goes(FAR struct bench_s *b)
{
  mesh_nets_stop(b->nets);
  b->gone[b->ngone++] = b->nets;
  b->nets = NULL;
}

static void nets_again(FAR struct bench_s *b)
{
  nets_goes(b);
  nets_comes(b);
  UNTIL(b, b->nets->known);
}

/* A mesh that is known, its nodes read */

static FAR struct mesh_net_s *begin(FAR struct bench_s *b)
{
  FAR struct mesh_net_s *net;

  nets_comes(b);
  assert_int_equal(mesh_nets_add(b->nets, MC, &net), -EAGAIN);
  SAID(b, "known;");
  assert_int_equal(mesh_nets_add(b->nets, MC, &net), 0);
  assert_false(net->loaded);
  SAID(b, "loaded 0;");
  strcpy(net->about.network, "MeshCore");
  return net;
}

static void path_of(FAR struct bench_s *b, FAR const char *file,
                    FAR char *path)
{
  sprintf(path, "%s/%s", b->files, file);
}

static bool there(FAR struct bench_s *b, FAR const char *file)
{
  char path[128];
  struct stat st;

  path_of(b, file, path);
  return stat(path, &st) == 0;
}

/* A folder where a file is to be written beside the old one: every write
 * fails, a superuser's too
 */

static void jam(FAR struct bench_s *b, FAR const char *file, bool on)
{
  char path[128];

  path_of(b, file, path);
  strcat(path, PNUT_FILE_NEW);
  assert_int_equal(on ? mkdir(path, 0700) : rmdir(path), 0);
}

/* A file's first bytes */

static size_t look(FAR struct bench_s *b, FAR const char *file,
                   FAR uint8_t *bytes, size_t max)
{
  char path[128];
  FAR FILE *f;
  size_t n;

  path_of(b, file, path);
  memset(bytes, 0, max);
  f = fopen(path, "rb");
  assert_non_null(f);
  n = fread(bytes, 1, max, f);
  fclose(f);
  return n;
}

/* A byte of a file made another */

static void spoil(FAR struct bench_s *b, FAR const char *file, long at,
                  int with)
{
  char path[128];
  FAR FILE *f;

  path_of(b, file, path);
  f = fopen(path, "r+b");
  assert_non_null(f);
  fseek(f, at, SEEK_SET);
  fputc(with, f);
  fclose(f);
}

/* A file as a newer system would write it: the version in its first record
 * another, and the record's checksum right for it
 */

static void newer(FAR struct bench_s *b, FAR const char *file)
{
  uint8_t bytes[256];
  uint32_t crc = UINT32_MAX;
  size_t len;
  size_t i;
  int bit;

  assert_true(look(b, file, bytes, sizeof(bytes)) > 6);
  len = bytes[0] + 256u * bytes[1] + 2;
  assert_int_equal(bytes[2], 0x08);       /* Its field, and 1 */
  assert_int_equal(bytes[3], 1);
  bytes[3] = 2;
  spoil(b, file, 3, 2);
  for (i = 0; i < len; i++)
    {
      crc ^= bytes[i];
      for (bit = 0; bit < 8; bit++)
        {
          crc = (crc >> 1) ^ (crc & 1 ? UINT32_C(0xedb88320) : 0);
        }
    }

  for (i = 0; i < 4; i++)
    {
      spoil(b, file, (long)(len + i), (int)(~crc >> (8 * i) & 0xff));
    }
}

static void id_of(int n, FAR char *id)
{
  sprintf(id, "%064x", n + 1);
}

static void hear(FAR struct mesh_net_s *net, int n)
{
  struct mesh_when_s when = mesh_nets_when(net->nets);
  pnut_mesh_provider_heard_request_t heard;

  memset(&heard, 0, sizeof(heard));
  id_of(n, heard.id);
  assert_true(mesh_nodes_heard(&net->nodes, &heard, &when) >= 0);
  mesh_nets_heard(net);
}

static int setup(void **state)
{
  FAR struct bench_s *b = calloc(1, sizeof(*b));
  static int n;

  assert_non_null(b);
  *state  = b;
  g_ahead = 0;
  sem_init(&b->hold, 0, 0);
  snprintf(b->dir, sizeof(b->dir), "/tmp/pnut-nets-%d-%d", (int)getpid(),
           n++);
  snprintf(b->files, sizeof(b->files), "%s/files", b->dir);
  turns_clean(b->dir);
  assert_int_equal(mkdir(b->dir, 0700), 0);
  assert_int_equal(mkdir(b->files, 0700), 0);
  turns_open(&b->turns, b->dir);
  b->module.name  = "mesh";
  b->module.loop  = b->turns.loop;
  b->module.level = PNUT_LOG_WARNING;
  return 0;
}

static int teardown(void **state)
{
  FAR struct bench_s *b = *state;
  int i;

  while (b->held > 0)
    {
      let_go(b);
    }

  if (b->nets != NULL)
    {
      nets_goes(b);
    }

  turns_close(&b->turns);
  for (i = 0; i < b->ngone; i++)
    {
      mesh_nets_deinit(b->gone[i]);
      free(b->gone[i]);
    }

  turns_clean(b->dir);
  free(b);
  return 0;
}

/****************************************************************************
 * Name: test_nets_about
 *
 * Description:
 *   A record that changed is written soon, once for all that changed by
 *   then, and is there after a restart; one that the flash does not take is
 *   written later, and later still.
 *
 ****************************************************************************/

static void test_nets_about(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct mesh_net_s *net = begin(b);
  int i;

  strcpy(net->about.id, "1");
  mesh_nets_changed(net);
  pass(b, SOON / 2);
  assert_false(there(b, MC_DIGITS ".about"));
  strcpy(net->about.id, "2");
  mesh_nets_changed(net);
  UNTIL(b, there(b, MC_DIGITS ".about"));
  UNTIL(b, !net->changed && !net->writing);

  /* One change after another does not put it off */

  strcpy(net->about.id, "2b");
  mesh_nets_changed(net);
  for (i = 0; i < 200 && !net->writing && net->changed; i++)
    {
      pass(b, SOON / 4);
      mesh_nets_changed(net);
    }

  assert_true(i < 200);
  UNTIL(b, !net->changed && !net->writing);

  jam(b, MC_DIGITS ".about", true);
  strcpy(net->about.id, "3");
  mesh_nets_changed(net);
  UNTIL(b, net->wait == 2 * RETRY);
  assert_true(net->changed);
  UNTIL(b, net->wait == 4 * RETRY);
  jam(b, MC_DIGITS ".about", false);
  strcpy(net->about.id, "4");
  mesh_nets_changed(net);
  UNTIL(b, !net->changed && !net->writing);
  assert_int_equal(net->wait, 0);

  nets_again(b);
  net = mesh_nets_find(b->nets, MC);
  assert_non_null(net);
  assert_true(net->listed);
  assert_string_equal(net->about.id, "4");
  assert_null(mesh_nets_find(b->nets, MT));
}

/****************************************************************************
 * Name: test_nets_list
 *
 * Description:
 *   Channels are in use, and listed, once they are on the flash, not before.
 *   What else changed while they were being written, and channels given
 *   while the record was, go with the next write.  A list that the flash
 *   does not take leaves the old one, and whoever gave it hears so.
 *
 ****************************************************************************/

static void test_nets_list(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct mesh_net_s *net = begin(b);

  assert_false(net->listed);
  hold(b);
  assert_int_equal(list(b, net, "01"), 0);
  assert_int_equal(list(b, net, "0"), -EBUSY);
  strcpy(net->about.id, "1");
  mesh_nets_changed(net);
  pass(b, 2 * SOON);
  mesh_nets_heard(net);
  assert_int_equal(net->about.channels_count, 0);
  assert_false(net->listed);
  assert_true(net->changed);
  SAID(b, "");
  let_go(b);
  SAID(b, "listed 0, 2;");
  assert_true(net->listed);
  assert_string_equal(net->about.channels[1].id, "ch:1");
  UNTIL(b, !net->changed && !net->writing);

  /* Given while the record is on its way */

  hold(b);
  strcpy(net->about.id, "2");
  mesh_nets_changed(net);
  UNTIL(b, net->writing);
  assert_int_equal(list(b, net, "012"), 0);
  assert_false(net->listing);
  b->lists = net;
  let_go(b);
  SAID(b, "listed 0, 3;listed 0, 1;");

  jam(b, MC_DIGITS ".about", true);
  assert_int_equal(list(b, net, "0"), 0);
  SAID(b, "listed -21, 1;");
  assert_string_equal(net->about.channels[0].id, "ch:9");
  jam(b, MC_DIGITS ".about", false);
  UNTIL(b, !net->changed && !net->writing);

  nets_again(b);
  net = mesh_nets_find(b->nets, MC);
  assert_string_equal(net->about.id, "2");
  assert_int_equal(net->about.channels_count, 1);
  assert_string_equal(net->about.channels[0].id, "ch:9");
}

/****************************************************************************
 * Name: test_nets_same
 *
 * Description:
 *   The channels that are listed, listed once more, also after a restart:
 *   nothing is written.  Any difference is; and so are they while the record
 *   is not on the flash as it is, or where they are only a guess.
 *
 ****************************************************************************/

static void test_nets_same(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct mesh_net_s *net = begin(b);
  pnut_mesh_provider_channels_request_t in = list_of("01");

  assert_int_equal(list(b, net, "01"), 0);
  SAID(b, "listed 0, 2;");
  assert_int_equal(list(b, net, "01"), -EALREADY);
  assert_false(net->writing);
  nets_again(b);
  net = mesh_nets_find(b->nets, MC);
  UNTIL(b, net->loaded);
  b->said[0] = '\0';
  assert_int_equal(list(b, net, "01"), -EALREADY);

  assert_int_equal(list(b, net, "10"), 0);
  SAID(b, "listed 0, 2;");
  assert_int_equal(list(b, net, "0"), 0);
  SAID(b, "listed 0, 1;");
  assert_int_equal(list(b, net, ""), 0);
  SAID(b, "listed 0, 0;");
  assert_int_equal(list(b, net, ""), -EALREADY);
  assert_int_equal(list(b, net, "01"), 0);
  SAID(b, "listed 0, 2;");
  strcpy(in.channels[1].name, "Another");
  assert_int_equal(mesh_nets_list(net, &in, listed, b), 0);
  SAID(b, "listed 0, 2;");
  in.channels[1].kind = PNUT_MESH_CHANNEL_KIND_PRIVATE;
  assert_int_equal(mesh_nets_list(net, &in, listed, b), 0);
  SAID(b, "listed 0, 2;");
  assert_int_equal(mesh_nets_list(net, &in, listed, b), -EALREADY);

  /* One of them went, and the flash has it still; or is being told */

  b->nets->config.soon = MINUTE;
  net->about.channels_count = 1;
  mesh_nets_changed(net);
  in.channels_count = 1;
  hold(b);
  assert_int_equal(mesh_nets_list(net, &in, listed, b), 0);
  let_go(b);
  SAID(b, "listed 0, 1;");
  hold(b);
  strcpy(net->about.id, "1");
  mesh_nets_now(net);
  assert_true(net->writing && !net->changed);
  assert_int_equal(mesh_nets_list(net, &in, listed, b), 0);
  let_go(b);
  SAID(b, "listed 0, 1;");

  net->listed = false;
  assert_int_equal(mesh_nets_list(net, &in, listed, b), 0);
  SAID(b, "listed 0, 1;");
}

/****************************************************************************
 * Name: test_nets_now
 *
 * Description:
 *   A record that cannot wait for its time: written at once, or as soon as
 *   the write under way is done; and where the flash fails, tried again as
 *   any other.
 *
 ****************************************************************************/

static void test_nets_now(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct mesh_net_s *net = begin(b);

  b->nets->config.soon = MINUTE;
  strcpy(net->about.id, "1");
  mesh_nets_changed(net);
  pass(b, 50);
  assert_true(net->changed && !net->writing);
  hold(b);
  mesh_nets_now(net);
  assert_true(net->writing);
  strcpy(net->about.id, "2");
  mesh_nets_now(net);
  pass(b, 20);
  let_go(b);
  UNTIL(b, !net->changed && !net->writing);

  jam(b, MC_DIGITS ".about", true);
  strcpy(net->about.id, "3");
  mesh_nets_now(net);
  UNTIL(b, net->changed && !net->writing);
  jam(b, MC_DIGITS ".about", false);
  UNTIL(b, !net->changed && !net->writing);
  nets_again(b);
  assert_string_equal(mesh_nets_find(b->nets, MC)->about.id, "3");
}

/****************************************************************************
 * Name: test_nets_save
 *
 * Description:
 *   A record written now, for whoever waits for it: with what changed before
 *   it was asked for, though a write was under way then.
 *
 ****************************************************************************/

static void test_nets_save(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct mesh_net_s *net = begin(b);

  strcpy(net->about.id, "1");
  assert_int_equal(mesh_nets_save(net, saved, b), 0);
  SAID(b, "saved 0;");
  hold(b);
  strcpy(net->about.id, "2");
  mesh_nets_changed(net);
  UNTIL(b, net->writing);
  strcpy(net->about.id, "3");
  assert_int_equal(mesh_nets_save(net, saved, b), 0);
  assert_int_equal(mesh_nets_save(net, saved, b), -EBUSY);
  assert_int_equal(list(b, net, "0"), 0);
  let_go(b);
  SAID(b, "listed 0, 1;saved 0;");
  hold(b);
  mesh_nets_changed(net);
  UNTIL(b, net->writing);
  assert_int_equal(mesh_nets_save(net, saved, b), 0);
  let_go(b);
  SAID(b, "saved 0;");
  jam(b, MC_DIGITS ".about", true);
  assert_int_equal(mesh_nets_save(net, saved, b), 0);
  SAID(b, "saved -21;");
  nets_again(b);
  assert_string_equal(mesh_nets_find(b->nets, MC)->about.id, "3");
}

/****************************************************************************
 * Name: test_nets_nodes
 *
 * Description:
 *   The nodes are written a minute after one is new, but ten after the write
 *   before; one that fails, ten after it began.  A node that goes while they
 *   are written has them written again at once.  They are there after a
 *   restart.
 *
 ****************************************************************************/

/* Heard again, which alone waits an hour: nothing else waits */

static bool written(FAR struct bench_s *b, FAR struct mesh_net_s *net)
{
  hear(net, 0);
  pass(b, 30);
  return !net->nodes.changed && !net->nodes_writing;
}

static void test_nets_nodes(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct mesh_net_s *net = begin(b);
  struct mesh_when_s when;
  char ids[36][PNUT_NODE_ID_MAX];
  int i;

  for (i = 0; i < 36; i++)
    {
      id_of(i, ids[i]);
    }

  when = mesh_nets_when(b->nets);
  mesh_nodes_contacts(&net->nodes, ids, 36, &when);
  mesh_nets_heard(net);
  g_ahead += MINUTE - 5000;
  assert_false(written(b, net));
  assert_false(there(b, MC_DIGITS ".nodes"));

  hold(b);
  g_ahead += 5000;
  hear(net, 0);
  UNTIL(b, net->nodes_writing);
  mesh_nodes_contacts(&net->nodes, ids, 34, &when);
  assert_int_equal(net->nodes.count, 34);
  mesh_nets_heard(net);
  let_go(b);
  UNTIL(b, there(b, MC_DIGITS ".nodes"));
  UNTIL(b, !net->nodes_writing);
  assert_true(written(b, net));

  jam(b, MC_DIGITS ".nodes", true);
  hear(net, 34);
  g_ahead += 9 * MINUTE;
  assert_false(written(b, net));
  assert_false(net->nodes_failing);
  g_ahead += MINUTE;
  assert_false(written(b, net));
  assert_true(net->nodes_failing);
  jam(b, MC_DIGITS ".nodes", false);
  g_ahead += 9 * MINUTE;
  assert_false(written(b, net));
  g_ahead += MINUTE;
  assert_true(written(b, net));
  assert_false(net->nodes_failing);

  assert_int_equal(list(b, net, "0"), 0);
  SAID(b, "listed 0, 1;");
  nets_again(b);
  SAID(b, "known;loaded 35;");
}

/****************************************************************************
 * Name: test_nets_newer
 *
 * Description:
 *   Files that a newer system wrote are not written over: the channels
 *   cannot be changed, and what else changes is in memory alone.
 *
 ****************************************************************************/

static void test_nets_newer(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct mesh_net_s *net = begin(b);
  uint8_t before[2][256];
  uint8_t after[256];

  hear(net, 1);
  assert_int_equal(list(b, net, "0"), 0);
  SAID(b, "listed 0, 1;");
  assert_int_equal(mesh_nets_finish(b->nets), -EINPROGRESS);
  SAID(b, "finished;");
  newer(b, MC_DIGITS ".about");
  newer(b, MC_DIGITS ".nodes");
  look(b, MC_DIGITS ".about", before[0], 256);
  look(b, MC_DIGITS ".nodes", before[1], 256);

  nets_again(b);
  SAID(b, "known;");
  assert_null(mesh_nets_find(b->nets, MC));
  assert_int_equal(mesh_nets_add(b->nets, MC, &net), 0);
  SAID(b, "loaded 0;");
  assert_true(net->nodes_newer);
  hold(b);
  mesh_nets_changed(net);
  UNTIL(b, net->writing);
  assert_int_equal(list(b, net, "01"), 0);
  assert_int_equal(mesh_nets_save(net, saved, b), 0);
  let_go(b);
  SAID(b, "listed -95, 0;saved -95;");
  assert_false(net->listed);
  assert_int_equal(list(b, net, "01"), -ENOTSUP);
  assert_int_equal(mesh_nets_save(net, saved, b), -ENOTSUP);
  mesh_nets_changed(net);
  hear(net, 2);
  g_ahead += 2 * MINUTE;
  hear(net, 2);
  pass(b, 4 * SOON);
  assert_false(net->nodes.saved);
  assert_int_equal(net->wait, 0);
  assert_int_equal(mesh_nets_finish(b->nets), 0);
  look(b, MC_DIGITS ".about", after, 256);
  assert_memory_equal(before[0], after, 256);
  look(b, MC_DIGITS ".nodes", after, 256);
  assert_memory_equal(before[1], after, 256);
}

/****************************************************************************
 * Name: test_nets_unread
 *
 * Description:
 *   A nodes' file that is damaged gives those before the damage.  One that
 *   the flash cannot read is tried a few times, longer apart each time, and
 *   then the mesh goes on without; one that it reads after all is read.
 *
 ****************************************************************************/

static void test_nets_unread(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct mesh_net_s *net = begin(b);
  char path[128];
  char aside[136];
  uint64_t began;
  int i;

  for (i = 0; i < 40; i++)
    {
      hear(net, i);
    }

  assert_int_equal(list(b, net, "0"), 0);
  SAID(b, "listed 0, 1;");
  mesh_nets_finish(b->nets);
  SAID(b, "finished;");
  path_of(b, MC_DIGITS ".nodes", path);
  sprintf(aside, "%s-aside", path);
  assert_int_equal(rename(path, aside), 0);
  assert_int_equal(mkdir(path, 0700), 0);
  began = turns_now();
  nets_again(b);
  SAID(b, "known;loaded 0;");
  assert_int_equal(mesh_nets_find(b->nets, MC)->tries, MESH_NETS_TRIES);
  assert_true(turns_now() - began >= 15 * READ);

  nets_again(b);
  UNTIL(b, mesh_nets_find(b->nets, MC)->tries == 2);
  assert_int_equal(rmdir(path), 0);
  assert_int_equal(rename(aside, path), 0);
  SAID(b, "known;loaded 40;");

  spoil(b, MC_DIGITS ".nodes", 3000, 0xff);
  nets_again(b);
  UNTIL(b, mesh_nets_find(b->nets, MC)->loaded);
  assert_in_range(mesh_nets_find(b->nets, MC)->nodes.count, 1, 39);
  assert_false(mesh_nets_find(b->nets, MC)->nodes_newer);
  assert_int_equal(mesh_nets_find(b->nets, MC)->tries, 0);
}

/****************************************************************************
 * Name: test_nets_folder
 *
 * Description:
 *   While the folder cannot be read, nothing is known: which meshes there
 *   are is asked again, and none may be added meanwhile.  And more records
 *   than there is room for: so many are used, and there is no room for
 *   another.
 *
 ****************************************************************************/

static void test_nets_folder(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct mesh_net_s *net;
  FAR FILE *f;
  char aside[128];
  char path[128];
  char id[40];
  int i;

  assert_int_equal(rmdir(b->files), 0);
  f = fopen(b->files, "w");
  assert_non_null(f);
  fclose(f);
  nets_comes(b);
  UNTIL(b, b->nets->wait == 8 * RETRY);
  assert_false(b->nets->known);
  assert_int_equal(mesh_nets_add(b->nets, MC, &net), -EAGAIN);
  assert_int_equal(mesh_nets_finish(b->nets), 0);
  assert_int_equal(unlink(b->files), 0);
  assert_int_equal(mkdir(b->files, 0700), 0);
  SAID(b, "known;");
  assert_int_equal(mesh_nets_add(b->nets, "", &net), -EINVAL);

  for (i = 0; i < MESH_NETS_MAX; i++)
    {
      sprintf(id, "org.example.m%d", i);
      assert_int_equal(mesh_nets_add(b->nets, id, &net), 0);
      UNTIL(b, net->loaded);
      assert_int_equal(mesh_nets_save(net, saved, b), 0);
      UNTIL(b, net->save_done == NULL);
    }

  assert_int_equal(mesh_nets_add(b->nets, MC, &net), -ENOSPC);

  /* One of them gone, another in its place, and then it is back: nine */

  mesh_files_digits("org.example.m0", id);
  sprintf(path, "%s/%s.about", b->files, id);
  sprintf(aside, "%s/aside", b->dir);
  assert_int_equal(rename(path, aside), 0);
  nets_again(b);
  assert_int_equal(b->nets->count, MESH_NETS_MAX - 1);
  assert_int_equal(mesh_nets_add(b->nets, MC, &net), 0);
  assert_int_equal(mesh_nets_save(net, saved, b), 0);
  UNTIL(b, net->save_done == NULL);
  assert_int_equal(rename(aside, path), 0);
  nets_again(b);
  assert_int_equal(b->nets->count, MESH_NETS_MAX);
}

/****************************************************************************
 * Name: test_nets_twins
 *
 * Description:
 *   Two ids whose files have the same name: the one that is known has them.
 *   Where nobody is known to, the first has them, and none of the other's
 *   nodes, which are written over.
 *
 ****************************************************************************/

static void test_nets_twins(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct mesh_net_s *net;

  begin(b);
  assert_int_equal(mesh_nets_add(b->nets, TWIN_A, &net), 0);
  assert_int_equal(mesh_nets_add(b->nets, TWIN_A, &net), -EEXIST);
  assert_int_equal(mesh_nets_add(b->nets, TWIN_B, &net), -EEXIST);
  assert_null(mesh_nets_find(b->nets, TWIN_B));

  SAID(b, "loaded 0;");
  hear(mesh_nets_find(b->nets, TWIN_A), 1);
  assert_int_equal(mesh_nets_finish(b->nets), -EINPROGRESS);
  SAID(b, "finished;");
  nets_again(b);
  assert_int_equal(mesh_nets_add(b->nets, TWIN_B, &net), 0);
  SAID(b, "known;loaded 0;");
  assert_int_equal(net->tries, 0);
  hear(net, 2);
  hear(net, 3);
  assert_int_equal(mesh_nets_finish(b->nets), -EINPROGRESS);
  SAID(b, "finished;");
  nets_again(b);
  assert_int_equal(mesh_nets_add(b->nets, TWIN_B, &net), 0);
  SAID(b, "known;loaded 2;");
}

/****************************************************************************
 * Name: test_nets_timer
 *
 * Description:
 *   All of it by one timer, with nobody calling: the soonest of what waits,
 *   of every mesh, though another ran for longer.
 *
 ****************************************************************************/

static void test_nets_timer(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct mesh_net_s *one = begin(b);
  FAR struct mesh_net_s *two;

  assert_int_equal(mesh_nets_add(b->nets, MT, &two), 0);
  SAID(b, "loaded 0;");
  hear(two, 0);
  mesh_nets_changed(one);
  UNTIL(b, there(b, MC_DIGITS ".about"));
  assert_false(there(b, MT_DIGITS ".nodes"));

  /* The clock goes ahead, which no timer hears of: another change has it
   * looked at
   */

  g_ahead += MINUTE - SOON - 100;
  mesh_nets_changed(two);
  UNTIL(b, there(b, MT_DIGITS ".about"));
  assert_false(there(b, MT_DIGITS ".nodes"));
  UNTIL(b, there(b, MT_DIGITS ".nodes"));
}

/****************************************************************************
 * Name: test_nets_finish
 *
 * Description:
 *   The last writes: nothing to do, all of what changed, what changed while
 *   a write was under way, and a flash that takes none of it, which ends all
 *   the same.  Stopped with work under way, nothing is called any more.
 *
 ****************************************************************************/

static void test_nets_finish(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct mesh_net_s *net = begin(b);

  assert_int_equal(mesh_nets_finish(b->nets), 0);
  mesh_nets_changed(net);
  assert_int_equal(mesh_nets_finish(b->nets), -EINPROGRESS);
  SAID(b, "finished;");
  assert_true(there(b, MC_DIGITS ".about"));
  mesh_nets_heard(net);
  pass(b, 20);
  SAID(b, "");
  nets_again(b);
  SAID(b, "known;loaded 0;");
  net = mesh_nets_find(b->nets, MC);

  hold(b);
  assert_int_equal(list(b, net, "01"), 0);
  strcpy(net->about.id, "1");
  mesh_nets_changed(net);
  hear(net, 0);
  assert_int_equal(mesh_nets_finish(b->nets), -EINPROGRESS);
  hear(net, 1);
  pass(b, 50);
  SAID(b, "");
  let_go(b);
  SAID(b, "listed 0, 2;finished;");
  nets_again(b);
  SAID(b, "known;loaded 1;");
  net = mesh_nets_find(b->nets, MC);
  assert_string_equal(net->about.id, "1");
  assert_int_equal(net->about.channels_count, 2);

  jam(b, MC_DIGITS ".about", true);
  jam(b, MC_DIGITS ".nodes", true);
  mesh_nets_changed(net);
  hear(net, 2);
  assert_int_equal(mesh_nets_finish(b->nets), -EINPROGRESS);
  SAID(b, "finished;");

  hold(b);
  jam(b, MC_DIGITS ".about", false);
  assert_int_equal(list(b, net, "0"), 0);
  assert_int_equal(mesh_nets_save(net, saved, b), 0);
  nets_goes(b);
  let_go(b);
  pass(b, 50);
  SAID(b, "");

  hold(b);
  nets_comes(b);
  nets_goes(b);
  let_go(b);
  pass(b, 50);
  SAID(b, "");
  nets_comes(b);
  SAID(b, "known;loaded 1;");
  hold(b);
  assert_int_equal(mesh_nets_add(b->nets, MT, &net), 0);
  nets_goes(b);
  let_go(b);
  pass(b, 50);
  SAID(b, "");
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

#define NETS_TEST(name) cmocka_unit_test_setup_teardown(name, setup, teardown)

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    NETS_TEST(test_nets_about),
    NETS_TEST(test_nets_list),
    NETS_TEST(test_nets_same),
    NETS_TEST(test_nets_now),
    NETS_TEST(test_nets_save),
    NETS_TEST(test_nets_nodes),
    NETS_TEST(test_nets_newer),
    NETS_TEST(test_nets_unread),
    NETS_TEST(test_nets_folder),
    NETS_TEST(test_nets_twins),
    NETS_TEST(test_nets_timer),
    NETS_TEST(test_nets_finish),
  };

  return cmocka_run_group_tests_name("mesh_nets", tests, NULL, NULL);
}
