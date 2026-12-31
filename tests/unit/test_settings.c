/****************************************************************************
 * pnut-os/tests/unit/test_settings.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <limits.h>
#include <semaphore.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

#include <cmocka.h>

#include <pnut/client.h>
#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/msg.h>
#include <pnut/timer.h>
#include <pnut/worker.h>

#include "settings.h"
#include "settings_store.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define OWNER  "test.owner"

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct fixture_s
{
  struct settings_store_s store;
  pnut_settings_register_request_t reg;
  pnut_setting_value_t value;
  pnut_settings_values_t values;
  pnut_settings_schema_t schema;
  uint8_t file[4096];
  bool load;
  uint32_t code;
};

/* A Settings module in a loop, and a client of it */

struct service_s
{
  FAR struct pnut_loop_s *loop;
  struct settings_s settings;
  struct pnut_settings_client_s client;
  pnut_settings_register_request_t reg;
  char dir[64];
  bool reread;                    /* Only read the value back */
  bool two;                       /* Two owners, then wait */
  struct pnut_settings_change_reader_s changes;
  int nchanges;                   /* Changes announced */
  char keys[16][66];              /* Their keys */
  uint32_t versions[16];          /* And versions */
  int step;                       /* Where the calls have got to */
  int status;                     /* The last answer's */
  uint32_t code;                  /* And its detail's code, if any */
  pnut_setting_value_t value;     /* A Get's answer */
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct settings_limits_s g_limits =
{
  .owners   = 4,
  .per_owner = 32,
  .secrets  = 2,
};

/* Settings' key for secrets in the tests, and another */

static const uint8_t g_key[SETTINGS_KEY_BYTES] =
{
  1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
  17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32
};

static const uint8_t g_other_key[SETTINGS_KEY_BYTES] =
{
  32, 31, 30, 29, 28, 27, 26, 25, 24, 23, 22, 21, 20, 19, 18, 17,
  16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1
};

/* Nonces: a count, so that each differs; or none, when told to fail */

static int g_nonces;
static bool g_no_random;

static int test_random(FAR void *arg, FAR uint8_t *buf, size_t len)
{
  size_t i;

  if (g_no_random)
    {
      return -EIO;
    }

  g_nonces++;
  for (i = 0; i < len; i++)
    {
      buf[i] = (uint8_t)(g_nonces + i);
    }

  return OK;
}

static const char * const g_colours[] =
{
  "red", "green", "blue"
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Declarations and values */

static FAR pnut_setting_t *declare(FAR pnut_settings_register_request_t *r,
                                   FAR const char *key, int type)
{
  FAR pnut_setting_t *s = &r->settings[r->settings_count++];

  memset(s, 0, sizeof(*s));
  strcpy(s->key, key);
  s->type = type;
  return s;
}

static void declare_int(FAR pnut_settings_register_request_t *r,
                        FAR const char *key, int64_t min, int64_t max,
                        int64_t def)
{
  FAR pnut_setting_t *s = declare(r, key, PNUT_SETTING_TYPE_INTEGER);

  s->min = min;
  s->max = max;
  s->has_default_value             = true;
  s->default_value.which_value     = PNUT_SETTING_VALUE_INTEGER_TAG;
  s->default_value.value.integer   = def;
}

static void declare_string(FAR pnut_settings_register_request_t *r,
                           FAR const char *key, uint32_t max,
                           FAR const char *def)
{
  FAR pnut_setting_t *s = declare(r, key, PNUT_SETTING_TYPE_STRING);

  s->max_length = max;
  s->has_default_value         = true;
  s->default_value.which_value = PNUT_SETTING_VALUE_TEXT_TAG;
  strcpy(s->default_value.value.text, def);
}

static void declare_choice(FAR pnut_settings_register_request_t *r,
                           FAR const char *key, FAR const char *def)
{
  FAR pnut_setting_t *s = declare(r, key, PNUT_SETTING_TYPE_CHOICE);
  int i;

  for (i = 0; i < 3; i++)
    {
      strcpy(s->choices[s->choices_count++], g_colours[i]);
    }

  s->has_default_value         = true;
  s->default_value.which_value = PNUT_SETTING_VALUE_TEXT_TAG;
  strcpy(s->default_value.value.text, def);
}

static void page(FAR pnut_settings_register_request_t *r, bool first,
                 bool last)
{
  memset(r, 0, sizeof(*r));
  strcpy(r->owner, OWNER);
  r->first = first;
  r->last  = last;
}

static pnut_setting_value_t val_int(int64_t integer)
{
  pnut_setting_value_t v;

  memset(&v, 0, sizeof(v));
  v.which_value   = PNUT_SETTING_VALUE_INTEGER_TAG;
  v.value.integer = integer;
  return v;
}

static pnut_setting_value_t val_bool(bool boolean)
{
  pnut_setting_value_t v;

  memset(&v, 0, sizeof(v));
  v.which_value   = PNUT_SETTING_VALUE_BOOLEAN_TAG;
  v.value.boolean = boolean;
  return v;
}

static pnut_setting_value_t val_text(FAR const char *text)
{
  pnut_setting_value_t v;

  memset(&v, 0, sizeof(v));
  v.which_value = PNUT_SETTING_VALUE_TEXT_TAG;
  strcpy(v.value.text, text);
  return v;
}

/* Register a page; returns its status, and checks the detail's code.  A
 * last page that asks for the owner's file to be read finds none, as the
 * module would.
 */

static int reg(FAR struct fixture_s *f, uint32_t expect)
{
  FAR const char *key;
  uint32_t code = 0;
  bool load;
  int ret;

  ret = settings_store_register(&f->store, &f->reg, &load, &key, &code);
  assert_int_equal(code, expect);
  if (ret == PNUT_STATUS_OK && load)
    {
      settings_store_loaded(&f->store, f->reg.owner);
    }

  return ret;
}

/* The usual schema: an integer, a string, a choice, a boolean, a secret */

static void usual(FAR struct fixture_s *f)
{
  page(&f->reg, true, true);
  declare_int(&f->reg, "volume", 0, 10, 5);
  declare_string(&f->reg, "name", 8, "phone");
  declare_choice(&f->reg, "colour", "green");
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);
}

static int get(FAR struct fixture_s *f, FAR const char *key,
               uint32_t expect)
{
  uint32_t code = 0;
  int ret;

  ret = settings_store_get(&f->store, OWNER, key, true, &f->value, &code);
  assert_int_equal(code, expect);
  return ret;
}

static int set(FAR struct fixture_s *f, FAR const char *key,
               pnut_setting_value_t value, uint32_t expect)
{
  uint32_t code = 0;
  bool changed;
  int ret;

  ret = settings_store_set(&f->store, OWNER, key, &value, &changed,
                           &code);
  assert_int_equal(code, expect);
  return ret;
}

static void keyed(FAR struct settings_store_s *store,
                  FAR const uint8_t *key)
{
  if (key != NULL)
    {
      settings_store_key(store, key);
    }

  store->random     = test_random;
  store->random_arg = NULL;
}

static int setup(void **state)
{
  FAR struct fixture_s *f = calloc(1, sizeof(*f));

  assert_int_equal(settings_store_init(&f->store, &g_limits), 0);
  keyed(&f->store, g_key);
  g_no_random = false;
  *state = f;
  return 0;
}

static int teardown(void **state)
{
  FAR struct fixture_s *f = *state;

  settings_store_deinit(&f->store);
  free(f);
  return 0;
}

/* Defaults, then values set and read back */

static void test_settings_values(void **state)
{
  FAR struct fixture_s *f = *state;

  usual(f);

  assert_int_equal(get(f, "volume", 0), PNUT_STATUS_OK);
  assert_int_equal(f->value.value.integer, 5);
  assert_int_equal(get(f, "name", 0), PNUT_STATUS_OK);
  assert_string_equal(f->value.value.text, "phone");
  assert_int_equal(get(f, "colour", 0), PNUT_STATUS_OK);
  assert_string_equal(f->value.value.text, "green");

  assert_int_equal(set(f, "volume", val_int(7), 0), PNUT_STATUS_OK);
  assert_int_equal(set(f, "name", val_text("pnut"), 0), PNUT_STATUS_OK);
  assert_int_equal(set(f, "colour", val_text("blue"), 0), PNUT_STATUS_OK);

  assert_int_equal(get(f, "volume", 0), PNUT_STATUS_OK);
  assert_int_equal(f->value.value.integer, 7);
  assert_int_equal(get(f, "name", 0), PNUT_STATUS_OK);
  assert_string_equal(f->value.value.text, "pnut");
  assert_int_equal(get(f, "colour", 0), PNUT_STATUS_OK);
  assert_string_equal(f->value.value.text, "blue");

  /* Changed since encoded */

  assert_string_equal(settings_store_dirty(&f->store, 0), OWNER);
}

/* What a value must fit, each with its code */

static void test_settings_checks(void **state)
{
  FAR struct fixture_s *f = *state;
  uint32_t code = 0;

  usual(f);

  assert_int_equal(set(f, "volume", val_int(11),
                       PNUT_SETTINGS_ERROR_CODE_OUT_OF_RANGE),
                   PNUT_STATUS_INVALID);
  assert_int_equal(set(f, "volume", val_bool(true),
                       PNUT_SETTINGS_ERROR_CODE_WRONG_TYPE),
                   PNUT_STATUS_INVALID);
  assert_int_equal(set(f, "name", val_text("too long a name"),
                       PNUT_SETTINGS_ERROR_CODE_TOO_LONG),
                   PNUT_STATUS_INVALID);
  assert_int_equal(set(f, "colour", val_text("pink"),
                       PNUT_SETTINGS_ERROR_CODE_NOT_A_CHOICE),
                   PNUT_STATUS_INVALID);
  assert_int_equal(set(f, "nothing", val_int(1),
                       PNUT_SETTINGS_ERROR_CODE_UNKNOWN_KEY),
                   PNUT_STATUS_NOTFOUND);
  assert_int_equal(settings_store_get(&f->store, "nobody", "volume", true,
                                      &f->value, &code),
                   PNUT_STATUS_NOTFOUND);
  assert_int_equal(code, PNUT_SETTINGS_ERROR_CODE_UNKNOWN_OWNER);

  /* Nothing changed */

  assert_int_equal(get(f, "volume", 0), PNUT_STATUS_OK);
  assert_int_equal(f->value.value.integer, 5);
  assert_null(settings_store_dirty(&f->store, 0));
}

/* A secret's declaration */

static void declare_secret(FAR pnut_settings_register_request_t *r,
                           FAR const char *key, uint32_t max_length)
{
  FAR pnut_setting_t *s = declare(r, key, PNUT_SETTING_TYPE_SECRET);

  s->max_length = max_length;
}

static int get_secret(FAR struct settings_store_s *store,
                      FAR const char *key, FAR char *out, uint32_t expect)
{
  uint32_t code = 0;
  int ret;

  ret = settings_store_get_secret(store, OWNER, key, out,
                                  SETTINGS_SECRET_MAX + 1, &code);
  assert_int_equal(code, expect);
  return ret;
}

static int set_secret(FAR struct settings_store_s *store,
                      FAR const char *key, FAR const char *value,
                      FAR bool *changed, uint32_t expect)
{
  uint32_t code = 0;
  bool unused;
  int ret;

  ret = settings_store_set_secret(store, OWNER, key, value,
                                  changed != NULL ? changed : &unused,
                                  &code);
  assert_int_equal(code, expect);
  return ret;
}

/* A secret: never through Get or Set; GetSecret and SetSecret, kept
 * sealed, checked against its schema, removed by an empty value
 */

static void test_settings_secret(void **state)
{
  FAR struct fixture_s *f = *state;
  char out[SETTINGS_SECRET_MAX + 1];
  char long_one[66];
  bool changed;

  page(&f->reg, true, true);
  declare_secret(&f->reg, "passphrase", 64);
  declare_int(&f->reg, "volume", 0, 10, 5);
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);

  assert_int_equal(get(f, "passphrase", PNUT_SETTINGS_ERROR_CODE_SECRET),
                   PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(set(f, "passphrase", val_text("x"),
                       PNUT_SETTINGS_ERROR_CODE_SECRET),
                   PNUT_STATUS_UNAVAILABLE);

  /* None yet: empty */

  strcpy(out, "stale");
  assert_int_equal(get_secret(&f->store, "passphrase", out, 0),
                   PNUT_STATUS_OK);
  assert_string_equal(out, "");

  assert_int_equal(set_secret(&f->store, "passphrase", "hunter2", &changed,
                              0), PNUT_STATUS_OK);
  assert_true(changed);
  assert_string_equal(settings_store_dirty(&f->store, 0), OWNER);
  assert_int_equal(f->store.sealed.avail, g_limits.secrets - 1);
  assert_int_equal(get_secret(&f->store, "passphrase", out, 0),
                   PNUT_STATUS_OK);
  assert_string_equal(out, "hunter2");

  /* The same again: no change, nothing to write */

  assert_true(settings_store_encode(&f->store, OWNER,
                                    &(pb_ostream_t)PB_OSTREAM_SIZING));
  assert_int_equal(set_secret(&f->store, "passphrase", "hunter2", &changed,
                              0), PNUT_STATUS_OK);
  assert_false(changed);
  assert_null(settings_store_dirty(&f->store, 0));

  /* Longer than its schema allows; not a secret; not known */

  memset(long_one, 'a', 65);
  long_one[65] = '\0';
  assert_int_equal(set_secret(&f->store, "passphrase", long_one, NULL,
                              PNUT_SETTINGS_ERROR_CODE_TOO_LONG),
                   PNUT_STATUS_INVALID);
  assert_int_equal(set_secret(&f->store, "volume", "1", NULL,
                              PNUT_SETTINGS_ERROR_CODE_WRONG_TYPE),
                   PNUT_STATUS_INVALID);
  assert_int_equal(get_secret(&f->store, "volume", out,
                              PNUT_SETTINGS_ERROR_CODE_WRONG_TYPE),
                   PNUT_STATUS_INVALID);
  assert_int_equal(get_secret(&f->store, "nothing", out,
                              PNUT_SETTINGS_ERROR_CODE_UNKNOWN_KEY),
                   PNUT_STATUS_NOTFOUND);
  assert_int_equal(settings_store_get_secret(&f->store, OWNER, "passphrase",
                                             out, 0, &f->code),
                   PNUT_STATUS_INVALID);
  assert_int_equal(get_secret(&f->store, "passphrase", out, 0),
                   PNUT_STATUS_OK);
  assert_string_equal(out, "hunter2");

  /* An empty one removes it */

  assert_int_equal(set_secret(&f->store, "passphrase", "", &changed, 0),
                   PNUT_STATUS_OK);
  assert_true(changed);
  assert_int_equal(f->store.sealed.avail, g_limits.secrets);
  assert_int_equal(get_secret(&f->store, "passphrase", out, 0),
                   PNUT_STATUS_OK);
  assert_string_equal(out, "");
  assert_int_equal(set_secret(&f->store, "passphrase", "", &changed, 0),
                   PNUT_STATUS_OK);
  assert_false(changed);
}

/* Without a key, or random bytes for a nonce, nothing is sealed; secrets
 * found in a file then stay as they are, unopened
 */

static void test_settings_secret_no_key(void **state)
{
  FAR struct fixture_s *f = *state;
  struct settings_store_s other;
  char out[SETTINGS_SECRET_MAX + 1];
  FAR const char *key;
  pb_ostream_t out1;
  pb_ostream_t out2;
  pb_istream_t in;
  uint8_t again[4096];
  uint32_t code;
  bool load;

  page(&f->reg, true, true);
  declare_secret(&f->reg, "passphrase", 64);
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);

