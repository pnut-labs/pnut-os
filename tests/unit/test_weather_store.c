/****************************************************************************
 * pnut-os/tests/unit/test_weather_store.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Weather's files (weather_store.c), and the saved places and settings
 * (weather_prefs.c): written and read back the same; a file damaged in any
 * byte, cut at any length or of another version refused, without harm; a
 * write that fails leaving the last good one.  Every place is made up.
 */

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
#include <sys/stat.h>
#include <unistd.h>

#include <cmocka.h>

#include "weather_fixture.h"
#include "weather_store.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A place in its file, its name and region as long as they get */

#define PLACE_BYTES  (7 + 2 * WEATHER_NAME_MAX)

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_top[32];
static char g_dir[64];
static char g_file[128];
static char g_new[136];
static uint8_t g_bytes[WEATHER_FILE_MAX + 1];
static struct weather_s g_w;
static struct weather_s g_got;
static struct weather_place_s g_place;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int setup(void **state)
{
  strcpy(g_top, "/tmp/pnut-weather-XXXXXX");
  assert_non_null(mkdtemp(g_top));
  snprintf(g_dir, sizeof(g_dir), "%s/apps/data", g_top);
  snprintf(g_file, sizeof(g_file), "%s/forecast-1", g_dir);
  snprintf(g_new, sizeof(g_new), "%s.new", g_file);
  fix_weather(&g_w);
  fix_place(&g_place);
  return 0;
}

static int teardown(void **state)
{
  char cmd[64];

  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_top);
  assert_int_equal(system(cmd), 0);
  return 0;
}

static size_t load(FAR const char *path)
{
  FAR FILE *f = fopen(path, "r");
  size_t n;

  assert_non_null(f);
  n = fread(g_bytes, 1, sizeof(g_bytes), f);
  fclose(f);
  return n;
}

static void save(FAR const char *path, size_t len)
{
  FAR FILE *f = fopen(path, "w");

  assert_non_null(f);
  assert_int_equal(fwrite(g_bytes, 1, len, f), len);
  fclose(f);
}

/* The checksum of g_bytes put right after a change: len bytes in all */

static void seal(size_t len)
{
  uint32_t crc = 0xffffffff;
  size_t i;
  int bit;

  for (i = 0; i < len - 4; i++)
    {
      crc ^= g_bytes[i];
      for (bit = 0; bit < 8; bit++)
        {
          crc = crc & 1 ? (crc >> 1) ^ 0xedb88320 : crc >> 1;
        }
    }

  for (i = 0; i < 4; i++)
    {
      g_bytes[len - 4 + i] = (uint8_t)(~crc >> (8 * i));
    }
}

static void check_none(int ret)
{
  struct weather_s none;

  weather_clear(&none);
  assert_int_equal(weather_store_read(g_dir, &g_place, &g_got), ret);
  assert_memory_equal(&g_got, &none, sizeof(none));
}

/****************************************************************************
 * Name: test_store_round
 *
 * Description:
 *   A forecast kept, its folders made, and read back whole, value for
 *   value; about a kilobyte, each place's in a file of its own.
 ****************************************************************************/

static void test_store_round(void **state)
{
  struct weather_place_s here;
  struct stat st;

  check_none(-ENOENT);
  assert_int_equal(weather_store_write(g_dir, 1, &g_w), 0);
  assert_int_equal(weather_store_read(g_dir, &g_place, &g_got), 0);
  assert_memory_equal(&g_got, &g_w, sizeof(g_w));

  assert_int_equal(stat(g_file, &st), 0);
  assert_int_equal(st.st_size, 1061);

  /* The widest a forecast can be */

  memset(g_w.zone, 'Z', sizeof(g_w.zone) - 1);
  assert_int_equal(weather_store_write(g_dir, 1, &g_w), 0);
  assert_int_equal(weather_store_read(g_dir, &g_place, &g_got), 0);
  assert_memory_equal(&g_got, &g_w, sizeof(g_w));

  /* Here's is none of place 1's, and is kept for wherever Here was */

  memset(&here, 0, sizeof(here));
  here.id  = WEATHER_HERE;
  here.lat = 1111;
  assert_int_equal(weather_store_read(g_dir, &here, &g_got), -ENOENT);
  assert_int_equal(weather_store_write(g_dir, WEATHER_HERE, &g_w), 0);
  assert_int_equal(weather_store_read(g_dir, &here, &g_got), 0);
  assert_int_equal(g_got.lat, FIX_LAT);
}

/****************************************************************************
 * Name: test_store_other_place
 *
 * Description:
 *   A file left from another place under the same id is not this one's.
 ****************************************************************************/

