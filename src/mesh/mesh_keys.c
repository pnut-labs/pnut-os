/****************************************************************************
 * pnut-os/src/mesh/mesh_keys.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The sealed file of the owner's keys (mesh_keys.h).  From the start:
 *
 *   ASKING    Settings for the secret; again, for as long as it takes
 *   READING   the file, on a worker; again, while the flash fails
 *   IDLE      the file is known, lost or newer
 *
 * and for each key to save:
 *
 *   TELLING   Settings the secret, a new one where there is none; three
 *             times at most
 *   SAVING    the list, sealed with the new key in it, on a worker
 *
 * No file is sealed with a secret that may not be on the flash: a power cut
 * would leave a file nobody can open.  It is there if the file opened with
 * it, or once Settings has answered for it (RFC 0025).  One that Settings
 * gives at the start may not be: Settings has a secret in memory before it
 * is written, and after a write that failed.  So it is told that one again,
 * and answers at once where it is on the flash.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <pnut/crypto.h>
#include <pnut/log.h>
#include <pnut/msg.h>
#include <pnut/worker.h>

#include "mesh_keys.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A name in the file: the digits, a dot, and the identity's word or a
 * channel's id
 */

#define KEYS_PREFIX    9
#define KEYS_IDENTITY  "id"

/****************************************************************************
 * Private Types
 ****************************************************************************/

enum keys_step_e
{
  KEYS_IDLE = 0,
  KEYS_ASKING,
  KEYS_READING,
  KEYS_TELLING,
  KEYS_SAVING
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void keys_ask(FAR struct mesh_keys_s *keys);
static void keys_read(FAR struct mesh_keys_s *keys);
static int keys_tell(FAR struct mesh_keys_s *keys);
static void keys_refuse(FAR struct mesh_keys_s *keys, int ret);
static void keys_next(FAR struct mesh_keys_s *keys);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: keys_name
 *
 * Description:
 *   A key's name in the file, PNUT_KEY_NAME_MAX bytes; -EINVAL for an id
 *   that has none.
 *
 ****************************************************************************/

static int keys_name(FAR const char *mesh, FAR const char *channel,
                     FAR char *name)
{
  uint8_t hash[PNUT_SHA256_BYTES];
  size_t len = strnlen(mesh, MESH_KEYS_MESH_MAX);

  if (len == 0 || len == MESH_KEYS_MESH_MAX)
    {
      return -EINVAL;
    }

  if (channel == NULL || channel[0] == '\0')
    {
      channel = KEYS_IDENTITY;
    }
  else if (strcmp(channel, KEYS_IDENTITY) == 0 ||
           strnlen(channel, MESH_KEYS_CHANNEL_MAX) == MESH_KEYS_CHANNEL_MAX)
    {
      return -EINVAL;
    }

  pnut_sha256(mesh, len, hash);
  snprintf(name, PNUT_KEY_NAME_MAX, "%02x%02x%02x%02x.%s", hash[0], hash[1],
           hash[2], hash[3], channel);
  return OK;
}

/****************************************************************************
 * Name: keys_again
 ****************************************************************************/

static void keys_again(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct mesh_keys_s *keys = arg;
  int ret;

  keys->timer = NULL;
  switch (keys->step)
    {
      case KEYS_ASKING:
        keys_ask(keys);
        break;

      case KEYS_READING:
        keys_read(keys);
        break;

      case KEYS_TELLING:
        ret = keys_tell(keys);
        if (ret < 0)
          {
            keys_refuse(keys, ret);
          }
        break;

      default:
        break;
    }
}

/****************************************************************************
 * Name: keys_wait
 *
 * Description:
 *   The step under way again, after first ms, and twice as long each time.
 *
 ****************************************************************************/

static int keys_wait(FAR struct mesh_keys_s *keys, uint32_t first)
{
  int ret;

  keys->wait = keys->wait == 0 ? first : keys->wait * 2;
  if (keys->wait > MESH_KEYS_WAIT_MAX)
    {
      keys->wait = MESH_KEYS_WAIT_MAX;
    }

  ret = pnut_timer_start(keys->module->loop, keys->wait, 0, keys_again,
                         keys, &keys->timer);
  if (ret < 0)
    {
      keys->timer = NULL;
      pnut_log(keys->module, PNUT_LOG_ERROR,
               "The owner's keys: no timer to try again: %d", ret);
    }

  return ret;
}

/****************************************************************************
 * Name: keys_was_read
 ****************************************************************************/

static void keys_was_read(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct mesh_keys_s *keys = arg;
  FAR const char *lost = NULL;
  int ret = keys->ret;

  if (!keys->started)
    {
      return;
    }

  switch (ret)
    {
      case OK:
        keys->state = MESH_KEYFILE_KNOWN;
        pnut_wipe(keys->untold, sizeof(keys->untold));
        pnut_log(keys->module, PNUT_LOG_INFO, "The owner's keys: %u read",
                 keys->file.count);
        break;

      case -ENOENT:
        keys->state = MESH_KEYFILE_KNOWN;
        pnut_log(keys->module, PNUT_LOG_INFO, "The owner's keys: none yet");
        break;

      case -ENOKEY:
        lost = "what seals them is gone from Settings";
        break;

      case -EBADMSG:
        lost = "their file is damaged, or sealed with something else";
        break;

      case -EFBIG:
        lost = "their file holds more than there is room for";
        break;

      case -ENOTSUP:
        keys->state = MESH_KEYFILE_NEWER;
        pnut_wipe(keys->untold, sizeof(keys->untold));
        pnut_log(keys->module, PNUT_LOG_WARNING,
                 "The owner's keys: a newer system wrote their file; it "
                 "stays as it is");
        break;

      default:
        pnut_log(keys->module, PNUT_LOG_WARNING,
                 "Cannot read the owner's keys: %d; again later", ret);
        keys_wait(keys, keys->config.retry);
        return;
    }

  if (lost != NULL)
    {
      keys->state = MESH_KEYFILE_LOST;
      pnut_log(keys->module, PNUT_LOG_WARNING,
               "The owner's keys are lost: %s", lost);
    }

  keys->step = KEYS_IDLE;
  keys->config.ops->state(keys->config.arg, keys->state, ret);
}

/****************************************************************************
 * Name: keys_read
 ****************************************************************************/

static void keys_run_read(FAR void *arg)
{
  FAR struct mesh_keys_s *keys = arg;

  keys->ret = pnut_keyfile_read(&keys->file);
}

static void keys_read(FAR struct mesh_keys_s *keys)
{
  keys->step = KEYS_READING;
  if (pnut_job_submit(keys->module->loop, keys_run_read, keys_was_read,
                      keys) < 0)
    {
      keys_wait(keys, keys->config.retry);
    }
}

/****************************************************************************
 * Name: keys_ask
 *
 * Description:
 *   The secret from Settings.  An error is no answer: taken for "none", a
 *   file that is there would be lost.
 *
 ****************************************************************************/

static void keys_got(FAR struct pnut_settings_cache_s *cache, int status,
                     uint32_t code, FAR const char *value, FAR void *arg)
{
  FAR struct mesh_keys_s *keys = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(keys->module, PNUT_LOG_WARNING,
               "No answer from Settings about the owner's keys: status %d, "
               "code %lu; again later", status, (unsigned long)code);
      keys_wait(keys, keys->config.ask);
      return;
    }

