/****************************************************************************
 * pnut-os/src/apps/reminders/remstore.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stddef.h>
#include <string.h>

#include "dates.h"

#include "remlists.h"
#include "remstore.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Months, or years, a repeat looks ahead for a date it makes */

#define REMSTORE_AHEAD  64

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The change planned written, and the file compacted after it when half
 * of it is stale: a compaction that fails leaves the change standing
 */

static int remstore_write(FAR struct remstore_s *s)
{
  int ret;

  ret = journal_write(&s->j);
  if (ret == OK && journal_stale(&s->j))
    {
      s->compacted = journal_rewrite(&s->j, NULL, NULL);
    }

  return ret;
}

/* Whether a reminder is done, in the list *arg points to (0: any) */

static bool remstore_is_done(FAR const void *item, FAR void *arg)
{
  FAR const pnut_reminder_t *r = item;
  uint32_t list = *(FAR const uint32_t *)arg;

  return r->completed != 0 && (list == 0 || r->list == list);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int remstore_init(FAR struct remstore_s *s, FAR const char *path)
{
  s->compacted = OK;
  return journal_init(&s->j, path != NULL ? path : REMSTORE_PATH,
                      PNUT_REMINDER_FIELDS, sizeof(pnut_reminder_t),
                      offsetof(pnut_reminder_t, id), PNUT_REMINDER_SIZE,
                      REMSTORE_MAX);
}

int remstore_load(FAR struct remstore_s *s)
{
  return journal_load(&s->j);
}

void remstore_free(FAR struct remstore_s *s)
{
  journal_free(&s->j);
}

uint32_t remstore_count(FAR const struct remstore_s *s)
{
  return s->j.n;
}

FAR const pnut_reminder_t *remstore_at(FAR struct remstore_s *s,
                                       uint32_t index)
{
  return journal_at(&s->j, index);
}

FAR const pnut_reminder_t *remstore_find(FAR struct remstore_s *s,
                                         uint64_t id)
{
  return journal_find(&s->j, id);
}

int remstore_check(FAR const pnut_reminder_t *r)
{
  if (r->list == 0 || r->priority > 9 ||
      (r->due_date != 0 && !dates_valid(r->due_date)) ||
      (r->has_due_time && (r->due_date == 0 || r->due_time >= 24 * 60)) ||
      r->repeat < PNUT_REMINDER_REPEAT_NEVER ||
      r->repeat > PNUT_REMINDER_REPEAT_YEARLY ||
      (r->repeat != PNUT_REMINDER_REPEAT_NEVER && r->due_date == 0))
    {
      return -EINVAL;
    }

  return OK;
}

int remstore_save(FAR struct remstore_s *s, FAR pnut_reminder_t *r)
{
  int ret;

  ret = remstore_check(r);
  if (ret < 0)
    {
      return ret;
    }

  journal_cancel(&s->j);
  ret = journal_plan_put(&s->j, r);
  if (ret < 0)
    {
      journal_cancel(&s->j);
      return ret;
    }

  return remstore_write(s);
}

int remstore_delete(FAR struct remstore_s *s, uint64_t id)
{
  int ret;

  journal_cancel(&s->j);
  ret = journal_plan_remove(&s->j, id);
  if (ret < 0)
    {
      journal_cancel(&s->j);
      return ret;
    }

  return remstore_write(s);
}

uint32_t remstore_next_due(FAR const pnut_reminder_t *r, uint32_t today)
{
  uint32_t step = r->interval > 1 ? r->interval : 1;
  uint32_t date;
  int32_t due;
  int32_t base;
  int32_t k;
  int year;
  int month;
  int i;
  int n;

  if (r->repeat == PNUT_REMINDER_REPEAT_NEVER ||
      !dates_valid(r->due_date))
    {
      return 0;
    }

  /* After its due date, and after today */

  due  = dates_days(r->due_date);
  base = due;
  if (dates_valid(today) && dates_days(today) > base)
    {
      base = dates_days(today);
    }

  switch (r->repeat)
    {
      case PNUT_REMINDER_REPEAT_DAILY:
      case PNUT_REMINDER_REPEAT_WEEKLY:
        if (r->repeat == PNUT_REMINDER_REPEAT_WEEKLY)
          {
            step *= 7;
          }

        k = (base - due) / (int32_t)step + 1;
        return dates_date(due + k * (int32_t)step);

      case PNUT_REMINDER_REPEAT_MONTHLY:
      case PNUT_REMINDER_REPEAT_YEARLY:
        if (r->repeat == PNUT_REMINDER_REPEAT_YEARLY)
          {
            step *= 12;
          }

        /* From the step before base's month on, in months from its due
         * date's
         */

        date = dates_date(base);
        n    = (DATES_YEAR(date) - DATES_YEAR(r->due_date)) * 12 +
               DATES_MONTH(date) - DATES_MONTH(r->due_date);
        k    = n / (int32_t)step;
        for (i = 0; i < REMSTORE_AHEAD; i++, k++)
          {
            n     = DATES_MONTH(r->due_date) - 1 + k * (int32_t)step;
            year  = DATES_YEAR(r->due_date) + n / 12;
            month = n % 12 + 1;
            date  = dates_make(year, month, DATES_DAY(r->due_date));
            if (date != 0 && dates_days(date) > base)
              {
                return date;
              }
          }

        return 0;

      default:
        return 0;
    }
}

int remstore_done(FAR struct remstore_s *s, uint64_t id, int64_t now,
                  uint32_t today)
{
  FAR const pnut_reminder_t *found = remstore_find(s, id);
  pnut_reminder_t r;
  uint32_t next;
  int ret;

  if (found == NULL)
    {
      return -ENOENT;
    }

  if (found->completed != 0)
    {
      return -EALREADY;
    }

  r         = *found;
  r.snoozed = 0;
  next      = remstore_next_due(&r, today);
  if (next != 0)
    {
      r.due_date = next;
      ret = remstore_save(s, &r);
      return ret < 0 ? ret : 1;
    }

  r.completed = now > 0 ? now : 1;
  return remstore_save(s, &r);
}

int remstore_undone(FAR struct remstore_s *s, uint64_t id)
{
  FAR const pnut_reminder_t *found = remstore_find(s, id);
  pnut_reminder_t r;

  if (found == NULL)
    {
      return -ENOENT;
    }

  if (found->completed == 0)
    {
      return -EALREADY;
    }

  r = *found;
  r.completed = 0;
  return remstore_save(s, &r);
}

uint32_t remstore_count_done(FAR struct remstore_s *s, uint32_t list)
{
  uint32_t n = 0;
  uint32_t i;

  for (i = 0; i < s->j.n; i++)
    {
      n += remstore_is_done(remstore_at(s, i), &list);
    }

  return n;
}

int remstore_delete_done(FAR struct remstore_s *s, uint32_t list)
{
  if (remstore_count_done(s, list) == 0)
    {
      return OK;
    }

  return journal_rewrite(&s->j, remstore_is_done, &list);
}

int remstore_delete_list(FAR struct remstore_s *s, uint32_t list)
{
  FAR const pnut_reminder_t *r;
  uint32_t i;
  int ret = OK;

  if (list == REMLISTS_INBOX)
    {
      return -EPERM;
    }

  journal_cancel(&s->j);
  for (i = 0; i < s->j.n && ret == OK; i++)
    {
      r = remstore_at(s, i);
      if (r->list == list)
        {
          ret = journal_plan_remove(&s->j, r->id);
        }
    }

  if (ret < 0)
    {
      journal_cancel(&s->j);
      return ret;
    }

  return remstore_write(s);
}

uint32_t remstore_adopt(FAR struct remstore_s *s,
                        FAR pnut_reminders_lists_t *lists)
{
  FAR pnut_reminder_t *r;
  uint32_t moved = 0;
  uint32_t i;

  for (i = 0; i < s->j.n; i++)
    {
      r = journal_at(&s->j, i);
      if (remlists_find(lists, r->list) == NULL)
        {
          /* Its list's id never given again: it keeps it on the flash
           * until written
           */

          if (r->list >= lists->next && r->list < UINT32_MAX)
            {
              lists->next = r->list + 1;
            }

          r->list = REMLISTS_INBOX;
          moved++;
        }
    }

  return moved;
}
