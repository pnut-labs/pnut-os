/****************************************************************************
 * pnut-os/tests/unit/test_weather_source.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Weather's source (weather_openmeteo.c) and what makes a forecast whole
 * (weather.c): the requests; a reply read in pieces of any size into the
 * record, each hour's rain where it falls; each way a reply is not whole,
 * refused; a search's places.  Every place, position and number is made
 * up (weather_fixture.h).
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

#include <cmocka.h>

#include <pnut/http.h>

#include "weather_fixture.h"
#include "weather_rules.h"
#include "weather_source.h"

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A reply not whole: what is wrong with it, and the patch that makes it */

struct broken_s
{
  FAR const char *what;
  FAR const char *at;
  FAR const char *with;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static FAR const struct weather_source_s *g_s;
static FAR void *g_reader;
static char g_json[FIX_JSON_MAX];
static struct weather_s g_w;
static struct weather_matches_s g_m;

/* Parts not there; too few, or one of them null, the last one too; of no
 * weather there is; times out of order, or not from now on; an error of
 * the service's; a section of another kind
 */

static const struct broken_s g_broken[] =
{
  { "no offset", "utc_offset_seconds", NULL },
  { "an offset no zone has", "utc_offset_seconds", "3601" },
  { "no now", "current", NULL },
  { "no hours", "hourly", NULL },
  { "no days", "daily", NULL },
  { "no time now", "current/time", NULL },
  { "no temperature now", "current/temperature_2m", NULL },
  { "no code now", "current/weather_code", "null" },
  { "no hours' times", "hourly/time", NULL },
  { "no hours' temperatures", "hourly/temperature_2m", NULL },
  { "no hours' rain", "hourly/precipitation", NULL },
  { "no hours' codes", "hourly/weather_code", NULL },
  { "no days' highs", "daily/temperature_2m_max", NULL },
  { "no days' lows", "daily/temperature_2m_min", NULL },
  { "no days' rain", "daily/precipitation_sum", NULL },
  { "no days' codes", "daily/weather_code", NULL },
  { "an hour short", "hourly/time/48", NULL },
  { "a day short", "daily/time/9", NULL },
  { "one temperature null", "hourly/temperature_2m/47", "null" },
  { "one rain null", "hourly/precipitation/48", "null" },
  { "one code null", "hourly/weather_code/48", "null" },
  { "one high null", "daily/temperature_2m_max/9", "null" },
  { "one low null", "daily/temperature_2m_min/9", "null" },
  { "one day's rain null", "daily/precipitation_sum/0", "null" },
  { "one day's code null", "daily/weather_code/5", "null" },
  { "a temperature of none", "hourly/temperature_2m/3", "70.1" },
  { "rain below zero", "hourly/precipitation/3", "-1" },
  { "a temperature in words", "current/temperature_2m", "\"4\"" },
  { "an hour skipped", "hourly/time/20", "1797674400" },
  { "a time null", "hourly/time/20", "null" },
  { "a day skipped", "daily/time/4", "1797980400" },
  { "a first hour of no date", "hourly/time/0", "9223372036854775807" },
  { "a first day of no date", "daily/time/0", "9223372036854775000" },
  { "a now of no date", "current/time", "9223372036854775807" },
  { "hours from later on", "current/time", "1797591600" },
  { "hours long past", "current/time", "1797606000" },
  { "days from tomorrow", "daily/time",
    "[1797634800,1797721200,1797807600,1797894000,1797980400"
    ",1798066800,1798153200,1798239600,1798326000,1798412400]" },
  { "an error", "elevation", "0,\"error\":true,\"reason\":\"No\"" },
  { "a section of another kind", "hourly", "[1,2,3]" }
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int setup(void **state)
{
  g_s = weather_source();
  g_reader = malloc(g_s->reader_size);
  assert_non_null(g_reader);
  return 0;
}

static int teardown(void **state)
{
  free(g_reader);
  return 0;
}

/* Text fed in pieces of piece bytes (0: at once), then ended */

static int feed(FAR const char *text, size_t len, size_t piece)
{
  size_t n;
  int ret;

  while (len > 0)
    {
      n = piece == 0 || piece > len ? len : piece;
      ret = g_s->feed(g_reader, (FAR const uint8_t *)text, n);
      if (ret < 0)
        {
          return ret;
        }

      text += n;
      len -= n;
    }

  return g_s->end(g_reader);
}

/* A forecast read and checked, as the fetch does */

static int forecast(FAR const struct fix_patch_s *patches, int n,
                    size_t piece)
{
  size_t len = fix_json(g_json, patches, n);
  int ret;

  g_s->forecast_begin(g_reader, &g_w);
  ret = feed(g_json, len, piece);
  return ret < 0 ? ret : weather_check(&g_w, FIX_NOW);
}

static int search(FAR const char *text, size_t piece)
{
  g_s->search_begin(g_reader, &g_m);
  return feed(text, strlen(text), piece);
}

/****************************************************************************
 * Name: test_source_url
 *
 * Description:
 *   A forecast's request: the position to a hundredth of a degree, its
 *   sign kept near zero, the height only when there is one, every field;
 *   within the library's limit at its longest, and to one of the source's
 *   hosts.
 ****************************************************************************/

static void test_source_url(void **state)
{
  struct pnut_http_url_s parts;
  struct weather_place_s place;
  char url[PNUT_HTTP_URL_MAX];

  fix_place(&place);
  assert_int_equal(g_s->forecast_url(&place, url, sizeof(url)), 0);
  assert_string_equal(url,
    "http://api.open-meteo.com/v1/forecast?latitude=-12.34"
    "&longitude=-111.11&elevation=321"
    "&current=temperature_2m,apparent_temperature,weather_code,"
    "wind_speed_10m,wind_direction_10m,wind_gusts_10m,is_day"
    "&hourly=temperature_2m,apparent_temperature,precipitation,"
    "precipitation_probability,weather_code,wind_speed_10m,"
    "wind_gusts_10m,wind_direction_10m&forecast_hours=49"
    "&daily=weather_code,temperature_2m_max,temperature_2m_min,"
    "precipitation_sum,snowfall_sum,precipitation_probability_max,"
    "wind_speed_10m_max,wind_gusts_10m_max,wind_direction_10m_dominant,"
    "sunrise,sunset&forecast_days=10"
    "&timezone=auto&timeformat=unixtime&wind_speed_unit=ms");
  assert_int_equal(pnut_http_parse_url(url, &parts), 0);
  assert_true(pnut_http_host_allowed(g_s->hosts, g_s->nhosts, parts.host));

  place.lat    = -5;
  place.lon    = 7;
  place.height = WEATHER_NO_HEIGHT;
  assert_int_equal(g_s->forecast_url(&place, url, sizeof(url)), 0);
  assert_non_null(strstr(url, "?latitude=-0.05&longitude=0.07&current="));
  assert_null(strstr(url, "elevation"));

  place.lat    = -9000;
  place.lon    = -18000;
  place.height = 9000;
  assert_int_equal(g_s->forecast_url(&place, url, sizeof(url)), 0);
  assert_true(strlen(url) < 700);
  assert_int_equal(g_s->forecast_url(&place, url, 600), -ENAMETOOLONG);
}

/****************************************************************************
 * Name: test_source_search_url
 *
 * Description:
 *   A search's request: the language its names are wanted in, the words
 *   escaped, the longest within the limit, no position in it.
 ****************************************************************************/

static void test_source_search_url(void **state)
{
  struct pnut_http_url_s parts;
  char url[PNUT_HTTP_URL_MAX];
  char words[WEATHER_WORDS_MAX + 1];

  assert_int_equal(g_s->search_url("Example & \xc5\x81\xc3\xb3", "pl", url,
                                   sizeof(url)), 0);
  assert_string_equal(url, "http://geocoding-api.open-meteo.com/v1/search"
                      "?count=5&format=json&language=pl"
                      "&name=Example%20%26%20%C5%81%C3%B3");
  assert_int_equal(pnut_http_parse_url(url, &parts), 0);
  assert_true(pnut_http_host_allowed(g_s->hosts, g_s->nhosts, parts.host));

  memset(words, '&', WEATHER_WORDS_MAX);
  words[WEATHER_WORDS_MAX] = '\0';
  assert_int_equal(g_s->search_url(words, "en", url, sizeof(url)), 0);
  assert_int_equal(g_s->search_url("ab", "en", url, 40), -ENAMETOOLONG);
  assert_int_equal(g_s->search_url("abcd", "en", url, 88), 0);
  assert_int_equal(g_s->search_url("abcd", "en", url, 87), -ENAMETOOLONG);
}

/****************************************************************************
 * Name: test_source_forecast
 *
 * Description:
 *   A whole reply, in pieces of any size: now, the hours and the days as
 *   the record has them.  The rain given at 17:00 is of the hour from
 *   16:00, and so are its chance, its gusts and its code; the rain of the
 *   hour before the first is not the record's.
 ****************************************************************************/

static void test_source_forecast(void **state)
{
  static const size_t pieces[] =
  {
    0, 1, 7, 512
  };

  FAR const struct weather_hour_s *h = g_w.hours;
  struct weather_s first;
  size_t i;
  int sum;

  for (i = 0; i < sizeof(pieces) / sizeof(pieces[0]); i++)
    {
      assert_int_equal(forecast(NULL, 0, pieces[i]), 0);
      if (i == 0)
        {
          first = g_w;
        }

      assert_memory_equal(&g_w, &first, sizeof(first));
    }

  assert_int_equal(g_w.offset, 3600);
  assert_string_equal(g_w.zone, "Etc/GMT-1");
  assert_int_equal(g_w.start, FIX_START);
  assert_int_equal(g_w.date, 20261218);

  assert_int_equal(g_w.now.at, FIX_START);
  assert_int_equal(g_w.now.temp, 41);
  assert_int_equal(g_w.now.feels, 9);
  assert_int_equal(g_w.now.code, 3);
  assert_int_equal(g_w.now.wind, 51);
  assert_int_equal(g_w.now.gust, 90);
  assert_int_equal(g_w.now.dir, 269);
  assert_true(g_w.now.day);

  /* 14:00, the hour now is in: dry, whatever fell before it */

  assert_int_equal(h[0].temp, 42);
  assert_int_equal(h[0].feels, 10);
  assert_int_equal(h[0].rain, 0);
  assert_int_equal(h[0].chance, 5);
  assert_int_equal(h[0].code, 3);
  assert_int_equal(h[0].wind, 51);
  assert_int_equal(h[0].gust, 91);
  assert_int_equal(h[0].dir, 270);

  /* 15:00 dry, 16:00 to 22:00 wet, most from 19:00 */

  assert_int_equal(h[1].rain, 0);
  assert_int_equal(h[1].code, 3);
  assert_int_equal(h[2].rain, 2);
  assert_int_equal(h[2].chance, 45);
  assert_int_equal(h[2].code, 61);
  assert_int_equal(h[2].temp, 36);
  assert_int_equal(h[5].rain, 12);
  assert_int_equal(h[5].gust, 121);
  assert_int_equal(h[7].rain, 4);
  assert_int_equal(h[7].code, 61);
  assert_int_equal(h[8].rain, 0);
  assert_int_equal(h[8].code, 3);
  for (i = 0, sum = 0; i < 24; i++)
    {
      sum += h[i].rain;
    }

  assert_int_equal(sum, 40 + 20);

  /* The last hour's rain is the 49th time's; its temperature its own */

  assert_int_equal(h[47].temp, 43);
  assert_int_equal(h[47].gust, 88);
  assert_int_equal(h[47].dir, 12);
  assert_int_equal(h[45].dir, 0);     /* 360 degrees */

  assert_int_equal(g_w.days[0].code, 63);
  assert_int_equal(g_w.days[0].high, 51);
  assert_int_equal(g_w.days[0].low, 6);
  assert_int_equal(g_w.days[0].rain, 40);
  assert_int_equal(g_w.days[0].sunrise, FIX_DAY + 8 * 3600 + 8 * 60);
  assert_int_equal(g_w.days[0].sunset, FIX_DAY + 15 * 3600 + 54 * 60);
  assert_int_equal(g_w.days[1].gust, 142);
  assert_int_equal(g_w.days[1].wind, 79);
  assert_int_equal(g_w.days[1].dir, 250);
  assert_int_equal(g_w.days[3].snow, 20);
  assert_int_equal(g_w.days[3].chance, 71);
  assert_int_equal(g_w.days[9].low, 4);
}

/****************************************************************************
 * Name: test_source_codes
 *
 * Description:
 *   An hour's code: what falls in it, given at its end; else the sky as it
 *   starts; the sky as it ends when the code at its start is of rain that
 *   has passed.  A code of no meaning is kept as one not known.
 ****************************************************************************/

static void test_source_codes(void **state)
{
  static const struct fix_patch_s patches[] =
  {
    { "hourly/weather_code/30", "2" },
    { "hourly/weather_code/31", "45" },
    { "hourly/weather_code/32", "95" },
    { "hourly/weather_code/33", "1" },
    { "hourly/weather_code/40", "250" },
    { "hourly/weather_code/41", "-1" },
    { "daily/weather_code/6", "100" }
  };

  assert_int_equal(forecast(patches, 7, 0), 0);
  assert_int_equal(g_w.hours[30].code, 2);
  assert_int_equal(g_w.hours[31].code, 95);
  assert_int_equal(g_w.hours[32].code, 1);
  assert_int_equal(g_w.hours[33].code, 1);
  assert_int_equal(g_w.hours[40].code, WEATHER_NO_CODE - 1);
  assert_int_equal(g_w.hours[41].code, WEATHER_NO_CODE - 1);
  assert_int_equal(g_w.days[6].code, WEATHER_NO_CODE - 1);
}

/****************************************************************************
 * Name: test_source_missing
 *
 * Description:
 *   What the screens can do without, missing or null, is left as not
 *   given, and the forecast kept all the same; so is a zone's name too
 *   long, and fields the source does not know are passed over.
 ****************************************************************************/

static void test_source_missing(void **state)
{
  static const struct fix_patch_s patches[] =
  {
    { "current/apparent_temperature", "null" },
    { "current/wind_direction_10m", "361" },
    { "current/is_day", NULL },
    { "hourly/precipitation_probability", "[null]" },
    { "hourly/wind_gusts_10m", NULL },
    { "daily/snowfall_sum/3", "null" },
    { "daily/sunrise/2", "null" },
    { "timezone", "\"Made/Up/Zone/With/A/Name/Longer/Than/Any\"" }
  };

  static const struct fix_patch_s more[] =
  {
    { "elevation", "null,\"new\":{\"time\":[1],\"hourly\":{\"time\":[2]}},"
      "\"hourly\":{\"rain_of_frogs\":[1,2,3]}" }
  };

  assert_int_equal(forecast(patches, 8, 0), 0);
  assert_int_equal(g_w.now.feels, WEATHER_NO_TEMP);
  assert_int_equal(g_w.now.dir, WEATHER_NO_DIR);
  assert_int_equal(g_w.now.wind, 51);
  assert_false(g_w.now.day);
  assert_int_equal(g_w.hours[4].chance, WEATHER_NO_CHANCE);
  assert_int_equal(g_w.hours[4].gust, WEATHER_NO_WIND);
  assert_int_equal(g_w.days[3].snow, WEATHER_NO_AMOUNT);
  assert_int_equal(g_w.days[2].sunrise, 0);
  assert_string_equal(g_w.zone, "");

  assert_int_equal(forecast(more, 1, 0), 0);
}

/****************************************************************************
 * Name: test_source_times
 *
 * Description:
 *   A time past any calendar's is as none given, wherever it stands: none
 *   is ever reckoned with.  A day's sun of another day's, or up for longer
 *   than a day has, is left out, the day kept and the other days' suns; a
 *   sun down after midnight, none all day and no night are as given.
 ****************************************************************************/

static void sun(FAR const char *rise, FAR const char *set)
{
  struct fix_patch_s patches[2];

  patches[0].at   = "daily/sunrise/1";
  patches[0].with = rise;
  patches[1].at   = "daily/sunset/1";
  patches[1].with = set;
  assert_int_equal(forecast(patches, 2, 0), 0);
  assert_int_equal(g_w.days[0].sunset, FIX_DAY + 15 * 3600 + 54 * 60);
  assert_int_equal(g_w.days[2].sunrise, FIX_DAY + 29280 + 2 * 86450);
}

static void sun_left_out(FAR const char *rise, FAR const char *set)
{
  sun(rise, set);
  assert_int_equal(g_w.days[1].sunrise, 0);
  assert_int_equal(g_w.days[1].sunset, 0);
}

static void sun_kept(int64_t rise, int64_t set)
{
  char a[24];
  char b[24];

  snprintf(a, sizeof(a), "%lld", (long long)rise);
  snprintf(b, sizeof(b), "%lld", (long long)set);
  sun(a, b);
  assert_int_equal(g_w.days[1].sunrise, rise);
  assert_int_equal(g_w.days[1].sunset, set);
}

static void test_source_times(void **state)
{
  static const struct fix_patch_s far =
  {
    "current/time", "253402300800"            /* The year 10000 */
  };

  const int64_t day = FIX_DAY + 86400;

  assert_int_equal(forecast(&far, 1, 0), -EBADMSG);
  assert_int_equal(g_w.now.at, 0);

  sun_left_out("1797664130", "9223372036854775807");
  sun_left_out("1797664130", "4102444800");
  sun_left_out("1", "1797692060");
  sun_left_out("1797664130", "1797756000");
  sun_left_out("1797664130", "null");
  sun_left_out("1797750580", "1797778480");  /* The day after's */

  sun_kept(day + 3 * 3600, day + 86400 + 1800);
  sun_kept(day, day);
  sun_kept(day, day + 86400);
  sun_kept(day + 3600, day + 3600 + 86400 + 3600);
}

/****************************************************************************
 * Name: test_source_clocks_change
 *
 * Description:
 *   A day of 25 hours among them is kept, and one of 23 as the first: its
 *   date is its own, not the day before's.
 ****************************************************************************/

static void test_source_clocks_change(void **state)
{
  struct fix_patch_s patches[2];
  char a[24];
  char b[24];

  snprintf(a, sizeof(a), "%d", FIX_DAY + 2 * 86400 + 3600);
  patches[0].at = "daily/time/2";
  patches[0].with = a;
  assert_int_equal(forecast(patches, 1, 0), 0);

  snprintf(b, sizeof(b), "%d", FIX_DAY - 3600);
  patches[0].at = "daily/time/0";
  patches[0].with = b;
  assert_int_equal(forecast(patches, 1, 0), 0);
  assert_int_equal(g_w.date, 20261218);
}

/****************************************************************************
 * Name: test_source_not_whole
 *
 * Description:
 *   Each way a reply is not whole, refused: a part not there, one value of
 *   them null, too few, out of any weather's range, times out of order,
 *   the service's own error.
 ****************************************************************************/

static void test_source_not_whole(void **state)
{
  struct fix_patch_s patch;
  size_t i;
  int ret;

  for (i = 0; i < sizeof(g_broken) / sizeof(g_broken[0]); i++)
    {
      patch.at = g_broken[i].at;
      patch.with = g_broken[i].with;
      ret = forecast(&patch, 1, 0);
      if (ret != -EBADMSG)
        {
          fail_msg("%s: %d", g_broken[i].what, ret);
        }
    }

  /* The reader is good for the next one */

  assert_int_equal(forecast(NULL, 0, 0), 0);
}

/****************************************************************************
 * Name: test_source_not_ours
 *
 * Description:
 *   A login page and other text refused at the first piece, before the
 *   rest comes; a reply cut short anywhere, at its end; nothing at all;
 *   JSON of another kind.
 ****************************************************************************/

static void test_source_not_ours(void **state)
{
  FAR const uint8_t *page =
    (FAR const uint8_t *)"<!DOCTYPE html><html><body>Sign in</body>";
  size_t len;
  size_t cut;

  g_s->forecast_begin(g_reader, &g_w);
  assert_true(g_s->feed(g_reader, page, 1) < 0);
  assert_true(g_s->end(g_reader) < 0);

  g_s->forecast_begin(g_reader, &g_w);
  assert_true(g_s->end(g_reader) < 0);

  len = fix_json(g_json, NULL, 0);
  for (cut = 1; cut < len; cut += 97)
    {
      g_s->forecast_begin(g_reader, &g_w);
      assert_true(feed(g_json, len - cut, 0) < 0);
    }

  g_s->forecast_begin(g_reader, &g_w);
  assert_true(g_s->feed(g_reader, (FAR const uint8_t *)"[", 1) < 0);
  g_s->forecast_begin(g_reader, &g_w);
  assert_int_equal(feed("{}", 2, 0), -EBADMSG);
  g_s->forecast_begin(g_reader, &g_w);
  assert_int_equal(feed("\"login\"", 7, 0), -EBADMSG);
  g_s->forecast_begin(g_reader, &g_w);
  assert_int_equal(feed("{\"login\":{\"url\":\"http://portal.example/\"}}",
                        42, 0), -EBADMSG);
}

/****************************************************************************
 * Name: test_source_stale
 *
 * Description:
 *   A whole forecast of another time than the phone's clock is refused,
 *   up to two hours either side kept.
 ****************************************************************************/

static void test_source_stale(void **state)
{
  assert_int_equal(forecast(NULL, 0, 0), 0);
  assert_int_equal(weather_check(&g_w, FIX_START), 0);
  assert_int_equal(weather_check(&g_w, FIX_START + 7200), 0);
  assert_int_equal(weather_check(&g_w, FIX_START + 7201), -ESTALE);
  assert_int_equal(weather_check(&g_w, FIX_START - 7200), 0);
  assert_int_equal(weather_check(&g_w, FIX_START - 7201), -ESTALE);
}

/****************************************************************************
 * Name: test_source_offset
 *
 * Description:
 *   A forecast whose UTC offset no zone has is refused: west of UTC-12,
 *   east of UTC+14, or not in quarters of an hour (minutes given for
 *   seconds).  The system UI would take no chart in such a clock.
 ****************************************************************************/

static void test_source_offset(void **state)
{
  static const int32_t offsets[] =
  {
    -12 * 3600, -(9 * 3600 + 1800), 0, 20700, 14 * 3600,
    -12 * 3600 - 900, 14 * 3600 + 900, 345, 20701, -3601
  };

  size_t i;

  assert_int_equal(forecast(NULL, 0, 0), 0);
  g_w.zone[0] = '\0';
  for (i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++)
    {
      g_w.offset = offsets[i];
      g_w.date   = weather_date(&g_w, g_w.now.at);
      assert_int_equal(weather_check(&g_w, FIX_NOW), i < 5 ? 0 : -EBADMSG);
    }
}

/****************************************************************************
 * Name: test_source_search
 *
 * Description:
 *   A search's places, in the service's order, five at most: the name, the
 *   region and the country, the height, the position to a hundredth of a
 *   degree; what is missing, left out; one with no name or position,
 *   dropped; a long name cut at a whole letter.
 ****************************************************************************/

static void test_source_search(void **state)
{
  static const char answer[] =
    "{\"results\":["
    "{\"id\":1,\"name\":\"Exampleton\",\"latitude\":-12.33791,"
    "\"longitude\":-111.10502,\"elevation\":321.0,"
    "\"feature_code\":\"PPL\",\"country_code\":\"ZZ\",\"admin1_id\":2,"
    "\"timezone\":\"Etc/GMT-1\",\"population\":77,"
    "\"postcodes\":[\"00-001\",\"00-002\"],\"country_id\":3,"
    "\"country\":\"Testland\",\"admin1\":\"Mock Coast\","
    "\"admin2\":\"Sample District\"},"
    "{\"id\":4,\"name\":\"Nowhere\",\"country\":\"Testland\"},"
    "{\"id\":5,\"latitude\":1.0,\"longitude\":2.0},"
    "{\"id\":6,\"name\":\"Mockhaven\\u000a\",\"latitude\":0.004,"
    "\"longitude\":179.996,\"country\":\"Testland\"},"
    "{\"id\":7,\"name\":\"Sample Ridge\",\"latitude\":88.8,"
    "\"longitude\":-0.05,\"elevation\":9999,\"admin1\":\"Mock Hills\"},"
    "{\"id\":8,\"name\":\"L\xc5\x81\xc5\x81\xc5\x81\xc5\x81\xc5\x81"
    "\xc5\x81\xc5\x81\xc5\x81\xc5\x81\xc5\x81\xc5\x81\xc5\x81\xc5\x81"
    "\xc5\x81\xc5\x81\xc5\x81\xc5\x81\xc5\x81\xc5\x81\xc5\x81\xc5\x81"
    "\xc5\x81\xc5\x81\xc5\x81\xc5\x81\xc5\x81\",\"latitude\":3,"
    "\"longitude\":4},"
    "{\"id\":9,\"name\":\"Fifth\",\"latitude\":5,\"longitude\":6},"
    "{\"id\":10,\"name\":\"Sixth\",\"latitude\":7,\"longitude\":8}],"
    "\"generationtime_ms\":0.5}";

  FAR const struct weather_place_s *p = g_m.places;

  assert_int_equal(search(answer, 0), 0);
  assert_int_equal(g_m.count, WEATHER_MATCHES);
  assert_string_equal(p[0].name, "Exampleton");
  assert_string_equal(p[0].region, "Mock Coast, Testland");
  assert_int_equal(p[0].lat, -1234);
  assert_int_equal(p[0].lon, -11111);
  assert_int_equal(p[0].height, 321);

  assert_string_equal(p[1].name, "Mockhaven ");
  assert_string_equal(p[1].region, "Testland");
  assert_int_equal(p[1].lat, 0);
  assert_int_equal(p[1].lon, 18000);
  assert_int_equal(p[1].height, WEATHER_NO_HEIGHT);

  assert_string_equal(p[2].region, "Mock Hills");
  assert_int_equal(p[2].lon, -5);
  assert_int_equal(p[2].height, WEATHER_NO_HEIGHT);

  assert_int_equal(strlen(p[3].name), WEATHER_NAME_MAX - 2);
  assert_string_equal(p[3].region, "");
  assert_string_equal(p[4].name, "Fifth");

  assert_int_equal(search(answer, 1), 0);
  assert_int_equal(g_m.count, WEATHER_MATCHES);
}

/****************************************************************************
 * Name: test_source_search_none
 *
 * Description:
 *   Nothing found is an answer of no places, not a failure; a login page,
 *   another service's JSON, an error and half an answer are failures.
 ****************************************************************************/

static void test_source_search_none(void **state)
{
  assert_int_equal(search("{\"generationtime_ms\":0.088039}", 0), 0);
  assert_int_equal(g_m.count, 0);
  assert_int_equal(search("{\"results\":[]}", 0), 0);
  assert_int_equal(g_m.count, 0);

  assert_true(search("<html>Sign in</html>", 0) < 0);
  assert_int_equal(search("{\"login\":true}", 0), -EBADMSG);
  assert_int_equal(search("{\"error\":true,\"reason\":\"No\"}", 0),
                   -EBADMSG);
  assert_true(search("{\"results\":[{\"name\":\"Exampleton\","
                     "\"latitude\":1,\"longitude\":2}", 0) < 0);
}

/****************************************************************************
 * Name: test_source_table
 *
 * Description:
 *   The source by its id, the one in use for an id not known.
 ****************************************************************************/

static void test_source_table(void **state)
{
  assert_ptr_equal(weather_source(), &g_weather_openmeteo);
  assert_ptr_equal(weather_source_find(WEATHER_SOURCE_OPENMETEO),
                   &g_weather_openmeteo);
  assert_ptr_equal(weather_source_find(99), weather_source());
  assert_int_equal(g_s->nhosts, 2);
  assert_string_equal(g_s->credit, "Open-Meteo.com");
}

/****************************************************************************
 * Name: test_place_here
 *
 * Description:
 *   Here from a position of Location's: to a hundredth of a degree, no
 *   finer, and no height.
 ****************************************************************************/

static void test_place_here(void **state)
{
  struct weather_place_s place;

  weather_place_here(&place, -123456789, 1799999999);
  assert_int_equal(place.id, WEATHER_HERE);
  assert_int_equal(place.lat, -1235);
  assert_int_equal(place.lon, 18000);
  assert_int_equal(place.height, WEATHER_NO_HEIGHT);
  assert_string_equal(place.name, "");

  weather_place_here(&place, 49999, -50000);
  assert_int_equal(place.lat, 0);
  assert_int_equal(place.lon, -1);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_source_url),
    cmocka_unit_test(test_source_search_url),
    cmocka_unit_test(test_source_forecast),
    cmocka_unit_test(test_source_codes),
    cmocka_unit_test(test_source_missing),
    cmocka_unit_test(test_source_times),
    cmocka_unit_test(test_source_clocks_change),
    cmocka_unit_test(test_source_not_whole),
    cmocka_unit_test(test_source_not_ours),
    cmocka_unit_test(test_source_stale),
    cmocka_unit_test(test_source_offset),
    cmocka_unit_test(test_source_search),
    cmocka_unit_test(test_source_search_none),
    cmocka_unit_test(test_source_table),
    cmocka_unit_test(test_place_here)
  };

  return cmocka_run_group_tests_name("weather_source", tests, setup,
                                     teardown);
}
