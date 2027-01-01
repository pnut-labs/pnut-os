/****************************************************************************
 * pnut-os/tests/unit/test_transports.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Messages for any transport (RFC 0029), through its interface: a program
 * that plays a mesh, with a node to write to and a channel, a limit in
 * bytes, receipts, a busy channel, and quiet; its place taken and given
 * back; and who may do what, by the programs' table, a fake Service states
 * telling who calls.  Every name, id and message is made up.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <dirent.h>
#include <errno.h>
#include <semaphore.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/timer.h>
#include <pnut/topic.h>

#include "pnut/notifications.pnut.h"
#include "pnut/services.pnut.h"

#include "messages.h"
#include "programs.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MC        "org.example.mesh.one"
#define MT        "org.example.mesh.two"
#define NODE      "0123456789abcdef0123456789abcdef" \
                  "fedcba9876543210fedcba9876543210"
#define CHANNEL   "ch-0123"

#define READY     PNUT_MESSAGES_TRANSPORT_STATE_READY
#define WAITING   PNUT_MESSAGES_TRANSPORT_STATE_WAITING
#define QUIET     PNUT_MESSAGES_TRANSPORT_STATE_QUIET

#define QUEUED      PNUT_MESSAGES_MESSAGE_STATUS_QUEUED
#define SENDING     PNUT_MESSAGES_MESSAGE_STATUS_SENDING
#define SENT        PNUT_MESSAGES_MESSAGE_STATUS_SENT
#define DELIVERED   PNUT_MESSAGES_MESSAGE_STATUS_DELIVERED
#define FAILED      PNUT_MESSAGES_MESSAGE_STATUS_FAILED
#define UNCONFIRMED PNUT_MESSAGES_MESSAGE_STATUS_UNCONFIRMED
#define UNREAD      PNUT_MESSAGES_MESSAGE_STATUS_UNREAD

#define NONE          PNUT_MESSAGES_MESSAGE_RECEIPT_NO_RECEIPT
#define ACKNOWLEDGED  PNUT_MESSAGES_MESSAGE_RECEIPT_ACKNOWLEDGED
#define REPEATED      PNUT_MESSAGES_MESSAGE_RECEIPT_REPEATED

#define TP_LATER  3000            /* ms before a failed write is tried again */
#define TP_REMOVE 20000           /* A removal's call: a write for each */
#define TP_ITEMS  16
#define TP_POSTS  64

/* The programs' table as the tests have it: the mesh layer with its two
 * transports, a provider with none, an app that may read, one that may
 * send SMS, one with nothing, and one with a transport named by its id
 */

#define TP_TABLE \
  "ui ui\n" \
  "org.pnut.messages org.pnut.messages\n" \
  "telephony telephony +messages.carry.sms\n" \
  "mesh mesh +messages.carry." MC " +messages.carry." MT "\n" \
  MC " " MC " +radio.lora\n" \
  "org.example.reader org.example.reader +messages.read\n" \
  "org.example.sender org.example.sender +messages.send.sms\n" \
  "org.example.nothing org.example.nothing\n" \
  "org.example.chat org.example.chat " \
  "+messages.carry.org.example.chat\n" \
  "many many +messages.carry.t1 +messages.carry.t2 +messages.carry.t3 " \
  "+messages.carry.t4 +messages.carry.t5 +messages.carry.t6 " \
  "+messages.carry.t7 +messages.carry.t8 +messages.carry.t9\n"

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct tp_s;
typedef void (*tp_step_t)(FAR struct tp_s *t);

struct tp_post_s
{
  char channel[33];
  char group[65];
  char title[70];
  char text[65];
  bool back;                      /* Taken back since */
};

struct tp_s
{
  FAR struct pnut_loop_s *loop;
  struct messages_s messages;
  struct pnut_module_s module;
  struct pnut_messages_client_s mesh;     /* The transports' connection */
  struct pnut_messages_client_s ui;       /* Another program's */
  struct pnut_messages_change_reader_s changes;
  struct pnut_services_server_s services;
  struct pnut_notifications_server_s notifs;
  struct programs_s programs;
  char dir[64];
  char store[80];
  uint32_t retry;                 /* messages_config_s's */
  char unread[128];               /* In the way of the store's files */

  /* Who calls, as the fake Service states says: a program, or a shell */

  FAR const char *caller;
  bool shell;

  /* The script */

  FAR const tp_step_t *steps;
  int step;
  bool asked;
  bool connecting;                /* The mesh's connection awaited */

  /* What came back */

  int status;
  uint32_t code;
  pnut_messages_conversations_t convs;
  pnut_messages_page_t page;
  pnut_messages_sent_t sent;
  pnut_messages_delivered_t delivered;
  pnut_messages_transports_t ways;
  pnut_messages_change_t change;
  int changes_seen;

  /* What the mesh took: messages of its two transports, in order */

  uint16_t take[2];
  int taken[2];
  int ended[2];
  pnut_messages_queued_t items[2][TP_ITEMS];

  /* Notifications posted, those now up among them */

  struct tp_post_s posts[TP_POSTS];
  int nposts;
  int backs;                      /* "Couldn't send"s taken back, whether
                                   * up or not */