  g_no_random = true;
  assert_int_equal(set_secret(&f->store, "passphrase", "hunter2", NULL,
                              PNUT_SETTINGS_ERROR_CODE_NO_KEY),
                   PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(f->store.sealed.avail, g_limits.secrets);
  g_no_random = false;

  assert_int_equal(set_secret(&f->store, "passphrase", "hunter2", NULL, 0),
                   PNUT_STATUS_OK);
  out1 = pb_ostream_from_buffer(f->file, sizeof(f->file));
  assert_true(settings_store_encode(&f->store, OWNER, &out1));

  assert_int_equal(settings_store_init(&other, &g_limits), 0);
  keyed(&other, NULL);
  assert_int_equal(settings_store_register(&other, &f->reg, &load, &key,
                                           &code), PNUT_STATUS_OK);
  in = pb_istream_from_buffer(f->file, out1.bytes_written);
  assert_true(settings_store_decode(&other, OWNER, &in));
  settings_store_loaded(&other, OWNER);
  assert_null(settings_store_dirty(&other, 0));

  assert_int_equal(get_secret(&other, "passphrase", out,
                              PNUT_SETTINGS_ERROR_CODE_NO_KEY),
                   PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(set_secret(&other, "passphrase", "other", NULL,
                              PNUT_SETTINGS_ERROR_CODE_NO_KEY),
                   PNUT_STATUS_UNAVAILABLE);

  /* Written again as it was */

  out2 = pb_ostream_from_buffer(again, sizeof(again));
  assert_true(settings_store_encode(&other, OWNER, &out2));
  assert_int_equal(out2.bytes_written, out1.bytes_written);
  assert_memory_equal(again, f->file, out1.bytes_written);
  settings_store_deinit(&other);
}

/* A secret survives its owner registering again, while its declaration
 * still holds it; one that no longer fits goes
 */

static void test_settings_secret_reregister(void **state)
{
  FAR struct fixture_s *f = *state;
  char out[SETTINGS_SECRET_MAX + 1];

  page(&f->reg, true, true);
  declare_secret(&f->reg, "passphrase", 64);
  declare_secret(&f->reg, "pin", 8);
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);
  assert_int_equal(set_secret(&f->store, "passphrase", "hunter2", NULL, 0),
                   PNUT_STATUS_OK);
  assert_int_equal(set_secret(&f->store, "pin", "123456", NULL, 0),
                   PNUT_STATUS_OK);
  assert_true(settings_store_encode(&f->store, OWNER,
                                    &(pb_ostream_t)PB_OSTREAM_SIZING));

  page(&f->reg, true, true);
  declare_secret(&f->reg, "passphrase", 64);
  declare_secret(&f->reg, "pin", 4);
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);

  assert_int_equal(get_secret(&f->store, "passphrase", out, 0),
                   PNUT_STATUS_OK);
  assert_string_equal(out, "hunter2");
  assert_int_equal(get_secret(&f->store, "pin", out, 0), PNUT_STATUS_OK);
  assert_string_equal(out, "");
  assert_string_equal(settings_store_dirty(&f->store, 0), OWNER);
  assert_int_equal(f->store.sealed.avail, g_limits.secrets - 1);

  /* No longer a secret: gone, its place back in the pool */

  page(&f->reg, true, true);
  declare_string(&f->reg, "passphrase", 8, "");
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);
  assert_int_equal(f->store.sealed.avail, g_limits.secrets);

  /* Reset takes a secret away too */

  page(&f->reg, true, true);
  declare_secret(&f->reg, "pin", 8);
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);
  assert_int_equal(set_secret(&f->store, "pin", "1234", NULL, 0),
                   PNUT_STATUS_OK);
  assert_int_equal(settings_store_reset(&f->store, OWNER, "", &f->load,
                                        &f->code), PNUT_STATUS_OK);
  assert_true(f->load);
  assert_int_equal(get_secret(&f->store, "pin", out, 0), PNUT_STATUS_OK);
  assert_string_equal(out, "");
  assert_int_equal(f->store.sealed.avail, g_limits.secrets);
}

/* A secret declared keep_on_reset stays when its owner's settings are
 * reset, with the other secrets gone; asked for by its own key, the reset
 * is refused.  Only its owner takes it away.
 */

static void test_settings_secret_kept(void **state)
{
  FAR struct fixture_s *f = *state;
  char out[SETTINGS_SECRET_MAX + 1];
  bool changed;

  page(&f->reg, true, true);
  declare_secret(&f->reg, "seal", 64);
  f->reg.settings[0].keep_on_reset = true;
  declare_secret(&f->reg, "pin", 8);
  declare_int(&f->reg, "volume", 0, 10, 5);
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);
  assert_int_equal(set_secret(&f->store, "seal", "wax and ring", NULL, 0),
                   PNUT_STATUS_OK);
  assert_int_equal(set_secret(&f->store, "pin", "1234", NULL, 0),
                   PNUT_STATUS_OK);
  assert_int_equal(set(f, "volume", val_int(7), 0), PNUT_STATUS_OK);

  /* Anyone who lists or describes the settings sees which one stays */

  assert_int_equal(settings_store_describe(&f->store, OWNER, "", true,
                                           &f->schema, &f->code),
                   PNUT_STATUS_OK);
  assert_int_equal(f->schema.settings_count, 3);
  assert_string_equal(f->schema.settings[0].key, "pin");
  assert_false(f->schema.settings[0].keep_on_reset);
  assert_string_equal(f->schema.settings[1].key, "seal");
  assert_true(f->schema.settings[1].keep_on_reset);
  assert_false(f->schema.settings[2].keep_on_reset);
  assert_int_equal(settings_store_list(&f->store, OWNER, "", true,
                                       &f->values, &f->code),
                   PNUT_STATUS_OK);
  assert_int_equal(f->values.entries_count, 3);
  assert_false(f->values.entries[0].keep_on_reset);
  assert_true(f->values.entries[1].keep_on_reset);
  assert_false(f->values.entries[2].keep_on_reset);

  assert_int_equal(settings_store_reset(&f->store, OWNER, "", &changed,
                                        &f->code), PNUT_STATUS_OK);
  assert_true(changed);
  assert_int_equal(get_secret(&f->store, "seal", out, 0), PNUT_STATUS_OK);
  assert_string_equal(out, "wax and ring");
  assert_int_equal(get_secret(&f->store, "pin", out, 0), PNUT_STATUS_OK);
  assert_string_equal(out, "");
  assert_int_equal(get(f, "volume", 0), PNUT_STATUS_OK);
  assert_int_equal(f->value.value.integer, 5);

  /* Nothing else to reset: nothing changed */

  assert_int_equal(settings_store_reset(&f->store, OWNER, "", &changed,
                                        &f->code), PNUT_STATUS_OK);
  assert_false(changed);

  /* By its own key, refused; another secret goes */

  assert_int_equal(set_secret(&f->store, "pin", "1234", NULL, 0),
                   PNUT_STATUS_OK);
  assert_int_equal(settings_store_reset(&f->store, OWNER, "pin", &changed,
                                        &f->code), PNUT_STATUS_OK);
  assert_true(changed);
  f->code = 0;
  assert_int_equal(settings_store_reset(&f->store, OWNER, "seal", &changed,
                                        &f->code), PNUT_STATUS_INVALID);
  assert_int_equal(f->code, PNUT_SETTINGS_ERROR_CODE_KEPT);
  assert_false(changed);
  assert_int_equal(get_secret(&f->store, "seal", out, 0), PNUT_STATUS_OK);
  assert_string_equal(out, "wax and ring");

  /* Its owner removes it, or declares it like any other */

  assert_int_equal(set_secret(&f->store, "seal", "", &changed, 0),
                   PNUT_STATUS_OK);
  assert_true(changed);
  assert_int_equal(set_secret(&f->store, "seal", "new wax", NULL, 0),
                   PNUT_STATUS_OK);
  page(&f->reg, true, true);
  declare_secret(&f->reg, "seal", 64);
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);
  assert_int_equal(get_secret(&f->store, "seal", out, 0), PNUT_STATUS_OK);
  assert_string_equal(out, "new wax");
  assert_int_equal(settings_store_reset(&f->store, OWNER, "", &changed,
                                        &f->code), PNUT_STATUS_OK);
  assert_true(changed);
  assert_int_equal(f->store.sealed.avail, g_limits.secrets);
}

/* As many secrets as the pool holds, and no more */

static void test_settings_secret_full(void **state)
{
  FAR struct fixture_s *f = *state;
  struct settings_limits_s limits = g_limits;
  struct settings_store_s small;
  char out[SETTINGS_SECRET_MAX + 1];
  FAR const char *key;
  pb_ostream_t stream;
  pb_istream_t in;
  uint32_t code;
  bool load;

  page(&f->reg, true, true);
  declare_secret(&f->reg, "a", 8);
  declare_secret(&f->reg, "b", 8);
  declare_secret(&f->reg, "c", 8);
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);
  assert_int_equal(set_secret(&f->store, "a", "1", NULL, 0),
                   PNUT_STATUS_OK);
  assert_int_equal(set_secret(&f->store, "b", "2", NULL, 0),
                   PNUT_STATUS_OK);
  assert_int_equal(set_secret(&f->store, "c", "3", NULL,
                              PNUT_SETTINGS_ERROR_CODE_FULL),
                   PNUT_STATUS_BUSY);

  /* Changing one takes no more room */

  assert_int_equal(set_secret(&f->store, "b", "22", NULL, 0),
                   PNUT_STATUS_OK);

  /* A file with more secrets than another store has room for: those
   * without room go, and are counted
   */

  stream = pb_ostream_from_buffer(f->file, sizeof(f->file));
  assert_true(settings_store_encode(&f->store, OWNER, &stream));

  limits.secrets = 1;
  assert_int_equal(settings_store_init(&small, &limits), 0);
  keyed(&small, g_key);
  assert_int_equal(settings_store_register(&small, &f->reg, &load, &key,
                                           &code), PNUT_STATUS_OK);
  in = pb_istream_from_buffer(f->file, stream.bytes_written);
  assert_true(settings_store_decode(&small, OWNER, &in));
  settings_store_loaded(&small, OWNER);
  assert_int_equal(small.dropped, 1);
  assert_int_equal(small.sealed.avail, 0);
  assert_string_equal(settings_store_dirty(&small, 0), OWNER);
  assert_int_equal(get_secret(&small, "a", out, 0), PNUT_STATUS_OK);
  assert_string_equal(out, "1");
  assert_int_equal(get_secret(&small, "b", out, 0), PNUT_STATUS_OK);
  assert_string_equal(out, "");
  settings_store_deinit(&small);
}

/* In the file: sealed, never as it is; read back under the same key; under
 * another key, moved to another setting's name, or read as another
 * owner's, it does not open and goes
 */

static void test_settings_secret_file(void **state)
{
  FAR struct fixture_s *f = *state;
  struct settings_store_s other;
  char out[SETTINGS_SECRET_MAX + 1];
  uint8_t copy[sizeof(f->file)];
  FAR const char *key;
  FAR uint8_t *name;
  pb_ostream_t stream;
  pb_istream_t in;
  uint32_t code;
  bool load;
  int round;

  page(&f->reg, true, true);
  declare_secret(&f->reg, "passphrase", 64);
  declare_secret(&f->reg, "passphrasf", 64);
  declare_int(&f->reg, "volume", 0, 10, 5);
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);
  assert_int_equal(set(f, "volume", val_int(7), 0), PNUT_STATUS_OK);
  assert_int_equal(set_secret(&f->store, "passphrase", "hunter2", NULL, 0),
                   PNUT_STATUS_OK);

  stream = pb_ostream_from_buffer(f->file, sizeof(f->file));
  assert_true(settings_store_encode(&f->store, OWNER, &stream));
  assert_null(memmem(f->file, stream.bytes_written, "hunter2", 7));
  memcpy(copy, f->file, stream.bytes_written);

  for (round = 0; round < 4; round++)
    {
      assert_int_equal(settings_store_init(&other, &g_limits), 0);
      keyed(&other, round == 1 ? g_other_key : g_key);

      /* Round 3: the same file, read as another owner's */

      strcpy(f->reg.owner, round == 3 ? "other.owner" : OWNER);
      assert_int_equal(settings_store_register(&other, &f->reg, &load,
                                               &key, &code),
                       PNUT_STATUS_OK);

      if (round == 2)
        {
          /* Its name changed in the file: it was sealed under another */

          name = memmem(f->file, stream.bytes_written, "passphrase", 10);
          assert_non_null(name);
          name[9] = 'f';
        }

      in = pb_istream_from_buffer(round == 3 ? copy : f->file,
                                  stream.bytes_written);
      assert_true(settings_store_decode(&other, f->reg.owner, &in));
      settings_store_loaded(&other, f->reg.owner);

      assert_int_equal(settings_store_get(&other, f->reg.owner, "volume",
                                          true, &f->value, &code),
                       PNUT_STATUS_OK);
      assert_int_equal(f->value.value.integer, 7);

      if (round == 3)
        {
          assert_int_equal(settings_store_get_secret(&other, "other.owner",
                                                     "passphrase", out,
                                                     sizeof(out), &code),
                           PNUT_STATUS_OK);
          assert_string_equal(out, "");
          assert_string_equal(settings_store_dirty(&other, 0),
                              "other.owner");
          assert_int_equal(other.dropped, 1);
        }
      else if (round == 0)
        {
          assert_int_equal(get_secret(&other, "passphrase", out, 0),
                           PNUT_STATUS_OK);
          assert_string_equal(out, "hunter2");
          assert_null(settings_store_dirty(&other, 0));
          assert_int_equal(other.dropped, 0);
        }
      else
        {
          assert_int_equal(get_secret(&other, "passphrase", out, 0),
                           PNUT_STATUS_OK);
          assert_string_equal(out, "");
          assert_int_equal(get_secret(&other, "passphrasf", out, 0),
                           PNUT_STATUS_OK);
          assert_string_equal(out, "");
          assert_string_equal(settings_store_dirty(&other, 0), OWNER);
          assert_int_equal(other.dropped, 1);
          assert_int_equal(other.sealed.avail, g_limits.secrets);
        }

      settings_store_deinit(&other);
    }
}

/* A schema in pages, then again, changed: a value the new declaration
 * allows is kept, one whose type changed goes back to its default, and
 * one no longer declared is dropped
 */

