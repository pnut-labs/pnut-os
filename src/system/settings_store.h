/****************************************************************************
 * pnut-os/src/system/settings_store.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_SYSTEM_SETTINGS_STORE_H
#define __PNUT_OS_SYSTEM_SETTINGS_STORE_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/pool.h>

#include <pb_decode.h>
#include <pb_encode.h>

#include "pnut/settings.pb.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The longest owner and key, without their NUL */

#define SETTINGS_NAME_MAX     64

/* The longest string, and the most choices (settings.proto) */

#define SETTINGS_TEXT_MAX     256
#define SETTINGS_CHOICES_MAX  16

/* The longest wait before an owner's file is tried again, after its
 * writes failed, in milliseconds
 */

#define SETTINGS_BACKOFF_MAX  60000

/* An owner's file holds at most so many bytes: a choice's value is its
 * name, and only a string's value takes a text (its default another)
 */

#define SETTINGS_ENTRY_SMALL  108
#define SETTINGS_ENTRY_TEXT   331
#define SETTINGS_FILE_MAX(settings, texts) \
  ((size_t)(settings) * SETTINGS_ENTRY_SMALL + \
   (size_t)(texts) / 2 * SETTINGS_ENTRY_TEXT)

/* The longest secret, in bytes (RFC 0025); sealed, XChaCha20-Poly1305's
 * 24-byte nonce and 16-byte tag around it; and in a file, its key with it
 */

#define SETTINGS_SECRET_MAX   1024
#define SETTINGS_SEALED_EXTRA 40
#define SETTINGS_SEALED_MAX   (SETTINGS_SECRET_MAX + SETTINGS_SEALED_EXTRA)
#define SETTINGS_ENTRY_SEALED (SETTINGS_SEALED_MAX + SETTINGS_NAME_MAX + 8)
#define SETTINGS_SECRETS_FILE_MAX(secrets) \
  ((size_t)(secrets) * SETTINGS_ENTRY_SEALED)

/* Settings' key for secrets, in bytes */

#define SETTINGS_KEY_BYTES    32

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* The limits: settings in each owner (a section of Settings), none for
 * all of them together; secrets holding a value, together
 */

struct settings_limits_s
{
  uint8_t owners;                 /* Owners registered */
  uint16_t per_owner;             /* Settings in each owner */
  uint16_t secrets;               /* Secrets holding a value, together */
};

/* Objects from the heap, taken from a reserve made beforehand (so that a
 * page of a schema is never left half done for want of memory) and given
 * back to the heap
 */

struct settings_heap_s
{
  FAR void *spare;                /* Reserved, not taken yet */
  size_t size;                    /* An object's */
  uint32_t used;                  /* Taken, not given back */
};

/* Where a secret's value is (settings_store_flash()) */

enum settings_flash_e
{
  SETTINGS_FLASH_HAS = 0,         /* As in its owner's file */
  SETTINGS_FLASH_WRITING,         /* In the write under way */
  SETTINGS_FLASH_LACKS,           /* New: in no write yet */
  SETTINGS_FLASH_DROPPED          /* The schema no longer allows it */
};

/* Random bytes, for a nonce: zero (OK), or a negated errno */

typedef CODE int (*settings_random_t)(FAR void *arg, FAR uint8_t *buf,
                                      size_t len);

struct settings_owner_s;

/* Every owner's schema and values, from the heap (RFC 0025).  The store
 * does no I/O: the module reads and writes the owners' files through
 * settings_store_encode() and settings_store_decode().
 */

/* The target's default for a setting, overriding its schema's (RFC 0025):
 * true and *value when the target has one
 */

typedef CODE bool (*settings_default_t)(FAR void *arg,
                                        FAR const char *owner,
                                        FAR const char *key,
                                        FAR pnut_setting_value_t *value);

struct settings_store_s
{
  FAR struct settings_owner_s *owners;
  uint8_t nowners;
  uint8_t cursor;                 /* The next owner to look at */
  uint16_t per_owner;             /* Settings in each owner, at most */
  struct settings_heap_s entries;
  struct settings_heap_s texts;
  struct settings_heap_s choices;

  /* Set after settings_store_init(), or left NULL: a default that does
   * not fit its declaration is not taken
   */

  settings_default_t defaults;
  FAR void *defaults_arg;

  /* Secrets: their sealed values, from a pool; sealed under key once
   * settings_store_key() gave it, with nonces from random (set after
   * settings_store_init(), or left NULL: none is sealed).  Those found in
   * a file that did not open under the key are counted in dropped.
   */