  uint64_t dm;                    /* The node's conversation */
  uint64_t channel;
  uint64_t sms;
  uint64_t first;                 /* Messages the steps come back to */
  uint64_t second;
  uint64_t third;
  int k;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The store's writes (its worker calls store_write_run()): the next one
 * held until let go, or the next ones failed, as by a flash that fails
 */

static bool g_hold;
static sem_t g_held;
static sem_t g_let_go;
static int g_fails;
static int g_writes;              /* Tried, held and failed ones too */

/* No room on a connection for what Messages pushes */

static bool g_no_room;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

void __real_store_write_run(FAR struct store_write_s *w);
void __wrap_store_write_run(FAR struct store_write_s *w);

void __wrap_store_write_run(FAR struct store_write_s *w)
{
  g_writes++;
  if (g_hold)
    {
      g_hold = false;
      sem_post(&g_held);
      sem_wait(&g_let_go);
    }

  if (g_fails > 0)
    {
      g_fails--;
      w->ret = -EIO;
      return;
    }

  __real_store_write_run(w);
}

int __real_pnut_stream_push(FAR struct pnut_stream_s *stream,
                            FAR const void *payload, uint16_t len);
int __wrap_pnut_stream_push(FAR struct pnut_stream_s *stream,
                            FAR const void *payload, uint16_t len);

int __wrap_pnut_stream_push(FAR struct pnut_stream_s *stream,
                            FAR const void *payload, uint16_t len)
{
  return g_no_room ? -EBUSY : __real_pnut_stream_push(stream, payload, len);
}

static void tp_clean(FAR const char *dir)
{
  char path[600];
  struct dirent *de;
  DIR *d;

  snprintf(path, sizeof(path), "%s/store", dir);
  d = opendir(path);
  if (d != NULL)
    {
      while ((de = readdir(d)) != NULL)
        {
          if (de->d_name[0] != '.')
            {
              snprintf(path, sizeof(path), "%s/store/%s", dir, de->d_name);
              unlink(path);
            }
        }

      closedir(d);
      snprintf(path, sizeof(path), "%s/store", dir);
      rmdir(path);
    }

  snprintf(path, sizeof(path), "%s/topic.messages/last", dir);
  unlink(path);
  snprintf(path, sizeof(path), "%s/topic.messages", dir);
  rmdir(path);
  rmdir(dir);
}

static void tp_next(FAR struct tp_s *t)
{
  t->step++;
  if (t->steps[t->step] == NULL)
    {
      pnut_loop_stop(t->loop, 0);
      return;
    }

  t->steps[t->step](t);
}

static void tp_got(FAR struct tp_s *t, int status,
                   FAR const pnut_error_t *err)
{
  t->status = status;
  t->code   = err != NULL ? err->code : 0;
  tp_next(t);
}

static void tp_ok(FAR struct tp_s *t)
{
  assert_int_equal(t->status, PNUT_STATUS_OK);
}

static void tp_refused(FAR struct tp_s *t, int status, uint32_t code)
{
  assert_int_equal(t->status, status);
  assert_int_equal(t->code, code);
}

/* Who calls from now on */

static void as(FAR struct tp_s *t, FAR const char *program)
{
  t->caller = program;
  t->shell  = false;
}

/* A moment for Messages' own work: failures written one by one */

static void tp_later(FAR struct pnut_loop_s *loop,
                     FAR struct pnut_timer_s *timer, FAR void *arg)
{
  tp_next(arg);
}

static void tp_wait(FAR struct tp_s *t)
{
  assert_int_equal(pnut_timer_start(t->loop, 300, 0, tp_later, t, NULL), 0);
}

/* Until a push that found no room is tried again, with time to spare on a
 * busy machine, and well before a write that failed is
 */

static void tp_push(FAR struct tp_s *t)
{
  assert_int_equal(pnut_timer_start(t->loop, MESSAGES_PUSH_MS + 800, 0,
                                    tp_later, t, NULL), 0);
}

/* Until a write that failed is tried again */

static void tp_long(FAR struct tp_s *t)
{
  assert_int_equal(pnut_timer_start(t->loop, TP_LATER + 500, 0, tp_later, t,
                                    NULL), 0);
}

/* Answers, kept */

#define TP_DONE(name, type, member) \
  static void name(FAR struct pnut_messages_client_s *client, int status, \
                   FAR const type *out, FAR const pnut_error_t *err, \
                   FAR void *arg) \
  { \
    FAR struct tp_s *t = arg; \
    memset(&t->member, 0, sizeof(t->member)); \
    if (out != NULL) \
      { \
        t->member = *out; \
      } \
    tp_got(t, status, err); \
  }

TP_DONE(convs_done, pnut_messages_conversations_t, convs)
TP_DONE(page_done, pnut_messages_page_t, page)
TP_DONE(sent_done, pnut_messages_sent_t, sent)
TP_DONE(delivered_done, pnut_messages_delivered_t, delivered)
TP_DONE(ways_done, pnut_messages_transports_t, ways)

static void done(FAR struct pnut_messages_client_s *client, int status,
                 FAR const pnut_messages_reply_t *out,
                 FAR const pnut_error_t *err, FAR void *arg)
{
  tp_got(arg, status, err);
}

/* Questions */

static void ask_list(FAR struct tp_s *t)
{
  pnut_messages_page_request_t in;

  memset(&in, 0, sizeof(in));
  assert_int_equal(pnut_messages_conversations(&t->ui, &in, 0, convs_done,
                                               t), 0);
}

static void ask_read(FAR struct tp_s *t, uint64_t conversation)
{
  pnut_messages_read_request_t in;

  memset(&in, 0, sizeof(in));
  in.conversation = conversation;
  assert_int_equal(pnut_messages_read(&t->ui, &in, 0, page_done, t), 0);
}

static void ask_mark(FAR struct tp_s *t, uint64_t conversation)
{
  pnut_messages_mark_read_request_t in;

  memset(&in, 0, sizeof(in));
  in.conversation = conversation;
  assert_int_equal(pnut_messages_mark_read(&t->ui, &in, 0, done, t), 0);
}

static void ask_delete(FAR struct tp_s *t, uint64_t conversation,
                       uint64_t message)
{
  pnut_messages_delete_request_t in;

  memset(&in, 0, sizeof(in));
  in.conversation = conversation;
  in.message      = message;
  assert_int_equal(pnut_messages_delete(&t->ui, &in, 0, done, t), 0);
}

static void ask_send(FAR struct tp_s *t, FAR const char *transport,
                     FAR const char *peer, bool group, FAR const char *text)
{
  pnut_messages_send_request_t in;

  memset(&in, 0, sizeof(in));
  strlcpy(in.transport, transport, sizeof(in.transport));
  strlcpy(in.peer, peer, sizeof(in.peer));
  strlcpy(in.text, text, sizeof(in.text));
  in.group = group;
  assert_int_equal(pnut_messages_send(&t->ui, &in, 0, sent_done, t), 0);
}

static void ask_again(FAR struct tp_s *t, uint64_t conversation,
                      uint64_t message)
{
  pnut_messages_again_request_t in;

  memset(&in, 0, sizeof(in));
  in.conversation = conversation;
  in.message      = message;
  assert_int_equal(pnut_messages_send_again(&t->ui, &in, 0, sent_done, t),
                   0);
}

static void ask_ways(FAR struct tp_s *t)
{
  pnut_messages_transports_request_t in;

  memset(&in, 0, sizeof(in));
  assert_int_equal(pnut_messages_transports(&t->ui, &in, 0, ways_done, t),
                   0);
}

/* The mesh's own: 160 bytes to a node, with its receipt; 150 on a channel,
 * with none
 */

static void describe_one(FAR pnut_messages_register_request_t *in, int state,
                         FAR const char *reason)
{
  memset(in, 0, sizeof(*in));
  in->has_transport            = true;
  strcpy(in->transport.name, MC);
  strcpy(in->transport.label, "Mesh One");
  strcpy(in->transport.icon, "lora");
  strcpy(in->transport.tag, "ONE");
  in->transport.has_direct     = true;
  in->transport.direct.max     = 160;
  in->transport.direct.receipt = ACKNOWLEDGED;
  in->transport.has_group      = true;
  in->transport.group.max      = 150;
  in->transport.state = (pnut_messages_transport_state_t)state;
  strcpy(in->transport.reason, reason);
}

static void ask_register(FAR struct tp_s *t,
                         FAR const pnut_messages_register_request_t *in)
{
  assert_int_equal(pnut_messages_register_transport(&t->mesh, in, 0, done,
                                                    t), 0);
}

static void ask_plain(FAR struct tp_s *t, FAR const char *name)
{
  pnut_messages_register_request_t in;

  memset(&in, 0, sizeof(in));
  in.has_transport        = true;
  in.transport.has_direct = true;
  strcpy(in.transport.name, name);
  strcpy(in.transport.label, "Plain");
  ask_register(t, &in);
}

static void ask_state(FAR struct tp_s *t, FAR const char *transport,
                      int state, FAR const char *reason)
{
  pnut_messages_state_request_t in;

  memset(&in, 0, sizeof(in));
  strcpy(in.transport, transport);
  in.state = (pnut_messages_transport_state_t)state;
  strcpy(in.reason, reason);
  assert_int_equal(pnut_messages_set_state(&t->mesh, &in, 0, done, t), 0);
}

static void ask_remove(FAR struct tp_s *t, FAR const char *transport)
{
  pnut_messages_remove_request_t in;

  memset(&in, 0, sizeof(in));
  strcpy(in.transport, transport);
  assert_int_equal(pnut_messages_remove_transport(&t->mesh, &in, TP_REMOVE,
                                                  done, t), 0);
}

static void deliver_dm(FAR struct tp_s *t, FAR const char *text,
                       FAR const char *key)
{
  pnut_messages_deliver_request_t in;

  memset(&in, 0, sizeof(in));
  strcpy(in.transport, MC);
  strcpy(in.peer, NODE);
  strcpy(in.title, "Ada's node");
  strcpy(in.text, text);
  strcpy(in.key, key);
  in.sent     = 1000;
  in.has_hops = true;             /* 0: heard directly */
  in.has_rssi_dbm = true;
  in.rssi_dbm = -101;
  in.has_snr_cdb = true;
  in.snr_cdb  = -725;
  assert_int_equal(pnut_messages_deliver(&t->mesh, &in, 0, delivered_done,
                                         t), 0);
}

static void deliver_channel(FAR struct tp_s *t, FAR const char *title,
                            FAR const char *text, FAR const char *key)
{
  pnut_messages_deliver_request_t in;

  memset(&in, 0, sizeof(in));
  strcpy(in.transport, MC);
  strcpy(in.peer, CHANNEL);
  strcpy(in.sender, NODE);
  strcpy(in.title, title);
  strcpy(in.text, text);
  strcpy(in.key, key);
  in.group    = true;
  in.public   = true;
  in.has_hops = true;
  in.hops     = 3;
  assert_int_equal(pnut_messages_deliver(&t->mesh, &in, 0, delivered_done,
                                         t), 0);
}

static void ask_report(FAR struct tp_s *t, FAR const char *transport,
                       uint64_t conversation, uint64_t message, int status,
                       int receipt, FAR const char *why)
{
  pnut_messages_report_request_t in;

  memset(&in, 0, sizeof(in));
  strcpy(in.transport, transport);
  in.conversation = conversation;
  in.message      = message;
  in.status       = (pnut_messages_message_status_t)status;
  in.receipt      = (pnut_messages_message_receipt_t)receipt;
  strcpy(in.reason, why);
  assert_int_equal(pnut_messages_report(&t->mesh, &in, 0, done, t), 0);
}

/* Taking: transport 0 is MC, 1 is MT; the items kept, nothing waited for */

static void take_opened(FAR struct pnut_messages_client_s *client,
                        int status, FAR const pnut_error_t *err,
                        FAR void *arg)
{
  tp_got(arg, status, err);
}

static void take_item(FAR struct tp_s *t, int which, int status,
                      FAR const pnut_messages_queued_t *item)
{
  if (status != PNUT_STATUS_OK)
    {
      t->ended[which] = status;
      return;
    }

  assert_true(t->taken[which] < TP_ITEMS);
  t->items[which][t->taken[which]++] = *item;
}

static void take_one(FAR struct pnut_messages_client_s *client, int status,
                     FAR const pnut_messages_queued_t *item, FAR void *arg)
{
  take_item(arg, 0, status, item);
}

static void take_two(FAR struct pnut_messages_client_s *client, int status,
                     FAR const pnut_messages_queued_t *item, FAR void *arg)
{
  take_item(arg, 1, status, item);
}

static void ask_take(FAR struct tp_s *t, int which, uint16_t credit)
{
  pnut_messages_take_request_t in;

  memset(&in, 0, sizeof(in));
  strcpy(in.transport, which == 0 ? MC : MT);
  assert_int_equal(pnut_messages_take(&t->mesh, &in, credit, 0, take_opened,
                                      which == 0 ? take_one : take_two, t,
                                      &t->take[which]), 0);
}

/* A message of the page read, by its id, or NULL */

static FAR const pnut_messages_message_t *msg_of(FAR struct tp_s *t,
                                                 uint64_t id)
{
  int i;

  for (i = 0; i < t->page.messages_count; i++)
    {
      if (t->page.messages[i].id == id)
        {
          return &t->page.messages[i];
        }
    }

  fail_msg("message %d not on the page", (int)id);
  return NULL;
}

static void is_now(FAR struct tp_s *t, uint64_t id, int status,
                   FAR const char *reason)
{
  FAR const pnut_messages_message_t *m = msg_of(t, id);

  assert_int_equal(m->status, status);
  assert_string_equal(m->reason, reason);
}

/* A transport as the topic told it last, or NULL */

static FAR const pnut_messages_transport_brief_t *
told(FAR struct tp_s *t, FAR const char *transport)
{
  int i;

  for (i = 0; i < t->change.transports_count; i++)
    {
      if (strcmp(t->change.transports[i].transport, transport) == 0)
        {
          return &t->change.transports[i];
        }
    }

  return NULL;
}

/* The last notification posted of a group, or NULL */

static FAR const struct tp_post_s *posted(FAR struct tp_s *t,
                                          FAR const char *before,
                                          uint64_t conversation)
{
  char group[65];
  int i;

  snprintf(group, sizeof(group), "%s%d", before, (int)conversation);
  for (i = t->nposts - 1; i >= 0; i--)
    {
      if (strcmp(t->posts[i].group, group) == 0)
        {
          return &t->posts[i];
        }
    }

  return NULL;
}

/* Whether a conversation's "Couldn't send" is up */

static bool failed_up(FAR struct tp_s *t, uint64_t conversation)
{
  FAR const struct tp_post_s *p = posted(t, "failed-", conversation);

  return p != NULL && !p->back;
}

/* The fakes: Service states, by the table; Notifications, which keeps what
 * is posted
 */

static void fake_who(FAR struct pnut_services_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_services_who_request_t *in,
                     FAR void *arg)
{
  FAR struct tp_s *t = arg;
  pnut_services_who_reply_t out;

  assert_int_equal(in->pid, getpid());
  memset(&out, 0, sizeof(out));
  out.shell = t->shell;
  if (t->shell)
    {
      out.permitted = in->permission[0] != '\0';
    }
  else
    {
      strlcpy(out.name, t->caller, sizeof(out.name));
      out.permitted = programs_permits(&t->programs, t->caller,
                                       in->permission);
    }

  pnut_services_who_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_services_handlers_s g_services =
{
  .who = fake_who
};

static void fake_post(FAR struct pnut_notifications_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_notifications_post_request_t *in,
                      FAR void *arg)
{
  FAR struct tp_s *t = arg;
  FAR struct tp_post_s *p;
  pnut_notifications_post_reply_t out;

  assert_true(t->nposts < TP_POSTS);
  p = &t->posts[t->nposts++];
  strlcpy(p->channel, in->notification.channel, sizeof(p->channel));
  strlcpy(p->group, in->notification.group, sizeof(p->group));
  strlcpy(p->title, in->notification.title, sizeof(p->title));
  strlcpy(p->text, in->notification.text, sizeof(p->text));
  memset(&out, 0, sizeof(out));
  out.id = t->nposts;
  pnut_notifications_post_reply(server, req, PNUT_STATUS_OK, &out);
}

static void fake_cancel(FAR struct pnut_notifications_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_notifications_cancel_request_t *in,
                        FAR void *arg)
{
  FAR struct tp_s *t = arg;
  pnut_notifications_reply_t out;
  int i;

  t->backs += strncmp(in->group, "failed-", 7) == 0;
  for (i = 0; i < t->nposts; i++)
    {
      t->posts[i].back |= strcmp(t->posts[i].group, in->group) == 0;
    }

  memset(&out, 0, sizeof(out));
  pnut_notifications_cancel_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_notifications_handlers_s g_notifs =
{
  .post   = fake_post,
  .cancel = fake_cancel
};

/* The harness */

static void tp_change(FAR struct pnut_messages_change_reader_s *reader,
                      FAR const pnut_messages_change_t *msg, FAR void *arg)
{
  FAR struct tp_s *t = arg;

  t->change = *msg;
  t->changes_seen++;
}

static void tp_mesh_state(FAR struct pnut_messages_client_s *client,
                          bool connected, FAR void *arg)
{
  FAR struct tp_s *t = arg;

  if (connected && t->connecting)
    {
      t->connecting = false;
      tp_next(t);
    }
}

static void tp_ui_state(FAR struct pnut_messages_client_s *client,
                        bool connected, FAR void *arg)
{
  FAR struct tp_s *t = arg;

  if (connected && !t->asked)
    {
      t->asked = true;
      t->step  = -1;
      tp_wait(t);                 /* The other connection too, by then */
    }
}

/* The mesh's program gone, and back */

static void mesh_goes(FAR struct tp_s *t)
{
  pnut_messages_disconnect(&t->mesh);
  tp_wait(t);
}

static void mesh_back(FAR struct tp_s *t)
{
  t->connecting = true;
  assert_int_equal(pnut_messages_connect(t->loop, MESSAGES_SERVICE,
                                         tp_mesh_state, t, &t->mesh), 0);
}

static int tp_start(FAR struct pnut_module_s *module,
                    FAR struct pnut_loop_s *loop)
{
  FAR struct tp_s *t = (FAR struct tp_s *)
    ((FAR uint8_t *)module - offsetof(struct tp_s, module));

  assert_int_equal(pnut_services_serve(loop, "services", 4, &g_services, t,
                                       &t->services), 0);
  assert_int_equal(pnut_notifications_serve(loop, "notifications", 4,
                                            &g_notifs, t, &t->notifs), 0);
  assert_int_equal(pnut_messages_change_subscribe(loop, tp_change, t,
                                                  &t->changes), 0);
  assert_int_equal(pnut_messages_connect(loop, MESSAGES_SERVICE,
                                         tp_mesh_state, t, &t->mesh), 0);
  assert_int_equal(pnut_messages_connect(loop, MESSAGES_SERVICE,
                                         tp_ui_state, t, &t->ui), 0);
  pnut_module_ready(module);
  return 0;
}

static void tp_stop(FAR struct pnut_module_s *module,
                    FAR struct pnut_loop_s *loop)
{
  FAR struct tp_s *t = (FAR struct tp_s *)
    ((FAR uint8_t *)module - offsetof(struct tp_s, module));

  pnut_messages_disconnect(&t->mesh);
  pnut_messages_disconnect(&t->ui);
  pnut_messages_change_unsubscribe(&t->changes);
  pnut_services_close(&t->services);
  pnut_notifications_close(&t->notifs);
}

static void tp_timeout(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_loop_stop(loop, -ETIMEDOUT);
}

/* One run of the data program, on the store as the run before left it */

static void tp_run(FAR struct tp_s *t, FAR const tp_step_t *steps)
{
  struct pnut_loop_config_s config;
  struct messages_config_s mconfig;
  int ret;

  pnut_loop_defaults(&config);
  config.rundir = t->dir;
  config.fds    = 32;
  assert_int_equal(pnut_loop_create(&config, &t->loop), 0);

  memset(&mconfig, 0, sizeof(mconfig));
  mconfig.dir           = t->store;
  mconfig.limit         = 256 * 1024;
  mconfig.segmax        = STORE_SEGMENT_MAX;
  mconfig.later         = TP_LATER;
  mconfig.retry         = t->retry;
  mconfig.services      = "services";
  mconfig.notifications = "notifications";
  messages_init(&t->messages, &mconfig);
  assert_int_equal(pnut_module_add(t->loop, &t->messages.module), 0);

  memset(&t->module, 0, sizeof(t->module));
  t->module.name  = "test";
  t->module.start = tp_start;
  t->module.stop  = tp_stop;
  assert_int_equal(pnut_module_add(t->loop, &t->module), 0);

  t->steps = steps;
  t->asked = false;
  t->caller = "ui";
  t->shell  = false;
  memset(t->taken, 0, sizeof(t->taken));
  pnut_timer_start(t->loop, 30000, 0, tp_timeout, NULL, NULL);
  ret = pnut_loop_run(t->loop);
  pnut_loop_destroy(t->loop);
  messages_deinit(&t->messages);
  if (ret != 0)
    {
      fail_msg("step %d: %d", t->step, ret);
    }
}

static int setup(void **state)
{
  static int n;
  FAR struct tp_s *t = calloc(1, sizeof(*t));

  assert_non_null(t);
  sem_init(&g_held, 0, 0);
  sem_init(&g_let_go, 0, 0);
  g_hold    = false;
  g_fails   = 0;
  g_no_room = false;
  snprintf(t->dir, sizeof(t->dir), "/tmp/pnut-way-%d-%d", (int)getpid(),
           n++);
  tp_clean(t->dir);
  assert_int_equal(mkdir(t->dir, 0700), 0);
  snprintf(t->store, sizeof(t->store), "%s/store", t->dir);
  assert_int_equal(programs_parse(&t->programs, TP_TABLE, strlen(TP_TABLE),
                                  NULL), 0);
  *state = t;
  return 0;
}

static int teardown(void **state)
{
  FAR struct tp_s *t = *state;

  tp_clean(t->dir);
  free(t);
  return 0;
}

/* The mesh registered, both transports on one connection, and taking, with
 * credit enough: the first steps of most scripts
 */

static void on_one(FAR struct tp_s *t)
{
  pnut_messages_register_request_t in;

  as(t, "mesh");
  describe_one(&in, READY, "");
  ask_register(t, &in);
}

static void on_two(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_plain(t, MT);
}

static void on_take_one(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_take(t, 0, 8);
}

static void on_take_two(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_take(t, 1, 8);
}

/****************************************************************************
 * Name: test_transports_register
 *
 * Description:
 *   A transport registers and describes itself; only the program the table
 *   gives it to may, never its provider, another's program or a shell; one
 *   that does not say enough is refused.  Up to eight at once, the ninth in
 *   the place of one whose program is gone.  Any caller
 *   may ask what they are and the longest text; the topic tells everyone
 *   their states.  A connection that carries several names the one it
 *   means.
 *
 ****************************************************************************/

static void rg_provider(FAR struct tp_s *t)
{
  as(t, MC);                      /* The provider, by the name itself */
  ask_plain(t, MC);
}

static void rg_telephony(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_DENIED, PNUT_MESSAGES_ERROR_CODE_DENIED);
  as(t, "telephony");
  ask_plain(t, MC);
}

static void rg_mesh_sms(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_DENIED, PNUT_MESSAGES_ERROR_CODE_DENIED);
  as(t, "mesh");
  ask_plain(t, "sms");
}

static void rg_shell(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_DENIED, PNUT_MESSAGES_ERROR_CODE_DENIED);
  t->shell = true;
  ask_plain(t, "sms");
}

static void rg_no_kind(FAR struct tp_s *t)
{
  pnut_messages_register_request_t in;

  tp_refused(t, PNUT_STATUS_DENIED, PNUT_MESSAGES_ERROR_CODE_DENIED);
  as(t, "mesh");
  describe_one(&in, READY, "");
  in.transport.has_direct = false;
  in.transport.has_group  = false;
  ask_register(t, &in);
}

static void rg_no_label(FAR struct tp_s *t)
{
  pnut_messages_register_request_t in;

  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_INVALID);
  describe_one(&in, READY, "");
  in.transport.label[0] = '\0';
  ask_register(t, &in);
}

static void rg_long_tag(FAR struct tp_s *t)
{
  pnut_messages_register_request_t in;

  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_INVALID);
  describe_one(&in, READY, "");
  strcpy(in.transport.tag, "FOUR");
  ask_register(t, &in);
}

static void rg_no_reason(FAR struct tp_s *t)
{
  pnut_messages_register_request_t in;

  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_INVALID);
  describe_one(&in, QUIET, "");
  ask_register(t, &in);
}

static void rg_no_unit(FAR struct tp_s *t)
{
  pnut_messages_register_request_t in;

  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_INVALID);
  describe_one(&in, READY, "");
  in.transport.direct.unit = (pnut_messages_texts_unit_t)
    (PNUT_MESSAGES_TEXTS_UNIT_SMS_PARTS + 1);
  ask_register(t, &in);
}

static void rg_no_receipt(FAR struct tp_s *t)
{
  pnut_messages_register_request_t in;

  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_INVALID);
  describe_one(&in, READY, "");
  in.transport.group.receipt = (pnut_messages_message_receipt_t)
    (PNUT_MESSAGES_MESSAGE_RECEIPT_REPEATED + 1);
  ask_register(t, &in);
}

static void rg_good(FAR struct tp_s *t)
{
  pnut_messages_register_request_t in;

  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_INVALID);
  describe_one(&in, WAITING, "");
  strcpy(in.transport.tag, "\xc3\x9f\xc3\xa5\xc4\x85");   /* 3 letters */
  ask_register(t, &in);
}

static void rg_ways(FAR struct tp_s *t)
{
  tp_ok(t);
  as(t, "org.example.nothing");
  ask_ways(t);
}

static void rg_asked(FAR struct tp_s *t)
{
  FAR const pnut_messages_transport_t *w = &t->ways.transports[0];

  tp_ok(t);
  assert_int_equal(t->ways.transports_count, 1);
  assert_string_equal(w->name, MC);
  assert_string_equal(w->label, "Mesh One");
  assert_string_equal(w->icon, "lora");
  assert_true(w->has_direct && w->has_group);
  assert_int_equal(w->direct.max, 160);
  assert_int_equal(w->direct.unit, PNUT_MESSAGES_TEXTS_UNIT_BYTES);
  assert_int_equal(w->direct.receipt, ACKNOWLEDGED);
  assert_int_equal(w->group.max, 150);
  assert_int_equal(w->group.receipt, NONE);
  assert_int_equal(w->state, WAITING);

  as(t, "mesh");
  ask_state(t, "", QUIET, "off"); /* The only one: no name needed */
}

