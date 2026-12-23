/****************************************************************************
 * pnut-os/tests/unit/test_json.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* libpnut's JSON reader: every kind of value and its path, a document
 * split at every byte and into three at every pair of bytes, cut short
 * at every byte, malformed ones, parts nested deeper than a path (passed
 * over, and checked), keys and values past their buffers, escapes, UTF-8
 * good and bad, numbers, and a forecast's reply in Open-Meteo's shape
 * (every value in it invented: a place in the open sea, a made-up March)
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
#include <string.h>

#include <cmocka.h>

#include <pnut/json.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define HOURS     48
#define DAYS      10

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* What a forecast's reader keeps, as an app would */

struct forecast_s
{
  int32_t lat;                    /* Hundredths of a degree */
  int32_t lon;
  int32_t now_temp;               /* Tenths of a degree */
  char now_time[20];
  char hour_time[HOURS][20];
  int32_t hour_temp[HOURS];       /* Tenths */
  int32_t hour_prob[HOURS];       /* -1 for null */
  int hours;
  int probs;
  int32_t precip;                 /* Tenths of a mm, all hours' */
  int32_t codes;                  /* The hours' weather codes, summed */
  char day_time[DAYS][12];
  int32_t day_max[DAYS];
  int32_t day_min[DAYS];
  char sunrise[DAYS][20];
  int days;
  int units;                      /* Members of hourly_units */
  int values;                     /* Every value but objects and arrays */
  int containers;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* A forecast's reply in Open-Meteo's shape, 4,352 bytes: the current
 * weather, 48 hours, 10 days, each with its units; one hour's rain chance
 * null, as Open-Meteo sends a value it has not
 */

static const char g_forecast[] =
  "{\"latitude\":-30.5,\"longitude\":-125.25,\"generationtime_ms\":0.0712,\""
  "utc_offset_seconds\":0,\"timezone\":\"GMT\",\"timezone_abbreviation\":\"G"
  "MT\",\"elevation\":0.0,\"current_units\":{\"time\":\"iso8601\",\"interval"
  "\":\"seconds\",\"temperature_2m\":\"\302\260C\",\"apparent_temperature\":"
  "\"\302\260C\",\"is_day\":\"\",\"weather_code\":\"wmo code\",\"wind_speed_"
  "10m\":\"km/h\",\"wind_direction_10m\":\"\302\260\",\"wind_gusts_10m\":\"k"
  "m/h\"},\"current\":{\"time\":\"2026-03-14T09:45\",\"interval\":900,\"temp"
  "erature_2m\":17.4,\"apparent_temperature\":16.1,\"is_day\":1,\"weather_co"
  "de\":2,\"wind_speed_10m\":14.8,\"wind_direction_10m\":245,\"wind_gusts_10"
  "m\":27.0},\"hourly_units\":{\"time\":\"iso8601\",\"temperature_2m\":\""
  "\302\260C\",\"precipitation_probability\":\"%\",\"precipitation\":\"mm\","
  "\"weather_code\":\"wmo code\",\"wind_speed_10m\":\"km/h\",\"wind_gusts_10"
  "m\":\"km/h\",\"is_day\":\"\"},\"hourly\":{\"time\":[\"2026-03-14T00:00\","
  "\"2026-03-14T01:00\",\"2026-03-14T02:00\",\"2026-03-14T03:00\",\"2026-03-"
  "14T04:00\",\"2026-03-14T05:00\",\"2026-03-14T06:00\",\"2026-03-14T07:00\""
  ",\"2026-03-14T08:00\",\"2026-03-14T09:00\",\"2026-03-14T10:00\",\"2026-03"
  "-14T11:00\",\"2026-03-14T12:00\",\"2026-03-14T13:00\",\"2026-03-14T14:00"
  "\",\"2026-03-14T15:00\",\"2026-03-14T16:00\",\"2026-03-14T17:00\",\"2026-"
  "03-14T18:00\",\"2026-03-14T19:00\",\"2026-03-14T20:00\",\"2026-03-14T21:0"
  "0\",\"2026-03-14T22:00\",\"2026-03-14T23:00\",\"2026-03-15T00:00\",\"2026"
  "-03-15T01:00\",\"2026-03-15T02:00\",\"2026-03-15T03:00\",\"2026-03-15T04:"
  "00\",\"2026-03-15T05:00\",\"2026-03-15T06:00\",\"2026-03-15T07:00\",\"202"
  "6-03-15T08:00\",\"2026-03-15T09:00\",\"2026-03-15T10:00\",\"2026-03-15T11"
  ":00\",\"2026-03-15T12:00\",\"2026-03-15T13:00\",\"2026-03-15T14:00\",\"20"
  "26-03-15T15:00\",\"2026-03-15T16:00\",\"2026-03-15T17:00\",\"2026-03-15T1"
  "8:00\",\"2026-03-15T19:00\",\"2026-03-15T20:00\",\"2026-03-15T21:00\",\"2"
  "026-03-15T22:00\",\"2026-03-15T23:00\"],\"temperature_2m\":[10.8,9.9,9.4,"
  "9.3,9.6,9.8,10.9,12.2,13.7,15.4,16.6,18.1,19.4,20.5,21.2,21.0,20.9,20.4,1"
  "9.5,18.4,16.6,15.1,13.6,12.3,11.2,9.8,9.3,9.2,9.5,10.2,10.8,12.1,13.6,15."
  "3,17.0,18.0,19.3,20.4,21.1,21.4,-2.5,20.3,19.4,18.3,17.0,15.0,13.5,12.2],"
  "\"precipitation_probability\":[0,7,14,21,28,35,42,49,56,63,70,77,84,91,98"
  ",5,12,19,26,33,40,47,54,61,68,75,82,89,96,3,null,17,24,31,38,45,52,59,66,"
  "73,80,87,94,1,8,15,22,29],\"precipitation\":[0.0,0.0,0.0,0.0,0.1,0.0,0.0,"
  "0.0,0.2,0.0,0.0,0.0,0.3,0.0,0.0,0.0,0.4,0.0,0.0,0.0,0.5,0.0,0.0,0.0,0.6,0"
  ".0,0.0,0.0,0.7,0.0,0.0,0.0,0.8,0.0,0.0,0.0,0.9,0.0,0.0,0.0,1.0,0.0,0.0,0."
  "0,0.0,0.0,0.0,0.0],\"weather_code\":[0,1,2,3,45,61,80,95,0,1,2,3,45,61,80"
  ",95,0,1,2,3,45,61,80,95,0,1,2,3,45,61,80,95,0,1,2,3,45,61,80,95,0,1,2,3,4"
  "5,61,80,95],\"wind_speed_10m\":[8.0,9.3,10.6,11.9,13.2,14.5,15.8,17.1,18."
  "4,8.0,9.3,10.6,11.9,13.2,14.5,15.8,17.1,18.4,8.0,9.3,10.6,11.9,13.2,14.5,"
  "15.8,17.1,18.4,8.0,9.3,10.6,11.9,13.2,14.5,15.8,17.1,18.4,8.0,9.3,10.6,11"
  ".9,13.2,14.5,15.8,17.1,18.4,8.0,9.3,10.6],\"wind_gusts_10m\":[14.4,16.7,1"
  "9.1,21.4,23.8,26.1,28.4,30.8,33.1,14.4,16.7,19.1,21.4,23.8,26.1,28.4,30.8"
  ",33.1,14.4,16.7,19.1,21.4,23.8,26.1,28.4,30.8,33.1,14.4,16.7,19.1,21.4,23"
  ".8,26.1,28.4,30.8,33.1,14.4,16.7,19.1,21.4,23.8,26.1,28.4,30.8,33.1,14.4,"
  "16.7,19.1],\"is_day\":[0,0,0,0,0,0,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0,0,0,0,0,"
  "0,0,0,0,0,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0,0,0,0]},\"daily_units\":{\"time\""
  ":\"iso8601\",\"weather_code\":\"wmo code\",\"temperature_2m_max\":\""
  "\302\260C\",\"temperature_2m_min\":\"\302\260C\",\"precipitation_sum\":\""
  "mm\",\"precipitation_probability_max\":\"%\",\"wind_speed_10m_max\":\"km/"
  "h\",\"wind_gusts_10m_max\":\"km/h\",\"sunrise\":\"iso8601\",\"sunset\":\""
  "iso8601\"},\"daily\":{\"time\":[\"2026-03-14\",\"2026-03-15\",\"2026-03-1"
  "6\",\"2026-03-17\",\"2026-03-18\",\"2026-03-19\",\"2026-03-20\",\"2026-03"
  "-21\",\"2026-03-22\",\"2026-03-23\"],\"weather_code\":[2,3,61,80,0,1,95,7"
  "1,45,51],\"temperature_2m_max\":[18.0,19.5,21.0,22.5,18.0,19.5,21.0,22.5,"
  "18.0,19.5],\"temperature_2m_min\":[9.0,9.7,10.4,9.0,9.7,10.4,9.0,9.7,10.4"
  ",9.0],\"precipitation_sum\":[0.0,1.2,2.4,3.6,4.8,0.0,1.2,2.4,3.6,4.8],\"p"
  "recipitation_probability_max\":[0,13,26,39,52,65,78,91,4,17],\"wind_speed"
  "_10m_max\":[14.0,14.9,15.8,16.7,17.6,18.5,19.4,20.3,21.2,22.1],\"wind_gus"
  "ts_10m_max\":[26.6,28.3,30.0,31.7,33.4,35.1,36.9,38.6,40.3,42.0],\"sunris"
  "e\":[\"2026-03-14T06:41\",\"2026-03-15T06:40\",\"2026-03-16T06:39\",\"202"
  "6-03-17T06:38\",\"2026-03-18T06:37\",\"2026-03-19T06:36\",\"2026-03-20T06"
  ":35\",\"2026-03-21T06:34\",\"2026-03-22T06:33\",\"2026-03-23T06:32\"],\"s"
  "unset\":[\"2026-03-14T18:32\",\"2026-03-15T18:33\",\"2026-03-16T18:34\","
  "\"2026-03-17T18:35\",\"2026-03-18T18:36\",\"2026-03-19T18:37\",\"2026-03-"
  "20T18:38\",\"2026-03-21T18:39\",\"2026-03-22T18:40\",\"2026-03-23T18:41\""
  "]}}";
/* Every kind of value, escapes, a surrogate pair, UTF-8 written raw,
 * nesting: for the splits and the cuts
 */

static const char g_small[] =
  "{\"k\\u00e9y\":[\"\\ud83d\\udcfb \\u20AC\\\"\\\\\\/\\n\",-12.5e+3,0,"
  "true,false,null,\"\305\274\303\263\305\202\342\202\254\360\237\230\200\","
  "{}, [ 1 ,2]],\"n\" : {\"x\":[ ]}}";

/* Parts nested deeper than a path before, between and after values at its
 * last level, and a value after them all
 */

static const char g_deep[] =
  "{\"a\":[{\"b\":[{\"c\":[{\"d\":[[{\"x\":\"]}\\\"\\ud83d\\udcfb\305\274\","
  "\"y\":[-1.5e3,[ ]],\"z\":{}},\"s\" ,null],1,{\"k\":[true,{\"q\":[[0]]}]}"
  ",\"two\",[ ],{\"f\":false}],\"e\":3}]}]}],\"n\":\"end\"}";

static struct pnut_json_s g_json;
static char g_trace[65536];
static char g_want[65536];
static size_t g_tlen;
static int g_events;
static int g_stop_at;
static char g_values[16][PNUT_JSON_VALUE_MAX];
static int g_nvalues;
static const char *g_pattern;
static int g_matches;
static char g_big[120000];
static struct forecast_s g_fc;
static struct forecast_s g_fc_want;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Strictly UTF-8: no overlong forms, no surrogates, nothing past
 * U+10FFFF
 */

static bool valid_utf8(FAR const char *s, size_t len)
{
  FAR const uint8_t *p = (FAR const uint8_t *)s;
  FAR const uint8_t *end = p + len;
  uint32_t code;
  int follow;
  int n;

  while (p < end)
    {
      if (*p < 0x80)
        {
          p++;
          continue;
        }

      if (*p >= 0xc2 && *p <= 0xdf)
        {
          follow = 1;
        }
      else if (*p >= 0xe0 && *p <= 0xef)
        {
          follow = 2;
        }
      else if (*p >= 0xf0 && *p <= 0xf4)
        {
          follow = 3;
        }
      else
        {
          return false;
        }

      code = *p++ & (0x3f >> follow);
      if (end - p < follow)
        {
          return false;
        }

      for (n = follow; n > 0; n--, p++)
        {
          if ((*p & 0xc0) != 0x80)
            {
              return false;
            }

          code = (code << 6) | (*p & 0x3f);
        }

      if ((follow == 2 && code < 0x800) || (follow == 3 && code < 0x10000) ||
          code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff))
        {
          return false;
        }
    }

