/****************************************************************************
 * pnut-os/tests/unit/test_mesh_cmd.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The developer's mesh command (src/commands/mesh.c), typed at a fake mesh
 * layer: what each form asks of it, what is said of each answer and of each
 * error, and that nothing typed of a channel's key is ever printed.  The
 * command is compiled here, its main() called from a job of the loop that
 * the fake runs on, and what it prints kept, its errors apart.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/msg.h>
#include <pnut/timer.h>
#include <pnut/worker.h>

#include "pnut/mesh.pnut.h"
#include "pnut/mesh.topics.h"

/* The command itself: its loop at the test's sockets, what it prints kept,
 * its own waits ten times shorter, the time it gives a slow call noted, and
 * what it leaves of a key in its memory looked for
 */

static void said_defaults(FAR struct pnut_loop_config_s *config);
static void said_print(FAR FILE *file, FAR const char *fmt, ...)
  __attribute__((format(printf, 2, 3)));
static uint32_t said_wait(uint32_t ms);
static int said_add(FAR struct pnut_mesh_client_s *client,
                    FAR const pnut_mesh_add_channel_request_t *in,
                    uint32_t ms, pnut_mesh_add_channel_done_t done,
                    FAR void *arg);
static void said_free(FAR void *ptr);

#define main                    mesh_command
#define pnut_loop_defaults      said_defaults
#define printf(...)             said_print(stdout, __VA_ARGS__)
#define fprintf                 said_print
#define pnut_timer_start(loop, ms, ...) \
  pnut_timer_start(loop, (ms) / 10, __VA_ARGS__)
#define free                    said_free
#define pnut_mesh_add_channel   said_add
#define pnut_mesh_remove_channel(client, in, ms, done, arg) \
  pnut_mesh_remove_channel(client, in, said_wait(ms), done, arg)
#define pnut_mesh_advertise(client, in, ms, done, arg) \
  pnut_mesh_advertise(client, in, said_wait(ms), done, arg)
#define pnut_mesh_new_identity(client, in, ms, done, arg) \
  pnut_mesh_new_identity(client, in, said_wait(ms), done, arg)
#include "../../src/commands/mesh.c"
#undef main
#undef pnut_loop_defaults
#undef printf
#undef fprintf
#undef pnut_timer_start
#undef free
#undef pnut_mesh_add_channel
#undef pnut_mesh_remove_channel
#undef pnut_mesh_advertise
#undef pnut_mesh_new_identity

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NTYPED  32
#define NARGS   10
#define NLINE   512
#define NSAID   8192
#define NASKED  512

#define MC      "org.pnut.mesh.mc"

/* The fake's nodes, a page of the interface's and a half */

#define NNODES  24

/* A made-up key of a channel, and a link with it */

#define KEY     "00112233445566778899aabbccddeeff"
#define SPACED  "0011 2233 4455 6677 8899 aabb ccdd eeff"
#define LINK    "meshcore://channel/add?name=Club&secret=" KEY

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* The pages of nodes the fake gives, but for PAGES_GOOD none that the
 * interface has
 */

enum pages_e
{
  PAGES_GOOD = 0,
  PAGES_SAME,                     /* The first again, whatever is asked */
  PAGES_ZERO,                     /* The last node of each has no order */
  PAGES_EMPTY                     /* None in it, and more to come */
};

/* A line typed, its words after the command's name with a | between them,
 * and how the fake answers: an error's code, or OK
 */

struct typed_s
{
  FAR const char *line;
  uint32_t code;
  uint32_t wait_s;
  int status;                     /* With the code; 0: unavailable */
};

/* What comes of such pages: what was asked, how many nodes were said, and
 * the last line
 */

struct paged_s
{
  int pages;
  int said;
  FAR const char *asked;
  FAR const char *end;
};

