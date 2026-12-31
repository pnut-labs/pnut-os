/****************************************************************************
 * pnut-os/src/mesh/mesh_keys.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_MESH_MESH_KEYS_H
#define __PNUT_OS_MESH_MESH_KEYS_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/keyfile.h>
#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/service.h>
#include <pnut/timer.h>

#include "pnut/mesh.settings.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The file, in the folder of the layer's files, and the keys it has room
 * for: two meshes with an identity and 32 channels each are 66
 */

#define MESH_KEYS_FILE         "keys"
#define MESH_KEYS_PURPOSE      "mesh keys"
#define MESH_KEYS_MAX          80

/* Sets not answered yet, at once: a provider waits for each */

#define MESH_KEYS_SETS         4

/* A provider's id and a channel's, each with its NUL: a channel's is as
 * long as a key's name in the file has room for after "<digits>.", 22
 * characters.  The interfaces' fields have room for 24: a longer one is
 * refused.
 */

#define MESH_KEYS_MESH_MAX     64
#define MESH_KEYS_CHANNEL_MAX  (PNUT_KEY_NAME_MAX - 9)

/* The longest identity and the longest channel's key, in bytes */

#define MESH_KEYS_IDENTITY     PNUT_KEY_MAX
#define MESH_KEYS_CHANNEL      32

/* The waits, in ms: before Settings is asked again, before the file is read
 * again, each doubling to the longest
 */

#define MESH_KEYS_ASK          5000
#define MESH_KEYS_RETRY        30000
#define MESH_KEYS_WAIT_MAX     600000

/* Times the secret is given to Settings before the key is refused */

#define MESH_KEYS_TRIES        3

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* What is known of the file.  mesh_choice.h has names like these with other
 * numbers: translate one into the other by name, never assign it.
 */

enum mesh_keyfile_e
{
  MESH_KEYFILE_UNREAD = 0,        /* Nothing yet: Settings, or the flash,
                                   * has not answered */
  MESH_KEYFILE_KNOWN,             /* Read; or there is none, and no keys */
  MESH_KEYFILE_LOST,              /* It does not open: damaged, its secret
                                   * gone, or too many keys in it */
  MESH_KEYFILE_NEWER              /* A newer system wrote it */
};

/* The owner's keys of every mesh (RFC 0039, Keys): the identity on each,
 * and the key of each channel the owner added.  They are in one sealed file
 * (pnut/keyfile.h), its secret the setting mesh.keys (RFC 0025).  This
 * opens the settings of the owner "mesh", and with them the module's log
 * level: nothing else of the program opens them.
 *
 * A mesh is named by its provider's id, and a provider is given the keys of
 * its own id alone.  In the file a key's name begins with the first 8
 * hexadecimal digits of the id's SHA-256: "<digits>.id" is the identity,
 * "<digits>.<channel's id>" a channel's key.  Two ids can have the same
 * digits, made so on purpose: whoever calls has checked first that the id
 * is the one these digits belong to (the <digits>.about record).
 *
 * A name of another form is kept, and saved again, so that an older system
 * loses nothing a newer one wrote.  So a new kind of key never begins with
 * "<digits>.": what follows that is taken for a channel, and is removed
 * when the mesh has no such channel.
 *
 * The keys in memory are those on the flash: a new one is there once it is
 * saved, and until then the one it replaces.  One write runs at a time;
 * what is asked meanwhile waits for it.
 *
 * Nothing is written over a file that is lost or newer, and no key is made
 * here.  Nothing is sealed with a secret that may not be on the flash:
 * unless the file opened with it, Settings is given it, a new one or the
 * one it has, before the first save, and answers once it is there.  No key,
 * no name of one and no secret is logged.
 *
 * All of it is called on the loop, and both functions below are called
 * there, never from inside a call to this file.  They may call it.
 */

struct mesh_keys_ops_s
{
  /* The file became known, lost or newer (enum mesh_keyfile_e): once after
   * the start, and once more when a lost one was written over.  why is 0,
   * or the negated errno value that pnut_keyfile_read() gave.
   */

  CODE void (*state)(FAR void *arg, uint8_t state, int why);