  return true;
}

static void trace(FAR const char *fmt, ...)
{
  va_list ap;
  int n;

  va_start(ap, fmt);
  n = vsnprintf(g_trace + g_tlen, sizeof(g_trace) - g_tlen, fmt, ap);
  va_end(ap);
  assert_true(n >= 0 && (size_t)n < sizeof(g_trace) - g_tlen);
  g_tlen += n;
}

/* An event as a line: its path, then { [ } ], or the value's kind (s, n,
 * T, F, Z) and its text, control characters as \xNN; "~" for a cut
 */

static int record(FAR void *arg, FAR const struct pnut_json_s *json,
                  enum pnut_json_event_e event)
{
  FAR const struct pnut_json_level_s *level;
  size_t i;
  int n;

  g_events++;
  for (n = 0; n < json->depth; n++)
    {
      level = &json->path[n];
      if (level->array)
        {
          trace("/#%u", (unsigned int)level->index);
        }
      else
        {
          assert_int_equal(strlen(level->key), level->keylen);
          assert_true(valid_utf8(level->key, level->keylen));
          trace("/%s%s", level->key, level->cut ? "~" : "");
        }
    }

  if (g_pattern != NULL && pnut_json_match(json, g_pattern))
    {
      g_matches++;
    }

  if (event != PNUT_JSON_VALUE)
    {
      assert_true(json->type == PNUT_JSON_OBJECT ||
                  json->type == PNUT_JSON_ARRAY);
      assert_int_equal(json->len, 0);
      trace(" %c%s\n", json->type == PNUT_JSON_ARRAY ?
                       (event == PNUT_JSON_BEGIN ? '[' : ']') :
                       (event == PNUT_JSON_BEGIN ? '{' : '}'),
            json->cut ? "~" : "");
    }
  else
    {
      assert_true(json->type >= PNUT_JSON_STRING &&
                  json->type <= PNUT_JSON_NULL);
      assert_int_equal(strlen(json->value), json->len);
      assert_true(valid_utf8(json->value, json->len));
      trace(" %c ", " snTFZ"[json->type]);
      for (i = 0; i < json->len; i++)
        {
          if ((uint8_t)json->value[i] < 0x20)
            {
              trace("\\x%02x", (uint8_t)json->value[i]);
            }
          else
            {
              trace("%c", json->value[i]);
            }
        }

      trace("%s\n", json->cut ? "~" : "");
      if (json->type == PNUT_JSON_STRING && g_nvalues < 16)
        {
          strcpy(g_values[g_nvalues++], json->value);
        }
    }

  return g_stop_at > 0 && g_events == g_stop_at ? -ECANCELED : 0;
}

/* Read len bytes in pieces of the given size: the last feed's result,
 * and in *fin pnut_json_finish()'s
 */

