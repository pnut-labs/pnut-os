/****************************************************************************
 * pnut-os/tests/unit/test_mesh_radio.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* What the mesh layer knows of the LoRa radio (mesh_radio.c), against a
 * Settings and a topic radio of the test's: the owner's choice read, and
 * read again; what the topic says, and what is made of a Radio that has not
 * read its settings yet; and that whoever listens is told of a change, and
 * of nothing else.
 *
 * The loop runs only while the test waits for it (mesh_turns.h).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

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

#include <pnut/log.h>
#include <pnut/module.h>
#include <pnut/msg.h>

#include "mesh_radio.h"
#include "mesh_turns.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MC     "org.pnut.mesh.mc"
#define RETRY  50

#define UNTIL(b, so)  TURNS_UNTIL(&(b)->turns, so, "")

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct bench_s
{
  struct turns_s turns;
  char dir[64];
  struct pnut_module_s module;
  struct mesh_radio_s radio;
  int changes;                    /* Told by it */
  bool stops;                     /* ... and it is stopped from inside */

  struct pnut_settings_server_s settings;
  bool serving;
  FAR struct pnut_publisher_s *change;
  uint32_t version;
  FAR const char *choice;         /* NULL: Radio has told Settings nothing */
  FAR const char *region;
  bool number;                    /* The choice is no text */
  bool holds;                     /* The answer waits for answer() */
  struct pnut_request_s held;
  bool holding;
  int gets;
  FAR struct pnut_publisher_s *topic;
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void bench_changed(FAR void *arg)
{
  FAR struct bench_s *b = arg;

  b->changes++;
  if (b->stops)
    {
      mesh_radio_stop(&b->radio);
    }
}

static void get_answer(FAR struct bench_s *b,
                       FAR const struct pnut_request_s *req, bool region)
{
  pnut_setting_value_t out;

  if (b->choice == NULL)
    {
      pnut_settings_fail(&b->settings, req, PNUT_STATUS_NOTFOUND,
                         PNUT_SETTINGS_ERROR_CODE_UNKNOWN_OWNER, "nobody's");
      return;
    }

  memset(&out, 0, sizeof(out));
  if (b->number)
    {
      out.which_value   = PNUT_SETTING_VALUE_INTEGER_TAG;
      out.value.integer = 1;
    }
  else
    {
      out.which_value = PNUT_SETTING_VALUE_TEXT_TAG;
      strcpy(out.value.text, region ? b->region : b->choice);
    }

  pnut_settings_get_reply(&b->settings, req, PNUT_STATUS_OK, &out);
}

static void set_get(FAR struct pnut_settings_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_settings_get_request_t *in, FAR void *arg)
{
  FAR struct bench_s *b = arg;
  bool region = strcmp(in->key, "region") == 0;

  assert_string_equal(in->owner, "radio");
  assert_true(region || strcmp(in->key, "lora.app") == 0);
  assert_false(b->holding);       /* One at a time */
  b->gets++;
  if (b->holds)
    {
      b->held    = *req;
      b->holding = true;
      return;
    }

  get_answer(b, req, region);
}

static const struct pnut_settings_handlers_s g_settings =
{
  .get = set_get
};

static void settings(FAR struct bench_s *b, bool serve)
{
  if (serve)
    {
      assert_int_equal(pnut_settings_serve(b->turns.loop, "settings", 2,
                                           &g_settings, b, &b->settings), 0);
    }
  else
    {
      pnut_settings_close(&b->settings);
      b->holding = false;
    }

  b->serving = serve;
}

static void changed(FAR struct bench_s *b, FAR const char *owner,
                    FAR const char *key)
{
  pnut_settings_change_t msg;

  memset(&msg, 0, sizeof(msg));
  strcpy(msg.owner, owner);
  strcpy(msg.key, key);
  msg.version = ++b->version;
  assert_int_equal(pnut_settings_change_publish(b->change, &msg), 0);
}

static void says(FAR struct bench_s *b, int radios, FAR const char *region,
                 bool airplane, FAR const char *holder)
{
  pnut_radio_info_t msg;

  memset(&msg, 0, sizeof(msg));
  msg.radios_count = radios;
  if (radios > 0)
    {
      msg.radios[radios - 1].open = true;
      strcpy(msg.radios[radios - 1].program, holder);
    }

  strcpy(msg.region, region);
  msg.airplane = airplane;
  assert_int_equal(pnut_radio_info_publish(b->topic, &msg), 0);
}

static void pass(FAR struct bench_s *b, uint32_t ms)
{
  turns_pass(&b->turns, ms);
}

/* So many changes were told since the last look, and no more come */

static void told(FAR struct bench_s *b, int changes)
{
  UNTIL(b, b->changes >= changes);
  pass(b, 30);
  assert_int_equal(b->changes, changes);
  b->changes = 0;
}

