/****************************************************************************
 * pnut-os/tests/unit/test_meshcore.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The MeshCore provider's life (RFC 0039), with a scripted mesh layer, a
 * fake Settings and a fake Radio, and the test's own in the place of what is
 * heard and sent: attached, refused, learning; without an identity; the
 * owner's keys made, refused by the layer, replaced; channels added and
 * left; the nodes in pages, and changed; the radio opened, refused, lost and
 * set up anew; the layer gone at each step, with no key left behind.  The
 * keys and names here are random or made up.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

/* memmem() */

#ifndef _GNU_SOURCE
#  define _GNU_SOURCE
#endif

#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <cmocka.h>

#include <pnut/crypto.h>
#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/node.h>
#include <pnut/timer.h>

#include "pnut/settings.topics.h"

#include "mc.h"
#include "mc_queue.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* How long the provider's second is here, in ms: its waits of a minute are
 * over in 1.2 s, and one of a second is still longer than its calls take
 */

#define SECOND      20

#define NODES       80            /* The provider's table */
#define KEPT        90            /* The layer's lists, at most */
#define PAGE        32            /* As the layer gives nodes */

/* The stack that a call runs on by itself, and how deep in it */

#define STACK       (256 * 1024)
#define STACK_GAP   (32 * 1024)

/* Codes, shorter */

#define LAYER(code)   PNUT_MESH_PROVIDER_ERROR_CODE_ ## code
#define RADIO(code)   PNUT_RADIO_ERROR_CODE_ ## code
#define RESULT(name)  PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_ ## name
#define REASON(name)  PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_ ## name
#define SOURCE(name)  PNUT_TIME_INFO_SOURCE_ ## name

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* The calls that come to the layer, and to Radio */

enum call_e
{
  ATTACH = 0,
  OWN,
  KNOWN_CHANNELS,
  KNOWN_NODES,
  ORDERS,
  KEYS,
  CHANNELS,
  REPORT,
  HEARD,
  RECEIVED,
  OPEN,
  SEND,
  CONFIGURE,
  CALLS
};

/* What a fake does with the next call of a kind */

enum how_e
{
  ANSWERS = 0,
  REFUSES,
  SAYS_NOTHING,                   /* Ever */
  GOES,                           /* Its program ends */
  GOES_AFTER                      /* ... right after its answer */
};

struct how_s
{
  uint8_t how;                    /* enum how_e */
  uint8_t times;                  /* For so many calls; 0: it answers */
  uint32_t code;
  uint32_t wait_s;
};

struct kept_channel_s
{
  pnut_mesh_channel_t told;
  uint8_t key[MC_CHANNEL_KEY];
  uint8_t len;
};

struct kept_node_s
{
  uint8_t id[PNUT_ED25519_PUBLIC];
  int64_t announced;
  bool kept;
};

/* A step of the learning, and how many calls it takes when the first of them
 * fails
 */

struct step_s
{
  uint8_t call;
  uint8_t calls;
};

/* What the owner gives for a channel */

struct add_s
{
  FAR const char *name;
  FAR const char *typed;
  FAR const char *link;
};

struct bench_s;

/* A test: called again and again, with b->step going up each time it
 * answers true
 */

typedef CODE bool (*bench_step_t)(FAR struct bench_s *b);

/* A call made by itself, on a stack that is searched after it */

typedef CODE void (*bench_call_t)(FAR struct bench_s *b);

struct bench_s
{
  FAR struct pnut_loop_s *loop;
  char dir[64];
  struct pnut_module_s fakes;     /* The fakes' module */
  struct mc_s mc;
  bench_step_t test;
  int step;
  int steps;                      /* Its last; it is over then */
  uint64_t since;                 /* When the step began */
  uint32_t second;
  char log[4096];                 /* The calls that came, by their names */

  /* All the fakes */

  struct how_s how[CALLS];
  int calls[CALLS];
  uint64_t at[CALLS];             /* The last one's time, and how long */
  uint64_t apart[CALLS];          /* after the one before it, in ms */
  bool eager;                     /* The test looks as a call comes, before
                                   * it is answered, too */

  /* The layer: what it keeps, and what it was told */

  struct pnut_mesh_provider_server_s layer;
  bool layer_up;
  bool layer_late;                /* Not there at the start */
  uint8_t identity[PNUT_ED25519_SECRET];
  uint8_t identity_len;
  char own_name[41];
  int64_t advert_last;
  int64_t advert_mesh;
  int64_t text_last;
  struct kept_channel_s channels[KEPT];
  int nchannels;
  struct kept_node_s nodes[KEPT];
  int nnodes;
  pnut_mesh_provider_known_channel_t given;
  uint32_t given_order;
  pnut_mesh_provider_attach_request_t attach;
  pnut_mesh_provider_own_node_request_t own;
  pnut_mesh_provider_keys_request_t keys;
  pnut_mesh_provider_channels_request_t list;
  pnut_mesh_provider_report_request_t reports[32];
  pnut_mesh_provider_heard_request_t node;
  pnut_mesh_provider_received_request_t came;
  struct pnut_stream_s orders;
  struct pnut_request_s held;     /* A call to answer by hand */

  /* Settings */

  struct pnut_settings_server_s settings;
  bool settings_up;
  bool settings_late;
  FAR struct pnut_publisher_s *changes;
  uint32_t version;
  pnut_meshcore_settings_t values;

  /* Radio */

  struct pnut_radio_server_s radio;
  bool radio_up;
  bool radio_late;
  struct pnut_stream_s stream;
  int closed;                     /* Streams the provider ended */
  pnut_radio_open_request_t open;
  pnut_radio_configure_request_t configure;
  pnut_radio_send_request_t sent;
  FAR struct pnut_publisher_s *radio_topic;
  FAR struct pnut_publisher_s *time_topic;

  /* What is told of what is heard and sent: a mark each, in told */

  struct mc_ops_s ops;
  char told[1024];
  pnut_mesh_provider_text_t text;
  pnut_radio_packet_t heard;
  int result;
  uint32_t air_us;
  uint32_t wait_s;
  int nheard;                     /* Pushed */
  char sendings[256];             /* What was sent, a space made a _ */
  bool sends;                     /* Texts are sent once the radio is on */
  uint32_t queue[8];
  int nqueue;

  uint8_t gone_at;                /* The call at which the layer goes */
  uint8_t gone_how;
  bool gone_make;                 /* ... of a new identity's */

  /* Works, which wait for the test on the worker */

  sem_t gate;
  bool no_worker;

  /* ... and one of the provider's own, taken out of its hands */