static int parse(FAR const char *doc, size_t len, size_t piece,
                 FAR int *fin)
{
  size_t at;
  size_t n;
  int ret = 0;

  g_tlen = 0;
  g_trace[0] = '\0';
  g_events = 0;
  g_nvalues = 0;
  g_matches = 0;
  pnut_json_init(&g_json, record, NULL);
  for (at = 0; at < len && ret == 0; at += n)
    {
      n = len - at < piece ? len - at : piece;
      ret = pnut_json_feed(&g_json, doc + at, n);
    }

  *fin = pnut_json_finish(&g_json);
  return ret;
}

/* A document's outcome: the error, or OK */

static int outcome(FAR const char *doc)
{
  int fin;
  int ret;

  ret = parse(doc, strlen(doc), 3, &fin);
  if (ret < 0)
    {
      assert_int_equal(fin, ret);
      return ret;
    }

  if (ret == 1)
    {
      assert_int_equal(fin, OK);
    }

  return fin;
}

/* A document split in two at every byte, in three at every pair: the
 * events in g_want each time
 */

static void check_splits(FAR const char *doc, size_t len)
{
  size_t i;
  size_t j;
  int ret;

  for (i = 1; i < len; i++)
    {
      for (j = i; j < len; j++)
        {
          g_tlen = 0;
          g_trace[0] = '\0';
          pnut_json_init(&g_json, record, NULL);
          assert_int_equal(pnut_json_feed(&g_json, doc, i), 0);
          ret = pnut_json_feed(&g_json, doc + i, j - i);
          assert_int_equal(ret, 0);
          ret = pnut_json_feed(&g_json, doc + j, len - j);
          assert_int_equal(ret, 1);
          assert_int_equal(pnut_json_finish(&g_json), OK);
          assert_string_equal(g_trace, g_want);
        }
    }
}

/* In g_big, what is inside lists nested in one another: its length */

static size_t nest(int depth, FAR const char *inside)
{
  size_t len = strlen(inside);

  memset(g_big, '[', depth);
  memcpy(g_big + depth, inside, len);
  memset(g_big + depth + len, ']', depth);
  return 2 * depth + len;
}

/* So many zeros: NuttX's printf() never ends a number padded past 255 */

static FAR const char *zeros(size_t n)
{
  static char buf[301];

  assert_true(n < sizeof(buf));
  memset(buf, '0', n);
  buf[n] = '\0';
  return buf;
}

static void test_json_types(void **state)
{
  static const char doc[] =
    "{\"s\":\"a\",\"n\":-1.5e3,\"t\":true,\"f\":false,\"z\":null,"
    "\"o\":{},\"a\":[]}";
  int fin;

  assert_int_equal(parse(doc, sizeof(doc) - 1, 100, &fin), 1);
  assert_int_equal(fin, OK);
  assert_string_equal(g_trace,
                      " {\n"
                      "/s s a\n"
                      "/n n -1.5e3\n"
                      "/t T true\n"
                      "/f F false\n"
                      "/z Z null\n"
                      "/o {\n"
                      "/o }\n"
                      "/a [\n"
                      "/a ]\n"
                      " }\n");
}

/* Paths through arrays and objects; spaces anywhere between; what comes
 * after the top value is not read
 */

static void test_json_paths(void **state)
{
  static const char doc[] =
    " \t\r\n[ {\"a\" :[1, [2 ]] ,\"b\":{ \"c\":\"d\"}\n},3 ] trailing {";
  int fin;

  assert_int_equal(parse(doc, sizeof(doc) - 1, 5, &fin), 1);
  assert_int_equal(fin, OK);
  assert_string_equal(g_trace,
                      " [\n"
                      "/#0 {\n"
                      "/#0/a [\n"
                      "/#0/a/#0 n 1\n"
                      "/#0/a/#1 [\n"
                      "/#0/a/#1/#0 n 2\n"
                      "/#0/a/#1 ]\n"
                      "/#0/a ]\n"
                      "/#0/b {\n"
                      "/#0/b/c s d\n"
                      "/#0/b }\n"
                      "/#0 }\n"
                      "/#1 n 3\n"
                      " ]\n");

  /* A top value that is not an object or an array */

  assert_int_equal(parse("\"x\"", 3, 1, &fin), 1);
  assert_string_equal(g_trace, " s x\n");
  assert_int_equal(parse("  false ", 8, 1, &fin), 1);
  assert_string_equal(g_trace, " F false\n");

  /* A number at the top ends with the bytes */

  assert_int_equal(parse("42", 2, 1, &fin), 0);
  assert_int_equal(fin, OK);
  assert_string_equal(g_trace, " n 42\n");
  assert_int_equal(parse("42 ", 3, 1, &fin), 1);
  assert_string_equal(g_trace, " n 42\n");
  assert_int_equal(parse("-", 1, 1, &fin), 0);
  assert_int_equal(fin, -EPROTO);
  assert_string_equal(g_trace, "");

  /* A byte order mark before it */

  assert_int_equal(parse("\357\273\277 [1]", 7, 1, &fin), 1);
  assert_string_equal(g_trace, " [\n/#0 n 1\n ]\n");
}

/* Split in two at every byte, in three at every pair, a byte at a time:
 * the same events
 */

static void test_json_chunks(void **state)
{
  size_t len = sizeof(g_small) - 1;
  int fin;

  assert_int_equal(parse(g_small, len, len, &fin), 1);
  assert_int_equal(fin, OK);
  assert_string_equal(g_trace,
                      " {\n"
                      "/k\303\251y [\n"
                      "/k\303\251y/#0 s \360\237\223\273 \342\202\254\"\\/"
                      "\\x0a\n"
                      "/k\303\251y/#1 n -12.5e+3\n"
                      "/k\303\251y/#2 n 0\n"
                      "/k\303\251y/#3 T true\n"
                      "/k\303\251y/#4 F false\n"
                      "/k\303\251y/#5 Z null\n"
                      "/k\303\251y/#6 s \305\274\303\263\305\202\342\202\254"
                      "\360\237\230\200\n"
                      "/k\303\251y/#7 {\n"
                      "/k\303\251y/#7 }\n"
                      "/k\303\251y/#8 [\n"
                      "/k\303\251y/#8/#0 n 1\n"
                      "/k\303\251y/#8/#1 n 2\n"
                      "/k\303\251y/#8 ]\n"
                      "/k\303\251y ]\n"
                      "/n {\n"
                      "/n/x [\n"
                      "/n/x ]\n"
                      "/n }\n"
                      " }\n");
  strcpy(g_want, g_trace);

  assert_int_equal(parse(g_small, len, 1, &fin), 1);
  assert_string_equal(g_trace, g_want);

  check_splits(g_small, len);
}

/* Cut short at every byte: more wanted, never an error, and the events
 * before the cut those of the whole; then finish says it was cut
 */

static void test_json_truncated(void **state)
{
  FAR const char *docs[3];
  size_t lens[3];
  size_t at;
  int fin;
  int d;

  docs[0] = g_small;
  lens[0] = sizeof(g_small) - 1;
  docs[1] = g_forecast;
  lens[1] = sizeof(g_forecast) - 1;
  docs[2] = g_deep;
  lens[2] = sizeof(g_deep) - 1;

  for (d = 0; d < 3; d++)
    {
      assert_int_equal(parse(docs[d], lens[d], lens[d], &fin), 1);
      strcpy(g_want, g_trace);
      for (at = 0; at < lens[d]; at++)
        {
          assert_int_equal(parse(docs[d], at, 61, &fin), 0);
          assert_int_equal(fin, -EPROTO);
          assert_true(g_tlen < strlen(g_want));
          assert_memory_equal(g_trace, g_want, g_tlen);
        }
    }
}