static void test_settings_reregister(void **state)
{
  FAR struct fixture_s *f = *state;

  page(&f->reg, true, false);
  declare_int(&f->reg, "a", 0, 10, 1);
  declare_int(&f->reg, "b", 0, 10, 2);
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);
  page(&f->reg, false, true);
  declare_string(&f->reg, "c", 8, "three");
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);

  assert_int_equal(set(f, "a", val_int(9), 0), PNUT_STATUS_OK);
  assert_int_equal(set(f, "c", val_text("drei"), 0), PNUT_STATUS_OK);

  page(&f->reg, true, false);
  declare_string(&f->reg, "a", 8, "one");
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);
  page(&f->reg, false, true);
  declare_string(&f->reg, "c", 16, "three");
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);

  assert_int_equal(get(f, "a", 0), PNUT_STATUS_OK);
  assert_string_equal(f->value.value.text, "one");
  assert_int_equal(get(f, "b", PNUT_SETTINGS_ERROR_CODE_UNKNOWN_KEY),
                   PNUT_STATUS_NOTFOUND);
  assert_int_equal(get(f, "c", 0), PNUT_STATUS_OK);
  assert_string_equal(f->value.value.text, "drei");

  /* The texts went back to the heap: two each for a and c are left */

  assert_int_equal(f->store.texts.used, 4);
}

/* An owner names its file: the longest one whose file's name, while it is
 * written (<owner>.pb.new), fits the file system's names registers, and
 * one longer does not
 */

static void test_settings_long_owner(void **state)
{
  FAR struct fixture_s *f = *state;
  size_t longest = NAME_MAX - 7 < SETTINGS_NAME_MAX ? NAME_MAX - 7 :
                   SETTINGS_NAME_MAX;

  page(&f->reg, true, true);
  memset(f->reg.owner, 'o', longest);
  f->reg.owner[longest] = '\0';
  declare_int(&f->reg, "volume", 0, 10, 5);
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);

  if (longest < SETTINGS_NAME_MAX)
    {
      page(&f->reg, true, true);
      memset(f->reg.owner, 'o', longest + 1);
      f->reg.owner[longest + 1] = '\0';
      declare_int(&f->reg, "volume", 0, 10, 5);
      assert_int_equal(reg(f, PNUT_SETTINGS_ERROR_CODE_BAD_NAME),
                       PNUT_STATUS_INVALID);
    }
}

/* Schemas that do not hold together, and pages out of order */

static void test_settings_bad_schemas(void **state)
{
  FAR struct fixture_s *f = *state;
  FAR const char *key;
  FAR pnut_setting_t *s;
  uint32_t code;
  bool load;

  page(&f->reg, true, true);
  declare_int(&f->reg, "Volume", 0, 10, 5);
  assert_int_equal(reg(f, PNUT_SETTINGS_ERROR_CODE_BAD_NAME),
                   PNUT_STATUS_INVALID);

  page(&f->reg, true, true);
  declare_int(&f->reg, "fine", 0, 10, 5);
  declare_int(&f->reg, "volume", 10, 0, 5);
  assert_int_equal(settings_store_register(&f->store, &f->reg, &load, &key,
                                           &code),
                   PNUT_STATUS_INVALID);
  assert_int_equal(code, PNUT_SETTINGS_ERROR_CODE_BAD_SCHEMA);
  assert_string_equal(key, "volume");

  page(&f->reg, true, true);
  declare_int(&f->reg, "volume", 0, 10, 11);
  assert_int_equal(reg(f, PNUT_SETTINGS_ERROR_CODE_BAD_SCHEMA),
                   PNUT_STATUS_INVALID);

  page(&f->reg, true, true);
  declare_choice(&f->reg, "colour", "pink");
  assert_int_equal(reg(f, PNUT_SETTINGS_ERROR_CODE_BAD_SCHEMA),
                   PNUT_STATUS_INVALID);

  page(&f->reg, true, true);
  declare_int(&f->reg, "volume", 0, 10, 5);
  declare_int(&f->reg, "volume", 0, 10, 5);
  assert_int_equal(reg(f, PNUT_SETTINGS_ERROR_CODE_BAD_SCHEMA),
                   PNUT_STATUS_INVALID);

  page(&f->reg, true, true);
  s = declare(&f->reg, "passphrase", PNUT_SETTING_TYPE_SECRET);
  s->max_length = 64;
  s->has_default_value = true;
  assert_int_equal(reg(f, PNUT_SETTINGS_ERROR_CODE_BAD_SCHEMA),
                   PNUT_STATUS_INVALID);

  page(&f->reg, true, true);
  declare_int(&f->reg, "volume", 0, 10, 5);
  f->reg.settings[0].keep_on_reset = true;
  assert_int_equal(reg(f, PNUT_SETTINGS_ERROR_CODE_BAD_SCHEMA),
                   PNUT_STATUS_INVALID);

  page(&f->reg, false, true);
  assert_int_equal(reg(f, PNUT_SETTINGS_ERROR_CODE_NOT_REGISTERING),
                   PNUT_STATUS_INVALID);

  /* Declared on two pages of one schema */

  page(&f->reg, true, false);
  declare_int(&f->reg, "volume", 0, 10, 5);
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);
  page(&f->reg, false, true);
  declare_int(&f->reg, "volume", 0, 10, 5);
  assert_int_equal(reg(f, PNUT_SETTINGS_ERROR_CODE_BAD_SCHEMA),
                   PNUT_STATUS_INVALID);
}

/* A page past its owner's limit is refused whole */

static void test_settings_full(void **state)
{
  static const struct settings_limits_s three =
  {
    .owners    = 1,
    .per_owner = 3,
    .secrets   = 1,
  };

  FAR struct fixture_s *f = *state;

  settings_store_deinit(&f->store);
  assert_int_equal(settings_store_init(&f->store, &three), 0);
  page(&f->reg, true, true);
  declare_string(&f->reg, "a", 8, "");
  declare_string(&f->reg, "b", 8, "");
  declare_string(&f->reg, "c", 8, "");
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);

  page(&f->reg, true, true);
  declare_string(&f->reg, "a", 8, "");
  declare_string(&f->reg, "d", 8, "");
  declare_string(&f->reg, "e", 8, "");
  assert_int_equal(reg(f, PNUT_SETTINGS_ERROR_CODE_FULL), PNUT_STATUS_BUSY);

  /* The page whole was refused: d is not there, a still is */

  assert_int_equal(get(f, "d", PNUT_SETTINGS_ERROR_CODE_UNKNOWN_KEY),
                   PNUT_STATUS_NOTFOUND);
  assert_int_equal(get(f, "a", 0), PNUT_STATUS_OK);
}

/* Up to 256 settings in each owner, and no limit for all of them together
 * (the owner, 2026-11-18): an owner's n booleans, registered in pages
 */

static int fill(FAR struct settings_store_s *store, FAR const char *owner,
                int n)
{
  pnut_settings_register_request_t r;
  FAR pnut_setting_t *s;
  FAR const char *key;
  uint32_t code;
  bool load;
  int ret;
  int i = 0;

  do
    {
      memset(&r, 0, sizeof(r));
      strcpy(r.owner, owner);
      r.first = i == 0;
      while (r.settings_count < 3 && i < n)
        {
          s = &r.settings[r.settings_count++];
          memset(s, 0, sizeof(*s));
          snprintf(s->key, sizeof(s->key), "k%d", i++);
          s->type = PNUT_SETTING_TYPE_BOOLEAN;
        }

      r.last = i == n;
      code   = 0;
      ret    = settings_store_register(store, &r, &load, &key, &code);
      if (ret == PNUT_STATUS_OK && load)
        {
          settings_store_loaded(store, owner);
        }
    }
  while (ret == PNUT_STATUS_OK && i < n);

  return ret;
}

static const struct settings_limits_s g_wide =
{
  .owners    = 4,
  .per_owner = 256,
  .secrets   = 2,
};

static void test_settings_owner_256(void **state)
{
  struct settings_store_s store;
  pnut_setting_value_t v;
  uint32_t code = 0;

  assert_int_equal(settings_store_init(&store, &g_wide), 0);
  assert_int_equal(fill(&store, "wide", 256), PNUT_STATUS_OK);
  assert_int_equal(settings_store_get(&store, "wide", "k255", true, &v,
                                      &code), PNUT_STATUS_OK);

  /* One more: refused, the 256 kept */

  assert_int_equal(fill(&store, "wide", 257), PNUT_STATUS_BUSY);
  assert_int_equal(settings_store_get(&store, "wide", "k0", true, &v,
                                      &code), PNUT_STATUS_OK);
  settings_store_deinit(&store);
}

static void test_settings_owners_together(void **state)
{
  struct settings_store_s store;

  assert_int_equal(settings_store_init(&store, &g_wide), 0);
  assert_int_equal(fill(&store, "one", 200), PNUT_STATUS_OK);
  assert_int_equal(fill(&store, "two", 200), PNUT_STATUS_OK);
  assert_int_equal(store.entries.used, 400);
  settings_store_deinit(&store);
}

static void test_settings_owner_freed(void **state)
{
  struct settings_store_s store;

  assert_int_equal(settings_store_init(&store, &g_wide), 0);
  assert_int_equal(fill(&store, "one", 200), PNUT_STATUS_OK);

  /* Registered again smaller: what it no longer declares is given back */

  assert_int_equal(fill(&store, "one", 10), PNUT_STATUS_OK);
  assert_int_equal(store.entries.used, 10);
  assert_int_equal(fill(&store, "two", 250), PNUT_STATUS_OK);
  assert_int_equal(store.entries.used, 260);
  settings_store_deinit(&store);
}

/* Values and schemas in pages, by key */

static void test_settings_pages(void **state)
{
  FAR struct fixture_s *f = *state;
  uint32_t code;
  char key[8];
  int i;

  for (i = 0; i < 10; i++)
    {
      if (i % 3 == 0)
        {
          page(&f->reg, i == 0, false);
        }

      snprintf(key, sizeof(key), "k%d", 9 - i);
      declare_int(&f->reg, key, 0, 100, i);

      if (i % 3 == 2)
        {
          assert_int_equal(reg(f, 0), PNUT_STATUS_OK);
        }
    }

  f->reg.last = true;
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);

  assert_int_equal(settings_store_list(&f->store, OWNER, "", true,
                                       &f->values, &code), PNUT_STATUS_OK);
  assert_int_equal(f->values.entries_count, 8);
  assert_true(f->values.more);
  assert_string_equal(f->values.entries[0].key, "k0");
  assert_string_equal(f->values.entries[7].key, "k7");

  assert_int_equal(settings_store_list(&f->store, OWNER, "k7", true,
                                       &f->values, &code), PNUT_STATUS_OK);
  assert_int_equal(f->values.entries_count, 2);
  assert_false(f->values.more);
  assert_string_equal(f->values.entries[1].key, "k9");
  assert_int_equal(f->values.entries[1].value.value.integer, 0);

  assert_int_equal(settings_store_describe(&f->store, OWNER, "", true,
                                           &f->schema, &code),
                   PNUT_STATUS_OK);
  assert_int_equal(f->schema.settings_count, 3);
  assert_true(f->schema.more);
  assert_string_equal(f->schema.settings[2].key, "k2");

  assert_int_equal(settings_store_describe(&f->store, OWNER, "k8", true,
                                           &f->schema, &code),
                   PNUT_STATUS_OK);
  assert_int_equal(f->schema.settings_count, 1);
  assert_false(f->schema.more);
  assert_string_equal(f->schema.settings[0].key, "k9");
  assert_int_equal(f->schema.settings[0].max, 100);
}

/* One setting back to its default, then all of them */

static void test_settings_reset(void **state)
{
  FAR struct fixture_s *f = *state;
  uint32_t code;
  bool changed;

  usual(f);
  assert_int_equal(set(f, "volume", val_int(7), 0), PNUT_STATUS_OK);
  assert_int_equal(set(f, "name", val_text("pnut"), 0), PNUT_STATUS_OK);

  assert_int_equal(settings_store_reset(&f->store, OWNER, "volume",
                                        &changed, &code), PNUT_STATUS_OK);
  assert_true(changed);
  assert_int_equal(get(f, "volume", 0), PNUT_STATUS_OK);
  assert_int_equal(f->value.value.integer, 5);
  assert_int_equal(get(f, "name", 0), PNUT_STATUS_OK);
  assert_string_equal(f->value.value.text, "pnut");

  assert_int_equal(settings_store_reset(&f->store, OWNER, "", &changed,
                                        &code), PNUT_STATUS_OK);
  assert_true(changed);
  assert_int_equal(get(f, "name", 0), PNUT_STATUS_OK);
  assert_string_equal(f->value.value.text, "phone");

  assert_int_equal(settings_store_reset(&f->store, OWNER, "", &changed,
                                        &code), PNUT_STATUS_OK);
  assert_false(changed);
}

/* Values through a file, into a store that registers the same schema */

static void test_settings_file(void **state)
{
  FAR struct fixture_s *f = *state;
  struct settings_store_s other;
  FAR const char *key;
  pb_ostream_t out;
  pb_istream_t in;
  uint32_t code;
  bool load;

  usual(f);
  assert_int_equal(set(f, "volume", val_int(7), 0), PNUT_STATUS_OK);
  assert_int_equal(set(f, "colour", val_text("blue"), 0), PNUT_STATUS_OK);

  out = pb_ostream_from_buffer(f->file, sizeof(f->file));
  assert_true(settings_store_encode(&f->store, OWNER, &out));
  assert_null(settings_store_dirty(&f->store, 0));

  /* The schema has changed meanwhile: name is gone */

  assert_int_equal(settings_store_init(&other, &g_limits), 0);
  page(&f->reg, true, true);
  declare_int(&f->reg, "volume", 0, 10, 5);
  declare_choice(&f->reg, "colour", "green");
  assert_int_equal(settings_store_register(&other, &f->reg, &load, &key,
                                           &code),
                   PNUT_STATUS_OK);
  assert_true(load);

  in = pb_istream_from_buffer(f->file, out.bytes_written);
  assert_true(settings_store_decode(&other, OWNER, &in));
  settings_store_loaded(&other, OWNER);

  assert_int_equal(settings_store_get(&other, OWNER, "volume", true,
                                      &f->value, &code), PNUT_STATUS_OK);
  assert_int_equal(f->value.value.integer, 7);
  assert_int_equal(settings_store_get(&other, OWNER, "colour", true,
                                      &f->value, &code), PNUT_STATUS_OK);
  assert_string_equal(f->value.value.text, "blue");

  /* Its file holds a value no longer declared: written again */

  assert_string_equal(settings_store_dirty(&other, 0), OWNER);

  /* Registered again, it is not read again */

  assert_int_equal(settings_store_register(&other, &f->reg, &load, &key,
                                           &code),
                   PNUT_STATUS_OK);
  assert_false(load);

  settings_store_deinit(&other);
}

/* A choice is kept by its name when the choices change, and goes back to
 * the default once its name is gone
 */

static void test_settings_choice_kept(void **state)
{
  FAR struct fixture_s *f = *state;
  FAR pnut_setting_t *s;

  page(&f->reg, true, true);
  declare_choice(&f->reg, "colour", "green");
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);
  assert_int_equal(set(f, "colour", val_text("blue"), 0), PNUT_STATUS_OK);

  page(&f->reg, true, true);
  s = declare(&f->reg, "colour", PNUT_SETTING_TYPE_CHOICE);
  strcpy(s->choices[s->choices_count++], "yellow");
  strcpy(s->choices[s->choices_count++], "blue");
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);
  assert_int_equal(get(f, "colour", 0), PNUT_STATUS_OK);
  assert_string_equal(f->value.value.text, "blue");

  page(&f->reg, true, true);
  s = declare(&f->reg, "colour", PNUT_SETTING_TYPE_CHOICE);
  strcpy(s->choices[s->choices_count++], "yellow");
  strcpy(s->choices[s->choices_count++], "pink");
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);
  assert_int_equal(get(f, "colour", 0), PNUT_STATUS_OK);
  assert_string_equal(f->value.value.text, "yellow");

  /* Changed while loaded: its file is written again */

  assert_string_equal(settings_store_dirty(&f->store, 0), OWNER);
}