static void rg_quiet(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_state(t, MC, QUIET, "");
}

static void rg_second(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_INVALID);
  assert_non_null(told(t, MC));
  assert_int_equal(told(t, MC)->state, QUIET);
  assert_string_equal(told(t, MC)->reason, "off");
  assert_string_equal(told(t, MC)->label, "Mesh One");
  assert_true(t->change.states);
  assert_int_equal(t->change.conversation, 0);
  t->k = t->changes_seen;
  ask_state(t, MC, QUIET, "off"); /* As it was: told no one again */
}

static void rg_same(FAR struct tp_s *t)
{
  tp_ok(t);
  tp_wait(t);
}

static void rg_two(FAR struct tp_s *t)
{
  assert_int_equal(t->changes_seen, t->k);
  ask_plain(t, MT);
}

static void rg_which(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_state(t, "", READY, "");
}

static void rg_not_here(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_INVALID);
  ask_state(t, "sms", READY, "");
}

static void rg_anew(FAR struct tp_s *t)
{
  pnut_messages_register_request_t in;

  tp_refused(t, PNUT_STATUS_DENIED, PNUT_MESSAGES_ERROR_CODE_UNREGISTERED);
  describe_one(&in, READY, "nothing: it is ready");
  in.transport.group.max = 140;
  ask_register(t, &in);
}

static void rg_ways_again(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_ways(t);
}

static void rg_many(FAR struct tp_s *t)
{
  char name[16];

  tp_ok(t);
  if (t->k >= 0)
    {
      assert_int_equal(t->ways.transports_count, 2);
      assert_int_equal(t->ways.transports[0].group.max, 140);
      assert_int_equal(t->ways.transports[0].state, WAITING);
      assert_string_equal(t->ways.transports[0].reason, "");
      as(t, "many");
      t->k = -1;
    }

  snprintf(name, sizeof(name), "t%d", -t->k);
  t->k--;
  if (t->k > -7)
    {
      t->step--;                  /* t1 to t6: with the mesh's two, eight */
    }

  ask_plain(t, name);
}

static void rg_ninth(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_plain(t, "t7");
}

static void rg_full(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_BUSY, 0);
  assert_int_equal(t->change.transports_count, 8);
  mesh_goes(t);
}

static void rg_ninth_again(FAR struct tp_s *t)
{
  ask_plain(t, "t7");             /* In the place of one that is gone */
}

static void rg_end(FAR struct tp_s *t)
{
  tp_ok(t);
  tp_wait(t);
}

static void rg_told(FAR struct tp_s *t)
{
  assert_int_equal(t->change.transports_count, 8);
  assert_non_null(told(t, "t7"));
  assert_null(told(t, MC));
  assert_int_equal(told(t, "t1")->state, WAITING);
  tp_next(t);
}

static void test_transports_register(void **state)
{
  static const tp_step_t steps[] =
  {
    rg_provider, rg_telephony, rg_mesh_sms, rg_shell, rg_no_kind,
    rg_no_label, rg_long_tag, rg_no_reason, rg_no_unit, rg_no_receipt,
    rg_good, rg_ways, rg_asked,
    rg_quiet, rg_second, rg_same, rg_two, rg_which, rg_not_here, rg_anew,
    rg_ways_again, rg_many, rg_ninth, rg_full, mesh_back, rg_ninth_again,
    rg_end, rg_told, NULL
  };

  tp_run(*state, steps);
}

/****************************************************************************
 * Name: test_transports_mesh
 *
 * Description:
 *   A node's message and a channel's: a conversation with a peer of 64
 *   bytes and one of a group with its title, each message with its sender,
 *   hops and signal, notified on a channel of its kind.  Answers to both,
 *   with their marks: acknowledged; not sent, the channel busy; not known
 *   which, sent again by hand, in its place, over the same transport; and
 *   one repeated.  The other transport gets none of it.
 *
 ****************************************************************************/

static void ms_dm(FAR struct tp_s *t)
{
  tp_ok(t);
  deliver_dm(t, "Are you there?", "n1");
}

static void ms_channel(FAR struct tp_s *t)
{
  tp_ok(t);
  t->dm = t->delivered.conversation;
  deliver_channel(t, "#hiking", "Snow above the hut", "c1");
}

static void ms_noted(FAR struct tp_s *t)
{
  tp_ok(t);
  t->channel = t->delivered.conversation;
  assert_true(t->channel != t->dm);
  tp_wait(t);
}

static void ms_list(FAR struct tp_s *t)
{
  FAR const struct tp_post_s *p;

  p = posted(t, "", t->dm);
  assert_non_null(p);
  assert_string_equal(p->channel, "new");
  assert_string_equal(p->title, "Ada's node");
  p = posted(t, "", t->channel);
  assert_non_null(p);
  assert_string_equal(p->channel, "groups");
  assert_string_equal(p->title, "#hiking");
  assert_string_equal(p->text, "Snow above the hut");
  assert_int_equal(t->change.unread, 2);
  as(t, "org.pnut.messages");
  ask_list(t);
}

static void ms_read_channel(FAR struct tp_s *t)
{
  FAR const pnut_messages_conversation_t *c = t->convs.conversations;

  tp_ok(t);
  assert_int_equal(t->convs.conversations_count, 2);
  assert_int_equal(c[0].id, t->channel);
  assert_true(c[0].group && c[0].public);
  assert_false(c[0].read_only);
  assert_string_equal(c[0].title, "#hiking");
  assert_string_equal(c[0].peer, CHANNEL);
  assert_false(c[1].group || c[1].public);
  assert_string_equal(c[1].peer, NODE);
  assert_string_equal(c[1].title, "Ada's node");
  ask_read(t, t->channel);
}

static void ms_read_dm(FAR struct tp_s *t)
{
  FAR const pnut_messages_message_t *m = &t->page.messages[0];

  tp_ok(t);
  assert_int_equal(t->page.messages_count, 1);
  assert_string_equal(m->sender, NODE);
  assert_true(m->has_hops);
  assert_int_equal(m->hops, 3);
  assert_false(m->has_rssi_dbm || m->has_snr_cdb);
  ask_read(t, t->dm);
}

static void ms_answer(FAR struct tp_s *t)
{
  FAR const pnut_messages_message_t *m = &t->page.messages[0];

  tp_ok(t);
  assert_string_equal(m->sender, "");
  assert_true(m->has_hops && m->has_rssi_dbm && m->has_snr_cdb);
  assert_int_equal(m->hops, 0);
  assert_int_equal(m->rssi_dbm, -101);
  assert_int_equal(m->snr_cdb, -725);
  assert_int_equal(m->sent, 1000);
  ask_send(t, MC, NODE, false, "Yes, on my way");
}

static void ms_answer_channel(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.conversation, t->dm);
  assert_int_equal(t->sent.status, SENDING);
  t->first = t->sent.message;
  ask_send(t, MC, CHANNEL, false, "Thanks");   /* The kind it is, not said */
}

static void ms_handed(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.conversation, t->channel);
  t->second = t->sent.message;
  tp_wait(t);
}

static void ms_acked(FAR struct tp_s *t)
{
  assert_int_equal(t->taken[0], 2);
  assert_int_equal(t->taken[1], 0);
  assert_string_equal(t->items[0][0].peer, NODE);
  assert_false(t->items[0][0].group);
  assert_int_equal(t->items[0][0].message, t->first);
  assert_string_equal(t->items[0][1].peer, CHANNEL);
  assert_true(t->items[0][1].group);
  ask_report(t, MC, t->dm, t->first, DELIVERED, ACKNOWLEDGED, "");
}

static void ms_late_failed(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_report(t, MC, t->dm, t->first, FAILED, NONE, "no-answer");
}

static void ms_late_sent(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_report(t, MC, t->dm, t->first, SENT, NONE, "");
}

static void ms_not_other(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_report(t, MT, t->channel, t->second, SENT, NONE, "");
}

static void ms_bad_receipt(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_NOTFOUND, PNUT_MESSAGES_ERROR_CODE_NOT_FOUND);
  ask_report(t, MC, t->channel, t->second, SENT, ACKNOWLEDGED, "");
}

static void ms_busy(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_INVALID);
  ask_report(t, MC, t->channel, t->second, FAILED, NONE, "radio-busy");
}

static void ms_marks(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_read(t, t->channel);
}

static void ms_marks_dm(FAR struct tp_s *t)
{
  tp_ok(t);
  is_now(t, t->second, FAILED, "radio-busy");
  assert_non_null(posted(t, "failed-", t->channel));
  assert_string_equal(posted(t, "failed-", t->channel)->title, "#hiking");
  ask_read(t, t->dm);
}

static void ms_again_no(FAR struct tp_s *t)
{
  tp_ok(t);
  is_now(t, t->first, DELIVERED, "");
  assert_int_equal(msg_of(t, t->first)->receipt, ACKNOWLEDGED);
  ask_again(t, t->dm, t->first);  /* Delivered: never again */
}

static void ms_later(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_INVALID);
  deliver_channel(t, "", "A later one", "c2");
}

static void ms_nothing_yet(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->taken[0], 2);     /* By hand only */
  ask_again(t, t->channel, t->second);
}

static void ms_again(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.message, t->second);
  assert_int_equal(t->sent.status, QUEUED);
  tp_wait(t);
}

static void ms_repeated(FAR struct tp_s *t)
{
  assert_int_equal(t->taken[0], 3);
  assert_int_equal(t->taken[1], 0);
  assert_int_equal(t->items[0][2].message, t->second);
  assert_string_equal(t->items[0][2].text, "Thanks");
  assert_true(t->items[0][2].group);
  ask_report(t, MC, t->channel, t->second, DELIVERED, REPEATED, "");
}

static void ms_place(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_read(t, t->channel);
}

static void ms_rename(FAR struct tp_s *t)
{
  pnut_messages_describe_request_t in;

  /* In its place: before the one that came since; the title kept */

  tp_ok(t);
  assert_string_equal(t->page.messages[0].text, "A later one");
  assert_int_equal(t->page.messages[1].id, t->second);
  is_now(t, t->second, DELIVERED, "");
  assert_int_equal(msg_of(t, t->second)->receipt, REPEATED);

  memset(&in, 0, sizeof(in));
  strcpy(in.transport, MC);
  strcpy(in.peer, CHANNEL);
  strcpy(in.title, "#hiking, renamed");
  in.group = true;
  assert_int_equal(pnut_messages_describe(&t->mesh, &in, 0, done, t), 0);
}

static void ms_unknown(FAR struct tp_s *t)
{
  pnut_messages_describe_request_t in;

  tp_ok(t);
  memset(&in, 0, sizeof(in));
  strcpy(in.transport, MT);
  strcpy(in.peer, CHANNEL);
  assert_int_equal(pnut_messages_describe(&t->mesh, &in, 0, done, t), 0);
}

static void ms_list_again(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_list(t);
}

static void ms_end(FAR struct tp_s *t)
{
  FAR const pnut_messages_conversation_t *c = t->convs.conversations;

  tp_ok(t);
  assert_int_equal(c[0].id, t->channel);
  assert_string_equal(c[0].title, "#hiking, renamed");
  assert_false(c[0].public);
  tp_next(t);
}

static void test_transports_mesh(void **state)
{
  static const tp_step_t steps[] =
  {
    on_one, on_two, on_take_one, on_take_two, ms_dm, ms_channel, ms_noted,
    ms_list, ms_read_channel, ms_read_dm, ms_answer, ms_answer_channel,
    ms_handed, ms_acked, ms_late_failed, ms_late_sent, ms_not_other,
    ms_bad_receipt, ms_busy, ms_marks,
    ms_marks_dm, ms_again_no, ms_later, ms_nothing_yet, ms_again,
    ms_repeated, ms_place, ms_rename, ms_unknown, ms_list_again, ms_end,
    NULL
  };

  static const tp_step_t after[] =
  {
    ask_list, ms_end, NULL
  };

  tp_run(*state, steps);
  tp_run(*state, after);
}

/****************************************************************************
 * Name: test_transports_limit
 *
 * Description:
 *   A text as long as the transport takes for its kind of conversation
 *   goes; one byte, or one SMS part, more is refused, whoever sends it, and
 *   not stored.  A kind the transport has not is refused.  One queued
 *   before its transport was there to say fails as it would be handed over,
 *   too long, or of a kind it has not, and does not stand in the others'
 *   way.
 *
 ****************************************************************************/

static char g_text[STORE_TEXT_MAX + 1];

static FAR const char *long_text(size_t len)
{
  memset(g_text, 'a', sizeof(g_text));
  g_text[len] = '\0';
  return g_text;
}

static void lm_early(FAR struct tp_s *t)
{
  ask_send(t, MC, NODE, false, long_text(161));
}

static void lm_early_ok(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.status, QUEUED);
  t->dm    = t->sent.conversation;
  t->first = t->sent.message;
  ask_send(t, MC, NODE, false, "behind it");
}

static void lm_early_group(FAR struct tp_s *t)
{
  tp_ok(t);
  t->second = t->sent.message;
  ask_send(t, MT, CHANNEL, true, "to a group it has not");
}

static void lm_taken(FAR struct tp_s *t)
{
  tp_ok(t);
  t->channel = t->sent.conversation;
  t->third   = t->sent.message;
  on_one(t);
}

static void lm_waited(FAR struct tp_s *t)
{
  tp_ok(t);
  tp_wait(t);
}

static void lm_read_group(FAR struct tp_s *t)
{
  assert_int_equal(t->taken[0], 1);
  assert_int_equal(t->taken[1], 0);
  assert_int_equal(t->items[0][0].message, t->second);
  as(t, "ui");
  ask_read(t, t->channel);
}

static void lm_unmade(FAR struct tp_s *t)
{
  tp_ok(t);
  is_now(t, t->third, FAILED, "unsupported");
  ask_delete(t, t->channel, 0);
}

static void lm_read(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_read(t, t->dm);
}

static void lm_most(FAR struct tp_s *t)
{
  tp_ok(t);
  is_now(t, t->first, FAILED, "too-long");
  is_now(t, t->second, SENDING, "");
  ask_send(t, MC, NODE, false, long_text(160));
}

static void lm_over(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_send(t, MC, NODE, false, long_text(161));
}

static void lm_own(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_TOO_LONG);
  as(t, "mesh");                  /* The transport's own program too */
  ask_send(t, MC, NODE, false, long_text(161));
}

static void lm_bytes(FAR struct tp_s *t)
{
  /* Bytes, not letters: 158 and two of two bytes are 162 */

  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_TOO_LONG);
  long_text(162);
  memcpy(g_text + 158, "\xc4\x85\xc4\x85", 4);
  ask_send(t, MC, NODE, false, g_text);
}

static void lm_channel(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_TOO_LONG);
  ask_send(t, MC, CHANNEL, true, long_text(151));
}

static void lm_channel_ok(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_TOO_LONG);
  ask_send(t, MC, CHANNEL, true, long_text(150));
}

static void lm_channel_kept(FAR struct tp_s *t)
{
  /* A channel now, whatever a send says */

  tp_ok(t);
  t->channel = t->sent.conversation;
  ask_send(t, MC, CHANNEL, false, long_text(151));
}

static void lm_no_groups(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_TOO_LONG);
  ask_send(t, MT, CHANNEL, true, "to a group it has not");
}

static void lm_stored(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_INVALID);
  as(t, "ui");
  ask_list(t);
}

static void lm_sms(FAR struct tp_s *t)
{
  pnut_messages_register_request_t in;

  tp_ok(t);
  assert_int_equal(t->convs.conversations_count, 2);
  assert_int_equal(t->convs.conversations[0].count, 1);
  assert_int_equal(t->convs.conversations[1].count, 3);

  as(t, "telephony");
  memset(&in, 0, sizeof(in));
  in.has_transport         = true;
  strcpy(in.transport.name, "sms");
  strcpy(in.transport.label, "SMS");
  in.transport.has_direct  = true;
  in.transport.direct.max  = 2;
  in.transport.direct.unit = PNUT_MESSAGES_TEXTS_UNIT_SMS_PARTS;
  ask_register(t, &in);
}

