/****************************************************************************
 * pnut-os/tests/unit/test_boot.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The boot program's picture (src/boot/boot.c): read from a file, a PBM
 * checked, drawn into a frame in memory as the screen's framebuffer would
 * hold it.  The screen itself is the device's (main.c).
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

#include "boot.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A small picture: 16 by 3, two bytes a row */

#define PIC_W       16
#define PIC_H       3
#define PIC_HEADER  "P4\n16 3\n"

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* Its rows: the leftmost pixel black, then a black byte, then one pixel
 * black in each byte
 */

static const uint8_t g_rows[PIC_H * 2] =
{
  0x80, 0x00,
  0xff, 0x00,
  0x01, 0x10,
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* header and the rows, as one PBM in memory: its length */

static size_t picture(FAR uint8_t *buf, FAR const char *header,
                      size_t rows)
{
  size_t len = strlen(header);

  memcpy(buf, header, len);
  memcpy(buf + len, g_rows, rows);
  return len + rows;
}

static void test_parse(void **state)
{
  struct boot_picture_s pic;
  uint8_t buf[64];
  size_t len;

  len = picture(buf, PIC_HEADER, sizeof(g_rows));
  assert_int_equal(boot_parse(buf, len, &pic), 0);
  assert_int_equal(pic.width, PIC_W);
  assert_int_equal(pic.height, PIC_H);
  assert_int_equal(pic.stride, 2);
  assert_ptr_equal(pic.bits, buf + strlen(PIC_HEADER));

  /* Any white space between the header's fields, one before the rows */

  len = picture(buf, "P4 \t16\r\n 3 ", sizeof(g_rows));
  assert_int_equal(boot_parse(buf, len, &pic), 0);
  assert_int_equal(pic.width, PIC_W);
  assert_int_equal(pic.height, PIC_H);
  assert_memory_equal(pic.bits, g_rows, sizeof(g_rows));

  /* A width short of a byte: rows padded to the byte */

  len = picture(buf, "P4\n12 3\n", sizeof(g_rows));
  assert_int_equal(boot_parse(buf, len, &pic), 0);
  assert_int_equal(pic.width, 12);
  assert_int_equal(pic.stride, 2);
}

static void test_parse_refuses(void **state)
{
  static const char * const bad[] =
  {
    "P1\n16 3\n",                 /* Plain PBM, not P4 */
    "P5\n16 3\n",                 /* A grey PGM */
    "p4\n16 3\n",
    "P416 3\n",                   /* No space after the magic */
    "P4\n16\n",                   /* No height */
    "P4\n0 3\n",
    "P4\n16 0\n",
    "P4\n-16 3\n",
    "P4\n16 3x",                  /* No space before the rows */
    "P4\n# made by\n16 3\n",      /* Comments: not this program's */
    "P4\n99999 3\n",              /* Larger than any screen */
    "P4\n16 99999999999999999999\n",
  };

  struct boot_picture_s pic;
  uint8_t buf[64];
  size_t len;
  size_t i;

  for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
    {
      len = picture(buf, bad[i], sizeof(g_rows));
      assert_int_equal(boot_parse(buf, len, &pic), -EINVAL);
    }

  /* Rows short or long, nothing at all */

  len = picture(buf, PIC_HEADER, sizeof(g_rows) - 1);
  assert_int_equal(boot_parse(buf, len, &pic), -EINVAL);
  len = picture(buf, PIC_HEADER, sizeof(g_rows));
  buf[len++] = 0;
  assert_int_equal(boot_parse(buf, len, &pic), -EINVAL);
  assert_int_equal(boot_parse(buf, strlen(PIC_HEADER), &pic), -EINVAL);
  assert_int_equal(boot_parse(buf, 0, &pic), -EINVAL);
  assert_int_equal(boot_parse(buf, 1, &pic), -EINVAL);
}

/* The frame's set bit is white, the PBM's black; both have the leftmost
 * pixel in the most significant bit.  A frame wider than the picture's
 * rows keeps the bytes past them.
 */

static void test_draw(void **state)
{
  static const uint8_t want[PIC_H * 4] =
  {
    0x7f, 0xff, 0xa5, 0xa5,
    0x00, 0xff, 0xa5, 0xa5,
    0xfe, 0xef, 0xa5, 0xa5,
  };

  struct boot_picture_s pic;
  uint8_t frame[PIC_H * 4];
  uint8_t buf[64];
  size_t len;

  len = picture(buf, PIC_HEADER, sizeof(g_rows));
  assert_int_equal(boot_parse(buf, len, &pic), 0);

  memset(frame, 0xa5, sizeof(frame));
  assert_int_equal(boot_draw(&pic, frame, 4, PIC_W, PIC_H), 0);
  assert_memory_equal(frame, want, sizeof(want));

  memset(frame, 0xa5, sizeof(frame));
  assert_int_equal(boot_draw(&pic, frame, 2, PIC_W, PIC_H), 0);
  assert_memory_equal(frame, "\x7f\xff\x00\xff\xfe\xef", 6);
}

/* A picture of another size than the screen's is drawn nowhere */

static void test_draw_refuses(void **state)
{
  struct boot_picture_s pic;
  uint8_t frame[PIC_H * 4];
  uint8_t before[PIC_H * 4];
  uint8_t buf[64];
  size_t len;

  len = picture(buf, PIC_HEADER, sizeof(g_rows));
  assert_int_equal(boot_parse(buf, len, &pic), 0);

  memset(frame, 0xa5, sizeof(frame));
  memcpy(before, frame, sizeof(frame));
  assert_int_equal(boot_draw(&pic, frame, 4, PIC_W + 8, PIC_H), -EINVAL);
  assert_int_equal(boot_draw(&pic, frame, 4, PIC_W, PIC_H - 1), -EINVAL);
  assert_int_equal(boot_draw(&pic, frame, 1, PIC_W, PIC_H), -EINVAL);
  assert_memory_equal(frame, before, sizeof(frame));
}

static void test_load(void **state)
{
  char path[] = "/tmp/pnut-boot-XXXXXX";
  FAR uint8_t *data = NULL;
  uint8_t buf[64];
  ssize_t len;
  size_t size;
  FILE *f;
  int fd;

  size = picture(buf, PIC_HEADER, sizeof(g_rows));
  fd = mkstemp(path);
  assert_true(fd >= 0);
  f = fdopen(fd, "wb");
  assert_non_null(f);
  assert_int_equal(fwrite(buf, 1, size, f), size);
  fclose(f);

  /* Whole, at its length exactly or more */

  len = boot_load(path, size, &data);
  assert_int_equal(len, size);
  assert_memory_equal(data, buf, size);
  free(data);

  data = NULL;
  len = boot_load(path, 4096, &data);
  assert_int_equal(len, size);
  assert_memory_equal(data, buf, size);
  free(data);

  /* Longer than the limit; none */

  data = NULL;
  assert_int_equal(boot_load(path, size - 1, &data), -EFBIG);
  assert_null(data);
  unlink(path);
  assert_int_equal(boot_load(path, 4096, &data), -ENOENT);
  assert_null(data);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_parse),
    cmocka_unit_test(test_parse_refuses),
    cmocka_unit_test(test_draw),
    cmocka_unit_test(test_draw_refuses),
    cmocka_unit_test(test_load),
  };

  return cmocka_run_group_tests_name("boot", tests, NULL, NULL);
}
