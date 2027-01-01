/****************************************************************************
 * pnut-os/tests/unit/test_mesh_calls.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The interface Mesh (RFC 0039): its eight calls, asked of the whole layer
 * over its socket, by whom the programs' table lets.  The providers are the
 * test's own and do as each test says, down to dying at every step of a
 * channel added and of an identity made.  Settings, Service states and
 * Radio's topic are the test's too; there is no Messages and no Contacts,
 * which no call waits for.
 *
 * The last test puts the developer's command (src/commands/mesh.c) at one
 * end and the real provider (mc.c) at the other.
 *
 * The loop runs only while the test waits for it (mesh_turns.h).  Every id,
 * key, name and link here is made up.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

/* memmem() */

#ifndef _GNU_SOURCE
#  define _GNU_SOURCE
#endif

#include <nuttx/config.h>

#include <fcntl.h>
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
#include <unistd.h>
#include <sys/stat.h>

#include <cmocka.h>

#include <pnut/client.h>
#include <pnut/file.h>
#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/msg.h>
#include <pnut/node.h>
#include <pnut/timer.h>
#include <pnut/worker.h>

#include "pnut/radio.pnut.h"
#include "pnut/radio.topics.h"
#include "pnut/services.pnut.h"
#include "pnut/settings.pnut.h"
#include "pnut/settings.topics.h"
#include "pnut/time.topics.h"

#include "mc.h"
#include "mesh.h"
#include "mesh_calls.h"
#include "mesh_turns.h"
#include "programs.h"

/* The command itself: its loop at the test's sockets, and what it prints
 * kept
 */

static void typed_defaults(FAR struct pnut_loop_config_s *config);
static void typed_print(FAR FILE *file, FAR const char *fmt, ...)
  __attribute__((format(printf, 2, 3)));

#define main                    mesh_command
#define pnut_loop_defaults      typed_defaults
#define printf(...)             typed_print(stdout, __VA_ARGS__)
#define fprintf                 typed_print
#include "../../src/commands/mesh.c"
#undef main
#undef pnut_loop_defaults
#undef printf
#undef fprintf

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MC          PNUT_NODE_MESHCORE
#define MT          "org.pnut.mesh.mt"
#define NONESUCH    "org.example.none"
#define MC_ABOUT    "dd21daf1.about"

#define TAIL        "23456789abcdef0123456789abcdef" \
                    "fedcba9876543210fedcba9876543210"
#define ADA         "0a" TAIL
#define OWN         "7f" TAIL     /* The owner's, and the one after it */
#define OWN_NEW     "c4" TAIL

/* What is given for a channel; found in the layer's memory by these */

#define TYPED       "0011 2233 4455 6677 8899 aabb ccdd eeff"
#define LINK        "meshcore://channel/add?name=Club&secret=made-up"

/* What a provider reports, and why; what it is refused with; what a caller
 * is
 */

#define DONE        PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_DONE
#define NOT_DONE    PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_FAILED
#define WHY(name)   PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_##name
#define NO(name)    PNUT_MESH_PROVIDER_ERROR_CODE_##name
#define ERR(name)   PNUT_MESH_ERROR_CODE_##name

#define IS(name)    PNUT_MESH_INFO_STATE_##name
#define HAS(name)   PNUT_MESH_MY_NODE_IDENTITY_##name
#define KIND(name)  PNUT_MESH_CHANNEL_KIND_##name

#define OK_         PNUT_STATUS_OK
#define AWAY        PNUT_STATUS_UNAVAILABLE
#define LATE        PNUT_STATUS_TIMEOUT

/* The waits, in ms: short enough for a test */

#define TOPIC       30
#define RETRY       40
#define SOON        60
#define SECOND      10            /* Of the calls' limits, where they count */

#define RESTARTS    4
#define CALLS       256           /* Kept at once */
#define SAID_MAX    8192

/* Wait until something is so, the loop running meanwhile */

#define UNTIL(b, so)  TURNS_UNTIL(&(b)->turns, so, (b)->said)

/* What the providers were ordered since the last look */

#define SAID(b, text) \
  do \
    { \
      UNTIL(b, strlen((b)->said) >= strlen(text)); \
      assert_string_equal((b)->said, text); \
      (b)->said[0] = '\0'; \
    } \
  while (0)

/* A call answered well; or refused: the status, the code, the seconds to
 * wait
 */

#define WELL(b, call) \
  do \
    { \
      FAR struct call_s *c_ = (call); \
      UNTIL(b, c_->answers == 1); \
      assert_int_equal(c_->status, OK_); \
    } \
  while (0)

#define REFUSED(b, call, what, why, wait) \
  do \
    { \
      FAR struct call_s *c_ = (call); \
      UNTIL(b, c_->answers == 1); \
      assert_int_equal(c_->code, why); \
      assert_int_equal(c_->status, what); \
      assert_int_equal(c_->wait_s, wait); \
    } \
  while (0)

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct bench_s;

struct call_s                     /* A call to the layer with its answer */
{
  int answers;
  int status;
  uint32_t code;
  uint32_t wait_s;
  uint64_t asked;                 /* ms */
  uint64_t took;
  union
  {
    pnut_mesh_nodes_t nodes;
    pnut_mesh_node_t node;
    pnut_mesh_my_node_t mine;
    pnut_mesh_channels_t channels;
    pnut_mesh_channel_t channel;
  } out;
};

struct side_s                     /* A provider's connection */
{
  FAR struct bench_s *b;
  struct pnut_mesh_provider_client_s client;
  bool open;
  bool up;
  FAR const char *id;
  int answers;                    /* Of all calls but Orders */
  int status;
  uint32_t code;
  pnut_mesh_provider_known_channels_t channels;
  int64_t advert_mesh;            /* Start's */
  uint16_t stream;                /* Orders */
  bool ordered;                   /* ... are open */
};

struct bench_s
{
  struct turns_s turns;
  FAR struct pnut_loop_s *loop;
  char dir[64];
  char files[80];
  char said[4096];
  sem_t hold;                     /* The worker waits for it */
  int held;

  FAR struct mesh_s *mesh;
  FAR struct mesh_s *gone[RESTARTS];
  int ngone;
  struct mesh_config_s config;

  /* Who calls: two connections of one program, or of a command typed */

  struct pnut_mesh_client_s client;
  bool client_open;
  struct pnut_mesh_client_s other;
  bool other_open;
  FAR const char *caller;         /* NULL: no program at all */
  bool shell;
  struct call_s calls[CALLS];
  int ncalls;
  struct pnut_request_s replied[CALLS];   /* The requests answered last */
  int nreplied;
  int twice;                      /* Those answered more than once */

  struct programs_s programs;     /* The system's own table */
  struct pnut_services_server_s services;
  bool services_open;
  bool speechless;                /* It answers nobody */
  bool holds;                     /* It answers later: tells() */
  bool holding;                   /* It was asked this */
  struct pnut_request_s who;
  pnut_services_who_request_t about;
  int asked;                      /* Times, but for the providers */

  struct pnut_settings_server_s settings;
  bool settings_open;
  FAR struct pnut_publisher_s *change;
  uint32_t version;
  char choice[65];                /* radio.lora.app */
  char region[9];                 /* radio.region */
  char secret[65];                /* mesh.keys */

  FAR struct pnut_publisher_s *radio;
  FAR struct pnut_publisher_s *time;
  struct pnut_radio_server_s lora;    /* Where the real provider runs */
  struct pnut_stream_s heard;
  int sent;

  struct side_s a;                /* MeshCore's, and another's */
  struct side_s c;

  /* The command, typed: what it said, and its errors */