static void lm_parts(FAR struct tp_s *t)
{
  tp_ok(t);
  as(t, "ui");
  ask_send(t, "sms", "+10005550101", false, long_text(306));
}

static void lm_parts_over(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_send(t, "sms", "+10005550101", false, long_text(307));
}

static void lm_parts_ucs2(FAR struct tp_s *t)
{
  /* 135 UTF-16 units: three parts, though 306 letters were two */

  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_TOO_LONG);
  long_text(136);
  memcpy(g_text + 134, "\xc4\x85", 2);
  ask_send(t, "sms", "+10005550101", false, g_text);
}

static void lm_end(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_TOO_LONG);
  tp_next(t);
}

static void test_transports_limit(void **state)
{
  static const tp_step_t steps[] =
  {
    lm_early, lm_early_ok, lm_early_group, lm_taken, on_two, on_take_one,
    on_take_two, lm_waited, lm_read_group, lm_unmade, lm_read, lm_most,
    lm_over, lm_own, lm_bytes, lm_channel, lm_channel_ok, lm_channel_kept,
    lm_no_groups, lm_stored, lm_sms, lm_parts, lm_parts_over, lm_parts_ucs2,
    lm_end, NULL
  };

  tp_run(*state, steps);
}

/****************************************************************************
 * Name: test_transports_clean
 *
 * Description:
 *   A transport that takes only clean texts: one with a broken character, or
 *   one that nobody sees, is refused at once, whoever sends it, and not
 *   stored; letters of any language and new lines go.  One queued before its
 *   transport said so fails as it would be handed over, sent again too, each
 *   time with why, and does not stand in the others' way.  A transport that
 *   says nothing of it, as SMS does, takes them all.
 *
 ****************************************************************************/

/* Below U+0020, U+007F to U+009F; no character at all, cut short, broken
 * off; written longer than it needs; half of a pair; past the last
 */

static FAR const char * const g_unclean[] =
{
  "a\tb", "a\rb", "\x1b[1m", "a\x01", "a\x1f", "a\x7f",
  "a\xc2\x80", "a\xc2\x9f",
  "a\x9b" "b", "\xff", "a\xc5", "a\xe2\x82", "a\xf0\x9f\x98",
  "\xc5 a", "\xe2\x28\xa1", "\xf0\x9f\x98 a",
  "\xc0\x8a", "\xc1\xbf", "\xe0\x9f\xbf", "\xf0\x8f\xbf\xbf",
  "\xed\xa0\x80",
  "\xf4\x90\x80\x80", "\xf5\x80\x80\x80"
};

static FAR const char * const g_clean[] =
{
  "two\nlines", "\n", " ~", "\xc2\xa0",
  "\xc5\xbc \xe2\x82\xac \xf0\x9f\x98\x80",
  "\xef\xbf\xbd", "\xe0\xa0\x80\xed\x9f\xbf\xee\x80\x80",
  "\xf0\x90\x80\x80\xf4\x8f\xbf\xbf"
};

#define CK_COUNT(texts)  ((int)(sizeof(texts) / sizeof(texts[0])))

static void ck_early(FAR struct tp_s *t)
{
  ask_send(t, MC, NODE, false, "rings\a");
}

static void ck_behind(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.status, QUEUED);
  t->dm    = t->sent.conversation;
  t->first = t->sent.message;
  ask_send(t, MC, NODE, false, "behind it");
}

static void ck_says(FAR struct tp_s *t)
{
  pnut_messages_register_request_t in;

  tp_ok(t);
  t->second = t->sent.message;
  as(t, "mesh");
  describe_one(&in, READY, "");
  in.transport.clean = true;
  ask_register(t, &in);
}

static void ck_waited(FAR struct tp_s *t)
{
  tp_ok(t);
  tp_wait(t);
}

static void ck_read(FAR struct tp_s *t)
{
  as(t, "ui");
  ask_read(t, t->dm);
}

static void ck_again(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->taken[0], 1);
  assert_int_equal(t->items[0][0].message, t->second);
  is_now(t, t->first, FAILED, "bad-text");
  is_now(t, t->second, SENDING, "");
  ask_again(t, t->dm, t->first);
}

static void ck_first(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->taken[0], 1);
  is_now(t, t->first, FAILED, "bad-text");
  t->k = 0;
  ask_send(t, MC, NODE, false, g_unclean[0]);
}

static void ck_unclean(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_BAD_TEXT);
  if (++t->k < CK_COUNT(g_unclean))
    {
      t->step--;
      ask_send(t, MC, NODE, false, g_unclean[t->k]);
      return;
    }

  ask_send(t, MC, CHANNEL, true, "rings\a");
}

static void ck_channel(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_BAD_TEXT);
  as(t, "mesh");                  /* The transport's own program too */
  ask_send(t, MC, NODE, false, "rings\a");
}

static void ck_own(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_BAD_TEXT);
  as(t, "ui");
  t->k = 0;
  ask_send(t, MC, NODE, false, g_clean[0]);
}

static void ck_clean(FAR struct tp_s *t)
{
  tp_ok(t);
  if (++t->k < CK_COUNT(g_clean))
    {
      t->step--;
      ask_send(t, MC, NODE, false, g_clean[t->k]);
      return;
    }

  ask_list(t);
}

static void ck_stored(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->convs.conversations_count, 1);
  assert_int_equal(t->convs.conversations[0].count,
                   2 + CK_COUNT(g_clean));
  as(t, "mesh");
  ask_plain(t, MT);
}

static void ck_other(FAR struct tp_s *t)
{
  tp_ok(t);
  as(t, "ui");
  t->k = 0;
  ask_send(t, MT, NODE, false, g_unclean[0]);
}

static void ck_any(FAR struct tp_s *t)
{
  tp_ok(t);
  if (++t->k < CK_COUNT(g_unclean))
    {
      t->step--;
      ask_send(t, MT, NODE, false, g_unclean[t->k]);
      return;
    }

  ask_ways(t);
}

static void ck_end(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->ways.transports_count, 2);
  assert_true(t->ways.transports[0].clean);
  assert_false(t->ways.transports[1].clean);
  tp_next(t);
}

static void test_transports_clean(void **state)
{
  static const tp_step_t steps[] =
  {
    ck_early, ck_behind, ck_says, on_take_one, ck_waited, ck_read, ck_again,
    ck_waited, ck_read, ck_first, ck_unclean, ck_channel, ck_own, ck_clean,
    ck_stored, ck_other, ck_any, ck_end, NULL
  };

  tp_run(*state, steps);
}

/****************************************************************************
 * Name: test_transports_quiet
 *
 * Description:
 *   Waiting, a transport is handed nothing, whatever its credit, and its
 *   messages stay queued.  Gone quiet, they fail, all of them, with its
 *   reason, though it is ready again at once; a message sent to it, or sent
 *   again, fails in the same write and says so.  Ready again, nothing goes
 *   by itself, and never over the other transport, which takes all the
 *   while; a new message goes.
 *
 ****************************************************************************/

static void qt_wait(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_state(t, MC, WAITING, "no network");
}

static void qt_send1(FAR struct tp_s *t)
{
  tp_ok(t);
  as(t, "ui");
  ask_send(t, MC, NODE, false, "one");
}

static void qt_send2(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.status, QUEUED);
  t->dm    = t->sent.conversation;
  t->first = t->sent.message;
  ask_send(t, MC, NODE, false, "two");
}

static void qt_send3(FAR struct tp_s *t)
{
  tp_ok(t);
  t->second = t->sent.message;
  ask_send(t, MC, CHANNEL, true, "three");
}

static void qt_waits(FAR struct tp_s *t)
{
  tp_ok(t);
  t->channel = t->sent.conversation;
  t->third   = t->sent.message;
  tp_wait(t);
}

static void qt_quiet(FAR struct tp_s *t)
{
  assert_int_equal(t->taken[0], 0);
  assert_int_equal(told(t, MC)->state, WAITING);
  assert_string_equal(told(t, MC)->reason, "no network");
  ask_state(t, MC, QUIET, "switched Mesh Two");
}

static void qt_ready(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->messages.store.nconvs, 2);
  ask_state(t, MC, READY, "");    /* The last failures not written yet */
}

static void qt_send4(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_send(t, MC, NODE, false, "four");
}

static void qt_went(FAR struct tp_s *t)
{
  tp_ok(t);
  tp_wait(t);
}

static void qt_read(FAR struct tp_s *t)
{
  assert_int_equal(t->taken[0], 1);
  assert_string_equal(t->items[0][0].text, "four");
  assert_int_equal(t->taken[1], 0);
  assert_non_null(posted(t, "failed-", t->dm));
  assert_non_null(posted(t, "failed-", t->channel));
  ask_read(t, t->channel);
}

static void qt_read_dm(FAR struct tp_s *t)
{
  tp_ok(t);
  is_now(t, t->third, FAILED, "switched Mesh Two");
  ask_delete(t, t->dm, t->sent.message);
}

static void qt_read_dm2(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_read(t, t->dm);
}

static void qt_off(FAR struct tp_s *t)
{
  tp_ok(t);
  is_now(t, t->first, FAILED, "switched Mesh Two");
  is_now(t, t->second, FAILED, "switched Mesh Two");
  ask_state(t, MC, QUIET, "off");
}

static void qt_refuses(FAR struct tp_s *t)
{
  tp_ok(t);
  t->nposts = 0;
  ask_send(t, MC, NODE, false, "five");
}

static void qt_refused(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.conversation, t->dm);
  assert_int_equal(t->sent.status, FAILED);
  assert_string_equal(t->sent.reason, "off");
  t->third = t->sent.message;
  ask_again(t, t->dm, t->second);
}

static void qt_again(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.message, t->second);
  assert_int_equal(t->sent.status, FAILED);
  assert_string_equal(t->sent.reason, "off");
  ask_again(t, t->dm, t->second); /* For the same reason: said the same */
}

static void qt_again2(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.status, FAILED);
  assert_string_equal(t->sent.reason, "off");
  ask_read(t, t->dm);
}

static void qt_back(FAR struct tp_s *t)
{
  tp_ok(t);
  is_now(t, t->third, FAILED, "off");
  is_now(t, t->second, FAILED, "off");
  assert_non_null(posted(t, "failed-", t->dm));
  ask_state(t, MC, READY, "");
}

static void qt_none(FAR struct tp_s *t)
{
  tp_ok(t);
  tp_wait(t);
}

static void qt_send6(FAR struct tp_s *t)
{
  assert_int_equal(t->taken[0], 1);
  assert_int_equal(t->taken[1], 0);
  ask_send(t, MC, NODE, false, "six");
}

static void qt_end(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.status, SENDING);
  assert_int_equal(t->taken[1], 0);
  tp_next(t);
}

static void test_transports_quiet(void **state)
{
  static const tp_step_t steps[] =
  {
    on_one, on_two, on_take_one, on_take_two, qt_wait, qt_send1, qt_send2,
    qt_send3, qt_waits, qt_quiet, qt_ready, qt_send4, qt_went, qt_read,
    qt_read_dm, qt_read_dm2, qt_off, qt_refuses, qt_refused, qt_again,
    qt_again2, qt_back, qt_none, qt_send6, qt_end, NULL
  };

  tp_run(*state, steps);
}

/****************************************************************************
 * Name: test_transports_between
 *
 * Description:
 *   A transport gone quiet while a message to it is being written: it is
 *   not handed over, and fails, one to go at once and one to wait alike,
 *   though the transport is ready again before the write is done.  A
 *   failure that does not go to flash is written later, and its message
 *   goes to no one meanwhile; one that failed before is not sent again
 *   then, and one sent since waits behind it, and goes.
 *
 ****************************************************************************/

static void bt_send(FAR struct tp_s *t)
{
  tp_ok(t);
  as(t, "ui");
  g_hold = true;
  ask_send(t, MC, NODE, false, "being written");
  tp_wait(t);                     /* On, though it is not answered */
}

static void bt_quiet(FAR struct tp_s *t)
{
  assert_int_equal(sem_trywait(&g_held), 0);
  ask_state(t, MC, QUIET, "off");
}

static void bt_let_go(FAR struct tp_s *t)
{
  tp_ok(t);
  sem_post(&g_let_go);            /* The Send's answer is the next step */
}

static void bt_written(FAR struct tp_s *t)
{
  tp_ok(t);
  t->dm    = t->sent.conversation;
  t->first = t->sent.message;
  tp_wait(t);
}

static void bt_read(FAR struct tp_s *t)
{
  assert_int_equal(t->taken[0], 0);
  ask_read(t, t->dm);
}

static void bt_failed(FAR struct tp_s *t)
{
  tp_ok(t);
  is_now(t, t->first, FAILED, "off");
  ask_state(t, MC, WAITING, "");
}

static void bt_quiet_ready(FAR struct tp_s *t)
{
  assert_int_equal(sem_trywait(&g_held), 0);
  if (t->k == 0)
    {
      t->k = 1;
      t->step--;
      sem_post(&g_held);
      ask_state(t, MC, QUIET, "switched Mesh Two");
      return;
    }

  ask_state(t, MC, READY, "");
}

static void bt_send_ready(FAR struct tp_s *t)
{
  /* Ready by now: this one is stored as sending, to go at once */

  tp_ok(t);
  is_now(t, t->first, FAILED, "switched Mesh Two");
  t->k = 0;
  bt_send(t);
}

static void bt_failed_too(FAR struct tp_s *t)
{
  tp_ok(t);
  is_now(t, t->first, FAILED, "switched Mesh Two");
  assert_int_equal(t->sent.status, SENDING);
  t->third = t->first;
  ask_state(t, MC, WAITING, "");
}

static void bt_queue(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_send(t, MC, NODE, false, "queued");
}

static void bt_no_flash(FAR struct tp_s *t)
{
  tp_ok(t);
  t->first = t->sent.message;
  g_fails  = 1;
  ask_state(t, MC, QUIET, "off");
}

static void bt_ready(FAR struct tp_s *t)
{
  tp_ok(t);
  tp_wait(t);
}

static void bt_ready_now(FAR struct tp_s *t)
{
  assert_int_equal(g_fails, 0);
  ask_state(t, MC, READY, "");
}

static void bt_later(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_read(t, t->dm);
}

static void bt_again(FAR struct tp_s *t)
{
  /* Not while those queued are still to fail: it would with them */

  tp_ok(t);
  is_now(t, t->first, QUEUED, "");
  ask_again(t, t->dm, t->third);
}

static void bt_not_yet(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_INTERNAL, PNUT_MESSAGES_ERROR_CODE_STORE);
  ask_send(t, MC, NODE, false, "one since");
}

static void bt_behind(FAR struct tp_s *t)
{
  /* Behind the one to fail: queued, though its transport is ready */

  tp_ok(t);
  assert_int_equal(t->sent.status, QUEUED);
  t->second = t->sent.message;
  tp_long(t);
}

static void bt_reread(FAR struct tp_s *t)
{
  ask_read(t, t->dm);
}

static void bt_failed_later(FAR struct tp_s *t)
{
  tp_ok(t);
  is_now(t, t->first, FAILED, "off");
  is_now(t, t->second, SENDING, "");
  assert_int_equal(t->taken[0], 1);
  assert_int_equal(t->items[0][0].message, t->second);
  assert_string_equal(store_reason(&t->messages.store, t->third),
                      "switched Mesh Two");
  tp_next(t);
}

static void test_transports_between(void **state)
{
  static const tp_step_t steps[] =
  {
    on_one, on_take_one, bt_send, bt_quiet, bt_let_go, bt_written, bt_read,
    bt_failed, bt_send, bt_quiet_ready, bt_let_go, bt_written, bt_read,
    bt_send_ready, bt_quiet_ready, bt_let_go, bt_written, bt_read,
    bt_failed_too, bt_queue, bt_no_flash, bt_ready, bt_ready_now, bt_later,
    bt_again, bt_not_yet, bt_behind, bt_reread, bt_failed_later, NULL
  };

  tp_run(*state, steps);
}

