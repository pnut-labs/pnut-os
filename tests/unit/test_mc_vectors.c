/****************************************************************************
 * pnut-os/tests/unit/test_mc_vectors.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* MeshCore's test vectors (vectors/meshcore) and their reader: every one is
 * read, and a line that cannot be read, or a file that was cut short, stops
 * a test instead of being passed over.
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
#include <unistd.h>

#include <cmocka.h>

#include "mc_vectors.h"

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct kind_s
{
  FAR const char *kind;
  int found;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct mcv_s g_v;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Open a file of the test's own with these bytes, or this text */

static void open_bytes(FAR const char *bytes, size_t len)
{
  char path[] = "/tmp/test_mc_vectors_XXXXXX";
  int fd;

  fd = mkstemp(path);
  assert_true(fd >= 0);
  assert_int_equal(write(fd, bytes, len), (ssize_t)len);
  close(fd);
  assert_int_equal(mcv_open(&g_v, path), 0);
  unlink(path);
}

static void open_text(FAR const char *text)
{
  open_bytes(text, strlen(text));
}

/* A file, whole, for the caller to free */

static FAR char *read_file(FAR const char *path, FAR size_t *len)
{
  FAR char *bytes;
  FAR FILE *file;
  long size;

  file = fopen(path, "r");
  assert_non_null(file);
  assert_int_equal(fseek(file, 0, SEEK_END), 0);
  size = ftell(file);
  assert_true(size > 0);
  rewind(file);
  bytes = malloc(size);
  assert_non_null(bytes);
  assert_int_equal(fread(bytes, 1, size, file), size);
  fclose(file);
  *len = size;
  return bytes;
}

/****************************************************************************
 * Name: test_vectors_kinds
 *
 * Description:
 *   Every vector is of one of these kinds, and each kind is there; each has
 *   a name of its own, and the bytes of each packet are bytes.
 *
 ****************************************************************************/

static void test_vectors_kinds(void **state)
{
  struct kind_s kinds[] =
    {
      { "identity" },
      { "shared" },
      { "channel-key" },
      { "advert" },
      { "dm" },
      { "path" },
      { "ack" },
      { "multi-ack" },
      { "channel-text" },
      { "region" },
      { "heard" },
      { "sequence" },
    };

  static char names[512][40];
  FAR const char *value;
  uint8_t raw[MCV_BYTES];
  int count = 0;
  int ret;
  int i;

  assert_int_equal(mcv_open(&g_v, MCV_PACKETS), 0);
  while ((ret = mcv_next(&g_v)) > 0)
    {
      assert_true(count < (int)(sizeof(names) / sizeof(names[0])));
      value = mcv_field(&g_v, "vector");
      assert_non_null(value);
      assert_true(strlen(value) < sizeof(names[0]));
      for (i = 0; i < count; i++)
        {
          assert_string_not_equal(names[i], value);
        }

      strcpy(names[count++], value);

      value = mcv_field(&g_v, "kind");
      assert_non_null(value);
      for (i = 0; strcmp(kinds[i].kind, value) != 0; i++)
        {
          assert_true(i + 1 < (int)(sizeof(kinds) / sizeof(kinds[0])));
        }

      kinds[i].found++;

      for (i = 0; (value = mcv_nth(&g_v, "packet", i)) != NULL; i++)
        {
          assert_true(i < MCV_FIELDS);
          ret = mcv_hex(value, raw, sizeof(raw));
          assert_true(ret > 0 && ret <= 255);
        }
    }

  assert_int_equal(ret, 0);
  mcv_close(&g_v);

  for (i = 0; i < (int)(sizeof(kinds) / sizeof(kinds[0])); i++)
    {
      assert_true(kinds[i].found > 0);
    }
}

/****************************************************************************
 * Name: test_vectors_fields
 *
 * Description:
 *   A vector by its name, and its fields: bytes, none of them, a number, one
 *   below zero, the second of a name that comes twice.  One that is not
 *   there, is not what is asked for, or has no room, says so.
 *
 ****************************************************************************/