static void test_json_malformed(void **state)
{
  static const char * const bad[] =
  {
    "", "   ", "{", "[", "]", "}", ",", ":", "{\"a\" 1}", "{\"a\":1,}",
    "{,\"a\":1}", "{\"a\":1 \"b\":2}", "[1 2]", "[1,]", "[,1]", "[1,,2]",
    "{\"a\":1]", "[1}", "{1:2}", "{\"a\"}", "{\"a\":}", "{\"a\",1}",
    "[01]", "[-01]", "[1.]", "[.5]", "[-]", "[-a]", "[1e]", "[1e+]",
    "[+1]", "[1.5.2]", "[0x10]", "[1e5.0]", "[tru]", "[nul]", "[truex]",
    "[True]", "[12abc]", "[\"\\x\"]", "[\"\\u12g4\"]", "[\"\\u12\"]",
    "[\"\\U0041\"]", "[\"a\tb\"]", "[\"a\nb\"]", "[\"\001\"]",
    "[\"\037\"]", "[\"abc",
    "[\"abc\\", "\"abc", "nul", "-", "1.", "'a'", "[\"a\"b]",
    "\357\273[1]", " \357\273\277[1]", "\357\273\277\357\273\277[]",
    NULL
  };

  static const char * const good[] =
  {
    "[]", "{}", "  42  ", "42", "\"s\"", "true", "null", "-0", "0e0",
    "-0.0E-0", "[1]x", "12abc", "{\"\":\"\"}", "[[],{},[{}]]",
    "\357\273\277{}", "[\"\\u0041\\/\"]", "[\"\\uFFFF\\uffff\"]", "\"\177\"",
    NULL
  };

  int fin;
  int i;

  for (i = 0; bad[i] != NULL; i++)
    {
      if (outcome(bad[i]) != -EPROTO)
        {
          fail_msg("not refused: %s", bad[i]);
        }
    }

  for (i = 0; good[i] != NULL; i++)
    {
      if (outcome(good[i]) != OK)
        {
          fail_msg("refused: %s", good[i]);
        }
    }

  /* An error stays: nothing more is read */

  assert_int_equal(parse("[1,]", 4, 4, &fin), -EPROTO);
  assert_int_equal(g_events, 2);
  assert_int_equal(pnut_json_feed(&g_json, "[2]", 3), -EPROTO);
  assert_int_equal(pnut_json_finish(&g_json), -EPROTO);
  assert_int_equal(g_events, 2);

  /* What came before the error was given */

  assert_int_equal(parse("[\"ok\",{\"a\":tru}", 15, 2, &fin), -EPROTO);
  assert_string_equal(g_trace, " [\n/#0 s ok\n/#1 {\n");
}

/* A path of PNUT_JSON_DEPTH levels, and an object or an array there given
 * with nothing between its beginning and its end; below it,
 * PNUT_JSON_SKIP levels and no more
 */

static void test_json_depth(void **state)
{
  size_t len;
  int fin;

  len = nest(PNUT_JSON_DEPTH, "1");
  g_pattern = "#/#/#/#/#/#/#/#";
  assert_int_equal(parse(g_big, len, 3, &fin), 1);
  assert_int_equal(g_matches, 1);
  assert_int_equal(g_events, 2 * PNUT_JSON_DEPTH + 1);

  /* One more: the deepest list's beginning and end, marked cut, and not
   * the value in it
   */

  len = nest(PNUT_JSON_DEPTH + 1, "1");
  assert_int_equal(parse(g_big, len, 3, &fin), 1);
  assert_int_equal(fin, OK);
  assert_int_equal(g_matches, 2);
  assert_int_equal(g_events, 2 * PNUT_JSON_DEPTH + 2);
  assert_non_null(strstr(g_trace,
                         "/#0/#0/#0/#0/#0/#0/#0/#0 [\n"
                         "/#0/#0/#0/#0/#0/#0/#0/#0 ]~\n"
                         "/#0/#0/#0/#0/#0/#0/#0 ]\n"));

  /* With nothing in it, not marked; nor is one cut that a value cut
   * comes before
   */

  len = nest(PNUT_JSON_DEPTH + 1, "");
  assert_int_equal(parse(g_big, len, 3, &fin), 1);
  assert_int_equal(g_events, 2 * PNUT_JSON_DEPTH + 2);
  assert_null(strstr(g_trace, "~"));

  snprintf(g_want, sizeof(g_want), "\"%s\",{ },[[]],[\n]", zeros(300));
  len = nest(PNUT_JSON_DEPTH, g_want);
  assert_int_equal(parse(g_big, len, 3, &fin), 1);
  assert_non_null(strstr(g_trace,
                         "0~\n"
                         "/#0/#0/#0/#0/#0/#0/#0/#1 {\n"
                         "/#0/#0/#0/#0/#0/#0/#0/#1 }\n"
                         "/#0/#0/#0/#0/#0/#0/#0/#2 [\n"
                         "/#0/#0/#0/#0/#0/#0/#0/#2 ]~\n"
                         "/#0/#0/#0/#0/#0/#0/#0/#3 [\n"
                         "/#0/#0/#0/#0/#0/#0/#0/#3 ]\n"));
  g_pattern = NULL;

  /* As deep as it reads, and one more */

  len = nest(PNUT_JSON_DEPTH + PNUT_JSON_SKIP, "1");
  assert_int_equal(parse(g_big, len, 3, &fin), 1);
  assert_int_equal(fin, OK);
  assert_int_equal(g_events, 2 * PNUT_JSON_DEPTH + 2);

  len = nest(PNUT_JSON_DEPTH + PNUT_JSON_SKIP + 1, "1");
  assert_int_equal(parse(g_big, len, 3, &fin), -E2BIG);
  assert_int_equal(fin, -E2BIG);
  assert_int_equal(g_events, PNUT_JSON_DEPTH + 1);
  assert_int_equal(g_json.depth, PNUT_JSON_DEPTH);

  memset(g_big, '[', 100000);
  assert_int_equal(parse(g_big, 100000, 4096, &fin), -E2BIG);
}

/* Parts deeper than a path before, between and after the values wanted:
 * passed over, the rest whole, however the document is split
 */

static void test_json_skip(void **state)
{
  size_t len = sizeof(g_deep) - 1;
  int fin;

  assert_int_equal(parse(g_deep, len, len, &fin), 1);
  assert_int_equal(fin, OK);
  assert_string_equal(g_trace,
                      " {\n"
                      "/a [\n"
                      "/a/#0 {\n"
                      "/a/#0/b [\n"
                      "/a/#0/b/#0 {\n"
                      "/a/#0/b/#0/c [\n"
                      "/a/#0/b/#0/c/#0 {\n"
                      "/a/#0/b/#0/c/#0/d [\n"
                      "/a/#0/b/#0/c/#0/d/#0 [\n"
                      "/a/#0/b/#0/c/#0/d/#0 ]~\n"
                      "/a/#0/b/#0/c/#0/d/#1 n 1\n"
                      "/a/#0/b/#0/c/#0/d/#2 {\n"
                      "/a/#0/b/#0/c/#0/d/#2 }~\n"
                      "/a/#0/b/#0/c/#0/d/#3 s two\n"
                      "/a/#0/b/#0/c/#0/d/#4 [\n"
                      "/a/#0/b/#0/c/#0/d/#4 ]\n"
                      "/a/#0/b/#0/c/#0/d/#5 {\n"
                      "/a/#0/b/#0/c/#0/d/#5 }~\n"
                      "/a/#0/b/#0/c/#0/d ]\n"
                      "/a/#0/b/#0/c/#0/e n 3\n"
                      "/a/#0/b/#0/c/#0 }\n"
                      "/a/#0/b/#0/c ]\n"
                      "/a/#0/b/#0 }\n"
                      "/a/#0/b ]\n"
                      "/a/#0 }\n"
                      "/a ]\n"
                      "/n s end\n"
                      " }\n");
  strcpy(g_want, g_trace);
  assert_int_equal(parse(g_deep, len, 1, &fin), 1);
  assert_string_equal(g_trace, g_want);
  check_splits(g_deep, len);

  /* A key and a string past their buffers there leave the path as it
   * was
   */

  len = sprintf(g_big, "{\"k\":[[[[[[[{\"%040d\":\"%s\"}],\"in\"]]]]]],"
                       "\"m\":\"out\"}", 0, zeros(300));
  assert_int_equal(parse(g_big, len, 7, &fin), 1);
  assert_int_equal(g_nvalues, 2);
  assert_non_null(strstr(g_trace,
                         "/k/#0/#0/#0/#0/#0/#0/#0 {\n"
                         "/k/#0/#0/#0/#0/#0/#0/#0 }~\n"
                         "/k/#0/#0/#0/#0/#0/#0 ]\n"
                         "/k/#0/#0/#0/#0/#0/#1 s in\n"));
  assert_non_null(strstr(g_trace, "/m s out\n }\n"));

  /* So do its keys when the path's last level is an object's member */

  len = sprintf(g_big, "[[[[[[[{\"last\":{\"in\":{\"%040d\":1},\"b\":2},"
                       "\"next\":3}]]]]]]]", 0);
  assert_int_equal(parse(g_big, len, 7, &fin), 1);
  assert_non_null(strstr(g_trace,
                         "/#0/#0/#0/#0/#0/#0/#0/last {\n"
                         "/#0/#0/#0/#0/#0/#0/#0/last }~\n"
                         "/#0/#0/#0/#0/#0/#0/#0/next n 3\n"));
}

