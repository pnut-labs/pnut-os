/****************************************************************************
 * pnut-os/tests/unit/test_netradio_dir.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Radio app's directory client: its reader on answers made up here
 * (every station invented), whole, split at every byte and cut short at
 * every byte, and its requests to a server of the tests' own on
 * 127.0.0.1, local addresses allowed for it; the directory's own client
 * refuses them.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <poll.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cmocka.h>

#include "fake_server.h"
#include "netradio_dir.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SEARCH_PATH  "/json/stations/search?codec=MP3&is_https=false" \
                     "&hidebroken=true&bitrateMax=128&order=votes" \
                     "&reverse=true&limit="

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* Six stations, four kept: one on https://, one in Ogg, left out; other
 * elements than objects, fields of every kind, nested values, escapes
 */

static const char g_list[] =
  "[\n"
  " {\"changeuuid\":\"c0ffee00-0000-4000-8000-000000000001\","
  "\"stationuuid\":\"0a1b2c3d-1111-4222-8333-444455556666\","
  "\"serveruuid\":null,\"name\":\"  Kiwi Jazz Lounge  \","
  "\"url\":\"http://kiwi.example/listen.pls\","
  "\"url_resolved\":\"http://stream.kiwi.example:8000/jazz\","
  "\"homepage\":\"http://kiwi.example/\",\"favicon\":\"\","
  "\"tags\":\"jazz,lounge,smooth\",\"country\":\"Nowhere\","
  "\"countrycode\":\"ZZ\",\"votes\":12345,\"codec\":\"MP3\","
  "\"bitrate\":128,\"hls\":0,\"geo_lat\":null,\"geo_long\":-1.5e3,"
  "\"has_extended_info\":false,"
  "\"extra\":{\"nested\":[1,2,{\"x\":\"}]\\\"\"}]},\"list\":[\"a\",[]]},\n"
  " {\"stationuuid\":\"0a1b2c3d-2222\","
  "\"name\":\"Caf\\u00e9 \\\"Bleu\\\" \\\\ Radio \\ud83d\\udcfb\\/\","
  "\"url_resolved\":\"http://cafe.example/bleu\",\"tags\":\"chanson\","
  "\"countrycode\":\"YY\",\"codec\":\"MP3\",\"bitrate\":96},\n"
  " {\"stationuuid\":\"0a1b2c3d-3333\",\"name\":\"Secure Only FM\","
  "\"url_resolved\":\"https://secure.example/live\",\"codec\":\"MP3\","
  "\"bitrate\":128},\n"
  " {\"stationuuid\":\"0a1b2c3d-4444\",\"name\":\"Ogg Waves\","
  "\"url_resolved\":\"http://ogg.example/live\",\"codec\":\"OGG\","
  "\"bitrate\":112},\n"
  " 42, \"stray \\\"]\", [1, {\"a\": 2}], true,\n"
  " {\"stationuuid\":\"0a1b2c3d-5555\",\"name\":\"Playlist Only\","
  "\"url\":\"http://pls.example/x.m3u\",\"url_resolved\":\"\","
  "\"codec\":\"MP3\",\"bitrate\":64},\n"
  " {\"stationuuid\":\"0a1b2c3d-6666\","
  "\"name\":\"\xd0\x9f\xd1\x80\xd0\xb8\xd0\xbc\xd0\xb5\xd1\x80 Radio\","
  "\"url_resolved\":\"http://primer.example/mp3\",\"countrycode\":\"XQ\","
  "\"codec\":\"mp3\",\"bitrate\":0}\n"
  "]\n";

static struct netradio_dir_s g_dir;
static struct netradio_station_s g_want[NETRADIO_STATIONS];
static struct netradio_station_s g_got[NETRADIO_STATIONS];
static char g_big[65536];

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Read an answer at hand, in pieces of the given size */

static int parse(FAR const char *json, size_t len, size_t piece,
                 FAR struct netradio_station_s *out, int max)
{
  size_t at;
  size_t n;
  int ret = 0;

  memset(out, 0xa5, sizeof(*out) * NETRADIO_STATIONS);
  netradio_dir_begin(&g_dir, out, max);
  for (at = 0; at < len && ret == 0; at += n)
    {
      n = len - at < piece ? len - at : piece;
      ret = netradio_dir_feed(&g_dir, json + at, n);
    }

  return netradio_dir_end(&g_dir, ret == 0 ? -EPROTO : ret);
}

static int parse_text(FAR const char *json)
{
  return parse(json, strlen(json), 3, g_got, 5);
}