  FAR char *argv[8];
  int argc;
  int exit;
  volatile bool typed;            /* It ended */
  char out[SAID_MAX];
  char err[SAID_MAX];
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static FAR struct bench_s *g_b;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void pass(FAR struct bench_s *b, uint32_t ms)
{
  turns_pass(&b->turns, ms);
}

static void said(FAR struct bench_s *b, FAR const char *format, ...)
{
  size_t len = strlen(b->said);
  va_list ap;

  va_start(ap, format);
  vsnprintf(b->said + len, sizeof(b->said) - len, format, ap);
  va_end(ap);
}

/****************************************************************************
 * Name: __wrap_pnut_reply
 *
 * Description:
 *   The library's, watched on its way: a request answered twice is seen by
 *   nobody else, since its caller passes the second answer over.
 *
 ****************************************************************************/

int __real_pnut_reply(FAR const struct pnut_request_s *req, int status,
                      FAR const void *payload, uint16_t len);

int __wrap_pnut_reply(FAR const struct pnut_request_s *req, int status,
                      FAR const void *payload, uint16_t len)
{
  FAR struct bench_s *b = g_b;
  int i;

  if (req->iface == PNUT_MESH_IFACE)
    {
      for (i = 0; i < CALLS; i++)
        {
          b->twice += b->replied[i].from.conn == req->from.conn &&
                      b->replied[i].from.gen == req->from.gen &&
                      b->replied[i].seq == req->seq;
        }

      b->replied[b->nreplied++ % CALLS] = *req;
    }

  return __real_pnut_reply(req, status, payload, len);
}

/****************************************************************************
 * Name: set_*, choose, confirm, radio_says
 *
 * Description:
 *   Settings, as far as the layer uses it; the owner chooses a program for
 *   the LoRa radio, or confirms a region; and what Radio says: the region,
 *   airplane mode, who has the radio.
 *
 ****************************************************************************/

static void set_register(FAR struct pnut_settings_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_settings_register_request_t *in,
                         FAR void *arg)
{
  pnut_settings_register_schema_reply(server, req, PNUT_STATUS_OK, NULL);
}

static void set_list(FAR struct pnut_settings_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_settings_page_request_t *in,
                     FAR void *arg)
{
  static const pnut_settings_values_t none;

  pnut_settings_list_reply(server, req, PNUT_STATUS_OK, &none);
}

static void set_get(FAR struct pnut_settings_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_settings_get_request_t *in, FAR void *arg)
{
  FAR struct bench_s *b = arg;
  pnut_setting_value_t out;

  if (b->choice[0] == '\0')
    {
      pnut_settings_fail(server, req, PNUT_STATUS_NOTFOUND,
                         PNUT_SETTINGS_ERROR_CODE_UNKNOWN_OWNER, "nobody's");
      return;
    }

  memset(&out, 0, sizeof(out));
  out.which_value = PNUT_SETTING_VALUE_TEXT_TAG;
  strcpy(out.value.text, strcmp(in->key, "region") == 0 ? b->region :
                                                          b->choice);
  pnut_settings_get_reply(server, req, PNUT_STATUS_OK, &out);
}

static void set_get_secret(FAR struct pnut_settings_server_s *server,
                           FAR const struct pnut_request_s *req,
                           FAR const pnut_settings_get_request_t *in,
                           FAR void *arg)
{
  FAR struct bench_s *b = arg;
  pnut_settings_secret_t out;

  memset(&out, 0, sizeof(out));
  strcpy(out.value, b->secret);
  pnut_settings_get_secret_reply(server, req, PNUT_STATUS_OK, &out);
}

static void set_set_secret(FAR struct pnut_settings_server_s *server,
                           FAR const struct pnut_request_s *req,
                           FAR const pnut_settings_secret_request_t *in,
                           FAR void *arg)
{
  FAR struct bench_s *b = arg;

  strcpy(b->secret, in->value);
  pnut_settings_set_secret_reply(server, req, PNUT_STATUS_OK, NULL);
}

static const struct pnut_settings_handlers_s g_settings =
{
  .register_schema = set_register,
  .list            = set_list,
  .get             = set_get,
  .get_secret      = set_get_secret,
  .set_secret      = set_set_secret,
};

static void settings_comes(FAR struct bench_s *b)
{
  assert_int_equal(pnut_settings_serve(b->loop, "settings", 4, &g_settings,
                                       b, &b->settings), 0);
  b->settings_open = true;
}

static void settings_say(FAR struct bench_s *b, FAR const char *key)
{
  pnut_settings_change_t msg;

  memset(&msg, 0, sizeof(msg));
  strcpy(msg.owner, "radio");
  strcpy(msg.key, key);
  msg.version = ++b->version;
  assert_int_equal(pnut_settings_change_publish(b->change, &msg), 0);
}

static void choose(FAR struct bench_s *b, FAR const char *program)
{
  strcpy(b->choice, program);
  settings_say(b, "lora.app");
}

static void confirm(FAR struct bench_s *b, FAR const char *region)
{
  strcpy(b->region, region);
  settings_say(b, "region");
}

static void radio_says(FAR struct bench_s *b, FAR const char *region,
                       bool airplane, FAR const char *holder)
{
  pnut_radio_info_t msg;

  memset(&msg, 0, sizeof(msg));
  msg.radios_count = 1;
  strcpy(msg.radios[0].name, "lora0");
  msg.radios[0].open = holder[0] != '\0';
  strcpy(msg.radios[0].program, holder);
  strcpy(msg.region, region);
  msg.airplane = airplane;
  assert_int_equal(pnut_radio_info_publish(b->radio, &msg), 0);
}

/****************************************************************************
 * Name: states_who, services_comes
 *
 * Description:
 *   Service states, with the system's own table of programs: whoever calls
 *   is the program that the test says; but a provider that attaches is the
 *   one whose turn it is.
 *
 ****************************************************************************/

static void states_who(FAR struct pnut_services_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_services_who_request_t *in,
                       FAR void *arg)
{
  FAR struct bench_s *b = arg;
  FAR const char *caller = b->caller;
  pnut_services_who_reply_t out;

  if (b->holds)
    {
      b->holding = true;
      b->who     = *req;
      b->about   = *in;
      return;
    }

  memset(&out, 0, sizeof(out));
  if (strcmp(in->permission, "mesh.provider") == 0)
    {
      caller = b->a.up && !b->a.ordered ? MC : b->c.up ? MT : MC;
    }
  else
    {
      b->asked++;
      out.shell = b->shell;
    }

  if (b->speechless)
    {
      return;
    }

  if (caller == NULL)
    {
      pnut_services_fail(server, req, PNUT_STATUS_NOTFOUND, 0, "nobody");
      return;
    }

  strcpy(out.name, out.shell ? "" : caller);
  out.permitted = out.shell ||
                  programs_permits(&b->programs, caller, in->permission);
  pnut_services_who_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_services_handlers_s g_services =
{
  .who = states_who
};

/* What it was asked is answered now */

static void tells(FAR struct bench_s *b)
{
  b->holds   = false;
  b->holding = false;
  states_who(&b->services, &b->who, &b->about, b);
}

static void services_comes(FAR struct bench_s *b)
{
  assert_int_equal(pnut_services_serve(b->loop, "services", 4, &g_services,
                                       b, &b->services), 0);
  b->services_open = true;
}

static void services_goes(FAR struct bench_s *b)
{
  pnut_services_close(&b->services);
  b->services_open = false;
}

/****************************************************************************
 * Name: call_*, ask, ask_add
 *
 * Description:
 *   A call to the layer, not waited for.  with is what else it takes: the
 *   order of the page before, a node's id, a channel's #name or id, or, not
 *   empty, that an advert is for the neighbours, that an identity is
 *   replaced.
 *
 ****************************************************************************/

static void call_over(FAR struct call_s *call, int status,
                      FAR const void *out, size_t len,
                      FAR const pnut_error_t *err)
{
  call->answers++;
  call->status = status;
  call->code   = err != NULL ? err->code : 0;
  call->wait_s = err != NULL ? err->wait_s : 0;
  call->took   = turns_now() - call->asked;
  if (out != NULL)
    {
      memcpy(&call->out, out, len);
    }
}

static void call_nodes(FAR struct pnut_mesh_client_s *client, int status,
                       FAR const pnut_mesh_nodes_t *out,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  call_over(arg, status, out, sizeof(*out), err);
}

static void call_node(FAR struct pnut_mesh_client_s *client, int status,
                      FAR const pnut_mesh_node_t *out,
                      FAR const pnut_error_t *err, FAR void *arg)
{
  call_over(arg, status, out, sizeof(*out), err);
}

static void call_mine(FAR struct pnut_mesh_client_s *client, int status,
                      FAR const pnut_mesh_my_node_t *out,
                      FAR const pnut_error_t *err, FAR void *arg)
{
  call_over(arg, status, out, sizeof(*out), err);
}

static void call_channels(FAR struct pnut_mesh_client_s *client, int status,
                          FAR const pnut_mesh_channels_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  call_over(arg, status, out, sizeof(*out), err);
}

static void call_channel(FAR struct pnut_mesh_client_s *client, int status,
                         FAR const pnut_mesh_channel_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  call_over(arg, status, out, sizeof(*out), err);
}

static void call_done(FAR struct pnut_mesh_client_s *client, int status,
                      FAR const pnut_mesh_reply_t *out,
                      FAR const pnut_error_t *err, FAR void *arg)
{
  call_over(arg, status, NULL, 0, err);
}

static FAR struct call_s *call_new(FAR struct bench_s *b)
{
  FAR struct call_s *call = &b->calls[b->ncalls++ % CALLS];

  memset(call, 0, sizeof(*call));
  call->asked = turns_now();
  return call;
}

static FAR struct call_s *ask_of(FAR struct bench_s *b,
                                 FAR struct pnut_mesh_client_s *client,
                                 int method, FAR const char *mesh,
                                 FAR const char *with)
{
  union
  {
    pnut_mesh_nodes_request_t nodes;
    pnut_mesh_node_request_t node;
    pnut_mesh_my_node_request_t mine;
    pnut_mesh_channels_request_t channels;
    pnut_mesh_add_channel_request_t add;
    pnut_mesh_remove_channel_request_t leave;
    pnut_mesh_advertise_request_t advert;
    pnut_mesh_new_identity_request_t new;
  } in;

  FAR struct call_s *call = call_new(b);
  uint32_t ms = 60000;
  int ret;

  UNTIL(b, client->client != NULL && pnut_client_connected(client->client));
  memset(&in, 0, sizeof(in));
  switch (method)
    {
      case PNUT_MESH_NODES:
        strcpy(in.nodes.mesh, mesh);
        in.nodes.after = strtoul(with, NULL, 10);
        ret = pnut_mesh_nodes(client, &in.nodes, ms, call_nodes, call);
        break;

      case PNUT_MESH_NODE:
        strcpy(in.node.mesh, mesh);
        strcpy(in.node.id, with);
        ret = pnut_mesh_node(client, &in.node, ms, call_node, call);
        break;

      case PNUT_MESH_MY_NODE:
        strcpy(in.mine.mesh, mesh);
        ret = pnut_mesh_my_node(client, &in.mine, ms, call_mine, call);
        break;

      case PNUT_MESH_CHANNELS:
        strcpy(in.channels.mesh, mesh);
        ret = pnut_mesh_channels(client, &in.channels, ms, call_channels,
                                 call);
        break;

      case PNUT_MESH_ADD_CHANNEL:
        strcpy(in.add.mesh, mesh);
        strcpy(in.add.name, with);
        strcpy(in.add.key, TYPED);
        strcpy(in.add.link, LINK);
        ret = pnut_mesh_add_channel(client, &in.add, ms, call_channel, call);
        break;

      case PNUT_MESH_REMOVE_CHANNEL:
        strcpy(in.leave.mesh, mesh);
        strcpy(in.leave.id, with);
        ret = pnut_mesh_remove_channel(client, &in.leave, ms, call_done,
                                       call);
        break;

      case PNUT_MESH_ADVERTISE:
        strcpy(in.advert.mesh, mesh);
        in.advert.neighbours = with[0] != '\0';
        ret = pnut_mesh_advertise(client, &in.advert, ms, call_done, call);
        break;

      default:
        strcpy(in.new.mesh, mesh);
        in.new.replace = with[0] != '\0';
        ret = pnut_mesh_new_identity(client, &in.new, ms, call_mine, call);
        break;
    }

  assert_int_equal(ret, 0);
  return call;
}

#define ASK(b, method, mesh, with) \
  ask_of(b, &(b)->client, PNUT_MESH_##method, mesh, with)

/****************************************************************************
 * Name: side_*
 *
 * Description:
 *   A provider's calls, each answered before it returns: zero, or the
 *   error's code, or -1 for an error without one (test_mesh.c).
 *
 ****************************************************************************/

static void side_state(FAR struct pnut_mesh_provider_client_s *client,
                       bool connected, FAR void *arg)
{
  FAR struct side_s *p = arg;

  p->up = connected;
  if (!connected)
    {
      p->ordered = false;
    }
}

/* Its program is killed */

static void side_dies(FAR struct side_s *p)
{
  pnut_mesh_provider_disconnect(&p->client);
  p->open    = false;
  p->up      = false;
  p->ordered = false;
}

static void side_got(FAR struct side_s *p, int status,
                     FAR const pnut_error_t *err)
{
  p->answers++;
  p->status = status;
  p->code   = err != NULL ? err->code : 0;
}

static int side_answer(FAR struct side_s *p, int before)
{
  UNTIL(p->b, p->answers > before);
  return p->status == PNUT_STATUS_OK ? 0 : p->code != 0 ? (int)p->code : -1;
}

static void side_done(FAR struct pnut_mesh_provider_client_s *client,
                      int status, FAR const pnut_mesh_provider_reply_t *out,
                      FAR const pnut_error_t *err, FAR void *arg)
{
  side_got(arg, status, err);
}

static void side_started(FAR struct pnut_mesh_provider_client_s *client,
                         int status,
                         FAR const pnut_mesh_provider_start_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct side_s *p = arg;

  p->advert_mesh = out != NULL ? out->advert_mesh : 0;
  side_got(p, status, err);
}

static void side_opened(FAR struct pnut_mesh_provider_client_s *client,
                        int status, FAR const pnut_error_t *err,
                        FAR void *arg)
{
  FAR struct side_s *p = arg;

  p->ordered = status == PNUT_STATUS_OK;
}

static void side_item(FAR struct pnut_mesh_provider_client_s *client,
                      int status, FAR const pnut_mesh_provider_order_t *item,
                      FAR void *arg)
{
  FAR struct side_s *p = arg;
  FAR struct bench_s *b = p->b;
  FAR const char *name = strcmp(p->id, MT) == 0 ? "mt" : "mc";

  if (item == NULL)
    {
      p->ordered = false;
      return;
    }

  switch (item->which_kind)
    {
      case PNUT_MESH_PROVIDER_ORDER_RUN_TAG:
        said(b, "%s run;", name);
        break;

      case PNUT_MESH_PROVIDER_ORDER_STOP_TAG:
        said(b, "%s stop;", name);
        break;

      case PNUT_MESH_PROVIDER_ORDER_ADD_CHANNEL_TAG:
        said(b, "%s add %d;", name, (int)item->kind.add_channel.order);
        break;

      case PNUT_MESH_PROVIDER_ORDER_REMOVE_CHANNEL_TAG:
        said(b, "%s remove %d %s;", name,
             (int)item->kind.remove_channel.order,
             item->kind.remove_channel.id);
        break;

      case PNUT_MESH_PROVIDER_ORDER_ADVERTISE_TAG:
        said(b, "%s advertise %d%s;", name, (int)item->kind.advertise.order,
             item->kind.advertise.neighbours ? " near" : "");
        break;

      case PNUT_MESH_PROVIDER_ORDER_MAKE_KEYS_TAG:
        said(b, "%s make keys %d;", name, (int)item->kind.make_keys.order);
        break;

      default:
        said(b, "%s what?;", name);
        break;
    }
}

/* A provider comes, and attaches as soon as the layer takes it; its first
 * order is run or stop
 */

static void side_attach(FAR struct side_s *p)
{
  static const pnut_mesh_provider_orders_request_t orders;
  FAR struct bench_s *b = p->b;
  bool mt = strcmp(p->id, MT) == 0;
  pnut_mesh_provider_attach_request_t in;
  int before;
  int ret;

  memset(&in, 0, sizeof(in));
  strcpy(in.id, p->id);
  strcpy(in.network, mt ? "Meshtastic" : "MeshCore");
  strcpy(in.tag, mt ? "MT" : "MC");
  in.has_direct     = true;
  in.direct.max     = 160;
  in.direct.receipt = PNUT_MESH_PROVIDER_TEXTS_RECEIPT_ACKNOWLEDGED;
  in.has_group      = true;
  in.group.max      = 150;
  in.channels       = 4;
  in.texts          = 4;
  do
    {
      pass(b, 5);
      before = p->answers;
      assert_int_equal(pnut_mesh_provider_attach(&p->client, &in, 0,
                                                 side_started, p), 0);
      ret = side_answer(p, before);
    }
  while (ret == NO(NOT_YET));

  assert_int_equal(ret, 0);
  assert_int_equal(pnut_mesh_provider_orders(&p->client, &orders, 64, 0,
                                             side_opened, side_item, p,
                                             &p->stream), 0);
  UNTIL(b, p->ordered);
}

static void side_comes(FAR struct side_s *p, FAR const char *first)
{
  assert_false(p->open);
  memset(&p->client, 0, sizeof(p->client));
  p->open = true;
  assert_int_equal(pnut_mesh_provider_connect(p->b->loop, MESH_PROVIDER,
                                              side_state, p, &p->client), 0);
  UNTIL(p->b, p->up);
  side_attach(p);
  SAID(p->b, first);
}

static int side_tells(FAR struct side_s *p, FAR const char *id,
                      int64_t advert_mesh)
{
  pnut_mesh_provider_own_node_request_t in;
  int before = p->answers;

  memset(&in, 0, sizeof(in));
  strcpy(in.id, id);
  snprintf(in.node, sizeof(in.node), "%.4s", id);
  strcpy(in.name, "Made Up Name");
  in.advert_mesh = advert_mesh;
  assert_int_equal(pnut_mesh_provider_own_node(&p->client, &in, 0, side_done,
                                               p), 0);
  return side_answer(p, before);
}

static int side_own(FAR struct side_s *p, FAR const char *id)
{
  return side_tells(p, id, 900);
}

static void side_channels(FAR struct pnut_mesh_provider_client_s *client,
                          int status,
                          FAR const pnut_mesh_provider_known_channels_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct side_s *p = arg;

  memset(&p->channels, 0, sizeof(p->channels));
  if (out != NULL)
    {
      p->channels = *out;
    }

  side_got(p, status, err);
}

/* What the owner gave for the channel an order adds */

static int side_given(FAR struct side_s *p, uint32_t order)
{
  pnut_mesh_provider_known_request_t in;
  int before = p->answers;

  memset(&in, 0, sizeof(in));
  in.order = order;
  assert_int_equal(pnut_mesh_provider_known_channels(&p->client, &in, 0,
                                                     side_channels, p), 0);
  return side_answer(p, before);
}

/* A report, always with seconds to wait, which only one reason has */

static int side_report_of(FAR struct side_s *p, uint32_t order, int result,
                          int reason, FAR const char *channel)
{
  pnut_mesh_provider_report_request_t in;
  int before = p->answers;

  memset(&in, 0, sizeof(in));
  in.order  = order;
  in.result = (pnut_mesh_provider_report_request_result_t)result;
  in.reason = (pnut_mesh_provider_report_request_reason_t)reason;
  in.wait_s = 77;
  strcpy(in.channel, channel);
  assert_int_equal(pnut_mesh_provider_report(&p->client, &in, 0, side_done,
                                             p), 0);
  return side_answer(p, before);
}

static int side_report(FAR struct side_s *p, uint32_t order, int result,
                       int reason)
{
  return side_report_of(p, order, result, reason, "");
}

/* A key: the owner's identity, "", or a channel's; not waited for */

static void side_ask_key(FAR struct side_s *p, uint32_t order,
                         FAR const char *channel, int fill)
{
  pnut_mesh_provider_keys_request_t in;

  memset(&in, 0, sizeof(in));
  in.order    = order;
  in.key.size = channel[0] == '\0' ? 64 : 16;
  memset(in.key.bytes, fill, in.key.size);
  strcpy(in.channel, channel);
  assert_int_equal(pnut_mesh_provider_keys(&p->client, &in, 0, side_done, p),
                   0);
}

static int side_key(FAR struct side_s *p, uint32_t order,
                    FAR const char *channel, int fill)
{
  int before = p->answers;

  side_ask_key(p, order, channel, fill);
  return side_answer(p, before);
}

/* Its channels: "ch:0" the public one, others by "ch:1" on, a #name's or a
 * private one's in turn; a letter for each: "0", "012"
 */

static int side_list(FAR struct side_s *p, FAR const char *which)
{
  pnut_mesh_provider_channels_request_t in;
  FAR pnut_mesh_channel_t *channel;
  int before = p->answers;

  memset(&in, 0, sizeof(in));
  for (; *which != '\0'; which++)
    {
      channel = &in.channels[in.channels_count++];
      sprintf(channel->id, "ch:%c", *which);
      sprintf(channel->name, *which == '0' ? "Public" : "#made-up-%c",
              *which);
      channel->kind = *which == '0' ? KIND(PUBLIC) :
                      (*which & 1) ? KIND(NAMED) : KIND(PRIVATE);
    }

  assert_int_equal(pnut_mesh_provider_channels(&p->client, &in, 0, side_done,
                                               p), 0);
  return side_answer(p, before);
}

static void side_heard(FAR struct side_s *p, FAR const char *id,
                       FAR const char *name)
{
  pnut_mesh_provider_heard_request_t in;
  int before = p->answers;

  memset(&in, 0, sizeof(in));
  strcpy(in.id, id);
  strcpy(in.name, name);
  in.has_hops = true;
  in.hops     = 2;
  assert_int_equal(pnut_mesh_provider_heard(&p->client, &in, 0, side_done,
                                            p), 0);
  assert_int_equal(side_answer(p, before), 0);
}

/****************************************************************************
 * Name: hold, let_go, jam, spoil
 *
 * Description:
 *   The worker kept busy, so that nothing gets onto the flash, or from it; a
 *   folder where a file is to be written, so that every write of it fails; a
 *   byte of a file made another.
 *
 ****************************************************************************/

static void hold_run(FAR void *arg)
{
  while (sem_wait(arg) < 0)
    {
    }
}

static void hold(FAR struct bench_s *b)
{
  b->held++;
  assert_int_equal(pnut_job_submit(b->loop, hold_run, NULL, &b->hold), 0);
}

static void let_go(FAR struct bench_s *b)
{
  b->held--;
  sem_post(&b->hold);
}

static void jam(FAR struct bench_s *b, FAR const char *file, bool on)
{
  char path[128];

  snprintf(path, sizeof(path), "%s/%s" PNUT_FILE_NEW, b->files, file);
  assert_int_equal(on ? mkdir(path, 0700) : rmdir(path), 0);
}

static void spoil(FAR struct bench_s *b, long at, int with)
{
  char path[128];
  FAR FILE *f;

  snprintf(path, sizeof(path), "%s/keys", b->files);
  f = fopen(path, "r+b");
  assert_non_null(f);
  fseek(f, at, SEEK_SET);
  with = with < 0 ? fgetc(f) ^ 0xff : with;
  fseek(f, at, SEEK_SET);
  fputc(with, f);
  fclose(f);
}

/****************************************************************************
 * Name: layer_comes, layer_goes, net, has_key, owns, remembers
 *
 * Description:
 *   The layer started in the loop, as its program does; stopped.  A mesh of
 *   it, and the keys it has.  Whether anything of what the owner gave for a
 *   channel is anywhere in its memory.
 *
 ****************************************************************************/

static void layer_comes(FAR struct bench_s *b)
{
  FAR struct mesh_s *m = calloc(1, sizeof(*m));

  assert_non_null(m);
  mesh_init(m, &b->config);
  m->module.loop  = b->loop;
  m->module.level = PNUT_LOG_ERROR;
  assert_int_equal(m->module.start(&m->module, b->loop), 0);
  b->mesh = m;
}

static void layer_goes(FAR struct bench_s *b)
{
  assert_true(b->ngone < RESTARTS);
  b->mesh->module.stop(&b->mesh->module, b->loop);
  b->gone[b->ngone++] = b->mesh;
  b->mesh = NULL;
}

/* Stopped once all of it is on the flash */

static void layer_ends(FAR struct bench_s *b)
{
  FAR struct pnut_module_s *module = &b->mesh->module;

  module->finishing = true;
  if (module->finish(module, b->loop) == 0)
    {
      module->finishing = false;
    }

  UNTIL(b, !module->finishing);
  layer_goes(b);
}

static FAR struct mesh_net_s *net(FAR struct bench_s *b, FAR const char *id)
{
  return mesh_nets_find(&b->mesh->nets, id);
}

static bool has_key(FAR struct bench_s *b, FAR const char *channel)
{
  return mesh_keys_find(&b->mesh->keys, MC, channel) != NULL;
}

static bool owns(FAR struct bench_s *b, int fill)
{
  FAR const struct pnut_key_s *key = mesh_keys_find(&b->mesh->keys, MC,
                                                    NULL);

  return key != NULL && key->len == 64 && key->data[0] == fill &&
         key->data[63] == fill;
}

static bool remembers(FAR const struct mesh_s *m)
{
  return memmem(m, sizeof(*m), "2233 4455", 9) != NULL ||
         memmem(m, sizeof(*m), "secret=made", 11) != NULL ||
         memmem(m, sizeof(*m), "#gave", 5) != NULL;
}

/****************************************************************************
 * Name: bench_setup, bench_teardown
 ****************************************************************************/

static int bench_setup(void **state)
{
  FAR struct bench_s *b = calloc(1, sizeof(*b));
  static int n;

  assert_non_null(b);
  *state = b;
  g_b    = b;
  sem_init(&b->hold, 0, 0);
  snprintf(b->dir, sizeof(b->dir), "/tmp/pnut-calls-%d-%d", (int)getpid(),
           n++);
  snprintf(b->files, sizeof(b->files), "%s/files", b->dir);
  turns_clean(b->dir);
  assert_int_equal(mkdir(b->dir, 0700), 0);
  assert_int_equal(programs_load(&b->programs, ETC_DIR "/pnut/programs",
                                 NULL), 0);

  b->config.dir       = b->files;
  b->config.nodes     = 40;
  b->config.percaller = 3;        /* The test is every program */
  b->config.topic     = TOPIC;
  b->config.retry     = RETRY;
  b->config.soon      = SOON;
  b->a.b              = b;
  b->a.id             = MC;
  b->c.b              = b;
  b->c.id             = MT;
  b->caller           = "ui";
  strcpy(b->choice, "off");
  strcpy(b->region, "unset");

  turns_open(&b->turns, b->dir);
  b->loop = b->turns.loop;
  assert_int_equal(pnut_settings_change_advertise(b->loop, &b->change), 0);
  assert_int_equal(pnut_radio_info_advertise(b->loop, &b->radio), 0);
  assert_int_equal(pnut_time_change_advertise(b->loop, &b->time), 0);
  return 0;
}

static int bench_teardown(void **state)
{
  FAR struct bench_s *b = *state;
  int twice = b->twice;
  int i;

  while (b->held > 0)
    {
      let_go(b);
    }

  if (b->mesh != NULL)
    {
      layer_goes(b);
    }

  if (b->a.open)
    {
      side_dies(&b->a);
    }

  if (b->c.open)
    {
      side_dies(&b->c);
    }

  if (b->client_open)
    {
      pnut_mesh_disconnect(&b->client);
    }

  if (b->other_open)
    {
      pnut_mesh_disconnect(&b->other);
    }

  if (b->settings_open)
    {
      pnut_settings_close(&b->settings);
    }

  if (b->services_open)
    {
      services_goes(b);
    }

  pnut_topic_unadvertise(b->time);
  pnut_topic_unadvertise(b->radio);
  pnut_topic_unadvertise(b->change);
  turns_close(&b->turns);
  for (i = 0; i < b->ngone; i++)
    {
      mesh_deinit(b->gone[i]);
      free(b->gone[i]);
    }

  turns_clean(b->dir);
  free(b);
  if (twice > 0)
    {
      print_error("%d answered twice\n", twice);
    }

  return twice > 0 ? -1 : 0;
}

/****************************************************************************
 * Name: everybody, make, begin, again
 *
 * Description:
 *   Where the tests begin.  everybody: the layer runs, with all it needs,
 *   and has read its files.  make: a provider makes the owner's identity, as
 *   ordered, and tells the public channel.  begin: MeshCore's provider has
 *   done so, and is on.  again: the layer stopped, a byte of the keys' file
 *   made another, or none for 0, and all of it started again.
 *
 ****************************************************************************/

static void ready(FAR struct bench_s *b)
{
  layer_comes(b);
  UNTIL(b, b->mesh->nets.known && b->mesh->radio.chosen &&
           mesh_keys_state(&b->mesh->keys) != MESH_KEYFILE_UNREAD);
}

static void asks(FAR struct bench_s *b)
{
  assert_int_equal(pnut_mesh_connect(b->loop, MESH_SERVICE, NULL, b,
                                     &b->client), 0);
  b->client_open = true;
}

static void everybody(FAR struct bench_s *b)
{
  settings_comes(b);
  services_comes(b);
  radio_says(b, "", false, "");
  asks(b);
  ready(b);
}

static void make(FAR struct side_s *p, int fill, FAR const char *own)
{
  FAR struct bench_s *b = p->b;
  FAR struct call_s *call = ASK(b, NEW_IDENTITY, p->id, "");
  uint32_t order;

  UNTIL(b, strstr(b->said, "make keys ") != NULL);
  order = strtoul(strstr(b->said, "keys ") + 5, NULL, 10);
  b->said[0] = '\0';
  assert_int_equal(side_key(p, order, "", fill), 0);
  assert_int_equal(side_own(p, own), 0);
  assert_int_equal(side_report(p, order, DONE, 0), 0);
  WELL(b, call);
  assert_int_equal(side_list(p, "0"), 0);
}

static void begin(FAR struct bench_s *b)
{
  everybody(b);
  side_comes(&b->a, "mc stop;");
  make(&b->a, 0x11, OWN);
  confirm(b, "EU868");
  choose(b, MC);
  SAID(b, "mc run;");
  radio_says(b, "EU868", false, MC);
  UNTIL(b, b->mesh->state == IS(ON));
}

static void again(FAR struct bench_s *b, long at, int with)
{
  layer_ends(b);
  UNTIL(b, !b->a.up);
  if (at != 0)
    {
      spoil(b, at, with);
    }

  ready(b);
  UNTIL(b, b->a.up);
  side_attach(&b->a);
  UNTIL(b, b->said[0] != '\0');
  b->said[0] = '\0';
}

/* The number of the order just made, by its words: "add ", "remove ",
 * "advertise ", "make keys "
 */

static uint32_t ordered(FAR struct bench_s *b, FAR const char *what)
{
  uint32_t order;

  UNTIL(b, strstr(b->said, what) != NULL);
  order = strtoul(strstr(b->said, what) + strlen(what), NULL, 10);
  b->said[0] = '\0';
  return order;
}

/* A channel joined whole, by a call; its order's number is returned */

static uint32_t joining(FAR struct bench_s *b)
{
  return ordered(b, "add ");
}

static void join(FAR struct bench_s *b, FAR const char *channel,
                 FAR const char *all)
{
  FAR struct call_s *call = ASK(b, ADD_CHANNEL, MC, "#gave");
  uint32_t order = joining(b);

  assert_int_equal(side_key(&b->a, order, channel, 0x44), 0);
  assert_int_equal(side_list(&b->a, all), 0);
  assert_int_equal(side_report_of(&b->a, order, DONE, 0, channel), 0);
  WELL(b, call);
  assert_string_equal(call->out.channel.id, channel);
}

/****************************************************************************
 * Name: test_calls_who
 *
 * Description:
 *   Who may, by the programs' table that the system ships: the nodes are for
 *   four programs, the rest for two; a command typed in the shell may all of
 *   it, and a task that is no program's nothing.  Who may not learns nothing
 *   and orders nothing.
 *
 ****************************************************************************/

static bool named(FAR const char *program, FAR const char *all)
{
  FAR const char *at = strstr(all, program);

  return at != NULL && (at == all || *(at - 1) == ' ') &&
         (at[strlen(program)] == ' ' || at[strlen(program)] == '\0');
}

static void who_may(FAR struct bench_s *b, bool nodes, bool manage)
{
  FAR struct call_s *calls[9];
  int asked = b->asked;
  int i;

  for (i = PNUT_MESH_NODES; i <= PNUT_MESH_NEW_IDENTITY; i++)
    {
      calls[i] = ask_of(b, &b->client, i, NONESUCH, "");
    }

  for (i = PNUT_MESH_NODES; i <= PNUT_MESH_NEW_IDENTITY; i++)
    {
      UNTIL(b, calls[i]->answers == 1);
      if (i <= PNUT_MESH_NODE ? nodes : manage)
        {
          assert_int_equal(calls[i]->code, ERR(NO_MESH));
          assert_int_equal(calls[i]->status, PNUT_STATUS_NOTFOUND);
        }
      else
        {
          assert_int_equal(calls[i]->code, ERR(DENIED));
          assert_int_equal(calls[i]->status, PNUT_STATUS_DENIED);
        }
    }

  assert_int_equal(b->asked, asked + 8);
}

static void test_calls_who(void **state)
{
  FAR struct bench_s *b = *state;
  int nodes = 0;
  int manage = 0;
  int i;

  begin(b);
  for (i = 0; i < b->programs.nprograms; i++)
    {
      b->caller = b->programs.programs[i].name;
      who_may(b, named(b->caller, "ui org.pnut.messages org.pnut.phone "
                                  "org.pnut.weather"),
              named(b->caller, "ui org.pnut.messages"));
      nodes  += programs_permits(&b->programs, b->caller, "mesh.nodes");
      manage += programs_permits(&b->programs, b->caller, "mesh.manage");
    }

  assert_int_equal(nodes, 4);
  assert_int_equal(manage, 2);
  b->shell = true;
  who_may(b, true, true);
  b->shell  = false;
  b->caller = NULL;
  who_may(b, false, false);

  REFUSED(b, ASK(b, ADD_CHANNEL, MC, "#gave"), PNUT_STATUS_DENIED,
          ERR(DENIED), 0);
  REFUSED(b, ASK(b, ADVERTISE, "", ""), PNUT_STATUS_DENIED, ERR(DENIED), 0);
  REFUSED(b, ASK(b, NEW_IDENTITY, MC, "replace"), PNUT_STATUS_DENIED,
          ERR(DENIED), 0);
  pass(b, 20);
  assert_string_equal(b->said, "");
  assert_false(remembers(b->mesh));
}

/****************************************************************************
 * Name: test_calls_early
 *
 * Description:
 *   The layer is starting: what it does not know yet it says so, to be asked
 *   again in a second, and never that there is no such mesh, or no identity.
 *   Who calls; its files; the owner's choice, where no mesh is named; the
 *   keys; a mesh's nodes.
 *
 ****************************************************************************/

static void all_early(FAR struct bench_s *b, FAR const char *mesh)
{
  int i;

  for (i = PNUT_MESH_NODES; i <= PNUT_MESH_NEW_IDENTITY; i++)
    {
      REFUSED(b, ask_of(b, &b->client, i, mesh, ""), AWAY, ERR(NOT_YET), 1);
    }
}

static void test_calls_early(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *call;

  begin(b);
  side_heard(&b->a, ADA, "Somebody");
  layer_ends(b);
  UNTIL(b, !b->a.up);
  side_dies(&b->a);
  pnut_settings_close(&b->settings);
  b->settings_open = false;
  services_goes(b);

  hold(b);
  layer_comes(b);
  all_early(b, MC);
  services_comes(b);
  UNTIL(b, pnut_client_connected(b->mesh->who.services.client));
  all_early(b, MC);
  all_early(b, NONESUCH);
  let_go(b);

  UNTIL(b, b->mesh->nets.known && net(b, MC)->loaded);
  WELL(b, ASK(b, NODES, MC, ""));
  WELL(b, ASK(b, CHANNELS, MC, ""));
  REFUSED(b, ASK(b, NODES, NONESUCH, ""), PNUT_STATUS_NOTFOUND,
          ERR(NO_MESH), 0);
  REFUSED(b, ASK(b, NODES, "", ""), AWAY, ERR(NOT_YET), 1);
  REFUSED(b, ASK(b, MY_NODE, MC, ""), AWAY, ERR(NOT_YET), 1);
  REFUSED(b, ASK(b, ADD_CHANNEL, MC, "#gave"), AWAY, ERR(NOT_YET), 1);
  REFUSED(b, ASK(b, REMOVE_CHANNEL, MC, "ch:0"), PNUT_STATUS_INVALID,
          ERR(BUILT_IN), 0);
  REFUSED(b, ASK(b, ADVERTISE, MC, ""), AWAY, ERR(NOT_YET), 1);
  REFUSED(b, ASK(b, NEW_IDENTITY, MC, ""), AWAY, ERR(NOT_YET), 1);

  /* The nodes of a mesh are read after the rest */

  net(b, MC)->loaded = false;
  REFUSED(b, ASK(b, NODES, MC, ""), AWAY, ERR(NOT_YET), 1);
  REFUSED(b, ASK(b, NODE, MC, ADA), AWAY, ERR(NOT_YET), 1);
  net(b, MC)->loaded = true;

  /* Service states does not answer: nor does the layer wait without end */

  settings_comes(b);
  UNTIL(b, b->mesh->radio.chosen);
  b->speechless = true;
  call = ASK(b, CHANNELS, MC, "");
  REFUSED(b, call, AWAY, ERR(NOT_YET), 1);

  /* ... nor as long as a caller does that gives the library's 5 s */

  assert_in_range(call->took, 0, 4500);
}

/****************************************************************************
 * Name: test_calls_who_late
 *
 * Description:
 *   Service states takes its time to say who calls: that is a part of the
 *   call's limit, which counts from when the request came, as its caller
 *   does.  One whose limit is over by then is ordered all the same, and
 *   answered a moment later.
 *
 ****************************************************************************/

static void who_late(FAR struct bench_s *b, uint32_t seconds, uint8_t left)
{
  FAR struct call_s *call;
  uint32_t order;

  b->holds = true;
  call = ASK(b, REMOVE_CHANNEL, MC, "ch:1");
  UNTIL(b, b->holding);
  pass(b, seconds * b->mesh->config.second);
  tells(b);
  order = ordered(b, "remove ");
  assert_int_equal(b->mesh->calls.calls[0].kind,
                   PNUT_MESH_PROVIDER_ORDER_REMOVE_CHANNEL_TAG);
  assert_in_range(b->mesh->calls.calls[0].left, 0, left);
  REFUSED(b, call, LATE, ERR(NO_ANSWER_YET), 0);
  assert_int_equal(side_report(&b->a, order, NOT_DONE, WHY(KEPT_NOT)), 0);
}

static void test_calls_who_late(void **state)
{
  FAR struct bench_s *b = *state;

  begin(b);
  join(b, "ch:1", "01");
  b->mesh->config.second = 3 * SECOND;
  who_late(b, 2, MESH_CALLS_REMOVE - 2);
  who_late(b, MESH_CALLS_REMOVE + 2, 1);
}

/****************************************************************************
 * Name: test_calls_who_log
 *
 * Description:
 *   A program without the permission asks again and again: it does not fill
 *   the log with that.
 *
 ****************************************************************************/

static void test_calls_who_log(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *call;
  char path[128];
  struct stat st;
  int answers;
  int keep;
  int fd;
  int i;

  begin(b);
  b->caller = "org.pnut.clock";
  b->mesh->module.level = PNUT_LOG_INFO;
  snprintf(path, sizeof(path), "%s/log", b->dir);
  fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0600);
  assert_true(fd >= 0);

  /* What fails here says so in that file: nothing is asserted meanwhile */

  fflush(stderr);
  keep = dup(STDERR_FILENO);
  dup2(fd, STDERR_FILENO);
  call = ASK(b, CHANNELS, MC, "");
  for (i = 0; i < 500 && call->answers == 0; i++)
    {
      pass(b, 10);
    }

  answers = call->answers;
  fflush(stderr);
  dup2(keep, STDERR_FILENO);
  close(keep);
  close(fd);

  assert_int_equal(answers, 1);
  assert_int_equal(call->code, ERR(DENIED));
  assert_int_equal(stat(path, &st), 0);
  assert_int_equal(st.st_size, 0);
}

/****************************************************************************
 * Name: test_calls_nodes
 *
 * Description:
 *   The nodes a page at a time, the one heard last first; one heard again
 *   meanwhile is on none of the later pages.  One, by its whole id, in any
 *   letters.  Another mesh's are read by its name, on or not.
 *
 ****************************************************************************/

static FAR const char *made_up(int i)
{
  static char id[PNUT_NODE_ID_MAX];

  snprintf(id, sizeof(id), "%02x" TAIL, i);
  return id;
}

static void test_calls_nodes(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *call;
  char after[16];
  char id[PNUT_NODE_ID_MAX];
  char name[16];
  int i;

  begin(b);
  call = ASK(b, NODES, "", "");
  WELL(b, call);
  assert_int_equal(call->out.nodes.nodes_count, 0);
  assert_int_equal(call->out.nodes.count, 0);
  assert_false(call->out.nodes.more);
  for (i = 1; i <= 35; i++)
    {
      sprintf(name, "Node %d", i);
      side_heard(&b->a, made_up(i), name);
    }

  call = ASK(b, NODES, "", "");
  WELL(b, call);
  assert_int_equal(call->out.nodes.nodes_count, 16);
  assert_int_equal(call->out.nodes.count, 35);
  assert_int_equal(call->out.nodes.heard, 35);
  assert_true(call->out.nodes.more);
  assert_string_equal(call->out.nodes.nodes[0].name, "Node 35");
  assert_string_equal(call->out.nodes.nodes[15].name, "Node 20");
  sprintf(after, "%d", (int)call->out.nodes.nodes[15].order);

  side_heard(&b->a, made_up(10), "Again");
  call = ASK(b, NODES, MC, after);
  WELL(b, call);
  assert_int_equal(call->out.nodes.nodes_count, 16);
  assert_true(call->out.nodes.more);
  assert_string_equal(call->out.nodes.nodes[0].name, "Node 19");
  assert_string_equal(call->out.nodes.nodes[15].name, "Node 3");
  sprintf(after, "%d", (int)call->out.nodes.nodes[15].order);
  call = ASK(b, NODES, MC, after);
  WELL(b, call);
  assert_int_equal(call->out.nodes.nodes_count, 2);
  assert_false(call->out.nodes.more);
  assert_string_equal(call->out.nodes.nodes[1].name, "Node 1");
  assert_string_equal(call->out.nodes.nodes[1].id, made_up(1));
  assert_true(call->out.nodes.nodes[1].heard > 0);
  assert_int_equal(call->out.nodes.nodes[1].hops, 2);

  strcpy(id, made_up(10));
  call = ASK(b, NODE, "", id);
  WELL(b, call);
  assert_string_equal(call->out.node.name, "Again");
  assert_string_equal(call->out.node.id, id);
  for (i = 0; id[i] != '\0'; i++)
    {
      id[i] = id[i] >= 'a' ? id[i] - 'a' + 'A' : id[i];
    }

  call = ASK(b, NODE, "", id);
  WELL(b, call);
  assert_string_equal(call->out.node.name, "Again");
  assert_string_equal(call->out.node.id, made_up(10));

  id[32] = '\0';
  REFUSED(b, ASK(b, NODE, "", id), PNUT_STATUS_NOTFOUND, ERR(NOT_FOUND), 0);
  REFUSED(b, ASK(b, NODE, "", ""), PNUT_STATUS_NOTFOUND, ERR(NOT_FOUND), 0);
  REFUSED(b, ASK(b, NODE, "", OWN_NEW), PNUT_STATUS_NOTFOUND,
          ERR(NOT_FOUND), 0);

  side_comes(&b->c, "mt stop;");
  side_heard(&b->c, "made-up-id", "Of the other");
  call = ASK(b, NODES, MT, "");
  WELL(b, call);
  assert_int_equal(call->out.nodes.count, 1);
  assert_string_equal(call->out.nodes.nodes[0].name, "Of the other");
  WELL(b, ASK(b, NODE, MT, "made-up-id"));
  REFUSED(b, ASK(b, NODE, MC, "made-up-id"), PNUT_STATUS_NOTFOUND,
          ERR(NOT_FOUND), 0);
  choose(b, "off");
  UNTIL(b, b->mesh->on == NULL);
  REFUSED(b, ASK(b, NODES, "", ""), PNUT_STATUS_NOTFOUND, ERR(NO_MESH), 0);
  WELL(b, ASK(b, NODES, MC, ""));
}

/****************************************************************************
 * Name: test_calls_mine
 *
 * Description:
 *   The owner's node: none yet, there, lost, a newer system's.  Whatever the
 *   record has of one that is lost is not told: it is nobody's any more.
 *
 ****************************************************************************/

static void mine(FAR struct bench_s *b, FAR const char *mesh, int identity)
{
  FAR struct call_s *call = ASK(b, MY_NODE, mesh, "");

  WELL(b, call);
  assert_int_equal(call->out.mine.identity, identity);
  assert_string_equal(call->out.mine.mesh, MC);
  if (identity != HAS(READY))
    {
      assert_string_equal(call->out.mine.id, "");
      assert_string_equal(call->out.mine.name, "");
      assert_string_equal(call->out.mine.node, "");
      assert_int_equal(call->out.mine.advert_mesh, 0);
      return;
    }

  assert_string_equal(call->out.mine.id, OWN);
  assert_string_equal(call->out.mine.name, "Made Up Name");
  assert_string_equal(call->out.mine.node, "7f23");
  assert_int_equal(call->out.mine.advert_mesh, 900);
}

static void test_calls_mine(void **state)
{
  FAR struct bench_s *b = *state;

  everybody(b);
  REFUSED(b, ASK(b, MY_NODE, MC, ""), PNUT_STATUS_NOTFOUND, ERR(NO_MESH), 0);
  side_comes(&b->a, "mc stop;");
  mine(b, MC, HAS(NONE));
  REFUSED(b, ASK(b, MY_NODE, "", ""), PNUT_STATUS_NOTFOUND, ERR(NO_MESH), 0);
  make(&b->a, 0x11, OWN);
  mine(b, MC, HAS(READY));
  choose(b, MC);
  SAID(b, "mc run;");
  mine(b, "", HAS(READY));

  /* It does not take the provider */

  side_dies(&b->a);
  pass(b, 20);
  mine(b, "", HAS(READY));
  side_comes(&b->a, "mc run;");
  again(b, 60, -1);
  mine(b, "", HAS(LOST));
  again(b, 4, 9);
  mine(b, "", HAS(NEWER));
}

/****************************************************************************
 * Name: test_calls_channels
 *
 * Description:
 *   The channels, whole, and how many there may be: no key among them.
 *
 ****************************************************************************/

static void test_calls_channels(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *call;

  begin(b);
  join(b, "ch:1", "01");
  join(b, "ch:2", "012");
  side_dies(&b->a);
  call = ASK(b, CHANNELS, "", "");
  WELL(b, call);
  assert_int_equal(call->out.channels.max, 4);
  assert_int_equal(call->out.channels.channels_count, 3);
  assert_string_equal(call->out.channels.channels[0].id, "ch:0");
  assert_string_equal(call->out.channels.channels[0].name, "Public");
  assert_int_equal(call->out.channels.channels[0].kind, KIND(PUBLIC));
  assert_string_equal(call->out.channels.channels[1].name, "#made-up-1");
  assert_int_equal(call->out.channels.channels[1].kind, KIND(NAMED));
  assert_int_equal(call->out.channels.channels[2].kind, KIND(PRIVATE));
  assert_null(memmem(&call->out, sizeof(call->out), "DDDD", 4));
  REFUSED(b, ASK(b, CHANNELS, NONESUCH, ""), PNUT_STATUS_NOTFOUND,
          ERR(NO_MESH), 0);
}

/****************************************************************************
 * Name: test_calls_add
 *
 * Description:
 *   A channel joined, step by step: ordered; its provider given what the
 *   owner gave; the key, then the list on the flash; the provider's word;
 *   and only then the answer.  Nothing of what was given stays.  One joined
 *   already is answered as it is; so is one while the mesh is not on.
 *
 ****************************************************************************/

static void test_calls_add(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *call;
  uint32_t order;

  begin(b);
  call  = ASK(b, ADD_CHANNEL, "", "#gave");
  order = joining(b);
  assert_true(remembers(b->mesh));
  assert_int_equal(side_given(&b->a, order), 0);
  assert_int_equal(b->a.channels.channels_count, 1);
  assert_string_equal(b->a.channels.channels[0].channel.name, "#gave");
  assert_string_equal(b->a.channels.channels[0].typed, TYPED);
  assert_string_equal(b->a.channels.channels[0].link, LINK);
  assert_int_equal(side_key(&b->a, order, "ch:1", 0x44), 0);
  assert_int_equal(side_list(&b->a, "01"), 0);
  pass(b, 20);
  assert_int_equal(call->answers, 0);
  assert_int_equal(side_report_of(&b->a, order, DONE, 0, "ch:1"), 0);
  WELL(b, call);
  assert_string_equal(call->out.channel.id, "ch:1");
  assert_string_equal(call->out.channel.name, "#made-up-1");
  assert_int_equal(call->out.channel.kind, KIND(NAMED));
  assert_true(has_key(b, "ch:1"));
  assert_false(remembers(b->mesh));

  call  = ASK(b, ADD_CHANNEL, MC, "#gave");
  order = joining(b);
  assert_int_equal(side_report_of(&b->a, order, DONE, 0, "ch:1"), 0);
  WELL(b, call);
  assert_string_equal(call->out.channel.name, "#made-up-1");
  assert_int_equal(net(b, MC)->about.channels_count, 2);

  choose(b, "off");
  SAID(b, "mc stop;");
  join(b, "ch:2", "012");
}

/****************************************************************************
 * Name: test_calls_add_failed
 *
 * Description:
 *   A channel that its provider could not add, for each reason it can give,
 *   one not known here too; one that it says it added, though the layer has
 *   no such channel; and one whose list the flash did not take.
 *
 ****************************************************************************/

static void add_fails(FAR struct bench_s *b, int reason, int status,
                      uint32_t code)
{
  FAR struct call_s *call = ASK(b, ADD_CHANNEL, MC, "#gave");
  uint32_t order = joining(b);

  assert_int_equal(side_report(&b->a, order, NOT_DONE, reason), 0);
  REFUSED(b, call, status, code, 0);
  assert_false(remembers(b->mesh));
}

static void test_calls_add_failed(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *call;
  uint32_t order;

  begin(b);
  add_fails(b, WHY(BAD_CHANNEL), PNUT_STATUS_INVALID, ERR(BAD_CHANNEL));
  add_fails(b, WHY(FULL), AWAY, ERR(FULL));
  add_fails(b, WHY(KEPT_NOT), PNUT_STATUS_INTERNAL, ERR(STORE));
  add_fails(b, WHY(NO_RANDOM), PNUT_STATUS_INTERNAL, ERR(NO_RANDOM));
  add_fails(b, WHY(NONE), PNUT_STATUS_INTERNAL, ERR(STORE));
  add_fails(b, 99, PNUT_STATUS_INTERNAL, ERR(STORE));

  /* No mesh has to be on for it, so that is never why */

  add_fails(b, WHY(NOT_ALLOWED), PNUT_STATUS_INTERNAL, ERR(STORE));
  choose(b, "off");
  SAID(b, "mc stop;");
  add_fails(b, WHY(NOT_ALLOWED), PNUT_STATUS_INTERNAL, ERR(STORE));
  choose(b, MC);
  SAID(b, "mc run;");

  call  = ASK(b, ADD_CHANNEL, MC, "#gave");
  order = joining(b);
  assert_int_equal(side_key(&b->a, order, "ch:1", 0x44), 0);
  assert_int_equal(side_report_of(&b->a, order, DONE, 0, "ch:1"), 0);
  REFUSED(b, call, PNUT_STATUS_INTERNAL, ERR(STORE), 0);
  assert_false(has_key(b, "ch:1"));
  assert_false(remembers(b->mesh));

  call  = ASK(b, ADD_CHANNEL, MC, "#gave");
  order = joining(b);
  assert_int_equal(side_key(&b->a, order, "ch:1", 0x44), 0);
  jam(b, MC_ABOUT, true);
  assert_int_equal(side_list(&b->a, "01"), NO(STORE));
  jam(b, MC_ABOUT, false);
  assert_int_equal(side_report(&b->a, order, NOT_DONE, WHY(KEPT_NOT)), 0);
  REFUSED(b, call, PNUT_STATUS_INTERNAL, ERR(STORE), 0);
  assert_false(has_key(b, "ch:1"));
  assert_int_equal(net(b, MC)->about.channels_count, 1);

  /* Listed, but its key was never given: nothing can be read there.  The
   * public one has none.
   */

  call  = ASK(b, ADD_CHANNEL, MC, "#gave");
  order = joining(b);
  assert_int_equal(side_list(&b->a, "02"), 0);
  assert_int_equal(side_report_of(&b->a, order, DONE, 0, "ch:2"), 0);
  REFUSED(b, call, PNUT_STATUS_INTERNAL, ERR(STORE), 0);
  join(b, "ch:2", "02");
  call  = ASK(b, ADD_CHANNEL, MC, "#gave");
  order = joining(b);
  assert_int_equal(side_report_of(&b->a, order, DONE, 0, "ch:0"), 0);
  WELL(b, call);
  assert_int_equal(call->out.channel.kind, KIND(PUBLIC));
}

/****************************************************************************
 * Name: test_calls_add_refused
 *
 * Description:
 *   Refused at once, with no order made: no such mesh, no provider, no
 *   identity, its keys lost or a newer system's, as many channels as there
 *   may be, or another being added, which goes on.
 *
 ****************************************************************************/

static void test_calls_add_refused(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *first;
  uint32_t order;

  everybody(b);
  REFUSED(b, ASK(b, ADD_CHANNEL, MC, "#gave"), PNUT_STATUS_NOTFOUND,
          ERR(NO_MESH), 0);
  side_comes(&b->a, "mc stop;");
  REFUSED(b, ASK(b, ADD_CHANNEL, "", "#gave"), PNUT_STATUS_NOTFOUND,
          ERR(NO_MESH), 0);
  REFUSED(b, ASK(b, ADD_CHANNEL, MC, "#gave"), AWAY, ERR(NO_IDENTITY), 0);
  make(&b->a, 0x11, OWN);

  first = ASK(b, ADD_CHANNEL, MC, "#gave");
  order = joining(b);
  REFUSED(b, ASK(b, ADD_CHANNEL, MC, "#other"), PNUT_STATUS_BUSY, ERR(BUSY),
          0);
  assert_int_equal(side_given(&b->a, order), 0);
  assert_string_equal(b->a.channels.channels[0].channel.name, "#gave");
  assert_int_equal(side_key(&b->a, order, "ch:1", 0x44), 0);
  assert_int_equal(side_list(&b->a, "01"), 0);
  assert_int_equal(side_report_of(&b->a, order, DONE, 0, "ch:1"), 0);
  WELL(b, first);

  join(b, "ch:2", "012");
  join(b, "ch:3", "0123");

  /* As many as the mesh may have: its provider says whether what was given
   * is one of them, which is answered as it is, or one too many
   */

  first = ASK(b, ADD_CHANNEL, MC, "#gave");
  assert_int_equal(side_report_of(&b->a, joining(b), DONE, 0, "ch:2"), 0);
  WELL(b, first);
  assert_string_equal(first->out.channel.id, "ch:2");
  add_fails(b, WHY(FULL), AWAY, ERR(FULL));

  side_dies(&b->a);
  pass(b, 20);
  REFUSED(b, ASK(b, ADD_CHANNEL, MC, "#gave"), AWAY, ERR(NOT_RUNNING), 5);
  side_comes(&b->a, "mc stop;");
  again(b, 60, -1);
  REFUSED(b, ASK(b, ADD_CHANNEL, MC, "#gave"), AWAY, ERR(KEYS_LOST), 0);
  again(b, 4, 9);
  REFUSED(b, ASK(b, ADD_CHANNEL, MC, "#gave"), AWAY, ERR(KEYS_NEWER), 0);
  assert_string_equal(b->said, "");
  assert_false(remembers(b->mesh));
}

/****************************************************************************
 * Name: test_calls_add_dies
 *
 * Description:
 *   The provider dies at each step of a channel added: the caller hears that
 *   it is not running, what was given is wiped, and no key stays without its
 *   channel.  Once the list was on the flash the channel is there all the
 *   same, whatever the caller heard.
 *
 ****************************************************************************/

static void test_calls_add_dies(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *call;
  uint32_t order;
  int step;

  begin(b);
  for (step = 0; step < 5; step++)
    {
      call  = ASK(b, ADD_CHANNEL, MC, "#gave");
      order = joining(b);
      if (step >= 1)
        {
          assert_int_equal(side_given(&b->a, order), 0);
        }

      if (step == 2)
        {
          hold(b);
          side_ask_key(&b->a, order, "ch:1", 0x44);
          UNTIL(b, net(b, MC)->saving == 1);
        }

      if (step >= 3)
        {
          assert_int_equal(side_key(&b->a, order, "ch:1", 0x44), 0);
        }

      if (step >= 4)
        {
          assert_int_equal(side_list(&b->a, "01"), 0);
        }

      side_dies(&b->a);
      REFUSED(b, call, AWAY, ERR(NOT_RUNNING), 5);
      assert_false(remembers(b->mesh));
      if (step == 2)
        {
          let_go(b);
          UNTIL(b, net(b, MC)->saving == 0);
        }

      assert_int_equal(has_key(b, "ch:1"), step == 4);
      assert_int_equal(net(b, MC)->about.channels_count, step == 4 ? 2 : 1);
      side_comes(&b->a, "mc run;");
    }

  join(b, "ch:2", "012");
}

/****************************************************************************
 * Name: test_calls_remove
 *
 * Description:
 *   A channel left: its order, the list without it, its key gone, then the
 *   answer.  The public one stays, whoever is asked; one not there, and all
 *   that a channel cannot be left without, is refused.  A provider that says
 *   it is done with the channel still there is not believed.
 *
 ****************************************************************************/

static void test_calls_remove(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *call;
  FAR struct call_s *other;

  begin(b);
  join(b, "ch:1", "01");
  join(b, "ch:2", "012");
  call = ASK(b, REMOVE_CHANNEL, "", "ch:1");
  SAID(b, "mc remove 4 ch:1;");
  other = ASK(b, REMOVE_CHANNEL, MC, "ch:2");
  SAID(b, "mc remove 5 ch:2;");
  assert_int_equal(side_list(&b->a, "02"), 0);
  assert_int_equal(call->answers, 0);
  assert_int_equal(side_report(&b->a, 5, DONE, 0), 0);
  REFUSED(b, other, PNUT_STATUS_INTERNAL, ERR(STORE), 0);
  assert_int_equal(side_report(&b->a, 4, DONE, 0), 0);
  WELL(b, call);
  assert_false(has_key(b, "ch:1"));
  assert_true(has_key(b, "ch:2"));

  call = ASK(b, REMOVE_CHANNEL, MC, "ch:2");
  SAID(b, "mc remove 6 ch:2;");
  assert_int_equal(side_report(&b->a, 6, NOT_DONE, WHY(BUILT_IN)), 0);
  REFUSED(b, call, PNUT_STATUS_INVALID, ERR(BUILT_IN), 0);
  call = ASK(b, REMOVE_CHANNEL, MC, "ch:2");
  SAID(b, "mc remove 7 ch:2;");
  assert_int_equal(side_report(&b->a, 7, NOT_DONE, WHY(KEPT_NOT)), 0);
  REFUSED(b, call, PNUT_STATUS_INTERNAL, ERR(STORE), 0);
  call = ASK(b, REMOVE_CHANNEL, MC, "ch:2");
  SAID(b, "mc remove 8 ch:2;");
  side_dies(&b->a);
  REFUSED(b, call, AWAY, ERR(NOT_RUNNING), 5);

  REFUSED(b, ASK(b, REMOVE_CHANNEL, MC, "ch:2"), AWAY, ERR(NOT_RUNNING), 5);
  REFUSED(b, ASK(b, REMOVE_CHANNEL, MC, "ch:0"), PNUT_STATUS_INVALID,
          ERR(BUILT_IN), 0);
  REFUSED(b, ASK(b, REMOVE_CHANNEL, MC, "ch:1"), PNUT_STATUS_NOTFOUND,
          ERR(NOT_FOUND), 0);
  REFUSED(b, ASK(b, REMOVE_CHANNEL, MC, ""), PNUT_STATUS_NOTFOUND,
          ERR(NOT_FOUND), 0);
  REFUSED(b, ASK(b, REMOVE_CHANNEL, NONESUCH, "ch:2"), PNUT_STATUS_NOTFOUND,
          ERR(NO_MESH), 0);
  side_comes(&b->a, "mc run;");
  again(b, 60, -1);
  REFUSED(b, ASK(b, REMOVE_CHANNEL, MC, "ch:2"), AWAY, ERR(KEYS_LOST), 0);
  again(b, 4, 9);
  REFUSED(b, ASK(b, REMOVE_CHANNEL, MC, "ch:2"), AWAY, ERR(KEYS_NEWER), 0);
  assert_string_equal(b->said, "");
}

/****************************************************************************
 * Name: test_calls_remove_adding
 *
 * Description:
 *   A channel left while another is being added: its key goes with it, not
 *   with the other's end, which may never come; and also where its caller
 *   was answered at the limit.  The key of the one being added stays.
 *
 ****************************************************************************/

static void test_calls_remove_adding(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *leave;
  FAR struct call_s *add;
  uint32_t adding;
  uint32_t order;

  begin(b);
  join(b, "ch:1", "01");
  join(b, "ch:2", "012");
  add    = ASK(b, ADD_CHANNEL, MC, "#gave");
  adding = joining(b);
  assert_int_equal(side_key(&b->a, adding, "ch:3", 0x44), 0);
  leave = ASK(b, REMOVE_CHANNEL, MC, "ch:1");
  order = ordered(b, "remove ");
  assert_int_equal(side_list(&b->a, "02"), 0);
  assert_int_equal(side_report(&b->a, order, DONE, 0), 0);
  WELL(b, leave);
  assert_false(has_key(b, "ch:1"));
  assert_true(has_key(b, "ch:2"));
  assert_true(has_key(b, "ch:3"));
  assert_int_equal(side_list(&b->a, "023"), 0);
  assert_int_equal(side_report_of(&b->a, adding, DONE, 0, "ch:3"), 0);
  WELL(b, add);

  /* The provider hangs with the next one */

  assert_null(b->mesh->calls.timer);
  b->mesh->config.second = SECOND;
  ASK(b, ADD_CHANNEL, MC, "#gave");
  joining(b);
  leave = ASK(b, REMOVE_CHANNEL, MC, "ch:2");
  order = ordered(b, "remove ");
  REFUSED(b, leave, LATE, ERR(NO_ANSWER_YET), 0);
  assert_true(has_key(b, "ch:2"));

  /* Not left yet, whatever is said of it */

  assert_int_equal(side_report(&b->a, order, DONE, 0), 0);
  assert_true(has_key(b, "ch:2"));
  leave = ASK(b, REMOVE_CHANNEL, MC, "ch:2");
  order = ordered(b, "remove ");
  REFUSED(b, leave, LATE, ERR(NO_ANSWER_YET), 0);
  assert_int_equal(side_list(&b->a, "03"), 0);
  assert_int_equal(side_report(&b->a, order, DONE, 0), 0);
  assert_false(has_key(b, "ch:2"));
  assert_true(has_key(b, "ch:3"));
}

/****************************************************************************
 * Name: test_calls_done_anyway
 *
 * Description:
 *   A provider that says it failed, once what was ordered is on the flash:
 *   whoever asked hears what is so, never that nothing changed.
 *
 ****************************************************************************/

static void test_calls_done_anyway(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *call;
  uint32_t order;

  begin(b);
  join(b, "ch:1", "01");
  call  = ASK(b, REMOVE_CHANNEL, MC, "ch:1");
  order = ordered(b, "remove ");
  assert_int_equal(side_list(&b->a, "0"), 0);
  assert_int_equal(side_report(&b->a, order, NOT_DONE, WHY(KEPT_NOT)), 0);
  WELL(b, call);
  assert_false(has_key(b, "ch:1"));

  call  = ASK(b, NEW_IDENTITY, MC, "replace");
  order = ordered(b, "make keys ");
  assert_int_equal(side_key(&b->a, order, "", 0x22), 0);
  assert_int_equal(side_own(&b->a, OWN_NEW), 0);
  assert_int_equal(side_report(&b->a, order, NOT_DONE, WHY(NO_RANDOM)), 0);
  WELL(b, call);
  assert_int_equal(call->out.mine.identity, HAS(READY));
  assert_string_equal(call->out.mine.id, OWN_NEW);
  assert_true(owns(b, 0x22));

  /* Not where it went: what it did is not looked at (NOT_RUNNING) */

  call  = ASK(b, NEW_IDENTITY, MC, "replace");
  order = ordered(b, "make keys ");
  assert_int_equal(side_key(&b->a, order, "", 0x33), 0);
  side_dies(&b->a);
  REFUSED(b, call, AWAY, ERR(NOT_RUNNING), 5);
}

/****************************************************************************
 * Name: test_calls_advert
 *
 * Description:
 *   An advert by hand, across the mesh or to the neighbours, answered once
 *   it is on the air; or why it is not.  What the layer knows to be in the
 *   way is said without an order, which would wait for it to end.
 *
 ****************************************************************************/

static void advert_fails(FAR struct bench_s *b, int reason, int status,
                         uint32_t code, uint32_t wait_s)
{
  FAR struct call_s *call = ASK(b, ADVERTISE, "", "");
  uint32_t order;

  UNTIL(b, strstr(b->said, "advertise ") != NULL);
  order = strtoul(strstr(b->said, "advertise ") + 10, NULL, 10);
  b->said[0] = '\0';
  assert_int_equal(side_report(&b->a, order, NOT_DONE, reason), 0);
  REFUSED(b, call, status, code, wait_s);
}

static void test_calls_advert(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *far;
  FAR struct call_s *near;

  begin(b);
  far  = ASK(b, ADVERTISE, "", "");
  near = ASK(b, ADVERTISE, MC, "near");
  SAID(b, "mc advertise 2;mc advertise 3 near;");
  assert_int_equal(side_report(&b->a, 3, DONE, 0), 0);
  WELL(b, near);
  assert_int_equal(far->answers, 0);
  assert_int_equal(side_report(&b->a, 2, DONE, 0), 0);
  WELL(b, far);

  advert_fails(b, WHY(CHANNEL_BUSY), PNUT_STATUS_BUSY, ERR(CHANNEL_BUSY), 0);
  advert_fails(b, WHY(AIR_TIME), PNUT_STATUS_BUSY, ERR(AIR_TIME), 77);
  advert_fails(b, WHY(NO_CLOCK), AWAY, ERR(NO_CLOCK), 0);
  advert_fails(b, WHY(RADIO), PNUT_STATUS_INTERNAL, ERR(RADIO), 0);
  advert_fails(b, WHY(BAD_TEXT), PNUT_STATUS_INTERNAL, ERR(RADIO), 0);

  /* Refused by Radio for what is over by now */

  advert_fails(b, WHY(NOT_ALLOWED), AWAY, ERR(NOT_RUNNING), 5);

  /* ... and for what began meanwhile */

  far = ASK(b, ADVERTISE, "", "");
  SAID(b, "mc advertise 10;");
  radio_says(b, "EU868", true, MC);
  UNTIL(b, b->mesh->state == IS(AIRPLANE));
  assert_int_equal(side_report(&b->a, 10, NOT_DONE, WHY(NOT_ALLOWED)), 0);
  REFUSED(b, far, AWAY, ERR(AIRPLANE), 0);
  REFUSED(b, ASK(b, ADVERTISE, "", ""), AWAY, ERR(AIRPLANE), 0);
  confirm(b, "unset");
  radio_says(b, "", false, MC);
  UNTIL(b, b->mesh->state == IS(NO_REGION));
  REFUSED(b, ASK(b, ADVERTISE, "", ""), AWAY, ERR(NO_REGION), 0);
  confirm(b, "EU868");
  radio_says(b, "EU868", false, "");
  UNTIL(b, b->mesh->state == IS(STARTING));
  REFUSED(b, ASK(b, ADVERTISE, "", ""), AWAY, ERR(NOT_RUNNING), 5);
  radio_says(b, "EU868", false, MC);
  UNTIL(b, b->mesh->state == IS(ON));
  far = ASK(b, ADVERTISE, "", "");
  SAID(b, "mc advertise 11;");
  side_dies(&b->a);
  REFUSED(b, far, AWAY, ERR(NOT_RUNNING), 5);
  REFUSED(b, ASK(b, ADVERTISE, "", ""), AWAY, ERR(NOT_RUNNING), 5);

  REFUSED(b, ASK(b, ADVERTISE, NONESUCH, ""), PNUT_STATUS_NOTFOUND,
          ERR(NO_MESH), 0);
  side_comes(&b->a, "mc run;");
  side_comes(&b->c, "mt stop;");
  REFUSED(b, ASK(b, ADVERTISE, MT, ""), AWAY, ERR(NOT_ON), 0);
  choose(b, MT);
  SAID(b, "mc stop;");
  UNTIL(b, b->mesh->on == net(b, MT));
  REFUSED(b, ASK(b, ADVERTISE, "", ""), AWAY, ERR(NO_IDENTITY), 0);
  REFUSED(b, ASK(b, ADVERTISE, MC, ""), AWAY, ERR(NOT_ON), 0);
  choose(b, "off");
  UNTIL(b, b->mesh->on == NULL);
  REFUSED(b, ASK(b, ADVERTISE, "", ""), PNUT_STATUS_NOTFOUND, ERR(NO_MESH),
          0);
  REFUSED(b, ASK(b, ADVERTISE, MC, ""), AWAY, ERR(NOT_ON), 0);
  side_dies(&b->c);
  choose(b, MC);
  SAID(b, "mc run;");
  again(b, 60, -1);
  REFUSED(b, ASK(b, ADVERTISE, "", ""), AWAY, ERR(KEYS_LOST), 0);
  again(b, 4, 9);
  REFUSED(b, ASK(b, ADVERTISE, "", ""), AWAY, ERR(KEYS_NEWER), 0);
  assert_string_equal(b->said, "");
}

/****************************************************************************
 * Name: test_calls_advert_dropped
 *
 * Description:
 *   A provider drops an advert without a word as it is told to stop, and as
 *   the owner gets a new identity: its caller is answered then, not at the
 *   limit, and it takes no order's place, however often that happens.
 *
 ****************************************************************************/

static void test_calls_advert_dropped(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *advert;
  FAR struct call_s *call;
  uint32_t order;
  int i;

  begin(b);
  for (i = 0; i < MESH_ORDERS + 2; i++)
    {
      advert = ASK(b, ADVERTISE, "", "");
      UNTIL(b, strstr(b->said, "advertise") != NULL);
      choose(b, "off");
      REFUSED(b, advert, AWAY, ERR(NOT_ON), 0);
      UNTIL(b, strstr(b->said, "stop;") != NULL);
      choose(b, MC);
      UNTIL(b, strstr(b->said, "run;") != NULL);
      b->said[0] = '\0';
      UNTIL(b, b->mesh->state == IS(ON));
    }

  for (i = 0; i < MESH_ORDERS + 2; i++)
    {
      advert = ASK(b, ADVERTISE, "", "near");
      UNTIL(b, strstr(b->said, "advertise") != NULL);
      call = ASK(b, NEW_IDENTITY, MC, "replace");
      UNTIL(b, strstr(b->said, "make keys ") != NULL);
      order = strtoul(strstr(b->said, "keys ") + 5, NULL, 10);
      b->said[0] = '\0';
      assert_int_equal(advert->answers, 0);
      assert_int_equal(side_key(&b->a, order, "", 0x21 + i), 0);
      REFUSED(b, advert, AWAY, ERR(NOT_RUNNING), 5);
      assert_int_equal(side_own(&b->a, OWN_NEW), 0);
      assert_int_equal(side_report(&b->a, order, DONE, 0), 0);
      WELL(b, call);
    }

  /* One that it reports all the same is nobody's */

  assert_int_equal(side_report(&b->a, 2, DONE, 0), 0);
}

/****************************************************************************
 * Name: test_calls_identity
 *
 * Description:
 *   The owner's identity made, and another in its place: ordered; the key on
 *   the flash; the provider's node, and its word; the record on the flash;
 *   then the answer, with the new node.  One whose node the provider could
 *   not tell yet is there without its id.  A record that the flash does not
 *   take is no reason to say that nothing was made.
 *
 ****************************************************************************/

static void test_calls_identity(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *call;
  char path[128];
  struct stat st;

  b->config.soon = 60000;
  everybody(b);
  side_comes(&b->a, "mc stop;");
  call = ASK(b, NEW_IDENTITY, MC, "");
  SAID(b, "mc make keys 1;");
  assert_int_equal(side_key(&b->a, 1, "", 0x11), 0);
  assert_int_equal(side_own(&b->a, OWN), 0);
  hold(b);
  assert_int_equal(side_report(&b->a, 1, DONE, 0), 0);
  pass(b, 30);
  assert_int_equal(call->answers, 0);
  let_go(b);
  WELL(b, call);
  assert_int_equal(call->out.mine.identity, HAS(READY));
  assert_string_equal(call->out.mine.mesh, MC);
  assert_string_equal(call->out.mine.id, OWN);
  assert_string_equal(call->out.mine.node, "7f23");
  assert_string_equal(call->out.mine.name, "Made Up Name");
  snprintf(path, sizeof(path), "%s/" MC_ABOUT, b->files);
  assert_int_equal(stat(path, &st), 0);

  call = ASK(b, NEW_IDENTITY, MC, "replace");
  SAID(b, "mc make keys 2;");
  assert_true(owns(b, 0x11));
  assert_int_equal(side_key(&b->a, 2, "", 0x22), 0);
  assert_int_equal(side_report(&b->a, 2, DONE, 0), 0);
  WELL(b, call);
  assert_true(owns(b, 0x22));
  assert_int_equal(call->out.mine.identity, HAS(READY));
  assert_string_equal(call->out.mine.id, "");

  call = ASK(b, NEW_IDENTITY, MC, "replace");
  SAID(b, "mc make keys 3;");
  assert_int_equal(side_key(&b->a, 3, "", 0x33), 0);
  assert_int_equal(side_own(&b->a, OWN_NEW), 0);
  jam(b, MC_ABOUT, true);
  assert_int_equal(side_report(&b->a, 3, DONE, 0), 0);
  WELL(b, call);
  assert_string_equal(call->out.mine.id, OWN_NEW);
  jam(b, MC_ABOUT, false);

  /* ... nor one that a newer system wrote, which is not tried */

  net(b, MC)->newer = true;
  call = ASK(b, NEW_IDENTITY, MC, "replace");
  SAID(b, "mc make keys 4;");
  assert_int_equal(side_key(&b->a, 4, "", 0x44), 0);
  assert_int_equal(side_own(&b->a, OWN), 0);
  assert_int_equal(side_report(&b->a, 4, DONE, 0), 0);
  WELL(b, call);
  assert_string_equal(call->out.mine.id, OWN);
}

/****************************************************************************
 * Name: test_calls_identity_failed
 *
 * Description:
 *   None made: refused at once, with no order, or by the provider.  The one
 *   there stays in use.
 *
 ****************************************************************************/

static void identity_fails(FAR struct bench_s *b, int result, int reason,
                           uint32_t code)
{
  FAR struct call_s *call = ASK(b, NEW_IDENTITY, MC, "replace");
  uint32_t order;

  UNTIL(b, strstr(b->said, "make keys ") != NULL);
  order = strtoul(strstr(b->said, "keys ") + 5, NULL, 10);
  b->said[0] = '\0';
  assert_int_equal(side_report(&b->a, order, result, reason), 0);
  REFUSED(b, call, PNUT_STATUS_INTERNAL, code, 0);
}

static void test_calls_identity_failed(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *call;

  everybody(b);
  REFUSED(b, ASK(b, NEW_IDENTITY, MC, ""), PNUT_STATUS_NOTFOUND,
          ERR(NO_MESH), 0);
  side_comes(&b->a, "mc stop;");
  identity_fails(b, NOT_DONE, WHY(NO_RANDOM), ERR(NO_RANDOM));
  identity_fails(b, NOT_DONE, WHY(KEPT_NOT), ERR(STORE));
  identity_fails(b, DONE, 0, ERR(STORE));
  mine(b, MC, HAS(NONE));
  choose(b, MC);
  UNTIL(b, b->mesh->on != NULL);
  REFUSED(b, ASK(b, NEW_IDENTITY, "", ""), PNUT_STATUS_NOTFOUND,
          ERR(NO_MESH), 0);

  call = ASK(b, NEW_IDENTITY, MC, "");
  SAID(b, "mc make keys 4;");
  REFUSED(b, ASK(b, NEW_IDENTITY, MC, ""), PNUT_STATUS_BUSY, ERR(BUSY), 0);
  assert_int_equal(side_key(&b->a, 4, "", 0x11), 0);
  SAID(b, "mc run;");
  REFUSED(b, ASK(b, NEW_IDENTITY, MC, "replace"), PNUT_STATUS_BUSY,
          ERR(BUSY), 0);
  assert_int_equal(side_own(&b->a, OWN), 0);
  assert_int_equal(side_report(&b->a, 4, DONE, 0), 0);
  WELL(b, call);

  REFUSED(b, ASK(b, NEW_IDENTITY, MC, ""), PNUT_STATUS_INVALID,
          ERR(HAS_IDENTITY), 0);
  identity_fails(b, NOT_DONE, WHY(KEPT_NOT), ERR(STORE));

  /* The one before is no new one, whatever the provider says */

  identity_fails(b, DONE, 0, ERR(STORE));
  assert_true(owns(b, 0x11));
  side_dies(&b->a);
  pass(b, 20);
  REFUSED(b, ASK(b, NEW_IDENTITY, MC, ""), PNUT_STATUS_INVALID,
          ERR(HAS_IDENTITY), 0);
  REFUSED(b, ASK(b, NEW_IDENTITY, MC, "replace"), AWAY, ERR(NOT_RUNNING), 5);
  side_comes(&b->a, "mc run;");

  again(b, 60, -1);
  REFUSED(b, ASK(b, NEW_IDENTITY, MC, ""), AWAY, ERR(KEYS_LOST), 0);
  assert_string_equal(b->said, "");
  call = ASK(b, NEW_IDENTITY, MC, "replace");
  SAID(b, "mc make keys 1;");
  assert_int_equal(side_key(&b->a, 1, "", 0x55), 0);
  assert_int_equal(side_own(&b->a, OWN_NEW), 0);
  assert_int_equal(side_report(&b->a, 1, DONE, 0), 0);
  WELL(b, call);
  assert_string_equal(call->out.mine.id, OWN_NEW);

  again(b, 4, 9);
  REFUSED(b, ASK(b, NEW_IDENTITY, MC, ""), AWAY, ERR(KEYS_NEWER), 0);
  REFUSED(b, ASK(b, NEW_IDENTITY, MC, "replace"), AWAY, ERR(KEYS_NEWER), 0);
  assert_string_equal(b->said, "");
}

/****************************************************************************
 * Name: test_calls_identity_same
 *
 * Description:
 *   The key that is there given for a new one: it is none.  The provider is
 *   refused, and the owner's node stays as it is known.
 *
 ****************************************************************************/

static void test_calls_identity_same(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *call;
  uint32_t order;

  begin(b);
  call  = ASK(b, NEW_IDENTITY, MC, "replace");
  order = ordered(b, "make keys ");
  assert_int_equal(side_key(&b->a, order, "", 0x11), NO(INVALID));
  assert_int_equal(side_report(&b->a, order, DONE, 0), 0);
  REFUSED(b, call, PNUT_STATUS_INTERNAL, ERR(STORE), 0);
  mine(b, MC, HAS(READY));
  assert_true(owns(b, 0x11));
}

/****************************************************************************
 * Name: test_calls_identity_told
 *
 * Description:
 *   When the owner's node last told the whole mesh of itself: a new one has
 *   not, though its provider goes on telling the time of the one before, by
 *   which it knows when the next advert is due; not after a restart either,
 *   until its own first one.
 *
 ****************************************************************************/

static void told_at(FAR struct bench_s *b, int64_t at)
{
  FAR struct call_s *call = ASK(b, MY_NODE, MC, "");

  WELL(b, call);
  assert_string_equal(call->out.mine.id, OWN_NEW);
  assert_int_equal(call->out.mine.advert_mesh, at);
}

static void test_calls_identity_told(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *call;
  uint32_t order;

  begin(b);
  mine(b, MC, HAS(READY));
  call  = ASK(b, NEW_IDENTITY, MC, "replace");
  order = ordered(b, "make keys ");
  assert_int_equal(side_key(&b->a, order, "", 0x22), 0);
  assert_int_equal(side_own(&b->a, OWN_NEW), 0);
  assert_int_equal(side_report(&b->a, order, DONE, 0), 0);
  WELL(b, call);
  assert_int_equal(call->out.mine.advert_mesh, 0);
  told_at(b, 0);
  again(b, 0, 0);
  assert_int_equal(b->a.advert_mesh, 900);
  told_at(b, 0);
  assert_int_equal(side_tells(&b->a, OWN_NEW, 1000), 0);
  told_at(b, 1000);
  again(b, 0, 0);
  assert_int_equal(b->a.advert_mesh, 1000);
  told_at(b, 1000);
}

/****************************************************************************
 * Name: test_calls_identity_dies
 *
 * Description:
 *   The provider dies at each step of a new identity: its caller hears that
 *   it is not running, and MyNode what there is: the old one, or the new one
 *   whole.  From the provider's word on it is not needed any more.
 *
 ****************************************************************************/

static void test_calls_identity_dies(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *call;
  uint32_t order;
  int fill = 0x11;
  int step;

  begin(b);
  for (step = 0; step < 5; step++)
    {
      call = ASK(b, NEW_IDENTITY, MC, "replace");
      UNTIL(b, strstr(b->said, "make keys ") != NULL);
      order = strtoul(strstr(b->said, "keys ") + 5, NULL, 10);
      b->said[0] = '\0';
      if (step == 1)
        {
          hold(b);
          side_ask_key(&b->a, order, "", 0x21);
          UNTIL(b, net(b, MC)->saving == 1);
          assert_true(owns(b, 0x11));
          fill = 0x21;
        }

      if (step >= 2)
        {
          fill = 0x20 + step;
          assert_int_equal(side_key(&b->a, order, "", fill), 0);
        }

      if (step >= 3)
        {
          assert_int_equal(side_own(&b->a, OWN), 0);
        }

      if (step >= 4)
        {
          hold(b);
          assert_int_equal(side_report(&b->a, order, DONE, 0), 0);
        }

      side_dies(&b->a);
      if (step < 4)
        {
          REFUSED(b, call, AWAY, ERR(NOT_RUNNING), 5);
        }

      if (step == 1 || step == 4)
        {
          pass(b, 20);
          let_go(b);
          UNTIL(b, net(b, MC)->saving == 0);
        }

      if (step == 4)
        {
          WELL(b, call);
          assert_string_equal(call->out.mine.id, OWN);
        }

      assert_true(owns(b, fill));
      call = ASK(b, MY_NODE, MC, "");
      WELL(b, call);
      assert_int_equal(call->out.mine.identity, HAS(READY));
      assert_string_equal(call->out.mine.id,
                          step == 1 || step == 2 ? "" : OWN);
      side_comes(&b->a, "mc run;");
      assert_int_equal(side_own(&b->a, OWN), 0);
    }
}

/****************************************************************************
 * Name: test_calls_two
 *
 * Description:
 *   Two meshes, each with a call of the same kind at once: what is given for
 *   a channel of one stays as the other's is over, and a new key of one says
 *   nothing of the other's identity.
 *
 ****************************************************************************/

static void test_calls_two(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *one;
  FAR struct call_s *two;

  begin(b);
  side_comes(&b->c, "mt stop;");
  make(&b->c, 0x33, "made-up");
  one = ASK(b, ADD_CHANNEL, MC, "#gave-1");
  SAID(b, "mc add 3;");
  two = ASK(b, ADD_CHANNEL, MT, "#gave-2");
  SAID(b, "mt add 4;");
  assert_int_equal(side_given(&b->a, 4), NO(INVALID));
  assert_int_equal(side_given(&b->c, 4), 0);
  assert_string_equal(b->c.channels.channels[0].channel.name, "#gave-2");
  assert_int_equal(side_report(&b->c, 4, NOT_DONE, WHY(BAD_CHANNEL)), 0);
  REFUSED(b, two, PNUT_STATUS_INVALID, ERR(BAD_CHANNEL), 0);
  assert_int_equal(side_given(&b->a, 3), 0);
  assert_string_equal(b->a.channels.channels[0].channel.name, "#gave-1");
  assert_int_equal(side_key(&b->a, 3, "ch:1", 0x44), 0);
  assert_int_equal(side_list(&b->a, "01"), 0);
  assert_int_equal(side_report_of(&b->a, 3, DONE, 0, "ch:1"), 0);
  WELL(b, one);

  one = ASK(b, NEW_IDENTITY, MC, "replace");
  SAID(b, "mc make keys 5;");
  two = ASK(b, NEW_IDENTITY, MT, "replace");
  SAID(b, "mt make keys 6;");
  assert_int_equal(side_key(&b->a, 5, "", 0x55), 0);
  assert_int_equal(side_report(&b->c, 6, DONE, 0), 0);
  REFUSED(b, two, PNUT_STATUS_INTERNAL, ERR(STORE), 0);
  assert_int_equal(side_own(&b->a, OWN_NEW), 0);
  assert_int_equal(side_report(&b->a, 5, DONE, 0), 0);
  WELL(b, one);
  assert_string_equal(one->out.mine.id, OWN_NEW);
}

/****************************************************************************
 * Name: test_calls_limit
 *
 * Description:
 *   A provider that hangs: each call is answered at its own limit, that it
 *   may still be done, with no word on when to ask again, since that would
 *   be BUSY; and what the owner gave for a channel is wiped then, so that a
 *   provider that wakes finds nothing.  Its orders stay under way: one of a
 *   kind at a time until it says what became of them, which nobody is told
 *   any more.
 *
 ****************************************************************************/

/* A second and a half sooner at the most (mesh_calls.h) */

static void took(FAR const struct call_s *call, uint32_t seconds)
{
  assert_in_range(call->took, (2 * seconds - 3) * SECOND / 2,
                  (3 * seconds + 20) * SECOND);
}

static void test_calls_limit(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *leave;
  FAR struct call_s *add;
  FAR struct call_s *advert;
  FAR struct call_s *new;
  FAR struct call_s *next;
  uint64_t at;

  begin(b);
  join(b, "ch:1", "01");
  assert_null(b->mesh->calls.timer);
  b->mesh->config.second = SECOND;
  leave  = ASK(b, REMOVE_CHANNEL, MC, "ch:1");
  add    = ASK(b, ADD_CHANNEL, MC, "#gave");
  advert = ASK(b, ADVERTISE, MC, "");
  new    = ASK(b, NEW_IDENTITY, MC, "replace");
  SAID(b, "mc remove 3 ch:1;mc add 4;mc advertise 5;mc make keys 6;");
  assert_int_equal(leave->answers + add->answers + advert->answers +
                   new->answers, 0);
  assert_true(remembers(b->mesh));
  REFUSED(b, leave, LATE, ERR(NO_ANSWER_YET), 0);
  REFUSED(b, add, LATE, ERR(NO_ANSWER_YET), 0);
  REFUSED(b, advert, LATE, ERR(NO_ANSWER_YET), 0);
  assert_int_equal(new->answers, 0);
  assert_false(remembers(b->mesh));
  REFUSED(b, new, LATE, ERR(NO_ANSWER_YET), 0);
  took(leave, MESH_CALLS_REMOVE);
  took(add, MESH_CALLS_ADD);
  took(advert, MESH_CALLS_ADVERT);
  took(new, MESH_CALLS_IDENTITY);

  /* As long as fits in what the interface tells callers to give each call:
   * 30 s, 60 for NewIdentity
   */

  assert_int_equal(MESH_CALLS_REMOVE, 27);
  assert_int_equal(MESH_CALLS_ADD, 27);
  assert_int_equal(MESH_CALLS_ADVERT, 27);
  assert_int_equal(MESH_CALLS_IDENTITY, 57);
  assert_true(MESH_WHO_MS < 1000 * MESH_CALLS_REMOVE);

  REFUSED(b, ASK(b, ADD_CHANNEL, MC, "#gave"), PNUT_STATUS_BUSY, ERR(BUSY),
          0);
  REFUSED(b, ASK(b, NEW_IDENTITY, MC, "replace"), PNUT_STATUS_BUSY,
          ERR(BUSY), 0);
  assert_false(remembers(b->mesh));

  /* It wakes.  What it says of the old orders is no answer to a new call. */

  assert_null(b->mesh->calls.timer);
  b->mesh->config.second = 0;
  next = ASK(b, ADVERTISE, MC, "near");
  SAID(b, "mc advertise 7 near;");
  assert_int_equal(side_given(&b->a, 4), 0);
  assert_string_equal(b->a.channels.channels[0].channel.name, "");
  assert_string_equal(b->a.channels.channels[0].typed, "");
  assert_string_equal(b->a.channels.channels[0].link, "");
  assert_int_equal(side_report(&b->a, 4, NOT_DONE, WHY(BAD_CHANNEL)), 0);
  assert_int_equal(side_list(&b->a, "0"), 0);
  assert_int_equal(side_report(&b->a, 3, DONE, 0), 0);
  assert_int_equal(side_report(&b->a, 5, DONE, 0), 0);
  pass(b, 20);
  assert_int_equal(next->answers, 0);
  assert_int_equal(side_key(&b->a, 6, "", 0x33), 0);
  assert_int_equal(side_own(&b->a, OWN_NEW), 0);
  assert_int_equal(side_report(&b->a, 6, DONE, 0), 0);
  pass(b, 20);
  assert_int_equal(add->answers, 1);
  assert_int_equal(leave->answers, 1);
  assert_int_equal(advert->answers, 1);
  assert_int_equal(new->answers, 1);
  assert_true(owns(b, 0x33));
  REFUSED(b, next, AWAY, ERR(NOT_RUNNING), 5);
  assert_null(b->mesh->calls.timer);
  join(b, "ch:2", "02");

  /* The limit comes while the record of a new node waits for the flash */

  assert_null(b->mesh->calls.timer);
  b->mesh->config.second = SECOND;
  new = ASK(b, NEW_IDENTITY, MC, "replace");
  SAID(b, "mc make keys 9;");
  assert_int_equal(side_key(&b->a, 9, "", 0x44), 0);
  assert_int_equal(side_own(&b->a, OWN), 0);
  hold(b);
  assert_int_equal(side_report(&b->a, 9, DONE, 0), 0);
  REFUSED(b, new, LATE, ERR(NO_ANSWER_YET), 0);
  let_go(b);
  next = ASK(b, MY_NODE, MC, "");
  WELL(b, next);
  assert_int_equal(next->out.mine.identity, HAS(READY));
  assert_string_equal(next->out.mine.id, OWN);
  UNTIL(b, b->mesh->nets.nets[0]->save_done == NULL);
  b->mesh->config.second = 0;

  /* A second is one, where no test says otherwise */

  ASK(b, REMOVE_CHANNEL, MC, "ch:2");
  UNTIL(b, b->mesh->calls.calls[0].left == MESH_CALLS_REMOVE);
  at = turns_now();
  UNTIL(b, b->mesh->calls.calls[0].left == MESH_CALLS_REMOVE - 2);
  assert_in_range(turns_now() - at, 1500, 3500);
}

/****************************************************************************
 * Name: test_calls_crowd
 *
 * Description:
 *   More calls at once than Service states is asked for, and than orders fit
 *   a provider: each is answered, and those that found no room say what to
 *   do.
 *
 ****************************************************************************/

static void test_calls_crowd(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *calls[16];
  int busy = 0;
  int well = 0;
  int i;

  begin(b);
  assert_int_equal(pnut_mesh_connect(b->loop, MESH_SERVICE, NULL, b,
                                     &b->other), 0);
  b->other_open = true;
  UNTIL(b, pnut_client_connected(b->other.client));
  for (i = 0; i < 16; i++)
    {
      calls[i] = ask_of(b, i < 8 ? &b->client : &b->other,
                        PNUT_MESH_CHANNELS, "", "");
    }

  for (i = 0; i < 16; i++)
    {
      UNTIL(b, calls[i]->answers == 1);
      well += calls[i]->status == OK_;
      busy += calls[i]->code == ERR(NOT_YET) && calls[i]->wait_s == 1;
    }

  assert_int_equal(well + busy, 16);
  assert_true(well >= MESH_WHO_ASKS);

  for (i = 0; i < MESH_ORDERS; i++)
    {
      calls[i] = ASK(b, ADVERTISE, "", "");
      UNTIL(b, b->said[0] != '\0');
      b->said[0] = '\0';
    }

  /* However often one is refused, it takes nobody's place */

  for (i = 0; i < MESH_CALLS; i++)
    {
      REFUSED(b, ASK(b, ADVERTISE, "", ""), PNUT_STATUS_BUSY, ERR(BUSY), 0);
    }

  REFUSED(b, ASK(b, ADD_CHANNEL, "", "#gave"), PNUT_STATUS_BUSY, ERR(BUSY),
          0);
  assert_false(remembers(b->mesh));
  assert_int_equal(side_report(&b->a, 2, DONE, 0), 0);
  WELL(b, calls[0]);
  calls[0] = ASK(b, ADVERTISE, "", "");
  SAID(b, "mc advertise 8;");
  side_dies(&b->a);
  for (i = 0; i < MESH_ORDERS; i++)
    {
      REFUSED(b, calls[i], AWAY, ERR(NOT_RUNNING), 5);
    }
}

/****************************************************************************
 * Name: test_calls_left
 *
 * Description:
 *   Who called goes before the answer, and then the layer itself does while
 *   others wait: nobody is answered twice, nothing is left of what was
 *   given, and what was ordered is done all the same.
 *
 ****************************************************************************/

static void test_calls_left(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct call_s *call;
  uint32_t order;

  begin(b);
  ASK(b, ADD_CHANNEL, MC, "#gave");
  order = joining(b);
  pnut_mesh_disconnect(&b->client);
  b->client_open = false;
  pass(b, 20);
  asks(b);
  REFUSED(b, ASK(b, ADD_CHANNEL, MC, "#other"), PNUT_STATUS_BUSY, ERR(BUSY),
          0);
  assert_int_equal(side_given(&b->a, order), 0);
  assert_string_equal(b->a.channels.channels[0].typed, TYPED);
  assert_int_equal(side_key(&b->a, order, "ch:1", 0x44), 0);
  assert_int_equal(side_list(&b->a, "01"), 0);
  assert_int_equal(side_report_of(&b->a, order, DONE, 0, "ch:1"), 0);
  assert_false(remembers(b->mesh));
  assert_true(has_key(b, "ch:1"));

  b->mesh->config.second = SECOND;
  call = ASK(b, ADD_CHANNEL, MC, "#gave");
  joining(b);
  layer_goes(b);
  assert_false(remembers(b->gone[0]));

  /* No second passes any more for the one that stopped */

  b->gone[0]->calls.calls[0].left = 9;
  pass(b, 5 * SECOND);
  assert_int_equal(b->gone[0]->calls.calls[0].left, 9);
  UNTIL(b, call->answers == 1);
  assert_int_equal(call->status, AWAY);
  assert_int_equal(call->code, 0);
}

/****************************************************************************
 * Name: test_calls_no_timer
 *
 * Description:
 *   A loop with no timer left: a call that would have no limit is refused,
 *   to be asked again, and nothing is ordered.
 *
 ****************************************************************************/

static void nothing(FAR struct pnut_loop_s *loop,
                    FAR struct pnut_timer_s *timer, FAR void *arg)
{
}

static void test_calls_no_timer(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct pnut_timer_s *timers[64];
  int n = 0;

  begin(b);
  while (n < 64 && pnut_timer_start(b->loop, 600000, 0, nothing, b,
                                    &timers[n]) == 0)
    {
      n++;
    }

  assert_true(n < 64);
  REFUSED(b, ASK(b, ADD_CHANNEL, MC, "#gave"), AWAY, ERR(NOT_YET), 1);
  REFUSED(b, ASK(b, ADVERTISE, MC, ""), AWAY, ERR(NOT_YET), 1);
  assert_string_equal(b->said, "");
  assert_false(remembers(b->mesh));
  while (n > 0)
    {
      pnut_timer_cancel(b->loop, timers[--n]);
    }

  join(b, "ch:1", "01");
}

/****************************************************************************
 * Name: test_calls_chance
 *
 * Description:
 *   Calls, and what a provider says, sound or not, in any order, while the
 *   owner changes their mind, the provider dies and comes again, and limits
 *   pass: each call is answered once, and at the end nothing is left of any,
 *   neither its place, nor its order, nor what was given.  The numbers are
 *   the same in each run.
 *
 ****************************************************************************/

static uint32_t g_chance;

static uint32_t chance(uint32_t n)
{
  g_chance = g_chance * 1103515245 + 12345;
  return (g_chance >> 16) % n;
}

static int waiting(FAR struct bench_s *b, FAR const uint8_t *whose, int who)
{
  int n = 0;
  int i;

  for (i = 0; i < b->ncalls; i++)
    {
      assert_true(b->calls[i].answers <= 1);
      n += whose[i] == who && b->calls[i].answers == 0;
    }

  return n;
}

static void chance_ask(FAR struct bench_s *b, FAR uint8_t *whose)
{
  static const char *const meshes[] =
  {
    MC, MC, "", MT, NONESUCH
  };

  static const char *const channels[] =
  {
    "ch:0", "ch:1", "ch:2", "ch:3"
  };

  int method = 1 + chance(PNUT_MESH_NEW_IDENTITY);
  int who = 1 + chance(2);
  FAR const char *with = chance(2) ? "yes" : "";

  if (waiting(b, whose, who) == PNUT_CLIENT_INFLIGHT)
    {
      return;
    }

  with = method == PNUT_MESH_ADD_CHANNEL ? "#gave" :
         method == PNUT_MESH_REMOVE_CHANNEL ? channels[chance(4)] : with;
  whose[b->ncalls] = who;
  ask_of(b, who == 1 ? &b->client : &b->other, method, meshes[chance(5)],
         with);
}

static void chance_say(FAR struct bench_s *b)
{
  static const char *const channels[] =
  {
    "", "ch:1", "ch:2", "ch:3"
  };

  static const char *const lists[] =
  {
    "0", "01", "012", "0123", "13"
  };

  uint32_t last = b->mesh->link.number;
  uint32_t order = last - chance(last < 6 ? last + 1 : 6);
  FAR const char *channel = channels[chance(4)];

  if (!b->a.ordered)
    {
      return;
    }

  switch (chance(5))
    {
      case 0:
        side_key(&b->a, order, channel, 1 + chance(9));
        break;

      case 1:
        side_list(&b->a, lists[chance(5)]);
        break;

      case 2:
        side_own(&b->a, chance(2) ? OWN : OWN_NEW);
        break;

      default:
        side_report_of(&b->a, order, chance(4), chance(16), channel);
        break;
    }
}

static void chance_turn(FAR struct bench_s *b)
{
  switch (chance(5))
    {
      case 0:
        choose(b, chance(2) ? MT : "off");
        break;

      case 1:
        radio_says(b, "EU868", chance(2), chance(2) ? MC : "");
        break;

      case 2:
        if (b->a.open)
          {
            side_dies(&b->a);
          }
        else
          {
            memset(&b->a.client, 0, sizeof(b->a.client));
            b->a.open = true;
            assert_int_equal(pnut_mesh_provider_connect(b->loop,
                                                        MESH_PROVIDER,
                                                        side_state, &b->a,
                                                        &b->a.client), 0);
            UNTIL(b, b->a.up);
            side_attach(&b->a);
          }
        break;

      default:
        choose(b, MC);
        radio_says(b, "EU868", false, MC);
        break;
    }
}

static void test_calls_chance(void **state)
{
  FAR struct bench_s *b = *state;
  uint8_t whose[CALLS];
  int step;
  int i;

  memset(whose, 0, sizeof(whose));
  begin(b);
  assert_int_equal(pnut_mesh_connect(b->loop, MESH_SERVICE, NULL, b,
                                     &b->other), 0);
  b->other_open = true;
  b->mesh->config.second = 4;
  g_chance = 20260101;
  for (step = 0; step < 600 && b->ncalls < CALLS; step++)
    {
      switch (chance(8))
        {
          case 0:
          case 1:
          case 2:
            chance_ask(b, whose);
            break;

          case 3:
            chance_turn(b);
            break;

          case 4:
            pass(b, chance(20));
            break;

          default:
            chance_say(b);
            break;
        }

      b->said[0] = '\0';
    }

  if (b->a.open)
    {
      side_dies(&b->a);
    }

  UNTIL(b, waiting(b, whose, 1) + waiting(b, whose, 2) == 0);
  UNTIL(b, b->mesh->calls.timer == NULL);
  for (i = 0; i < MESH_CALLS; i++)
    {
      assert_int_equal(b->mesh->calls.calls[i].kind, 0);
    }

  for (i = 0; i < MESH_ORDERS_ALL; i++)
    {
      assert_int_equal(b->mesh->orders[i].number, 0);
    }

  assert_false(remembers(b->mesh));
}

/****************************************************************************
 * Name: test_calls_typed
 *
 * Description:
 *   The developer's command at one end, as it is typed, and the real
 *   provider at the other, with a Radio that takes every packet: an identity
 *   made, channels joined by name, key and link, and left, adverts, the
 *   nodes, and the words for what cannot be.
 *
 ****************************************************************************/

static void typed_defaults(FAR struct pnut_loop_config_s *config)
{
  pnut_loop_defaults(config);
  config->rundir = g_b->dir;
}

static void typed_print(FAR FILE *file, FAR const char *fmt, ...)
{
  FAR char *to = file == stderr ? g_b->err : g_b->out;
  size_t len = strlen(to);
  va_list ap;

  va_start(ap, fmt);
  vsnprintf(to + len, SAID_MAX - len, fmt, ap);
  va_end(ap);
}

static FAR void *typed_run(FAR void *arg)
{
  FAR struct bench_s *b = arg;

  b->exit = mesh_command(b->argc, b->argv);
  __atomic_store_n(&b->typed, true, __ATOMIC_RELEASE);
  return NULL;
}

/* A line typed, a | between its words, and what the command said to it: on
 * its standard output, or, when it failed, its errors
 */

static FAR const char *type(FAR struct bench_s *b, FAR const char *line)
{
  static char words[512];
  pthread_t thread;
  FAR char *rest = words;

  assert_true(strlcpy(words, line, sizeof(words)) < sizeof(words));
  b->argv[0] = "mesh";
  for (b->argc = 1; b->argc < 7 && rest != NULL && words[0] != '\0';
       b->argc++)
    {
      b->argv[b->argc] = strsep(&rest, "|");
    }

  b->argv[b->argc] = NULL;
  b->typed  = false;
  b->out[0] = '\0';
  b->err[0] = '\0';
  assert_int_equal(pthread_create(&thread, NULL, typed_run, b), 0);
  UNTIL(b, __atomic_load_n(&b->typed, __ATOMIC_ACQUIRE));
  pthread_join(thread, NULL);
  assert_string_equal(b->exit == EXIT_SUCCESS ? b->err : b->out, "");
  return b->exit == EXIT_SUCCESS ? b->out : b->err;
}

#define TYPE(b, line, answer)  assert_string_equal(type(b, line), answer)

/* What it says begins so */

#define TYPE_AS(b, line, answer) \
  do \
    { \
      FAR const char *is_ = type(b, line); \
      if (strncmp(is_, answer, strlen(answer)) != 0) \
        { \
          fail_msg("line %d: \"%s\"", __LINE__, is_); \
        } \
    } \
  while (0)

static void lora_closed(FAR struct pnut_stream_s *stream, int status,
                        FAR void *arg)
{
  radio_says(arg, "EU868", false, "");
}

static void lora_open(FAR struct pnut_radio_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_radio_open_request_t *in, FAR void *arg)
{
  FAR struct bench_s *b = arg;

  assert_int_equal(pnut_radio_open_accept(server, req, &b->heard, NULL,
                                          lora_closed, b), 0);
  radio_says(b, "EU868", false, MC);
}

static void lora_send(FAR struct pnut_radio_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_radio_send_request_t *in, FAR void *arg)
{
  FAR struct bench_s *b = arg;
  pnut_radio_send_reply_t out;

  b->sent++;
  out.air_us = 1000;
  pnut_radio_send_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_radio_handlers_s g_lora =
{
  .open = lora_open,
  .send = lora_send
};

static void clock_known(FAR struct bench_s *b)
{
  pnut_time_change_t msg;

  memset(&msg, 0, sizeof(msg));
  msg.source = PNUT_TIME_INFO_SOURCE_OWNER;
  msg.seq    = 1;
  assert_int_equal(pnut_time_change_publish(b->time, &msg), 0);
}

static void typed_nodes(FAR struct bench_s *b)
{
  FAR struct mesh_net_s *mc = net(b, MC);
  struct mesh_when_s when = mesh_nets_when(&b->mesh->nets);
  pnut_mesh_provider_heard_request_t heard;
  FAR const char *is;
  char line[80];
  int i;

  TYPE(b, "nodes", "No nodes\n");
  memset(&heard, 0, sizeof(heard));
  heard.has_hops = true;
  heard.hops     = 1;
  for (i = 1; i <= 24; i++)
    {
      strcpy(heard.id, made_up(i));
      sprintf(heard.name, "Node %d", i);
      assert_true(mesh_nodes_heard(&mc->nodes, &heard, &when) >= 0);
    }

  /* The last of all is one that was never heard */

  assert_true(mesh_nodes_talked(&mc->nodes, OWN, &when) >= 0);
  is = type(b, "nodes|100");
  assert_ptr_equal(strstr(is, made_up(24)), is);
  assert_non_null(strstr(is, "  Node 1\n  kind not known, heard "));
  assert_non_null(strstr(is, OWN "\n  kind not known, never heard\n"
                             "25 of 25 nodes\n"));
  assert_non_null(strstr(type(b, "nodes|17"), "\n17 of 25 nodes\n"));
  sprintf(line, "node|%s", made_up(12));
  assert_non_null(strstr(type(b, line), "  Node 12\n"));
  for (i = 5; line[i] != '\0'; i++)
    {
      line[i] = line[i] >= 'a' ? line[i] - 'a' + 'A' : line[i];
    }

  assert_non_null(strstr(type(b, line), "  Node 12\n"));
  TYPE(b, "node|7F23", "mesh: no such node or channel\n");
}

static void test_calls_typed(void **state)
{
  FAR struct bench_s *b = *state;
  FAR struct mc_s *mc = calloc(1, sizeof(*mc));
  FAR pnut_mesh_about_record_t *about;
  struct mc_config_s config;
  char own[PNUT_NODE_ID_MAX];
  char line[256];
  int sent;

  assert_non_null(mc);
  b->shell = true;
  everybody(b);
  assert_int_equal(pnut_radio_serve(b->loop, "radio", 2, &g_lora, b,
                                    &b->lora), 0);
  pass(b, 2 * TOPIC);
  TYPE(b, "", "No mesh: LoRa is off (settings set radio lora.app <mesh>)\n");
  TYPE_AS(b, "nodes", "mesh: no such mesh, or none is on (");
  memset(&config, 0, sizeof(config));
  config.nodes  = b->config.nodes;
  config.second = 20;
  mc_init(mc, &config);
  mc->module.loop  = b->loop;
  mc->module.level = PNUT_LOG_ERROR;
  assert_int_equal(mc->module.start(&mc->module, b->loop), 0);
  UNTIL(b, net(b, MC) != NULL && mesh_link_attached(&b->mesh->link, MC));
  about = &net(b, MC)->about;

  TYPE_AS(b, "-m|" MC "|identity", MC ": no identity yet (");
  TYPE_AS(b, "-m|" MC "|add|#made-up", "mesh: no identity on this mesh yet");
  snprintf(line, sizeof(line), "%s: ", MC);
  TYPE_AS(b, "-m|" MC "|identity|new", line);
  strcpy(own, about->id);
  assert_int_equal(strlen(own), 64);
  snprintf(line, sizeof(line), "%s: %s\n  %s, written short %s\n", MC, own,
           about->name, about->node);
  TYPE_AS(b, "-m|" MC "|identity", line);
  TYPE_AS(b, "-m|" MC "|identity|new",
          "mesh: there is an identity already (");
  TYPE_AS(b, "-m|" MC "|advert",
          "mesh: LoRa is off, or another mesh or program has the radio (");

  confirm(b, "EU868");
  radio_says(b, "EU868", false, "");
  choose(b, MC);
  UNTIL(b, b->mesh->state == IS(ON));
  pass(b, 2 * TOPIC);
  snprintf(line, sizeof(line), "%s: on\nThe owner's node: %s\n"
           "Nodes heard: 0\n", MC, about->node);
  TYPE(b, "", line);

  UNTIL(b, about->channels_count == 1);
  snprintf(line, sizeof(line), "%s  Public, public\n1 of 32 channels\n",
           about->channels[0].id);
  TYPE(b, "channels", line);
  type(b, "add|#made-up");
  assert_int_equal(b->exit, EXIT_SUCCESS);
  assert_int_equal(about->channels_count, 2);
  snprintf(line, sizeof(line), "%s  #made-up, named\n",
           about->channels[1].id);
  assert_string_equal(b->out, line);
  TYPE(b, "add|#made-up", line);
  assert_int_equal(about->channels_count, 2);
  type(b, "add|Club|" TYPED);
  snprintf(line, sizeof(line), "%s  Club, private\n",
           about->channels[2].id);
  assert_string_equal(b->out, line);
  type(b, "add|meshcore://channel/add?name=Rain&secret="
          "ffeeddccbbaa99887766554433221100");
  snprintf(line, sizeof(line), "%s  Rain, private\n",
           about->channels[3].id);
  assert_string_equal(b->out, line);
  TYPE(b, "add|made-up",
       "mesh: neither a #name, a key nor a link of this mesh's\n");
  assert_false(remembers(b->mesh));

  snprintf(line, sizeof(line), "leave|%s", about->channels[2].id);
  TYPE(b, line, "Left\n");
  TYPE(b, line, "mesh: no such node or channel\n");
  assert_int_equal(about->channels_count, 3);
  snprintf(line, sizeof(line), "leave|%s", about->channels[0].id);
  TYPE(b, line, "mesh: the mesh's own public channel cannot be left\n");

  sent = b->sent;
  TYPE_AS(b, "advert", "mesh: the clock is not set, and others would drop");
  assert_int_equal(b->sent, sent);
  clock_known(b);
  UNTIL(b, mc->clock);
  TYPE(b, "advert", "Sent, across the mesh\n");
  TYPE(b, "advert|near", "Sent, to the nodes in range\n");
  assert_true(b->sent >= sent + 2);
  UNTIL(b, about->advert_mesh != 0);
  assert_null(strstr(type(b, "identity"), "never"));

  typed_nodes(b);
  snprintf(line, sizeof(line), "%s: ", MC);
  TYPE_AS(b, "-m|" MC "|identity|new|replace", line);
  assert_string_not_equal(about->id, own);
  assert_non_null(strstr(b->out, about->id));
  assert_non_null(strstr(type(b, "identity"),
                         "last told the whole mesh of itself: never\n"));

  radio_says(b, "EU868", true, MC);
  UNTIL(b, b->mesh->state == IS(AIRPLANE));
  TYPE(b, "advert", "mesh: airplane mode\n");
  mc->module.stop(&mc->module, b->loop);
  UNTIL(b, !mesh_link_attached(&b->mesh->link, MC));
  TYPE(b, "add|#other",
       "mesh: the mesh's own program is not running now: again in 5 s\n");
  pnut_radio_close(&b->lora);
  pass(b, 50);
  mc_deinit(mc);
  free(mc);
}

/****************************************************************************
 * Name: test_calls_typed_late
 *
 * Description:
 *   The developer's command and a provider that hangs: it says that there
 *   was no answer, and what may be done all the same, and how to see that;
 *   never that nothing runs, or that it be typed again.
 *
 ****************************************************************************/

static void test_calls_typed_late(void **state)
{
  FAR struct bench_s *b = *state;

  begin(b);
  join(b, "ch:1", "01");
  b->shell = true;
  b->mesh->config.second = SECOND;
  TYPE(b, "leave|ch:1",
       "mesh: no answer in time: the channel may still be left (mesh "
       "channels lists it until then)\n");
  TYPE(b, "add|#gave",
       "mesh: no answer in time: the channel may still be joined (mesh "
       "channels lists it then)\n");
  TYPE(b, "advert",
       "mesh: no answer in time: the advert may still go out\n");
  TYPE(b, "-m|" MC "|identity|new|replace",
       "mesh: no answer in time: the identity may still be made (mesh "
       "identity shows the one in use)\n");
  assert_false(remembers(b->mesh));
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

#define CALLS_TEST(name) \
  cmocka_unit_test_setup_teardown(name, bench_setup, bench_teardown)

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    CALLS_TEST(test_calls_who),
    CALLS_TEST(test_calls_early),
    CALLS_TEST(test_calls_who_late),
    CALLS_TEST(test_calls_who_log),
    CALLS_TEST(test_calls_nodes),
    CALLS_TEST(test_calls_mine),
    CALLS_TEST(test_calls_channels),
    CALLS_TEST(test_calls_add),
    CALLS_TEST(test_calls_add_failed),
    CALLS_TEST(test_calls_add_refused),
    CALLS_TEST(test_calls_add_dies),
    CALLS_TEST(test_calls_remove),
    CALLS_TEST(test_calls_remove_adding),
    CALLS_TEST(test_calls_done_anyway),
    CALLS_TEST(test_calls_advert),
    CALLS_TEST(test_calls_advert_dropped),
    CALLS_TEST(test_calls_identity),
    CALLS_TEST(test_calls_identity_failed),
    CALLS_TEST(test_calls_identity_same),
    CALLS_TEST(test_calls_identity_told),
    CALLS_TEST(test_calls_identity_dies),
    CALLS_TEST(test_calls_two),
    CALLS_TEST(test_calls_limit),
    CALLS_TEST(test_calls_crowd),
    CALLS_TEST(test_calls_left),
    CALLS_TEST(test_calls_no_timer),
    CALLS_TEST(test_calls_chance),
    CALLS_TEST(test_calls_typed),
    CALLS_TEST(test_calls_typed_late),
  };

  return cmocka_run_group_tests_name("mesh_calls", tests, NULL, NULL);
}