  struct mc_work_s work;
  pnut_mesh_provider_start_t start;
  bench_call_t call;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static FAR const char * const g_calls[CALLS] =
{
  "attach", "own", "channels", "nodes", "orders", "keys", "list", "report",
  "heard", "received", "open", "send", "configure"
};

/* With two pages of channels, and of nodes */

static const struct step_s g_steps[] =
{
  { OWN, 2 },
  { KNOWN_CHANNELS, 3 },
  { KNOWN_NODES, 3 },
  { ORDERS, 2 }
};

/* By its name, a key and a link; one of them again; and what is none of the
 * three
 */

static const struct add_s g_adds[] =
{
  { "#rain", "", "" },
  { "hut", "00112233 44556677 8899AABB CCDDEEFF", "" },
  { "", "", "meshcore://channel/add?name=The+hill&"
            "secret=0123456789abcdef0123456789abcdef" },
  { "again", "00112233445566778899aabbccddeeff", "" },
  { "no sign", "", "" },
  { "", "", "https://example.org/" }
};

/* Channels whose names the layer lost, joined again by the same three: the
 * first twice, as the layer does not keep it the first time; and one of them
 * once more, by another name
 */

static const struct add_s g_nameless[] =
{
  { "#rain", "", "" },
  { "#rain", "", "" },
  { "hut", "00112233 44556677 8899AABB CCDDEEFF", "" },
  { "", "", "meshcore://channel/add?name=The+hill&"
            "secret=0123456789abcdef0123456789abcdef" },
  { "again", "00112233445566778899aabbccddeeff", "" }
};

/* Random numbers that begin so, for a new identity: what g_seeds has, then
 * real ones
 */

static uint8_t g_seeds[3][PNUT_ED25519_SEED];
static int g_nseeds;
static bool g_no_random;
static FAR sem_t *g_slow_random;  /* Waited for, once, before there are any */
static uint8_t g_stack[STACK] __attribute__((aligned(4096)));
static FAR FILE *g_log;           /* While the log goes there */
static int g_stderr;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint64_t now_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void mark(FAR char *log, size_t size, FAR const char *word)
{
  if (strlen(log) + strlen(word) + 2 < size)
    {
      strcat(log, word);
      strcat(log, " ");
    }
}

static void told(FAR struct bench_s *b, FAR const char *word)
{
  mark(b->told, sizeof(b->told), word);
}

/* The words of a log from the last look at it on */

static bool said(FAR char *log, FAR const char *words)
{
  bool same = strcmp(log, words) == 0;

  if (!same)
    {
      print_error("\"%s\", not \"%s\"\n", log, words);
    }

  log[0] = '\0';
  return same;
}

static void digits(FAR const uint8_t *bytes, size_t len, FAR char *out)
{
  size_t i;

  for (i = 0; i < len; i++)
    {
      sprintf(out + 2 * i, "%02x", bytes[i]);
    }
}

static bool holds(FAR const void *mem, size_t size, FAR const void *what,
                  size_t len)
{
  return memmem(mem, size, what, len) != NULL;
}

/* Whether the provider still has something of the owner's */

static bool has(FAR struct bench_s *b, FAR const void *what, size_t len)
{
  return holds(&b->mc, sizeof(b->mc), what, len) ||
         holds(b->mc.table, NODES * sizeof(struct mc_peer_s), what, len);
}

/* Whether nothing at all stands behind the provider's channels */

static bool spare_empty(FAR struct bench_s *b)
{
  FAR const uint8_t *bytes = (FAR const uint8_t *)b->mc.channels;
  size_t i;

  for (i = b->mc.nchannels * sizeof(b->mc.channels[0]);
       i < sizeof(b->mc.channels) && bytes[i] == 0; i++);

  return i == sizeof(b->mc.channels);
}

/* The log into a file from here on, and how many of its lines had these
 * words; it goes where it went before then
 */

static void log_begin(void)
{
  g_log = tmpfile();
  assert_non_null(g_log);
  fflush(stderr);
  g_stderr = dup(STDERR_FILENO);
  assert_true(g_stderr >= 0);
  assert_true(dup2(fileno(g_log), STDERR_FILENO) >= 0);
}

static int log_end(FAR const char *words)
{
  char line[256];
  int n = 0;

  fflush(stderr);
  dup2(g_stderr, STDERR_FILENO);
  close(g_stderr);
  rewind(g_log);
  while (fgets(line, sizeof(line), g_log) != NULL)
    {
      fputs(line, stderr);
      n += strstr(line, words) != NULL;
    }

  fclose(g_log);
  g_log = NULL;
  return n;
}

/* Whether a call leaves something on its stack, once it is over.  The loop
 * waits for it, so that it is as one of the loop's own.
 */

static FAR void *deep(FAR void *arg)
{
  FAR struct bench_s *b = arg;
  volatile uint8_t gap[STACK_GAP];

  gap[0] = 0;
  b->call(b);
  gap[STACK_GAP - 1] = gap[0];
  return NULL;
}

static bool left(FAR struct bench_s *b, bench_call_t call,
                 FAR const void *what, size_t len)
{
  pthread_attr_t attr;
  pthread_t thread;

  b->call = call;
  memset(g_stack, 0, sizeof(g_stack));
  assert_int_equal(pthread_attr_init(&attr), 0);
  assert_int_equal(pthread_attr_setstack(&attr, g_stack, sizeof(g_stack)),
                   0);
  assert_int_equal(pthread_create(&thread, &attr, deep, b), 0);
  assert_int_equal(pthread_join(thread, NULL), 0);
  pthread_attr_destroy(&attr);
  return holds(g_stack, sizeof(g_stack), what, len);
}

/****************************************************************************
 * Name: layer_serve, layer_go
 *
 * Description:
 *   The layer's program begins, or ends.
 *
 ****************************************************************************/

static void layer_serve(FAR struct bench_s *b);
static void radio_serve(FAR struct bench_s *b);
static void bench_look(FAR struct bench_s *b);

static void layer_go(FAR struct bench_s *b)
{
  if (b->layer_up)
    {
      b->layer_up = false;
      pnut_mesh_provider_close(&b->layer);
      memset(&b->orders, 0, sizeof(b->orders));
    }
}

static void radio_go(FAR struct bench_s *b)
{
  if (b->radio_up)
    {
      b->radio_up = false;
      pnut_radio_close(&b->radio);
      memset(&b->stream, 0, sizeof(b->stream));
    }
}

/* The status that goes with a refusal's code: Radio's (radio_refuse()) and
 * the layer's
 */

static int refusal(int call, uint32_t code)
{
  bool busy = call < OPEN ? code == LAYER(FULL) :
              code == RADIO(BUSY) || code == RADIO(CHANNEL_BUSY) ||
              code == RADIO(AIR_TIME) || code == RADIO(SENDING);

  return busy ? PNUT_STATUS_BUSY : PNUT_STATUS_UNAVAILABLE;
}

/****************************************************************************
 * Name: comes
 *
 * Description:
 *   A call came: counted, and what was asked for this one done.  Whether
 *   it is to be answered as usual.
 *
 ****************************************************************************/

static bool comes(FAR struct bench_s *b, int call,
                  FAR const struct pnut_request_s *req)
{
  FAR struct how_s *how = &b->how[call];
  uint64_t now = now_ms();

  b->calls[call]++;
  b->apart[call] = now - b->at[call];
  b->at[call]    = now;
  mark(b->log, sizeof(b->log), g_calls[call]);
  if (b->eager)
    {
      bench_look(b);
    }

  if (how->times == 0 || how->how == GOES_AFTER)
    {
      return true;
    }

  how->times--;
  switch (how->how)
    {
      case REFUSES:
        if (call >= OPEN)
          {
            pnut_radio_fail_wait(&b->radio, req, refusal(call, how->code),
                                 how->code, how->wait_s, "refused");
          }
        else
          {
            pnut_mesh_provider_fail_wait(&b->layer, req,
                                         refusal(call, how->code), how->code,
                                         how->wait_s, "refused");
          }
        break;

      case GOES:
        if (call >= OPEN)
          {
            radio_go(b);
          }
        else
          {
            layer_go(b);
          }
        break;

      default:
        b->held = *req;
        break;
    }

  return false;
}

/* A call of the layer's was answered */

static void answered_call(FAR struct bench_s *b, int call)
{
  if (b->how[call].times > 0)
    {
      b->how[call].times = 0;
      layer_go(b);
    }
}

static void next(FAR struct bench_s *b, int call, uint8_t how, uint8_t times,
                 uint32_t code)
{
  memset(&b->how[call], 0, sizeof(b->how[call]));
  b->how[call].how   = how;
  b->how[call].times = times;
  b->how[call].code  = code;
}

/****************************************************************************
 * Name: layer_attach, ...
 *
 * Description:
 *   The scripted layer: it gives what it keeps, and takes what it is told.
 *
 ****************************************************************************/

static void layer_attach(FAR struct pnut_mesh_provider_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_mesh_provider_attach_request_t *in,
                         FAR void *arg)
{
  FAR struct bench_s *b = arg;
  pnut_mesh_provider_start_t out;

  b->attach = *in;
  if (comes(b, ATTACH, req))
    {
      memset(&out, 0, sizeof(out));
      memcpy(out.identity.bytes, b->identity, b->identity_len);
      out.identity.size = b->identity_len;
      strcpy(out.name, b->own_name);
      out.advert_last = b->advert_last;
      out.advert_mesh = b->advert_mesh;
      out.text_last   = b->text_last;
      pnut_mesh_provider_attach_reply(server, req, PNUT_STATUS_OK, &out);
      pnut_wipe(&out, sizeof(out));
      answered_call(b, ATTACH);
    }
}

static void layer_own(FAR struct pnut_mesh_provider_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_mesh_provider_own_node_request_t *in,
                      FAR void *arg)
{
  FAR struct bench_s *b = arg;

  b->own = *in;
  if (comes(b, OWN, req))
    {
      pnut_mesh_provider_own_node_reply(server, req, PNUT_STATUS_OK, NULL);
      answered_call(b, OWN);
    }
}

static void layer_channels(FAR struct pnut_mesh_provider_server_s *server,
                           FAR const struct pnut_request_s *req,
                           FAR const pnut_mesh_provider_known_request_t *in,
                           FAR void *arg)
{
  FAR struct bench_s *b = arg;
  static pnut_mesh_provider_known_channels_t out;
  FAR struct kept_channel_s *kept;
  uint32_t i;

  b->given_order = in->order;
  if (!comes(b, KNOWN_CHANNELS, req))
    {
      return;
    }

  memset(&out, 0, sizeof(out));
  if (in->order != 0)
    {
      out.channels[0]    = b->given;
      out.channels_count = 1;
    }

  for (i = in->from; in->order == 0 && i < b->nchannels &&
       out.channels_count < 4; i++)
    {
      kept = &b->channels[i];
      out.channels[out.channels_count].has_channel = true;
      out.channels[out.channels_count].channel     = kept->told;
      out.channels[out.channels_count].key.size    = kept->len;
      memcpy(out.channels[out.channels_count].key.bytes, kept->key,
             kept->len);
      out.channels_count++;
    }

  out.next = in->order == 0 && i < b->nchannels ? i : 0;
  pnut_mesh_provider_known_channels_reply(server, req, PNUT_STATUS_OK,
                                          &out);
  answered_call(b, KNOWN_CHANNELS);
}

static void layer_nodes(FAR struct pnut_mesh_provider_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_mesh_provider_known_request_t *in,
                        FAR void *arg)
{
  FAR struct bench_s *b = arg;
  static pnut_mesh_provider_known_nodes_t out;
  FAR pnut_mesh_provider_known_node_t *node;
  uint32_t i;

  assert_int_equal(in->order, 0);
  if (!comes(b, KNOWN_NODES, req))
    {
      return;
    }

  memset(&out, 0, sizeof(out));
  for (i = in->from; i < b->nnodes && out.nodes_count < PAGE; i++)
    {
      node = &out.nodes[out.nodes_count++];
      digits(b->nodes[i].id, sizeof(b->nodes[i].id), node->id);
      node->announced = b->nodes[i].announced;
      node->kept      = b->nodes[i].kept;
    }

  out.next = i < b->nnodes ? i : 0;
  pnut_mesh_provider_known_nodes_reply(server, req, PNUT_STATUS_OK, &out);
  answered_call(b, KNOWN_NODES);
}

static void layer_ended(FAR struct pnut_stream_s *stream, int status,
                        FAR void *arg)
{
}

static void layer_orders(FAR struct pnut_mesh_provider_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_mesh_provider_orders_request_t *in,
                         FAR void *arg)
{
  FAR struct bench_s *b = arg;

  if (comes(b, ORDERS, req))
    {
      memset(&b->orders, 0, sizeof(b->orders));
      assert_int_equal(pnut_mesh_provider_orders_accept(server, req,
                                                        &b->orders, NULL,
                                                        layer_ended, b), 0);
      answered_call(b, ORDERS);
    }
}

static void layer_keys(FAR struct pnut_mesh_provider_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_mesh_provider_keys_request_t *in,
                       FAR void *arg)
{
  FAR struct bench_s *b = arg;

  b->keys = *in;
  if (comes(b, KEYS, req))
    {
      pnut_mesh_provider_keys_reply(server, req, PNUT_STATUS_OK, NULL);
      answered_call(b, KEYS);
    }
}

static void layer_list(FAR struct pnut_mesh_provider_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_mesh_provider_channels_request_t *in,
                       FAR void *arg)
{
  FAR struct bench_s *b = arg;

  b->list = *in;
  if (comes(b, CHANNELS, req))
    {
      pnut_mesh_provider_channels_reply(server, req, PNUT_STATUS_OK, NULL);
      answered_call(b, CHANNELS);
    }
}

static void layer_report(FAR struct pnut_mesh_provider_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_mesh_provider_report_request_t *in,
                         FAR void *arg)
{
  FAR struct bench_s *b = arg;

  assert_true(b->calls[REPORT] < 32);
  b->reports[b->calls[REPORT]] = *in;
  if (comes(b, REPORT, req))
    {
      pnut_mesh_provider_report_reply(server, req, PNUT_STATUS_OK, NULL);
      answered_call(b, REPORT);
    }
}

static void layer_heard(FAR struct pnut_mesh_provider_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_mesh_provider_heard_request_t *in,
                        FAR void *arg)
{
  FAR struct bench_s *b = arg;

  b->node = *in;
  if (comes(b, HEARD, req))
    {
      pnut_mesh_provider_heard_reply(server, req, PNUT_STATUS_OK, NULL);
    }
}

static void layer_received(FAR struct pnut_mesh_provider_server_s *server,
                           FAR const struct pnut_request_s *req,
                           FAR const pnut_mesh_provider_received_request_t
                             *in, FAR void *arg)
{
  FAR struct bench_s *b = arg;

  b->came = *in;
  if (comes(b, RECEIVED, req))
    {
      pnut_mesh_provider_received_reply(server, req, PNUT_STATUS_OK, NULL);
    }
}

static const struct pnut_mesh_provider_handlers_s g_layer =
{
  .attach         = layer_attach,
  .orders         = layer_orders,
  .own_node       = layer_own,
  .known_channels = layer_channels,
  .known_nodes    = layer_nodes,
  .heard          = layer_heard,
  .received       = layer_received,
  .report         = layer_report,
  .keys           = layer_keys,
  .channels       = layer_list,
};

static void layer_serve(FAR struct bench_s *b)
{
  assert_int_equal(pnut_mesh_provider_serve(b->loop, "mesh-provider", 3,
                                            &g_layer, b, &b->layer), 0);
  b->layer_up = true;
}

/* An order of a kind, with what the test put in it */

static pnut_mesh_provider_order_t order(pb_size_t kind)
{
  pnut_mesh_provider_order_t order;

  memset(&order, 0, sizeof(order));
  order.which_kind = kind;
  return order;
}

static void gives(FAR struct bench_s *b,
                  FAR const pnut_mesh_provider_order_t *item)
{
  assert_int_equal(pnut_mesh_provider_orders_push(&b->layer, &b->orders,
                                                  item), 0);
}

static void gives_run(FAR struct bench_s *b, bool run)
{
  pnut_mesh_provider_order_t o =
    order(run ? PNUT_MESH_PROVIDER_ORDER_RUN_TAG :
                PNUT_MESH_PROVIDER_ORDER_STOP_TAG);

  gives(b, &o);
}

static void gives_text(FAR struct bench_s *b, uint32_t number)
{
  pnut_mesh_provider_order_t o = order(PNUT_MESH_PROVIDER_ORDER_TEXT_TAG);

  o.kind.text.order = number;
  strcpy(o.kind.text.peer, "ch:0123456789abcdef");
  o.kind.text.group = true;
  strcpy(o.kind.text.text, "made up");
  gives(b, &o);
}

static void gives_make(FAR struct bench_s *b, uint32_t number)
{
  pnut_mesh_provider_order_t o =
    order(PNUT_MESH_PROVIDER_ORDER_MAKE_KEYS_TAG);

  o.kind.make_keys.order = number;
  gives(b, &o);
}

static void gives_add(FAR struct bench_s *b, uint32_t number)
{
  pnut_mesh_provider_order_t o =
    order(PNUT_MESH_PROVIDER_ORDER_ADD_CHANNEL_TAG);

  o.kind.add_channel.order = number;
  gives(b, &o);
}

static void gives_remove(FAR struct bench_s *b, uint32_t number,
                         FAR const char *id)
{
  pnut_mesh_provider_order_t o =
    order(PNUT_MESH_PROVIDER_ORDER_REMOVE_CHANNEL_TAG);

  o.kind.remove_channel.order = number;
  strcpy(o.kind.remove_channel.id, id);
  gives(b, &o);
}

static void gives_changed(FAR struct bench_s *b)
{
  pnut_mesh_provider_order_t o =
    order(PNUT_MESH_PROVIDER_ORDER_NODES_CHANGED_TAG);

  gives(b, &o);
}

/* The n-th report, from 1 */

static bool reported(FAR struct bench_s *b, int n, uint32_t number,
                     int result, int reason)
{
  FAR pnut_mesh_provider_report_request_t *r = &b->reports[n - 1];
  bool same = b->calls[REPORT] == n && r->order == number &&
              r->result == result && r->reason == reason;

  if (!same)
    {
      print_error("%d reports, the last: order %u, result %d, reason %d\n",
                  b->calls[REPORT],
                  (unsigned)b->reports[b->calls[REPORT] - 1].order,
                  b->reports[b->calls[REPORT] - 1].result,
                  b->reports[b->calls[REPORT] - 1].reason);
    }

  return same;
}

/* The fake Settings */

static void settings_register(FAR struct pnut_settings_server_s *server,
                              FAR const struct pnut_request_s *req,
                              FAR const pnut_settings_register_request_t *in,
                              FAR void *arg)
{
  assert_string_equal(in->owner, "org.pnut.mesh.mc");
  pnut_settings_register_schema_reply(server, req, PNUT_STATUS_OK, NULL);
}

static void settings_list(FAR struct pnut_settings_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_settings_page_request_t *in,
                          FAR void *arg)
{
  static FAR const char * const keys[] =
  {
    "preset", "coding_rate", "power", "advert_hours"
  };

  FAR struct bench_s *b = arg;
  static pnut_settings_values_t out;
  int64_t numbers[4];
  int i;

  numbers[1] = b->values.coding_rate;
  numbers[2] = b->values.power;
  numbers[3] = b->values.advert_hours;
  memset(&out, 0, sizeof(out));
  out.entries_count = 4;
  for (i = 0; i < 4; i++)
    {
      strcpy(out.entries[i].key, keys[i]);
      out.entries[i].has_value = true;
      if (i == 0)
        {
          out.entries[i].value.which_value = PNUT_SETTING_VALUE_TEXT_TAG;
          strcpy(out.entries[i].value.value.text, b->values.preset);
        }
      else
        {
          out.entries[i].value.which_value =
            PNUT_SETTING_VALUE_INTEGER_TAG;
          out.entries[i].value.value.integer = numbers[i];
        }
    }

  pnut_settings_list_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_settings_handlers_s g_settings =
{
  .register_schema = settings_register,
  .list            = settings_list,
};

static void settings_serve(FAR struct bench_s *b)
{
  assert_int_equal(pnut_settings_serve(b->loop, "settings", 2, &g_settings,
                                       b, &b->settings), 0);
  b->settings_up = true;
}

/* The owner changed them */

static void settings_change(FAR struct bench_s *b)
{
  pnut_settings_change_t msg;

  memset(&msg, 0, sizeof(msg));
  strcpy(msg.owner, "org.pnut.mesh.mc");
  msg.version = ++b->version;
  assert_int_equal(pnut_settings_change_publish(b->changes, &msg), 0);
}

/* The fake Radio */

static void radio_closed(FAR struct pnut_stream_s *stream, int status,
                         FAR void *arg)
{
  FAR struct bench_s *b = arg;

  b->closed++;
}

static void radio_open(FAR struct pnut_radio_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_radio_open_request_t *in,
                       FAR void *arg)
{
  FAR struct bench_s *b = arg;

  b->open = *in;
  if (comes(b, OPEN, req))
    {
      assert_false(b->stream.open);
      memset(&b->stream, 0, sizeof(b->stream));
      assert_int_equal(pnut_radio_open_accept(server, req, &b->stream, NULL,
                                              radio_closed, b), 0);
    }
}

static void radio_send(FAR struct pnut_radio_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_radio_send_request_t *in,
                       FAR void *arg)
{
  FAR struct bench_s *b = arg;
  pnut_radio_send_reply_t out;
  char word[24];

  b->sent = *in;
  if (b->sends)
    {
      snprintf(word, sizeof(word), "%.*s", (int)in->data.size,
               (FAR const char *)in->data.bytes);
      *strchr(word, ' ') = '_';
      mark(b->sendings, sizeof(b->sendings), word);
    }

  if (comes(b, SEND, req))
    {
      out.air_us = 1000 * in->data.size;
      pnut_radio_send_reply(server, req, PNUT_STATUS_OK, &out);
    }
}

static void radio_configure(FAR struct pnut_radio_server_s *server,
                            FAR const struct pnut_request_s *req,
                            FAR const pnut_radio_configure_request_t *in,
                            FAR void *arg)
{
  FAR struct bench_s *b = arg;

  b->configure = *in;
  if (comes(b, CONFIGURE, req))
    {
      pnut_radio_configure_reply(server, req, PNUT_STATUS_OK, NULL);
    }
}

static const struct pnut_radio_handlers_s g_radio =
{
  .open      = radio_open,
  .send      = radio_send,
  .configure = radio_configure,
};

static void radio_serve(FAR struct bench_s *b)
{
  assert_int_equal(pnut_radio_serve(b->loop, "radio", 2, &g_radio, b,
                                    &b->radio), 0);
  b->radio_up = true;
}

static void radio_says(FAR struct bench_s *b, FAR const char *region,
                       bool airplane)
{
  pnut_radio_info_t msg;

  memset(&msg, 0, sizeof(msg));
  msg.radios_count = 1;
  strcpy(msg.radios[0].name, "lora");
  strcpy(msg.region, region);
  msg.airplane = airplane;
  assert_int_equal(pnut_radio_info_publish(b->radio_topic, &msg), 0);
}

static void time_says(FAR struct bench_s *b, int source)
{
  pnut_time_change_t msg;

  memset(&msg, 0, sizeof(msg));
  msg.source = source;
  assert_int_equal(pnut_time_change_publish(b->time_topic, &msg), 0);
}

/* What is heard and sent: the test's own */

/* The least there is of a queue: texts by their numbers */

static void queue_run(FAR struct bench_s *b)
{
  char data[16];

  if (b->sends && b->nqueue > 0)
    {
      snprintf(data, sizeof(data), "text %u", (unsigned)b->queue[0]);
      if (mc_send(&b->mc, (FAR const uint8_t *)data, strlen(data),
                  false) == 0)
        {
          b->nqueue--;
          memmove(&b->queue[0], &b->queue[1],
                  b->nqueue * sizeof(b->queue[0]));
        }
    }
}

static void op_run(FAR void *arg)
{
  told(arg, "run");
}

static void op_stop(FAR void *arg)
{
  FAR struct bench_s *b = arg;

  b->nqueue = 0;
  told(b, "stop");
}

static void op_renewed(FAR void *arg)
{
  FAR struct bench_s *b = arg;

  b->nqueue = 0;
  told(b, "renewed");
}

static void op_radio(FAR void *arg, bool on)
{
  told(arg, on ? "on" : "off");
  if (on)
    {
      queue_run(arg);
    }
}

static void op_allowed(FAR void *arg, bool allowed)
{
  told(arg, allowed ? "allowed" : "forbidden");
}

static void op_clock(FAR void *arg, bool known)
{
  told(arg, known ? "clock" : "no-clock");
}

/* The owner's changes, not the first reading, which comes when it comes */

static void op_settings(FAR void *arg)
{
  FAR struct bench_s *b = arg;

  if (b->version > 0)
    {
      told(b, "settings");
    }
}

static void op_heard(FAR void *arg, FAR const pnut_radio_packet_t *packet)
{
  FAR struct bench_s *b = arg;

  b->heard = *packet;
  told(b, "heard");
}

static void op_answer(FAR void *arg, int result, uint32_t air_us,
                      uint32_t wait_s)
{
  FAR struct bench_s *b = arg;

  b->result = result;
  b->air_us = air_us;
  b->wait_s = wait_s;
  told(b, "answer");
  queue_run(b);
}

static void op_text(FAR void *arg, FAR const pnut_mesh_provider_text_t *in)
{
  FAR struct bench_s *b = arg;
  char word[24];

  b->text = *in;
  snprintf(word, sizeof(word), "text-%u", (unsigned)in->order);
  told(b, word);
  if (b->nqueue < 8)
    {
      b->queue[b->nqueue++] = in->order;
    }

  queue_run(b);
}

static void op_give_up(FAR void *arg, uint32_t number)
{
  char word[24];

  snprintf(word, sizeof(word), "give-up-%u", (unsigned)number);
  told(arg, word);
}

static void op_stored(FAR void *arg, FAR const char *key, bool kept)
{
  char word[40];

  snprintf(word, sizeof(word), "stored-%s-%d", key, kept);
  told(arg, word);
}

static void op_advertise(FAR void *arg, uint32_t number, bool neighbours)
{
  char word[40];

  snprintf(word, sizeof(word), "advertise-%u-%d", (unsigned)number,
           neighbours);
  told(arg, word);
}

static void op_received(FAR void *arg, uint32_t number, bool taken)
{
  char word[40];

  snprintf(word, sizeof(word), "received-%u-%d", (unsigned)number, taken);
  told(arg, word);
}

static const struct mc_ops_s g_ops =
{
  .run       = op_run,
  .stop      = op_stop,
  .renewed   = op_renewed,
  .radio     = op_radio,
  .allowed   = op_allowed,
  .clock     = op_clock,
  .settings  = op_settings,
  .heard     = op_heard,
  .answer    = op_answer,
  .text      = op_text,
  .give_up   = op_give_up,
  .stored    = op_stored,
  .advertise = op_advertise,
  .received  = op_received,
};

/* The test's random numbers */

static int bench_random(FAR void *buf, size_t len)
{
  if (g_no_random)
    {
      return -EIO;
    }

  while (g_slow_random != NULL && sem_wait(g_slow_random) < 0);
  g_slow_random = NULL;           /* One key in 128 is made again */

  if (g_nseeds > 0 && len == PNUT_ED25519_SEED)
    {
      memcpy(buf, g_seeds[--g_nseeds], len);
      return 0;
    }

  return pnut_random(buf, len);
}

/* Works that wait for the test, on the worker, then make a secret */

struct work_s
{
  FAR struct bench_s *b;
  char name[8];
  uint8_t given[16];
  uint8_t made[16];               /* On the worker */
};

static const uint8_t g_given[16] = "a made-up key...";
static const uint8_t g_made[16] = "a made-up secret";

static void work_run(FAR void *body)
{
  FAR struct work_s *work = body;

  while (sem_wait(&work->b->gate) < 0);
  memcpy(work->made, g_made, sizeof(work->made));
}

static void work_done(FAR struct mc_s *mc, FAR void *body)
{
  FAR struct work_s *work = body;

  assert_ptr_equal(mc, &work->b->mc);
  assert_memory_equal(work->given, g_given, sizeof(work->given));
  assert_memory_equal(work->made, g_made, sizeof(work->made));
  told(work->b, work->name);
}

static int work(FAR struct bench_s *b, bool first, FAR const char *name)
{
  struct work_s body;

  memset(&body, 0, sizeof(body));
  body.b = b;
  strcpy(body.name, name);
  memcpy(body.given, g_given, sizeof(body.given));
  return mc_work(&b->mc, first, work_run, work_done, &body, sizeof(body));
}

/****************************************************************************
 * Name: bench_go
 *
 * Description:
 *   The provider and the fakes from their start until the test has made
 *   its last step.
 *
 ****************************************************************************/

static int fakes_start(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct bench_s *b = (FAR struct bench_s *)
    ((FAR char *)module - offsetof(struct bench_s, fakes));

  assert_int_equal(pnut_settings_change_advertise(loop, &b->changes), 0);
  assert_int_equal(pnut_radio_info_advertise(loop, &b->radio_topic), 0);
  assert_int_equal(pnut_time_change_advertise(loop, &b->time_topic), 0);
  if (!b->layer_late)
    {
      layer_serve(b);
    }

  if (!b->settings_late)
    {
      settings_serve(b);
    }

  if (!b->radio_late)
    {
      radio_serve(b);
    }

  pnut_module_ready(module);
  return 0;
}

static void fakes_stop(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct bench_s *b = (FAR struct bench_s *)
    ((FAR char *)module - offsetof(struct bench_s, fakes));

  layer_go(b);
  radio_go(b);
  if (b->settings_up)
    {
      pnut_settings_close(&b->settings);
      b->settings_up = false;
    }

  pnut_topic_unadvertise(b->changes);
  pnut_topic_unadvertise(b->radio_topic);
  pnut_topic_unadvertise(b->time_topic);
}

static void bench_look(FAR struct bench_s *b)
{
  if (b->step <= b->steps && b->test(b))
    {
      b->since = now_ms();
      if (b->step++ == b->steps)
        {
          pnut_loop_stop(b->loop, 0);
        }
    }
}

static void bench_tick(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  bench_look(arg);
}

static void bench_timeout(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct bench_s *b = arg;

  print_error("Step %d never ended.  Calls: %s\nTold: %s\n", b->step,
              b->log, b->told);
  pnut_loop_stop(loop, -ETIMEDOUT);
}

/* The last call of a kind came so long after the one before it: three
 * quarters of it at least, since on a busy computer the one before may have
 * waited for its server.  And so long in this step.  In the provider's
 * seconds.
 */

static bool apart(FAR struct bench_s *b, int call, uint32_t seconds)
{
  return 4 * b->apart[call] >= 3 * seconds * b->second;
}

static bool waited(FAR struct bench_s *b, uint32_t seconds)
{
  return now_ms() - b->since >= seconds * b->second;
}

static void bench_go(FAR struct bench_s *b, bench_step_t test, int steps)
{
  struct pnut_loop_config_s config;
  struct mc_config_s mconfig;

  b->test    = test;
  b->steps   = steps;
  b->step    = 0;
  b->since   = now_ms();
  b->log[0]  = '\0';
  b->told[0] = '\0';
  b->closed  = 0;
  b->version = 0;
  b->nqueue  = 0;
  memset(b->calls, 0, sizeof(b->calls));
  while (sem_trywait(&b->gate) == 0);

  pnut_loop_defaults(&config);
  config.rundir  = b->dir;
  config.workers = b->no_worker ? 0 : 1;
  config.timers  = 20;            /* The fakes' among them */
  config.fds     = 24;
  assert_int_equal(pnut_loop_create(&config, &b->loop), 0);

  memset(&b->fakes, 0, sizeof(b->fakes));
  b->fakes.name  = "fakes";
  b->fakes.start = fakes_start;
  b->fakes.stop  = fakes_stop;
  assert_int_equal(pnut_module_add(b->loop, &b->fakes), 0);

  memset(&mconfig, 0, sizeof(mconfig));
  mconfig.nodes  = NODES;
  mconfig.ops    = &b->ops;
  mconfig.arg    = b;
  mconfig.second = b->second;
  mconfig.random = bench_random;
  mc_init(&b->mc, &mconfig);
  assert_int_equal(pnut_module_add(b->loop, &b->mc.module), 0);

  assert_int_equal(pnut_timer_start(b->loop, 1, 1, bench_tick, b, NULL), 0);
  assert_int_equal(pnut_timer_start(b->loop, 8000, 0, bench_timeout, b,
                                    NULL), 0);
  assert_int_equal(pnut_loop_run(b->loop), 0);
  pnut_loop_destroy(b->loop);
  b->loop = NULL;
  mc_deinit(&b->mc);

  /* Whatever the test was, no connection and no key is left behind */

  assert_null(b->mc.layer.client);
  assert_null(b->mc.radio.client);
  assert_int_equal(b->identity_len > 0 &&
                   holds(&b->mc, sizeof(b->mc), b->identity,
                         b->identity_len), 0);
}

/* The provider knows that the layer is gone.  A key that was on the worker
 * then is there until the work ends.
 */

static bool away(FAR struct bench_s *b)
{
  return b->mc.state == MC_AWAY && !b->mc.work.used;
}

/* The owner's identity, as the layer keeps it */

static void bench_identity(FAR struct bench_s *b, FAR uint8_t *pub)
{
  uint8_t seed[PNUT_ED25519_SEED];

  assert_int_equal(pnut_random(seed, sizeof(seed)), 0);
  assert_int_equal(pnut_ed25519_keypair(seed, pub, b->identity), 0);
  b->identity_len = sizeof(b->identity);
}

static void bench_nodes(FAR struct bench_s *b, int from, int to)
{
  int i;

  for (i = from; i < to; i++)
    {
      assert_int_equal(pnut_random(b->nodes[i].id, 32), 0);
      b->nodes[i].announced = 1700000000 + i;
      b->nodes[i].kept      = i % 2 != 0;
    }

  b->nnodes = to;
}

/* A channel the layer keeps, of a name and a random key; the public one, of
 * no name
 */

static void bench_channel(FAR struct bench_s *b, FAR const char *name)
{
  FAR struct kept_channel_s *kept = &b->channels[b->nchannels++];
  struct mc_channel_s channel;

  if (name == NULL)
    {
      mc_channel_public(&channel);
      kept->told = channel.told;
      kept->len  = 0;
      return;
    }

  assert_int_equal(pnut_random(kept->key, sizeof(kept->key)), 0);
  kept->len = sizeof(kept->key);
  assert_int_equal(mc_channel_kept(&channel, name, kept->key, kept->len),
                   0);
  kept->told = channel.told;
}

/* An identity, and two pages of channels and of nodes */

static void bench_much(FAR struct bench_s *b)
{
  uint8_t pub[PNUT_ED25519_PUBLIC];
  char name[24];
  int i;

  bench_identity(b, pub);
  bench_nodes(b, 0, 40);
  bench_channel(b, NULL);
  for (i = 0; i < 6; i++)
    {
      snprintf(name, sizeof(name), "room %d", i);
      bench_channel(b, name);
    }
}

static int bench_setup(void **state)
{
  FAR struct bench_s *b = calloc(1, sizeof(*b));

  assert_non_null(b);
  strcpy(b->dir, "/tmp/pnut-mc-XXXXXX");
  assert_non_null(mkdtemp(b->dir));
  strcpy(b->values.preset, "eu-narrow");
  b->values.coding_rate  = 5;
  b->values.power        = 14;
  b->values.advert_hours = 12;
  assert_int_equal(sem_init(&b->gate, 0, 0), 0);
  b->second = SECOND;
  b->ops    = g_ops;
  g_nseeds    = 0;
  g_no_random = false;
  g_slow_random = NULL;
  *state = b;
  return 0;
}

static int bench_teardown(void **state)
{
  FAR struct bench_s *b = *state;
  char cmd[96];
  int i;

  /* The test failed before its end: its worker goes, or the next test would
   * have two of them at one gate
   */

  if (g_log != NULL)
    {
      log_end("");
    }

  if (b->loop != NULL)
    {
      for (i = 0; i < 2 * MC_WORKS + 2; i++)
        {
          sem_post(&b->gate);
        }

      pnut_loop_destroy(b->loop);
    }

  snprintf(cmd, sizeof(cmd), "rm -r %s", b->dir);
  assert_int_equal(system(cmd), 0);
  sem_destroy(&b->gate);
  free(b);
  return 0;
}

/****************************************************************************
 * Name: test_mc_learns
 *
 * Description:
 *   It is ready before the layer is there.  Then: Attach, saying what it is;
 *   its own node, made of the owner's key; the channels and the nodes, page
 *   after page; the public channel told where the layer did not have it; and
 *   only then the orders.
 *
 ****************************************************************************/

static bool learns(FAR struct bench_s *b)
{
  FAR struct mc_peer_s *peer;
  int i;

  switch (b->step)
    {
      case 0:
        assert_true(b->mc.module.ready);
        if (waited(b, 2))
          {
            layer_serve(b);
            return true;
          }

        return false;

      default:
        if (b->mc.orders != 2)
          {
            return false;
          }

        assert_true(b->mc.identity);
        assert_memory_equal(b->mc.secret, b->identity, 64);
        assert_int_equal(b->mc.nchannels, 7);
        for (i = 0; i < 6; i++)
          {
            assert_memory_equal(b->mc.channels[i + 1].secret,
                                b->channels[i].key, MC_CHANNEL_KEY);
          }

        for (i = 0; i < b->nnodes; i++)
          {
            peer = mc_peers_find(&b->mc.peers, b->nodes[i].id);
            assert_non_null(peer);
            assert_int_equal(peer->announced, b->nodes[i].announced);
            assert_int_equal(peer->kept, b->nodes[i].kept);
          }

        return true;
    }
}

static void test_mc_learns(void **state)
{
  FAR struct bench_s *b = *state;
  struct mc_channel_s public;
  uint8_t pub[PNUT_ED25519_PUBLIC];
  char id[65];
  char name[24];
  int i;

  bench_identity(b, pub);
  bench_nodes(b, 0, 70);
  for (i = 0; i < 6; i++)
    {
      snprintf(name, sizeof(name), "room %d", i);
      bench_channel(b, name);
    }

  b->advert_last = 1700000005;
  b->advert_mesh = 1700000004;
  b->text_last   = 1700000009;
  b->layer_late  = true;
  bench_go(b, learns, 1);
  assert_true(said(b->log, "attach own channels channels list nodes nodes "
                           "nodes orders "));

  assert_string_equal(b->attach.id, "org.pnut.mesh.mc");
  assert_string_equal(b->attach.network, "MeshCore");
  assert_string_equal(b->attach.tag, "MC");
  assert_true(b->attach.has_direct);
  assert_int_equal(b->attach.direct.max, 160);
  assert_int_equal(b->attach.direct.receipt,
                   PNUT_MESH_PROVIDER_TEXTS_RECEIPT_ACKNOWLEDGED);
  assert_true(b->attach.has_group);
  assert_int_equal(b->attach.group.max, 152);
  assert_int_equal(b->attach.group.receipt,
                   PNUT_MESH_PROVIDER_TEXTS_RECEIPT_NONE);
  assert_int_equal(b->attach.channels, 32);
  assert_int_equal(b->attach.texts, 4);
  assert_false(b->attach.relays);

  digits(pub, sizeof(pub), id);
  assert_string_equal(b->own.id, id);
  snprintf(name, sizeof(name), "%02X%02X", pub[0], pub[1]);
  assert_string_equal(b->own.node, name);
  snprintf(name, sizeof(name), "M-%02X%02X", pub[0], pub[1]);
  assert_string_equal(b->own.name, name);
  assert_int_equal(b->own.group_max, 152);
  assert_int_equal(b->own.advert_last, 1700000005);
  assert_int_equal(b->own.advert_mesh, 1700000004);
  assert_int_equal(b->own.text_last, 1700000009);

  mc_channel_public(&public);
  assert_int_equal(b->list.channels_count, 7);
  assert_string_equal(b->list.channels[0].id, public.told.id);
  assert_string_equal(b->list.channels[6].id, b->channels[5].told.id);
  assert_string_equal(b->list.channels[6].name, "room 5");
}

/****************************************************************************
 * Name: test_mc_named
 *
 * Description:
 *   With the public channel there already nothing is told of the channels.
 *   The owner's own name for the node, and the room it leaves in a channel's
 *   text.
 *
 ****************************************************************************/

static bool until_orders(FAR struct bench_s *b)
{
  return b->mc.orders == 2;
}

static void test_mc_named(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  bench_channel(b, "room");
  bench_channel(b, NULL);
  strcpy(b->own_name, "A node of nobody\xe2\x80\x99s");
  bench_go(b, until_orders, 0);
  assert_true(said(b->log, "attach own channels nodes orders "));
  assert_string_equal(b->own.name, b->own_name);
  assert_int_equal(b->own.group_max, 160 - 2 - 20);

  /* On the air it has 31 bytes, whole characters */

  strcpy(b->own_name, "A name of forty bytes, no more\xe2\x80\xa6 a test");
  bench_go(b, until_orders, 0);
  assert_string_equal(b->own.name, "A name of forty bytes, no more");
  assert_int_equal(b->own.group_max, 160 - 2 - 30);
}

/****************************************************************************
 * Name: test_mc_refused
 *
 * Description:
 *   The layer does not take it yet: again when it says.  A refusal that
 *   asking will not change: a minute later.
 *
 ****************************************************************************/

static bool is_refused(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        return b->calls[ATTACH] == 1;

      case 1:                     /* The second was answered: a new one */
        if (b->mc.orders != 2)
          {
            return false;
          }

        assert_int_equal(b->calls[ATTACH], 2);
        assert_true(apart(b, ATTACH, 5));
        next(b, ATTACH, REFUSES, 1, LAYER(BAD_ID));
        layer_go(b);
        layer_serve(b);
        b->mc.orders = 0;         /* Until the provider hears of it */
        return true;

      default:
        if (b->mc.orders != 2)
          {
            return false;
          }

        assert_int_equal(b->calls[ATTACH], 4);
        assert_true(apart(b, ATTACH, 60));
        return true;
    }
}

static void test_mc_refused(void **state)
{
  FAR struct bench_s *b = *state;

  next(b, ATTACH, REFUSES, 1, LAYER(NOT_YET));
  b->how[ATTACH].wait_s = 5;
  bench_go(b, is_refused, 2);
}

/* No answer to Attach, and an error of no code: again, a little later each
 * time
 */

static void test_mc_no_answer(void **state)
{
  FAR struct bench_s *b = *state;

  next(b, ATTACH, SAYS_NOTHING, 1, 0);
  bench_go(b, until_orders, 0);
  assert_int_equal(b->calls[ATTACH], 2);
  assert_true(apart(b, ATTACH, 11));

  next(b, ATTACH, REFUSES, 3, LAYER(NONE));
  bench_go(b, until_orders, 0);
  assert_int_equal(b->calls[ATTACH], 4);
  assert_true(apart(b, ATTACH, 4));
}

/* A wait that the layer or Radio asks for, longer than there are ms for in
 * 32 bits: an hour, and neither at once nor never
 */

static bool asks_late(FAR struct bench_s *b)
{
  uint64_t due;

  if (b->step == 0)
    {
      if (b->gone_at == OPEN)
        {
          if (b->mc.orders != 2)
            {
              return false;
            }

          gives_run(b, true);
        }

      return true;
    }

  due = b->mc.due[b->gone_at == OPEN ? MC_DUE_RADIO : MC_DUE_LINK];
  if (b->calls[b->gone_at] == 0 || due == 0)
    {
      return false;
    }

  assert_int_equal(b->calls[b->gone_at], 1);
  assert_true(due > now_ms() + 3000 * SECOND);
  assert_true(due <= now_ms() + 3600 * SECOND);
  return true;
}

static void test_mc_asks_late(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  next(b, ATTACH, REFUSES, 1, LAYER(NOT_YET));
  b->how[ATTACH].wait_s = UINT32_MAX / SECOND + 2;
  b->gone_at = ATTACH;
  bench_go(b, asks_late, 1);

  bench_identity(b, pub);
  next(b, OPEN, REFUSES, 1, RADIO(NOT_YET));
  b->how[OPEN].wait_s = UINT32_MAX / SECOND + 2;
  b->gone_at = OPEN;
  bench_go(b, asks_late, 1);
}

/****************************************************************************
 * Name: test_mc_no_identity, test_mc_bad_key
 *
 * Description:
 *   Without an identity it opens its orders alone and makes nothing, though
 *   it is ordered to run; and so with a key that is none.
 *
 ****************************************************************************/

static bool waits(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        gives_run(b, true);
        gives_changed(b);
        return true;

      default:
        return waited(b, 10);
    }
}

