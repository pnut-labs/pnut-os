/****************************************************************************
 * pnut-os/tests/unit/test_mesh_link.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The mesh layer's side of its providers (mesh_link.c), and who calls
 * (mesh_who.c), over a real socket: providers of the test's, on up to two
 * connections, and a fake Service states that knows the programs' table.
 * The rest of the layer is the test's too: it joins the two files, keeps
 * what it is told in a line of words, and answers as each test says.  Every
 * id, key, name and text is made up.
 *
 * A test is a row of steps.  Between two of them the loop goes round
 * LK_ROUNDS times, which is enough for what one asks to be answered before
 * the next looks at it, on a busy computer too: a time would not say so.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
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
#include <pnut/node.h>
#include <pnut/timer.h>

#include "pnut/mesh_provider.pnut.h"
#include "pnut/services.pnut.h"

#include "mc_text.h"
#include "mesh_link.h"
#include "mesh_who.h"
#include "programs.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define LK_ROUNDS    20           /* A question goes three sockets far, and
                                   * its answer back */
#define LK_ROUND_MS  2
#define LK_STEP_MS   (LK_ROUNDS * LK_ROUND_MS)
#define LK_SERVICE   "mesh-provider"
#define LK_STATES    "services"

#define MC           PNUT_NODE_MESHCORE
#define MT           "org.pnut.mesh.mt"
#define NODE         "0123456789abcdef0123456789abcdef" \
                     "fedcba9876543210fedcba9876543210"
#define NODE_CAPS    "0123456789ABCDEF0123456789ABCDEF" \
                     "FEDCBA9876543210FEDCBA9876543210"
#define CHANNEL      "ch:0123456789abcdef"

#define CODE_(name)  PNUT_MESH_PROVIDER_ERROR_CODE_##name

#define RUN          PNUT_MESH_PROVIDER_ORDER_RUN_TAG
#define STOP         PNUT_MESH_PROVIDER_ORDER_STOP_TAG
#define TEXT         PNUT_MESH_PROVIDER_ORDER_TEXT_TAG
#define STORED       PNUT_MESH_PROVIDER_ORDER_STORED_TAG
#define ADD          PNUT_MESH_PROVIDER_ORDER_ADD_CHANNEL_TAG
#define REMOVE       PNUT_MESH_PROVIDER_ORDER_REMOVE_CHANNEL_TAG
#define ADVERTISE    PNUT_MESH_PROVIDER_ORDER_ADVERTISE_TAG
#define MAKE_KEYS    PNUT_MESH_PROVIDER_ORDER_MAKE_KEYS_TAG
#define NODES        PNUT_MESH_PROVIDER_ORDER_NODES_CHANGED_TAG
#define GIVE_UP      PNUT_MESH_PROVIDER_ORDER_GIVE_UP_TAG

#define LK_ITEMS     64

/* The programs' table: the two providers, one program that may be neither,
 * and one that has the permission and another's place in mind
 */

#define LK_TABLE \
  MC " " MC " +radio.lora +mesh.provider\n" \
  MT " " MT " +radio.lora +mesh.provider\n" \
  "org.example.chat org.example.chat\n" \
  "org.example.mesh org.example.mesh +mesh.provider\n"

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct lk_s;
typedef void (*lk_step_t)(FAR struct lk_s *t);

enum lk_states_e                  /* What the fake Service states does */
{
  LK_TELLS = 0,                   /* By t->caller, t->shell and the table */
  LK_NOBODY,                      /* A task that is no program's */
  LK_FAILS,
  LK_HOLDS                        /* No answer until lk_release() */
};

struct lk_side_s                  /* A provider's connection */
{
  FAR struct lk_s *t;
  struct pnut_mesh_provider_client_s client;
  bool open;
  bool up;

  int answers;                    /* Of all calls but Orders */
  int status;                     /* The last one's */
  uint32_t code;
  uint32_t wait_s;
  pnut_mesh_provider_start_t start;
  pnut_mesh_provider_known_channels_t channels;
  pnut_mesh_provider_known_nodes_t nodes;

  uint16_t stream;                /* Orders */
  int opened;                     /* Its answer; -1 for none yet */
  int ended;                      /* Its end; -1 while it goes on */
  pnut_mesh_provider_order_t items[LK_ITEMS];
  int nitems;
  int seen;                       /* Items that lk_kinds() has looked at */
};

struct lk_s
{
  FAR struct pnut_loop_s *loop;
  struct pnut_module_s module;
  char dir[64];

  struct mesh_who_s who;
  struct mesh_link_s link;
  struct lk_side_s a;
  struct lk_side_s b;

  /* The fake Service states */

  struct pnut_services_server_s services;
  bool serving;
  struct programs_s programs;
  uint8_t states;                 /* enum lk_states_e */
  FAR const char *caller;
  bool shell;
  struct pnut_request_s held[16];
  int nheld;

  /* The rest of the layer: what it was told, in words, and what it says */

  char words[1024];
  pnut_mesh_provider_attach_request_t about;
  pnut_mesh_provider_own_node_request_t own;
  pnut_mesh_provider_heard_request_t heard;
  pnut_mesh_provider_received_request_t text;
  pnut_mesh_provider_report_request_t report;
  pnut_mesh_provider_known_request_t known;
  pnut_mesh_provider_keys_request_t keys;
  pnut_mesh_provider_channels_request_t list;
  bool at_once;                   /* Keys and Channels are answered from
                                   * inside, else kept here */
  struct pnut_request_s later[4];
  int nlater;
  pnut_mesh_provider_error_code_t may;
  pnut_mesh_provider_error_code_t says;
  pnut_mesh_provider_start_t start;
  struct mesh_caller_s told;      /* Who called last, as mesh_who said */
  bool known_caller;
  int ntold;
  char program[MESH_LINK_MESH_MAX];
  bool inside;                    /* A call to mesh_link is under way */

  /* The script */