/* A file cut short: what was read is kept */

static void test_settings_cut_file(void **state)
{
  FAR struct fixture_s *f = *state;
  pb_ostream_t out;
  pb_istream_t in;

  usual(f);
  assert_int_equal(set(f, "colour", val_text("blue"), 0), PNUT_STATUS_OK);
  assert_int_equal(set(f, "volume", val_int(9), 0), PNUT_STATUS_OK);

  out = pb_ostream_from_buffer(f->file, sizeof(f->file));
  assert_true(settings_store_encode(&f->store, OWNER, &out));

  /* Back to the defaults, then the file without its last bytes: colour
   * comes first, by key, and volume last
   */

  assert_int_equal(settings_store_reset(&f->store, OWNER, "", &f->load,
                                        &f->code), PNUT_STATUS_OK);
  in = pb_istream_from_buffer(f->file, out.bytes_written - 2);
  assert_false(settings_store_decode(&f->store, OWNER, &in));

  assert_int_equal(get(f, "colour", 0), PNUT_STATUS_OK);
  assert_string_equal(f->value.value.text, "blue");
  assert_int_equal(get(f, "volume", 0), PNUT_STATUS_OK);
  assert_int_equal(f->value.value.integer, 5);
}

/* Owners take turns to be written: one whose writes fail steps aside,
 * and is tried again later and later
 */

static void test_settings_turns(void **state)
{
  FAR struct fixture_s *f = *state;
  pb_ostream_t out;

  usual(f);
  page(&f->reg, true, true);
  strcpy(f->reg.owner, "other.owner");
  declare_int(&f->reg, "volume", 0, 10, 5);
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);

  assert_int_equal(set(f, "volume", val_int(7), 0), PNUT_STATUS_OK);
  settings_store_touch(&f->store, "other.owner");
  assert_int_equal(settings_store_due(&f->store, 0), 0);

  /* Asking again moves no turn */

  assert_string_equal(settings_store_dirty(&f->store, 0), OWNER);
  assert_string_equal(settings_store_dirty(&f->store, 0), OWNER);

  /* The first owner's write fails: the other's turn, and the first may be
   * tried after 1000 ms
   */

  out = pb_ostream_from_buffer(f->file, sizeof(f->file));
  assert_true(settings_store_encode(&f->store, OWNER, &out));
  assert_int_equal(settings_store_failed(&f->store, OWNER, 0, 1000), 1);
  assert_string_equal(settings_store_dirty(&f->store, 0), "other.owner");

  out = pb_ostream_from_buffer(f->file, sizeof(f->file));
  assert_true(settings_store_encode(&f->store, "other.owner", &out));
  settings_store_written(&f->store, "other.owner");
  assert_null(settings_store_dirty(&f->store, 0));
  assert_int_equal(settings_store_due(&f->store, 0), 1000);

  /* Its second failure in a row waits twice as long */

  assert_string_equal(settings_store_dirty(&f->store, 1000), OWNER);
  out = pb_ostream_from_buffer(f->file, sizeof(f->file));
  assert_true(settings_store_encode(&f->store, OWNER, &out));
  assert_int_equal(settings_store_failed(&f->store, OWNER, 1000, 1000), 2);
  assert_int_equal(settings_store_due(&f->store, 1000), 2000);

  /* Written at last: nothing is due */

  out = pb_ostream_from_buffer(f->file, sizeof(f->file));
  assert_true(settings_store_encode(&f->store, OWNER, &out));
  settings_store_written(&f->store, OWNER);
  assert_int_equal(settings_store_due(&f->store, 3000), -1);
}

/* Nothing but its schema before the first is whole, and its file read:
 * a change then would be written over the values in its file.  An owner
 * held is never written.
 */

static void test_settings_before_load(void **state)
{
  FAR struct fixture_s *f = *state;
  FAR const char *key;
  uint32_t code;
  bool load;

  page(&f->reg, true, false);
  declare_int(&f->reg, "volume", 0, 10, 5);
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);

  assert_int_equal(set(f, "volume", val_int(7),
                       PNUT_SETTINGS_ERROR_CODE_REGISTERING),
                   PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(get(f, "volume", PNUT_SETTINGS_ERROR_CODE_REGISTERING),
                   PNUT_STATUS_UNAVAILABLE);
  settings_store_touch(&f->store, OWNER);
  assert_null(settings_store_dirty(&f->store, 0));
  assert_int_equal(settings_store_due(&f->store, 0), -1);

  /* The last page: its file is to be read, and until it has been, the
   * owner waits still, and a registration again with it
   */

  page(&f->reg, false, true);
  assert_int_equal(settings_store_register(&f->store, &f->reg, &load, &key,
                                           &code),
                   PNUT_STATUS_OK);
  assert_true(load);
  assert_int_equal(get(f, "volume", PNUT_SETTINGS_ERROR_CODE_REGISTERING),
                   PNUT_STATUS_UNAVAILABLE);
  page(&f->reg, true, true);
  declare_int(&f->reg, "volume", 0, 10, 5);
  assert_int_equal(reg(f, PNUT_SETTINGS_ERROR_CODE_REGISTERING),
                   PNUT_STATUS_UNAVAILABLE);

  settings_store_loaded(&f->store, OWNER);
  assert_int_equal(set(f, "volume", val_int(7), 0), PNUT_STATUS_OK);
  assert_string_equal(settings_store_dirty(&f->store, 0), OWNER);

  settings_store_hold(&f->store, OWNER);
  assert_null(settings_store_dirty(&f->store, UINT64_MAX));
  assert_int_equal(settings_store_due(&f->store, 0), -1);
}

/* The service, through a client: a schema, a value set and read back, an
 * error's detail; then the module stops, writing its files, and a new
 * one reads the value back
 */

static void service_stop(FAR struct pnut_loop_s *loop,
                         FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_loop_stop(loop, 0);
}

static void service_next(FAR struct service_s *s);

static void service_done(FAR struct service_s *s, int status,
                         FAR const pnut_error_t *err)
{
  s->status = status;
  s->code   = err != NULL ? err->code : 0;
  s->step++;
  service_next(s);
}

static void service_registered(FAR struct pnut_settings_client_s *client,
                               int status,
                               FAR const pnut_settings_reply_t *out,
                               FAR const pnut_error_t *err, FAR void *arg)
{
  service_done(arg, status, err);
}

static void service_got(FAR struct pnut_settings_client_s *client,
                        int status, FAR const pnut_setting_value_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct service_s *s = arg;

  if (out != NULL)
    {
      s->value = *out;
    }

  service_done(s, status, err);
}

static void service_set_done(FAR struct pnut_settings_client_s *client,
                             int status,
                             FAR const pnut_settings_reply_t *out,
                             FAR const pnut_error_t *err, FAR void *arg)
{
  service_done(arg, status, err);
}

/* The steps: register, then Get, Set and Get again, or only Get */

static void service_next(FAR struct service_s *s)
{
  pnut_settings_get_request_t get;
  int ret;
  pnut_settings_set_request_t set;

  memset(&get, 0, sizeof(get));
  strcpy(get.owner, OWNER);
  strcpy(get.key, "volume");

  switch (s->step)
    {
      case 0:
        page(&s->reg, true, true);
        declare_int(&s->reg, "volume", 0, 10, 5);
        assert_int_equal(pnut_settings_register_schema(&s->client, &s->reg,
                                                       0, service_registered,
                                                       s), 0);
        break;

      case 1:
        assert_int_equal(s->status, PNUT_STATUS_OK);
        if (s->two)
          {
            /* The other owner, both values changed, then only time */

            page(&s->reg, true, true);
            strcpy(s->reg.owner, "other.owner");
            declare_int(&s->reg, "volume", 0, 10, 5);
            s->step = 10;
            ret = pnut_settings_register_schema(&s->client, &s->reg, 0,
                                                service_registered, s);
            assert_int_equal(ret, 0);
            break;
          }

        if (s->reread)
          {
            s->step = 3;
            assert_int_equal(pnut_settings_get(&s->client, &get, 0,
                                               service_got, s), 0);
            break;
          }

        strcpy(get.key, "nothing");
        assert_int_equal(pnut_settings_get(&s->client, &get, 0,
                                           service_got, s), 0);
        break;

      case 2:
        assert_int_equal(s->status, PNUT_STATUS_NOTFOUND);
        assert_int_equal(s->code, PNUT_SETTINGS_ERROR_CODE_UNKNOWN_KEY);
        memset(&set, 0, sizeof(set));
        strcpy(set.owner, OWNER);
        strcpy(set.key, "volume");
        set.has_value = true;
        set.value     = val_int(8);
        assert_int_equal(pnut_settings_set(&s->client, &set, 0,
                                           service_set_done, s), 0);
        break;

      case 3:
        assert_int_equal(s->status, PNUT_STATUS_OK);
        assert_int_equal(pnut_settings_get(&s->client, &get, 0,
                                           service_got, s), 0);
        break;

      case 11:
      case 12:
        assert_int_equal(s->status, PNUT_STATUS_OK);
        memset(&set, 0, sizeof(set));
        strcpy(set.owner, s->step == 11 ? OWNER : "other.owner");
        strcpy(set.key, "volume");
        set.has_value = true;
        set.value     = val_int(3);
        assert_int_equal(pnut_settings_set(&s->client, &set, 0,
                                           service_set_done, s), 0);
        break;

      case 13:
        assert_int_equal(s->status, PNUT_STATUS_OK);
        break;

      default:

        /* A moment for the last change to be announced */

        pnut_timer_start(s->loop, 50, 0, service_stop, NULL, NULL);
        break;
    }
}

static void service_change(FAR struct pnut_settings_change_reader_s *reader,
                           FAR const pnut_settings_change_t *msg,
                           FAR void *arg)
{
  FAR struct service_s *s = arg;

  if (s->nchanges < 16 && strcmp(msg->owner, OWNER) == 0)
    {
      strcpy(s->keys[s->nchanges], msg->key);
      s->versions[s->nchanges++] = msg->version;
    }
}

static void service_state(FAR struct pnut_settings_client_s *client,
                          bool up, FAR void *arg)
{
  if (up)
    {
      service_next(arg);
    }
}

/* Run a Settings module and a client until the steps are done */

static void service_run(FAR struct service_s *s, bool reread)
{
  struct pnut_loop_config_s config;
  struct settings_config_s sconfig;

  pnut_loop_defaults(&config);
  config.rundir = s->dir;
  assert_int_equal(pnut_loop_create(&config, &s->loop), 0);

  memset(&sconfig, 0, sizeof(sconfig));
  sconfig.dir    = s->dir;
  sconfig.limits = g_limits;
  sconfig.delay  = 20;
  settings_init(&s->settings, &sconfig);
  assert_int_equal(pnut_module_add(s->loop, &s->settings.module), 0);

  s->step     = 0;
  s->reread   = reread;
  s->nchanges = 0;
  assert_int_equal(pnut_settings_change_subscribe(s->loop, service_change,
                                                  s, &s->changes), 0);
  assert_int_equal(pnut_settings_connect(s->loop, SETTINGS_SERVICE,
                                         service_state, s, &s->client), 0);
  pnut_timer_start(s->loop, s->two ? 500 : 2000, 0, service_stop, NULL,
                   NULL);
  assert_int_equal(pnut_loop_run(s->loop), 0);

  pnut_settings_disconnect(&s->client);
  pnut_settings_change_unsubscribe(&s->changes);
  pnut_loop_destroy(s->loop);
  settings_deinit(&s->settings);
}

/* Remove a test's directory, with the settings topic's and the key for
 * secrets Settings made there, on the computer
 */

static void service_clean(FAR struct service_s *s)
{
  char path[160];

  snprintf(path, sizeof(path), "%s/secrets.key", s->dir);
  unlink(path);
  snprintf(path, sizeof(path), "%s/topic.settings/last", s->dir);
  unlink(path);
  snprintf(path, sizeof(path), "%s/topic.settings", s->dir);
  rmdir(path);
  rmdir(s->dir);
}

static void test_settings_service(void **state)
{
  FAR struct service_s *s = calloc(1, sizeof(*s));
  char path[128];
  char temp[160];
  struct stat st;

  snprintf(s->dir, sizeof(s->dir), "/tmp/pnut-settings-%d", getpid());
  mkdir(s->dir, 0700);

  service_run(s, false);
  assert_int_equal(s->step, 4);
  assert_int_equal(s->status, PNUT_STATUS_OK);
  assert_int_equal(s->value.value.integer, 8);

  /* Announced: the schema, then the value set, one version after; on
   * NuttX the topic's latest, from before, may come first
   */

  assert_true(s->nchanges >= 2);
  assert_string_equal(s->keys[s->nchanges - 2], "");
  assert_string_equal(s->keys[s->nchanges - 1], "volume");
  assert_int_equal(s->versions[s->nchanges - 1],
                   s->versions[s->nchanges - 2] + 1);

  /* Written as the module stopped, at the latest */

  snprintf(path, sizeof(path), "%s/%s.pb", s->dir, OWNER);
  assert_int_equal(stat(path, &st), 0);

  /* A new module: registered again, the value is read back */

  memset(&s->value, 0, sizeof(s->value));
  service_run(s, true);
  assert_int_equal(s->step, 4);
  assert_int_equal(s->value.value.integer, 8);

  /* Stopped while the new file was being put in the old one's place: it
   * is found under its temporary name, and put there
   */

  snprintf(temp, sizeof(temp), "%s.new", path);
  assert_int_equal(rename(path, temp), 0);
  memset(&s->value, 0, sizeof(s->value));
  service_run(s, true);
  assert_int_equal(s->value.value.integer, 8);
  assert_int_equal(stat(path, &st), 0);

  unlink(path);
  service_clean(s);
  free(s);
}

/* An owner whose file can never be written, since a directory is in the
 * way of the one written beside it, keeps no other owner waiting
 */

static void test_settings_service_starve(void **state)
{
  FAR struct service_s *s = calloc(1, sizeof(*s));
  char blocked[160];
  char path[128];
  struct stat st;

  snprintf(s->dir, sizeof(s->dir), "/tmp/pnut-settings-%d", getpid());
  mkdir(s->dir, 0700);
  snprintf(blocked, sizeof(blocked), "%s/%s.pb.new", s->dir, OWNER);
  assert_int_equal(mkdir(blocked, 0700), 0);

  s->two = true;
  service_run(s, false);
  assert_int_equal(s->step, 13);

  snprintf(path, sizeof(path), "%s/other.owner.pb", s->dir);
  assert_int_equal(stat(path, &st), 0);
  unlink(path);

  snprintf(path, sizeof(path), "%s/%s.pb", s->dir, OWNER);
  assert_int_not_equal(stat(path, &st), 0);

  rmdir(blocked);
  service_clean(s);
  free(s);
}

/* A file that is there but cannot be read is never written over: here a
 * directory stands at its name
 */