/* What is passed over is checked as the rest is: every malformed value,
 * and each bracket closed by the other kind's, at every level
 */

static void test_json_skip_malformed(void **state)
{
  static const char * const bad[] =
  {
    "[1 2]", "[1,]", "[,1]", "[1,,2]", "{\"a\" 1}", "{\"a\":1,}", "{1:2}",
    "{\"a\"}", "{\"a\":}", "{\"a\",1}", "{\"a\":1 \"b\":2}", "{,\"a\":1}",
    "[01]", "[1.]", "[-]", "[1e+]", "[12abc]", "[tru]", "[truex]",
    "[\"\\x\"]", "[\"\\u12g4\"]", "[\"a\nb\"]", "{\"a\tb\":1}", "[1}",
    "{\"a\":1]", "[}", "{]", "[{\"a\":[1}]]", "[:]", "['a']",
    NULL
  };

  static const char * const good[] =
  {
    "[1,2]", "{\"a\":1,\"b\":2}", "[\"]\",\"}\",\"\\\"]\"]",
    "{\"]}\":\"{[\"}",
    "[-0.5E-3,true,false,null]", "[{},[],{\"\":[{}]}]", " [ ] , { } ",
    "[\"\377\",\"\\ud800\"]", NULL
  };

  char kinds[PNUT_JSON_DEPTH + PNUT_JSON_SKIP];
  size_t open;
  size_t len;
  int depth = sizeof(kinds);
  int fin;
  int i;

  for (i = 0; bad[i] != NULL; i++)
    {
      len = nest(PNUT_JSON_DEPTH, bad[i]);
      if (parse(g_big, len, 3, &fin) != -EPROTO || fin != -EPROTO)
        {
          fail_msg("not refused: %s", bad[i]);
        }
    }

  for (i = 0; good[i] != NULL; i++)
    {
      len = nest(PNUT_JSON_DEPTH, good[i]);
      if (parse(g_big, len, 3, &fin) != 1 || fin != OK)
        {
          fail_msg("refused: %s", good[i]);
        }
    }

  /* As deep as it reads, objects and arrays in no regular order */

  for (open = 0, i = 0; i < depth; i++)
    {
      kinds[i] = (i * i / 3 + i / 7) % 2 != 0 ? '[' : '{';
      open += sprintf(g_big + open, "%s", kinds[i] == '[' ? "[" : "{\"a\":");
    }

  g_big[open++] = '0';
  for (len = open, i = depth - 1; i >= 0; i--)
    {
      g_big[len++] = kinds[i] == '[' ? ']' : '}';
    }

  assert_int_equal(parse(g_big, len, 11, &fin), 1);
  assert_int_equal(g_events, 2 * PNUT_JSON_DEPTH + 2);

  for (i = 0; i < depth; i++)
    {
      g_big[open + i] ^= ']' ^ '}';
      assert_int_equal(parse(g_big, len, 11, &fin), -EPROTO);
      g_big[open + i] ^= ']' ^ '}';
    }
}

/* Keys and values past their buffers: cut at a whole character, marked,
 * read on
 */

static void test_json_long(void **state)
{
  size_t len;
  int fin;
  int i;

  /* A key of 31 bytes fits; one of 32 is cut, matched only by "*" */

  len = sprintf(g_big, "{\"%031d\":1,\"%032d\":2}", 0, 0);
  g_pattern = "*";
  assert_int_equal(parse(g_big, len, 5, &fin), 1);
  assert_int_equal(g_matches, 2);
  assert_string_equal(g_trace,
                      " {\n"
                      "/0000000000000000000000000000000 n 1\n"
                      "/0000000000000000000000000000000~ n 2\n"
                      " }\n");
  g_pattern = "0000000000000000000000000000000";
  parse(g_big, len, 5, &fin);
  assert_int_equal(g_matches, 1);

  /* A cut key leaves the next one, shorter, whole */

  len = sprintf(g_big, "{\"%040d\":1,\"b\":2}", 0);
  g_pattern = "b";
  assert_int_equal(parse(g_big, len, 5, &fin), 1);
  assert_int_equal(g_matches, 1);
  assert_non_null(strstr(g_trace, "~ n 1\n/b n 2\n"));
  g_pattern = NULL;

  /* Once cut, nothing more, not even a shorter character that fits */

  len = sprintf(g_big, "{\"%030d\305\274a\":\"%0254d\342\202\254b\"}", 0,
                0);
  assert_int_equal(parse(g_big, len, 5, &fin), 1);
  assert_int_equal(g_nvalues, 1);
  assert_int_equal(strlen(g_values[0]), 254);
  assert_non_null(strstr(g_trace, "/000000000000000000000000000000~ s 0"));
  assert_non_null(strstr(g_trace, "0~\n }"));

  /* Values of 255 bytes, and 256: strings, and numbers */

  for (len = 0, i = 0; i < 4; i++)
    {
      g_big[len++] = i == 0 ? '[' : ',';
      if (i < 2)
        {
          g_big[len++] = '"';
          memset(g_big + len, 'v', 255 + i);
          len += 255 + i;
          g_big[len++] = '"';
        }
      else
        {
          g_big[len++] = '9';
          memset(g_big + len, '0', 254 + i - 2);
          len += 254 + i - 2;
        }
    }

  g_big[len++] = ']';
  assert_int_equal(parse(g_big, len, 64, &fin), 1);
  assert_int_equal(g_nvalues, 2);
  assert_int_equal(strlen(g_values[0]), 255);
  assert_int_equal(strlen(g_values[1]), 255);
  assert_int_equal(strlen(g_trace), 4 + 4 * (6 + 255 + 1) + 2 + 2);
  assert_non_null(strstr(g_trace, "v\n/#1 s v"));
  assert_non_null(strstr(g_trace, "v~\n/#2 n 9"));
  assert_non_null(strstr(g_trace, "0\n/#3 n 9"));
  assert_non_null(strstr(g_trace, "0~\n ]"));

  /* Characters of 2, 3 and 4 bytes, raw and escaped, never split */

  len = sprintf(g_big, "[\"");
  for (i = 0; i < 200; i++)
    {
      len += sprintf(g_big + len, "\305\274");
    }

  len += sprintf(g_big + len, "\",\"");
  for (i = 0; i < 100; i++)
    {
      len += sprintf(g_big + len, "\\u20ac");
    }

  len += sprintf(g_big + len, "\",\"");
  for (i = 0; i < 100; i++)
    {
      len += sprintf(g_big + len, "\\ud83d\\ude00");
    }

  len += sprintf(g_big + len, "\"]");
  assert_int_equal(parse(g_big, len, 13, &fin), 1);
  assert_int_equal(g_nvalues, 3);
  assert_int_equal(strlen(g_values[0]), 254);
  assert_int_equal(strlen(g_values[1]), 255);
  assert_int_equal(strlen(g_values[2]), 252);
  assert_non_null(strstr(g_trace, "\305\274~\n/#1"));

  /* A string of 100,000 bytes: read through, the next value whole */

  g_big[0] = '[';
  g_big[1] = '"';
  memset(g_big + 2, 'x', 100000);
  len = 100002 + sprintf(g_big + 100002, "\",\"next\"]");
  assert_int_equal(parse(g_big, len, 1460, &fin), 1);
  assert_int_equal(g_nvalues, 2);
  assert_int_equal(strlen(g_values[0]), PNUT_JSON_VALUE_MAX - 1);
  assert_string_equal(g_values[1], "next");
}