/****************************************************************************
 * Name: test_transports_gone
 *
 * Description:
 *   A ready transport is told as waiting while it has no Take open: before
 *   its first, and once it ended it, its connection there still.  One whose
 *   program goes: it waits, on the topic too, and what is sent stays queued
 *   for it, what it had taken not known to be sent.  Back, it takes what
 *   is queued, and not the other until it is sent again by hand; a late
 *   failure of the first try does not stop that one.  Quiet as it comes
 *   back, what waited for it fails.  What it had taken not marked, the
 *   flash failing: back, it takes nothing until that is, so that none it
 *   takes since is marked instead.
 *
 ****************************************************************************/

static void gn_no_take(FAR struct tp_s *t)
{
  tp_ok(t);
  tp_wait(t);
}

static void gn_waiting(FAR struct tp_s *t)
{
  assert_int_equal(told(t, MC)->state, WAITING);
  t->status = PNUT_STATUS_OK;
  on_take_one(t);
}

static void gn_end_take(FAR struct tp_s *t)
{
  assert_int_equal(told(t, MC)->state, READY);
  assert_true(t->change.states);
  assert_int_equal(pnut_messages_take_cancel(&t->mesh, t->take[0]), 0);
  tp_wait(t);
}

static void gn_send(FAR struct tp_s *t)
{
  tp_ok(t);
  as(t, "ui");
  ask_send(t, MC, NODE, false, "taken");
}

static void gn_goes(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.status, SENDING);
  t->dm    = t->sent.conversation;
  t->first = t->sent.message;
  assert_int_equal(told(t, MC)->state, READY);
  mesh_goes(t);
}

static void gn_queued(FAR struct tp_s *t)
{
  assert_int_equal(told(t, MC)->state, WAITING);
  ask_send(t, MC, NODE, false, "queued");
}

static void gn_read(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.status, QUEUED);
  t->second = t->sent.message;
  ask_read(t, t->dm);
}

static void gn_back(FAR struct tp_s *t)
{
  tp_ok(t);
  is_now(t, t->first, UNCONFIRMED, "");
  is_now(t, t->second, QUEUED, "");
  memset(t->taken, 0, sizeof(t->taken));
  mesh_back(t);
}

static void gn_took(FAR struct tp_s *t)
{
  tp_ok(t);
  tp_wait(t);
}

static void gn_hold(FAR struct tp_s *t)
{
  assert_int_equal(t->taken[0], 1);
  assert_int_equal(t->items[0][0].message, t->second);
  ask_state(t, MC, WAITING, "");
}

static void gn_again(FAR struct tp_s *t)
{
  tp_ok(t);
  as(t, "ui");
  ask_again(t, t->dm, t->first);
}

static void gn_late(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.status, QUEUED);
  ask_report(t, MC, t->dm, t->first, FAILED, NONE, "no-answer");
}

static void gn_ready(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_state(t, MC, READY, "");
}

static void gn_goes_again(FAR struct tp_s *t)
{
  assert_int_equal(t->taken[0], 2);
  assert_int_equal(t->items[0][1].message, t->first);
  mesh_goes(t);
}

static void gn_queued_again(FAR struct tp_s *t)
{
  ask_send(t, MC, NODE, false, "for a quiet one");
}

static void gn_back_quiet(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.status, QUEUED);
  t->third = t->sent.message;
  mesh_back(t);
}

static void gn_quiet(FAR struct tp_s *t)
{
  pnut_messages_register_request_t in;

  as(t, "mesh");
  describe_one(&in, QUIET, "airplane");
  ask_register(t, &in);
}

static void gn_read_last(FAR struct tp_s *t)
{
  as(t, "ui");
  ask_read(t, t->dm);
}

static void gn_quiet_gone(FAR struct tp_s *t)
{
  tp_ok(t);
  is_now(t, t->third, FAILED, "airplane");
  mesh_goes(t);
}

static void gn_still_quiet(FAR struct tp_s *t)
{
  ask_send(t, MC, NODE, false, "refused all the same");
}

static void gn_end(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.status, FAILED);
  assert_string_equal(t->sent.reason, "airplane");
  assert_int_equal(told(t, MC)->state, QUIET);
  mesh_back(t);                   /* For the harness to close */
}

static void gn_no_flash(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.status, SENDING);
  t->first = t->sent.message;
  g_fails  = 1;
  mesh_goes(t);
}

static void gn_since(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(g_fails, 0);
  assert_int_equal(t->taken[0], 1);
  as(t, "ui");
  ask_send(t, MC, NODE, false, "since it is back");
}

static void gn_behind(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.status, QUEUED);
  t->second = t->sent.message;
  tp_long(t);
}

static void gn_marked(FAR struct tp_s *t)
{
  ask_read(t, t->sent.conversation);
}

static void gn_goes_on(FAR struct tp_s *t)
{
  tp_ok(t);
  is_now(t, t->first, UNCONFIRMED, "");
  is_now(t, t->second, SENDING, "");
  assert_int_equal(t->taken[0], 2);
  assert_int_equal(t->items[0][1].message, t->second);
  tp_next(t);
}

static void test_transports_gone(void **state)
{
  static const tp_step_t steps[] =
  {
    on_one, gn_no_take, gn_waiting, gn_no_take, gn_end_take, gn_waiting,
    gn_send, gn_goes, gn_queued, gn_read, gn_back, on_one, on_take_one,
    gn_took, gn_hold, gn_again, gn_late, gn_ready, gn_took, gn_goes_again,
    gn_queued_again, gn_back_quiet, gn_quiet, gn_took, gn_read_last,
    gn_quiet_gone, gn_still_quiet, gn_end, tp_next, NULL
  };

  static const tp_step_t held[] =
  {
    on_one, on_take_one, gn_send, gn_no_flash, mesh_back, on_one,
    on_take_one, gn_since, gn_behind, gn_marked, gn_goes_on, NULL
  };

  tp_run(*state, steps);
  tp_run(*state, held);
}

/****************************************************************************
 * Name: test_transports_removed
 *
 * Description:
 *   A transport removed: what was queued fails, what it had taken is not
 *   known to be sent; its conversations stay, to be read and deleted, and
 *   nothing more is sent into them, after a restart either; answered once
 *   all of that is on flash.  Registered again, as its app installed again,
 *   they are open, after a restart too.  The other transport's are never
 *   touched.
 *
 ****************************************************************************/

static void rm_taken(FAR struct tp_s *t)
{
  tp_ok(t);
  as(t, "ui");
  ask_send(t, MC, NODE, false, "taken");
}

static void rm_wait(FAR struct tp_s *t)
{
  tp_ok(t);
  t->dm    = t->sent.conversation;
  t->first = t->sent.message;
  ask_state(t, MC, WAITING, "");
}

static void rm_queue(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_send(t, MC, NODE, false, "queued");
}

static void rm_new_peer(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_DENIED, PNUT_MESSAGES_ERROR_CODE_READ_ONLY);
  ask_send(t, MC, "another node", false, "after a restart");
}

static void rm_other(FAR struct tp_s *t)
{
  tp_ok(t);
  t->second = t->sent.message;
  ask_send(t, MT, NODE, false, "over the other");
}

static void rm_channel(FAR struct tp_s *t)
{
  tp_ok(t);
  t->sms = t->sent.conversation;
  deliver_channel(t, "#hiking", "a channel's", "c1");
}

static void rm_remove(FAR struct tp_s *t)
{
  /* Two deliveries before it: the second still waits its turn as the
   * transport goes, and is kept, its conversation closed all the same
   */

  tp_ok(t);
  t->channel = t->delivered.conversation;
  deliver_channel(t, "", "just before", "c7");
  deliver_channel(t, "", "and one more", "c8");
  ask_remove(t, MC);
}

static void rm_answered(FAR struct tp_s *t)
{
  tp_ok(t);                       /* The next answer is the next step */
}

static void rm_removed(FAR struct tp_s *t)
{
  tp_ok(t);
  tp_wait(t);
}

static void rm_read(FAR struct tp_s *t)
{
  assert_null(told(t, MC));
  assert_non_null(told(t, MT));
  assert_false(t->messages.transports[0].used);   /* Its place given back */
  ask_read(t, t->dm);
}

static void rm_list(FAR struct tp_s *t)
{
  tp_ok(t);
  is_now(t, t->first, UNCONFIRMED, "");
  is_now(t, t->second, FAILED, "transport removed");
  ask_list(t);
}

static void rm_send(FAR struct tp_s *t)
{
  int i;

  tp_ok(t);
  assert_int_equal(t->convs.conversations_count, 3);
  assert_int_equal(t->convs.conversations[0].id, t->channel);
  assert_int_equal(t->convs.conversations[0].count, 3);
  for (i = 0; i < 3; i++)
    {
      assert_int_equal(t->convs.conversations[i].read_only,
                       t->convs.conversations[i].id != t->sms);
    }

  ask_send(t, MC, NODE, false, "to no one");
}

static void rm_again(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_DENIED, PNUT_MESSAGES_ERROR_CODE_READ_ONLY);
  ask_again(t, t->dm, t->second);
}

static void rm_deliver(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_DENIED, PNUT_MESSAGES_ERROR_CODE_READ_ONLY);
  if (t->k == 0)
    {
      t->k = 1;
      deliver_dm(t, "from no transport", "n9");
      return;
    }

  tp_next(t);
}

static void rm_delete(FAR struct tp_s *t)
{
  if (t->k == 1)
    {
      tp_refused(t, PNUT_STATUS_DENIED,
                 PNUT_MESSAGES_ERROR_CODE_UNREGISTERED);
      t->k = 2;
    }

  ask_delete(t, t->channel, 0);
}

static void rm_end(FAR struct tp_s *t)
{
  tp_ok(t);
  tp_next(t);
}

static void rm_closed(FAR struct tp_s *t)
{
  ask_send(t, MC, NODE, false, "after a restart");
}

static void rm_back(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_DENIED, PNUT_MESSAGES_ERROR_CODE_READ_ONLY);
  on_one(t);
}

static void rm_open(FAR struct tp_s *t)
{
  tp_ok(t);
  tp_wait(t);
}

static void rm_open_list(FAR struct tp_s *t)
{
  as(t, "ui");
  ask_list(t);
}

static void rm_opened(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->convs.conversations_count, 2);
  assert_false(t->convs.conversations[0].read_only);
  assert_false(t->convs.conversations[1].read_only);
  ask_send(t, MC, NODE, false, "again");
}

/* The last of it, slowly: told to no one from the moment it is removed, its
 * program with nothing more of it to see or to do; and answered once its
 * queued message failed and its conversations are closed, on flash
 */

static void rm_slow_queue(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_send(t, MC, NODE, false, "queued, and slow to fail");
}

static void rm_slow(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.status, QUEUED);
  assert_non_null(told(t, MC));
  t->second = t->sent.message;
  g_hold = true;
  ask_remove(t, MC);
  tp_wait(t);                     /* On, though it is not answered */
}

static void rm_slow_told(FAR struct tp_s *t)
{
  assert_int_equal(sem_trywait(&g_held), 0);
  assert_null(told(t, MC));
  ask_ways(t);
}

static void rm_slow_ways(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->ways.transports_count, 0);
  as(t, "mesh");
  ask_list(t);
}

static void rm_slow_list(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_DENIED, PNUT_MESSAGES_ERROR_CODE_DENIED);
  ask_state(t, MC, READY, "");
}

static void rm_slow_state(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_BUSY, PNUT_MESSAGES_ERROR_CODE_UNREGISTERED);
  ask_remove(t, "");              /* Asked again too soon */
}

static void rm_slow_busy(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_BUSY, PNUT_MESSAGES_ERROR_CODE_UNREGISTERED);
  sem_post(&g_let_go);            /* The removal's answer is the next step */
}

/* The store as a restart now would read it */

static void rm_on_flash(FAR struct tp_s *t, uint64_t message, int status,
                        FAR const char *reason)
{
  FAR struct store_s *store = calloc(1, sizeof(*store));
  FAR struct store_msg_s *msg = NULL;
  uint32_t i;

  assert_non_null(store);
  store_init(store, t->store, 256 * 1024, STORE_SEGMENT_MAX);
  assert_int_equal(store_load(store), 0);
  assert_null(store_closed(store, MC, false));
  assert_non_null(store_closed(store, MC, true));
  for (i = 0; i < store->nconvs && msg == NULL; i++)
    {
      msg = store_msg(&store->convs[i], message);
    }

  assert_non_null(msg);
  assert_int_equal(msg->status, status);
  assert_string_equal(store_reason(store, message), reason);
  store_free(store);
  free(store);
}

static void rm_slow_done(FAR struct tp_s *t)
{
  tp_ok(t);
  rm_on_flash(t, t->second, FAILED, "transport removed");
  ask_remove(t, MC);
}

static void rm_slow_end(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_DENIED, PNUT_MESSAGES_ERROR_CODE_UNREGISTERED);
  tp_next(t);
}

static void test_transports_removed(void **state)
{
  static const tp_step_t steps[] =
  {
    on_one, on_two, on_take_one, rm_taken, rm_wait, rm_queue, rm_other,
    rm_channel, rm_remove, rm_answered, rm_answered, rm_removed, rm_read,
    rm_list, rm_send, rm_again, rm_deliver, rm_delete, rm_end, NULL
  };

  static const tp_step_t again[] =
  {
    rm_closed, rm_new_peer, rm_back, rm_open, rm_open_list, rm_opened,
    rm_end, NULL
  };

  static const tp_step_t after[] =
  {
    rm_open_list, rm_opened, rm_end, NULL
  };

  static const tp_step_t slowly[] =
  {
    on_one, rm_wait, rm_slow_queue, rm_slow, rm_slow_told, rm_slow_ways,
    rm_slow_list, rm_slow_state, rm_slow_busy, rm_slow_done, rm_slow_end,
    NULL
  };

  FAR struct tp_s *t = *state;

  tp_run(t, steps);
  tp_run(t, again);
  tp_run(t, after);
  tp_run(t, slowly);
}

/****************************************************************************
 * Name: test_transports_removing
 *
 * Description:
 *   A removal while the flash fails: each mark that did not go is tried
 *   again in a while, and the removal answered after the last.  What the
 *   transport delivered just before is kept, and closed, though it had no
 *   conversation until then.  Registered again before the answer: the
 *   removal is refused, and the conversations open.  A message on its way,
 *   whose queueing again was not written then, fails too.  Refused while the
 *   store cannot be read.
 *
 ****************************************************************************/

static void rv_sent(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.status, SENDING);
  t->dm    = t->sent.conversation;
  t->first = t->sent.message;
  g_fails  = 1;                   /* What it had taken, not marked */
  ask_remove(t, MC);
  tp_wait(t);
}

static void rv_held(FAR struct tp_s *t)
{
  assert_int_equal(g_fails, 0);
  assert_int_equal(store_msg(store_find(&t->messages.store, t->dm),
                             t->first)->status, SENDING);
}

static void rv_marked(FAR struct tp_s *t)
{
  tp_ok(t);
  rm_on_flash(t, t->first, UNCONFIRMED, "");
  on_one(t);
}

static void rv_open(FAR struct tp_s *t)
{
  tp_ok(t);
  tp_wait(t);
}

static void rv_no_close(FAR struct tp_s *t)
{
  assert_non_null(store_closed(&t->messages.store, MC, false));
  g_fails = 1;                    /* Its conversation, not closed */
  ask_remove(t, MC);
}

static void rv_closed(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(g_fails, 0);
  rm_on_flash(t, t->first, UNCONFIRMED, "");
  on_one(t);
}

static void rv_over(FAR struct tp_s *t)
{
  g_hold = true;
  ask_remove(t, MC);
  tp_wait(t);
}

static void rv_register(FAR struct tp_s *t)
{
  assert_int_equal(sem_trywait(&g_held), 0);
  on_one(t);
}

static void rv_refused(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_UNAVAILABLE, 0);
}

static void rv_registered(FAR struct tp_s *t)
{
  tp_ok(t);
  sem_post(&g_let_go);
  tp_wait(t);
}