static int setup(void **state)
{
  FAR struct bench_s *b = calloc(1, sizeof(*b));
  struct mesh_radio_config_s config;
  static int n;

  assert_non_null(b);
  *state = b;
  snprintf(b->dir, sizeof(b->dir), "/tmp/pnut-lora-%d-%d", (int)getpid(),
           n++);
  turns_clean(b->dir);
  assert_int_equal(mkdir(b->dir, 0700), 0);
  turns_open(&b->turns, b->dir);
  b->choice  = MC;
  b->region  = "EU868";
  b->version = 7;
  assert_int_equal(pnut_settings_change_advertise(b->turns.loop, &b->change),
                   0);
  assert_int_equal(pnut_radio_info_advertise(b->turns.loop, &b->topic), 0);

  b->module.name  = "mesh";
  b->module.loop  = b->turns.loop;
  b->module.level = PNUT_LOG_WARNING;
  memset(&config, 0, sizeof(config));
  config.settings = "settings";
  config.changed  = bench_changed;
  config.arg      = b;
  config.retry    = RETRY;
  assert_int_equal(mesh_radio_start(&b->radio, &b->module, &config), 0);
  return 0;
}

static int teardown(void **state)
{
  FAR struct bench_s *b = *state;

  mesh_radio_stop(&b->radio);
  mesh_radio_stop(&b->radio);
  if (b->serving)
    {
      settings(b, false);
    }

  pnut_topic_unadvertise(b->change);
  pnut_topic_unadvertise(b->topic);
  turns_close(&b->turns);
  turns_clean(b->dir);
  free(b);
  return 0;
}

/****************************************************************************
 * Name: test_radio_choice
 *
 * Description:
 *   The owner's choice: read once Settings is there, and again whenever one
 *   of Radio's settings changed, or a change was missed, or Settings is
 *   back; not for anybody else's.  What it said stays while it is away.
 *
 ****************************************************************************/

static void test_radio_choice(void **state)
{
  FAR struct bench_s *b = *state;

  pass(b, 30);
  assert_false(b->radio.chosen);
  settings(b, true);
  UNTIL(b, b->gets == 2);
  told(b, 1);
  assert_true(b->radio.chosen);
  assert_string_equal(b->radio.choice, MC);

  changed(b, "radio", "lora.app");
  UNTIL(b, b->gets == 3);
  told(b, 0);
  b->choice = "off";
  changed(b, "radio", "lora.antenna");
  changed(b, "ui", "lora.app");
  pass(b, 50);
  assert_int_equal(b->gets, 3);
  changed(b, "radio", "lora.app");
  told(b, 1);
  assert_string_equal(b->radio.choice, "off");
  assert_int_equal(b->gets, 4);

  b->choice = MC;
  changed(b, "radio", "");
  told(b, 1);
  assert_string_equal(b->radio.choice, MC);
  assert_int_equal(b->gets, 6);

  b->choice = "off";
  b->version++;
  changed(b, "ui", "theme");
  told(b, 1);
  assert_int_equal(b->gets, 8);

  settings(b, false);
  pass(b, 100);
  assert_true(b->radio.chosen);
  assert_int_equal(b->changes, 0);
  b->choice = MC;
  settings(b, true);
  told(b, 1);
  assert_string_equal(b->radio.choice, MC);
}

/****************************************************************************
 * Name: test_radio_unread
 *
 * Description:
 *   No answer, an error, or a value that is no name: not known, and asked
 *   again after a while, longer each time; at once when a change is told.  A
 *   change while it is being read has it read once more.
 *
 ****************************************************************************/

static void test_radio_unread(void **state)
{
  FAR struct bench_s *b = *state;
  uint64_t began;
  int gets;

  b->choice = NULL;
  settings(b, true);
  UNTIL(b, b->radio.wait == 16 * RETRY);
  assert_false(b->radio.chosen);
  assert_int_equal(b->changes, 0);
  gets = b->gets;
  assert_in_range(gets, 4, 7);
  pass(b, 50);
  assert_int_equal(b->gets, gets);
  b->choice = MC;
  b->number = true;
  changed(b, "radio", "");
  began = turns_now();
  UNTIL(b, b->gets > gets);
  assert_true(turns_now() - began < 5 * RETRY);
  pass(b, 20);
  assert_false(b->radio.chosen);
  assert_int_equal(b->radio.wait, 2 * RETRY);
  b->number = false;
  UNTIL(b, b->radio.chosen);

  /* Changed as the answer is on its way */

  pass(b, 200);
  b->changes = 0;
  b->holds   = true;
  gets       = b->gets;
  changed(b, "radio", "lora.app");
  UNTIL(b, b->holding);
  changed(b, "radio", "region");
  changed(b, "radio", "lora.app");
  pass(b, 30);
  assert_int_equal(b->gets, gets + 1);
  b->choice = "off";
  get_answer(b, &b->held, false);
  b->choice  = "org.example.radio";
  b->holding = false;
  b->holds   = false;
  told(b, 2);
  assert_string_equal(b->radio.choice, "org.example.radio");
  assert_int_equal(b->gets, gets + 3);
}

