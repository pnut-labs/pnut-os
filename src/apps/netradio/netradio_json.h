/****************************************************************************
 * pnut-os/src/apps/netradio/netradio_json.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_NETRADIO_NETRADIO_JSON_H
#define __PNUT_OS_APPS_NETRADIO_NETRADIO_JSON_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NETRADIO_JSON_KEY     32    /* A key, with its NUL; longer ones cut */
#define NETRADIO_JSON_VALUE   256   /* A value, with its NUL; likewise */

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A field of an object of the array: its key, and its value, a string
 * decoded to UTF-8 (escapes undone, control characters as spaces) or a
 * number, true, false or null as written.  cut: the key or the value was
 * longer than its buffer, and was cut at a whole character.
 */

typedef CODE void (*netradio_json_field_t)(FAR void *arg,
                                           FAR const char *key,
                                           FAR const char *value,
                                           size_t len, bool string,
                                           bool cut);

/* An object of the array has ended: its fields have all been given */

typedef CODE void (*netradio_json_end_t)(FAR void *arg);

/* A reader of the one shape the directory answers with, an array of flat
 * objects, fed as the bytes come, in pieces of any size: each object's
 * fields are given as they end, and the object's end.  A field's value
 * that is an object or an array is skipped, as is an element of the array
 * that is not an object.  It holds one key and one value: no more memory
 * however long the answer.
 */

struct netradio_json_s
{
  netradio_json_field_t field;
  netradio_json_end_t end;
  FAR void *arg;

  uint8_t state;
  uint8_t after;                  /* The state after a value skipped */
  uint8_t depth;                  /* Of the value skipped */
  uint8_t hex;                    /* \u's digits read */
  uint8_t follow;                 /* A character's bytes still to come */
  bool string;                    /* Skipping: inside a string */
  bool escape;                    /* After a backslash */
  bool keycut;
  bool valuecut;
  uint16_t unit;                  /* \u's code unit */
  uint16_t high;                  /* A high surrogate, its low one next */
  uint16_t keylen;
  uint16_t valuelen;
  char key[NETRADIO_JSON_KEY];
  char value[NETRADIO_JSON_VALUE];
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

void netradio_json_init(FAR struct netradio_json_s *json,
                        netradio_json_field_t field,
                        netradio_json_end_t end, FAR void *arg);

/****************************************************************************
 * Name: netradio_json_feed
 *
 * Description:
 *   Read the next bytes of the answer.
 *
 * Returned Value:
 *   1 once the array has ended (bytes after it are ignored); 0 when more
 *   are wanted; -EPROTO when it is not an array of objects, from then on.
 *
 ****************************************************************************/

int netradio_json_feed(FAR struct netradio_json_s *json,
                       FAR const char *data, size_t len);

#endif /* __PNUT_OS_APPS_NETRADIO_NETRADIO_JSON_H */
