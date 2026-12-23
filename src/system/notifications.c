/****************************************************************************
 * pnut-os/src/system/notifications.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Notifications (RFC 0020), a module of the system program.  A service
 * posts for the app that handles its events (RFC 0037), an app for
 * itself; the app's manifest names the channel.  The owner is asked the
 * first time an app posts, built-in ones too: its notifications are held
 * until the answer.  A level is the channel's (the owner's, or the
 * manifest's), Quiet at most for an app allowed quietly, Silent under Do
 * not disturb.  Normal and Urgent ones vibrate through Haptics, once in a
 * gathering window, and not while the owner types.  The answers and
 * the owner's levels are Notifications' settings, in slots, mirrored here
 * so that they hold at once.  Only the system UI and the developer's
 * shell read what was posted.  The topic carries counts, ids and the apps
 * of the newest few, never a title or a text; any program can read it.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <pb_decode.h>

#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/msg.h>
#include <pnut/settings_cache.h>
#include <pnut/timer.h>

#include "pnut/notifications.topics.h"

#include "notifications.h"
#include "programs.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NOTIF_SERVICE      "notifications"
#define NOTIF_HAPTICS      "haptics"
#define NOTIF_CONNS        8
#define NOTIF_GATHER_MS    5000
#define NOTIF_EXPIRY_MS    (3600 * 1000)
#define NOTIF_MANIFEST_MAX PNUT_APP_MANIFEST_SIZE
#define NOTIF_APPS_MAX     64     /* Manifests listed by Apps */
#define NOTIF_PAGE_APPS    4

#define NOTIF_APP(i)       (PNUT_NOTIFICATIONS_SETTINGS_APP_0 + (i))
#define NOTIF_ANSWER(i)    (PNUT_NOTIFICATIONS_SETTINGS_ANSWER_0 + (i))
#define NOTIF_CHAN(i)      (PNUT_NOTIFICATIONS_SETTINGS_CHAN_0 + (i))
#define NOTIF_LEVEL(i)     (PNUT_NOTIFICATIONS_SETTINGS_LEVEL_0 + (i))

#define NOTIF_QUIET        PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_QUIET
#define NOTIF_NORMAL       PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_NORMAL
#define NOTIF_URGENT       PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_URGENT
#define NOTIF_ASK          PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_ASK
#define NOTIF_DENY         PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_DENY

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* Who calls */