static void test_settings_service_unreadable(void **state)
{
  FAR struct service_s *s = calloc(1, sizeof(*s));
  char path[128];
  struct stat st;

  snprintf(s->dir, sizeof(s->dir), "/tmp/pnut-settings-%d", getpid());
  mkdir(s->dir, 0700);
  snprintf(path, sizeof(path), "%s/%s.pb", s->dir, OWNER);
  assert_int_equal(mkdir(path, 0700), 0);

  /* Set and read back, in memory */

  service_run(s, false);
  assert_int_equal(s->step, 4);
  assert_int_equal(s->value.value.integer, 8);

  assert_int_equal(stat(path, &st), 0);
  assert_true(S_ISDIR(st.st_mode));

  rmdir(path);
  service_clean(s);
  free(s);
}

/* A file that does not decode is kept aside, and written again */

static void test_settings_service_bad_file(void **state)
{
  FAR struct service_s *s = calloc(1, sizeof(*s));
  static const uint8_t junk[] =
  {
    0x0a, 0x7f, 'x'               /* An entry 127 bytes long: cut short */
  };

  char path[128];
  char bad[160];
  uint8_t back[sizeof(junk)];
  struct stat st;
  FILE *file;

  snprintf(s->dir, sizeof(s->dir), "/tmp/pnut-settings-%d", getpid());
  mkdir(s->dir, 0700);
  snprintf(path, sizeof(path), "%s/%s.pb", s->dir, OWNER);
  snprintf(bad, sizeof(bad), "%s.bad", path);

  file = fopen(path, "wb");
  assert_non_null(file);
  assert_int_equal(fwrite(junk, 1, sizeof(junk), file), sizeof(junk));
  fclose(file);

  service_run(s, true);
  assert_int_equal(s->value.value.integer, 5);

  file = fopen(bad, "rb");
  assert_non_null(file);
  assert_int_equal(fread(back, 1, sizeof(back), file), sizeof(junk));
  fclose(file);
  assert_memory_equal(back, junk, sizeof(junk));
  assert_int_equal(stat(path, &st), 0);

  unlink(bad);
  unlink(path);
  service_clean(s);
  free(s);
}

/* A file far larger than any Settings writes is not read: it is kept
 * aside, and the owner's file written again
 */

static void test_settings_service_big_file(void **state)
{
  FAR struct service_s *s = calloc(1, sizeof(*s));
  char path[128];
  char bad[160];
  struct stat st;
  FILE *file;
  size_t i;

  snprintf(s->dir, sizeof(s->dir), "/tmp/pnut-settings-%d", getpid());
  mkdir(s->dir, 0700);
  snprintf(path, sizeof(path), "%s/%s.pb", s->dir, OWNER);
  snprintf(bad, sizeof(bad), "%s.bad", path);

  file = fopen(path, "wb");
  assert_non_null(file);
  for (i = 0; i < 262144; i++)
    {
      assert_int_equal(fputc(0, file), 0);
    }

  fclose(file);

  /* Read as the defaults, set, and written again */

  service_run(s, false);
  assert_int_equal(s->step, 4);
  assert_int_equal(s->value.value.integer, 8);

  assert_int_equal(stat(bad, &st), 0);
  assert_int_equal(st.st_size, 262144);
  assert_int_equal(stat(path, &st), 0);
  assert_true(st.st_size < 262144);

  unlink(bad);
  unlink(path);
  service_clean(s);
  free(s);
}

/* One program holds three connections to Settings at once, as the system
 * UI does with a settings screen open (its log levels' link, the call
 * volume's watch, the screen's watch), and each is served, with the
 * limit the system program gives Settings (PNUT_SETTINGS_PERCALLER, 4 by
 * default).  With the library's 2 the third was closed as it came.
 */

struct held_s
{
  struct pnut_settings_client_s client;
  int ups;
  int answers;
  int status;                     /* The first answer's */
};

static void held_got(FAR struct pnut_settings_client_s *client, int status,
                     FAR const pnut_setting_value_t *out,
                     FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct held_s *h = arg;

  if (h->answers++ == 0)
    {
      h->status = status;
    }
}

static void held_state(FAR struct pnut_settings_client_s *client, bool up,
                       FAR void *arg)
{
  FAR struct held_s *h = arg;
  pnut_settings_get_request_t get;

  if (!up)
    {
      return;
    }

  h->ups++;
  memset(&get, 0, sizeof(get));
  strcpy(get.owner, OWNER);
  strcpy(get.key, "volume");
  assert_int_equal(pnut_settings_get(client, &get, 0, held_got, h), 0);
}

static void test_settings_service_held(void **state)
{
  struct pnut_loop_config_s config;
  struct settings_config_s sconfig;
  FAR struct service_s *s = calloc(1, sizeof(*s));
  FAR struct held_s *held = calloc(3, sizeof(*held));
  int i;

  assert_non_null(s);
  assert_non_null(held);

  snprintf(s->dir, sizeof(s->dir), "/tmp/pnut-settings-%d", getpid());
  mkdir(s->dir, 0700);

  pnut_loop_defaults(&config);
  config.rundir = s->dir;
  assert_int_equal(pnut_loop_create(&config, &s->loop), 0);

  memset(&sconfig, 0, sizeof(sconfig));
  sconfig.dir       = s->dir;
  sconfig.limits    = g_limits;
  sconfig.delay     = 20;
  sconfig.percaller = 4;
  settings_init(&s->settings, &sconfig);
  assert_int_equal(pnut_module_add(s->loop, &s->settings.module), 0);

  for (i = 0; i < 3; i++)
    {
      assert_int_equal(pnut_settings_connect(s->loop, SETTINGS_SERVICE,
                                             held_state, &held[i],
                                             &held[i].client), 0);
    }

  pnut_timer_start(s->loop, 1000, 0, service_stop, NULL, NULL);
  assert_int_equal(pnut_loop_run(s->loop), 0);

  /* Each connected once and answered: no such owner */

  for (i = 0; i < 3; i++)
    {
      assert_int_equal(held[i].ups, 1);
      assert_int_equal(held[i].answers, 1);
      assert_int_equal(held[i].status, PNUT_STATUS_NOTFOUND);
      pnut_settings_disconnect(&held[i].client);
    }

  pnut_loop_destroy(s->loop);
  settings_deinit(&s->settings);
  service_clean(s);
  free(held);
  free(s);
}

/* What a caller who is neither the owner nor the system UI sees: the
 * settings marked public, and no other
 */

static void test_settings_public(void **state)
{
  FAR struct fixture_s *f = *state;
  uint32_t code;

  page(&f->reg, true, true);
  declare_int(&f->reg, "region", 0, 10, 1);
  f->reg.settings[0].is_public = true;
  declare_int(&f->reg, "secret", 0, 10, 2);
  assert_int_equal(reg(f, 0), PNUT_STATUS_OK);

  assert_int_equal(settings_store_get(&f->store, OWNER, "region", false,
                                      &f->value, &code), PNUT_STATUS_OK);
  assert_int_equal(f->value.value.integer, 1);
  assert_int_equal(settings_store_get(&f->store, OWNER, "secret", false,
                                      &f->value, &code),
                   PNUT_STATUS_DENIED);
  assert_int_equal(code, PNUT_SETTINGS_ERROR_CODE_DENIED);

  assert_int_equal(settings_store_list(&f->store, OWNER, "", false,
                                       &f->values, &code), PNUT_STATUS_OK);
  assert_int_equal(f->values.entries_count, 1);
  assert_string_equal(f->values.entries[0].key, "region");

  assert_int_equal(settings_store_describe(&f->store, OWNER, "", false,
                                           &f->schema, &code),
                   PNUT_STATUS_OK);
  assert_int_equal(f->schema.settings_count, 1);
  assert_string_equal(f->schema.settings[0].key, "region");
}

/* Who may do what, through a client (RFC 0025): the program that runs
 * wifi, a caller Settings does not know, the system UI, a caller who
 * cannot be told now, and commands typed in the developer's shells (RFC
 * 0012), or started by another program
 */

struct access_s
{
  FAR struct pnut_loop_s *loop;
  struct settings_s settings;
  struct pnut_settings_client_s client;
  pnut_settings_register_request_t reg;
  char dir[64];
  FAR const char *me;             /* Who calls: NULL for a stranger */
  bool unknown;                   /* Who calls cannot be told */
  FAR const char *origin;         /* Started by: NULL for none */
  bool origin_unknown;            /* What started it cannot be told */
  int step;
  int status[24];
  uint32_t code[24];
  int64_t value[24];              /* What a Get read */
  int listed;
};

static int access_who(FAR void *arg, pid_t pid, FAR const char **programp)
{
  FAR struct access_s *a = arg;

  assert_int_equal(pid, getpid());
  *programp = a->me;
  return a->unknown ? -EAGAIN : a->me != NULL ? OK : -ESRCH;
}

static int access_origin(FAR void *arg, pid_t pid,
                         FAR const char **programp)
{
  FAR struct access_s *a = arg;

  assert_int_equal(pid, getpid());
  assert_null(a->me);
  *programp = a->origin;
  return a->origin_unknown ? -EAGAIN : a->origin != NULL ? OK : -ESRCH;
}

static bool access_runs(FAR void *arg, FAR const char *program,
                        FAR const char *service)
{
  return (strcmp(program, "radios") == 0 && strcmp(service, "wifi") == 0) ||
         (strcmp(program, "ui") == 0 && strcmp(service, "ui") == 0);
}

static void access_next(FAR struct access_s *a);

static void access_record(FAR struct access_s *a, int status,
                          FAR const pnut_error_t *err)
{
  a->status[a->step] = status;
  a->code[a->step]   = err != NULL ? err->code : 0;
  a->step++;
  access_next(a);
}

static void access_replied(FAR struct pnut_settings_client_s *client,
                           int status, FAR const pnut_settings_reply_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  access_record(arg, status, err);
}

static void access_got(FAR struct pnut_settings_client_s *client,
                       int status, FAR const pnut_setting_value_t *out,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct access_s *a = arg;

  if (out != NULL)
    {
      a->value[a->step] = out->value.integer;
    }

  access_record(a, status, err);
}

static void access_listed(FAR struct pnut_settings_client_s *client,
                          int status, FAR const pnut_settings_values_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct access_s *a = arg;

  a->listed = out != NULL ? out->entries_count : -1;
  access_record(a, status, err);
}

static void access_register(FAR struct access_s *a, FAR const char *owner)
{
  page(&a->reg, true, true);
  strcpy(a->reg.owner, owner);
  declare_int(&a->reg, "power", 0, 20, 10);
  declare_int(&a->reg, "region", 0, 10, 1);
  a->reg.settings[1].is_public = true;
  assert_int_equal(pnut_settings_register_schema(&a->client, &a->reg, 0,
                                                 access_replied, a), 0);
}

static void access_set(FAR struct access_s *a, FAR const char *key,
                       int64_t value)
{
  pnut_settings_set_request_t set;

  memset(&set, 0, sizeof(set));
  strcpy(set.owner, "wifi");
  strcpy(set.key, key);
  set.has_value = true;
  set.value     = val_int(value);
  assert_int_equal(pnut_settings_set(&a->client, &set, 0, access_replied,
                                     a), 0);
}

static void access_get(FAR struct access_s *a, FAR const char *key)
{
  pnut_settings_get_request_t get;

  memset(&get, 0, sizeof(get));
  strcpy(get.owner, "wifi");
  strcpy(get.key, key);
  assert_int_equal(pnut_settings_get(&a->client, &get, 0, access_got, a),
                   0);
}

static void access_next(FAR struct access_s *a)
{
  pnut_settings_page_request_t list;

  switch (a->step)
    {
      case 0:
        a->me = "radios";
        access_register(a, "wifi");
        break;

      case 1:
        access_register(a, "telephony");
        break;

      case 2:
        access_set(a, "power", 7);
        break;

      case 3:
        a->me = NULL;
        access_get(a, "power");
        break;

      case 4:
        access_get(a, "region");
        break;

      case 5:
        access_set(a, "region", 2);
        break;

      case 6:
        memset(&list, 0, sizeof(list));
        strcpy(list.owner, "wifi");
        assert_int_equal(pnut_settings_list(&a->client, &list, 0,
                                            access_listed, a), 0);
        break;

      case 7:
        a->me = "ui";
        access_set(a, "power", 9);
        break;

      case 8:
        access_register(a, "wifi");
        break;

      case 9:
        access_get(a, "power");
        break;

      case 10:
        access_register(a, "ui");
        break;

      case 11:
        a->unknown = true;
        access_get(a, "region");
        break;

      case 12:
        access_set(a, "power", 3);
        break;

      case 13:
        access_register(a, "wifi");
        break;

      case 14:
        a->unknown = false;
        a->me      = NULL;
        a->origin  = "console";
        access_set(a, "power", 4);
        break;

      case 15:
        access_get(a, "power");
        break;

      case 16:
        a->origin = "adbd";
        access_set(a, "power", 5);
        break;

      case 17:
        access_register(a, "wifi");
        break;

      case 18:
        a->origin = "radios";
        access_set(a, "power", 6);
        break;

      case 19:
        a->origin = "consoles";
        access_set(a, "power", 6);
        break;

      case 20:
        a->origin         = NULL;
        a->origin_unknown = true;
        access_get(a, "region");
        break;

      default:
        pnut_loop_stop(a->loop, 0);
        break;
    }
}

static void access_state(FAR struct pnut_settings_client_s *client,
                         bool up, FAR void *arg)
{
  if (up)
    {
      access_next(arg);
    }
}