static bool valid_utf8(FAR const char *s)
{
  FAR const uint8_t *p = (FAR const uint8_t *)s;
  int follow;

  while (*p != '\0')
    {
      follow = *p < 0x80 ? 0 : *p >= 0xf0 ? 3 : *p >= 0xe0 ? 2 :
               *p >= 0xc0 ? 1 : -1;
      if (follow < 0)
        {
          return false;
        }

      for (p++; follow > 0; follow--, p++)
        {
          if ((*p & 0xc0) != 0x80)
            {
              return false;
            }
        }
    }

  return true;
}

/* The client, local addresses allowed: the tests' server is on 127.0.0.1 */

static int setup(void **state)
{
  assert_int_equal(netradio_dir_init(&g_dir), 0);
  g_dir.http.local = true;
  return 0;
}

static int teardown(void **state)
{
  netradio_dir_deinit(&g_dir);
  return 0;
}

static void test_dir_list(void **state)
{
  int n;

  n = parse(g_list, sizeof(g_list) - 1, sizeof(g_list), g_want,
            NETRADIO_STATIONS);
  assert_int_equal(n, 4);
  assert_int_equal(g_dir.dropped, 2);
  assert_false(g_dir.truncated);

  assert_string_equal(g_want[0].uuid,
                      "0a1b2c3d-1111-4222-8333-444455556666");
  assert_string_equal(g_want[0].name, "Kiwi Jazz Lounge");
  assert_string_equal(g_want[0].url, "http://stream.kiwi.example:8000/jazz");
  assert_string_equal(g_want[0].tags, "jazz,lounge,smooth");
  assert_string_equal(g_want[0].country, "ZZ");
  assert_int_equal(g_want[0].bitrate, 128);

  assert_string_equal(g_want[1].name,
                      "Caf\xc3\xa9 \"Bleu\" \\ Radio \xf0\x9f\x93\xbb/");
  assert_string_equal(g_want[1].url, "http://cafe.example/bleu");
  assert_int_equal(g_want[1].bitrate, 96);

  /* No url_resolved: its url */

  assert_string_equal(g_want[2].name, "Playlist Only");
  assert_string_equal(g_want[2].url, "http://pls.example/x.m3u");
  assert_string_equal(g_want[2].country, "");

  assert_string_equal(g_want[3].name,
                      "\xd0\x9f\xd1\x80\xd0\xb8\xd0\xbc\xd0\xb5\xd1\x80 "
                      "Radio");
  assert_string_equal(g_want[3].country, "XQ");
  assert_int_equal(g_want[3].bitrate, 0);
}

/* Split at every byte, and a byte at a time: the same stations */

static void test_dir_pieces(void **state)
{
  size_t len = sizeof(g_list) - 1;
  size_t at;
  int ret;
  int n;

  n = parse(g_list, len, len, g_want, NETRADIO_STATIONS);
  assert_int_equal(n, 4);

  /* The list's ] is its last byte but its newline's */

  for (at = 1; at < len - 1; at++)
    {
      memset(g_got, 0xa5, sizeof(g_got));
      netradio_dir_begin(&g_dir, g_got, NETRADIO_STATIONS);
      ret = netradio_dir_feed(&g_dir, g_list, at);
      assert_int_equal(ret, 0);
      ret = netradio_dir_feed(&g_dir, g_list + at, len - at);
      assert_int_equal(ret, 1);
      assert_int_equal(netradio_dir_end(&g_dir, ret), 4);
      assert_memory_equal(g_got, g_want, sizeof(g_got[0]) * 4);
    }

  assert_int_equal(parse(g_list, len, 1, g_got, NETRADIO_STATIONS), 4);
  assert_memory_equal(g_got, g_want, sizeof(g_got[0]) * 4);
}

/* Cut short at every byte: the stations whole before the cut, the same */

static void test_dir_truncated(void **state)
{
  size_t len = sizeof(g_list) - 1;
  size_t at;
  int last = 0;
  int n;

  assert_int_equal(parse(g_list, len, len, g_want, NETRADIO_STATIONS), 4);

  for (at = 0; at < len - 1; at++)
    {
      n = parse(g_list, at, 7, g_got, NETRADIO_STATIONS);
      if (n == -EPROTO)
        {
          n = 0;
        }

      assert_true(n >= last && n <= 4);
      assert_true(g_dir.truncated);
      if (n > 0)
        {
          assert_memory_equal(g_got, g_want, sizeof(g_got[0]) * n);
        }

      last = n;
    }

  assert_int_equal(last, 4);
}

/* Longer than the records: names and tags cut at a whole character, a
 * URL too long left out, a key too long ignored
 */