static void test_json_escapes(void **state)
{
  static const char doc[] =
    "[\"\\\"\\\\\\/\\b\\f\\n\\r\\t\",\"\\u00e9\\u20AC\\ud83d\\udcfb\","
    "\"a\\ud83db\",\"\\udcfbc\",\"\\ud800\\ud83d\\udcfb\",\"x\\ud800\","
    "\"\\u0000\",\"\\ud83d\\n\",\"\\uD83D\\uDE00\",\"\\ud83d\\ud83d\","
    "\"\\ud83d\305\274\"]";
  int fin;

  assert_int_equal(parse(doc, sizeof(doc) - 1, 2, &fin), 1);
  assert_int_equal(g_nvalues, 11);
  assert_string_equal(g_values[0], "\"\\/\b\f\n\r\t");
  assert_string_equal(g_values[1], "\303\251\342\202\254\360\237\223\273");
  assert_string_equal(g_values[2], "a\357\277\275b");
  assert_string_equal(g_values[3], "\357\277\275c");
  assert_string_equal(g_values[4], "\357\277\275\360\237\223\273");
  assert_string_equal(g_values[5], "x\357\277\275");
  assert_string_equal(g_values[6], "\357\277\275");
  assert_string_equal(g_values[7], "\357\277\275\n");
  assert_string_equal(g_values[8], "\360\237\230\200");
  assert_string_equal(g_values[9], "\357\277\275\357\277\275");
  assert_string_equal(g_values[10], "\357\277\275\305\274");

  /* In a key, the same */

  assert_int_equal(parse("{\"\\u0041\\ud83d\\udcfb\":0}", 24, 1, &fin),
                   1);
  assert_string_equal(g_trace, " {\n/A\360\237\223\273 n 0\n }\n");
}

/* UTF-8 as written: kept when whole and good, U+FFFD for each piece that
 * is not
 */

static void test_json_utf8(void **state)
{
  static const char doc[] =
    "[\"\305\274\303\263\305\202w \342\202\254\360\237\230\200\","
    "\"a\200b\",\"\300\257\",\"\340\200\257\",\"\355\240\200\","
    "\"\364\220\200\200\",\"\365\",\"\377\",\"\305a\",\"\342\202\","
    "\"\360\237\230\",\"\177\",\"\360\237\230\200\200\","
    "\"\365\200\200\200\",\"\367\277\277\277\"]";
  int fin;

  assert_int_equal(parse(doc, sizeof(doc) - 1, 1, &fin), 1);
  assert_int_equal(g_nvalues, 15);
  assert_string_equal(g_values[0], "\305\274\303\263\305\202w "
                                   "\342\202\254\360\237\230\200");
  assert_string_equal(g_values[1], "a\357\277\275b");
  assert_string_equal(g_values[2], "\357\277\275\357\277\275");
  assert_string_equal(g_values[3], "\357\277\275");
  assert_string_equal(g_values[4], "\357\277\275");
  assert_string_equal(g_values[5], "\357\277\275");
  assert_string_equal(g_values[6], "\357\277\275");
  assert_string_equal(g_values[7], "\357\277\275");
  assert_string_equal(g_values[8], "\357\277\275a");
  assert_string_equal(g_values[9], "\357\277\275");
  assert_string_equal(g_values[10], "\357\277\275");
  assert_string_equal(g_values[11], "\177");
  assert_string_equal(g_values[12], "\360\237\230\200\357\277\275");

  /* F5 to F7 lead no character: each byte is one U+FFFD */

  assert_string_equal(g_values[13], "\357\277\275\357\277\275"
                                    "\357\277\275\357\277\275");
  assert_string_equal(g_values[14], "\357\277\275\357\277\275"
                                    "\357\277\275\357\277\275");
}

/* A number's value as fixed point, from a document of it alone */

static int fixed(FAR const char *number, int decimals, FAR int32_t *out)
{
  int fin;

  parse(number, strlen(number), 64, &fin);
  assert_int_equal(fin, OK);
  *out = INT32_MIN + 7;
  return pnut_json_fixed(&g_json, decimals, out);
}

static void test_json_numbers(void **state)
{
  static const char doc[] =
    "[0,-0,12,-12.5,1e3,1E+3,2.5e-3,-1.0E-2,"
    "123456789012345678901234567890,1e999,-1e-999]";
  int32_t v;
  int fin;
  int i;

  assert_int_equal(parse(doc, sizeof(doc) - 1, 4, &fin), 1);
  assert_string_equal(g_trace,
                      " [\n"
                      "/#0 n 0\n"
                      "/#1 n -0\n"
                      "/#2 n 12\n"
                      "/#3 n -12.5\n"
                      "/#4 n 1e3\n"
                      "/#5 n 1E+3\n"
                      "/#6 n 2.5e-3\n"
                      "/#7 n -1.0E-2\n"
                      "/#8 n 123456789012345678901234567890\n"
                      "/#9 n 1e999\n"
                      "/#10 n -1e-999\n"
                      " ]\n");

  assert_int_equal(fixed("12.3", 1, &v), OK);
  assert_int_equal(v, 123);
  assert_int_equal(fixed("17.4", 1, &v), OK);
  assert_int_equal(v, 174);
  assert_int_equal(fixed("12.35", 1, &v), OK);
  assert_int_equal(v, 124);
  assert_int_equal(fixed("-12.35", 1, &v), OK);
  assert_int_equal(v, -124);
  assert_int_equal(fixed("-7.25", 1, &v), OK);
  assert_int_equal(v, -73);
  assert_int_equal(fixed("2.4999", 0, &v), OK);
  assert_int_equal(v, 2);
  assert_int_equal(fixed("0.5", 0, &v), OK);
  assert_int_equal(v, 1);
  assert_int_equal(fixed("-0.5", 0, &v), OK);
  assert_int_equal(v, -1);
  assert_int_equal(fixed("0.05", 1, &v), OK);
  assert_int_equal(v, 1);
  assert_int_equal(fixed("0.04", 1, &v), OK);
  assert_int_equal(v, 0);
  assert_int_equal(fixed("-0", 0, &v), OK);
  assert_int_equal(v, 0);
  assert_int_equal(fixed("1e3", 0, &v), OK);
  assert_int_equal(v, 1000);
  assert_int_equal(fixed("1E+3", 2, &v), OK);
  assert_int_equal(v, 100000);
  assert_int_equal(fixed("2.5e-3", 4, &v), OK);
  assert_int_equal(v, 25);
  assert_int_equal(fixed("-3e2", 0, &v), OK);
  assert_int_equal(v, -300);
  assert_int_equal(fixed("2147483647", 0, &v), OK);
  assert_int_equal(v, INT32_MAX);
  assert_int_equal(fixed("214748364.7", 1, &v), OK);
  assert_int_equal(v, INT32_MAX);
  assert_int_equal(fixed("-2147483648", 0, &v), OK);
  assert_int_equal(v, INT32_MIN);
  assert_int_equal(fixed("12345678901234567890e-15", 0, &v), OK);
  assert_int_equal(v, 12346);
  assert_int_equal(fixed("1e-999", 0, &v), OK);
  assert_int_equal(v, 0);
  assert_int_equal(fixed("0.000000000000000000000123", 9, &v), OK);
  assert_int_equal(v, 0);
  assert_int_equal(fixed("0.000000000000000000000123", 0, &v), OK);
  assert_int_equal(v, 0);
  assert_int_equal(fixed("0.0000999999999999999999", 0, &v), OK);
  assert_int_equal(v, 0);
  assert_int_equal(fixed("1e-3000000000", 0, &v), OK);
  assert_int_equal(v, 0);

  assert_int_equal(fixed("2147483648", 0, &v), -ERANGE);
  assert_int_equal(fixed("-2147483649", 0, &v), -ERANGE);
  assert_int_equal(fixed("21474836.48", 2, &v), -ERANGE);
  assert_int_equal(fixed("1e999", 0, &v), -ERANGE);
  assert_int_equal(fixed("1e3000000000", 0, &v), -ERANGE);
  assert_int_equal(fixed("123456789012345678901234", 0, &v), -ERANGE);
  assert_int_equal(fixed("1.5", -1, &v), -EINVAL);
  assert_int_equal(fixed("1.5", 10, &v), -EINVAL);
  assert_int_equal(fixed("\"1\"", 0, &v), -EINVAL);
  assert_int_equal(fixed("true", 0, &v), -EINVAL);

  /* A number cut: too long to hold */

  g_big[0] = '1';
  for (i = 1; i < 300; i++)
    {
      g_big[i] = '0';
    }

  assert_int_equal(parse(g_big, 300, 300, &fin), 0);
  assert_int_equal(fin, OK);
  assert_true(g_json.cut);
  assert_int_equal(pnut_json_fixed(&g_json, 0, &v), -ERANGE);

  /* Cut in its zeros after the point, which would read as 1 */

  g_big[1] = '.';
  assert_int_equal(parse(g_big, 300, 300, &fin), 0);
  assert_int_equal(fin, OK);
  assert_true(g_json.cut);
  assert_int_equal(pnut_json_fixed(&g_json, 0, &v), -ERANGE);
}