  if (pnut_keyfile_secret(&keys->file, value) < 0)
    {
      pnut_log(keys->module, PNUT_LOG_WARNING,
               "What Settings has to seal the owner's keys cannot do it");
    }
  else
    {
      strlcpy(keys->untold, value, sizeof(keys->untold));
    }

  keys->wait = 0;
  keys_read(keys);
}

static void keys_ask(FAR struct mesh_keys_s *keys)
{
  if (pnut_mesh_settings_get_keys(&keys->settings, keys_got, keys) < 0)
    {
      keys_wait(keys, keys->config.ask);
    }
}

static void keys_changed(FAR struct pnut_settings_cache_s *cache, int index,
                         FAR void *arg)
{
  FAR struct mesh_keys_s *keys = arg;

  if (index == PNUT_SETTINGS_CACHE_ALL && keys->step == KEYS_ASKING)
    {
      keys_ask(keys);
    }
}

/****************************************************************************
 * Name: keys_answer
 *
 * Description:
 *   The first set is over: the key in the list, if it is on the flash, and
 *   whoever gave it told.  The caller goes on with keys_next().
 *
 ****************************************************************************/

static void keys_answer(FAR struct mesh_keys_s *keys, int ret)
{
  FAR const struct mesh_keys_ops_s *ops = keys->config.ops;
  struct mesh_keys_set_s set = keys->sets[0];

  keys->nsets--;
  memmove(&keys->sets[0], &keys->sets[1],
          keys->nsets * sizeof(keys->sets[0]));
  pnut_wipe(&keys->sets[keys->nsets], sizeof(keys->sets[0]));

  if (ret == OK)
    {
      pnut_keyfile_set(&keys->file, set.key.name, set.key.data,
                       set.key.len);
    }

  pnut_wipe(&set.key, sizeof(set.key));

  if (ret == OK && keys->state == MESH_KEYFILE_LOST)
    {
      keys->state = MESH_KEYFILE_KNOWN;
      ops->state(keys->config.arg, keys->state, OK);
    }

  if (keys->started)
    {
      ops->saved(keys->config.arg, &set.req, set.mesh, set.channel, ret);
    }
}

