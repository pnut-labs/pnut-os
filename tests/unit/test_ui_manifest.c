/****************************************************************************
 * pnut-os/tests/unit/test_ui_manifest.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cmocka.h>

#include <pb_encode.h>

#include "manifest.h"
#include "pnut/manifest.pb.h"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[] = "/tmp/pnut-manifest-XXXXXX";

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void write_file(FAR const char *id, FAR const void *data, size_t len)
{
  char path[160];
  FILE *f;

  snprintf(path, sizeof(path), "%s/%s.manifest", g_dir, id);
  f = fopen(path, "wb");
  assert_non_null(f);
  assert_int_equal(fwrite(data, 1, len, f), len);
  fclose(f);
}

static void write_manifest(FAR const char *id,
                           FAR const pnut_app_manifest_t *m)
{
  uint8_t buf[1024];
  pb_ostream_t out = pb_ostream_from_buffer(buf, sizeof(buf));

  assert_true(pb_encode(&out, PNUT_APP_MANIFEST_FIELDS, m));
  write_file(id, buf, out.bytes_written);
}

static int setup(void **state)
{
  strcpy(g_dir, "/tmp/pnut-manifest-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  return 0;
}

static int teardown(void **state)
{
  char cmd[64];

  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
  assert_int_equal(system(cmd), 0);
  return 0;
}

/****************************************************************************
 * Name: test_manifest_load
 *
 * Description:
 *   A manifest's icon, name and templates; a template it does not list is
 *   not allowed, nor one the catalogue does not have.
 ****************************************************************************/

static void test_manifest_load(void **state)
{
  pnut_app_manifest_t m;
  struct manifest_s got;

  memset(&m, 0, sizeof(m));
  strcpy(m.icon, "notes");
  strcpy(m.name, "Notes");
  m.templates_count = 2;
  m.templates[0] = PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST;
  m.templates[1] = PNUT_UI_TEMPLATE_UI_TEMPLATE_BUSY;
  write_manifest("org.example.notes", &m);

  assert_int_equal(manifest_load(g_dir, "org.example.notes", &got), 0);
  assert_string_equal(got.icon, "notes");
  assert_string_equal(got.name, "Notes");
  assert_true(manifest_allows(&got, PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST));
  assert_true(manifest_allows(&got, PNUT_UI_TEMPLATE_UI_TEMPLATE_BUSY));
  assert_false(manifest_allows(&got, PNUT_UI_TEMPLATE_UI_TEMPLATE_DETAIL));
  assert_false(manifest_allows(&got, PNUT_UI_TEMPLATE_UI_TEMPLATE_NONE));
  assert_false(manifest_allows(&got, 31));
  assert_false(manifest_allows(&got, -1));

  /* The developer's shell: every template the catalogue has */

  manifest_any(&got);
  assert_true(manifest_allows(&got, PNUT_UI_TEMPLATE_UI_TEMPLATE_DETAIL));
  assert_true(manifest_allows(&got, PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM));
  assert_false(manifest_allows(&got, PNUT_UI_TEMPLATE_UI_TEMPLATE_NONE));
  assert_false(manifest_allows(&got, 31));
}

/****************************************************************************
 * Name: test_manifest_channel
 *
 * Description:
 *   A channel's name and description, for Notifications' sheet and
 *   settings; -ENOENT for one the manifest does not declare, or no
 *   manifest.
 ****************************************************************************/

static void test_manifest_channel(void **state)
{
  static pnut_app_manifest_t m;
  char name[49];
  char desc[65];

  memset(&m, 0, sizeof(m));
  strcpy(m.icon, "messages");
  strcpy(m.name, "Messages");
  m.channels_count = 2;
  strcpy(m.channels[0].id, "new");
  strcpy(m.channels[0].name, "New messages");
  strcpy(m.channels[0].description, "All conversations");
  strcpy(m.channels[1].id, "failed");
  strcpy(m.channels[1].name, "Couldn't send");
  write_manifest("org.example.chat", &m);

  assert_int_equal(manifest_channel(g_dir, "org.example.chat", "new", name,
                                    sizeof(name), desc, sizeof(desc)), 0);
  assert_string_equal(name, "New messages");
  assert_string_equal(desc, "All conversations");
  assert_int_equal(manifest_channel(g_dir, "org.example.chat", "failed",
                                    name, sizeof(name), desc, sizeof(desc)),
                   0);
  assert_string_equal(name, "Couldn't send");
  assert_string_equal(desc, "");
  assert_int_equal(manifest_channel(g_dir, "org.example.chat", "other",
                                    name, sizeof(name), desc, sizeof(desc)),
                   -ENOENT);
  assert_int_equal(manifest_channel(g_dir, "org.example.none", "new", name,
                                    sizeof(name), desc, sizeof(desc)),
                   -ENOENT);
}

/****************************************************************************
 * Name: test_manifest_bad
 *
 * Description:
 *   No manifest; one that does not decode; one over MANIFEST_SIZE_MAX; an
 *   id that is
 *   not one is never looked for.
 ****************************************************************************/

