/****************************************************************************
 * pnut-os/tests/unit/test_netradio_store.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Radio app's files: its favourites and the station it last asked
 * for, written and read back, the lines that do not hold left out, the
 * file written beside the old found when the old is gone.  Every station
 * is made up.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cmocka.h>

#include "netradio_store.h"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[] = "/tmp/pnut-netradio-store-XXXXXX";
static char g_path[96];
static struct netradio_station_s g_list[NETRADIO_FAVOURITES + 2];
static struct netradio_station_s g_got[NETRADIO_FAVOURITES + 2];

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void station(FAR struct netradio_station_s *st, int i)
{
  memset(st, 0, sizeof(*st));
  snprintf(st->uuid, sizeof(st->uuid), "0a1b2c3d-%04d", i);
  snprintf(st->name, sizeof(st->name), "Kiwi FM %d", i);
  snprintf(st->url, sizeof(st->url), "http://kiwi%d.example:8000/live", i);
  snprintf(st->tags, sizeof(st->tags), "jazz,lounge");
  strcpy(st->country, "ZZ");
  st->bitrate = 64 + i;
}

static void write_file(FAR const char *path, FAR const char *text)
{
  FAR FILE *f = fopen(path, "w");

  assert_non_null(f);
  fputs(text, f);
  fclose(f);
}

static int setup(void **state)
{
  strcpy(g_dir, "/tmp/pnut-netradio-store-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  snprintf(g_path, sizeof(g_path), "%s/data/favourites", g_dir);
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
 * Name: test_store_round
 *
 * Description:
 *   Stations written, their folders made, and read back the same: a name
 *   in Cyrillic as it came, a station of no bitrate, tags or country.
 ****************************************************************************/

static void test_store_round(void **state)
{
  int i;

  assert_int_equal(netradio_store_read(g_path, g_got, 10), -ENOENT);

  for (i = 0; i < 3; i++)
    {
      station(&g_list[i], i);
    }

  strcpy(g_list[1].name, "\xd0\xa0\xd0\xb0\xd0\xb4\xd0\xb8\xd0\xbe "
         "\xd0\x9a\xd0\xb5\xd0\xb4\xd1\x80");
  g_list[2].bitrate = 0;
  memset(g_list[2].tags, 0, sizeof(g_list[2].tags));
  memset(g_list[2].country, 0, sizeof(g_list[2].country));
  memset(g_list[2].uuid, 0, sizeof(g_list[2].uuid));

  assert_int_equal(netradio_store_write(g_path, g_list, 3), 0);
  memset(g_got, 0xa5, sizeof(g_got));
  assert_int_equal(netradio_store_read(g_path, g_got, 10), 3);
  assert_memory_equal(g_got, g_list, 3 * sizeof(g_list[0]));

  /* Fewer asked, fewer read; none written, none read */

  assert_int_equal(netradio_store_read(g_path, g_got, 2), 2);
  assert_int_equal(netradio_store_write(g_path, g_list, 0), 0);
  assert_int_equal(netradio_store_read(g_path, g_got, 10), 0);
}

/****************************************************************************
 * Name: test_store_full
 *
 * Description:
 *   All fifty, each field as long as it may be.
 ****************************************************************************/

static void test_store_full(void **state)
{
  int i;

  for (i = 0; i < NETRADIO_FAVOURITES; i++)
    {
      station(&g_list[i], i);
      memset(g_list[i].name, 'n', sizeof(g_list[i].name) - 1);
      memset(g_list[i].tags, 't', sizeof(g_list[i].tags) - 1);
      memset(g_list[i].uuid, 'u', sizeof(g_list[i].uuid) - 1);
      snprintf(g_list[i].url, sizeof(g_list[i].url), "http://k%d.example/",
               i);
      memset(g_list[i].url + strlen(g_list[i].url), 'p',
             sizeof(g_list[i].url) - 1 - strlen(g_list[i].url));
      g_list[i].bitrate = 65535;
    }

  assert_int_equal(netradio_store_write(g_path, g_list,
                                        NETRADIO_FAVOURITES), 0);
  assert_int_equal(netradio_store_read(g_path, g_got,
                                       NETRADIO_FAVOURITES),
                   NETRADIO_FAVOURITES);
  assert_memory_equal(g_got, g_list,
                      NETRADIO_FAVOURITES * sizeof(g_list[0]));
}

