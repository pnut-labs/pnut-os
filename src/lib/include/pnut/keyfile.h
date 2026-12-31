/****************************************************************************
 * pnut-os/src/lib/include/pnut/keyfile.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_LIB_PNUT_KEYFILE_H
#define __PNUT_OS_LIB_PNUT_KEYFILE_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A key's name, with its NUL, and the longest key, in bytes */

#define PNUT_KEY_NAME_MAX         32
#define PNUT_KEY_MAX              64

/* The path of a key file and its purpose, each with its NUL */

#define PNUT_KEYFILE_PATH_MAX     128
#define PNUT_KEYFILE_PURPOSE_MAX  64

/* The secret that seals a file, in bytes; and as Settings keeps it, a text
 * of 64 hexadecimal digits, with its NUL
 */

#define PNUT_KEYFILE_SECRET       32
#define PNUT_KEYFILE_SECRET_TEXT  (2 * PNUT_KEYFILE_SECRET + 1)

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A key: a name of the program's choice, and its bytes */

struct pnut_key_s
{
  char name[PNUT_KEY_NAME_MAX];
  uint8_t len;
  uint8_t data[PNUT_KEY_MAX];
};

/* A program's keys in one file, sealed (RFC 0023): for a list of keys,
 * which Settings has no room for.  The file is encrypted, and any change
 * of it told, under one secret of the program's own, which Settings keeps
 * (RFC 0025): in the program's settings message, a string of a max_size of
 * 65 with secret and keep_on_reset set:
 *
 *   string keys = 1 [(pnut.setting) = { secret: true,
 *                                       keep_on_reset: true },
 *                    (nanopb).max_size = 65];
 *
 * With keep_on_reset, a reset of the program's settings to their defaults
 * leaves the secret as it is, and the file still opens.  Without it a
 * reset removes the secret, and every key in the file is lost.
 *
 * At its start the program:
 *
 *   1. calls pnut_keyfile_init(), which takes the memory;
 *   2. asks Settings for the secret (pnut_settings_cache_get_secret()),
 *      and hands the answer, "" too, to pnut_keyfile_secret().  An error
 *      from Settings is no answer: it asks again later;
 *   3. reads the file, on a worker: pnut_keyfile_read().
 *
 * Then keys[0] to keys[count - 1] are its keys.
 *
 * The first time there is no file (-ENOENT) and no secret.  The program
 * makes one with pnut_keyfile_newsecret(), has Settings keep it, and once
 * Settings has answered OK, hands it to pnut_keyfile_secret() and may save.
 * Settings answers for a secret with keep_on_reset when it is on the flash,
 * a second or more later, so that a power cut never leaves a file whose
 * secret is lost.  An error: it was not written, and nothing is sealed with
 * it.  No answer in time: the program sets the same secret again, which is
 * answered in the same way, at once if it is on the flash.  It does so too
 * before its first save with a secret that Settings had but no file: what
 * Settings gives may not be on the flash yet.
 *
 * To keep a change it calls pnut_keyfile_seal() on its loop, then
 * pnut_keyfile_save() on a worker.  While that runs the list may change,
 * but not be sealed again (-EBUSY): the program notes the change, and
 * seals and saves again once the save has ended.
 *
 * A file that does not open is never written over: until the file has been
 * read, or found not to be there, pnut_keyfile_seal() fails with -EPERM.
 * When the owner has agreed to lose its keys, the program calls
 * pnut_keyfile_forget(), and the next save writes over it.  That is also
 * how the owner gets new keys: a reset of the settings gives none.
 *
 * A program with two files gives each a purpose of its own: under one
 * secret and one purpose, either opens in the other's place.  An older
 * copy of a file, put back, opens too: nothing here tells its age.
 *
 * The file is as safe as its secret, and that is weak until Security keeps
 * Settings' key: whoever reads the flash can open it.  It belongs under
 * /var/lib, in the program's own folder, which the program makes: a
 * factory reset erases that partition, the secret with it (RFC 0010).
 *
 * The library logs nothing; the program never logs a key or the secret.
 */

struct pnut_keyfile_s
{
  FAR struct pnut_key_s *keys;    /* The list: to read; the calls below
                                   * change it */
  uint16_t count;                 /* Keys in it */
  uint16_t max;                   /* Its room */

  /* The library's */

