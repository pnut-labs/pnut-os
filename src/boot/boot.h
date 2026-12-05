/****************************************************************************
 * pnut-os/src/boot/boot.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_BOOT_BOOT_H
#define __PNUT_OS_BOOT_BOOT_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A picture's header at most: "P4", its width and height, the white space
 * between them
 */

#define BOOT_HEADER_MAX  32

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A picture, as a PBM (P4) holds it: rows of (width + 7) / 8 bytes, the
 * leftmost pixel in the most significant bit, a set bit black
 */

struct boot_picture_s
{
  uint16_t width;
  uint16_t height;
  size_t stride;                  /* Bytes a row */
  FAR const uint8_t *bits;        /* The rows, in the data parsed */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* Read a file whole into memory from the heap, max bytes at most: its
 * length, *data to be freed, or a negated errno value (-EFBIG for a file
 * longer than max)
 */

ssize_t boot_load(FAR const char *path, size_t max, FAR uint8_t **data);

/* A PBM picture held in memory: "P4", its width and its height in
 * decimal, each after white space, one white space character, then the
 * rows and nothing after them (no comments).  0, or -EINVAL.
 */

int boot_parse(FAR const uint8_t *data, size_t len,
               FAR struct boot_picture_s *pic);

/* Draw a picture into a frame of its size: 1 bit, stride bytes a row, the
 * leftmost pixel in the most significant bit, a set bit white, as the
 * system UI's frame is (the UC8253's).  0, or -EINVAL for a picture of
 * another size, the frame left as it was.
 */

int boot_draw(FAR const struct boot_picture_s *pic, FAR uint8_t *frame,
              size_t stride, uint16_t width, uint16_t height);

#endif /* __PNUT_OS_BOOT_BOOT_H */