static void test_store_other_place(void **state)
{
  assert_int_equal(weather_store_write(g_dir, 1, &g_w), 0);
  g_place.lat++;
  check_none(-ESTALE);
  g_place.lat--;
  g_place.lon++;
  check_none(-ESTALE);
  g_place.lon--;
  g_place.height = WEATHER_NO_HEIGHT;
  check_none(-ESTALE);
  g_place.height = FIX_HEIGHT;
  assert_int_equal(weather_store_read(g_dir, &g_place, &g_got), 0);
}

/****************************************************************************
 * Name: test_store_damaged
 *
 * Description:
 *   Any byte changed, any length short, one byte more: refused, nothing
 *   of it read; and the next forecast takes its place.
 ****************************************************************************/

static void test_store_damaged(void **state)
{
  size_t len;
  size_t i;

  assert_int_equal(weather_store_write(g_dir, 1, &g_w), 0);
  len = load(g_file);

  for (i = 0; i < len; i++)
    {
      g_bytes[i] ^= 0x10;
      save(g_file, len);
      assert_int_equal(weather_store_read(g_dir, &g_place, &g_got),
                       -EBADMSG);
      g_bytes[i] ^= 0x10;
    }

  for (i = 0; i < len; i++)
    {
      save(g_file, i);
      assert_int_equal(weather_store_read(g_dir, &g_place, &g_got),
                       -EBADMSG);
    }

  save(g_file, len + 1);
  check_none(-EBADMSG);

  assert_int_equal(weather_store_write(g_dir, 1, &g_w), 0);
  assert_int_equal(weather_store_read(g_dir, &g_place, &g_got), 0);
}

/****************************************************************************
 * Name: test_store_version
 *
 * Description:
 *   A whole file of another version, of another kind, or with a value
 *   more or less than this layout's, its checksum right: refused.
 ****************************************************************************/

static void test_store_version(void **state)
{
  size_t len;

  assert_int_equal(weather_store_write(g_dir, 1, &g_w), 0);
  len = load(g_file);

  /* The test's own checksum is the file's */

  seal(len);
  save(g_file, len);
  assert_int_equal(weather_store_read(g_dir, &g_place, &g_got), 0);

  g_bytes[3]++;
  seal(len);
  save(g_file, len);
  check_none(-EBADMSG);
  g_bytes[3] -= 2;
  seal(len);
  save(g_file, len);
  check_none(-EBADMSG);
  g_bytes[3]++;

  g_bytes[2] = 'P';
  seal(len);
  save(g_file, len);
  check_none(-EBADMSG);
  g_bytes[2] = 'F';

  seal(len + 1);
  save(g_file, len + 1);
  check_none(-EBADMSG);
  seal(len - 1);
  save(g_file, len - 1);
  check_none(-EBADMSG);
}

/****************************************************************************
 * Name: test_store_beside
 *
 * Description:
 *   The power gone between the old file's removal and the new one's
 *   rename: the new one, beside, is read, if whole; with the old one
 *   there, it is not.
 ****************************************************************************/

static void test_store_beside(void **state)
{
  size_t len;

  assert_int_equal(weather_store_write(g_dir, 1, &g_w), 0);
  assert_int_equal(rename(g_file, g_new), 0);
  assert_int_equal(weather_store_read(g_dir, &g_place, &g_got), 0);
  assert_memory_equal(&g_got, &g_w, sizeof(g_w));

  g_w.now.temp = -77;
  assert_int_equal(weather_store_write(g_dir, 1, &g_w), 0);
  len = load(g_file);
  save(g_new, len / 2);
  assert_int_equal(weather_store_read(g_dir, &g_place, &g_got), 0);
  assert_int_equal(g_got.now.temp, -77);

  assert_int_equal(unlink(g_file), 0);
  check_none(-EBADMSG);

  /* The place removed: neither is left to be read */

  assert_int_equal(weather_store_write(g_dir, 1, &g_w), 0);
  load(g_file);
  save(g_new, len);
  assert_int_equal(weather_store_remove(g_dir, 1), 0);
  check_none(-ENOENT);
  assert_int_equal(weather_store_remove(g_dir, 1), 0);
}

/****************************************************************************
 * Name: test_store_write_fails
 *
 * Description:
 *   A write that fails says so, and leaves the last good one; a folder's
 *   name too long is refused.
 ****************************************************************************/

