/****************************************************************************
 * pnut-os/tests/unit/test_mesh.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The mesh layer's module (RFC 0039): it makes the folder of its files at
 * its start, and is ready and serves both its interfaces whether it could
 * or not.
 *
 * Then the layer whole, with the real Messages and files, and providers of
 * the test's own that do as each test says: a provider's life, what changes
 * under a running mesh, the owner's keys and channels, the nodes, and
 * everything it needs coming late, going, and coming again.  Settings,
 * Service states, Contacts and Radio's topic are the test's too.
 *
 * The loop runs only while the test waits for it (mesh_turns.h).  Every id,
 * key, name and text here is made up.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

/* memmem() */

#ifndef _GNU_SOURCE
#  define _GNU_SOURCE
#endif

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
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#include <cmocka.h>

#include <pnut/client.h>
#include <pnut/file.h>
#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/msg.h>
#include <pnut/node.h>
#include <pnut/timer.h>
#include <pnut/worker.h>

#include "pnut/contacts.pnut.h"
#include "pnut/contacts.topics.h"
#include "pnut/radio.pnut.h"
#include "pnut/radio.topics.h"
#include "pnut/services.pnut.h"
#include "pnut/settings.pnut.h"
#include "pnut/settings.topics.h"

#include "mc.h"
#include "mesh.h"
#include "mesh_turns.h"
#include "messages.h"

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct lay_s
{
  FAR struct pnut_loop_s *loop;
  struct mesh_s mesh;
  struct pnut_module_s module;
  struct pnut_mesh_client_s client;
  struct pnut_mesh_provider_client_s provider;
  char rundir[64];
  char dir[80];                   /* The mesh's files */
  bool ready;
  int status;                     /* The answers' */
  int provider_status;
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void lay_answered(FAR struct lay_s *t)
{
  if (t->status >= 0 && t->provider_status >= 0)
    {
      t->ready = t->mesh.module.ready;
      pnut_loop_stop(t->loop, 0);
    }
}

static void lay_my_node(FAR struct pnut_mesh_client_s *client, int status,
                        FAR const pnut_mesh_my_node_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct lay_s *t = arg;

  t->status = status;
  lay_answered(t);
}

static void lay_attach(FAR struct pnut_mesh_provider_client_s *client,
                       int status, FAR const pnut_mesh_provider_start_t *out,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct lay_s *t = arg;

  t->provider_status = status;
  lay_answered(t);
}

static void lay_connected(FAR struct pnut_mesh_client_s *client,
                          bool connected, FAR void *arg)
{
  static const pnut_mesh_my_node_request_t in;

  if (connected)
    {
      assert_int_equal(pnut_mesh_my_node(client, &in, 2000, lay_my_node,
                                         arg), 0);
    }
}

static void lay_provider(FAR struct pnut_mesh_provider_client_s *client,
                         bool connected, FAR void *arg)
{
  static const pnut_mesh_provider_attach_request_t in;

  if (connected)
    {
      assert_int_equal(pnut_mesh_provider_attach(client, &in, 2000,
                                                 lay_attach, arg), 0);
    }
}

static int lay_start(FAR struct pnut_module_s *module,
                     FAR struct pnut_loop_s *loop)
{
  FAR struct lay_s *t = (FAR struct lay_s *)
    ((FAR char *)module - offsetof(struct lay_s, module));

  assert_int_equal(pnut_mesh_connect(loop, MESH_SERVICE, lay_connected, t,
                                     &t->client), 0);
  assert_int_equal(pnut_mesh_provider_connect(loop, MESH_PROVIDER,
                                              lay_provider, t,
                                              &t->provider), 0);
  pnut_module_ready(module);
  return 0;
}

static void lay_stop(FAR struct pnut_module_s *module,
                     FAR struct pnut_loop_s *loop)
{
  FAR struct lay_s *t = (FAR struct lay_s *)
    ((FAR char *)module - offsetof(struct lay_s, module));

  pnut_mesh_disconnect(&t->client);
  pnut_mesh_provider_disconnect(&t->provider);
}

static void lay_timeout(FAR struct pnut_loop_s *loop,
                        FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct lay_s *t = arg;

  print_error("No answer: %d, %d\n", t->status, t->provider_status);
  pnut_loop_stop(loop, -ETIMEDOUT);
}

/* Run the module, its files in t->dir, until both interfaces have answered
 * a call
 */

static void lay_run(FAR struct lay_s *t)
{
  struct pnut_loop_config_s config;
  struct mesh_config_s mconfig;

  t->ready           = false;
  t->status          = -1;
  t->provider_status = -1;

  pnut_loop_defaults(&config);
  config.rundir = t->rundir;
  assert_int_equal(pnut_loop_create(&config, &t->loop), 0);

  memset(&mconfig, 0, sizeof(mconfig));
  mconfig.dir   = t->dir;
  mconfig.nodes = 16;
  mesh_init(&t->mesh, &mconfig);
  assert_int_equal(pnut_module_add(t->loop, &t->mesh.module), 0);

  memset(&t->module, 0, sizeof(t->module));
  t->module.name  = "test";
  t->module.start = lay_start;
  t->module.stop  = lay_stop;
  assert_int_equal(pnut_module_add(t->loop, &t->module), 0);

  pnut_timer_start(t->loop, 5000, 0, lay_timeout, t, NULL);
  assert_int_equal(pnut_loop_run(t->loop), 0);
  pnut_loop_destroy(t->loop);
  mesh_deinit(&t->mesh);

  assert_true(t->ready);
  assert_true(t->status >= 0);
  assert_true(t->provider_status >= 0);
}

static int lay_setup(void **state)
{
  FAR struct lay_s *t = calloc(1, sizeof(*t));

  assert_non_null(t);
  strcpy(t->rundir, "/tmp/pnut-mesh-XXXXXX");
  assert_non_null(mkdtemp(t->rundir));
  snprintf(t->dir, sizeof(t->dir), "%s/files", t->rundir);
  *state = t;
  return 0;
}

static int lay_teardown(void **state)
{
  FAR struct lay_s *t = *state;

  turns_clean(t->rundir);
  free(t);
  return 0;
}

/****************************************************************************
 * Name: test_mesh_folder
 *
 * Description:
 *   The folder of the mesh's files is made at the first start, for the
 *   owner alone, and is there for the first key, which nobody else makes it
 *   for (pnut/keyfile.h).  The next start leaves what is in it.
 *
 ****************************************************************************/

static void test_mesh_folder(void **state)
{
  FAR struct lay_s *t = *state;
  struct stat st;
  char path[96];
  FAR FILE *file;

  lay_run(t);
  assert_int_equal(stat(t->dir, &st), 0);
  assert_true(S_ISDIR(st.st_mode));
  assert_int_equal(st.st_mode & 0777, 0700);

  snprintf(path, sizeof(path), "%s/keys", t->dir);
  file = fopen(path, "w");
  assert_non_null(file);
  fputs("made up", file);
  fclose(file);

  lay_run(t);
  assert_int_equal(stat(path, &st), 0);
  assert_int_equal(st.st_size, 7);
}

/****************************************************************************
 * Name: test_mesh_no_folder
 *
 * Description:
 *   A folder that cannot be made, a file being in its place: the layer runs
 *   without its files, since a program that is never ready keeps the
 *   firmware on trial from being confirmed (RFC 0013).
 *
 ****************************************************************************/

static void test_mesh_no_folder(void **state)
{
  FAR struct lay_s *t = *state;
  FAR FILE *file;

  file = fopen(t->dir, "w");
  assert_non_null(file);
  fclose(file);
  strcat(t->dir, "/below");
  lay_run(t);
  *strrchr(t->dir, '/') = '\0';
}

/****************************************************************************
 * The layer whole: what the tests below share
 ****************************************************************************/

#define MC          PNUT_NODE_MESHCORE
#define MT          "org.pnut.mesh.mt"
#define MC_DIGITS   "dd21daf1"
#define MT_DIGITS   "26be8362"

/* Two ids whose files have the same name */

#define TWIN_A      "org.example.mesh60112"
#define TWIN_B      "org.example.mesh103803"

#define TAIL        "23456789abcdef0123456789abcdef" \
                    "fedcba9876543210fedcba9876543210"
#define ADA         "0a" TAIL
#define BOB         "0b" TAIL
#define EVE         "0e" TAIL
#define OWN         "7f" TAIL     /* The owner's, and the one after it */
#define OWN_NEW     "c4" TAIL

#define READY       PNUT_MESSAGES_TRANSPORT_STATE_READY
#define WAITING     PNUT_MESSAGES_TRANSPORT_STATE_WAITING
#define QUIET       PNUT_MESSAGES_TRANSPORT_STATE_QUIET

#define QUEUED      PNUT_MESSAGES_MESSAGE_STATUS_QUEUED
#define SENDING     PNUT_MESSAGES_MESSAGE_STATUS_SENDING
#define SENT        PNUT_MESSAGES_MESSAGE_STATUS_SENT
#define DELIVERED   PNUT_MESSAGES_MESSAGE_STATUS_DELIVERED
#define FAILED      PNUT_MESSAGES_MESSAGE_STATUS_FAILED
#define UNCONFIRMED PNUT_MESSAGES_MESSAGE_STATUS_UNCONFIRMED

/* What a provider reports, and why; what it is refused with */

#define DONE        PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_DONE
#define ON_AIR      PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_SENT
#define ARRIVED     PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_DELIVERED
#define NOT_DONE    PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_FAILED
#define WHY(name)   PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_##name
#define NO(name)    PNUT_MESH_PROVIDER_ERROR_CODE_##name

/* The topic's states, and MyNode's */

#define IS(name)    PNUT_MESH_INFO_STATE_##name
#define HAS(name)   PNUT_MESH_MY_NODE_IDENTITY_##name

/* The waits, in ms: short enough for a test */

#define TOPIC       30
#define RETRY       40
#define SOON        60
#define SETTLE      20

#define RESTARTS    8

/* Wait until something is so, the loop running meanwhile */

#define UNTIL(b, so)  TURNS_UNTIL(&(b)->turns, so, (b)->said)

/* What the providers were ordered, and who made an order was told, since
 * the last look
 */

#define SAID(b, text) \
  do \
    { \
      UNTIL(b, strlen((b)->said) >= strlen(text)); \
      assert_string_equal((b)->said, text); \
      (b)->said[0] = '\0'; \
    } \
  while (0)

struct bench_s;

struct side_s                     /* A provider's connection */
{
  FAR struct bench_s *b;
  struct pnut_mesh_provider_client_s client;
  bool open;
  bool up;
  char name[3];                   /* "mc", "mt" */
  int answers;                    /* Of all calls but Orders */
  int status;                     /* The last one's */
  uint32_t code;
  pnut_mesh_provider_start_t start;
  pnut_mesh_provider_known_channels_t channels;
  pnut_mesh_provider_known_nodes_t nodes;
  uint16_t stream;                /* Orders */
  bool ordered;                   /* ... are open */
};

struct bench_s
{
  struct turns_s turns;
  FAR struct pnut_loop_s *loop;   /* Theirs */
  char dir[64];
  char files[80];                 /* The layer's files */
  char store[80];                 /* Messages' */
  char said[4096];
  sem_t hold;                     /* The worker waits for it */
  int held;

  /* The layer, and those stopped: a worker may have their work */

  FAR struct mesh_s *mesh;
  FAR struct mesh_s *gone[RESTARTS];
  int ngone;
  struct mesh_config_s config;

  /* The real Messages, and another program that uses it */

  FAR struct messages_s *messages;
  FAR struct messages_s *over[RESTARTS];
  int nover;
  struct pnut_messages_client_s ui;
  bool ui_open;
  int answers;
  int status;
  uint64_t message;
  uint64_t conversation;

  /* Settings */

  struct pnut_settings_server_s settings;
  bool settings_open;
  FAR struct pnut_publisher_s *change;
  uint32_t version;
  char choice[65];                /* radio.lora.app; "" while Radio has not
                                   * told Settings of its settings */
  char region[9];                 /* radio.region */
  char secret[65];                /* mesh.keys */
  bool unkept;                    /* A new one cannot be written */
  bool mute;                      /* radio's settings are not answered */
  int gets;

  /* Service states */

  struct pnut_services_server_s services;
  bool services_open;
  FAR const char *caller;         /* The program that calls, */
  bool forbidden;                 /* without the permission */

  /* Contacts: those with a node, by the mesh */

  struct pnut_contacts_server_s contacts;
  bool contacts_open;
  FAR struct pnut_publisher_s *contacts_change;
  uint32_t contacts_moved;
  FAR const char *ids[4];

  /* Radio's topic, and the topic mesh */

  FAR struct pnut_publisher_s *radio;
  struct pnut_radio_server_s lora;    /* Where the real provider runs */
  struct pnut_stream_s heard;
  struct pnut_mesh_info_reader_s reader;
  pnut_mesh_info_t info;
  int infos;
  uint64_t info_ms;
  uint64_t closest;               /* Two messages on it, in ms */

  int64_t told;                   /* When a provider last told the mesh of
                                   * the owner's node */
  struct side_s a;
  struct side_s c;
};

/* The layer's clock goes ahead of the test's by so much */

static uint64_t g_ahead;

static uint64_t bench_now(void)
{
  return turns_now() + g_ahead;
}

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
 * Name: settings_*, choose, confirm
 *
 * Description:
 *   Settings, as far as the layer uses it; the owner chooses a program for
 *   the LoRa radio, or confirms a region.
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

  assert_string_equal(in->owner, "radio");
  b->gets++;
  if (b->mute)
    {
      return;
    }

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

  assert_string_equal(in->owner, "mesh");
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

  if (b->unkept)
    {
      pnut_settings_fail(server, req, PNUT_STATUS_INTERNAL, 0,
                         "not written");
      return;
    }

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

static void settings_goes(FAR struct bench_s *b)
{
  pnut_settings_close(&b->settings);
  b->settings_open = false;
}

static void settings_say(FAR struct bench_s *b, FAR const char *owner,
                         FAR const char *key)
{
  pnut_settings_change_t msg;

  memset(&msg, 0, sizeof(msg));
  strcpy(msg.owner, owner);
  strcpy(msg.key, key);
  msg.version = ++b->version;
  assert_int_equal(pnut_settings_change_publish(b->change, &msg), 0);
}

static void choose(FAR struct bench_s *b, FAR const char *program)
{
  strcpy(b->choice, program);
  settings_say(b, "radio", "lora.app");
}

static void confirm(FAR struct bench_s *b, FAR const char *region)
{
  strcpy(b->region, region);
  settings_say(b, "radio", "region");
}

/* Radio's topic: a region's plan, or none; airplane mode; who has it */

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

/* Radio without a radio: there is none, or it is only starting */

static void radio_says_nothing(FAR struct bench_s *b)
{
  static const pnut_radio_info_t msg;

  assert_int_equal(pnut_radio_info_publish(b->radio, &msg), 0);
}

/****************************************************************************
 * Name: services_*, contacts_*
 *
 * Description:
 *   Service states, which takes whoever calls for the program that the test
 *   says; and Contacts, with a node on MeshCore for each of b->ids.
 *
 ****************************************************************************/

static void states_who(FAR struct pnut_services_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_services_who_request_t *in,
                       FAR void *arg)
{
  FAR struct bench_s *b = arg;
  pnut_services_who_reply_t out;

  assert_string_equal(in->permission, "mesh.provider");
  memset(&out, 0, sizeof(out));
  strcpy(out.name, b->caller);
  out.permitted = !b->forbidden;
  pnut_services_who_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_services_handlers_s g_services =
{
  .who = states_who
};

static void services_comes(FAR struct bench_s *b)
{
  assert_int_equal(pnut_services_serve(b->loop, "services", 4, &g_services,
                                       b, &b->services), 0);
  b->services_open = true;
}

static void people_list(FAR struct pnut_contacts_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_contacts_list_request_t *in,
                        FAR void *arg)
{
  FAR struct bench_s *b = arg;
  pnut_contacts_page_t out;
  uint32_t i;

  memset(&out, 0, sizeof(out));
  for (i = 0; i < 4; i++)
    {
      if (b->ids[i] != NULL)
        {
          out.rows[out.rows_count++].id = i + 1;
        }
    }

  pnut_contacts_list_reply(server, req, PNUT_STATUS_OK, &out);
}

static void people_get(FAR struct pnut_contacts_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_contacts_get_request_t *in,
                       FAR void *arg)
{
  FAR struct bench_s *b = arg;
  pnut_contacts_contact_t out;

  memset(&out, 0, sizeof(out));
  out.id          = in->id;
  out.nodes_count = 1;
  strcpy(out.nodes[0].mesh, MC);
  strcpy(out.nodes[0].id, b->ids[in->id - 1]);
  pnut_contacts_get_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_contacts_handlers_s g_contacts =
{
  .list = people_list,
  .get  = people_get
};

static void contacts_comes(FAR struct bench_s *b)
{
  assert_int_equal(pnut_contacts_serve(b->loop, "contacts", 4, &g_contacts,
                                       b, &b->contacts), 0);
  b->contacts_open = true;
}

static void contacts_goes(FAR struct bench_s *b)
{
  pnut_contacts_close(&b->contacts);
  b->contacts_open = false;
}

static void contacts_say(FAR struct bench_s *b, FAR const char *one,
                         FAR const char *two)
{
  pnut_contacts_change_t msg;

  b->ids[0] = one;
  b->ids[1] = two;
  memset(&msg, 0, sizeof(msg));
  msg.contacts = ++b->contacts_moved;
  assert_int_equal(pnut_contacts_change_publish(b->contacts_change, &msg),
                   0);
}

/****************************************************************************
 * Name: real_comes, real_goes, ui_*, is, why, shown
 *
 * Description:
 *   The real Messages, in the loop the layer runs in, stopped and started
 *   again on the same files as when its program starts again; what another
 *   program sends with it; and what it has of it (test_mesh_carry.c).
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
  config.later  = 200;
  messages_init(m, &config);
  m->module.loop  = b->loop;
  m->module.level = PNUT_LOG_WARNING;
  assert_int_equal(m->module.start(&m->module, b->loop), 0);
  b->messages = m;
}

static void real_goes(FAR struct bench_s *b)
{
  assert_true(b->nover < RESTARTS);
  b->messages->module.stop(&b->messages->module, b->loop);
  b->over[b->nover++] = b->messages;
  b->messages = NULL;
}

static void ui_sent(FAR struct pnut_messages_client_s *client, int status,
                    FAR const pnut_messages_sent_t *out,
                    FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct bench_s *b = arg;

  b->status = status;
  b->answers++;
  if (out != NULL)
    {
      b->message      = out->message;
      b->conversation = out->conversation;
    }
}

static uint64_t ui_send(FAR struct bench_s *b, FAR const char *mesh,
                        FAR const char *peer, bool group,
                        FAR const char *text)
{
  pnut_messages_send_request_t in;
  int before = b->answers;

  memset(&in, 0, sizeof(in));
  strcpy(in.transport, mesh);
  strcpy(in.peer, peer);
  strcpy(in.text, text);
  in.group = group;
  UNTIL(b, pnut_client_connected(b->ui.client));
  assert_int_equal(pnut_messages_send(&b->ui, &in, 0, ui_sent, b), 0);
  UNTIL(b, b->answers > before);
  assert_int_equal(b->status, PNUT_STATUS_OK);
  return b->message;
}

/* A message as Messages has it now: its status, -1 for none; its reason */

static int is(FAR struct bench_s *b, uint64_t id)
{
  FAR struct store_msg_s *msg;
  uint32_t i;

  for (i = 0; b->messages != NULL && i < b->messages->store.nconvs; i++)
    {
      msg = store_msg(&b->messages->store.convs[i], id);
      if (msg != NULL && !(msg->flags & STORE_DELETED))
        {
          return msg->status;
        }
    }

  return -1;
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

/* A transport as Messages has it, or NULL; and how it shows it now */

static FAR const pnut_messages_transport_t *
transport(FAR struct bench_s *b, FAR const char *mesh)
{
  int i;

  for (i = 0; b->messages != NULL && i < MESSAGES_TRANSPORTS; i++)
    {
      if (b->messages->transports[i].used &&
          strcmp(b->messages->transports[i].about.name, mesh) == 0)
        {
          return &b->messages->transports[i].about;
        }
    }

  return NULL;
}

static int shown(FAR struct bench_s *b, FAR const char *mesh)
{
  int i;

  for (i = 0; b->messages != NULL && i < MESSAGES_TRANSPORTS; i++)
    {
      if (b->messages->transports[i].used &&
          strcmp(b->messages->transports[i].about.name, mesh) == 0)
        {
          return b->messages->transports[i].about.state == READY &&
                 !b->messages->transports[i].stream.open ? WAITING :
                 (int)b->messages->transports[i].about.state;
        }
    }

  return -1;
}

static bool quiet(FAR struct bench_s *b, FAR const char *mesh,
                  FAR const char *reason)
{
  FAR const pnut_messages_transport_t *t = transport(b, mesh);

  return t != NULL && t->state == QUIET && strcmp(t->reason, reason) == 0;
}

/****************************************************************************
 * Name: side_*
 *
 * Description:
 *   A provider's calls, each answered before it returns: zero, or the
 *   error's code, or -1 for an error without one.
 *
 ****************************************************************************/

static void side_state(FAR struct pnut_mesh_provider_client_s *client,
                       bool connected, FAR void *arg)
{
  FAR struct side_s *p = arg;

  p->up = connected;
}

static void side_connect(FAR struct side_s *p)
{
  assert_false(p->open);
  memset(&p->client, 0, sizeof(p->client));
  p->open    = true;
  p->up      = false;
  p->ordered = false;
  assert_int_equal(pnut_mesh_provider_connect(p->b->loop, MESH_PROVIDER,
                                              side_state, p, &p->client), 0);
  UNTIL(p->b, p->up);
}

/* Its program is killed: the connection closes */

static void side_leave(FAR struct side_s *p)
{
  pnut_mesh_provider_disconnect(&p->client);
  p->open    = false;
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

  memset(&p->start, 0, sizeof(p->start));
  if (out != NULL)
    {
      p->start = *out;
    }

  side_got(p, status, err);
}

/* What it is: with a limit for a channel's text, and room for so many */

static pnut_mesh_provider_attach_request_t what_it_is(FAR const char *id)
{
  pnut_mesh_provider_attach_request_t in;

  memset(&in, 0, sizeof(in));
  strcpy(in.id, id);
  strcpy(in.network, strcmp(id, MT) == 0 ? "Meshtastic" : "MeshCore");
  strcpy(in.tag, strcmp(id, MT) == 0 ? "MT" : "MC");
  in.has_direct     = true;
  in.direct.max     = 160;
  in.direct.receipt = PNUT_MESH_PROVIDER_TEXTS_RECEIPT_ACKNOWLEDGED;
  in.has_group      = true;
  in.group.max      = 150;
  in.channels       = 32;
  in.texts          = 4;
  return in;
}

static int side_attach_as(FAR struct side_s *p,
                          FAR const pnut_mesh_provider_attach_request_t *in)
{
  int before = p->answers;

  p->b->caller = in->id;
  strcpy(p->name, strcmp(in->id, MT) == 0 ? "mt" : "mc");
  assert_int_equal(pnut_mesh_provider_attach(&p->client, in, 0, side_started,
                                             p), 0);
  return side_answer(p, before);
}

/* Attached once the layer takes it, as a provider asks again */

static void side_attach(FAR struct side_s *p, FAR const char *id)
{
  pnut_mesh_provider_attach_request_t in = what_it_is(id);
  int ret;

  while ((ret = side_attach_as(p, &in)) == NO(NOT_YET))
    {
      pass(p->b, 10);
    }

  assert_int_equal(ret, 0);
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

  if (item == NULL)
    {
      p->ordered = false;
      return;
    }

  switch (item->which_kind)
    {
      case PNUT_MESH_PROVIDER_ORDER_RUN_TAG:
        said(b, "%s run;", p->name);
        break;

      case PNUT_MESH_PROVIDER_ORDER_STOP_TAG:
        said(b, "%s stop;", p->name);
        break;

      case PNUT_MESH_PROVIDER_ORDER_TEXT_TAG:
        said(b, "%s text %d \"%s\" to %.4s;", p->name,
             (int)item->kind.text.order, item->kind.text.text,
             item->kind.text.peer);
        break;

      case PNUT_MESH_PROVIDER_ORDER_STORED_TAG:
        said(b, "%s %s %s;", p->name, item->kind.stored.key,
             item->kind.stored.kept ? "kept" : "not kept");
        break;

      case PNUT_MESH_PROVIDER_ORDER_ADD_CHANNEL_TAG:
        said(b, "%s add %d;", p->name, (int)item->kind.add_channel.order);
        break;

      case PNUT_MESH_PROVIDER_ORDER_REMOVE_CHANNEL_TAG:
        said(b, "%s remove %d %s;", p->name,
             (int)item->kind.remove_channel.order,
             item->kind.remove_channel.id);
        break;

      case PNUT_MESH_PROVIDER_ORDER_ADVERTISE_TAG:
        said(b, "%s advertise %d%s;", p->name,
             (int)item->kind.advertise.order,
             item->kind.advertise.neighbours ? " near" : "");
        break;

      case PNUT_MESH_PROVIDER_ORDER_MAKE_KEYS_TAG:
        said(b, "%s make keys %d;", p->name,
             (int)item->kind.make_keys.order);
        break;

      case PNUT_MESH_PROVIDER_ORDER_NODES_CHANGED_TAG:
        said(b, "%s nodes;", p->name);
        break;

      case PNUT_MESH_PROVIDER_ORDER_GIVE_UP_TAG:
        said(b, "%s give up %d;", p->name, (int)item->kind.give_up.order);
        break;

      default:
        said(b, "%s what?;", p->name);
        break;
    }
}

static void side_orders(FAR struct side_s *p)
{
  static const pnut_mesh_provider_orders_request_t in;

  assert_int_equal(pnut_mesh_provider_orders(&p->client, &in, 64, 0,
                                             side_opened, side_item, p,
                                             &p->stream), 0);
  UNTIL(p->b, p->ordered);
}

static int side_own_as(FAR struct side_s *p,
                       FAR const pnut_mesh_provider_own_node_request_t *in)
{
  int before = p->answers;

  assert_int_equal(pnut_mesh_provider_own_node(&p->client, in, 0, side_done,
                                               p), 0);
  return side_answer(p, before);
}

static int side_own(FAR struct side_s *p, FAR const char *id,
                    uint32_t group_max, int64_t text_last)
{
  pnut_mesh_provider_own_node_request_t in;

  memset(&in, 0, sizeof(in));
  strcpy(in.id, id);
  snprintf(in.node, sizeof(in.node), "%c%c%c%c", id[0], id[1], id[2], id[3]);
  strcpy(in.name, "Made Up Name");
  in.group_max   = group_max;
  in.advert_last = 1000;
  in.advert_mesh = p->b->told;
  in.text_last   = text_last;
  return side_own_as(p, &in);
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

static int side_known_channels(FAR struct side_s *p, uint32_t from,
                               uint32_t order)
{
  pnut_mesh_provider_known_request_t in;
  int before = p->answers;

  memset(&in, 0, sizeof(in));
  in.from  = from;
  in.order = order;
  assert_int_equal(pnut_mesh_provider_known_channels(&p->client, &in, 0,
                                                     side_channels, p), 0);
  return side_answer(p, before);
}

static void side_nodes(FAR struct pnut_mesh_provider_client_s *client,
                       int status,
                       FAR const pnut_mesh_provider_known_nodes_t *out,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct side_s *p = arg;

  memset(&p->nodes, 0, sizeof(p->nodes));
  if (out != NULL)
    {
      p->nodes = *out;
    }

  side_got(p, status, err);
}

/* The nodes the layer keeps, by their first two digits, those kept with a
 * star: "0a* 0b"
 */

static FAR const char *side_known(FAR struct side_s *p)
{
  static char text[256];
  pnut_mesh_provider_known_request_t in;
  int before = p->answers;
  int i;

  memset(&in, 0, sizeof(in));
  assert_int_equal(pnut_mesh_provider_known_nodes(&p->client, &in, 0,
                                                  side_nodes, p), 0);
  assert_int_equal(side_answer(p, before), 0);
  assert_int_equal(p->nodes.next, 0);
  text[0] = '\0';
  for (i = 0; i < p->nodes.nodes_count; i++)
    {
      snprintf(&text[strlen(text)], sizeof(text) - strlen(text), "%s%.2s%s",
               i > 0 ? " " : "", p->nodes.nodes[i].id,
               p->nodes.nodes[i].kept ? "*" : "");
    }

  return text;
}

static int side_report(FAR struct side_s *p, uint32_t order, int result,
                       int reason)
{
  pnut_mesh_provider_report_request_t in;
  int before = p->answers;

  memset(&in, 0, sizeof(in));
  in.order  = order;
  in.result = (pnut_mesh_provider_report_request_result_t)result;
  in.reason = (pnut_mesh_provider_report_request_reason_t)reason;
  in.wait_s = reason == WHY(AIR_TIME) ? UINT32_MAX : 0;
  if (result == ARRIVED)
    {
      in.how = PNUT_MESH_PROVIDER_TEXTS_RECEIPT_ACKNOWLEDGED;
    }

  assert_int_equal(pnut_mesh_provider_report(&p->client, &in, 0, side_done,
                                             p), 0);
  return side_answer(p, before);
}

/* A key: the owner's identity, "", or a channel's; not waited for */

static void side_ask_key(FAR struct side_s *p, uint32_t order,
                         FAR const char *channel, int fill, size_t size)
{
  pnut_mesh_provider_keys_request_t in;

  memset(&in, 0, sizeof(in));
  in.order    = order;
  in.key.size = size;
  memset(in.key.bytes, fill, size);
  strcpy(in.channel, channel);
  assert_int_equal(pnut_mesh_provider_keys(&p->client, &in, 0, side_done, p),
                   0);
}

static int side_key(FAR struct side_s *p, uint32_t order,
                    FAR const char *channel, int fill, size_t size)
{
  int before = p->answers;

  side_ask_key(p, order, channel, fill, size);
  return side_answer(p, before);
}

/* Its channels: "ch:0" the public one, others by "ch:1" on, a #name's or a
 * private one's in turn; a letter for each: "0", "012"
 */

static void side_ask_list(FAR struct side_s *p, FAR const char *which)
{
  pnut_mesh_provider_channels_request_t in;
  FAR pnut_mesh_channel_t *channel;

  memset(&in, 0, sizeof(in));
  for (; *which != '\0'; which++)
    {
      channel = &in.channels[in.channels_count++];
      sprintf(channel->id, "ch:%c", *which);
      sprintf(channel->name, *which == '0' ? "Public" : "#made-up-%c",
              *which);
      channel->kind = *which == '0' ? PNUT_MESH_CHANNEL_KIND_PUBLIC :
                      (*which & 1) ? PNUT_MESH_CHANNEL_KIND_NAMED :
                                     PNUT_MESH_CHANNEL_KIND_PRIVATE;
    }

  assert_int_equal(pnut_mesh_provider_channels(&p->client, &in, 0, side_done,
                                               p), 0);
}

static int side_list(FAR struct side_s *p, FAR const char *which)
{
  int before = p->answers;

  side_ask_list(p, which);
  return side_answer(p, before);
}

/* A text of a node's, or in a channel */

static int side_received(FAR struct side_s *p, FAR const char *peer,
                         bool group, FAR const char *key,
                         FAR const char *text)
{
  pnut_mesh_provider_received_request_t in;
  int before = p->answers;

  memset(&in, 0, sizeof(in));
  strcpy(in.peer, peer);
  strcpy(in.key, key);
  strcpy(in.text, text);
  strcpy(in.sender, group ? "Somebody" : "");
  in.group    = group;
  in.sent     = 1000;
  in.has_hops = true;
  in.hops     = 2;
  assert_int_equal(pnut_mesh_provider_received(&p->client, &in, 0, side_done,
                                               p), 0);
  return side_answer(p, before);
}

static int side_heard(FAR struct side_s *p, FAR const char *id,
                      FAR const char *name)
{
  pnut_mesh_provider_heard_request_t in;
  int before = p->answers;

  memset(&in, 0, sizeof(in));
  strcpy(in.id, id);
  strcpy(in.name, name);
  in.announced = 5000;
  assert_int_equal(pnut_mesh_provider_heard(&p->client, &in, 0, side_done,
                                            p), 0);
  return side_answer(p, before);
}

/****************************************************************************
 * Name: hold, let_go
 *
 * Description:
 *   The worker kept busy, so that nothing gets onto the flash, or from it.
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

/****************************************************************************
 * Name: layer_comes, layer_goes, net, ordered
 *
 * Description:
 *   The layer started in the loop, as its program does; stopped, and what a
 *   worker was doing for it done, but told to nobody.  A mesh of it; and
 *   what became of an order the test made.
 *
 ****************************************************************************/

static void layer_comes(FAR struct bench_s *b)
{
  FAR struct mesh_s *m = calloc(1, sizeof(*m));

  assert_non_null(m);
  mesh_init(m, &b->config);
  m->module.loop  = b->loop;
  m->module.level = PNUT_LOG_WARNING;
  assert_int_equal(m->module.start(&m->module, b->loop), 0);
  assert_true(m->module.ready);
  b->mesh = m;
}

static void layer_goes(FAR struct bench_s *b)
{
  assert_true(b->ngone < RESTARTS);
  b->mesh->module.stop(&b->mesh->module, b->loop);
  b->gone[b->ngone++] = b->mesh;
  b->mesh = NULL;
}

/* As its program is asked to stop: what is not on the flash is written */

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

static void ordered(FAR void *arg, FAR struct mesh_net_s *net,
                    FAR const pnut_mesh_provider_report_request_t *report)
{
  FAR struct bench_s *b = arg;

  if (report == NULL)
    {
      said(b, "gone;");
    }
  else if (report->result == DONE)
    {
      said(b, "done %s;", report->channel);
    }
  else
    {
      said(b, "failed %d %d;", (int)report->reason, (int)report->wait_s);
    }
}

/****************************************************************************
 * Name: bench_setup, bench_teardown
 ****************************************************************************/

static void bench_said(FAR struct pnut_mesh_info_reader_s *reader,
                       FAR const pnut_mesh_info_t *msg, FAR void *arg)
{
  FAR struct bench_s *b = arg;
  uint64_t now = turns_now();

  if (b->infos > 0 && now - b->info_ms < b->closest)
    {
      b->closest = now - b->info_ms;
    }

  b->info    = *msg;
  b->info_ms = now;
  b->infos++;
}

static int bench_setup(void **state)
{
  FAR struct bench_s *b = calloc(1, sizeof(*b));
  static int n;

  assert_non_null(b);
  *state  = b;
  g_ahead = 0;
  sem_init(&b->hold, 0, 0);
  snprintf(b->dir, sizeof(b->dir), "/tmp/pnut-layer-%d-%d", (int)getpid(),
           n++);
  snprintf(b->store, sizeof(b->store), "%s/store", b->dir);
  snprintf(b->files, sizeof(b->files), "%s/files", b->dir);
  turns_clean(b->dir);
  assert_int_equal(mkdir(b->dir, 0700), 0);

  b->config.dir       = b->files;
  b->config.nodes     = 40;
  b->config.percaller = 3;        /* The test is every program */
  b->config.now       = bench_now;
  b->config.topic     = TOPIC;
  b->config.retry     = RETRY;
  b->config.soon      = SOON;
  b->config.settle    = SETTLE;
  b->closest          = UINT64_MAX;
  b->a.b              = b;
  b->c.b              = b;
  b->told             = 900;
  strcpy(b->choice, "off");
  strcpy(b->region, "unset");

  turns_open(&b->turns, b->dir);
  b->loop = b->turns.loop;
  assert_int_equal(pnut_settings_change_advertise(b->loop, &b->change), 0);
  assert_int_equal(pnut_contacts_change_advertise(b->loop,
                                                  &b->contacts_change), 0);
  assert_int_equal(pnut_radio_info_advertise(b->loop, &b->radio), 0);
  assert_int_equal(pnut_mesh_info_subscribe(b->loop, bench_said, b,
                                            &b->reader), 0);
  return 0;
}

static int bench_teardown(void **state)
{
  FAR struct bench_s *b = *state;
  int i;

  while (b->held > 0)
    {
      let_go(b);                  /* A test that failed may hold it */
    }

  if (b->mesh != NULL)
    {
      layer_goes(b);
    }

  if (b->a.open)
    {
      side_leave(&b->a);
    }

  if (b->c.open)
    {
      side_leave(&b->c);
    }

  if (b->ui_open)
    {
      pnut_messages_disconnect(&b->ui);
    }

  if (b->messages != NULL)
    {
      real_goes(b);
    }

  if (b->settings_open)
    {
      settings_goes(b);
    }

  if (b->contacts_open)
    {
      contacts_goes(b);
    }

  if (b->services_open)
    {
      pnut_services_close(&b->services);
    }

  pnut_mesh_info_unsubscribe(&b->reader);
  pnut_topic_unadvertise(b->radio);
  pnut_topic_unadvertise(b->contacts_change);
  pnut_topic_unadvertise(b->change);
  turns_close(&b->turns);
  for (i = 0; i < b->ngone; i++)
    {
      mesh_deinit(b->gone[i]);
      free(b->gone[i]);
    }

  for (i = 0; i < b->nover; i++)
    {
      messages_deinit(b->over[i]);
      free(b->over[i]);
    }

  turns_clean(b->dir);
  free(b);
  return 0;
}

/****************************************************************************
 * Name: everybody, attach, identity, begin
 *
 * Description:
 *   Where most tests begin: all the layer needs is there, and it runs; a
 *   provider is attached, and takes orders; the owner has an identity on its
 *   mesh, and one channel, the public one; that mesh is on.
 *
 ****************************************************************************/

static void everybody(FAR struct bench_s *b)
{
  settings_comes(b);
  services_comes(b);
  contacts_comes(b);
  real_comes(b);
  assert_int_equal(pnut_messages_connect(b->loop, MESSAGES_SERVICE, NULL, b,
                                         &b->ui), 0);
  b->ui_open = true;
  radio_says(b, "", false, "");
  layer_comes(b);
}

static void attach(FAR struct side_s *p, FAR const char *id)
{
  side_connect(p);
  side_attach(p, id);
  side_orders(p);
}

/* The number of the order for keys, which said has at its end */

static uint32_t make_keys(FAR struct side_s *p, FAR const char *id,
                          bool replace)
{
  FAR struct bench_s *b = p->b;
  FAR const struct mesh_order_s *order;
  char text[40];

  assert_int_equal(mesh_order_keys(b->mesh, net(b, id), replace, ordered, b),
                   0);
  order = mesh_orders_of(b->mesh, net(b, id),
                         PNUT_MESH_PROVIDER_ORDER_MAKE_KEYS_TAG);
  assert_non_null(order);
  sprintf(text, "%s make keys %d;", p->name, (int)order->number);
  UNTIL(b, strstr(b->said, text) != NULL);
  b->said[0] = '\0';
  return order->number;
}

static void identity(FAR struct side_s *p, FAR const char *id, int fill,
                     FAR const char *own)
{
  FAR struct bench_s *b = p->b;
  uint32_t order = make_keys(p, id, false);

  assert_int_equal(side_key(p, order, "", fill, 64), 0);
  assert_int_equal(side_own(p, own, 0, 0), 0);
  assert_int_equal(side_report(p, order, DONE, 0), 0);
  SAID(b, "done ;");
}

static void begin(FAR struct bench_s *b)
{
  everybody(b);
  attach(&b->a, MC);
  SAID(b, "mc stop;");
  identity(&b->a, MC, 0x11, OWN);
  assert_int_equal(side_list(&b->a, "0"), 0);
  confirm(b, "EU868");
  choose(b, MC);
  SAID(b, "mc run;");
  radio_says(b, "EU868", false, MC);
  UNTIL(b, shown(b, MC) == READY);
  UNTIL(b, b->info.state == IS(ON));
}

/* A folder where a file is to be written beside the old one: every write
 * fails, a superuser's too
 */

static void jam(FAR struct bench_s *b, FAR const char *file, bool on)
{
  char path[128];

  snprintf(path, sizeof(path), "%s/%s" PNUT_FILE_NEW, b->files, file);
  assert_int_equal(on ? mkdir(path, 0700) : rmdir(path), 0);
}

/* The owner's identity on a mesh is this one; a channel's key is there */

static bool owns(FAR struct bench_s *b, FAR const char *id, int fill)
{
  FAR const struct pnut_key_s *key = mesh_keys_find(&b->mesh->keys, id,
                                                    NULL);

  return key != NULL && key->len == 64 && key->data[0] == fill;
}

static bool has_key(FAR struct bench_s *b, FAR const char *id,
                    FAR const char *channel)
{
  return mesh_keys_find(&b->mesh->keys, id, channel) != NULL;
}

/* A byte of a file made another: with; or, for -1, its bits turned round,
 * since a sealed file may have any byte there by chance
 */

static void spoil(FAR struct bench_s *b, FAR const char *file, long at,
                  int with)
{
  char path[128];
  FAR FILE *f;

  snprintf(path, sizeof(path), "%s/%s", b->files, file);
  f = fopen(path, "r+b");
  assert_non_null(f);
  fseek(f, at, SEEK_SET);
  with = with < 0 ? fgetc(f) ^ 0xff : with;
  fseek(f, at, SEEK_SET);
  fputc(with, f);
  fclose(f);
}

/* A channel joined, as its provider does it */

static void join(FAR struct side_s *p, FAR const char *id,
                 FAR const char *channel, FAR const char *all)
{
  static const pnut_mesh_add_channel_request_t given;
  FAR struct bench_s *b = p->b;
  uint32_t order;

  assert_int_equal(mesh_order_add(b->mesh, net(b, id), &given, ordered, b),
                   0);
  order = mesh_orders_of(b->mesh, net(b, id),
                         PNUT_MESH_PROVIDER_ORDER_ADD_CHANNEL_TAG)->number;
  UNTIL(b, strstr(b->said, "add") != NULL);
  assert_int_equal(side_key(p, order, channel, 0x44, 16), 0);
  assert_int_equal(side_list(p, all), 0);
  b->said[0] = '\0';
  assert_int_equal(side_report(p, order, DONE, 0), 0);
  SAID(b, "done ;");
}

/* No name on the topic: neither a node's, nor the mesh's own */

static bool nameless(FAR const pnut_mesh_info_t *info)
{
  return memmem(info, sizeof(*info), "Made", 4) == NULL &&
         memmem(info, sizeof(*info), "MeshCore", 8) == NULL;
}

/****************************************************************************
 * Name: test_layer_first
 *
 * Description:
 *   A new phone.  No transport before there is a provider that says what it
 *   is; then quiet, for each reason in its turn, until the mesh is on; and a
 *   text goes both ways.  The topic says so at each step, and has no name.
 *
 ****************************************************************************/

static void test_layer_first(void **state)
{
  FAR struct bench_s *b = *state;
  uint64_t text;
  uint32_t order;

  everybody(b);
  UNTIL(b, b->info.state == IS(OFF));
  assert_string_equal(b->info.mesh, "");
  assert_null(transport(b, MC));

  attach(&b->a, MC);
  assert_int_equal(b->a.start.identity.size, 0);
  SAID(b, "mc stop;");
  UNTIL(b, quiet(b, MC, "off"));
  assert_string_equal(transport(b, MC)->label, "MeshCore");
  assert_int_equal(transport(b, MC)->direct.max, 160);
  assert_int_equal(transport(b, MC)->group.max, 150);
  assert_int_equal(mesh_identity(b->mesh, net(b, MC)), HAS(NONE));

  choose(b, MC);
  UNTIL(b, quiet(b, MC, "no-identity"));
  UNTIL(b, b->info.state == IS(NO_IDENTITY));
  assert_string_equal(b->info.mesh, MC);
  assert_ptr_equal(mesh_named(b->mesh, ""), net(b, MC));

  order = make_keys(&b->a, MC, false);
  assert_int_equal(side_key(&b->a, order, "", 0x11, 64), 0);
  SAID(b, "mc run;");
  assert_int_equal(side_own(&b->a, OWN, 0, 0), 0);
  assert_int_equal(side_report(&b->a, order, DONE, 0), 0);
  SAID(b, "done ;");
  UNTIL(b, quiet(b, MC, "no-region"));
  UNTIL(b, b->info.state == IS(NO_REGION));
  assert_int_equal(mesh_identity(b->mesh, net(b, MC)), HAS(READY));

  confirm(b, "EU868");
  radio_says(b, "EU868", false, "");
  UNTIL(b, shown(b, MC) == WAITING);
  UNTIL(b, b->info.state == IS(STARTING));
  radio_says(b, "EU868", false, MC);
  UNTIL(b, shown(b, MC) == READY);
  UNTIL(b, b->info.state == IS(ON));
  assert_string_equal(b->info.mesh, MC);
  assert_string_equal(b->info.node, "7f23");
  assert_true(nameless(&b->info));

  UNTIL(b, !net(b, MC)->changed && !net(b, MC)->writing);
  assert_null(b->mesh->nets.timer);
  text = ui_send(b, MC, BOB, false, "Made up");
  SAID(b, "mc text 2 \"Made up\" to 0b23;");
  assert_non_null(b->mesh->nets.timer);   /* Its node is to be written */
  assert_int_equal(side_report(&b->a, 2, ON_AIR, 0), 0);
  UNTIL(b, is(b, text) == SENT);
  assert_int_equal(side_report(&b->a, 2, ARRIVED, 0), 0);
  UNTIL(b, is(b, text) == DELIVERED);
  assert_int_equal(side_received(&b->a, BOB, false, "d:1", "Back"), 0);
  SAID(b, "mc d:1 kept;");
  assert_non_null(talk(b, BOB));
  UNTIL(b, b->info.heard == 1);
  assert_true(nameless(&b->info));
}

/****************************************************************************
 * Name: test_layer_unsure
 *
 * Description:
 *   What is not known is waiting, never quiet, which fails every text that
 *   waits: with the owner's choice not known, whatever keeps it; with Radio
 *   not up; and with a Radio that has not read the region yet, at its start
 *   or as it starts again.
 *
 ****************************************************************************/

static void test_layer_unsure(void **state)
{
  FAR struct bench_s *b = *state;
  uint64_t text;

  begin(b);
  layer_ends(b);
  UNTIL(b, !b->a.up);
  text = ui_send(b, MC, BOB, false, "It waits");
  assert_int_equal(is(b, text), QUEUED);

  /* Settings does not answer; then Radio has not told it of its settings */

  radio_says(b, "EU868", false, "");
  b->mute = true;
  layer_comes(b);
  UNTIL(b, transport(b, MC) != NULL);
  UNTIL(b, b->gets > 0);
  pass(b, 100);
  assert_int_equal(shown(b, MC), WAITING);
  assert_int_equal(b->info.state, IS(STARTING));
  assert_false(b->mesh->carry.meshes[0]->open);
  settings_goes(b);
  b->mute      = false;
  b->choice[0] = '\0';
  b->gets      = 0;
  settings_comes(b);
  UNTIL(b, b->gets > 2);
  assert_int_equal(shown(b, MC), WAITING);
  layer_goes(b);

  /* The choice known, and the keys, but Radio only starts */

  strcpy(b->choice, MC);
  radio_says(b, "", false, "");
  layer_comes(b);
  UNTIL(b, b->mesh->radio.chosen &&
           mesh_keys_state(&b->mesh->keys) == MESH_KEYFILE_KNOWN);
  UNTIL(b, transport(b, MC) != NULL);
  pass(b, 100);
  assert_int_equal(shown(b, MC), WAITING);
  assert_int_equal(is(b, text), QUEUED);
  assert_int_equal(b->info.state, IS(STARTING));
  assert_string_equal(b->info.mesh, MC);

  UNTIL(b, b->a.up);
  side_attach(&b->a, MC);
  side_orders(&b->a);
  SAID(b, "mc run;");
  radio_says(b, "EU868", false, MC);
  SAID(b, "mc text 1 \"It waits\" to 0b23;");

  /* Radio starts again: nobody has the radio, and what it said stays */

  text = ui_send(b, MC, BOB, false, "Under way");
  SAID(b, "mc text 2 \"Under way\" to 0b23;");
  radio_says_nothing(b);
  UNTIL(b, shown(b, MC) == WAITING);
  radio_says(b, "", false, "");
  pass(b, 50);
  assert_int_equal(shown(b, MC), WAITING);
  assert_int_equal(is(b, text), SENDING);
  radio_says(b, "EU868", false, MC);
  UNTIL(b, shown(b, MC) == READY);
  SAID(b, "");
}

/****************************************************************************
 * Name: test_layer_no_radio
 *
 * Description:
 *   A device without a LoRa radio: Messages hears of no transport, and the
 *   topic says that LoRa is off.
 *
 ****************************************************************************/

static void test_layer_no_radio(void **state)
{
  FAR struct bench_s *b = *state;

  settings_comes(b);
  services_comes(b);
  real_comes(b);
  layer_comes(b);
  radio_says_nothing(b);
  attach(&b->a, MC);
  SAID(b, "mc stop;");
  UNTIL(b, b->info.state == IS(OFF));
  pass(b, 100);
  assert_null(transport(b, MC));
}

/****************************************************************************
 * Name: test_layer_late
 *
 * Description:
 *   An Attach is NOT_YET while who calls cannot be asked, while the keys are
 *   not read, and while that mesh's nodes are not; then it is taken, from a
 *   program that may.  Texts that came while Messages is away are kept once
 *   it is back, and their receipts go then; of more than there is room for,
 *   the provider hears.
 *
 ****************************************************************************/

static void test_layer_late(void **state)
{
  FAR struct bench_s *b = *state;
  pnut_mesh_provider_attach_request_t in = what_it_is(MC);
  uint64_t text;
  char key[8];
  int i;

  layer_comes(b);
  side_connect(&b->a);
  pass(b, 50);
  assert_int_equal(side_attach_as(&b->a, &in), NO(NOT_YET));
  services_comes(b);
  UNTIL(b, pnut_client_connected(b->mesh->who.services.client));
  pass(b, 50);
  assert_int_equal(side_attach_as(&b->a, &in), NO(NOT_YET));
  assert_int_equal(b->mesh->nets.count, 0);
  settings_comes(b);
  UNTIL(b, mesh_keys_state(&b->mesh->keys) == MESH_KEYFILE_KNOWN);
  hold(b);
  assert_int_equal(side_attach_as(&b->a, &in), NO(NOT_YET));
  assert_int_equal(b->mesh->nets.count, 1);
  assert_int_equal(side_attach_as(&b->a, &in), NO(NOT_YET));
  let_go(b);
  UNTIL(b, net(b, MC)->loaded);
  b->forbidden = true;
  assert_int_equal(side_attach_as(&b->a, &in), NO(PERMISSION));
  b->forbidden = false;
  side_attach(&b->a, MC);
  side_orders(&b->a);
  SAID(b, "mc stop;");

  /* All the rest comes, the last Messages */

  identity(&b->a, MC, 0x11, OWN);
  confirm(b, "EU868");
  choose(b, MC);
  SAID(b, "mc run;");
  radio_says(b, "EU868", false, MC);
  UNTIL(b, b->mesh->state == IS(ON));
  for (i = 0; i < MESH_CARRY_QUEUE; i++)
    {
      sprintf(key, "d:%d", i);
      assert_int_equal(side_received(&b->a, BOB, false, key, "Early"), 0);
    }

  assert_int_equal(side_received(&b->a, BOB, false, "d:8", "Early"),
                   NO(FULL));
  pass(b, 50);
  SAID(b, "");
  real_comes(b);
  SAID(b, "mc d:0 kept;mc d:1 kept;mc d:2 kept;mc d:3 kept;"
          "mc d:4 kept;mc d:5 kept;mc d:6 kept;mc d:7 kept;");

  /* Messages starts again, with a text under way */

  assert_int_equal(pnut_messages_connect(b->loop, MESSAGES_SERVICE, NULL, b,
                                         &b->ui), 0);
  b->ui_open = true;
  text = ui_send(b, MC, BOB, false, "One");
  SAID(b, "mc text 2 \"One\" to 0b23;");
  real_goes(b);
  UNTIL(b, !pnut_client_connected(b->mesh->carry.client.client));
  assert_int_equal(side_report(&b->a, 2, ARRIVED, 0), 0);
  real_comes(b);
  UNTIL(b, is(b, text) == DELIVERED);
  UNTIL(b, shown(b, MC) == READY);
}

/****************************************************************************
 * Name: test_layer_goes
 *
 * Description:
 *   A provider that goes: its texts end as they are known, the last report
 *   among them, which nobody waited for; those that Messages still had stay
 *   there, and go once it is back.  It gets what it told last, the owner's
 *   identity with it.
 *
 ****************************************************************************/

static void test_layer_goes(void **state)
{
  FAR struct bench_s *b = *state;
  pnut_mesh_provider_report_request_t in;
  uint64_t texts[6];
  int i;

  begin(b);
  assert_int_equal(side_own(&b->a, OWN, 0, 7777), 0);
  for (i = 0; i < 6; i++)
    {
      texts[i] = ui_send(b, MC, i % 2 == 0 ? ADA : BOB, false, "Text");
    }

  SAID(b, "mc text 2 \"Text\" to 0a23;mc text 3 \"Text\" to 0b23;"
          "mc text 4 \"Text\" to 0a23;mc text 5 \"Text\" to 0b23;");
  assert_int_equal(side_report(&b->a, 2, ON_AIR, 0), 0);
  UNTIL(b, is(b, texts[0]) == SENT);
  memset(&in, 0, sizeof(in));
  in.order  = 4;
  in.result = PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_DELIVERED;
  assert_int_equal(pnut_mesh_provider_report(&b->a.client, &in, 0, side_done,
                                             &b->a), 0);
  side_leave(&b->a);

  UNTIL(b, is(b, texts[1]) == UNCONFIRMED && is(b, texts[3]) == UNCONFIRMED);
  assert_int_equal(is(b, texts[0]), SENT);
  assert_int_equal(is(b, texts[2]), DELIVERED);
  UNTIL(b, shown(b, MC) == WAITING);
  UNTIL(b, b->info.state == IS(STARTING));
  pass(b, 50);
  assert_int_equal(is(b, texts[4]), QUEUED);
  assert_int_equal(is(b, texts[5]), QUEUED);
  SAID(b, "");

  attach(&b->a, MC);
  assert_int_equal(b->a.start.identity.size, 64);
  assert_int_equal(b->a.start.identity.bytes[63], 0x11);
  assert_int_equal(b->a.start.advert_last, 1000);
  assert_int_equal(b->a.start.advert_mesh, 900);
  assert_int_equal(b->a.start.text_last, 7777);
  SAID(b, "mc run;mc text 6 \"Text\" to 0a23;mc text 7 \"Text\" to 0b23;");
  UNTIL(b, shown(b, MC) == READY);
}

/****************************************************************************
 * Name: test_layer_goes_crossing
 *
 * Description:
 *   A provider that goes in the moment the owner writes, time after time.  A
 *   text that was never ordered of it waits in Messages, or, handed over
 *   just then, says that it was not sent: never that this is not known,
 *   which is for the one that was.
 *
 ****************************************************************************/

static void test_layer_goes_crossing(void **state)
{
  FAR struct bench_s *b = *state;
  pnut_messages_send_request_t in;
  uint64_t text;
  uint32_t order;
  int before;
  int i;

  memset(&in, 0, sizeof(in));
  strcpy(in.transport, MC);
  strcpy(in.peer, ADA);
  strcpy(in.text, "As it goes");
  begin(b);
  ui_send(b, MC, ADA, false, "Before");
  SAID(b, "mc text 2 \"Before\" to 0a23;");
  for (i = 0; i < 20; i++)
    {
      order  = b->mesh->link.number;
      before = b->answers;
      assert_int_equal(pnut_messages_send(&b->ui, &in, 0, ui_sent, b), 0);
      side_leave(&b->a);
      UNTIL(b, b->answers > before);
      text = b->message;
      UNTIL(b, shown(b, MC) == WAITING && is(b, text) != SENDING);
      UNTIL(b, !b->mesh->carry.meshes[0]->closing);
      if (b->mesh->link.number > order)
        {
          assert_int_equal(is(b, text), UNCONFIRMED);
        }
      else if (is(b, text) != QUEUED)
        {
          assert_int_equal(is(b, text), FAILED);
          assert_string_equal(why(b, text), "not-sent");
        }

      /* One that waited is handed over now, and ordered a moment after: not
       * before that, or the next turn takes this order for its own text's
       */

      order = b->mesh->link.number;
      attach(&b->a, MC);
      UNTIL(b, shown(b, MC) == READY);
      UNTIL(b, is(b, text) != QUEUED &&
               (is(b, text) != SENDING || b->mesh->link.number > order));
      b->said[0] = '\0';
    }
}

/****************************************************************************
 * Name: test_layer_goes_early
 *
 * Description:
 *   A provider that goes before it has orders, while an identity is made,
 *   and while one is being saved: whoever waits for the order hears it.  The
 *   next Attach waits until the key is on the flash, and has it then.
 *
 ****************************************************************************/

static void test_layer_goes_early(void **state)
{
  FAR struct bench_s *b = *state;
  pnut_mesh_provider_attach_request_t in = what_it_is(MC);
  uint32_t order;

  everybody(b);
  side_connect(&b->a);
  side_attach(&b->a, MC);
  side_leave(&b->a);
  attach(&b->a, MC);
  SAID(b, "mc stop;");

  make_keys(&b->a, MC, false);
  side_leave(&b->a);
  SAID(b, "gone;");
  assert_int_equal(mesh_identity(b->mesh, net(b, MC)), HAS(NONE));
  assert_int_equal(mesh_order_keys(b->mesh, net(b, MC), false, ordered, b),
                   -ENOTCONN);

  attach(&b->a, MC);
  SAID(b, "mc stop;");
  order = make_keys(&b->a, MC, false);
  side_connect(&b->c);
  hold(b);
  side_ask_key(&b->a, order, "", 0x22, 64);
  UNTIL(b, net(b, MC)->saving == 1);
  side_leave(&b->a);
  SAID(b, "gone;");
  assert_int_equal(side_attach_as(&b->c, &in), NO(NOT_YET));
  let_go(b);
  side_attach(&b->c, MC);
  assert_int_equal(b->c.start.identity.size, 64);
  assert_int_equal(b->c.start.identity.bytes[0], 0x22);

  /* Its node was never told, which is no lost identity */

  assert_int_equal(mesh_identity(b->mesh, net(b, MC)), HAS(READY));
  assert_string_equal(net(b, MC)->about.id, "");
}

/****************************************************************************
 * Name: test_layer_twice
 *
 * Description:
 *   A provider attaches again, on another connection, before its first one's
 *   end was seen, with four texts under way: these are over, and the fifth
 *   goes.  The end of the first connection does nothing any more.
 *
 ****************************************************************************/

static void test_layer_twice(void **state)
{
  FAR struct bench_s *b = *state;
  uint64_t texts[5];
  int i;

  begin(b);
  for (i = 0; i < 5; i++)
    {
      texts[i] = ui_send(b, MC, ADA, false, "Text");
    }

  SAID(b, "mc text 2 \"Text\" to 0a23;mc text 3 \"Text\" to 0a23;"
          "mc text 4 \"Text\" to 0a23;mc text 5 \"Text\" to 0a23;");
  assert_int_equal(side_report(&b->a, 3, ON_AIR, 0), 0);
  attach(&b->c, MC);
  assert_false(b->a.ordered);
  SAID(b, "mc run;mc text 6 \"Text\" to 0a23;");
  assert_int_equal(is(b, texts[0]), UNCONFIRMED);
  assert_int_equal(is(b, texts[1]), SENT);
  assert_int_equal(is(b, texts[2]), UNCONFIRMED);
  assert_int_equal(is(b, texts[3]), UNCONFIRMED);
  assert_int_equal(is(b, texts[4]), SENDING);

  assert_int_equal(side_report(&b->a, 6, ARRIVED, 0), NO(NOT_ATTACHED));
  side_leave(&b->a);
  pass(b, 50);
  assert_int_equal(shown(b, MC), READY);
  assert_int_equal(side_report(&b->c, 6, ARRIVED, 0), 0);
  UNTIL(b, is(b, texts[4]) == DELIVERED);
}

/****************************************************************************
 * Name: test_layer_chosen
 *
 * Description:
 *   The owner chooses another mesh: the old one is ordered to stop, and its
 *   texts fail with the other's name, one written to it now too; then the
 *   new one is ordered to run, and is ready once it has the radio.  Then a
 *   program that is no mesh, and none.
 *
 ****************************************************************************/

static void test_layer_chosen(void **state)
{
  FAR struct bench_s *b = *state;
  uint64_t text;

  begin(b);
  attach(&b->c, MT);
  SAID(b, "mt stop;");
  identity(&b->c, MT, 0x33, OWN_NEW);
  UNTIL(b, quiet(b, MT, "switched MeshCore"));
  text = ui_send(b, MC, ADA, false, "Text");
  SAID(b, "mc text 3 \"Text\" to 0a23;");

  choose(b, MT);
  SAID(b, "mc stop;mt run;");
  UNTIL(b, quiet(b, MC, "switched Meshtastic"));
  UNTIL(b, is(b, text) == FAILED);
  assert_string_equal(why(b, text), "switched Meshtastic");
  UNTIL(b, shown(b, MT) == WAITING);
  UNTIL(b, b->info.state == IS(STARTING));
  assert_string_equal(b->info.mesh, MT);
  assert_string_equal(b->info.node, "c423");
  text = ui_send(b, MC, ADA, false, "Text");
  assert_int_equal(is(b, text), FAILED);
  text = ui_send(b, MT, "!1234", false, "Text");
  assert_int_equal(is(b, text), QUEUED);

  radio_says(b, "EU868", false, "");
  pass(b, 50);
  assert_int_equal(shown(b, MT), WAITING);
  radio_says(b, "EU868", false, MT);
  SAID(b, "mt text 4 \"Text\" to !123;");
  UNTIL(b, shown(b, MT) == READY);
  UNTIL(b, b->info.state == IS(ON));

  choose(b, "org.example.radio");
  SAID(b, "mt stop;");
  UNTIL(b, quiet(b, MT, "switched org.example.radio"));
  UNTIL(b, quiet(b, MC, "switched org.example.radio"));
  UNTIL(b, b->info.state == IS(OTHER));
  assert_string_equal(b->info.mesh, "");
  assert_string_equal(b->info.node, "");
  assert_null(mesh_named(b->mesh, ""));

  choose(b, "off");
  UNTIL(b, quiet(b, MT, "off"));
  UNTIL(b, quiet(b, MC, "off"));
  UNTIL(b, b->info.state == IS(OFF));
  SAID(b, "");
}

/****************************************************************************
 * Name: test_layer_two
 *
 * Description:
 *   Orders of two meshes: each may have a channel added at once, and what a
 *   provider says of the other's order is nothing; one that goes ends its
 *   own alone.
 *
 ****************************************************************************/

static void test_layer_two(void **state)
{
  static const pnut_mesh_add_channel_request_t given;
  FAR struct bench_s *b = *state;

  begin(b);
  attach(&b->c, MT);
  SAID(b, "mt stop;");
  assert_int_equal(mesh_order_add(b->mesh, net(b, MC), &given, ordered, b),
                   0);
  assert_int_equal(mesh_order_add(b->mesh, net(b, MT), &given, ordered, b),
                   0);
  SAID(b, "mc add 2;mt add 3;");
  assert_int_equal(side_known_channels(&b->c, 0, 2), NO(INVALID));
  assert_int_equal(side_key(&b->c, 2, "ch:1", 0x44, 16), NO(INVALID));
  assert_int_equal(side_report(&b->c, 2, DONE, 0), 0);
  SAID(b, "");
  side_leave(&b->a);
  SAID(b, "gone;");
  assert_int_equal(side_known_channels(&b->c, 0, 3), 0);
  assert_int_equal(side_report(&b->c, 3, DONE, 0), 0);
  SAID(b, "done ;");
}

/****************************************************************************
 * Name: test_layer_two_full
 *
 * Description:
 *   A provider that hangs, with as many orders as it is kept: one more of it
 *   is refused, and the other mesh takes its own, as many.
 *
 ****************************************************************************/

static void test_layer_two_full(void **state)
{
  FAR struct bench_s *b = *state;
  int i;

  begin(b);
  attach(&b->c, MT);
  SAID(b, "mt stop;");
  for (i = 0; i < MESH_ORDERS; i++)
    {
      assert_int_equal(mesh_order_advert(b->mesh, net(b, MC), true, ordered,
                                         b), 0);
    }

  assert_int_equal(mesh_order_advert(b->mesh, net(b, MC), true, ordered, b),
                   -EBUSY);
  for (i = 0; i < MESH_ORDERS; i++)
    {
      assert_int_equal(mesh_order_advert(b->mesh, net(b, MT), true, ordered,
                                         b), 0);
    }

  assert_int_equal(mesh_order_advert(b->mesh, net(b, MT), true, ordered, b),
                   -EBUSY);
  UNTIL(b, strstr(b->said, "mt advertise 13 near;") != NULL);
  b->said[0] = '\0';
  assert_int_equal(side_report(&b->c, 13, DONE, 0), 0);
  SAID(b, "done ;");
  assert_int_equal(mesh_order_advert(b->mesh, net(b, MC), true, ordered, b),
                   -EBUSY);
  side_leave(&b->a);
  SAID(b, "gone;gone;gone;gone;gone;gone;");
}

/****************************************************************************
 * Name: test_layer_airplane
 *
 * Description:
 *   Airplane mode, or the region unset: each text under way is given up, and
 *   fails with the word for it, as one written now does.  The provider is
 *   not told to stop, and all goes on at once after.
 *
 ****************************************************************************/

static void test_layer_airplane(void **state)
{
  FAR struct bench_s *b = *state;
  uint64_t one;
  uint64_t two;

  begin(b);
  one = ui_send(b, MC, ADA, false, "Text");
  two = ui_send(b, MC, BOB, false, "Text");
  SAID(b, "mc text 2 \"Text\" to 0a23;mc text 3 \"Text\" to 0b23;");
  assert_int_equal(side_report(&b->a, 2, ON_AIR, 0), 0);
  UNTIL(b, is(b, one) == SENT);

  radio_says(b, "EU868", true, MC);
  SAID(b, "mc give up 2;mc give up 3;");
  UNTIL(b, quiet(b, MC, "airplane"));
  UNTIL(b, is(b, one) == FAILED && is(b, two) == FAILED);
  assert_string_equal(why(b, one), "airplane");
  assert_string_equal(why(b, two), "airplane");
  UNTIL(b, b->info.state == IS(AIRPLANE));
  one = ui_send(b, MC, ADA, false, "Text");
  assert_int_equal(is(b, one), FAILED);

  radio_says(b, "EU868", false, MC);
  UNTIL(b, shown(b, MC) == READY);
  one = ui_send(b, MC, ADA, false, "Text");
  SAID(b, "mc text 4 \"Text\" to 0a23;");

  confirm(b, "unset");
  radio_says(b, "", false, MC);
  SAID(b, "mc give up 4;");
  UNTIL(b, quiet(b, MC, "no-region"));
  UNTIL(b, is(b, one) == FAILED);
  assert_string_equal(why(b, one), "no-region");
  confirm(b, "EU868");
  radio_says(b, "EU868", false, MC);
  UNTIL(b, shown(b, MC) == READY);

  /* Refused by Radio, when it is all over by the topic */

  one = ui_send(b, MC, ADA, false, "Text");
  SAID(b, "mc text 5 \"Text\" to 0a23;");
  assert_int_equal(side_report(&b->a, 5, NOT_DONE, WHY(NOT_ALLOWED)), 0);
  UNTIL(b, is(b, one) == FAILED);
  assert_string_equal(why(b, one), "not-sent");
}

/****************************************************************************
 * Name: test_layer_radio_lost
 *
 * Description:
 *   The provider loses the radio, the choice unchanged: the mesh waits, what
 *   is under way goes on and is reported, and what is written meanwhile goes
 *   once it has the radio again.
 *
 ****************************************************************************/

static void test_layer_radio_lost(void **state)
{
  FAR struct bench_s *b = *state;
  uint64_t one;
  uint64_t two;

  begin(b);
  one = ui_send(b, MC, ADA, false, "Text");
  SAID(b, "mc text 2 \"Text\" to 0a23;");
  radio_says(b, "EU868", false, "");
  UNTIL(b, shown(b, MC) == WAITING);
  UNTIL(b, b->info.state == IS(STARTING));
  two = ui_send(b, MC, BOB, false, "Text");
  pass(b, 50);
  assert_int_equal(is(b, one), SENDING);
  assert_int_equal(is(b, two), QUEUED);
  assert_int_equal(side_report(&b->a, 2, ARRIVED, 0), 0);
  UNTIL(b, is(b, one) == DELIVERED);
  radio_says(b, "EU868", false, "org.example.radio");
  pass(b, 50);
  assert_int_equal(is(b, two), QUEUED);
  SAID(b, "");

  radio_says(b, "EU868", false, MC);
  SAID(b, "mc text 3 \"Text\" to 0b23;");
  UNTIL(b, shown(b, MC) == READY);
}

/****************************************************************************
 * Name: test_layer_settings
 *
 * Description:
 *   Settings goes: what it said holds.  Once it is back, the choice is read
 *   again, though nobody told of a change.
 *
 ****************************************************************************/

static void test_layer_settings(void **state)
{
  FAR struct bench_s *b = *state;

  begin(b);
  settings_goes(b);
  pass(b, 100);
  assert_int_equal(shown(b, MC), READY);
  strcpy(b->choice, "off");
  settings_comes(b);
  SAID(b, "mc stop;");
  UNTIL(b, quiet(b, MC, "off"));

  /* A change that was missed, as the count of them shows */

  strcpy(b->choice, MC);
  b->version++;
  settings_say(b, "somebody", "else");
  SAID(b, "mc run;");
}

/****************************************************************************
 * Name: test_layer_renewed
 *
 * Description:
 *   A new identity in place of the one in use: only for an order that says
 *   that the old one may go, and only a key that can be one.  What was under
 *   way is over as its key is answered, and a text written meanwhile is
 *   ordered after that.  One that cannot be saved changes nothing.
 *
 ****************************************************************************/

static void test_layer_renewed(void **state)
{
  FAR struct bench_s *b = *state;
  uint64_t one;
  uint64_t two;
  uint32_t changes;
  uint32_t order;
  int before;

  begin(b);
  assert_int_equal(mesh_order_keys(b->mesh, net(b, MC), false, ordered, b),
                   -EEXIST);
  assert_int_equal(side_key(&b->a, 0, "", 0x22, 64), NO(INVALID));
  order = make_keys(&b->a, MC, true);
  assert_int_equal(mesh_order_keys(b->mesh, net(b, MC), true, ordered, b),
                   -EBUSY);
  assert_int_equal(side_known_channels(&b->a, 0, order), NO(INVALID));
  assert_int_equal(side_key(&b->a, order + 1, "", 0x22, 64), NO(INVALID));
  assert_int_equal(side_key(&b->a, order, "", 0x22, 31), NO(INVALID));
  assert_int_equal(side_key(&b->a, order, "ch:1", 0x22, 16), NO(INVALID));

  jam(b, "keys", true);
  one = ui_send(b, MC, ADA, false, "Text");
  two = ui_send(b, MC, BOB, false, "Text");
  SAID(b, "mc text 3 \"Text\" to 0a23;mc text 4 \"Text\" to 0b23;");
  assert_int_equal(side_key(&b->a, order, "", 0x22, 64), NO(STORE));
  assert_true(owns(b, MC, 0x11));
  assert_string_equal(net(b, MC)->about.id, OWN);
  assert_int_equal(side_report(&b->a, 3, ON_AIR, 0), 0);
  UNTIL(b, is(b, one) == SENT);
  assert_int_equal(is(b, two), SENDING);
  jam(b, "keys", false);

  /* A text comes from Messages before the answer is there */

  before = b->a.answers;
  hold(b);
  side_ask_key(&b->a, order, "", 0x22, 64);
  UNTIL(b, net(b, MC)->saving == 1);
  pass(b, 50);
  assert_int_equal(is(b, two), SENDING);
  assert_true(owns(b, MC, 0x11));
  changes = b->mesh->changes;
  let_go(b);
  assert_int_equal(side_answer(&b->a, before), 0);
  assert_int_equal(b->mesh->changes, changes + 1);
  assert_true(owns(b, MC, 0x22));
  UNTIL(b, is(b, two) == UNCONFIRMED);
  assert_int_equal(is(b, one), SENT);
  assert_string_equal(net(b, MC)->about.id, "");
  UNTIL(b, b->info.node[0] == '\0');
  UNTIL(b, shown(b, MC) == READY);
  two = ui_send(b, MC, BOB, false, "New");
  SAID(b, "mc text 5 \"New\" to 0b23;");
  assert_int_equal(side_own(&b->a, OWN_NEW, 0, 0), 0);
  UNTIL(b, strcmp(b->info.node, "c423") == 0);
  assert_int_equal(side_report(&b->a, order, DONE, 0), 0);
  SAID(b, "done ;");
  assert_int_equal(is(b, two), SENDING);

  /* Another, whose node is not told before the layer is killed: the old one
   * is not taken for it
   */

  order = make_keys(&b->a, MC, true);
  UNTIL(b, !net(b, MC)->changed && !net(b, MC)->writing);
  assert_int_equal(side_key(&b->a, order, "", 0x33, 64), 0);
  UNTIL(b, !net(b, MC)->changed && !net(b, MC)->writing);
  layer_goes(b);
  layer_comes(b);
  UNTIL(b, mesh_keys_state(&b->mesh->keys) == MESH_KEYFILE_KNOWN &&
           b->mesh->nets.known);
  assert_true(owns(b, MC, 0x33));
  assert_string_equal(net(b, MC)->about.id, "");
}

/****************************************************************************
 * Name: test_layer_lost
 *
 * Description:
 *   The file of the keys does not open: every mesh is quiet for it, nothing
 *   is made, and nothing is written over it, until the owner agreed to lose
 *   what is in it.  Then the other mesh's node is gone too, and it says that
 *   it has none; and the channels whose keys were there.
 *
 ****************************************************************************/

static void test_layer_lost(void **state)
{
  static const pnut_mesh_add_channel_request_t given;
  FAR struct bench_s *b = *state;
  uint32_t order;

  begin(b);
  assert_int_equal(side_own(&b->a, OWN, 120, 0), 0);
  join(&b->a, MC, "ch:1", "01");
  attach(&b->c, MT);
  SAID(b, "mt stop;");
  identity(&b->c, MT, 0x33, OWN_NEW);
  join(&b->c, MT, "ch:2", "2");
  layer_ends(b);
  UNTIL(b, !b->a.up && !b->c.up);
  spoil(b, "keys", 60, -1);

  layer_comes(b);
  UNTIL(b, quiet(b, MC, "keys-lost"));
  UNTIL(b, b->info.state == IS(KEYS_LOST));
  assert_string_equal(b->info.node, "");
  assert_int_equal(mesh_identity(b->mesh, net(b, MC)), HAS(LOST));
  UNTIL(b, b->a.up);
  side_attach(&b->a, MC);
  assert_int_equal(b->a.start.identity.size, 0);
  assert_int_equal(net(b, MC)->about.group_max, 150);
  side_orders(&b->a);
  SAID(b, "mc stop;");
  assert_int_equal(mesh_order_keys(b->mesh, net(b, MC), false, ordered, b),
                   -EEXIST);
  assert_int_equal(side_own(&b->a, OWN, 0, 0), NO(INVALID));
  assert_int_equal(mesh_order_add(b->mesh, net(b, MC), &given, ordered, b),
                   0);
  SAID(b, "mc add 1;");
  assert_int_equal(side_key(&b->a, 1, "ch:3", 0x44, 16), NO(KEYS_LOST));
  assert_int_equal(side_report(&b->a, 1, NOT_DONE, WHY(KEPT_NOT)), 0);
  SAID(b, "failed 12 0;");

  order = make_keys(&b->a, MC, true);
  jam(b, "keys", true);
  assert_int_equal(side_key(&b->a, order, "", 0x55, 64), NO(STORE));
  assert_int_equal(mesh_identity(b->mesh, net(b, MC)), HAS(LOST));
  jam(b, "keys", false);
  assert_int_equal(side_key(&b->a, order, "", 0x55, 64), 0);
  SAID(b, "mc run;");
  assert_true(owns(b, MC, 0x55));
  assert_int_equal(mesh_identity(b->mesh, net(b, MT)), HAS(NONE));
  assert_string_equal(net(b, MT)->about.id, "");
  assert_string_equal(net(b, MT)->about.node, "");
  assert_int_equal(net(b, MT)->about.channels_count, 0);
  assert_int_equal(net(b, MC)->about.channels_count, 1);
  assert_string_equal(net(b, MC)->about.channels[0].id, "ch:0");
  UNTIL(b, shown(b, MC) == READY);
  UNTIL(b, b->c.up);
  side_attach(&b->c, MT);
  assert_int_equal(b->c.start.identity.size, 0);
  assert_int_equal(side_received(&b->c, "ch:2", true, "c:1", "Text"),
                   NO(INVALID));

  /* So it stays */

  UNTIL(b, !net(b, MT)->changed && !net(b, MT)->writing);
  layer_goes(b);
  layer_comes(b);
  UNTIL(b, mesh_keys_state(&b->mesh->keys) == MESH_KEYFILE_KNOWN &&
           b->mesh->nets.known);
  assert_int_equal(mesh_identity(b->mesh, net(b, MT)), HAS(NONE));
  assert_int_equal(net(b, MT)->about.channels_count, 0);
}

/****************************************************************************
 * Name: test_layer_lost_killed
 *
 * Description:
 *   The file of the keys written over, and the layer killed soon after: the
 *   other mesh still says that it has no identity, not that it lost one, and
 *   no channel is there without its key.  So that goes onto the flash at
 *   once, not when a record's time comes.
 *
 ****************************************************************************/

static void test_layer_lost_killed(void **state)
{
  FAR struct bench_s *b = *state;
  uint32_t order;

  begin(b);
  join(&b->a, MC, "ch:1", "01");
  attach(&b->c, MT);
  SAID(b, "mt stop;");
  identity(&b->c, MT, 0x33, OWN_NEW);
  join(&b->c, MT, "ch:2", "2");
  layer_ends(b);
  UNTIL(b, !b->a.up && !b->c.up);
  spoil(b, "keys", 60, -1);

  b->config.soon = 600000;
  layer_comes(b);
  UNTIL(b, b->info.state == IS(KEYS_LOST));
  UNTIL(b, b->a.up);
  side_attach(&b->a, MC);
  side_orders(&b->a);
  SAID(b, "mc stop;");
  order = make_keys(&b->a, MC, true);
  assert_int_equal(side_key(&b->a, order, "", 0x55, 64), 0);
  assert_int_equal(mesh_identity(b->mesh, net(b, MT)), HAS(NONE));
  UNTIL(b, !net(b, MT)->changed && !net(b, MT)->writing);
  UNTIL(b, !net(b, MC)->writing);
  layer_goes(b);
  layer_comes(b);
  UNTIL(b, mesh_keys_state(&b->mesh->keys) == MESH_KEYFILE_KNOWN &&
           b->mesh->nets.known);
  assert_int_equal(mesh_identity(b->mesh, net(b, MT)), HAS(NONE));
  assert_int_equal(net(b, MT)->about.channels_count, 0);
  assert_int_equal(mesh_identity(b->mesh, net(b, MC)), HAS(READY));
  assert_int_equal(net(b, MC)->about.channels_count, 1);
}

/****************************************************************************
 * Name: test_layer_gone_alone
 *
 * Description:
 *   A file of the keys that went away is no first start, for a mesh whose
 *   node is known: its identity is lost.  A new one goes beside what is in
 *   the file.  And a newer system's file: nothing is made, nor written.
 *
 ****************************************************************************/

static void test_layer_gone_alone(void **state)
{
  FAR struct bench_s *b = *state;
  char path[128];
  uint32_t order;

  begin(b);
  layer_ends(b);
  UNTIL(b, !b->a.up);
  snprintf(path, sizeof(path), "%s/keys", b->files);
  assert_int_equal(unlink(path), 0);
  layer_comes(b);
  UNTIL(b, quiet(b, MC, "keys-lost"));
  UNTIL(b, b->a.up);
  side_attach(&b->a, MC);
  side_orders(&b->a);
  assert_int_equal(mesh_order_keys(b->mesh, net(b, MC), false, ordered, b),
                   -EEXIST);
  order = make_keys(&b->a, MC, true);
  assert_int_equal(side_key(&b->a, order, "", 0x22, 64), 0);
  UNTIL(b, shown(b, MC) == READY);

  layer_ends(b);
  UNTIL(b, !b->a.up);
  spoil(b, "keys", 4, 9);
  layer_comes(b);
  UNTIL(b, quiet(b, MC, "keys-newer"));
  UNTIL(b, b->info.state == IS(KEYS_LOST));
  assert_int_equal(mesh_identity(b->mesh, net(b, MC)), HAS(NEWER));
  UNTIL(b, b->a.up);
  side_attach(&b->a, MC);
  assert_int_equal(mesh_order_keys(b->mesh, net(b, MC), true, ordered, b),
                   -ENOTSUP);
}

/****************************************************************************
 * Name: test_layer_channel
 *
 * Description:
 *   A channel added: its provider is given what the owner typed, for that
 *   order alone; its key is saved, then the list with it, and a text in it
 *   may come as soon as that is answered.  It is there after a restart, with
 *   its key.  Left out of the list, its key goes with it.  What the flash
 *   does not take changes nothing.
 *
 ****************************************************************************/

static void test_layer_channel(void **state)
{
  FAR struct bench_s *b = *state;
  pnut_mesh_add_channel_request_t given;
  uint32_t changes;
  uint32_t order;

  begin(b);
  memset(&given, 0, sizeof(given));
  strcpy(given.name, "#made-up-1");
  strcpy(given.key, "typed");
  strcpy(given.link, "shared");
  assert_int_equal(mesh_order_add(b->mesh, net(b, MC), &given, ordered, b),
                   0);
  assert_int_equal(mesh_order_add(b->mesh, net(b, MC), &given, ordered, b),
                   -EBUSY);
  SAID(b, "mc add 2;");
  order = 2;
  assert_int_equal(side_known_channels(&b->a, 0, order), 0);
  assert_int_equal(b->a.channels.channels_count, 1);
  assert_string_equal(b->a.channels.channels[0].channel.name, "#made-up-1");
  assert_string_equal(b->a.channels.channels[0].typed, "typed");
  assert_string_equal(b->a.channels.channels[0].link, "shared");
  assert_int_equal(side_known_channels(&b->a, 0, order + 1), NO(INVALID));

  assert_int_equal(side_key(&b->a, 1, "ch:1", 0x44, 16), NO(INVALID));
  assert_int_equal(side_key(&b->a, order, "", 0x44, 64), NO(INVALID));
  assert_int_equal(side_key(&b->a, order, "ch:1", 0x44, 16), 0);
  assert_int_equal(side_received(&b->a, "ch:1", true, "c:1", "Early"),
                   NO(INVALID));
  jam(b, MC_DIGITS ".about", true);
  assert_int_equal(side_list(&b->a, "01"), NO(STORE));
  assert_int_equal(net(b, MC)->about.channels_count, 1);
  assert_true(has_key(b, MC, "ch:1"));
  jam(b, MC_DIGITS ".about", false);
  changes = b->mesh->changes;
  assert_int_equal(side_list(&b->a, "01"), 0);
  assert_int_equal(b->mesh->changes, changes + 1);
  assert_int_equal(side_received(&b->a, "ch:1", true, "c:2", "Made up"), 0);
  SAID(b, "mc c:2 kept;");
  assert_string_equal(talk(b, "ch:1")->about.title, "#made-up-1");
  assert_true(talk(b, "ch:1")->about.public);
  assert_int_equal(side_report(&b->a, order, DONE, 0), 0);
  SAID(b, "done ;");

  /* The program is killed: what was answered is there */

  layer_goes(b);
  UNTIL(b, !b->a.up);
  layer_comes(b);
  UNTIL(b, b->a.up);
  side_attach(&b->a, MC);
  side_orders(&b->a);
  SAID(b, "mc run;");
  assert_int_equal(side_known_channels(&b->a, 0, 0), 0);
  assert_int_equal(b->a.channels.channels_count, 2);
  assert_int_equal(b->a.channels.next, 0);
  assert_string_equal(b->a.channels.channels[0].channel.name, "Public");
  assert_int_equal(b->a.channels.channels[0].key.size, 0);
  assert_string_equal(b->a.channels.channels[1].channel.id, "ch:1");
  assert_int_equal(b->a.channels.channels[1].channel.kind,
                   PNUT_MESH_CHANNEL_KIND_NAMED);
  assert_int_equal(b->a.channels.channels[1].key.size, 16);
  assert_int_equal(b->a.channels.channels[1].key.bytes[15], 0x44);

  assert_int_equal(mesh_order_remove(b->mesh, net(b, MC), "ch:1", ordered,
                                     b), 0);
  SAID(b, "mc remove 1 ch:1;");
  assert_int_equal(side_list(&b->a, "0"), 0);
  assert_false(has_key(b, MC, "ch:1"));
  assert_int_equal(side_received(&b->a, "ch:1", true, "c:3", "Late"),
                   NO(INVALID));
  assert_int_equal(side_report(&b->a, 1, NOT_DONE, WHY(BUILT_IN)), 0);
  SAID(b, "failed 9 0;");
}

/****************************************************************************
 * Name: test_layer_channel_first
 *
 * Description:
 *   The owner is the first to write in a channel they joined, and in the
 *   mesh's own: the conversation has its name, and says that anyone may read
 *   it, before anybody answers.
 *
 ****************************************************************************/

static void test_layer_channel_first(void **state)
{
  FAR struct bench_s *b = *state;

  begin(b);
  join(&b->a, MC, "ch:1", "01");
  ui_send(b, MC, "ch:1", true, "Anybody?");
  SAID(b, "mc text 3 \"Anybody?\" to ch:1;");
  UNTIL(b, strcmp(talk(b, "ch:1")->about.title, "#made-up-1") == 0);
  assert_true(talk(b, "ch:1")->about.public);
  ui_send(b, MC, "ch:0", true, "Anybody?");
  UNTIL(b, strcmp(talk(b, "ch:0")->about.title, "Public") == 0);
  assert_true(talk(b, "ch:0")->about.public);
}

/****************************************************************************
 * Name: test_layer_channels_same
 *
 * Description:
 *   A provider that lists the channels it has listed: they are on the flash,
 *   so it is answered at once, and nothing is written.  Not where they are
 *   there in part, or in another order, or called otherwise; nor where the
 *   record waits to be written anyway.
 *
 ****************************************************************************/

static void test_layer_channels_same(void **state)
{
  FAR struct bench_s *b = *state;
  uint32_t changes;
  int before;

  begin(b);
  assert_int_equal(side_list(&b->a, "012"), 0);
  UNTIL(b, !net(b, MC)->changed && !net(b, MC)->writing);
  changes = b->mesh->changes;
  hold(b);
  assert_int_equal(side_list(&b->a, "012"), 0);
  assert_int_equal(b->mesh->changes, changes);
  assert_false(net(b, MC)->writing);

  before = b->a.answers;
  side_ask_list(&b->a, "01");
  UNTIL(b, net(b, MC)->writing);
  pass(b, 20);
  assert_int_equal(b->a.answers, before);
  let_go(b);
  assert_int_equal(side_answer(&b->a, before), 0);
  assert_int_equal(net(b, MC)->about.channels_count, 2);
  assert_int_equal(side_list(&b->a, "10"), 0);
  assert_string_equal(net(b, MC)->about.channels[0].id, "ch:1");

  /* Something else of the record is not on the flash */

  net(b, MC)->nets->config.soon = 600000;
  assert_int_equal(side_own(&b->a, OWN, 0, 5555), 0);
  assert_true(net(b, MC)->changed);
  assert_int_equal(side_list(&b->a, "10"), 0);
  assert_false(net(b, MC)->changed);
}

/****************************************************************************
 * Name: test_layer_channels
 *
 * Description:
 *   The channels a page at a time, four on each; and no more than the
 *   provider said it can have.
 *
 ****************************************************************************/

static void test_layer_channels(void **state)
{
  FAR struct bench_s *b = *state;
  pnut_mesh_provider_attach_request_t in = what_it_is(MC);

  begin(b);
  assert_int_equal(side_list(&b->a, "012345678"), 0);
  assert_int_equal(side_known_channels(&b->a, 0, 0), 0);
  assert_int_equal(b->a.channels.channels_count, 4);
  assert_int_equal(b->a.channels.next, 4);
  assert_int_equal(side_known_channels(&b->a, 4, 0), 0);
  assert_string_equal(b->a.channels.channels[0].channel.id, "ch:4");
  assert_int_equal(b->a.channels.next, 8);
  assert_int_equal(side_known_channels(&b->a, 8, 0), 0);
  assert_int_equal(b->a.channels.channels_count, 1);
  assert_int_equal(b->a.channels.next, 0);
  assert_int_equal(side_known_channels(&b->a, 99, 0), 0);
  assert_int_equal(b->a.channels.channels_count, 0);

  in.channels = 2;
  assert_int_equal(side_attach_as(&b->a, &in), 0);
  assert_int_equal(side_list(&b->a, "012"), NO(INVALID));
  assert_int_equal(net(b, MC)->about.channels_count, 9);
  assert_int_equal(side_list(&b->a, "01"), 0);
}

/* A list of two channels, each with its id and its name; the answer */

static int list_two(FAR struct bench_s *b, FAR const char *id,
                    FAR const char *name, FAR const char *id2,
                    FAR const char *name2)
{
  pnut_mesh_provider_channels_request_t in;
  int before = b->a.answers;

  memset(&in, 0, sizeof(in));
  in.channels_count = 2;
  strcpy(in.channels[0].id, id);
  strcpy(in.channels[0].name, name);
  strcpy(in.channels[1].id, id2);
  strcpy(in.channels[1].name, name2);
  assert_int_equal(pnut_mesh_provider_channels(&b->a.client, &in, 0,
                                               side_done, &b->a), 0);
  return side_answer(&b->a, before);
}

/****************************************************************************
 * Name: test_layer_channels_hidden
 *
 * Description:
 *   A channel listed with a name that nobody can read is refused, and the
 *   list with it: a new one, and one known here by another name or by none,
 *   so that two lists do not bring it either.  Not one that had that name
 *   before, nor one without a name, which may get one that can be read.
 *   Each channel of a list is looked at, and its name held against its own,
 *   by its id.
 *
 ****************************************************************************/

static void test_layer_channels_hidden(void **state)
{
  static const char hidden[] = "Ra\xe2\x80\xaein";
  static FAR const char *const names[] =
  {
    hidden, "", hidden, "Rain", hidden, "", hidden, hidden, "Rain"
  };

  static const bool taken[] =
  {
    false, true, false, true, false, true, false, true, true
  };

  FAR struct bench_s *b = *state;
  pnut_mesh_provider_channels_request_t in;
  int before;
  int i;

  begin(b);
  memset(&in, 0, sizeof(in));
  in.channels_count = 1;
  strcpy(in.channels[0].id, "ch:3");
  for (i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++)
    {
      strcpy(in.channels[0].name, names[i]);
      if (i == 7)
        {
          strcpy(net(b, MC)->about.channels[0].name, hidden);
        }

      before = b->a.answers;
      assert_int_equal(pnut_mesh_provider_channels(&b->a.client, &in, 0,
                                                   side_done, &b->a), 0);
      assert_int_equal(side_answer(&b->a, before),
                       taken[i] ? 0 : NO(INVALID));
    }

  assert_string_equal(net(b, MC)->about.channels[0].name, "Rain");

  /* Only ch:3 is known, and has such a name: it comes first; its name is
   * given to another in its place; and it comes second
   */

  strcpy(net(b, MC)->about.channels[0].name, hidden);
  assert_int_equal(list_two(b, "ch:3", hidden, "ch:4", hidden), NO(INVALID));
  assert_int_equal(list_two(b, "ch:4", hidden, "ch:3", "Rain"), NO(INVALID));
  assert_int_equal(list_two(b, "ch:4", "Rain", "ch:3", hidden), 0);
  assert_int_equal(net(b, MC)->about.channels_count, 2);
}

/****************************************************************************
 * Name: test_layer_channel_goes
 *
 * Description:
 *   The provider goes as a channel is added: whoever waits hears it, and a
 *   key whose channel is not in the list goes from the file, now or at the
 *   layer's next start.
 *
 ****************************************************************************/

static void test_layer_channel_goes(void **state)
{
  static const pnut_mesh_add_channel_request_t given;
  FAR struct bench_s *b = *state;
  pnut_mesh_provider_attach_request_t in = what_it_is(MC);

  begin(b);
  assert_int_equal(mesh_order_add(b->mesh, net(b, MC), &given, ordered, b),
                   0);
  SAID(b, "mc add 2;");
  assert_int_equal(side_key(&b->a, 2, "ch:1", 0x44, 16), 0);
  assert_true(has_key(b, MC, "ch:1"));
  side_leave(&b->a);
  SAID(b, "gone;");
  assert_false(has_key(b, MC, "ch:1"));

  /* While its key is being saved */

  attach(&b->a, MC);
  SAID(b, "mc run;");
  assert_int_equal(mesh_order_add(b->mesh, net(b, MC), &given, ordered, b),
                   0);
  SAID(b, "mc add 3;");
  hold(b);
  side_ask_key(&b->a, 3, "ch:3", 0x44, 16);
  UNTIL(b, net(b, MC)->saving == 1);
  side_leave(&b->a);
  SAID(b, "gone;");
  let_go(b);
  UNTIL(b, net(b, MC)->saving == 0);
  assert_false(has_key(b, MC, "ch:3"));

  /* While the list with it is: then it is joined, though nobody waits */

  attach(&b->a, MC);
  SAID(b, "mc run;");
  assert_int_equal(mesh_order_add(b->mesh, net(b, MC), &given, ordered, b),
                   0);
  SAID(b, "mc add 4;");
  assert_int_equal(side_key(&b->a, 4, "ch:7", 0x44, 16), 0);
  hold(b);
  side_ask_list(&b->a, "07");
  UNTIL(b, net(b, MC)->list != NULL);
  side_leave(&b->a);
  SAID(b, "gone;");
  side_connect(&b->a);
  assert_int_equal(side_attach_as(&b->a, &in), NO(NOT_YET));
  let_go(b);
  side_attach(&b->a, MC);
  side_orders(&b->a);
  SAID(b, "mc run;");
  assert_int_equal(net(b, MC)->about.channels_count, 2);
  assert_true(has_key(b, MC, "ch:7"));

  /* The layer is killed between the two */

  assert_int_equal(mesh_order_add(b->mesh, net(b, MC), &given, ordered, b),
                   0);
  SAID(b, "mc add 5;");
  assert_int_equal(side_key(&b->a, 5, "ch:5", 0x44, 16), 0);
  layer_goes(b);
  layer_comes(b);
  UNTIL(b, mesh_keys_state(&b->mesh->keys) == MESH_KEYFILE_KNOWN &&
           b->mesh->nets.known);
  assert_true(owns(b, MC, 0x11));
  assert_false(has_key(b, MC, "ch:5"));
}

/****************************************************************************
 * Name: test_layer_record_lost
 *
 * Description:
 *   The record of what a mesh is and its channels does not read, or is not
 *   there: the channels are known by their keys, without a name, and nobody
 *   is told of them before the provider lists them again; and no key goes.
 *
 ****************************************************************************/

static void test_layer_record_lost(void **state)
{
  static const pnut_mesh_add_channel_request_t given;
  FAR struct bench_s *b = *state;
  char path[128];
  int round;

  begin(b);
  join(&b->a, MC, "ch:1", "01");
  join(&b->a, MC, "ch:2", "012");
  for (round = 0; round < 2; round++)
    {
      layer_ends(b);
      UNTIL(b, !b->a.up);
      snprintf(path, sizeof(path), "%s/" MC_DIGITS ".about", b->files);
      assert_int_equal(round == 0 ? truncate(path, 20) : unlink(path), 0);

      layer_comes(b);
      UNTIL(b, b->mesh->nets.known);
      assert_null(net(b, MC));
      UNTIL(b, b->a.up);
      side_attach(&b->a, MC);
      assert_int_equal(b->a.start.identity.bytes[0], 0x11);
      side_orders(&b->a);
      SAID(b, "mc run;");
      assert_int_equal(side_known_channels(&b->a, 0, 0), 0);
      assert_int_equal(b->a.channels.channels_count, 2);
      assert_string_equal(b->a.channels.channels[0].channel.id, "ch:1");
      assert_string_equal(b->a.channels.channels[0].channel.name, "");
      assert_int_equal(b->a.channels.channels[0].channel.kind,
                       PNUT_MESH_CHANNEL_KIND_PRIVATE);
      assert_int_equal(b->a.channels.channels[1].key.size, 16);
      assert_int_equal(side_received(&b->a, "ch:1", true, "c:1", "Early"),
                       NO(INVALID));

      /* Nor the key of one that was being added */

      assert_int_equal(mesh_order_add(b->mesh, net(b, MC), &given, ordered,
                                      b), 0);
      SAID(b, "mc add 1;");
      assert_int_equal(side_key(&b->a, 1, "ch:3", 0x44, 16), 0);
      assert_int_equal(side_report(&b->a, 1, NOT_DONE, WHY(KEPT_NOT)), 0);
      SAID(b, "failed 12 0;");
      assert_true(has_key(b, MC, "ch:3"));

      assert_int_equal(side_list(&b->a, "012"), 0);
      assert_false(has_key(b, MC, "ch:3"));
      assert_true(has_key(b, MC, "ch:1"));
      assert_true(has_key(b, MC, "ch:2"));
      assert_int_equal(side_received(&b->a, "ch:1", true, "c:1", "Now"), 0);
      SAID(b, "mc c:1 kept;");
      assert_string_equal(talk(b, "ch:1")->about.title, "#made-up-1");
    }
}

/****************************************************************************
 * Name: test_layer_names_lost
 *
 * Description:
 *   The record lost, and with it what its channels are: their conversations
 *   keep their names, and that anyone may read them, though the provider
 *   lists them as it was told them, and after a restart; and texts are taken
 *   in them all the same.
 *
 ****************************************************************************/

static void as_it_was(FAR struct bench_s *b, uint32_t texts)
{
  UNTIL(b, talk(b, "ch:1") != NULL && talk(b, "ch:1")->count == texts);
  pass(b, 100);
  assert_string_equal(talk(b, "ch:1")->about.title, "#made-up-1");
  assert_true(talk(b, "ch:1")->about.public);
}

static void test_layer_names_lost(void **state)
{
  FAR struct bench_s *b = *state;
  pnut_mesh_provider_channels_request_t in;
  char path[128];
  int before;

  begin(b);
  join(&b->a, MC, "ch:1", "01");
  assert_int_equal(side_received(&b->a, "ch:1", true, "c:1", "Before"), 0);
  as_it_was(b, 1);
  layer_ends(b);
  UNTIL(b, !b->a.up);
  snprintf(path, sizeof(path), "%s/" MC_DIGITS ".about", b->files);
  assert_int_equal(unlink(path), 0);
  layer_comes(b);
  UNTIL(b, b->a.up);
  side_attach(&b->a, MC);
  side_orders(&b->a);
  as_it_was(b, 1);

  /* The provider gives back what it was told */

  assert_int_equal(side_known_channels(&b->a, 0, 0), 0);
  assert_int_equal(b->a.channels.channels_count, 1);
  memset(&in, 0, sizeof(in));
  in.channels_count = 2;
  strcpy(in.channels[0].id, "ch:0");
  strcpy(in.channels[0].name, "Public");
  in.channels[1] = b->a.channels.channels[0].channel;
  assert_string_equal(in.channels[1].name, "");
  before = b->a.answers;
  assert_int_equal(pnut_mesh_provider_channels(&b->a.client, &in, 0,
                                               side_done, &b->a), 0);
  assert_int_equal(side_answer(&b->a, before), 0);
  assert_true(net(b, MC)->listed);
  as_it_was(b, 1);
  assert_int_equal(side_received(&b->a, "ch:1", true, "c:2", "After"), 0);
  as_it_was(b, 2);
  UNTIL(b, shown(b, MC) == READY);
  ui_send(b, MC, "ch:1", true, "Ours");
  as_it_was(b, 3);

  layer_goes(b);
  UNTIL(b, !b->a.up);
  layer_comes(b);
  UNTIL(b, b->a.up);
  side_attach(&b->a, MC);
  side_orders(&b->a);
  UNTIL(b, shown(b, MC) == READY);
  assert_int_equal(side_received(&b->a, "ch:1", true, "c:3", "Later"), 0);
  as_it_was(b, 4);
  assert_true(has_key(b, MC, "ch:1"));
}

/****************************************************************************
 * Name: test_layer_nodes
 *
 * Description:
 *   A node heard is only that; one the owner writes to, or that wrote to
 *   them and was kept, is talked with; and a contact's is kept, heard or
 *   not, of which its provider hears.  All of it is there after a restart,
 *   Contacts away.
 *
 ****************************************************************************/

static void test_layer_nodes(void **state)
{
  FAR struct bench_s *b = *state;
  uint32_t changes;
  char other[100];

  begin(b);
  UNTIL(b, !net(b, MC)->changed && !net(b, MC)->writing);
  assert_null(b->mesh->nets.timer);
  changes = b->mesh->changes;
  contacts_say(b, BOB, NULL);
  SAID(b, "mc nodes;");
  assert_int_equal(b->mesh->changes, changes + 1);
  assert_non_null(b->mesh->nets.timer);
  assert_string_equal(side_known(&b->a), "0b*");
  UNTIL(b, b->info.changes == changes + 1);
  assert_int_equal(b->info.heard, 0);
  assert_int_equal(side_heard(&b->a, ADA, "Made Up Name"), 0);
  assert_string_equal(side_known(&b->a), "0b* 0a");
  UNTIL(b, b->info.heard == 1);

  ui_send(b, MC, EVE, false, "Text");
  SAID(b, "mc text 2 \"Text\" to 0e23;");
  assert_string_equal(side_known(&b->a), "0b* 0a 0e*");

  /* A text that Messages cannot write is no reason to keep a node */

  snprintf(other, sizeof(other), "%s-away", b->store);
  assert_int_equal(rename(b->store, other), 0);
  assert_int_equal(side_received(&b->a, ADA, false, "d:1", "Lost"), 0);
  SAID(b, "mc d:1 not kept;");
  assert_string_equal(side_known(&b->a), "0b* 0a 0e*");
  assert_int_equal(rename(other, b->store), 0);
  assert_int_equal(side_received(&b->a, "ch:0", true, "c:1", "Kept"), 0);
  SAID(b, "mc c:1 kept;");
  assert_int_equal(net(b, MC)->nodes.count, 3);
  assert_int_equal(side_received(&b->a, ADA, false, "d:2", "Kept"), 0);
  SAID(b, "mc d:2 kept;");
  assert_string_equal(side_known(&b->a), "0b* 0a* 0e*");
  assert_int_equal(mesh_nodes_find(&net(b, MC)->nodes, ADA)->node.hops, 2);
  assert_int_equal(mesh_nodes_find(&net(b, MC)->nodes, ADA)->announced,
                   5000);

  contacts_goes(b);
  layer_ends(b);
  UNTIL(b, !b->a.up);
  b->info.heard = 0;
  layer_comes(b);
  UNTIL(b, b->info.heard == 1);   /* Not 0b nor 0e, never heard */
  UNTIL(b, b->a.up);
  side_attach(&b->a, MC);
  side_orders(&b->a);
  SAID(b, "mc run;");
  pass(b, 50);
  assert_string_equal(side_known(&b->a), "0b* 0a* 0e*");

  /* Contacts comes with another node in place of that one */

  b->ids[0] = EVE;
  contacts_comes(b);
  SAID(b, "mc nodes;");
  assert_string_equal(side_known(&b->a), "0a* 0e*");
}

/****************************************************************************
 * Name: test_layer_nodes_late
 *
 * Description:
 *   The contacts are read before a mesh's nodes are: they wait for that, and
 *   each node is there once, with all that was known of it.
 *
 ****************************************************************************/

static void test_layer_nodes_late(void **state)
{
  FAR struct bench_s *b = *state;

  begin(b);
  assert_int_equal(side_heard(&b->a, ADA, "Made Up Name"), 0);
  assert_int_equal(side_heard(&b->a, BOB, "Made Up Too"), 0);
  layer_ends(b);
  UNTIL(b, !b->a.up);

  /* The worker has the records to read, then this, then the nodes */

  layer_comes(b);
  hold(b);
  UNTIL(b, b->mesh->nets.known);
  contacts_say(b, BOB, EVE);
  pass(b, 100);
  assert_false(net(b, MC)->loaded);
  assert_int_equal(net(b, MC)->nodes.count, 0);
  let_go(b);
  UNTIL(b, net(b, MC)->loaded);
  UNTIL(b, b->a.up);
  side_attach(&b->a, MC);
  UNTIL(b, net(b, MC)->nodes.count == 3);
  assert_string_equal(side_known(&b->a), "0a 0b* 0e*");
  assert_string_equal(mesh_nodes_find(&net(b, MC)->nodes, BOB)->node.name,
                      "Made Up Too");
}

/****************************************************************************
 * Name: test_layer_bounds
 *
 * Description:
 *   The numbers a provider says are a stranger's: those that cannot be are
 *   taken as not said, a time that no calendar has as not known.
 *
 ****************************************************************************/

static void test_layer_bounds(void **state)
{
  FAR struct bench_s *b = *state;
  FAR const pnut_mesh_node_record_t *node;
  pnut_mesh_provider_heard_request_t heard;
  pnut_mesh_provider_received_request_t text;
  int before;
  int i;

  /* The most and the least that is said, then one past each */

  static const uint32_t hops[] =
  {
    255, 0, 256, UINT32_MAX
  };

  static const int32_t rssi[] =
  {
    50, -200, 51, -201
  };

  static const int32_t snr[] =
  {
    10000, -10000, 10001, -10001
  };

  static const int64_t times[] =
  {
    253402300799, 0, 253402300800, -1
  };

  bool good;

  begin(b);
  for (i = 0; i < 4; i++)
    {
      good = i < 2;
      memset(&heard, 0, sizeof(heard));
      strcpy(heard.id, ADA);
      heard.id[2]        = '0' + i;
      heard.has_hops     = true;
      heard.hops         = hops[i];
      heard.has_rssi_dbm = true;
      heard.rssi_dbm     = rssi[i];
      heard.has_snr_cdb  = true;
      heard.snr_cdb      = snr[i];
      heard.announced    = times[i];
      before = b->a.answers;
      assert_int_equal(pnut_mesh_provider_heard(&b->a.client, &heard, 0,
                                                side_done, &b->a), 0);
      assert_int_equal(side_answer(&b->a, before), 0);
      node = mesh_nodes_find(&net(b, MC)->nodes, heard.id);
      assert_non_null(node);
      assert_int_equal(node->node.has_hops, good);
      assert_int_equal(node->node.has_rssi_dbm, good);
      assert_int_equal(node->node.has_snr_cdb, good);
      assert_int_equal(node->announced, good ? times[i] : 0);

      memset(&text, 0, sizeof(text));
      strcpy(text.peer, heard.id);
      sprintf(text.key, "d:%d", i);
      strcpy(text.text, "Text");
      text.has_hops = true;
      text.hops     = hops[i];
      text.sent     = times[i];
      before = b->a.answers;
      assert_int_equal(pnut_mesh_provider_received(&b->a.client, &text, 0,
                                                   side_done, &b->a), 0);
      assert_int_equal(side_answer(&b->a, before), 0);
      UNTIL(b, strstr(b->said, text.key) != NULL);
      assert_int_equal(b->mesh->carry.out.deliver.has_hops, good);
      assert_int_equal(b->mesh->carry.out.deliver.sent,
                       good ? times[i] : 0);
      assert_int_equal(side_own(&b->a, OWN, 0, times[i]), 0);
      assert_int_equal(net(b, MC)->about.text_last,
                       good ? times[i] : 0);
    }

  b->said[0] = '\0';
  assert_int_equal(mesh_order_advert(b->mesh, net(b, MC), true, ordered, b),
                   0);
  SAID(b, "mc advertise 2 near;");
  assert_int_equal(side_report(&b->a, 2, ON_AIR, 0), 0);
  SAID(b, "");
  assert_int_equal(side_report(&b->a, 2, NOT_DONE, WHY(AIR_TIME)), 0);
  SAID(b, "failed 3 3600;");
}

/****************************************************************************
 * Name: test_layer_limit
 *
 * Description:
 *   The owner's name takes room in a channel's text, which only the provider
 *   can tell: Messages has the limit it told last, on the same connection,
 *   and Attach's again where it tells none.  A provider that comes back has
 *   the one from before until it tells its own, but never more than Attach
 *   says.
 *
 ****************************************************************************/

static void test_layer_limit(void **state)
{
  FAR struct bench_s *b = *state;
  pnut_mesh_provider_attach_request_t in = what_it_is(MC);
  uint64_t text;

  begin(b);
  text = ui_send(b, MC, ADA, false, "Text");
  SAID(b, "mc text 2 \"Text\" to 0a23;");
  assert_int_equal(side_own(&b->a, OWN, 120, 0), 0);
  UNTIL(b, transport(b, MC)->group.max == 120);
  assert_int_equal(shown(b, MC), READY);
  assert_int_equal(is(b, text), SENDING);

  side_attach(&b->a, MC);
  assert_int_equal(net(b, MC)->about.group_max, 120);
  assert_int_equal(side_own(&b->a, OWN, 0, 0), 0);
  UNTIL(b, transport(b, MC)->group.max == 150);
  assert_int_equal(transport(b, MC)->direct.max, 160);
  in.group.max = 100;
  assert_int_equal(side_attach_as(&b->a, &in), 0);
  UNTIL(b, transport(b, MC)->group.max == 100);
  in.has_group = false;
  assert_int_equal(side_attach_as(&b->a, &in), 0);
  UNTIL(b, !transport(b, MC)->has_group);
  assert_int_equal(side_own(&b->a, OWN, 90, 0), 0);
  pass(b, 50);
  assert_false(transport(b, MC)->has_group);
}

/****************************************************************************
 * Name: test_layer_own
 *
 * Description:
 *   What a provider says of the owner's node is a stranger's word: no more
 *   room in a channel's text than Attach said there is; and the id written
 *   short, which goes onto the topic, is a piece of the id, or it could be a
 *   name.
 *
 ****************************************************************************/

static void test_layer_own(void **state)
{
  FAR struct bench_s *b = *state;
  pnut_mesh_provider_own_node_request_t in;

  begin(b);
  assert_int_equal(side_own(&b->a, OWN, 120, 0), 0);
  UNTIL(b, transport(b, MC)->group.max == 120);
  assert_int_equal(side_own(&b->a, OWN, 200, 0), 0);
  UNTIL(b, transport(b, MC)->group.max != 120);
  assert_int_equal(transport(b, MC)->group.max, 150);
  assert_int_equal(net(b, MC)->about.group_max, 150);

  memset(&in, 0, sizeof(in));
  strcpy(in.id, OWN_NEW);
  strcpy(in.name, "Made Up Name");
  strcpy(in.node, "Made Up");
  assert_int_equal(side_own_as(&b->a, &in), NO(INVALID));
  strcpy(in.node, "7F23");
  assert_int_equal(side_own_as(&b->a, &in), NO(INVALID));
  assert_string_equal(net(b, MC)->about.id, OWN);
  strcpy(in.node, "C423");
  assert_int_equal(side_own_as(&b->a, &in), 0);
  UNTIL(b, strcmp(b->info.node, "C423") == 0);
  strcpy(in.node, "3210");
  assert_int_equal(side_own_as(&b->a, &in), 0);
  UNTIL(b, strcmp(b->info.node, "3210") == 0);
  strcpy(in.node, "32100");
  assert_int_equal(side_own_as(&b->a, &in), NO(INVALID));
  in.node[0] = '\0';
  assert_int_equal(side_own_as(&b->a, &in), 0);
  UNTIL(b, b->info.node[0] == '\0');
}

/****************************************************************************
 * Name: test_layer_again
 *
 * Description:
 *   The layer's program dies and starts again: Messages keeps what is queued
 *   and marks what was under way; its transport is there again before its
 *   provider is, as it was described last; and the provider finds what it
 *   told, though the program was given no time to write.
 *
 ****************************************************************************/

static void test_layer_again(void **state)
{
  FAR struct bench_s *b = *state;
  uint64_t one;
  uint64_t two;

  begin(b);
  assert_int_equal(side_own(&b->a, OWN, 120, 7777), 0);
  one = ui_send(b, MC, ADA, false, "Text");
  SAID(b, "mc text 2 \"Text\" to 0a23;");
  UNTIL(b, !net(b, MC)->changed && !net(b, MC)->writing);
  side_leave(&b->a);
  layer_goes(b);
  UNTIL(b, is(b, one) == UNCONFIRMED);
  two = ui_send(b, MC, ADA, false, "Next");
  assert_int_equal(is(b, two), QUEUED);

  layer_comes(b);
  UNTIL(b, transport(b, MC) != NULL && b->mesh->radio.known);
  pass(b, 50);
  assert_int_equal(shown(b, MC), WAITING);
  assert_int_equal(transport(b, MC)->group.max, 120);
  assert_int_equal(is(b, two), QUEUED);

  attach(&b->a, MC);
  assert_int_equal(b->a.start.text_last, 7777);
  assert_int_equal(b->a.start.identity.size, 64);
  SAID(b, "mc run;mc text 1 \"Next\" to 0a23;");
}

/****************************************************************************
 * Name: test_layer_topic
 *
 * Description:
 *   The topic at most so often, whatever is heard, and the last word of it
 *   always; nothing for a node that was only heard again.
 *
 ****************************************************************************/

static void test_layer_topic(void **state)
{
  FAR struct bench_s *b = *state;
  char id[PNUT_NODE_ID_MAX] = ADA;
  uint32_t changes;
  int infos;
  int i;

  b->config.topic = 150;
  begin(b);
  pass(b, 200);
  b->closest = UINT64_MAX;
  infos      = b->infos;
  changes    = b->info.changes;
  for (i = 0; i < 8; i++)
    {
      id[1] = (char)('0' + i);
      assert_int_equal(side_heard(&b->a, id, "Made Up"), 0);
    }

  UNTIL(b, b->info.heard == 8);
  assert_int_equal(b->info.changes, changes + 8);
  assert_in_range(b->infos - infos, 1, 3);
  assert_true(nameless(&b->info));
  pass(b, 200);
  infos = b->infos;
  assert_int_equal(side_heard(&b->a, id, "Made Up"), 0);
  assert_int_equal(side_heard(&b->a, id, ""), 0);
  attach(&b->c, MT);
  pass(b, 200);
  assert_int_equal(b->infos, infos);
  b->told = 901;
  assert_int_equal(side_own(&b->a, OWN, 0, 0), 0);
  UNTIL(b, b->infos == infos + 1);
  assert_int_equal(b->info.changes, changes + 9);
  assert_true(b->closest >= 140);
}

/****************************************************************************
 * Name: test_layer_crashes
 *
 * Description:
 *   A provider that goes five times in ten minutes is told in the log, once
 *   in as long; five times in more is no matter.
 *
 ****************************************************************************/

static void test_layer_crashes(void **state)
{
  FAR struct bench_s *b = *state;
  uint64_t warned;
  int i;

  everybody(b);
  for (i = 0; i < 9; i++)
    {
      attach(&b->a, MC);
      side_leave(&b->a);
      UNTIL(b, !mesh_link_attached(&b->mesh->link, MC));
      pass(b, 10);
      g_ahead += 150001;          /* Four of these are ten minutes */
      assert_int_equal(net(b, MC)->warned, 0);
    }

  g_ahead += 600000;
  for (i = 0; i < 5; i++)
    {
      assert_int_equal(net(b, MC)->warned, 0);
      attach(&b->a, MC);
      side_leave(&b->a);
      UNTIL(b, !mesh_link_attached(&b->mesh->link, MC));
      pass(b, 10);
      g_ahead += 149000;
    }

  warned = net(b, MC)->warned;
  assert_true(warned != 0);
  attach(&b->a, MC);
  side_leave(&b->a);
  UNTIL(b, !mesh_link_attached(&b->mesh->link, MC));
  pass(b, 10);
  assert_true(net(b, MC)->warned == warned);
  g_ahead += 600000;
  for (i = 0; i < 5; i++)
    {
      assert_true(net(b, MC)->warned == warned);
      attach(&b->a, MC);
      side_leave(&b->a);
      UNTIL(b, !mesh_link_attached(&b->mesh->link, MC));
      pass(b, 10);
    }

  assert_true(net(b, MC)->warned > warned);
}

/****************************************************************************
 * Name: test_layer_twins
 *
 * Description:
 *   Two ids whose files have the same name: the first that attached has
 *   them, and the other is refused, after a restart too.
 *
 ****************************************************************************/

static void test_layer_twins(void **state)
{
  FAR struct bench_s *b = *state;
  pnut_mesh_provider_attach_request_t in = what_it_is(TWIN_B);

  everybody(b);
  attach(&b->a, TWIN_A);
  side_connect(&b->c);
  assert_int_equal(side_attach_as(&b->c, &in), NO(BAD_ID));
  assert_int_equal(b->mesh->nets.count, 1);
  layer_ends(b);
  UNTIL(b, !b->a.up && !b->c.up);
  layer_comes(b);
  UNTIL(b, b->mesh->nets.known &&
           mesh_keys_state(&b->mesh->keys) == MESH_KEYFILE_KNOWN);
  UNTIL(b, b->c.up);
  UNTIL(b, pnut_client_connected(b->mesh->who.services.client));
  assert_int_equal(side_attach_as(&b->c, &in), NO(BAD_ID));
}

/****************************************************************************
 * Name: test_layer_one_each
 *
 * Description:
 *   Each program has one connection to the providers' service, as the
 *   program sets it: one that closes its own and makes another gets in.
 *
 ****************************************************************************/

static void test_layer_one_each(void **state)
{
  FAR struct bench_s *b = *state;
  int i;

  b->config.percaller = 1;
  begin(b);
  b->c.open = true;
  assert_int_equal(pnut_mesh_provider_connect(b->loop, MESH_PROVIDER,
                                              side_state, &b->c,
                                              &b->c.client), 0);
  pass(b, 50);
  assert_false(b->c.up);
  side_leave(&b->c);
  for (i = 0; i < 3; i++)
    {
      side_leave(&b->a);
      attach(&b->a, MC);
      SAID(b, "mc run;");
    }

  UNTIL(b, shown(b, MC) == READY);
}

/****************************************************************************
 * Name: test_layer_ends
 *
 * Description:
 *   The program is asked to stop: what is not on the flash is written then,
 *   the nodes too, whose time was minutes away.  The topic's last word is no
 *   mesh's, though it said so much a moment before: whoever reads it later
 *   gets that.
 *
 ****************************************************************************/

static void test_layer_ends(void **state)
{
  FAR struct bench_s *b = *state;
  char path[128];
  struct stat st;

  b->config.soon = 60000;
  begin(b);
  snprintf(path, sizeof(path), "%s/" MC_DIGITS ".nodes", b->files);
  assert_int_equal(side_heard(&b->a, ADA, "Made Up"), 0);
  assert_int_equal(side_own(&b->a, OWN, 0, 8888), 0);
  pass(b, 100);
  assert_int_equal(stat(path, &st), -1);
  UNTIL(b, b->info.heard == 1 && b->info.state == IS(ON));
  b->mesh->config.topic = 60000;
  layer_ends(b);
  assert_int_equal(stat(path, &st), 0);

  UNTIL(b, b->info.state == IS(STARTING));
  assert_string_equal(b->info.mesh, "");
  assert_string_equal(b->info.node, "");
  assert_int_equal(b->info.heard, 0);
  UNTIL(b, !b->a.up);
  layer_comes(b);
  UNTIL(b, b->a.up);
  side_attach(&b->a, MC);
  assert_int_equal(b->a.start.text_last, 8888);
  side_orders(&b->a);
  assert_string_equal(side_known(&b->a), "0a");
}

/****************************************************************************
 * Name: test_layer_meshcore
 *
 * Description:
 *   The real provider (mc.c) in the place of the test's, with a Radio that
 *   only opens: it waits for the order to make the owner's keys, tells its
 *   node and the public channel, runs once it is chosen, joins a channel by
 *   its name and leaves it, and finds all of it when the layer starts again.
 *
 ****************************************************************************/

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

static const struct pnut_radio_handlers_s g_lora =
{
  .open = lora_open
};

static void test_layer_meshcore(void **state)
{
  FAR struct bench_s *b = *state;
  pnut_mesh_add_channel_request_t given;
  FAR struct mc_s *mc = calloc(1, sizeof(*mc));
  struct mc_config_s config;
  char own[PNUT_NODE_ID_MAX];
  char joined[32];

  assert_non_null(mc);
  everybody(b);
  assert_int_equal(pnut_radio_serve(b->loop, "radio", 2, &g_lora, b,
                                    &b->lora), 0);
  b->caller = MC;
  memset(&config, 0, sizeof(config));
  config.nodes  = b->config.nodes;
  config.second = 20;
  mc_init(mc, &config);
  mc->module.loop  = b->loop;
  mc->module.level = PNUT_LOG_WARNING;
  assert_int_equal(mc->module.start(&mc->module, b->loop), 0);

  UNTIL(b, quiet(b, MC, "off"));
  assert_int_equal(mesh_identity(b->mesh, net(b, MC)), HAS(NONE));
  assert_int_equal(mesh_order_keys(b->mesh, net(b, MC), false, ordered, b),
                   0);
  SAID(b, "done ;");
  assert_int_equal(mesh_identity(b->mesh, net(b, MC)), HAS(READY));
  strcpy(own, net(b, MC)->about.id);
  assert_int_equal(strlen(own), 64);
  assert_int_equal(strlen(net(b, MC)->about.name), 6);
  UNTIL(b, net(b, MC)->about.channels_count == 1);
  assert_int_equal(net(b, MC)->about.channels[0].kind,
                   PNUT_MESH_CHANNEL_KIND_PUBLIC);

  confirm(b, "EU868");
  radio_says(b, "EU868", false, "");
  choose(b, MC);
  UNTIL(b, shown(b, MC) == READY);
  UNTIL(b, b->info.state == IS(ON));
  assert_string_equal(b->info.node, net(b, MC)->about.node);

  memset(&given, 0, sizeof(given));
  strcpy(given.name, "#made-up");
  assert_int_equal(mesh_order_add(b->mesh, net(b, MC), &given, ordered, b),
                   0);
  UNTIL(b, b->said[0] != '\0');
  assert_int_equal(net(b, MC)->about.channels_count, 2);
  sprintf(joined, "done %s;", net(b, MC)->about.channels[1].id);
  SAID(b, joined);
  assert_true(has_key(b, MC, net(b, MC)->about.channels[1].id));
  assert_int_equal(mesh_order_add(b->mesh, net(b, MC), &given, ordered, b),
                   0);
  SAID(b, joined);
  assert_int_equal(mesh_order_remove(b->mesh, net(b, MC),
                                     net(b, MC)->about.channels[0].id,
                                     ordered, b), 0);
  SAID(b, "failed 9 0;");

  layer_ends(b);
  UNTIL(b, shown(b, MC) == WAITING);
  layer_comes(b);
  UNTIL(b, shown(b, MC) == READY);
  assert_string_equal(net(b, MC)->about.id, own);
  assert_int_equal(net(b, MC)->about.channels_count, 2);
  assert_int_equal(mc->nchannels, 2);
  assert_int_equal(mesh_order_remove(b->mesh, net(b, MC),
                                     net(b, MC)->about.channels[1].id,
                                     ordered, b), 0);
  SAID(b, "done ;");
  assert_int_equal(net(b, MC)->about.channels_count, 1);
  assert_null(mesh_keys_channel(&b->mesh->keys, MC, 0));

  assert_int_equal(mesh_order_keys(b->mesh, net(b, MC), true, ordered, b),
                   0);
  SAID(b, "done ;");
  assert_string_not_equal(net(b, MC)->about.id, own);
  UNTIL(b, shown(b, MC) == READY);
  choose(b, "off");
  UNTIL(b, quiet(b, MC, "off"));
  UNTIL(b, !b->heard.open);

  mc->module.stop(&mc->module, b->loop);
  pnut_radio_close(&b->lora);
  pass(b, 50);
  mc_deinit(mc);
  free(mc);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

#define LAYER_TEST(name) \
  cmocka_unit_test_setup_teardown(name, bench_setup, bench_teardown)

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_mesh_folder, lay_setup,
                                    lay_teardown),
    cmocka_unit_test_setup_teardown(test_mesh_no_folder, lay_setup,
                                    lay_teardown),
    LAYER_TEST(test_layer_first),
    LAYER_TEST(test_layer_unsure),
    LAYER_TEST(test_layer_no_radio),
    LAYER_TEST(test_layer_late),
    LAYER_TEST(test_layer_goes),
    LAYER_TEST(test_layer_goes_crossing),
    LAYER_TEST(test_layer_goes_early),
    LAYER_TEST(test_layer_twice),
    LAYER_TEST(test_layer_chosen),
    LAYER_TEST(test_layer_two),
    LAYER_TEST(test_layer_two_full),
    LAYER_TEST(test_layer_airplane),
    LAYER_TEST(test_layer_radio_lost),
    LAYER_TEST(test_layer_settings),
    LAYER_TEST(test_layer_renewed),
    LAYER_TEST(test_layer_lost),
    LAYER_TEST(test_layer_lost_killed),
    LAYER_TEST(test_layer_gone_alone),
    LAYER_TEST(test_layer_channel),
    LAYER_TEST(test_layer_channel_first),
    LAYER_TEST(test_layer_channels),
    LAYER_TEST(test_layer_channels_hidden),
    LAYER_TEST(test_layer_channels_same),
    LAYER_TEST(test_layer_channel_goes),
    LAYER_TEST(test_layer_record_lost),
    LAYER_TEST(test_layer_names_lost),
    LAYER_TEST(test_layer_nodes),
    LAYER_TEST(test_layer_nodes_late),
    LAYER_TEST(test_layer_bounds),
    LAYER_TEST(test_layer_limit),
    LAYER_TEST(test_layer_own),
    LAYER_TEST(test_layer_again),
    LAYER_TEST(test_layer_topic),
    LAYER_TEST(test_layer_crashes),
    LAYER_TEST(test_layer_twins),
    LAYER_TEST(test_layer_one_each),
    LAYER_TEST(test_layer_ends),
    LAYER_TEST(test_layer_meshcore),
  };

  return cmocka_run_group_tests_name("mesh", tests, NULL, NULL);
}