  FAR const char *path;
  FAR const char *purpose;
  pthread_mutex_t lock;           /* Held by a seal, a save or a read: one
                                   * at a time uses buf */
  FAR uint8_t *buf;               /* The file, sealed */
  size_t size;                    /* Its room */
  size_t len;                     /* Sealed and not saved, or saved */
  uint8_t secret[PNUT_KEYFILE_SECRET];
  bool keyed;                     /* secret is one */
  bool ready;                     /* The file was read, or is none, or may
                                   * be lost: it may be written */
  bool beside;                    /* The only copy is <path>.new: a rename
                                   * failed with the old file gone */
  atomic_bool stale;              /* What is sealed was forgotten: not to
                                   * be saved */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: pnut_keyfile_init
 *
 * Description:
 *   Take the memory for a list of keys and its file from the heap: about
 *   200 bytes for each key.  Nothing is read.
 *
 * Input Parameters:
 *   path    - The file; <path>.new is used too.  Kept, not copied.
 *   purpose - What the keys are for, such as "org.example.locks keys",
 *             the same each time, and no other file's: a file sealed for
 *             another purpose does not open.  Kept, not copied.
 *   max     - The most keys the list holds.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL for a path or a purpose empty or too long, or a max
 *   of 0; -ENOMEM.
 *
 ****************************************************************************/

int pnut_keyfile_init(FAR struct pnut_keyfile_s *kf, FAR const char *path,
                      FAR const char *purpose, uint16_t max);

/* Wipe the keys and the secret, and give the memory back: once no save and
 * no read runs
 */

void pnut_keyfile_deinit(FAR struct pnut_keyfile_s *kf);

/****************************************************************************
 * Name: pnut_keyfile_newsecret
 *
 * Description:
 *   A new secret, as the text to hand to Settings
 *   (pnut_settings_cache_set_secret()) and to pnut_keyfile_secret(); the
 *   caller wipes it (pnut_wipe()).
 *
 * Input Parameters:
 *   text - PNUT_KEYFILE_SECRET_TEXT bytes.
 *
 * Returned Value:
 *   Zero (OK); a negated errno value when there are no random bytes.
 *
 ****************************************************************************/

int pnut_keyfile_newsecret(FAR char *text);

/****************************************************************************
 * Name: pnut_keyfile_secret
 *
 * Description:
 *   Give the file its secret, as Settings keeps it; it is copied.  Not
 *   while a read runs.  What is sealed from then on is under this secret,
 *   whatever the file was under before: a new one comes here only once
 *   Settings has answered that it keeps it.
 *
 * Returned Value:
 *   Zero (OK), for "" too: there is none then; -EINVAL for a text that is
 *   no secret, and there is none.
 *
 ****************************************************************************/

int pnut_keyfile_secret(FAR struct pnut_keyfile_s *kf,
                        FAR const char *text);

/****************************************************************************
 * Name: pnut_keyfile_read
 *
 * Description:
 *   Read the file, open it, and make its keys the list.  It reads the
 *   flash: at a program's start, on a worker; the program leaves the list
 *   alone until it returns.  The list is empty after an error.
 *
 * Returned Value:
 *   Zero (OK);
 *   -ENOENT when there is no file: the list may be filled and saved;
 *   -ENOKEY when there is one, but no secret to open it with;
 *   -EBADMSG when it is damaged, cut short, not a key file, or sealed
 *   under another secret or for another purpose;
 *   -ENOTSUP when a newer version of pnut-os wrote it, or it is damaged at
 *   the version;
 *   -EFBIG when it holds more keys than the list has room for;
 *   another negated errno value when it could not be read.
 *
 ****************************************************************************/

int pnut_keyfile_read(FAR struct pnut_keyfile_s *kf);

/* Empty the list, wiped, and let the next save write over whatever file is
 * there: for the owner who agreed to lose the keys of one that does not
 * open, or wants new ones.  The file itself stays until then, and what was
 * sealed before is not saved any more: a save that has not begun fails with
 * -EINVAL until the new list is sealed.  One that a worker is writing now
 * ends as it began; the next writes over it.
 */

void pnut_keyfile_forget(FAR struct pnut_keyfile_s *kf);

/* The key of this name, or NULL */

FAR const struct pnut_key_s *
pnut_keyfile_find(FAR const struct pnut_keyfile_s *kf,
                  FAR const char *name);

/****************************************************************************
 * Name: pnut_keyfile_set
 *
 * Description:
 *   Add a key to the list, or change the one of this name; in memory
 *   alone, until it is sealed and saved.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL for a name that is empty or too long, or a key of 0
 *   or more than PNUT_KEY_MAX bytes; -ENOSPC when the list is full.
 *
 ****************************************************************************/

int pnut_keyfile_set(FAR struct pnut_keyfile_s *kf, FAR const char *name,
                     FAR const void *data, size_t len);

/* Take a key off the list, wiped: zero (OK), or -ENOENT.  Those after it
 * move up.
 */

int pnut_keyfile_remove(FAR struct pnut_keyfile_s *kf,
                        FAR const char *name);

/****************************************************************************
 * Name: pnut_keyfile_seal
 *
 * Description:
 *   Seal the list as it is now into the buffer that pnut_keyfile_save()
 *   writes, under a fresh nonce.  It takes no time to speak of, and reads
 *   and writes no file: on the loop.  What was sealed before and not
 *   saved is replaced.
 *
 * Returned Value:
 *   Zero (OK); -EBUSY while a save or a read runs: what it works on stays
 *   as it is, and the list is sealed again once it has ended;
 *   -EPERM when the file has not been read, or was and did not open;
 *   -ENOKEY without a secret; -EINVAL when something else than these calls
 *   changed the list, and no file could hold it; another negated errno
 *   value when there are no random bytes.
 *
 ****************************************************************************/

int pnut_keyfile_seal(FAR struct pnut_keyfile_s *kf);

/****************************************************************************
 * Name: pnut_keyfile_save
 *
 * Description:
 *   Write what was sealed last: whole, beside the old file, then in its
 *   place, so that a failure or a power cut leaves the old keys or the new
 *   ones.  It writes the flash: on a worker.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL when nothing was sealed, or it was forgotten since
 *   (pnut_keyfile_forget()); another negated errno value when it could not
 *   be written: it may be tried again.
 *
 ****************************************************************************/

int pnut_keyfile_save(FAR struct pnut_keyfile_s *kf);

#endif /* __PNUT_OS_LIB_PNUT_KEYFILE_H */
