/****************************************************************************
 * pnut-os/tests/unit/mc_bench.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The MeshCore provider on a bench (mc_bench.h) */

/****************************************************************************
 * Included Files
 ****************************************************************************/

/* memmem() */

#ifndef _GNU_SOURCE
#  define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <semaphore.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#include <pnut/timer.h>

#include "mc_advert.h"
#include "mc_bench.h"
#include "mc_crypt.h"
#include "mc_text.h"
#include "mc_vectors.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define TURN_MS     2             /* The loop runs so long between looks */
#define SECOND      200           /* mc.c's, in ms: its waits */
#define OTHERS      7             /* Another radio's number on the air */

/****************************************************************************
 * Public Data
 ****************************************************************************/

struct mcb_person_s g_people[MCB_PEOPLE];
struct mc_channel_s g_channels[3];

/****************************************************************************
 * Private Data
 ****************************************************************************/

static FAR struct mcb_s *g_b;     /* The one bench there is */
static uint64_t g_ahead;          /* The test's clock before the computer's */
static int g_orders;              /* Orders that came to the provider */
static sem_t g_gate;              /* The work of mcb_hold() waits for it */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Random bytes that are the vectors': b0, b1, ...  A key's are random */

static int bench_random(FAR void *buf, size_t len)
{
  FAR uint8_t *bytes = buf;
  size_t i;

  if (len >= PNUT_ED25519_SEED)
    {
      return pnut_random(buf, len);
    }

  for (i = 0; i < len; i++)
    {
      bytes[i] = 0xb0 + i;
    }

  return 0;
}

/* The two threads take turns, each in poll(): the tests' clock knows that
 * for waiting (fake_clock.c)
 */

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

/* A work that waits for the test, on the worker */

static void gate_run(FAR void *body)
{
  while (sem_wait(&g_gate) < 0);
}

static void gate_done(FAR struct mc_s *mc, FAR void *body)
{
}

/* The provider's own calls, counted */

static void spy_run(FAR void *arg)
{
  g_orders++;
  g_mc_traffic.run(arg);
}

static void spy_stop(FAR void *arg)
{
  g_orders++;
  g_mc_traffic.stop(arg);
}

static void spy_text(FAR void *arg, FAR const pnut_mesh_provider_text_t *in)
{
  g_orders++;
  g_mc_traffic.text(arg, in);
}

static void spy_give_up(FAR void *arg, uint32_t order)
{
  g_orders++;
  g_mc_traffic.give_up(arg, order);
}

static void spy_stored(FAR void *arg, FAR const char *key, bool kept)
{
  g_orders++;
  g_mc_traffic.stored(arg, key, kept);
}

static void spy_advertise(FAR void *arg, uint32_t order, bool neighbours)
{
  g_orders++;
  g_mc_traffic.advertise(arg, order, neighbours);
}

static void spy_heard(FAR void *arg, FAR const pnut_radio_packet_t *packet)
{
  g_b->nheard++;
  g_mc_traffic.heard(arg, packet);
}

/* Radio's answer, or the one the test has in its place */

static void spy_answer(FAR void *arg, int result, uint32_t air_us,
                       uint32_t wait_s)
{
  if (g_b->answers != PNUT_RADIO_ERROR_CODE_NONE)
    {
      result = g_b->answers;
      air_us = 0;
      wait_s = 0;
    }

  g_mc_traffic.answer(arg, result, air_us, wait_s);
}

static void bench_tick(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct mcb_s *b = arg;

  if (b->mc.ops == &g_mc_traffic)
    {
      b->mc.ops = &b->ops;
    }

  if (!b->ending)
    {
      wake(b->stopped[1]);
      wait_for(b->go[0]);
    }
}

/****************************************************************************
 * Name: layer_attach, ...
 *
 * Description:
 *   The mesh layer.
 *
 ****************************************************************************/

static void came(FAR struct mcb_s *b, FAR const char *what)
{
  if (strlen(b->order) + strlen(what) + 2 < sizeof(b->order))
    {
      strcat(b->order, what);
      strcat(b->order, " ");
    }
}

static void layer_attach(FAR struct pnut_mesh_provider_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_mesh_provider_attach_request_t *in,
                         FAR void *arg)
{
  FAR struct mcb_s *b = arg;
  pnut_mesh_provider_start_t out;

  memset(&out, 0, sizeof(out));
  if (!b->no_identity)
    {
      out.identity.size = PNUT_ED25519_SECRET;
      memcpy(out.identity.bytes, g_people[B].secret, PNUT_ED25519_SECRET);
    }

  out.advert_last = b->advert_last;
  out.advert_mesh = b->advert_mesh;
  out.text_last   = b->text_last;
  pnut_mesh_provider_attach_reply(server, req, PNUT_STATUS_OK, &out);
}

static void layer_own(FAR struct pnut_mesh_provider_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_mesh_provider_own_node_request_t *in,
                      FAR void *arg)
{
  FAR struct mcb_s *b = arg;

  b->nowns++;
  b->own         = *in;
  b->advert_last = in->advert_last;
  b->advert_mesh = in->advert_mesh;
  b->text_last   = in->text_last;
  pnut_mesh_provider_own_node_reply(server, req, PNUT_STATUS_OK, NULL);
}