static void test_dir_long(void **state)
{
  size_t len = 0;
  int i;

  len += sprintf(g_big + len, "[{\"name\":\"");
  for (i = 0; i < 60; i++)
    {
      len += sprintf(g_big + len, "a\xc5\xbc");
    }

  len += sprintf(g_big + len, "\",\"tags\":\"");
  for (i = 0; i < 40; i++)
    {
      len += sprintf(g_big + len, "\\u20ac");
    }

  len += sprintf(g_big + len, "\",\"url_resolved\":\"http://ok.example/\","
                 "\"countrycode\":\"ZZZZ\","
                 "\"a_key_much_longer_than_the_readers_buffer\":\"x\","
                 "\"bitrate\":\"128\"},"
                 "{\"name\":\"Long URL\",\"url_resolved\":\"http://x/");
  for (i = 0; i < 300; i++)
    {
      g_big[len++] = 'u';
    }

  len += sprintf(g_big + len, "\"},{\"name\":\"Fits\",\"bitrate\":99999,"
                 "\"url_resolved\":\"http://fits.example/\"}]");

  assert_int_equal(parse(g_big, len, 100, g_got, NETRADIO_STATIONS), 2);
  assert_int_equal(g_dir.dropped, 1);

  assert_true(strlen(g_got[0].name) < NETRADIO_NAME_MAX);
  assert_true(strlen(g_got[0].name) >= NETRADIO_NAME_MAX - 3);
  assert_true(valid_utf8(g_got[0].name));
  assert_memory_equal(g_got[0].name, "a\xc5\xbc" "a\xc5\xbc", 6);
  assert_true(strlen(g_got[0].tags) == 21 * 3);
  assert_true(valid_utf8(g_got[0].tags));
  assert_string_equal(g_got[0].country, "");
  assert_int_equal(g_got[0].bitrate, 0);
  assert_string_equal(g_got[1].name, "Fits");
  assert_int_equal(g_got[1].bitrate, 0);
}

/* More stations than asked for: the first ones */

static void test_dir_max(void **state)
{
  size_t len = 0;
  int i;

  len += sprintf(g_big + len, "[");
  for (i = 0; i < 60; i++)
    {
      len += sprintf(g_big + len, "%s{\"name\":\"S%d\",\"url_resolved\":"
                     "\"http://s%d.example/\",\"bitrate\":%d}",
                     i > 0 ? "," : "", i, i, 32 + i);
    }

  len += sprintf(g_big + len, "]");

  assert_int_equal(parse(g_big, len, 512, g_got, 99), NETRADIO_STATIONS);
  assert_string_equal(g_got[49].name, "S49");
  assert_int_equal(g_got[49].bitrate, 81);
  assert_int_equal(parse(g_big, len, 512, g_got, 3), 3);
  assert_string_equal(g_got[2].url, "http://s2.example/");
  assert_int_equal(parse(g_big, len, 512, g_got, 0), 0);
}

/* What is not a list, and escapes */

static void test_dir_broken(void **state)
{
  static const char escapes[] =
    "[{\"name\":\"a\\ud83db\\udcfbc\\b\\f\\n\\r\\td\\ud800\","
    "\"url_resolved\":\"http://e.example/\"}]";

  assert_int_equal(parse_text("{\"a\":1}"), -EPROTO);
  assert_int_equal(parse_text("[{\"a\" 1}]"), -EPROTO);
  assert_int_equal(parse_text("[{\"a\":\"\\x\"}]"), -EPROTO);
  assert_int_equal(parse_text("[{\"a\":\"\\u12g4\"}]"), -EPROTO);
  assert_int_equal(parse_text(""), -EPROTO);
  assert_int_equal(parse_text("[]"), 0);
  assert_false(g_dir.truncated);

  /* A station read before the answer broke: kept */

  assert_int_equal(parse_text("[{\"url_resolved\":"
                              "\"http://k.example/\"}, }"), 1);
  assert_true(g_dir.truncated);

  assert_int_equal(parse(escapes, sizeof(escapes) - 1, 3, g_got, 5), 1);
  assert_string_equal(g_got[0].name, "a\xef\xbf\xbd" "b\xef\xbf\xbd"
                      "c     d\xef\xbf\xbd");
}

/* A field is a member of a station alone: one nested in it, under a
 * field's own name, is passed over.  Control characters at either end are
 * trimmed as spaces.  What is nested deeper than the reader's path is
 * passed over, and the stations around it are read; past all it reads,
 * the answer is broken.
 */