/****************************************************************************
 * Name: test_store_bad
 *
 * Description:
 *   Lines that do not hold left out: a URL not http://, too few fields, a
 *   field too long, a bitrate not a number; a tab or a new line in a name
 *   written as a space; a file of another kind refused; the file written
 *   beside the old one found when the old is gone.
 ****************************************************************************/

static void test_store_bad(void **state)
{
  char name[128];
  char text[1024];

  station(&g_list[0], 0);
  assert_int_equal(netradio_store_write(g_path, g_list, 1), 0);

  snprintf(text, sizeof(text),
           "pnut-radio favourites 1\n"
           "128\tZZ\tu1\thttp://a.example/\tjazz\tGood One\n"
           "128\tZZ\tu2\thttps://b.example/\tjazz\tSecure\n"
           "128\tZZ\tu3\thttp://c.example/\tjazz\n"
           "12x\tZZ\tu4\thttp://d.example/\tjazz\tBad Rate\n"
           "128\tZZZZ\tu5\thttp://e.example/\tjazz\tLong Code\n"
           "\n"
           "0\t\t\thttp://f.example/\t\tGood Two\n");
  write_file(g_path, text);
  assert_int_equal(netradio_store_read(g_path, g_got, 10), 2);
  assert_string_equal(g_got[0].name, "Good One");
  assert_int_equal(g_got[0].bitrate, 128);
  assert_string_equal(g_got[1].name, "Good Two");
  assert_int_equal(g_got[1].bitrate, 0);

  write_file(g_path, "something else\n");
  assert_int_equal(netradio_store_read(g_path, g_got, 10), -EINVAL);

  /* A tab and a new line in a name */

  station(&g_list[0], 0);
  strcpy(g_list[0].name, "Kiwi\tLate\nFM");
  assert_int_equal(netradio_store_write(g_path, g_list, 1), 0);
  assert_int_equal(netradio_store_read(g_path, g_got, 10), 1);
  assert_string_equal(g_got[0].name, "Kiwi Late FM");

  /* Only the new file left */

  snprintf(name, sizeof(name), "%s.new", g_path);
  assert_int_equal(rename(g_path, name), 0);
  assert_int_equal(netradio_store_read(g_path, g_got, 10), 1);
  assert_string_equal(g_got[0].name, "Kiwi Late FM");
}

/****************************************************************************
 * Name: test_store_last
 *
 * Description:
 *   The station last asked for, its handle and when, written and read
 *   back; one never asked for, none.
 ****************************************************************************/

static void test_store_last(void **state)
{
  struct netradio_last_s last;
  struct netradio_last_s got;
  char path[96];

  snprintf(path, sizeof(path), "%s/data/last", g_dir);
  assert_int_equal(netradio_store_read_last(path, &got), -ENOENT);

  memset(&last, 0, sizeof(last));
  station(&last.station, 7);
  last.handle = 4000000001u;
  last.asked  = 1234567890123ll;
  assert_int_equal(netradio_store_write_last(path, &last), 0);
  memset(&got, 0xa5, sizeof(got));
  assert_int_equal(netradio_store_read_last(path, &got), 0);
  assert_memory_equal(&got.station, &last.station, sizeof(last.station));
  assert_int_equal(got.handle, last.handle);
  assert_true(got.asked == last.asked);

  write_file(path, "pnut-radio last 1\n12\t34\n");
  assert_int_equal(netradio_store_read_last(path, &got), -EINVAL);
}

static void test_store_find(void **state)
{
  int i;

  for (i = 0; i < 3; i++)
    {
      station(&g_list[i], i);
    }

  assert_int_equal(netradio_store_find(g_list, 3,
                                       "http://kiwi2.example:8000/live"),
                   2);
  assert_int_equal(netradio_store_find(g_list, 3, "http://x.example/"),
                   -1);
  assert_int_equal(netradio_store_find(g_list, 0, g_list[0].url), -1);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_store_round, setup, teardown),
    cmocka_unit_test_setup_teardown(test_store_full, setup, teardown),
    cmocka_unit_test_setup_teardown(test_store_bad, setup, teardown),
    cmocka_unit_test_setup_teardown(test_store_last, setup, teardown),
    cmocka_unit_test_setup_teardown(test_store_find, setup, teardown),
  };

  return cmocka_run_group_tests_name("netradio_store", tests, NULL, NULL);
}