static void layer_channels(FAR struct pnut_mesh_provider_server_s *server,
                           FAR const struct pnut_request_s *req,
                           FAR const pnut_mesh_provider_known_request_t *in,
                           FAR void *arg)
{
  static pnut_mesh_provider_known_channels_t out;
  FAR struct mcb_s *b = arg;
  int i;

  memset(&out, 0, sizeof(out));
  for (i = 0; i < b->nchannels; i++)
    {
      out.channels[i].has_channel = true;
      out.channels[i].channel     = g_channels[i].told;
      out.channels[i].key.size    = MC_CHANNEL_KEY;
      memcpy(out.channels[i].key.bytes, g_channels[i].secret,
             MC_CHANNEL_KEY);
    }

  out.channels_count = b->nchannels;
  pnut_mesh_provider_known_channels_reply(server, req, PNUT_STATUS_OK,
                                          &out);
}

static void layer_nodes(FAR struct pnut_mesh_provider_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_mesh_provider_known_request_t *in,
                        FAR void *arg)
{
  static pnut_mesh_provider_known_nodes_t out;
  FAR struct mcb_s *b = arg;
  int i;

  b->nreadings++;
  memset(&out, 0, sizeof(out));
  for (i = 0; i < b->nnodes; i++)
    {
      strcpy(out.nodes[i].id, g_people[i == 0 ? A : B + i].id);
    }

  out.nodes_count = b->nnodes;
  pnut_mesh_provider_known_nodes_reply(server, req, PNUT_STATUS_OK, &out);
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
  FAR struct mcb_s *b = arg;

  memset(&b->orders, 0, sizeof(b->orders));
  pnut_mesh_provider_orders_accept(server, req, &b->orders, NULL,
                                   layer_ended, b);
}

static void layer_heard(FAR struct pnut_mesh_provider_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_mesh_provider_heard_request_t *in,
                        FAR void *arg)
{
  FAR struct mcb_s *b = arg;

  came(b, "node");
  b->told[b->ntold++ % MCB_CALLS] = *in;
  if (b->heard_how == MCB_TAKES)
    {
      pnut_mesh_provider_heard_reply(server, req, PNUT_STATUS_OK, NULL);
    }
}

static void layer_received(FAR struct pnut_mesh_provider_server_s *server,
                           FAR const struct pnut_request_s *req,
                           FAR const pnut_mesh_provider_received_request_t
                             *in, FAR void *arg)
{
  FAR struct mcb_s *b = arg;
  pnut_mesh_provider_order_t o;

  came(b, "text");
  b->received[b->nreceived++ % MCB_CALLS] = *in;
  if (b->received_how == MCB_FULL)
    {
      pnut_mesh_provider_fail(server, req, PNUT_STATUS_BUSY,
                              PNUT_MESH_PROVIDER_ERROR_CODE_FULL, "full");
    }
  else if (b->received_how == MCB_TAKES)
    {
      pnut_mesh_provider_received_reply(server, req, PNUT_STATUS_OK, NULL);
      if (b->stores)
        {
          memset(&o, 0, sizeof(o));
          o.which_kind = PNUT_MESH_PROVIDER_ORDER_STORED_TAG;
          strcpy(o.kind.stored.key, in->key);
          o.kind.stored.kept = true;
          pnut_mesh_provider_orders_push(&b->layer, &b->orders, &o);
        }
    }
}

static void layer_report(FAR struct pnut_mesh_provider_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_mesh_provider_report_request_t *in,
                         FAR void *arg)
{
  FAR struct mcb_s *b = arg;

  b->reports[b->nreports++ % MCB_CALLS] = *in;
  pnut_mesh_provider_report_reply(server, req, PNUT_STATUS_OK, NULL);
}

static void layer_keys(FAR struct pnut_mesh_provider_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_mesh_provider_keys_request_t *in,
                       FAR void *arg)
{
  FAR struct mcb_s *b = arg;

  b->keys      = *req;
  b->keys_held = b->hold_keys;
  if (!b->hold_keys)
    {
      pnut_mesh_provider_keys_reply(server, req, PNUT_STATUS_OK, NULL);
    }
}