static void rv_delete(FAR struct tp_s *t)
{
  assert_null(store_closed(&t->messages.store, MC, true));
  as(t, "ui");
  ask_delete(t, t->dm, 0);
}

static void rv_last(FAR struct tp_s *t)
{
  pnut_messages_deliver_request_t in;

  /* The other's delivery is being written, and this one's waits */

  tp_ok(t);
  assert_int_equal(t->messages.store.nconvs, 0);
  memset(&in, 0, sizeof(in));
  strcpy(in.transport, MT);
  strcpy(in.peer, NODE);
  strcpy(in.key, "t1");
  assert_int_equal(pnut_messages_deliver(&t->mesh, &in, 0, delivered_done,
                                         t), 0);
  deliver_dm(t, "its first and last", "n1");
  ask_remove(t, MC);
}

static void rv_one(FAR struct tp_s *t)
{
  tp_ok(t);                       /* The next answer is the next step */
}

static void rv_end(FAR struct tp_s *t)
{
  tp_ok(t);
  rm_on_flash(t, t->delivered.message, UNREAD, "");
  assert_non_null(store_closed(&t->messages.store, MT, false));
  tp_next(t);
}

/* A message on its way, to be queued again, but that not written; the
 * transport removed before it is
 */

static void rv_no_room(FAR struct tp_s *t)
{
  tp_ok(t);
  as(t, "ui");
  g_no_room = true;
  ask_send(t, MC, NODE, false, "neither gone nor queued");
}

static void rv_not_ready(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_true(t->messages.pushing);
  t->first = t->sent.message;
  g_fails  = 1;
  ask_state(t, MC, WAITING, "");
}

static void rv_queueing(FAR struct tp_s *t)
{
  tp_ok(t);
  tp_push(t);
}

static void rv_remove(FAR struct tp_s *t)
{
  assert_int_equal(g_fails, 0);
  assert_true(t->messages.requeue_held);
  g_no_room = false;
  ask_remove(t, MC);
}

static void rv_gone(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_true(t->messages.requeue_held);
  tp_long(t);
}

static void rv_failed(FAR struct tp_s *t)
{
  rm_on_flash(t, t->first, FAILED, "transport removed");
  tp_next(t);
}

/* With a store that cannot be read, nothing is removed */

static void rv_unread(FAR struct tp_s *t)
{
  assert_true(t->messages.failed);
  on_one(t);
}

static void rv_try(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_remove(t, MC);
}

static void rv_not_removed(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_INTERNAL, PNUT_MESSAGES_ERROR_CODE_STORE);
  assert_false(t->messages.transports[0].removed);
  tp_next(t);
}

static void test_transports_removing(void **state)
{
  static const tp_step_t steps[] =
  {
    on_one, on_two, on_take_one, rm_taken, rv_sent, rv_held, rv_marked,
    rv_open, rv_no_close, rv_closed, rv_open, rv_over, rv_register,
    rv_refused, rv_registered, rv_delete, rv_last, rv_one, rv_one, rv_end,
    NULL
  };

  static const tp_step_t held[] =
  {
    on_one, on_take_one, rv_no_room, rv_not_ready, rv_queueing,
    rv_remove, rv_gone, rv_failed, NULL
  };

  static const tp_step_t unread[] =
  {
    rv_unread, rv_try, rv_not_removed, NULL
  };

  FAR struct tp_s *t = *state;
  char path[STORE_PATH_MAX + 32];

  tp_run(t, steps);
  tp_run(t, held);

  /* A directory where a segment's file would be */

  snprintf(path, sizeof(path), "%s/%016x-%08x.log", t->store, 99, 1);
  assert_int_equal(mkdir(path, 0700), 0);
  tp_run(t, unread);
  assert_int_equal(rmdir(path), 0);
}

/****************************************************************************
 * Name: test_transports_stray
 *
 * Description:
 *   A message queued in a closed conversation, as the firmware before,
 *   which knows no closed ones, leaves it: failed at the next start, and
 *   sent by no one, though the transport is back.
 *
 ****************************************************************************/

static void sy_deliver(FAR struct tp_s *t)
{
  tp_ok(t);
  deliver_dm(t, "a node's", "n1");
}

static void sy_remove(FAR struct tp_s *t)
{
  tp_ok(t);
  t->dm = t->delivered.conversation;
  ask_remove(t, MC);
}

static void sy_queue(FAR struct tp_s *t)
{
  static pnut_messages_message_record_t rec;
  static struct store_write_s w;
  static struct store_s store;

  memset(&rec, 0, sizeof(rec));
  rec.out    = true;
  rec.status = QUEUED;
  strcpy(rec.text, "written there");
  store_init(&store, t->store, 256 * 1024, STORE_SEGMENT_MAX);
  assert_int_equal(store_load(&store), 0);
  assert_int_equal(store_plan_message(&store, MC, NODE, NULL, NULL, &rec,
                                      &w), 0);
  store_write_run(&w);
  assert_int_equal(w.ret, 0);
  assert_int_equal(w.conversation, t->dm);
  t->first = w.message;
  store_free(&store);
}

static void sy_read(FAR struct tp_s *t)
{
  ask_read(t, t->dm);
}

static void sy_failed(FAR struct tp_s *t)
{
  tp_ok(t);
  is_now(t, t->first, FAILED, "transport removed");
  assert_non_null(posted(t, "failed-", t->dm));
  on_one(t);
}

static void sy_none(FAR struct tp_s *t)
{
  tp_ok(t);
  tp_wait(t);
}

static void sy_end(FAR struct tp_s *t)
{
  assert_int_equal(t->taken[0], 0);
  assert_null(store_closed(&t->messages.store, MC, true));
  tp_next(t);
}

static void test_transports_stray(void **state)
{
  static const tp_step_t before[] =
  {
    on_one, sy_deliver, sy_remove, rm_end, NULL
  };

  static const tp_step_t after[] =
  {
    sy_read, sy_failed, on_take_one, sy_none, sy_end, NULL
  };

  FAR struct tp_s *t = *state;

  tp_run(t, before);
  sy_queue(t);
  tp_run(t, after);
}

/****************************************************************************
 * Name: test_transports_room
 *
 * Description:
 *   A message that found no room on its transport's connection, and waits a
 *   moment for it: the transport gone quiet meanwhile, it fails with that
 *   reason, though the transport is ready again before the moment is over,
 *   and is not handed over; the transport removed, it fails too.  With
 *   room again and nothing else, it goes.
 *
 ****************************************************************************/

static void ro_send(FAR struct tp_s *t)
{
  tp_ok(t);
  as(t, "ui");
  g_no_room = true;
  ask_send(t, MC, NODE, false, "no room for it");
}

static void ro_goes(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.status, SENDING);
  t->dm     = t->sent.conversation;
  t->first  = t->sent.message;
  assert_true(t->messages.pushing);
  g_no_room = false;
  tp_push(t);
}

static void ro_send2(FAR struct tp_s *t)
{
  assert_int_equal(t->taken[0], 1);
  assert_int_equal(t->items[0][0].message, t->first);
  g_no_room = true;
  ask_send(t, MC, NODE, false, "nor for this");
}

static void ro_quiet(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.status, SENDING);
  assert_true(t->messages.pushing);
  t->second = t->sent.message;
  ask_state(t, MC, QUIET, "switched Mesh Two");
}

static void ro_ready(FAR struct tp_s *t)
{
  tp_ok(t);
  g_no_room = false;
  ask_state(t, MC, READY, "");
}

static void ro_none(FAR struct tp_s *t)
{
  tp_ok(t);
  tp_push(t);
}

static void ro_read(FAR struct tp_s *t)
{
  assert_int_equal(t->taken[0], 1);
  ask_read(t, t->dm);
}

static void ro_failed(FAR struct tp_s *t)
{
  tp_ok(t);
  is_now(t, t->first, SENDING, "");
  is_now(t, t->second, FAILED, "switched Mesh Two");
  g_no_room = true;
  ask_send(t, MC, NODE, false, "for one that goes");
}

static void ro_remove(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_true(t->messages.pushing);
  t->second = t->sent.message;
  ask_remove(t, MC);
}

static void ro_end(FAR struct tp_s *t)
{
  tp_ok(t);
  rm_on_flash(t, t->second, FAILED, "transport removed");
  rm_on_flash(t, t->first, UNCONFIRMED, "");
  g_no_room = false;
  tp_next(t);
}

static void test_transports_room(void **state)
{
  static const tp_step_t steps[] =
  {
    on_one, on_take_one, ro_send, ro_goes, ro_send2, ro_quiet, ro_ready,
    ro_none, ro_read, ro_failed, ro_remove, ro_end, NULL
  };

  tp_run(*state, steps);
}

/****************************************************************************
 * Name: test_transports_late
 *
 * Description:
 *   A receipt that comes after the message failed: it is delivered then,
 *   and its conversation's "Couldn't send" is taken back, but not while
 *   another message there is failed; one deleted, and one of another
 *   conversation, do not count.  A receipt in time takes nothing back.  One
 *   that waits to be sent again is delivered too, and does not go again.
 *
 *   The same as a failed message is on the air after all, its owner's newer
 *   try, which its older one's failure crossed; it takes nothing back again
 *   once it arrives.  Nor does a receipt of one not known to be sent, which
 *   had no notification.
 *
 ****************************************************************************/

static void lt_second(FAR struct tp_s *t)
{
  tp_ok(t);
  t->dm    = t->sent.conversation;
  t->first = t->sent.message;
  ask_send(t, MC, NODE, false, "The second");
}

static void lt_third(FAR struct tp_s *t)
{
  tp_ok(t);
  t->second = t->sent.message;
  ask_send(t, MC, NODE, false, "The third");
}

static void lt_group(FAR struct tp_s *t)
{
  tp_ok(t);
  t->third = t->sent.message;
  ask_send(t, MC, CHANNEL, true, "To a channel");
}

static void lt_first(FAR struct tp_s *t)
{
  tp_ok(t);
  as(t, "ui");
  ask_send(t, MC, NODE, false, "The first");
}

static void lt_sent(FAR struct tp_s *t)
{
  tp_ok(t);
  t->channel = t->sent.conversation;
  t->k       = (int)t->sent.message;
  ask_report(t, MC, t->channel, (uint64_t)t->k, FAILED, NONE, "radio-busy");
}

static void lt_fail_first(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_report(t, MC, t->dm, t->first, FAILED, NONE, "no-answer");
}

static void lt_fail_second(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_report(t, MC, t->dm, t->second, FAILED, NONE, "no-answer");
}

static void lt_wait(FAR struct tp_s *t)
{
  tp_ok(t);
  tp_wait(t);
}

static void lt_in_time(FAR struct tp_s *t)
{
  assert_true(failed_up(t, t->dm));
  assert_true(failed_up(t, t->channel));
  t->backs = 0;
  ask_report(t, MC, t->dm, t->third, DELIVERED, ACKNOWLEDGED, "");
}

static void lt_late(FAR struct tp_s *t)
{
  assert_int_equal(t->backs, 0);
  ask_report(t, MC, t->dm, t->first, DELIVERED, ACKNOWLEDGED, "");
}

static void lt_not_yet(FAR struct tp_s *t)
{
  assert_true(failed_up(t, t->dm));     /* The second is failed */
  assert_int_equal(t->backs, 0);
  ask_report(t, MC, t->dm, t->second, DELIVERED, ACKNOWLEDGED, "");
}

static void lt_none_left(FAR struct tp_s *t)
{
  assert_false(failed_up(t, t->dm));
  assert_true(failed_up(t, t->channel));
  assert_int_equal(t->backs, 1);
  ask_read(t, t->dm);
}

static void lt_two_more(FAR struct tp_s *t)
{
  tp_ok(t);
  is_now(t, t->second, DELIVERED, "");
  assert_int_equal(msg_of(t, t->second)->receipt, ACKNOWLEDGED);
  ask_send(t, MC, NODE, false, "One more");
}

static void lt_more_second(FAR struct tp_s *t)
{
  tp_ok(t);
  t->first = t->sent.message;
  ask_send(t, MC, NODE, false, "And another");
}

static void lt_more_fail(FAR struct tp_s *t)
{
  tp_ok(t);
  t->second = t->sent.message;
  ask_report(t, MC, t->dm, t->first, FAILED, NONE, "no-answer");
}

static void lt_delete(FAR struct tp_s *t)
{
  assert_true(failed_up(t, t->dm));
  ask_delete(t, t->dm, t->first);
}

static void lt_late_again(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_true(failed_up(t, t->dm));
  ask_report(t, MC, t->dm, t->second, DELIVERED, ACKNOWLEDGED, "");
}

static void lt_back(FAR struct tp_s *t)
{
  assert_false(failed_up(t, t->dm));
  assert_true(failed_up(t, t->channel));
  ask_send(t, MC, NODE, false, "The last");
}

static void lt_last_fails(FAR struct tp_s *t)
{
  tp_ok(t);
  t->first = t->sent.message;
  ask_report(t, MC, t->dm, t->first, FAILED, NONE, "no-answer");
}

static void lt_waiting(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_state(t, MC, WAITING, "");
}

static void lt_again(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_again(t, t->dm, t->first);
}

static void lt_queued(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.status, QUEUED);
  ask_report(t, MC, t->dm, t->first, DELIVERED, ACKNOWLEDGED, "");
}

static void lt_ready(FAR struct tp_s *t)
{
  tp_ok(t);
  t->k = t->taken[0];
  ask_state(t, MC, READY, "");
}

static void lt_not_again(FAR struct tp_s *t)
{
  assert_int_equal(t->taken[0], t->k);
  ask_read(t, t->dm);
}

static void lt_one_goes(FAR struct tp_s *t)
{
  tp_ok(t);
  is_now(t, t->first, DELIVERED, "");
  assert_false(failed_up(t, t->dm));
  ask_send(t, MC, NODE, false, "One that arrives");
}

static void lt_arrives(FAR struct tp_s *t)
{
  t->backs = 0;
  ask_report(t, MC, t->dm, t->sent.message, DELIVERED, ACKNOWLEDGED, "");
}

static void lt_end(FAR struct tp_s *t)
{
  assert_int_equal(t->backs, 0);
  tp_next(t);
}

static void ls_second(FAR struct tp_s *t)
{
  tp_ok(t);
  t->dm    = t->sent.conversation;
  t->first = t->sent.message;
  ask_send(t, MC, NODE, false, "Another one");
}

static void ls_on_air(FAR struct tp_s *t)
{
  tp_ok(t);
  t->second = t->sent.message;
  tp_wait(t);
}

static void ls_first_time(FAR struct tp_s *t)
{
  t->backs = 0;
  ask_report(t, MC, t->dm, t->first, SENT, NONE, "");
}

static void ls_after_all(FAR struct tp_s *t)
{
  assert_true(failed_up(t, t->dm));
  assert_int_equal(t->backs, 0);
  ask_report(t, MC, t->dm, t->first, SENT, NONE, "");
}

static void ls_other_too(FAR struct tp_s *t)
{
  assert_true(failed_up(t, t->dm));     /* The second is failed */
  assert_int_equal(t->backs, 0);
  ask_report(t, MC, t->dm, t->second, SENT, NONE, "");
}

static void ls_arrives(FAR struct tp_s *t)
{
  assert_false(failed_up(t, t->dm));
  assert_int_equal(t->backs, 1);
  ask_report(t, MC, t->dm, t->first, DELIVERED, ACKNOWLEDGED, "");
}

static void ls_once(FAR struct tp_s *t)
{
  assert_int_equal(t->backs, 1);
  ask_send(t, MC, NODE, false, "Its mesh goes");
}

static void ls_goes(FAR struct tp_s *t)
{
  tp_ok(t);
  t->third = t->sent.message;
  assert_int_equal(pnut_messages_take_cancel(&t->mesh, t->take[0]), 0);
  tp_wait(t);
}

static void ls_read(FAR struct tp_s *t)
{
  t->backs = 0;
  ask_read(t, t->dm);
}