struct fixture_s
{
  FAR struct pnut_loop_s *loop;
  struct pnut_module_s module;            /* The mesh program */
  struct pnut_mesh_server_s server;
  FAR struct pnut_publisher_s *pub;
  FAR const struct typed_s *typed;        /* Until one without a word */
  int ntyped;
  int now;                                /* The line running */
  bool absent;                            /* No mesh program runs */
  int nodes;                              /* Heard, in all */
  int pages;                              /* enum pages_e */
  FAR const char *name;                   /* The first node's, the first
                                           * channel's and the owner's
                                           * node's; NULL: their own */
  int kinds;                              /* Channels, a kind each */
  int identity;                           /* MyNode's */
  FAR const pnut_mesh_info_t *info;       /* On the topic; NULL: nothing */
  uint32_t late;                          /* Until NewIdentity's answer */
  struct pnut_request_s held;
  int exit[NTYPED];
  uint32_t wait[NTYPED];                  /* The time given to its call */
  char said[NTYPED][NSAID];
  char erred[NTYPED][NLINE];              /* On its standard error */
  char asked[NTYPED][NASKED];             /* What the fake was asked */
  bool left[NTYPED];                      /* A key is left in its words, or
                                           * in its memory */
  FAR char *argv[NARGS];                  /* Its words */
  int argc;
  FAR const pnut_mesh_add_channel_request_t *add; /* Its channel's */
  bool done;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[40];
static FAR struct fixture_s *g_f;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void said_defaults(FAR struct pnut_loop_config_s *config)
{
  pnut_loop_defaults(config);
  config->rundir = g_dir;
}

/* Whether the words typed, or the channel to add, still have a key */

static void said_left(FAR const pnut_mesh_add_channel_request_t *add)
{
  static const pnut_mesh_add_channel_request_t none;
  int i;

  for (i = 1; i < g_f->argc; i++)
    {
      g_f->left[g_f->now] |= strstr(g_f->argv[i], "0011") != NULL;
    }

  if (add != NULL)
    {
      g_f->left[g_f->now] |= memcmp(add, &none, sizeof(none)) != 0;
    }
}

static void said_print(FAR FILE *file, FAR const char *fmt, ...)
{
  bool err = file == stderr;
  FAR char *said = err ? g_f->erred[g_f->now] : g_f->said[g_f->now];
  size_t len = strlen(said);
  va_list ap;

  va_start(ap, fmt);
  vsnprintf(said + len, (err ? NLINE : NSAID) - len, fmt, ap);
  va_end(ap);

  /* The call has gone out, and may be answered in half a minute: what it
   * was asked with has no business here any more
   */

  if (g_f->add != NULL)
    {
      said_left(g_f->add);
    }
}

static uint32_t said_wait(uint32_t ms)
{
  g_f->wait[g_f->now] = ms;
  return ms;
}

static int said_add(FAR struct pnut_mesh_client_s *client,
                    FAR const pnut_mesh_add_channel_request_t *in,
                    uint32_t ms, pnut_mesh_add_channel_done_t done,
                    FAR void *arg)
{
  g_f->add = in;
  said_left(NULL);
  return pnut_mesh_add_channel(client, in, said_wait(ms), done, arg);
}

static void said_free(FAR void *ptr)
{
  static const struct mesh_cmd_s none;

  g_f->left[g_f->now] |= memcmp(ptr, &none, sizeof(none)) != 0;
  g_f->add = NULL;
  free(ptr);
}

static int setup(void **state)
{
  snprintf(g_dir, sizeof(g_dir), "/tmp/pnut-mesh-cmd-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  g_f = calloc(1, sizeof(*g_f));
  assert_non_null(g_f);
  g_f->identity = PNUT_MESH_MY_NODE_IDENTITY_READY;
  *state = g_f;
  return 0;
}

static int teardown(void **state)
{
  static const char * const files[] =
  {
    "mesh", "topic.mesh/last", "topic.mesh"
  };

  char path[80];
  size_t i;

  for (i = 0; i < sizeof(files) / sizeof(files[0]); i++)
    {
      snprintf(path, sizeof(path), "%s/%s", g_dir, files[i]);
      remove(path);
    }

  free(g_f);
  assert_int_equal(rmdir(g_dir), 0);
  return 0;
}

static void late(FAR struct pnut_loop_s *loop,
                 FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_loop_stop(loop, 0);
}

/* The fake mesh layer: what it was asked, a line for each call */

static void fake_asked(FAR struct fixture_s *f, FAR const char *fmt, ...)
{
  FAR char *asked = f->asked[f->now];
  size_t len = strlen(asked);
  va_list ap;

  va_start(ap, fmt);
  vsnprintf(asked + len, NASKED - len, fmt, ap);
  va_end(ap);
}

/* A line that is to fail does, with a text that the command must not take
 * for its own words: it may hold what was typed
 */

static bool fake_refused(FAR struct fixture_s *f,
                         FAR const struct pnut_request_s *req)
{
  FAR const struct typed_s *typed = &f->typed[f->now];

  if (typed->code == 0 && typed->status == 0)
    {
      return false;
    }

  pnut_mesh_fail_wait(&f->server, req, typed->status != 0 ? typed->status :
                      PNUT_STATUS_UNAVAILABLE, typed->code, typed->wait_s,
                      KEY);
  return true;
}

static void fake_node(int i, FAR pnut_mesh_node_t *node)
{
  int j;

  memset(node, 0, sizeof(*node));
  for (j = 0; j < 32; j++)
    {
      snprintf(node->id + j * 2, 3, "%02x", (i + j) & 0xff);
    }

  node->order = 1000 - i;
  if (i == 0)
    {
      strlcpy(node->name, g_f->name != NULL ? g_f->name : "Hill",
              sizeof(node->name));
      node->kind         = PNUT_MESH_NODE_KIND_MESH_NODE_REPEATER;
      node->heard        = 1798575667;
      node->has_hops     = true;
      node->has_rssi_dbm = true;
      node->rssi_dbm     = -97;
      node->has_snr_cdb  = true;
      node->snr_cdb      = -625;
      node->contact      = true;
      node->key_changed  = true;
    }
}

static void fake_nodes(FAR struct pnut_mesh_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_mesh_nodes_request_t *in,
                       FAR void *arg)
{
  static pnut_mesh_nodes_t out;
  FAR struct fixture_s *f = arg;
  int i = in->after == 0 || f->pages == PAGES_SAME ? 0 :
          1001 - (int)in->after;

  fake_asked(f, "nodes [%s] after %u\n", in->mesh, (unsigned)in->after);
  if (fake_refused(f, req))
    {
      return;
    }

  memset(&out, 0, sizeof(out));
  for (; i < f->nodes && out.nodes_count < 16; i++)
    {
      fake_node(i, &out.nodes[out.nodes_count++]);
    }

  if (f->pages == PAGES_ZERO)
    {
      out.nodes[out.nodes_count - 1].order = 0;
    }
  else if (f->pages == PAGES_EMPTY)
    {
      out.nodes_count = 0;
    }

  out.more  = f->pages != PAGES_GOOD || i < f->nodes;
  out.count = f->nodes;
  pnut_mesh_nodes_reply(server, req, PNUT_STATUS_OK, &out);
}

static void fake_one(FAR struct pnut_mesh_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_mesh_node_request_t *in, FAR void *arg)
{
  FAR struct fixture_s *f = arg;
  pnut_mesh_node_t out;

  fake_asked(f, "node [%s] %s\n", in->mesh, in->id);
  if (!fake_refused(f, req))
    {
      fake_node(atoi(in->id), &out);
      pnut_mesh_node_reply(server, req, PNUT_STATUS_OK, &out);
    }
}

static void fake_mine(FAR struct fixture_s *f, FAR const char *mesh,
                      FAR pnut_mesh_my_node_t *out)
{
  memset(out, 0, sizeof(*out));
  strlcpy(out->mesh, mesh[0] != '\0' ? mesh : MC, sizeof(out->mesh));
  out->identity = (pnut_mesh_my_node_identity_t)f->identity;
  if (f->identity == PNUT_MESH_MY_NODE_IDENTITY_READY)
    {
      memset(out->id, 'c', 64);
      strlcpy(out->name, f->name != NULL ? f->name : "M-CCCC",
              sizeof(out->name));
      strlcpy(out->node, "CCCC", sizeof(out->node));
    }
}

static void fake_my_node(FAR struct pnut_mesh_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_mesh_my_node_request_t *in,
                         FAR void *arg)
{
  FAR struct fixture_s *f = arg;
  pnut_mesh_my_node_t out;

  fake_asked(f, "my node [%s]\n", in->mesh);
  if (!fake_refused(f, req))
    {
      fake_mine(f, in->mesh, &out);
      out.advert_mesh = in->mesh[0] != '\0' ? 1798575667 : 0;
      pnut_mesh_my_node_reply(server, req, PNUT_STATUS_OK, &out);
    }
}

static void fake_channel(int i, FAR pnut_mesh_channel_t *out)
{
  static FAR const char * const names[] =
  {
    "Public", "#pnut-test", "Chess club"
  };

  memset(out, 0, sizeof(*out));
  snprintf(out->id, sizeof(out->id), "ch:000000000000000%d", i);
  strlcpy(out->name, i == 0 && g_f->name != NULL ? g_f->name : names[i],
          sizeof(out->name));
  out->kind = (pnut_mesh_channel_kind_t)i;
}

static void fake_channels(FAR struct pnut_mesh_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_mesh_channels_request_t *in,
                          FAR void *arg)
{
  static pnut_mesh_channels_t out;
  FAR struct fixture_s *f = arg;

  fake_asked(f, "channels [%s]\n", in->mesh);
  if (fake_refused(f, req))
    {
      return;
    }

  memset(&out, 0, sizeof(out));
  while (out.channels_count < f->kinds)
    {
      fake_channel(out.channels_count, &out.channels[out.channels_count]);
      out.channels_count++;
    }

  out.max = 32;
  pnut_mesh_channels_reply(server, req, PNUT_STATUS_OK, &out);
}

static void fake_add(FAR struct pnut_mesh_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_mesh_add_channel_request_t *in,
                     FAR void *arg)
{
  FAR struct fixture_s *f = arg;
  pnut_mesh_channel_t out;

  fake_asked(f, "add [%s] name [%s] key [%s] link [%s]\n", in->mesh,
             in->name, in->key, in->link);
  if (!fake_refused(f, req))
    {
      fake_channel(in->key[0] != '\0' || in->link[0] != '\0' ? 2 : 1, &out);
      pnut_mesh_add_channel_reply(server, req, PNUT_STATUS_OK, &out);
    }
}

static void fake_leave(FAR struct pnut_mesh_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_mesh_remove_channel_request_t *in,
                       FAR void *arg)
{
  static const pnut_mesh_reply_t out;
  FAR struct fixture_s *f = arg;

  fake_asked(f, "leave [%s] %s\n", in->mesh, in->id);
  if (!fake_refused(f, req))
    {
      pnut_mesh_remove_channel_reply(server, req, PNUT_STATUS_OK, &out);
    }
}

static void fake_advertise(FAR struct pnut_mesh_server_s *server,
                           FAR const struct pnut_request_s *req,
                           FAR const pnut_mesh_advertise_request_t *in,
                           FAR void *arg)
{
  static const pnut_mesh_reply_t out;
  FAR struct fixture_s *f = arg;

  fake_asked(f, "advertise [%s]%s\n", in->mesh,
             in->neighbours ? " to the neighbours" : "");
  if (!fake_refused(f, req))
    {
      pnut_mesh_advertise_reply(server, req, PNUT_STATUS_OK, &out);
    }
}

static void fake_made(FAR struct pnut_loop_s *loop,
                      FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct fixture_s *f = arg;
  pnut_mesh_my_node_t out;

  fake_mine(f, MC, &out);
  pnut_mesh_new_identity_reply(&f->server, &f->held, PNUT_STATUS_OK, &out);
}

static void fake_new(FAR struct pnut_mesh_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_mesh_new_identity_request_t *in,
                     FAR void *arg)
{
  FAR struct fixture_s *f = arg;

  fake_asked(f, "new identity [%s]%s\n", in->mesh,
             in->replace ? ", replace" : "");
  if (!fake_refused(f, req))
    {
      f->held = *req;
      assert_int_equal(pnut_timer_start(f->loop, f->late + 1, 0, fake_made,
                                        f, NULL), 0);
    }
}

static const struct pnut_mesh_handlers_s g_fake =
{
  .nodes          = fake_nodes,
  .node           = fake_one,
  .my_node        = fake_my_node,
  .channels       = fake_channels,
  .add_channel    = fake_add,
  .remove_channel = fake_leave,
  .advertise      = fake_advertise,
  .new_identity   = fake_new
};

/* On a worker: each line as the shell gives it to the command */

static void typed_run(FAR void *arg)
{
  FAR struct fixture_s *f = arg;
  FAR char *rest;
  char line[NLINE];
  int i;

  for (i = 0; i < f->ntyped; i++)
    {
      strlcpy(line, f->typed[i].line, sizeof(line));
      rest = line[0] != '\0' ? line : NULL;
      f->argv[0] = "mesh";
      for (f->argc = 1; f->argc < NARGS - 1 && rest != NULL; f->argc++)
        {
          f->argv[f->argc] = strsep(&rest, "|");
        }

      f->argv[f->argc] = NULL;
      f->now = i;
      f->exit[i] = mesh_command(f->argc, f->argv);
      said_left(NULL);
    }
}

static void typed_done(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct fixture_s *f = arg;

  f->done = true;
  pnut_loop_stop(loop, 0);
}

static int program_start(FAR struct pnut_module_s *module,
                         FAR struct pnut_loop_s *loop)
{
  FAR struct fixture_s *f = g_f;

  if (!f->absent)
    {
      assert_int_equal(pnut_mesh_serve(loop, "mesh", 4, &g_fake, f,
                                       &f->server), 0);
      assert_int_equal(pnut_mesh_info_advertise(loop, &f->pub), 0);
      if (f->info != NULL)
        {
          assert_int_equal(pnut_mesh_info_publish(f->pub, f->info), 0);
        }
    }

  pnut_module_ready(module);
  assert_true(pnut_job_submit(loop, typed_run, typed_done, f) >= 0);
  return 0;
}

static void program_stop(FAR struct pnut_module_s *module,
                         FAR struct pnut_loop_s *loop)
{
  if (!g_f->absent)
    {
      pnut_topic_unadvertise(g_f->pub);
      pnut_mesh_close(&g_f->server);
    }
}

/* The fake, until the lines typed have all run */

static void run(FAR struct fixture_s *f, FAR const struct typed_s *typed,
                int ntyped)
{
  struct pnut_loop_config_s config;

  assert_true(ntyped <= NTYPED);
  f->typed  = typed;
  f->ntyped = ntyped;
  f->done   = false;
  memset(f->said, 0, sizeof(f->said));
  memset(f->erred, 0, sizeof(f->erred));
  memset(f->asked, 0, sizeof(f->asked));
  memset(f->wait, 0, sizeof(f->wait));
  memset(f->left, 0, sizeof(f->left));

  pnut_loop_defaults(&config);
  config.rundir = g_dir;
  assert_int_equal(pnut_loop_create(&config, &f->loop), 0);

  memset(&f->module, 0, sizeof(f->module));
  f->module.name  = "program";
  f->module.start = program_start;
  f->module.stop  = program_stop;
  assert_int_equal(pnut_module_add(f->loop, &f->module), 0);

  pnut_timer_start(f->loop, 20000, 0, late, NULL, NULL);
  assert_int_equal(pnut_loop_run(f->loop), 0);
  pnut_loop_destroy(f->loop);
  assert_true(f->done);
}

#define RUN(f, typed) run(f, typed, sizeof(typed) / sizeof(typed[0]))

/* What the command said and asked, and that it did what was typed, or
 * failed, with nothing on its standard output
 */

static void check_done(FAR struct fixture_s *f, int i, FAR const char *asked,
                       FAR const char *said)
{
  assert_string_equal(f->asked[i], asked);
  assert_string_equal(f->said[i], said);
  assert_string_equal(f->erred[i], "");
  assert_int_equal(f->exit[i], EXIT_SUCCESS);
}

static void check_failed(FAR struct fixture_s *f, int i,
                         FAR const char *erred)
{
  assert_string_equal(f->said[i], "");
  if (erred != NULL)
    {
      assert_string_equal(f->erred[i], erred);
    }

  assert_int_equal(f->exit[i], EXIT_FAILURE);
}

/* mesh alone: the topic, in words */

static void test_mesh_cmd_state(void **state)
{
  static const struct typed_s typed[] =
  {
    { "" }
  };

  static FAR const char * const words[] =
  {
    "No mesh: LoRa is off (settings set radio lora.app <mesh>)\n",
    "No mesh: a program that is no mesh has the radio\n",
    MC ": the owner's keys cannot be read (mesh identity says more)\n",
    MC ": no identity yet (mesh -m <mesh> identity new)\n",
    MC ": airplane mode\n",
    MC ": no region confirmed: it hears, and sends nothing (settings set "
    "radio region EU868)\n",
    MC ": starting\n",
    MC ": on\n"
  };

  static pnut_mesh_info_t info;
  FAR struct fixture_s *f = *state;
  char said[256];
  int i;

  assert_int_equal(sizeof(words) / sizeof(words[0]),
                   _PNUT_MESH_INFO_STATE_ARRAYSIZE);
  f->info = &info;
  for (i = 0; i < _PNUT_MESH_INFO_STATE_ARRAYSIZE; i++)
    {
      memset(&info, 0, sizeof(info));
      info.state = (pnut_mesh_info_state_t)i;
      if (i > PNUT_MESH_INFO_STATE_OTHER)
        {
          strlcpy(info.mesh, MC, sizeof(info.mesh));
          info.heard = 12;
        }

      if (i > PNUT_MESH_INFO_STATE_NO_IDENTITY)
        {
          strlcpy(info.node, "7F3A", sizeof(info.node));
        }

      snprintf(said, sizeof(said), "%s%s%s", words[i],
               info.node[0] != '\0' ? "The owner's node: 7F3A\n" : "",
               info.mesh[0] != '\0' ? "Nodes heard: 12\n" : "");
      RUN(f, typed);
      check_done(f, 0, "", said);
    }
}

/* Nodes, a page after another as far as was asked, and one alone */

#define NODE0 "000102030405060708090a0b0c0d0e0f" \
              "101112131415161718191a1b1c1d1e1f"
#define NODE1 "0102030405060708090a0b0c0d0e0f10" \
              "1112131415161718191a1b1c1d1e1f20"
#define SAID0 NODE0 "  Hill\n  a repeater, heard 2026-12-29 20:21 UTC, " \
              "0 hops, -97 dBm, SNR -6.25 dB, a contact, came with " \
              "another key and was refused\n"
#define SAID1 NODE1 "\n  kind not known, never heard\n"

static int said_nodes(FAR const char *said)
{
  int n = 0;

  for (; (said = strstr(said, "\n  ")) != NULL; said++)
    {
      n++;
    }

  return n;
}

static void test_mesh_cmd_nodes(void **state)
{
  static const struct typed_s typed[] =
  {
    { "nodes|2" },
    { "nodes" },
    { "nodes|100" },
    { "-m|org.example.mesh|nodes|16" },
    { "node|0" },
    { "-m|org.example.mesh|node|1" },
  };

  static const struct typed_s empty[] =
  {
    { "nodes" }
  };

  FAR struct fixture_s *f = *state;

  f->nodes = NNODES;
  RUN(f, typed);
  check_done(f, 0, "nodes [] after 0\n", SAID0 SAID1 "2 of 24 nodes\n");

  assert_string_equal(f->asked[1], "nodes [] after 0\nnodes [] after 985\n");
  assert_int_equal(said_nodes(f->said[1]), 20);
  assert_non_null(strstr(f->said[1], "\n20 of 24 nodes\n"));

  assert_string_equal(f->asked[2], "nodes [] after 0\nnodes [] after 985\n");
  assert_int_equal(said_nodes(f->said[2]), 24);
  assert_non_null(strstr(f->said[2], "\n24 of 24 nodes\n"));

  assert_string_equal(f->asked[3], "nodes [org.example.mesh] after 0\n");
  assert_int_equal(said_nodes(f->said[3]), 16);

  check_done(f, 4, "node [] 0\n", SAID0);
  check_done(f, 5, "node [org.example.mesh] 1\n", SAID1);

  f->nodes = 0;
  RUN(f, empty);
  check_done(f, 0, "nodes [] after 0\n", "No nodes\n");
}

/* A page that is not below the one before ends the list: no node is said
 * twice, and nothing is asked for ever.  The count says what is missing.
 */

static void test_mesh_cmd_pages(void **state)
{
  static const struct typed_s typed[] =
  {
    { "nodes|4294967295" }
  };

  static const struct paged_s want[] =
  {
    { PAGES_SAME, 16, "nodes [] after 0\nnodes [] after 985\n",
      "\n16 of 24 nodes\n" },
    { PAGES_ZERO, 16, "nodes [] after 0\n", "\n16 of 24 nodes\n" },
    { PAGES_EMPTY, 0, "nodes [] after 0\n", "0 of 24 nodes\n" },
  };

  FAR struct fixture_s *f = *state;
  size_t i;

  f->nodes = NNODES;
  for (i = 0; i < sizeof(want) / sizeof(want[0]); i++)
    {
      f->pages = want[i].pages;
      RUN(f, typed);
      assert_string_equal(f->asked[0], want[i].asked);
      assert_int_equal(said_nodes(f->said[0]), want[i].said);
      assert_non_null(strstr(f->said[0], want[i].end));
      assert_int_equal(f->exit[0], EXIT_SUCCESS);
    }
}

/* A name is a stranger's: what would move the console's cursor, or begin a
 * line of its own, is a ? in it, and letters of any language are whole
 */

static void test_mesh_cmd_names(void **state)
{
  static const struct typed_s typed[] =
  {
    { "nodes|1" },
    { "channels" },
    { "identity" },
  };

  FAR struct fixture_s *f = *state;
  int i;

  f->nodes = 1;
  f->kinds = 1;
  f->name  = "\x1b[2JJe\xc5\xbc\r\nHill\x7f\t";
  RUN(f, typed);
  assert_non_null(strstr(f->said[0], "  ?[2JJe\xc5\xbc??Hill??\n"
                                     "  a repeater"));
  assert_non_null(strstr(f->said[1], "  ?[2JJe\xc5\xbc??Hill??, public\n"));
  assert_non_null(strstr(f->said[2], "  ?[2JJe\xc5\xbc??Hill??, written "
                                     "short CCCC\n"));
  for (i = 0; i < f->ntyped; i++)
    {
      assert_int_equal(f->exit[i], EXIT_SUCCESS);
    }
}

/* The channels, joined and left */

static void test_mesh_cmd_channels(void **state)
{
  static const struct typed_s typed[] =
  {
    { "channels" },
    { "add|#pnut-test" },
    { "add|Chess club|" SPACED },
    { "-m|" MC "|add|" LINK },
    { "leave|ch:0000000000000001" },
    { "-m|" MC "|channels" },
    { "-m|" MC "|leave|ch:0000000000000002" },
  };

  FAR struct fixture_s *f = *state;
  int i;

  f->kinds = 3;
  RUN(f, typed);
  check_done(f, 0, "channels []\n",
             "ch:0000000000000000  Public, public\n"
             "ch:0000000000000001  #pnut-test, named\n"
             "ch:0000000000000002  Chess club, private\n"
             "3 of 32 channels\n");
  check_done(f, 1, "add [] name [#pnut-test] key [] link []\n",
             "ch:0000000000000001  #pnut-test, named\n");
  check_done(f, 2, "add [] name [Chess club] key [" SPACED "] link []\n",
             "ch:0000000000000002  Chess club, private\n");
  check_done(f, 3, "add [" MC "] name [] key [] link [" LINK "]\n",
             "ch:0000000000000002  Chess club, private\n");
  check_done(f, 4, "leave [] ch:0000000000000001\n", "Left\n");
  assert_string_equal(f->asked[5], "channels [" MC "]\n");
  check_done(f, 6, "leave [" MC "] ch:0000000000000002\n", "Left\n");

  /* The first key of all waits for its seal; and what was typed of a key
   * is gone from the command's words once it was read
   */

  for (i = 1; i <= 3; i++)
    {
      assert_int_equal(f->wait[i], 30000);
      assert_false(f->left[i]);
    }

  /* A provider that writes to a slow flash is waited for as long */

  assert_int_equal(f->wait[4], 30000);
  assert_int_equal(f->wait[6], 30000);

  f->kinds = 0;
  run(f, &typed[0], 1);
  check_done(f, 0, "channels []\n", "0 of 32 channels\n");
}

/* What was typed of a key is never said, whatever becomes of it: not one
 * that is too long, nor what the layer writes beside an error.  And it does
 * not stay in the command's words, however they were typed.
 */

static void test_mesh_cmd_key(void **state)
{
  static const struct typed_s typed[] =
  {
    { "add|Club|" KEY, PNUT_MESH_ERROR_CODE_BAD_CHANNEL },
    { "add|" LINK, PNUT_MESH_ERROR_CODE_STORE },
    { "add|" KEY, PNUT_MESH_ERROR_CODE_BAD_CHANNEL },
    { "add|Club|" KEY, 0, 0, PNUT_STATUS_INVALID },
    { "add|Club|" KEY, 99 },
    { "add|" KEY "|Club", PNUT_MESH_ERROR_CODE_BAD_CHANNEL },
    { "add|Club|" SPACED " " SPACED },
    { "add|" LINK LINK LINK LINK },
    { "add|Club|" KEY "|" KEY },
    { "add|Club|0011|2233|4455|6677" },
    { "-m|" LINK LINK "|add|Club|" KEY },
    { "-m|add|Club|" KEY },
    { "ad|Club|" KEY },
  };

  FAR struct fixture_s *f = *state;
  int i;

  RUN(f, typed);
  for (i = 0; i < f->ntyped; i++)
    {
      check_failed(f, i, NULL);
      assert_int_not_equal(f->erred[i][0], '\0');
      assert_null(strstr(f->erred[i], "0011"));
      assert_null(strstr(f->erred[i], "://"));
      assert_int_equal(f->asked[i][0] != '\0', i < 6);
      assert_false(f->left[i]);
    }

  assert_string_equal(f->erred[0], "mesh: neither a #name, a key nor a "
                                   "link of this mesh's\n");
  assert_string_equal(f->erred[6], "mesh: the key is too long\n");
  assert_string_equal(f->erred[7], "mesh: the link is too long\n");
}

/* The owner's node told of, near or across the mesh */

static void test_mesh_cmd_advert(void **state)
{
  static const struct typed_s typed[] =
  {
    { "advert" },
    { "-m|" MC "|advert|near" },
  };

  FAR struct fixture_s *f = *state;

  RUN(f, typed);
  check_done(f, 0, "advertise []\n", "Sent, across the mesh\n");
  check_done(f, 1, "advertise [" MC "] to the neighbours\n",
             "Sent, to the nodes in range\n");
  assert_int_equal(f->wait[0], 30000);
  assert_int_equal(f->wait[1], 30000);
}

/* The owner's node, and a new identity: only for a mesh that is named, and
 * the old one lost only by a word more
 */

#define MINE "cccccccccccccccccccccccccccccccc" \
             "cccccccccccccccccccccccccccccccc"

/* What replace gives up is more than the identity it names */

#define LOST "the owner's identity here cannot be read (mesh -m <mesh> " \
             "identity new replace makes a new one; if the key file does " \
             "not open, the channels' keys and the other meshes' " \
             "identities in it are given up too)\n"

static void test_mesh_cmd_identity(void **state)
{
  static const struct typed_s typed[] =
  {
    { "identity" },
    { "-m|" MC "|identity" },
    { "-m|" MC "|identity|new" },
    { "-m|" MC "|identity|new|replace" },
    { "identity|new" },
    { "identity|new|replace" },
  };

  static FAR const char * const words[] =
  {
    MC ": no identity yet (mesh -m <mesh> identity new)\n",
    MC ": " MINE "\n  M-CCCC, written short CCCC\n"
    "  last told the whole mesh of itself: never\n",
    MC ": lost: " LOST,
    MC ": in a file that a newer system wrote: it is kept until that system "
    "runs again\n"
  };

  FAR struct fixture_s *f = *state;
  int i;

  RUN(f, typed);
  check_done(f, 0, "my node []\n", words[1]);
  check_done(f, 1, "my node [" MC "]\n",
             MC ": " MINE "\n  M-CCCC, written short CCCC\n"
             "  last told the whole mesh of itself: 2026-12-29 20:21 UTC\n");
  check_done(f, 2, "new identity [" MC "]\n", words[1]);
  check_done(f, 3, "new identity [" MC "], replace\n", words[1]);
  assert_int_equal(f->wait[2], 60000);
  assert_int_equal(f->wait[3], 60000);

  for (i = 4; i < 6; i++)
    {
      assert_string_equal(f->asked[i], "");
      check_failed(f, i, "mesh: name the mesh: mesh -m <mesh> identity "
                         "new\n");
    }

  assert_int_equal(sizeof(words) / sizeof(words[0]),
                   _PNUT_MESH_MY_NODE_IDENTITY_ARRAYSIZE);
  for (i = 0; i < _PNUT_MESH_MY_NODE_IDENTITY_ARRAYSIZE; i++)
    {
      f->identity = i;
      run(f, &typed[0], 1);
      check_done(f, 0, "my node []\n", words[i]);
    }
}

/* Each error in words of its own, with the time after which it may go; and
 * the statuses of an answer without one
 */

static void test_mesh_cmd_errors(void **state)
{
  static struct typed_s typed[_PNUT_MESH_ERROR_CODE_ARRAYSIZE];
  static const struct typed_s bare[] =
  {
    { "channels", 0, 0, PNUT_STATUS_BUSY },
    { "channels", 0, 0, PNUT_STATUS_DENIED },
    { "channels", 0, 0, PNUT_STATUS_NOTFOUND },
    { "channels", 0, 0, PNUT_STATUS_INVALID },
    { "channels", 0, 0, PNUT_STATUS_UNAVAILABLE },
    { "channels", 0, 0, PNUT_STATUS_INTERNAL },
    { "channels", 99, 0, PNUT_STATUS_INTERNAL },
    { "advert", PNUT_MESH_ERROR_CODE_AIR_TIME, 200 },
    { "nodes", PNUT_MESH_ERROR_CODE_NOT_YET, 1 },
  };

  FAR struct fixture_s *f = *state;
  int i;
  int j;

  for (i = 0; i < _PNUT_MESH_ERROR_CODE_ARRAYSIZE - 1; i++)
    {
      typed[i].line = "advert";
      typed[i].code = i + 1;
    }

  run(f, typed, _PNUT_MESH_ERROR_CODE_ARRAYSIZE - 1);
  for (i = 0; i < _PNUT_MESH_ERROR_CODE_ARRAYSIZE - 1; i++)
    {
      check_failed(f, i, NULL);
      assert_int_equal(strncmp(f->erred[i], "mesh: ", 6), 0);
      assert_null(strstr(f->erred[i], "code"));
      assert_null(strstr(f->erred[i], "again in"));
      assert_int_equal(f->erred[i][strlen(f->erred[i]) - 1], '\n');
      for (j = 0; j < i; j++)
        {
          assert_string_not_equal(f->erred[i], f->erred[j]);
        }
    }

  assert_string_equal(f->erred[PNUT_MESH_ERROR_CODE_NO_CLOCK - 1],
                      "mesh: the clock is not set, and others would drop "
                      "the advert (clock <seconds since 1970>)\n");
  assert_string_equal(f->erred[PNUT_MESH_ERROR_CODE_KEYS_NEWER - 1],
                      "mesh: a newer system wrote the file of the owner's "
                      "keys: nothing is changed until it runs again\n");
  assert_string_equal(f->erred[PNUT_MESH_ERROR_CODE_KEYS_LOST - 1],
                      "mesh: " LOST);

  RUN(f, bare);
  check_failed(f, 0, "mesh: busy\n");
  check_failed(f, 1, "mesh: denied\n");
  check_failed(f, 2, "mesh: not found\n");
  check_failed(f, 3, "mesh: invalid\n");
  check_failed(f, 4, "mesh: unavailable\n");
  check_failed(f, 5, "mesh: failed\n");
  check_failed(f, 6, "mesh: failed (code 99)\n");
  check_failed(f, 7, "mesh: the hour's air time is used up: again in "
                     "200 s\n");
  check_failed(f, 8, "mesh: the mesh layer is starting: again in 1 s\n");
}

/* No answer in time, the layer's or none at all: what changes something may
 * be done all the same, so it says that, how to see it, and nothing of
 * typing it again
 */

static void test_mesh_cmd_late(void **state)
{
  static const struct typed_s typed[] =
  {
    { "add|#pnut-test", PNUT_MESH_ERROR_CODE_NO_ANSWER_YET, 5,
      PNUT_STATUS_TIMEOUT },
    { "leave|ch:0000000000000001", PNUT_MESH_ERROR_CODE_NO_ANSWER_YET, 0,
      PNUT_STATUS_TIMEOUT },
    { "advert", PNUT_MESH_ERROR_CODE_NO_ANSWER_YET },
    { "-m|" MC "|identity|new", PNUT_MESH_ERROR_CODE_NO_ANSWER_YET, 0,
      PNUT_STATUS_TIMEOUT },
    { "advert|near", 0, 0, PNUT_STATUS_TIMEOUT },
    { "channels", 0, 0, PNUT_STATUS_TIMEOUT },
    { "advert", PNUT_MESH_ERROR_CODE_NOT_RUNNING, 5 },
  };

  FAR struct fixture_s *f = *state;

  RUN(f, typed);
  check_failed(f, 0, "mesh: no answer in time: the channel may still be "
                     "joined (mesh channels lists it then)\n");
  check_failed(f, 1, "mesh: no answer in time: the channel may still be "
                     "left (mesh channels lists it until then)\n");
  check_failed(f, 2, "mesh: no answer in time: the advert may still go "
                     "out\n");
  check_failed(f, 3, "mesh: no answer in time: the identity may still be "
                     "made (mesh identity shows the one in use)\n");
  check_failed(f, 4, "mesh: no answer in time: the advert may still go "
                     "out\n");
  check_failed(f, 5, "mesh: no answer in time\n");
  check_failed(f, 6, "mesh: the mesh's own program is not running now: "
                     "again in 5 s\n");
}

/* What is no form of the command asks nothing, and says which there are */

static void test_mesh_cmd_usage(void **state)
{
  static const struct typed_s typed[] =
  {
    { "what" },
    { "-m" },
    { "-m|" MC },
    { "-m||nodes" },
    { "nodes|0" },
    { "nodes|-1" },
    { "nodes|4294967296" },
    { "nodes|2x" },
    { "nodes|2|3" },
    { "nodes|" },
    { "node" },
    { "node|" },
    { "channels|all" },
    { "add" },
    { "add|" },
    { "add||" KEY },
    { "add|Club|" },
    { "leave" },
    { "leave|" },
    { "advert|far" },
    { "identity|old" },
    { "-m|" MC "|identity|new|now" },
  };

  static const struct typed_s longs[] =
  {
    { "-m|" KEY KEY "|nodes" },
    { "node|" KEY KEY "0" },
    { "add|#345678901234567890123456789012345" },
    { "leave|ch:00000000000000000000000" },
  };

  FAR struct fixture_s *f = *state;
  int i;

  RUN(f, typed);
  for (i = 0; i < f->ntyped; i++)
    {
      assert_string_equal(f->asked[i], "");
      assert_int_equal(strncmp(f->erred[i], "usage: mesh ", 12), 0);
      check_failed(f, i, NULL);
    }

  RUN(f, longs);
  check_failed(f, 0, "mesh: the mesh's id is too long\n");
  check_failed(f, 1, "mesh: the node's id is too long\n");
  check_failed(f, 2, "mesh: the name is too long\n");
  check_failed(f, 3, "mesh: the channel's id is too long\n");
  for (i = 0; i < f->ntyped; i++)
    {
      assert_string_equal(f->asked[i], "");
    }
}

/* No mesh program: said so after a while, whatever the topic still has of
 * it, and of one that is there and says nothing on it.  One that is there is
 * waited for longer than that, as long as the call has
 */

static void test_mesh_cmd_away(void **state)
{
  static const struct typed_s typed[] =
  {
    { "channels" },
    { "" },
  };

  static const struct typed_s slow[] =
  {
    { "-m|" MC "|identity|new" }
  };

  static const pnut_mesh_info_t on =
  {
    .mesh  = MC,
    .state = PNUT_MESH_INFO_STATE_ON
  };

  FAR struct fixture_s *f = *state;
  int i;

  run(f, &typed[1], 1);
  check_failed(f, 0, "mesh: the mesh program does not answer (is it "
                     "running?)\n");

  f->info = &on;
  run(f, &typed[1], 1);
  check_done(f, 0, "", MC ": on\nNodes heard: 0\n");

  f->absent = true;
  RUN(f, typed);
  for (i = 0; i < f->ntyped; i++)
    {
      check_failed(f, i, "mesh: the mesh program does not answer (is it "
                         "running?)\n");
    }

  f->absent = false;
  f->late   = MESH_WAIT_MS / 10 + 300;
  RUN(f, slow);
  assert_string_equal(f->asked[0], "new identity [" MC "]\n");
  assert_int_equal(f->exit[0], EXIT_SUCCESS);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_mesh_cmd_state, setup, teardown),
    cmocka_unit_test_setup_teardown(test_mesh_cmd_nodes, setup, teardown),
    cmocka_unit_test_setup_teardown(test_mesh_cmd_pages, setup, teardown),
    cmocka_unit_test_setup_teardown(test_mesh_cmd_names, setup, teardown),
    cmocka_unit_test_setup_teardown(test_mesh_cmd_channels, setup, teardown),
    cmocka_unit_test_setup_teardown(test_mesh_cmd_key, setup, teardown),
    cmocka_unit_test_setup_teardown(test_mesh_cmd_advert, setup, teardown),
    cmocka_unit_test_setup_teardown(test_mesh_cmd_identity, setup, teardown),
    cmocka_unit_test_setup_teardown(test_mesh_cmd_errors, setup, teardown),
    cmocka_unit_test_setup_teardown(test_mesh_cmd_late, setup, teardown),
    cmocka_unit_test_setup_teardown(test_mesh_cmd_usage, setup, teardown),
    cmocka_unit_test_setup_teardown(test_mesh_cmd_away, setup, teardown),
  };

  return cmocka_run_group_tests_name("mesh_cmd", tests, NULL, NULL);
}