static void test_vectors_fields(void **state)
{
  uint8_t raw[MCV_BYTES];
  int64_t number;

  assert_int_equal(mcv_open(&g_v, MCV_PACKETS), 0);

  assert_int_equal(mcv_find(&g_v, "advert-position"), 1);
  assert_string_equal(mcv_field(&g_v, "kind"), "advert");
  assert_string_equal(mcv_field(&g_v, "from"), "b");
  assert_int_equal(mcv_number(&g_v, "time", &number), 0);
  assert_int_equal(number, 1800000060);
  assert_int_equal(mcv_number(&g_v, "lon", &number), 0);
  assert_int_equal(number, -45678901);
  assert_int_equal(mcv_bytes(&g_v, "name", raw, sizeof(raw)), 9);
  assert_memory_equal(raw, "Test node", 9);
  assert_int_equal(mcv_bytes(&g_v, "name", raw, 9), 9);
  assert_int_equal(mcv_bytes(&g_v, "name", raw, 8), -E2BIG);

  assert_null(mcv_field(&g_v, "nosuch"));
  assert_null(mcv_nth(&g_v, "packet", 1));
  assert_int_equal(mcv_bytes(&g_v, "nosuch", raw, sizeof(raw)), -ENOENT);
  assert_int_equal(mcv_number(&g_v, "nosuch", &number), -ENOENT);
  assert_int_equal(mcv_number(&g_v, "from", &number), -EINVAL);
  assert_int_equal(mcv_bytes(&g_v, "kind", raw, sizeof(raw)), -EINVAL);

  /* One before the last found, one of several packets, and none at all */

  assert_int_equal(mcv_find(&g_v, "identity-a"), 1);
  assert_int_equal(mcv_bytes(&g_v, "secret", raw, sizeof(raw)), 64);
  assert_int_equal(mcv_find(&g_v, "seq-advert-newer"), 1);
  assert_string_equal(mcv_field(&g_v, "want"), "advert advert");
  assert_int_equal(mcv_hex(mcv_nth(&g_v, "packet", 1), raw, sizeof(raw)),
                   108);
  assert_int_equal(mcv_find(&g_v, "nosuch"), 0);
  assert_null(mcv_field(&g_v, "kind"));

  mcv_close(&g_v);

  assert_int_equal(mcv_hex("-", raw, sizeof(raw)), 0);
  assert_int_equal(mcv_hex("0aFf", raw, sizeof(raw)), 2);
  assert_int_equal(raw[1], 0xff);
  assert_int_equal(mcv_hex("0af", raw, sizeof(raw)), -EINVAL);
  assert_int_equal(mcv_hex("0x", raw, sizeof(raw)), -EINVAL);
  assert_int_equal(mcv_hex("", raw, sizeof(raw)), -EINVAL);
}

/****************************************************************************
 * Name: test_vectors_wrong
 *
 * Description:
 *   A file that is not there; the longest line there is room for, and one
 *   byte more; a line without a value, one before the first vector, too
 *   many of them; the last line without its new line.
 *
 ****************************************************************************/