static void test_settings_access(void **state)
{
  FAR struct access_s *a = calloc(1, sizeof(*a));
  struct pnut_loop_config_s config;
  struct settings_config_s sconfig;
  char path[160];

  snprintf(a->dir, sizeof(a->dir), "/tmp/pnut-access-%d", getpid());
  mkdir(a->dir, 0700);

  pnut_loop_defaults(&config);
  config.rundir  = a->dir;
  config.initctl = NULL;
  assert_int_equal(pnut_loop_create(&config, &a->loop), 0);

  memset(&sconfig, 0, sizeof(sconfig));
  sconfig.dir      = a->dir;
  sconfig.limits   = g_limits;
  sconfig.delay    = 20;
  sconfig.who      = access_who;
  sconfig.runs     = access_runs;
  sconfig.origin   = access_origin;
  sconfig.identity = a;
  sconfig.shells   = " console  adbd";
  settings_init(&a->settings, &sconfig);
  assert_int_equal(pnut_module_add(a->loop, &a->settings.module), 0);
  assert_int_equal(pnut_settings_connect(a->loop, SETTINGS_SERVICE,
                                         access_state, a, &a->client), 0);
  pnut_timer_start(a->loop, 2000, 0, service_stop, NULL, NULL);
  assert_int_equal(pnut_loop_run(a->loop), 0);

  pnut_settings_disconnect(&a->client);
  pnut_loop_destroy(a->loop);
  settings_deinit(&a->settings);

  assert_int_equal(a->step, 21);

  /* The program that runs wifi: its schema and values, no other's */

  assert_int_equal(a->status[0], PNUT_STATUS_OK);
  assert_int_equal(a->status[1], PNUT_STATUS_DENIED);
  assert_int_equal(a->code[1], PNUT_SETTINGS_ERROR_CODE_DENIED);
  assert_int_equal(a->status[2], PNUT_STATUS_OK);

  /* A stranger: the public setting, read only */

  assert_int_equal(a->status[3], PNUT_STATUS_DENIED);
  assert_int_equal(a->status[4], PNUT_STATUS_OK);
  assert_int_equal(a->status[5], PNUT_STATUS_DENIED);
  assert_int_equal(a->status[6], PNUT_STATUS_OK);
  assert_int_equal(a->listed, 1);

  /* The system UI: every value, but no schema of its own making */

  assert_int_equal(a->status[7], PNUT_STATUS_OK);
  assert_int_equal(a->status[8], PNUT_STATUS_DENIED);
  assert_int_equal(a->status[9], PNUT_STATUS_OK);
  assert_int_equal(a->value[9], 9);

  /* Its own settings it owns, as any program its services' */

  assert_int_equal(a->status[10], PNUT_STATUS_OK);

  /* A caller who cannot be told now: to be tried again */

  assert_int_equal(a->status[11], PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(a->code[11], PNUT_SETTINGS_ERROR_CODE_CALLER_UNKNOWN);
  assert_int_equal(a->status[12], PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(a->status[13], PNUT_STATUS_UNAVAILABLE);

  /* A command typed in a shell: every value, as the system UI, but no
   * schema of its making
   */

  assert_int_equal(a->status[14], PNUT_STATUS_OK);
  assert_int_equal(a->status[15], PNUT_STATUS_OK);
  assert_int_equal(a->value[15], 4);
  assert_int_equal(a->status[16], PNUT_STATUS_OK);
  assert_int_equal(a->status[17], PNUT_STATUS_DENIED);

  /* Started by a program that is no shell, or by one whose name only
   * begins as a shell's: a stranger's rights
   */

  assert_int_equal(a->status[18], PNUT_STATUS_DENIED);
  assert_int_equal(a->status[19], PNUT_STATUS_DENIED);

  /* What started it cannot be told now: to be tried again */

  assert_int_equal(a->status[20], PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(a->code[20], PNUT_SETTINGS_ERROR_CODE_CALLER_UNKNOWN);

  snprintf(path, sizeof(path), "%s/wifi.pb", a->dir);
  unlink(path);
  snprintf(path, sizeof(path), "%s/ui.pb", a->dir);
  unlink(path);
  snprintf(path, sizeof(path), "%s/secrets.key", a->dir);
  unlink(path);
  snprintf(path, sizeof(path), "%s/topic.settings/last", a->dir);
  unlink(path);
  snprintf(path, sizeof(path), "%s/topic.settings", a->dir);
  rmdir(path);
  rmdir(a->dir);
  free(a);
}

/* Secrets through the service: read by the program that runs their owner
 * alone; set by it, the system UI or a shell, never by a stranger; sealed
 * in the owner's file under a key Settings makes at its first start, and
 * read back after a restart
 */

struct secrets_s
{
  FAR struct pnut_loop_s *loop;
  struct settings_s settings;
  struct pnut_settings_client_s client;
  pnut_settings_register_request_t reg;
  char dir[64];
  FAR const char *me;
  bool unknown;                   /* Who calls cannot be told */
  bool again;                     /* After the restart */
  bool nowho;                     /* No way to tell who calls */
  int step;
  int status[16];
  uint32_t code[16];
  char got[16][32];
};

static void secrets_next(FAR struct secrets_s *x);

static int secrets_who(FAR void *arg, pid_t pid, FAR const char **programp)
{
  FAR struct secrets_s *x = arg;

  *programp = x->me;
  return x->unknown ? -EAGAIN : x->me != NULL ? OK : -ESRCH;
}

static void secrets_record(FAR struct secrets_s *x, int status,
                           FAR const pnut_error_t *err)
{
  x->status[x->step] = status;
  x->code[x->step]   = err != NULL ? err->code : 0;
  x->step++;
  secrets_next(x);
}

static void secrets_replied(FAR struct pnut_settings_client_s *client,
                            int status, FAR const pnut_settings_reply_t *out,
                            FAR const pnut_error_t *err, FAR void *arg)
{
  secrets_record(arg, status, err);
}

static void secrets_got(FAR struct pnut_settings_client_s *client,
                        int status, FAR const pnut_settings_secret_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct secrets_s *x = arg;

  if (out != NULL)
    {
      strlcpy(x->got[x->step], out->value, sizeof(x->got[0]));
    }

  secrets_record(x, status, err);
}

static void secrets_value(FAR struct pnut_settings_client_s *client,
                          int status, FAR const pnut_setting_value_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  secrets_record(arg, status, err);
}

static void secrets_set(FAR struct secrets_s *x, FAR const char *key,
                        FAR const char *value)
{
  pnut_settings_secret_request_t req;

  memset(&req, 0, sizeof(req));
  strcpy(req.owner, "wifi");
  strcpy(req.key, key);
  strcpy(req.value, value);
  assert_int_equal(pnut_settings_set_secret(&x->client, &req, 0,
                                            secrets_replied, x), 0);
}

static void secrets_get(FAR struct secrets_s *x, FAR const char *key)
{
  pnut_settings_get_request_t req;

  memset(&req, 0, sizeof(req));
  strcpy(req.owner, "wifi");
  strcpy(req.key, key);
  assert_int_equal(pnut_settings_get_secret(&x->client, &req, 0,
                                            secrets_got, x), 0);
}

static void secrets_next(FAR struct secrets_s *x)
{
  pnut_settings_get_request_t get;

  if (x->step == 0)
    {
      x->me = "radios";
      page(&x->reg, true, true);
      strcpy(x->reg.owner, "wifi");
      declare_secret(&x->reg, "psk", 63);
      declare_int(&x->reg, "power", 0, 20, 10);
      assert_int_equal(pnut_settings_register_schema(&x->client, &x->reg,
                                                     0, secrets_replied,
                                                     x), 0);
      return;
    }

  if (x->again)
    {
      if (x->step == 1)
        {
          secrets_get(x, "psk");
        }
      else
        {
          pnut_loop_stop(x->loop, 0);
        }

      return;
    }

  switch (x->step)
    {
      case 1:
        secrets_set(x, "psk", "correct horse");
        break;

      case 2:
        secrets_get(x, "psk");
        break;

      case 3:
        x->me = "ui";
        secrets_get(x, "psk");
        break;

      case 4:
        secrets_set(x, "psk", "battery staple");
        break;

      case 5:
        memset(&get, 0, sizeof(get));
        strcpy(get.owner, "wifi");
        strcpy(get.key, "psk");
        assert_int_equal(pnut_settings_get(&x->client, &get, 0,
                                           secrets_value, x), 0);
        break;

      case 6:
        x->me = NULL;
        secrets_set(x, "psk", "stranger");
        break;

      case 7:
        secrets_get(x, "psk");
        break;

      case 8:
        x->me = "radios";
        secrets_get(x, "psk");
        break;

      case 9:
        secrets_set(x, "power", "1");
        break;

      case 10:
        x->unknown = true;
        secrets_get(x, "psk");
        break;

      case 11:
        secrets_set(x, "psk", "unknown");
        break;

      case 12:
        x->unknown = false;
        secrets_get(x, "psk");
        break;

      default:

        /* Its file written, after the delay */

        pnut_timer_start(x->loop, 200, 0, service_stop, NULL, NULL);
        break;
    }
}

static void secrets_state(FAR struct pnut_settings_client_s *client,
                          bool up, FAR void *arg)
{
  if (up)
    {
      secrets_next(arg);
    }
}

static void secrets_run(FAR struct secrets_s *x)
{
  struct pnut_loop_config_s config;
  struct settings_config_s sconfig;

  pnut_loop_defaults(&config);
  config.rundir  = x->dir;
  config.initctl = NULL;
  assert_int_equal(pnut_loop_create(&config, &x->loop), 0);

  memset(&sconfig, 0, sizeof(sconfig));
  sconfig.dir      = x->dir;
  sconfig.limits   = g_limits;
  sconfig.delay    = 20;
  sconfig.who      = x->nowho ? NULL : secrets_who;
  sconfig.runs     = access_runs;
  sconfig.identity = x;
  settings_init(&x->settings, &sconfig);
  assert_int_equal(pnut_module_add(x->loop, &x->settings.module), 0);
  assert_int_equal(pnut_settings_connect(x->loop, SETTINGS_SERVICE,
                                         secrets_state, x, &x->client), 0);
  pnut_timer_start(x->loop, 2000, 0, service_stop, NULL, NULL);
  assert_int_equal(pnut_loop_run(x->loop), 0);

  pnut_settings_disconnect(&x->client);
  pnut_loop_destroy(x->loop);
  settings_deinit(&x->settings);
}

static void test_settings_secrets_service(void **state)
{
  FAR struct secrets_s *x = calloc(1, sizeof(*x));
  char path[160];
  struct stat st;
  uint8_t file[4096];
  ssize_t n;
  int fd;

  snprintf(x->dir, sizeof(x->dir), "/tmp/pnut-secrets-%d", getpid());
  mkdir(x->dir, 0700);

  secrets_run(x);
  assert_int_equal(x->step, 13);

  /* The program that runs wifi: sets and reads it */

  assert_int_equal(x->status[0], PNUT_STATUS_OK);
  assert_int_equal(x->status[1], PNUT_STATUS_OK);
  assert_int_equal(x->status[2], PNUT_STATUS_OK);
  assert_string_equal(x->got[2], "correct horse");

  /* The system UI: sets it, never reads it, not even through Get */

  assert_int_equal(x->status[3], PNUT_STATUS_DENIED);
  assert_string_equal(x->got[3], "");
  assert_int_equal(x->status[4], PNUT_STATUS_OK);
  assert_int_equal(x->status[5], PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(x->code[5], PNUT_SETTINGS_ERROR_CODE_SECRET);

  /* A stranger: neither */

  assert_int_equal(x->status[6], PNUT_STATUS_DENIED);
  assert_int_equal(x->status[7], PNUT_STATUS_DENIED);

  assert_int_equal(x->status[8], PNUT_STATUS_OK);
  assert_string_equal(x->got[8], "battery staple");
  assert_int_equal(x->status[9], PNUT_STATUS_INVALID);
  assert_int_equal(x->code[9], PNUT_SETTINGS_ERROR_CODE_WRONG_TYPE);

  /* A caller who cannot be told now: to be tried again, and nothing
   * changed
   */

  assert_int_equal(x->status[10], PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(x->code[10], PNUT_SETTINGS_ERROR_CODE_CALLER_UNKNOWN);
  assert_int_equal(x->status[11], PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(x->code[11], PNUT_SETTINGS_ERROR_CODE_CALLER_UNKNOWN);
  assert_int_equal(x->status[12], PNUT_STATUS_OK);
  assert_string_equal(x->got[12], "battery staple");

  /* Its key: made; on the computer, for its owner alone to read (NuttX
   * has no users, and its tmpfs keeps no modes)
   */

  snprintf(path, sizeof(path), "%s/secrets.key", x->dir);
  assert_int_equal(stat(path, &st), 0);
  assert_int_equal(st.st_size, SETTINGS_KEY_BYTES);
#ifndef __NuttX__
  assert_int_equal(st.st_mode & 0777, 0600);
#endif

  /* The file holds it sealed */

  snprintf(path, sizeof(path), "%s/wifi.pb", x->dir);
  fd = open(path, O_RDONLY);
  assert_true(fd >= 0);
  n = read(fd, file, sizeof(file));
  close(fd);
  assert_true(n > 40);
  assert_null(memmem(file, n, "battery", 7));
  assert_null(memmem(file, n, "horse", 5));

  /* After a restart: the same key, the same secret */

  memset(x->status, 0, sizeof(x->status));
  memset(x->got, 0, sizeof(x->got));
  x->step  = 0;
  x->again = true;
  secrets_run(x);
  assert_int_equal(x->step, 2);
  assert_int_equal(x->status[1], PNUT_STATUS_OK);
  assert_string_equal(x->got[1], "battery staple");

  /* Without a way to tell who calls, no one reads it, though anyone may
   * register a schema then: a secret fails closed
   */

  memset(x->status, 0, sizeof(x->status));
  memset(x->got, 0, sizeof(x->got));
  x->step  = 0;
  x->nowho = true;
  secrets_run(x);
  assert_int_equal(x->step, 2);
  assert_int_equal(x->status[0], PNUT_STATUS_OK);
  assert_int_equal(x->status[1], PNUT_STATUS_DENIED);
  assert_string_equal(x->got[1], "");

  unlink(path);
  snprintf(path, sizeof(path), "%s/secrets.key", x->dir);
  unlink(path);
  snprintf(path, sizeof(path), "%s/topic.settings/last", x->dir);
  unlink(path);
  snprintf(path, sizeof(path), "%s/topic.settings", x->dir);
  rmdir(path);
  rmdir(x->dir);
  free(x);
}

/* A secret that seals its owner's key file (keep_on_reset) is answered once
 * it is in the owner's file on flash: "seal" here, beside "pin", a secret
 * as any other.  A test is steps, a tick apart; each SetSecret is a call,
 * which keeps the answer and the owner's file as it was when it came.
 */

#define SEAL_CALLS  8
#define SEAL_TICK   10            /* Milliseconds */
#define SEAL_TIMERS 64            /* More than a loop has */

struct seal_call_s
{
  FAR struct seal_s *test;
  int answers;
  int status;
  uint32_t code;
  bool kept;                      /* The file had "seal" */
  size_t len;
  uint8_t file[2048];
};

typedef CODE bool (*seal_step_t)(FAR struct seal_s *t);

struct seal_s
{
  FAR struct pnut_loop_s *loop;
  struct settings_s settings;
  struct pnut_settings_client_s client;
  pnut_settings_register_request_t reg;
  char dir[64];
  char path[128];                 /* The owner's file */
  char blocked[160];              /* The one written beside it */
  uint32_t delay;                 /* From a change to its write */
  FAR const char *value;          /* What seal_again() sets */
  seal_step_t steps;
  int step;
  int last;
  int ticks;                      /* Since the last step */
  bool registered;
  sem_t gate;                     /* The worker's job waits for it */
  size_t size;                    /* The module's buffer's */
  FAR struct pnut_timer_s *timers[SEAL_TIMERS];
  int ntimers;
  struct seal_call_s calls[SEAL_CALLS];
};

/* An owner's file as it is now: whether it has the secret */

static bool seal_look(FAR struct seal_s *t, FAR struct seal_call_s *call)
{
  ssize_t n;
  int fd;

  call->len = 0;
  fd = open(t->path, O_RDONLY);
  if (fd < 0)
    {
      return false;
    }

  n = read(fd, call->file, sizeof(call->file));
  close(fd);
  if (n <= 0)
    {
      return false;               /* A directory, in one test */
    }

  call->len = n;
  return memmem(call->file, n, "seal", 4) != NULL;
}

static void seal_replied(FAR struct pnut_settings_client_s *client,
                         int status, FAR const pnut_settings_reply_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct seal_call_s *call = arg;

  call->answers++;
  call->status = status;
  call->code   = err != NULL ? err->code : 0;
  call->kept   = seal_look(call->test, call);
}

static void seal_set(FAR struct seal_s *t, int call, FAR const char *key,
                     FAR const char *value)
{
  pnut_settings_secret_request_t req;

  memset(&req, 0, sizeof(req));
  strcpy(req.owner, OWNER);
  strcpy(req.key, key);
  strcpy(req.value, value);
  assert_int_equal(t->calls[call].answers, 0);
  assert_int_equal(pnut_settings_set_secret(&t->client, &req, 0,
                                            seal_replied, &t->calls[call]),
                   0);
}

/* A call answered: once, and OK with the secret on flash, or an error */

static bool seal_ok(FAR struct seal_s *t, int call)
{
  if (t->calls[call].answers == 0)
    {
      return false;
    }

  assert_int_equal(t->calls[call].status, PNUT_STATUS_OK);
  assert_true(t->calls[call].kept);
  return true;
}

static bool seal_refused(FAR struct seal_s *t, int call)
{
  if (t->calls[call].answers == 0)
    {
      return false;
    }

  assert_int_equal(t->calls[call].status, PNUT_STATUS_INTERNAL);
  assert_int_equal(t->calls[call].code, PNUT_SETTINGS_ERROR_CODE_NONE);
  return true;
}

static void seal_registered(FAR struct pnut_settings_client_s *client,
                            int status, FAR const pnut_settings_reply_t *out,
                            FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct seal_s *t = arg;

  assert_int_equal(status, PNUT_STATUS_OK);
  t->registered = true;
}

static void seal_state(FAR struct pnut_settings_client_s *client, bool up,
                       FAR void *arg)
{
  FAR struct seal_s *t = arg;

  if (!up)
    {
      return;
    }

  page(&t->reg, true, true);
  declare_secret(&t->reg, "seal", 64);
  t->reg.settings[0].keep_on_reset = true;
  declare_secret(&t->reg, "pin", 8);
  assert_int_equal(pnut_settings_register_schema(client, &t->reg, 0,
                                                 seal_registered, t), 0);
}

static void seal_tick(FAR struct pnut_loop_s *loop,
                      FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct seal_s *t = arg;

  t->ticks++;
  if (!t->registered || t->step > t->last || !t->steps(t))
    {
      return;
    }

  t->ticks = 0;
  if (t->step++ == t->last)
    {
      pnut_loop_stop(loop, 0);
    }
}

/* The worker busy until the gate opens, so that a write waits behind it */

static void seal_hold_run(FAR void *arg)
{
  FAR struct seal_s *t = arg;

  while (sem_wait(&t->gate) < 0)
    {
    }
}

static void seal_hold_done(FAR struct pnut_loop_s *loop, FAR void *arg)
{
}

static void seal_hold(FAR struct seal_s *t)
{
  assert_int_equal(pnut_job_submit(t->loop, seal_hold_run, seal_hold_done,
                                   t), 0);
}

static void seal_late(FAR struct pnut_loop_s *loop,
                      FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct seal_s *t = arg;

  /* The loop would wait for a worker still held */

  sem_post(&t->gate);
  pnut_loop_stop(loop, -ETIMEDOUT);
}

/* A test's directory and its owner's paths; before seal_run() a test puts
 * there what it needs
 */

static FAR struct seal_s *seal_new(FAR const char *name, uint32_t delay)
{
  FAR struct seal_s *t = calloc(1, sizeof(*t));
  int i;

  assert_non_null(t);
  t->delay = delay;
  for (i = 0; i < SEAL_CALLS; i++)
    {
      t->calls[i].test = t;
    }

  assert_int_equal(sem_init(&t->gate, 0, 0), 0);
  snprintf(t->dir, sizeof(t->dir), "/tmp/pnut-seal-%s-%d", name,
           (int)getpid());
  snprintf(t->path, sizeof(t->path), "%s/%s.pb", t->dir, OWNER);
  snprintf(t->blocked, sizeof(t->blocked), "%s.new", t->path);
  assert_int_equal(mkdir(t->dir, 0700), 0);
  return t;
}

static void seal_run(FAR struct seal_s *t, seal_step_t steps, int last)
{
  struct pnut_loop_config_s config;
  struct settings_config_s sconfig;

  pnut_loop_defaults(&config);
  config.rundir  = t->dir;
  config.workers = 1;
  assert_int_equal(pnut_loop_create(&config, &t->loop), 0);

  memset(&sconfig, 0, sizeof(sconfig));
  sconfig.dir    = t->dir;
  sconfig.limits = g_limits;
  sconfig.delay  = t->delay;
  settings_init(&t->settings, &sconfig);
  assert_int_equal(pnut_module_add(t->loop, &t->settings.module), 0);

  t->steps = steps;
  t->last  = last;
  assert_int_equal(pnut_settings_connect(t->loop, SETTINGS_SERVICE,
                                         seal_state, t, &t->client), 0);
  assert_int_equal(pnut_timer_start(t->loop, SEAL_TICK, SEAL_TICK,
                                    seal_tick, t, NULL), 0);
  assert_int_equal(pnut_timer_start(t->loop, 10000, 0, seal_late, t, NULL),
                   0);
  assert_int_equal(pnut_loop_run(t->loop), 0);
  assert_int_equal(t->step, last + 1);

  /* None kept past the module's stop */

  assert_null(t->settings.waits);
  pnut_settings_disconnect(&t->client);
  pnut_loop_destroy(t->loop);
  settings_deinit(&t->settings);
}

static void seal_free(FAR struct seal_s *t)
{
  char path[160];

  unlink(t->path);
  snprintf(path, sizeof(path), "%s/secrets.key", t->dir);
  unlink(path);
  snprintf(path, sizeof(path), "%s/topic.settings/last", t->dir);
  unlink(path);
  snprintf(path, sizeof(path), "%s/topic.settings", t->dir);
  rmdir(path);
  assert_int_equal(rmdir(t->dir), 0);
  sem_destroy(&t->gate);
  free(t);
}

/* Another secret is answered before anything is written.  The one that
 * seals a file is answered with the file written, and so is the same one
 * set again before that; set once more when it is there, at once, and
 * nothing is written; a new value, and the secret removed, wait again.
 */

static bool seal_flash(FAR struct seal_s *t)
{
  switch (t->step)
    {
      case 0:
        seal_set(t, 0, "pin", "1234");
        break;

      case 1:
        if (t->calls[0].answers == 0)
          {
            return false;
          }

        assert_int_equal(t->calls[0].status, PNUT_STATUS_OK);
        assert_int_equal(t->calls[0].len, 0);
        seal_set(t, 1, "seal", "wax and ring");
        seal_set(t, 2, "seal", "wax and ring");
        break;

      case 2:
        if (!seal_ok(t, 1) || !seal_ok(t, 2))
          {
            return false;
          }

        assert_int_equal(unlink(t->path), 0);
        seal_set(t, 3, "seal", "wax and ring");
        break;

      case 3:                     /* Longer than a write would take */
        if (t->ticks * SEAL_TICK < 3 * (int)t->delay)
          {
            return false;
          }

        assert_int_equal(t->calls[3].answers, 1);
        assert_int_equal(t->calls[3].status, PNUT_STATUS_OK);
        assert_int_equal(access(t->path, F_OK), -1);
        seal_set(t, 4, "seal", "new wax");
        break;

      case 4:
        if (!seal_ok(t, 4))
          {
            return false;
          }

        seal_set(t, 5, "seal", "");
        break;

      case 5:
        if (t->calls[5].answers == 0)
          {
            return false;
          }

        assert_int_equal(t->calls[5].status, PNUT_STATUS_OK);
        assert_true(t->calls[5].len > 0);
        assert_false(t->calls[5].kept);
        assert_null(t->settings.waits);
        break;
    }

  return true;
}

static void test_settings_seal_flash(void **state)
{
  FAR struct seal_s *t = seal_new("flash", 100);

  seal_run(t, seal_flash, 5);
  seal_free(t);
}

/* While the owner's file is being written, held here: the same secret again
 * waits for that write, a new value for the next one, and another secret
 * for none.  A value replaced before any write had it was never on flash:
 * its caller is told so.
 */

static bool seal_under_way(FAR struct seal_s *t)
{
  switch (t->step)
    {
      case 0:
        seal_hold(t);
        seal_set(t, 0, "seal", "first");
        break;

      case 1:
        if (!t->settings.writing)
          {
            return false;
          }

        seal_set(t, 1, "seal", "first");
        break;

      case 2:
        if (t->ticks < 5)
          {
            return false;
          }

        seal_set(t, 2, "seal", "second");
        seal_set(t, 3, "seal", "third");
        seal_set(t, 4, "pin", "1234");
        break;

      case 3:
        if (t->calls[2].answers == 0 || t->calls[4].answers == 0)
          {
            return false;
          }

        assert_true(seal_refused(t, 2));
        assert_int_equal(t->calls[4].status, PNUT_STATUS_OK);
        assert_int_equal(t->calls[4].len, 0);
        assert_int_equal(t->calls[0].answers, 0);
        assert_int_equal(t->calls[1].answers, 0);
        assert_int_equal(t->calls[3].answers, 0);
        sem_post(&t->gate);
        break;

      case 4:
        if (!seal_ok(t, 0) || !seal_ok(t, 1) || !seal_ok(t, 3))
          {
            return false;
          }

        /* The first two by the first write, the third by the second */

        assert_int_equal(t->calls[0].len, t->calls[1].len);
        assert_memory_equal(t->calls[0].file, t->calls[1].file,
                            t->calls[0].len);
        assert_true(t->calls[3].len != t->calls[0].len ||
                    memcmp(t->calls[3].file, t->calls[0].file,
                           t->calls[0].len) != 0);
        break;
    }

  return true;
}

static void test_settings_seal_under_way(void **state)
{
  FAR struct seal_s *t = seal_new("way", 20);

  seal_run(t, seal_under_way, 4);
  seal_free(t);
}

/* A write that fails, a directory in the way of the file written beside the
 * owner's: an error.  The value is kept and written at a later try, which
 * answers nobody again; the same one set then is answered at once.  A try
 * that fails while the same secret waits again is an error for it too.
 */

static bool seal_fails(FAR struct seal_s *t)
{
  switch (t->step)
    {
      case 0:
        seal_set(t, 0, "seal", "wax and ring");
        break;

      case 1:
        if (!seal_refused(t, 0))
          {
            return false;
          }

        assert_int_equal(t->calls[0].len, 0);
        assert_null(t->settings.waits);
        seal_set(t, 1, "seal", "wax and ring");
        break;

      case 2:
        if (!seal_refused(t, 1))
          {
            return false;
          }

        assert_int_equal(rmdir(t->blocked), 0);
        break;

      case 3:
        if (access(t->path, F_OK) < 0 || t->settings.writing)
          {
            return false;
          }

        break;

      case 4:
        if (t->ticks < 5)
          {
            return false;
          }

        assert_int_equal(t->calls[0].answers, 1);
        assert_int_equal(t->calls[1].answers, 1);
        assert_null(t->settings.waits);
        seal_set(t, 2, "seal", "wax and ring");
        break;

      case 5:
        if (!seal_ok(t, 2))
          {
            return false;
          }

        break;
    }

  return true;
}

static void test_settings_seal_fails(void **state)
{
  FAR struct seal_s *t = seal_new("fails", 20);

  assert_int_equal(mkdir(t->blocked, 0700), 0);
  seal_run(t, seal_fails, 5);
  seal_free(t);
}

/* An owner whose file was not read is never written over: the secret is
 * refused at once and not taken, since a restart would lose it; another one
 * is taken in memory, as any setting
 */

static bool seal_held(FAR struct seal_s *t)
{
  char out[SETTINGS_SECRET_MAX + 1];
  uint32_t code;

  switch (t->step)
    {
      case 0:
        seal_set(t, 0, "seal", "wax and ring");
        seal_set(t, 1, "pin", "1234");
        break;

      case 1:
        if (t->calls[0].answers == 0 || t->calls[1].answers == 0)
          {
            return false;
          }

        assert_true(seal_refused(t, 0));
        assert_int_equal(t->calls[1].status, PNUT_STATUS_OK);
        assert_int_equal(settings_store_get_secret(&t->settings.store,
                                                   OWNER, "seal", out,
                                                   sizeof(out), &code),
                         PNUT_STATUS_OK);
        assert_string_equal(out, "");
        break;
    }

  return true;
}

static void test_settings_seal_held(void **state)
{
  FAR struct seal_s *t = seal_new("held", 20);

  assert_int_equal(mkdir(t->path, 0700), 0);
  seal_run(t, seal_held, 1);
  assert_int_equal(rmdir(t->path), 0);
  seal_free(t);
}

/* Settings stops while secrets wait: for a write not begun, and for one on
 * the worker.  Neither is told that it is on flash; both are written as the
 * module stops, so the same one set after the restart is answered at once.
 */

static bool seal_stops(FAR struct seal_s *t)
{
  switch (t->step)
    {
      case 0:
        seal_set(t, 0, "seal", "wax and ring");
        break;

      case 1:
        if (t->settings.waits == NULL)
          {
            return false;
          }

        break;
    }

  return true;
}

static bool seal_stops_held(FAR struct seal_s *t)
{
  switch (t->step)
    {
      case 0:
        seal_hold(t);
        seal_set(t, 0, "seal", "new wax");
        break;

      case 1:
        if (!t->settings.writing)
          {
            return false;
          }

        seal_set(t, 1, "seal", "newer wax");
        break;

      case 2:
        if (t->ticks < 5)
          {
            return false;
          }

        assert_non_null(t->settings.waits);
        sem_post(&t->gate);
        break;
    }

  return true;
}

static bool seal_again(FAR struct seal_s *t)
{
  switch (t->step)
    {
      case 0:
        seal_set(t, 0, "seal", t->value);
        break;

      case 1:
        if (t->ticks < 5)
          {
            return false;
          }

        assert_true(seal_ok(t, 0));
        break;
    }

  return true;
}

/* Settings started again after a stop that told no waiting caller OK: the
 * secret set again is answered long before a write would begin
 */

static void seal_restart(FAR struct seal_s *t, FAR const char *value)
{
  int i;

  for (i = 0; i < SEAL_CALLS; i++)
    {
      assert_true(t->calls[i].answers == 0 ||
                  t->calls[i].status == PNUT_STATUS_UNAVAILABLE);
      t->calls[i].answers = 0;
    }

  t->step       = 0;
  t->ticks      = 0;
  t->registered = false;
  t->value      = value;
  t->delay      = 60000;
  seal_run(t, seal_again, 1);
  t->step       = 0;
  t->ticks      = 0;
  t->registered = false;
  t->calls[0].answers = 0;
}

static void test_settings_seal_stops(void **state)
{
  FAR struct seal_s *t = seal_new("stops", 60000);

  seal_run(t, seal_stops, 1);
  seal_restart(t, "wax and ring");

  t->delay = 20;
  seal_run(t, seal_stops_held, 2);
  seal_restart(t, "newer wax");
  seal_free(t);
}

/* A schema again: "seal" with its longest value, none without it, and
 * "pin", and perhaps a second one that seals; or another owner's
 */

static void seal_schema(FAR struct seal_s *t, uint32_t max, bool second)
{
  page(&t->reg, true, true);
  if (max > 0)
    {
      declare_secret(&t->reg, "seal", max);
      t->reg.settings[0].keep_on_reset = true;
    }

  if (second)
    {
      declare_secret(&t->reg, "ring", 64);
      t->reg.settings[t->reg.settings_count - 1].keep_on_reset = true;
    }

  declare_secret(&t->reg, "pin", 8);
  t->registered = false;
  assert_int_equal(pnut_settings_register_schema(&t->client, &t->reg, 0,
                                                 seal_registered, t), 0);
}

static void seal_other_owner(FAR struct seal_s *t)
{
  page(&t->reg, true, true);
  strcpy(t->reg.owner, "test.other");
  declare_int(&t->reg, "volume", 0, 10, 5);
  t->registered = false;
  assert_int_equal(pnut_settings_register_schema(&t->client, &t->reg, 0,
                                                 seal_registered, t), 0);
}

static void seal_other_set(FAR struct seal_s *t, int call, int64_t volume)
{
  pnut_settings_set_request_t req;

  memset(&req, 0, sizeof(req));
  strcpy(req.owner, "test.other");
  strcpy(req.key, "volume");
  req.has_value = true;
  req.value     = val_int(volume);
  assert_int_equal(pnut_settings_set(&t->client, &req, 0, seal_replied,
                                     &t->calls[call]), 0);
}

static int seal_waits(FAR struct seal_s *t)
{
  FAR struct settings_wait_s *wait;
  int n = 0;

  for (wait = t->settings.waits; wait != NULL; wait = wait->next)
    {
      n++;
    }

  return n;
}

/* A secret that is on flash is answered at once, whatever else of its owner
 * is not: another secret not written yet, one in the write under way, and
 * one whose write failed
 */

static bool seal_beside(FAR struct seal_s *t)
{
  switch (t->step)
    {
      case 0:
        seal_set(t, 0, "seal", "wax and ring");
        break;

      case 1:
        if (!seal_ok(t, 0))
          {
            return false;
          }

        t->settings.config.delay = 60000;
        seal_set(t, 1, "pin", "1");
        seal_set(t, 2, "seal", "wax and ring");
        break;

      case 2:
        if (t->ticks < 5)
          {
            return false;
          }

        assert_true(seal_ok(t, 2));
        assert_null(memmem(t->calls[2].file, t->calls[2].len, "pin", 3));

        t->settings.config.delay = 20;
        assert_int_equal(mkdir(t->blocked, 0700), 0);
        seal_hold(t);
        seal_set(t, 3, "pin", "2");
        break;

      case 3:
        if (!t->settings.writing)
          {
            return false;
          }

        seal_set(t, 4, "seal", "wax and ring");
        break;

      case 4:
        if (t->ticks < 5)
          {
            return false;
          }

        assert_true(seal_ok(t, 4));
        t->settings.config.delay = 60000;
        sem_post(&t->gate);
        break;

      case 5:
        if (t->settings.writing)
          {
            return false;
          }

        seal_set(t, 5, "seal", "wax and ring");
        break;

      case 6:
        if (t->ticks < 5)
          {
            return false;
          }

        assert_true(seal_ok(t, 5));
        assert_null(memmem(t->calls[5].file, t->calls[5].len, "pin", 3));
        assert_int_equal(rmdir(t->blocked), 0);
        break;
    }

  return true;
}

static void test_settings_seal_beside(void **state)
{
  FAR struct seal_s *t = seal_new("beside", 20);

  seal_run(t, seal_beside, 6);
  seal_free(t);
}

/* The schema registered again: a secret still waits for its write, and is
 * answered at once when it is there; one that the schema drops, or that is
 * longer than it now allows, is told so before the next write
 */

static bool seal_schemas(FAR struct seal_s *t)
{
  switch (t->step)
    {
      case 0:
        seal_set(t, 0, "seal", "wax and ring");
        seal_schema(t, 64, false);
        break;

      case 1:
        if (!seal_ok(t, 0))
          {
            return false;
          }

        t->settings.config.delay = 60000;
        seal_schema(t, 64, false);
        seal_set(t, 1, "pin", "1");
        seal_set(t, 2, "seal", "wax and ring");
        break;

      case 2:
        if (t->ticks < 5)
          {
            return false;
          }

        assert_true(seal_ok(t, 2));
        seal_set(t, 3, "seal", "new wax");
        seal_schema(t, 4, false);
        break;

      case 3:
        if (t->ticks < 5)
          {
            return false;
          }

        assert_true(seal_refused(t, 3));
        seal_set(t, 4, "seal", "wax");
        seal_schema(t, 4, false);
        break;

      case 4:
        if (t->ticks < 5)
          {
            return false;
          }

        assert_int_equal(t->calls[4].answers, 0);
        seal_schema(t, 0, false);
        break;

      case 5:
        if (t->ticks < 5)
          {
            return false;
          }

        assert_true(seal_refused(t, 4));
        assert_null(t->settings.waits);
        break;
    }

  return true;
}

static void test_settings_seal_schemas(void **state)
{
  FAR struct seal_s *t = seal_new("schemas", 20);

  seal_run(t, seal_schemas, 5);
  seal_free(t);
}

/* Two secrets that seal, of one owner: a new value of the one leaves the
 * other's caller waiting, and one write answers both.  While another
 * owner's file is being written, a value waits for its own: replaced then,
 * it was never on flash.
 */

static bool seal_others(FAR struct seal_s *t)
{
  switch (t->step)
    {
      case 0:
        seal_schema(t, 64, true);
        break;

      case 1:
        seal_set(t, 0, "seal", "first");
        seal_set(t, 1, "ring", "second");
        break;

      case 2:
        if (!seal_ok(t, 0) || !seal_ok(t, 1))
          {
            return false;
          }

        assert_non_null(memmem(t->calls[1].file, t->calls[1].len, "ring",
                               4));
        seal_other_owner(t);
        break;

      case 3:
        if (t->ticks < 5 || t->settings.writing)
          {
            return false;
          }

        seal_hold(t);
        seal_other_set(t, 2, 7);
        break;

      case 4:
        if (!t->settings.writing)
          {
            return false;
          }

        assert_string_equal(t->settings.owner, "test.other");
        seal_set(t, 3, "seal", "third");
        seal_set(t, 4, "seal", "fourth");
        break;

      case 5:
        if (t->ticks < 5)
          {
            return false;
          }

        assert_true(seal_refused(t, 3));
        assert_int_equal(t->calls[4].answers, 0);
        sem_post(&t->gate);
        break;

      case 6:
        if (!seal_ok(t, 4))
          {
            return false;
          }

        assert_true(t->calls[4].len != t->calls[0].len ||
                    memcmp(t->calls[4].file, t->calls[0].file,
                           t->calls[0].len) != 0);
        break;
    }

  return true;
}

/* The same, but the value waits already as the other owner's write begins */

static bool seal_turn(FAR struct seal_s *t)
{
  switch (t->step)
    {
      case 0:
        seal_other_owner(t);
        break;

      case 1:
        if (t->ticks < 5)
          {
            return false;
          }

        /* The turn past the secret's owner */

        seal_set(t, 0, "seal", "first");
        break;

      case 2:
        if (!seal_ok(t, 0) || t->settings.writing)
          {
            return false;
          }

        seal_hold(t);
        seal_other_set(t, 1, 7);
        seal_set(t, 2, "seal", "second");
        break;

      case 3:
        if (!t->settings.writing)
          {
            return false;
          }

        assert_string_equal(t->settings.owner, "test.other");
        assert_int_equal(t->calls[2].answers, 0);
        seal_set(t, 3, "seal", "third");
        break;

      case 4:
        if (t->ticks < 5)
          {
            return false;
          }

        assert_true(seal_refused(t, 2));
        assert_int_equal(t->calls[3].answers, 0);
        sem_post(&t->gate);
        break;

      case 5:
        if (!seal_ok(t, 3))
          {
            return false;
          }

        assert_int_equal(t->calls[2].answers, 1);
        break;
    }

  return true;
}

static void seal_free_other(FAR struct seal_s *t)
{
  char path[160];

  snprintf(path, sizeof(path), "%s/test.other.pb", t->dir);
  assert_int_equal(unlink(path), 0);
  seal_free(t);
}

static void test_settings_seal_others(void **state)
{
  FAR struct seal_s *t = seal_new("others", 20);

  seal_run(t, seal_others, 6);
  seal_free_other(t);
}

static void test_settings_seal_turn(void **state)
{
  FAR struct seal_s *t = seal_new("turn", 20);

  seal_run(t, seal_turn, 5);
  seal_free_other(t);
}

/* A write that never begins, the owner's file larger than the buffer or no
 * job left for the worker: an error.  The value is in no file still, nor in
 * a write: set again and then replaced, it is not told that it was written.
 */

static void seal_nothing(FAR void *arg)
{
}

static bool seal_unbegun(FAR struct seal_s *t)
{
  switch (t->step)
    {
      case 0:
        t->size          = t->settings.size;
        t->settings.size = 4;
        seal_set(t, 0, "seal", "wax and ring");
        break;

      case 1:
        if (!seal_refused(t, 0))
          {
            return false;
          }

        assert_null(t->settings.waits);
        t->settings.size = t->size;
        seal_hold(t);
        while (pnut_job_submit(t->loop, seal_nothing, NULL, NULL) == 0)
          {
          }

        seal_set(t, 1, "seal", "wax and ring");
        break;

      case 2:                     /* Refused once more, then no try soon */
        if (!seal_refused(t, 1))
          {
            return false;
          }

        t->settings.config.delay = 60000;
        seal_set(t, 2, "seal", "wax and ring");
        break;

      case 3:
        if (!seal_refused(t, 2))
          {
            return false;
          }

        assert_null(t->settings.waits);
        seal_set(t, 3, "seal", "wax and ring");
        seal_set(t, 4, "seal", "new wax");
        break;

      case 4:
        if (t->ticks < 5)
          {
            return false;
          }

        assert_true(seal_refused(t, 3));
        assert_int_equal(t->calls[4].answers, 0);
        sem_post(&t->gate);
        break;
    }

  return true;
}

static void test_settings_seal_unbegun(void **state)
{
  FAR struct seal_s *t = seal_new("unbegun", 20);

  seal_run(t, seal_unbegun, 4);
  seal_free(t);
}

/* No timer to write with when the secret was set: the same one set again
 * once there is a timer has it written, and both are answered
 */

static void seal_never(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
}

static bool seal_untimed(FAR struct seal_s *t)
{
  switch (t->step)
    {
      case 0:
        seal_set(t, 0, "seal", "wax and ring");
        while (t->ntimers < SEAL_TIMERS &&
               pnut_timer_start(t->loop, 60000, 0, seal_never, NULL,
                                &t->timers[t->ntimers]) == 0)
          {
            t->ntimers++;
          }

        assert_true(t->ntimers < SEAL_TIMERS);
        break;

      case 1:
        if (t->ticks < 5)
          {
            return false;
          }

        assert_int_equal(seal_waits(t), 1);
        assert_null(t->settings.timer);
        while (t->ntimers > 0)
          {
            pnut_timer_cancel(t->loop, t->timers[--t->ntimers]);
          }

        seal_set(t, 1, "seal", "wax and ring");
        break;

      case 2:
        if (!seal_ok(t, 0) || !seal_ok(t, 1))
          {
            return false;
          }

        break;
    }

  return true;
}

static void test_settings_seal_untimed(void **state)
{
  FAR struct seal_s *t = seal_new("untimed", 20);

  seal_run(t, seal_untimed, 2);
  seal_free(t);
}

/* A caller gone, over and over while a write is held: the next secret set
 * lets go of what the closed connection was owed, and the last caller is
 * answered
 */

static bool seal_gone(FAR struct seal_s *t)
{
  int i;

  switch (t->step)
    {
      case 0:
        seal_hold(t);
        seal_set(t, 0, "seal", "wax and ring");
        break;

      case 1:
      case 3:
      case 5:
        if (!t->settings.writing || t->ticks < 5)
          {
            return false;
          }

        assert_int_equal(seal_waits(t), 1);
        pnut_settings_disconnect(&t->client);
        t->registered = false;
        assert_int_equal(pnut_settings_connect(t->loop, SETTINGS_SERVICE,
                                               seal_state, t, &t->client),
                         0);
        break;

      case 2:
      case 4:
      case 6:                     /* Connected again */
        seal_set(t, t->step / 2, "seal", "wax and ring");
        break;

      case 7:
        if (t->ticks < 5)
          {
            return false;
          }

        assert_int_equal(seal_waits(t), 1);
        sem_post(&t->gate);
        break;

      case 8:
        if (!seal_ok(t, 3))
          {
            return false;
          }

        assert_null(t->settings.waits);
        for (i = 0; i < 3; i++)
          {
            assert_true(t->calls[i].answers == 0 ||
                        t->calls[i].status != PNUT_STATUS_OK);
          }

        break;
    }

  return true;
}

static void test_settings_seal_gone(void **state)
{
  FAR struct seal_s *t = seal_new("gone", 20);

  seal_run(t, seal_gone, 8);
  seal_free(t);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_settings_values, setup, teardown),
    cmocka_unit_test_setup_teardown(test_settings_checks, setup, teardown),
    cmocka_unit_test_setup_teardown(test_settings_secret, setup, teardown),
    cmocka_unit_test_setup_teardown(test_settings_secret_no_key, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_settings_secret_reregister, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_settings_secret_kept, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_settings_secret_full, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_settings_secret_file, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_settings_reregister, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_settings_bad_schemas, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_settings_full, setup, teardown),
    cmocka_unit_test_setup_teardown(test_settings_pages, setup, teardown),
    cmocka_unit_test(test_settings_owner_256),
    cmocka_unit_test(test_settings_owners_together),
    cmocka_unit_test(test_settings_owner_freed),
    cmocka_unit_test_setup_teardown(test_settings_public, setup, teardown),
    cmocka_unit_test_setup_teardown(test_settings_reset, setup, teardown),
    cmocka_unit_test_setup_teardown(test_settings_file, setup, teardown),
    cmocka_unit_test_setup_teardown(test_settings_choice_kept, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_settings_cut_file, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_settings_turns, setup, teardown),
    cmocka_unit_test_setup_teardown(test_settings_long_owner, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_settings_before_load, setup,
                                    teardown),
    cmocka_unit_test(test_settings_service),
    cmocka_unit_test(test_settings_access),
    cmocka_unit_test(test_settings_secrets_service),
    cmocka_unit_test(test_settings_service_starve),
    cmocka_unit_test(test_settings_service_unreadable),
    cmocka_unit_test(test_settings_service_bad_file),
    cmocka_unit_test(test_settings_service_big_file),
    cmocka_unit_test(test_settings_service_held),
    cmocka_unit_test(test_settings_seal_flash),
    cmocka_unit_test(test_settings_seal_under_way),
    cmocka_unit_test(test_settings_seal_fails),
    cmocka_unit_test(test_settings_seal_held),
    cmocka_unit_test(test_settings_seal_stops),
    cmocka_unit_test(test_settings_seal_beside),
    cmocka_unit_test(test_settings_seal_schemas),
    cmocka_unit_test(test_settings_seal_others),
    cmocka_unit_test(test_settings_seal_turn),
    cmocka_unit_test(test_settings_seal_unbegun),
    cmocka_unit_test(test_settings_seal_untimed),
    cmocka_unit_test(test_settings_seal_gone),
  };

  return cmocka_run_group_tests_name("settings", tests, NULL, NULL);
}