static void test_store_write_fails(void **state)
{
  char dir[WEATHER_PATH_MAX];

  assert_int_equal(weather_store_write(g_dir, 1, &g_w), 0);
  assert_int_equal(mkdir(g_new, 0700), 0);
  g_w.now.temp = -77;
  assert_true(weather_store_write(g_dir, 1, &g_w) < 0);
  assert_int_equal(weather_store_read(g_dir, &g_place, &g_got), 0);
  assert_int_equal(g_got.now.temp, 41);

  memset(dir, 'd', sizeof(dir) - 1);
  dir[sizeof(dir) - 1] = '\0';
  assert_int_equal(weather_store_write(dir, 1, &g_w), -ENAMETOOLONG);
  assert_int_equal(weather_store_read(dir, &g_place, &g_got),
                   -ENAMETOOLONG);
}

/****************************************************************************
 * Name: test_store_prefs
 *
 * Description:
 *   Five places, their names as long as they get, and every setting, read
 *   back the same; the defaults with no file, and with a damaged one.
 ****************************************************************************/

static void test_store_prefs(void **state)
{
  struct weather_prefs_s prefs;
  struct weather_prefs_s got;
  struct weather_prefs_s none;
  char path[128];
  size_t len;
  size_t n;
  int i;

  weather_prefs_default(&none);
  assert_true(none.here);
  assert_false(none.height);
  assert_int_equal(none.count, 0);
  memset(&got, 0xa5, sizeof(got));
  assert_int_equal(weather_store_read_prefs(g_dir, &got), -ENOENT);
  assert_memory_equal(&got, &none, sizeof(got));

  weather_prefs_default(&prefs);
  for (i = 0; i < WEATHER_PLACES; i++)
    {
      g_place.lat++;
      memset(g_place.name, 'a' + i, sizeof(g_place.name) - 1);
      memset(g_place.region, 'A' + i, sizeof(g_place.region) - 1);
      assert_int_equal(weather_prefs_add(&prefs, &g_place), i + 1);
    }

  prefs.here   = false;
  prefs.height = true;
  prefs.widget = 3;
  assert_int_equal(weather_prefs_unit(&prefs, WEATHER_SPEED,
                                      WEATHER_UNIT(PNUT_UNIT_KN)), 0);
  assert_int_equal(weather_store_write_prefs(g_dir, &prefs), 0);
  assert_int_equal(weather_store_read_prefs(g_dir, &got), 0);
  assert_memory_equal(&got, &prefs, sizeof(got));

  snprintf(path, sizeof(path), "%s/places", g_dir);
  len = load(path);
  assert_true(len <= 550);
  for (n = 0; n < len; n++)
    {
      g_bytes[n] ^= 0x01;
      save(path, len);
      assert_int_equal(weather_store_read_prefs(g_dir, &got), -EBADMSG);
      assert_memory_equal(&got, &none, sizeof(got));
      g_bytes[n] ^= 0x01;
    }

  /* A checksum right over values that cannot be: six places, all there,
   * a unit of another measure, a place with no id
   */

  assert_int_equal(g_bytes[11], WEATHER_PLACES);
  memcpy(&g_bytes[len - 4], &g_bytes[len - 4 - PLACE_BYTES], PLACE_BYTES);
  g_bytes[11] = 6;
  seal(len + PLACE_BYTES);
  save(path, len + PLACE_BYTES);
  assert_int_equal(weather_store_read_prefs(g_dir, &got), -EBADMSG);
  g_bytes[11] = 5;
  g_bytes[7] = WEATHER_UNIT(PNUT_UNIT_KN);
  seal(len);
  save(path, len);
  assert_int_equal(weather_store_read_prefs(g_dir, &got), -EBADMSG);
  g_bytes[7] = 0;
  g_bytes[12] = 0;
  seal(len);
  save(path, len);
  assert_int_equal(weather_store_read_prefs(g_dir, &got), -EBADMSG);
  assert_memory_equal(&got, &none, sizeof(got));
  g_bytes[12] = 1;
  seal(len);
  save(path, len);
  assert_int_equal(weather_store_read_prefs(g_dir, &got), 0);

  /* The places' file is no forecast */

  assert_int_equal(rename(path, g_file), 0);
  assert_int_equal(weather_store_read(g_dir, &g_place, &g_got), -EBADMSG);
}

/****************************************************************************
 * Name: test_prefs_places
 *
 * Description:
 *   Places added with the lowest id free, not twice, five at most; moved
 *   to the top, the others in their order; removed, the widget back to
 *   Here's with the place it showed.
 ****************************************************************************/

