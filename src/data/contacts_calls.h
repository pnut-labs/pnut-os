/****************************************************************************
 * pnut-os/src/data/contacts_calls.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_DATA_CONTACTS_CALLS_H
#define __PNUT_OS_DATA_CONTACTS_CALLS_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>

#include "pnut/contacts.pb.h"

#include "contacts_store.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CCALLS_DAYS       90      /* Calls kept, by age */
#define CCALLS_MAX        5000    /* and at most, as a guard */
#define CCALLS_DIR        "calls" /* In the contacts' directory */
#define CCALLS_NEXT       "next"
#define CCALLS_NUMBER_MAX 33

/* A cutoff that keeps every call: the clock is not set */

#define CCALLS_ALL        INT64_MIN

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A call kept in memory */

struct ccalls_entry_s
{
  uint32_t id;
  uint32_t contact;               /* Matched when it came; 0 none */
  int64_t began;                  /* Seconds since 1970, UTC */
  uint32_t seconds;
  uint8_t direction;              /* pnut_contacts_call_direction_t */
  uint8_t result;                 /* pnut_contacts_call_result_t */
  char number[CCALLS_NUMBER_MAX];
};

/* The call history (RFC 0038): a file for each month, YYYYMM, of records
 * appended, a call or a call forgotten; memory holds the calls kept,
 * oldest first, which is by id.
 */

struct ccalls_s
{
  char dir[CSTORE_DIR_MAX];
  FAR struct ccalls_entry_s *calls;
  uint32_t count;
  uint32_t cap;
  uint32_t max;                   /* Calls kept at most */
  uint32_t next;                  /* The next call's id */
  uint32_t bad;                   /* Records that could not be read */
};

/* A record appended on a worker: a call, or one forgotten; and the
 * months wholly older than the cutoff removed, the next id written first
 */

struct ccalls_add_s
{
  char dir[CSTORE_DIR_MAX];
  pnut_contacts_call_record_t rec;
  uint32_t month;                 /* The file it goes to, YYYYMM */
  uint32_t next;
  int64_t cutoff;                 /* CCALLS_ALL for none */
  int ret;
};

/* Months removed on a worker: every one, or those wholly older than the
 * cutoff; the next id written first
 */

struct ccalls_clear_s
{
  char dir[CSTORE_DIR_MAX];
  uint32_t next;
  bool all;
  int64_t cutoff;
  int ret;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: ccalls_cutoff
 *
 * Description:
 *   The oldest a call kept may be at a time: 90 days before it, or
 *   CCALLS_ALL while the clock is not set (RFC 0028).
 *
 ****************************************************************************/

int64_t ccalls_cutoff(int64_t now, bool clock_set);

/****************************************************************************
 * Name: ccalls_init, ccalls_free, ccalls_move
 ****************************************************************************/

void ccalls_init(FAR struct ccalls_s *calls, FAR const char *dir,
                 uint32_t max);
void ccalls_free(FAR struct ccalls_s *calls);
void ccalls_move(FAR struct ccalls_s *to, FAR struct ccalls_s *from);

/****************************************************************************
 * Name: ccalls_load
 *
 * Description:
 *   The calls read, on a worker: every month's file, oldest first, the
 *   calls forgotten taken out, those older than the cutoff passed over
 *   (and their months removed), the newest kept up to the limit.
 *
 * Returned Value:
 *   Zero (OK); a negated errno value when the folder cannot be made, or
 *   memory runs out.
 *
 ****************************************************************************/

int ccalls_load(FAR struct ccalls_s *calls, int64_t cutoff);

/****************************************************************************
 * Name: ccalls_find
 ****************************************************************************/

FAR const struct ccalls_entry_s *ccalls_find(FAR const struct ccalls_s *c,
                                             uint32_t id);

/****************************************************************************
 * Name: ccalls_page
 *
 * Description:
 *   From memory, newest first: the calls before a call's id (0 for the
 *   newest), passing over those older than the cutoff; every call, or a
 *   number's, by its key for the home country's code, or the hidden
 *   numbers'.  Their names are the caller's to fill.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL for a number of no digit, or with hidden.
 *
 ****************************************************************************/

int ccalls_page(FAR const struct ccalls_s *calls,
                FAR const pnut_contacts_calls_request_t *in,
                FAR const char *country, int64_t cutoff,
                FAR pnut_contacts_calls_t *out);

/****************************************************************************
 * Name: ccalls_plan_call, ccalls_add_run, ccalls_call_commit
 *
 * Description:
 *   A call recorded: given its id on the loop, appended on a worker,
 *   taken into memory on the loop, where those older than the cutoff and
 *   the oldest past the limit go.
 *
 * Returned Value:
 *   plan: zero (OK); -ENOMEM; -ENOSPC when ids ran out.
 *
 ****************************************************************************/

int ccalls_plan_call(FAR struct ccalls_s *calls,
                     FAR const pnut_contacts_call_t *call, int64_t cutoff,
                     FAR struct ccalls_add_s *add);
void ccalls_add_run(FAR struct ccalls_add_s *add);
void ccalls_call_commit(FAR struct ccalls_s *calls,
                        FAR const struct ccalls_add_s *add);

/****************************************************************************
 * Name: ccalls_plan_forget, ccalls_forget_commit
 *
 * Description:
 *   A call forgotten: a record appended to its month's file (by
 *   ccalls_add_run()), and the call out of memory.
 *
 * Returned Value:
 *   plan: zero (OK); -ENOENT for no such call.
 *
 ****************************************************************************/

int ccalls_plan_forget(FAR struct ccalls_s *calls, uint32_t id,
                       FAR struct ccalls_add_s *add);
void ccalls_forget_commit(FAR struct ccalls_s *calls, uint32_t id);

/****************************************************************************
 * Name: ccalls_plan_clear, ccalls_clear_run, ccalls_clear_commit
 *
 * Description:
 *   Every call forgotten, or the months older than the cutoff removed.
 *
 ****************************************************************************/

void ccalls_plan_clear(FAR struct ccalls_s *calls, bool all,
                       int64_t cutoff, FAR struct ccalls_clear_s *clear);
void ccalls_clear_run(FAR struct ccalls_clear_s *clear);
void ccalls_clear_commit(FAR struct ccalls_s *calls,
                         FAR const struct ccalls_clear_s *clear);

#endif /* __PNUT_OS_DATA_CONTACTS_CALLS_H */