static void test_dir_fields(void **state)
{
  size_t all = PNUT_JSON_DEPTH + PNUT_JSON_SKIP;
  static const char nested[] =
    "[{\"name\":\"\\u0009 Kiwi\\u000aBay FM \\u001f\177\","
    "\"url\":\"http://right.example/live\","
    "\"url_resolved\":[\"http://wrong.example/\"],"
    "\"tags\":{\"tags\":\"wrong\"},\"codec\":\"MP3\","
    "\"extra\":{\"bitrate\":64}},"
    "[{\"name\":\"Not a station\","
    "\"url_resolved\":\"http://no.example/\"}]]";

  static const char deep[] =
    "[{\"url_resolved\":\"http://one.example/\","
    "\"extra\":[[[[[[[[{\"name\":\"wrong\"},2]]]]]]]],"
    "\"name\":\"One FM\"},"
    "[[[[[[[[[{\"url\":\"http://no.example/\"}]]]]]]]]],"
    "{\"url_resolved\":\"http://two.example/\"}]";

  assert_int_equal(parse(nested, sizeof(nested) - 1, 3, g_got, 5), 1);
  assert_int_equal(g_dir.dropped, 0);
  assert_string_equal(g_got[0].name, "Kiwi Bay FM");
  assert_string_equal(g_got[0].url, "http://right.example/live");
  assert_string_equal(g_got[0].tags, "");
  assert_int_equal(g_got[0].bitrate, 0);

  assert_int_equal(parse_text("[[[[[[[[[1]]]]]]]]]"), 0);
  assert_false(g_dir.truncated);
  assert_int_equal(parse(deep, sizeof(deep) - 1, 3, g_got, 5), 2);
  assert_false(g_dir.truncated);
  assert_int_equal(g_dir.dropped, 0);
  assert_string_equal(g_got[0].url, "http://one.example/");
  assert_string_equal(g_got[0].name, "One FM");
  assert_string_equal(g_got[1].url, "http://two.example/");

  /* As deep as the reader goes, every bracket closed, then one deeper */

  memset(g_big, '[', all);
  memset(g_big + all, ']', all);
  assert_int_equal(parse(g_big, 2 * all, 64, g_got, 5), 0);
  assert_false(g_dir.truncated);

  memset(g_big, '[', all + 1);
  memset(g_big + all + 1, ']', all + 1);
  assert_int_equal(parse(g_big, 2 * (all + 1), 64, g_got, 5), -EPROTO);
  assert_true(g_dir.truncated);
}

static void test_dir_escape(void **state)
{
  char buf[64];

  assert_int_equal(netradio_dir_escape(buf, sizeof(buf),
                                       "Jazz & Blues/\xc3\xbc~a-b_c.d"),
                   35);
  assert_string_equal(buf, "Jazz%20%26%20Blues%2F%C3%BC~a-b_c.d");
  assert_int_equal(netradio_dir_escape(buf, 4, "abc"), 3);
  assert_int_equal(netradio_dir_escape(buf, 3, "abc"), -ENAMETOOLONG);
  assert_int_equal(netradio_dir_escape(buf, 3, " "), -ENAMETOOLONG);
  assert_int_equal(netradio_dir_escape(buf, 4, " "), 3);
}

/* The requests, to a server of the tests': the servers' list, then the
 * most voted and a search on the one chosen
 */