/****************************************************************************
 * Name: keys_saved
 ****************************************************************************/

static void keys_saved(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct mesh_keys_s *keys = arg;

  keys->step = KEYS_IDLE;
  if (!keys->started)
    {
      return;
    }

  if (keys->ret < 0)
    {
      pnut_log(keys->module, PNUT_LOG_WARNING,
               "Cannot save the owner's keys: %d", keys->ret);
    }

  if (keys->setting)
    {
      keys->setting = false;
      keys_answer(keys, keys->ret);
    }

  keys_next(keys);
}

/****************************************************************************
 * Name: keys_save
 *
 * Description:
 *   Seal the list, with the first set's key in it, and write it.  The key
 *   it replaces is back in the list at once: the list is what is on the
 *   flash until the new one is.
 *
 ****************************************************************************/

static void keys_run_save(FAR void *arg)
{
  FAR struct mesh_keys_s *keys = arg;

  keys->ret = pnut_keyfile_save(&keys->file);
}

static int keys_save(FAR struct mesh_keys_s *keys)
{
  FAR const struct pnut_key_s *key = &keys->sets[0].key;
  FAR const struct pnut_key_s *found;
  bool setting = keys->nsets > 0;
  struct pnut_key_s old;
  int ret = OK;

  memset(&old, 0, sizeof(old));
  if (setting)
    {
      found = pnut_keyfile_find(&keys->file, key->name);
      if (found != NULL)
        {
          old = *found;
        }

      ret = pnut_keyfile_set(&keys->file, key->name, key->data, key->len);
    }

  if (ret == OK)
    {
      ret = pnut_keyfile_seal(&keys->file);
      if (setting && old.len > 0)
        {
          pnut_keyfile_set(&keys->file, old.name, old.data, old.len);
        }
      else if (setting)
        {
          pnut_keyfile_remove(&keys->file, key->name);
        }
    }

  pnut_wipe(&old, sizeof(old));

  if (ret == OK)
    {
      ret = pnut_job_submit(keys->module->loop, keys_run_save, keys_saved,
                            keys);
    }

  if (ret < 0)
    {
      pnut_log(keys->module, PNUT_LOG_WARNING,
               "Cannot begin to save the owner's keys: %d", ret);
      return ret;
    }

  keys->step    = KEYS_SAVING;
  keys->setting = setting;
  keys->removed = false;
  return OK;
}

/****************************************************************************
 * Name: keys_begin
 *
 * Description:
 *   Begin with the first set, or with what was removed: with the secret,
 *   unless it is on the flash.
 *
 ****************************************************************************/

static int keys_begin(FAR struct mesh_keys_s *keys)
{
  int ret;

  if (keys->nsets == 0 ||
      (keys->file.keyed && keys->untold[0] == '\0'))
    {
      return keys_save(keys);
    }

  if (keys->untold[0] == '\0')
    {
      ret = pnut_keyfile_newsecret(keys->untold);
      if (ret < 0)
        {
          pnut_log(keys->module, PNUT_LOG_WARNING,
                   "No random bytes to seal the owner's keys: %d", ret);
          return ret;
        }
    }

  keys->tries = 0;
  keys->wait  = 0;
  return keys_tell(keys);
}

/****************************************************************************
 * Name: keys_next
 ****************************************************************************/

static void keys_next(FAR struct mesh_keys_s *keys)
{
  int ret;

  while (keys->started && keys->step == KEYS_IDLE &&
         (keys->nsets > 0 || keys->removed))
    {
      ret = keys_begin(keys);
      if (ret < 0 && keys->nsets > 0)
        {
          keys_answer(keys, ret);
        }
      else if (ret < 0)
        {
          keys->removed = false;
        }
    }
}