  /* What became of a mesh_keys_set() that was taken: 0, the key is on the
   * flash and in use; a negated errno value, it is not, and nothing changed
   * (MeshProviderError's STORE).  The request, mesh and channel ("" for the
   * identity) are those given with it.  The request's connection may have
   * closed meanwhile.  After a lost file was written over, state is called
   * first.
   */

  CODE void (*saved)(FAR void *arg, FAR const struct pnut_request_s *req,
                     FAR const char *mesh, FAR const char *channel,
                     int ret);
};

struct mesh_keys_config_s
{
  FAR const char *dir;            /* The layer's files; kept, not copied.
                                   * It is there already: nothing here makes
                                   * it */
  FAR const struct mesh_keys_ops_s *ops;
  FAR void *arg;                  /* Passed to both */
  uint32_t ask;                   /* ms; 0 for MESH_KEYS_ASK */
  uint32_t retry;                 /* ms; 0 for MESH_KEYS_RETRY */
};

/* A key to save, waiting for its turn */

struct mesh_keys_set_s
{
  struct pnut_request_s req;
  char mesh[MESH_KEYS_MESH_MAX];
  char channel[MESH_KEYS_CHANNEL_MAX];
  struct pnut_key_s key;
};

struct mesh_keys_s
{
  FAR struct pnut_module_s *module;
  struct mesh_keys_config_s config;
  struct pnut_mesh_settings_s settings;
  struct pnut_keyfile_s file;
  char path[PNUT_KEYFILE_PATH_MAX];

  uint8_t state;                  /* enum mesh_keyfile_e */
  uint8_t step;                   /* What runs, one at a time */
  bool started;
  bool agreed;                    /* mesh_keys_forget(), for the next set */
  bool removed;                   /* A key went that the file still has */
  bool setting;                   /* The save is sets[0]'s */
  uint8_t tries;                  /* A new secret given to Settings */
  uint8_t nsets;
  struct mesh_keys_set_s sets[MESH_KEYS_SETS];

  /* The secret, Settings' or a new one, while it may not be on the flash;
   * else ""
   */

