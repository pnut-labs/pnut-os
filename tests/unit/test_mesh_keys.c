/****************************************************************************
 * pnut-os/tests/unit/test_mesh_keys.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The sealed file of the owner's keys (RFC 0039, Keys), with a Settings
 * that keeps the secret, refuses it, says nothing or goes away: the names
 * in the file and whose they are; the first key ever, and the phone stopped
 * at each step of it; a secret that Settings has and has not written; a
 * file that is lost or a newer system's, which nothing writes over but a
 * new identity the owner agreed to; a save that fails; names not known; as
 * many keys as two meshes have; what goes, what waits, the program stopped
 * in the middle, and what is asked after.  The keys and secrets here are
 * made up or random.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <sys/stat.h>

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

#include <pnut/keyfile.h>
#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/msg.h>
#include <pnut/timer.h>
#include <pnut/worker.h>

#include "mesh_keys.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Two providers, and the first 8 digits of the SHA-256 of their ids, as
 * sha256sum gives them
 */

#define MC          "org.pnut.mesh.mc"
#define MC_DIGITS   "dd21daf1"
#define MT          "org.pnut.mesh.mt"
#define MT_DIGITS   "26be8362"

#define CHANNEL     "ch:0123456789abcdef"

#define FILE_MAX    16384
#define AT_VER      4             /* Where a key file's version is */

/* Waits short enough for a test, in ms; the first, longer than a client
 * waits before it connects again
 */

#define ASK         150
#define RETRY       40

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* What the fake Settings does with a new secret */

enum fake_e
{
  FAKE_KEEPS = 0,
  FAKE_REFUSES,                   /* An error: it was not written */
  FAKE_SILENT,                    /* No answer, ever */
  FAKE_GOES                       /* The connection is lost */
};

struct bench_s;

/* Called at each thing the keys tell, n from 1 */

typedef CODE void (*bench_step_t)(FAR struct bench_s *b, int n);

struct bench_s
{
  FAR struct pnut_loop_s *loop;
  char dir[64];                   /* Its sockets */
  char files[72];                 /* The mesh's files */
  char path[80];
  char temp[88];

  /* Settings, and what is on its flash */

  struct pnut_module_s fake;
  struct pnut_settings_server_s server;
  bool serving;
  char secret[PNUT_KEYFILE_SECRET_TEXT];
  bool written;                   /* It answered for the secret: before, a
                                   * power cut takes it */
  uint8_t how;                    /* enum fake_e, for the next times */
  int times;
  int gets;                       /* GetSecrets, SetSecrets that came */
  int sets;
  int get_errors;                 /* GetSecrets to refuse first */
  char given[4][PNUT_KEYFILE_SECRET_TEXT];
  bool early;                     /* A file was there before its secret */

  /* The program */

  struct pnut_module_s module;
  struct mesh_keys_s keys;
  bench_step_t step;
  pnut_timer_handler_t later;     /* Called once, 100 ms after the start */
  int events;
  bool inside;                    /* In a call to the keys */

  /* What it was told last */