static void test_mc_no_identity(void **state)
{
  FAR struct bench_s *b = *state;

  bench_nodes(b, 0, 3);
  bench_go(b, waits, 1);
  assert_true(said(b->log, "attach orders "));
}

static void test_mc_bad_key(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  b->identity[0] |= 1;            /* No scalar has it */
  bench_go(b, waits, 1);
  assert_true(said(b->log, "attach orders "));

  bench_identity(b, pub);         /* Half of a good one */
  b->identity_len = 32;
  bench_go(b, waits, 1);
  assert_true(said(b->log, "attach orders "));
}

/****************************************************************************
 * Name: test_mc_key_unseen
 *
 * Description:
 *   The key cannot be looked at, since no worker takes it: all begins anew,
 *   and is not left waiting for an answer that nobody gives.
 *
 ****************************************************************************/

static bool key_unseen(FAR struct bench_s *b)
{
  if (b->calls[ATTACH] < 3)
    {
      assert_false(b->mc.identity);
      return false;
    }

  assert_true(apart(b, ATTACH, 2));
  assert_int_equal(b->calls[ORDERS], 0);
  return true;
}

static void test_mc_key_unseen(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  b->no_worker = true;
  bench_go(b, key_unseen, 0);
}

/****************************************************************************
 * Name: test_mc_steps_fail
 *
 * Description:
 *   Each step of the learning refused once, and once without an answer: it
 *   is asked again, the pages from the first, and the orders come all the
 *   same.  The orders themselves without an answer: on another connection,
 *   since that stream holds one of the client's calls.
 *
 ****************************************************************************/