static void test_vectors_wrong(void **state)
{
  char text[2 * MCV_LINE];
  int len;
  int i;

  assert_int_equal(mcv_open(&g_v, "/nonexistent/vectors"), -ENOENT);
  mcv_close(&g_v);

  len = sprintf(text, "vector long\nname ");
  memset(text + len, 'a', MCV_LINE - 7);
  strcpy(text + len + MCV_LINE - 7, "\nend 1\n");
  open_text(text);
  assert_int_equal(mcv_next(&g_v), 1);
  assert_int_equal(strlen(mcv_field(&g_v, "name")), MCV_LINE - 7);
  assert_int_equal(mcv_next(&g_v), 0);
  mcv_close(&g_v);

  strcpy(text + len + MCV_LINE - 7, "a\nend 1\n");
  open_text(text);
  assert_int_equal(mcv_next(&g_v), -EINVAL);
  mcv_close(&g_v);

  open_text("vector one\nname\nend 1\n");
  assert_int_equal(mcv_next(&g_v), -EINVAL);
  mcv_close(&g_v);

  open_text("# A comment\n\nkind heard\nvector one\nend 1\n");
  assert_int_equal(mcv_next(&g_v), -EINVAL);
  mcv_close(&g_v);

  open_text("vector one\nkind a\n\n# Between\nvector two\nkind b\nend 2");
  assert_int_equal(mcv_next(&g_v), 1);
  assert_string_equal(mcv_field(&g_v, "kind"), "a");
  assert_int_equal(mcv_next(&g_v), 1);
  assert_string_equal(mcv_field(&g_v, "vector"), "two");
  assert_string_equal(mcv_field(&g_v, "kind"), "b");
  assert_int_equal(mcv_next(&g_v), 0);
  assert_int_equal(mcv_next(&g_v), 0);
  mcv_close(&g_v);

  len = sprintf(text, "vector many\n");
  for (i = 1; i < MCV_FIELDS; i++)
    {
      len += sprintf(text + len, "f%d v\n", i);
    }

  strcpy(text + len, "end 1\n");
  open_text(text);
  assert_int_equal(mcv_next(&g_v), 1);
  mcv_close(&g_v);

  strcpy(text + len, "more v\nend 1\n");
  open_text(text);
  assert_int_equal(mcv_next(&g_v), -EINVAL);
  mcv_close(&g_v);
}

/****************************************************************************
 * Name: test_vectors_full
 *
 * Description:
 *   The largest packet, and what MeshCore says of a text as large; and a
 *   text of utf8.txt of all the bytes there is room for.
 *
 ****************************************************************************/

static void test_vectors_full(void **state)
{
  char text[4 * MCV_LINE];
  char hex[2 * MCV_BYTES + 1];
  uint8_t raw[MCV_BYTES];
  struct mcv_text_s full;

  memset(hex, 'a', sizeof(hex) - 1);
  hex[2 * 255] = '\0';
  sprintf(text, "vector full\npacket %s\n"
          "meshcore text from=639f1aad time=1800003000 hops=63 text=%s\n"
          "end 1\n", hex, hex);
  open_text(text);
  assert_int_equal(mcv_next(&g_v), 1);
  assert_int_equal(mcv_bytes(&g_v, "packet", raw, sizeof(raw)), 255);
  assert_int_equal(raw[254], 0xaa);
  assert_non_null(mcv_field(&g_v, "meshcore"));
  assert_int_equal(mcv_next(&g_v), 0);
  mcv_close(&g_v);

  hex[2 * 255] = 'a';
  hex[2 * MCV_BYTES] = '\0';
  sprintf(text, "utf8 %s 0 0 32\nend 1\n", hex);
  open_text(text);
  assert_int_equal(mcv_text(&g_v, &full), 1);
  assert_int_equal(full.len, MCV_BYTES);
  assert_int_equal(mcv_text(&g_v, &full), 0);
  mcv_close(&g_v);
}

/****************************************************************************
 * Name: test_vectors_cut
 *
 * Description:
 *   A file cut short, in a line or between two, is told, by the last vector
 *   at the latest; so is one that lost a vector, or has something after its
 *   last line, which says how many there are.
 *
 ****************************************************************************/