/****************************************************************************
 * Name: keys_refuse
 *
 * Description:
 *   The first set is refused: nothing can be sealed for it.  Where Settings
 *   gave no answer all that time, those behind have waited as long, and are
 *   refused too.
 *
 ****************************************************************************/

static void keys_refuse(FAR struct mesh_keys_s *keys, int ret)
{
  int n = ret == -ETIMEDOUT ? keys->nsets : 1;

  while (n-- > 0 && keys->started)
    {
      keys_answer(keys, ret);
    }

  keys_next(keys);
}

/****************************************************************************
 * Name: keys_told
 *
 * Description:
 *   Settings answered for the secret, or did not.  Without its OK nothing is
 *   sealed: the same secret again, now where there was no answer, and else
 *   with the next key, since Settings may have written it by then.
 *
 ****************************************************************************/

static int keys_tell_again(FAR struct mesh_keys_s *keys)
{
  int ret = -ETIMEDOUT;

  if (keys->tries < MESH_KEYS_TRIES)
    {
      ret = keys_wait(keys, keys->config.ask);
    }

  if (ret < 0)
    {
      keys->step = KEYS_IDLE;
    }

  return ret;
}

static void keys_told(FAR struct pnut_settings_cache_s *cache, int status,
                      uint32_t code, FAR void *arg)
{
  FAR struct mesh_keys_s *keys = arg;
  int ret;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(keys->module, PNUT_LOG_WARNING,
               "Settings did not keep what seals the owner's keys: status "
               "%d, code %lu", status, (unsigned long)code);
    }

  switch (status)
    {
      case PNUT_STATUS_OK:
        pnut_keyfile_secret(&keys->file, keys->untold);
        pnut_wipe(keys->untold, sizeof(keys->untold));
        keys->step = KEYS_IDLE;
        ret = keys_save(keys);
        break;

      case PNUT_STATUS_BUSY:
      case PNUT_STATUS_TIMEOUT:
      case PNUT_STATUS_UNAVAILABLE:
        ret = keys_tell_again(keys);
        break;

      default:
        keys->step = KEYS_IDLE;
        ret = -EIO;
        break;
    }

  if (ret < 0)
    {
      keys_refuse(keys, ret);
    }
}