static bool steps_done(FAR struct bench_s *b)
{
  if (b->mc.orders != 2)
    {
      return false;
    }

  assert_int_equal(b->mc.nchannels, 7);
  assert_non_null(mc_peers_find(&b->mc.peers, b->nodes[0].id));
  assert_non_null(mc_peers_find(&b->mc.peers, b->nodes[39].id));
  return true;
}

static void test_mc_steps_fail(void **state)
{
  FAR struct bench_s *b = *state;
  int i;

  bench_much(b);
  for (i = 0; i < 8; i++)
    {
      next(b, g_steps[i / 2].call, i % 2 == 0 ? REFUSES : SAYS_NOTHING, 1,
           LAYER(NONE));
      bench_go(b, steps_done, 0);
      assert_int_equal(b->calls[ATTACH], i == 7 ? 2 : 1);
      assert_int_equal(b->calls[g_steps[i / 2].call], g_steps[i / 2].calls);
    }
}

/****************************************************************************
 * Name: test_mc_silent
 *
 * Description:
 *   The orders, then the radio, without an answer as often as a client may
 *   have calls under way: each such stream holds one of them until its
 *   connection ends, and both come all the same once they are answered.
 *
 ****************************************************************************/

static bool silent(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        assert_true(b->calls[ORDERS] > PNUT_CLIENT_INFLIGHT);
        next(b, OPEN, SAYS_NOTHING, PNUT_CLIENT_INFLIGHT, 0);
        gives_run(b, true);
        return true;

      default:
        if (b->mc.radio_state != MC_RADIO_ON)
          {
            return false;
          }

        assert_true(b->calls[OPEN] > PNUT_CLIENT_INFLIGHT);
        return true;
    }
}

static void test_mc_silent(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  b->second = SECOND / 4;         /* Three minutes each */
  next(b, ORDERS, SAYS_NOTHING, PNUT_CLIENT_INFLIGHT, 0);
  log_begin();
  bench_go(b, silent, 1);
  assert_int_equal(log_end("Radio says nothing"), 1);
}

/****************************************************************************
 * Name: test_mc_chokes
 *
 * Description:
 *   As many calls of a kind without an answer as a service takes on one
 *   connection: the library answers each further one for it, busy, for as
 *   long as the connection lasts.  So another is made, to the layer as well
 *   as to Radio.
 *
 ****************************************************************************/

static bool layer_chokes(FAR struct bench_s *b)
{
  static pnut_mesh_provider_received_request_t text;
  static pnut_mesh_provider_heard_request_t node;
  pnut_mesh_provider_report_request_t report;

  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        memset(&report, 0, sizeof(report));
        report.order = 1;
        if (b->gone_at == REPORT)
          {
            assert_int_equal(mc_report(&b->mc, &report), 0);
          }

        return true;

      default:
        strcpy(node.id, "made up");
        strcpy(text.key, "d:made-up");
        if (b->gone_at == HEARD)
          {
            mc_heard(&b->mc, &node);
          }
        else if (b->gone_at == RECEIVED)
          {
            mc_received(&b->mc, &text, 1);
          }

        return b->calls[b->gone_at] >= PNUT_CLIENT_INFLIGHT &&
               b->calls[ATTACH] > (b->gone_at == ATTACH ?
                                   PNUT_CLIENT_INFLIGHT : 1) &&
               b->mc.orders == 2;
    }
}

static bool radio_chokes(FAR struct bench_s *b)
{
  static const uint8_t data[3] =
  {
    1, 2, 3
  };

  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        gives_run(b, true);
        return true;

      case 1:
        if (b->calls[SEND] < PNUT_CLIENT_INFLIGHT || b->mc.sending)
          {
            mc_send(&b->mc, data, sizeof(data), false);
            return false;
          }

        b->told[0] = '\0';
        if (b->gone_at == SEND)
          {
            assert_int_equal(mc_send(&b->mc, data, 3, false), 0);
          }
        else if (b->gone_at == CONFIGURE)
          {
            b->values.power++;
            settings_change(b);
          }
        else
          {
            pnut_stream_end(&b->stream, PNUT_STATUS_UNAVAILABLE);
          }

        return true;

      default:
        if (b->calls[OPEN] < 2 || b->mc.radio_state != MC_RADIO_ON)
          {
            return false;
          }

        assert_true(said(b->told, b->gone_at == SEND ? "off answer on " :
                                  b->gone_at == CONFIGURE ?
                                  "settings off on " : "off on "));
        assert_int_equal(b->calls[SEND], PNUT_CLIENT_INFLIGHT);
        assert_int_equal(b->calls[CONFIGURE], 0);
        return true;
    }
}

static void test_mc_chokes(void **state)
{
  static const uint8_t layer[] =
  {
    ATTACH, OWN, HEARD, RECEIVED, REPORT
  };

  static const uint8_t radio[] =
  {
    SEND, CONFIGURE, OPEN
  };

  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];
  int i;

  bench_identity(b, pub);
  b->second = SECOND / 4;         /* Two or three minutes each */
  for (i = 0; i < sizeof(layer); i++)
    {
      b->gone_at = layer[i];
      next(b, layer[i], SAYS_NOTHING, PNUT_CLIENT_INFLIGHT, 0);
      bench_go(b, layer_chokes, 1);
      assert_int_equal(b->how[layer[i]].times, 0);
    }

  for (i = 0; i < sizeof(radio); i++)
    {
      b->gone_at = radio[i];
      next(b, SEND, SAYS_NOTHING, PNUT_CLIENT_INFLIGHT, 0);
      bench_go(b, radio_chokes, 2);
    }
}

/****************************************************************************
 * Name: test_mc_page_fails
 *
 * Description:
 *   The second page of the channels, then of the nodes, does not come: the
 *   reading begins again, and nothing is there twice.
 *
 ****************************************************************************/

static bool page_fails(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->calls[KNOWN_CHANNELS] < 2)
          {
            return false;
          }

        next(b, KNOWN_CHANNELS, REFUSES, 1, LAYER(NONE));
        return true;

      case 1:                     /* Those of the first page are gone */
        if (b->calls[KNOWN_CHANNELS] < 3)
          {
            return false;
          }

        assert_int_equal(b->mc.nchannels, 0);
        assert_true(spare_empty(b));
        return true;

      case 2:
        if (b->calls[KNOWN_NODES] < 2)
          {
            return false;
          }

        next(b, KNOWN_NODES, REFUSES, 1, LAYER(NONE));
        return true;

      default:
        if (!steps_done(b))
          {
            return false;
          }

        assert_int_equal(b->calls[KNOWN_CHANNELS], 4);
        assert_int_equal(b->calls[KNOWN_NODES], 4);
        return true;
    }
}

static void test_mc_page_fails(void **state)
{
  FAR struct bench_s *b = *state;

  bench_much(b);
  b->eager = true;
  bench_go(b, page_fails, 3);
}

/****************************************************************************
 * Name: test_mc_channels_odd
 *
 * Description:
 *   A channel whose key is gone leaves the list; and one listed twice, or by
 *   an id that is not its key's, is told of rightly.  A layer that cannot
 *   keep the list holds nothing up, and is told again later.
 *
 ****************************************************************************/

static bool lists(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        assert_int_equal(b->calls[CHANNELS], 1);
        assert_int_equal(b->mc.nchannels, 3);
        assert_true(spare_empty(b));
        return true;

      default:
        if (b->calls[CHANNELS] == 1)
          {
            return false;
          }

        assert_int_equal(b->calls[CHANNELS], 2);
        assert_true(apart(b, CHANNELS, 60));
        return true;
    }
}

static bool lists_two(FAR struct bench_s *b)
{
  if (b->mc.orders != 2)
    {
      return false;
    }

  assert_int_equal(b->mc.nchannels, 2);
  assert_true(spare_empty(b));
  return true;
}

static void test_mc_channels_odd(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  bench_channel(b, "one");
  bench_channel(b, NULL);
  bench_channel(b, "without a key");
  bench_channel(b, "two");
  bench_channel(b, "two");
  b->channels[2].len = 0;
  b->channels[4]     = b->channels[3];
  strcpy(b->channels[0].told.id, "ch:0000000000000000");
  next(b, CHANNELS, REFUSES, 1, LAYER(STORE));
  bench_go(b, lists, 1);
  assert_int_equal(b->list.channels_count, 3);
  assert_string_equal(b->list.channels[0].name, "one");
  assert_string_not_equal(b->list.channels[0].id, "ch:0000000000000000");
  assert_int_equal(b->list.channels[1].kind,
                   PNUT_MESH_CHANNEL_KIND_PUBLIC);
  assert_string_equal(b->list.channels[2].name, "two");

  /* The wrong id alone is reason enough */

  b->nchannels = 2;
  bench_go(b, until_orders, 0);
  assert_int_equal(b->calls[CHANNELS], 1);
  assert_int_equal(b->list.channels_count, 2);
  assert_string_not_equal(b->list.channels[0].id, "ch:0000000000000000");

  /* Nothing stays of one without a key where none comes after it */

  b->nchannels = 3;
  bench_go(b, lists_two, 0);
}

/****************************************************************************
 * Name: test_mc_nodes_changed
 *
 * Description:
 *   The order nodes_changed: the nodes are read again, whole, and those not
 *   among them go.  Changed again in the middle: from the first page.
 *
 ****************************************************************************/

static bool nodes_change(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        assert_int_equal(b->calls[KNOWN_NODES], 2);

        /* The first ten go, and forty others come */

        memmove(&b->nodes[0], &b->nodes[10], 30 * sizeof(b->nodes[0]));
        bench_nodes(b, 30, 70);
        gives_changed(b);
        return true;

      case 1:                     /* Its second page of three */
        if (b->calls[KNOWN_NODES] != 4)
          {
            return false;
          }

        b->nnodes = 65;
        gives_changed(b);
        return true;

      default:
        if (b->calls[KNOWN_NODES] < 7 || !waited(b, 5))
          {
            return false;
          }

        assert_int_equal(b->calls[KNOWN_NODES], 7);
        assert_int_equal(b->mc.todo, 0);
        assert_non_null(mc_peers_find(&b->mc.peers, b->nodes[0].id));
        assert_non_null(mc_peers_find(&b->mc.peers, b->nodes[64].id));
        assert_null(mc_peers_find(&b->mc.peers, b->nodes[65].id));
        assert_null(mc_peers_find(&b->mc.peers, b->nodes[80].id));
        return true;
    }
}

static void test_mc_nodes_changed(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  bench_nodes(b, 0, 40);
  b->nodes[80] = b->nodes[0];     /* One that goes */
  b->eager     = true;
  bench_go(b, nodes_change, 2);
}

/****************************************************************************
 * Name: test_mc_orders_end
 *
 * Description:
 *   The layer ends the orders, or says that the provider is not attached,
 *   to a call of the learning as well as to one for an order: all of it
 *   begins anew, on another connection, and the order is not reported.
 *
 ****************************************************************************/

static bool orders_end(FAR struct bench_s *b)
{
  if (b->mc.orders != 2 || b->calls[ATTACH] != b->step + 1)
    {
      return false;
    }

  assert_int_equal(b->calls[ORDERS], b->step + 1);
  switch (b->step)
    {
      case 0:
        pnut_stream_end(&b->orders, PNUT_STATUS_ENDED);
        return true;

      case 1:
        next(b, KNOWN_NODES, REFUSES, 1, LAYER(NOT_ATTACHED));
        gives_changed(b);
        return true;

      case 2:
        next(b, KEYS, REFUSES, 1, LAYER(NOT_ATTACHED));
        gives_make(b, 7);
        return true;

      default:
        assert_int_equal(b->calls[REPORT], 0);
        return true;
    }
}

static void test_mc_orders_end(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  bench_go(b, orders_end, 3);

  next(b, CHANNELS, REFUSES, 1, LAYER(NOT_ATTACHED));
  bench_go(b, until_orders, 0);
  assert_int_equal(b->calls[ATTACH], 2);
}

/****************************************************************************
 * Name: test_mc_gone
 *
 * Description:
 *   The layer goes at each step of the learning: every key is wiped, what is
 *   heard and sent is told to stop, and once the layer is back all of it
 *   begins with Attach.
 *
 ****************************************************************************/

static const uint8_t g_gone[] =
{
  ATTACH, OWN, KNOWN_CHANNELS, CHANNELS, KNOWN_NODES, ORDERS
};

static bool goes(FAR struct bench_s *b)
{
  static const uint8_t secret[MC_PEERS_SECRET] = "a made-up secret";

  switch (b->step)
    {
      case 0:
        if (b->layer_up || !away(b))
          {
            return false;
          }

        assert_false(has(b, b->identity, 32));
        assert_false(has(b, b->channels[0].key, MC_CHANNEL_KEY));
        assert_int_equal(b->mc.nchannels, 0);
        assert_false(b->mc.identity);
        assert_true(said(b->told, "stop "));
        layer_serve(b);
        b->log[0] = '\0';
        return true;

      case 1:
        if (b->mc.orders != 2)
          {
            return false;
          }

        assert_true(has(b, b->identity, 32));
        assert_true(has(b, b->channels[0].key, MC_CHANNEL_KEY));
        assert_true(said(b->log, "attach own channels list nodes orders "));
        assert_true(said(b->told, ""));
        assert_non_null(mc_peers_secret(&b->mc.peers, b->nodes[1].id,
                                        secret));
        assert_true(has(b, secret, sizeof(secret)));
        layer_go(b);
        return true;

      default:
        if (!away(b))
          {
            return false;
          }

        assert_false(has(b, b->identity, 32));
        assert_false(has(b, b->channels[0].key, MC_CHANNEL_KEY));
        assert_false(has(b, secret, sizeof(secret)));
        assert_true(said(b->told, "stop "));
        return true;
    }
}

static void test_mc_gone(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];
  int i;

  bench_identity(b, pub);
  bench_channel(b, "room");
  bench_nodes(b, 0, 3);
  for (i = 0; i < 2 * sizeof(g_gone); i++)
    {
      next(b, g_gone[i / 2], i % 2 == 0 ? GOES : GOES_AFTER, 1, 0);
      bench_go(b, goes, 2);
    }
}

/****************************************************************************
 * Name: test_mc_first_keys
 *
 * Description:
 *   The order to make the owner's keys, with none there: they go to the
 *   layer, and once it has them the node is told of, then the report; and
 *   then the learning.  A public key that begins with 00 or FF is
 *   MeshCore's: another is made.
 *
 ****************************************************************************/

/* Random numbers whose public key begins so */

static void bench_reserved(FAR uint8_t *seed, uint8_t first)
{
  uint8_t pub[PNUT_ED25519_PUBLIC];
  uint8_t secret[PNUT_ED25519_SECRET];

  do
    {
      assert_int_equal(pnut_random(seed, PNUT_ED25519_SEED), 0);
      assert_int_equal(pnut_ed25519_keypair(seed, pub, secret), 0);
    }
  while (pub[0] != first);
}

/* ... and one whose key may be used */

static void bench_seed(FAR uint8_t *seed)
{
  uint8_t pub[PNUT_ED25519_PUBLIC];
  uint8_t secret[PNUT_ED25519_SECRET];

  do
    {
      assert_int_equal(pnut_random(seed, PNUT_ED25519_SEED), 0);
      assert_int_equal(pnut_ed25519_keypair(seed, pub, secret), 0);
    }
  while (pub[0] == 0x00 || pub[0] == 0xff);
}

static bool makes_first(FAR struct bench_s *b)
{
  uint8_t pub[PNUT_ED25519_PUBLIC];
  uint8_t secret[PNUT_ED25519_SECRET];
  char id[65];

  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        gives_make(b, 7);
        return true;

      default:
        if (!b->mc.learnt)
          {
            return false;
          }

        assert_true(reported(b, 1, 7, RESULT(DONE), REASON(NONE)));
        assert_int_equal(pnut_ed25519_keypair(g_seeds[0], pub, secret), 0);
        assert_int_equal(b->keys.order, 7);
        assert_string_equal(b->keys.channel, "");
        assert_int_equal(b->keys.key.size, 64);
        assert_memory_equal(b->keys.key.bytes, secret, 64);
        assert_true(b->mc.identity);
        assert_memory_equal(b->mc.secret, secret, 64);
        assert_memory_equal(b->mc.pub, pub, 32);
        digits(pub, sizeof(pub), id);
        assert_string_equal(b->own.id, id);
        assert_true(said(b->told, "renewed "));
        assert_true(said(b->log, "attach orders keys own report channels "
                                 "list nodes "));
        return true;
    }
}

static void test_mc_first_keys(void **state)
{
  FAR struct bench_s *b = *state;

  bench_nodes(b, 0, 3);
  bench_seed(g_seeds[0]);
  bench_reserved(g_seeds[1], 0x00);
  bench_reserved(g_seeds[2], 0xff);
  g_nseeds = 3;
  bench_go(b, makes_first, 1);
  assert_int_equal(g_nseeds, 0);
}