/* How many of the document's events a pattern matches */

static int matches(FAR const char *pattern)
{
  static const char doc[] =
    "{\"hourly\":{\"time\":[\"t0\",\"t1\"],\"temperature_2m\":[1.5,2]},"
    "\"daily\":[{\"a\":1}],\"a/b\":3}";
  int fin;

  g_pattern = pattern;
  assert_int_equal(parse(doc, sizeof(doc) - 1, 9, &fin), 1);
  g_pattern = NULL;
  return g_matches;
}

static void test_json_match(void **state)
{
  int fin;

  assert_int_equal(matches(""), 2);
  assert_int_equal(matches("hourly"), 2);
  assert_int_equal(matches("hourly/*"), 4);
  assert_int_equal(matches("hourly/*/#"), 4);
  assert_int_equal(matches("hourly/temperature_2m/#"), 2);
  assert_int_equal(matches("hourly/time/1"), 1);
  assert_int_equal(matches("hourly/time/01"), 1);
  assert_int_equal(matches("hourly/time/0000000001"), 1);
  assert_int_equal(matches("hourly/time/00000000001"), 0);
  assert_int_equal(matches("hourly/time/2"), 0);
  assert_int_equal(matches("hourly/time/x"), 0);
  assert_int_equal(matches("hourly/time/99999999999"), 0);
  assert_int_equal(matches("hourly/"), 0);
  assert_int_equal(matches("hourly/time/1/"), 0);
  assert_int_equal(matches("daily/#"), 2);
  assert_int_equal(matches("daily/0/a"), 1);
  assert_int_equal(matches("daily/1/a"), 0);
  assert_int_equal(matches("daily/#/a"), 1);
  assert_int_equal(matches("daily/*/a"), 0);
  assert_int_equal(matches("*/#"), 2);
  assert_int_equal(matches("*"), 5);
  assert_int_equal(matches("#"), 0);
  assert_int_equal(matches("a/b"), 0);
  assert_int_equal(matches("hourl"), 0);
  assert_int_equal(matches("hourlyx"), 0);

  /* An empty key at the top: "" is the top value, so only "*" names it */

  g_pattern = "*";
  assert_int_equal(parse("{\"\":1}", 6, 1, &fin), 1);
  assert_int_equal(g_matches, 1);
  g_pattern = "/";
  parse("{\"\":1}", 6, 1, &fin);
  assert_int_equal(g_matches, 0);
  g_pattern = "/b";
  assert_int_equal(parse("{\"\":{\"b\":1}}", 12, 1, &fin), 1);
  assert_int_equal(g_matches, 1);

  /* The keys "*" and "#" themselves: only "*" names them */

  g_pattern = "*";
  assert_int_equal(parse("{\"*\":4,\"#\":5}", 13, 1, &fin), 1);
  assert_int_equal(g_matches, 2);
  g_pattern = "#";
  assert_int_equal(parse("{\"*\":4,\"#\":5}", 13, 1, &fin), 1);
  assert_int_equal(g_matches, 0);
  g_pattern = NULL;
}

/* The levels one by one, at a value in an array in an object */

static int levels(FAR void *arg, FAR const struct pnut_json_s *json,
                  enum pnut_json_event_e event)
{
  if (event == PNUT_JSON_VALUE && json->depth == 3)
    {
      assert_string_equal(pnut_json_key(json, 0), "hourly");
      assert_string_equal(pnut_json_key(json, 1), "time");
      assert_null(pnut_json_key(json, 2));
      assert_null(pnut_json_key(json, 3));
      assert_null(pnut_json_key(json, -1));
      assert_int_equal(pnut_json_index(json, 2), *(FAR int *)arg);
      assert_int_equal(pnut_json_index(json, 0), -1);
      assert_int_equal(pnut_json_index(json, 3), -1);
      assert_int_equal(pnut_json_index(json, -1), -1);
      (*(FAR int *)arg)++;
    }

  return 0;
}

static void test_json_levels(void **state)
{
  static const char doc[] = "{\"hourly\":{\"time\":[\"t0\",\"t1\",\"t2\"]}}";
  int n = 0;

  pnut_json_init(&g_json, levels, &n);
  assert_int_equal(pnut_json_feed(&g_json, doc, sizeof(doc) - 1), 1);
  assert_int_equal(n, 3);
}

/* The callback stops the reading: its error, from then on */

static void test_json_stop(void **state)
{
  int fin;

  g_stop_at = 3;
  assert_int_equal(parse("[1,2,3,4]", 9, 9, &fin), -ECANCELED);
  assert_int_equal(fin, -ECANCELED);
  assert_int_equal(g_events, 3);
  assert_int_equal(pnut_json_feed(&g_json, "5", 1), -ECANCELED);
  assert_int_equal(g_events, 3);

  /* At an array's beginning: no level added */

  g_stop_at = 2;
  assert_int_equal(parse("[[1]]", 5, 1, &fin), -ECANCELED);
  assert_int_equal(g_json.depth, 1);

  /* At a number's end, the byte after it not read */

  g_stop_at = 2;
  assert_int_equal(parse("[1}", 3, 3, &fin), -ECANCELED);

  /* At an array's end, and an object's: nothing after it read */

  g_stop_at = 4;
  assert_int_equal(parse("[[1],2]", 7, 7, &fin), -ECANCELED);
  assert_int_equal(fin, -ECANCELED);
  assert_int_equal(g_events, 4);
  g_stop_at = 4;
  assert_int_equal(parse("{\"a\":{\"b\":1},\"c\":2}", 19, 1, &fin),
                   -ECANCELED);
  assert_int_equal(g_events, 4);

  /* At the beginning and the end of a list whose inside is passed over */

  g_stop_at = PNUT_JSON_DEPTH + 1;
  assert_int_equal(parse("[[[[[[[[[1]]]]]]]]]", 19, 1, &fin), -ECANCELED);
  assert_int_equal(g_events, PNUT_JSON_DEPTH + 1);
  g_stop_at = PNUT_JSON_DEPTH + 2;
  assert_int_equal(parse("[[[[[[[[[1]]]]]]]]]", 19, 19, &fin), -ECANCELED);
  assert_int_equal(g_events, PNUT_JSON_DEPTH + 2);

  /* At a number's end at the top, which pnut_json_finish() gives */

  g_stop_at = 1;
  assert_int_equal(parse("42", 2, 2, &fin), 0);
  assert_int_equal(fin, -ECANCELED);
  assert_int_equal(g_events, 1);
  assert_int_equal(pnut_json_finish(&g_json), -ECANCELED);
  assert_int_equal(pnut_json_feed(&g_json, " ", 1), -ECANCELED);
  g_stop_at = 0;
}