static void test_dir_requests(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(3);
  char lookup[64];
  char want[512];

  snprintf(lookup, sizeof(lookup), "127.0.0.1:%u", s->port);
  fake_server_reply(s, 0,
                    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                    "\r\n[{\"ip\":\"127.0.0.1\",\"name\":\"%s\"},"
                    "{\"ip\":\"::1\",\"name\":\"%s\"},"
                    "{\"ip\":\"10.0.0.9\",\"name\":\"bad name!\"}]",
                    lookup, lookup);
  fake_server_reply(s, 1,
                    "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                    "%zx\r\n%s\r\n0\r\n\r\n", sizeof(g_list) - 1, g_list);
  fake_server_reply(s, 2,
                    "HTTP/1.0 200 OK\r\n\r\n[{\"name\":\"Kiwi Jazz\","
                    "\"url_resolved\":\"http://kiwi.example/\"}]");
  s->piece = 700;
  fake_server_go(s);

  assert_int_equal(netradio_dir_server(&g_dir, lookup, "fallback.example",
                                       7), 0);
  assert_string_equal(g_dir.server, lookup);

  assert_int_equal(netradio_dir_popular(&g_dir, g_got, NETRADIO_STATIONS),
                   4);
  assert_int_equal(g_dir.status, 200);
  assert_string_equal(g_got[0].name, "Kiwi Jazz Lounge");

  assert_int_equal(netradio_dir_search(&g_dir, "Kiwi Jazz", g_got, 10), 1);
  assert_string_equal(g_got[0].url, "http://kiwi.example/");
  fake_server_end(s);

  assert_memory_equal(s->request[0], "GET /json/servers HTTP/1.1\r\n", 28);
  snprintf(want, sizeof(want), "GET " SEARCH_PATH "50 HTTP/1.1\r\n");
  assert_memory_equal(s->request[1], want, strlen(want));
  snprintf(want, sizeof(want), "GET " SEARCH_PATH "10&name=Kiwi%%20Jazz "
           "HTTP/1.1\r\n");
  assert_memory_equal(s->request[2], want, strlen(want));
  assert_non_null(strstr(s->request[1],
                         "\r\nUser-Agent: pnut-radio/0.1\r\n"));
  assert_null(strstr(s->request[1], "Icy-MetaData"));
}

/* No list of servers: the fallback; an answer other than 200; an answer
 * cut short
 */

static void test_dir_failures(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(3);
  char lookup[64];
  char cut[sizeof(g_list)];

  snprintf(lookup, sizeof(lookup), "127.0.0.1:%u", s->port);
  memcpy(cut, g_list, sizeof(g_list));
  cut[strstr(g_list, "Secure Only") - g_list] = '\0';

  fake_server_reply(s, 0, "HTTP/1.1 404 Not Found\r\n"
                    "Content-Length: 0\r\n\r\n");
  fake_server_reply(s, 1, "HTTP/1.1 503 Busy\r\n\r\n");
  fake_server_reply(s, 2, "HTTP/1.0 200 OK\r\n\r\n%s", cut);
  fake_server_go(s);

  assert_int_equal(netradio_dir_server(&g_dir, lookup, lookup, 0), 1);
  assert_string_equal(g_dir.server, lookup);

  assert_int_equal(netradio_dir_popular(&g_dir, g_got, 5), -EIO);
  assert_int_equal(g_dir.status, 503);

  assert_int_equal(netradio_dir_popular(&g_dir, g_got, 5), 2);
  assert_true(g_dir.truncated);
  fake_server_end(s);

  assert_int_equal(netradio_dir_search(&g_dir, "0123456789012345678901234"
                                       "5678901234567890123456789012345"
                                       "678901234", g_got, 5),
                   -ENAMETOOLONG);
}

/* The directory as made, public addresses only: its servers on 127.0.0.1
 * refused, before any connection
 */

static void test_dir_public(void **state)
{
  FAR struct fake_server_s *s = fake_server_new(1);
  struct pollfd pfd;
  char lookup[64];

  netradio_dir_deinit(&g_dir);
  assert_int_equal(netradio_dir_init(&g_dir), 0);
  assert_false(g_dir.http.local);

  snprintf(lookup, sizeof(lookup), "127.0.0.1:%u", s->port);
  assert_int_equal(netradio_dir_server(&g_dir, lookup, lookup, 0), 1);
  assert_int_equal(netradio_dir_popular(&g_dir, g_got, 5), -EACCES);
  assert_int_equal(netradio_dir_search(&g_dir, "jazz", g_got, 5),
                   -EACCES);

  pfd.fd = s->fd;
  pfd.events = POLLIN;
  pfd.revents = 0;
  assert_int_equal(poll(&pfd, 1, 100), 0);
  close(s->fd);
  close(s->stop[0]);
  close(s->stop[1]);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_dir_list, setup, teardown),
    cmocka_unit_test_setup_teardown(test_dir_pieces, setup, teardown),
    cmocka_unit_test_setup_teardown(test_dir_truncated, setup, teardown),
    cmocka_unit_test_setup_teardown(test_dir_long, setup, teardown),
    cmocka_unit_test_setup_teardown(test_dir_max, setup, teardown),
    cmocka_unit_test_setup_teardown(test_dir_broken, setup, teardown),
    cmocka_unit_test_setup_teardown(test_dir_fields, setup, teardown),
    cmocka_unit_test_setup_teardown(test_dir_escape, setup, teardown),
    cmocka_unit_test_setup_teardown(test_dir_requests, setup, teardown),
    cmocka_unit_test_setup_teardown(test_dir_failures, setup, teardown),
    cmocka_unit_test_setup_teardown(test_dir_public, setup, teardown),
  };

  return cmocka_run_group_tests_name("netradio_dir", tests, NULL, NULL);
}