static void test_manifest_bad(void **state)
{
  static const uint8_t garbage[] =
    {
      0xff, 0xff, 0xff, 0xff, 0x0f
    };

  static uint8_t big[MANIFEST_SIZE_MAX + 1];
  pnut_app_manifest_t m;
  pb_ostream_t out;
  struct manifest_s got;
  size_t pad;

  assert_int_equal(manifest_load(g_dir, "org.example.none", &got), -ENOENT);

  write_file("org.example.garbage", garbage, sizeof(garbage));
  assert_int_equal(manifest_load(g_dir, "org.example.garbage", &got),
                   -EINVAL);

  /* One byte over: a good manifest, then a field it does not know (tag
   * 15, bytes), which a decoder skips; only the size refuses it
   */

  memset(&m, 0, sizeof(m));
  strcpy(m.icon, "notes");
  m.templates_count = 1;
  m.templates[0] = PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST;
  out = pb_ostream_from_buffer(big, sizeof(big));
  assert_true(pb_encode(&out, PNUT_APP_MANIFEST_FIELDS, &m));
  pad = sizeof(big) - out.bytes_written - 3;
  big[out.bytes_written]     = (15 << 3) | 2;
  big[out.bytes_written + 1] = 0x80 | (pad & 0x7f);
  big[out.bytes_written + 2] = pad >> 7;
  memset(big + out.bytes_written + 3, 'x', pad);
  write_file("org.example.big", big, sizeof(big));
  assert_int_equal(manifest_load(g_dir, "org.example.big", &got), -EINVAL);

  big[out.bytes_written + 1] = 0x80 | ((pad - 1) & 0x7f);
  big[out.bytes_written + 2] = (pad - 1) >> 7;
  write_file("org.example.big", big, sizeof(big) - 1);
  assert_int_equal(manifest_load(g_dir, "org.example.big", &got), 0);
  assert_string_equal(got.icon, "notes");

  write_file("x", garbage, sizeof(garbage));
  assert_int_equal(manifest_load(g_dir, "../x", &got), -EINVAL);
}

/****************************************************************************
 * Name: test_manifest_network
 *
 * Description:
 *   The Internet's reason and hosts, location's reasons and the scheduled
 *   runs, decoded as written; a manifest with every field at its largest
 *   is read whole.
 ****************************************************************************/

static void fill(FAR char *field, size_t size, char c)
{
  memset(field, c, size - 1);
  field[size - 1] = '\0';
}

static void test_manifest_network(void **state)
{
  static pnut_app_manifest_t m;
  static pnut_app_manifest_t in;
  static uint8_t buf[PNUT_APP_MANIFEST_SIZE];
  pb_ostream_t out;
  int i;

  memset(&m, 0, sizeof(m));
  strcpy(m.icon, "netradio");
  strcpy(m.name, "Forecast");
  m.has_internet = true;
  m.internet.reasons_count = 2;
  strcpy(m.internet.reasons[0], "fetching the forecast");
  strcpy(m.internet.reasons[1], "finding a place by name");
  m.internet.hosts_count = 2;
  strcpy(m.internet.hosts[0], "api.example.com");
  strcpy(m.internet.hosts[1], "example.org");
  m.has_location = true;
  m.location.approximate_count = 1;
  strcpy(m.location.approximate[0], "the forecast where you are");
  m.has_notifications = true;
  m.notifications.reasons_count = 1;
  strcpy(m.notifications.reasons[0], "storm warnings");
  m.has_schedule = true;
  m.schedule.every = 180;
  m.schedule.needs_link = true;
  strcpy(m.schedule.reason, "Keeps the forecast fresh");
  write_manifest("org.example.forecast", &m);

  assert_int_equal(manifest_decode(g_dir, "org.example.forecast", &in), 0);
  assert_true(in.has_internet);
  assert_int_equal(in.internet.reasons_count, 2);
  assert_string_equal(in.internet.reasons[0], "fetching the forecast");
  assert_string_equal(in.internet.reasons[1], "finding a place by name");
  assert_int_equal(in.internet.hosts_count, 2);
  assert_string_equal(in.internet.hosts[0], "api.example.com");
  assert_string_equal(in.internet.hosts[1], "example.org");
  assert_true(in.has_location);
  assert_int_equal(in.location.approximate_count, 1);
  assert_string_equal(in.location.approximate[0],
                      "the forecast where you are");
  assert_true(in.has_notifications);
  assert_string_equal(in.notifications.reasons[0], "storm warnings");
  assert_int_equal(in.location.precise_count, 0);
  assert_true(in.has_schedule);
  assert_int_equal(in.schedule.every, 180);
  assert_true(in.schedule.needs_link);
  assert_string_equal(in.schedule.reason, "Keeps the forecast fresh");

  /* None asked: none there */

  memset(&m, 0, sizeof(m));
  strcpy(m.icon, "notes");
  write_manifest("org.example.quiet", &m);
  assert_int_equal(manifest_decode(g_dir, "org.example.quiet", &in), 0);
  assert_false(in.has_internet);
  assert_false(in.has_location);
  assert_false(in.has_schedule);

  /* Every field at its largest */

  memset(&m, 0, sizeof(m));
  fill(m.icon, sizeof(m.icon), 'i');
  fill(m.name, sizeof(m.name), 'n');
  m.templates_count = 32;
  for (i = 0; i < 32; i++)
    {
      m.templates[i] = PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST;
    }

  m.channels_count = 8;
  for (i = 0; i < 8; i++)
    {
      fill(m.channels[i].id, sizeof(m.channels[i].id), 'c');
      fill(m.channels[i].name, sizeof(m.channels[i].name), 'c');
      fill(m.channels[i].description, sizeof(m.channels[i].description),
           'c');
      m.channels[i].level =
        PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_URGENT;
    }

  m.has_internet = true;
  m.internet.reasons_count = 3;
  m.internet.hosts_count = 8;
  for (i = 0; i < 8; i++)
    {
      fill(m.internet.hosts[i], sizeof(m.internet.hosts[i]), 'h');
    }

  m.has_location = true;
  m.location.approximate_count = 3;
  m.location.precise_count = 3;
  m.has_notifications = true;
  m.notifications.reasons_count = 3;
  for (i = 0; i < 3; i++)
    {
      fill(m.internet.reasons[i], sizeof(m.internet.reasons[i]), 'r');
      fill(m.location.approximate[i], sizeof(m.location.approximate[i]),
           'a');
      fill(m.location.precise[i], sizeof(m.location.precise[i]), 'p');
      fill(m.notifications.reasons[i], sizeof(m.notifications.reasons[i]),
           'n');
    }

  m.has_schedule = true;
  m.schedule.every = UINT32_MAX;
  m.schedule.needs_link = true;
  fill(m.schedule.reason, sizeof(m.schedule.reason), 's');

  out = pb_ostream_from_buffer(buf, sizeof(buf));
  assert_true(pb_encode(&out, PNUT_APP_MANIFEST_FIELDS, &m));
  assert_true(out.bytes_written <= MANIFEST_SIZE_MAX);
  write_file("org.example.largest", buf, out.bytes_written);
  assert_int_equal(manifest_decode(g_dir, "org.example.largest", &in), 0);
  assert_int_equal(in.internet.hosts_count, 8);
  assert_string_equal(in.internet.hosts[7], m.internet.hosts[7]);
  assert_string_equal(in.schedule.reason, m.schedule.reason);
}