  char untold[PNUT_KEYFILE_SECRET_TEXT];
  int ret;                        /* The worker's */
  uint32_t wait;                  /* The next wait, in ms */
  FAR struct pnut_timer_s *timer;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_keys_start
 *
 * Description:
 *   Open the layer's settings, ask for the secret, and read the file on a
 *   worker; ops->state says when it is known.  It takes about 16 KB from
 *   the heap and a connection to Settings.
 *
 *   The loop needs room for three timers more, beside the connection's: one
 *   while this waits to try again, one while its settings do, and one as
 *   either begins the next wait.  Without room the keys may stay
 *   MESH_KEYFILE_UNREAD, with an error in the log.
 *
 *   While Settings or the flash gives no answer, that is asked again for as
 *   long as it takes: a mistake here would be taken for lost keys.
 *
 * Input Parameters:
 *   keys   - It stays where it is until mesh_keys_deinit().
 *   module - The module it belongs to, on a running loop with a worker; it
 *            logs as that.
 *   config - Copied.
 *
 * Returned Value:
 *   Zero (OK); a negated errno value, and nothing is open or taken.
 *
 ****************************************************************************/

int mesh_keys_start(FAR struct mesh_keys_s *keys,
                    FAR struct pnut_module_s *module,
                    FAR const struct mesh_keys_config_s *config);

/* The end, in two steps, both harmless for a zeroed one that did not start.
 * Stop, from the module's stop handler: the settings are closed, what waits
 * is wiped, and neither function is called any more, so a set not answered
 * yet never is; its key may be on the flash all the same.  From then on no
 * key is taken, removed or forgotten; those there can still be found.
 * Deinit, after pnut_loop_destroy(): a worker may write the file until
 * then.  It wipes the keys and gives the memory back.
 */

void mesh_keys_stop(FAR struct mesh_keys_s *keys);
void mesh_keys_deinit(FAR struct mesh_keys_s *keys);

/* What is known of the file now: enum mesh_keyfile_e */

uint8_t mesh_keys_state(FAR const struct mesh_keys_s *keys);

/****************************************************************************
 * Name: mesh_keys_find
 *
 * Description:
 *   A key as it is on the flash: the owner's identity on a mesh, or a
 *   channel's key.
 *
 * Input Parameters:
 *   mesh    - The provider's id.
 *   channel - The channel's id; NULL or "" for the identity.
 *
 * Returned Value:
 *   The key, to be used before the handler returns; NULL for none, which is
 *   the answer to everything unless the file is known.  With the file
 *   known, no identity where the mesh's about record names one means that
 *   it is lost.
 *
 ****************************************************************************/

FAR const struct pnut_key_s *
mesh_keys_find(FAR const struct mesh_keys_s *keys, FAR const char *mesh,
               FAR const char *channel);

/****************************************************************************
 * Name: mesh_keys_channel
 *
 * Description:
 *   The channels of a mesh whose keys are here, by index from 0: to take
 *   out those the mesh no longer has, or to list them when the list of its
 *   channels is lost.  Removing one moves those after it down by one.
 *
 * Returned Value:
 *   The channel's id, good until a key is set or removed; NULL past the
 *   last.
 *
 ****************************************************************************/

FAR const char *mesh_keys_channel(FAR const struct mesh_keys_s *keys,
                                  FAR const char *mesh, int index);

/****************************************************************************
 * Name: mesh_keys_set
 *
 * Description:
 *   Keep a key, new or in place of the one of its name.  Before the first
 *   save, with no file or a lost one, Settings is given the secret: so an
 *   answer can take half a minute where Settings does not answer.  Every
 *   key that waits by then is refused with that one, -ETIMEDOUT.
 *
 * Input Parameters:
 *   mesh, channel - As mesh_keys_find()'s.
 *   data, len     - The key: MESH_KEYS_IDENTITY bytes at most, a channel's
 *                   MESH_KEYS_CHANNEL.  Copied; the caller wipes its own.
 *   req           - Whom it is for, given back with the answer.  Copied.
 *
 * Returned Value:
 *   Zero (OK), and ops->saved is called later, once.  Any other, and it is
 *   not called:
 *   -EAGAIN while the file is not known, and after mesh_keys_stop();
 *   -EPERM for a file that is lost, without mesh_keys_forget() before, and
 *   -ENOTSUP for a newer system's (MeshProviderError's KEYS_LOST, both);
 *   -EINVAL for an id or a key that is empty or too long, or a channel
 *   named "id", which is the identity's name;
 *   -EBUSY with MESH_KEYS_SETS waiting, or as many jobs as the loop takes;
 *   -ENOSPC when the file has no room for one more, or another negated
 *   errno value when it could not begin: ops->saved gives these to one that
 *   waited for its turn.
 *
 ****************************************************************************/

int mesh_keys_set(FAR struct mesh_keys_s *keys, FAR const char *mesh,
                  FAR const char *channel, FAR const void *data, size_t len,
                  FAR const struct pnut_request_s *req);

/****************************************************************************
 * Name: mesh_keys_remove
 *
 * Description:
 *   Take a channel's key out: at once here, and out of the file with a
 *   write of its own soon, or the next one.  Nobody is told: should that
 *   write fail, the key is here again after a restart, and is removed again
 *   when its channel is not in the mesh's list.  One still being set is not
 *   here yet, and stays.  The identity is never removed, only replaced.
 *
 * Returned Value:
 *   Zero (OK); -ENOENT for none, which is the answer to everything unless
 *   the file is known, and after mesh_keys_stop().
 *
 ****************************************************************************/

int mesh_keys_remove(FAR struct mesh_keys_s *keys, FAR const char *mesh,
                     FAR const char *channel);

/****************************************************************************
 * Name: mesh_keys_forget
 *
 * Description:
 *   The owner agreed to lose a file that does not open, every mesh's keys
 *   in it: the next mesh_keys_set() alone may write over it.  Call it right
 *   before that one, with the new identity in hand: until it is saved the
 *   file stays as it is, and lost, and so it stays when the save fails.
 *
 * Returned Value:
 *   Zero (OK); -EPERM for a file that is not lost: a newer system's is not
 *   written over, and in one that opens a new identity takes the place of
 *   the old one beside the other keys; -EPERM too after mesh_keys_stop();
 *   -EBUSY while a key is being saved over the file already.
 *
 ****************************************************************************/

int mesh_keys_forget(FAR struct mesh_keys_s *keys);

#endif /* __PNUT_OS_MESH_MESH_KEYS_H */