/* The order to stop does not end the making of the keys, waiting for the
 * worker or on it
 */

static bool makes_stopped(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        assert_int_equal(work(b, true, "t1"), 0);
        gives_make(b, 7);
        gives_run(b, false);
        return true;

      case 1:
        if (strstr(b->told, "stop") == NULL)
          {
            return false;
          }

        gives_run(b, false);
        sem_post(&b->gate);
        return true;

      default:
        if (b->calls[REPORT] == 0)
          {
            return false;
          }

        assert_true(reported(b, 1, 7, RESULT(DONE), REASON(NONE)));
        assert_null(strstr(b->told, "t1"));
        return true;
    }
}

static bool making_stopped(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        gives_make(b, 7);
        return true;

      case 1:
        if (!b->mc.work.used)
          {
            return false;
          }

        gives_run(b, false);
        return true;

      case 2:
        if (b->told[0] == '\0')
          {
            return false;
          }

        assert_true(said(b->told, "stop "));
        sem_post(&b->gate);
        return true;

      default:
        if (b->calls[REPORT] == 0)
          {
            return false;
          }

        assert_true(reported(b, 1, 7, RESULT(DONE), REASON(NONE)));
        return true;
    }
}

static void test_mc_keys_stopped(void **state)
{
  FAR struct bench_s *b = *state;

  bench_go(b, makes_stopped, 2);
  g_slow_random = &b->gate;
  bench_go(b, making_stopped, 3);
}

/****************************************************************************
 * Name: test_mc_no_random
 *
 * Description:
 *   Without random numbers no key is made, and the one there stays.
 *
 ****************************************************************************/

static bool makes_none(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        gives_make(b, 7);
        return true;

      default:
        if (b->calls[REPORT] == 0)
          {
            return false;
          }

        assert_true(reported(b, 1, 7, RESULT(FAILED), REASON(NO_RANDOM)));
        assert_int_equal(b->calls[KEYS], 0);
        assert_memory_equal(b->mc.secret, b->identity, 64);
        assert_true(said(b->told, ""));
        return true;
    }
}

static void test_mc_no_random(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  g_no_random = true;
  bench_go(b, makes_none, 1);
}

/****************************************************************************
 * Name: test_mc_keys_refused
 *
 * Description:
 *   The layer does not keep a new identity: the old one stays in use, and
 *   what was ordered goes on.  The layer says nothing: nobody knows which it
 *   has, and all begins anew with the one it gives.
 *
 ****************************************************************************/

static bool keys_refused(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        gives_run(b, true);
        gives_text(b, 5);
        gives_make(b, 7);
        return true;

      default:
        if (b->calls[REPORT] == 0)
          {
            return false;
          }

        assert_true(reported(b, 1, 7, RESULT(FAILED), REASON(KEPT_NOT)));
        assert_memory_equal(b->mc.secret, b->identity, 64);
        assert_int_equal(b->calls[OWN], 1);
        assert_true(said(b->told, "run text-5 "));
        assert_false(has(b, b->keys.key.bytes, 32));
        return true;
    }
}

static bool keys_silent(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        gives_make(b, 7);
        return true;

      default:
        if (b->calls[ATTACH] < 2 || b->mc.orders != 2)
          {
            return false;
          }

        assert_true(waited(b, 59));
        assert_int_equal(b->calls[REPORT], 0);
        assert_memory_equal(b->mc.secret, b->identity, 64);
        assert_false(has(b, b->keys.key.bytes, 32));
        assert_true(said(b->told, "stop "));
        return true;
    }
}

static void test_mc_keys_refused(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  b->radio_late = true;
  next(b, KEYS, REFUSES, 1, LAYER(STORE));
  bench_go(b, keys_refused, 1);

  next(b, KEYS, SAYS_NOTHING, 1, 0);
  bench_go(b, keys_silent, 1);
}

/****************************************************************************
 * Name: test_mc_replaced
 *
 * Description:
 *   An identity in the place of another: until the layer has it the old one
 *   is used, and what was ordered before that answer is over.  The nodes
 *   stay, without their secrets and ways, and nothing is learnt anew.
 *
 ****************************************************************************/

static bool replaces(FAR struct bench_s *b)
{
  static const uint8_t secret[MC_PEERS_SECRET] = "a made-up secret";
  static const uint8_t path[2] =
  {
    1, 2
  };

  FAR struct mc_peer_s *peer;

  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        peer = mc_peers_secret(&b->mc.peers, b->nodes[1].id, secret);
        assert_non_null(peer);
        assert_int_equal(mc_peers_route(peer, 2, path), 0);
        b->log[0] = '\0';
        gives_run(b, true);
        gives_make(b, 7);
        return true;

      case 1:                     /* Keys came, and is not answered yet */
        if (b->calls[KEYS] == 0)
          {
            return false;
          }

        assert_memory_equal(b->mc.secret, b->identity, 64);
        gives_text(b, 3);
        return true;

      case 2:
        if (b->calls[REPORT] == 0)
          {
            return false;
          }

        gives_text(b, 4);
        return true;

      default:
        if (!waited(b, 5))
          {
            return false;
          }

        assert_true(reported(b, 1, 7, RESULT(DONE), REASON(NONE)));
        assert_true(said(b->log, "keys own report "));
        assert_true(said(b->told, "run text-3 renewed text-4 "));
        assert_memory_equal(b->mc.secret, b->keys.key.bytes, 64);
        assert_false(has(b, b->identity, 32));
        assert_false(has(b, secret, sizeof(secret)));
        peer = mc_peers_find(&b->mc.peers, b->nodes[1].id);
        assert_non_null(peer);
        assert_false(peer->routed);
        assert_true(b->mc.running);
        return true;
    }
}

static void test_mc_replaced(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  bench_nodes(b, 0, 3);
  b->eager      = true;
  b->radio_late = true;
  bench_go(b, replaces, 3);
}

/****************************************************************************
 * Name: test_mc_add
 *
 * Description:
 *   A channel by its #name, by a key and by a link: its key kept first, then
 *   all the channels told, then the report, with its id.  One joined already
 *   is reported at once, and one that is none of the three.
 *
 ****************************************************************************/

static void given(FAR struct bench_s *b, FAR const char *name,
                  FAR const char *typed, FAR const char *link)
{
  memset(&b->given, 0, sizeof(b->given));
  b->given.has_channel = true;
  strcpy(b->given.channel.name, name);
  strcpy(b->given.typed, typed);
  strcpy(b->given.link, link);
}

static void give_next(FAR struct bench_s *b, int n)
{
  given(b, g_adds[n].name, g_adds[n].typed, g_adds[n].link);
  gives_add(b, 10 + n);
}

static bool adds(FAR struct bench_s *b)
{
  FAR pnut_mesh_provider_report_request_t *report;
  struct mc_channel_s channel;
  int n = b->step - 1;

  if (b->step == 0)
    {
      if (b->mc.orders != 2)
        {
          return false;
        }

      b->log[0] = '\0';
      give_next(b, 0);
      return true;
    }

  if (b->calls[REPORT] < b->step)
    {
      return false;
    }

  report = &b->reports[n];
  assert_int_equal(b->given_order, 10 + n);
  if (n < 3)
    {
      assert_true(reported(b, n + 1, 10 + n, RESULT(DONE), REASON(NONE)));
      assert_true(said(b->log, "channels keys list report "));
      assert_int_equal(mc_channel_given(&channel, b->given.channel.name,
                                        b->given.typed, b->given.link), 0);
      assert_string_equal(report->channel, channel.told.id);
      assert_int_equal(b->keys.order, 10 + n);
      assert_string_equal(b->keys.channel, channel.told.id);
      assert_int_equal(b->keys.key.size, MC_CHANNEL_KEY);
      assert_memory_equal(b->keys.key.bytes, channel.secret,
                          MC_CHANNEL_KEY);
      assert_int_equal(b->list.channels_count, 2 + n);
      assert_string_equal(b->list.channels[1 + n].id, channel.told.id);
      assert_string_equal(b->list.channels[1 + n].name, channel.told.name);
      assert_int_equal(b->list.channels[1 + n].kind, channel.told.kind);
      assert_int_equal(b->mc.nchannels, 2 + n);
      assert_memory_equal(&b->mc.channels[1 + n], &channel,
                          sizeof(channel));
    }
  else if (n == 3)
    {
      assert_true(reported(b, n + 1, 10 + n, RESULT(DONE), REASON(NONE)));
      assert_true(said(b->log, "channels report "));
      assert_string_equal(report->channel, b->mc.channels[2].told.id);
      assert_int_equal(b->mc.nchannels, 4);
    }
  else
    {
      assert_true(reported(b, n + 1, 10 + n, RESULT(FAILED),
                           REASON(BAD_CHANNEL)));
      assert_true(said(b->log, "channels report "));
      assert_int_equal(b->mc.nchannels, 4);
    }

  if (n + 1 < sizeof(g_adds) / sizeof(g_adds[0]))
    {
      give_next(b, n + 1);
    }

  return true;
}

static void test_mc_add(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  bench_channel(b, NULL);
  bench_go(b, adds, sizeof(g_adds) / sizeof(g_adds[0]));
}

/****************************************************************************
 * Name: test_mc_add_refused
 *
 * Description:
 *   The layer does not keep the channel's key, or the list with it, or does
 *   not give what was typed: it is not joined, and nothing of it stays.  No
 *   more than MC_CHANNELS.
 *
 ****************************************************************************/

static bool add_refused(FAR struct bench_s *b)
{
  static const uint8_t key[MC_CHANNEL_KEY] =
  {
    0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
    0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff
  };

  static const uint8_t refused[] =
  {
    KNOWN_CHANNELS, KEYS, CHANNELS
  };

  int n = b->step - 1;

  if (b->step == 0)
    {
      if (b->mc.orders != 2)
        {
          return false;
        }
    }
  else
    {
      if (b->calls[REPORT] < b->step)
        {
          return false;
        }

      assert_true(reported(b, n + 1, 11, RESULT(FAILED),
                           n < 3 ? REASON(KEPT_NOT) : REASON(FULL)));
      assert_int_equal(b->mc.nchannels, MC_CHANNELS - (n < 3));
      assert_false(has(b, key, sizeof(key)));
    }

  if (b->step < 3)
    {
      next(b, refused[b->step], REFUSES, 1, LAYER(STORE));
    }
  else if (b->step == 3)
    {
      /* One more, so that there is no room for another */

      mc_channel_kept(&b->mc.channels[b->mc.nchannels++], "the last",
                      b->identity, MC_CHANNEL_KEY);
    }

  if (b->step < 4)
    {
      give_next(b, 1);
    }

  return true;
}

static void test_mc_add_refused(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];
  char name[24];
  int i;

  bench_identity(b, pub);
  bench_channel(b, NULL);
  for (i = 2; i < MC_CHANNELS; i++)
    {
      snprintf(name, sizeof(name), "room %d", i);
      bench_channel(b, name);
    }

  bench_go(b, add_refused, 4);
}

/****************************************************************************
 * Name: test_mc_add_nameless
 *
 * Description:
 *   A channel whose name the layer lost, and that is joined again, by its
 *   #name, its key or a link: it takes the name that is given, in its place;
 *   the layer has its key and is told the list alone, and it is called so
 *   here once that is kept, not before.  One more is no channel more, so it
 *   is not refused where there is no room.  With a name again, it keeps it.
 *
 ****************************************************************************/

/* The place of the one that is given n-th */

#define NAMELESS_AT(n)  ((n) < 2 ? 1 : (n) < 4 ? (n) : 2)

static void nameless_next(FAR struct bench_s *b, int n)
{
  given(b, g_nameless[n].name, g_nameless[n].typed, g_nameless[n].link);
  gives_add(b, 10 + n);
}

static bool names(FAR struct bench_s *b)
{
  struct mc_channel_s channel;
  int n = b->step - 1;
  int at = NAMELESS_AT(n);

  if (b->step == 0)
    {
      if (b->mc.orders != 2)
        {
          return false;
        }

      assert_int_equal(b->calls[CHANNELS], 0);
      assert_int_equal(b->mc.nchannels, MC_CHANNELS);
      b->log[0] = '\0';
      next(b, CHANNELS, REFUSES, 1, LAYER(STORE));
      nameless_next(b, 0);
      return true;
    }

  if (b->calls[REPORT] < b->step)
    {
      return false;
    }

  assert_int_equal(b->mc.nchannels, MC_CHANNELS);
  assert_int_equal(mc_channel_given(&channel, b->given.channel.name,
                                    b->given.typed, b->given.link), 0);
  assert_string_equal(b->mc.channels[at].told.id, channel.told.id);
  if (n == 0)
    {
      assert_true(reported(b, 1, 10, RESULT(FAILED), REASON(KEPT_NOT)));
      assert_true(said(b->log, "channels list report "));
      assert_string_equal(b->mc.channels[at].told.name, "");
    }
  else if (n < 4)
    {
      assert_true(reported(b, n + 1, 10 + n, RESULT(DONE), REASON(NONE)));
      assert_true(said(b->log, "channels list report "));
      assert_string_equal(b->reports[n].channel, channel.told.id);
      assert_int_equal(b->list.channels_count, MC_CHANNELS);
      assert_memory_equal(&b->list.channels[at], &channel.told,
                          sizeof(channel.told));
      assert_string_equal(b->list.channels[at + 1].id,
                          b->mc.channels[at + 1].told.id);
      assert_string_equal(b->list.channels[MC_CHANNELS - 1].name,
                          "the last");
      assert_memory_equal(&b->mc.channels[at], &channel, sizeof(channel));
    }
  else
    {
      assert_true(reported(b, n + 1, 10 + n, RESULT(DONE), REASON(NONE)));
      assert_true(said(b->log, "channels report "));
      assert_string_equal(b->reports[n].channel, channel.told.id);
      assert_string_equal(b->mc.channels[at].told.name, "hut");
    }

  if (n + 1 < sizeof(g_nameless) / sizeof(g_nameless[0]))
    {
      nameless_next(b, n + 1);
    }

  return true;
}

static void test_mc_add_nameless(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];
  struct mc_channel_s channel;
  char name[24];
  int i;

  bench_identity(b, pub);
  bench_channel(b, NULL);
  for (i = 1; i < 4; i++)
    {
      assert_int_equal(mc_channel_given(&channel, g_nameless[i].name,
                                        g_nameless[i].typed,
                                        g_nameless[i].link), 0);
      assert_int_equal(mc_channel_kept(&channel, "", channel.secret,
                                       MC_CHANNEL_KEY), 0);
      b->channels[i].told = channel.told;
      b->channels[i].len  = MC_CHANNEL_KEY;
      memcpy(b->channels[i].key, channel.secret, MC_CHANNEL_KEY);
      b->nchannels++;
    }

  for (; i < MC_CHANNELS; i++)
    {
      snprintf(name, sizeof(name), "room %d", i);
      bench_channel(b, i == MC_CHANNELS - 1 ? "the last" : name);
    }

  bench_go(b, names, sizeof(g_nameless) / sizeof(g_nameless[0]));
}

/****************************************************************************
 * Name: test_mc_remove
 *
 * Description:
 *   A channel left: the others are told, and its key is gone from here.  The
 *   public one stays.  One that is not there is left already.
 *
 ****************************************************************************/

static bool removes(FAR struct bench_s *b)
{
  struct mc_channel_s public;

  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        b->log[0] = '\0';
        assert_true(has(b, b->channels[0].key, MC_CHANNEL_KEY));
        gives_remove(b, 21, b->channels[0].told.id);
        return true;

      case 1:
        if (b->calls[REPORT] < 1)
          {
            return false;
          }

        assert_true(reported(b, 1, 21, RESULT(DONE), REASON(NONE)));
        assert_true(said(b->log, "list report "));
        assert_false(has(b, b->channels[0].key, MC_CHANNEL_KEY));
        assert_int_equal(b->mc.nchannels, 2);
        assert_string_equal(b->mc.channels[1].told.name, "two");
        assert_int_equal(b->list.channels_count, 2);
        assert_string_equal(b->list.channels[1].name, "two");
        mc_channel_public(&public);
        gives_remove(b, 22, public.told.id);
        gives_remove(b, 23, "ch:0000000000000000");
        next(b, CHANNELS, REFUSES, 1, LAYER(STORE));
        gives_remove(b, 24, b->channels[2].told.id);
        return true;

      default:
        if (b->calls[REPORT] < 4)
          {
            return false;
          }

        assert_int_equal(b->reports[1].order, 22);
        assert_int_equal(b->reports[1].reason, REASON(BUILT_IN));
        assert_int_equal(b->reports[2].order, 23);
        assert_int_equal(b->reports[2].result, RESULT(FAILED));
        assert_int_equal(b->reports[2].reason, REASON(KEPT_NOT));
        assert_true(reported(b, 4, 24, RESULT(DONE), REASON(NONE)));
        assert_int_equal(b->mc.nchannels, 1);
        assert_false(has(b, b->channels[2].key, MC_CHANNEL_KEY));
        assert_true(said(b->log, "report list report list report "));
        return true;
    }
}

static void test_mc_remove(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  bench_channel(b, "one");
  bench_channel(b, NULL);
  bench_channel(b, "two");
  bench_go(b, removes, 2);
}

/****************************************************************************
 * Name: test_mc_tasks
 *
 * Description:
 *   Orders that change the keys or the channels, all at once, right after
 *   the first keys: one after another, and none before the channels are
 *   read.  More than wait at once are refused, and nobody waits for an
 *   answer.
 *
 ****************************************************************************/