/****************************************************************************
 * Name: test_manifest_good_id
 ****************************************************************************/

static void test_manifest_good_id(void **state)
{
  char id[65];

  assert_true(manifest_good_id("org.pnut.messages"));
  assert_true(manifest_good_id("org.example.a-b_c.d9"));

  memset(id, 'a', sizeof(id));
  memcpy(id, "org.", 4);
  id[63] = '\0';
  assert_true(manifest_good_id(id));
  id[63] = 'a';
  id[64] = '\0';
  assert_false(manifest_good_id(id));

  assert_false(manifest_good_id(""));
  assert_false(manifest_good_id("a"));
  assert_false(manifest_good_id("Org.x"));
  assert_false(manifest_good_id(".a.b"));
  assert_false(manifest_good_id("a.b."));
  assert_false(manifest_good_id("a..b"));
  assert_false(manifest_good_id("a/b.c"));
  assert_false(manifest_good_id("a b.c"));
}

/****************************************************************************
 * Name: test_manifest_good_host
 *
 * Description:
 *   A host as tools/app-manifest takes one, up to the 63 bytes the message
 *   has; nothing that would be a line, a name or an answer of its own in
 *   the permissions' file, or on the sheet.
 ****************************************************************************/

static void test_manifest_good_host(void **state)
{
  static FAR const char * const bad[] =
  {
    "", ".", "a", "localhost", "any", ".a.b", "a.b.", "a..b", "-a.com",
    "a-.com", "a.-com", "a.com-", "192.0.2.1", "a.1", "Api.example.com",
    "a_b.example.com", "a.example.com:80", "http://a.example.com",
    "a.example.com,any", "a.example.com,", ",a.example.com",
    "a.example.com b.example.org", " a.example.com", "a.example.com ",
    "a.example.com\norg.example.other yy any", "a.example.com\n",
    "a\x01.example.com", "\xc3\xa0.example.com"
  };

  char host[65];
  size_t i;

  assert_true(manifest_good_host("example.com"));
  assert_true(manifest_good_host("api.eu-west-1.example.com"));
  assert_true(manifest_good_host("9.4a.example.c0"));
  memset(host, 'a', sizeof(host));
  strcpy(&host[59], ".com");
  assert_true(manifest_good_host(host));
  for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
    {
      if (manifest_good_host(bad[i]))
        {
          fail_msg("taken for a host: %s", bad[i]);
        }
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_manifest_load, setup, teardown),
    cmocka_unit_test_setup_teardown(test_manifest_bad, setup, teardown),
    cmocka_unit_test_setup_teardown(test_manifest_channel, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_manifest_network, setup,
                                    teardown),
    cmocka_unit_test(test_manifest_good_id),
    cmocka_unit_test(test_manifest_good_host),
  };

  return cmocka_run_group_tests_name("ui_manifest", tests, NULL, NULL);
}