/* A string kept whole, as the app's record takes it */

static void keep(FAR char *dst, size_t size,
                 FAR const struct pnut_json_s *json)
{
  assert_true(json->type == PNUT_JSON_STRING && json->len < size);
  memcpy(dst, json->value, json->len + 1);
}

/* The forecast's reader, as an app would write it */

static int forecast(FAR void *arg, FAR const struct pnut_json_s *json,
                    enum pnut_json_event_e event)
{
  FAR struct forecast_s *fc = arg;
  int32_t v;
  int i;

  if (event == PNUT_JSON_BEGIN)
    {
      fc->containers++;
      return 0;
    }

  if (event != PNUT_JSON_VALUE)
    {
      return 0;
    }

  fc->values++;
  i = pnut_json_index(json, json->depth - 1);
  if (pnut_json_match(json, "latitude"))
    {
      assert_int_equal(pnut_json_fixed(json, 2, &fc->lat), OK);
    }
  else if (pnut_json_match(json, "longitude"))
    {
      assert_int_equal(pnut_json_fixed(json, 2, &fc->lon), OK);
    }
  else if (pnut_json_match(json, "current/temperature_2m"))
    {
      assert_int_equal(pnut_json_fixed(json, 1, &fc->now_temp), OK);
    }
  else if (pnut_json_match(json, "current/time"))
    {
      keep(fc->now_time, sizeof(fc->now_time), json);
    }
  else if (pnut_json_match(json, "hourly/time/#"))
    {
      assert_true(i < HOURS && json->type == PNUT_JSON_STRING);
      keep(fc->hour_time[i], sizeof(fc->hour_time[i]), json);
      fc->hours++;
    }
  else if (pnut_json_match(json, "hourly/temperature_2m/#"))
    {
      assert_true(i < HOURS);
      assert_int_equal(pnut_json_fixed(json, 1, &fc->hour_temp[i]), OK);
    }
  else if (pnut_json_match(json, "hourly/precipitation_probability/#"))
    {
      assert_true(i < HOURS);
      fc->probs++;
      if (json->type == PNUT_JSON_NULL)
        {
          fc->hour_prob[i] = -1;
        }
      else
        {
          assert_int_equal(pnut_json_fixed(json, 0, &fc->hour_prob[i]),
                           OK);
        }
    }
  else if (pnut_json_match(json, "hourly/precipitation/#"))
    {
      assert_int_equal(pnut_json_fixed(json, 1, &v), OK);
      fc->precip += v;
    }
  else if (pnut_json_match(json, "hourly/weather_code/#"))
    {
      assert_int_equal(pnut_json_fixed(json, 0, &v), OK);
      fc->codes += v;
    }
  else if (pnut_json_match(json, "hourly_units/*"))
    {
      fc->units++;
    }
  else if (pnut_json_match(json, "daily/time/#"))
    {
      assert_true(i < DAYS);
      keep(fc->day_time[i], sizeof(fc->day_time[i]), json);
      fc->days++;
    }
  else if (pnut_json_match(json, "daily/temperature_2m_max/#"))
    {
      assert_true(i < DAYS);
      assert_int_equal(pnut_json_fixed(json, 1, &fc->day_max[i]), OK);
    }
  else if (pnut_json_match(json, "daily/temperature_2m_min/#"))
    {
      assert_true(i < DAYS);
      assert_int_equal(pnut_json_fixed(json, 1, &fc->day_min[i]), OK);
    }
  else if (pnut_json_match(json, "daily/sunrise/#"))
    {
      assert_true(i < DAYS);
      keep(fc->sunrise[i], sizeof(fc->sunrise[i]), json);
    }

  return 0;
}

static void read_forecast(size_t piece)
{
  size_t len = sizeof(g_forecast) - 1;
  size_t at;
  size_t n;
  int ret = 0;

  memset(&g_fc, 0, sizeof(g_fc));
  pnut_json_init(&g_json, forecast, &g_fc);
  for (at = 0; at < len && ret == 0; at += n)
    {
      n = len - at < piece ? len - at : piece;
      ret = pnut_json_feed(&g_json, g_forecast + at, n);
    }

  assert_int_equal(ret, 1);
  assert_int_equal(at, len);
  assert_int_equal(pnut_json_finish(&g_json), OK);
}

static void test_json_forecast(void **state)
{
  static const size_t pieces[] =
  {
    1, 2, 7, 64, 536, 1460, sizeof(g_forecast)
  };

  int32_t sum;
  size_t p;
  int i;

  read_forecast(sizeof(g_forecast));
  assert_int_equal(g_fc.values, 527);
  assert_int_equal(g_fc.containers, 25);
  assert_int_equal(g_fc.lat, -3050);
  assert_int_equal(g_fc.lon, -12525);
  assert_int_equal(g_fc.now_temp, 174);
  assert_string_equal(g_fc.now_time, "2026-03-14T09:45");

  assert_int_equal(g_fc.hours, HOURS);
  assert_string_equal(g_fc.hour_time[0], "2026-03-14T00:00");
  assert_string_equal(g_fc.hour_time[47], "2026-03-15T23:00");
  assert_int_equal(g_fc.hour_temp[0], 108);
  assert_int_equal(g_fc.hour_temp[23], 123);
  assert_int_equal(g_fc.hour_temp[40], -25);
  assert_int_equal(g_fc.hour_temp[47], 122);
  for (sum = 0, i = 0; i < HOURS; i++)
    {
      sum += g_fc.hour_temp[i];
    }

  assert_int_equal(sum, 7060);
  assert_int_equal(g_fc.probs, HOURS);
  assert_int_equal(g_fc.hour_prob[30], -1);
  for (sum = 0, i = 0; i < HOURS; i++)
    {
      sum += i != 30 ? g_fc.hour_prob[i] : 0;
    }

  assert_int_equal(sum, 2186);
  assert_int_equal(g_fc.precip, 55);
  assert_int_equal(g_fc.codes, 1722);
  assert_int_equal(g_fc.units, 8);

  assert_int_equal(g_fc.days, DAYS);
  assert_string_equal(g_fc.day_time[9], "2026-03-23");
  assert_string_equal(g_fc.sunrise[0], "2026-03-14T06:41");
  for (sum = 0, i = 0; i < DAYS; i++)
    {
      sum += g_fc.day_max[i] * 10000 + g_fc.day_min[i];
    }

  assert_int_equal(sum, 1995 * 10000 + 963);

  /* In pieces of any size, the same */

  g_fc_want = g_fc;
  for (p = 0; p < sizeof(pieces) / sizeof(pieces[0]); p++)
    {
      read_forecast(pieces[p]);
      assert_memory_equal(&g_fc, &g_fc_want, sizeof(g_fc));
    }
}

static int setup(void **state)
{
  g_pattern = NULL;
  g_stop_at = 0;
  return 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup(test_json_types, setup),
    cmocka_unit_test_setup(test_json_paths, setup),
    cmocka_unit_test_setup(test_json_chunks, setup),
    cmocka_unit_test_setup(test_json_truncated, setup),
    cmocka_unit_test_setup(test_json_malformed, setup),
    cmocka_unit_test_setup(test_json_depth, setup),
    cmocka_unit_test_setup(test_json_skip, setup),
    cmocka_unit_test_setup(test_json_skip_malformed, setup),
    cmocka_unit_test_setup(test_json_long, setup),
    cmocka_unit_test_setup(test_json_escapes, setup),
    cmocka_unit_test_setup(test_json_utf8, setup),
    cmocka_unit_test_setup(test_json_numbers, setup),
    cmocka_unit_test_setup(test_json_match, setup),
    cmocka_unit_test_setup(test_json_levels, setup),
    cmocka_unit_test_setup(test_json_stop, setup),
    cmocka_unit_test_setup(test_json_forecast, setup),
  };

  return cmocka_run_group_tests_name("json", tests, NULL, NULL);
}
