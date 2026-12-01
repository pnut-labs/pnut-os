/****************************************************************************
 * pnut-os/src/apps/common/journal.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_COMMON_JOURNAL_H
#define __PNUT_OS_APPS_COMMON_JOURNAL_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pb.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* An app's journal: its items, such as Calendar's events, in one file, to
 * which each change appends records (pnut.JournalRecord, journal.proto),
 * framed as in Messages' store: the record's length (2 bytes,
 * little-endian), the record, and a CRC-32 of both (4 bytes,
 * little-endian).  The file starts with a head, which holds the next id;
 * each other record carries an item whole, or an item's removal, and the
 * latest record of an id wins.
 *
 * Every item is in memory, by id, as its message's struct: an item's
 * message has its id, a uint64, as its field 1.  At most max items: past
 * them, a new item is refused (-ENOSPC); a change to one, or a removal,
 * is not.
 *
 * A change goes in three steps, as in Messages' store: planned on the
 * loop, which frames its records (journal_plan_*()); written by
 * journal_run(), on a worker or at once, which touches nothing but the
 * change; and applied to the items on the loop once written
 * (journal_commit()).  One change at a time.  journal_put() and the like
 * do all three at once, for an app with no workers.
 *
 * Once half the file is stale, and at least JOURNAL_COMPACT_MIN bytes,
 * journal_stale() says so, and the caller plans a compaction: the file
 * written anew beside the old, a head and each item's record, and renamed
 * over it.
 */

#define JOURNAL_VERSION      1
#define JOURNAL_PATH_MAX     96
#define JOURNAL_TEMP         ".new"     /* A rewrite's file, renamed after */
#define JOURNAL_COMPACT_MIN  4096
#define JOURNAL_PUTS         4          /* Items a change writes whole */

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A change: planned, written, then committed */

struct journal_change_s
{
  /* Planned on the loop */

  char path[JOURNAL_PATH_MAX];
  char temp[JOURNAL_PATH_MAX];
  bool rewrite;                   /* Written anew as temp, then renamed */
  bool create;                    /* A new file, its folder made if need */
  uint32_t expect;                /* Appended at: the file's size as the
                                   * items have it */
  FAR uint8_t *data;              /* The framed records */
  size_t len;
  size_t cap;
  uint64_t next;                  /* The next id, once committed */
  uint32_t nputs;                 /* Items written whole, new or changed */
  FAR uint8_t *puts;              /* Their structs, JOURNAL_PUTS of them */
  uint16_t putframes[JOURNAL_PUTS];
  uint32_t nremoved;              /* Items removed */
  FAR uint64_t *removed;          /* Their ids, max of them */
  bool planned;

  /* Written */

  int ret;
};

struct journal_s
{
  char path[JOURNAL_PATH_MAX];
  FAR const pb_msgdesc_t *fields; /* An item's message */
  size_t size;                    /* Its struct's size */
  size_t idoff;                   /* Its id's place in the struct */
  size_t encmax;                  /* Its encoded size, at most */
  uint32_t max;                   /* Items at most */
  FAR uint8_t *items;             /* The items, by id */
  FAR uint16_t *frames;           /* Each one's record, framed: its size */
  uint32_t n;
  uint64_t next;                  /* The next new item's id, from 1 */
  uint32_t bytes;                 /* The file's size */
  uint32_t live;                  /* Of them, the items' records' */
  uint32_t cut;                   /* Bytes cut back at load: a record cut
                                   * short, or one that did not check, and
                                   * all after it */
  uint32_t skipped;               /* Records that checked but did not
                                   * decode, or past max: stale */
  FAR uint8_t *scratch;           /* An item, decoded at load */
  bool loaded;                    /* Read whole: until then, nothing is
                                   * written, lest a file not read be
                                   * written over */
  struct journal_change_s change;
};

/* Says whether a compaction drops an item: journal_plan_rewrite() */

typedef CODE bool (*journal_drop_t)(FAR const void *item, FAR void *arg);

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: journal_init, journal_free
 *
 * Description:
 *   An empty journal for the file at path, of items whose message is
 *   fields, its struct size bytes with its id at idoff, encoded in at
 *   most encmax bytes; at most max of them.  Or give back its memory.
 *
 * Returned Value:
 *   Zero (OK); -ENAMETOOLONG for a path too long for its rewrite's name;
 *   -EINVAL; -ENOMEM.
 *
 ****************************************************************************/

int journal_init(FAR struct journal_s *j, FAR const char *path,
                 FAR const pb_msgdesc_t *fields, size_t size, size_t idoff,
                 size_t encmax, uint32_t max);
void journal_free(FAR struct journal_s *j);

/****************************************************************************
 * Name: journal_load
 *
 * Description:
 *   Read the file into the items, which touches nothing but the journal,
 *   so that it may run on a worker with a journal of its own.  No file is
 *   an empty journal.  A rewrite's file left by a reset is dealt with
 *   (journal_recover()); a record cut short, or one that does not check,
 *   is cut back off, with all after it (j->cut says how much).
 *
 * Returned Value:
 *   Zero (OK); a negated errno when the file cannot be read or cut back:
 *   nothing is written then (-EIO) until a load succeeds.
 *
 ****************************************************************************/

