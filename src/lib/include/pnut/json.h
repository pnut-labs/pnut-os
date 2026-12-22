/****************************************************************************
 * pnut-os/src/lib/include/pnut/json.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_LIB_PNUT_JSON_H
#define __PNUT_OS_LIB_PNUT_JSON_H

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

/* The reader's sizes (RFC 0023, Memory): constants of the library, not
 * set in a program's fragment
 */

#define PNUT_JSON_KEY_MAX     32    /* A key, with its NUL; longer ones cut */
#define PNUT_JSON_VALUE_MAX   256   /* A value, with its NUL; likewise */
#define PNUT_JSON_DEPTH       8     /* Levels of a path */
#define PNUT_JSON_SKIP        255   /* Levels more, passed over */

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* What a value is */

enum pnut_json_type_e
{
  PNUT_JSON_NONE = 0,
  PNUT_JSON_STRING,
  PNUT_JSON_NUMBER,
  PNUT_JSON_TRUE,
  PNUT_JSON_FALSE,
  PNUT_JSON_NULL,
  PNUT_JSON_OBJECT,
  PNUT_JSON_ARRAY
};

/* What the reader tells: a value read whole (a string, a number, true,
 * false or null), or an object or an array begun or ended
 */

enum pnut_json_event_e
{
  PNUT_JSON_VALUE = 0,
  PNUT_JSON_BEGIN,
  PNUT_JSON_END
};

struct pnut_json_s;

/* The reader's callback, on the thread that feeds it.  It reads the value
 * and its path from json (pnut_json_match(), pnut_json_key(),
 * pnut_json_index(), the fields below), and copies what it keeps: the
 * reader writes over them with the next.  It returns 0 to read on, or a
 * negated errno value to stop: pnut_json_feed() returns it, from then on.
 */

typedef CODE int (*pnut_json_cb_t)(FAR void *arg,
                                   FAR const struct pnut_json_s *json,
                                   enum pnut_json_event_e event);

/* A level of the path: an object's member, by its key, or an array's
 * element, by its index from 0
 */

struct pnut_json_level_s
{
  uint32_t index;                 /* An array's: the element's */
  bool array;                     /* An array, not an object */
  bool cut;                       /* An object's: its key was cut */
  uint8_t keylen;
  char key[PNUT_JSON_KEY_MAX];    /* An object's: the member's key */
};

/* A reader of JSON (RFC 8259) fed as the bytes come, in pieces of any
 * size, so that a reply is never held whole (RFC 0023).  It holds the
 * path, a key at each level, and one value: its memory is fixed however
 * long the reply.  The caller allocates it (about 640 bytes: on the heap
 * or in a larger struct of its own) and needs nothing freed.
 *
 * It names each value by its path: the members and elements, from the
 * top, that lead to it.  The top value has none (depth 0); in
 * {"daily":{"time":["2026-01-05"]}} the date's path is "daily", "time",
 * element 0, depth 3.  A key or a value longer than its buffer is cut at
 * a whole character, and marked so.  Strings are given as UTF-8, their
 * escapes undone; bytes that are not UTF-8, a lone surrogate's \u escape,
 * and \u0000, each as U+FFFD.  A number, true, false and null are given
 * as written.
 *
 * What lies deeper than a path reaches is passed over, and the rest read.
 * A value whose path has PNUT_JSON_DEPTH levels is the deepest given; an
 * object or an array there is given too, its BEGIN and its END, with
 * nothing between them.  Its END is marked cut if anything was in it, so
 * that it is told from an empty one.  What is passed over is still read
 * as JSON, its brackets matched and its strings and numbers checked: an
 * error in it stops the reader as one anywhere does.
 *
 * Malformed JSON or a control character inside a string stops it with an
 * error, and so do objects and arrays nested more than PNUT_JSON_DEPTH +
 * PNUT_JSON_SKIP, 263, deep in all: it keeps a bit for each past the
 * path's levels, to match its bracket.  What it read before was given.
 */

struct pnut_json_s
{
  pnut_json_cb_t cb;
  FAR void *arg;

  /* The value given, for the callback.  A BEGIN or END event's path is
   * the object's or the array's own; depth counts the levels of path.
   */

  uint8_t type;                   /* enum pnut_json_type_e */
  uint8_t depth;
  bool cut;                       /* The value was cut; an END: what was in
                                   * it was passed over */
  uint16_t len;                   /* Of value, without its NUL */

  /* A string decoded, or the value as written */

  char value[PNUT_JSON_VALUE_MAX];
  struct pnut_json_level_s path[PNUT_JSON_DEPTH];

