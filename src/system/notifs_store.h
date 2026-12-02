/****************************************************************************
 * pnut-os/src/system/notifs_store.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_SYSTEM_NOTIFS_STORE_H
#define __PNUT_OS_SYSTEM_NOTIFS_STORE_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

#include "pnut/notifications.pb.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Notifications posted, kept in the history, and how long (RFC 0020) */

#define NOTIFS_NOW_MAX        64
#define NOTIFS_APP_MAX        16  /* Of them, one app's */
#define NOTIFS_HISTORY_MAX    200
#define NOTIFS_HISTORY_SECS   (7 * 24 * 3600)

/* A time before 2024 was taken before the clock was set: how old it is,
 * is not known (as the system UI's NOTIF_TIME_KNOWN)
 */

#define NOTIFS_TIME_KNOWN     1704067200

/* The history's file is compacted when it holds so many records */

#define NOTIFS_HISTORY_FILE   250

/* Ids are reserved on flash so many at a time, so that one is never given
 * twice, across restarts too, without a write at every post
 */

#define NOTIFS_IDS_AHEAD      64

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A notification in the history: its line, and when it was dismissed */

struct notifs_kept_s
{
  pnut_notification_line_t line;
  int64_t dismissed;
};

/* The notifications posted and the history (RFC 0020), on flash under
 * dir: one file for each posted (now/<id>.pb), written when posted or
 * replaced and removed when it goes; the history's records appended to
 * one file; the next ids reserved in another.  A file that cannot be
 * written leaves what was asked in memory, for this run (the failure told
 * by notifs_failure).  No IPC: the module (notifications.c) decides
 * levels and alerts.
 */

struct notifs_store_s
{
  char dir[64];
  FAR pnut_notification_t *now;   /* NOTIFS_NOW_MAX, oldest first */
  uint8_t nnow;
  FAR struct notifs_kept_s *history;   /* NOTIFS_HISTORY_MAX, oldest
                                        * first */
  uint16_t nhistory;
  uint16_t history_records;       /* In the history's file */
  uint32_t next;                  /* The next id to give */
  uint32_t reserved;              /* Ids below it reserved on flash */
  bool history_stale;             /* The history's file behind what is
                                   * kept: written whole next */
  uint8_t failing;                /* Files whose last write failed */
  int failed;                     /* A write's error, not told yet */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The store from dir (made if missing): the notifications posted, the
 * history and the next id read back; a damaged file is passed over.
 * Zero, or a negated errno (-ENOMEM).
 */

int notifs_open(FAR struct notifs_store_s *s, FAR const char *dir);
void notifs_close(FAR struct notifs_store_s *s);

/* Post n at the level the caller decided, at the time now: one of the
 * same app, channel and non-empty group is replaced, its id kept; quiet,
 * with its level, and in its place with its time, else as the newest.  A
 * quiet post carrying a time (n->time, never later than now) is stamped
 * with it, new or a replacement, and placed among the others by it, as a
 * reload places them.  A title, text, public text or lead whose last
 * character was cut ends before it.  Ongoing ones spared: past
 * NOTIFS_APP_MAX of its app, the app's oldest goes to the history; past
 * NOTIFS_NOW_MAX, the oldest Silent one, else the oldest Quiet one, else
 * the oldest.  Zero and *id, also when its file cannot be written (kept
 * for this run, notifs_failure tells); or -ENOSPC when none can go, no id
 * taken.
 */

int notifs_post(FAR struct notifs_store_s *s,
                FAR const pnut_notification_t *n,
                pnut_notification_level_t level, int64_t now, bool quiet,
                FAR uint32_t *id);

/* A write to flash that failed, or zero: each file's once while its
 * writes fail, again only after one of them was written.  What was asked
 * holds in memory, for this run.
 */

int notifs_failure(FAR struct notifs_store_s *s);

/* A notification posted, by its id, or NULL */

FAR const pnut_notification_t *notifs_find(FAR struct notifs_store_s *s,
                                           uint32_t id);

/* Taken back by its poster: app's, by id, or every one of a non-empty
 * group when id is 0; gone, not to the history.  A group taken back for
 * good (forget) leaves the history too.  How many posted ones went.
 */

int notifs_cancel(FAR struct notifs_store_s *s, FAR const char *app,
                  uint32_t id, FAR const char *group, bool forget);

/* Every one app posted, gone, ongoing ones too, not to the history: the
 * owner's Don't allow.  How many went.
 */

int notifs_forget(FAR struct notifs_store_s *s, FAR const char *app);

/* Dismissed by the owner: to the history unless ongoing.  True if it
 * went.
 */

bool notifs_dismiss(FAR struct notifs_store_s *s, uint32_t id,
                    int64_t now);

/* Every one dismissed, the ongoing ones aside */

void notifs_clear(FAR struct notifs_store_s *s, int64_t now);

/* The history emptied: the owner's Clear history */

void notifs_clear_history(FAR struct notifs_store_s *s);

/* The history's entries older than NOTIFS_HISTORY_SECS go, once the clock
 * is set (clock_set): a wrong clock drops nothing, nor does one dismissed
 * before it was set (before NOTIFS_TIME_KNOWN)
 */

void notifs_expire(FAR struct notifs_store_s *s, int64_t now,
                   bool clock_set);

/* A notification's line for the centre: the title and text cut to the
 * line's, a private one's public text instead of its text
 */

void notifs_line(FAR const pnut_notification_t *n,
                 FAR pnut_notification_line_t *line);

/* src copied into dst of size bytes, cut at a character's start (UTF-8);
 * the length copied
 */

size_t notifs_cut(FAR char *dst, FAR const char *src, size_t size);

/* A notification's level: its channel's (the owner's if set, else the
 * manifest's), Quiet at most for an app allowed quietly, Silent under Do
 * not disturb.  While the owner types it is kept: only the vibration is
 * left out (notifications.c).
 */

pnut_notification_level_t notifs_level(pnut_notification_level_t channel,
                                       pnut_notification_answer_t answer,
                                       bool dnd);

#endif /* __PNUT_OS_SYSTEM_NOTIFS_STORE_H */