int journal_load(FAR struct journal_s *j);

/****************************************************************************
 * Name: journal_move
 *
 * Description:
 *   Hand a loaded journal over: to's memory is given back, and from's
 *   taken.  from is empty after.
 *
 ****************************************************************************/

void journal_move(FAR struct journal_s *to, FAR struct journal_s *from);

/****************************************************************************
 * Name: journal_find, journal_at, journal_id
 *
 * Description:
 *   An item by its id, or NULL; the item at index (0 to n - 1), in the
 *   order of their ids; an item's id.
 *
 ****************************************************************************/

FAR void *journal_find(FAR struct journal_s *j, uint64_t id);
FAR void *journal_at(FAR struct journal_s *j, uint32_t index);
uint64_t journal_id(FAR const struct journal_s *j, FAR const void *item);

/****************************************************************************
 * Name: journal_plan_put, journal_plan_remove
 *
 * Description:
 *   Add to the change being planned: an item written whole, new when its
 *   id is 0 (it is given the next id, in item too) or else changed; an
 *   item removed.
 *
 * Returned Value:
 *   Zero (OK); -ENOSPC for a new item past max; -ENOENT for no item with
 *   that id; -E2BIG for more than JOURNAL_PUTS items whole, or a record
 *   that does not fit; -EINVAL for one that does not encode, or an item
 *   in the change already; -EIO when the journal is not loaded; -ENOMEM.
 *
 ****************************************************************************/

int journal_plan_put(FAR struct journal_s *j, FAR void *item);
int journal_plan_remove(FAR struct journal_s *j, uint64_t id);

/****************************************************************************
 * Name: journal_plan_rewrite
 *
 * Description:
 *   Plan the file written anew: a head and every item's record, but those
 *   drop() says to drop (all kept when drop is NULL), which the commit
 *   removes.  The change planned so far is dropped.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL for an item that does not encode; -EIO when the
 *   journal is not loaded; -ENOMEM.
 *
 ****************************************************************************/

int journal_plan_rewrite(FAR struct journal_s *j, journal_drop_t drop,
                         FAR void *arg);

/****************************************************************************
 * Name: journal_run
 *
 * Description:
 *   Write a planned change, touching nothing but it, so that it may run
 *   on a worker: append its records at c->expect, cutting back first a
 *   file longer than that, and cutting a write that fails back off; or
 *   write the file anew as c->temp and rename it.  The file is synced.
 *   c->ret is zero (OK) or a negated errno; -ESTALE for a file shorter
 *   than the items have it.
 *
 ****************************************************************************/

void journal_run(FAR struct journal_change_s *c);

/****************************************************************************
 * Name: journal_commit, journal_cancel
 *
 * Description:
 *   Apply the change, once written: unless it failed, the items take it.
 *   Or drop the change planned, unwritten.  Either way the next change
 *   may be planned.
 *
 * Returned Value:
 *   journal_commit(): the change's c->ret.
 *
 ****************************************************************************/

int journal_commit(FAR struct journal_s *j);
void journal_cancel(FAR struct journal_s *j);

/****************************************************************************
 * Name: journal_stale
 *
 * Description:
 *   Whether a compaction is due: at least half the file, and
 *   JOURNAL_COMPACT_MIN bytes, are stale.
 *
 ****************************************************************************/

bool journal_stale(FAR const struct journal_s *j);

/****************************************************************************
 * Name: journal_put, journal_remove, journal_rewrite
 *
 * Description:
 *   One change planned, written and committed at once, on the caller's
 *   thread: journal_plan_put(), journal_plan_remove() or
 *   journal_plan_rewrite(), journal_run() and journal_commit().
 *
 * Returned Value:
 *   As the plan's and the write's.
 *
 ****************************************************************************/

int journal_put(FAR struct journal_s *j, FAR void *item);
int journal_remove(FAR struct journal_s *j, uint64_t id);
int journal_rewrite(FAR struct journal_s *j, journal_drop_t drop,
                    FAR void *arg);

/****************************************************************************
 * Name: journal_write
 *
 * Description:
 *   The change planned, written and committed at once: for a change of
 *   more than one record, planned with journal_plan_*() first.
 *
 ****************************************************************************/

int journal_write(FAR struct journal_s *j);

/****************************************************************************
 * Name: journal_save
 *
 * Description:
 *   A small file of an app's written whole, as RFC 0011's whole files
 *   are: as <path>.new, synced, then renamed over the old, so that a
 *   reset leaves one or the other; its folders made if missing.
 *
 * Returned Value:
 *   Zero (OK) or a negated errno.
 *
 ****************************************************************************/

int journal_save(FAR const char *path, FAR const void *data, size_t len);

/****************************************************************************
 * Name: journal_recover
 *
 * Description:
 *   A rewrite's file, <path>.new, left by a reset, before a file is read.
 *   NuttX's rename() removes the old file before it renames the new one:
 *   with the old one gone, the new one, synced before the rename, takes
 *   its place; with both there, the new one goes.
 *
 * Returned Value:
 *   Zero (OK) or a negated errno.
 *
 ****************************************************************************/

int journal_recover(FAR const char *path);

#endif /* __PNUT_OS_APPS_COMMON_JOURNAL_H */