static void without_reports(FAR char *log)
{
  static const char word[] = "report ";
  FAR char *at;

  while ((at = strstr(log, word)) != NULL)
    {
      memmove(at, at + sizeof(word) - 1, strlen(at + sizeof(word) - 1) + 1);
    }
}

static bool tasks(FAR struct bench_s *b)
{
  int i;

  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        given(b, "#rain", "", "");
        gives_make(b, 1);
        gives_add(b, 2);
        gives_remove(b, 3, b->channels[0].told.id);
        gives_add(b, 4);
        gives_add(b, 5);
        gives_add(b, 6);
        return true;

      default:
        if (b->calls[REPORT] < 6)
          {
            return false;
          }

        without_reports(b->log);
        assert_true(said(b->log, "attach orders keys own channels nodes "
                                 "channels keys list list channels "));
        for (i = 0; i < 2; i++)
          {
            assert_int_equal(b->reports[i].order, 5 + i);
            assert_int_equal(b->reports[i].result, RESULT(FAILED));
            assert_int_equal(b->reports[i].reason, REASON(KEPT_NOT));
          }

        for (i = 2; i < 6; i++)
          {
            assert_int_equal(b->reports[i].order, i - 1);
            assert_int_equal(b->reports[i].result, RESULT(DONE));
          }

        return true;
    }
}

static void test_mc_tasks(void **state)
{
  FAR struct bench_s *b = *state;

  bench_channel(b, "one");
  bench_channel(b, NULL);
  bench_go(b, tasks, 1);
}

/* An order for a channel without an identity, which the layer never gives:
 * the list is not known, so none is told
 */

static bool task_early(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        gives_remove(b, 3, b->channels[0].told.id);
        return true;

      default:
        if (b->calls[REPORT] < 1)
          {
            return false;
          }

        assert_true(reported(b, 1, 3, RESULT(FAILED), REASON(KEPT_NOT)));
        assert_true(said(b->log, "attach orders report "));
        return true;
    }
}

static void test_mc_task_early(void **state)
{
  FAR struct bench_s *b = *state;

  bench_channel(b, "one");
  bench_go(b, task_early, 1);
}

/* A call fails since the layer has gone: it is not tried again a second
 * later, when the next Attach may be under way, or there would be two
 */

static bool attaches_again(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->layer_up || b->mc.state != MC_AWAY)
          {
            return false;
          }

        next(b, ATTACH, SAYS_NOTHING, 1, 0);
        layer_serve(b);
        return true;

      default:
        if (!waited(b, 4))
          {
            return false;
          }

        assert_int_equal(b->calls[ATTACH], 2);
        assert_int_equal(b->mc.state, MC_ATTACHING);
        return true;
    }
}

static void test_mc_attach_again(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  b->second = 200;                /* More than a client's first wait */
  next(b, KNOWN_CHANNELS, GOES_AFTER, 1, 0);
  bench_go(b, attaches_again, 1);
}

/* The layer goes right after an order: that is over with it */

static bool goes_ordered(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        b->told[0] = '\0';
        gives_run(b, true);
        gives_add(b, 3);
        layer_go(b);
        return true;

      default:
        if (b->mc.state != MC_AWAY)
          {
            return false;
          }

        assert_non_null(strstr(b->told, "stop "));
        assert_null(strstr(strstr(b->told, "stop "), "run "));
        assert_false(b->mc.running);
        assert_int_equal(b->mc.ntasks, 0);
        assert_false(b->mc.tasking);
        return true;
    }
}

static void test_mc_gone_ordered(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  bench_go(b, goes_ordered, 1);
}

/****************************************************************************
 * Name: test_mc_gone_tasks
 *
 * Description:
 *   The layer goes at each step of a new identity, and of a channel added:
 *   nothing of either stays here, nothing is reported, and all begins with
 *   Attach.
 *
 ****************************************************************************/

static bool goes_tasks(FAR struct bench_s *b)
{
  static const uint8_t key[MC_CHANNEL_KEY] =
  {
    0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
    0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff
  };

  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        next(b, b->gone_at, b->gone_how, 1, 0);
        if (b->gone_make)
          {
            gives_make(b, 1);
          }
        else
          {
            give_next(b, 1);
          }

        return true;

      case 1:
        if (!away(b))
          {
            return false;
          }

        assert_false(has(b, b->identity, 32));
        assert_false(has(b, key, sizeof(key)));
        if (b->calls[KEYS] > 0)
          {
            assert_false(has(b, b->keys.key.bytes, b->keys.key.size));
          }

        assert_int_equal(b->calls[REPORT], b->gone_at == REPORT);
        assert_non_null(strstr(b->told, "stop"));
        layer_serve(b);
        b->log[0] = '\0';
        return true;

      default:
        if (b->mc.orders != 2)
          {
            return false;
          }

        assert_true(said(b->log, "attach own channels nodes orders "));
        assert_int_equal(b->calls[REPORT], b->gone_at == REPORT);
        return true;
    }
}

static void test_mc_gone_tasks(void **state)
{
  static const uint8_t make[] =
  {
    KEYS, OWN, REPORT
  };

  static const uint8_t add[] =
  {
    KNOWN_CHANNELS, KEYS, CHANNELS, REPORT
  };

  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];
  int i;

  bench_identity(b, pub);
  bench_channel(b, NULL);
  bench_nodes(b, 0, 3);
  for (i = 0; i < 14; i++)
    {
      b->gone_make = i < 6;
      b->gone_at   = i < 6 ? make[i / 2] : add[(i - 6) / 2];
      b->gone_how  = i % 2 == 0 ? GOES : GOES_AFTER;
      bench_go(b, goes_tasks, 2);
    }
}

/****************************************************************************
 * Name: test_mc_reports
 *
 * Description:
 *   Reports go one after another, each until the layer has answered it.
 *
 ****************************************************************************/

static bool reports(FAR struct bench_s *b)
{
  pnut_mesh_provider_report_request_t report;
  int i;

  memset(&report, 0, sizeof(report));
  switch (b->step)
    {
      case 0:
        assert_int_equal(mc_report(&b->mc, &report), -ENOTCONN);
        layer_serve(b);
        return true;

      case 1:
        if (b->mc.orders != 2)
          {
            return false;
          }

        b->log[0] = '\0';
        next(b, REPORT, SAYS_NOTHING, 1, 0);
        for (i = 0; i < MC_REPORTS; i++)
          {
            report.order = 1 + i;
            assert_int_equal(mc_report(&b->mc, &report), 0);
          }

        assert_int_equal(mc_report(&b->mc, &report), -ENOSPC);
        return true;

      case 2:
        if (b->calls[REPORT] < 2)
          {
            return false;
          }

        assert_true(apart(b, REPORT, 11));
        return true;

      default:
        if (b->calls[REPORT] < MC_REPORTS + 1 || !waited(b, 2))
          {
            return false;
          }

        assert_int_equal(b->calls[REPORT], MC_REPORTS + 1);
        assert_int_equal(b->reports[0].order, 1);
        for (i = 1; i <= MC_REPORTS; i++)
          {
            assert_int_equal(b->reports[i].order, i);
          }

        return true;
    }
}

static void test_mc_reports(void **state)
{
  FAR struct bench_s *b = *state;

  b->layer_late = true;
  b->eager      = true;
  bench_go(b, reports, 3);
}

/* The old node is being told of as the layer keeps the new one: the report
 * waits until the new one is
 */

static bool replaces_told(FAR struct bench_s *b)
{
  char id[65];

  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        b->log[0] = '\0';
        next(b, OWN, SAYS_NOTHING, 1, 0);
        mc_own_node(&b->mc);
        gives_make(b, 7);
        return true;

      case 1:
        if (strstr(b->told, "renewed") == NULL)
          {
            return false;
          }

        pnut_mesh_provider_own_node_reply(&b->layer, &b->held,
                                          PNUT_STATUS_OK, NULL);
        return true;

      default:
        if (b->calls[REPORT] == 0)
          {
            return false;
          }

        assert_true(reported(b, 1, 7, RESULT(DONE), REASON(NONE)));
        assert_true(said(b->log, "own keys own report "));
        digits(b->mc.pub, sizeof(b->mc.pub), id);
        assert_string_equal(b->own.id, id);
        return true;
    }
}

static void test_mc_replaced_told(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  bench_go(b, replaces_told, 2);
}

/* The layer does not take the new node: it is in use all the same, so the
 * order is done, and the node is told of again until the layer takes it
 */

static bool replaces_untold(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        b->log[0] = '\0';
        next(b, OWN, REFUSES, 3, LAYER(INVALID));
        gives_make(b, 7);
        return true;

      case 1:
        if (b->calls[REPORT] == 0)
          {
            return false;
          }

        assert_true(b->how[OWN].times > 0);
        assert_true(reported(b, 1, 7, RESULT(DONE), REASON(NONE)));
        assert_memory_equal(b->mc.secret, b->keys.key.bytes, 64);
        return true;

      default:
        if (!b->mc.learnt)
          {
            return false;
          }

        assert_int_equal(b->calls[OWN], 4);
        assert_int_equal(b->calls[REPORT], 1);
        return true;
    }
}

static void test_mc_replaced_untold(void **state)
{
  FAR struct bench_s *b = *state;

  bench_go(b, replaces_untold, 2);
}

/****************************************************************************
 * Name: test_mc_replaced_sent
 *
 * Description:
 *   Of the texts that wait for the radio as a new identity is made, those
 *   ordered before the layer kept it are never sent, and those after are.
 *
 ****************************************************************************/

static bool replaced_sent(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        gives_run(b, true);
        gives_text(b, 1);
        gives_make(b, 7);
        return true;

      case 1:                     /* Keys came, and is not answered yet */
        if (b->calls[KEYS] == 0)
          {
            return false;
          }

        gives_text(b, 2);
        return true;

      case 2:
        if (b->calls[REPORT] == 0)
          {
            return false;
          }

        gives_text(b, 3);
        gives_text(b, 4);
        radio_serve(b);
        return true;

      default:
        if (b->calls[SEND] < 2 || !waited(b, 5))
          {
            return false;
          }

        assert_int_equal(b->calls[SEND], 2);
        assert_true(said(b->sendings, "text_3 text_4 "));
        return true;
    }
}

static void test_mc_replaced_sent(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  b->eager      = true;
  b->sends      = true;
  b->radio_late = true;
  bench_go(b, replaced_sent, 3);
}

/****************************************************************************
 * Name: test_mc_radio
 *
 * Description:
 *   Ordered to run, it opens the radio with the owner's settings, and what
 *   is heard comes through, more than Radio may push at once.  Ordered to
 *   stop, it gives the radio back, and its connection.  And once more.
 *
 ****************************************************************************/

static bool runs(FAR struct bench_s *b)
{
  pnut_radio_packet_t packet;

  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        assert_int_equal(b->calls[OPEN], 0);
        assert_null(b->mc.radio.client);
        gives_run(b, true);
        gives_run(b, true);
        return true;

      case 1:
        if (b->mc.radio_state != MC_RADIO_ON)
          {
            return false;
          }

        assert_true(said(b->told, "run on "));
        assert_string_equal(b->open.radio, "lora");
        assert_true(b->open.has_lora);
        assert_int_equal(b->open.listen,
                         PNUT_RADIO_LISTEN_RADIO_LISTEN_ALWAYS);
        assert_int_equal(b->open.lora.frequency_hz, 869618000);
        assert_int_equal(b->open.lora.bandwidth_hz, 62500);
        assert_int_equal(b->open.lora.spreading_factor, 8);
        assert_int_equal(b->open.lora.coding_rate, 6);
        assert_int_equal(b->open.lora.power_dbm, 10);
        assert_int_equal(b->open.lora.sync_word, 0x12);
        assert_int_equal(b->open.lora.preamble, 32);
        assert_true(b->open.lora.crc);
        assert_string_equal(b->mc.preset->name, "eu-narrow");
        return true;

      case 2:
        if (b->nheard < 40)
          {
            memset(&packet, 0, sizeof(packet));
            packet.data.size     = 2;
            packet.data.bytes[0] = b->nheard;
            packet.rssi_dbm      = -90;
            if (pnut_radio_open_push(&b->radio, &b->stream, &packet) == 0)
              {
                b->nheard++;
              }

            return false;
          }

        if (b->heard.data.bytes[0] != 39)
          {
            return false;
          }

        assert_int_equal(b->heard.rssi_dbm, -90);
        assert_int_equal(strlen(b->told), 40 * strlen("heard "));
        b->told[0] = '\0';
        gives_make(b, 7);
        return true;

      case 3:                     /* A new identity leaves the radio on */
        if (b->calls[REPORT] == 0)
          {
            return false;
          }

        assert_true(said(b->told, "renewed "));
        assert_int_equal(b->mc.radio_state, MC_RADIO_ON);
        assert_int_equal(b->calls[OPEN], 1);
        gives_run(b, false);
        return true;

      case 4:
        if (b->closed == 0)
          {
            return false;
          }

        assert_true(said(b->told, "stop off "));
        assert_int_equal(b->mc.radio_state, MC_RADIO_REST);
        assert_null(b->mc.radio.client);
        assert_int_equal(b->mc.orders, 2);
        assert_true(b->mc.identity);
        gives_run(b, true);
        return true;

      default:
        if (b->mc.radio_state != MC_RADIO_ON)
          {
            return false;
          }

        assert_int_equal(b->calls[OPEN], 2);
        assert_true(said(b->told, "run on "));
        return true;
    }
}

static void test_mc_radio(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  b->values.coding_rate = 6;
  b->values.power       = 10;
  bench_go(b, runs, 5);
}

/****************************************************************************
 * Name: test_mc_radio_early
 *
 * Description:
 *   The order to run comes as the first keys are made: the radio waits until
 *   the channels and the nodes are read, and for the settings, which nothing
 *   else waits for.
 *
 ****************************************************************************/

static bool runs_early(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        gives_run(b, true);
        gives_make(b, 7);
        next(b, KNOWN_NODES, SAYS_NOTHING, 1, 0);
        return true;

      case 1:
        if (!b->mc.learnt || !waited(b, 15))
          {
            assert_null(b->mc.radio.client);
            return false;
          }

        settings_serve(b);
        return true;

      default:
        if (b->calls[OPEN] == 0)
          {
            return false;
          }

        assert_int_equal(b->open.lora.power_dbm, 10);
        return true;
    }
}

static void test_mc_radio_early(void **state)
{
  FAR struct bench_s *b = *state;

  b->values.power  = 10;
  b->settings_late = true;
  bench_go(b, runs_early, 2);
}

/****************************************************************************
 * Name: test_mc_radio_refused
 *
 * Description:
 *   The radio not opened: again when Radio says; when another has it, a
 *   little later each time, and as soon as Radio's topic says something;
 *   when it failed, half a minute later, or once the settings change.
 *
 ****************************************************************************/

static bool radio_refused(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        next(b, OPEN, REFUSES, 1, RADIO(NOT_YET));
        b->how[OPEN].wait_s = 3;
        gives_run(b, true);
        return true;

      case 1:
        if (b->calls[OPEN] < 1)
          {
            return false;
          }

        next(b, OPEN, REFUSES, 5, RADIO(BUSY));
        return true;

      case 2:                     /* After 3 s, then 1, 2, 4 and 8 */
        if (b->calls[OPEN] < 6)
          {
            if (b->calls[OPEN] == 2)
              {
                assert_true(apart(b, OPEN, 3));
              }
            else if (b->calls[OPEN] > 2)
              {
                assert_true(apart(b, OPEN, 1 << (b->calls[OPEN] - 3)));
              }

            return false;
          }

        assert_true(apart(b, OPEN, 8));
        next(b, OPEN, REFUSES, 1, RADIO(OFF));
        radio_says(b, "EU868", false);
        return true;

      case 3:
        if (b->calls[OPEN] < 7)
          {
            assert_false(waited(b, 16));
            return false;
          }

        next(b, OPEN, REFUSES, 1, RADIO(FAILED));
        return true;

      case 4:                     /* Refused for a second alone */
        if (b->calls[OPEN] < 8)
          {
            assert_false(waited(b, 10));
            return false;
          }

        next(b, OPEN, REFUSES, 1, RADIO(CONFIG));
        radio_says(b, "EU868", true);
        return true;

      case 5:                     /* The topic says nothing to that */
        if (b->calls[OPEN] < 9)
          {
            return false;
          }

        assert_true(apart(b, OPEN, 30));
        strcpy(b->values.preset, "eu-old");
        settings_change(b);
        return true;

      default:
        if (b->mc.radio_state != MC_RADIO_ON)
          {
            assert_false(waited(b, 20));
            return false;
          }

        assert_int_equal(b->calls[OPEN], 10);
        assert_int_equal(b->open.lora.spreading_factor, 11);
        assert_int_equal(b->calls[CONFIGURE], 0);
        return true;
    }
}

static void test_mc_radio_refused(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  bench_go(b, radio_refused, 6);
}

/****************************************************************************
 * Name: test_mc_radio_ends
 *
 * Description:
 *   Radio ends the stream, or its program goes: the radio is off, is opened
 *   again, and what was ordered goes on.  Open again and again, it is not
 *   asked for more than once a second.
 *
 ****************************************************************************/