static void layer_list(FAR struct pnut_mesh_provider_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_mesh_provider_channels_request_t *in,
                       FAR void *arg)
{
  pnut_mesh_provider_channels_reply(server, req, PNUT_STATUS_OK, NULL);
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

static void layer_serve(FAR struct mcb_s *b)
{
  assert_int_equal(pnut_mesh_provider_serve(b->loop, "mesh-provider", 3,
                                            &g_layer, b, &b->layer), 0);
  b->layer_up = true;
}

static void layer_go(FAR struct mcb_s *b)
{
  if (b->layer_up)
    {
      b->layer_up = false;
      pnut_mesh_provider_close(&b->layer);
      memset(&b->orders, 0, sizeof(b->orders));
    }
}

/* An order given, and taken in by the provider's part under test */

static void gives(FAR struct mcb_s *b,
                  FAR const pnut_mesh_provider_order_t *order)
{
  int before = g_orders;

  UNTIL(b, b->orders.open);
  assert_int_equal(pnut_mesh_provider_orders_push(&b->layer, &b->orders,
                                                  order), 0);
  UNTIL(b, g_orders > before);
}

/****************************************************************************
 * Name: settings_register, settings_list
 *
 * Description:
 *   Settings, for Radio's owner and the provider's.
 *
 ****************************************************************************/

static void settings_register(FAR struct pnut_settings_server_s *server,
                              FAR const struct pnut_request_s *req,
                              FAR const pnut_settings_register_request_t *in,
                              FAR void *arg)
{
  pnut_settings_register_schema_reply(server, req, PNUT_STATUS_OK, NULL);
}

static void entry(FAR pnut_settings_values_t *out, FAR const char *key,
                  FAR const char *text, int64_t number)
{
  FAR pnut_settings_entry_t *e = &out->entries[out->entries_count++];

  strcpy(e->key, key);
  e->has_value = true;
  if (text != NULL)
    {
      e->value.which_value = PNUT_SETTING_VALUE_TEXT_TAG;
      strcpy(e->value.value.text, text);
    }
  else
    {
      e->value.which_value   = PNUT_SETTING_VALUE_INTEGER_TAG;
      e->value.value.integer = number;
    }
}

static void settings_list(FAR struct pnut_settings_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_settings_page_request_t *in,
                          FAR void *arg)
{
  static pnut_settings_values_t out;
  FAR struct mcb_s *b = arg;

  memset(&out, 0, sizeof(out));
  if (strcmp(in->owner, "radio") == 0)
    {
      entry(&out, "region", b->region, 0);
      entry(&out, "lora.antenna", "internal", 0);

      /* Without Service states, Radio takes the provider for a command of
       * the developer's shell, which may open it while nobody else has it
       */

      entry(&out, "lora.app", "off", 0);
    }
  else
    {
      entry(&out, "preset", b->values.preset, 0);
      entry(&out, "coding_rate", NULL, b->values.coding_rate);
      entry(&out, "power", NULL, b->values.power);
      entry(&out, "advert_hours", NULL, b->values.advert_hours);
    }

  pnut_settings_list_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_settings_handlers_s g_settings =
{
  .register_schema = settings_register,
  .list            = settings_list,
};

/* The fakes' module */

static int fakes_start(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct mcb_s *b = g_b;

  b->loop = loop;
  assert_int_equal(pnut_settings_change_advertise(loop, &b->changes), 0);
  assert_int_equal(pnut_time_change_advertise(loop, &b->time), 0);
  assert_int_equal(pnut_airplane_mode_advertise(loop, &b->airplane), 0);
  layer_serve(b);
  assert_int_equal(pnut_settings_serve(loop, "settings", 4, &g_settings, b,
                                       &b->settings), 0);
  assert_int_equal(pnut_timer_start(loop, TURN_MS, TURN_MS, bench_tick, b,
                                    NULL), 0);
  pnut_module_ready(module);
  return 0;
}

static void fakes_stop(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct mcb_s *b = g_b;

  layer_go(b);
  pnut_settings_close(&b->settings);
  pnut_topic_unadvertise(b->changes);
  pnut_topic_unadvertise(b->time);
  pnut_topic_unadvertise(b->airplane);
}

static FAR void *bench_thread(FAR void *arg)
{
  FAR struct mcb_s *b = arg;

  pnut_loop_run(b->loop);
  return NULL;
}

/* The program and what is around it stopped */

static void bench_halt(FAR struct mcb_s *b)
{
  if (!b->started)
    {
      return;
    }

  b->started = false;
  b->ending  = true;
  sem_post(&g_gate);              /* A test that failed may hold it */
  pnut_loop_stop(b->loop, 0);
  wake(b->go[1]);
  pthread_join(b->thread, NULL);
  pnut_loop_destroy(b->loop);
  mc_deinit(&b->mc);
  radio_deinit(&b->radio);
  sim_radio_deinit(&b->sim);
  fclose(b->file);

  /* Nothing of the owner's is left, whatever the test was */

  assert_null(memmem(&b->mc, sizeof(b->mc), g_people[B].secret,
                     PNUT_ED25519_SECRET));
}

/* The air's lines that the provider's radio wrote */

static bool bench_line(FAR struct mcb_s *b, FAR struct mcb_packet_s *p)
{
  char line[SIM_AIR_LINE];
  FAR const char *at;
  FAR const char *data;
  long before;

  for (; ; )
    {
      before = ftell(b->file);
      if (fgets(line, sizeof(line), b->file) == NULL ||
          strchr(line, '\n') == NULL)
        {
          clearerr(b->file);
          fseek(b->file, before, SEEK_SET);
          return false;
        }

      if (strncmp(line, "packet ", 7) == 0 &&
          strstr(line, " from=1 ") != NULL)
        {
          break;
        }
    }

  at   = strstr(line, " at=");
  data = strstr(line, " data=");
  assert_true(at != NULL && data != NULL);
  *strchr(line, '\n') = '\0';
  memset(p, 0, sizeof(*p));
  p->at    = strtoull(at + 4, NULL, 10);
  p->len   = mcv_hex(data + 6, p->data, sizeof(p->data));
  p->ended = p->at + radio_air_ms(radio_airtime_us(&b->sim.ear.lora,
                                                   p->len));
  b->free  = p->ended > b->free ? p->ended : b->free;
  assert_int_equal(mc_packet_read(p->data, p->len, &p->frame), 0);
  return true;
}

/* Another's packet, from its payload */

static void framed(FAR struct mcb_packet_s *p, uint8_t type,
                   FAR const uint8_t *payload, int len)
{
  struct mc_packet_s packet;

  assert_true(len > 0);
  memset(&packet, 0, sizeof(packet));
  packet.way     = MC_PACKET_FLOOD;
  packet.type    = type;
  packet.len     = len;
  packet.payload = payload;
  memset(p, 0, sizeof(*p));
  len = mc_packet_write(&packet, p->data, sizeof(p->data));
  assert_true(len > 0);
  p->len = len;
}

/* One that is sealed: to is a hash, and so is from, but in a channel */

static void sealed(FAR struct mcb_packet_s *p, uint8_t type,
                   FAR const uint8_t *secret, uint8_t to, uint8_t from,
                   FAR const uint8_t *plain, int len)
{
  struct mc_packet_sealed_s s;
  uint8_t payload[MC_PACKET_PAYLOAD];
  uint8_t out[MC_PACKET_SEALED];

  assert_true(len > 0);
  len = mc_crypt_seal(secret, plain, len, out, sizeof(out));
  assert_true(len > 0);
  s.to     = to;
  s.from   = from;
  s.len    = len;
  s.sealed = out;
  framed(p, type, payload,
         mc_packet_sealed_write(type, &s, payload, sizeof(payload)));
}

static void shared(int one, int other, FAR uint8_t *secret)
{
  assert_int_equal(mc_crypt_shared(g_people[one].secret,
                                   g_people[other].pub, secret), 0);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mcb_people
 ****************************************************************************/

void mcb_people(void)
{
  static FAR const char * const people[] =
  {
    "identity-a", "identity-b", "identity-c", "identity-d"
  };

  static FAR const char * const channels[] =
  {
    "channel-key-1", "channel-key-2", "channel-key-tag"
  };

  static FAR const char * const names[] =
  {
    "one", "two", "#pnut-example"
  };

  static struct mcv_s v;
  uint8_t seed[PNUT_ED25519_SEED];
  uint8_t key[MC_CHANNEL_KEY];
  int i;

  assert_int_equal(mcv_open(&v, MCV_PACKETS), 0);
  for (i = 0; i < MCB_PEOPLE; i++)
    {
      if (i >= E)
        {
          memset(seed, i, sizeof(seed));
          assert_int_equal(pnut_ed25519_keypair(seed, g_people[i].pub,
                                                g_people[i].secret), 0);
          mc_node_id(g_people[i].pub, g_people[i].id);
          continue;
        }

      assert_int_equal(mcv_find(&v, people[i]), 1);
      assert_int_equal(mcv_bytes(&v, "secret", g_people[i].secret,
                                 PNUT_ED25519_SECRET), PNUT_ED25519_SECRET);
      assert_int_equal(mcv_bytes(&v, "public", g_people[i].pub,
                                 PNUT_ED25519_PUBLIC), PNUT_ED25519_PUBLIC);
      mc_node_id(g_people[i].pub, g_people[i].id);
    }

  for (i = 0; i < 3; i++)
    {
      assert_int_equal(mcv_find(&v, channels[i]), 1);
      assert_int_equal(mcv_bytes(&v, "key", key, sizeof(key)), sizeof(key));
      assert_int_equal(mc_channel_kept(&g_channels[i], names[i], key,
                                       sizeof(key)), 0);
    }

  mcv_close(&v);
}

uint64_t mcb_real_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

uint64_t mcb_now(void)
{
  return mcb_real_ms() + __atomic_load_n(&g_ahead, __ATOMIC_SEQ_CST);
}

int64_t mcb_wall(void)
{
  return mcb_now() / 1000 + g_b->wall;
}

/****************************************************************************
 * Name: mcb_new, mcb_begin, mcb_end, mcb_restart, mcb_setup, mcb_teardown
 ****************************************************************************/

int mcb_setup(void **state)
{
  *state = mcb_new();
  return 0;
}

int mcb_teardown(void **state)
{
  mcb_end(*state);
  return 0;
}

FAR struct mcb_s *mcb_new(void)
{
  FAR struct mcb_s *b = calloc(1, sizeof(*b));

  assert_non_null(b);
  g_b = b;
  sem_init(&g_gate, 0, 0);
  snprintf(b->dir, sizeof(b->dir), "/tmp/pt-%d", (int)getpid());
  snprintf(b->air, sizeof(b->air), "%s/air", b->dir);
  assert_true(mkdir(b->dir, 0700) == 0 || errno == EEXIST);
  assert_int_equal(pipe(b->go), 0);
  assert_int_equal(pipe(b->stopped), 0);

  strcpy(b->values.preset, "netherlands");        /* The quickest */
  b->values.coding_rate  = 5;
  b->values.power        = 14;
  b->values.advert_hours = 12;
  strcpy(b->region, "EU868");
  b->nodes     = MCB_NODES;
  b->nnodes    = 2;
  b->nchannels = 3;
  b->stores    = true;
  b->second    = SECOND;
  b->wall      = 1800100000 - mcb_now() / 1000;

  strcpy(b->part.name, "lora");
  assert_true(strlen(b->air) < sizeof(b->part.device));
  strcpy(b->part.device, b->air);
  b->part.min_hz  = 863000000;
  b->part.max_hz  = 870000000;
  b->part.min_dbm = -9;
  b->part.max_dbm = 22;
  return b;
}

void mcb_begin(FAR struct mcb_s *b)
{
  struct pnut_loop_config_s config;
  struct mc_config_s mconfig;
  struct radio_config_s rconfig;
  int fd;

  unlink(b->air);
  fd = open(b->air, O_WRONLY | O_CREAT | O_EXCL, 0600);
  assert_true(fd >= 0);
  close(fd);
  b->file = fopen(b->air, "r");
  assert_non_null(b->file);

  b->ending         = false;
  b->ops            = g_mc_traffic;
  b->ops.run        = spy_run;
  b->ops.stop       = spy_stop;
  b->ops.text       = spy_text;
  b->ops.give_up    = spy_give_up;
  b->ops.stored     = spy_stored;
  b->ops.advertise  = spy_advertise;
  b->ops.heard      = spy_heard;
  b->ops.answer     = spy_answer;

  pnut_loop_defaults(&config);
  config.rundir  = b->dir;
  config.fds     = 40;
  config.timers  = 32;
  config.workers = 2;             /* Radio's, which are held by a send */
  config.jobs    = 8;
  assert_int_equal(pnut_loop_create(&config, &b->loop), 0);

  memset(&b->fakes, 0, sizeof(b->fakes));
  b->fakes.name  = "fakes";
  b->fakes.start = fakes_start;
  b->fakes.stop  = fakes_stop;
  assert_int_equal(pnut_module_add(b->loop, &b->fakes), 0);

  sim_radio_init(&b->sim, NULL, mcb_now);
  memset(&rconfig, 0, sizeof(rconfig));
  rconfig.ops  = &g_radio_sim;
  rconfig.arg  = &b->sim;
  rconfig.part = &b->part;
  rconfig.now  = mcb_now;
  radio_init(&b->radio, &rconfig);
  assert_int_equal(pnut_module_add(b->loop, &b->radio.module), 0);

  memset(&mconfig, 0, sizeof(mconfig));
  mconfig.nodes  = b->nodes;
  mconfig.second = b->second;
  mconfig.now    = mcb_now;
  mconfig.wall   = mcb_wall;
  mconfig.random = bench_random;
  mc_init(&b->mc, &mconfig);
  assert_int_equal(pnut_module_add(b->loop, &b->mc.module), 0);

  assert_int_equal(pthread_create(&b->thread, NULL, bench_thread, b), 0);
  b->started = true;
  wait_for(b->stopped[0]);

  /* On the air, with some of it behind us for the first packet */

  if (!b->no_identity)
    {
      mcb_run(b, true);
      UNTIL(b, b->mc.traffic->on && b->mc.allowed == (b->region[0] == 'E'));
      b->free = b->sim.ear.since_ms + 1;
      mcb_skip(b, 1000);
    }
}

void mcb_end(FAR struct mcb_s *b)
{
  char path[64];
  int i;

  bench_halt(b);
  for (i = 0; i < 2; i++)
    {
      close(b->go[i]);
      close(b->stopped[i]);
    }

  unlink(b->air);
  snprintf(path, sizeof(path), "rm -rf /tmp/pt-%d", (int)getpid());
  assert_int_equal(system(path), 0);
  sem_destroy(&g_gate);
  free(b);
  g_b = NULL;
}

void mcb_restart(FAR struct mcb_s *b)
{
  bench_halt(b);
  mcb_begin(b);
}

void mcb_layer_goes(FAR struct mcb_s *b)
{
  layer_go(b);
  UNTIL(b, b->mc.state == MC_AWAY && !b->mc.work.used);
}

void mcb_layer_comes(FAR struct mcb_s *b)
{
  layer_serve(b);
  mcb_run(b, true);
  UNTIL(b, b->mc.traffic->on);
  b->free = b->sim.ear.since_ms + 1;
  mcb_skip(b, 1000);
}

/****************************************************************************
 * Name: mcb_turn, mcb_pass, mcb_skip, mcb_idle
 ****************************************************************************/

void mcb_turn(FAR struct mcb_s *b)
{
  wake(b->go[1]);
  wait_for(b->stopped[0]);
}

void mcb_pass(FAR struct mcb_s *b, uint32_t ms)
{
  uint64_t end = mcb_real_ms() + ms;

  while (mcb_real_ms() < end)
    {
      mcb_turn(b);
    }
}

void mcb_skip(FAR struct mcb_s *b, uint32_t ms)
{
  __atomic_add_fetch(&g_ahead, ms, __ATOMIC_SEQ_CST);
  mc_traffic_go(b->mc.traffic);
  mcb_turn(b);
}

bool mcb_idle(FAR struct mcb_s *b)
{
  return !b->mc.work.used && b->mc.works[0].count == 0 &&
         b->mc.works[1].count == 0 && b->mc.nheard == 0 &&
         !b->mc.received[0].used && !b->mc.received[1].used &&
         b->mc.nreports == 0 && b->mc.asking == 0 && b->mc.todo == 0 &&
         !b->mc.sending;
}

/****************************************************************************
 * Name: mcb_clock, mcb_airplane, mcb_settings
 ****************************************************************************/

void mcb_clock(FAR struct mcb_s *b, bool known)
{
  pnut_time_change_t msg;

  memset(&msg, 0, sizeof(msg));
  msg.source = known ? PNUT_TIME_INFO_SOURCE_NTP :
                       PNUT_TIME_INFO_SOURCE_SAVED;
  assert_int_equal(pnut_time_change_publish(b->time, &msg), 0);
  UNTIL(b, b->mc.clock == known);
}

void mcb_airplane(FAR struct mcb_s *b, bool on)
{
  pnut_airplane_mode_t msg;

  memset(&msg, 0, sizeof(msg));
  msg.on = on;
  assert_int_equal(pnut_airplane_mode_publish(b->airplane, &msg), 0);
  UNTIL(b, b->mc.allowed == !on);
}

void mcb_settings(FAR struct mcb_s *b)
{
  static FAR const char * const owners[] =
  {
    "radio", PNUT_NODE_MESHCORE
  };

  pnut_settings_change_t msg;
  int i;

  for (i = 0; i < 2; i++)
    {
      memset(&msg, 0, sizeof(msg));
      strcpy(msg.owner, owners[i]);
      msg.version = ++b->version;
      assert_int_equal(pnut_settings_change_publish(b->changes, &msg), 0);
      mcb_pass(b, 20);
    }
}

/****************************************************************************
 * Name: mcb_run, mcb_text, mcb_give_up, mcb_stored, mcb_advertise,
 *       mcb_make_keys, mcb_reported
 ****************************************************************************/

void mcb_run(FAR struct mcb_s *b, bool run)
{
  pnut_mesh_provider_order_t o;

  memset(&o, 0, sizeof(o));
  o.which_kind = run ? PNUT_MESH_PROVIDER_ORDER_RUN_TAG :
                       PNUT_MESH_PROVIDER_ORDER_STOP_TAG;
  gives(b, &o);
}

void mcb_text(FAR struct mcb_s *b, uint32_t order, FAR const char *peer,
              FAR const char *text)
{
  pnut_mesh_provider_order_t o;

  memset(&o, 0, sizeof(o));
  o.which_kind       = PNUT_MESH_PROVIDER_ORDER_TEXT_TAG;
  o.kind.text.order  = order;
  o.kind.text.group  = strncmp(peer, "ch:", 3) == 0;
  strcpy(o.kind.text.peer, peer);
  strcpy(o.kind.text.text, text);
  gives(b, &o);
}

void mcb_give_up(FAR struct mcb_s *b, uint32_t order)
{
  pnut_mesh_provider_order_t o;

  memset(&o, 0, sizeof(o));
  o.which_kind         = PNUT_MESH_PROVIDER_ORDER_GIVE_UP_TAG;
  o.kind.give_up.order = order;
  gives(b, &o);
}

void mcb_stored(FAR struct mcb_s *b, FAR const char *key, bool kept)
{
  pnut_mesh_provider_order_t o;

  memset(&o, 0, sizeof(o));
  o.which_kind       = PNUT_MESH_PROVIDER_ORDER_STORED_TAG;
  o.kind.stored.kept = kept;
  strcpy(o.kind.stored.key, key);
  gives(b, &o);
}

void mcb_advertise(FAR struct mcb_s *b, uint32_t order, bool neighbours)
{
  pnut_mesh_provider_order_t o;

  memset(&o, 0, sizeof(o));
  o.which_kind                = PNUT_MESH_PROVIDER_ORDER_ADVERTISE_TAG;
  o.kind.advertise.order      = order;
  o.kind.advertise.neighbours = neighbours;
  gives(b, &o);
}

void mcb_make_keys(FAR struct mcb_s *b, uint32_t order)
{
  pnut_mesh_provider_order_t o;

  UNTIL(b, b->orders.open);
  memset(&o, 0, sizeof(o));
  o.which_kind           = PNUT_MESH_PROVIDER_ORDER_MAKE_KEYS_TAG;
  o.kind.make_keys.order = order;
  assert_int_equal(pnut_mesh_provider_orders_push(&b->layer, &b->orders,
                                                  &o), 0);
}

bool mcb_reported(FAR struct mcb_s *b, int n, uint32_t order, int result,
                  int reason)
{
  FAR pnut_mesh_provider_report_request_t *r = &b->reports[n - 1];

  if (b->nreports > n)
    {
      print_error("%d reports, the last: order %u, result %d, reason %d\n",
                  b->nreports, (unsigned)b->reports[b->nreports - 1].order,
                  b->reports[b->nreports - 1].result,
                  b->reports[b->nreports - 1].reason);
      fail();
    }

  return b->nreports == n && r->order == order && r->result == result &&
         r->reason == reason;
}

/****************************************************************************
 * Name: mcb_air, mcb_hear, mcb_give, mcb_sent
 ****************************************************************************/

void mcb_air(FAR struct mcb_s *b, FAR struct mcb_packet_s *p)
{
  struct sim_air_packet_s out;
  char line[SIM_AIR_LINE];
  uint32_t lasts;
  uint64_t now;
  int len;
  int fd;

  memset(&out, 0, sizeof(out));
  out.from  = OTHERS;
  out.count = ++b->count;
  out.lora  = b->sim.ear.lora;
  out.len   = p->len;
  memcpy(out.data, p->data, p->len);
  lasts        = radio_air_ms(radio_airtime_us(&out.lora, p->len));
  now          = mcb_now();
  out.start_ms = now - lasts - 1 > b->free ? now - lasts - 1 : b->free;
  p->at        = out.start_ms;
  p->ended     = p->at + lasts;
  b->free      = p->ended + 1;

  len = sim_air_format(&out, line, sizeof(line));
  assert_true(len > 0);
  fd = open(b->air, O_WRONLY | O_APPEND);
  assert_true(fd >= 0);
  assert_int_equal(write(fd, line, len), len);
  close(fd);
}

void mcb_hear(FAR struct mcb_s *b, FAR struct mcb_packet_s *p)
{
  int before = b->nheard;

  mcb_air(b, p);
  UNTIL(b, b->nheard > before);
  UNTIL(b, mcb_idle(b));
}

void mcb_give(FAR struct mcb_s *b, FAR const uint8_t *data, size_t len)
{
  pnut_radio_packet_t in;

  memset(&in, 0, sizeof(in));
  in.data.size = len;
  memcpy(in.data.bytes, data, len);
  in.rssi_dbm = -90;
  in.ended_ms = mcb_now();
  g_mc_traffic.heard(b->mc.traffic, &in);
}

bool mcb_sent(FAR struct mcb_s *b, FAR struct mcb_packet_s *p)
{
  return bench_line(b, p);
}

/****************************************************************************
 * Name: mcb_dm, mcb_line, mcb_advert, mcb_receipt, mcb_returned, mcb_way
 ****************************************************************************/

void mcb_dm(FAR struct mcb_packet_s *p, int from, uint32_t time, int attempt,
            FAR const char *text)
{
  uint8_t plain[MC_TEXT_PLAIN];
  uint8_t secret[MC_CRYPT_SECRET];

  shared(from, B, secret);
  sealed(p, MC_PACKET_TEXT, secret, g_people[B].pub[0],
         g_people[from].pub[0], plain,
         mc_text_node_write(time, attempt, text, plain, sizeof(plain)));
}

void mcb_line(FAR struct mcb_packet_s *p, int channel, uint32_t time,
              FAR const char *name, FAR const char *text)
{
  uint8_t plain[MC_TEXT_PLAIN];

  sealed(p, MC_PACKET_CHANNEL, g_channels[channel].secret,
         g_channels[channel].hash, 0, plain,
         mc_text_channel_write(time, name, text, plain, sizeof(plain)));
}

void mcb_advert(FAR struct mcb_packet_s *p, int from, uint32_t time,
                FAR const char *name)
{
  struct mc_packet_advert_s advert;
  struct mc_advert_s app;
  uint8_t bytes[MC_PACKET_APP];
  uint8_t signature[PNUT_ED25519_SIGNATURE];
  uint8_t payload[MC_PACKET_PAYLOAD];

  memset(&app, 0, sizeof(app));
  app.kind = PNUT_MESH_NODE_KIND_MESH_NODE_PERSON;
  strcpy(app.name, name);
  advert.time      = time;
  advert.len       = mc_advert_write(&app, bytes, sizeof(bytes));
  advert.key       = g_people[from].pub;
  advert.app       = bytes;
  advert.signature = signature;
  assert_int_equal(mc_crypt_sign(g_people[from].secret, g_people[from].pub,
                                 time, bytes, advert.len, signature), 0);
  framed(p, MC_PACKET_ADVERT, payload,
         mc_packet_advert_write(&advert, payload, sizeof(payload)));
}

void mcb_receipt(FAR struct mcb_packet_s *p, FAR const uint8_t *receipt)
{
  uint8_t payload[6];

  memcpy(payload, receipt, MC_PACKET_RECEIPT);
  payload[4] = 0;
  payload[5] = 0x77;
  framed(p, MC_PACKET_ACK, payload, sizeof(payload));
}

void mcb_returned(FAR struct mcb_packet_s *p, int from, uint8_t pathlen,
                  FAR const uint8_t *path, FAR const uint8_t *receipt)
{
  static const uint8_t random[] =
  {
    0x11, 0x22, 0x33, 0x44
  };

  struct mc_packet_returned_s returned;
  uint8_t plain[MC_PACKET_PLAIN];
  uint8_t secret[MC_CRYPT_SECRET];

  returned.pathlen = pathlen;
  returned.path    = path != NULL ? path : random;
  returned.extra   = receipt != NULL ? MC_PACKET_EXTRA_RECEIPT :
                                       MC_PACKET_EXTRA_NONE;
  returned.bytes   = receipt != NULL ? receipt : random;
  returned.len     = MC_PACKET_RECEIPT;
  shared(from, B, secret);
  sealed(p, MC_PACKET_RETURNED, secret, g_people[B].pub[0],
         g_people[from].pub[0], plain,
         mc_packet_returned_write(&returned, plain, sizeof(plain)));
}

void mcb_way(FAR struct mcb_packet_s *p, int way, uint8_t pathlen,
             FAR const uint8_t *path)
{
  struct mcb_packet_s was = *p;
  struct mc_packet_s packet;
  int len;

  assert_int_equal(mc_packet_read(was.data, was.len, &packet), 0);
  packet.way     = way;
  packet.pathlen = pathlen;
  packet.path    = path;
  memset(packet.codes, 0, sizeof(packet.codes));
  len = mc_packet_write(&packet, p->data, sizeof(p->data));
  assert_true(len > 0);
  p->len = len;
}

/****************************************************************************
 * Name: mcb_opened, mcb_receipt_of
 ****************************************************************************/

int mcb_opened(FAR const struct mcb_packet_s *p, int to, FAR uint8_t *plain)
{
  struct mc_packet_sealed_s s;
  uint8_t secret[MC_CRYPT_SECRET];
  struct mc_packet_s packet;
  int ret;

  ret = mc_packet_read(p->data, p->len, &packet);
  if (ret == 0)
    {
      ret = mc_packet_sealed_read(&packet, &s);
    }

  if (ret < 0)
    {
      return ret;
    }

  shared(to, B, secret);
  assert_int_equal(s.to, g_people[to].pub[0]);
  assert_int_equal(s.from, g_people[B].pub[0]);
  return mc_crypt_open(secret, s.sealed, s.len, plain, MC_PACKET_PLAIN);
}

void mcb_receipt_of(FAR const struct mcb_packet_s *p, int to,
                    FAR uint8_t *receipt)
{
  uint8_t plain[MC_PACKET_PLAIN];
  int len = mcb_opened(p, to, plain);

  assert_true(len > 0);
  assert_int_equal(mc_crypt_receipt(plain, len, g_people[B].pub, receipt),
                   0);
}

/****************************************************************************
 * Name: mcb_quiet, mcb_others
 ****************************************************************************/

bool mcb_quiet(FAR struct mcb_s *b, uint32_t ms)
{
  struct mcb_packet_s p;
  uint32_t step;

  UNTIL(b, mcb_idle(b));
  for (; ms > 0; ms -= step)
    {
      step = ms < 500 ? ms : ms < 60000 ? 500 : ms / 8;
      mcb_skip(b, step);
      mcb_pass(b, 4);

      /* One that Radio refused is not on the air */

      UNTIL(b, mcb_idle(b));
      if (mcb_sent(b, &p))
        {
          return false;
        }
    }

  return true;
}

void mcb_others(FAR struct mcb_s *b, uint32_t first, int count)
{
  struct mcb_packet_s p;

  for (; count > 0; count--, first++)
    {
      mcb_receipt(&p, (FAR const uint8_t *)&first);
      mcb_give(b, p.data, p.len);
    }
}

/****************************************************************************
 * Name: mcb_has
 ****************************************************************************/

bool mcb_has(FAR struct mcb_s *b, FAR const void *what, size_t len)
{
  return memmem(b->mc.traffic, sizeof(*b->mc.traffic), what, len) != NULL;
}

/****************************************************************************
 * Name: mcb_hold, mcb_let_go
 ****************************************************************************/

void mcb_hold(FAR struct mcb_s *b)
{
  char body = 0;

  UNTIL(b, mcb_idle(b));
  assert_int_equal(mc_work(&b->mc, true, gate_run, gate_done, &body, 1), 0);
}

void mcb_let_go(FAR struct mcb_s *b)
{
  sem_post(&g_gate);
}

/****************************************************************************
 * Name: mcb_path, mcb_learns
 ****************************************************************************/

FAR const uint8_t *mcb_path(FAR struct mcb_s *b, int who, FAR int *pathlen)
{
  FAR struct mc_peer_s *peer = mc_peers_find(&b->mc.peers,
                                             g_people[who].pub);

  *pathlen = peer != NULL && peer->routed ? peer->path_len : -1;
  return peer != NULL ? peer->path : NULL;
}

void mcb_learns(FAR struct mcb_s *b, int who, uint8_t pathlen,
                FAR const uint8_t *path)
{
  struct mcb_packet_s p;
  int now;

  mcb_returned(&p, who, pathlen, path, NULL);
  mcb_way(&p, MC_PACKET_DIRECT, 0, NULL);
  mcb_hear(b, &p);
  UNTIL(b, mcb_path(b, who, &now) != NULL && now == pathlen);
}

/****************************************************************************
 * Name: mcb_reads, mcb_reads_line
 ****************************************************************************/

void mcb_reads(FAR const struct mcb_packet_s *p, int to,
               FAR struct mc_text_s *text, FAR char *words)
{
  static uint8_t plain[MC_PACKET_PLAIN];
  int len = mcb_opened(p, to, plain);

  assert_int_equal(p->frame.type, MC_PACKET_TEXT);
  assert_true(len > 0);
  assert_int_equal(mc_text_node_read(plain, len, text), 0);
  memcpy(words, text->text, text->len);
  words[text->len] = '\0';
}

void mcb_reads_line(FAR const struct mcb_packet_s *p, int channel,
                    FAR struct mc_text_s *text, FAR char *words)
{
  static uint8_t plain[MC_PACKET_PLAIN];
  struct mc_packet_sealed_s s;
  int len;

  assert_int_equal(p->frame.type, MC_PACKET_CHANNEL);
  assert_int_equal(mc_packet_sealed_read(&p->frame, &s), 0);
  assert_int_equal(s.to, g_channels[channel].hash);
  len = mc_crypt_open(g_channels[channel].secret, s.sealed, s.len, plain,
                      sizeof(plain));
  assert_true(len > 0);
  assert_int_equal(mc_text_channel_read(plain, len, text), 0);
  memcpy(words, text->body, text->bodylen);
  words[text->bodylen] = '\0';
}

/****************************************************************************
 * Name: mcb_reads_advert, mcb_advert_within
 ****************************************************************************/

uint32_t mcb_reads_advert(FAR struct mcb_s *b,
                          FAR const struct mcb_packet_s *p,
                          FAR const uint8_t *pub, bool near)
{
  struct mc_packet_advert_s advert;
  struct mc_advert_s app;

  assert_int_equal(p->frame.type, MC_PACKET_ADVERT);
  assert_int_equal(p->frame.way, near ? MC_PACKET_DIRECT : MC_PACKET_FLOOD);
  assert_int_equal(mc_packet_hops(p->frame.pathlen), 0);
  assert_int_equal(mc_packet_advert_read(&p->frame, &advert), 0);
  assert_memory_equal(advert.key, pub, PNUT_ED25519_PUBLIC);
  assert_int_equal(mc_crypt_verify(pub, advert.time, advert.app, advert.len,
                                   advert.signature), 0);
  assert_int_equal(mc_advert_read(advert.app, advert.len, &app), 0);
  assert_int_equal(app.kind, PNUT_MESH_NODE_KIND_MESH_NODE_PERSON);
  assert_false(app.position);
  assert_string_equal(app.name, b->own.name);
  return advert.time;
}

uint32_t mcb_advert_within(FAR struct mcb_s *b, uint32_t ms, bool near)
{
  struct mcb_packet_s out;
  uint32_t step = ms < 60000 ? 500 : ms / 120;
  uint32_t passed;

  for (passed = 0; passed <= ms; passed += step)
    {
      UNTIL(b, mcb_idle(b));
      if (mcb_sent(b, &out))
        {
          UNTIL(b, mcb_idle(b));
          return mcb_reads_advert(b, &out, g_people[B].pub, near);
        }

      mcb_skip(b, step);
      mcb_pass(b, 4);
    }

  fail_msg("no advert in %u ms", (unsigned)ms);
  return 0;
}