/****************************************************************************
 * Name: test_radio_says
 *
 * Description:
 *   The topic: a radio or none, airplane mode, who has the radio, a shell's
 *   command being nobody.
 *
 ****************************************************************************/

static void test_radio_says(void **state)
{
  FAR struct bench_s *b = *state;
  pnut_radio_info_t msg;

  settings(b, true);
  UNTIL(b, b->gets == 2);
  told(b, 1);
  says(b, 0, "", false, "");
  pass(b, 30);
  assert_false(b->radio.there);
  assert_false(b->radio.known);
  told(b, 0);

  says(b, 1, "EU868", false, "");
  told(b, 1);
  assert_true(b->radio.there && b->radio.known && b->radio.region);
  assert_string_equal(b->radio.holder, "");
  says(b, 1, "EU868", false, "");
  told(b, 0);
  says(b, 1, "EU868", false, MC);
  told(b, 1);
  assert_string_equal(b->radio.holder, MC);
  says(b, 1, "EU868", true, MC);
  told(b, 1);
  assert_true(b->radio.airplane);
  memset(&msg, 0, sizeof(msg));
  msg.radios_count = 1;
  msg.airplane     = true;
  strcpy(msg.radios[0].program, MC);
  strcpy(msg.region, "EU868");
  assert_int_equal(pnut_radio_info_publish(b->topic, &msg), 0);
  told(b, 1);
  assert_string_equal(b->radio.holder, "");
  says(b, 2, "EU868", true, "org.example.radio");
  told(b, 1);
  assert_string_equal(b->radio.holder, "org.example.radio");

  /* Radio starts again: the last word stays, but for who has it */

  says(b, 0, "", false, "");
  told(b, 1);
  assert_string_equal(b->radio.holder, "");
  assert_true(b->radio.there && b->radio.known && b->radio.region);
  assert_true(b->radio.airplane);
}

/****************************************************************************
 * Name: test_radio_region
 *
 * Description:
 *   No region: only once the topic and the setting both say so, whichever
 *   comes first.  Until then it is not known, or what it was.
 *
 ****************************************************************************/

static void test_radio_region(void **state)
{
  FAR struct bench_s *b = *state;

  says(b, 1, "", false, "");
  told(b, 1);
  assert_true(b->radio.there);
  assert_false(b->radio.known);
  settings(b, true);
  UNTIL(b, b->gets == 2);
  told(b, 1);
  assert_false(b->radio.known);

  /* Radio read its settings */

  says(b, 1, "EU868", false, "");
  told(b, 1);
  assert_true(b->radio.known && b->radio.region);

  /* It starts again */

  says(b, 1, "", false, "");
  told(b, 0);
  assert_true(b->radio.known && b->radio.region);

  /* The owner takes the region back: the setting first, then the topic */

  says(b, 1, "EU868", false, "");
  b->region = "unset";
  changed(b, "radio", "region");
  UNTIL(b, b->gets == 3);
  told(b, 0);
  assert_true(b->radio.region);
  says(b, 1, "", false, "");
  told(b, 1);
  assert_true(b->radio.known);
  assert_false(b->radio.region);
  says(b, 1, "", false, "");
  told(b, 0);
  says(b, 1, "EU868", false, "");
  told(b, 1);
  assert_true(b->radio.region);

  /* The topic first */

  b->region = "EU868";
  changed(b, "radio", "region");
  UNTIL(b, b->gets == 4);
  pass(b, 30);
  says(b, 1, "", false, "");
  told(b, 0);
  b->region = "";
  changed(b, "radio", "region");
  told(b, 1);
  assert_false(b->radio.region);
}

/****************************************************************************
 * Name: test_radio_none
 *
 * Description:
 *   No region from the first on, as on a phone whose owner confirmed none.
 *
 ****************************************************************************/

static void test_radio_none(void **state)
{
  FAR struct bench_s *b = *state;

  b->region = "unset";
  settings(b, true);
  UNTIL(b, b->gets == 2);
  told(b, 1);
  assert_false(b->radio.known);
  says(b, 1, "", false, "");
  told(b, 1);
  assert_true(b->radio.known);
  assert_false(b->radio.region);
}

/****************************************************************************
 * Name: test_radio_stops
 *
 * Description:
 *   Stopped as it tells of a change.
 *
 ****************************************************************************/

static void test_radio_stops(void **state)
{
  FAR struct bench_s *b = *state;

  b->stops = true;
  settings(b, true);
  UNTIL(b, b->changes == 1);
  says(b, 1, "EU868", false, "");
  changed(b, "radio", "");
  told(b, 1);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

#define LORA_TEST(name) cmocka_unit_test_setup_teardown(name, setup, teardown)

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    LORA_TEST(test_radio_choice),
    LORA_TEST(test_radio_unread),
    LORA_TEST(test_radio_says),
    LORA_TEST(test_radio_region),
    LORA_TEST(test_radio_none),
    LORA_TEST(test_radio_stops),
  };

  return cmocka_run_group_tests_name("mesh_radio", tests, NULL, NULL);
}