static bool radio_ends(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        gives_run(b, true);
        return true;

      case 1:
        if (b->mc.radio_state != MC_RADIO_ON)
          {
            return false;
          }

        pnut_stream_end(&b->stream, PNUT_STATUS_DENIED);
        return true;

      case 2:
        if (b->calls[OPEN] < 2 || b->mc.radio_state != MC_RADIO_ON)
          {
            return false;
          }

        assert_true(apart(b, OPEN, 1));
        assert_true(said(b->told, "run on off on "));
        pnut_stream_end(&b->stream, PNUT_STATUS_UNAVAILABLE);
        return true;

      case 3:
        if (b->calls[OPEN] < 3 || b->mc.radio_state != MC_RADIO_ON)
          {
            return false;
          }

        assert_true(apart(b, OPEN, 2));
        assert_true(said(b->told, "off on "));
        radio_go(b);
        return true;

      case 4:
        if (b->mc.radio_state == MC_RADIO_ON)
          {
            return false;
          }

        assert_true(said(b->told, "off "));
        radio_serve(b);
        return true;

      default:
        return b->mc.radio_state == MC_RADIO_ON && said(b->told, "on ");
    }
}

static void test_mc_radio_ends(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  bench_go(b, radio_ends, 5);
}

/****************************************************************************
 * Name: test_mc_tune
 *
 * Description:
 *   Another preset, while the radio is on: it is set up anew once the send
 *   under way has ended, off for that while.  Where it is refused, the radio
 *   goes on as it was, and is asked again later.  A setting that is not the
 *   radio's changes nothing there.
 *
 ****************************************************************************/

static bool tunes(FAR struct bench_s *b)
{
  static const uint8_t data[3] =
  {
    1, 2, 3
  };

  pnut_radio_send_reply_t out;

  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        gives_run(b, true);
        return true;

      case 1:
        if (b->mc.radio_state != MC_RADIO_ON)
          {
            return false;
          }

        b->told[0] = '\0';
        b->values.advert_hours = 24;
        settings_change(b);
        return true;

      case 2:
        if (!waited(b, 5))
          {
            return false;
          }

        assert_true(said(b->told, "settings "));
        assert_int_equal(b->mc.settings.values.advert_hours, 24);
        assert_int_equal(b->calls[CONFIGURE], 0);
        next(b, SEND, SAYS_NOTHING, 1, 0);
        assert_int_equal(mc_send(&b->mc, data, 3, false), 0);
        strcpy(b->values.preset, "czechia");
        settings_change(b);
        return true;

      case 3:
        if (!waited(b, 5))
          {
            return false;
          }

        assert_int_equal(b->calls[CONFIGURE], 0);
        assert_string_equal(b->mc.preset->name, "eu-narrow");
        out.air_us = 1;
        pnut_radio_send_reply(&b->radio, &b->held, PNUT_STATUS_OK, &out);
        return true;

      case 4:
        if (b->calls[CONFIGURE] == 0 || b->mc.tuning)
          {
            return false;
          }

        assert_true(said(b->told, "settings off answer on "));
        assert_string_equal(b->mc.preset->name, "czechia");
        assert_string_equal(b->configure.radio, "lora");
        assert_true(b->configure.has_lora);
        assert_int_equal(b->configure.lora.frequency_hz, 869432000);
        assert_int_equal(b->configure.lora.spreading_factor, 7);
        next(b, CONFIGURE, REFUSES, 1, RADIO(FAILED));
        b->values.power = 20;
        settings_change(b);
        return true;

      case 5:
        if (b->calls[CONFIGURE] < 2 || b->mc.tuning)
          {
            return false;
          }

        assert_true(said(b->told, "settings off on "));
        assert_int_equal(b->mc.radio_state, MC_RADIO_ON);
        return true;

      case 6:
        if (b->calls[CONFIGURE] < 3 || b->mc.tuning)
          {
            return false;
          }

        assert_true(apart(b, CONFIGURE, 30));
        assert_true(said(b->told, "off on "));
        assert_int_equal(b->configure.lora.power_dbm, 20);
        assert_int_equal(b->calls[OPEN], 1);
        next(b, CONFIGURE, REFUSES, 1, RADIO(NOT_OPEN));
        b->values.power = 21;
        settings_change(b);
        return true;

      case 7:
        if (b->calls[OPEN] < 2 || b->mc.radio_state != MC_RADIO_ON)
          {
            return false;
          }

        assert_true(said(b->told, "settings off on "));
        assert_int_equal(b->open.lora.power_dbm, 21);
        return true;
    }

  return false;
}

static void test_mc_tune(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  bench_go(b, tunes, 7);
}

/* Changed while Open is under way, and again while Configure is */

static bool tunes_late(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        next(b, OPEN, SAYS_NOTHING, 1, 0);
        gives_run(b, true);
        return true;

      case 1:
        if (b->calls[OPEN] == 0)
          {
            return false;
          }

        b->values.power = 20;
        settings_change(b);
        return true;

      case 2:
        if (!waited(b, 2))
          {
            return false;
          }

        next(b, CONFIGURE, SAYS_NOTHING, 1, 0);
        memset(&b->stream, 0, sizeof(b->stream));
        assert_int_equal(pnut_radio_open_accept(&b->radio, &b->held,
                                                &b->stream, NULL,
                                                radio_closed, b), 0);
        return true;

      case 3:
        if (b->calls[CONFIGURE] == 0)
          {
            return false;
          }

        assert_int_equal(b->configure.lora.power_dbm, 20);
        assert_int_equal(mc_send(&b->mc, b->identity, 3, false), -EAGAIN);
        b->values.power = 22;
        settings_change(b);
        return true;

      case 4:
        if (!waited(b, 2))
          {
            return false;
          }

        assert_int_equal(b->calls[CONFIGURE], 1);
        pnut_radio_configure_reply(&b->radio, &b->held, PNUT_STATUS_OK,
                                   NULL);
        return true;

      default:
        if (b->calls[CONFIGURE] < 2 || b->mc.tuning)
          {
            return false;
          }

        assert_int_equal(b->configure.lora.power_dbm, 22);
        assert_int_equal(b->calls[OPEN], 1);
        return true;
    }
}

static void test_mc_tune_late(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  bench_go(b, tunes_late, 5);
}

/* The log has a refusal of the settings once, however often they are given,
 * until they are other ones
 */

static bool tunes_refused(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        gives_run(b, true);
        return true;

      case 1:
        if (b->mc.radio_state != MC_RADIO_ON)
          {
            return false;
          }

        next(b, CONFIGURE, REFUSES, 5, RADIO(CONFIG));
        b->values.power = 20;
        settings_change(b);
        return true;

      case 2:
        if (b->calls[CONFIGURE] < 3 || b->mc.tuning)
          {
            return false;
          }

        b->values.power = 21;
        settings_change(b);
        return true;

      default:
        return b->calls[CONFIGURE] == 6 && !b->mc.tuning;
    }
}

static void test_mc_tune_refused(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  b->second = SECOND / 4;         /* Two minutes */
  log_begin();
  bench_go(b, tunes_refused, 3);
  assert_int_equal(log_end("does not take the settings"), 2);
}

/* Radio says nothing to the new settings: nobody knows which it has, so it
 * is opened anew with them, and nothing is sent until it is.  And so the
 * next time, which the log has as well.
 */

static bool tunes_silent(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        gives_run(b, true);
        return true;

      case 1:
        if (b->mc.radio_state != MC_RADIO_ON)
          {
            return false;
          }

        b->told[0] = '\0';
        next(b, CONFIGURE, SAYS_NOTHING, 1, 0);
        strcpy(b->values.preset, "czechia");
        settings_change(b);
        return true;

      case 2:
        if (b->calls[OPEN] < 2 || b->mc.radio_state != MC_RADIO_ON)
          {
            return false;
          }

        assert_true(waited(b, 10));
        assert_true(said(b->told, "settings off on "));
        assert_int_equal(b->calls[CONFIGURE], 1);
        assert_int_equal(b->closed, 1);
        assert_int_equal(b->open.lora.frequency_hz, 869432000);
        assert_string_equal(b->mc.preset->name, "czechia");
        next(b, CONFIGURE, SAYS_NOTHING, 1, 0);
        b->values.power = 20;
        settings_change(b);
        return true;

      default:
        if (b->calls[OPEN] < 3 || b->mc.radio_state != MC_RADIO_ON)
          {
            return false;
          }

        assert_int_equal(b->closed, 2);
        assert_int_equal(b->open.lora.power_dbm, 20);
        return true;
    }
}

static void test_mc_tune_silent(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  log_begin();
  bench_go(b, tunes_silent, 3);
  assert_int_equal(log_end("Radio says nothing"), 2);
}

/****************************************************************************
 * Name: test_mc_send
 *
 * Description:
 *   A packet at a time, and what Radio says to it, or does not say.  A
 *   refusal for a radio that is not open has it opened again.
 *
 ****************************************************************************/

static bool answered(FAR struct bench_s *b)
{
  if (strstr(b->told, "answer ") == NULL)
    {
      return false;
    }

  b->told[0] = '\0';
  return true;
}

static bool sends(FAR struct bench_s *b)
{
  static const uint8_t data[256] =
  {
    1, 2, 3
  };

  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        assert_int_equal(mc_send(&b->mc, data, 3, false), -EAGAIN);
        gives_run(b, true);
        return true;

      case 1:
        if (b->mc.radio_state != MC_RADIO_ON)
          {
            return false;
          }

        assert_int_equal(mc_send(&b->mc, data, 0, false), -EINVAL);
        assert_int_equal(mc_send(&b->mc, data, 256, false), -EINVAL);
        assert_int_equal(mc_send(&b->mc, data, 255, true), 0);
        assert_int_equal(mc_send(&b->mc, data, 3, false), -EAGAIN);
        return true;

      case 2:
        if (!answered(b))
          {
            return false;
          }

        assert_int_equal(b->result, RADIO(NONE));
        assert_int_equal(b->air_us, 255000);
        assert_int_equal(b->wait_s, 0);
        assert_string_equal(b->sent.radio, "lora");
        assert_true(b->sent.spare);
        assert_int_equal(b->sent.data.size, 255);
        assert_memory_equal(b->sent.data.bytes, data, 255);
        next(b, SEND, REFUSES, 1, RADIO(AIR_TIME));
        b->how[SEND].wait_s = 77;
        assert_int_equal(mc_send(&b->mc, data, 3, false), 0);
        return true;

      case 3:
        if (!answered(b))
          {
            return false;
          }

        assert_false(b->sent.spare);
        assert_int_equal(b->result, RADIO(AIR_TIME));
        assert_int_equal(b->wait_s, 77);
        next(b, SEND, SAYS_NOTHING, 1, 0);
        assert_int_equal(mc_send(&b->mc, data, 3, false), 0);
        return true;

      case 4:
        if (!answered(b))
          {
            return false;
          }

        assert_true(waited(b, 13));
        assert_int_equal(b->result, MC_QUEUE_NO_ANSWER);
        next(b, SEND, REFUSES, 1, RADIO(NOT_OPEN));
        assert_int_equal(mc_send(&b->mc, data, 3, false), 0);
        return true;

      case 5:
        if (b->calls[OPEN] < 2 || b->mc.radio_state != MC_RADIO_ON)
          {
            return false;
          }

        assert_int_equal(b->result, RADIO(NOT_OPEN));
        assert_true(said(b->told, "off answer on "));
        next(b, SEND, GOES, 1, 0);
        assert_int_equal(mc_send(&b->mc, data, 3, false), 0);
        b->result = 0;
        return true;

      case 6:
        if (b->radio_up || b->mc.radio_state == MC_RADIO_ON)
          {
            return false;
          }

        assert_non_null(strstr(b->told, "answer"));
        assert_non_null(strstr(b->told, "off"));
        assert_int_equal(b->result, MC_QUEUE_NO_ANSWER);
        radio_serve(b);
        b->told[0] = '\0';
        return true;

      case 7:
        if (b->mc.radio_state != MC_RADIO_ON)
          {
            return false;
          }

        /* Ordered to stop with a packet on its way: what it was is dropped
         * before its answer comes, or it would be reported
         */

        b->told[0] = '\0';
        b->result  = 0;
        next(b, SEND, SAYS_NOTHING, 1, 0);
        assert_int_equal(mc_send(&b->mc, data, 3, false), 0);
        gives_run(b, false);
        return true;

      default:
        if (b->mc.radio_state != MC_RADIO_REST)
          {
            return false;
          }

        assert_true(said(b->told, "stop off answer "));
        assert_int_equal(b->result, MC_QUEUE_NO_ANSWER);
        return true;
    }
}

static void test_mc_send(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  bench_go(b, sends, 8);
}

/****************************************************************************
 * Name: test_mc_gone_on
 *
 * Description:
 *   The layer goes while the radio is on: the radio is given back, and
 *   opened again only once the layer is back and orders it.
 *
 ****************************************************************************/

static bool goes_on(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        gives_run(b, true);
        return true;

      case 1:
        if (b->mc.radio_state != MC_RADIO_ON)
          {
            return false;
          }

        b->told[0] = '\0';
        layer_go(b);
        return true;

      case 2:
        if (b->closed == 0)
          {
            return false;
          }

        assert_true(said(b->told, "stop off "));
        assert_null(b->mc.radio.client);
        assert_false(has(b, b->identity, 32));
        layer_serve(b);
        return true;

      default:
        if (b->mc.orders != 2 || !waited(b, 10))
          {
            return false;
          }

        assert_int_equal(b->calls[OPEN], 1);
        return true;
    }
}

static void test_mc_gone_on(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  bench_go(b, goes_on, 3);
}

/****************************************************************************
 * Name: test_mc_orders
 *
 * Description:
 *   The orders that are for what is heard and sent, more of them than the
 *   layer may push at once, with texts under way; and one that a newer layer
 *   may have.
 *
 ****************************************************************************/

static bool orders(FAR struct bench_s *b)
{
  pnut_mesh_provider_order_t o;
  int i;

  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        gives_run(b, true);
        gives_text(b, 1);
        o = order(PNUT_MESH_PROVIDER_ORDER_GIVE_UP_TAG);
        o.kind.give_up.order = 1;
        gives(b, &o);
        o = order(PNUT_MESH_PROVIDER_ORDER_STORED_TAG);
        strcpy(o.kind.stored.key, "d:made-up");
        o.kind.stored.kept = true;
        gives(b, &o);
        o = order(PNUT_MESH_PROVIDER_ORDER_ADVERTISE_TAG);
        o.kind.advertise.order      = 2;
        o.kind.advertise.neighbours = true;
        gives(b, &o);
        o = order(0);
        gives(b, &o);
        return true;

      case 1:
        if (strstr(b->told, "advertise") == NULL || !waited(b, 2))
          {
            return false;
          }

        assert_string_equal(b->text.peer, "ch:0123456789abcdef");
        assert_true(b->text.group);
        assert_string_equal(b->text.text, "made up");
        for (i = 0; i < 4; i++)
          {
            gives_text(b, 10 + i);
          }

        b->told[0] = '\0';
        return true;

      default:
        if (b->nheard < 60)
          {
            o = order(PNUT_MESH_PROVIDER_ORDER_STORED_TAG);
            strcpy(o.kind.stored.key, "k");
            b->nheard += pnut_mesh_provider_orders_push(&b->layer,
                                                        &b->orders, &o) ==
                         0;
            return false;
          }

        return strlen(b->told) == 4 * strlen("text-10 ") +
                                  60 * strlen("stored-k-0 ");
    }
}

static void test_mc_orders(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  b->radio_late = true;
  bench_go(b, orders, 2);
}

/* Without anything that sends, whoever ordered is not left waiting */

static bool orders_none(FAR struct bench_s *b)
{
  pnut_mesh_provider_order_t o;

  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        gives_run(b, true);
        gives_text(b, 1);
        o = order(PNUT_MESH_PROVIDER_ORDER_ADVERTISE_TAG);
        o.kind.advertise.order = 2;
        gives(b, &o);
        return true;

      default:
        if (b->calls[REPORT] < 2)
          {
            return false;
          }

        assert_int_equal(b->reports[0].order, 1);
        assert_int_equal(b->reports[0].result, RESULT(FAILED));
        assert_int_equal(b->reports[0].reason, REASON(RADIO));
        assert_true(reported(b, 2, 2, RESULT(FAILED), REASON(RADIO)));
        return true;
    }
}

static void test_mc_orders_none(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  memset(&b->ops, 0, sizeof(b->ops));
  bench_go(b, orders_none, 1);
}

/****************************************************************************
 * Name: test_mc_topics
 *
 * Description:
 *   Whether a send is allowed, and whether the clock's time is one to tell
 *   others.
 *
 ****************************************************************************/

static bool topics(FAR struct bench_s *b)
{
  static const uint8_t sources[] =
  {
    SOURCE(NONE), SOURCE(SAVED), SOURCE(OWNER), SOURCE(NETWORK),
    SOURCE(NTP), SOURCE(GNSS)
  };

  if (b->step == 0)
    {
      assert_false(b->mc.allowed);
      assert_false(b->mc.clock);
      radio_says(b, "", false);
      return true;
    }

  if (b->told[0] == '\0')
    {
      return false;
    }

  if (b->step == 1)
    {
      assert_true(said(b->told, "forbidden "));
      radio_says(b, "EU868", false);
    }
  else if (b->step == 2)
    {
      assert_true(said(b->told, "allowed "));
      assert_true(b->mc.allowed);
      radio_says(b, "EU868", true);
    }
  else if (b->step == 3)
    {
      assert_true(said(b->told, "forbidden "));
      assert_false(b->mc.allowed);
    }
  else
    {
      assert_true(said(b->told, b->step < 6 ? "no-clock " : "clock "));
      assert_int_equal(b->mc.clock, b->step >= 6);
    }

  if (b->step >= 3 && b->step < 9)
    {
      time_says(b, sources[b->step - 3]);
    }

  return true;
}