  FAR const lk_step_t *steps;
  int step;
  uint8_t percaller;              /* The configuration's */
  int round;                      /* Of the loop, since the last step */
  int wait;                       /* Steps to let pass */
  int field;                      /* Where a row of calls is */
  int row;
  int sent;                       /* The last step's */
  uint32_t order[16];
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* What a push of an order comes to, if it is not to go: -EBUSY, no room on
 * the connection, or another error; and how many were tried
 */

static int g_push;
static int g_pushes;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

int __real_pnut_stream_push(FAR struct pnut_stream_s *stream,
                            FAR const void *payload, uint16_t len);
int __wrap_pnut_stream_push(FAR struct pnut_stream_s *stream,
                            FAR const void *payload, uint16_t len);

int __wrap_pnut_stream_push(FAR struct pnut_stream_s *stream,
                            FAR const void *payload, uint16_t len)
{
  g_pushes++;
  return g_push < 0 ? g_push : __real_pnut_stream_push(stream, payload, len);
}

static bool all_zero(FAR const void *buf, size_t len)
{
  FAR const uint8_t *p = buf;

  while (len > 0 && p[len - 1] == 0)
    {
      len--;
    }

  return len == 0;
}

/* A word of what the layer was told */

static void lk_say(FAR struct lk_s *t, FAR const char *what,
                   FAR const char *mesh)
{
  size_t n = strlen(t->words);

  assert_false(t->inside);
  snprintf(&t->words[n], sizeof(t->words) - n, "%s%s:%s", n > 0 ? " " : "",
           what, strcmp(mesh, MC) == 0 ? "mc" :
                 strcmp(mesh, MT) == 0 ? "mt" : mesh);
}

/* What the layer was told since the last look */

static void lk_told(FAR struct lk_s *t, FAR const char *words)
{
  assert_string_equal(t->words, words);
  t->words[0] = '\0';
}

/* The fake Service states */

static void fake_answer(FAR struct lk_s *t,
                        FAR const struct pnut_request_s *req,
                        FAR const char *permission)
{
  pnut_services_who_reply_t out;

  memset(&out, 0, sizeof(out));
  out.shell = t->shell;
  if (t->shell)
    {
      out.permitted = true;
    }
  else
    {
      strlcpy(out.name, t->caller, sizeof(out.name));
      out.permitted = programs_permits(&t->programs, t->caller, permission);
    }

  pnut_services_who_reply(&t->services, req, PNUT_STATUS_OK, &out);
}

static void fake_who(FAR struct pnut_services_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_services_who_request_t *in,
                     FAR void *arg)
{
  FAR struct lk_s *t = arg;

  assert_int_equal(in->pid, getpid());
  assert_string_equal(in->permission, "mesh.provider");
  switch (t->states)
    {
      case LK_HOLDS:
        assert_true(t->nheld < 16);
        t->held[t->nheld++] = *req;
        break;

      case LK_NOBODY:
        pnut_services_fail(server, req, PNUT_STATUS_NOTFOUND,
                           PNUT_SERVICES_ERROR_CODE_NONE, "no such task");
        break;

      case LK_FAILS:
        pnut_services_fail(server, req, PNUT_STATUS_INTERNAL,
                           PNUT_SERVICES_ERROR_CODE_NONE, "failed");
        break;

      default:
        fake_answer(t, req, in->permission);
        break;
    }
}

static const struct pnut_services_handlers_s g_services =
{
  .who = fake_who
};

static void lk_release(FAR struct lk_s *t)
{
  int i;

  for (i = 0; i < t->nheld; i++)
    {
      fake_answer(t, &t->held[i], "mesh.provider");
    }

  t->nheld  = 0;
  t->states = LK_TELLS;
}

static void lk_states(FAR struct lk_s *t, bool serve)
{
  if (serve)
    {
      assert_int_equal(pnut_services_serve(t->loop, LK_STATES, 4,
                                           &g_services, t, &t->services), 0);
    }
  else
    {
      pnut_services_close(&t->services);
    }

  t->serving = serve;
  t->nheld   = 0;
}

/* The rest of the layer: the two files joined, and what it is told */

static void glue_told(FAR void *arg, FAR const struct pnut_request_s *req,
                      FAR const void *in,
                      FAR const struct mesh_caller_s *caller)
{
  FAR struct lk_s *t = arg;

  t->ntold++;
  t->known_caller = caller != NULL;
  if (caller != NULL)
    {
      t->told = *caller;
      strlcpy(t->program, caller->program, sizeof(t->program));
    }

  mesh_link_told(&t->link, req, in, caller != NULL ? caller->program : NULL,
                 caller != NULL && caller->permitted);
}

static int glue_who(FAR void *arg, FAR const struct pnut_request_s *req,
                    FAR const char *permission, FAR const void *in,
                    size_t len)
{
  FAR struct lk_s *t = arg;

  return mesh_who_ask(&t->who, req, permission, in, len, glue_told, t);
}

static pnut_mesh_provider_error_code_t glue_may(FAR void *arg,
                                                FAR const char *mesh)
{
  FAR struct lk_s *t = arg;

  lk_say(t, "may", mesh);
  return t->may;
}

static void glue_came(FAR void *arg,
                      FAR const pnut_mesh_provider_attach_request_t *about,
                      FAR pnut_mesh_provider_start_t *start)
{
  FAR struct lk_s *t = arg;

  lk_say(t, "came", about->id);
  t->about = *about;
  assert_true(all_zero(start, sizeof(*start)));
  *start = t->start;
}

static void glue_gone(FAR void *arg, FAR const char *mesh)
{
  FAR struct lk_s *t = arg;

  lk_say(t, "gone", mesh);
  assert_false(mesh_link_attached(&t->link, mesh));
}

static pnut_mesh_provider_error_code_t
glue_own_node(FAR void *arg, FAR const char *mesh,
              FAR const pnut_mesh_provider_own_node_request_t *in)
{
  FAR struct lk_s *t = arg;

  lk_say(t, "own", mesh);
  t->own = *in;
  return t->says;
}

static pnut_mesh_provider_error_code_t
glue_known_channels(FAR void *arg, FAR const char *mesh,
                    FAR const pnut_mesh_provider_known_request_t *in,
                    FAR pnut_mesh_provider_known_channels_t *out)
{
  FAR struct lk_s *t = arg;

  lk_say(t, "channels?", mesh);
  t->known = *in;
  assert_true(all_zero(out, sizeof(*out)));
  out->channels_count          = 1;
  out->channels[0].has_channel = true;
  strcpy(out->channels[0].channel.id, CHANNEL);
  out->channels[0].key.size = 16;
  memset(out->channels[0].key.bytes, 0x5a, 16);
  out->next = 9;
  return t->says;
}

static void
glue_known_nodes(FAR void *arg, FAR const char *mesh,
                 FAR const pnut_mesh_provider_known_request_t *in,
                 FAR pnut_mesh_provider_known_nodes_t *out)
{
  FAR struct lk_s *t = arg;

  lk_say(t, "nodes?", mesh);
  t->known = *in;
  assert_true(all_zero(out, sizeof(*out)));
  out->nodes_count = 32;
  strcpy(out->nodes[31].id, NODE);
  out->nodes[31].kept = true;
  out->next = 40;
}

static pnut_mesh_provider_error_code_t
glue_heard(FAR void *arg, FAR const char *mesh,
           FAR const pnut_mesh_provider_heard_request_t *in)
{
  FAR struct lk_s *t = arg;

  lk_say(t, "heard", mesh);
  t->heard = *in;
  return t->says;
}

static pnut_mesh_provider_error_code_t
glue_received(FAR void *arg, FAR const char *mesh,
              FAR const pnut_mesh_provider_received_request_t *in)
{
  FAR struct lk_s *t = arg;

  lk_say(t, "text", mesh);
  t->text = *in;
  return t->says;
}

static void glue_report(FAR void *arg, FAR const char *mesh,
                        FAR const pnut_mesh_provider_report_request_t *in)
{
  FAR struct lk_s *t = arg;

  lk_say(t, "report", mesh);
  t->report = *in;
}

static void lk_later(FAR struct lk_s *t,
                     FAR const struct pnut_request_s *req)
{
  if (t->at_once)
    {
      mesh_link_answer(&t->link, req, t->says);
      return;
    }

  assert_true(t->nlater < 4);
  t->later[t->nlater++] = *req;
}

static void glue_keys(FAR void *arg, FAR const char *mesh,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_mesh_provider_keys_request_t *in)
{
  FAR struct lk_s *t = arg;

  lk_say(t, "keys", mesh);
  t->keys = *in;
  lk_later(t, req);
}

static void
glue_channels(FAR void *arg, FAR const char *mesh,
              FAR const struct pnut_request_s *req,
              FAR const pnut_mesh_provider_channels_request_t *in)
{
  FAR struct lk_s *t = arg;

  lk_say(t, "channels", mesh);
  t->list = *in;
  lk_later(t, req);
}

static const struct mesh_link_ops_s g_ops =
{
  .who            = glue_who,
  .may            = glue_may,
  .came           = glue_came,
  .gone           = glue_gone,
  .own_node       = glue_own_node,
  .known_channels = glue_known_channels,
  .known_nodes    = glue_known_nodes,
  .heard          = glue_heard,
  .received       = glue_received,
  .report         = glue_report,
  .keys           = glue_keys,
  .channels       = glue_channels
};

/* The providers */

static void lk_got(FAR struct lk_side_s *p, int status,
                   FAR const pnut_error_t *err)
{
  p->answers++;
  p->status = status;
  p->code   = err != NULL ? err->code : 0;
  p->wait_s = err != NULL ? err->wait_s : 0;
}

static void lk_attached(FAR struct pnut_mesh_provider_client_s *client,
                        int status,
                        FAR const pnut_mesh_provider_start_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct lk_side_s *p = arg;

  lk_got(p, status, err);
  memset(&p->start, 0, sizeof(p->start));
  if (out != NULL)
    {
      p->start = *out;
    }
}

static void lk_channels(FAR struct pnut_mesh_provider_client_s *client,
                        int status,
                        FAR const pnut_mesh_provider_known_channels_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct lk_side_s *p = arg;

  lk_got(p, status, err);
  if (out != NULL)
    {
      p->channels = *out;
    }
}

static void lk_nodes(FAR struct pnut_mesh_provider_client_s *client,
                     int status,
                     FAR const pnut_mesh_provider_known_nodes_t *out,
                     FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct lk_side_s *p = arg;

  lk_got(p, status, err);
  if (out != NULL)
    {
      p->nodes = *out;
    }
}

static void lk_done(FAR struct pnut_mesh_provider_client_s *client,
                    int status, FAR const pnut_mesh_provider_reply_t *out,
                    FAR const pnut_error_t *err, FAR void *arg)
{
  lk_got(arg, status, err);
}

static void lk_opened(FAR struct pnut_mesh_provider_client_s *client,
                      int status, FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct lk_side_s *p = arg;

  p->opened = status;
  p->code   = err != NULL ? err->code : 0;
}

static void lk_item(FAR struct pnut_mesh_provider_client_s *client,
                    int status, FAR const pnut_mesh_provider_order_t *item,
                    FAR void *arg)
{
  FAR struct lk_side_s *p = arg;

  if (item == NULL)
    {
      p->ended = status;
      return;
    }

  assert_true(p->nitems < LK_ITEMS);
  p->items[p->nitems++] = *item;
}

static void lk_up(FAR struct pnut_mesh_provider_client_s *client,
                  bool connected, FAR void *arg)
{
  FAR struct lk_side_s *p = arg;

  p->up = connected;
}

static void lk_connect(FAR struct lk_side_s *p)
{
  FAR struct lk_s *t = p->t;

  memset(p, 0, sizeof(*p));
  p->t      = t;
  p->opened = -1;
  p->ended  = -1;
  p->open   = true;
  assert_int_equal(pnut_mesh_provider_connect(t->loop, LK_SERVICE, lk_up, p,
                                              &p->client), 0);
}

static void lk_leave(FAR struct lk_side_s *p)
{
  pnut_mesh_provider_disconnect(&p->client);
  p->open = false;
}

/* A description that holds, of this provider */

static pnut_mesh_provider_attach_request_t lk_about(FAR const char *id)
{
  pnut_mesh_provider_attach_request_t in;

  memset(&in, 0, sizeof(in));
  strlcpy(in.id, id, sizeof(in.id));
  strcpy(in.network, "MeshCore");
  strcpy(in.tag, "MC");
  in.has_direct     = true;
  in.direct.max     = 160;
  in.direct.receipt = PNUT_MESH_PROVIDER_TEXTS_RECEIPT_ACKNOWLEDGED;
  in.has_group      = true;
  in.group.max      = 140;
  in.channels       = 32;
  in.texts          = 4;
  return in;
}

/* Requests that hold, the least of each */

static pnut_mesh_provider_own_node_request_t lk_own(FAR const char *id)
{
  pnut_mesh_provider_own_node_request_t in;

  memset(&in, 0, sizeof(in));
  strlcpy(in.id, id, sizeof(in.id));
  strcpy(in.node, "a");
  return in;
}

static pnut_mesh_provider_heard_request_t lk_heard(FAR const char *id)
{
  pnut_mesh_provider_heard_request_t in;

  memset(&in, 0, sizeof(in));
  strlcpy(in.id, id, sizeof(in.id));
  return in;
}

static pnut_mesh_provider_received_request_t
lk_received(FAR const char *peer, bool group)
{
  pnut_mesh_provider_received_request_t in;

  memset(&in, 0, sizeof(in));
  strlcpy(in.peer, peer, sizeof(in.peer));
  strcpy(in.text, "a");
  strcpy(in.key, "k");
  in.group = group;
  return in;
}

static pnut_mesh_provider_report_request_t lk_reports(void)
{
  pnut_mesh_provider_report_request_t in;

  memset(&in, 0, sizeof(in));
  in.order = 1;
  return in;
}

static pnut_mesh_provider_keys_request_t lk_key(FAR const char *channel,
                                                size_t size)
{
  pnut_mesh_provider_keys_request_t in;

  memset(&in, 0, sizeof(in));
  in.order    = 3;
  in.key.size = size;
  memset(in.key.bytes, 0x5a, size);
  strlcpy(in.channel, channel, sizeof(in.channel));
  return in;
}

static pnut_mesh_provider_channels_request_t lk_list(FAR const char *one,
                                                     FAR const char *two)
{
  pnut_mesh_provider_channels_request_t in;

  memset(&in, 0, sizeof(in));
  in.channels_count = 2;
  strlcpy(in.channels[0].id, one, sizeof(in.channels[0].id));
  strlcpy(in.channels[1].id, two, sizeof(in.channels[1].id));
  return in;
}

static void lk_ask(FAR struct lk_side_s *p,
                   FAR const pnut_mesh_provider_attach_request_t *in)
{
  assert_int_equal(pnut_mesh_provider_attach(&p->client, in, 0, lk_attached,
                                             p), 0);
}

static void lk_attach(FAR struct lk_side_s *p, FAR const char *id)
{
  pnut_mesh_provider_attach_request_t in = lk_about(id);

  p->t->caller = id;
  lk_ask(p, &in);
}

static void lk_orders(FAR struct lk_side_s *p, uint16_t credit)
{
  pnut_mesh_provider_orders_request_t in;

  memset(&in, 0, sizeof(in));
  p->opened = -1;
  p->ended  = -1;
  assert_int_equal(pnut_mesh_provider_orders(&p->client, &in, credit, 0,
                                             lk_opened, lk_item, p,
                                             &p->stream), 0);
}

static void lk_credit(FAR struct lk_side_s *p, uint16_t credit)
{
  assert_int_equal(pnut_mesh_provider_orders_credit(&p->client, p->stream,
                                                    credit), 0);
}

static void lk_ok(FAR struct lk_side_s *p)
{
  assert_int_equal(p->status, PNUT_STATUS_OK);
  p->status = -1;
}

static void lk_refused(FAR struct lk_side_s *p, uint32_t code)
{
  assert_int_not_equal(p->status, PNUT_STATUS_OK);
  assert_int_equal(p->code, code);
  p->status = -1;
}

/* The kinds of the orders that came since the last look, in their order,
 * ending with a zero; the last of them is returned
 */

static FAR const pnut_mesh_provider_order_t *
lk_kinds(FAR struct lk_side_s *p, FAR const int *kinds)
{
  int i;

  for (i = 0; kinds[i] != 0; i++)
    {
      if (p->seen + i >= p->nitems)
        {
          fail_msg("%d orders, no order %d", p->nitems - p->seen, i);
        }

      assert_int_equal(p->items[p->seen + i].which_kind, kinds[i]);
    }

  assert_int_equal(p->nitems - p->seen, i);
  p->seen = p->nitems;
  return i > 0 ? &p->items[p->nitems - 1] : NULL;
}

#define KINDS(...)  ((const int[]) { __VA_ARGS__, 0 })
#define NOTHING     ((const int[]) { 0 })

/* The layer's orders, called as it does: nothing calls back from inside */

#define LK_CALL(t, call) \
  do \
    { \
      (t)->inside = true; \
      assert_int_equal(call, 0); \
      (t)->inside = false; \
    } \
  while (0)

static uint32_t lk_text(FAR struct lk_s *t, FAR const char *text)
{
  uint32_t order = 0;

  LK_CALL(t, mesh_link_text(&t->link, MC, NODE, false, text, &order));
  assert_int_not_equal(order, 0);
  return order;
}

static void lk_answer(FAR struct lk_s *t,
                      pnut_mesh_provider_error_code_t code)
{
  struct pnut_request_s req;

  assert_true(t->nlater > 0);
  req = t->later[0];
  t->nlater--;
  memmove(&t->later[0], &t->later[1], t->nlater * sizeof(t->later[0]));
  t->inside = true;
  mesh_link_answer(&t->link, &req, code);
  t->inside = false;
}

/* The harness */

static void lk_next(FAR struct pnut_loop_s *loop,
                    FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct lk_s *t = arg;

  assert_int_equal(pnut_timer_start(loop, LK_ROUND_MS, 0, lk_next, t, NULL),
                   0);
  if (++t->round < LK_ROUNDS)
    {
      return;
    }

  t->round = 0;
  if (t->wait > 0)
    {
      t->wait--;
    }
  else if (t->steps[t->step] == NULL)
    {
      pnut_loop_stop(loop, 0);
    }
  else
    {
      t->steps[t->step++](t);
    }
}

/* So long that what is looked at each second was */

static void lk_look(FAR struct lk_s *t)
{
  t->wait = 1000 / LK_STEP_MS + 4;
}

static int lk_start(FAR struct pnut_module_s *module,
                    FAR struct pnut_loop_s *loop)
{
  FAR struct lk_s *t = (FAR struct lk_s *)
    ((FAR char *)module - offsetof(struct lk_s, module));
  struct mesh_link_config_s config;

  lk_states(t, true);
  assert_int_equal(mesh_who_open(&t->who, loop, LK_STATES), 0);

  memset(&config, 0, sizeof(config));
  config.service   = LK_SERVICE;
  config.conns     = 3;
  config.percaller = t->percaller;
  config.ops       = &g_ops;
  config.arg       = t;
  assert_int_equal(mesh_link_open(&t->link, module, &config), 0);

  lk_connect(&t->a);
  lk_connect(&t->b);
  t->round = -LK_ROUNDS;          /* The clients connect */
  assert_int_equal(pnut_timer_start(loop, 0, 0, lk_next, t, NULL), 0);
  pnut_module_ready(module);
  return 0;
}

static void lk_stop(FAR struct pnut_module_s *module,
                    FAR struct pnut_loop_s *loop)
{
  FAR struct lk_s *t = (FAR struct lk_s *)
    ((FAR char *)module - offsetof(struct lk_s, module));

  mesh_who_close(&t->who);
  mesh_link_close(&t->link);
  if (t->a.open)
    {
      lk_leave(&t->a);
    }

  if (t->b.open)
    {
      lk_leave(&t->b);
    }

  if (t->serving)
    {
      lk_states(t, false);
    }
}

static void lk_run(FAR struct lk_s *t, FAR const lk_step_t *steps)
{
  struct pnut_loop_config_s config;

  g_push = 0;
  pnut_loop_defaults(&config);
  config.rundir = t->dir;
  config.fds    = 32;
  assert_int_equal(pnut_loop_create(&config, &t->loop), 0);
  t->module.name  = "test";
  t->module.start = lk_start;
  t->module.stop  = lk_stop;
  t->steps        = steps;
  assert_int_equal(pnut_module_add(t->loop, &t->module), 0);
  assert_int_equal(pnut_loop_run(t->loop), 0);
  pnut_loop_destroy(t->loop);
}

static int setup(void **state)
{
  FAR struct lk_s *t = calloc(1, sizeof(*t));

  assert_non_null(t);
  strcpy(t->dir, "/tmp/pnut-link-XXXXXX");
  assert_non_null(mkdtemp(t->dir));
  assert_int_equal(programs_parse(&t->programs, LK_TABLE, strlen(LK_TABLE),
                                  NULL), 0);
  t->a.t    = t;
  t->b.t    = t;
  t->caller = MC;
  *state    = t;
  return 0;
}

static int teardown(void **state)
{
  FAR struct lk_s *t = *state;

  rmdir(t->dir);
  free(t);
  return 0;
}

/* The first steps of most: attached, with orders and credit enough */

static void on_attach(FAR struct lk_s *t)
{
  lk_attach(&t->a, MC);
}

static void on_orders(FAR struct lk_s *t)
{
  lk_ok(&t->a);
  lk_told(t, "may:mc came:mc");
  assert_true(mesh_link_attached(&t->link, MC));
  assert_false(mesh_link_attached(&t->link, MT));
  lk_orders(&t->a, 32);
}

static void on_stopped(FAR struct lk_s *t)
{
  assert_int_equal(t->a.opened, PNUT_STATUS_OK);
  lk_kinds(&t->a, KINDS(STOP));
  t->a.answers = 0;
}

/****************************************************************************
 * Name: test_link_attach
 *
 * Description:
 *   Attach.  A provider that may gets what the layer gives it, whole, and
 *   its key is wiped here then.  Refused: a program without the permission,
 *   a task that is no program's, an id that is another program's, a shell's
 *   command, whatever id it names; and while who calls is not known, or the
 *   layer's files are not, the provider is to ask again in a second.
 *
 ****************************************************************************/

static void at_ok(FAR struct lk_s *t)
{
  t->start.identity.size = 64;
  memset(t->start.identity.bytes, 0xa5, 64);
  strcpy(t->start.name, "Made up");
  t->start.advert_last = 11;
  t->start.advert_mesh = 12;
  t->start.text_last   = 13;
  lk_attach(&t->a, MC);
}

static void at_start(FAR struct lk_s *t)
{
  pnut_mesh_provider_attach_request_t in;

  lk_ok(&t->a);
  lk_told(t, "may:mc came:mc");
  assert_memory_equal(&t->a.start, &t->start, sizeof(t->start));
  assert_true(all_zero(&t->link.out, sizeof(t->link.out)));
  assert_string_equal(t->about.network, "MeshCore");
  assert_string_equal(t->about.tag, "MC");
  assert_int_equal(t->about.direct.max, 160);
  assert_int_equal(t->about.group.max, 140);
  assert_int_equal(t->about.channels, 32);
  assert_int_equal(t->about.texts, 4);

  /* Of a description that says nothing it hears only that it may not */

  memset(&in, 0, sizeof(in));
  strcpy(in.id, "org.example.chat");
  t->caller = "org.example.chat";
  lk_ask(&t->b, &in);
}

static void at_not_permitted(FAR struct lk_s *t)
{
  pnut_mesh_provider_attach_request_t in = lk_about(MC);

  lk_refused(&t->b, CODE_(PERMISSION));
  assert_int_equal(t->b.wait_s, 0);
  assert_true(t->known_caller);
  assert_string_equal(t->program, "org.example.chat");
  assert_false(t->told.shell);
  assert_false(t->told.permitted);

  t->caller = "org.example.mesh";
  lk_ask(&t->b, &in);
}

static void at_not_its_id(FAR struct lk_s *t)
{
  pnut_mesh_provider_attach_request_t in = lk_about("");

  lk_refused(&t->b, CODE_(BAD_ID));
  assert_true(t->told.permitted);

  t->shell = true;
  lk_ask(&t->b, &in);
}

static void at_shell(FAR struct lk_s *t)
{
  pnut_mesh_provider_attach_request_t in = lk_about(MC);

  lk_refused(&t->b, CODE_(BAD_ID));
  assert_true(t->told.shell);
  assert_true(t->told.permitted);
  assert_string_equal(t->program, "");
  lk_ask(&t->b, &in);
}

static void at_shell_named(FAR struct lk_s *t)
{
  lk_refused(&t->b, CODE_(BAD_ID));
  t->shell  = false;
  t->states = LK_NOBODY;
  lk_attach(&t->b, MC);
}

static void at_nobody(FAR struct lk_s *t)
{
  lk_refused(&t->b, CODE_(PERMISSION));
  assert_true(t->known_caller);
  assert_false(t->told.shell);
  assert_string_equal(t->program, "");
  t->states = LK_FAILS;
  lk_attach(&t->b, MC);
}

static void at_unknown(FAR struct lk_s *t)
{
  lk_refused(&t->b, CODE_(NOT_YET));
  assert_int_equal(t->b.wait_s, 1);
  assert_false(t->known_caller);
  lk_told(t, "");                 /* None of them came so far as its files */

  t->states = LK_TELLS;
  t->may    = CODE_(NOT_YET);
  lk_attach(&t->b, MT);
}

static void at_files(FAR struct lk_s *t)
{
  lk_refused(&t->b, CODE_(NOT_YET));
  assert_int_equal(t->b.wait_s, 1);
  lk_told(t, "may:mt");
  assert_false(mesh_link_attached(&t->link, MT));
  assert_true(mesh_link_attached(&t->link, MC));
}

static void test_link_attach(void **state)
{
  static const lk_step_t steps[] =
  {
    at_ok, at_start, at_not_permitted, at_not_its_id, at_shell,
    at_shell_named, at_nobody, at_unknown, at_files, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_digits
 *
 * Description:
 *   An id whose digits are another's, which the layer sees in the about
 *   record: refused, for good, and nothing that a Start would hold was made
 *   or sent.
 *
 ****************************************************************************/

static void dg_attach(FAR struct lk_s *t)
{
  t->start.identity.size = 64;
  memset(t->start.identity.bytes, 0xa5, 64);
  t->may = CODE_(BAD_ID);
  lk_attach(&t->a, "org.example.mesh");
}

static void dg_refused(FAR struct lk_s *t)
{
  lk_refused(&t->a, CODE_(BAD_ID));
  assert_int_equal(t->a.wait_s, 0);
  lk_told(t, "may:org.example.mesh");
  assert_true(all_zero(&t->a.start, sizeof(t->a.start)));
  assert_false(mesh_link_attached(&t->link, "org.example.mesh"));
  lk_orders(&t->a, 8);
}

static void dg_no_orders(FAR struct lk_s *t)
{
  assert_int_not_equal(t->a.opened, PNUT_STATUS_OK);
  assert_int_equal(t->a.code, CODE_(NOT_ATTACHED));
}

static void test_link_digits(void **state)
{
  static const lk_step_t steps[] =
  {
    dg_attach, dg_refused, dg_no_orders, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_described
 *
 * Description:
 *   A description that says too little for a transport in Messages, or more
 *   than one can be: refused, one after another.  What it says of texts at
 *   once is taken as far as the layer goes.
 *
 ****************************************************************************/

static bool ds_wrong(int row, FAR pnut_mesh_provider_attach_request_t *in)
{
  switch (row)
    {
      case 0:
        in->network[0] = '\0';
        return true;

      case 1:
        in->has_direct = false;
        in->has_group  = false;
        return true;

      case 2:
        in->direct.max = 0;
        return true;

      case 3:
        in->direct.max = 256;
        return true;

      case 4:
        in->group.max = 256;
        return true;

      case 5:
        in->group.receipt = (pnut_mesh_provider_texts_receipt_t)3;
        return true;

      case 6:
        in->direct.receipt = (pnut_mesh_provider_texts_receipt_t)9;
        return true;

      case 7:
        strcpy(in->tag, "MCOR");
        return true;

      case 8:
        in->channels = 33;
        return true;

      case 9:
        in->texts = 0;
        return true;

      default:
        return false;
    }
}

static void ds_next(FAR struct lk_s *t)
{
  pnut_mesh_provider_attach_request_t in = lk_about(MC);

  if (t->row > 0)
    {
      if (t->a.code != CODE_(BAD_DESCRIPTION))
        {
          fail_msg("row %d: %d, %u", t->row - 1, t->a.status,
                   (unsigned)t->a.code);
        }

      lk_refused(&t->a, CODE_(BAD_DESCRIPTION));
      lk_told(t, "");
    }

  if (ds_wrong(t->row++, &in))
    {
      t->step--;
    }
  else
    {
      strcpy(in.tag, "\xc5\x81\xc3\xb3\xc5\xbc");   /* 3 letters, 6 bytes */
      in.has_group  = false;
      in.group.max  = 0;
      in.texts      = 1000;
      in.direct.max = 255;
      in.channels   = 0;
    }

  lk_ask(&t->a, &in);
}

static void ds_least(FAR struct lk_s *t)
{
  lk_ok(&t->a);
  lk_told(t, "may:mc came:mc");
  assert_int_equal(t->about.texts, MESH_LINK_TEXTS);
}

static void test_link_described(void **state)
{
  static const lk_step_t steps[] =
  {
    ds_next, ds_least, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_who_waits
 *
 * Description:
 *   Requests that wait for who sent them: as many at once as Service states
 *   takes, one more refused at once, to be sent again.  Service states goes:
 *   each is refused the same way, and once it is back they are answered.  No
 *   body stays in memory.  One whose connection closed meanwhile is told to
 *   nobody.
 *
 ****************************************************************************/

static void wh_many(FAR struct lk_s *t)
{
  int i;

  t->states = LK_HOLDS;
  for (i = 0; i < MESH_WHO_ASKS; i++)
    {
      lk_attach(&t->a, MC);
    }
}

static void wh_one_more(FAR struct lk_s *t)
{
  assert_int_equal(t->nheld, MESH_WHO_ASKS);
  assert_int_equal(t->a.answers, 0);
  lk_attach(&t->b, MC);
}

static void wh_goes(FAR struct lk_s *t)
{
  assert_int_equal(t->nheld, MESH_WHO_ASKS);
  lk_refused(&t->b, CODE_(NOT_YET));
  assert_int_equal(t->b.wait_s, 1);
  lk_states(t, false);
}

static void wh_away(FAR struct lk_s *t)
{
  assert_int_equal(t->a.answers, MESH_WHO_ASKS);
  assert_int_equal(t->ntold, MESH_WHO_ASKS);
  assert_false(t->known_caller);
  lk_refused(&t->a, CODE_(NOT_YET));
  assert_int_equal(t->a.wait_s, 1);
  lk_attach(&t->b, MC);
}

static void wh_back(FAR struct lk_s *t)
{
  int i;

  assert_int_equal(t->ntold, MESH_WHO_ASKS);    /* It could not be asked */
  lk_refused(&t->b, CODE_(NOT_YET));
  for (i = 0; i < MESH_WHO_ASKS; i++)
    {
      assert_false(t->who.asks[i].used);
      assert_true(all_zero(&t->who.asks[i].in, sizeof(t->who.asks[i].in)));
    }

  lk_told(t, "");
  lk_states(t, true);
  lk_look(t);                     /* Its client comes back */
}

static void wh_again(FAR struct lk_s *t)
{
  t->states = LK_HOLDS;
  lk_attach(&t->a, MC);
}

static void wh_leaves(FAR struct lk_s *t)
{
  assert_int_equal(t->nheld, 1);
  assert_false(all_zero(&t->who.asks[0].in, sizeof(t->who.asks[0].in)));
  lk_leave(&t->a);
}

static void wh_release(FAR struct lk_s *t)
{
  t->ntold = 0;
  lk_release(t);
}

static void wh_nobody(FAR struct lk_s *t)
{
  pnut_mesh_provider_attach_request_t in = lk_about(MC);

  assert_int_equal(t->ntold, 0);
  assert_true(all_zero(&t->who.asks[0].in, sizeof(t->who.asks[0].in)));
  assert_false(t->who.asks[0].used);
  lk_told(t, "");

  /* Nor would the provider come if it were told */

  mesh_link_told(&t->link, &t->who.asks[0].req, &in, MC, true);
  lk_told(t, "");
  assert_false(mesh_link_attached(&t->link, MC));
}

static void test_link_who_waits(void **state)
{
  static const lk_step_t steps[] =
  {
    wh_many, wh_one_more, wh_goes, wh_away, wh_back, wh_again, wh_leaves,
    wh_release, wh_nobody, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_newer
 *
 * Description:
 *   A provider that attaches while its older connection is still there: the
 *   older is gone first, its orders end, and only then the new one comes;
 *   one that is refused changes nothing.  From then on the older connection
 *   is nobody's, and its end is told to nobody.  What was kept for the older
 *   is not given to the newer.
 *
 ****************************************************************************/

static void nw_refused(FAR struct lk_s *t)
{
  lk_kinds(&t->a, KINDS(STOP));
  t->may = CODE_(NOT_YET);
  lk_attach(&t->b, MC);
}

static void nw_stays(FAR struct lk_s *t)
{
  lk_refused(&t->b, CODE_(NOT_YET));
  lk_told(t, "may:mc");
  assert_true(mesh_link_attached(&t->link, MC));
  t->may = CODE_(NONE);
  lk_text(t, "to the older");
  lk_attach(&t->b, MC);
}

static void nw_attach(FAR struct lk_s *t)
{
  pnut_mesh_provider_heard_request_t in = lk_heard(NODE);

  lk_ok(&t->b);
  lk_kinds(&t->a, KINDS(TEXT));
  assert_int_equal(t->a.ended, PNUT_STATUS_ENDED);
  lk_told(t, "may:mc gone:mc came:mc");
  assert_true(mesh_link_attached(&t->link, MC));
  assert_int_equal(pnut_mesh_provider_heard(&t->a.client, &in, 0, lk_done,
                                            &t->a), 0);
  lk_orders(&t->b, 8);
}

static void nw_older(FAR struct lk_s *t)
{
  lk_refused(&t->a, CODE_(NOT_ATTACHED));
  lk_kinds(&t->b, KINDS(STOP));
  lk_told(t, "");
  lk_leave(&t->a);
  lk_look(t);
}

static void nw_end(FAR struct lk_s *t)
{
  lk_told(t, "");
  assert_true(mesh_link_attached(&t->link, MC));
  lk_text(t, "to the newer");
}

static void nw_newer(FAR struct lk_s *t)
{
  assert_string_equal(lk_kinds(&t->b, KINDS(TEXT))->kind.text.text,
                      "to the newer");
}

static void test_link_newer(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, on_orders, nw_refused, nw_stays, nw_attach, nw_older, nw_end,
    nw_newer, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_anew
 *
 * Description:
 *   A provider that attaches anew on the connection it has: the same, gone
 *   and come, and its orders begin again with whether it runs, which it has
 *   to be told again.  So it is with another id: a connection is one
 *   provider's.
 *
 ****************************************************************************/

static void an_run(FAR struct lk_s *t)
{
  lk_kinds(&t->a, KINDS(STOP));
  LK_CALL(t, mesh_link_run(&t->link, MC));
  lk_text(t, "before");
  lk_attach(&t->a, MC);
}

static void an_again(FAR struct lk_s *t)
{
  lk_ok(&t->a);
  lk_kinds(&t->a, KINDS(RUN, TEXT));
  assert_int_equal(t->a.ended, PNUT_STATUS_ENDED);
  lk_told(t, "may:mc gone:mc came:mc");
  lk_text(t, "after");
  lk_orders(&t->a, 8);
}

static void an_orders(FAR struct lk_s *t)
{
  assert_string_equal(lk_kinds(&t->a, KINDS(STOP, TEXT))->kind.text.text,
                      "after");
  lk_attach(&t->a, MT);
}

static void an_another(FAR struct lk_s *t)
{
  lk_ok(&t->a);
  lk_told(t, "may:mt gone:mc came:mt");
  assert_false(mesh_link_attached(&t->link, MC));
  assert_true(mesh_link_attached(&t->link, MT));
}

/* Gone without a word, and not seen yet as another comes: told first */

static void an_leaves(FAR struct lk_s *t)
{
  lk_leave(&t->a);
}

static void an_other_comes(FAR struct lk_s *t)
{
  lk_told(t, "");
  lk_attach(&t->b, MC);
}

static void an_told(FAR struct lk_s *t)
{
  lk_ok(&t->b);
  lk_told(t, "may:mc gone:mt came:mc");
}

static void test_link_anew(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, on_orders, an_run, an_again, an_orders, an_another, an_leaves,
    an_other_comes, an_told, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_gone
 *
 * Description:
 *   A provider goes: with its connection, by ending its orders, or before it
 *   had any, which is found at the next look, a second after it attached,
 *   and then after twice as long each time; until then whoever has its place
 *   among the connections is not taken for it.  Told once each time, and
 *   orders for it are refused.
 *
 ****************************************************************************/

static void gn_leaves(FAR struct lk_s *t)
{
  lk_kinds(&t->a, KINDS(STOP));
  lk_leave(&t->a);
}

static void gn_told(FAR struct lk_s *t)
{
  uint32_t order = 77;

  lk_told(t, "gone:mc");
  assert_false(mesh_link_attached(&t->link, MC));
  assert_int_equal(mesh_link_run(&t->link, MC), -ENOTCONN);
  assert_int_equal(mesh_link_stop(&t->link, MC), -ENOTCONN);
  assert_int_equal(mesh_link_text(&t->link, MC, NODE, false, "a", &order),
                   -ENOTCONN);
  assert_int_equal(mesh_link_make_keys(&t->link, MC, &order), -ENOTCONN);
  assert_int_equal(mesh_link_give_up(&t->link, MC, 1), -ENOTCONN);
  assert_int_equal(mesh_link_stored(&t->link, MC, "k", true), -ENOTCONN);
  assert_int_equal(mesh_link_nodes_changed(&t->link, MC), -ENOTCONN);
  assert_int_equal(order, 77);
  lk_attach(&t->b, MC);
}

static void gn_orders(FAR struct lk_s *t)
{
  lk_ok(&t->b);
  lk_told(t, "may:mc came:mc");
  lk_orders(&t->b, 8);
}

static void gn_cancels(FAR struct lk_s *t)
{
  lk_kinds(&t->b, KINDS(STOP));
  assert_int_equal(pnut_mesh_provider_orders_cancel(&t->b.client,
                                                    t->b.stream), 0);
}

static void gn_cancelled(FAR struct lk_s *t)
{
  lk_told(t, "gone:mc");
  lk_orders(&t->b, 8);
}

static void gn_without(FAR struct lk_s *t)
{
  assert_int_equal(t->b.code, CODE_(NOT_ATTACHED));
  lk_attach(&t->b, MC);
  lk_look(t);                     /* It is still there at the first look */
}

static void gn_leaves_early(FAR struct lk_s *t)
{
  lk_ok(&t->b);
  lk_told(t, "may:mc came:mc");
  assert_int_equal(t->link.due, 2000);
  lk_leave(&t->b);
}

static void gn_not_told(FAR struct lk_s *t)
{
  lk_told(t, "");
  assert_false(mesh_link_attached(&t->link, MC));

  /* Two more, one of them in its connection's place */

  lk_connect(&t->a);
  lk_connect(&t->b);
}

static void gn_strangers(FAR struct lk_s *t)
{
  pnut_mesh_provider_heard_request_t in = lk_heard(NODE);

  assert_true(t->a.up && t->b.up);
  assert_int_equal(pnut_mesh_provider_heard(&t->a.client, &in, 0, lk_done,
                                            &t->a), 0);
  assert_int_equal(pnut_mesh_provider_heard(&t->b.client, &in, 0, lk_done,
                                            &t->b), 0);
}

static void gn_nobodys(FAR struct lk_s *t)
{
  lk_told(t, "");
  lk_refused(&t->a, CODE_(NOT_ATTACHED));
  lk_refused(&t->b, CODE_(NOT_ATTACHED));
  t->wait = 2000 / LK_STEP_MS;
}

static void gn_found(FAR struct lk_s *t)
{
  lk_told(t, "gone:mc");
  assert_null(t->link.timer);     /* Nothing more to look after */
}

static void test_link_gone(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, on_orders, gn_leaves, gn_told, gn_orders, gn_cancels,
    gn_cancelled, gn_without, gn_leaves_early, gn_not_told, gn_strangers,
    gn_nobodys, gn_found, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_fails_inside
 *
 * Description:
 *   A connection found closed as an order is given: whoever gives it is not
 *   told that the provider is gone from inside that call, but right after;
 *   and none is given meanwhile.
 *
 ****************************************************************************/

static void fi_text(FAR struct lk_s *t)
{
  uint32_t order = 0;
  int ret;

  lk_kinds(&t->a, KINDS(STOP));
  lk_leave(&t->a);
  t->inside = true;
  ret = mesh_link_text(&t->link, MC, NODE, false, "into nothing", &order);
  assert_false(mesh_link_attached(&t->link, MC));
  assert_int_equal(mesh_link_run(&t->link, MC), -ENOTCONN);
  t->inside = false;
  assert_int_equal(ret, 0);
  assert_int_not_equal(order, 0);
  lk_told(t, "");
}

static void fi_told(FAR struct lk_s *t)
{
  lk_told(t, "gone:mc");
}

static void test_link_fails_inside(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, on_orders, fi_text, fi_told, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_orders
 *
 * Description:
 *   Each kind of order as the provider has it, in the order they were made,
 *   with numbers that are never zero nor given twice, to another provider
 *   either.  Run and stop are sent when they change alone.
 *
 ****************************************************************************/

static void or_all(FAR struct lk_s *t)
{
  FAR struct mesh_link_s *link = &t->link;

  lk_kinds(&t->a, KINDS(STOP));
  LK_CALL(t, mesh_link_stop(link, MC));
  LK_CALL(t, mesh_link_run(link, MC));
  LK_CALL(t, mesh_link_run(link, MC));
  LK_CALL(t, mesh_link_text(link, MC, CHANNEL, true, "a\nb",
                            &t->order[0]));
  LK_CALL(t, mesh_link_add_channel(link, MC, &t->order[1]));
  LK_CALL(t, mesh_link_remove_channel(link, MC, CHANNEL, &t->order[2]));
  LK_CALL(t, mesh_link_advertise(link, MC, true, &t->order[3]));
  LK_CALL(t, mesh_link_advertise(link, MC, false, &t->order[4]));
  LK_CALL(t, mesh_link_make_keys(link, MC, &t->order[5]));
  LK_CALL(t, mesh_link_nodes_changed(link, MC));
  LK_CALL(t, mesh_link_give_up(link, MC, t->order[0]));
  LK_CALL(t, mesh_link_stored(link, MC, "d:01:02", true));
  LK_CALL(t, mesh_link_stop(link, MC));
  lk_attach(&t->b, MT);
}

static void or_came(FAR struct lk_s *t)
{
  FAR const pnut_mesh_provider_order_t *o = &t->a.items[t->a.seen];
  int i;

  lk_kinds(&t->a, KINDS(RUN, TEXT, ADD, REMOVE, ADVERTISE, ADVERTISE,
                        MAKE_KEYS, NODES, GIVE_UP, STORED, STOP));
  assert_int_equal(o[1].kind.text.order, t->order[0]);
  assert_string_equal(o[1].kind.text.peer, CHANNEL);
  assert_true(o[1].kind.text.group);
  assert_string_equal(o[1].kind.text.text, "a\nb");
  assert_int_equal(o[2].kind.add_channel.order, t->order[1]);
  assert_int_equal(o[3].kind.remove_channel.order, t->order[2]);
  assert_string_equal(o[3].kind.remove_channel.id, CHANNEL);
  assert_int_equal(o[4].kind.advertise.order, t->order[3]);
  assert_true(o[4].kind.advertise.neighbours);
  assert_int_equal(o[5].kind.advertise.order, t->order[4]);
  assert_false(o[5].kind.advertise.neighbours);
  assert_int_equal(o[6].kind.make_keys.order, t->order[5]);
  assert_int_equal(o[8].kind.give_up.order, t->order[0]);
  assert_string_equal(o[9].kind.stored.key, "d:01:02");
  assert_true(o[9].kind.stored.kept);

  t->link.number = UINT32_MAX - 1;
  LK_CALL(t, mesh_link_text(&t->link, MT, "!0123abcd", false, "x",
                            &t->order[6]));
  LK_CALL(t, mesh_link_text(&t->link, MC, NODE, false, "y", &t->order[7]));
  assert_int_equal(t->order[6], UINT32_MAX);
  assert_int_equal(t->order[7], 1);
  for (i = 0; i < 6; i++)
    {
      assert_int_not_equal(t->order[i], 0);
      assert_int_equal(t->order[i], t->order[0] + i);
    }
}

static void or_two(FAR struct lk_s *t)
{
  lk_kinds(&t->a, KINDS(TEXT));
  assert_int_equal(t->b.nitems, 0);
  lk_told(t, "may:mt came:mt");
}

static void test_link_orders(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, on_orders, or_all, or_came, or_two, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_kept
 *
 * Description:
 *   Orders made before the provider opened its Orders, and while it gives no
 *   credit, are kept.  The first is always run or stop; then what became of
 *   the texts that came goes before texts, and all others in their order.
 *   Each unit of credit brings one.
 *
 ****************************************************************************/

static void kp_before(FAR struct lk_s *t)
{
  lk_ok(&t->a);
  lk_told(t, "may:mc came:mc");
  LK_CALL(t, mesh_link_add_channel(&t->link, MC, &t->order[0]));
  LK_CALL(t, mesh_link_run(&t->link, MC));
  lk_text(t, "one");
  LK_CALL(t, mesh_link_stored(&t->link, MC, "k1", true));
  lk_text(t, "two");
  lk_orders(&t->a, 0);
}

static void kp_none(FAR struct lk_s *t)
{
  assert_int_equal(t->a.opened, PNUT_STATUS_OK);
  lk_kinds(&t->a, NOTHING);
  LK_CALL(t, mesh_link_stored(&t->link, MC, "k2", false));
  LK_CALL(t, mesh_link_stored(&t->link, MC, "k3", true));
  LK_CALL(t, mesh_link_stored(&t->link, MC, "k3", false));
  LK_CALL(t, mesh_link_nodes_changed(&t->link, MC));
  LK_CALL(t, mesh_link_nodes_changed(&t->link, MC));
  lk_credit(&t->a, 1);
}

static void kp_first(FAR struct lk_s *t)
{
  lk_kinds(&t->a, KINDS(RUN));
  lk_credit(&t->a, 3);
}

static void kp_stored(FAR struct lk_s *t)
{
  FAR const pnut_mesh_provider_order_t *o = &t->a.items[t->a.seen];

  lk_kinds(&t->a, KINDS(STORED, STORED, STORED));
  assert_string_equal(o[0].kind.stored.key, "k1");
  assert_true(o[0].kind.stored.kept);
  assert_string_equal(o[1].kind.stored.key, "k2");
  assert_false(o[1].kind.stored.kept);
  assert_string_equal(o[2].kind.stored.key, "k3");
  assert_false(o[2].kind.stored.kept);
  LK_CALL(t, mesh_link_stored(&t->link, MC, "k4", true));
  lk_credit(&t->a, 1);
}

static void kp_before_texts(FAR struct lk_s *t)
{
  lk_kinds(&t->a, KINDS(STORED));
  lk_credit(&t->a, 9);
}

static void kp_rest(FAR struct lk_s *t)
{
  FAR const pnut_mesh_provider_order_t *o = &t->a.items[t->a.seen];

  lk_kinds(&t->a, KINDS(ADD, TEXT, TEXT, NODES));
  assert_string_equal(o[1].kind.text.text, "one");
  assert_string_equal(o[2].kind.text.text, "two");
}

static void test_link_kept(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, kp_before, kp_none, kp_first, kp_stored, kp_before_texts,
    kp_rest, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_kept_over
 *
 * Description:
 *   Kept orders that are over before the provider has them.  A text given up
 *   goes without a word, one the provider has is given up there, once.  Run
 *   that never went is taken back; a stop never is, since it ends what the
 *   provider has, and ends the kept texts too, but no other order.
 *
 ****************************************************************************/

static void ov_open(FAR struct lk_s *t)
{
  lk_ok(&t->a);
  lk_told(t, "may:mc came:mc");
  lk_text(t, "to one at rest");
  LK_CALL(t, mesh_link_stop(&t->link, MC));
  LK_CALL(t, mesh_link_run(&t->link, MC));
  t->order[0] = lk_text(t, "had");
  t->order[1] = lk_text(t, "over");
  t->order[2] = lk_text(t, "kept");
  LK_CALL(t, mesh_link_give_up(&t->link, MC, t->order[1]));
  lk_orders(&t->a, 2);
}

static void ov_given_up(FAR struct lk_s *t)
{
  assert_string_equal(lk_kinds(&t->a, KINDS(RUN, TEXT))->kind.text.text,
                      "had");
  LK_CALL(t, mesh_link_give_up(&t->link, MC, t->order[0]));
  LK_CALL(t, mesh_link_give_up(&t->link, MC, t->order[0]));
  lk_credit(&t->a, 8);
}

static void ov_stop(FAR struct lk_s *t)
{
  FAR const pnut_mesh_provider_order_t *o = &t->a.items[t->a.seen];

  lk_kinds(&t->a, KINDS(TEXT, GIVE_UP));
  assert_string_equal(o[0].kind.text.text, "kept");
  assert_int_equal(o[1].kind.give_up.order, t->order[0]);
  lk_credit(&t->a, 0);

  /* Six of its credit are left: used up, so that all is kept again */

  for (t->row = 0; t->row < 6; t->row++)
    {
      LK_CALL(t, mesh_link_give_up(&t->link, MC, 1000 + t->row));
    }
}

static void ov_no_credit(FAR struct lk_s *t)
{
  lk_kinds(&t->a, KINDS(GIVE_UP, GIVE_UP, GIVE_UP, GIVE_UP, GIVE_UP,
                        GIVE_UP));
  lk_text(t, "before the stop");
  LK_CALL(t, mesh_link_give_up(&t->link, MC, t->order[2]));
  LK_CALL(t, mesh_link_advertise(&t->link, MC, true, &t->order[3]));
  LK_CALL(t, mesh_link_stop(&t->link, MC));
  LK_CALL(t, mesh_link_run(&t->link, MC));
  lk_text(t, "between");
  LK_CALL(t, mesh_link_stop(&t->link, MC));
  LK_CALL(t, mesh_link_run(&t->link, MC));
  lk_text(t, "after");
  lk_credit(&t->a, 8);
}

static void ov_after(FAR struct lk_s *t)
{
  assert_string_equal(lk_kinds(&t->a, KINDS(ADVERTISE, STOP, RUN, TEXT))->
                      kind.text.text, "after");
  LK_CALL(t, mesh_link_stop(&t->link, MC));
}

static void ov_told(FAR struct lk_s *t)
{
  lk_kinds(&t->a, KINDS(STOP));
}

static void test_link_kept_over(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, ov_open, ov_given_up, ov_stop, ov_no_credit, ov_after,
    ov_told, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_first_order
 *
 * Description:
 *   Orders is open, but the first order waits for credit: it says what is so
 *   when it goes, and stays the first.  A stop said to a provider at rest
 *   ends the kept texts all the same.
 *
 ****************************************************************************/

static void fo_open(FAR struct lk_s *t)
{
  lk_ok(&t->a);
  lk_told(t, "may:mc came:mc");
  lk_text(t, "none of it");
  LK_CALL(t, mesh_link_stop(&t->link, MC));
  lk_orders(&t->a, 0);
}

static void fo_changes(FAR struct lk_s *t)
{
  LK_CALL(t, mesh_link_run(&t->link, MC));
  lk_text(t, "nor this");
  LK_CALL(t, mesh_link_stored(&t->link, MC, "k1", true));
  LK_CALL(t, mesh_link_stop(&t->link, MC));
  LK_CALL(t, mesh_link_add_channel(&t->link, MC, &t->order[0]));
  LK_CALL(t, mesh_link_run(&t->link, MC));
  lk_credit(&t->a, 8);
}

static void fo_run(FAR struct lk_s *t)
{
  lk_kinds(&t->a, KINDS(RUN, STORED, ADD));
}

static void test_link_first_order(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, fo_open, fo_changes, fo_run, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_full
 *
 * Description:
 *   As much as is kept: 8 texts, 6 of the other orders, 8 texts to give up,
 *   each refused past that while the others still have their place; and of
 *   what became of the texts that came, the last 16.  All of it is given at
 *   last.  Ids and texts that no order can hold are refused.
 *
 ****************************************************************************/

static void fl_fill(FAR struct lk_s *t)
{
  FAR struct mesh_link_s *link = &t->link;
  char big[300];
  char key[16];
  uint32_t order;
  int i;

  lk_ok(&t->a);
  lk_told(t, "may:mc came:mc");
  for (i = 0; i < MESH_LINK_TEXTS; i++)
    {
      lk_text(t, "a text");
      LK_CALL(t, mesh_link_give_up(link, MC, 1000 + i));
    }

  for (i = 0; i < MESH_LINK_CHANGES; i++)
    {
      LK_CALL(t, i % 2 == 0 ? mesh_link_add_channel(link, MC, &order) :
                              mesh_link_make_keys(link, MC, &order));
    }

  order = 77;
  assert_int_equal(mesh_link_text(link, MC, NODE, false, "one", &order),
                   -EBUSY);
  assert_int_equal(mesh_link_give_up(link, MC, 999), -EBUSY);
  assert_int_equal(mesh_link_add_channel(link, MC, &order), -EBUSY);
  assert_int_equal(mesh_link_remove_channel(link, MC, CHANNEL, &order),
                   -EBUSY);
  assert_int_equal(mesh_link_advertise(link, MC, true, &order), -EBUSY);
  assert_int_equal(mesh_link_make_keys(link, MC, &order), -EBUSY);
  assert_int_equal(order, 77);
  LK_CALL(t, mesh_link_nodes_changed(link, MC));

  for (i = 0; i < MESH_LINK_STORED + 2; i++)
    {
      snprintf(key, sizeof(key), "k%d", i);
      LK_CALL(t, mesh_link_stored(link, MC, key, true));
    }

  memset(big, 'x', sizeof(big));
  big[256] = '\0';
  assert_int_equal(mesh_link_text(link, MC, NODE, false, big, &order),
                   -EINVAL);
  assert_int_equal(mesh_link_text(link, MC, NODE, false, "", &order),
                   -EINVAL);
  assert_int_equal(mesh_link_text(link, MC, "", false, "a", &order),
                   -EINVAL);
  big[65] = '\0';
  assert_int_equal(mesh_link_text(link, MC, big, false, "a", &order),
                   -EINVAL);
  assert_int_equal(mesh_link_stored(link, MC, big, true), -EINVAL);
  assert_int_equal(mesh_link_stored(link, MC, "", true), -EINVAL);
  big[23] = '\0';
  assert_int_equal(mesh_link_remove_channel(link, MC, big, &order),
                   -EINVAL);
  assert_int_equal(mesh_link_remove_channel(link, MC, "", &order), -EINVAL);

  lk_orders(&t->a, 0);
}

static void fl_changes(FAR struct lk_s *t)
{
  LK_CALL(t, mesh_link_run(&t->link, MC));
  lk_credit(&t->a, 50);
}

static void fl_all(FAR struct lk_s *t)
{
  FAR struct lk_side_s *a = &t->a;
  int texts = 0;
  int i;

  assert_int_equal(a->nitems, 1 + 16 + 8 + 8 + 6 + 1);
  assert_int_equal(a->items[0].which_kind, RUN);
  assert_int_equal(a->items[1].which_kind, STORED);
  assert_string_equal(a->items[1].kind.stored.key, "k2");
  assert_int_equal(a->items[16].which_kind, STORED);
  assert_string_equal(a->items[16].kind.stored.key, "k17");
  for (i = 17; i < a->nitems; i++)
    {
      texts += a->items[i].which_kind == TEXT;
    }

  assert_int_equal(texts, 8);
  lk_text(t, "room again");
}

static void test_link_full(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, fl_fill, fl_changes, fl_all, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_no_room
 *
 * Description:
 *   An order that finds no room on the provider's connection, which nothing
 *   announces when it comes: given again by itself, in its place.
 *
 ****************************************************************************/

static void nr_text(FAR struct lk_s *t)
{
  lk_kinds(&t->a, KINDS(STOP));
  g_push = -EBUSY;
  lk_text(t, "one");
  lk_text(t, "two");
  t->wait = 10;                   /* Past the first try again */
}

static void nr_none(FAR struct lk_s *t)
{
  lk_kinds(&t->a, NOTHING);
  g_push  = 0;
  t->wait = 10;
}

static void nr_came(FAR struct lk_s *t)
{
  assert_string_equal(lk_kinds(&t->a, KINDS(TEXT, TEXT))->kind.text.text,
                      "two");
  assert_null(t->link.timer);
}

static void test_link_no_room(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, on_orders, nr_text, nr_none, nr_came, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_hangs
 *
 * Description:
 *   A provider that gave credit and reads nothing any more: its orders are
 *   tried again after twice as long each time, not five times a second for
 *   as long as it hangs, and a new order does not bring that back.  Once it
 *   reads, which its credit tells, it has them at once, whatever the wait
 *   was; and the next time there is no room the waits begin anew.  They grow
 *   to MESH_LINK_WAIT_MAX and no further.
 *
 ****************************************************************************/

static void hg_text(FAR struct lk_s *t)
{
  lk_kinds(&t->a, KINDS(STOP));
  g_push   = -EBUSY;
  g_pushes = 0;
  lk_text(t, "one");
  t->wait = 1600 / LK_STEP_MS;    /* Past the tries at 200, 600, 1400 ms */
}

static void hg_reads(FAR struct lk_s *t)
{
  assert_in_range(g_pushes, 4, 5);
  lk_text(t, "two");
  assert_true(t->link.due >= 1600);
  g_push = 0;
  lk_credit(&t->a, 1);
}

static void hg_came(FAR struct lk_s *t)
{
  assert_string_equal(lk_kinds(&t->a, KINDS(TEXT, TEXT))->kind.text.text,
                      "two");
}

/* This step again until something is so */

static bool hg_until(FAR struct lk_s *t, bool so)
{
  if (!so)
    {
      assert_true(++t->row < 8000 / LK_STEP_MS);
      t->step--;
    }

  return so;
}

static void hg_anew(FAR struct lk_s *t)
{
  if (hg_until(t, t->link.timer == NULL))   /* It found nothing to give */
    {
      g_push   = -EBUSY;
      g_pushes = 0;
      lk_text(t, "three");
      assert_int_equal(t->link.due, 200);
    }
}

static void hg_most(FAR struct lk_s *t)
{
  if (hg_until(t, g_pushes >= 2))
    {
      assert_int_equal(t->link.due, 400);
      t->link.wait = MESH_LINK_WAIT_MAX - 1;
    }
}

static void hg_end(FAR struct lk_s *t)
{
  if (hg_until(t, g_pushes >= 3))
    {
      assert_int_equal(t->link.due, MESH_LINK_WAIT_MAX);
    }
}

static void test_link_hangs(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, on_orders, hg_text, hg_reads, hg_came, hg_anew, hg_most,
    hg_end, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_not_put_off
 *
 * Description:
 *   One provider hangs, and orders for it come all the time; another left
 *   before it had its orders.  The look that finds it gone is not put off by
 *   the first one's orders.
 *
 ****************************************************************************/

static void po_other(FAR struct lk_s *t)
{
  lk_kinds(&t->a, KINDS(STOP));
  lk_attach(&t->b, MT);
}

static void po_leaves(FAR struct lk_s *t)
{
  lk_ok(&t->b);
  lk_told(t, "may:mt came:mt");
  lk_leave(&t->b);
  g_push = -EBUSY;
}

static void po_orders(FAR struct lk_s *t)
{
  char key[8];

  snprintf(key, sizeof(key), "k%d", t->row);
  LK_CALL(t, mesh_link_stored(&t->link, MC, key, true));
  if (++t->row < 400 / LK_STEP_MS)
    {
      t->step--;
    }
}

static void po_told(FAR struct lk_s *t)
{
  lk_told(t, "gone:mt");
}

static void test_link_not_put_off(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, on_orders, po_other, po_leaves, po_orders, po_told, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_waits
 *
 * Description:
 *   The wait of one provider and that of another: one that attaches does not
 *   make the wait of one without room longer, and telling that one is gone
 *   is no look at the others.
 *
 ****************************************************************************/

static void wt_both(FAR struct lk_s *t)
{
  lk_kinds(&t->a, KINDS(STOP));
  g_push = -EBUSY;
  lk_text(t, "one");
  lk_attach(&t->b, MT);
}

static void wt_shorter(FAR struct lk_s *t)
{
  if (hg_until(t, t->link.due != 200))
    {
      lk_ok(&t->b);
      lk_told(t, "may:mt came:mt");
      assert_int_equal(t->link.due, 400);
    }
}

static void wt_leaves(FAR struct lk_s *t)
{
  g_push = 0;
  lk_leave(&t->a);
  lk_text(t, "into nothing");
  assert_int_equal(t->link.due, 0);
  t->order[0] = t->link.wait;
}

static void wt_told(FAR struct lk_s *t)
{
  lk_told(t, "gone:mc");
  assert_int_equal(t->link.due, t->order[0]);
}

static void test_link_waits(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, on_orders, wt_both, wt_shorter, wt_leaves, wt_told, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_not_given
 *
 * Description:
 *   An order that cannot be given at all, by a fault of the layer's own.
 *   Nobody would ever report it, so its provider counts as gone: not from
 *   inside the call, and none is given meanwhile.  Its orders end, so it
 *   attaches anew, and all goes on.
 *
 ****************************************************************************/

static void ng_text(FAR struct lk_s *t)
{
  uint32_t order = 0;

  lk_kinds(&t->a, KINDS(STOP));
  g_push = -EINVAL;
  LK_CALL(t, mesh_link_text(&t->link, MC, NODE, false, "one", &order));
  assert_int_not_equal(order, 0);
  assert_false(mesh_link_attached(&t->link, MC));
  assert_int_equal(mesh_link_text(&t->link, MC, NODE, false, "two", &order),
                   -ENOTCONN);
  g_push = 0;
  lk_told(t, "");
}

static void ng_told(FAR struct lk_s *t)
{
  lk_told(t, "gone:mc");
  lk_kinds(&t->a, NOTHING);
  assert_int_equal(t->a.ended, PNUT_STATUS_INTERNAL);
  assert_null(t->link.timer);
  lk_attach(&t->a, MC);
}

static void ng_anew(FAR struct lk_s *t)
{
  lk_ok(&t->a);
  lk_told(t, "may:mc came:mc");
  lk_text(t, "three");
  lk_orders(&t->a, 8);
}

static void ng_goes_on(FAR struct lk_s *t)
{
  assert_string_equal(lk_kinds(&t->a, KINDS(STOP, TEXT))->kind.text.text,
                      "three");
  lk_told(t, "");
}

static void test_link_not_given(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, on_orders, ng_text, ng_told, ng_anew, ng_goes_on, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_calls
 *
 * Description:
 *   What a provider says and asks, handed on with its mesh, and answered
 *   with the layer's word.  A node's id comes in the form it is kept in, a
 *   kind not known is not said, a text from a node has no sender's name, and
 *   a channel's key is wiped here once it was given.
 *
 ****************************************************************************/

static void cl_own(FAR struct lk_s *t)
{
  pnut_mesh_provider_own_node_request_t in;

  lk_kinds(&t->a, KINDS(STOP));
  memset(&in, 0, sizeof(in));
  strcpy(in.id, NODE_CAPS);
  strcpy(in.node, "0123");
  strcpy(in.name, "M-0123");
  in.group_max   = 255;
  in.advert_last = 1;
  in.advert_mesh = 2;
  in.text_last   = 3;
  assert_int_equal(pnut_mesh_provider_own_node(&t->a.client, &in, 0, lk_done,
                                               &t->a), 0);
}

static void cl_channels(FAR struct lk_s *t)
{
  pnut_mesh_provider_known_request_t in;

  lk_ok(&t->a);
  lk_told(t, "own:mc");
  assert_string_equal(t->own.id, NODE);
  assert_string_equal(t->own.name, "M-0123");
  assert_int_equal(t->own.group_max, 255);
  assert_int_equal(t->own.advert_last, 1);
  assert_int_equal(t->own.advert_mesh, 2);
  assert_int_equal(t->own.text_last, 3);

  memset(&in, 0, sizeof(in));
  in.from  = 4;
  in.order = 5;
  assert_int_equal(pnut_mesh_provider_known_channels(&t->a.client, &in, 0,
                                                     lk_channels, &t->a),
                   0);
}

static void cl_channels_refused(FAR struct lk_s *t)
{
  pnut_mesh_provider_known_request_t in;

  lk_ok(&t->a);
  lk_told(t, "channels?:mc");
  assert_int_equal(t->known.from, 4);
  assert_int_equal(t->known.order, 5);
  assert_int_equal(t->a.channels.channels_count, 1);
  assert_string_equal(t->a.channels.channels[0].channel.id, CHANNEL);
  assert_int_equal(t->a.channels.channels[0].key.size, 16);
  assert_int_equal(t->a.channels.channels[0].key.bytes[15], 0x5a);
  assert_int_equal(t->a.channels.next, 9);
  assert_true(all_zero(&t->link.out, sizeof(t->link.out)));

  memset(&in, 0, sizeof(in));
  t->says = CODE_(INVALID);
  assert_int_equal(pnut_mesh_provider_known_channels(&t->a.client, &in, 0,
                                                     lk_channels, &t->a),
                   0);
}

static void cl_nodes(FAR struct lk_s *t)
{
  pnut_mesh_provider_known_request_t in;

  lk_refused(&t->a, CODE_(INVALID));
  lk_told(t, "channels?:mc");
  assert_true(all_zero(&t->link.out, sizeof(t->link.out)));
  t->says = CODE_(NONE);

  memset(&in, 0, sizeof(in));
  in.from = 32;
  assert_int_equal(pnut_mesh_provider_known_nodes(&t->a.client, &in, 0,
                                                  lk_nodes, &t->a), 0);
}

static void cl_heard(FAR struct lk_s *t)
{
  pnut_mesh_provider_heard_request_t in;

  lk_ok(&t->a);
  lk_told(t, "nodes?:mc");
  assert_int_equal(t->known.from, 32);
  assert_int_equal(t->a.nodes.nodes_count, 32);
  assert_string_equal(t->a.nodes.nodes[31].id, NODE);
  assert_true(t->a.nodes.nodes[31].kept);
  assert_int_equal(t->a.nodes.next, 40);

  memset(&in, 0, sizeof(in));
  strcpy(in.id, NODE_CAPS);
  strcpy(in.name, "Hill");
  in.kind         = PNUT_MESH_NODE_KIND_MESH_NODE_REPEATER;
  in.announced    = 7;
  in.has_hops     = true;
  in.hops         = 3;
  in.has_rssi_dbm = true;
  in.rssi_dbm     = -101;
  assert_int_equal(pnut_mesh_provider_heard(&t->a.client, &in, 0, lk_done,
                                            &t->a), 0);
}

static void cl_kind(FAR struct lk_s *t)
{
  pnut_mesh_provider_heard_request_t in;

  lk_ok(&t->a);
  lk_told(t, "heard:mc");
  assert_string_equal(t->heard.id, NODE);
  assert_string_equal(t->heard.name, "Hill");
  assert_int_equal(t->heard.kind, PNUT_MESH_NODE_KIND_MESH_NODE_REPEATER);
  assert_int_equal(t->heard.announced, 7);
  assert_true(t->heard.has_hops);
  assert_int_equal(t->heard.hops, 3);
  assert_true(t->heard.has_rssi_dbm);
  assert_int_equal(t->heard.rssi_dbm, -101);
  assert_false(t->heard.has_snr_cdb);

  memset(&in, 0, sizeof(in));
  strcpy(in.id, NODE);
  in.kind = (pnut_mesh_node_kind_t)5;
  assert_int_equal(pnut_mesh_provider_heard(&t->a.client, &in, 0, lk_done,
                                            &t->a), 0);
}

static void cl_text(FAR struct lk_s *t)
{
  pnut_mesh_provider_received_request_t in;

  lk_ok(&t->a);
  lk_told(t, "heard:mc");
  assert_int_equal(t->heard.kind, PNUT_MESH_NODE_KIND_MESH_NODE_UNKNOWN);

  memset(&in, 0, sizeof(in));
  strcpy(in.peer, NODE_CAPS);
  strcpy(in.sender, "Somebody");
  strcpy(in.text, "a\tb\n\xc5\xbc");
  strcpy(in.key, "d:01:02");
  in.sent        = 8;
  in.has_snr_cdb = true;
  in.snr_cdb     = -250;
  t->says        = CODE_(FULL);
  assert_int_equal(pnut_mesh_provider_received(&t->a.client, &in, 0, lk_done,
                                               &t->a), 0);
}

static void cl_group(FAR struct lk_s *t)
{
  pnut_mesh_provider_received_request_t in;

  lk_refused(&t->a, CODE_(FULL));
  lk_told(t, "text:mc");
  assert_string_equal(t->text.peer, NODE);
  assert_string_equal(t->text.sender, "");
  assert_string_equal(t->text.text, "a\tb\n\xc5\xbc");
  assert_string_equal(t->text.key, "d:01:02");
  assert_int_equal(t->text.sent, 8);
  assert_true(t->text.has_snr_cdb);
  assert_int_equal(t->text.snr_cdb, -250);
  assert_false(t->text.has_hops);
  t->says = CODE_(NONE);

  memset(&in, 0, sizeof(in));
  strcpy(in.peer, CHANNEL);
  in.group = true;
  strcpy(in.sender, "Somebody");
  strcpy(in.text, "hello");
  strcpy(in.key, "c:01:02");
  assert_int_equal(pnut_mesh_provider_received(&t->a.client, &in, 0, lk_done,
                                               &t->a), 0);
}

static void cl_report(FAR struct lk_s *t)
{
  pnut_mesh_provider_report_request_t in;

  lk_ok(&t->a);
  lk_told(t, "text:mc");
  assert_string_equal(t->text.peer, CHANNEL);
  assert_true(t->text.group);
  assert_string_equal(t->text.sender, "Somebody");

  /* A reason of a later interface is handed on: the layer has a word for
   * any other
   */

  memset(&in, 0, sizeof(in));
  in.order  = 1234;
  in.result = PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_FAILED;
  in.reason = (pnut_mesh_provider_report_request_reason_t)99;
  in.wait_s = 60;
  in.how    = PNUT_MESH_PROVIDER_TEXTS_RECEIPT_REPEATED;
  strcpy(in.channel, CHANNEL);
  assert_int_equal(pnut_mesh_provider_report(&t->a.client, &in, 0, lk_done,
                                             &t->a), 0);
}

static void cl_reported(FAR struct lk_s *t)
{
  lk_ok(&t->a);
  lk_told(t, "report:mc");
  assert_int_equal(t->report.order, 1234);
  assert_int_equal(t->report.result,
                   PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_FAILED);
  assert_int_equal(t->report.reason, 99);
  assert_int_equal(t->report.wait_s, 60);
  assert_int_equal(t->report.how,
                   PNUT_MESH_PROVIDER_TEXTS_RECEIPT_REPEATED);
  assert_string_equal(t->report.channel, CHANNEL);
  lk_orders(&t->a, 8);            /* A second one */
}

static void cl_one_stream(FAR struct lk_s *t)
{
  assert_int_equal(t->a.opened, PNUT_STATUS_BUSY);
  assert_true(mesh_link_attached(&t->link, MC));
  lk_told(t, "");
}

static void test_link_calls(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, on_orders, cl_own, cl_channels, cl_channels_refused, cl_nodes,
    cl_heard, cl_kind, cl_text, cl_group, cl_report, cl_reported,
    cl_one_stream, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_not_attached
 *
 * Description:
 *   Every call but Attach on a connection that attached nobody, while the
 *   provider is attached on another: refused, and the layer hears of none.
 *
 ****************************************************************************/

static bool na_call(FAR struct lk_side_s *p, int row)
{
  static const pnut_mesh_provider_known_request_t known;
  FAR struct pnut_mesh_provider_client_s *c = &p->client;
  pnut_mesh_provider_own_node_request_t own = lk_own(NODE);
  pnut_mesh_provider_heard_request_t heard = lk_heard(NODE);
  pnut_mesh_provider_received_request_t text = lk_received(NODE, false);
  pnut_mesh_provider_report_request_t report = lk_reports();
  pnut_mesh_provider_keys_request_t keys = lk_key("", 64);
  pnut_mesh_provider_channels_request_t channels = lk_list("a", "b");

  switch (row)
    {
      case 0:
        return pnut_mesh_provider_own_node(c, &own, 0, lk_done, p) == 0;

      case 1:
        return pnut_mesh_provider_known_channels(c, &known, 0, lk_channels,
                                                 p) == 0;

      case 2:
        return pnut_mesh_provider_known_nodes(c, &known, 0, lk_nodes,
                                              p) == 0;

      case 3:
        return pnut_mesh_provider_heard(c, &heard, 0, lk_done, p) == 0;

      case 4:
        return pnut_mesh_provider_received(c, &text, 0, lk_done, p) == 0;

      case 5:
        return pnut_mesh_provider_report(c, &report, 0, lk_done, p) == 0;

      case 6:
        return pnut_mesh_provider_keys(c, &keys, 0, lk_done, p) == 0;

      case 7:
        return pnut_mesh_provider_channels(c, &channels, 0, lk_done, p) == 0;

      default:
        return false;
    }
}

static void na_next(FAR struct lk_s *t)
{
  if (t->row > 0)
    {
      assert_int_equal(t->b.answers, t->row);
      lk_refused(&t->b, CODE_(NOT_ATTACHED));
      lk_told(t, "");
    }

  if (na_call(&t->b, t->row++))
    {
      t->step--;
    }
}

static void na_orders(FAR struct lk_s *t)
{
  assert_int_equal(t->row, 9);
  lk_orders(&t->b, 8);
}

static void na_refused(FAR struct lk_s *t)
{
  assert_int_not_equal(t->b.opened, PNUT_STATUS_OK);
  assert_int_equal(t->b.code, CODE_(NOT_ATTACHED));
  assert_true(mesh_link_attached(&t->link, MC));
}

static void test_link_not_attached(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, on_orders, on_stopped, na_next, na_orders, na_refused, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_strings
 *
 * Description:
 *   Every string of a provider's requests, with each kind of bytes that are
 *   no text: refused, and nothing of it reaches the layer.  A tab and a new
 *   line are right in a text alone.  The same places with a text that holds
 *   are taken.  Meshtastic's provider, since any string may be a node's id
 *   there.  And an id that is none of MeshCore's, from MeshCore's.
 *
 ****************************************************************************/

static const char *const g_broken[] =
{
  "\xff", "a\x80", "\xc3", "\xc0\xaf", "\xc1\xbf", "\xe0\x80\x80",
  "\xe0\x9f\xbf", "\xe2\x82", "\xe2\x82" "a", "\xe2" "a\xac", "\xed\xa0\x80",
  "\xed\xbf\xbf", "\xf0\x80\x80\x80", "\xf0\x8f\xbf\xbf", "\xf0\x9f\x98",
  "\xf4\x90\x80\x80", "\xf5\x80\x80\x80", "\x01", "\x1b[7m", "\x1f", "a\r",
  "\x7f", "\xc2\x80", "\xc2\x9f", "\t", "a\nb"
};

#define BROKEN       (int)(sizeof(g_broken) / sizeof(g_broken[0]))
#define BROKEN_LINES (BROKEN - 2)  /* Without the two that a text may have */

static const char *const g_whole[] =
{
  "a", "\xc2\xa0", "\xdf\xbf", "\xe0\xa0\x80", "\xed\x9f\xbf",
  "\xee\x80\x80", "\xef\xbf\xbd", "\xf0\x90\x80\x80", "\xf4\x8f\xbf\xbf",
  "~", " "
};

#define WHOLE        (int)(sizeof(g_whole) / sizeof(g_whole[0]))

enum st_field_e
{
  ST_OWN_ID = 0,
  ST_OWN_NODE,
  ST_OWN_NAME,
  ST_HEARD_ID,
  ST_HEARD_NAME,
  ST_TEXT_PEER,
  ST_TEXT_GROUP,
  ST_TEXT_SENDER,
  ST_TEXT_KEY,
  ST_TEXT_TEXT,
  ST_REPORT_CHANNEL,
  ST_KEYS_CHANNEL,
  ST_CHANNELS_ID,
  ST_CHANNELS_NAME,
  ST_ATTACH_NETWORK,
  ST_ATTACH_TAG,
  ST_FIELDS
};

static void st_send(FAR struct lk_side_s *p, int field, FAR const char *text)
{
  FAR struct pnut_mesh_provider_client_s *c = &p->client;
  pnut_mesh_provider_attach_request_t about = lk_about(MT);
  pnut_mesh_provider_own_node_request_t own = lk_own("a");
  pnut_mesh_provider_heard_request_t heard = lk_heard("a");
  pnut_mesh_provider_received_request_t in = lk_received("a", false);
  pnut_mesh_provider_report_request_t report = lk_reports();
  pnut_mesh_provider_keys_request_t keys = lk_key("", 32);
  pnut_mesh_provider_channels_request_t channels = lk_list("c", "b");
  int ret = 0;

  switch (field)
    {
      case ST_OWN_ID:
      case ST_OWN_NODE:
      case ST_OWN_NAME:
        strcpy(field == ST_OWN_ID ? own.id :
               field == ST_OWN_NODE ? own.node : own.name, text);
        ret = pnut_mesh_provider_own_node(c, &own, 0, lk_done, p);
        break;

      case ST_HEARD_ID:
      case ST_HEARD_NAME:
        strcpy(field == ST_HEARD_ID ? heard.id : heard.name, text);
        ret = pnut_mesh_provider_heard(c, &heard, 0, lk_done, p);
        break;

      case ST_TEXT_GROUP:
      case ST_TEXT_SENDER:
        in.group = true;

        /* Fall through */

      case ST_TEXT_PEER:
      case ST_TEXT_KEY:
      case ST_TEXT_TEXT:
        strcpy(field == ST_TEXT_SENDER ? in.sender :
               field == ST_TEXT_KEY ? in.key :
               field == ST_TEXT_TEXT ? in.text : in.peer, text);
        ret = pnut_mesh_provider_received(c, &in, 0, lk_done, p);
        break;

      case ST_REPORT_CHANNEL:
        strcpy(report.channel, text);
        ret = pnut_mesh_provider_report(c, &report, 0, lk_done, p);
        break;

      case ST_KEYS_CHANNEL:
        strcpy(keys.channel, text);
        ret = pnut_mesh_provider_keys(c, &keys, 0, lk_done, p);
        break;

      case ST_CHANNELS_ID:
      case ST_CHANNELS_NAME:
        strcpy(field == ST_CHANNELS_ID ? channels.channels[1].id :
               channels.channels[1].name, text);
        ret = pnut_mesh_provider_channels(c, &channels, 0, lk_done, p);
        break;

      case ST_ATTACH_NETWORK:
      case ST_ATTACH_TAG:
        strcpy(field == ST_ATTACH_TAG ? about.tag : about.network, text);
        ret = pnut_mesh_provider_attach(c, &about, 0, lk_attached, p);
        break;
    }

  assert_int_equal(ret, 0);
}

static void st_attach(FAR struct lk_s *t)
{
  lk_attach(&t->a, MT);
}

static void st_begin(FAR struct lk_s *t)
{
  lk_ok(&t->a);
  lk_told(t, "may:mt came:mt");
  t->at_once = true;
}

/* A row of strings in every place, one place after another, as many at a
 * step as may be under way: whether there are more
 */

static bool st_rows(FAR struct lk_s *t, FAR const char *const *rows, int all,
                    int lines)
{
  int count = t->field == ST_TEXT_TEXT ? lines : all;

  if (t->row >= count)
    {
      t->row = 0;
      t->field++;
      count = t->field == ST_TEXT_TEXT ? lines : all;
    }

  if (t->field == ST_FIELDS)
    {
      t->field = 0;
      return false;
    }

  t->a.answers = 0;
  t->a.status  = -1;
  t->words[0]  = '\0';
  for (t->sent = 0; t->sent < 8 && t->row < count; t->sent++)
    {
      st_send(&t->a, t->field, rows[t->row++]);
    }

  t->step--;
  return true;
}

static void st_broken(FAR struct lk_s *t)
{
  if (t->sent > 0)
    {
      assert_int_equal(t->a.answers, t->sent);
      assert_int_equal(t->a.code, t->field >= ST_ATTACH_NETWORK ?
                       CODE_(BAD_DESCRIPTION) : CODE_(INVALID));
      if (t->words[0] != '\0')
        {
          fail_msg("place %d, before row %d: %s", t->field, t->row,
                   t->words);
        }
    }

  if (!st_rows(t, g_broken, BROKEN, BROKEN_LINES))
    {
      t->sent = 0;
    }
}

static void st_whole(FAR struct lk_s *t)
{
  int said = 0;
  int i;

  for (i = 0; t->words[i] != '\0'; i++)
    {
      said += t->words[i] == ':' && strncmp(&t->words[i], ":mt", 3) == 0;
    }

  if (t->sent > 0)
    {
      assert_int_equal(t->a.answers, t->sent);
      if (said < t->sent || t->a.status != PNUT_STATUS_OK)
        {
          fail_msg("place %d, before row %d: %d, %s", t->field, t->row,
                   t->a.status, t->words);
        }
    }

  st_rows(t, g_whole, WHOLE, WHOLE);
}

static void st_mc(FAR struct lk_s *t)
{
  t->row = 0;
  lk_attach(&t->b, MC);
}

static void st_mc_id(FAR struct lk_s *t)
{
  static const char *const ids[] =
  {
    "", "0123",
    "g123456789abcdef0123456789abcdeffedcba9876543210fedcba9876543210",
    "123456789abcdef0123456789abcdeffedcba9876543210fedcba9876543210"
  };

  if (t->row == 0)
    {
      lk_ok(&t->b);
    }
  else
    {
      assert_int_equal(t->b.answers, 3);
      lk_refused(&t->b, CODE_(INVALID));
      lk_told(t, "");
    }

  t->words[0]  = '\0';
  t->b.answers = 0;
  if (t->row < 4)
    {
      st_send(&t->b, ST_OWN_ID, ids[t->row]);
      st_send(&t->b, ST_HEARD_ID, ids[t->row]);
      st_send(&t->b, ST_TEXT_PEER, ids[t->row]);
      t->row++;
      t->step--;
    }
}

static void test_link_strings(void **state)
{
  static const lk_step_t steps[] =
  {
    st_attach, st_begin, st_broken, st_whole, st_mc, st_mc_id, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_too_long
 *
 * Description:
 *   Each string and list one longer than its field: refused before anything
 *   of it is read, as a request that does not parse.  As long as the field
 *   allows, it is read.
 *
 ****************************************************************************/

struct tl_field_s
{
  uint16_t method;
  uint8_t outer;                  /* The field it is inside of, or 0 */
  uint8_t field;
  uint16_t max;                   /* The longest it may be */
};

#define TL_FIELD(method, outer, field, max) \
  { PNUT_MESH_PROVIDER_##method, outer, field, max }

static const struct tl_field_s g_long[] =
{
  TL_FIELD(ATTACH, 0, 1, 63),
  TL_FIELD(ATTACH, 0, 2, 32),
  TL_FIELD(ATTACH, 0, 3, 12),
  TL_FIELD(OWN_NODE, 0, 1, 64),
  TL_FIELD(OWN_NODE, 0, 2, 12),
  TL_FIELD(OWN_NODE, 0, 3, 40),
  TL_FIELD(HEARD, 0, 1, 64),
  TL_FIELD(HEARD, 0, 2, 40),
  TL_FIELD(RECEIVED, 0, 1, 64),
  TL_FIELD(RECEIVED, 0, 3, 64),
  TL_FIELD(RECEIVED, 0, 4, 255),
  TL_FIELD(RECEIVED, 0, 6, 64),
  TL_FIELD(REPORT, 0, 5, 22),
  TL_FIELD(KEYS, 0, 2, 22),
  TL_FIELD(KEYS, 0, 3, 64),
  TL_FIELD(CHANNELS, 1, 1, 22),
  TL_FIELD(CHANNELS, 1, 2, 32)
};

#define LONG  (int)(sizeof(g_long) / sizeof(g_long[0]))

static size_t tl_field(FAR uint8_t *out, uint8_t field, size_t len)
{
  size_t n = 0;

  out[n++] = (uint8_t)(field << 3 | 2);
  if (len > 127)
    {
      out[n++] = (uint8_t)(len & 0x7f) | 0x80;
      len >>= 7;
    }

  out[n++] = (uint8_t)len;
  return n;
}

static void tl_answer(FAR struct pnut_client_s *client, int status,
                      FAR const uint8_t *payload, uint16_t len,
                      FAR void *arg)
{
  FAR struct lk_side_s *p = arg;

  p->answers++;
  p->status = status;
  p->code   = len;                /* A detail, or none */
}

static void tl_send(FAR struct lk_s *t, uint16_t method,
                    FAR const uint8_t *buf, size_t len)
{
  assert_int_equal(pnut_call(t->a.client.client, PNUT_MESH_PROVIDER_IFACE,
                             method, 1, buf, (uint16_t)len, 0, tl_answer,
                             &t->a), 0);
}

static void tl_next(FAR struct lk_s *t)
{
  FAR const struct tl_field_s *f = &g_long[t->row / 2];
  uint8_t buf[400];
  size_t len;
  size_t n = 0;

  if (t->row > 0)
    {
      assert_int_equal(t->a.answers, 1);
      if ((t->row - 1) % 2 == 0)
        {
          if (t->a.status != PNUT_STATUS_INVALID || t->a.code != 0 ||
              t->words[0] != '\0')
            {
              fail_msg("too long %d: %d, %s", (t->row - 1) / 2, t->a.status,
                       t->words);
            }
        }
      else if (t->a.status == PNUT_STATUS_INVALID && t->a.code == 0)
        {
          fail_msg("not too long %d", (t->row - 1) / 2);
        }
    }

  t->a.answers = 0;
  t->words[0]  = '\0';
  if (t->row == 2 * LONG)
    {
      return;
    }

  len = f->max + (t->row % 2 == 0 ? 1 : 0);
  if (f->outer != 0)
    {
      n = tl_field(buf, f->outer, len + (len > 127 ? 3 : 2));
    }

  n += tl_field(&buf[n], f->field, len);
  memset(&buf[n], 'a', len);
  tl_send(t, f->method, buf, n + len);
  t->row++;
  t->step--;
}

static void tl_channels(FAR struct lk_s *t)
{
  uint8_t buf[33 * 5];
  int i;

  for (i = 0; i < 33; i++)
    {
      buf[5 * i]     = 1 << 3 | 2;
      buf[5 * i + 1] = 3;
      buf[5 * i + 2] = 1 << 3 | 2;
      buf[5 * i + 3] = 1;
      buf[5 * i + 4] = (uint8_t)('A' + i);
    }

  t->a.answers = 0;
  tl_send(t, PNUT_MESH_PROVIDER_CHANNELS, buf,
          sizeof(buf) - (t->row > 2 * LONG ? 5 : 0));
  t->row++;
}

static void tl_too_many(FAR struct lk_s *t)
{
  assert_int_equal(t->a.answers, 1);
  assert_int_equal(t->a.status, PNUT_STATUS_INVALID);
  lk_told(t, "");
  tl_channels(t);
}

static void tl_most(FAR struct lk_s *t)
{
  lk_ok(&t->a);
  lk_told(t, "channels:mc");
  assert_int_equal(t->list.channels_count, 32);
}

static void test_link_too_long(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, on_orders, on_stopped, tl_next, tl_channels, tl_too_many,
    tl_most, NULL
  };

  FAR struct lk_s *t = *state;

  t->at_once = true;
  lk_run(t, steps);
}

/****************************************************************************
 * Name: test_link_sizes
 *
 * Description:
 *   Keys, lists and numbers that do not hold: a key of no bytes, a channel's
 *   that is too long, a list with a channel twice or without an id, an
 *   unknown kind of channel, of result and of receipt, more of a text than
 *   there is.  The first is said in the log and the rest are counted.
 *
 ****************************************************************************/

static bool sz_call(FAR struct lk_side_s *p, int row)
{
  FAR struct pnut_mesh_provider_client_s *c = &p->client;
  pnut_mesh_provider_own_node_request_t own = lk_own(NODE);
  pnut_mesh_provider_received_request_t text = lk_received(CHANNEL, true);
  pnut_mesh_provider_report_request_t report = lk_reports();
  pnut_mesh_provider_keys_request_t keys = lk_key(CHANNEL, 0);
  pnut_mesh_provider_channels_request_t channels = lk_list("a", "b");

  switch (row)
    {
      case 0:
        keys.key.size = 33;
        return pnut_mesh_provider_keys(c, &keys, 0, lk_done, p) == 0;

      case 1:
        return pnut_mesh_provider_keys(c, &keys, 0, lk_done, p) == 0;

      case 2:
        keys.channel[0] = '\0';
        return pnut_mesh_provider_keys(c, &keys, 0, lk_done, p) == 0;

      case 3:
        strcpy(channels.channels[1].id, "a");
        return pnut_mesh_provider_channels(c, &channels, 0, lk_done, p) == 0;

      case 4:
        channels.channels[0].id[0] = '\0';
        return pnut_mesh_provider_channels(c, &channels, 0, lk_done, p) == 0;

      case 5:
        channels.channels[1].kind = (pnut_mesh_channel_kind_t)3;
        return pnut_mesh_provider_channels(c, &channels, 0, lk_done, p) == 0;

      case 6:
        report.result = (pnut_mesh_provider_report_request_result_t)4;
        return pnut_mesh_provider_report(c, &report, 0, lk_done, p) == 0;

      case 7:
        report.how = (pnut_mesh_provider_texts_receipt_t)3;
        return pnut_mesh_provider_report(c, &report, 0, lk_done, p) == 0;

      case 8:
        own.group_max = 256;
        return pnut_mesh_provider_own_node(c, &own, 0, lk_done, p) == 0;

      case 9:
        text.key[0] = '\0';
        return pnut_mesh_provider_received(c, &text, 0, lk_done, p) == 0;

      case 10:
        text.peer[0] = '\0';
        return pnut_mesh_provider_received(c, &text, 0, lk_done, p) == 0;

      default:
        return false;
    }
}

static void sz_next(FAR struct lk_s *t)
{
  if (t->row > 0)
    {
      if (t->a.answers != 1 || t->a.code != CODE_(INVALID))
        {
          fail_msg("row %d: %d, %u", t->row - 1, t->a.status,
                   (unsigned)t->a.code);
        }

      lk_told(t, "");
      assert_int_equal(t->link.sides[0].broken, t->row);
    }

  t->a.answers = 0;
  if (sz_call(&t->a, t->row++))
    {
      t->step--;
    }
}

static void test_link_sizes(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, on_orders, on_stopped, sz_next, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_cleaned
 *
 * Description:
 *   Whatever bytes come from the air, what MeshCore's provider makes of them
 *   for a text and for a name is taken: a check stricter than its own would
 *   drop what it has put right.
 *
 ****************************************************************************/

static void cn_next(FAR struct lk_s *t)
{
  pnut_mesh_provider_received_request_t in;
  uint8_t raw[120];
  size_t n;
  size_t k;
  int i;

  if (t->row > 0)
    {
      assert_int_equal(t->a.answers, 6);
      assert_int_equal(t->a.status, PNUT_STATUS_OK);
      assert_int_equal(t->link.sides[0].broken, 0);
      t->words[0]  = '\0';
      t->a.answers = 0;
    }

  if (t->row == 30)
    {
      return;
    }

  for (i = 0; i < 6; i++)
    {
      /* Half of the rounds: bytes that often begin or go on a character */

      n = (size_t)rand() % sizeof(raw);
      for (k = 0; k < n; k++)
        {
          raw[k] = (uint8_t)rand();
          if (t->row % 2 == 0)
            {
              raw[k] = k % 2 == 0 ? 0xc0 | (raw[k] & 0x3f) :
                                    0x80 | (raw[k] & 0x3f);
            }
        }

      memset(&in, 0, sizeof(in));
      strcpy(in.peer, CHANNEL);
      in.group = true;
      strcpy(in.key, "k");
      mc_text_clean(raw, n, true, in.text, sizeof(in.text));
      mc_text_clean(raw, n, false, in.sender, sizeof(in.sender));
      assert_int_equal(pnut_mesh_provider_received(&t->a.client, &in, 0,
                                                   lk_done, &t->a), 0);
    }

  t->row++;
  t->step--;
}

static void test_link_cleaned(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, on_orders, on_stopped, cn_next, NULL
  };

  FAR struct lk_s *t = *state;

  srand(1);
  lk_run(t, steps);
}

/****************************************************************************
 * Name: test_link_later
 *
 * Description:
 *   Keys and Channels are answered when the layer says so, each with its
 *   word.  One identity is saved at a time.  A new one that was saved ends
 *   the kept texts, as it ends those the provider has; one that failed, and
 *   a channel's key, end none.
 *
 ****************************************************************************/

static void lt_keys(FAR struct lk_side_s *p, FAR const char *channel)
{
  pnut_mesh_provider_keys_request_t in =
    lk_key(channel, channel[0] == '\0' ? 64 : 32);

  assert_int_equal(pnut_mesh_provider_keys(&p->client, &in, 0, lk_done, p),
                   0);
}

static void lt_channel(FAR struct lk_s *t)
{
  pnut_mesh_provider_channels_request_t in = lk_list(CHANNEL, "ch:2");

  strcpy(in.channels[0].name, "#made-up");
  in.channels[0].kind = PNUT_MESH_CHANNEL_KIND_NAMED;
  lk_ok(&t->a);
  lk_told(t, "may:mc came:mc");
  t->a.answers = 0;
  lk_orders(&t->a, 1);
  lt_keys(&t->a, CHANNEL);
  assert_int_equal(pnut_mesh_provider_channels(&t->a.client, &in, 0, lk_done,
                                               &t->a), 0);
}

static void lt_waits(FAR struct lk_s *t)
{
  lk_kinds(&t->a, KINDS(STOP));
  lk_told(t, "keys:mc channels:mc");
  assert_int_equal(t->a.answers, 0);
  assert_string_equal(t->keys.channel, CHANNEL);
  assert_int_equal(t->keys.key.size, 32);
  assert_int_equal(t->keys.key.bytes[31], 0x5a);
  assert_int_equal(t->list.channels_count, 2);
  assert_string_equal(t->list.channels[0].name, "#made-up");
  assert_int_equal(t->list.channels[0].kind, 1);
  lk_text(t, "kept");
  lk_answer(t, CODE_(NONE));
  lk_answer(t, CODE_(STORE));
}

static void lt_answered(FAR struct lk_s *t)
{
  assert_int_equal(t->a.answers, 2);
  lk_refused(&t->a, CODE_(STORE));
  t->a.answers = 0;
  lt_keys(&t->a, "");
  lt_keys(&t->a, "");
}

static void lt_one(FAR struct lk_s *t)
{
  lk_told(t, "keys:mc");
  assert_int_equal(t->a.answers, 1);
  assert_int_equal(t->a.status, PNUT_STATUS_BUSY);
  lk_answer(t, CODE_(KEYS_LOST));
}

static void lt_failed(FAR struct lk_s *t)
{
  lk_refused(&t->a, CODE_(KEYS_LOST));
  assert_int_equal(t->link.sides[0].norders, 1);
  lt_keys(&t->a, "");
}

static void lt_saved(FAR struct lk_s *t)
{
  lk_told(t, "keys:mc");
  LK_CALL(t, mesh_link_advertise(&t->link, MC, true, &t->order[0]));
  lk_answer(t, CODE_(NONE));
  lk_text(t, "with the new one");
}

static void lt_dropped(FAR struct lk_s *t)
{
  lk_ok(&t->a);
  lk_credit(&t->a, 8);
}

static void lt_rest(FAR struct lk_s *t)
{
  assert_string_equal(lk_kinds(&t->a, KINDS(ADVERTISE, TEXT))->
                      kind.text.text, "with the new one");
  lt_keys(&t->a, "");
}

/* The connection that asked is gone, and the provider is back on another */

static void lt_leaves(FAR struct lk_s *t)
{
  lk_told(t, "keys:mc");
  lk_attach(&t->b, MC);
}

static void lt_newer(FAR struct lk_s *t)
{
  lk_ok(&t->b);
  lk_told(t, "may:mc gone:mc came:mc");
  lk_text(t, "the newer's");
  lk_leave(&t->a);
}

static void lt_late(FAR struct lk_s *t)
{
  lk_answer(t, CODE_(NONE));
  lk_orders(&t->b, 8);
}

static void lt_stays(FAR struct lk_s *t)
{
  lk_kinds(&t->b, KINDS(STOP, TEXT));
  lk_told(t, "");
}

static void test_link_later(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, lt_channel, lt_waits, lt_answered, lt_one, lt_failed,
    lt_saved, lt_dropped, lt_rest, lt_leaves, lt_newer, lt_late, lt_stays,
    NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_whose_answer
 *
 * Description:
 *   Which answer ends the kept texts: the one to that provider's identity
 *   alone, not to another key of its own, nor to another provider's identity
 *   that was asked with the same number.
 *
 ****************************************************************************/

static void wa_other(FAR struct lk_s *t)
{
  lk_ok(&t->a);
  lk_told(t, "may:mc came:mc");
  lk_attach(&t->b, MT);
}

static void wa_keys(FAR struct lk_s *t)
{
  lk_ok(&t->b);
  lk_told(t, "may:mt came:mt");
  lk_text(t, "kept");
  lt_keys(&t->a, "");
  lt_keys(&t->b, "");
}

static void wa_channel(FAR struct lk_s *t)
{
  assert_int_equal(t->nlater, 2);
  assert_int_equal(t->later[0].seq, t->later[1].seq);
  lt_keys(&t->a, CHANNEL);
}

static void wa_answers(FAR struct lk_s *t)
{
  struct pnut_request_s a;
  int i;

  assert_int_equal(t->nlater, 3);
  t->words[0] = '\0';
  i = t->link.sides[0].from.conn == t->later[0].from.conn ? 0 : 1;
  a = t->later[i];
  mesh_link_answer(&t->link, &t->later[1 - i], CODE_(NONE));
  mesh_link_answer(&t->link, &t->later[2], CODE_(NONE));
  assert_int_equal(t->link.sides[0].norders, 1);
  assert_true(t->link.sides[0].renewing);
  assert_false(t->link.sides[1].renewing);
  mesh_link_answer(&t->link, &a, CODE_(NONE));
  assert_int_equal(t->link.sides[0].norders, 0);
  assert_false(t->link.sides[0].renewing);
  t->nlater = 0;
}

static void wa_answered(FAR struct lk_s *t)
{
  lk_ok(&t->a);
  lk_ok(&t->b);
}

static void test_link_whose_answer(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, wa_other, wa_keys, wa_channel, wa_answers, wa_answered, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_two
 *
 * Description:
 *   Two meshes' providers at once: each has its own orders, and what each
 *   says comes with its own mesh.  One that goes takes nothing of the
 *   other's.
 *
 ****************************************************************************/

static void tw_attach(FAR struct lk_s *t)
{
  lk_kinds(&t->a, KINDS(STOP));
  lk_attach(&t->b, MT);
}

static void tw_orders(FAR struct lk_s *t)
{
  lk_ok(&t->b);
  lk_told(t, "may:mt came:mt");
  LK_CALL(t, mesh_link_run(&t->link, MT));
  lk_orders(&t->b, 8);
}

static void tw_texts(FAR struct lk_s *t)
{
  lk_kinds(&t->b, KINDS(RUN));
  LK_CALL(t, mesh_link_text(&t->link, MT, "!0123abcd", false, "for mt",
                            &t->order[0]));
  LK_CALL(t, mesh_link_text(&t->link, MC, NODE, false, "for mc",
                            &t->order[1]));
  st_send(&t->a, ST_REPORT_CHANNEL, "a");
  st_send(&t->b, ST_TEXT_PEER, "!0123abcd");
}

static void tw_each(FAR struct lk_s *t)
{
  assert_string_equal(lk_kinds(&t->b, KINDS(TEXT))->kind.text.text,
                      "for mt");
  assert_string_equal(lk_kinds(&t->a, KINDS(TEXT))->kind.text.text,
                      "for mc");
  if (strcmp(t->words, "text:mt report:mc") != 0)
    {
      assert_string_equal(t->words, "report:mc text:mt");
    }

  t->words[0] = '\0';
  lk_leave(&t->b);
}

static void tw_one(FAR struct lk_s *t)
{
  lk_told(t, "gone:mt");
  assert_true(mesh_link_attached(&t->link, MC));
  LK_CALL(t, mesh_link_run(&t->link, MC));
}

static void tw_end(FAR struct lk_s *t)
{
  lk_kinds(&t->a, KINDS(RUN));
}

static void test_link_two(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, on_orders, tw_attach, tw_orders, tw_texts, tw_each, tw_one,
    tw_end, NULL
  };

  lk_run(*state, steps);
}

/****************************************************************************
 * Name: test_link_closed
 *
 * Description:
 *   Closed with providers attached, requests to answer and orders kept: no
 *   word to anybody, and what is called after does nothing.
 *
 ****************************************************************************/

static void cs_waits(FAR struct lk_s *t)
{
  lk_kinds(&t->a, KINDS(STOP));
  lk_attach(&t->b, MT);
  lt_keys(&t->a, "");
}

static void cs_close(FAR struct lk_s *t)
{
  uint32_t order;

  t->words[0] = '\0';
  assert_int_equal(t->nlater, 1);
  assert_true(mesh_link_attached(&t->link, MT));
  mesh_who_close(&t->who);
  mesh_link_close(&t->link);
  mesh_link_close(&t->link);
  assert_null(t->link.timer);
  lk_answer(t, CODE_(NONE));
  assert_false(mesh_link_attached(&t->link, MC));
  assert_int_equal(mesh_link_text(&t->link, MC, NODE, false, "a", &order),
                   -ENOTCONN);
  lk_look(t);
}

static void cs_silent(FAR struct lk_s *t)
{
  lk_told(t, "");
}

static void test_link_closed(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, on_orders, cs_waits, cs_close, cs_silent, NULL
  };

  FAR struct lk_s *t = *state;
  struct mesh_link_config_s config;

  memset(&config, 0, sizeof(config));
  config.service = LK_SERVICE;
  assert_int_equal(mesh_link_open(&t->link, &t->module, &config), -EINVAL);
  config.conns = MESH_LINK_SIDES + 1;
  assert_int_equal(mesh_link_open(&t->link, &t->module, &config), -EINVAL);
  mesh_link_close(&t->link);
  mesh_who_close(&t->who);
  lk_run(t, steps);
}

/****************************************************************************
 * Name: test_link_one_each
 *
 * Description:
 *   One connection for each program: another of the same one's is closed at
 *   once, so that programs that only sit there cannot take the providers'
 *   places.  A provider that closes its own and makes another right away,
 *   which may be seen before the end of the first is, gets in all the same.
 *
 ****************************************************************************/

static void one_again(FAR struct lk_s *t)
{
  on_stopped(t);
  assert_true(t->a.up);
  assert_false(t->b.up);
  lk_leave(&t->b);
  lk_leave(&t->a);
  lk_connect(&t->a);
  t->wait = 1000 / LK_STEP_MS;
}

static void one_in(FAR struct lk_s *t)
{
  assert_true(t->a.up);
  lk_told(t, "gone:mc");
  lk_attach(&t->a, MC);
}

static void one_attached(FAR struct lk_s *t)
{
  lk_ok(&t->a);
  lk_told(t, "may:mc came:mc");
}

static void test_link_one_each(void **state)
{
  static const lk_step_t steps[] =
  {
    on_attach, on_orders, one_again, one_in, one_attached, NULL
  };

  FAR struct lk_s *t = *state;

  t->percaller = 1;
  lk_run(t, steps);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

#define LK_TEST(name) cmocka_unit_test_setup_teardown(name, setup, teardown)

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    LK_TEST(test_link_attach),
    LK_TEST(test_link_digits),
    LK_TEST(test_link_described),
    LK_TEST(test_link_who_waits),
    LK_TEST(test_link_newer),
    LK_TEST(test_link_anew),
    LK_TEST(test_link_gone),
    LK_TEST(test_link_fails_inside),
    LK_TEST(test_link_orders),
    LK_TEST(test_link_kept),
    LK_TEST(test_link_kept_over),
    LK_TEST(test_link_first_order),
    LK_TEST(test_link_full),
    LK_TEST(test_link_no_room),
    LK_TEST(test_link_hangs),
    LK_TEST(test_link_not_put_off),
    LK_TEST(test_link_waits),
    LK_TEST(test_link_not_given),
    LK_TEST(test_link_calls),
    LK_TEST(test_link_not_attached),
    LK_TEST(test_link_strings),
    LK_TEST(test_link_too_long),
    LK_TEST(test_link_sizes),
    LK_TEST(test_link_cleaned),
    LK_TEST(test_link_later),
    LK_TEST(test_link_whose_answer),
    LK_TEST(test_link_two),
    LK_TEST(test_link_closed),
    LK_TEST(test_link_one_each),
  };

  return cmocka_run_group_tests_name("mesh_link", tests, NULL, NULL);
}
