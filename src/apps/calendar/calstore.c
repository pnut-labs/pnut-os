/****************************************************************************
 * pnut-os/src/apps/calendar/calstore.c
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

#include "calrepeat.h"
#include "calstore.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CALSTORE_SKIPS \
  (sizeof(((FAR pnut_calendar_event_t *)0)->skipped) / sizeof(uint32_t))

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The change planned written, and the file compacted after it when half
 * of it is stale: a compaction that fails leaves the change standing
 */

static int calstore_write(FAR struct calstore_s *s)
{
  int ret;

  ret = journal_write(&s->j);
  if (ret == OK && journal_stale(&s->j))
    {
      s->compacted = journal_rewrite(&s->j, NULL, NULL);
    }

  return ret;
}

/* A copy of the event with an id, to change */

static int calstore_copy(FAR struct calstore_s *s, uint64_t id,
                         FAR pnut_calendar_event_t *ev)
{
  FAR const pnut_calendar_event_t *found = calstore_find(s, id);

  if (found == NULL)
    {
      return -ENOENT;
    }

  *ev = *found;
  return OK;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int calstore_init(FAR struct calstore_s *s, FAR const char *path)
{
  s->compacted = OK;
  return journal_init(&s->j, path != NULL ? path : CALSTORE_PATH,
                      PNUT_CALENDAR_EVENT_FIELDS,
                      sizeof(pnut_calendar_event_t),
                      offsetof(pnut_calendar_event_t, id),
                      PNUT_CALENDAR_EVENT_SIZE, CALSTORE_MAX);
}

int calstore_load(FAR struct calstore_s *s)
{
  return journal_load(&s->j);
}

void calstore_free(FAR struct calstore_s *s)
{
  journal_free(&s->j);
}

uint32_t calstore_count(FAR const struct calstore_s *s)
{
  return s->j.n;
}

FAR const pnut_calendar_event_t *calstore_at(FAR struct calstore_s *s,
                                             uint32_t index)
{
  return journal_at(&s->j, index);
}

FAR const pnut_calendar_event_t *calstore_find(FAR struct calstore_s *s,
                                               uint64_t id)
{
  return journal_find(&s->j, id);
}

int calstore_check(FAR const pnut_calendar_event_t *ev,
                   FAR const struct pnut_tz_s *phone)
{
  pb_size_t i;

  if (ev->all_day)
    {
      if (!dates_valid(ev->start_date) || !dates_valid(ev->end_date) ||
          ev->end_date <= ev->start_date)
        {
          return -EINVAL;
        }
    }
  else if (ev->end < ev->start)
    {
      return -EINVAL;
    }

  if (ev->repeat < PNUT_CALENDAR_EVENT_REPEAT_NEVER ||
      ev->repeat > PNUT_CALENDAR_EVENT_REPEAT_YEARLY ||
      (ev->until != 0 && !dates_valid(ev->until)) ||
      ev->skipped_count > CALSTORE_SKIPS)
    {
      return -EINVAL;
    }

  for (i = 0; i < ev->skipped_count; i++)
    {
      if (!dates_valid(ev->skipped[i]))
        {
          return -EINVAL;
        }
    }

  /* Kept with no occurrence, it would show on no day */

  return calrepeat_any(ev, phone) ? OK : -EINVAL;
}

int calstore_save(FAR struct calstore_s *s, FAR pnut_calendar_event_t *ev,
                  FAR const struct pnut_tz_s *phone)
{
  int ret;

  /* One that does not repeat keeps no end date or skipped dates */

  if (ev->repeat == PNUT_CALENDAR_EVENT_REPEAT_NEVER)
    {
      ev->until         = 0;
      ev->skipped_count = 0;
    }

  ret = calstore_check(ev, phone);
  if (ret < 0)
    {
      return ret;
    }

  journal_cancel(&s->j);
  ret = journal_plan_put(&s->j, ev);
  if (ret < 0)
    {
      journal_cancel(&s->j);
      return ret;
    }

  return calstore_write(s);
}

int calstore_delete(FAR struct calstore_s *s, uint64_t id)
{
  int ret;

  journal_cancel(&s->j);
  ret = journal_plan_remove(&s->j, id);
  if (ret < 0)
    {
      journal_cancel(&s->j);
      return ret;
    }

  return calstore_write(s);
}

int calstore_delete_one(FAR struct calstore_s *s, uint64_t id,
                        uint32_t date, FAR const struct pnut_tz_s *phone)
{
  pnut_calendar_event_t ev;
  int ret;

  ret = calstore_copy(s, id, &ev);
  if (ret < 0)
    {
      return ret;
    }

  if (ev.repeat == PNUT_CALENDAR_EVENT_REPEAT_NEVER)
    {
      return calstore_delete(s, id);
    }

  ret = calrepeat_skip(&ev, date);
  if (ret == -EALREADY)
    {
      return OK;
    }

  if (ret < 0)
    {
      return ret;
    }

  if (!calrepeat_any(&ev, phone))
    {
      return calstore_delete(s, id);
    }

  return calstore_save(s, &ev, phone);
}

int calstore_delete_following(FAR struct calstore_s *s, uint64_t id,
                              uint32_t date,
                              FAR const struct pnut_tz_s *phone)
{
  pnut_calendar_event_t ev;
  int ret;

  ret = calstore_copy(s, id, &ev);
  if (ret < 0)
    {
      return ret;
    }

  if (ev.repeat == PNUT_CALENDAR_EVENT_REPEAT_NEVER)
    {
      return calstore_delete(s, id);
    }

  ret = calrepeat_end_before(&ev, phone, date);
  if (ret == -ENOENT || (ret == OK && !calrepeat_any(&ev, phone)))
    {
      return calstore_delete(s, id);
    }

  if (ret < 0)
    {
      return ret;
    }

  return calstore_save(s, &ev, phone);
}

int calstore_change_following(FAR struct calstore_s *s, uint64_t id,
                              uint32_t date,
                              FAR pnut_calendar_event_t *edited,
                              FAR const struct pnut_tz_s *phone)
{
  pnut_calendar_event_t ev;
  pnut_calendar_event_t tail;
  int ret;

  ret = calstore_copy(s, id, &ev);
  if (ret < 0)
    {
      return ret;
    }

  if (ev.repeat == PNUT_CALENDAR_EVENT_REPEAT_NEVER)
    {
      return calstore_change_all(s, id, date, edited, phone);
    }

  ret = calrepeat_split(&ev, edited, date, phone, &tail);
  if (ret == -ENOENT)
    {
      return calstore_change_all(s, id, date, edited, phone);
    }

  if (ret < 0)
    {
      return ret;
    }

  ret = calstore_check(&tail, phone);
  if (ret < 0)
    {
      return ret;
    }

  /* Both in one write: the new event first, so that a write cut short
   * leaves the old one whole.  An old one with nothing left before it
   * (all skipped) goes.
   */

  journal_cancel(&s->j);
  ret = journal_plan_put(&s->j, &tail);
  if (ret == OK)
    {
      ret = calrepeat_any(&ev, phone) ? journal_plan_put(&s->j, &ev) :
            journal_plan_remove(&s->j, id);
    }

  if (ret < 0)
    {
      journal_cancel(&s->j);
      return ret;
    }

  ret = calstore_write(s);
  if (ret == OK)
    {
      edited->id = tail.id;
    }

  return ret;
}

int calstore_change_all(FAR struct calstore_s *s, uint64_t id,
                        uint32_t date, FAR pnut_calendar_event_t *edited,
                        FAR const struct pnut_tz_s *phone)
{
  pnut_calendar_event_t ev;
  pnut_calendar_event_t out;
  int ret;

  ret = calstore_copy(s, id, &ev);
  if (ret < 0)
    {
      return ret;
    }

  calrepeat_shift(&ev, edited, date, phone, &out);
  ret = calstore_save(s, &out, phone);
  if (ret == OK)
    {
      edited->id = id;
    }

  return ret;
}
