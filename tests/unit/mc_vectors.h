/****************************************************************************
 * pnut-os/tests/unit/mc_vectors.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A reader of MeshCore's test vectors (vectors/meshcore, whose README has
 * the format), for the tests of the MeshCore provider (RFC 0039).
 */

#ifndef __PNUT_OS_TESTS_UNIT_MC_VECTORS_H
#define __PNUT_OS_TESTS_UNIT_MC_VECTORS_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The two files: the packets, and the texts for MeshCore's UTF-8 check */

#define MCV_PACKETS   VECTORS_DIR "/meshcore/meshcore.txt"
#define MCV_TEXTS     VECTORS_DIR "/meshcore/utf8.txt"

/* The bytes of a packet, a text or a key, at most */

#define MCV_BYTES     256

/* A vector's lines, at most, and a line's length with its new line and NUL:
 * one of MCV_BYTES bytes fits, and what stands before them.  The files' have
 * 18 lines, and 414.
 */

#define MCV_FIELDS    24
#define MCV_LINE      (2 * MCV_BYTES + 128)

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A line of a vector: its name, then its value, both in text */

struct mcv_field_s
{
  FAR char *value;
  char text[MCV_LINE];
};

/* A file being read, and the vector read last: a large one (16 KB), for a
 * test's static or its heap
 */

struct mcv_s
{
  FAR FILE *file;
  char line[MCV_LINE];            /* The one read last */
  bool ahead;                     /* It is past the vector read last */
  int count;                      /* Vectors, or texts, begun so far */
  int nfields;
  struct mcv_field_s fields[MCV_FIELDS];
};

/* A text of utf8.txt, and what MeshCore says of it */

struct mcv_text_s
{
  uint8_t bytes[MCV_BYTES];
  int len;
  bool taken;                     /* As a direct message's text */
  bool strict;                    /* UTF-8 up to the first zero */
  int name;                       /* What it keeps of it as a node's name,
                                   * in bytes */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* Open a file: zero, or a negated errno value; and close it, whether it
 * was opened or not
 */

int mcv_open(FAR struct mcv_s *v, FAR const char *path);
void mcv_close(FAR struct mcv_s *v);

/* The next vector: 1, or 0 at the file's end; -EINVAL for a line that
 * cannot be read: longer than MCV_LINE has room for, without a value,
 * before the first vector, or one more than MCV_FIELDS; and for a file that
 * does not end with "end" and the number of its vectors, as one cut short
 * does not
 */

int mcv_next(FAR struct mcv_s *v);

/* The vector of that name, from the file's beginning on: 1, 0 or -EINVAL,
 * as mcv_next()
 */

int mcv_find(FAR struct mcv_s *v, FAR const char *name);

/* A field's value, or NULL without one; of a name that comes more than once
 * ("packet", "meshcore"), the nth, from 0.  Valid until the next vector.
 */

FAR const char *mcv_field(FAR const struct mcv_s *v, FAR const char *name);
FAR const char *mcv_nth(FAR const struct mcv_s *v, FAR const char *name,
                        int nth);

/* A value as bytes, "-" as none, or as a number: how many bytes, or zero;
 * -ENOENT without the field (a value of NULL), -EINVAL when it is no such
 * thing, -E2BIG with no room for the bytes
 */

int mcv_hex(FAR const char *value, FAR uint8_t *buf, size_t size);
int mcv_bytes(FAR const struct mcv_s *v, FAR const char *name,
              FAR uint8_t *buf, size_t size);
int mcv_number(FAR const struct mcv_s *v, FAR const char *name,
               FAR int64_t *number);

/* The next text of utf8.txt: 1, 0 at the end, or -EINVAL, as mcv_next() */

int mcv_text(FAR struct mcv_s *v, FAR struct mcv_text_s *text);

#endif /* __PNUT_OS_TESTS_UNIT_MC_VECTORS_H */