static void ls_late(FAR struct tp_s *t)
{
  tp_ok(t);
  is_now(t, t->second, SENT, "");
  is_now(t, t->third, UNCONFIRMED, "");
  ask_report(t, MC, t->dm, t->third, DELIVERED, ACKNOWLEDGED, "");
}

static void test_transports_late(void **state)
{
  static const tp_step_t steps[] =
  {
    on_one, on_take_one, lt_first, lt_second, lt_third, lt_group, lt_sent,
    lt_fail_first, lt_fail_second, lt_wait, lt_in_time, lt_wait, lt_late,
    lt_wait, lt_not_yet, lt_wait, lt_none_left, lt_two_more, lt_more_second,
    lt_more_fail, lt_fail_second, lt_wait, lt_delete, lt_late_again,
    lt_wait, lt_back, lt_last_fails, lt_waiting, lt_again, lt_queued,
    lt_ready, lt_wait, lt_not_again, lt_one_goes, lt_wait, lt_arrives,
    lt_wait, lt_end, NULL
  };

  static const tp_step_t sent[] =
  {
    on_one, on_take_one, lt_first, ls_second, ls_on_air, ls_first_time,
    lt_fail_first, lt_fail_second, lt_wait, ls_after_all, lt_wait,
    ls_other_too, lt_wait, ls_arrives, lt_wait, ls_once, ls_goes, ls_read,
    ls_late, lt_wait, lt_end, NULL
  };

  tp_run(*state, steps);
  tp_run(*state, sent);
}

/****************************************************************************
 * Name: test_transports_described
 *
 * Description:
 *   What a transport says of a peer nobody has written with yet: nothing is
 *   written for it, and its conversation is a group, titled and public from
 *   its first message on, in that message's one write, whoever writes it:
 *   the owner over a quiet transport, or one whose program is gone; or a
 *   delivery that does not say it.  The last said counts, and it is of that
 *   transport alone.  The kind counts though the sender does not say it, and
 *   with it the limit.  A conversation deleted and begun again is what it
 *   was.  What was said stays over the program's restart, and goes with the
 *   transport.
 *
 ****************************************************************************/

static void ask_describe(FAR struct tp_s *t, FAR const char *transport,
                         FAR const char *peer, bool group,
                         FAR const char *title, bool public)
{
  pnut_messages_describe_request_t in;

  memset(&in, 0, sizeof(in));
  strcpy(in.transport, transport);
  strcpy(in.peer, peer);
  strcpy(in.title, title);
  in.group  = group;
  in.public = public;
  assert_int_equal(pnut_messages_describe(&t->mesh, &in, 0, done, t), 0);
}

/* A conversation as Messages has it now */

static FAR const struct store_conv_s *talk(FAR struct tp_s *t,
                                           FAR const char *transport,
                                           FAR const char *peer)
{
  return store_find_peer(&t->messages.store, transport, peer);
}

static void talk_is(FAR struct tp_s *t, FAR const char *transport,
                    FAR const char *peer, bool group, FAR const char *title,
                    bool public)
{
  FAR const struct store_conv_s *conv = talk(t, transport, peer);

  assert_non_null(conv);
  assert_string_equal(conv->about.title, title);
  assert_int_equal(conv->about.group, group);
  assert_int_equal(conv->about.public, public);
  assert_false(conv->about.closed);
}

static void dk_channel(FAR struct tp_s *t)
{
  tp_ok(t);
  g_writes = 0;
  ask_describe(t, MC, CHANNEL, true, "#hiking", true);
}

static void dk_node(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_describe(t, MC, NODE, false, "Ada's node", false);
}

static void dk_once(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_describe(t, MC, "ch-renamed", true, "#before", true);
}

static void dk_renamed(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_describe(t, MC, "ch-renamed", true, "Family", false);
}

static void dk_came(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_describe(t, MC, "ch-came", true, "#weather", true);
}

static void dk_changed(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_describe(t, MC, "ch-changed", true, "#changed", true);
}

static void dk_later(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_describe(t, MC, "ch-later", true, "#later", true);
}

static void dk_silent(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_describe(t, MC, "ch-silent", true, "#silent", true);
}

static void dk_unsaid(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_describe(t, MC, "ch-unsaid", true, "#unsaid", true);
}

static void dk_nothing(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_describe(t, MC, "ch-unsaid", false, "", false);
}

static void dk_nobody(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_describe(t, MC, "", true, "#nobody", true);
}

static void dk_quiet(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_INVALID);
  assert_int_equal(t->messages.store.nconvs, 0);
  assert_int_equal(t->messages.nknown, 7);
  assert_int_equal(g_writes, 0);
  ask_state(t, MC, QUIET, "airplane");
}

static void dk_first(FAR struct tp_s *t)
{
  tp_ok(t);
  as(t, "ui");
  ask_send(t, MC, CHANNEL, true, "Anyone up there?");
}

static void dk_failed(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->sent.status, FAILED);
  assert_string_equal(t->sent.reason, "airplane");
  t->channel = t->sent.conversation;
  talk_is(t, MC, CHANNEL, true, "#hiking", true);
  assert_int_equal(g_writes, 1);
  assert_int_equal(t->messages.nknown, 6);      /* It has one now */
  tp_wait(t);
}

static void dk_noted(FAR struct tp_s *t)
{
  assert_true(failed_up(t, t->channel));
  assert_string_equal(posted(t, "failed-", t->channel)->title, "#hiking");
  ask_send(t, MC, NODE, false, "Are you there?");
}

static void dk_other(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MC, NODE, false, "Ada's node", false);
  ask_send(t, MT, CHANNEL, false, "Of the other's nothing was said");
}

static void dk_kind(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MT, CHANNEL, false, "", false);
  ask_send(t, MC, "ch-renamed", false, long_text(151));
}

static void dk_limit(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_INVALID, PNUT_MESSAGES_ERROR_CODE_TOO_LONG);
  assert_null(talk(t, MC, "ch-renamed"));
  ask_send(t, MC, "ch-renamed", false, long_text(150));
}

/* A text in a private group, of the name given */

static void deliver_group(FAR struct tp_s *t, FAR const char *peer,
                          FAR const char *title)
{
  pnut_messages_deliver_request_t in;

  memset(&in, 0, sizeof(in));
  strcpy(in.transport, MC);
  strcpy(in.peer, peer);
  strcpy(in.sender, NODE);
  strcpy(in.title, title);
  strcpy(in.text, "Rain by noon");
  strcpy(in.key, "k1");
  in.group = true;
  assert_int_equal(pnut_messages_deliver(&t->mesh, &in, 0, delivered_done,
                                         t), 0);
}

/* Its name is not said: as of a channel whose name was lost since */

static void dk_deliver(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MC, "ch-renamed", true, "Family", false);
  deliver_group(t, "ch-came", "");
}

/* And said, but not as before */

static void dk_deliver_too(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MC, "ch-came", true, "#weather", true);
  deliver_group(t, "ch-changed", "Forecasts");
}

static void dk_delivered(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MC, "ch-changed", true, "Forecasts", false);
  ask_send(t, MC, "ch-unsaid", false, "Taken back");
}

/* Renamed while its conversation is there: what was said before is not
 * taken for it again, neither for a text more nor as it is deleted
 */

static void dk_rename(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MC, "ch-unsaid", false, "", false);
  ask_describe(t, MC, CHANNEL, true, "Hikers", false);
}

static void dk_more(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MC, CHANNEL, true, "Hikers", false);
  ask_send(t, MC, CHANNEL, true, "Another one");
}

static void dk_delete(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MC, CHANNEL, true, "Hikers", false);
  ask_delete(t, t->channel, 0);
}

static void dk_again(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_null(talk(t, MC, CHANNEL));
  ask_send(t, MC, CHANNEL, true, "Once more");
}

static void dk_goes(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_true(t->sent.conversation != t->channel);
  talk_is(t, MC, CHANNEL, true, "Hikers", false);
  mesh_goes(t);
}

/* Its program gone */

static void dk_while_gone(FAR struct tp_s *t)
{
  ask_send(t, MC, "ch-silent", true, "Nobody carries it now");
}

static void dk_back(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MC, "ch-silent", true, "#silent", true);
  mesh_back(t);
}

/* Registered again, and nothing said again yet */

static void dk_since(FAR struct tp_s *t)
{
  tp_ok(t);
  as(t, "ui");
  ask_send(t, MC, "ch-later", true, "Before it says it again");
}

static void dk_last(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MC, "ch-later", true, "#later", true);
  ask_describe(t, MC, "ch-never", true, "#never", true);
}

static void dk_remove(FAR struct tp_s *t)
{
  /* What it says last still waits its turn as the transport goes */

  tp_ok(t);
  deliver_dm(t, "just before", "k2");
  ask_describe(t, MC, "ch-never", true, "#never, again", true);
  ask_describe(t, MC, CHANNEL, true, "Hikers still", false);
  ask_remove(t, MC);
}

static void dk_removed(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->messages.nknown, 0);
  assert_string_equal(talk(t, MC, CHANNEL)->about.title, "Hikers still");
  assert_true(talk(t, MC, CHANNEL)->about.closed);
  on_one(t);
}

static void dk_gone(FAR struct tp_s *t)
{
  tp_ok(t);
  as(t, "ui");
  ask_send(t, MC, "ch-never", true, "What was said went with it");
}

static void dk_end(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MC, "ch-never", true, "", false);
  tp_next(t);
}

/* After a restart: what is on flash, and no more */

static void dk_flash(FAR struct tp_s *t)
{
  assert_int_equal(t->messages.nknown, 0);
  assert_int_equal(t->messages.store.nconvs, 10);
  talk_is(t, MC, CHANNEL, true, "Hikers still", false);
  talk_is(t, MC, NODE, false, "Ada's node", false);
  talk_is(t, MC, "ch-renamed", true, "Family", false);
  talk_is(t, MC, "ch-came", true, "#weather", true);
  talk_is(t, MC, "ch-silent", true, "#silent", true);
  talk_is(t, MC, "ch-later", true, "#later", true);
  tp_next(t);
}

/* One deleted while it is still closed, the flash having failed as its
 * transport came back: it is begun again open
 */

static void dk_close(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_remove(t, MC);
}

static void dk_closed(FAR struct tp_s *t)
{
  tp_ok(t);
  g_fails = 1;
  on_one(t);
}

static void dk_not_open(FAR struct tp_s *t)
{
  tp_ok(t);
  as(t, "ui");
  assert_true(talk(t, MC, NODE)->about.closed);
  ask_delete(t, talk(t, MC, NODE)->id, 0);
}

static void dk_begun(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(g_fails, 0);
  assert_null(talk(t, MC, NODE));
  assert_true(talk(t, MC, CHANNEL)->about.closed);
  ask_send(t, MC, NODE, true, "Back again, but called a group");
}

static void dk_open(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MC, NODE, false, "Ada's node", false);
  tp_next(t);
}

/* While the store cannot be read: refused, and remembered all the same */

static void dk_unread(FAR struct tp_s *t)
{
  assert_true(t->messages.failed);
  on_one(t);
}

static void dk_broken(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_describe(t, MC, "ch-broken", true, "#broken", true);
}

static void dk_not_written(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_INTERNAL, PNUT_MESSAGES_ERROR_CODE_STORE);
  assert_int_equal(rmdir(t->unread), 0);
  tp_long(t);                     /* Until it is read again */
}

static void dk_read(FAR struct tp_s *t)
{
  assert_false(t->messages.failed);
  as(t, "ui");
  ask_send(t, MC, "ch-broken", true, "It reads again");
}

static void dk_read_end(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MC, "ch-broken", true, "#broken", true);
  tp_next(t);
}

static void test_transports_described(void **state)
{
  static const tp_step_t steps[] =
  {
    on_one, on_two, dk_channel, dk_node, dk_once, dk_renamed, dk_came,
    dk_changed, dk_later, dk_silent, dk_unsaid, dk_nothing, dk_nobody,
    dk_quiet, dk_first, dk_failed, dk_noted, dk_other, dk_kind, dk_limit,
    dk_deliver, dk_deliver_too, dk_delivered, dk_rename, dk_more,
    dk_delete, dk_again, dk_goes, dk_while_gone, dk_back, on_one, dk_since,
    dk_last, dk_remove, rm_answered, rm_answered, rm_answered, dk_removed,
    dk_gone, dk_end, NULL
  };

  static const tp_step_t after[] =
  {
    dk_flash, on_one, dk_close, dk_closed, dk_not_open, dk_begun, dk_open,
    NULL
  };

  static const tp_step_t unread[] =
  {
    dk_unread, dk_broken, dk_not_written, dk_read, dk_read_end, NULL
  };

  FAR struct tp_s *t = *state;

  tp_run(t, steps);
  tp_run(t, after);

  /* A directory where a segment's file would be */

  snprintf(t->unread, sizeof(t->unread), "%s/%016x-%08x.log", t->store, 99,
           1);
  assert_int_equal(mkdir(t->unread, 0700), 0);
  t->retry = 1000;
  tp_run(t, unread);
}

/****************************************************************************
 * Name: test_transports_forgotten
 *
 * Description:
 *   What is not remembered.  That a peer is a group by a Send's word alone
 *   goes with its conversation: the next Send says it anew.  One that a
 *   transport called public, though it has no title, stays public.  A
 *   conversation whose files could not be removed is still there, and
 *   takes no place among those remembered until it is gone.  What a
 *   transport said before it was removed does not come back with it, though
 *   it registers again before its removal is on flash.
 *
 ****************************************************************************/

static void fg_send(FAR struct tp_s *t)
{
  tp_ok(t);
  as(t, "ui");
  ask_send(t, MC, NODE, true, "Not a group at all");
}

static void fg_delete(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MC, NODE, true, "", false);
  ask_delete(t, t->sent.conversation, 0);
}

static void fg_again(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_null(talk(t, MC, NODE));
  assert_int_equal(t->messages.nknown, 0);
  ask_send(t, MC, NODE, false, "Now as it should be");
}

static void fg_public(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MC, NODE, false, "", false);
  ask_describe(t, MC, CHANNEL, true, "", true);
}

static void fg_public_send(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_send(t, MC, CHANNEL, true, "Anyone up there?");
}

/* A directory where its file is: that cannot be unlinked, by root either */

static void fg_stays(FAR struct tp_s *t)
{
  FAR const struct store_conv_s *conv = talk(t, MC, CHANNEL);

  tp_ok(t);
  talk_is(t, MC, CHANNEL, true, "", true);
  assert_int_equal(t->messages.nknown, 0);
  t->channel = conv->id;
  snprintf(t->unread, sizeof(t->unread), "%s/%016x-%08x.log", t->store,
           (unsigned)conv->id, (unsigned)conv->segs[0].number);
  assert_int_equal(unlink(t->unread), 0);
  assert_int_equal(mkdir(t->unread, 0700), 0);
  ask_delete(t, t->channel, 0);
}

static void fg_not_gone(FAR struct tp_s *t)
{
  tp_refused(t, PNUT_STATUS_INTERNAL, PNUT_MESSAGES_ERROR_CODE_STORE);
  assert_non_null(talk(t, MC, CHANNEL));
  assert_int_equal(t->messages.nknown, 0);
  assert_int_equal(rmdir(t->unread), 0);
  ask_delete(t, t->channel, 0);
}

static void fg_gone(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_null(talk(t, MC, CHANNEL));
  assert_int_equal(t->messages.nknown, 1);
  ask_send(t, MC, CHANNEL, false, "Once more");
}

static void fg_left(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MC, CHANNEL, true, "", true);
  ask_describe(t, MC, "ch-left", true, "#left", true);
}

static void fg_remove(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->messages.nknown, 1);
  rv_over(t);
}

static void fg_registered(FAR struct tp_s *t)
{
  tp_ok(t);
  sem_post(&g_let_go);
  as(t, "ui");
  ask_send(t, MC, "ch-left", true, "Nothing was said since");
}

static void fg_end(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MC, "ch-left", true, "", false);
  tp_next(t);
}