  int states;
  uint8_t state;
  int why;
  int saves;
  int saved;
  uint16_t seq;
  char mesh[MESH_KEYS_MESH_MAX];
  char channel[MESH_KEYS_CHANNEL_MAX];
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static uint8_t g_identity[64];
static uint8_t g_other[64];
static const uint8_t g_channel[16] = "a made-up key 16";

static uint8_t g_file[FILE_MAX];
static uint8_t g_now[FILE_MAX];

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The fake Settings */

static void fake_register(FAR struct pnut_settings_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_settings_register_request_t *in,
                          FAR void *arg)
{
  assert_string_equal(in->owner, "mesh");
  pnut_settings_register_schema_reply(server, req, PNUT_STATUS_OK, NULL);
}

static void fake_list(FAR struct pnut_settings_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_settings_page_request_t *in,
                      FAR void *arg)
{
  static const pnut_settings_values_t none;

  pnut_settings_list_reply(server, req, PNUT_STATUS_OK, &none);
}

static void fake_get(FAR struct pnut_settings_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_settings_get_request_t *in,
                     FAR void *arg)
{
  FAR struct bench_s *b = arg;
  pnut_settings_secret_t out;

  assert_string_equal(in->owner, "mesh");
  assert_string_equal(in->key, "keys");
  b->gets++;
  if (b->get_errors > 0)
    {
      b->get_errors--;
      pnut_settings_fail(server, req, PNUT_STATUS_UNAVAILABLE,
                         PNUT_SETTINGS_ERROR_CODE_NO_KEY, "not now");
      return;
    }

  memset(&out, 0, sizeof(out));
  strcpy(out.value, b->secret);
  pnut_settings_get_secret_reply(server, req, PNUT_STATUS_OK, &out);
}

static void fake_serve(FAR struct bench_s *b);

static void fake_back(FAR struct pnut_loop_s *loop,
                      FAR struct pnut_timer_s *timer, FAR void *arg)
{
  fake_serve(arg);
}

static bool there(FAR const char *path)
{
  struct stat st;

  return lstat(path, &st) == 0;
}

static void fake_go(FAR struct bench_s *b)
{
  pnut_settings_close(&b->server);
  b->serving = false;
  assert_int_equal(pnut_timer_start(b->loop, 1, 0, fake_back, b, NULL), 0);
}

static void fake_set(FAR struct pnut_settings_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_settings_secret_request_t *in,
                     FAR void *arg)
{
  FAR struct bench_s *b = arg;
  uint8_t how = b->times > 0 ? b->how : FAKE_KEEPS;

  assert_string_equal(in->owner, "mesh");
  assert_string_equal(in->key, "keys");
  if (b->sets < 4)
    {
      strcpy(b->given[b->sets], in->value);
    }

  b->sets++;
  b->times -= b->times > 0;
  if (b->state != MESH_KEYFILE_LOST)
    {
      b->early |= there(b->path) || there(b->temp);
    }

  switch (how)
    {
      case FAKE_KEEPS:
        strcpy(b->secret, in->value);
        b->written = true;
        pnut_settings_set_secret_reply(server, req, PNUT_STATUS_OK, NULL);
        break;

      case FAKE_REFUSES:
        pnut_settings_fail(server, req, PNUT_STATUS_INTERNAL, 0,
                           "not written");
        break;

      case FAKE_GOES:
        fake_go(b);
        break;

      default:
        break;
    }
}

static const struct pnut_settings_handlers_s g_fake_handlers =
{
  .register_schema = fake_register,
  .list            = fake_list,
  .get_secret      = fake_get,
  .set_secret      = fake_set,
};

static void fake_serve(FAR struct bench_s *b)
{
  assert_int_equal(pnut_settings_serve(b->loop, "settings", 2,
                                       &g_fake_handlers, b, &b->server),
                   0);
  b->serving = true;
}

static int fake_start(FAR struct pnut_module_s *module,
                      FAR struct pnut_loop_s *loop)
{
  fake_serve((FAR struct bench_s *)
             ((FAR char *)module - offsetof(struct bench_s, fake)));
  pnut_module_ready(module);
  return 0;
}

static void fake_stop(FAR struct pnut_module_s *module,
                      FAR struct pnut_loop_s *loop)
{
  FAR struct bench_s *b = (FAR struct bench_s *)
    ((FAR char *)module - offsetof(struct bench_s, fake));

  if (b->serving)
    {
      pnut_settings_close(&b->server);
      b->serving = false;
    }
}

/* The program the keys are in */

static void bench_event(FAR struct bench_s *b)
{
  assert_false(b->inside);
  b->events++;
  if (b->step != NULL)
    {
      b->step(b, b->events);
    }
  else
    {
      pnut_loop_stop(b->loop, 0);
    }
}

static void bench_state(FAR void *arg, uint8_t state, int why)
{
  FAR struct bench_s *b = arg;

  b->states++;
  b->state = state;
  b->why   = why;
  assert_int_equal(mesh_keys_state(&b->keys), state);
  bench_event(b);
}

static void bench_saved(FAR void *arg, FAR const struct pnut_request_s *req,
                        FAR const char *mesh, FAR const char *channel,
                        int ret)
{
  FAR struct bench_s *b = arg;

  b->saves++;
  b->saved = ret;
  b->seq   = req->seq;
  strcpy(b->mesh, mesh);
  strcpy(b->channel, channel);
  bench_event(b);
}

static const struct mesh_keys_ops_s g_ops =
{
  .state = bench_state,
  .saved = bench_saved,
};

static int bench_start(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct bench_s *b = (FAR struct bench_s *)
    ((FAR char *)module - offsetof(struct bench_s, module));
  struct mesh_keys_config_s config;

  memset(&config, 0, sizeof(config));
  config.dir   = b->files;
  config.ops   = &g_ops;
  config.arg   = b;
  config.ask   = ASK;
  config.retry = RETRY;
  pnut_module_ready(module);
  return mesh_keys_start(&b->keys, module, &config);
}

static void bench_stop(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct bench_s *b = (FAR struct bench_s *)
    ((FAR char *)module - offsetof(struct bench_s, module));

  mesh_keys_stop(&b->keys);
}

static void bench_timeout(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_loop_stop(loop, -ETIMEDOUT);
}

static void bench_enough(FAR struct pnut_loop_s *loop,
                         FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_loop_stop(loop, 0);
}

/* The program from its start to its end; step stops the loop, or without
 * one the first thing told
 */

static void bench_go(FAR struct bench_s *b, bench_step_t step)
{
  struct pnut_loop_config_s config;

  b->step   = step;
  b->events = 0;
  b->states = 0;
  b->state  = MESH_KEYFILE_UNREAD;
  b->why    = 1;
  b->saves  = 0;
  b->saved  = 1;
  b->gets   = 0;
  b->sets   = 0;
  b->early  = false;

  pnut_loop_defaults(&config);
  config.rundir  = b->dir;
  config.workers = 1;
  assert_int_equal(pnut_loop_create(&config, &b->loop), 0);

  memset(&b->fake, 0, sizeof(b->fake));
  b->fake.name  = "settings";
  b->fake.start = fake_start;
  b->fake.stop  = fake_stop;
  assert_int_equal(pnut_module_add(b->loop, &b->fake), 0);

  memset(&b->module, 0, sizeof(b->module));
  b->module.name  = "mesh";
  b->module.start = bench_start;
  b->module.stop  = bench_stop;
  assert_int_equal(pnut_module_add(b->loop, &b->module), 0);

  pnut_timer_start(b->loop, 30000, 0, bench_timeout, NULL, NULL);
  if (b->later != NULL)
    {
      pnut_timer_start(b->loop, 100, 0, b->later, b, NULL);
      b->later = NULL;
    }

  assert_int_equal(pnut_loop_run(b->loop), 0);
  pnut_loop_destroy(b->loop);
}

static void bench_run(FAR struct bench_s *b, bench_step_t step)
{
  bench_go(b, step);
  mesh_keys_deinit(&b->keys);
}

static void bench_end(FAR struct bench_s *b)
{
  pnut_loop_stop(b->loop, 0);
}

static int put(FAR struct bench_s *b, FAR const char *mesh,
               FAR const char *channel, FAR const void *data, size_t len,
               uint16_t seq)
{
  struct pnut_request_s req;
  int ret;

  memset(&req, 0, sizeof(req));
  req.seq   = seq;
  b->inside = true;
  ret = mesh_keys_set(&b->keys, mesh, channel, data, len, &req);
  b->inside = false;
  return ret;
}

static bool has(FAR struct bench_s *b, FAR const char *mesh,
                FAR const char *channel, FAR const void *data, size_t len)
{
  FAR const struct pnut_key_s *key = mesh_keys_find(&b->keys, mesh, channel);

  return key != NULL && key->len == len &&
         memcmp(key->data, data, len) == 0;
}

/* Whether 16 bytes of a key or of a secret's text are still in the struct */

static bool left(FAR struct bench_s *b, FAR const void *what)
{
  FAR const uint8_t *p = (FAR const uint8_t *)&b->keys;
  size_t i;

  for (i = 0; i + 16 <= sizeof(b->keys); i++)
    {
      if (memcmp(p + i, what, 16) == 0)
        {
          return true;
        }
    }

  return false;
}

/* The file and what is beside it */

static size_t slurp(FAR const char *path, FAR uint8_t *buf)
{
  FAR FILE *f = fopen(path, "rb");
  size_t n;

  assert_non_null(f);
  n = fread(buf, 1, FILE_MAX, f);
  fclose(f);
  assert_true(n < FILE_MAX);
  return n;
}

/* A folder in the place of the file written beside: no save goes through,
 * not a superuser's either
 */

static void jam(FAR struct bench_s *b)
{
  assert_int_equal(mkdir(b->temp, 0700), 0);
}

static void unjam(FAR struct bench_s *b)
{
  assert_int_equal(rmdir(b->temp), 0);
}

static void spill(FAR const char *path, FAR const void *buf, size_t len)
{
  FAR FILE *f = fopen(path, "wb");

  assert_non_null(f);
  assert_int_equal(fwrite(buf, 1, len, f), len);
  assert_int_equal(fclose(f), 0);
}

static bool same(FAR const char *path, FAR const uint8_t *buf, size_t len)
{
  return slurp(path, g_now) == len && memcmp(g_now, buf, len) == 0;
}

/* The file opened as pnut/keyfile.h has it, past the code tested: with
 * the secret Settings has, and room for max keys
 */

static void file_begin(FAR struct bench_s *b, FAR struct pnut_keyfile_s *kf,
                       uint16_t max)
{
  assert_int_equal(pnut_keyfile_init(kf, b->path, "mesh keys", max), 0);
  if (b->secret[0] == '\0')
    {
      assert_int_equal(pnut_keyfile_newsecret(b->secret), 0);
    }

  assert_int_equal(pnut_keyfile_secret(kf, b->secret), 0);
}

static void file_write(FAR struct pnut_keyfile_s *kf)
{
  assert_int_equal(pnut_keyfile_seal(kf), 0);
  assert_int_equal(pnut_keyfile_save(kf), 0);
  pnut_keyfile_deinit(kf);
}

/* A file with an identity on both meshes and a channel, and its bytes in
 * g_file: their number
 */

static size_t file_three(FAR struct bench_s *b)
{
  struct pnut_keyfile_s kf;

  file_begin(b, &kf, MESH_KEYS_MAX);
  assert_int_equal(pnut_keyfile_read(&kf), -ENOENT);
  assert_int_equal(pnut_keyfile_set(&kf, MC_DIGITS ".id", g_identity, 64),
                   0);
  assert_int_equal(pnut_keyfile_set(&kf, MT_DIGITS ".id", g_other, 64), 0);
  assert_int_equal(pnut_keyfile_set(&kf, MC_DIGITS "." CHANNEL, g_channel,
                                    16), 0);
  file_write(&kf);
  return slurp(b->path, g_file);
}

static int bench_setup(void **state)
{
  FAR struct bench_s *b = calloc(1, sizeof(*b));
  size_t i;

  assert_non_null(b);
  strcpy(b->dir, "/tmp/pnut-keys-XXXXXX");
  assert_non_null(mkdtemp(b->dir));
  snprintf(b->files, sizeof(b->files), "%s/files", b->dir);
  assert_int_equal(mkdir(b->files, 0700), 0);
  snprintf(b->path, sizeof(b->path), "%s/keys", b->files);
  snprintf(b->temp, sizeof(b->temp), "%s.new", b->path);
  for (i = 0; i < 64; i++)
    {
      g_identity[i] = (uint8_t)(0x20 + i);
      g_other[i]    = (uint8_t)(0xc0 - i);
    }

  *state = b;
  return 0;
}

static int bench_teardown(void **state)
{
  FAR struct bench_s *b = *state;
  char path[96];

  unlink(b->path);
  rmdir(b->path);
  unlink(b->temp);
  rmdir(b->temp);
  rmdir(b->files);
  snprintf(path, sizeof(path), "%s/settings", b->dir);
  unlink(path);
  snprintf(path, sizeof(path), "%s/topic.settings/last", b->dir);
  unlink(path);
  snprintf(path, sizeof(path), "%s/topic.settings", b->dir);
  rmdir(path);
  assert_int_equal(rmdir(b->dir), 0);
  free(b);
  return 0;
}

/****************************************************************************
 * Name: test_mesh_keys_first
 *
 * Description:
 *   A phone's first start writes nothing and makes no secret.  The first
 *   key makes one, which Settings has before any file is there; a second
 *   does not, and neither does the next start, which finds both.
 *
 ****************************************************************************/

static void first_step(FAR struct bench_s *b, int n)
{
  switch (n)
    {
      case 1:
        assert_int_equal(b->state, MESH_KEYFILE_KNOWN);
        assert_int_equal(b->why, -ENOENT);
        assert_int_equal(b->sets, 0);
        assert_false(there(b->path));
        assert_null(mesh_keys_find(&b->keys, MC, NULL));
        assert_null(mesh_keys_channel(&b->keys, MC, 0));
        assert_int_equal(put(b, MC, NULL, g_identity, 64, 7), 0);
        assert_null(mesh_keys_find(&b->keys, MC, NULL));
        break;

      case 2:
        assert_int_equal(b->saves, 1);
        assert_int_equal(b->saved, 0);
        assert_int_equal(b->seq, 7);
        assert_string_equal(b->mesh, MC);
        assert_string_equal(b->channel, "");
        assert_int_equal(b->sets, 1);
        assert_string_equal(b->given[0], b->secret);
        assert_false(left(b, b->secret));
        assert_true(there(b->path));
        assert_true(has(b, MC, NULL, g_identity, 64));
        assert_true(has(b, MC, "", g_identity, 64));
        assert_int_equal(put(b, MC, CHANNEL, g_channel, 16, 8), 0);
        break;

      default:
        assert_int_equal(b->saved, 0);
        assert_int_equal(b->seq, 8);
        assert_string_equal(b->channel, CHANNEL);
        assert_true(has(b, MC, CHANNEL, g_channel, 16));
        bench_end(b);
        break;
    }
}

static void test_mesh_keys_first(void **state)
{
  FAR struct bench_s *b = *state;

  bench_go(b, first_step);
  assert_int_equal(b->saves, 2);
  assert_int_equal(b->states, 1);
  assert_int_equal(b->sets, 1);
  assert_int_equal(strlen(b->given[0]), 64);
  assert_false(b->early);
  mesh_keys_deinit(&b->keys);

  bench_go(b, NULL);
  assert_int_equal(b->state, MESH_KEYFILE_KNOWN);
  assert_int_equal(b->why, 0);
  assert_int_equal(b->sets, 0);
  assert_true(has(b, MC, NULL, g_identity, 64));
  assert_true(has(b, MC, CHANNEL, g_channel, 16));
  mesh_keys_deinit(&b->keys);
}

/****************************************************************************
 * Name: test_mesh_keys_names
 *
 * Description:
 *   The names in the file, by the digits of the provider's id; each
 *   provider's keys are its own; ids and keys that a file cannot hold, or
 *   that would pass for an identity, are refused.
 *
 ****************************************************************************/

static void names_step(FAR struct bench_s *b, int n)
{
  static const char longest[] = "ch:0123456789abcdef012";
  uint8_t key[65];

  if (n == 1)
    {
      memset(key, 1, sizeof(key));
      assert_int_equal(strlen(longest), MESH_KEYS_CHANNEL_MAX - 1);
      assert_int_equal(put(b, "", NULL, key, 64, 0), -EINVAL);
      assert_int_equal(put(b, "org.example.a.mesh.whose.id.is.longer.than."
                              "sixty.three.characters", NULL, key, 64, 0),
                       -EINVAL);
      assert_int_equal(put(b, MC, NULL, key, 0, 0), -EINVAL);
      assert_int_equal(put(b, MC, NULL, key, 65, 0), -EINVAL);
      assert_int_equal(put(b, MC, CHANNEL, key, 33, 0), -EINVAL);
      assert_int_equal(put(b, MC, "id", key, 32, 0), -EINVAL);
      assert_int_equal(put(b, MC, "ch:0123456789abcdef0123", key, 32, 0),
                       -EINVAL);
      assert_int_equal(put(b, MC, NULL, g_identity, 64, 0), 0);
      assert_int_equal(put(b, MT, NULL, g_other, 32, 0), 0);
      assert_int_equal(put(b, MC, CHANNEL, g_channel, 16, 0), 0);
      assert_int_equal(put(b, MC, longest, g_other, 32, 0), 0);
    }
  else if (n == 5)
    {
      assert_int_equal(b->saves, 4);
      assert_true(has(b, MC, NULL, g_identity, 64));
      assert_true(has(b, MT, NULL, g_other, 32));
      assert_true(has(b, MC, longest, g_other, 32));
      assert_null(mesh_keys_find(&b->keys, MT, CHANNEL));
      assert_null(mesh_keys_find(&b->keys, MC, "id"));
      assert_null(mesh_keys_find(&b->keys, "org.example.other", NULL));
      assert_string_equal(mesh_keys_channel(&b->keys, MC, 0), CHANNEL);
      assert_string_equal(mesh_keys_channel(&b->keys, MC, 1), longest);
      assert_null(mesh_keys_channel(&b->keys, MC, 2));
      assert_null(mesh_keys_channel(&b->keys, MC, -1));
      assert_null(mesh_keys_channel(&b->keys, MT, 0));
      bench_end(b);
    }
}

static void test_mesh_keys_names(void **state)
{
  FAR struct bench_s *b = *state;
  struct pnut_keyfile_s kf;

  bench_run(b, names_step);

  file_begin(b, &kf, MESH_KEYS_MAX);
  assert_int_equal(pnut_keyfile_read(&kf), 0);
  assert_int_equal(kf.count, 4);
  assert_non_null(pnut_keyfile_find(&kf, MC_DIGITS ".id"));
  assert_non_null(pnut_keyfile_find(&kf, MT_DIGITS ".id"));
  assert_non_null(pnut_keyfile_find(&kf, MC_DIGITS "." CHANNEL));
  pnut_keyfile_deinit(&kf);
}

/****************************************************************************
 * Name: test_mesh_keys_cut
 *
 * Description:
 *   The power gone at each step of the first save.  Before the file is
 *   whole beside its place there are no keys, nothing is lost, and the next
 *   key is sealed under the secret that is there already, once Settings has
 *   answered for it again; after, the key is there.
 *
 ****************************************************************************/

static void cut_first_step(FAR struct bench_s *b, int n)
{
  if (n == 1)
    {
      assert_int_equal(put(b, MC, NULL, g_identity, 64, 0), 0);
    }
  else
    {
      assert_int_equal(b->saved, 0);
      bench_end(b);
    }
}

static void cut_again_step(FAR struct bench_s *b, int n)
{
  if (n == 1)
    {
      assert_int_equal(b->state, MESH_KEYFILE_KNOWN);
      assert_int_equal(b->why, -ENOENT);
      assert_int_equal(put(b, MC, NULL, g_other, 64, 0), 0);
    }
  else
    {
      assert_int_equal(b->saved, 0);
      assert_int_equal(b->sets, 1);
      bench_end(b);
    }
}

static void test_mesh_keys_cut(void **state)
{
  FAR struct bench_s *b = *state;
  char secret[PNUT_KEYFILE_SECRET_TEXT];
  size_t cuts[5];
  size_t len;
  int i;

  /* Before Settings has the secret: a first start, again */

  bench_run(b, cut_first_step);
  assert_int_equal(b->sets, 1);
  assert_int_equal(unlink(b->path), 0);
  b->secret[0] = '\0';
  bench_run(b, cut_first_step);
  assert_int_equal(b->sets, 1);
  len = slurp(b->path, g_file);
  strcpy(secret, b->secret);

  /* Once it has it, before the file; then the file cut short beside its
   * place
   */

  cuts[0] = 0;
  cuts[1] = 1;
  cuts[2] = 40;
  cuts[3] = len / 2;
  cuts[4] = len - 1;
  for (i = -1; i < 5; i++)
    {
      assert_int_equal(unlink(b->path), 0);
      if (i >= 0)
        {
          spill(b->temp, g_file, cuts[i]);
        }

      bench_run(b, cut_again_step);
      assert_string_equal(b->given[0], secret);
      assert_false(there(b->temp));
      bench_go(b, NULL);
      assert_int_equal(b->why, 0);
      assert_true(has(b, MC, NULL, g_other, 64));
      mesh_keys_deinit(&b->keys);
    }

  /* Whole, and not in its place yet */

  assert_int_equal(unlink(b->path), 0);
  spill(b->temp, g_file, len);
  bench_go(b, NULL);
  assert_int_equal(b->state, MESH_KEYFILE_KNOWN);
  assert_int_equal(b->why, 0);
  assert_true(has(b, MC, NULL, g_identity, 64));
  mesh_keys_deinit(&b->keys);
}

/****************************************************************************
 * Name: test_mesh_keys_refused
 *
 * Description:
 *   Settings could not write the secret, a new one or one it had already:
 *   the key is refused, nothing is sealed, and Settings is not asked again
 *   for it.  The next key, here one that waited, gives it the same secret,
 *   which it may have written since.
 *
 ****************************************************************************/

static void refused_step(FAR struct bench_s *b, int n)
{
  switch (n)
    {
      case 1:
        assert_int_equal(put(b, MC, NULL, g_identity, 64, 3), 0);
        assert_int_equal(put(b, MC, NULL, g_other, 64, 4), 0);
        break;

      case 2:
        assert_true(b->saved < 0);
        assert_int_equal(b->seq, 3);
        assert_int_equal(b->sets, 1);
        assert_null(mesh_keys_find(&b->keys, MC, NULL));
        assert_false(there(b->path));
        assert_false(there(b->temp));
        break;

      default:
        assert_int_equal(b->saved, 0);
        assert_int_equal(b->seq, 4);
        assert_int_equal(b->sets, 2);
        assert_string_equal(b->given[0], b->given[1]);
        bench_end(b);
        break;
    }
}

static void test_mesh_keys_refused(void **state)
{
  FAR struct bench_s *b = *state;
  char secret[PNUT_KEYFILE_SECRET_TEXT];

  b->how   = FAKE_REFUSES;
  b->times = 1;
  bench_run(b, refused_step);
  assert_int_equal(b->saves, 2);
  assert_false(b->early);

  assert_int_equal(unlink(b->path), 0);
  strcpy(secret, b->secret);
  b->times = 1;
  bench_run(b, refused_step);
  assert_int_equal(b->saves, 2);
  assert_false(b->early);
  assert_string_equal(b->secret, secret);
}

/****************************************************************************
 * Name: test_mesh_keys_unwritten
 *
 * Description:
 *   Settings has a secret that it has not written yet: the program started
 *   again before that, or the flash failed.  Nothing is sealed with it, a
 *   first file or one in a lost one's place, until Settings has answered
 *   for it: so a power cut right after leaves a file that opens.
 *
 ****************************************************************************/

static void unwritten_step(FAR struct bench_s *b, int n)
{
  if (n == 1)
    {
      if (b->state == MESH_KEYFILE_LOST)
        {
          assert_int_equal(mesh_keys_forget(&b->keys), 0);
        }

      assert_int_equal(put(b, MC, NULL, g_identity, 64, 0), 0);
    }
  else if (b->saves > 0)
    {
      bench_end(b);
    }
}

static void unwritten_check(FAR struct bench_s *b)
{
  char secret[PNUT_KEYFILE_SECRET_TEXT];

  strcpy(secret, b->secret);
  b->written = false;
  bench_run(b, unwritten_step);
  assert_int_equal(b->saved, 0);

  /* The power gone, and with it a secret Settings did not answer for */

  if (!b->written)
    {
      b->secret[0] = '\0';
    }

  bench_go(b, NULL);
  assert_int_equal(b->state, MESH_KEYFILE_KNOWN);
  assert_true(has(b, MC, NULL, g_identity, 64));
  mesh_keys_deinit(&b->keys);
  assert_string_equal(b->secret, secret);
}

static void test_mesh_keys_unwritten(void **state)
{
  FAR struct bench_s *b = *state;
  size_t len;

  assert_int_equal(pnut_keyfile_newsecret(b->secret), 0);
  unwritten_check(b);

  /* A file sealed with another secret, which is gone */

  assert_int_equal(unlink(b->path), 0);
  len = file_three(b);
  assert_int_equal(pnut_keyfile_newsecret(b->secret), 0);
  assert_true(same(b->path, g_file, len));
  unwritten_check(b);
}

/****************************************************************************
 * Name: test_mesh_keys_away
 *
 * Description:
 *   Settings goes as the secret comes: it is given the same one again,
 *   twice at most, and then the key is refused with nothing sealed.  Stopped
 *   as that is told, one that waits behind it is told no more.
 *
 ****************************************************************************/

static void away_step(FAR struct bench_s *b, int n)
{
  if (n == 1)
    {
      assert_int_equal(put(b, MC, NULL, g_identity, 64, 0), 0);
    }
  else
    {
      bench_end(b);
    }
}

static void away_stop_step(FAR struct bench_s *b, int n)
{
  if (n == 1)
    {
      assert_int_equal(put(b, MC, NULL, g_identity, 64, 0), 0);
      assert_int_equal(put(b, MT, NULL, g_other, 64, 0), 0);
    }
  else
    {
      mesh_keys_stop(&b->keys);
      assert_int_equal(pnut_timer_start(b->loop, 100, 0, bench_enough, NULL,
                                        NULL), 0);
    }
}

static void test_mesh_keys_away(void **state)
{
  FAR struct bench_s *b = *state;

  b->how   = FAKE_GOES;
  b->times = 100;
  bench_run(b, away_stop_step);
  assert_int_equal(b->saves, 1);
  assert_int_equal(b->saved, -ETIMEDOUT);
  assert_int_equal(b->keys.nsets, 0);
  assert_false(there(b->path));

  bench_run(b, away_step);
  assert_true(b->saved < 0);
  assert_true(b->sets >= 1 && b->sets <= 3);
  assert_false(there(b->path));
  assert_false(there(b->temp));

  b->times = 1;
  bench_run(b, away_step);
  assert_int_equal(b->saved, 0);
  assert_int_equal(b->sets, 2);
  assert_string_equal(b->given[0], b->given[1]);
  assert_string_equal(b->given[1], b->secret);
  assert_false(b->early);
  assert_true(there(b->path));
}

/****************************************************************************
 * Name: test_mesh_keys_silent
 *
 * Description:
 *   Settings never answers: the same secret three times, each until the
 *   call's time is up, and the key is refused with nothing sealed.  So is
 *   one that waited behind it, which has no time left for three more; and
 *   what Settings was given is wiped at the end.
 *
 ****************************************************************************/

static void silent_step(FAR struct bench_s *b, int n)
{
  if (n == 1)
    {
      assert_int_equal(put(b, MC, NULL, g_identity, 64, 1), 0);
      assert_int_equal(put(b, MT, NULL, g_other, 64, 2), 0);
      return;
    }

  assert_true(b->saved < 0);
  assert_int_equal(b->seq, n - 1);
  assert_int_equal(b->sets, 3);
  if (n == 3)
    {
      bench_end(b);
    }
}

static void test_mesh_keys_silent(void **state)
{
  FAR struct bench_s *b = *state;

  b->how   = FAKE_SILENT;
  b->times = 100;
  bench_run(b, silent_step);
  assert_int_equal(b->saves, 2);
  assert_string_equal(b->given[0], b->given[1]);
  assert_string_equal(b->given[0], b->given[2]);
  assert_int_equal(strlen(b->given[0]), 64);
  assert_false(left(b, b->given[0]));
  assert_false(there(b->path));
  assert_false(there(b->temp));
}

/****************************************************************************
 * Name: test_mesh_keys_ask_again
 *
 * Description:
 *   An error from Settings is no answer: it is asked again, and the file
 *   that opens then was never lost.  A Settings that goes later changes
 *   nothing.
 *
 ****************************************************************************/

static void ask_step(FAR struct bench_s *b, int n)
{
  if (n == 1)
    {
      assert_int_equal(b->state, MESH_KEYFILE_KNOWN);
      assert_int_equal(b->why, 0);
      assert_int_equal(b->gets, 3);
      assert_true(has(b, MC, NULL, g_identity, 64));
      assert_int_equal(strlen(b->secret), 64);
      assert_false(left(b, b->secret));
      fake_go(b);
      assert_int_equal(put(b, MC, NULL, g_other, 64, 0), 0);
    }
  else
    {
      assert_int_equal(b->saved, 0);
      assert_int_equal(pnut_timer_start(b->loop, 300, 0, bench_enough, NULL,
                                        NULL), 0);
    }
}

static void test_mesh_keys_ask_again(void **state)
{
  FAR struct bench_s *b = *state;

  file_three(b);
  b->get_errors = 2;
  bench_go(b, ask_step);
  assert_int_equal(b->states, 1);
  assert_int_equal(b->gets, 3);
  assert_int_equal(b->sets, 0);
  assert_true(has(b, MC, NULL, g_other, 64));
  assert_true(has(b, MT, NULL, g_other, 64));
  mesh_keys_deinit(&b->keys);
}

/****************************************************************************
 * Name: test_mesh_keys_read_again
 *
 * Description:
 *   A flash that does not read is no lost file: nothing is told, no key is
 *   taken, and it is read again until it does.
 *
 ****************************************************************************/

static void read_later(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct bench_s *b = arg;

  assert_int_equal(b->events, 0);
  assert_int_equal(mesh_keys_state(&b->keys), MESH_KEYFILE_UNREAD);
  assert_int_equal(put(b, MC, NULL, g_other, 64, 0), -EAGAIN);
  assert_int_equal(mesh_keys_remove(&b->keys, MC, CHANNEL), -ENOENT);
  assert_int_equal(mesh_keys_forget(&b->keys), -EPERM);
  assert_null(mesh_keys_find(&b->keys, MC, NULL));
  assert_int_equal(rmdir(b->path), 0);
  spill(b->path, g_file, slurp(b->temp, g_file));
  assert_int_equal(unlink(b->temp), 0);
}

static void test_mesh_keys_read_again(void **state)
{
  FAR struct bench_s *b = *state;

  /* A folder in the file's place, the file kept aside */

  file_three(b);
  assert_int_equal(rename(b->path, b->temp), 0);
  assert_int_equal(mkdir(b->path, 0700), 0);
  b->later = read_later;
  bench_go(b, NULL);
  assert_int_equal(b->state, MESH_KEYFILE_KNOWN);
  assert_int_equal(b->why, 0);
  assert_int_equal(b->gets, 1);
  assert_true(has(b, MC, NULL, g_identity, 64));
  mesh_keys_deinit(&b->keys);
}

/****************************************************************************
 * Name: test_mesh_keys_lost
 *
 * Description:
 *   A file that does not open, for each reason: it is lost, and nothing
 *   writes over it.  A new identity the owner agreed to does, and every
 *   other key is gone with it.  A new secret comes first where the secret
 *   was what was missing; else Settings is given the one it has again.
 *
 ****************************************************************************/

static size_t g_len;
static int g_why;

static void lost_step(FAR struct bench_s *b, int n)
{
  switch (n)
    {
      case 1:
        assert_int_equal(b->state, MESH_KEYFILE_LOST);
        assert_int_equal(b->why, g_why);
        assert_null(mesh_keys_find(&b->keys, MC, NULL));
        assert_null(mesh_keys_channel(&b->keys, MC, 0));
        assert_int_equal(put(b, MC, NULL, g_other, 64, 0), -EPERM);
        assert_int_equal(put(b, MC, CHANNEL, g_channel, 16, 0), -EPERM);
        assert_int_equal(mesh_keys_remove(&b->keys, MC, CHANNEL), -ENOENT);

        /* Agreed for the next one, and spent on it, though it is no key */

        assert_int_equal(mesh_keys_forget(&b->keys), 0);
        assert_int_equal(put(b, MC, NULL, g_other, 0, 0), -EINVAL);
        assert_int_equal(put(b, MC, NULL, g_other, 64, 0), -EPERM);
        assert_true(same(b->path, g_file, g_len));

        assert_int_equal(mesh_keys_forget(&b->keys), 0);
        assert_int_equal(mesh_keys_state(&b->keys), MESH_KEYFILE_LOST);
        assert_int_equal(put(b, MC, NULL, g_other, 64, 5), 0);
        assert_int_equal(put(b, MC, CHANNEL, g_channel, 16, 0), -EPERM);
        assert_int_equal(mesh_keys_forget(&b->keys), -EBUSY);
        assert_int_equal(mesh_keys_state(&b->keys), MESH_KEYFILE_LOST);
        break;

      case 2:
        assert_int_equal(b->states, 2);
        assert_int_equal(b->state, MESH_KEYFILE_KNOWN);
        assert_int_equal(b->why, 0);
        assert_int_equal(b->saves, 0);
        break;

      default:
        assert_int_equal(b->saved, 0);
        assert_int_equal(b->seq, 5);
        assert_true(has(b, MC, NULL, g_other, 64));
        assert_null(mesh_keys_find(&b->keys, MT, NULL));
        bench_end(b);
        break;
    }
}

static void lost_check(FAR struct bench_s *b, int why)
{
  char secret[PNUT_KEYFILE_SECRET_TEXT];

  strcpy(secret, b->secret);
  g_why = why;
  bench_run(b, lost_step);
  assert_int_equal(b->saves, 1);
  assert_int_equal(b->sets, 1);
  assert_true(secret[0] == '\0' || strcmp(b->given[0], secret) == 0);

  bench_go(b, NULL);
  assert_int_equal(b->state, MESH_KEYFILE_KNOWN);
  assert_int_equal(b->why, 0);
  assert_true(has(b, MC, NULL, g_other, 64));
  assert_null(mesh_keys_find(&b->keys, MT, NULL));
  assert_null(mesh_keys_channel(&b->keys, MC, 0));
  mesh_keys_deinit(&b->keys);
  assert_int_equal(unlink(b->path), 0);
}

static void test_mesh_keys_lost(void **state)
{
  FAR struct bench_s *b = *state;
  struct pnut_keyfile_s kf;
  char name[PNUT_KEY_NAME_MAX];
  int i;

  /* Its secret gone from Settings */

  g_len = file_three(b);
  b->secret[0] = '\0';
  lost_check(b, -ENOKEY);

  /* Damaged */

  g_len = file_three(b);
  g_file[60] ^= 1;
  spill(b->path, g_file, g_len);
  lost_check(b, -EBADMSG);

  /* More keys than there is room for */

  file_begin(b, &kf, MESH_KEYS_MAX + 1);
  assert_int_equal(pnut_keyfile_read(&kf), -ENOENT);
  for (i = 0; i <= MESH_KEYS_MAX; i++)
    {
      snprintf(name, sizeof(name), MC_DIGITS ".ch:%d", i);
      assert_int_equal(pnut_keyfile_set(&kf, name, g_channel, 16), 0);
    }

  file_write(&kf);
  g_len = slurp(b->path, g_file);
  lost_check(b, -EFBIG);
}

/****************************************************************************
 * Name: test_mesh_keys_lost_kept
 *
 * Description:
 *   The new identity over a lost file is not saved, for Settings or for the
 *   flash: the file is as it was, and still lost, and the owner's yes was
 *   for that one key alone.
 *
 ****************************************************************************/

static void kept_step(FAR struct bench_s *b, int n)
{
  if (n == 1)
    {
      assert_int_equal(b->state, MESH_KEYFILE_LOST);
      assert_int_equal(mesh_keys_forget(&b->keys), 0);
      assert_int_equal(put(b, MC, NULL, g_other, 64, 0), 0);
    }
  else
    {
      assert_int_equal(b->states, 1);
      assert_true(b->saved < 0);
      assert_int_equal(mesh_keys_state(&b->keys), MESH_KEYFILE_LOST);
      assert_null(mesh_keys_find(&b->keys, MC, NULL));
      assert_int_equal(put(b, MC, NULL, g_other, 64, 0), -EPERM);
      bench_end(b);
    }
}

static void test_mesh_keys_lost_kept(void **state)
{
  FAR struct bench_s *b = *state;

  g_len = file_three(b);
  b->secret[0] = '\0';
  b->how   = FAKE_REFUSES;
  b->times = 1;
  bench_run(b, kept_step);
  assert_int_equal(b->sets, 1);
  assert_true(same(b->path, g_file, g_len));

  jam(b);
  bench_run(b, kept_step);
  assert_int_equal(b->sets, 1);
  unjam(b);
  assert_true(same(b->path, g_file, g_len));
}

/****************************************************************************
 * Name: test_mesh_keys_newer
 *
 * Description:
 *   A newer system's file: said so, with the secret and without it, and
 *   nothing writes over it, agreed or not.
 *
 ****************************************************************************/

static void newer_step(FAR struct bench_s *b, int n)
{
  assert_int_equal(n, 1);
  assert_int_equal(b->state, MESH_KEYFILE_NEWER);
  assert_int_equal(b->why, -ENOTSUP);
  assert_true(b->secret[0] == '\0' || !left(b, b->secret));
  assert_null(mesh_keys_find(&b->keys, MC, NULL));
  assert_int_equal(put(b, MC, NULL, g_other, 64, 0), -ENOTSUP);
  assert_int_equal(mesh_keys_remove(&b->keys, MC, CHANNEL), -ENOENT);
  assert_int_equal(mesh_keys_forget(&b->keys), -EPERM);
  assert_int_equal(put(b, MC, NULL, g_other, 64, 0), -ENOTSUP);
  assert_int_equal(pnut_timer_start(b->loop, 100, 0, bench_enough, NULL,
                                    NULL), 0);
}

static void test_mesh_keys_newer(void **state)
{
  FAR struct bench_s *b = *state;

  g_len = file_three(b);
  g_file[AT_VER]++;
  spill(b->path, g_file, g_len);
  bench_run(b, newer_step);
  assert_int_equal(b->events, 1);
  assert_true(same(b->path, g_file, g_len));

  b->secret[0] = '\0';
  bench_run(b, newer_step);
  assert_int_equal(b->sets, 0);
  assert_true(same(b->path, g_file, g_len));
}

/****************************************************************************
 * Name: test_mesh_keys_save_fails
 *
 * Description:
 *   A new identity is in use once it is saved: until then, and when the
 *   save fails, the old one is.  A first one that fails is none, and the
 *   next needs no new secret.
 *
 ****************************************************************************/

static void fails_step(FAR struct bench_s *b, int n)
{
  switch (n)
    {
      case 1:
        jam(b);
        assert_int_equal(put(b, MC, NULL, g_other, 64, 1), 0);
        assert_true(has(b, MC, NULL, g_identity, 64));
        assert_int_equal(put(b, MC, "ch:2", g_channel, 16, 2), 0);
        break;

      case 2:
        assert_true(b->saved < 0);
        assert_int_equal(b->seq, 1);
        assert_true(has(b, MC, NULL, g_identity, 64));
        break;

      case 3:
        assert_true(b->saved < 0);
        assert_int_equal(b->seq, 2);
        assert_null(mesh_keys_find(&b->keys, MC, "ch:2"));
        assert_true(has(b, MC, CHANNEL, g_channel, 16));
        assert_true(same(b->path, g_file, g_len));
        unjam(b);
        assert_int_equal(put(b, MC, NULL, g_other, 64, 3), 0);
        assert_true(has(b, MC, NULL, g_identity, 64));
        break;

      default:
        assert_int_equal(b->saved, 0);
        assert_true(has(b, MC, NULL, g_other, 64));
        bench_end(b);
        break;
    }
}

static void fails_first_step(FAR struct bench_s *b, int n)
{
  switch (n)
    {
      case 1:
        assert_int_equal(put(b, MC, NULL, g_identity, 64, 0), 0);
        break;

      case 2:
        assert_true(b->saved < 0);
        assert_int_equal(b->sets, 1);
        assert_int_equal(mesh_keys_state(&b->keys), MESH_KEYFILE_KNOWN);
        assert_null(mesh_keys_find(&b->keys, MC, NULL));
        assert_int_equal(mkdir(b->files, 0700), 0);
        assert_int_equal(put(b, MC, NULL, g_identity, 64, 0), 0);
        break;

      default:
        assert_int_equal(b->saved, 0);
        assert_int_equal(b->sets, 1);
        bench_end(b);
        break;
    }
}

static void test_mesh_keys_save_fails(void **state)
{
  FAR struct bench_s *b = *state;

  g_len = file_three(b);
  bench_run(b, fails_step);
  bench_go(b, NULL);
  assert_true(has(b, MC, NULL, g_other, 64));
  assert_true(has(b, MT, NULL, g_other, 64));
  assert_true(has(b, MC, CHANNEL, g_channel, 16));
  assert_null(mesh_keys_find(&b->keys, MC, "ch:2"));
  mesh_keys_deinit(&b->keys);

  /* The folder is not there: no file, no keys, and none saved */

  assert_int_equal(unlink(b->path), 0);
  assert_int_equal(rmdir(b->files), 0);
  b->secret[0] = '\0';
  bench_run(b, fails_first_step);
  assert_true(there(b->path));
}

/****************************************************************************
 * Name: test_mesh_keys_unknown
 *
 * Description:
 *   Names not known, a newer system's, stay in the file through every
 *   change, and are nobody's channels.
 *
 ****************************************************************************/

static void unknown_step(FAR struct bench_s *b, int n)
{
  if (n == 1)
    {
      assert_int_equal(b->state, MESH_KEYFILE_KNOWN);
      assert_null(mesh_keys_find(&b->keys, MC, NULL));
      assert_null(mesh_keys_channel(&b->keys, MC, 0));
      assert_int_equal(put(b, MC, CHANNEL, g_channel, 16, 0), 0);
    }
  else if (n == 2)
    {
      assert_int_equal(mesh_keys_remove(&b->keys, MC, CHANNEL), 0);
      assert_int_equal(put(b, MC, NULL, g_identity, 64, 0), 0);
    }
  else
    {
      assert_int_equal(b->saved, 0);
      bench_end(b);
    }
}

static void test_mesh_keys_unknown(void **state)
{
  FAR const struct pnut_key_s *key;
  FAR struct bench_s *b = *state;
  struct pnut_keyfile_s kf;

  file_begin(b, &kf, 4);
  assert_int_equal(pnut_keyfile_read(&kf), -ENOENT);
  assert_int_equal(pnut_keyfile_set(&kf, MC_DIGITS "-new", g_other, 33), 0);
  assert_int_equal(pnut_keyfile_set(&kf, "share", g_other, 5), 0);
  file_write(&kf);

  bench_run(b, unknown_step);

  file_begin(b, &kf, 4);
  assert_int_equal(pnut_keyfile_read(&kf), 0);
  assert_int_equal(kf.count, 3);
  key = pnut_keyfile_find(&kf, MC_DIGITS "-new");
  assert_non_null(key);
  assert_int_equal(key->len, 33);
  assert_memory_equal(key->data, g_other, 33);
  key = pnut_keyfile_find(&kf, "share");
  assert_non_null(key);
  assert_int_equal(key->len, 5);
  assert_non_null(pnut_keyfile_find(&kf, MC_DIGITS ".id"));
  pnut_keyfile_deinit(&kf);
}

/****************************************************************************
 * Name: test_mesh_keys_many
 *
 * Description:
 *   Two meshes with an identity and 32 channels each, 66 keys, all there at
 *   the next start; and room for some more, but not past the file's.
 *
 ****************************************************************************/

static int many_put(FAR struct bench_s *b, int i)
{
  char channel[MESH_KEYS_CHANNEL_MAX];
  uint8_t key[32];

  memset(key, i + 1, sizeof(key));
  snprintf(channel, sizeof(channel), "ch:%016x", i);
  return put(b, i % 2 == 0 ? MC : MT, i < 2 ? NULL : channel, key,
             i < 2 ? 32 : 16, i);
}

static void many_step(FAR struct bench_s *b, int n)
{
  if (n > 1)
    {
      assert_int_equal(b->saved, 0);
      assert_int_equal(b->seq, n - 2);
    }

  if (n <= 66)
    {
      assert_int_equal(many_put(b, n - 1), 0);
    }
  else
    {
      bench_end(b);
    }
}

static void full_step(FAR struct bench_s *b, int n)
{
  uint8_t key[16];

  if (n <= MESH_KEYS_MAX - 66 + 1)
    {
      assert_true(n == 1 || b->saved == 0);
      assert_int_equal(many_put(b, 66 + n - 1), n <= MESH_KEYS_MAX - 66 ?
                       0 : -ENOSPC);
      if (n > MESH_KEYS_MAX - 66)
        {
          /* The one refused is wiped: many_put() made it so */

          memset(key, MESH_KEYS_MAX + 1, sizeof(key));
          assert_false(left(b, key));

          /* One in the place of another needs none; one after it does */

          assert_int_equal(put(b, MC, NULL, g_other, 64, 0), 0);
          assert_int_equal(many_put(b, MESH_KEYS_MAX), 0);
        }
    }
  else if (n == MESH_KEYS_MAX - 66 + 2)
    {
      assert_int_equal(b->saved, 0);
    }
  else
    {
      assert_int_equal(b->saved, -ENOSPC);
      bench_end(b);
    }
}

static void test_mesh_keys_many(void **state)
{
  FAR struct bench_s *b = *state;
  char channel[MESH_KEYS_CHANNEL_MAX];
  uint8_t key[32];
  int i;

  bench_run(b, many_step);

  bench_go(b, NULL);
  assert_int_equal(b->why, 0);
  for (i = 0; i < 66; i++)
    {
      memset(key, i + 1, sizeof(key));
      snprintf(channel, sizeof(channel), "ch:%016x", i);
      assert_true(has(b, i % 2 == 0 ? MC : MT, i < 2 ? NULL : channel, key,
                      i < 2 ? 32 : 16));
    }

  assert_non_null(mesh_keys_channel(&b->keys, MC, 31));
  assert_null(mesh_keys_channel(&b->keys, MC, 32));
  assert_non_null(mesh_keys_channel(&b->keys, MT, 31));
  assert_null(mesh_keys_channel(&b->keys, MT, 32));
  mesh_keys_deinit(&b->keys);

  bench_run(b, full_step);
  assert_int_equal(b->events, MESH_KEYS_MAX - 66 + 3);
}

/****************************************************************************
 * Name: test_mesh_keys_remove
 *
 * Description:
 *   A channel's key goes at once here, and from the file with no more
 *   asked, many together; never the identity.  One whose write fails is
 *   back at the next start.  Either way the writes come to an end.
 *
 ****************************************************************************/

static void remove_ended(FAR struct pnut_loop_s *loop,
                         FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct bench_s *b = arg;

  /* Each write has a nonce of its own: the file moves with it */

  assert_true(same(b->path, g_file, g_len));
  assert_false(b->keys.removed);
  pnut_loop_stop(loop, 0);
}

static void remove_written(FAR struct pnut_loop_s *loop,
                           FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct bench_s *b = arg;

  g_len = slurp(b->path, g_file);
  assert_int_equal(pnut_timer_start(loop, 100, 0, remove_ended, b, NULL),
                   0);
}

static void remove_step(FAR struct bench_s *b, int n)
{
  FAR const char *channel;
  int left = 0;

  if (n > 1)
    {
      return;
    }

  /* As the layer takes out those that its list has not, but for one */

  while ((channel = mesh_keys_channel(&b->keys, MC, left)) != NULL)
    {
      if (strcmp(channel, "ch:3") == 0)
        {
          left++;
        }
      else
        {
          assert_int_equal(mesh_keys_remove(&b->keys, MC, channel), 0);
        }
    }

  assert_int_equal(left, 1);
  assert_null(mesh_keys_find(&b->keys, MC, "ch:1"));
  assert_true(has(b, MC, "ch:3", g_channel, 16));
  assert_int_equal(mesh_keys_remove(&b->keys, MC, "ch:1"), -ENOENT);
  assert_int_equal(mesh_keys_remove(&b->keys, MC, NULL), -ENOENT);
  assert_int_equal(mesh_keys_remove(&b->keys, MC, ""), -ENOENT);
  assert_int_equal(mesh_keys_remove(&b->keys, MC, "id"), -ENOENT);
  assert_true(has(b, MC, NULL, g_identity, 64));
  assert_int_equal(pnut_timer_start(b->loop, 100, 0, remove_written, b,
                                    NULL), 0);
}

static void test_mesh_keys_remove(void **state)
{
  FAR struct bench_s *b = *state;
  struct pnut_keyfile_s kf;
  char name[PNUT_KEY_NAME_MAX];
  uint8_t was[1024];
  size_t len;
  int i;

  file_three(b);
  file_begin(b, &kf, MESH_KEYS_MAX);
  assert_int_equal(pnut_keyfile_read(&kf), 0);
  for (i = 0; i < 6; i++)
    {
      snprintf(name, sizeof(name), MC_DIGITS ".ch:%d", i);
      assert_int_equal(pnut_keyfile_set(&kf, name, g_channel, 16), 0);
    }

  file_write(&kf);
  len = slurp(b->path, was);

  jam(b);
  bench_run(b, remove_step);
  assert_int_equal(b->events, 1);
  unjam(b);
  assert_true(same(b->path, was, len));

  bench_run(b, remove_step);
  assert_int_equal(b->events, 1);

  bench_go(b, NULL);
  assert_string_equal(mesh_keys_channel(&b->keys, MC, 0), "ch:3");
  assert_null(mesh_keys_channel(&b->keys, MC, 1));
  assert_true(has(b, MC, NULL, g_identity, 64));
  assert_true(has(b, MT, NULL, g_other, 64));
  mesh_keys_deinit(&b->keys);
}

/****************************************************************************
 * Name: test_mesh_keys_queue
 *
 * Description:
 *   Keys that come while one is saved wait their turn, four in all, and are
 *   answered in order; of two for one name the later stays.  A key removed
 *   meanwhile goes with the next write.  What waited is wiped.
 *
 ****************************************************************************/

static void queue_step(FAR struct bench_s *b, int n)
{
  FAR const uint8_t *p = (FAR const uint8_t *)b->keys.sets;
  size_t i;

  if (n == 1)
    {
      assert_int_equal(put(b, MC, NULL, g_channel, 16, 1), 0);
      assert_int_equal(put(b, MT, "ch:9", g_channel, 16, 2), 0);
      assert_int_equal(put(b, MC, NULL, g_other, 64, 3), 0);
      assert_int_equal(put(b, MC, "ch:9", g_channel, 16, 4), 0);
      assert_int_equal(put(b, MC, "ch:8", g_channel, 16, 5), -EBUSY);
      assert_int_equal(mesh_keys_remove(&b->keys, MC, CHANNEL), 0);
      assert_int_equal(mesh_keys_remove(&b->keys, MC, "ch:9"), -ENOENT);
      return;
    }

  assert_int_equal(b->saved, 0);
  assert_int_equal(b->seq, n - 1);
  assert_null(mesh_keys_find(&b->keys, MC, CHANNEL));
  if (n == 5)
    {
      assert_true(has(b, MC, NULL, g_other, 64));
      for (i = 0; i < sizeof(b->keys.sets); i++)
        {
          assert_int_equal(p[i], 0);
        }

      bench_end(b);
    }
}

static void test_mesh_keys_queue(void **state)
{
  FAR struct bench_s *b = *state;

  file_three(b);
  bench_run(b, queue_step);

  bench_go(b, NULL);
  assert_true(has(b, MC, NULL, g_other, 64));
  assert_true(has(b, MT, NULL, g_other, 64));
  assert_true(has(b, MC, "ch:9", g_channel, 16));
  assert_true(has(b, MT, "ch:9", g_channel, 16));
  assert_null(mesh_keys_find(&b->keys, MC, CHANNEL));
  mesh_keys_deinit(&b->keys);
}

/****************************************************************************
 * Name: test_mesh_keys_no_job
 *
 * Description:
 *   The loop has no room for a job more: a key is refused at once and an
 *   old one stays, what was removed waits for the next write, and one that
 *   comes when there is room again is saved with it.
 *
 ****************************************************************************/

static void no_job_run(FAR void *arg)
{
  usleep(20000);
}

static void no_job_later(FAR struct pnut_loop_s *loop,
                         FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct bench_s *b = arg;

  assert_int_equal(b->saves, 1);
  assert_int_equal(put(b, MC, NULL, g_channel, 16, 0), 0);
}

static void no_job_step(FAR struct bench_s *b, int n)
{
  int jobs = 0;

  if (n == 1)
    {
      assert_int_equal(put(b, MC, NULL, g_other, 64, 0), 0);
      assert_int_equal(mesh_keys_remove(&b->keys, MC, CHANNEL), 0);
    }
  else if (n == 2)
    {
      assert_int_equal(b->saved, 0);
      while (pnut_job_submit(b->loop, no_job_run, NULL, NULL) == 0)
        {
          jobs++;
        }

      assert_true(jobs > 0 && jobs < 20);
      assert_int_equal(put(b, MC, NULL, g_identity, 64, 0), -EBUSY);
      assert_true(has(b, MC, NULL, g_other, 64));
      assert_int_equal(pnut_timer_start(b->loop, 1000, 0, no_job_later, b,
                                        NULL), 0);
    }
  else
    {
      assert_int_equal(b->saved, 0);
      bench_end(b);
    }
}

static void test_mesh_keys_no_job(void **state)
{
  FAR struct bench_s *b = *state;

  file_three(b);
  bench_run(b, no_job_step);

  bench_go(b, NULL);
  assert_true(has(b, MC, NULL, g_channel, 16));
  assert_null(mesh_keys_find(&b->keys, MC, CHANNEL));
  mesh_keys_deinit(&b->keys);
}

/****************************************************************************
 * Name: test_mesh_keys_stopped
 *
 * Description:
 *   The program stopped while a key is saved, or while Settings is asked:
 *   nothing more is told, no key is left in memory, and the file is whole,
 *   with the old key or the new one.
 *
 ****************************************************************************/

static void stopped_step(FAR struct bench_s *b, int n)
{
  assert_int_equal(put(b, MC, NULL, g_other, 64, 0), 0);
  assert_int_equal(put(b, MC, "ch:9", g_channel, 16, 0), 0);
  bench_end(b);
}

/* Stopped with the loop running on, until the worker is done */

static void stopped_on_step(FAR struct bench_s *b, int n)
{
  assert_int_equal(put(b, MC, NULL, g_other, 64, 0), 0);
  mesh_keys_stop(&b->keys);
  assert_int_equal(pnut_timer_start(b->loop, 100, 0, bench_enough, NULL,
                                    NULL), 0);
}

static void test_mesh_keys_stopped(void **state)
{
  FAR struct bench_s *b = *state;

  file_three(b);
  bench_run(b, stopped_step);
  assert_int_equal(b->events, 1);
  assert_false(left(b, g_channel));
  assert_false(left(b, g_other));

  bench_go(b, NULL);
  assert_int_equal(b->why, 0);
  assert_true(has(b, MC, NULL, g_other, 64) ||
              has(b, MC, NULL, g_identity, 64));
  mesh_keys_deinit(&b->keys);

  bench_run(b, stopped_on_step);
  assert_int_equal(b->events, 1);

  assert_int_equal(unlink(b->path), 0);
  b->secret[0] = '\0';
  b->how   = FAKE_SILENT;
  b->times = 100;
  bench_run(b, stopped_step);
  assert_int_equal(b->events, 1);
  assert_false(there(b->path));
}

/****************************************************************************
 * Name: test_mesh_keys_after
 *
 * Description:
 *   What is asked once it was stopped: no key is taken, removed or agreed
 *   to be lost, none is left in memory, and nothing is written.
 *
 ****************************************************************************/

static void after_step(FAR struct bench_s *b, int n)
{
  mesh_keys_stop(&b->keys);
  assert_int_equal(mesh_keys_forget(&b->keys), -EPERM);
  assert_int_equal(put(b, MC, NULL, g_other, 64, 0), -EAGAIN);
  assert_int_equal(mesh_keys_remove(&b->keys, MC, CHANNEL), -ENOENT);
  assert_int_equal(pnut_timer_start(b->loop, 100, 0, bench_enough, NULL,
                                    NULL), 0);
}

static void test_mesh_keys_after(void **state)
{
  FAR struct bench_s *b = *state;

  g_len = file_three(b);
  bench_go(b, after_step);
  assert_int_equal(b->events, 1);
  assert_true(has(b, MC, NULL, g_identity, 64));
  assert_true(has(b, MC, CHANNEL, g_channel, 16));
  assert_int_equal(b->keys.nsets, 0);
  mesh_keys_deinit(&b->keys);
  assert_true(same(b->path, g_file, g_len));

  g_file[60] ^= 1;
  spill(b->path, g_file, g_len);
  bench_go(b, after_step);
  assert_int_equal(b->events, 1);
  assert_int_equal(b->state, MESH_KEYFILE_LOST);
  assert_false(left(b, g_other));
  mesh_keys_deinit(&b->keys);
  assert_true(same(b->path, g_file, g_len));
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_mesh_keys_first, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mesh_keys_names, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mesh_keys_cut, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mesh_keys_refused, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mesh_keys_unwritten, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mesh_keys_away, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mesh_keys_silent, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mesh_keys_ask_again, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mesh_keys_read_again, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mesh_keys_lost, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mesh_keys_lost_kept, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mesh_keys_newer, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mesh_keys_save_fails, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mesh_keys_unknown, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mesh_keys_many, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mesh_keys_remove, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mesh_keys_queue, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mesh_keys_no_job, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mesh_keys_stopped, bench_setup,
                                    bench_teardown),
    cmocka_unit_test_setup_teardown(test_mesh_keys_after, bench_setup,
                                    bench_teardown),
  };

  return cmocka_run_group_tests_name("mesh keys", tests, NULL, NULL);
}
