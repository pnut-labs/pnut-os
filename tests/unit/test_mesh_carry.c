/****************************************************************************
 * pnut-os/tests/unit/test_mesh_carry.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The mesh layer's side of Messages (RFC 0039), against the real Messages:
 * texts out and what became of them, a late receipt, texts that came, a
 * mesh gone quiet, a provider gone, Messages busy with others, its writes
 * held or failed, and Messages started again at every step.  And against
 * one of the test's own, which notes each request and answers as it is
 * told: their order, one at a time, and what an answer that is none or an
 * error leads to.
 *
 * The loop runs on a thread of its own, but only while the test waits for
 * it: a timer stops it every few ms, and the test looks at everything then,
 * and calls what is called on the loop.  So a test reads from top to
 * bottom.  Every id, name and text here is made up.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <dirent.h>
#include <errno.h>
#include <poll.h>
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
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cmocka.h>

#include <pnut/client.h>
#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/msg.h>
#include <pnut/timer.h>

#include "mesh_carry.h"
#include "messages.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MC          "org.pnut.mesh.mc"
#define MT          "org.pnut.mesh.mt"
#define ADA         "0123456789abcdef0123456789abcdef" \
                    "fedcba9876543210fedcba9876543210"
#define BOB         "1111222233334444555566667777888899990000" \
                    "aaaabbbbccccddddeeeeffff"

#define READY       PNUT_MESSAGES_TRANSPORT_STATE_READY
#define WAITING     PNUT_MESSAGES_TRANSPORT_STATE_WAITING
#define QUIET       PNUT_MESSAGES_TRANSPORT_STATE_QUIET

#define QUEUED      PNUT_MESSAGES_MESSAGE_STATUS_QUEUED
#define SENDING     PNUT_MESSAGES_MESSAGE_STATUS_SENDING
#define SENT        PNUT_MESSAGES_MESSAGE_STATUS_SENT
#define DELIVERED   PNUT_MESSAGES_MESSAGE_STATUS_DELIVERED
#define FAILED      PNUT_MESSAGES_MESSAGE_STATUS_FAILED
#define UNCONFIRMED PNUT_MESSAGES_MESSAGE_STATUS_UNCONFIRMED

#define ACKNOWLEDGED  PNUT_MESSAGES_MESSAGE_RECEIPT_ACKNOWLEDGED

/* What a provider reports */

#define ON_AIR      PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_SENT
#define ARRIVED     PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_DELIVERED
#define NOT_SENT    PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_FAILED
#define DONE        PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_DONE

/* The calls */

#define REGISTER    MESH_CALL_REGISTER
#define STATE       MESH_CALL_STATE
#define TAKE        MESH_CALL_TAKE
#define REPORT      MESH_CALL_REPORT
#define DELIVER     MESH_CALL_DELIVER
#define DESCRIBE    MESH_CALL_DESCRIBE

#define WHY(name)   PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_##name

/* The waits, in ms: short enough for a test */

#define BUSY        40
#define AGAIN       60
#define LATER       700
#define OLD         1000
#define RECEIPT     1200
#define TIMEOUT     300

#define TURN_MS     2             /* The loop runs so long between looks */
#define PATIENCE    15000         /* A wait that takes longer has failed */
#define RESTARTS    64
#define ORDERS      4096

/* The storm: how many times, and how much in each */

#ifndef STORMS
#  define STORMS    2
#  define STORM_SEED 20261229u
#endif

#define STORM_STEPS 250
#define STORM_TEXTS 200
#define STORM_KEYS  40

/* Wait until something is so, the loop running meanwhile */

#define UNTIL(b, so) \
  do \
    { \
      uint64_t until_ = now_ms() + PATIENCE; \
      while (!(so)) \
        { \
          if (now_ms() > until_) \
            { \
              fail_msg("line %d: never %s; said \"%s\"", __LINE__, #so, \
                       (b)->said); \
            } \
          turn(b); \
        } \
    } \
  while (0)

/* A time measured from outside, in ms: what it was to be, but for a rounding
 * and for how busy the computer is
 */

#define LASTED(ms, wanted)  assert_in_range(ms, (wanted) - 5, (wanted) + 600)

/* What the mesh layer, or the test's own Messages, was asked since the last
 * look
 */