enum notif_caller_e
{
  NOTIF_NOBODY = 0,               /* A task of no program, nor a shell */
  NOTIF_SERVICE_CALLER,           /* A program: posts for any app */
  NOTIF_APP_CALLER,               /* An app: for itself */
  NOTIF_SHELL_CALLER,             /* The developer's shell: as the UI ... */
  NOTIF_UI_CALLER                 /* ... but to allow, which is its own */
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void notif_denied(FAR struct notifications_s *n,
                         FAR const char *app);

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The settings' choices, in their enums' order */

static FAR const char * const g_notif_answers[] =
{
  "ask", "allow", "quietly", "deny"
};

static FAR const char * const g_notif_levels[] =
{
  "silent", "quiet", "normal", "urgent"
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint64_t notif_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int64_t notif_now(FAR struct notifications_s *n)
{
  return n->config.now != NULL ? n->config.now(n->config.clock) :
                                 (int64_t)time(NULL);
}

static bool notif_ready(FAR struct notifications_s *n)
{
  return n->settings_open && pnut_settings_cache_ready(&n->settings.cache);
}

/* An app's id: labels of lowercase letters, digits, hyphens and
 * underscores, at least two (manifest.c's rule), so that it names a file
 */

static bool notif_good_app(FAR const char *app)
{
  size_t len = strlen(app);
  bool dot = false;
  size_t i;

  if (len < 3 || len > 63 || app[0] == '.' || app[len - 1] == '.')
    {
      return false;
    }

  for (i = 0; i < len; i++)
    {
      if (app[i] == '.')
        {
          if (app[i + 1] == '.')
            {
              return false;
            }

          dot = true;
        }
      else if (!((app[i] >= 'a' && app[i] <= 'z') ||
                 (app[i] >= '0' && app[i] <= '9') ||
                 app[i] == '-' || app[i] == '_'))
        {
          return false;
        }
    }

  return dot;
}

/* An app's manifest into n->manifest: zero; -ENOENT when it has none; or
 * a negated errno when it cannot be read (-EINVAL: it does not decode)
 */

static int notif_manifest(FAR struct notifications_s *n,
                          FAR const char *app)
{
  FAR uint8_t *buf;
  pb_istream_t stream;
  char path[160];
  ssize_t len = 0;
  pb_size_t i;
  ssize_t r;
  int ret;
  int fd;

  if (!notif_good_app(app) || n->config.apps == NULL)
    {
      return -ENOENT;
    }

  snprintf(path, sizeof(path), "%s/%s.manifest", n->config.apps, app);
  fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    {
      return errno == ENOENT ? -ENOENT : -EIO;
    }

  buf = malloc(NOTIF_MANIFEST_MAX + 1);
  if (buf == NULL)
    {
      close(fd);
      return -ENOMEM;
    }

  while (len < NOTIF_MANIFEST_MAX + 1)
    {
      r = read(fd, buf + len, NOTIF_MANIFEST_MAX + 1 - len);
      if (r < 0 && errno == EINTR)
        {
          continue;
        }

      if (r <= 0)
        {
          break;
        }

      len += r;
    }

  close(fd);
  memset(&n->manifest, 0, sizeof(n->manifest));
  stream = pb_istream_from_buffer(buf, (size_t)len);
  ret = len <= NOTIF_MANIFEST_MAX &&
        pb_decode(&stream, PNUT_APP_MANIFEST_FIELDS, &n->manifest) ?
        OK : -EINVAL;
  free(buf);

  /* A channel's level none of the four: as damaged as one that does not
   * decode (nanopb checks no enum's range)
   */

  for (i = 0; ret == OK && i < n->manifest.channels_count; i++)
    {
      if ((unsigned)n->manifest.channels[i].level > NOTIF_URGENT)
        {
          ret = -EINVAL;
        }
    }

  return ret;
}

/* A channel of n->manifest, or -1 */

static int notif_channel(FAR struct notifications_s *n,
                         FAR const char *channel)
{
  pb_size_t i;

  for (i = 0; i < n->manifest.channels_count; i++)
    {
      if (strcmp(n->manifest.channels[i].id, channel) == 0)
        {
          return i;
        }
    }

  return -1;
}

/* Who calls (Ruling 3 of the plan, P6): a program with a manifest is an
 * app, one with none a service; -EAGAIN when it cannot be told now, a
 * manifest there but not read among them
 */

static int notif_caller(FAR struct notifications_s *n,
                        FAR const struct pnut_request_s *req,
                        FAR const char **programp)
{
  FAR const struct notifications_config_s *config = &n->config;
  FAR const char *program = NULL;
  int ret;

  *programp = "";
  if (config->who == NULL)
    {
      return NOTIF_UI_CALLER;
    }

  ret = config->who(config->identity, req->pid, &program);
  if (ret == -EAGAIN)
    {
      return -EAGAIN;
    }

  if (ret == -ESRCH)
    {
      if (config->origin != NULL && config->shells != NULL &&
          config->origin(config->identity, req->pid, &program) == OK &&
          programs_listed(config->shells, program))
        {
          return NOTIF_SHELL_CALLER;
        }

      return NOTIF_NOBODY;
    }

  if (ret < 0 || program == NULL)
    {
      return NOTIF_NOBODY;
    }

  *programp = program;
  if (strcmp(program, "ui") == 0)
    {
      return NOTIF_UI_CALLER;
    }

  ret = notif_manifest(n, program);
  return ret == OK ? NOTIF_APP_CALLER :
         ret == -ENOENT ? NOTIF_SERVICE_CALLER : -EAGAIN;
}

/* A write to flash that failed (R1, R23): what was asked holds for this
 * run; logged once while that file's writes fail, never with a text
 */

static void notif_tell(FAR struct notifications_s *n)
{
  int ret = notifs_failure(&n->store);

  if (ret < 0)
    {
      pnut_log(&n->module, PNUT_LOG_WARNING,
               "Not written to flash, kept until a restart: %d", ret);
    }
}

/* Refused, unless the caller is the system UI, or a shell where that will
 * do: true if it was refused and answered
 */

static bool notif_refused(FAR struct notifications_s *n,
                          FAR const struct pnut_request_s *req, bool shell)
{
  FAR const char *program;
  int caller = notif_caller(n, req, &program);

  if (caller == NOTIF_UI_CALLER || (shell && caller == NOTIF_SHELL_CALLER))
    {
      return false;
    }

  pnut_notifications_fail(&n->server, req,
                          caller == -EAGAIN ? PNUT_STATUS_UNAVAILABLE :
                                              PNUT_STATUS_DENIED, 0, NULL);
  return true;
}

static bool notif_ui_only(FAR struct notifications_s *n,
                          FAR const struct pnut_request_s *req)
{
  return notif_refused(n, req, true);
}

/****************************************************************************
 * Name: notif_slot_*
 *
 * Description:
 *   The answers' and levels' slots, mirrored from the settings: a slot is
 *   read back unless a write of it is still unanswered.
 *
 ****************************************************************************/

static FAR const char *notif_text(FAR struct notifications_s *n, int index)
{
  return (FAR const char *)&n->settings.values +
         g_pnut_notifications_settings_desc.decls[index].offset;
}

static uint8_t notif_choice(FAR const char *text,
                            FAR const char * const *names, int count,
                            uint8_t fallback)
{
  int i;

  for (i = 0; i < count; i++)
    {
      if (strcmp(text, names[i]) == 0)
        {
          return i;
        }
    }

  return fallback;
}

static void notif_sync_app(FAR struct notifications_s *n, int i)
{
  FAR struct notifications_app_slot_s *slot = &n->apps[i];
  struct notifications_app_slot_s was;

  if (slot->pending != 0)
    {
      return;
    }

  was = *slot;
  strlcpy(slot->app, notif_text(n, NOTIF_APP(i)), sizeof(slot->app));
  slot->answer = notif_choice(notif_text(n, NOTIF_ANSWER(i)),
                              g_notif_answers, 4, NOTIF_ASK);

  /* Don't allow written to Settings by another (`settings set`), or read
   * so at the start: what the app posted goes, as for an Answer (D7)
   */

  if (slot->answer == NOTIF_DENY && slot->app[0] != '\0' &&
      (was.answer != NOTIF_DENY || strcmp(was.app, slot->app) != 0))
    {
      notif_denied(n, slot->app);
    }
}

static void notif_sync_chan(FAR struct notifications_s *n, int i)
{
  FAR struct notifications_chan_slot_s *slot = &n->chans[i];

  if (slot->pending == 0)
    {
      strlcpy(slot->key, notif_text(n, NOTIF_CHAN(i)), sizeof(slot->key));
      slot->level = notif_choice(notif_text(n, NOTIF_LEVEL(i)),
                                 g_notif_levels, 4, NOTIF_NORMAL);
    }
}

static void notif_sync(FAR struct notifications_s *n, int index)
{
  int i;

  if (index == PNUT_SETTINGS_CACHE_ALL)
    {
      for (i = 0; i < NOTIFICATIONS_APP_SLOTS; i++)
        {
          notif_sync_app(n, i);
        }

      for (i = 0; i < NOTIFICATIONS_CHAN_SLOTS; i++)
        {
          notif_sync_chan(n, i);
        }
    }
  else if (index >= NOTIF_APP(0) &&
           index < NOTIF_APP(NOTIFICATIONS_APP_SLOTS))
    {
      notif_sync_app(n, index - NOTIF_APP(0));
    }
  else if (index >= NOTIF_ANSWER(0) &&
           index < NOTIF_ANSWER(NOTIFICATIONS_APP_SLOTS))
    {
      notif_sync_app(n, index - NOTIF_ANSWER(0));
    }
  else if (index >= NOTIF_CHAN(0) &&
           index < NOTIF_CHAN(NOTIFICATIONS_CHAN_SLOTS))
    {
      notif_sync_chan(n, index - NOTIF_CHAN(0));
    }
  else if (index >= NOTIF_LEVEL(0) &&
           index < NOTIF_LEVEL(NOTIFICATIONS_CHAN_SLOTS))
    {
      notif_sync_chan(n, index - NOTIF_LEVEL(0));
    }
}

static int notif_app_slot(FAR struct notifications_s *n,
                          FAR const char *app)
{
  int i;

  for (i = 0; i < NOTIFICATIONS_APP_SLOTS; i++)
    {
      if (strcmp(n->apps[i].app, app) == 0)
        {
          return i;
        }
    }

  return -1;
}

static int notif_chan_slot(FAR struct notifications_s *n,
                           FAR const char *key)
{
  int i;

  for (i = 0; i < NOTIFICATIONS_CHAN_SLOTS; i++)
    {
      if (strcmp(n->chans[i].key, key) == 0)
        {
          return i;
        }
    }

  return -1;
}

static uint8_t notif_answer_of(FAR struct notifications_s *n,
                               FAR const char *app)
{
  int i = notif_app_slot(n, app);

  return i >= 0 ? n->apps[i].answer : NOTIF_ASK;
}

static uint8_t notif_level_of(FAR struct notifications_s *n,
                              FAR const char *app, FAR const char *channel,
                              uint8_t manifest, FAR bool *owners)
{
  char key[sizeof(n->chans[0].key)];
  int i;

  snprintf(key, sizeof(key), "%s/%s", app, channel);
  i = notif_chan_slot(n, key);
  if (owners != NULL)
    {
      *owners = i >= 0;
    }

  return i >= 0 ? n->chans[i].level : manifest;
}

static void notif_slot_done(FAR struct pnut_settings_cache_s *cache,
                            int status, uint32_t code, FAR void *arg)
{
  FAR uint8_t *pending = arg;

  if (*pending > 0)
    {
      (*pending)--;
    }
}

static int notif_set(FAR struct notifications_s *n, int index,
                     FAR const char *text, FAR uint8_t *pending)
{
  pnut_setting_value_t v;
  int ret;

  memset(&v, 0, sizeof(v));
  v.which_value = PNUT_SETTING_VALUE_TEXT_TAG;
  strlcpy(v.value.text, text, sizeof(v.value.text));
  ret = pnut_settings_cache_set(&n->settings.cache, index, &v,
                                notif_slot_done, pending);
  if (ret >= 0)
    {
      (*pending)++;
    }

  return ret;
}

/* The owner's answer for app, in its slot (a new one if it has none):
 * zero; -ENOSPC with no slot left; or a negated errno when Settings
 * cannot take it now (-EBUSY, -ENOTCONN), the slot as it was.  The
 * answer goes first, the app's id after, in a new slot only: a slot
 * never names an app whose answer was not taken, and an answer changed
 * is one write, taken or refused whole.
 */

static int notif_write_answer(FAR struct notifications_s *n,
                              FAR const char *app, uint8_t answer)
{
  FAR struct notifications_app_slot_s *slot;
  struct notifications_app_slot_s was;
  int i = notif_app_slot(n, app);
  int ret;

  if (i < 0)
    {
      i = notif_app_slot(n, "");
    }

  if (i < 0)
    {
      return -ENOSPC;
    }

  slot = &n->apps[i];
  was  = *slot;
  strlcpy(slot->app, app, sizeof(slot->app));
  slot->answer = answer;
  ret = notif_set(n, NOTIF_ANSWER(i), g_notif_answers[answer],
                  &slot->pending);
  if (ret >= 0 && strcmp(was.app, app) != 0)
    {
      ret = notif_set(n, NOTIF_APP(i), app, &slot->pending);
    }

  if (ret < 0)
    {
      strlcpy(slot->app, was.app, sizeof(slot->app));
      slot->answer = was.answer;
      return ret;
    }

  return OK;
}

/* The owner's level for a channel, or none (reset): zero, -ENOSPC, or a
 * negated errno when Settings cannot take it now, the slot as it was.
 * As an answer: the level first, the channel's key after in a new slot
 * only.
 */

static int notif_write_level(FAR struct notifications_s *n,
                             FAR const char *app, FAR const char *channel,
                             uint8_t level, bool reset)
{
  FAR struct notifications_chan_slot_s *slot;
  struct notifications_chan_slot_s was;
  char key[sizeof(n->chans[0].key)];
  int ret;
  int i;

  snprintf(key, sizeof(key), "%s/%s", app, channel);
  i = notif_chan_slot(n, key);
  if (reset)
    {
      if (i >= 0)
        {
          slot = &n->chans[i];
          ret  = notif_set(n, NOTIF_CHAN(i), "", &slot->pending);
          if (ret < 0)
            {
              return ret;
            }

          slot->key[0] = '\0';
        }

      return OK;
    }

  if (i < 0)
    {
      i = notif_chan_slot(n, "");
    }

  if (i < 0)
    {
      return -ENOSPC;
    }

  slot = &n->chans[i];
  was  = *slot;
  strlcpy(slot->key, key, sizeof(slot->key));
  slot->level = level;
  ret = notif_set(n, NOTIF_LEVEL(i), g_notif_levels[level], &slot->pending);
  if (ret >= 0 && strcmp(was.key, key) != 0)
    {
      ret = notif_set(n, NOTIF_CHAN(i), key, &slot->pending);
    }

  if (ret < 0)
    {
      strlcpy(slot->key, was.key, sizeof(slot->key));
      slot->level = was.level;
      return ret;
    }

  return OK;
}

/****************************************************************************
 * Name: notif_publish, notif_alert
 ****************************************************************************/

static void notif_publish(FAR struct notifications_s *n)
{
  pnut_notifications_info_t info;
  pb_size_t j;
  bool seen;
  int i;

  if (n->topic == NULL)
    {
      return;
    }

  memset(&info, 0, sizeof(info));
  info.version = ++n->version;
  info.count   = n->store.nnow;
  if (n->store.nnow > 0)
    {
      info.newest       = n->store.now[n->store.nnow - 1].id;
      info.newest_level = n->store.now[n->store.nnow - 1].level;
    }

  for (i = 0; i < NOTIFICATIONS_ASKING; i++)
    {
      info.asking += n->waiting[i].app[0] != '\0' && n->waiting[i].asked;
    }

  info.dnd  = notif_ready(n) && n->settings.values.dnd;
  info.held = n->held;
  info.arrived       = n->arrived;
  info.arrived_level = n->arrived_level;
  info.arrived_id    = n->arrived_id;

  /* The indicator's apps: the newest Quiet and louder ones', each once */

  for (i = n->store.nnow - 1; i >= 0 && info.noted_count < 3; i--)
    {
      if (n->store.now[i].level < NOTIF_QUIET)
        {
          continue;
        }

      for (seen = false, j = 0; j < info.noted_count && !seen; j++)
        {
          seen = strcmp(info.noted[j], n->store.now[i].app) == 0;
        }

      if (!seen)
        {
          strlcpy(info.noted[info.noted_count++], n->store.now[i].app,
                  sizeof(info.noted[0]));
        }
    }

  pnut_notifications_info_publish(n->topic, &info);
}

static void notif_effect_done(FAR struct pnut_haptics_client_s *client,
                              int status,
                              FAR const pnut_haptics_reply_t *out,
                              FAR const pnut_error_t *err, FAR void *arg)
{
}

/* A vibration for a Normal or Urgent one, once in a gathering window */

static void notif_alert(FAR struct notifications_s *n, uint8_t level)
{
  pnut_haptics_effect_request_t effect;
  pnut_haptics_pattern_request_t pattern;
  uint32_t gather = n->config.gather_ms != 0 ? n->config.gather_ms :
                                               NOTIF_GATHER_MS;
  uint64_t ms = notif_ms();

  if (level < NOTIF_NORMAL || !n->haptics_open ||
      (n->alerted != 0 && ms - n->alerted < gather))
    {
      return;
    }

  n->alerted = ms != 0 ? ms : 1;
  if (level == NOTIF_URGENT)
    {
      memset(&pattern, 0, sizeof(pattern));
      pattern.use            = PNUT_HAPTICS_USE_HAPTICS_USE_NOTIFICATION;
      pattern.steps_count    = 3;
      pattern.steps[0].ms       = 150;
      pattern.steps[0].strength = 100;
      pattern.steps[1].ms       = 120;
      pattern.steps[2].ms       = 150;
      pattern.steps[2].strength = 100;
      pnut_haptics_pattern(&n->haptics, &pattern, 0, notif_effect_done,
                           n);
    }
  else
    {
      memset(&effect, 0, sizeof(effect));
      effect.effect = PNUT_HAPTICS_EFFECT_NAME_HAPTICS_EFFECT_NOTIFICATION;
      effect.use    = PNUT_HAPTICS_USE_HAPTICS_USE_NOTIFICATION;
      pnut_haptics_effect(&n->haptics, &effect, 0, notif_effect_done, n);
    }
}

/* Posted at its level: the owner's answer neither Ask nor Don't allow */

static int notif_put(FAR struct notifications_s *n,
                     FAR const pnut_notification_t *in, uint8_t manifest,
                     uint8_t answer, bool quiet, FAR uint32_t *id)
{
  uint8_t level;
  int ret;

  level = notifs_level(notif_level_of(n, in->app, in->channel, manifest,
                                      NULL),
                       answer, notif_ready(n) && n->settings.values.dnd);
  ret = notifs_post(&n->store, in, level, notif_now(n), quiet, id);
  notif_tell(n);

  /* Refusals for no room logged once while they go on, again once a post
   * was taken (R31)
   */

  if (ret < 0)
    {
      if (!n->no_room_told)
        {
          pnut_log(&n->module, PNUT_LOG_WARNING,
                   "No room: the app's 16, or all 64, are ongoing");
          n->no_room_told = true;
        }

      return ret;
    }

  n->no_room_told = false;

  /* What alerts, the banner's: Normal and louder, never a quiet post.
   * While the owner types, its level is kept and it counts (the system UI
   * holds the banner until the field is left), but nothing vibrates, then
   * or after (R13).
   */

  if (!quiet && level >= NOTIF_NORMAL)
    {
      n->arrived++;
      n->arrived_level = level;
      n->arrived_id    = *id;
    }

  if (!quiet && !n->typing)
    {
      notif_alert(n, level);
    }

  return OK;
}

/****************************************************************************
 * Name: notif_waiting_*
 *
 * Description:
 *   Apps waiting for the owner's answer, or for the settings to be read,
 *   their notifications held.
 *
 ****************************************************************************/

static FAR struct notifications_waiting_s *
notif_waiting(FAR struct notifications_s *n, FAR const char *app,
              bool make)
{
  int i;

  for (i = 0; i < NOTIFICATIONS_ASKING; i++)
    {
      if (strcmp(n->waiting[i].app, app) == 0 && app[0] != '\0')
        {
          return &n->waiting[i];
        }
    }

  for (i = 0; make && i < NOTIFICATIONS_ASKING; i++)
    {
      if (n->waiting[i].app[0] == '\0')
        {
          memset(&n->waiting[i], 0, sizeof(n->waiting[i]));
          strlcpy(n->waiting[i].app, app, sizeof(n->waiting[i].app));
          return &n->waiting[i];
        }
    }

  return NULL;
}

static void notif_unwait(FAR struct notifications_waiting_s *w)
{
  int i;

  for (i = 0; i < w->nheld; i++)
    {
      free(w->held[i]);
    }

  memset(w, 0, sizeof(*w));
}

/* A held one taken out, the rest moved up */

static void notif_unhold(FAR struct notifications_waiting_s *w, int i)
{
  free(w->held[i]);
  memmove(&w->held[i], &w->held[i + 1],
          (w->nheld - i - 1) * sizeof(w->held[0]));
  memmove(&w->quiet[i], &w->quiet[i + 1],
          (w->nheld - i - 1) * sizeof(w->quiet[0]));
  w->nheld--;
}

/* Held, and whether it was posted quietly: one of the same channel and
 * group replaced, quiet only if both were (a loud one held keeps its
 * alert); past the limit the oldest goes
 */

static int notif_hold(FAR struct notifications_waiting_s *w,
                      FAR const pnut_notification_t *in, bool quiet)
{
  FAR pnut_notification_t *copy;
  int i;

  if (w->channel[0] == '\0')
    {
      strlcpy(w->channel, in->channel, sizeof(w->channel));
    }

  for (i = 0; in->group[0] != '\0' && i < w->nheld; i++)
    {
      if (strcmp(w->held[i]->channel, in->channel) == 0 &&
          strcmp(w->held[i]->group, in->group) == 0)
        {
          *w->held[i] = *in;
          w->quiet[i] = w->quiet[i] && quiet;
          return OK;
        }
    }

  copy = malloc(sizeof(*copy));
  if (copy == NULL)
    {
      return -ENOMEM;
    }

  *copy = *in;
  if (w->nheld == NOTIFICATIONS_HELD)
    {
      notif_unhold(w, 0);
    }

  w->quiet[w->nheld]  = quiet;
  w->held[w->nheld++] = copy;
  return OK;
}

/* An app's held notifications posted, as its answer now says, or
 * dropped; the waiting place freed
 */

static void notif_release(FAR struct notifications_s *n,
                          FAR struct notifications_waiting_s *w,
                          uint8_t answer)
{
  uint32_t id;
  int ch;
  int i;

  if (answer != NOTIF_DENY && notif_manifest(n, w->app) == OK)
    {
      for (i = 0; i < w->nheld; i++)
        {
          ch = notif_channel(n, w->held[i]->channel);
          if (ch >= 0)
            {
              notif_put(n, w->held[i], n->manifest.channels[ch].level,
                        answer, w->quiet[i], &id);
            }
        }
    }

  notif_unwait(w);
}

/* Don't allow, once Settings has it: the app's held posts dropped, never
 * posted, and every one it posted taken back, ongoing ones too, not to
 * the history (D7)
 */

static void notif_denied(FAR struct notifications_s *n,
                         FAR const char *app)
{
  FAR struct notifications_waiting_s *w = notif_waiting(n, app, false);

  if (w != NULL)
    {
      notif_release(n, w, NOTIF_DENY);
    }

  if (n->store_open)
    {
      notifs_forget(&n->store, app);
    }
}

/* The settings were read: the apps waiting for them asked, posted or
 * dropped by their answers
 */

static void notif_settled(FAR struct notifications_s *n)
{
  FAR struct notifications_waiting_s *w;
  uint8_t answer;
  int i;

  for (i = 0; i < NOTIFICATIONS_ASKING; i++)
    {
      w = &n->waiting[i];
      if (w->app[0] == '\0' || w->asked)
        {
          continue;
        }

      answer = notif_answer_of(n, w->app);
      if (answer == NOTIF_ASK)
        {
          w->asked = true;
        }
      else
        {
          notif_release(n, w, answer);
        }
    }
}

static void notif_settings_changed(FAR struct pnut_settings_cache_s *cache,
                                   int index, FAR void *arg)
{
  FAR struct notifications_s *n = arg;

  notif_sync(n, index);
  if (index == PNUT_SETTINGS_CACHE_ALL)
    {
      notif_settled(n);
    }

  notif_publish(n);
}

/****************************************************************************
 * Name: notif_page
 *
 * Description:
 *   A page of lines, newest first, after the line whose id is after (from
 *   the newest if it is 0).  One no longer there: the centre's from the
 *   newest; the history's an empty last page (finding 13: what is older
 *   than a line that went cannot be told).
 *
 ****************************************************************************/

static void notif_page_now(FAR struct notifications_s *n, uint32_t after,
                           FAR pnut_notifications_page_t *out)
{
  int i = n->store.nnow - 1;
  int k;

  for (k = 0; after != 0 && k < n->store.nnow; k++)
    {
      if (n->store.now[k].id == after)
        {
          i = k - 1;
          break;
        }
    }

  for (; i >= 0 && out->lines_count < 4; i--)
    {
      notifs_line(&n->store.now[i], &out->lines[out->lines_count++]);
    }

  out->next = i >= 0 ? out->lines[out->lines_count - 1].id : 0;
}

static void notif_page_history(FAR struct notifications_s *n,
                               uint32_t after,
                               FAR pnut_notifications_page_t *out)
{
  int i = after != 0 ? -1 : n->store.nhistory - 1;
  int k;

  for (k = 0; after != 0 && k < n->store.nhistory; k++)
    {
      if (n->store.history[k].line.id == after)
        {
          i = k - 1;
          break;
        }
    }

  for (; i >= 0 && out->lines_count < 4; i--)
    {
      out->lines[out->lines_count++] = n->store.history[i].line;
    }

  out->next = i >= 0 ? out->lines[out->lines_count - 1].id : 0;
}

/****************************************************************************
 * Name: notif_post and the other handlers
 ****************************************************************************/

static void notif_post(FAR struct pnut_notifications_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_notifications_post_request_t *in,
                       FAR void *arg)
{
  FAR struct notifications_s *n = arg;
  FAR const pnut_notification_t *nt = &in->notification;
  FAR struct notifications_waiting_s *w;
  pnut_notifications_post_reply_t out;
  FAR const char *program;
  uint8_t answer;
  uint8_t manifest;
  int caller;
  int ret;
  int ch;

  memset(&out, 0, sizeof(out));
  caller = notif_caller(n, req, &program);
  if (caller == -EAGAIN || caller == NOTIF_NOBODY ||
      (caller == NOTIF_APP_CALLER && strcmp(program, nt->app) != 0))
    {
      pnut_notifications_fail(server, req, caller == -EAGAIN ?
                              PNUT_STATUS_UNAVAILABLE : PNUT_STATUS_DENIED,
                              0, NULL);
      return;
    }

  if (!in->has_notification || notif_manifest(n, nt->app) < 0 ||
      (ch = notif_channel(n, nt->channel)) < 0)
    {
      pnut_notifications_fail(server, req, PNUT_STATUS_NOTFOUND,
                              PNUT_NOTIFICATIONS_ERROR_CODE_NOT_FOUND,
                              NULL);
      return;
    }

  manifest = n->manifest.channels[ch].level;
  answer   = notif_ready(n) ? notif_answer_of(n, nt->app) : NOTIF_ASK;
  if (answer == NOTIF_DENY)
    {
      pnut_notifications_fail(server, req, PNUT_STATUS_DENIED,
                              PNUT_NOTIFICATIONS_ERROR_CODE_NOT_ALLOWED,
                              NULL);
      return;
    }

  /* Not answered yet, or the answers not read yet: held, the owner asked
   * once they are
   */

  if (answer == NOTIF_ASK)
    {
      w = notif_waiting(n, nt->app, true);
      if (w == NULL || notif_hold(w, nt, in->quiet) < 0)
        {
          pnut_notifications_fail(server, req, PNUT_STATUS_UNAVAILABLE, 0,
                                  NULL);
          return;
        }

      w->asked  = notif_ready(n);
      w->posted = ++n->held;
      notif_publish(n);
      pnut_notifications_post_reply(server, req, PNUT_STATUS_OK, &out);
      return;
    }

  ret = notif_put(n, nt, manifest, answer, in->quiet, &out.id);
  if (ret < 0)
    {
      pnut_notifications_fail(server, req, PNUT_STATUS_UNAVAILABLE,
                              ret == -ENOSPC ?
                              PNUT_NOTIFICATIONS_ERROR_CODE_FULL : 0, NULL);
      return;
    }

  notif_publish(n);
  pnut_notifications_post_reply(server, req, PNUT_STATUS_OK, &out);
}

static void notif_cancel(FAR struct pnut_notifications_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_notifications_cancel_request_t *in,
                         FAR void *arg)
{
  FAR struct notifications_s *n = arg;
  FAR struct notifications_waiting_s *w;
  pnut_notifications_reply_t out;
  FAR const char *program;
  int caller;
  int i;

  caller = notif_caller(n, req, &program);
  if (caller == -EAGAIN || caller == NOTIF_NOBODY ||
      (caller == NOTIF_APP_CALLER && strcmp(program, in->app) != 0))
    {
      pnut_notifications_fail(server, req, caller == -EAGAIN ?
                              PNUT_STATUS_UNAVAILABLE : PNUT_STATUS_DENIED,
                              0, NULL);
      return;
    }

  notifs_cancel(&n->store, in->app, in->id, in->group, in->forget);
  notif_tell(n);

  /* Held ones of the group go too */

  w = notif_waiting(n, in->app, false);
  i = 0;
  while (w != NULL && in->id == 0 && in->group[0] != '\0' && i < w->nheld)
    {
      if (strcmp(w->held[i]->group, in->group) == 0)
        {
          notif_unhold(w, i);
          continue;
        }

      i++;
    }

  if (w != NULL && w->nheld == 0)
    {
      notif_unwait(w);
    }

  notif_publish(n);
  memset(&out, 0, sizeof(out));
  pnut_notifications_cancel_reply(server, req, PNUT_STATUS_OK, &out);
}

static void notif_list(FAR struct pnut_notifications_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_notifications_page_request_t *in,
                       FAR void *arg)
{
  FAR struct notifications_s *n = arg;
  FAR pnut_notifications_page_t *out;

  if (notif_ui_only(n, req))
    {
      return;
    }

  out = calloc(1, sizeof(*out));
  if (out == NULL)
    {
      pnut_notifications_fail(server, req, PNUT_STATUS_UNAVAILABLE, 0,
                              NULL);
      return;
    }

  notif_page_now(n, in->after, out);
  pnut_notifications_list_reply(server, req, PNUT_STATUS_OK, out);
  free(out);
}

static void notif_history(FAR struct pnut_notifications_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_notifications_page_request_t *in,
                          FAR void *arg)
{
  FAR struct notifications_s *n = arg;
  FAR pnut_notifications_page_t *out;

  if (notif_ui_only(n, req))
    {
      return;
    }

  out = calloc(1, sizeof(*out));
  if (out == NULL)
    {
      pnut_notifications_fail(server, req, PNUT_STATUS_UNAVAILABLE, 0,
                              NULL);
      return;
    }

  notifs_expire(&n->store, notif_now(n),
                n->config.clock_set == NULL ||
                n->config.clock_set(n->config.clock));
  notif_tell(n);
  notif_page_history(n, in->after, out);
  pnut_notifications_history_reply(server, req, PNUT_STATUS_OK, out);
  free(out);
}

static void notif_dismiss(FAR struct pnut_notifications_server_s *server,
                          FAR const struct pnut_request_s *req,
                          FAR const pnut_notifications_id_request_t *in,
                          FAR void *arg)
{
  FAR struct notifications_s *n = arg;
  pnut_notifications_reply_t out;
  bool ret;

  if (notif_ui_only(n, req))
    {
      return;
    }

  ret = notifs_dismiss(&n->store, in->id, notif_now(n));
  notif_tell(n);
  if (!ret)
    {
      pnut_notifications_fail(server, req, PNUT_STATUS_NOTFOUND,
                              PNUT_NOTIFICATIONS_ERROR_CODE_NOT_FOUND,
                              NULL);
      return;
    }

  notif_publish(n);
  memset(&out, 0, sizeof(out));
  pnut_notifications_dismiss_reply(server, req, PNUT_STATUS_OK, &out);
}

static void notif_clear(FAR struct pnut_notifications_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_notifications_clear_request_t *in,
                        FAR void *arg)
{
  FAR struct notifications_s *n = arg;
  pnut_notifications_reply_t out;

  if (notif_ui_only(n, req))
    {
      return;
    }

  notifs_clear(&n->store, notif_now(n));
  notif_tell(n);
  notif_publish(n);
  memset(&out, 0, sizeof(out));
  pnut_notifications_clear_reply(server, req, PNUT_STATUS_OK, &out);
}

static void notif_opened(FAR struct pnut_notifications_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_notifications_id_request_t *in,
                         FAR void *arg)
{
  FAR struct notifications_s *n = arg;
  FAR const pnut_notification_t *nt;
  pnut_notification_opened_t out;

  if (notif_ui_only(n, req))
    {
      return;
    }

  nt = notifs_find(&n->store, in->id);
  if (nt == NULL)
    {
      pnut_notifications_fail(server, req, PNUT_STATUS_NOTFOUND,
                              PNUT_NOTIFICATIONS_ERROR_CODE_NOT_FOUND,
                              NULL);
      return;
    }

  /* Left posted: the system UI dismisses it once its app was started or
   * told, so that one that cannot be opened stays (D3)
   */

  memset(&out, 0, sizeof(out));
  out.id = nt->id;
  strlcpy(out.app, nt->app, sizeof(out.app));
  out.has_action = true;
  out.action     = in->extra ? nt->extra : nt->main;
  pnut_notifications_opened_reply(server, req, PNUT_STATUS_OK, &out);
}

static void notif_questions(FAR struct pnut_notifications_server_s *server,
                            FAR const struct pnut_request_s *req,
                            FAR const pnut_notifications_questions_request_t
                            *in, FAR void *arg)
{
  FAR struct notifications_s *n = arg;
  pnut_notifications_questions_t out;
  FAR pnut_notification_question_t *q;
  int i;

  if (notif_ui_only(n, req))
    {
      return;
    }

  memset(&out, 0, sizeof(out));
  for (i = 0; i < NOTIFICATIONS_ASKING; i++)
    {
      if (n->waiting[i].app[0] != '\0' && n->waiting[i].asked)
        {
          q = &out.questions[out.questions_count++];
          strlcpy(q->app, n->waiting[i].app, sizeof(q->app));
          strlcpy(q->channel, n->waiting[i].channel, sizeof(q->channel));
          q->held = n->waiting[i].posted;
        }
    }

  pnut_notifications_questions_reply(server, req, PNUT_STATUS_OK, &out);
}

static void notif_answer(FAR struct pnut_notifications_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_notifications_answer_request_t *in,
                         FAR void *arg)
{
  FAR struct notifications_s *n = arg;
  FAR struct notifications_waiting_s *w;
  pnut_notifications_reply_t out;
  int ret;

  /* A person allows, with their own key or tap on the system UI's sheet: a
   * command of the shell's may only refuse, or have them asked again (RFC
   * 0027)
   */

  if (notif_refused(n, req, in->answer == NOTIF_ASK ||
                            in->answer == NOTIF_DENY))
    {
      return;
    }

  if (notif_manifest(n, in->app) < 0 || (unsigned)in->answer > 3)
    {
      pnut_notifications_fail(server, req, PNUT_STATUS_NOTFOUND,
                              PNUT_NOTIFICATIONS_ERROR_CODE_NOT_FOUND,
                              NULL);
      return;
    }

  if (!notif_ready(n))
    {
      pnut_notifications_fail(server, req, PNUT_STATUS_UNAVAILABLE, 0,
                              NULL);
      return;
    }

  ret = notif_write_answer(n, in->app, in->answer);
  if (ret < 0)
    {
      if (ret == -ENOSPC)
        {
          pnut_log(&n->module, PNUT_LOG_WARNING,
                   "No slot left for another app's answer");
        }
      else
        {
          pnut_log(&n->module, PNUT_LOG_WARNING, "Answer not kept: %d",
                   ret);
        }

      pnut_notifications_fail(server, req, PNUT_STATUS_UNAVAILABLE,
                              ret == -ENOSPC ?
                              PNUT_NOTIFICATIONS_ERROR_CODE_FULL : 0, NULL);
      return;
    }

  /* Taken: held posts released, or on Don't allow dropped with every one
   * the app posted (D7)
   */

  w = notif_waiting(n, in->app, false);
  if (in->answer == NOTIF_DENY)
    {
      notif_denied(n, in->app);
    }
  else if (w != NULL && in->answer != NOTIF_ASK)
    {
      notif_release(n, w, in->answer);
    }

  notif_publish(n);
  memset(&out, 0, sizeof(out));
  pnut_notifications_answer_reply(server, req, PNUT_STATUS_OK, &out);
}

static int notif_names_cmp(FAR const void *a, FAR const void *b)
{
  return strcmp(*(FAR char * const *)a, *(FAR char * const *)b);
}

static void notif_apps(FAR struct pnut_notifications_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_notifications_page_request_t *in,
                       FAR void *arg)
{
  FAR struct notifications_s *n = arg;
  FAR pnut_notifications_apps_t *out;
  FAR pnut_notification_app_t *app;
  FAR pnut_notification_channel_level_t *chan;
  FAR char *names[NOTIF_APPS_MAX];
  FAR struct dirent *e;
  FAR DIR *d;
  FAR char *dot;
  pb_size_t c;
  int count = 0;
  int i;

  if (notif_ui_only(n, req))
    {
      return;
    }

  out = calloc(1, sizeof(*out));
  if (out == NULL)
    {
      pnut_notifications_fail(server, req, PNUT_STATUS_UNAVAILABLE, 0,
                              NULL);
      return;
    }

  /* The apps with a manifest, by id */

  d = n->config.apps != NULL ? opendir(n->config.apps) : NULL;
  while (d != NULL && (e = readdir(d)) != NULL && count < NOTIF_APPS_MAX)
    {
      dot = strrchr(e->d_name, '.');
      if (dot != NULL && strcmp(dot, ".manifest") == 0 &&
          (names[count] = strndup(e->d_name, dot - e->d_name)) != NULL)
        {
          count++;
        }
    }

  if (d != NULL)
    {
      closedir(d);
    }

  qsort(names, count, sizeof(names[0]), notif_names_cmp);

  /* A page from the index after gives: past the list (or past what an
   * int holds), an empty last page
   */

  i = in->after < (uint32_t)count ? (int)in->after : count;
  for (; i < count && out->apps_count < NOTIF_PAGE_APPS; i++)
    {
      if (notif_manifest(n, names[i]) < 0)
        {
          continue;
        }

      app = &out->apps[out->apps_count++];
      strlcpy(app->app, names[i], sizeof(app->app));
      app->answer = notif_answer_of(n, names[i]);
      for (c = 0; c < n->manifest.channels_count &&
           c < sizeof(app->channels) / sizeof(app->channels[0]); c++)
        {
          chan = &app->channels[app->channels_count++];
          strlcpy(chan->id, n->manifest.channels[c].id, sizeof(chan->id));
          chan->level = notif_level_of(n, names[i],
                                       n->manifest.channels[c].id,
                                       n->manifest.channels[c].level,
                                       &chan->owners);
        }
    }

  out->next = i < count ? i : 0;
  for (i = 0; i < count; i++)
    {
      free(names[i]);
    }

  pnut_notifications_apps_reply(server, req, PNUT_STATUS_OK, out);
  free(out);
}

static void notif_set_level(FAR struct pnut_notifications_server_s *server,
                            FAR const struct pnut_request_s *req,
                            FAR const pnut_notifications_level_request_t *in,
                            FAR void *arg)
{
  FAR struct notifications_s *n = arg;
  pnut_notifications_reply_t out;
  int ret;

  if (notif_ui_only(n, req))
    {
      return;
    }

  if (notif_manifest(n, in->app) < 0 || notif_channel(n, in->channel) < 0 ||
      (unsigned)in->level > 3)
    {
      pnut_notifications_fail(server, req, PNUT_STATUS_NOTFOUND,
                              PNUT_NOTIFICATIONS_ERROR_CODE_NOT_FOUND,
                              NULL);
      return;
    }

  ret = notif_ready(n) ? notif_write_level(n, in->app, in->channel,
                                            in->level, in->reset) :
                         -ENOTCONN;
  if (ret < 0)
    {
      pnut_notifications_fail(server, req, PNUT_STATUS_UNAVAILABLE,
                              ret == -ENOSPC ?
                              PNUT_NOTIFICATIONS_ERROR_CODE_FULL : 0, NULL);
      return;
    }

  memset(&out, 0, sizeof(out));
  pnut_notifications_set_level_reply(server, req, PNUT_STATUS_OK, &out);
}

static void notif_typing(FAR struct pnut_notifications_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_notifications_typing_request_t *in,
                         FAR void *arg)
{
  FAR struct notifications_s *n = arg;
  pnut_notifications_reply_t out;

  if (notif_ui_only(n, req))
    {
      return;
    }

  n->typing = in->typing;
  memset(&out, 0, sizeof(out));
  pnut_notifications_typing_reply(server, req, PNUT_STATUS_OK, &out);
}

static void notif_clear_history(FAR struct pnut_notifications_server_s
                                *server,
                                FAR const struct pnut_request_s *req,
                                FAR const pnut_notifications_clear_request_t
                                *in, FAR void *arg)
{
  FAR struct notifications_s *n = arg;
  pnut_notifications_reply_t out;

  if (notif_ui_only(n, req))
    {
      return;
    }

  notifs_clear_history(&n->store);
  notif_tell(n);
  notif_publish(n);
  memset(&out, 0, sizeof(out));
  pnut_notifications_clear_history_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_notifications_handlers_s g_notif_handlers =
{
  notif_post,
  notif_cancel,
  notif_list,
  notif_dismiss,
  notif_clear,
  notif_opened,
  notif_history,
  notif_questions,
  notif_answer,
  notif_apps,
  notif_set_level,
  notif_typing,
  notif_clear_history,
};

/****************************************************************************
 * Name: notif_expiry, notif_start, notif_stop
 ****************************************************************************/

static void notif_expiry(FAR struct pnut_loop_s *loop,
                         FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct notifications_s *n = arg;

  notifs_expire(&n->store, notif_now(n),
                n->config.clock_set == NULL ||
                n->config.clock_set(n->config.clock));
  notif_tell(n);
}

static int notif_start(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct notifications_s *n = (FAR struct notifications_s *)module;
  int ret;

  ret = notifs_open(&n->store, n->config.dir);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_ERROR, "No store: %d", ret);
      return ret;
    }

  n->store_open = true;
  notif_tell(n);

  ret = pnut_notifications_settings_open(module, notif_settings_changed,
                                         n, &n->settings);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_ERROR, "No settings: %d", ret);
      return ret;
    }

  n->settings_open = true;
  n->haptics_open  = pnut_haptics_connect(loop, NOTIF_HAPTICS, NULL, NULL,
                                          &n->haptics) >= 0;

  ret = pnut_notifications_info_advertise(loop, &n->topic);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_WARNING, "No topic: %d", ret);
      n->topic = NULL;
    }

  ret = pnut_notifications_serve(loop, NOTIF_SERVICE, NOTIF_CONNS,
                                 &g_notif_handlers, n, &n->server);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_ERROR, "Cannot serve: %d", ret);
      return ret;
    }

  n->serving = true;
  pnut_timer_start(loop, NOTIF_EXPIRY_MS, NOTIF_EXPIRY_MS, notif_expiry, n,
                   &n->expiry);
  notif_expiry(loop, NULL, n);
  notif_publish(n);
  pnut_module_ready(module);
  return OK;
}

static void notif_stop(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  FAR struct notifications_s *n = (FAR struct notifications_s *)module;
  int i;

  if (n->expiry != NULL)
    {
      pnut_timer_cancel(loop, n->expiry);
      n->expiry = NULL;
    }

  if (n->serving)
    {
      pnut_notifications_close(&n->server);
      n->serving = false;
    }

  if (n->topic != NULL)
    {
      pnut_topic_unadvertise(n->topic);
      n->topic = NULL;
    }

  if (n->haptics_open)
    {
      pnut_haptics_disconnect(&n->haptics);
      n->haptics_open = false;
    }

  if (n->settings_open)
    {
      pnut_notifications_settings_close(&n->settings);
      n->settings_open = false;
    }

  for (i = 0; i < NOTIFICATIONS_ASKING; i++)
    {
      notif_unwait(&n->waiting[i]);
    }

  if (n->store_open)
    {
      notifs_close(&n->store);
      n->store_open = false;
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void notifications_init(FAR struct notifications_s *n,
                        FAR const struct notifications_config_s *config)
{
  memset(n, 0, sizeof(*n));
  n->config       = *config;
  n->module.name  = "notifications";
  n->module.start = notif_start;
  n->module.stop  = notif_stop;
}