static void test_vectors_cut(void **state)
{
  struct mcv_text_s text;
  FAR char *bytes;
  size_t end;
  size_t len;
  size_t cut;
  int ret;

  bytes = read_file(MCV_PACKETS, &len);
  for (end = len - 1; bytes[end - 1] != '\n'; end--);
  assert_memory_equal(bytes + end, "end ", 4);

  for (cut = 1; cut < end; cut += 991)
    {
      open_bytes(bytes, cut);
      while ((ret = mcv_next(&g_v)) > 0);
      assert_int_equal(ret, -EINVAL);
      mcv_close(&g_v);
    }

  /* All the vectors, and only a part of their number */

  open_bytes(bytes, end + 5);
  while ((ret = mcv_next(&g_v)) > 0);
  assert_int_equal(ret, -EINVAL);
  mcv_close(&g_v);

  /* ... or not the last line at all; a vector looked for past the cut */

  open_bytes(bytes, end);
  while ((ret = mcv_next(&g_v)) > 0);
  assert_int_equal(ret, -EINVAL);
  assert_int_equal(mcv_find(&g_v, "identity-a"), 1);
  assert_int_equal(mcv_find(&g_v, "nosuch"), -EINVAL);
  mcv_close(&g_v);
  free(bytes);

  bytes = read_file(MCV_TEXTS, &len);
  for (end = len - 1; bytes[end - 1] != '\n'; end--);
  open_bytes(bytes, end);
  while ((ret = mcv_text(&g_v, &text)) > 0);
  assert_int_equal(ret, -EINVAL);
  mcv_close(&g_v);
  free(bytes);

  open_text("vector one\nkind a\nend 2\n");
  assert_int_equal(mcv_next(&g_v), 1);
  assert_int_equal(mcv_next(&g_v), -EINVAL);
  mcv_close(&g_v);

  open_text("vector one\nkind a\nend 1\nvector two\n");
  assert_int_equal(mcv_next(&g_v), 1);
  assert_int_equal(mcv_next(&g_v), -EINVAL);
  mcv_close(&g_v);

  open_text("");
  assert_int_equal(mcv_next(&g_v), -EINVAL);
  mcv_close(&g_v);

  open_text("end 0\n");
  assert_int_equal(mcv_next(&g_v), 0);
  assert_int_equal(mcv_next(&g_v), 0);
  mcv_close(&g_v);
}

/****************************************************************************
 * Name: test_vectors_texts
 *
 * Description:
 *   The texts of utf8.txt, some that MeshCore takes and some that it does
 *   not; and a line that is none.
 *
 ****************************************************************************/

static void test_vectors_texts(void **state)
{
  struct mcv_text_s text;
  int taken = 0;
  int strict = 0;
  int count = 0;
  int ret;

  assert_int_equal(mcv_open(&g_v, MCV_TEXTS), 0);
  assert_int_equal(mcv_text(&g_v, &text), 1);
  assert_int_equal(text.len, 5);
  assert_memory_equal(text.bytes, "Hello", 5);
  assert_int_equal(text.name, 5);
  do
    {
      count++;
      taken += text.taken;
      strict += text.strict;
      assert_true(text.name <= text.len);
    }
  while ((ret = mcv_text(&g_v, &text)) > 0);

  assert_int_equal(ret, 0);
  assert_true(taken > 0 && taken < count);
  assert_true(strict > 0 && strict < count);
  mcv_close(&g_v);

  open_text("utf8 48 1 1\nend 1\n");
  assert_int_equal(mcv_text(&g_v, &text), -EINVAL);
  mcv_close(&g_v);

  open_text("utf8 48 2 1 1\nend 1\n");
  assert_int_equal(mcv_text(&g_v, &text), -EINVAL);
  mcv_close(&g_v);

  open_text("utf8 48 1 2 1\nend 1\n");
  assert_int_equal(mcv_text(&g_v, &text), -EINVAL);
  mcv_close(&g_v);

  open_text("vector one\n");
  assert_int_equal(mcv_text(&g_v, &text), -EINVAL);
  mcv_close(&g_v);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_vectors_kinds),
    cmocka_unit_test(test_vectors_fields),
    cmocka_unit_test(test_vectors_wrong),
    cmocka_unit_test(test_vectors_full),
    cmocka_unit_test(test_vectors_cut),
    cmocka_unit_test(test_vectors_texts),
  };

  return cmocka_run_group_tests_name("mc_vectors", tests, NULL, NULL);
}