static int keys_tell(FAR struct mesh_keys_s *keys)
{
  keys->step = KEYS_TELLING;
  keys->tries++;
  return pnut_mesh_settings_set_keys(&keys->settings, keys->untold,
                                     keys_told, keys) < 0 ?
         keys_tell_again(keys) : OK;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int mesh_keys_start(FAR struct mesh_keys_s *keys,
                    FAR struct pnut_module_s *module,
                    FAR const struct mesh_keys_config_s *config)
{
  int ret;

  memset(keys, 0, sizeof(*keys));
  keys->module = module;
  keys->config = *config;
  if (keys->config.ask == 0)
    {
      keys->config.ask = MESH_KEYS_ASK;
    }

  if (keys->config.retry == 0)
    {
      keys->config.retry = MESH_KEYS_RETRY;
    }

  ret = snprintf(keys->path, sizeof(keys->path), "%s/%s", config->dir,
                 MESH_KEYS_FILE);
  if (ret >= (int)sizeof(keys->path))
    {
      return -ENAMETOOLONG;
    }

  ret = pnut_keyfile_init(&keys->file, keys->path, MESH_KEYS_PURPOSE,
                          MESH_KEYS_MAX);
  if (ret < 0)
    {
      return ret;
    }

  keys->step    = KEYS_ASKING;
  keys->started = true;
  ret = pnut_mesh_settings_open(module, keys_changed, keys,
                                &keys->settings);
  if (ret < 0)
    {
      keys->started = false;
      pnut_keyfile_deinit(&keys->file);
    }

  return ret;
}

void mesh_keys_stop(FAR struct mesh_keys_s *keys)
{
  if (!keys->started)
    {
      return;
    }

  keys->started = false;
  if (keys->timer != NULL)
    {
      pnut_timer_cancel(keys->module->loop, keys->timer);
      keys->timer = NULL;
    }

  pnut_mesh_settings_close(&keys->settings);
  pnut_wipe(keys->sets, sizeof(keys->sets));
  pnut_wipe(keys->untold, sizeof(keys->untold));
  keys->nsets = 0;
}

void mesh_keys_deinit(FAR struct mesh_keys_s *keys)
{
  pnut_keyfile_deinit(&keys->file);
  keys->state = MESH_KEYFILE_UNREAD;
}

uint8_t mesh_keys_state(FAR const struct mesh_keys_s *keys)
{
  return keys->state;
}

FAR const struct pnut_key_s *
mesh_keys_find(FAR const struct mesh_keys_s *keys, FAR const char *mesh,
               FAR const char *channel)
{
  char name[PNUT_KEY_NAME_MAX];

  /* A worker makes the list until the file is known */

  if (keys->state != MESH_KEYFILE_KNOWN ||
      keys_name(mesh, channel, name) < 0)
    {
      return NULL;
    }

  return pnut_keyfile_find(&keys->file, name);
}

FAR const char *mesh_keys_channel(FAR const struct mesh_keys_s *keys,
                                  FAR const char *mesh, int index)
{
  char own[PNUT_KEY_NAME_MAX];
  FAR const char *name;
  uint16_t i;

  if (keys->state != MESH_KEYFILE_KNOWN || index < 0 ||
      keys_name(mesh, NULL, own) < 0)
    {
      return NULL;
    }

  for (i = 0; i < keys->file.count; i++)
    {
      name = keys->file.keys[i].name;
      if (strncmp(name, own, KEYS_PREFIX) == 0 &&
          name[KEYS_PREFIX] != '\0' && strcmp(name, own) != 0 &&
          index-- == 0)
        {
          return name + KEYS_PREFIX;
        }
    }

  return NULL;
}

int mesh_keys_set(FAR struct mesh_keys_s *keys, FAR const char *mesh,
                  FAR const char *channel, FAR const void *data, size_t len,
                  FAR const struct pnut_request_s *req)
{
  FAR struct mesh_keys_set_s *set = &keys->sets[keys->nsets];
  bool agreed = keys->agreed;
  char name[PNUT_KEY_NAME_MAX];
  size_t max;
  int ret;

  keys->agreed = false;
  if (!keys->started || keys->state == MESH_KEYFILE_UNREAD)
    {
      return -EAGAIN;
    }
  else if (keys->state == MESH_KEYFILE_NEWER)
    {
      return -ENOTSUP;
    }
  else if (keys->state == MESH_KEYFILE_LOST && !agreed)
    {
      return -EPERM;
    }

  if (channel == NULL)
    {
      channel = "";
    }

  max = channel[0] == '\0' ? MESH_KEYS_IDENTITY : MESH_KEYS_CHANNEL;
  ret = keys_name(mesh, channel, name);
  if (ret < 0 || len == 0 || len > max)
    {
      return -EINVAL;
    }

  if (keys->nsets == MESH_KEYS_SETS)
    {
      return -EBUSY;
    }

  set->req = *req;
  strlcpy(set->mesh, mesh, sizeof(set->mesh));
  strlcpy(set->channel, channel, sizeof(set->channel));
  strlcpy(set->key.name, name, sizeof(set->key.name));
  memcpy(set->key.data, data, len);
  set->key.len = (uint8_t)len;
  keys->nsets++;

  /* Behind others, or after an answer that is being given now, it comes to
   * its turn by itself
   */

  if (keys->step == KEYS_IDLE && keys->nsets == 1)
    {
      ret = keys_begin(keys);
      if (ret < 0)
        {
          pnut_wipe(set, sizeof(*set));
          keys->nsets = 0;
        }
    }

  return ret;
}

int mesh_keys_remove(FAR struct mesh_keys_s *keys, FAR const char *mesh,
                     FAR const char *channel)
{
  char name[PNUT_KEY_NAME_MAX];

  if (!keys->started || keys->state != MESH_KEYFILE_KNOWN ||
      channel == NULL || channel[0] == '\0' ||
      keys_name(mesh, channel, name) < 0 ||
      pnut_keyfile_remove(&keys->file, name) < 0)
    {
      return -ENOENT;
    }

  keys->removed = true;
  if (keys->step == KEYS_IDLE && keys->nsets == 0 && keys_save(keys) < 0)
    {
      keys->removed = false;
    }

  return OK;
}

int mesh_keys_forget(FAR struct mesh_keys_s *keys)
{
  if (!keys->started || keys->state != MESH_KEYFILE_LOST)
    {
      return -EPERM;
    }

  /* What is sealed for that key would be forgotten too */

  if (keys->nsets > 0)
    {
      return -EBUSY;
    }

  pnut_keyfile_forget(&keys->file);
  keys->agreed = true;
  return OK;
}
