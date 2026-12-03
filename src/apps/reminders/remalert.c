/****************************************************************************
 * pnut-os/src/apps/reminders/remalert.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <string.h>
#include <time.h>

#include "dates.h"

#include "remalert.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Whether a goes off before b: by when, then by id */

static bool remalert_before(int64_t at_a, uint32_t id_a, int64_t at_b,
                            uint32_t id_b)
{
  return at_a < at_b || (at_a == at_b && id_a < id_b);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int64_t remalert_at(FAR const struct pnut_tz_s *tz, uint32_t date,
                    uint32_t minute)
{
  struct tm tm;

  memset(&tm, 0, sizeof(tm));
  tm.tm_year = DATES_YEAR(date) - 1900;
  tm.tm_mon  = DATES_MONTH(date) - 1;
  tm.tm_mday = DATES_DAY(date);
  tm.tm_hour = minute / 60;
  tm.tm_min  = minute % 60;
  return (int64_t)pnut_tz_utc(tz, &tm);
}

int64_t remalert_fires(FAR const pnut_reminder_t *r,
                       FAR const struct pnut_tz_s *tz, int64_t now)
{
  if (r->completed != 0 || !dates_valid(r->due_date))
    {
      return 0;
    }

  if (r->snoozed > now)
    {
      return r->snoozed;
    }

  return remalert_at(tz, r->due_date,
                     r->has_due_time ? r->due_time : REMALERT_NO_TIME);
}

void remalert_alarm(FAR const pnut_reminder_t *r, int64_t now,
                    FAR pnut_alarm_t *out)
{
  memset(out, 0, sizeof(*out));
  out->id   = (uint32_t)r->id;
  out->on   = true;
  out->kind = PNUT_ALARM_KIND_NOTIFY;
  strlcpy(out->label, r->title, sizeof(out->label));
  strlcpy(out->channel, REMALERT_CHANNEL, sizeof(out->channel));
  if (r->snoozed > now)
    {
      out->at = r->snoozed;
    }
  else
    {
      out->date   = r->due_date;
      out->minute = r->has_due_time ? r->due_time : REMALERT_NO_TIME;
    }
}

size_t remalert_plan(FAR struct remstore_s *s,
                     FAR const struct pnut_tz_s *tz, int64_t now,
                     FAR pnut_alarm_t *out, size_t max)
{
  FAR const pnut_reminder_t *r;
  int64_t fires[REMALERT_SLOTS];
  uint32_t count = remstore_count(s);
  uint32_t i;
  size_t n = 0;
  size_t k;
  int64_t at;

  if (max > REMALERT_SLOTS)
    {
      max = REMALERT_SLOTS;
    }

  for (i = 0; i < count && max > 0; i++)
    {
      r  = remstore_at(s, i);
      at = remalert_fires(r, tz, now);
      if (at <= now || r->id == 0 || r->id > UINT32_MAX)
        {
          continue;
        }

      /* Its place, earliest first; past the last of a full plan, none */

      if (n == max &&
          !remalert_before(at, (uint32_t)r->id, fires[n - 1],
                           out[n - 1].id))
        {
          continue;
        }

      k = n < max ? n++ : max - 1;
      while (k > 0 &&
             remalert_before(at, (uint32_t)r->id, fires[k - 1],
                             out[k - 1].id))
        {
          fires[k] = fires[k - 1];
          out[k]   = out[k - 1];
          k--;
        }

      fires[k] = at;
      remalert_alarm(r, now, &out[k]);
    }

  return n;
}

bool remalert_same(FAR const pnut_alarm_t *held,
                   FAR const pnut_alarm_t *want)
{
  return held->id == want->id && held->on == want->on &&
         held->kind == want->kind && held->at == want->at &&
         held->date == want->date && held->minute == want->minute &&
         held->days == 0 && !held->countdown &&
         strcmp(held->label, want->label) == 0 &&
         strcmp(held->channel, want->channel) == 0;
}