#define SAID(b, text) \
  do \
    { \
      assert_string_equal((b)->said, text); \
      (b)->said[0] = '\0'; \
    } \
  while (0)

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct bench_s
{
  FAR struct pnut_loop_s *loop;
  pthread_t thread;
  int go[2];                      /* Pipes: the loop may run; it stopped */
  int stopped[2];
  bool ending;
  char dir[64];
  char store[80];

  /* The mesh layer */

  struct pnut_module_s module;
  struct mesh_carry_s carry;
  char said[8192];
  uint32_t order;                 /* The last given */
  bool no_order;                  /* A text cannot be ordered */
  void (*inside)(FAR struct bench_s *b);
  void (*as_stored)(FAR struct bench_s *b);
  void (*as_given_up)(FAR struct bench_s *b);
  bool take_again;                /* As closed() is called */
  int number;                     /* stored()'s last */

  /* The provider's orders: whose text each is, and those it works on */

  uint64_t ordered[ORDERS];
  bool group[ORDERS];
  bool live[ORDERS];
  int nlive;
  int most;                       /* At once, ever */
  bool kept[STORM_KEYS];          /* The storm's texts that came */

  /* The real Messages, and those stopped: a worker may have their work */

  FAR struct messages_s *messages;
  FAR struct messages_s *gone[RESTARTS];
  int ngone;
  struct pnut_messages_client_s ui;
  bool ui_open;
  int answers;
  int status;
  uint32_t code;
  uint64_t message;
  uint64_t conversation;

  /* The test's own */

  struct pnut_messages_server_s server;
  bool serving;
  struct pnut_stream_s streams[2];

  /* The last request of these */

  pnut_messages_transport_t transport;
  pnut_messages_deliver_request_t delivered;
  pnut_messages_report_request_t report;
  bool holding;                   /* Answers wait for the test */
  int nheld;
  uint8_t held_kind;
  struct pnut_request_s held;
  uint8_t held_which;
  int odd;                        /* The kind answered otherwise, */
  int odd_times;                  /* as often, */
  int odd_status;                 /* like this; -1: not at all */
  uint32_t odd_code;
  uint64_t at[32];                /* When each request came */
  int nat;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The store's writes, on Messages' worker: the next one held until let go,
 * or the next ones failed; how many were made, and of which message
 */

static bool g_hold;
static sem_t g_held;
static sem_t g_let_go;
static int g_fails;
static uint64_t g_wrote[1024];
static int g_nwrote;

/* No room on a connection for what Messages pushes; what happens as soon as
 * it has pushed the next one, before anybody has read it
 */

static bool g_no_room;
static void (*g_pushed)(FAR struct bench_s *b);
static FAR struct bench_s *g_bench;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

void __real_store_write_run(FAR struct store_write_s *w);
void __wrap_store_write_run(FAR struct store_write_s *w);

void __wrap_store_write_run(FAR struct store_write_s *w)
{
  if (__atomic_load_n(&g_hold, __ATOMIC_SEQ_CST))
    {
      __atomic_store_n(&g_hold, false, __ATOMIC_SEQ_CST);
      sem_post(&g_held);
      sem_wait(&g_let_go);
    }

  if (__atomic_load_n(&g_fails, __ATOMIC_SEQ_CST) > 0)
    {
      __atomic_sub_fetch(&g_fails, 1, __ATOMIC_SEQ_CST);
      w->ret = -EIO;
      return;
    }

  __real_store_write_run(w);
  if (g_nwrote < (int)(sizeof(g_wrote) / sizeof(g_wrote[0])))
    {
      g_wrote[g_nwrote] = w->message;
      __atomic_add_fetch(&g_nwrote, 1, __ATOMIC_SEQ_CST);
    }
}

int __real_pnut_stream_push(FAR struct pnut_stream_s *stream,
                            FAR const void *payload, uint16_t len);
int __wrap_pnut_stream_push(FAR struct pnut_stream_s *stream,
                            FAR const void *payload, uint16_t len);

int __wrap_pnut_stream_push(FAR struct pnut_stream_s *stream,
                            FAR const void *payload, uint16_t len)
{
  void (*pushed)(FAR struct bench_s *b) = g_pushed;
  int ret;

  ret = g_no_room ? -EBUSY : __real_pnut_stream_push(stream, payload, len);
  if (ret == 0 && pushed != NULL)
    {
      g_pushed = NULL;
      pushed(g_bench);
    }

  return ret;
}

static int wrote(uint64_t message)
{
  int n = __atomic_load_n(&g_nwrote, __ATOMIC_SEQ_CST);
  int count = 0;
  int i;

  for (i = 0; i < n; i++)
    {
      count += g_wrote[i] == message;
    }

  return count;
}

static void hold_write(void)
{
  __atomic_store_n(&g_hold, true, __ATOMIC_SEQ_CST);
}

static bool write_held(void)
{
  return sem_trywait(&g_held) == 0;
}

static void let_go(void)
{
  sem_post(&g_let_go);
}

static void fail_writes(int times)
{
  __atomic_store_n(&g_fails, times, __ATOMIC_SEQ_CST);
}

static uint64_t now_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

/****************************************************************************
 * Name: turn, pass
 *
 * Description:
 *   The loop let run for a moment, or for a time.  Each thread waits for
 *   the other in poll(), which the tests' clock (fake_clock.c) knows for
 *   waiting: in a semaphore, both would take a slow moment of the computer
 *   out of the time, and it would stand still.
 *
 ****************************************************************************/

static void wake(int fd)
{
  while (write(fd, "", 1) < 0 && errno == EINTR)
    {
    }
}

static void wait_for(int fd)
{
  struct pollfd pfd;
  char c;

  pfd.fd     = fd;
  pfd.events = POLLIN;
  while (poll(&pfd, 1, -1) < 0 && errno == EINTR)
    {
    }

  while (read(fd, &c, 1) < 0 && errno == EINTR)
    {
    }
}

static void turn(FAR struct bench_s *b)
{
  wake(b->go[1]);
  wait_for(b->stopped[0]);
}

static void pass(FAR struct bench_s *b, uint32_t ms)
{
  uint64_t end = now_ms() + ms;

  while (now_ms() < end)
    {
      turn(b);
    }
}

static void bench_tick(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct bench_s *b = arg;

  if (!b->ending)
    {
      wake(b->stopped[1]);
      wait_for(b->go[0]);
    }
}

static void said(FAR struct bench_s *b, FAR const char *format, ...)
{
  size_t len = strlen(b->said);
  va_list ap;

  va_start(ap, format);
  vsnprintf(b->said + len, sizeof(b->said) - len, format, ap);
  va_end(ap);
}

/* "mc" and "mt" */

static FAR const char *brief(FAR const char *mesh)
{
  size_t len = strlen(mesh);

  return len > 2 ? mesh + len - 2 : mesh;
}

/* The mesh layer, as what mesh_carry is asked with calls it back */

static uint32_t bench_send(FAR void *arg, FAR const char *mesh,
                           FAR const pnut_messages_queued_t *text)
{
  FAR struct bench_s *b = arg;
  uint32_t order = b->no_order ? 0 : ++b->order;

  said(b, "send %s \"%s\" %u;", brief(mesh), text->text, (unsigned)order);
  if (order > 0 && order < ORDERS)
    {
      b->ordered[order] = text->message;
      b->group[order]   = text->group;
      b->live[order]    = true;
      b->nlive++;
      b->most = b->nlive > b->most ? b->nlive : b->most;
    }

  if (b->inside != NULL)
    {
      b->inside(b);
    }

  return order;
}

static void order_ends(FAR struct bench_s *b, uint32_t order)
{
  if (order < ORDERS && b->live[order])
    {
      b->live[order] = false;
      b->nlive--;
    }
}

static void bench_give_up(FAR void *arg, FAR const char *mesh,
                          uint32_t order)
{
  FAR struct bench_s *b = arg;

  said(b, "give up %u;", (unsigned)order);
  order_ends(b, order);
  if (b->as_given_up != NULL)
    {
      b->as_given_up(b);
    }
}

static void bench_stored(FAR void *arg, FAR const char *mesh,
                         FAR const pnut_mesh_provider_received_request_t *t,
                         uint32_t number, bool kept)
{
  FAR struct bench_s *b = arg;

  b->number = (int)number;
  said(b, "%s %s;", t->key, kept ? "kept" : "not kept");
  if (number >= 1000 && number < 1000 + STORM_KEYS)
    {
      b->kept[number - 1000] |= kept;
    }

  if (b->as_stored != NULL)
    {
      b->as_stored(b);
    }
}

static void bench_closed(FAR void *arg, FAR const char *mesh)
{
  FAR struct bench_s *b = arg;
  uint32_t i;

  said(b, "closed %s;", brief(mesh));
  for (i = 0; i <= b->order && i < ORDERS; i++)
    {
      order_ends(b, i);
    }

  if (b->take_again)
    {
      b->take_again = false;
      mesh_carry_take(&b->carry, mesh, 4);
    }
}

static const struct mesh_carry_ops_s g_ops =
{
  .send    = bench_send,
  .give_up = bench_give_up,
  .stored  = bench_stored,
  .closed  = bench_closed
};

/****************************************************************************
 * Name: fake_*
 *
 * Description:
 *   The test's own Messages: each request noted, one at a time or it says
 *   so, and answered OK, or as told, or once the test says.
 *
 ****************************************************************************/

static void fake_closed(FAR struct pnut_stream_s *stream, int status,
                        FAR void *arg)
{
  FAR struct bench_s *b = arg;

  said(b, "cancel %s;", stream == &b->streams[0] ? "mc" : "mt");
}

static void fake_ok(FAR struct bench_s *b,
                    FAR const struct pnut_request_s *q, uint8_t kind,
                    uint8_t which)
{
  static const pnut_messages_reply_t ok;
  static const pnut_messages_delivered_t delivered =
  {
    .conversation = 1,
    .message = 1
  };

  FAR struct pnut_messages_server_s *s = &b->server;

  switch (kind)
    {
      case REGISTER:
        pnut_messages_register_transport_reply(s, q, PNUT_STATUS_OK, &ok);
        break;

      case STATE:
        pnut_messages_set_state_reply(s, q, PNUT_STATUS_OK, &ok);
        break;

      case TAKE:
        pnut_stream_end(&b->streams[which], PNUT_STATUS_ENDED);
        pnut_messages_take_accept(s, q, &b->streams[which], NULL,
                                  fake_closed, b);
        break;

      case REPORT:
        pnut_messages_report_reply(s, q, PNUT_STATUS_OK, &ok);
        break;

      case DELIVER:
        pnut_messages_deliver_reply(s, q, PNUT_STATUS_OK, &delivered);
        break;

      default:
        pnut_messages_describe_reply(s, q, PNUT_STATUS_OK, &ok);
        break;
    }
}

static void fake_asked(FAR struct bench_s *b,
                       FAR const struct pnut_request_s *req, uint8_t kind,
                       FAR const char *mesh)
{
  uint8_t which = strcmp(mesh, MC) == 0 ? 0 : 1;

  if (b->nat < (int)(sizeof(b->at) / sizeof(b->at[0])))
    {
      b->at[b->nat++] = now_ms();
    }

  if (b->nheld > 0)
    {
      said(b, "TWO AT ONCE;");
    }

  if (b->holding)
    {
      b->held       = *req;
      b->held_kind  = kind;
      b->held_which = which;
      b->nheld++;
      return;
    }

  if (b->odd_times > 0 && b->odd == kind)
    {
      b->odd_times--;
      if (b->odd_status >= 0)
        {
          pnut_messages_fail(&b->server, req, b->odd_status, b->odd_code,
                             "as told");
        }

      return;
    }

  fake_ok(b, req, kind, which);
}

/* The held one answered */

static void answer(FAR struct bench_s *b, int status, uint32_t code)
{
  assert_int_equal(b->nheld, 1);
  b->nheld = 0;
  if (status == PNUT_STATUS_OK)
    {
      fake_ok(b, &b->held, b->held_kind, b->held_which);
    }
  else
    {
      pnut_messages_fail(&b->server, &b->held, status, code, "as told");
    }
}

static void odd(FAR struct bench_s *b, uint8_t kind, int times, int status,
                uint32_t code)
{
  b->odd        = kind;
  b->odd_times  = times;
  b->odd_status = status;
  b->odd_code   = code;
}

static FAR const char *state_name(int state)
{
  return state == READY ? "ready" : state == QUIET ? "quiet" : "waiting";
}

static void fake_register(FAR struct pnut_messages_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_messages_register_request_t *in,
                          FAR void *arg)
{
  FAR struct bench_s *b = arg;

  b->transport = in->transport;
  said(b, "register %s %s%s;", brief(in->transport.name),
       state_name(in->transport.state), in->transport.reason);
  fake_asked(b, req, REGISTER, in->transport.name);
}

static void fake_state(FAR struct pnut_messages_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_messages_state_request_t *in,
                       FAR void *arg)
{
  FAR struct bench_s *b = arg;

  said(b, "state %s %s%s%s;", brief(in->transport), state_name(in->state),
       in->reason[0] != '\0' ? " " : "", in->reason);
  fake_asked(b, req, STATE, in->transport);
}

static void fake_take(FAR struct pnut_messages_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_messages_take_request_t *in,
                      FAR void *arg)
{
  FAR struct bench_s *b = arg;

  said(b, "take %s %d;", brief(in->transport), (int)req->credit);
  fake_asked(b, req, TAKE, in->transport);
}

static void fake_report(FAR struct pnut_messages_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_messages_report_request_t *in,
                        FAR void *arg)
{
  FAR struct bench_s *b = arg;

  b->report = *in;
  said(b, "report %d %s%s%s;", (int)in->message,
       in->status == SENT ? "sent" :
       in->status == DELIVERED ? "delivered" : "failed",
       in->reason[0] != '\0' ? " " : "", in->reason);
  fake_asked(b, req, REPORT, in->transport);
}

static void fake_deliver(FAR struct pnut_messages_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_messages_deliver_request_t *in,
                         FAR void *arg)
{
  FAR struct bench_s *b = arg;

  b->delivered = *in;
  said(b, "deliver %s;", in->key);
  fake_asked(b, req, DELIVER, in->transport);
}

static void fake_describe(FAR struct pnut_messages_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_messages_describe_request_t *in,
                          FAR void *arg)
{
  FAR struct bench_s *b = arg;

  said(b, "describe %s %s \"%s\"%s%s;", brief(in->transport), in->peer,
       in->title, in->group ? "" : " NO GROUP", in->public ? " public" : "");
  fake_asked(b, req, DESCRIBE, in->transport);
}

static const struct pnut_messages_handlers_s g_fake =
{
  .register_transport = fake_register,
  .set_state          = fake_state,
  .take               = fake_take,
  .report             = fake_report,
  .deliver            = fake_deliver,
  .describe           = fake_describe
};

static void fake_comes(FAR struct bench_s *b)
{
  assert_int_equal(pnut_messages_serve(b->loop, MESSAGES_SERVICE, 4, &g_fake,
                                       b, &b->server), 0);
  b->serving = true;
}

static void fake_goes(FAR struct bench_s *b)
{
  pnut_messages_close(&b->server);
  memset(b->streams, 0, sizeof(b->streams));
  b->serving = false;
  b->nheld   = 0;
}

/* It hands a text over */

static void push_to(FAR struct bench_s *b, int which, uint64_t message,
                    FAR const char *channel, FAR const char *text)
{
  pnut_messages_queued_t item;

  memset(&item, 0, sizeof(item));
  item.conversation = 7;
  item.message      = message;
  item.group        = channel != NULL;
  strcpy(item.peer, channel != NULL ? channel : ADA);
  strcpy(item.text, text);
  assert_int_equal(pnut_messages_take_push(&b->server, &b->streams[which],
                                           &item), 0);
}

static void push(FAR struct bench_s *b, int which, uint64_t message,
                 FAR const char *text)
{
  push_to(b, which, message, NULL, text);
}

/****************************************************************************
 * Name: real_*
 *
 * Description:
 *   The real Messages, in the loop the mesh layer runs in, as the module it
 *   is; stopped, and another started on the same files, as when its program
 *   starts again: with what a worker was doing for it done, but told to
 *   nobody.
 *
 ****************************************************************************/

static void real_comes(FAR struct bench_s *b)
{
  struct messages_config_s config;
  FAR struct messages_s *m = calloc(1, sizeof(*m));

  assert_non_null(m);
  memset(&config, 0, sizeof(config));
  config.dir    = b->store;
  config.limit  = 1024 * 1024;
  config.segmax = STORE_SEGMENT_MAX;
  config.later  = LATER;
  messages_init(m, &config);
  m->module.loop  = b->loop;
  m->module.level = PNUT_LOG_WARNING;
  assert_int_equal(m->module.start(&m->module, b->loop), 0);
  b->messages = m;
}

static void real_goes(FAR struct bench_s *b)
{
  assert_true(b->ngone < RESTARTS);
  b->messages->module.stop(&b->messages->module, b->loop);
  b->gone[b->ngone++] = b->messages;
  b->messages = NULL;
}

/****************************************************************************
 * Name: ui_*
 *
 * Description:
 *   Another program's requests to Messages, answered before they return.
 *
 ****************************************************************************/

static void ui_done(FAR struct pnut_messages_client_s *client, int status,
                    FAR const pnut_messages_reply_t *out,
                    FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct bench_s *b = arg;

  b->status = status;
  b->answers++;
}

static void ui_sent(FAR struct pnut_messages_client_s *client, int status,
                    FAR const pnut_messages_sent_t *out,
                    FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct bench_s *b = arg;

  b->status = status;
  b->code   = err != NULL ? err->code : 0;
  b->answers++;
  if (out != NULL)
    {
      b->message      = out->message;
      b->conversation = out->conversation;
    }
}

static void ui_ask_send(FAR struct bench_s *b, FAR const char *mesh,
                        FAR const char *peer, bool group,
                        FAR const char *text)
{
  pnut_messages_send_request_t in;

  memset(&in, 0, sizeof(in));
  strcpy(in.transport, mesh);
  strcpy(in.peer, peer);
  strcpy(in.text, text);
  in.group = group;
  UNTIL(b, pnut_client_connected(b->ui.client));
  assert_int_equal(pnut_messages_send(&b->ui, &in, 0, ui_sent, b), 0);
}

static uint64_t ui_send(FAR struct bench_s *b, FAR const char *mesh,
                        FAR const char *peer, bool group,
                        FAR const char *text)
{
  int before = b->answers;

  ui_ask_send(b, mesh, peer, group, text);
  UNTIL(b, b->answers > before);
  assert_int_equal(b->status, PNUT_STATUS_OK);
  return b->message;
}

static void ui_again(FAR struct bench_s *b, uint64_t message)
{
  pnut_messages_again_request_t in;
  int before = b->answers;

  memset(&in, 0, sizeof(in));
  in.conversation = b->conversation;
  in.message      = message;
  UNTIL(b, pnut_client_connected(b->ui.client));
  assert_int_equal(pnut_messages_send_again(&b->ui, &in, 0, ui_sent, b), 0);
  UNTIL(b, b->answers > before);
  assert_int_equal(b->status, PNUT_STATUS_OK);
}

static void ui_delete(FAR struct bench_s *b, uint64_t message)
{
  pnut_messages_delete_request_t in;
  int before = b->answers;

  memset(&in, 0, sizeof(in));
  in.conversation = b->conversation;
  in.message      = message;
  assert_int_equal(pnut_messages_delete(&b->ui, &in, 0, ui_done, b), 0);
  UNTIL(b, b->answers > before);
  assert_int_equal(b->status, PNUT_STATUS_OK);
}

/* A message as Messages has it now: its status, -1 for none; its reason */

static FAR struct store_msg_s *message_of(FAR struct bench_s *b, uint64_t id)
{
  FAR struct store_msg_s *msg;
  uint32_t i;

  for (i = 0; b->messages != NULL && i < b->messages->store.nconvs; i++)
    {
      msg = store_msg(&b->messages->store.convs[i], id);
      if (msg != NULL && !(msg->flags & STORE_DELETED))
        {
          return msg;
        }
    }

  return NULL;
}

static int is(FAR struct bench_s *b, uint64_t id)
{
  FAR struct store_msg_s *msg = message_of(b, id);

  return msg != NULL ? msg->status : -1;
}

static FAR const char *why(FAR struct bench_s *b, uint64_t id)
{
  return store_reason(&b->messages->store, id);
}

static FAR struct store_conv_s *talk(FAR struct bench_s *b,
                                     FAR const char *peer)
{
  return b->messages != NULL && b->messages->loaded ?
         store_find_peer(&b->messages->store, MC, peer) : NULL;
}

/* How Messages shows a transport now, by the topic's rule */

static int shown(FAR struct bench_s *b, FAR const char *mesh)
{
  FAR const struct messages_transport_s *t;
  int i;

  for (i = 0; b->messages != NULL && i < MESSAGES_TRANSPORTS; i++)
    {
      t = &b->messages->transports[i];
      if (t->used && strcmp(t->about.name, mesh) == 0)
        {
          return t->about.state == READY && !t->stream.open ? WAITING :
                 (int)t->about.state;
        }
    }

  return -1;
}

/****************************************************************************
 * Name: describe, state, take, report, dm, line
 *
 * Description:
 *   What the mesh layer is told, in short: a mesh, with a number of
 *   channels, ch:0 the public one; a provider's report; a node's text, and
 *   one in a channel.
 *
 ****************************************************************************/

static void about(FAR pnut_mesh_about_record_t *r, FAR const char *mesh,
                  int channels)
{
  int i;

  memset(r, 0, sizeof(*r));
  r->version = 1;
  strcpy(r->mesh, mesh);
  strcpy(r->network, strcmp(mesh, MC) == 0 ? "MeshCore" : "Meshtastic");
  strcpy(r->tag, strcmp(mesh, MC) == 0 ? "MC" : "MT");
  r->direct_max     = 160;
  r->direct_receipt = ACKNOWLEDGED;
  r->group_max      = 150;
  r->channels_count = (pb_size_t)channels;
  for (i = 0; i < channels; i++)
    {
      sprintf(r->channels[i].id, "ch:%d", i);
      sprintf(r->channels[i].name, i == 0 ? "Public" : "#made-up-%d", i);
      r->channels[i].kind = i == 0 ? PNUT_MESH_CHANNEL_KIND_PUBLIC :
                            i % 2 == 1 ? PNUT_MESH_CHANNEL_KIND_NAMED :
                            PNUT_MESH_CHANNEL_KIND_PRIVATE;
    }
}

static void describe(FAR struct bench_s *b, FAR const char *mesh,
                     int channels)
{
  static pnut_mesh_about_record_t r;

  about(&r, mesh, channels);
  assert_int_equal(mesh_carry_describe(&b->carry, &r), 0);
}

static void state(FAR struct bench_s *b, FAR const char *mesh, int now,
                  FAR const char *reason)
{
  assert_int_equal(mesh_carry_state(&b->carry, mesh, (uint8_t)now, reason),
                   0);
}

static void take(FAR struct bench_s *b, FAR const char *mesh, uint32_t texts)
{
  assert_int_equal(mesh_carry_take(&b->carry, mesh, texts), 0);
}

static bool report_why(FAR struct bench_s *b, uint32_t order, int result,
                       int reason, FAR const char *refused)
{
  pnut_mesh_provider_report_request_t in;

  memset(&in, 0, sizeof(in));
  in.order  = order;
  in.result = (pnut_mesh_provider_report_request_result_t)result;
  in.reason = (pnut_mesh_provider_report_request_reason_t)reason;
  if (result == ARRIVED)
    {
      in.how = PNUT_MESH_PROVIDER_TEXTS_RECEIPT_ACKNOWLEDGED;
    }

  if (order < ORDERS &&
      (result == ARRIVED || result == NOT_SENT || b->group[order]))
    {
      order_ends(b, order);
    }

  return mesh_carry_report(&b->carry, MC, &in, refused);
}

static bool report(FAR struct bench_s *b, uint32_t order, int result,
                   int reason)
{
  return report_why(b, order, result, reason, NULL);
}

static int dm(FAR struct bench_s *b, FAR const char *key,
              FAR const char *text)
{
  pnut_mesh_provider_received_request_t in;

  memset(&in, 0, sizeof(in));
  strcpy(in.peer, BOB);
  strcpy(in.text, text);
  strcpy(in.key, key);
  in.sent         = 1000;
  in.has_hops     = true;
  in.hops         = 2;
  in.has_rssi_dbm = true;
  in.rssi_dbm     = -101;
  in.has_snr_cdb  = true;
  in.snr_cdb      = -725;
  return mesh_carry_received(&b->carry, MC, &in, 41);
}

static int line(FAR struct bench_s *b, FAR const char *channel,
                FAR const char *key, FAR const char *text)
{
  pnut_mesh_provider_received_request_t in;

  memset(&in, 0, sizeof(in));
  strcpy(in.peer, channel);
  strcpy(in.sender, "Made Up");
  strcpy(in.text, text);
  strcpy(in.key, key);
  in.group = true;
  return mesh_carry_received(&b->carry, MC, &in, 42);
}

/* Nothing left to ask Messages for now */

static bool calm(FAR struct bench_s *b)
{
  int i;

  for (i = 0; i < 10; i++)
    {
      if (b->carry.call.kind != 0 || b->nheld > 0)
        {
          return false;
        }

      turn(b);
    }

  return true;
}

/****************************************************************************
 * Name: setup, teardown
 ****************************************************************************/

static FAR void *bench_thread(FAR void *arg)
{
  FAR struct bench_s *b = arg;

  pnut_loop_run(b->loop);
  return NULL;
}

static int bench_start(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct bench_s *b = (FAR struct bench_s *)
    ((FAR char *)module - offsetof(struct bench_s, module));
  struct mesh_carry_config_s config;
  int ret;

  memset(&config, 0, sizeof(config));
  config.ops     = &g_ops;
  config.arg     = b;
  config.timeout = TIMEOUT;
  config.busy    = BUSY;
  config.again   = AGAIN;
  config.later   = LATER;
  config.old     = OLD;
  config.receipt = RECEIPT;
  ret = mesh_carry_start(&b->carry, module, &config);
  if (ret == 0)
    {
      ret = pnut_timer_start(loop, TURN_MS, TURN_MS, bench_tick, b, NULL);
    }

  pnut_module_ready(module);
  return ret;
}

static void bench_stop(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct bench_s *b = (FAR struct bench_s *)
    ((FAR char *)module - offsetof(struct bench_s, module));

  mesh_carry_stop(&b->carry);
  if (b->ui_open)
    {
      pnut_messages_disconnect(&b->ui);
    }

  if (b->serving)
    {
      fake_goes(b);
    }

  if (b->messages != NULL)
    {
      real_goes(b);
    }
}

static void bench_clean(FAR struct bench_s *b)
{
  static const char *const paths[] =
  {
    "store", "topic.messages", "."
  };

  char path[600];
  struct dirent *de;
  DIR *d;
  int i;

  for (i = 0; i < 3; i++)
    {
      snprintf(path, sizeof(path), "%s/%s", b->dir, paths[i]);
      d = opendir(path);
      while (d != NULL && (de = readdir(d)) != NULL)
        {
          snprintf(path, sizeof(path), "%s/%s/%s", b->dir, paths[i],
                   de->d_name);
          unlink(path);
        }

      if (d != NULL)
        {
          closedir(d);
        }

      if (i < 2)
        {
          snprintf(path, sizeof(path), "%s/%s", b->dir, paths[i]);
          rmdir(path);
        }
    }

  rmdir(b->dir);
}

static int setup(void **state)
{
  FAR struct bench_s *b = calloc(1, sizeof(*b));
  struct pnut_loop_config_s config;
  static int n;

  assert_non_null(b);
  *state = b;
  g_hold    = false;
  g_fails   = 0;
  g_nwrote  = 0;
  g_no_room = false;
  g_pushed  = NULL;
  sem_init(&g_held, 0, 0);
  sem_init(&g_let_go, 0, 0);
  assert_int_equal(pipe(b->go), 0);
  assert_int_equal(pipe(b->stopped), 0);
  snprintf(b->dir, sizeof(b->dir), "/tmp/pnut-carry-%d-%d", (int)getpid(),
           n++);
  snprintf(b->store, sizeof(b->store), "%s/store", b->dir);
  bench_clean(b);
  assert_int_equal(mkdir(b->dir, 0700), 0);

  pnut_loop_defaults(&config);
  config.rundir = b->dir;
  config.fds    = 32;
  config.timers = 32;
  assert_int_equal(pnut_loop_create(&config, &b->loop), 0);

  b->module.name  = "mesh";
  b->module.start = bench_start;
  b->module.stop  = bench_stop;
  assert_int_equal(pnut_module_add(b->loop, &b->module), 0);
  assert_int_equal(pthread_create(&b->thread, NULL, bench_thread, b), 0);
  wait_for(b->stopped[0]);
  return 0;
}

static int teardown(void **state)
{
  FAR struct bench_s *b = *state;
  int i;

  b->ending = true;
  for (i = 0; i < 4; i++)
    {
      let_go();                   /* A test that failed may hold one */
    }

  pnut_loop_stop(b->loop, 0);
  wake(b->go[1]);
  pthread_join(b->thread, NULL);
  pnut_loop_destroy(b->loop);
  for (i = 0; i < b->ngone; i++)
    {
      messages_deinit(b->gone[i]);
      free(b->gone[i]);
    }

  for (i = 0; i < 2; i++)
    {
      close(b->go[i]);
      close(b->stopped[i]);
    }

  bench_clean(b);
  free(b);
  return 0;
}

/* The real Messages up, with the mesh ready, its Take open for four texts,
 * and another program connected
 */

static void begin(FAR struct bench_s *b, int channels)
{
  real_comes(b);
  assert_int_equal(pnut_messages_connect(b->loop, MESSAGES_SERVICE, NULL, b,
                                         &b->ui), 0);
  b->ui_open = true;
  describe(b, MC, channels);
  state(b, MC, READY, "");
  take(b, MC, 4);
  UNTIL(b, shown(b, MC) == READY);
  UNTIL(b, calm(b));
  SAID(b, "");
}

/* The test's own up, the same way */

static void begin_fake(FAR struct bench_s *b)
{
  fake_comes(b);
  describe(b, MC, 0);
  state(b, MC, READY, "");
  take(b, MC, 4);
  UNTIL(b, b->streams[0].open);
  UNTIL(b, calm(b));
  SAID(b, "register mc ready;take mc 4;");
}

/****************************************************************************
 * Name: test_carry_line
 *
 * Description:
 *   What is asked of Messages, in its order: every transport registered
 *   with its state, a state, the Take, a report, a text, the channels; one
 *   at a time, each once the last is answered, and the first in that order
 *   of what waits then, whenever it came.  What Messages was told before it
 *   was there waits for it, and all is told again when it comes again.
 *
 ****************************************************************************/

static void test_carry_line(void **state_)
{
  FAR struct bench_s *b = *state_;
  static pnut_mesh_about_record_t r;

  describe(b, MC, 3);
  describe(b, MT, 1);
  state(b, MC, READY, "");
  state(b, MT, QUIET, "off");
  take(b, MC, 4);
  assert_int_equal(dm(b, "k1", "Before anybody was there"), 0);
  pass(b, 50);
  SAID(b, "");

  fake_comes(b);
  UNTIL(b, b->streams[0].open);
  UNTIL(b, calm(b));
  SAID(b, "register mc ready;register mt quietoff;take mc 4;deliver k1;"
          "k1 kept;describe mc ch:0 \"Public\" public;"
          "describe mc ch:1 \"#made-up-1\" public;"
          "describe mc ch:2 \"#made-up-2\";"
          "describe mt ch:0 \"Public\" public;");
  assert_int_equal(b->number, 41);

  /* A channel's name changed: it alone is told.  While Messages has not
   * answered, everything else comes, the last to go first
   */

  push(b, 0, 11, "hello");
  UNTIL(b, b->order == 1);
  SAID(b, "send mc \"hello\" 1;");
  b->holding = true;
  about(&r, MC, 3);
  strcpy(r.channels[1].name, "#another");
  strcpy(r.channels[2].name, "Another");
  assert_int_equal(mesh_carry_describe(&b->carry, &r), 0);
  UNTIL(b, b->nheld == 1);
  assert_int_equal(dm(b, "k2", "While it is busy"), 0);
  assert_true(report(b, 1, ON_AIR, 0));
  take(b, MT, 2);
  state(b, MC, WAITING, "");
  about(&r, MT, 1);
  r.group_max = 99;
  assert_int_equal(mesh_carry_describe(&b->carry, &r), 0);
  pass(b, 50);
  SAID(b, "describe mc ch:1 \"#another\" public;");

  b->holding = false;
  answer(b, PNUT_STATUS_OK, 0);
  UNTIL(b, calm(b));
  SAID(b, "register mt quietoff;state mc waiting;take mt 2;report 11 sent;"
          "deliver k2;k2 kept;describe mc ch:2 \"Another\";");
  assert_int_equal(b->transport.group.max, 99);

  /* The same said again is not told again */

  describe(b, MT, 0);
  UNTIL(b, calm(b));
  assert_int_equal(b->transport.group.max, 150);
  SAID(b, "register mt quietoff;");
  describe(b, MT, 0);
  state(b, MT, QUIET, "off");
  state(b, MC, WAITING, "whatever");
  take(b, MT, 2);
  pass(b, 50);
  SAID(b, "");

  /* Gone, and there again: everything again, in the same order; the text
   * under way has its place, so one less is asked for
   */

  fake_goes(b);
  pass(b, 50);
  assert_int_equal(dm(b, "k3", "While it is away"), 0);
  assert_true(report(b, 1, ARRIVED, 0));
  SAID(b, "");
  fake_comes(b);
  UNTIL(b, b->streams[0].open);
  UNTIL(b, calm(b));
  SAID(b, "register mc waiting;register mt quietoff;take mc 3;take mt 2;"
          "report 11 delivered;deliver k3;k3 kept;"
          "describe mc ch:0 \"Public\" public;"
          "describe mc ch:1 \"#another\" public;"
          "describe mc ch:2 \"Another\";");
}

/****************************************************************************
 * Name: test_carry_reports
 *
 * Description:
 *   Reports that come faster than Messages hears them: what goes furthest
 *   is told, once, whatever came after it.  A text sent into a channel is
 *   over as it is sent: neither a mesh that goes quiet nor its provider
 *   makes it fail then.  One sent again while the older order's failure is
 *   being told: that answer says nothing of the new one.  A provider that
 *   names another mesh's order changes nothing.
 *
 ****************************************************************************/

static void test_carry_reports(void **state_)
{
  FAR struct bench_s *b = *state_;
  pnut_mesh_provider_report_request_t in;
  int i;

  begin_fake(b);
  describe(b, MT, 0);
  for (i = 0; i < 3; i++)
    {
      push(b, 0, 11 + (uint64_t)i, "to a node");
    }

  push_to(b, 0, 14, "ch:0", "into a channel");
  UNTIL(b, b->order == 4);
  UNTIL(b, calm(b));
  b->said[0] = '\0';

  memset(&in, 0, sizeof(in));
  in.order  = 1;
  in.result = PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_DELIVERED;
  assert_false(mesh_carry_report(&b->carry, MT, &in, NULL));

  b->holding = true;
  state(b, MT, READY, "");
  UNTIL(b, b->nheld == 1);
  assert_true(report(b, 1, ARRIVED, 0));
  assert_true(report(b, 1, NOT_SENT, WHY(NO_ANSWER)));
  assert_true(report(b, 1, ON_AIR, 0));
  assert_true(report(b, 2, NOT_SENT, WHY(RADIO)));
  assert_true(report(b, 2, NOT_SENT, WHY(NO_ANSWER)));
  assert_true(report(b, 2, ON_AIR, 0));
  assert_true(report(b, 4, ON_AIR, 0));
  state(b, MC, QUIET, "off");
  b->holding = false;
  answer(b, PNUT_STATUS_OK, 0);
  UNTIL(b, calm(b));
  SAID(b, "state mt ready;give up 3;state mc quiet off;"
          "report 11 delivered;report 12 failed not-sent;"
          "report 13 failed off;report 14 sent;");
  assert_int_equal(b->report.receipt,
                   PNUT_MESSAGES_MESSAGE_RECEIPT_NO_RECEIPT);

  /* Ended, and another mesh's */

  in.order = 2;
  assert_false(mesh_carry_report(&b->carry, MT, &in, NULL));
  UNTIL(b, calm(b));
  SAID(b, "");

  /* The slot is the newer order's as the older's answer comes */

  state(b, MC, READY, "");
  UNTIL(b, b->streams[0].credit == 4);
  push(b, 0, 15, "again and again");
  UNTIL(b, b->order == 5);
  UNTIL(b, calm(b));
  b->said[0] = '\0';
  b->holding = true;
  assert_true(report(b, 5, NOT_SENT, WHY(NO_ANSWER)));
  UNTIL(b, b->nheld == 1);
  push(b, 0, 15, "again and again");
  UNTIL(b, b->order == 6);
  b->holding = false;
  answer(b, PNUT_STATUS_BUSY, 0);
  pass(b, 3 * BUSY);
  SAID(b, "report 15 failed no-answer;send mc \"again and again\" 6;");
  assert_true(report(b, 6, ON_AIR, 0));
  UNTIL(b, calm(b));
  SAID(b, "report 15 sent;");

  /* A failure after the end, before the end was told: it does not count */

  push_to(b, 0, 16, "ch:0", "into a channel");
  UNTIL(b, b->order == 7);
  b->said[0] = '\0';
  b->holding = true;
  assert_true(report(b, 7, ON_AIR, 0));
  UNTIL(b, b->nheld == 1);
  assert_true(report(b, 7, NOT_SENT, WHY(RADIO)));
  b->holding = false;
  answer(b, PNUT_STATUS_OK, 0);
  UNTIL(b, calm(b));
  SAID(b, "report 16 sent;");
  assert_false(report(b, 7, NOT_SENT, WHY(RADIO)));
}

/****************************************************************************
 * Name: test_carry_away
 *
 * Description:
 *   Messages back after a while.  A transport it does not take at first is
 *   not asked for anything until it does: no report, no late receipt, no
 *   text that came.  What was put off for later is asked at once on a new
 *   connection.  A provider that went meanwhile: its reports first, then
 *   closed, and the new Take last.
 *
 ****************************************************************************/

static void test_carry_away(void **state_)
{
  FAR struct bench_s *b = *state_;
  static pnut_mesh_about_record_t r;
  uint64_t began;

  begin_fake(b);
  push(b, 0, 11, "one");
  push(b, 0, 12, "two");
  push(b, 0, 13, "three");
  UNTIL(b, b->order == 3);
  assert_true(report(b, 1, NOT_SENT, WHY(NO_ANSWER)));
  UNTIL(b, b->streams[0].credit == 2);
  UNTIL(b, calm(b));
  fake_goes(b);
  pass(b, 20);
  assert_true(report(b, 1, ARRIVED, 0));
  assert_true(report(b, 2, ON_AIR, 0));
  assert_int_equal(dm(b, "k1", "While it is away"), 0);
  b->said[0] = '\0';
  b->carry.config.old   = PATIENCE;
  b->carry.config.later = PATIENCE;
  odd(b, REGISTER, 1, PNUT_STATUS_DENIED, PNUT_MESSAGES_ERROR_CODE_DENIED);
  fake_comes(b);
  UNTIL(b, b->odd_times == 0);
  pass(b, 210);                   /* As again_during() */
  fake_goes(b);
  b->carry.config.later = LATER;
  odd(b, REGISTER, 1, PNUT_STATUS_DENIED, PNUT_MESSAGES_ERROR_CODE_DENIED);
  fake_comes(b);
  UNTIL(b, b->odd_times == 0);
  pass(b, LATER / 2);
  SAID(b, "register mc ready;register mc ready;");
  UNTIL(b, b->streams[0].open);
  UNTIL(b, calm(b));
  SAID(b, "register mc ready;take mc 2;report 12 sent;report 11 delivered;"
          "deliver k1;k1 kept;");

  /* Put off: a registration, two reports; and a busy one */

  b->carry.config.later = PATIENCE;
  b->carry.config.busy  = PATIENCE / 10;
  pass(b, 210);                   /* As again_during() */
  odd(b, REPORT, 2, PNUT_STATUS_INTERNAL, PNUT_MESSAGES_ERROR_CODE_STORE);
  assert_true(report(b, 2, NOT_SENT, WHY(NO_ANSWER)));
  UNTIL(b, b->odd_times == 1);
  UNTIL(b, calm(b));
  assert_true(report(b, 3, ON_AIR, 0));
  UNTIL(b, b->odd_times == 0);
  odd(b, REGISTER, 1, PNUT_STATUS_DENIED, PNUT_MESSAGES_ERROR_CODE_DENIED);
  about(&r, MC, 0);
  r.group_max = 99;
  assert_int_equal(mesh_carry_describe(&b->carry, &r), 0);
  UNTIL(b, b->odd_times == 0);
  UNTIL(b, calm(b));
  odd(b, DELIVER, 1, PNUT_STATUS_BUSY, 0);
  assert_int_equal(dm(b, "k2", "As it is busy"), 0);
  UNTIL(b, b->odd_times == 0);
  SAID(b, "report 12 failed no-answer;report 13 sent;register mc ready;"
          "deliver k2;");
  fake_goes(b);
  pass(b, 20);
  began = now_ms();
  fake_comes(b);
  UNTIL(b, strstr(b->said, "kept") != NULL);
  assert_true(now_ms() - began < PATIENCE / 40);
  SAID(b, "register mc ready;take mc 2;report 12 failed no-answer;"
          "report 13 sent;deliver k2;k2 kept;");

  /* The same of a late receipt */

  pass(b, 210);
  odd(b, REPORT, 1, PNUT_STATUS_INTERNAL, PNUT_MESSAGES_ERROR_CODE_STORE);
  assert_true(report(b, 2, ARRIVED, 0));
  UNTIL(b, b->odd_times == 0);
  UNTIL(b, calm(b));
  fake_goes(b);
  pass(b, 20);
  began = now_ms();
  b->said[0] = '\0';
  fake_comes(b);
  UNTIL(b, strstr(b->said, "delivered") != NULL);
  assert_true(now_ms() - began < PATIENCE / 20);
  UNTIL(b, calm(b));
  SAID(b, "register mc ready;take mc 3;report 12 delivered;");

  /* The provider went meanwhile */

  pass(b, 210);
  fake_goes(b);
  pass(b, 20);
  assert_true(report(b, 3, ARRIVED, 0));
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  take(b, MC, 4);
  fake_comes(b);
  UNTIL(b, b->streams[0].open);
  UNTIL(b, calm(b));
  SAID(b, "register mc ready;report 13 delivered;closed mc;take mc 4;");

  /* A late receipt too is told before the Take ends */

  push(b, 0, 14, "four");
  UNTIL(b, b->order == 4);
  assert_true(report(b, 4, NOT_SENT, WHY(NO_ANSWER)));
  UNTIL(b, b->streams[0].credit == 4);
  UNTIL(b, calm(b));
  b->said[0] = '\0';
  b->holding = true;
  state(b, MC, WAITING, "");
  UNTIL(b, b->nheld == 1);
  assert_true(report(b, 4, ARRIVED, 0));
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  answer(b, PNUT_STATUS_OK, 0);
  UNTIL(b, b->nheld == 1);
  pass(b, 20);
  SAID(b, "state mc waiting;report 14 delivered;");
  b->holding = false;
  answer(b, PNUT_STATUS_OK, 0);
  UNTIL(b, !b->streams[0].open);
  SAID(b, "closed mc;cancel mc;");
}

/****************************************************************************
 * Name: test_carry_described
 *
 * Description:
 *   A channel called otherwise while Messages is at something else, and
 *   told of twice here before that ends: it is described then.  One that
 *   went before it was described is not.
 *
 ****************************************************************************/

static void test_carry_described(void **state_)
{
  FAR struct bench_s *b = *state_;
  static pnut_mesh_about_record_t r;

  begin_fake(b);
  b->holding = true;
  state(b, MC, WAITING, "");
  UNTIL(b, b->nheld == 1);
  about(&r, MC, 3);
  strcpy(r.channels[1].name, "#another");
  assert_int_equal(mesh_carry_describe(&b->carry, &r), 0);
  r.channels[2] = r.channels[1];
  r.channels_count = 2;
  assert_int_equal(mesh_carry_describe(&b->carry, &r), 0);
  assert_int_equal(mesh_carry_describe(&b->carry, &r), 0);
  b->holding = false;
  answer(b, PNUT_STATUS_OK, 0);
  UNTIL(b, calm(b));
  SAID(b, "state mc waiting;describe mc ch:0 \"Public\" public;"
          "describe mc ch:1 \"#another\" public;");
}

/****************************************************************************
 * Name: test_carry_first
 *
 * Description:
 *   A channel's conversation that the owner begins: it has its name, and
 *   whether anyone may read it; and it is described as its text is handed
 *   over, for a Messages that did not remember it.  Also one that is begun
 *   again after it was deleted.
 *
 ****************************************************************************/

static void first_in(FAR struct bench_s *b, FAR const char *channel,
                     FAR const char *title, bool public)
{
  ui_send(b, MC, channel, true, "the first");
  UNTIL(b, strcmp(talk(b, channel)->about.title, title) == 0);
  assert_true(talk(b, channel)->about.group);
  assert_int_equal(talk(b, channel)->about.public, public);
}

static void test_carry_first(void **state_)
{
  FAR struct bench_s *b = *state_;

  /* It alone, and none that waits is forgotten for it */

  begin_fake(b);
  b->holding = true;
  describe(b, MC, 3);
  UNTIL(b, b->nheld == 1);
  push_to(b, 0, 11, "ch:2", "the first");
  UNTIL(b, b->order == 1);
  b->holding = false;
  answer(b, PNUT_STATUS_OK, 0);
  UNTIL(b, calm(b));
  SAID(b, "describe mc ch:0 \"Public\" public;send mc \"the first\" 1;"
          "describe mc ch:1 \"#made-up-1\" public;"
          "describe mc ch:2 \"#made-up-2\";");
  push_to(b, 0, 12, "ch:1", "the first");
  UNTIL(b, b->order == 2);
  UNTIL(b, calm(b));
  push(b, 0, 13, "to a node");
  UNTIL(b, b->order == 3);
  UNTIL(b, calm(b));
  SAID(b, "send mc \"the first\" 2;describe mc ch:1 \"#made-up-1\" public;"
          "send mc \"to a node\" 3;");
}

static void test_carry_first_real(void **state_)
{
  FAR struct bench_s *b = *state_;

  begin(b, 3);
  first_in(b, "ch:1", "#made-up-1", true);
  first_in(b, "ch:0", "Public", true);
  first_in(b, "ch:2", "#made-up-2", false);
  ui_delete(b, 0);
  UNTIL(b, talk(b, "ch:2") == NULL);
  first_in(b, "ch:2", "#made-up-2", false);
}

/****************************************************************************
 * Name: test_carry_first_quiet
 *
 * Description:
 *   A channel's conversation that the owner begins while the mesh is quiet:
 *   Messages fails the text itself, and nothing of it comes here; it has its
 *   name, and that anyone may read it, all the same, from its first moment.
 *   So has one joined while the mesh is quiet, and one after Messages was
 *   started again.  Nothing is written for those nobody writes in.
 *
 ****************************************************************************/

static void first_quiet(FAR struct bench_s *b, FAR const char *channel,
                        FAR const char *title, bool public)
{
  uint64_t message = ui_send(b, MC, channel, true, "the first");

  assert_int_equal(is(b, message), FAILED);
  assert_string_equal(why(b, message), "off");
  assert_string_equal(talk(b, channel)->about.title, title);
  assert_true(talk(b, channel)->about.group);
  assert_int_equal(talk(b, channel)->about.public, public);
  SAID(b, "");
}

static void test_carry_first_quiet(void **state_)
{
  FAR struct bench_s *b = *state_;

  real_comes(b);
  assert_int_equal(pnut_messages_connect(b->loop, MESSAGES_SERVICE, NULL, b,
                                         &b->ui), 0);
  b->ui_open = true;
  describe(b, MC, 3);
  state(b, MC, QUIET, "off");
  UNTIL(b, shown(b, MC) == QUIET);
  UNTIL(b, calm(b));
  first_quiet(b, "ch:1", "#made-up-1", true);
  first_quiet(b, "ch:2", "#made-up-2", false);
  describe(b, MC, 5);
  UNTIL(b, calm(b));
  first_quiet(b, "ch:3", "#made-up-3", true);

  real_goes(b);
  pass(b, 20);
  real_comes(b);
  UNTIL(b, shown(b, MC) == QUIET);
  UNTIL(b, calm(b));
  first_quiet(b, "ch:4", "#made-up-4", false);
  assert_null(talk(b, "ch:0"));
  assert_int_equal(__atomic_load_n(&g_nwrote, __ATOMIC_SEQ_CST), 4);
}

/****************************************************************************
 * Name: test_carry_nameless
 *
 * Description:
 *   A channel without a name is one whose name was lost: Messages is not
 *   told what it is, on any connection, nor when the owner writes in it, and
 *   its conversation keeps its name, and that anyone may read it.  Its texts
 *   are taken all the same.
 *
 ****************************************************************************/

static void test_carry_nameless(void **state_)
{
  FAR struct bench_s *b = *state_;
  static pnut_mesh_about_record_t r;
  int round;

  begin(b, 3);
  assert_int_equal(line(b, "ch:1", "c0", "With its name"), 0);
  UNTIL(b, talk(b, "ch:1") != NULL);
  assert_true(talk(b, "ch:1")->about.public);

  about(&r, MC, 3);
  r.channels[1].name[0] = '\0';
  r.channels[1].kind    = PNUT_MESH_CHANNEL_KIND_PRIVATE;
  assert_int_equal(mesh_carry_describe(&b->carry, &r), 0);
  for (round = 1; round < 3; round++)
    {
      UNTIL(b, calm(b));
      assert_int_equal(line(b, "ch:1", round == 1 ? "c1" : "c2", "Lost"), 0);
      UNTIL(b, talk(b, "ch:1") != NULL &&
               talk(b, "ch:1")->count == 2 * (uint32_t)round);
      ui_send(b, MC, "ch:1", true, "Ours");
      UNTIL(b, calm(b));
      assert_string_equal(talk(b, "ch:1")->about.title, "#made-up-1");
      assert_true(talk(b, "ch:1")->about.public);
      real_goes(b);
      pass(b, 20);
      real_comes(b);
      UNTIL(b, shown(b, MC) == READY);
    }

  UNTIL(b, talk(b, "ch:1") != NULL);
  UNTIL(b, calm(b));
  assert_string_equal(talk(b, "ch:1")->about.title, "#made-up-1");
  assert_true(talk(b, "ch:1")->about.public);

  /* It has its name again */

  strcpy(r.channels[1].name, "#another");
  r.channels[1].kind = PNUT_MESH_CHANNEL_KIND_NAMED;
  assert_int_equal(mesh_carry_describe(&b->carry, &r), 0);
  UNTIL(b, strcmp(talk(b, "ch:1")->about.title, "#another") == 0);
}

/****************************************************************************
 * Name: test_carry_transport
 *
 * Description:
 *   A transport as Messages is told it: its name, a label, the icon and tag
 *   and the two kinds with their limits and receipts, and that it takes
 *   only clean texts; one kind alone where the mesh has no other; its id for
 *   a label where it has no name.  What is no mesh, or one too many, is
 *   refused.
 *
 ****************************************************************************/

static void test_carry_transport(void **state_)
{
  FAR struct bench_s *b = *state_;
  static pnut_mesh_about_record_t r;
  static struct mesh_carry_s other;
  struct mesh_carry_config_s config;
  int i;

  /* The waits it has where it is given none */

  memset(&config, 0, sizeof(config));
  config.ops = &g_ops;
  assert_int_equal(mesh_carry_start(&other, &b->module, &config), 0);
  assert_int_equal(other.config.timeout, 10000);
  assert_int_equal(other.config.busy, 200);
  assert_int_equal(other.config.again, 1000);
  assert_int_equal(other.config.later, 10000);
  assert_int_equal(other.config.old, 60000);
  assert_int_equal(other.config.receipt, 600000);
  mesh_carry_stop(&other);

  fake_comes(b);
  describe(b, MC, 0);
  UNTIL(b, b->transport.name[0] != '\0');
  assert_string_equal(b->transport.name, MC);
  assert_string_equal(b->transport.label, "MeshCore");
  assert_string_equal(b->transport.icon, "lora");
  assert_string_equal(b->transport.tag, "MC");
  assert_int_equal(b->transport.state, WAITING);
  assert_true(b->transport.has_direct && b->transport.has_group);
  assert_int_equal(b->transport.direct.max, 160);
  assert_int_equal(b->transport.direct.unit,
                   PNUT_MESSAGES_TEXTS_UNIT_BYTES);
  assert_int_equal(b->transport.direct.receipt, ACKNOWLEDGED);
  assert_int_equal(b->transport.group.max, 150);
  assert_int_equal(b->transport.group.receipt,
                   PNUT_MESSAGES_MESSAGE_RECEIPT_NO_RECEIPT);
  assert_true(b->transport.clean);

  about(&r, MT, 0);
  r.network[0] = '\0';
  r.direct_max = 0;
  assert_int_equal(mesh_carry_describe(&b->carry, &r), 0);
  UNTIL(b, strcmp(b->transport.name, MT) == 0);
  assert_string_equal(b->transport.label, MT);
  assert_true(!b->transport.has_direct && b->transport.has_group);

  r.mesh[0] = '\0';
  assert_int_equal(mesh_carry_describe(&b->carry, &r), -EINVAL);
  for (i = 2; i < MESH_CARRY_MESHES; i++)
    {
      snprintf(r.mesh, sizeof(r.mesh), "org.example.mesh%d", i);
      assert_int_equal(mesh_carry_describe(&b->carry, &r), 0);
    }

  strcpy(r.mesh, "org.example.mesh.more");
  assert_int_equal(mesh_carry_describe(&b->carry, &r), -ENOSPC);
  assert_int_equal(mesh_carry_state(&b->carry, r.mesh, READY, ""), -ENOENT);
  assert_int_equal(mesh_carry_take(&b->carry, r.mesh, 1), -ENOENT);
  assert_int_equal(mesh_carry_close(&b->carry, r.mesh), -ENOENT);
  assert_int_equal(mesh_carry_state(&b->carry, MC, QUIET, ""), -EINVAL);
  assert_int_equal(mesh_carry_state(&b->carry, MC, QUIET, NULL), -EINVAL);
  assert_int_equal(mesh_carry_state(&b->carry, MC, QUIET + 1, "x"), -EINVAL);
}

/****************************************************************************
 * Name: test_carry_busy
 *
 * Description:
 *   Messages busy: the same call again after a wait, doubled each time, to
 *   ten times the first; what is more urgent goes first then.  After an
 *   answer the next wait is the first one again.
 *
 ****************************************************************************/

static void test_carry_busy(void **state_)
{
  static const int waits[] =
  {
    1, 2, 4, 8, 10, 10
  };

  FAR struct bench_s *b = *state_;
  int i;

  begin_fake(b);
  b->carry.config.old  = PATIENCE;
  b->carry.config.busy = 100;
  b->nat = 0;
  odd(b, DELIVER, 6, PNUT_STATUS_BUSY, 0);
  assert_int_equal(dm(b, "k1", "Six times busy"), 0);
  UNTIL(b, b->nat == 7);
  UNTIL(b, calm(b));
  SAID(b, "deliver k1;deliver k1;deliver k1;deliver k1;deliver k1;"
          "deliver k1;deliver k1;k1 kept;");
  for (i = 0; i < 6; i++)
    {
      LASTED(b->at[i + 1] - b->at[i], waits[i] * 100);
    }

  odd(b, DELIVER, 1, PNUT_STATUS_BUSY, 0);
  b->nat = 0;
  assert_int_equal(dm(b, "k2", "Once busy"), 0);
  UNTIL(b, b->nat == 1);
  state(b, MC, WAITING, "");
  pass(b, 25);
  SAID(b, "deliver k2;");
  UNTIL(b, b->nat == 3);
  UNTIL(b, calm(b));
  SAID(b, "state mc waiting;deliver k2;k2 kept;");
  LASTED(b->at[1] - b->at[0], 100);
}

/****************************************************************************
 * Name: test_carry_unanswered
 *
 * Description:
 *   A call that is not answered in its time is made again, whichever it is,
 *   and so is one that Messages cannot take now, not knowing who calls.
 *
 ****************************************************************************/

static void test_carry_unanswered(void **state_)
{
  FAR struct bench_s *b = *state_;
  static pnut_mesh_about_record_t r;

  fake_comes(b);
  odd(b, REGISTER, 1, -1, 0);
  describe(b, MC, 0);
  UNTIL(b, b->nat == 2);
  LASTED(b->at[1] - b->at[0], TIMEOUT + AGAIN);
  UNTIL(b, calm(b));
  SAID(b, "register mc waiting;register mc waiting;");

  odd(b, STATE, 1, -1, 0);
  state(b, MC, READY, "");
  UNTIL(b, b->nat == 4);
  UNTIL(b, calm(b));
  SAID(b, "state mc ready;state mc ready;");

  odd(b, TAKE, 1, -1, 0);
  take(b, MC, 4);
  UNTIL(b, b->streams[0].open);
  UNTIL(b, calm(b));
  SAID(b, "take mc 4;take mc 4;");
  push(b, 0, 11, "hello");
  UNTIL(b, b->order == 1);
  UNTIL(b, calm(b));
  SAID(b, "send mc \"hello\" 1;");

  odd(b, REPORT, 1, -1, 0);
  assert_true(report(b, 1, ON_AIR, 0));
  UNTIL(b, b->nat == 8);
  UNTIL(b, calm(b));
  SAID(b, "report 11 sent;report 11 sent;");

  odd(b, DELIVER, 1, -1, 0);
  assert_int_equal(dm(b, "k1", "A text"), 0);
  UNTIL(b, b->nat == 10);
  UNTIL(b, calm(b));
  SAID(b, "deliver k1;deliver k1;k1 kept;");

  odd(b, DESCRIBE, 1, -1, 0);
  describe(b, MC, 1);
  UNTIL(b, b->nat == 12);
  UNTIL(b, calm(b));
  SAID(b, "describe mc ch:0 \"Public\" public;"
          "describe mc ch:0 \"Public\" public;");

  odd(b, REGISTER, 2, PNUT_STATUS_UNAVAILABLE,
      PNUT_MESSAGES_ERROR_CODE_DENIED);
  describe(b, MT, 0);
  UNTIL(b, b->nat == 15);
  UNTIL(b, calm(b));
  SAID(b, "register mt waiting;register mt waiting;register mt waiting;");
  LASTED(b->at[14] - b->at[13], AGAIN);

  odd(b, REGISTER, 1, -1, 0);
  about(&r, MC, 1);
  r.group_max = 99;
  assert_int_equal(mesh_carry_describe(&b->carry, &r), 0);
  UNTIL(b, b->nat == 17);
  UNTIL(b, calm(b));
  SAID(b, "register mc ready;register mc ready;");
  assert_int_equal(b->transport.group.max, 99);

  /* A channel left while its description was not answered: not again */

  odd(b, DESCRIBE, 1, -1, 0);
  about(&r, MC, 2);
  r.group_max = 99;
  assert_int_equal(mesh_carry_describe(&b->carry, &r), 0);
  UNTIL(b, b->nat == 18);
  about(&r, MC, 1);
  r.group_max = 99;
  assert_int_equal(mesh_carry_describe(&b->carry, &r), 0);
  pass(b, TIMEOUT + 3 * AGAIN);
  SAID(b, "describe mc ch:1 \"#made-up-1\" public;");
}

/****************************************************************************
 * Name: test_carry_stuck
 *
 * Description:
 *   A registration that Messages cannot take, time after time, as while it
 *   cannot tell who calls, or that it never answers: between two tries
 *   everything else goes on.  Also of the same mesh, which Messages has as
 *   it was: its texts, its reports, and a new Take.
 *
 ****************************************************************************/

static void test_carry_stuck(void **state_)
{
  FAR struct bench_s *b = *state_;
  static pnut_mesh_about_record_t r;
  uint64_t first;
  int n;

  begin_fake(b);
  push(b, 0, 11, "one");
  push(b, 0, 12, "two");
  push(b, 0, 13, "three");
  UNTIL(b, b->order == 3);
  UNTIL(b, calm(b));
  b->said[0] = '\0';
  b->carry.config.again = 400;

  /* Another mesh's */

  odd(b, REGISTER, 1000, PNUT_STATUS_UNAVAILABLE,
      PNUT_MESSAGES_ERROR_CODE_DENIED);
  describe(b, MT, 0);
  assert_true(report(b, 1, ON_AIR, 0));
  assert_int_equal(dm(b, "k1", "Meanwhile"), 0);
  UNTIL(b, strstr(b->said, "kept") != NULL);
  SAID(b, "register mt waiting;report 11 sent;deliver k1;k1 kept;");
  n     = b->nat;
  first = b->at[n - 3];
  UNTIL(b, b->nat > n);
  SAID(b, "register mt waiting;");
  LASTED(b->at[n] - first, 400);

  /* Its own, described anew, and no answer at all */

  odd(b, REGISTER, 0, 0, 0);
  UNTIL(b, b->nat > n + 1);
  UNTIL(b, calm(b));
  b->said[0] = '\0';
  odd(b, REGISTER, 1000, -1, 0);
  about(&r, MC, 0);
  r.group_max = 99;
  assert_int_equal(mesh_carry_describe(&b->carry, &r), 0);
  assert_true(report(b, 2, ON_AIR, 0));
  assert_int_equal(dm(b, "k2", "Meanwhile"), 0);
  UNTIL(b, strstr(b->said, "kept") != NULL);
  SAID(b, "register mc ready;report 12 sent;deliver k2;k2 kept;");

  /* Its provider went and came: the new Take waits for no registration */

  assert_true(report(b, 3, ON_AIR, 0));
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  take(b, MC, 2);
  UNTIL(b, b->streams[0].open && b->streams[0].credit == 2);
  assert_non_null(strstr(b->said, "report 13 sent;"));
  assert_non_null(strstr(b->said, "closed mc;cancel mc;state mc ready;"));
  assert_true(b->odd_times > 0);

  /* Taken at last, and not told again */

  UNTIL(b, b->carry.call.kind == 0);
  odd(b, REGISTER, 0, 0, 0);
  b->said[0] = '\0';
  UNTIL(b, b->said[0] != '\0');
  pass(b, 600);
  SAID(b, "register mc ready;");
  assert_int_equal(b->transport.group.max, 99);
}

/****************************************************************************
 * Name: test_carry_unregistered
 *
 * Description:
 *   Messages does not know the transport any more: it is registered again,
 *   with its Take and its channels, and what was asked is asked again.
 *
 ****************************************************************************/

static void test_carry_unregistered(void **state_)
{
  FAR struct bench_s *b = *state_;

  begin_fake(b);
  describe(b, MC, 1);
  UNTIL(b, calm(b));
  SAID(b, "describe mc ch:0 \"Public\" public;");
  push(b, 0, 11, "hello");
  UNTIL(b, b->order == 1);
  SAID(b, "send mc \"hello\" 1;");

  odd(b, DELIVER, 1, PNUT_STATUS_DENIED,
      PNUT_MESSAGES_ERROR_CODE_UNREGISTERED);
  assert_int_equal(dm(b, "k1", "A text"), 0);
  UNTIL(b, strstr(b->said, "k1 kept") != NULL);
  UNTIL(b, calm(b));
  SAID(b, "deliver k1;cancel mc;register mc ready;take mc 3;deliver k1;"
          "k1 kept;"
          "describe mc ch:0 \"Public\" public;");

  odd(b, REPORT, 1, PNUT_STATUS_DENIED,
      PNUT_MESSAGES_ERROR_CODE_UNREGISTERED);
  assert_true(report(b, 1, ON_AIR, 0));
  UNTIL(b, calm(b) && b->odd_times == 0);
  UNTIL(b, b->streams[0].open);
  UNTIL(b, calm(b));
  SAID(b, "report 11 sent;cancel mc;register mc ready;take mc 3;"
          "report 11 sent;"
          "describe mc ch:0 \"Public\" public;");

  odd(b, STATE, 1, PNUT_STATUS_DENIED,
      PNUT_MESSAGES_ERROR_CODE_UNREGISTERED);
  state(b, MC, WAITING, "");
  UNTIL(b, calm(b) && b->odd_times == 0);
  UNTIL(b, strstr(b->said, "describe") != NULL);
  SAID(b, "state mc waiting;cancel mc;register mc waiting;take mc 3;"
          "describe mc ch:0 \"Public\" public;");
}

/****************************************************************************
 * Name: test_carry_refused
 *
 * Description:
 *   A transport that Messages refuses, or for which it is busy time after
 *   time, as with no place left, holds nobody else up: the others go on,
 *   and it is asked for again later.  What is refused of a transport that
 *   is there is let go: a text is not kept, a report counts as told.
 *
 ****************************************************************************/

static void test_carry_refused(void **state_)
{
  FAR struct bench_s *b = *state_;
  pnut_mesh_provider_received_request_t in;
  uint64_t first;
  int i;

  begin_fake(b);
  odd(b, REGISTER, 1, PNUT_STATUS_DENIED, PNUT_MESSAGES_ERROR_CODE_DENIED);
  describe(b, MT, 1);
  take(b, MT, 2);
  UNTIL(b, b->odd_times == 0);
  first = b->at[b->nat - 1];
  assert_int_equal(dm(b, "k1", "Meanwhile"), 0);
  UNTIL(b, calm(b));
  SAID(b, "register mt waiting;deliver k1;k1 kept;");
  UNTIL(b, b->streams[1].open);
  LASTED(now_ms() - first, LATER);
  UNTIL(b, calm(b));
  SAID(b, "register mt waiting;take mt 2;"
          "describe mt ch:0 \"Public\" public;");

  /* No place for the first: the second one's text goes before it */

  odd(b, REGISTER, MESH_CARRY_TRIES, PNUT_STATUS_BUSY, 0);
  fake_goes(b);
  fake_comes(b);
  UNTIL(b, b->odd_times == 0);
  b->said[0] = '\0';
  memset(&in, 0, sizeof(in));
  strcpy(in.peer, ADA);
  strcpy(in.key, "k2");
  assert_int_equal(mesh_carry_received(&b->carry, MT, &in, 0), 0);
  UNTIL(b, b->streams[0].open);
  UNTIL(b, calm(b));
  SAID(b, "register mt waiting;take mt 2;deliver k2;k2 kept;"
          "describe mt ch:0 \"Public\" public;"
          "register mc ready;take mc 4;");

  odd(b, DELIVER, 1, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_INVALID);
  assert_int_equal(dm(b, "k3", "Refused"), 0);
  UNTIL(b, calm(b) && b->odd_times == 0);
  SAID(b, "deliver k3;k3 not kept;");

  /* Four that failed, each report refused: four places free again */

  UNTIL(b, b->streams[0].credit == 4);
  for (i = 0; i < 4; i++)
    {
      push(b, 0, 20 + (uint64_t)i, "refused");
    }

  UNTIL(b, b->order == 4);
  odd(b, REPORT, 4, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_INVALID);
  for (i = 1; i <= 4; i++)
    {
      assert_true(report(b, (uint32_t)i, NOT_SENT, WHY(RADIO)));
    }

  UNTIL(b, b->streams[0].credit == 4);
  assert_int_equal(b->odd_times, 0);

  odd(b, STATE, 1, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_INVALID);
  b->said[0] = '\0';
  state(b, MC, QUIET, "off");
  pass(b, 3 * AGAIN);
  SAID(b, "state mc quiet off;");
}

/****************************************************************************
 * Name: test_carry_reasons
 *
 * Description:
 *   Each reason a provider gives, as the code Messages keeps.
 *
 ****************************************************************************/

struct reason_s
{
  int reason;
  FAR const char *refused;
  FAR const char *code;
};

static void test_carry_reasons(void **state_)
{
  static const struct reason_s reasons[] =
  {
    { WHY(NO_ANSWER), NULL, "no-answer" },
    { WHY(CHANNEL_BUSY), NULL, "radio-busy" },
    { WHY(AIR_TIME), "airplane", "air-time" },
    { WHY(NOT_ALLOWED), "airplane", "airplane" },
    { WHY(NOT_ALLOWED), "no-region", "no-region" },
    { WHY(NOT_ALLOWED), NULL, "not-sent" },
    { WHY(BAD_PEER), "airplane", "not-sent" },
    { WHY(BAD_TEXT), NULL, "not-sent" },
    { WHY(RADIO), NULL, "not-sent" },
    { WHY(NONE), NULL, "not-sent" },
    { 99, NULL, "not-sent" },
  };

  FAR struct bench_s *b = *state_;
  char expected[64];
  uint32_t i;

  begin_fake(b);
  for (i = 0; i < sizeof(reasons) / sizeof(reasons[0]); i++)
    {
      push(b, 0, 100 + i, "a text");
      UNTIL(b, b->order == i + 1);
      b->said[0] = '\0';
      assert_true(report_why(b, i + 1, NOT_SENT, reasons[i].reason,
                             reasons[i].refused));
      UNTIL(b, b->said[0] != '\0');
      UNTIL(b, calm(b));
      snprintf(expected, sizeof(expected), "report %d failed %s;",
               100 + (int)i, reasons[i].code);
      SAID(b, expected);
    }

  /* One that cannot be ordered at all */

  b->no_order = true;
  push(b, 0, 200, "to nobody");
  UNTIL(b, strstr(b->said, "report") != NULL);
  UNTIL(b, calm(b));
  SAID(b, "send mc \"to nobody\" 0;report 200 failed not-sent;");
  UNTIL(b, b->streams[0].credit == 4);
}

/****************************************************************************
 * Name: test_carry_out
 *
 * Description:
 *   Texts out: each ordered as Messages hands it over, four at once and the
 *   fifth when one of them ended.  A text to a node is sent, then
 *   delivered, acknowledged; into a channel, sent is the end.  A report of
 *   an order that is nobody's, or of a later one that adds nothing, changes
 *   nothing.
 *
 ****************************************************************************/

static void test_carry_out(void **state_)
{
  FAR struct bench_s *b = *state_;
  uint64_t text[6];
  int i;

  begin(b, 2);
  text[1] = ui_send(b, MC, ADA, false, "one");
  text[2] = ui_send(b, MC, "ch:0", true, "two");
  text[3] = ui_send(b, MC, ADA, false, "three");
  text[4] = ui_send(b, MC, ADA, false, "four");
  text[5] = ui_send(b, MC, ADA, false, "five");
  UNTIL(b, b->order == 4);
  pass(b, 100);
  SAID(b, "send mc \"one\" 1;send mc \"two\" 2;send mc \"three\" 3;"
          "send mc \"four\" 4;");
  assert_int_equal(is(b, text[4]), SENDING);
  assert_int_equal(is(b, text[5]), QUEUED);

  assert_true(report(b, 1, ON_AIR, 0));
  UNTIL(b, is(b, text[1]) == SENT);
  pass(b, 100);
  SAID(b, "");                    /* Sent to a node: its place is taken */

  assert_true(report(b, 2, ON_AIR, 0));
  UNTIL(b, b->order == 5);
  assert_int_equal(is(b, text[2]), SENT);
  SAID(b, "send mc \"five\" 5;");

  assert_true(report(b, 1, ARRIVED, 0));
  UNTIL(b, is(b, text[1]) == DELIVERED);
  assert_true(message_of(b, text[1])->flags & STORE_ACKED);
  assert_true(report(b, 3, NOT_SENT, WHY(NO_ANSWER)));
  UNTIL(b, is(b, text[3]) == FAILED);
  assert_string_equal(why(b, text[3]), "no-answer");

  assert_false(report(b, 0, ON_AIR, 0));
  assert_false(report(b, 99, ARRIVED, 0));
  assert_false(report(b, 2, ARRIVED, 0));      /* Over, and forgotten */
  report(b, 1, NOT_SENT, WHY(NO_ANSWER));
  report(b, 3, ON_AIR, 0);
  assert_true(report(b, 4, DONE, 0));          /* No word of a text */
  UNTIL(b, calm(b));
  pass(b, 50);
  assert_int_equal(is(b, text[1]), DELIVERED);
  assert_int_equal(is(b, text[2]), SENT);
  assert_int_equal(is(b, text[3]), FAILED);
  assert_int_equal(is(b, text[4]), SENDING);

  /* Two reports at once: only the last is worth telling */

  assert_true(report(b, 4, ON_AIR, 0));
  UNTIL(b, b->carry.call.kind != 0);
  assert_true(report(b, 5, ON_AIR, 0));
  assert_true(report(b, 5, ARRIVED, 0));
  UNTIL(b, is(b, text[5]) == DELIVERED);
  assert_int_equal(is(b, text[4]), SENT);
  assert_int_equal(wrote(text[5]), 3);         /* Queued, sending, this */

  for (i = 0; i < 4; i++)
    {
      ui_send(b, MC, ADA, false, "more");
    }

  UNTIL(b, b->order == 8);
  pass(b, 100);
  assert_int_equal(b->order, 8);               /* The fourth place is 4's */
}

/****************************************************************************
 * Name: test_carry_unclean
 *
 * Description:
 *   A text for a mesh with a character that is broken, or that nobody sees:
 *   whoever sends it hears so at once, and no order is made of it, to a node
 *   nor into a channel.  The next one goes.
 *
 ****************************************************************************/

static void test_carry_unclean(void **state_)
{
  static FAR const char * const unclean[] =
  {
    "rings\a", "a\ttab", "\xc2\x85", "cut \xc5"
  };

  FAR struct bench_s *b = *state_;
  size_t i;

  begin(b, 1);
  for (i = 0; i < 2 * sizeof(unclean) / sizeof(unclean[0]); i++)
    {
      b->answers = 0;
      ui_ask_send(b, MC, i % 2 == 0 ? ADA : "ch:0", i % 2 != 0,
                  unclean[i / 2]);
      UNTIL(b, b->answers > 0);
      assert_int_equal(b->status, PNUT_STATUS_INVALID);
      assert_int_equal(b->code, PNUT_MESSAGES_ERROR_CODE_BAD_TEXT);
    }

  ui_send(b, MC, ADA, false, "two\nlines, \xc5\xbc");
  UNTIL(b, b->order == 1);
  pass(b, 50);
  SAID(b, "send mc \"two\nlines, \xc5\xbc\" 1;");
}

/****************************************************************************
 * Name: test_carry_late
 *
 * Description:
 *   A receipt after its text failed: delivered after all, for as long as it
 *   counts; also while the text waits to be sent again, and it does not go
 *   then; and where it goes already, that order is given up and its place
 *   is free.  One of a deleted text is let go.  As many are remembered as
 *   there is room for, the first forgotten first.
 *
 ****************************************************************************/

static void fail_one(FAR struct bench_s *b, uint64_t text, uint32_t order)
{
  UNTIL(b, b->order == order);
  assert_true(report(b, order, ON_AIR, 0));
  assert_true(report(b, order, NOT_SENT, WHY(NO_ANSWER)));
  UNTIL(b, is(b, text) == FAILED);
}

static void test_carry_late(void **state_)
{
  FAR struct bench_s *b = *state_;
  uint64_t text;
  int i;

  begin(b, 0);
  text = ui_send(b, MC, ADA, false, "late");
  fail_one(b, text, 1);
  assert_true(report(b, 1, ARRIVED, 0));
  UNTIL(b, is(b, text) == DELIVERED);
  assert_true(message_of(b, text)->flags & STORE_ACKED);

  /* While it waits to be sent again */

  text = ui_send(b, MC, ADA, false, "waits");
  fail_one(b, text, 2);
  state(b, MC, WAITING, "");
  UNTIL(b, shown(b, MC) == WAITING);
  ui_again(b, text);
  assert_int_equal(is(b, text), QUEUED);
  b->said[0] = '\0';
  assert_true(report(b, 2, ARRIVED, 0));
  UNTIL(b, is(b, text) == DELIVERED);
  state(b, MC, READY, "");
  UNTIL(b, shown(b, MC) == READY);
  pass(b, 50);
  SAID(b, "");

  /* On its way here again as the receipt is told: not ordered */

  text = ui_send(b, MC, ADA, false, "crosses");
  fail_one(b, text, 3);
  b->said[0] = '\0';
  g_no_room = true;
  ui_again(b, text);
  UNTIL(b, is(b, text) == SENDING);
  assert_true(report(b, 3, ARRIVED, 0));
  g_no_room = false;
  UNTIL(b, is(b, text) == DELIVERED);
  pass(b, MESSAGES_PUSH_MS + 200);
  SAID(b, "");
  assert_int_equal(is(b, text), DELIVERED);

  /* Ordered again already: that order is given up, its place free */

  text = ui_send(b, MC, ADA, false, "again");
  fail_one(b, text, 4);
  ui_again(b, text);
  UNTIL(b, b->order == 5);
  b->said[0] = '\0';
  assert_true(report(b, 4, ON_AIR, 0));        /* The older's: passed over */
  assert_true(report(b, 4, NOT_SENT, WHY(NO_ANSWER)));
  pass(b, 50);
  assert_int_equal(is(b, text), SENDING);
  assert_true(report(b, 4, ARRIVED, 0));
  UNTIL(b, is(b, text) == DELIVERED);
  SAID(b, "give up 5;");
  report(b, 5, NOT_SENT, WHY(NO_ANSWER));
  UNTIL(b, calm(b));
  assert_int_equal(is(b, text), DELIVERED);

  /* Deleted */

  text = ui_send(b, MC, ADA, false, "deleted");
  fail_one(b, text, 6);
  ui_delete(b, text);
  b->said[0] = '\0';
  assert_true(report(b, 6, ARRIVED, 0));
  UNTIL(b, calm(b));
  SAID(b, "");
  assert_false(report(b, 6, ARRIVED, 0));

  /* Too late */

  text = ui_send(b, MC, ADA, false, "too late");
  fail_one(b, text, 7);
  pass(b, RECEIPT + 50);
  report(b, 7, ARRIVED, 0);
  UNTIL(b, calm(b));
  assert_int_equal(is(b, text), FAILED);

  /* The seventeenth: the first is forgotten, the second is not */

  text = ui_send(b, MC, ADA, false, "first");
  fail_one(b, text, 8);
  for (i = 0; i < MESH_CARRY_LATE; i++)
    {
      fail_one(b, ui_send(b, MC, ADA, false, "more"), 9 + (uint32_t)i);
    }

  assert_false(report(b, 8, ARRIVED, 0));
  assert_true(report(b, 9, ARRIVED, 0));
  UNTIL(b, is(b, text + 1) == DELIVERED);
  assert_int_equal(is(b, text), FAILED);
  UNTIL(b, b->carry.meshes[0]->credit == 4);
}

/****************************************************************************
 * Name: test_carry_late_kept
 *
 * Description:
 *   A late receipt that Messages has not heard yet keeps its place among
 *   those remembered, though it is the oldest and all are taken: another
 *   goes.  Also while it is being told, since that may have to be repeated.
 *
 ****************************************************************************/

static void test_carry_late_kept(void **state_)
{
  FAR struct bench_s *b = *state_;
  uint32_t i;

  begin_fake(b);
  b->carry.config.receipt = 10 * PATIENCE;
  for (i = 1; i <= MESH_CARRY_LATE; i++)
    {
      push(b, 0, 100 + i, "a text");
      UNTIL(b, b->order == i);
      assert_true(report(b, i, NOT_SENT, WHY(NO_ANSWER)));
      UNTIL(b, b->streams[0].credit == 4);
      pass(b, 5);                 /* No two end in the same ms */
    }

  /* An order ends as the first one's receipt is told, and is not heard */

  push(b, 0, 201, "again");
  UNTIL(b, b->order == 17);
  UNTIL(b, calm(b));
  b->said[0] = '\0';
  b->holding = true;
  assert_true(report(b, 1, ARRIVED, 0));
  UNTIL(b, b->nheld == 1);
  push(b, 0, 201, "again");
  UNTIL(b, b->order == 18);
  b->holding = false;
  answer(b, PNUT_STATUS_BUSY, 0);
  pass(b, 3 * BUSY);
  UNTIL(b, calm(b));
  SAID(b, "report 101 delivered;give up 17;send mc \"again\" 18;"
          "report 101 delivered;");
  assert_false(report(b, 2, ARRIVED, 0));

  /* Two end as the oldest's receipt waits for Messages, which is away; the
   * first one's was told, and may go
   */

  push(b, 0, 202, "one more");
  UNTIL(b, b->order == 19);
  UNTIL(b, calm(b));
  fake_goes(b);
  pass(b, 20);
  b->said[0] = '\0';
  assert_true(report(b, 3, ARRIVED, 0));
  assert_true(report(b, 18, NOT_SENT, WHY(NO_ANSWER)));
  assert_true(report(b, 19, NOT_SENT, WHY(NO_ANSWER)));
  fake_comes(b);
  UNTIL(b, b->streams[0].open);
  UNTIL(b, calm(b));
  SAID(b, "register mc ready;take mc 2;report 201 failed no-answer;"
          "report 202 failed no-answer;report 103 delivered;");
  assert_false(report(b, 4, ARRIVED, 0));
  assert_true(report(b, 5, ARRIVED, 0));
  UNTIL(b, calm(b));
  SAID(b, "report 105 delivered;");

  /* The last one's text was deleted: its place is taken before the oldest's
   */

  odd(b, REPORT, 1, PNUT_STATUS_NOTFOUND,
      PNUT_MESSAGES_ERROR_CODE_NOT_FOUND);
  assert_true(report(b, 19, ARRIVED, 0));
  UNTIL(b, b->odd_times == 0);
  UNTIL(b, calm(b));
  assert_false(report(b, 19, ARRIVED, 0));
  push(b, 0, 203, "the last");
  UNTIL(b, b->order == 20);
  assert_true(report(b, 20, NOT_SENT, WHY(NO_ANSWER)));
  UNTIL(b, b->streams[0].credit == 4);
  assert_true(report(b, 3, ARRIVED, 0));
}

/****************************************************************************
 * Name: test_carry_again
 *
 * Description:
 *   A text still under way that Messages marked as not known to be sent,
 *   as it was away, and that its owner sent again: the older order is given
 *   up and a new one takes its place.  Of the older only a receipt counts.
 *   One whose receipt came while Messages was away does not go again.
 *
 ****************************************************************************/

static void test_carry_again(void **state_)
{
  FAR struct bench_s *b = *state_;
  uint64_t text[3];

  begin(b, 0);
  text[0] = ui_send(b, MC, ADA, false, "one");
  text[1] = ui_send(b, MC, ADA, false, "two");
  UNTIL(b, b->order == 2);
  real_goes(b);
  pass(b, 20);
  assert_true(report(b, 2, ARRIVED, 0));
  b->said[0] = '\0';

  /* Sent again before the mesh is there again */

  b->carry.config.busy = 1500;
  real_comes(b);
  UNTIL(b, b->messages->loaded);
  UNTIL(b, is(b, text[0]) == UNCONFIRMED);
  UNTIL(b, is(b, text[1]) == UNCONFIRMED || is(b, text[1]) == DELIVERED);
  ui_again(b, text[0]);
  UNTIL(b, b->order == 3);
  UNTIL(b, is(b, text[1]) == DELIVERED);
  UNTIL(b, calm(b));
  SAID(b, "give up 1;send mc \"one\" 3;");
  assert_int_equal(b->carry.meshes[0]->credit, 3);

  assert_true(report(b, 1, ON_AIR, 0));
  assert_true(report(b, 1, NOT_SENT, WHY(NO_ANSWER)));
  pass(b, 50);
  assert_int_equal(is(b, text[0]), SENDING);
  assert_true(report(b, 3, ON_AIR, 0));
  UNTIL(b, is(b, text[0]) == SENT);
  assert_true(report(b, 1, ARRIVED, 0));
  UNTIL(b, is(b, text[0]) == DELIVERED);
  UNTIL(b, b->carry.meshes[0]->credit == 4);
  SAID(b, "give up 3;");

  /* The receipt was not told yet as the text comes again: Messages lost
   * the connection, and the Take goes before the reports
   */

  text[2] = ui_send(b, MC, ADA, false, "three");
  UNTIL(b, b->order == 4);
  real_goes(b);
  pass(b, 20);
  real_comes(b);
  UNTIL(b, b->messages->loaded);
  UNTIL(b, is(b, text[2]) == UNCONFIRMED);
  b->said[0] = '\0';
  g_no_room = true;
  ui_again(b, text[2]);
  UNTIL(b, is(b, text[2]) == SENDING);
  hold_write();
  assert_true(report(b, 4, ARRIVED, 0));
  UNTIL(b, write_held());
  g_no_room = false;
  pass(b, MESSAGES_PUSH_MS + 100);
  let_go();
  UNTIL(b, is(b, text[2]) == DELIVERED);
  UNTIL(b, b->carry.meshes[0]->credit == 4);
  SAID(b, "");
}

/****************************************************************************
 * Name: test_carry_deleted
 *
 * Description:
 *   A text deleted while it is under way: the layer hears of it as its next
 *   report is not found, gives the order up, and the place is free; without
 *   giving up what is over anyway.
 *
 ****************************************************************************/

static void test_carry_deleted(void **state_)
{
  FAR struct bench_s *b = *state_;
  uint64_t text;

  begin(b, 0);
  text = ui_send(b, MC, ADA, false, "one");
  UNTIL(b, b->order == 1);
  ui_delete(b, text);
  b->said[0] = '\0';
  assert_int_equal(b->carry.meshes[0]->credit, 3);
  assert_true(report(b, 1, ON_AIR, 0));
  UNTIL(b, b->carry.meshes[0]->credit == 4);
  SAID(b, "give up 1;");
  assert_false(report(b, 1, ARRIVED, 0));

  text = ui_send(b, MC, ADA, false, "two");
  UNTIL(b, b->order == 2);
  ui_delete(b, text);
  b->said[0] = '\0';
  assert_true(report(b, 2, NOT_SENT, WHY(NO_ANSWER)));
  UNTIL(b, b->carry.meshes[0]->credit == 4);
  SAID(b, "");
}

/****************************************************************************
 * Name: test_carry_quiet
 *
 * Description:
 *   A mesh gone quiet: every order under way is given up, Messages hears
 *   the state first, and then that each text failed for the same reason;
 *   what waited there fails too, and so does one that was on its way here,
 *   never ordered.  What was over stays as it was.  The Take stays: ready
 *   again, the next text comes by it.
 *
 ****************************************************************************/

static void test_carry_quiet(void **state_)
{
  FAR struct bench_s *b = *state_;
  uint64_t text[7];
  uint16_t stream;
  int i;

  begin(b, 1);
  stream = b->carry.meshes[0]->stream;
  for (i = 1; i <= 5; i++)
    {
      text[i] = ui_send(b, MC, ADA, false, "a text");
    }

  UNTIL(b, b->order == 4);
  assert_true(report(b, 1, ON_AIR, 0));
  UNTIL(b, is(b, text[1]) == SENT);
  assert_true(report(b, 2, NOT_SENT, WHY(CHANNEL_BUSY)));
  b->said[0] = '\0';
  state(b, MC, QUIET, "switched Meshtastic");
  SAID(b, "give up 1;give up 3;give up 4;");
  UNTIL(b, is(b, text[5]) == FAILED && is(b, text[4]) == FAILED);
  UNTIL(b, calm(b));
  for (i = 1; i <= 5; i++)
    {
      assert_int_equal(is(b, text[i]), FAILED);
      assert_string_equal(why(b, text[i]), i == 2 ? "radio-busy" :
                          "switched Meshtastic");
    }

  SAID(b, "");
  text[6] = ui_send(b, MC, ADA, false, "while quiet");
  assert_int_equal(is(b, text[6]), FAILED);
  report(b, 3, NOT_SENT, WHY(NOT_ALLOWED));
  state(b, MC, READY, "");
  UNTIL(b, shown(b, MC) == READY);
  text[6] = ui_send(b, MC, ADA, false, "after");
  UNTIL(b, b->order == 5);
  SAID(b, "send mc \"after\" 5;");
  assert_int_equal(b->carry.meshes[0]->stream, stream);
  assert_string_equal(why(b, text[3]), "switched Meshtastic");

  /* Every reason a mesh is quiet for is what the owner reads of a text */

  UNTIL(b, calm(b));
  for (i = 0; i < 7; i++)
    {
      static const char *const codes[] =
      {
        "off", "airplane", "no-region", "no-identity", "keys-lost",
        "keys-newer", "switched org.example.mesh.other"
      };

      uint64_t failed;

      describe(b, MT, 0);
      assert_int_equal(mesh_carry_state(&b->carry, MT, QUIET, codes[i]), 0);
      UNTIL(b, shown(b, MT) == QUIET);
      UNTIL(b, calm(b));
      failed = ui_send(b, MT, ADA, false, "at once");
      assert_int_equal(is(b, failed), FAILED);
      assert_string_equal(why(b, failed), codes[i]);
    }

  /* Waiting touches nothing */

  state(b, MC, WAITING, "");
  UNTIL(b, shown(b, MC) == WAITING);
  assert_true(report(b, 5, ON_AIR, 0));
  UNTIL(b, is(b, text[6]) == SENT);
  assert_int_equal(b->carry.meshes[0]->stream, stream);
  SAID(b, "");
}

static void test_carry_quiet_order(void **state_)
{
  FAR struct bench_s *b = *state_;

  begin_fake(b);
  push(b, 0, 11, "one");
  push(b, 0, 12, "two");
  UNTIL(b, b->order == 2);
  assert_true(report(b, 2, ON_AIR, 0));
  UNTIL(b, calm(b));
  b->said[0] = '\0';
  push(b, 0, 13, "on its way");
  state(b, MC, QUIET, "airplane");
  UNTIL(b, strstr(b->said, "report 13") != NULL);
  UNTIL(b, calm(b));
  SAID(b, "give up 1;give up 2;state mc quiet airplane;"
          "report 11 failed airplane;report 12 failed airplane;"
          "report 13 failed airplane;");
  assert_true(b->streams[0].open);

  /* A receipt that crossed the giving up still counts */

  assert_true(report(b, 2, ARRIVED, 0));
  UNTIL(b, calm(b));
  SAID(b, "report 12 delivered;");

  /* Quiet again for another reason: nothing is under way */

  state(b, MC, QUIET, "off");
  UNTIL(b, calm(b));
  SAID(b, "state mc quiet off;");
  UNTIL(b, b->streams[0].credit == 4);
}

/****************************************************************************
 * Name: test_carry_closed
 *
 * Description:
 *   The provider gone: what was not told yet is told, and answered, before
 *   the Take is cancelled, so that each text is written once more and no
 *   more; one sent stays sent, one not reported is not known to be sent.  A
 *   new Take asked for at once opens after that, and no text is ordered in
 *   between.  Also as a write takes long, with nothing under way, and with
 *   Messages away.
 *
 ****************************************************************************/

static void test_carry_closed(void **state_)
{
  FAR struct bench_s *b = *state_;
  uint64_t text[7];
  uint16_t stream;
  int i;

  begin(b, 0);
  stream = b->carry.meshes[0]->stream;
  for (i = 1; i <= 5; i++)
    {
      text[i] = ui_send(b, MC, ADA, false, "a text");
    }

  UNTIL(b, b->order == 4);
  assert_true(report(b, 1, ON_AIR, 0));
  UNTIL(b, is(b, text[1]) == SENT);
  UNTIL(b, calm(b));
  b->said[0] = '\0';

  hold_write();
  assert_true(report(b, 2, ARRIVED, 0));
  assert_true(report(b, 3, NOT_SENT, WHY(NO_ANSWER)));
  UNTIL(b, write_held());
  state(b, MC, WAITING, "");
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  take(b, MC, 4);
  pass(b, 100);
  SAID(b, "");
  assert_true(b->messages->transports[0].stream.open);
  let_go();
  UNTIL(b, b->said[0] != '\0');
  SAID(b, "closed mc;");
  UNTIL(b, is(b, text[4]) == UNCONFIRMED);
  UNTIL(b, calm(b));
  assert_int_equal(is(b, text[1]), SENT);
  assert_int_equal(is(b, text[2]), DELIVERED);
  assert_int_equal(is(b, text[3]), FAILED);
  assert_int_equal(is(b, text[5]), QUEUED);
  for (i = 1; i <= 4; i++)
    {
      assert_int_equal(wrote(text[i]), 2);     /* As it was sent, and this */
    }

  assert_int_not_equal(b->carry.meshes[0]->stream, stream);
  assert_int_equal(b->order, 4);
  state(b, MC, READY, "");
  UNTIL(b, b->order == 5);
  SAID(b, "send mc \"a text\" 5;");
  assert_int_equal(b->carry.meshes[0]->credit, 3);

  /* Its reports come to nothing now, but for a receipt */

  report(b, 4, ON_AIR, 0);
  pass(b, 50);
  assert_int_equal(is(b, text[4]), UNCONFIRMED);

  /* From closed() itself, with nothing to tell */

  b->take_again = true;
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  UNTIL(b, is(b, text[5]) == UNCONFIRMED);
  SAID(b, "closed mc;");
  text[6] = ui_send(b, MC, ADA, false, "the next");
  UNTIL(b, b->order == 6);

  /* Without a new Take the mesh is shown as waiting, and texts wait */

  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  UNTIL(b, shown(b, MC) == WAITING);
  b->said[0] = '\0';
  text[6] = ui_send(b, MC, ADA, false, "nobody there");
  pass(b, 50);
  assert_int_equal(is(b, text[6]), QUEUED);
  SAID(b, "");
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  SAID(b, "closed mc;");

  /* With Messages away, and a report it has not heard */

  take(b, MC, 1);
  UNTIL(b, b->order == 7);
  real_goes(b);
  pass(b, 20);
  b->said[0] = '\0';
  assert_true(report(b, 7, ON_AIR, 0));
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  take(b, MC, 4);
  pass(b, 50);
  SAID(b, "");
  real_comes(b);
  UNTIL(b, b->said[0] != '\0');
  SAID(b, "closed mc;");
  assert_int_equal(is(b, text[6]), SENT);
  UNTIL(b, shown(b, MC) == READY);
}

static void test_carry_close_order(void **state_)
{
  FAR struct bench_s *b = *state_;

  /* The provider gone while the Take is being opened */

  fake_comes(b);
  b->holding = true;
  describe(b, MC, 0);
  state(b, MC, READY, "");
  UNTIL(b, b->nheld == 1);
  answer(b, PNUT_STATUS_OK, 0);
  take(b, MC, 4);
  UNTIL(b, b->nheld == 1);
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  take(b, MC, 2);
  pass(b, 50);
  SAID(b, "register mc ready;take mc 4;");
  b->holding = false;
  answer(b, PNUT_STATUS_OK, 0);
  UNTIL(b, b->streams[0].open && b->streams[0].credit == 2);
  UNTIL(b, calm(b));
  SAID(b, "state mc waiting;closed mc;cancel mc;state mc ready;take mc 2;");

  /* A text handed over as it closes is not ordered; reports of both kinds
   * go first, but Messages hears before all that the mesh waits
   */

  push(b, 0, 11, "one");
  push(b, 0, 12, "two");
  UNTIL(b, b->order == 2);
  b->said[0] = '\0';
  b->holding = true;
  assert_int_equal(dm(b, "k1", "A slow one"), 0);
  UNTIL(b, b->nheld == 1);
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  take(b, MC, 2);
  pass(b, 20);
  SAID(b, "deliver k1;");
  b->holding = false;
  answer(b, PNUT_STATUS_OK, 0);
  UNTIL(b, b->carry.meshes[0]->closing == false);
  UNTIL(b, b->streams[0].open && b->streams[0].credit == 2);
  UNTIL(b, calm(b));
  SAID(b, "k1 kept;state mc waiting;closed mc;cancel mc;state mc ready;"
          "take mc 2;");

  push(b, 0, 13, "three");
  UNTIL(b, b->order == 3);
  b->said[0] = '\0';
  b->holding = true;
  assert_true(report(b, 3, ON_AIR, 0));
  UNTIL(b, b->nheld == 1);
  push(b, 0, 14, "too late");
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  pass(b, 50);
  SAID(b, "report 13 sent;");
  assert_true(report(b, 3, ARRIVED, 0));       /* It crossed: true, so told */
  answer(b, PNUT_STATUS_OK, 0);
  UNTIL(b, b->nheld == 1);
  SAID(b, "state mc waiting;");
  answer(b, PNUT_STATUS_OK, 0);
  UNTIL(b, b->nheld == 1);
  pass(b, 20);
  SAID(b, "report 13 delivered;");
  b->holding = false;
  answer(b, PNUT_STATUS_OK, 0);
  UNTIL(b, !b->streams[0].open);
  UNTIL(b, calm(b));
  SAID(b, "report 14 failed not-sent;closed mc;cancel mc;state mc ready;");

  /* While it closes, no credit is given for the places that get free, and
   * a mesh that goes quiet then changes nothing for its texts
   */

  take(b, MC, 3);
  UNTIL(b, b->streams[0].open);
  UNTIL(b, calm(b));
  push(b, 0, 15, "four");
  push(b, 0, 16, "five");
  push(b, 0, 17, "six");
  UNTIL(b, b->order == 6);
  b->said[0] = '\0';
  b->holding = true;
  assert_true(report(b, 4, NOT_SENT, WHY(NO_ANSWER)));
  assert_true(report(b, 5, NOT_SENT, WHY(NO_ANSWER)));
  UNTIL(b, b->nheld == 1);
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  answer(b, PNUT_STATUS_OK, 0);
  UNTIL(b, b->nheld == 1);
  answer(b, PNUT_STATUS_OK, 0);
  UNTIL(b, b->nheld == 1);
  pass(b, 20);
  assert_int_equal(b->streams[0].credit, 0);
  state(b, MC, QUIET, "off");
  SAID(b, "report 15 failed no-answer;state mc waiting;"
          "report 16 failed no-answer;");
  b->holding = false;
  answer(b, PNUT_STATUS_OK, 0);
  UNTIL(b, !b->streams[0].open);
  UNTIL(b, calm(b));
  SAID(b, "closed mc;cancel mc;state mc quiet off;");

  /* Twice before the first ends, as a provider that comes and goes: closed
   * once, and the last Take asked for opens
   */

  state(b, MC, READY, "");
  take(b, MC, 3);
  UNTIL(b, b->streams[0].open);
  UNTIL(b, calm(b));
  push(b, 0, 18, "seven");
  UNTIL(b, b->order == 7);
  b->said[0] = '\0';
  b->holding = true;
  assert_true(report(b, 7, ON_AIR, 0));
  UNTIL(b, b->nheld == 1);
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  take(b, MC, 3);
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  take(b, MC, 2);
  b->holding = false;
  answer(b, PNUT_STATUS_OK, 0);
  UNTIL(b, b->streams[0].open && b->streams[0].credit == 2);
  UNTIL(b, calm(b));
  SAID(b, "report 18 sent;state mc waiting;closed mc;cancel mc;"
          "state mc ready;take mc 2;");
}

/****************************************************************************
 * Name: test_carry_close_crossing
 *
 * Description:
 *   A text that Messages hands over as its mesh closes was never ordered,
 *   and is told so.  So Messages hears first that the mesh waits, whatever
 *   the mesh is else, and the Take ends once that is answered: until then
 *   one may be on its way.  Not told: one whose older order is under way,
 *   which may have gone.  A mesh gone quiet gives its reason; and one that
 *   arrived after all is delivered.
 *
 ****************************************************************************/

static void go_given_up(FAR struct bench_s *b)
{
  b->as_given_up = NULL;
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
}

static void test_carry_close_crossing(void **state_)
{
  FAR struct bench_s *b = *state_;

  begin_fake(b);
  push(b, 0, 11, "one");
  push(b, 0, 12, "two");
  UNTIL(b, b->order == 2);
  assert_true(report(b, 2, NOT_SENT, WHY(NO_ANSWER)));
  UNTIL(b, calm(b));
  b->said[0] = '\0';

  b->holding = true;
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  take(b, MC, 4);
  UNTIL(b, b->nheld == 1);
  push(b, 0, 13, "crossed");
  push(b, 0, 11, "one, again");
  push(b, 0, 12, "two, again");
  pass(b, 50);
  assert_true(report(b, 2, ARRIVED, 0));
  SAID(b, "state mc waiting;");
  assert_true(b->streams[0].open);
  b->holding = false;
  answer(b, PNUT_STATUS_OK, 0);
  UNTIL(b, b->streams[0].open && b->streams[0].credit == 4);
  UNTIL(b, calm(b));
  SAID(b, "report 13 failed not-sent;report 12 delivered;closed mc;"
          "cancel mc;state mc ready;take mc 4;");
  assert_int_equal(b->order, 2);

  /* The receipt came first */

  push(b, 0, 14, "three");
  UNTIL(b, b->order == 3);
  assert_true(report(b, 3, NOT_SENT, WHY(NO_ANSWER)));
  UNTIL(b, calm(b));
  assert_true(report(b, 3, ARRIVED, 0));
  UNTIL(b, calm(b));
  b->said[0] = '\0';
  b->holding = true;
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  UNTIL(b, b->nheld == 1);
  push(b, 0, 14, "three, again");
  pass(b, 20);
  b->holding = false;
  answer(b, PNUT_STATUS_OK, 0);
  UNTIL(b, !b->streams[0].open);
  UNTIL(b, calm(b));
  SAID(b, "state mc waiting;report 14 delivered;closed mc;cancel mc;"
          "state mc ready;");

  /* Quiet */

  take(b, MC, 4);
  UNTIL(b, b->streams[0].open);
  UNTIL(b, calm(b));
  b->said[0] = '\0';
  b->holding = true;
  state(b, MC, QUIET, "airplane");
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  UNTIL(b, b->nheld == 1);
  push(b, 0, 15, "crossed");
  pass(b, 20);
  b->holding = false;
  answer(b, PNUT_STATUS_OK, 0);
  UNTIL(b, !b->streams[0].open);
  UNTIL(b, calm(b));
  SAID(b, "state mc quiet airplane;report 15 failed airplane;closed mc;"
          "cancel mc;");

  /* It closes as the older order of a text sent again is given up */

  state(b, MC, READY, "");
  take(b, MC, 4);
  UNTIL(b, b->streams[0].open);
  UNTIL(b, calm(b));
  push(b, 0, 16, "four");
  UNTIL(b, b->order == 4);
  b->said[0] = '\0';
  b->as_given_up = go_given_up;
  push(b, 0, 16, "four, again");
  UNTIL(b, !b->streams[0].open);
  UNTIL(b, calm(b));
  SAID(b, "give up 4;state mc waiting;closed mc;cancel mc;state mc ready;");
}

/****************************************************************************
 * Name: test_carry_close_unheard
 *
 * Description:
 *   Messages does not hear that the closing mesh waits: said again, and the
 *   Take stays until then; also where it was said as the mesh described
 *   itself anew, which Messages does not take.  One that refuses the state,
 *   or went, holds nothing up; nor does another mesh's call, where Messages
 *   knew already that this one waits.
 *
 ****************************************************************************/

static void test_carry_close_unheard(void **state_)
{
  FAR struct bench_s *b = *state_;
  static pnut_mesh_about_record_t r;

  begin_fake(b);
  odd(b, STATE, 1, -1, 0);
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  UNTIL(b, !b->streams[0].open);
  UNTIL(b, calm(b));
  SAID(b, "state mc waiting;state mc waiting;closed mc;cancel mc;"
          "state mc ready;");

  take(b, MC, 4);
  UNTIL(b, b->streams[0].open);
  UNTIL(b, calm(b));
  b->said[0] = '\0';
  odd(b, REGISTER, 1, PNUT_STATUS_UNAVAILABLE,
      PNUT_MESSAGES_ERROR_CODE_DENIED);
  b->carry.config.again = PATIENCE;
  about(&r, MC, 0);
  r.group_max = 99;
  state(b, MC, WAITING, "");
  UNTIL(b, calm(b));
  state(b, MC, READY, "");
  UNTIL(b, calm(b));
  SAID(b, "state mc waiting;state mc ready;");
  b->holding = true;
  assert_int_equal(dm(b, "k1", "A slow one"), 0);
  UNTIL(b, b->nheld == 1);
  assert_int_equal(mesh_carry_describe(&b->carry, &r), 0);
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  b->holding = false;
  answer(b, PNUT_STATUS_OK, 0);
  UNTIL(b, !b->streams[0].open);
  UNTIL(b, calm(b));
  SAID(b, "deliver k1;k1 kept;register mc waiting;state mc waiting;"
          "closed mc;cancel mc;state mc ready;");

  take(b, MC, 4);
  UNTIL(b, b->streams[0].open);
  UNTIL(b, calm(b));
  b->said[0] = '\0';
  odd(b, STATE, 1, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_INVALID);
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  UNTIL(b, !b->streams[0].open);
  UNTIL(b, calm(b));
  SAID(b, "state mc waiting;closed mc;cancel mc;state mc ready;");

  take(b, MC, 4);
  UNTIL(b, b->streams[0].open);
  UNTIL(b, calm(b));
  b->said[0] = '\0';
  b->holding = true;
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  UNTIL(b, b->nheld == 1);
  fake_goes(b);
  UNTIL(b, strstr(b->said, "closed") != NULL);
  SAID(b, "state mc waiting;closed mc;");

  b->holding = false;
  fake_comes(b);
  state(b, MC, WAITING, "");
  take(b, MC, 4);
  UNTIL(b, b->streams[0].open);
  UNTIL(b, calm(b));
  b->said[0] = '\0';
  b->holding = true;
  describe(b, MT, 0);
  UNTIL(b, b->nheld == 1);
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  SAID(b, "register mt waiting;closed mc;");
  b->holding = false;
  answer(b, PNUT_STATUS_OK, 0);
}

/****************************************************************************
 * Name: test_carry_close_real
 *
 * Description:
 *   The mesh closes just as the real Messages has handed a text over: the
 *   text says that it was not sent, not that this is not known, and can be
 *   sent again.  The one that was ordered before is not known to be sent,
 *   and one written after that waits in Messages for the new Take.
 *
 ****************************************************************************/

static void close_waiting(FAR struct bench_s *b)
{
  state(b, MC, WAITING, "");
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
}

static void close_ready(FAR struct bench_s *b)
{
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  take(b, MC, 4);
}

static void test_carry_close_real(void **state_)
{
  FAR struct bench_s *b = *state_;
  uint64_t ordered;
  uint64_t crossed;
  uint64_t after;
  int i;

  begin(b, 0);
  for (i = 0; i < 2; i++)
    {
      ordered = ui_send(b, MC, ADA, false, "ordered");
      UNTIL(b, b->order == 1 + 3 * (uint32_t)i);
      UNTIL(b, calm(b));
      g_pushed = i == 0 ? close_waiting : close_ready;
      g_bench  = b;
      crossed  = ui_send(b, MC, ADA, false, "crossed");
      assert_null(g_pushed);
      after    = ui_send(b, MC, ADA, false, "after");
      UNTIL(b, is(b, crossed) == FAILED);
      UNTIL(b, is(b, ordered) == UNCONFIRMED);
      assert_string_equal(why(b, crossed), "not-sent");
      if (i == 0)
        {
          UNTIL(b, calm(b));
          assert_int_equal(is(b, after), QUEUED);
          state(b, MC, READY, "");
          take(b, MC, 4);
        }

      UNTIL(b, b->order == 2 + 3 * (uint32_t)i);
      ui_again(b, crossed);
      UNTIL(b, b->order == 3 + 3 * (uint32_t)i);
      assert_true(report(b, b->order, ARRIVED, 0));
      assert_true(report(b, b->order - 1, ARRIVED, 0));
      UNTIL(b, is(b, crossed) == DELIVERED && is(b, after) == DELIVERED);
      assert_int_equal(is(b, ordered), UNCONFIRMED);
      UNTIL(b, calm(b));
    }
}

/****************************************************************************
 * Name: test_carry_closed_unwritten
 *
 * Description:
 *   The provider gone after Messages could not write a report: it is told
 *   again at once, not after its wait.  While nothing can be written the
 *   closing goes on, and with it what became of each text is right in the
 *   end; the new Take opens then.
 *
 ****************************************************************************/

static void test_carry_closed_unwritten(void **state_)
{
  FAR struct bench_s *b = *state_;
  uint64_t text[4];
  uint64_t began;
  int i;

  begin(b, 0);
  b->carry.config.later = PATIENCE;
  for (i = 0; i < 4; i++)
    {
      text[i] = ui_send(b, MC, ADA, false, "a text");
    }

  UNTIL(b, b->order == 4);
  UNTIL(b, calm(b));
  b->said[0] = '\0';

  /* One write failed; now they work again */

  fail_writes(1);
  assert_true(report(b, 1, ON_AIR, 0));
  UNTIL(b, __atomic_load_n(&g_fails, __ATOMIC_SEQ_CST) == 0);
  UNTIL(b, calm(b));
  assert_int_equal(is(b, text[0]), SENDING);
  began = now_ms();
  state(b, MC, WAITING, "");
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  UNTIL(b, b->said[0] != '\0');
  SAID(b, "closed mc;");
  assert_true(now_ms() - began < PATIENCE / 10);
  assert_int_equal(is(b, text[0]), SENT);
  UNTIL(b, is(b, text[1]) == UNCONFIRMED && is(b, text[2]) == UNCONFIRMED &&
           is(b, text[3]) == UNCONFIRMED);

  /* The same of a late receipt */

  fail_writes(1);
  assert_true(report(b, 1, ARRIVED, 0));
  UNTIL(b, __atomic_load_n(&g_fails, __ATOMIC_SEQ_CST) == 0);
  UNTIL(b, calm(b));
  assert_int_equal(is(b, text[0]), SENT);
  SAID(b, "");
  began = now_ms();
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  UNTIL(b, b->said[0] != '\0');
  SAID(b, "closed mc;");
  assert_true(now_ms() - began < PATIENCE / 10);
  assert_int_equal(is(b, text[0]), DELIVERED);

  /* None works, for longer than a report waits */

  state(b, MC, READY, "");
  take(b, MC, 4);
  for (i = 1; i < 4; i++)
    {
      ui_again(b, text[i]);
    }

  UNTIL(b, b->order == 7);
  UNTIL(b, calm(b));
  b->said[0] = '\0';
  b->carry.config.later = LATER;
  fail_writes(1000000);
  assert_true(report(b, 5, ON_AIR, 0));
  assert_true(report(b, 6, ARRIVED, 0));
  assert_true(report(b, 7, NOT_SENT, WHY(NO_ANSWER)));
  UNTIL(b, calm(b));
  state(b, MC, WAITING, "");
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  take(b, MC, 4);
  pass(b, 2 * LATER);
  SAID(b, "");
  for (i = 1; i < 4; i++)
    {
      assert_int_equal(is(b, text[i]), SENDING);
    }

  fail_writes(0);
  UNTIL(b, b->said[0] != '\0');
  SAID(b, "closed mc;");
  assert_int_equal(is(b, text[1]), SENT);
  assert_int_equal(is(b, text[2]), DELIVERED);
  assert_int_equal(is(b, text[3]), FAILED);
  UNTIL(b, b->carry.meshes[0]->credit == 4);
  assert_true(report(b, 5, ARRIVED, 0));
  UNTIL(b, is(b, text[1]) == DELIVERED);
}

/****************************************************************************
 * Name: test_carry_nested
 *
 * Description:
 *   The provider goes while a text is being ordered: its place is given
 *   back, and the text is not known to be sent.
 *
 ****************************************************************************/

static void go_inside(FAR struct bench_s *b)
{
  b->inside = NULL;
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
}

static void quiet_inside(FAR struct bench_s *b)
{
  state(b, MC, QUIET, "off");
}

static void test_carry_nested(void **state_)
{
  FAR struct bench_s *b = *state_;
  uint64_t text;

  begin(b, 0);
  b->inside = go_inside;
  text = ui_send(b, MC, ADA, false, "as it goes");
  UNTIL(b, is(b, text) == UNCONFIRMED);
  SAID(b, "send mc \"as it goes\" 1;give up 1;closed mc;");
  take(b, MC, 4);
  UNTIL(b, shown(b, MC) == READY);
  text = ui_send(b, MC, ADA, false, "the next");
  UNTIL(b, b->order == 2);
  assert_true(report(b, 2, ON_AIR, 0));
  UNTIL(b, is(b, text) == SENT);
  assert_int_equal(b->carry.meshes[0]->credit, 3);

  /* Called back about a text that came, the layer calls again: the text is
   * not handed over once more, and the next one is
   */

  UNTIL(b, calm(b));
  b->said[0] = '\0';
  b->as_stored = quiet_inside;
  assert_int_equal(dm(b, "k1", "One"), 0);
  assert_int_equal(dm(b, "k2", "Two"), 0);
  UNTIL(b, strstr(b->said, "k2") != NULL);
  UNTIL(b, calm(b));
  SAID(b, "k1 kept;give up 2;k2 kept;");
  UNTIL(b, shown(b, MC) == QUIET);
}

/****************************************************************************
 * Name: test_carry_in
 *
 * Description:
 *   Texts that came: a node's with its time, hops and signal; a channel's
 *   with who wrote, the channel's name and whether anyone may read it.
 *   Each is told kept once it is on flash, not before.  The same key again
 *   while it waits is one text, and told once; after that it is told kept
 *   again, and stored once.  With eight waiting the ninth is refused, and
 *   so is one in a channel that is not the mesh's: who may read it is not
 *   known, and its conversation would be told wrong.
 *
 ****************************************************************************/

static void test_carry_in(void **state_)
{
  FAR struct bench_s *b = *state_;
  FAR struct store_conv_s *conv;
  char key[8];
  int i;

  begin(b, 3);
  hold_write();
  assert_int_equal(dm(b, "k1", "From a node"), 0);
  UNTIL(b, write_held());
  assert_int_equal(dm(b, "k1", "From a node"), 0);
  assert_int_equal(dm(b, "k1", "From a node"), 0);
  pass(b, 50);
  SAID(b, "");                    /* Not on flash yet */
  let_go();
  UNTIL(b, b->said[0] != '\0');
  UNTIL(b, calm(b));
  SAID(b, "k1 kept;");
  assert_int_equal(b->number, 41);
  assert_int_equal(dm(b, "k1", "From a node"), 0);
  UNTIL(b, b->said[0] != '\0');
  SAID(b, "k1 kept;");
  conv = talk(b, BOB);
  assert_non_null(conv);
  assert_int_equal(conv->count, 1);
  assert_false(conv->about.group);
  assert_string_equal(conv->about.title, "");
  assert_string_equal(conv->latest, "From a node");

  assert_int_equal(line(b, "ch:1", "c1", "Into a channel"), 0);
  assert_int_equal(line(b, "ch:2", "c2", "Into a private one"), 0);
  UNTIL(b, strstr(b->said, "c2") != NULL);
  SAID(b, "c1 kept;c2 kept;");
  assert_int_equal(b->number, 42);
  conv = talk(b, "ch:1");
  assert_non_null(conv);
  assert_true(conv->about.group && conv->about.public);
  assert_string_equal(conv->about.title, "#made-up-1");
  conv = talk(b, "ch:2");
  assert_non_null(conv);
  assert_true(conv->about.group && !conv->about.public);
  assert_string_equal(conv->about.title, "#made-up-2");

  hold_write();
  for (i = 0; i < MESH_CARRY_QUEUE; i++)
    {
      sprintf(key, "q%d", i);
      assert_int_equal(dm(b, key, "One of many"), 0);
    }

  assert_int_equal(dm(b, "q8", "One too many"), -ENOSPC);
  assert_int_equal(dm(b, "q3", "One of many"), 0);
  UNTIL(b, write_held());
  let_go();
  UNTIL(b, strstr(b->said, "q7") != NULL);
  SAID(b, "q0 kept;q1 kept;q2 kept;q3 kept;q4 kept;q5 kept;q6 kept;"
          "q7 kept;");
  assert_int_equal(dm(b, "q8", "One too many"), 0);
  UNTIL(b, b->said[0] != '\0');
  assert_int_equal(talk(b, BOB)->count, 10);
}

static void test_carry_in_fields(void **state_)
{
  FAR struct bench_s *b = *state_;
  FAR const pnut_messages_deliver_request_t *d = &b->delivered;
  pnut_mesh_provider_received_request_t in;

  begin_fake(b);
  describe(b, MC, 3);
  assert_int_equal(dm(b, "k1", "hello"), 0);
  UNTIL(b, strcmp(d->key, "k1") == 0);
  assert_string_equal(d->transport, MC);
  assert_string_equal(d->peer, BOB);
  assert_string_equal(d->text, "hello");
  assert_string_equal(d->sender, "");
  assert_string_equal(d->title, "");
  assert_int_equal(d->sent, 1000);
  assert_false(d->group || d->public);
  assert_true(d->has_hops && d->has_rssi_dbm && d->has_snr_cdb);
  assert_int_equal(d->hops, 2);
  assert_int_equal(d->rssi_dbm, -101);
  assert_int_equal(d->snr_cdb, -725);

  assert_int_equal(line(b, "ch:0", "c1", "hello all"), 0);
  UNTIL(b, strcmp(d->key, "c1") == 0);
  assert_string_equal(d->sender, "Made Up");
  assert_string_equal(d->title, "Public");
  assert_true(d->group && d->public);
  assert_false(d->has_hops || d->has_rssi_dbm || d->has_snr_cdb);

  memset(&in, 0, sizeof(in));
  strcpy(in.key, "k2");
  assert_int_equal(mesh_carry_received(&b->carry, MC, &in, 0), -EINVAL);
  strcpy(in.peer, ADA);
  assert_int_equal(mesh_carry_received(&b->carry, MT, &in, 0), -ENOENT);
  in.key[0] = '\0';
  assert_int_equal(mesh_carry_received(&b->carry, MC, &in, 0), -EINVAL);

  /* A channel nobody described, and one left while its text waits */

  UNTIL(b, calm(b));
  b->said[0] = '\0';
  assert_int_equal(line(b, "ch:9", "c2", "from nowhere"), -ENOENT);
  assert_int_equal(line(b, "", "c2", "from nowhere"), -EINVAL);
  b->holding = true;
  state(b, MC, WAITING, "");
  UNTIL(b, b->nheld == 1);
  assert_int_equal(line(b, "ch:1", "c3", "the last"), 0);
  describe(b, MC, 1);
  assert_int_equal(line(b, "ch:1", "c4", "after the last"), -ENOENT);
  b->holding = false;
  answer(b, PNUT_STATUS_OK, 0);
  UNTIL(b, calm(b));
  SAID(b, "state mc waiting;deliver c3;c3 kept;");
  assert_string_equal(d->title, "#made-up-1");
  assert_true(d->group && d->public);

  /* The same key on two meshes is two texts */

  describe(b, MT, 0);
  UNTIL(b, calm(b));
  b->said[0] = '\0';
  strcpy(in.key, "k3");
  assert_int_equal(mesh_carry_received(&b->carry, MC, &in, 1), 0);
  assert_int_equal(mesh_carry_received(&b->carry, MT, &in, 2), 0);
  UNTIL(b, b->number == 2);
  SAID(b, "deliver k3;k3 kept;deliver k3;k3 kept;");
}

/****************************************************************************
 * Name: test_carry_not_kept
 *
 * Description:
 *   A text that Messages cannot keep, its flash failing or its store full,
 *   is told so at once, so that no receipt goes; its sender's next try has
 *   its chance.  With Messages away it waits, until its sender has stopped
 *   trying; one just being stored by then is waited for.
 *
 ****************************************************************************/

static void test_carry_not_kept(void **state_)
{
  FAR struct bench_s *b = *state_;
  uint64_t began;

  begin(b, 0);
  fail_writes(1);
  assert_int_equal(dm(b, "k1", "The flash fails"), 0);
  UNTIL(b, b->said[0] != '\0');
  SAID(b, "k1 not kept;");
  assert_int_equal(dm(b, "k1", "The flash fails"), 0);
  UNTIL(b, b->said[0] != '\0');
  SAID(b, "k1 kept;");

  b->messages->store.limit = 10;  /* No room, and nothing may go */
  assert_int_equal(dm(b, "k2", "No room"), 0);
  UNTIL(b, b->said[0] != '\0');
  SAID(b, "k2 not kept;");
  assert_int_equal(dm(b, "k1", "The flash fails"), 0);
  UNTIL(b, b->said[0] != '\0');
  SAID(b, "k1 kept;");            /* It has that one */
  b->messages->store.limit = 1024 * 1024;

  real_goes(b);
  pass(b, 20);
  began = now_ms();
  assert_int_equal(dm(b, "k3", "Nobody there"), 0);
  UNTIL(b, b->said[0] != '\0');
  SAID(b, "k3 not kept;");
  LASTED(now_ms() - began, OLD);
  real_comes(b);
  UNTIL(b, shown(b, MC) == READY);
  pass(b, 50);
  SAID(b, "");

  real_goes(b);
  assert_int_equal(dm(b, "k4", "Nobody there for a moment"), 0);
  real_comes(b);
  b->carry.config.old = PATIENCE;
  UNTIL(b, b->said[0] != '\0');
  SAID(b, "k4 kept;");
  b->carry.config.old = OLD;

  /* One it is just storing is waited for, however old */

  b->carry.config.old     = 100;
  b->carry.config.timeout = PATIENCE;
  hold_write();
  assert_int_equal(dm(b, "k5", "A slow one"), 0);
  UNTIL(b, write_held());
  assert_int_equal(dm(b, "k6", "Behind it"), 0);
  UNTIL(b, b->said[0] != '\0');
  SAID(b, "k6 not kept;");
  let_go();
  UNTIL(b, b->said[0] != '\0');
  SAID(b, "k5 kept;");
  assert_int_equal(talk(b, BOB)->count, 3);
}

/****************************************************************************
 * Name: test_carry_old
 *
 * Description:
 *   The same as Messages answers nothing: made again, each time under the
 *   same key, and dropped once it is old.
 *
 ****************************************************************************/

static void test_carry_old(void **state_)
{
  FAR struct bench_s *b = *state_;
  uint64_t began;

  begin_fake(b);
  odd(b, DELIVER, 100, -1, 0);
  began = now_ms();
  assert_int_equal(dm(b, "k1", "No answer"), 0);
  UNTIL(b, strstr(b->said, "not kept") != NULL);
  assert_in_range(now_ms() - began, OLD, OLD + TIMEOUT + 600);
  assert_in_range(100 - b->odd_times, 2, 5);
  b->odd_times = 0;
  b->said[0]   = '\0';
  pass(b, TIMEOUT + 2 * AGAIN);
  SAID(b, "");
}

/****************************************************************************
 * Name: test_carry_not_written
 *
 * Description:
 *   A report that Messages could not write is told again later, and holds
 *   nothing up meanwhile: another text's report, a text that came.
 *
 ****************************************************************************/

static void test_carry_not_written(void **state_)
{
  FAR struct bench_s *b = *state_;
  uint64_t text[3];
  uint64_t began;

  begin(b, 0);
  text[1] = ui_send(b, MC, ADA, false, "one");
  text[2] = ui_send(b, MC, ADA, false, "two");
  UNTIL(b, b->order == 2);
  UNTIL(b, calm(b));
  fail_writes(1);
  began = now_ms();
  assert_true(report(b, 1, ON_AIR, 0));
  assert_true(report(b, 2, ON_AIR, 0));
  assert_int_equal(dm(b, "k1", "Meanwhile"), 0);
  UNTIL(b, strstr(b->said, "k1 kept") != NULL);
  assert_int_equal(is(b, text[1]), SENDING);
  assert_int_equal(is(b, text[2]), SENT);
  assert_true(now_ms() - began < LATER);
  UNTIL(b, is(b, text[1]) == SENT);
  LASTED(now_ms() - began, LATER);

  /* What became of it since is told then, not what was */

  fail_writes(1);
  assert_true(report(b, 2, NOT_SENT, WHY(NO_ANSWER)));
  UNTIL(b, __atomic_load_n(&g_fails, __ATOMIC_SEQ_CST) == 0);
  UNTIL(b, calm(b));
  assert_true(report(b, 2, ARRIVED, 0));
  UNTIL(b, is(b, text[2]) == DELIVERED);

  /* A late receipt too */

  assert_true(report(b, 1, NOT_SENT, WHY(NO_ANSWER)));
  UNTIL(b, is(b, text[1]) == FAILED);
  UNTIL(b, calm(b));
  fail_writes(1);
  began = now_ms();
  assert_true(report(b, 1, ARRIVED, 0));
  UNTIL(b, __atomic_load_n(&g_fails, __ATOMIC_SEQ_CST) == 0);
  UNTIL(b, is(b, text[1]) == DELIVERED);
  LASTED(now_ms() - began, LATER);
  UNTIL(b, b->carry.meshes[0]->credit == 4);
}

/****************************************************************************
 * Name: test_carry_jam
 *
 * Description:
 *   Messages' queue full of other programs' requests, its write taking
 *   long, as 32 channels are to be described, four texts are to be
 *   reported and two came: none is lost, and each is there in the end.
 *
 ****************************************************************************/

static void test_carry_jam(void **state_)
{
  FAR struct bench_s *b = *state_;
  static pnut_mesh_about_record_t r;
  uint64_t text[4];
  char id[8];
  char key[8];
  int before;
  int i;

  begin(b, MESH_CARRY_CHANNELS);
  b->carry.config.old = PATIENCE;
  for (i = 0; i < MESH_CARRY_CHANNELS; i++)
    {
      sprintf(id, "ch:%d", i);
      sprintf(key, "c%d", i);
      assert_int_equal(line(b, id, key, "So that it has a conversation"),
                       0);
      UNTIL(b, talk(b, id) != NULL);
    }

  for (i = 0; i < 4; i++)
    {
      text[i] = ui_send(b, MC, ADA, false, "a text");
    }

  UNTIL(b, b->order == 4);
  UNTIL(b, calm(b));
  b->said[0] = '\0';

  /* One of theirs on the worker, eight behind it: full */

  hold_write();
  before = b->answers;
  UNTIL(b, pnut_client_connected(b->ui.client));
  ui_ask_send(b, MC, ADA, false, "held");
  UNTIL(b, write_held());
  for (i = 0; i < 7; i++)
    {
      ui_ask_send(b, MC, ADA, false, "others'");
    }

  UNTIL(b, b->messages->count == 7);
  assert_int_equal(dm(b, "k1", "It has the last place"), 0);
  UNTIL(b, b->messages->count == MESSAGES_QUEUE);

  about(&r, MC, MESH_CARRY_CHANNELS);
  for (i = 0; i < MESH_CARRY_CHANNELS; i++)
    {
      sprintf(r.channels[i].name, "#new-%d", i);
    }

  assert_int_equal(mesh_carry_describe(&b->carry, &r), 0);
  for (i = 0; i < 4; i++)
    {
      assert_true(report(b, 1 + (uint32_t)i, ON_AIR, 0));
    }

  assert_int_equal(dm(b, "k2", "Behind it"), 0);
  pass(b, 3 * TIMEOUT);           /* Not answered, and then busy */
  let_go();
  UNTIL(b, strstr(b->said, "k2 kept") != NULL);
  UNTIL(b, b->answers == before + 8);
  for (i = 0; i < 4; i++)
    {
      assert_int_equal(is(b, text[i]), SENT);
    }

  sprintf(id, "ch:%d", MESH_CARRY_CHANNELS - 1);
  sprintf(key, "#new-%d", MESH_CARRY_CHANNELS - 1);
  UNTIL(b, strcmp(talk(b, id)->about.title, key) == 0);
  for (i = 0; i < MESH_CARRY_CHANNELS; i++)
    {
      sprintf(id, "ch:%d", i);
      sprintf(key, "#new-%d", i);
      assert_string_equal(talk(b, id)->about.title, key);
    }

  assert_int_equal(talk(b, BOB)->count, 2);
}

/****************************************************************************
 * Name: test_carry_restarts
 *
 * Description:
 *   Messages started again while each kind of call is under way, its write
 *   made or not: all that was told before is there after, every transport
 *   and channel said again, each text that came stored once, and each of
 *   the owner's as it ended.  Texts it had handed over are marked as not
 *   known to be sent, and put right by what comes after.
 *
 ****************************************************************************/

static void again_during(FAR struct bench_s *b, uint8_t kind, bool written)
{
  static pnut_mesh_about_record_t r;
  FAR struct store_conv_s *conv;
  char title[24];
  char key[2][16];
  uint64_t text[3];
  uint32_t first = b->order;
  static int n;
  int i;

  n++;
  sprintf(title, "#round-%d", n);
  sprintf(key[0], "a%d", n);
  sprintf(key[1], "b%d", n);
  for (i = 0; i < 3; i++)
    {
      text[i] = ui_send(b, MC, ADA, false, "a text");
    }

  UNTIL(b, b->order == first + 3);
  UNTIL(b, calm(b));

  /* A connection that lasts longer than the wait before it was made is
   * made again soon
   */

  pass(b, 210);
  if (written)
    {
      hold_write();
    }

  /* With nothing under way this one is asked at once; the rest waits */

  about(&r, MC, 2);
  if (kind != REGISTER)
    {
      r.group_max = b->carry.meshes[0]->about.group.max;
    }

  switch (kind)
    {
      case REGISTER:
        r.group_max = 100 + (uint32_t)n;
        r.channels[1] = b->carry.meshes[0]->channels[1].channel;
        assert_int_equal(mesh_carry_describe(&b->carry, &r), 0);
        break;

      case STATE:
        state(b, MC, WAITING, "");
        break;

      case REPORT:
        assert_true(report(b, first + 1, ON_AIR, 0));
        break;

      case DELIVER:
        assert_int_equal(dm(b, key[0], "A node's"), 0);
        break;

      default:
        strcpy(r.channels[1].name, title);
        assert_int_equal(mesh_carry_describe(&b->carry, &r), 0);
        break;
    }

  assert_int_equal(b->carry.call.kind, kind);
  strcpy(r.channels[1].name, title);
  r.group_max = 100 + (uint32_t)n;
  assert_int_equal(mesh_carry_describe(&b->carry, &r), 0);
  state(b, MC, WAITING, "");
  state(b, MC, READY, "");
  assert_true(report(b, first + 1, ON_AIR, 0));
  assert_true(report(b, first + 2, NOT_SENT, WHY(CHANNEL_BUSY)));
  assert_int_equal(dm(b, key[0], "A node's"), 0);
  assert_int_equal(line(b, "ch:1", key[1], "A channel's"), 0);
  assert_int_equal(b->carry.call.kind, kind);
  if (written)
    {
      UNTIL(b, write_held());
    }

  real_goes(b);
  if (written)
    {
      let_go();
    }

  real_comes(b);
  UNTIL(b, strstr(b->said, key[1]) != NULL);
  UNTIL(b, b->carry.meshes[0]->credit == 2);
  UNTIL(b, talk(b, "ch:1") != NULL &&
           strcmp(talk(b, "ch:1")->about.title, title) == 0);
  UNTIL(b, calm(b));
  assert_int_equal(is(b, text[0]), SENT);
  assert_int_equal(is(b, text[1]), FAILED);
  assert_string_equal(why(b, text[1]), "radio-busy");
  assert_int_equal(is(b, text[2]), UNCONFIRMED);
  assert_int_equal(shown(b, MC), READY);
  assert_int_equal(b->messages->transports[0].about.group.max, 100 + n);
  conv = talk(b, BOB);
  assert_non_null(conv);
  assert_int_equal(conv->count, n);
  assert_int_equal(talk(b, "ch:1")->count, n);

  assert_true(report(b, first + 3, ON_AIR, 0));
  UNTIL(b, is(b, text[2]) == SENT);
  assert_true(report(b, first + 3, ARRIVED, 0));
  assert_true(report(b, first + 1, ARRIVED, 0));
  UNTIL(b, is(b, text[2]) == DELIVERED && is(b, text[0]) == DELIVERED);
  UNTIL(b, b->carry.meshes[0]->credit == 4);
  b->said[0] = '\0';
}

static void test_carry_restarts(void **state_)
{
  FAR struct bench_s *b = *state_;

  begin(b, 2);
  b->carry.config.old = PATIENCE;
  again_during(b, DELIVER, false);
  again_during(b, REGISTER, false);
  again_during(b, STATE, false);
  again_during(b, REPORT, false);
  again_during(b, REPORT, true);
  again_during(b, DELIVER, true);
  again_during(b, DESCRIBE, false);
  again_during(b, DESCRIBE, true);
}

static void test_carry_restarts_opening(void **state_)
{
  FAR struct bench_s *b = *state_;
  uint64_t text;

  begin(b, 0);
  UNTIL(b, pnut_client_connected(b->ui.client));

  /* The Take being opened */

  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  UNTIL(b, shown(b, MC) == WAITING);
  text = ui_send(b, MC, ADA, false, "waits for it");
  b->said[0] = '\0';
  take(b, MC, 4);
  assert_int_equal(b->carry.call.kind, TAKE);
  real_goes(b);
  real_comes(b);
  UNTIL(b, b->order == 1);
  SAID(b, "send mc \"waits for it\" 1;");
  assert_true(report(b, 1, ARRIVED, 0));
  UNTIL(b, is(b, text) == DELIVERED);

  /* A state being told */

  UNTIL(b, calm(b));
  state(b, MC, QUIET, "airplane");
  assert_int_equal(b->carry.call.kind, STATE);
  real_goes(b);
  real_comes(b);
  UNTIL(b, shown(b, MC) == QUIET);
  text = ui_send(b, MC, ADA, false, "in the air");
  assert_int_equal(is(b, text), FAILED);
  assert_string_equal(why(b, text), "airplane");

  /* Away for longer, and back quiet, then ready */

  real_goes(b);
  pass(b, 200);
  state(b, MC, READY, "");
  real_comes(b);
  UNTIL(b, shown(b, MC) == READY);
}

/****************************************************************************
 * Name: test_carry_anew
 *
 * Description:
 *   A mesh that describes itself otherwise, as when the owner's name got
 *   longer: Messages has its new limit, the Take and the text under way
 *   stay.  A channel left is forgotten here, and its conversation stays.
 *
 ****************************************************************************/

static void test_carry_anew(void **state_)
{
  FAR struct bench_s *b = *state_;
  static pnut_mesh_about_record_t r;
  uint64_t text;
  uint16_t stream;

  begin(b, 3);
  assert_int_equal(line(b, "ch:2", "c1", "In a private one"), 0);
  UNTIL(b, talk(b, "ch:2") != NULL);
  text   = ui_send(b, MC, ADA, false, "under way");
  stream = b->carry.meshes[0]->stream;
  UNTIL(b, b->order == 1);

  about(&r, MC, 2);
  r.group_max = 120;
  assert_int_equal(mesh_carry_describe(&b->carry, &r), 0);
  UNTIL(b, b->messages->transports[0].about.group.max == 120);
  UNTIL(b, calm(b));
  assert_int_equal(b->carry.meshes[0]->stream, stream);
  assert_int_equal(shown(b, MC), READY);
  assert_true(report(b, 1, ARRIVED, 0));
  UNTIL(b, is(b, text) == DELIVERED);
  assert_string_equal(talk(b, "ch:2")->about.title, "#made-up-2");
  assert_true(talk(b, "ch:2")->about.group);
}

/****************************************************************************
 * Name: test_carry_texts
 *
 * Description:
 *   As many texts at once as the provider says, never more than there is
 *   room for, and at least one; more of them once it says more.
 *
 ****************************************************************************/

static void test_carry_texts(void **state_)
{
  FAR struct bench_s *b = *state_;

  fake_comes(b);
  describe(b, MC, 0);
  take(b, MC, 0);
  UNTIL(b, b->streams[0].open);
  UNTIL(b, calm(b));
  SAID(b, "register mc waiting;take mc 1;");
  take(b, MC, 1000);
  UNTIL(b, b->streams[0].credit == MESH_CARRY_TEXTS);
  push(b, 0, 11, "one");
  push(b, 0, 12, "two");
  UNTIL(b, b->order == 2);
  take(b, MC, 1);
  pass(b, 50);
  assert_int_equal(b->streams[0].credit, MESH_CARRY_TEXTS - 2);

  /* Two places taken, one text at once: a new Take has to wait for both */

  fake_goes(b);
  b->said[0] = '\0';
  fake_comes(b);
  UNTIL(b, b->streams[0].open);
  UNTIL(b, calm(b));
  SAID(b, "register mc waiting;take mc 0;");
  assert_true(report(b, 1, ARRIVED, 0));
  UNTIL(b, calm(b));
  assert_int_equal(b->streams[0].credit, 0);
  assert_true(report(b, 2, ARRIVED, 0));
  UNTIL(b, b->streams[0].credit == 1);
}

/****************************************************************************
 * Name: test_carry_ended
 *
 * Description:
 *   Messages ends the Take by itself: it is opened again, after a moment.
 *   It refuses one: again after a while, in which the others go on, but at
 *   once on a new connection.
 *
 ****************************************************************************/

static void test_carry_ended(void **state_)
{
  FAR struct bench_s *b = *state_;
  uint64_t began;

  begin_fake(b);
  push(b, 0, 11, "one");
  UNTIL(b, b->order == 1);
  b->said[0] = '\0';
  began = now_ms();
  pnut_stream_end(&b->streams[0], PNUT_STATUS_ENDED);
  UNTIL(b, b->streams[0].open);
  LASTED(now_ms() - began, AGAIN);
  UNTIL(b, calm(b));
  SAID(b, "take mc 3;");

  odd(b, TAKE, 1, PNUT_STATUS_INTERNAL, 0);
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  take(b, MC, 4);
  UNTIL(b, b->odd_times == 0);
  began = b->at[b->nat - 1];
  assert_int_equal(dm(b, "k1", "Meanwhile"), 0);
  UNTIL(b, calm(b));
  SAID(b, "state mc waiting;closed mc;cancel mc;state mc ready;take mc 4;"
          "deliver k1;k1 kept;");
  UNTIL(b, b->streams[0].open);
  LASTED(now_ms() - began, LATER);
  UNTIL(b, calm(b));
  SAID(b, "take mc 4;");

  b->carry.config.later = PATIENCE;
  pass(b, 210);                   /* As again_during() */
  odd(b, TAKE, 1, PNUT_STATUS_INTERNAL, 0);
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  take(b, MC, 4);
  UNTIL(b, b->odd_times == 0);
  UNTIL(b, calm(b));
  fake_goes(b);
  pass(b, 20);
  b->said[0] = '\0';
  began = now_ms();
  fake_comes(b);
  UNTIL(b, b->streams[0].open);
  assert_true(now_ms() - began < PATIENCE / 20);
  SAID(b, "register mc ready;take mc 4;");
}

/****************************************************************************
 * Name: test_carry_storm
 *
 * Description:
 *   All of it at once and in any order, from a fixed seed, which a failure
 *   prints: texts sent, sent again and deleted, texts that came, more than
 *   once, reports in time and late, the mesh quiet and ready, its provider
 *   gone and back, Messages started again, its writes held and failed, its
 *   pushes with no room.  There are never more orders at once than there
 *   may be.  Once it is calm, no text is left on its way, each that arrived
 *   is delivered, and each that came and was told kept is there once.
 *
 ****************************************************************************/

struct storm_s
{
  uint32_t seed;
  uint32_t first;
  uint64_t texts[STORM_TEXTS];
  uint64_t talks[STORM_TEXTS];
  bool arrived[STORM_TEXTS];
  bool deleted[STORM_TEXTS];
  int ntexts;
  bool held;
};

static uint32_t any(FAR struct storm_s *t, uint32_t below)
{
  t->seed = t->seed * 1103515245u + 12345u;
  return (t->seed >> 16) % below;
}

static void storm_report(FAR struct bench_s *b, FAR struct storm_s *t,
                         uint32_t order, int result)
{
  int i;

  if (report(b, order, result, WHY(NO_ANSWER)) && result == ARRIVED)
    {
      for (i = 0; i < t->ntexts; i++)
        {
          t->arrived[i] |= t->texts[i] == b->ordered[order];
        }
    }
}

static void storm_send(FAR struct bench_s *b, FAR struct storm_s *t)
{
  int before = b->answers;
  bool group = any(t, 4) == 0;

  if (t->ntexts == STORM_TEXTS || t->held)
    {
      return;
    }

  ui_ask_send(b, MC, group ? "ch:1" : ADA, group, "of the storm");
  UNTIL(b, b->answers > before);
  if (b->status == PNUT_STATUS_OK)
    {
      t->talks[t->ntexts]   = b->conversation;
      t->texts[t->ntexts++] = b->message;
    }
}

static void storm_again(FAR struct bench_s *b, FAR struct storm_s *t)
{
  pnut_messages_again_request_t in;
  int before = b->answers;
  int i;

  if (t->ntexts == 0 || t->held)
    {
      return;
    }

  i = (int)any(t, (uint32_t)t->ntexts);
  if (is(b, t->texts[i]) != FAILED && is(b, t->texts[i]) != UNCONFIRMED)
    {
      return;
    }

  memset(&in, 0, sizeof(in));
  in.conversation = t->talks[i];
  in.message      = t->texts[i];
  UNTIL(b, pnut_client_connected(b->ui.client));
  assert_int_equal(pnut_messages_send_again(&b->ui, &in, 0, ui_sent, b), 0);
  UNTIL(b, b->answers > before);
}

static void storm_delete(FAR struct bench_s *b, FAR struct storm_s *t)
{
  pnut_messages_delete_request_t in;
  int before = b->answers;
  int i;

  if (t->ntexts == 0 || t->held)
    {
      return;
    }

  i = (int)any(t, (uint32_t)t->ntexts);
  memset(&in, 0, sizeof(in));
  in.conversation = t->talks[i];
  in.message      = t->texts[i];
  UNTIL(b, pnut_client_connected(b->ui.client));
  assert_int_equal(pnut_messages_delete(&b->ui, &in, 0, ui_done, b), 0);
  UNTIL(b, b->answers > before);
  t->deleted[i] |= b->status == PNUT_STATUS_OK;
}

static void storm_came(FAR struct bench_s *b, FAR struct storm_s *t)
{
  pnut_mesh_provider_received_request_t in;
  uint32_t key = any(t, STORM_KEYS);

  memset(&in, 0, sizeof(in));
  strcpy(in.peer, BOB);
  strcpy(in.text, "of the storm");
  sprintf(in.key, "s%u", (unsigned)key);
  mesh_carry_received(&b->carry, MC, &in, 1000 + key);
}

static void storm_step(FAR struct bench_s *b, FAR struct storm_s *t)
{
  uint32_t order = 0;

  if (b->order > t->first)
    {
      order = b->order - any(t, b->order - t->first < 10 ?
                                b->order - t->first : 10);
    }

  switch (any(t, 20))
    {
      case 0:
      case 1:
      case 2:
      case 3:
        storm_send(b, t);
        break;

      case 4:
      case 5:
        storm_again(b, t);
        break;

      case 6:
        storm_delete(b, t);
        break;

      case 7:
      case 8:
        storm_came(b, t);
        break;

      case 9:
      case 10:
        storm_report(b, t, order, ON_AIR);
        break;

      case 11:
        storm_report(b, t, order, NOT_SENT);
        break;

      case 12:
        storm_report(b, t, order, ARRIVED);
        break;

      case 13:
        state(b, MC, (int)any(t, 3), "off");
        break;

      case 14:
        assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
        break;

      case 15:
        take(b, MC, 1 + any(t, 4));
        break;

      case 16:
        if (!t->held && any(t, 4) == 0)
          {
            pass(b, 210);         /* As again_during() */
            real_goes(b);
            pass(b, any(t, 20));
            real_comes(b);
          }
        break;

      case 17:
        if (t->held)
          {
            let_go();
            t->held = false;
          }
        else
          {
            hold_write();
            t->held = true;
          }
        break;

      case 18:
        fail_writes((int)any(t, 3));
        break;

      default:
        g_no_room = !g_no_room;
        break;
    }

  pass(b, any(t, 12));
}

static bool storm_calm(FAR struct bench_s *b, FAR struct storm_s *t)
{
  uint32_t i;

  for (i = t->first + 1; i <= b->order; i++)
    {
      if (b->live[i])
        {
          storm_report(b, t, i, b->group[i] ? ON_AIR : ARRIVED);
        }
    }

  for (i = 0; i < (uint32_t)t->ntexts; i++)
    {
      if (is(b, t->texts[i]) == QUEUED || is(b, t->texts[i]) == SENDING ||
          (t->arrived[i] && !t->deleted[i] &&
           is(b, t->texts[i]) != DELIVERED))
        {
          return false;
        }
    }

  return b->carry.meshes[0]->credit == 4 && calm(b);
}

static void storm(FAR struct bench_s *b, uint32_t seed)
{
  FAR struct storm_s *t = calloc(1, sizeof(*t));
  uint64_t until;
  uint32_t n = 0;
  int i;

  assert_non_null(t);
  t->seed  = seed;
  t->first = b->order;
  print_message("The storm of seed %u\n", (unsigned)seed);
  for (i = 0; i < STORM_STEPS; i++)
    {
      b->said[0] = '\0';
      storm_step(b, t);
      assert_in_range(b->nlive, 0, MESH_CARRY_TEXTS);
      assert_true(b->most <= 4);
    }

  /* The weather clears */

  __atomic_store_n(&g_hold, false, __ATOMIC_SEQ_CST);
  let_go();
  fail_writes(0);
  g_no_room = false;
  state(b, MC, READY, "");
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  take(b, MC, 4);
  until = now_ms() + PATIENCE;
  while (!storm_calm(b, t) && now_ms() < until)
    {
      turn(b);
    }

  for (i = 0; i < t->ntexts; i++)
    {
      if (is(b, t->texts[i]) == QUEUED || is(b, t->texts[i]) == SENDING ||
          (t->arrived[i] && !t->deleted[i] &&
           is(b, t->texts[i]) != DELIVERED))
        {
          fail_msg("text %d of %d is %d, arrived %d", i, t->ntexts,
                   is(b, t->texts[i]), t->arrived[i]);
        }
    }

  assert_int_equal(b->nlive, 0);
  assert_int_equal(b->carry.meshes[0]->credit, 4);
  for (i = 0; i < STORM_KEYS; i++)
    {
      n += b->kept[i];
    }

  assert_int_equal(talk(b, BOB) != NULL ? talk(b, BOB)->count : 0, n);
  while (sem_trywait(&g_let_go) == 0 || sem_trywait(&g_held) == 0)
    {
    }

  free(t);
}

static void test_carry_storm(void **state_)
{
  FAR struct bench_s *b = *state_;
  uint32_t i;

  begin(b, 2);
  b->carry.config.old     = 100 * PATIENCE;
  b->carry.config.receipt = 100 * PATIENCE;
  for (i = 0; i < STORMS; i++)
    {
      storm(b, STORM_SEED + i);
    }
}

/****************************************************************************
 * Name: test_carry_stop
 *
 * Description:
 *   Stopped with everything waiting: nobody is told anything any more, and
 *   nothing is taken.  Harmless twice, and for one never started.
 *
 ****************************************************************************/

static void test_carry_stop(void **state_)
{
  FAR struct bench_s *b = *state_;
  static struct mesh_carry_s never;
  static pnut_mesh_about_record_t r;
  uint64_t text;

  begin(b, 2);
  text = ui_send(b, MC, ADA, false, "under way");
  UNTIL(b, b->order == 1);
  b->said[0] = '\0';
  hold_write();
  assert_int_equal(dm(b, "k1", "Being stored"), 0);
  assert_int_equal(dm(b, "k2", "Waiting"), 0);
  UNTIL(b, write_held());
  assert_int_equal(mesh_carry_close(&b->carry, MC), 0);
  take(b, MC, 4);
  mesh_carry_stop(&b->carry);
  let_go();
  pass(b, OLD + 100);
  SAID(b, "");
  assert_int_equal(is(b, text), UNCONFIRMED);
  assert_int_equal(shown(b, MC), WAITING);

  about(&r, MC, 0);
  assert_int_equal(mesh_carry_describe(&b->carry, &r), -EAGAIN);
  assert_int_equal(mesh_carry_state(&b->carry, MC, READY, ""), -ENOENT);
  assert_int_equal(dm(b, "k3", "Nobody here"), -ENOENT);
  assert_false(report(b, 1, ARRIVED, 0));
  mesh_carry_stop(&b->carry);
  mesh_carry_stop(&never);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

#define CARRY(name) cmocka_unit_test_setup_teardown(name, setup, teardown)

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    CARRY(test_carry_line),
    CARRY(test_carry_reports),
    CARRY(test_carry_away),
    CARRY(test_carry_described),
    CARRY(test_carry_first),
    CARRY(test_carry_first_real),
    CARRY(test_carry_first_quiet),
    CARRY(test_carry_nameless),
    CARRY(test_carry_transport),
    CARRY(test_carry_busy),
    CARRY(test_carry_unanswered),
    CARRY(test_carry_stuck),
    CARRY(test_carry_unregistered),
    CARRY(test_carry_refused),
    CARRY(test_carry_reasons),
    CARRY(test_carry_out),
    CARRY(test_carry_unclean),
    CARRY(test_carry_late),
    CARRY(test_carry_late_kept),
    CARRY(test_carry_again),
    CARRY(test_carry_deleted),
    CARRY(test_carry_quiet),
    CARRY(test_carry_quiet_order),
    CARRY(test_carry_closed),
    CARRY(test_carry_close_order),
    CARRY(test_carry_close_crossing),
    CARRY(test_carry_close_unheard),
    CARRY(test_carry_close_real),
    CARRY(test_carry_closed_unwritten),
    CARRY(test_carry_nested),
    CARRY(test_carry_in),
    CARRY(test_carry_in_fields),
    CARRY(test_carry_not_kept),
    CARRY(test_carry_old),
    CARRY(test_carry_not_written),
    CARRY(test_carry_jam),
    CARRY(test_carry_restarts),
    CARRY(test_carry_restarts_opening),
    CARRY(test_carry_anew),
    CARRY(test_carry_texts),
    CARRY(test_carry_ended),
    CARRY(test_carry_storm),
    CARRY(test_carry_stop),
  };

  return cmocka_run_group_tests_name("mesh_carry", tests, NULL, NULL);
}