  struct pnut_pool_s sealed;
  uint8_t key[SETTINGS_KEY_BYTES];
  bool keyed;
  settings_random_t random;
  FAR void *random_arg;
  uint16_t dropped;
  char opened[SETTINGS_SECRET_MAX + 1];   /* One opened, for a moment */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: settings_store_init, settings_store_deinit
 *
 * Description:
 *   Take the pools from the heap, or give them back.
 *
 * Returned Value:
 *   Zero (OK) on success; -ENOMEM.
 *
 ****************************************************************************/

int settings_store_init(FAR struct settings_store_s *store,
                        FAR const struct settings_limits_s *limits);
void settings_store_deinit(FAR struct settings_store_s *store);

/* The requests' work.  Each returns a PNUT_STATUS_ value, and on an error
 * sets *code to a pnut_settings_error_code_t, the error's detail.
 */

/****************************************************************************
 * Name: settings_store_register
 *
 * Description:
 *   A page of an owner's schema.  The first page marks the owner's
 *   settings undeclared; each declares some again, keeping a value the new
 *   declaration still allows, or adds new ones at their defaults; the last
 *   drops those still undeclared.  A page is taken whole or not at all.
 *
 *   An owner whose file is being read takes no page until it has been
 *   (PNUT_STATUS_UNAVAILABLE, with the code REGISTERING).
 *
 * Input Parameters:
 *   loadp - Set on the last page when the owner's file is yet to be read:
 *           until settings_store_loaded(), the owner's values are neither
 *           read nor changed nor written.
 *   keyp  - Set on an error to the key of the setting at fault, in the
 *           request, or NULL.
 *
 ****************************************************************************/

int settings_store_register(FAR struct settings_store_s *store,
                            FAR const pnut_settings_register_request_t *in,
                            FAR bool *loadp, FAR const char **keyp,
                            FAR uint32_t *code);

/****************************************************************************
 * Name: settings_store_get
 *
 * Input Parameters:
 *   all - Any setting; otherwise only one marked public (RFC 0025), and
 *         another is denied.
 *
 ****************************************************************************/

int settings_store_get(FAR struct settings_store_s *store,
                       FAR const char *owner, FAR const char *key, bool all,
                       FAR pnut_setting_value_t *out, FAR uint32_t *code);

/****************************************************************************
 * Name: settings_store_set
 *
 * Input Parameters:
 *   changedp - Set when the value is not the one it was.
 *
 ****************************************************************************/

int settings_store_set(FAR struct settings_store_s *store,
                       FAR const char *owner, FAR const char *key,
                       FAR const pnut_setting_value_t *value,
                       FAR bool *changedp, FAR uint32_t *code);

/****************************************************************************
 * Name: settings_store_reset
 *
 * Description:
 *   One setting back to its default, or every one of the owner's when key
 *   is empty; a secret is removed.  Those declared keep_on_reset stay as
 *   they are: one of them asked for by its key is refused, with the code
 *   KEPT.
 *
 ****************************************************************************/

int settings_store_reset(FAR struct settings_store_s *store,
                         FAR const char *owner, FAR const char *key,
                         FAR bool *changedp, FAR uint32_t *code);

/****************************************************************************
 * Name: settings_store_key
 *
 * Description:
 *   Settings' key for secrets, copied: given before any owner's file is
 *   decoded, so that the secrets in it are opened, and checked, under it.
 *
 ****************************************************************************/

void settings_store_key(FAR struct settings_store_s *store,
                        FAR const uint8_t *key);

/****************************************************************************
 * Name: settings_store_get_secret, settings_store_set_secret
 *
 * Description:
 *   A secret's value, opened into out (size bytes, SETTINGS_SECRET_MAX + 1
 *   enough), empty when it has none; or its new value, sealed under the
 *   key with a fresh nonce, an empty one removing it.  The caller checks
 *   who may: the store knows nothing of callers.
 *
 * Returned Value:
 *   A pnut status, as settings_store_get() and settings_store_set().  A
 *   secret that seals a file (settings_store_seals()) is not taken when its
 *   owner's file is held, PNUT_STATUS_INTERNAL: a restart would lose it.
 *
 ****************************************************************************/

int settings_store_get_secret(FAR struct settings_store_s *store,
                              FAR const char *owner, FAR const char *key,
                              FAR char *out, size_t size,
                              FAR uint32_t *code);

int settings_store_set_secret(FAR struct settings_store_s *store,
                              FAR const char *owner, FAR const char *key,
                              FAR const char *value, FAR bool *changedp,
                              FAR uint32_t *code);

/****************************************************************************
 * Name: settings_store_seals
 *
 * Description:
 *   Whether a setting is a secret declared keep_on_reset, one that seals a
 *   file: whoever sets it is answered once it is on flash.
 *
 ****************************************************************************/

bool settings_store_seals(FAR struct settings_store_s *store,
                          FAR const char *owner, FAR const char *key);

/****************************************************************************
 * Name: settings_store_list, settings_store_describe
 *
 * Description:
 *   A page of an owner's values, or of its schema, in the order of the
 *   keys, after the key given (none: from the first): of every setting
 *   with all, otherwise of those marked public (RFC 0025).
 *
 ****************************************************************************/

int settings_store_list(FAR struct settings_store_s *store,
                        FAR const char *owner, FAR const char *after,
                        bool all, FAR pnut_settings_values_t *out,
                        FAR uint32_t *code);
int settings_store_describe(FAR struct settings_store_s *store,
                            FAR const char *owner, FAR const char *after,
                            bool all, FAR pnut_settings_schema_t *out,
                            FAR uint32_t *code);

/* Writing the owners' files.  The time is the caller's, in milliseconds
 * from any start, so that the store needs no clock.
 */

/****************************************************************************
 * Name: settings_store_dirty
 *
 * Description:
 *   An owner whose values have changed since they were last encoded, and
 *   whose file may be tried now, or NULL; its name is the file's.  An
 *   owner whose file is yet to be read, or is held, is never one.  The
 *   owners take turns: encoding one moves the turn past it.
 *
 ****************************************************************************/

FAR const char *settings_store_dirty(FAR struct settings_store_s *store,
                                     uint64_t now);

/****************************************************************************
 * Name: settings_store_flash
 *
 * Description:
 *   How far a secret's value has come on its way to its owner's file.  It
 *   moves on as the file is encoded and written, and back as a write fails.
 *
 * Returned Value:
 *   One of enum settings_flash_e; SETTINGS_FLASH_DROPPED too when there is
 *   no such secret.
 *
 ****************************************************************************/

int settings_store_flash(FAR struct settings_store_s *store,
                         FAR const char *owner, FAR const char *key);

/****************************************************************************
 * Name: settings_store_due
 *
 * Description:
 *   Milliseconds until a changed owner's file may be tried: zero if one
 *   may now, -1 if none has changed.
 *
 ****************************************************************************/

int64_t settings_store_due(FAR struct settings_store_s *store, uint64_t now);

/****************************************************************************
 * Name: settings_store_failed
 *
 * Description:
 *   An owner's file was not written: its values count as changed again,
 *   and it is tried again later and later, from delay up to
 *   SETTINGS_BACKOFF_MAX, so that a file system that refuses its writes
 *   is not tried each second, nor keeps the other owners waiting.
 *
 * Returned Value:
 *   How many writes of its file have failed in a row.
 *
 ****************************************************************************/

unsigned int settings_store_failed(FAR struct settings_store_s *store,
                                   FAR const char *owner, uint64_t now,
                                   uint32_t delay);

/****************************************************************************
 * Name: settings_store_written
 *
 * Description:
 *   An owner's file was written.
 *
 ****************************************************************************/

void settings_store_written(FAR struct settings_store_s *store,
                            FAR const char *owner);

/****************************************************************************
 * Name: settings_store_loaded
 *
 * Description:
 *   An owner's file has been read, or found absent, or held: its values
 *   may be read and changed, and written, from now on.
 *
 ****************************************************************************/

void settings_store_loaded(FAR struct settings_store_s *store,
                           FAR const char *owner);

/****************************************************************************
 * Name: settings_store_hold
 *
 * Description:
 *   Never write an owner's file while the program runs: it is there, but
 *   could not be read, and writing it would lose what it holds.  The
 *   owner's values still change in memory.
 *
 ****************************************************************************/

void settings_store_hold(FAR struct settings_store_s *store,
                         FAR const char *owner);

/****************************************************************************
 * Name: settings_store_touch
 *
 * Description:
 *   Mark an owner's values as changed, so that its file is written again.
 *
 ****************************************************************************/

void settings_store_touch(FAR struct settings_store_s *store,
                          FAR const char *owner);

/****************************************************************************
 * Name: settings_store_encode
 *
 * Description:
 *   Write an owner's values as its file (pnut.SettingsFile), count them as
 *   no longer changed, and move the turn past the owner.
 *
 * Returned Value:
 *   true on success; false if the stream failed.
 *
 ****************************************************************************/

bool settings_store_encode(FAR struct settings_store_s *store,
                           FAR const char *owner,
                           FAR pb_ostream_t *stream);

/****************************************************************************
 * Name: settings_store_decode
 *
 * Description:
 *   Read an owner's values from its file, once its schema is registered.
 *   A value its schema no longer allows is left at the default, and the
 *   owner is marked as changed, so that its file is written again.
 *
 * Returned Value:
 *   true on success; false if the file does not decode, and then the
 *   values read so far are kept.
 *
 ****************************************************************************/

bool settings_store_decode(FAR struct settings_store_s *store,
                           FAR const char *owner, FAR pb_istream_t *stream);

#endif /* __PNUT_OS_SYSTEM_SETTINGS_STORE_H */