static void test_mc_topics(void **state)
{
  FAR struct bench_s *b = *state;

  b->settings_late = true;
  bench_go(b, topics, 9);
}

/****************************************************************************
 * Name: test_mc_tells
 *
 * Description:
 *   A node heard, and a text that came, to the layer: whether it took the
 *   text is told, by its number.  No more than two of a kind at a time.
 *
 ****************************************************************************/

static bool tells(FAR struct bench_s *b)
{
  static pnut_mesh_provider_received_request_t text;
  static pnut_mesh_provider_heard_request_t node;

  strcpy(node.id, "made up");
  strcpy(text.key, "d:made-up");
  switch (b->step)
    {
      case 0:
        assert_int_equal(mc_heard(&b->mc, &node), -ENOTCONN);
        assert_int_equal(mc_received(&b->mc, &text, 1), -ENOTCONN);
        layer_serve(b);
        return true;

      case 1:
        if (b->mc.orders != 2)
          {
            return false;
          }

        b->log[0] = '\0';
        assert_int_equal(mc_heard(&b->mc, &node), 0);
        assert_int_equal(mc_received(&b->mc, &text, 1), 0);
        assert_string_equal(b->told, "");
        return true;

      case 2:
        if (b->told[0] == '\0')
          {
            return false;
          }

        assert_true(said(b->told, "received-1-1 "));
        assert_true(said(b->log, "heard received "));
        assert_string_equal(b->node.id, "made up");
        assert_string_equal(b->came.key, "d:made-up");
        next(b, RECEIVED, REFUSES, 1, LAYER(FULL));
        assert_int_equal(mc_received(&b->mc, &text, 2), 0);
        return true;

      case 3:
        if (b->told[0] == '\0')
          {
            return false;
          }

        assert_true(said(b->told, "received-2-0 "));
        next(b, RECEIVED, SAYS_NOTHING, 2, 0);
        next(b, HEARD, SAYS_NOTHING, 2, 0);
        assert_int_equal(mc_heard(&b->mc, &node), 0);
        assert_int_equal(mc_heard(&b->mc, &node), 0);
        assert_int_equal(mc_heard(&b->mc, &node), -EBUSY);
        assert_int_equal(mc_received(&b->mc, &text, 3), 0);
        assert_int_equal(mc_received(&b->mc, &text, 4), 0);
        assert_int_equal(mc_received(&b->mc, &text, 5), -EBUSY);

        /* All that and the orders leave room for the rest */

        mc_own_node(&b->mc);
        gives_add(b, 9);
        return true;

      case 4:
        if (b->calls[REPORT] == 0)
          {
            return false;
          }

        assert_false(waited(b, 10));
        assert_int_equal(b->calls[OWN], 2);
        return true;

      case 5:                     /* No answer is none, in the end */
        if (strlen(b->told) < 2 * strlen("received-3-0 "))
          {
            return false;
          }

        assert_true(said(b->told, "received-3-0 received-4-0 "));
        assert_int_equal(mc_heard(&b->mc, &node), 0);
        next(b, RECEIVED, SAYS_NOTHING, 1, 0);
        assert_int_equal(mc_received(&b->mc, &text, 6), 0);
        return true;

      case 6:
        if (b->calls[RECEIVED] < 5)
          {
            return false;
          }

        layer_go(b);
        return true;

      default:
        if (b->mc.state != MC_AWAY)
          {
            return false;
          }

        assert_true(said(b->told, "stop "));
        assert_false(b->mc.received[0].used);
        return true;
    }
}

static void test_mc_tells(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  b->layer_late = true;
  bench_go(b, tells, 7);
}

/* The layer's answer to a text that came before the order to stop, or
 * before a new identity, is told to nobody: its number may be another's by
 * then
 */

static bool tells_late(FAR struct bench_s *b)
{
  static pnut_mesh_provider_received_request_t text;

  strcpy(text.key, "d:made-up");
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        next(b, RECEIVED, SAYS_NOTHING, MC_RECEIVED, 0);
        assert_int_equal(mc_received(&b->mc, &text, 1), 0);
        assert_int_equal(mc_received(&b->mc, &text, 2), 0);
        return true;

      case 1:
        if (b->calls[RECEIVED] < 2)
          {
            return false;
          }

        b->told[0] = '\0';
        if (b->gone_make)
          {
            gives_make(b, 7);
          }
        else
          {
            gives_run(b, false);
          }

        return true;

      case 2:                     /* The second has its answer, late */
        if (b->told[0] == '\0' ||
            (b->gone_make && b->calls[REPORT] == 0))
          {
            return false;
          }

        assert_true(said(b->told, b->gone_make ? "renewed " : "stop "));
        pnut_mesh_provider_received_reply(&b->layer, &b->held,
                                          PNUT_STATUS_OK, NULL);
        return true;

      case 3:                     /* ... and the first none */
        if (b->mc.received[0].used || b->mc.received[1].used)
          {
            return false;
          }

        assert_true(said(b->told, ""));
        assert_int_equal(mc_received(&b->mc, &text, 2), 0);
        return true;

      default:
        if (b->told[0] == '\0')
          {
            return false;
          }

        assert_true(said(b->told, "received-2-1 "));
        return true;
    }
}

static void test_mc_tells_late(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  bench_go(b, tells_late, 4);
  b->gone_make = true;
  bench_go(b, tells_late, 4);
}

/****************************************************************************
 * Name: test_mc_own_node
 *
 * Description:
 *   The owner's node told again, with the times as they are now, and the
 *   nodes read again; several wishes at once are one call, or two.
 *
 ****************************************************************************/

static bool owns(FAR struct bench_s *b)
{
  int i;

  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        for (i = 1; i <= 5; i++)
          {
            b->mc.text_last   = 1700000000 + i;
            b->mc.advert_mesh = 1700000010 + i;
            mc_own_node(&b->mc);
          }

        mc_know(&b->mc);
        return true;

      default:
        if (!waited(b, 5))
          {
            return false;
          }

        assert_int_equal(b->calls[OWN], 3);
        assert_int_equal(b->own.text_last, 1700000005);
        assert_int_equal(b->own.advert_mesh, 1700000015);
        assert_int_equal(b->calls[KNOWN_NODES], 2);
        return true;
    }
}

static void test_mc_own_node(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  bench_go(b, owns, 1);
}

/* The layer goes before it took the times that were used last: none of them
 * goes back with what it gives then.  Later ones of its own are taken.
 */

static bool owns_later(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        assert_int_equal(b->mc.advert_last, 1700000101);
        assert_int_equal(b->mc.advert_mesh, 1700000102);
        assert_int_equal(b->mc.text_last, 1700000103);
        b->mc.advert_last = 1700000201;
        b->mc.advert_mesh = 1700000202;
        b->mc.text_last   = 1700000203;
        next(b, OWN, GOES, 1, 0);
        mc_own_node(&b->mc);
        return true;

      case 1:
      case 3:
        if (!away(b))
          {
            return false;
          }

        layer_serve(b);
        return true;

      case 2:
        if (b->mc.orders != 2)
          {
            return false;
          }

        assert_int_equal(b->mc.advert_last, 1700000201);
        assert_int_equal(b->mc.advert_mesh, 1700000202);
        assert_int_equal(b->mc.text_last, 1700000203);
        assert_int_equal(b->own.advert_last, 1700000201);
        assert_int_equal(b->own.advert_mesh, 1700000202);
        assert_int_equal(b->own.text_last, 1700000203);
        b->advert_last = 1700000301;
        b->advert_mesh = 1700000302;
        b->text_last   = 1700000303;
        layer_go(b);
        return true;

      default:
        if (b->mc.orders != 2)
          {
            return false;
          }

        assert_int_equal(b->mc.advert_last, 1700000301);
        assert_int_equal(b->mc.advert_mesh, 1700000302);
        assert_int_equal(b->mc.text_last, 1700000303);
        return true;
    }
}

static void test_mc_own_later(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  b->advert_last = 1700000101;
  b->advert_mesh = 1700000102;
  b->text_last   = 1700000103;
  bench_go(b, owns_later, 4);
}

/****************************************************************************
 * Name: test_mc_works
 *
 * Description:
 *   One work at a time: those a text waits for before the others, four of
 *   each waiting, and room for the owner's keys beside them.
 *
 ****************************************************************************/

static bool works(FAR struct bench_s *b)
{
  static const uint8_t large[MC_WORK_BODY + 1];
  int i;

  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        assert_int_equal(mc_work(&b->mc, true, work_run, work_done, large,
                                 sizeof(large)), -EINVAL);
        assert_int_equal(work(b, false, "a0"), 0);
        assert_int_equal(work(b, false, "a1"), 0);
        assert_int_equal(work(b, false, "a2"), 0);
        assert_int_equal(work(b, false, "a3"), 0);
        assert_int_equal(work(b, false, "a4"), 0);
        assert_int_equal(work(b, false, "a5"), -EBUSY);
        assert_int_equal(work(b, true, "t1"), 0);
        assert_int_equal(work(b, true, "t2"), 0);
        assert_int_equal(work(b, true, "t3"), 0);
        assert_int_equal(work(b, true, "t4"), 0);
        assert_int_equal(work(b, true, "t5"), -EBUSY);
        next(b, KEYS, REFUSES, 1, LAYER(STORE));
        gives_make(b, 7);
        return true;

      case 1:
        if (!waited(b, 5))
          {
            return false;
          }

        assert_true(said(b->told, ""));
        for (i = 0; i < 5; i++)   /* The keys need none */
          {
            sem_post(&b->gate);
          }

        return true;

      case 2:
        if (b->calls[REPORT] == 0 || !waited(b, 2))
          {
            return false;
          }

        assert_int_equal(b->calls[KEYS], 1);
        assert_true(said(b->told, "a0 t1 t2 t3 t4 "));
        for (i = 0; i < 4; i++)
          {
            sem_post(&b->gate);
          }

        return true;

      default:
        if (strlen(b->told) < 4 * strlen("a1 "))
          {
            return false;
          }

        assert_true(said(b->told, "a1 a2 a3 a4 "));
        assert_false(has(b, g_given, sizeof(g_given)));
        assert_false(has(b, g_made, sizeof(g_made)));
        return true;
    }
}

static bool no_works(FAR struct bench_s *b)
{
  if (b->mc.orders != 2)
    {
      return false;
    }

  assert_int_equal(work(b, true, "t1"), -ENOSYS);
  assert_int_equal(b->mc.works[0].count, 0);
  return true;
}

static void test_mc_works(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  b->no_worker = true;
  bench_go(b, no_works, 0);

  b->no_worker = false;
  bench_identity(b, pub);
  bench_go(b, works, 3);
}

/****************************************************************************
 * Name: test_mc_works_dropped
 *
 * Description:
 *   Works that wait and the one that runs are dropped with the order to
 *   stop, with the layer, and with a new identity; the one that runs is
 *   waited for, and nothing of it is kept.  Later ones are done.  The
 *   program ends with one running.
 *
 ****************************************************************************/

static bool works_dropped(FAR struct bench_s *b)
{
  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        b->told[0] = '\0';
        assert_int_equal(work(b, false, "a1"), 0);
        assert_int_equal(work(b, false, "a2"), 0);
        assert_int_equal(work(b, true, "t1"), 0);
        if (b->gone_make)
          {
            /* The key is made once the works before it are */

            gives_make(b, 7);
            sem_post(&b->gate);
            sem_post(&b->gate);
          }
        else if (b->gone_at == ORDERS)
          {
            layer_go(b);
          }
        else
          {
            gives_run(b, false);
          }

        return true;

      case 1:
        if (strstr(b->told, b->gone_make ? "renewed" : "stop") == NULL)
          {
            return false;
          }

        assert_true(said(b->told, b->gone_make ? "a1 t1 renewed " :
                                                 "stop "));
        assert_int_equal(b->mc.works[0].count, 0);
        assert_int_equal(b->mc.works[1].count, 0);
        assert_false(holds(b->mc.works, sizeof(b->mc.works), g_given,
                           sizeof(g_given)));
        assert_int_equal(work(b, true, "t2"), 0);
        sem_post(&b->gate);
        sem_post(&b->gate);
        return true;

      default:
        if (b->told[0] == '\0')
          {
            return false;
          }

        assert_true(said(b->told, "t2 "));
        assert_false(has(b, g_given, sizeof(g_given)));
        assert_false(has(b, g_made, sizeof(g_made)));
        assert_int_equal(work(b, true, "t3"), 0);
        sem_post(&b->gate);
        return true;
    }
}

static void test_mc_works_dropped(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];
  int i;

  bench_identity(b, pub);
  for (i = 0; i < 3; i++)
    {
      b->gone_make = i == 2;
      b->gone_at   = i == 1 ? ORDERS : CALLS;
      bench_go(b, works_dropped, 2);
      assert_false(holds(&b->mc, sizeof(b->mc), g_made, sizeof(g_made)));
    }
}

/****************************************************************************
 * Name: test_mc_leaves_nothing
 *
 * Description:
 *   What the owner's keys leave on the stacks they passed: nothing of the
 *   identity that Start has, of the random numbers a new one is made of, nor
 *   of the new one on its way to the layer.
 *
 ****************************************************************************/

/* What the layer answers to Attach, as the client has it done */

static void call_started(FAR struct bench_s *b)
{
  FAR struct pnut_mesh_provider_call_s *call = &b->mc.layer.calls[0];

  ((pnut_mesh_provider_attach_done_t)call->done)(&b->mc.layer,
                                                 PNUT_STATUS_OK, &b->start,
                                                 NULL, call->arg);
}

/* The keys' work, and what is done with it */

static void call_make(FAR struct bench_s *b)
{
  b->work.run(b->work.body.bytes);
}

static void call_made(FAR struct bench_s *b)
{
  b->work.done(&b->mc, b->work.body.bytes);
}

static void call_leave(FAR struct bench_s *b)
{
  volatile uint8_t copy[PNUT_ED25519_SEED];
  size_t i;

  for (i = 0; i < sizeof(copy); i++)
    {
      copy[i] = g_seeds[0][i];
    }
}

static bool starts(FAR struct bench_s *b)
{
  if (b->calls[ATTACH] == 0)
    {
      return false;
    }

  assert_true(b->mc.layer.calls[0].used);
  memcpy(b->start.identity.bytes, b->identity, b->identity_len);
  b->start.identity.size = b->identity_len;
  assert_false(left(b, call_started, b->identity, 32));
  assert_int_equal(b->mc.state, MC_CHECKING);
  return true;
}

static bool makes_clean(FAR struct bench_s *b)
{
  uint8_t pub[PNUT_ED25519_PUBLIC];
  uint8_t secret[PNUT_ED25519_SECRET];

  switch (b->step)
    {
      case 0:
        if (b->mc.orders != 2)
          {
            return false;
          }

        /* The worker is kept busy, so that the keys' work waits */

        assert_int_equal(work(b, true, "t1"), 0);
        gives_make(b, 7);
        return true;

      case 1:
        if (b->mc.works[0].count == 0)
          {
            return false;
          }

        b->work = b->mc.works[0].works[0];
        assert_true(b->work.own);
        assert_true(left(b, call_leave, g_seeds[0], sizeof(g_seeds[0])));
        assert_false(left(b, call_make, g_seeds[0], sizeof(g_seeds[0])));
        assert_int_equal(g_nseeds, 0);

        assert_int_equal(pnut_ed25519_keypair(g_seeds[0], pub, secret), 0);
        assert_true(holds(&b->work.body, sizeof(b->work.body), secret,
                          sizeof(secret)));
        assert_false(left(b, call_made, secret, 32));
        assert_memory_equal(b->mc.made, secret, sizeof(secret));
        sem_post(&b->gate);
        return true;
    }

  return false;
}

static void test_mc_leaves_nothing(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t pub[PNUT_ED25519_PUBLIC];

  bench_identity(b, pub);
  next(b, ATTACH, SAYS_NOTHING, 1, 0);
  bench_go(b, starts, 0);

  b->identity_len = 0;
  bench_seed(g_seeds[0]);
  g_nseeds = 1;
  bench_go(b, makes_clean, 1);
}

/* Built with the address sanitizer, a function keeps its own on the stack
 * here too, where what it leaves can be seen
 */

FAR const char *__asan_default_options(void)
{
  return "detect_stack_use_after_return=0";
}

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_mc_learns, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_named, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_refused, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_no_answer, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_asks_late, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_no_identity, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_bad_key, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_key_unseen, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_steps_fail, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_silent, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_chokes, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_page_fails, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_channels_odd, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_nodes_changed, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_orders_end, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_gone, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_first_keys, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_keys_stopped, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_no_random, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_keys_refused, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_replaced, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_add, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_add_refused, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_add_nameless, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_remove, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_tasks, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_task_early, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_attach_again, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_gone_ordered, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_gone_tasks, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_reports, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_replaced_told, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_replaced_untold, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_replaced_sent, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_radio, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_radio_early, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_radio_refused, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_radio_ends, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_tune, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_tune_late, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_tune_refused, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_tune_silent, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_send, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_gone_on, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_orders, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_orders_none, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_topics, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_tells, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_tells_late, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_own_node, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_own_later, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_works, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_works_dropped, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mc_leaves_nothing, bench_setup,
                                    bench_teardown),
  };

  return cmocka_run_group_tests(tests, NULL, NULL);
}