static void test_prefs_places(void **state)
{
  struct weather_prefs_s prefs;
  int i;

  weather_prefs_default(&prefs);
  for (i = 0; i < WEATHER_PLACES; i++)
    {
      g_place.lon = 100 * i;
      assert_int_equal(weather_prefs_add(&prefs, &g_place), i + 1);
    }

  assert_int_equal(weather_prefs_add(&prefs, &g_place), -EEXIST);
  g_place.lon = 999;
  assert_int_equal(weather_prefs_add(&prefs, &g_place), -ENOSPC);

  assert_int_equal(weather_prefs_top(&prefs, 3), 4);
  assert_int_equal(prefs.places[0].id, 4);
  assert_int_equal(prefs.places[1].id, 1);
  assert_int_equal(prefs.places[3].id, 3);
  assert_int_equal(prefs.places[4].id, 5);
  assert_int_equal(weather_prefs_top(&prefs, 0), 4);
  assert_int_equal(weather_prefs_top(&prefs, 5), -EINVAL);
  assert_int_equal(weather_prefs_top(&prefs, -1), -EINVAL);

  prefs.widget = 2;
  assert_int_equal(weather_prefs_remove(&prefs, 1), 1);
  assert_int_equal(prefs.widget, 2);
  assert_int_equal(weather_prefs_remove(&prefs, 1), 2);
  assert_int_equal(prefs.widget, WEATHER_HERE);
  assert_int_equal(prefs.count, 3);
  assert_int_equal(prefs.places[1].id, 3);
  assert_int_equal(prefs.places[2].id, 5);
  assert_int_equal(weather_prefs_remove(&prefs, 3), -EINVAL);

  assert_null(weather_prefs_find(&prefs, 2));
  assert_null(weather_prefs_find(&prefs, WEATHER_HERE));
  assert_int_equal(weather_prefs_add(&prefs, &g_place), 1);
  assert_int_equal(weather_prefs_find(&prefs, 1)->lon, 999);
  assert_int_equal(prefs.places[3].id, 1);
}

/****************************************************************************
 * Name: test_prefs_units
 *
 * Description:
 *   The phone's units, but for those set for Weather, each of its own
 *   measure; the phone's decimal sign always.
 ****************************************************************************/

static void test_prefs_units(void **state)
{
  struct weather_prefs_s prefs;
  struct pnut_units_s phone;
  struct pnut_units_s units;

  weather_prefs_default(&prefs);
  phone.temperature = PNUT_UNIT_F;
  phone.speed       = PNUT_UNIT_MPH;
  phone.length      = PNUT_UNIT_IN;
  phone.pressure    = PNUT_UNIT_INHG;
  phone.decimal     = ',';
  weather_prefs_units(&prefs, &phone, &units);
  assert_memory_equal(&units, &phone, sizeof(units));

  assert_int_equal(weather_prefs_unit(&prefs, WEATHER_TEMPERATURE,
                                      WEATHER_UNIT(PNUT_UNIT_C)), 0);
  assert_int_equal(weather_prefs_unit(&prefs, WEATHER_LENGTH,
                                      WEATHER_UNIT(PNUT_UNIT_MM)), 0);
  assert_int_equal(weather_prefs_unit(&prefs, WEATHER_PRESSURE,
                                      WEATHER_UNIT(PNUT_UNIT_MMHG)), 0);
  weather_prefs_units(&prefs, &phone, &units);
  assert_int_equal(units.temperature, PNUT_UNIT_C);
  assert_int_equal(units.speed, PNUT_UNIT_MPH);
  assert_int_equal(units.length, PNUT_UNIT_MM);
  assert_int_equal(units.pressure, PNUT_UNIT_MMHG);
  assert_int_equal(units.decimal, ',');

  assert_int_equal(weather_prefs_unit(&prefs, WEATHER_TEMPERATURE,
                                      WEATHER_UNIT(PNUT_UNIT_KN)), -EINVAL);
  assert_int_equal(weather_prefs_unit(&prefs, WEATHER_LENGTH,
                                      WEATHER_UNIT(PNUT_UNIT_CM)), -EINVAL);
  assert_int_equal(weather_prefs_unit(&prefs, WEATHER_MEASURES, 0),
                   -EINVAL);
  assert_int_equal(weather_prefs_unit(&prefs, WEATHER_TEMPERATURE,
                                      WEATHER_UNIT_PHONE), 0);
  weather_prefs_units(&prefs, &phone, &units);
  assert_int_equal(units.temperature, PNUT_UNIT_F);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_store_round, setup, teardown),
    cmocka_unit_test_setup_teardown(test_store_other_place, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_store_damaged, setup, teardown),
    cmocka_unit_test_setup_teardown(test_store_version, setup, teardown),
    cmocka_unit_test_setup_teardown(test_store_beside, setup, teardown),
    cmocka_unit_test_setup_teardown(test_store_write_fails, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_store_prefs, setup, teardown),
    cmocka_unit_test_setup_teardown(test_prefs_places, setup, teardown),
    cmocka_unit_test_setup_teardown(test_prefs_units, setup, teardown)
  };

  return cmocka_run_group_tests_name("weather_store", tests, NULL, NULL);
}