  /* The reading's, the library's */

  int error;
  uint8_t state;
  uint8_t sub;                    /* A number's state, a word's letter */
  uint8_t word;                   /* true, false or null */
  uint8_t hex;                    /* \u's digits read, from 1 */
  uint8_t follow;                 /* A character's bytes still to come */
  uint8_t bytes;                  /* Its bytes, all */
  bool inkey;                     /* The string read is a key */
  bool escape;                    /* After a backslash */
  uint16_t unit;                  /* \u's code unit */
  uint16_t high;                  /* A high surrogate, its low one next */
  uint32_t code;                  /* The character read */
  uint8_t skip;                   /* Levels open below the path's */

  /* A bit for each of them: an array, not an object */

  uint8_t arrays[(PNUT_JSON_SKIP + 7) / 8];
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* Make a reader, its callback given each value as it is read */

void pnut_json_init(FAR struct pnut_json_s *json, pnut_json_cb_t cb,
                    FAR void *arg);

/****************************************************************************
 * Name: pnut_json_feed
 *
 * Description:
 *   Read the next bytes of the reply, calling the callback for each value,
 *   object and array as it is read, down to PNUT_JSON_DEPTH levels; what
 *   is deeper is passed over.
 *
 * Returned Value:
 *   1 once the top value has ended (the bytes after it are not read, so
 *   a number or a word at the top ends at the first byte not its own:
 *   "12abc" is 12, while "[12abc]" is an error); 0 when more are
 *   wanted; else a negated errno value, from then on:
 *   -EPROTO for what is not JSON, -E2BIG for objects and arrays nested
 *   more than PNUT_JSON_DEPTH + PNUT_JSON_SKIP deep (or an array given of
 *   more than INT32_MAX elements), or the callback's.
 *
 ****************************************************************************/

int pnut_json_feed(FAR struct pnut_json_s *json, FAR const char *data,
                   size_t len);

/****************************************************************************
 * Name: pnut_json_finish
 *
 * Description:
 *   No more bytes come.  A number at the top ends here, as there is no
 *   byte after it to end it.
 *
 * Returned Value:
 *   Zero (OK) when the top value was read whole; -EPROTO when the bytes
 *   ended before it did, or there was none; the error pnut_json_feed()
 *   gave.
 *
 ****************************************************************************/

int pnut_json_finish(FAR struct pnut_json_s *json);

/****************************************************************************
 * Name: pnut_json_match
 *
 * Description:
 *   Whether the path of the value given is the pattern: its levels from
 *   the top, separated by '/'.  A level is a key, matched whole ("*" for
 *   any key), or an element's index ("#" for any; up to 10 digits, leading
 *   zeros allowed).  "" is the top value.  A key cut, one with a '/', and
 *   the keys "*" and "#" match only "*"; so does an empty key at the top
 *   when it is the whole path, as "" is the top value.  pnut_json_key()
 *   gives each of them.  For example
 *   "hourly/temperature_2m/#" matches each element of that array, and
 *   "#/name" the member "name" of each object of an array at the top.
 *
 ****************************************************************************/

bool pnut_json_match(FAR const struct pnut_json_s *json,
                     FAR const char *pattern);

/* A level of the path, from 0 at the top to depth - 1: its key, or NULL
 * for an array's element or a level out of the path
 */

FAR const char *pnut_json_key(FAR const struct pnut_json_s *json,
                              int level);

/* Likewise, its element's index from 0, or -1 for an object's member or a
 * level out of the path
 */

int32_t pnut_json_index(FAR const struct pnut_json_s *json, int level);

/****************************************************************************
 * Name: pnut_json_fixed
 *
 * Description:
 *   The number given, times 10 to the power decimals, rounded to the
 *   nearest whole number (half away from zero), without floating point:
 *   "12.35" with 1 decimal is 124, "-3e2" with 0 is -300.  Digits past the
 *   18th that counts are ignored.  A result past an int32_t (an id, a time
 *   in milliseconds) is refused; the callback has the number's text in
 *   json->value.
 *
 * Input Parameters:
 *   json     - The reader, in its callback, a number given.
 *   decimals - From 0 to 9.
 *   out      - The result.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL when the value is not a number or decimals is out
 *   of range; -ERANGE when the result does not fit in an int32_t, or the
 *   number was cut.
 *
 ****************************************************************************/

int pnut_json_fixed(FAR const struct pnut_json_s *json, int decimals,
                    FAR int32_t *out);

#endif /* __PNUT_OS_LIB_PNUT_JSON_H */