static void test_transports_forgotten(void **state)
{
  static const tp_step_t steps[] =
  {
    on_one, fg_send, fg_delete, fg_again, fg_public, fg_public_send,
    fg_stays, fg_not_gone, fg_gone, fg_left, fg_remove, rv_register,
    rv_refused, fg_registered, fg_end, NULL
  };

  tp_run(*state, steps);
}

/****************************************************************************
 * Name: test_transports_most
 *
 * Description:
 *   What is remembered of peers with no conversation is MESSAGES_KNOWN at
 *   most, all transports' together.  Past that, the transport that has the
 *   most loses the one it described longest ago, so that none can push out
 *   another's.  And what a transport said is not taken for the words of the
 *   one that gets its place.
 *
 ****************************************************************************/

static void ask_groups(FAR struct tp_s *t, FAR const char *name)
{
  pnut_messages_register_request_t in;

  memset(&in, 0, sizeof(in));
  in.has_transport        = true;
  in.transport.has_direct = true;
  in.transport.has_group  = true;
  strcpy(in.transport.name, name);
  strcpy(in.transport.label, "Groups");
  ask_register(t, &in);
}

static void on_groups(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_groups(t, MT);
}

/* Groups of a transport's, ch-0 and on, up to n of them */

static void mo_fill(FAR struct tp_s *t, FAR const char *transport, int n)
{
  char peer[16];

  tp_ok(t);
  if (t->k == n)
    {
      t->k = 0;
      tp_next(t);
      return;
    }

  snprintf(peer, sizeof(peer), "ch-%d", t->k++);
  t->step--;                      /* This step again, with the answer */
  ask_describe(t, transport, peer, true, transport, true);
}

static void mo_one(FAR struct tp_s *t)
{
  mo_fill(t, MC, 1);
}

static void mo_rest(FAR struct tp_s *t)
{
  mo_fill(t, MT, MESSAGES_KNOWN - 1);
}

/* Who has few of them gets room */

static void mo_few(FAR struct tp_s *t)
{
  assert_int_equal(t->messages.nknown, MESSAGES_KNOWN);
  ask_describe(t, MC, "ch-1", true, "#few", true);
}

/* The other's oldest now said again, which is its newest then */

static void mo_anew(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->messages.nknown, MESSAGES_KNOWN);
  ask_describe(t, MT, "ch-1", true, "#anew", true);
}

static void mo_more(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->messages.nknown, MESSAGES_KNOWN);
  ask_describe(t, MT, "ch-more", true, "#more", true);
}

static void mo_send(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->messages.nknown, MESSAGES_KNOWN);
  as(t, "ui");
  ask_send(t, MC, "ch-0", true, "1");
}

static void mo_send_few(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MC, "ch-0", true, MC, true);
  ask_send(t, MC, "ch-1", true, "2");
}

static void mo_send_lost(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MC, "ch-1", true, "#few", true);
  ask_send(t, MT, "ch-0", false, "3");
}

static void mo_send_anew(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MT, "ch-0", false, "", false);
  ask_send(t, MT, "ch-1", false, "4");
}

static void mo_send_lost_too(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MT, "ch-1", true, "#anew", true);
  ask_send(t, MT, "ch-2", false, "5");
}

static void mo_send_next(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MT, "ch-2", false, "", false);
  ask_send(t, MT, "ch-3", false, "6");
}

static void mo_send_more(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MT, "ch-3", true, MT, true);
  ask_send(t, MT, "ch-more", false, "7");
}

static void mo_end(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, MT, "ch-more", true, "#more", true);
  tp_next(t);
}

/* As many each: one more is at its own transport's cost */

static void mo_half(FAR struct tp_s *t)
{
  mo_fill(t, MC, MESSAGES_KNOWN / 2);
}

static void mo_half_too(FAR struct tp_s *t)
{
  mo_fill(t, MT, MESSAGES_KNOWN / 2);
}

static void mo_half_more(FAR struct tp_s *t)
{
  assert_int_equal(t->messages.nknown, MESSAGES_KNOWN);
  ask_describe(t, MT, "ch-more", true, "#more", true);
}

static void mo_half_end(FAR struct tp_s *t)
{
  int counts[2] =
  {
    0, 0
  };

  int i;

  tp_ok(t);
  assert_int_equal(t->messages.nknown, MESSAGES_KNOWN);
  for (i = 0; i < MESSAGES_KNOWN; i++)
    {
      counts[t->messages.known[i].transport]++;
    }

  assert_int_equal(counts[0], MESSAGES_KNOWN / 2);
  assert_int_equal(counts[1], MESSAGES_KNOWN / 2);
  tp_next(t);
}

/* A program that carries one, goes, and carries eight others: the last of
 * them is in the first one's place
 */

static void mo_t1(FAR struct tp_s *t)
{
  as(t, "many");
  ask_groups(t, "t1");
}

static void mo_t1_says(FAR struct tp_s *t)
{
  tp_ok(t);
  t->k = 2;
  ask_describe(t, "t1", CHANNEL, true, "#the first's", true);
}

static void mo_t1_goes(FAR struct tp_s *t)
{
  tp_ok(t);
  mesh_goes(t);
}

static void mo_others(FAR struct tp_s *t)
{
  char name[8];

  if (t->k > 2)
    {
      tp_ok(t);
    }

  if (t->k == 10)
    {
      tp_next(t);
      return;
    }

  snprintf(name, sizeof(name), "t%d", t->k++);
  t->step--;                      /* This step again, with the answer */
  ask_groups(t, name);
}

static void mo_t9(FAR struct tp_s *t)
{
  assert_string_equal(t->messages.transports[0].about.name, "t9");
  assert_int_equal(t->messages.nknown, 0);
  as(t, "ui");
  ask_send(t, "t9", CHANNEL, true, "7");
}

static void mo_t9_end(FAR struct tp_s *t)
{
  tp_ok(t);
  talk_is(t, "t9", CHANNEL, true, "", false);
  tp_next(t);
}

static void test_transports_most(void **state)
{
  static const tp_step_t steps[] =
  {
    on_one, on_groups, mo_one, mo_rest, mo_few, mo_anew, mo_more, mo_send,
    mo_send_few, mo_send_lost, mo_send_anew, mo_send_lost_too, mo_send_next,
    mo_send_more, mo_end, NULL
  };

  static const tp_step_t halves[] =
  {
    on_one, on_groups, mo_half, mo_half_too, mo_half_more, mo_half_end, NULL
  };

  static const tp_step_t places[] =
  {
    mo_t1, mo_t1_says, mo_t1_goes, mesh_back, mo_others, mo_t9, mo_t9_end,
    NULL
  };

  tp_run(*state, halves);         /* It writes nothing for the next */
  tp_run(*state, steps);
  tp_run(*state, places);
}

/****************************************************************************
 * Name: test_transports_callers
 *
 * Description:
 *   Who may do what, by the caller's program and the table's permissions.
 *   A program with none is refused everything but the transports.  A
 *   transport's program reads, marks, deletes and sends in its own
 *   conversations, and finds no other's.  messages.read reads all, and
 *   changes nothing; messages.send.sms sends SMS, and over nothing else.
 *   A shell's command may do what the system UI may.
 *
 ****************************************************************************/

/* One question of cl_cases(), and what it is answered */

enum cl_ask_e
{
  CL_LIST,
  CL_READ,
  CL_MARK,
  CL_DELETE,
  CL_SEND,
  CL_AGAIN
};

struct cl_case_s
{
  FAR const char *caller;         /* NULL: a shell */
  int ask;
  bool sms;                       /* About SMS's conversation, or the
                                   * mesh's */
  int status;
  int count;                      /* CL_LIST's conversations */
};

static void cl_sms(FAR struct tp_s *t)
{
  tp_ok(t);
  as(t, "telephony");
  ask_plain(t, "sms");
}

static void cl_dm(FAR struct tp_s *t)
{
  tp_ok(t);
  deliver_dm(t, "a node's", "n1");
}

static void cl_text(FAR struct tp_s *t)
{
  pnut_messages_deliver_request_t in;

  tp_ok(t);
  t->dm = t->delivered.conversation;
  memset(&in, 0, sizeof(in));
  strcpy(in.transport, "sms");
  strcpy(in.peer, "+10005550101");
  strcpy(in.text, "an SMS");
  strcpy(in.key, "s1");
  assert_int_equal(pnut_messages_deliver(&t->mesh, &in, 0, delivered_done,
                                         t), 0);
}

static void cl_failed_dm(FAR struct tp_s *t)
{
  tp_ok(t);
  t->sms = t->delivered.conversation;
  ask_state(t, MC, QUIET, "off");
}

static void cl_failed_sms(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_state(t, "sms", QUIET, "off");
}

static void cl_send_dm(FAR struct tp_s *t)
{
  tp_ok(t);
  as(t, "ui");
  ask_send(t, MC, NODE, false, "fails");
}

static void cl_send_sms(FAR struct tp_s *t)
{
  tp_ok(t);
  t->first = t->sent.message;
  ask_send(t, "sms", "+10005550101", false, "fails");
}

static void cl_cases(FAR struct tp_s *t)
{
  static const struct cl_case_s cases[] =
  {
    { "org.example.nothing", CL_LIST, false, PNUT_STATUS_DENIED, 0 },
    { "org.example.nothing", CL_READ, true, PNUT_STATUS_DENIED, 0 },
    { "org.example.nothing", CL_MARK, true, PNUT_STATUS_DENIED, 0 },
    { "org.example.nothing", CL_SEND, true, PNUT_STATUS_DENIED, 0 },
    { "org.example.nothing", CL_SEND, false, PNUT_STATUS_DENIED, 0 },
    { MC, CL_READ, false, PNUT_STATUS_DENIED, 0 },
    { MC, CL_SEND, false, PNUT_STATUS_DENIED, 0 },
    { "org.example.chat", CL_LIST, false, PNUT_STATUS_DENIED, 0 },
    { "mesh", CL_LIST, false, PNUT_STATUS_OK, 1 },
    { "mesh", CL_READ, false, PNUT_STATUS_OK, 0 },
    { "mesh", CL_READ, true, PNUT_STATUS_NOTFOUND, 0 },
    { "mesh", CL_MARK, false, PNUT_STATUS_OK, 0 },
    { "mesh", CL_MARK, true, PNUT_STATUS_NOTFOUND, 0 },
    { "mesh", CL_DELETE, true, PNUT_STATUS_NOTFOUND, 0 },
    { "mesh", CL_AGAIN, true, PNUT_STATUS_NOTFOUND, 0 },
    { "mesh", CL_AGAIN, false, PNUT_STATUS_OK, 0 },
    { "mesh", CL_SEND, false, PNUT_STATUS_OK, 0 },
    { "mesh", CL_SEND, true, PNUT_STATUS_DENIED, 0 },
    { "telephony", CL_LIST, false, PNUT_STATUS_OK, 1 },
    { "telephony", CL_READ, false, PNUT_STATUS_NOTFOUND, 0 },
    { "org.example.reader", CL_LIST, false, PNUT_STATUS_OK, 2 },
    { "org.example.reader", CL_READ, true, PNUT_STATUS_OK, 0 },
    { "org.example.reader", CL_READ, false, PNUT_STATUS_OK, 0 },
    { "org.example.reader", CL_MARK, true, PNUT_STATUS_DENIED, 0 },
    { "org.example.reader", CL_DELETE, true, PNUT_STATUS_DENIED, 0 },
    { "org.example.reader", CL_AGAIN, true, PNUT_STATUS_DENIED, 0 },
    { "org.example.reader", CL_SEND, true, PNUT_STATUS_DENIED, 0 },
    { "org.example.sender", CL_SEND, true, PNUT_STATUS_OK, 0 },
    { "org.example.sender", CL_SEND, false, PNUT_STATUS_DENIED, 0 },
    { "org.example.sender", CL_READ, true, PNUT_STATUS_DENIED, 0 },
    { "org.example.sender", CL_LIST, true, PNUT_STATUS_DENIED, 0 },
    { "org.pnut.messages", CL_LIST, false, PNUT_STATUS_OK, 2 },
    { "ui", CL_MARK, true, PNUT_STATUS_OK, 0 },
    { "ui", CL_SEND, false, PNUT_STATUS_OK, 0 },
    { NULL, CL_LIST, false, PNUT_STATUS_OK, 2 },
    { NULL, CL_SEND, true, PNUT_STATUS_OK, 0 },
    { "mesh", CL_DELETE, false, PNUT_STATUS_OK, 0 },
  };

  const int ncases = (int)(sizeof(cases) / sizeof(cases[0]));
  FAR const struct cl_case_s *c;

  if (t->k == 0)
    {
      t->second = t->sent.message;
    }
  else
    {
      c = &cases[t->k - 1];
      if (t->status != c->status || (c->ask == CL_LIST &&
          t->convs.conversations_count != c->count))
        {
          fail_msg("case %d, %s: status %d, %d conversations", t->k - 1,
                   c->caller, t->status, t->convs.conversations_count);
        }

      if (c->status == PNUT_STATUS_DENIED)
        {
          assert_int_equal(t->code, PNUT_MESSAGES_ERROR_CODE_DENIED);
        }
    }

  if (t->k == ncases)
    {
      tp_next(t);
      return;
    }

  c = &cases[t->k++];
  t->step--;                      /* This step again, with the answer */
  as(t, c->caller != NULL ? c->caller : "");
  t->shell = c->caller == NULL;
  switch (c->ask)
    {
      case CL_LIST:
        ask_list(t);
        break;

      case CL_READ:
        ask_read(t, c->sms ? t->sms : t->dm);
        break;

      case CL_MARK:
        ask_mark(t, c->sms ? t->sms : t->dm);
        break;

      case CL_DELETE:
        ask_delete(t, c->sms ? t->sms : t->dm, 0);
        break;

      case CL_SEND:
        ask_send(t, c->sms ? "sms" : MC, c->sms ? "+10005550101" : NODE,
                 false, "by the caller");
        break;

      default:
        ask_again(t, c->sms ? t->sms : t->dm, c->sms ? t->second :
                  t->first);
        break;
    }
}

static void cl_chat(FAR struct tp_s *t)
{
  as(t, "org.example.chat");      /* An app's own, named by its id */
  ask_plain(t, "org.example.chat");
}

static void cl_chat_send(FAR struct tp_s *t)
{
  tp_ok(t);
  ask_send(t, "org.example.chat", "ada@example.org", false, "hello");
}

static void cl_chat_list(FAR struct tp_s *t)
{
  tp_ok(t);
  t->channel = t->sent.conversation;
  ask_list(t);
}

static void cl_end(FAR struct tp_s *t)
{
  tp_ok(t);
  assert_int_equal(t->convs.conversations_count, 1);
  assert_int_equal(t->convs.conversations[0].id, t->channel);
  tp_next(t);
}

static void test_transports_callers(void **state)
{
  static const tp_step_t steps[] =
  {
    on_one, cl_sms, cl_dm, cl_text, cl_failed_dm, cl_failed_sms, cl_send_dm,
    cl_send_sms, cl_cases, cl_chat, cl_chat_send, cl_chat_list, cl_end, NULL
  };

  tp_run(*state, steps);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_transports_register, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_transports_mesh, setup, teardown),
    cmocka_unit_test_setup_teardown(test_transports_limit, setup, teardown),
    cmocka_unit_test_setup_teardown(test_transports_clean, setup, teardown),
    cmocka_unit_test_setup_teardown(test_transports_quiet, setup, teardown),
    cmocka_unit_test_setup_teardown(test_transports_between, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_transports_gone, setup, teardown),
    cmocka_unit_test_setup_teardown(test_transports_removed, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_transports_removing, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_transports_stray, setup, teardown),
    cmocka_unit_test_setup_teardown(test_transports_room, setup, teardown),
    cmocka_unit_test_setup_teardown(test_transports_late, setup, teardown),
    cmocka_unit_test_setup_teardown(test_transports_described, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_transports_forgotten, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_transports_most, setup, teardown),
    cmocka_unit_test_setup_teardown(test_transports_callers, setup,
                                    teardown),
  };

  return cmocka_run_group_tests_name("transports", tests, NULL, NULL);
}
