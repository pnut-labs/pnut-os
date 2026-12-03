/****************************************************************************
 * pnut-os/src/system/alarms_store.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#include <pb_decode.h>
#include <pb_encode.h>

#include "alarms_store.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define ALARMS_SNOOZE_MAX  60       /* Minutes */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: alarms_tell
 *
 * Description:
 *   Say what happened to an alarm, and keep in its record whether it was
 *   missed as it last went off, for List.
 *
 ****************************************************************************/

static void alarms_tell(FAR struct alarms_store_s *store,
                        FAR pnut_alarm_t *alarm, uint8_t what,
                        int64_t due)
{
  if (what == PNUT_ALARM_EVENT_WHAT_DUE ||
      what == PNUT_ALARM_EVENT_WHAT_MISSED)
    {
      alarm->missed = what == PNUT_ALARM_EVENT_WHAT_MISSED;
    }

  if (store->event != NULL)
    {
      store->event(store->arg, alarm, what, due);
    }
}

/****************************************************************************
 * Name: alarms_cmp
 *
 * Description:
 *   The order of the records: by app, then id.
 *
 ****************************************************************************/

static int alarms_cmp(FAR const pnut_alarm_t *alarm, FAR const char *app,
                      uint32_t id)
{
  int ret = strcmp(alarm->app, app);

  if (ret != 0)
    {
      return ret;
    }

  return alarm->id < id ? -1 : alarm->id > id ? 1 : 0;
}

/* Where an alarm is, or would go */

static uint16_t alarms_place(FAR const struct alarms_store_s *store,
                             FAR const char *app, uint32_t id)
{
  uint16_t i;

  for (i = 0; i < store->count; i++)
    {
      if (alarms_cmp(&store->alarms[i], app, id) >= 0)
        {
          break;
        }
    }

  return i;
}

static void alarms_drop(FAR struct alarms_store_s *store, uint16_t i)
{
  memmove(&store->alarms[i], &store->alarms[i + 1],
          (store->count - i - 1) * sizeof(store->alarms[0]));
  memmove(&store->moves[i], &store->moves[i + 1], store->count - i - 1);
  store->count--;
  memset(&store->alarms[store->count], 0, sizeof(store->alarms[0]));
  store->moves[store->count] = 0;
  store->changed = true;
}

/* Put an alarm at i, the others moved on */

static void alarms_insert(FAR struct alarms_store_s *store, uint16_t i,
                          FAR const pnut_alarm_t *alarm, uint8_t moves)
{
  memmove(&store->alarms[i + 1], &store->alarms[i],
          (store->count - i) * sizeof(store->alarms[0]));
  memmove(&store->moves[i + 1], &store->moves[i], store->count - i);
  store->alarms[i] = *alarm;
  store->moves[i]  = moves;
  store->count++;
}

/****************************************************************************
 * Name: alarms_date_valid
 ****************************************************************************/

static bool alarms_date_valid(uint32_t date)
{
  static const uint8_t mdays[] =
  {
    31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
  };

  uint32_t y = date / 10000;
  uint32_t m = date / 100 % 100;
  uint32_t d = date % 100;
  bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;

  if (y < 1970 || y > 2099 || m < 1 || m > 12 || d < 1)
    {
      return false;
    }

  return d <= (m == 2 && !leap ? 28u : mdays[m - 1]);
}

/****************************************************************************
 * Name: alarms_move
 *
 * Description:
 *   A time moved by a step of the clock, kept within 1 and ALARMS_AT_MAX:
 *   a timer stays a timer, a snooze a snooze, and the file reads it back.
 *
 ****************************************************************************/

static int64_t alarms_move(int64_t t, int64_t step)
{
  t = t < 1 ? 1 : t > ALARMS_AT_MAX ? ALARMS_AT_MAX : t;
  if (step > ALARMS_AT_MAX - t)
    {
      return ALARMS_AT_MAX;
    }

  if (step < 1 - t)
    {
      return 1;
    }

  return t + step;
}

/****************************************************************************
 * Name: alarms_owed
 *
 * Description:
 *   When a wall time that went off only because the clock was ahead comes
 *   again, or 0: by the clock as put back, it went off more than
 *   ALARMS_LATE before the time it went off for, and not within
 *   ALARMS_LATE of a time of its own (one set while the clock was ahead
 *   went off at its wall time, on the right day).  It comes again at its
 *   first time after that, unless that is more than ALARMS_LATE ago: it
 *   went off early, and is not missed.
 *
 ****************************************************************************/

static int64_t alarms_owed(FAR const pnut_alarm_t *alarm,
                           FAR const struct pnut_tz_s *tz, int64_t now)
{
  int64_t near;

  if (alarm->at != 0 || alarm->rang <= 0 || alarm->due <= alarm->rang ||
      alarm->due - alarm->rang <= ALARMS_LATE)
    {
      return 0;
    }

  near = alarms_next(alarm, tz, alarm->rang > ALARMS_LATE ?
                                alarm->rang - ALARMS_LATE - 1 : 0);
  if (near != 0 && near - alarm->rang <= ALARMS_LATE)
    {
      return 0;
    }

  near = alarms_next(alarm, tz, alarm->rang + ALARMS_LATE);
  return near != 0 && now - near <= ALARMS_LATE ? near : 0;
}

/****************************************************************************
 * Name: alarms_check
 *
 * Description:
 *   Whether an alarm makes sense: an instant, or a wall time on a date or
 *   on weekdays, not both.
 *
 ****************************************************************************/

static bool alarms_check(FAR const pnut_alarm_t *in)
{
  if (in->id == 0 || !alarms_app_valid(in->app) ||
      (unsigned int)in->kind > PNUT_ALARM_KIND_NOTIFY ||
      in->snooze > ALARMS_SNOOZE_MAX)
    {
      return false;
    }

  if (in->at != 0)
    {
      return in->at > 0 && in->at <= ALARMS_AT_MAX && in->minute == 0 &&
             in->days == 0 && in->date == 0;
    }

  if (in->countdown || in->minute >= 24 * 60 || in->days > 0x7f)
    {
      return false;
    }

  return in->date == 0 || (in->days == 0 && alarms_date_valid(in->date));
}

/****************************************************************************
 * Name: alarms_done
 *
 * Description:
 *   An alarm went off and neither rings nor is snoozed any more: one that
 *   does not come again is turned off, a wall time of Clock's kept to be
 *   set again; a timer's or a notification's is removed.  True if
 *   removed.
 *
 ****************************************************************************/

static bool alarms_done(FAR struct alarms_store_s *store, uint16_t i)
{
  FAR pnut_alarm_t *alarm = &store->alarms[i];

  alarm->snoozed = 0;
  if (alarm->next != 0)
    {
      return false;
    }

  if (alarm->kind == PNUT_ALARM_KIND_RING && alarm->at == 0)
    {
      alarm->on = false;
      return false;
    }

  alarms_drop(store, i);
  return true;
}

/****************************************************************************
 * Name: alarms_end
 *
 * Description:
 *   End a ring or a snooze, told as what.  True if the alarm was removed.
 *
 ****************************************************************************/

static bool alarms_end(FAR struct alarms_store_s *store, uint16_t i,
                       uint8_t what)
{
  FAR pnut_alarm_t *alarm = &store->alarms[i];

  alarm->ringing = false;
  alarm->until   = 0;
  store->changed = true;
  alarms_tell(store, alarm, what, alarm->rang);
  return alarms_done(store, i);
}

/****************************************************************************
 * Name: alarms_go_off
 *
 * Description:
 *   An alarm is due: up to ALARMS_LATE late it rings, or is announced;
 *   older, it is missed.  A repeating one moves to its next time at once.
 *   True if the alarm was removed.
 *
 ****************************************************************************/

static bool alarms_go_off(FAR struct alarms_store_s *store, uint16_t i,
                          FAR const struct pnut_tz_s *tz, int64_t now)
{
  FAR pnut_alarm_t *alarm = &store->alarms[i];
  int64_t due = alarm->next;
  bool late = now - due > ALARMS_LATE;

  alarm->next = 0;
  if (alarm->days != 0)
    {
      alarm->next = alarms_next(alarm, tz, now > due ? now : due);
    }

  alarm->rang     = now;
  alarm->due      = due;
  alarm->snoozed  = 0;
  store->moves[i] = 1;
  store->changed  = true;

  if (!late && alarm->kind == PNUT_ALARM_KIND_RING)
    {
      alarm->ringing = true;
      alarms_tell(store, alarm, PNUT_ALARM_EVENT_WHAT_DUE, due);
      return false;
    }

  alarms_tell(store, alarm, late ? PNUT_ALARM_EVENT_WHAT_MISSED :
              PNUT_ALARM_EVENT_WHAT_DUE, due);
  return alarms_done(store, i);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: alarms_store_init, alarms_store_deinit
 ****************************************************************************/

int alarms_store_init(FAR struct alarms_store_s *store, uint16_t max,
                      alarms_event_t event, FAR void *arg)
{
  memset(store, 0, sizeof(*store));
  store->max    = max != 0 ? max : ALARMS_MAX;
  store->event  = event;
  store->arg    = arg;
  store->alarms = calloc(store->max, sizeof(store->alarms[0]));
  store->moves  = calloc(store->max, 1);
  if (store->alarms == NULL || store->moves == NULL)
    {
      alarms_store_deinit(store);
      return -ENOMEM;
    }

  return OK;
}

void alarms_store_deinit(FAR struct alarms_store_s *store)
{
  free(store->alarms);
  free(store->moves);
  store->alarms = NULL;
  store->moves  = NULL;
  store->count  = 0;
}

/****************************************************************************
 * Name: alarms_app_valid
 ****************************************************************************/

bool alarms_app_valid(FAR const char *app)
{
  FAR const char *p;

  if (app[0] == '\0' || app[0] == '.' ||
      strlen(app) >= sizeof(((FAR pnut_alarm_t *)0)->app))
    {
      return false;
    }

  for (p = app; *p != '\0'; p++)
    {
      if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
            (*p >= '0' && *p <= '9') || *p == '.' || *p == '_' ||
            *p == '-'))
        {
          return false;
        }
    }

  return true;
}

/****************************************************************************
 * Name: alarms_find, alarms_app_count
 ****************************************************************************/

FAR pnut_alarm_t *alarms_find(FAR struct alarms_store_s *store,
                              FAR const char *app, uint32_t id)
{
  uint16_t i = alarms_place(store, app, id);

  if (i < store->count && alarms_cmp(&store->alarms[i], app, id) == 0)
    {
      return &store->alarms[i];
    }

  return NULL;
}

int alarms_app_count(FAR const struct alarms_store_s *store,
                     FAR const char *app)
{
  uint16_t i;
  int n = 0;

  for (i = 0; i < store->count; i++)
    {
      n += strcmp(store->alarms[i].app, app) == 0;
    }

  return n;
}

/****************************************************************************
 * Name: alarms_next
 ****************************************************************************/

int64_t alarms_next(FAR const pnut_alarm_t *alarm,
                    FAR const struct pnut_tz_s *tz, int64_t after)
{
  struct tm day;
  struct tm tm;
  int64_t utc;
  int monday;
  int i;

  if (alarm->at != 0)
    {
      return alarm->at;
    }

  memset(&tm, 0, sizeof(tm));
  tm.tm_hour = (int)(alarm->minute / 60);
  tm.tm_min  = (int)(alarm->minute % 60);

  if (alarm->date != 0)
    {
      tm.tm_year = (int)(alarm->date / 10000) - 1900;
      tm.tm_mon  = (int)(alarm->date / 100 % 100) - 1;
      tm.tm_mday = (int)(alarm->date % 100);
      return (int64_t)pnut_tz_utc(tz, &tm);
    }

  /* From the day of after, on: the wall time once it is after it, on a
   * weekday it repeats on.  A day past the month's end counts on into the
   * next (pnut_tz_utc() counts days).
   */

  pnut_tz_local(tz, (time_t)after, &day, NULL);
  tm.tm_year = day.tm_year;
  tm.tm_mon  = day.tm_mon;

  for (i = 0; i < 8; i++)
    {
      tm.tm_mday = day.tm_mday + i;
      utc = (int64_t)pnut_tz_utc(tz, &tm);
      if (utc <= after)
        {
          continue;
        }

      monday = (day.tm_wday + i + 6) % 7;
      if (alarm->days == 0 || (alarm->days & (1u << monday)) != 0)
        {
          return utc;
        }
    }

  return 0;
}

/****************************************************************************
 * Name: alarms_put
 ****************************************************************************/

int alarms_put(FAR struct alarms_store_s *store,
               FAR const pnut_alarm_t *in, FAR const struct pnut_tz_s *tz,
               int64_t now)
{
  FAR pnut_alarm_t *alarm;
  pnut_alarm_t copy;
  uint16_t i;

  if (!alarms_check(in))
    {
      return -EINVAL;
    }

  copy = *in;
  copy.next    = 0;
  copy.rang    = 0;
  copy.ringing = false;
  copy.until   = 0;
  copy.snoozed = 0;
  copy.due     = 0;
  copy.missed  = false;
  if (copy.on)
    {
      copy.next = alarms_next(&copy, tz, now);
      if (copy.next == 0 || now - copy.next > ALARMS_LATE)
        {
          return -ERANGE;
        }
    }

  i = alarms_place(store, in->app, in->id);
  if (i < store->count && alarms_cmp(&store->alarms[i], in->app,
                                     in->id) == 0)
    {
      alarm = &store->alarms[i];
      if (alarm->ringing || alarm->until != 0)
        {
          alarm->ringing = false;
          alarm->until   = 0;
          alarms_tell(store, alarm, PNUT_ALARM_EVENT_WHAT_STOPPED,
                      alarm->rang);
        }

      *alarm = copy;
      store->moves[i] = 1;
      store->changed  = true;
      return OK;
    }

  if (alarms_app_count(store, in->app) >= ALARMS_PER_APP)
    {
      return -ENOSPC;
    }

  if (store->count >= store->max)
    {
      return -ENOMEM;
    }

  alarms_insert(store, i, &copy, 1);
  store->changed = true;
  return OK;
}

/****************************************************************************
 * Name: alarms_remove
 ****************************************************************************/

int alarms_remove(FAR struct alarms_store_s *store, FAR const char *app,
                  uint32_t id)
{
  FAR pnut_alarm_t *alarm;
  uint16_t i = 0;
  int n = 0;

  while (i < store->count)
    {
      alarm = &store->alarms[i];
      if (strcmp(alarm->app, app) != 0 || (id != 0 && alarm->id != id))
        {
          i++;
          continue;
        }

      if (alarm->ringing || alarm->until != 0)
        {
          alarm->ringing = false;
          alarm->until   = 0;
          alarms_tell(store, alarm, PNUT_ALARM_EVENT_WHAT_STOPPED,
                      alarm->rang);
        }

      alarms_drop(store, i);
      n++;
    }

  return n > 0 ? OK : -ENOENT;
}

/****************************************************************************
 * Name: alarms_stop
 ****************************************************************************/

int alarms_stop(FAR struct alarms_store_s *store, FAR const char *app,
                uint32_t id)
{
  FAR pnut_alarm_t *alarm;
  bool found = false;
  uint16_t i = 0;
  int n = 0;

  while (i < store->count)
    {
      alarm = &store->alarms[i];
      if ((app != NULL && strcmp(alarm->app, app) != 0) ||
          (id != 0 && alarm->id != id))
        {
          i++;
          continue;
        }

      found = true;
      if (!alarm->ringing && alarm->until == 0)
        {
          i++;
          continue;
        }

      n++;
      if (!alarms_end(store, i, PNUT_ALARM_EVENT_WHAT_STOPPED))
        {
          i++;
        }
    }

  return found || id == 0 ? n : -ENOENT;
}

/****************************************************************************
 * Name: alarms_snooze
 ****************************************************************************/

int alarms_snooze(FAR struct alarms_store_s *store, FAR const char *app,
                  uint32_t id, uint32_t minutes, int64_t now)
{
  FAR pnut_alarm_t *alarm = alarms_find(store, app, id);

  if (alarm == NULL)
    {
      return -ENOENT;
    }

  if (!alarm->ringing && alarm->until == 0)
    {
      return -EALREADY;
    }

  if (minutes == 0)
    {
      minutes = alarm->snooze;
    }

  if (minutes == 0 || minutes > ALARMS_SNOOZE_MAX ||
      alarm->snoozed >= ALARMS_SNOOZES)
    {
      return -EPERM;
    }

  alarm->ringing = false;
  alarm->until   = now + (int64_t)minutes * 60;
  alarm->snoozed++;
  store->moves[alarm - store->alarms] = 1;
  store->changed = true;
  alarms_tell(store, alarm, PNUT_ALARM_EVENT_WHAT_SNOOZED, alarm->rang);
  return OK;
}

/****************************************************************************
 * Name: alarms_due
 ****************************************************************************/

void alarms_due(FAR struct alarms_store_s *store,
                FAR const struct pnut_tz_s *tz, int64_t now)
{
  FAR pnut_alarm_t *alarm;
  int64_t due;
  bool removed;
  uint16_t i = 0;

  while (i < store->count)
    {
      alarm   = &store->alarms[i];
      removed = false;

      if (alarm->ringing)
        {
          /* Nobody answers: a snooze, while one is left; then missed.  A
           * ring whose end is long past (read back after the phone was
           * off) is missed at once.
           */

          if (now - alarm->rang >= ALARMS_RING)
            {
              if (alarm->snooze != 0 && alarm->snoozed < ALARMS_SNOOZES &&
                  now - alarm->rang - ALARMS_RING <= ALARMS_LATE)
                {
                  alarms_snooze(store, alarm->app, alarm->id, 0, now);
                }
              else
                {
                  removed = alarms_end(store, i,
                                       PNUT_ALARM_EVENT_WHAT_MISSED);
                }
            }
        }
      else if (alarm->until != 0 && alarm->until <= now)
        {
          /* A snooze over: it rings again, unless too late */

          due = alarm->until;
          if (now - due > ALARMS_LATE)
            {
              removed = alarms_end(store, i, PNUT_ALARM_EVENT_WHAT_MISSED);
            }
          else
            {
              alarm->until    = 0;
              alarm->rang     = now;
              alarm->ringing  = true;
              store->moves[i] = 1;
              store->changed  = true;
              alarms_tell(store, alarm, PNUT_ALARM_EVENT_WHAT_DUE, due);
            }
        }
      else if (alarm->on && alarm->next != 0 && alarm->next <= now)
        {
          removed = alarms_go_off(store, i, tz, now);
        }

      if (!removed)
        {
          i++;
        }
    }
}

/****************************************************************************
 * Name: alarms_clock
 ****************************************************************************/

void alarms_clock(FAR struct alarms_store_s *store, int64_t step,
                  FAR const struct pnut_tz_s *tz, int64_t now)
{
  FAR pnut_alarm_t *alarm;
  int64_t after;
  int64_t next;
  uint16_t i;

  for (i = 0; i < store->count; i++)
    {
      alarm = &store->alarms[i];

      /* Times counted down in this run move with the clock: the time to
       * go stays
       */

      if (step != 0 && store->moves[i] && alarm->countdown &&
          alarm->next != 0)
        {
          alarm->at      = alarms_move(alarm->at, step);
          alarm->next    = alarms_move(alarm->next, step);
          store->changed = true;
        }

      if (step != 0 && store->moves[i] && alarm->until != 0)
        {
          alarm->until   = alarms_move(alarm->until, step);
          store->changed = true;
        }

      /* So does when it went off: a ring's 10 minutes, and whether it
       * went off by a clock that was ahead
       */

      if (step != 0 && store->moves[i] && alarm->rang != 0)
        {
          alarm->rang    = alarms_move(alarm->rang, step);
          store->changed = true;
        }

      /* A wall time that went off by a clock ahead comes again, on again
       * if it was once, and not missed: its first time after it went off,
       * up to ALARMS_LATE ago (alarms_owed()).  Another not yet come: as
       * the zone now has it, after it last went off and the late window,
       * so that a time it went off for comes no more.  One passed by a
       * step goes off late (alarms_due()).
       */

      next = alarms_owed(alarm, tz, now);
      if (next != 0)
        {
          if (!alarm->on || alarm->missed || next != alarm->next)
            {
              alarm->on      = true;
              alarm->missed  = false;
              alarm->next    = next;
              store->changed = true;
            }
        }
      else if (alarm->on && alarm->at == 0 && alarm->next > now)
        {
          after = alarm->rang == 0 ? now :
                  alarms_move(alarm->rang, ALARMS_LATE);
          next  = alarms_next(alarm, tz, now > after ? now : after);
          if (next != 0 && next != alarm->next)
            {
              alarm->next    = next;
              store->changed = true;
            }
        }
    }
}

/****************************************************************************
 * Name: alarms_ringing, alarms_wake
 ****************************************************************************/

bool alarms_ringing(FAR const struct alarms_store_s *store)
{
  uint16_t i;

  for (i = 0; i < store->count; i++)
    {
      if (store->alarms[i].ringing)
        {
          return true;
        }
    }

  return false;
}

int64_t alarms_wake(FAR const struct alarms_store_s *store)
{
  FAR const pnut_alarm_t *alarm;
  int64_t wake = 0;
  int64_t when;
  uint16_t i;

  for (i = 0; i < store->count; i++)
    {
      alarm = &store->alarms[i];
      when  = alarm->ringing ? alarm->rang + ALARMS_RING :
              alarm->until != 0 ? alarm->until :
              alarm->on ? alarm->next : 0;
      if (when != 0 && (wake == 0 || when < wake))
        {
          wake = when;
        }
    }

  return wake;
}

/****************************************************************************
 * Name: alarms_delay
 *
 * Description:
 *   The sleep clock drifts (RFC 0028): the timer wakes the device two
 *   minutes early, and Time arms it again, to the second, by the clock as
 *   corrected then.  A wake further off than the longest wait is clamped
 *   before it is counted in milliseconds, so that it cannot overflow.
 *
 ****************************************************************************/

uint32_t alarms_delay(int64_t wake, int64_t now, long nsec)
{
  int64_t s;
  int64_t ms;

  if (wake <= now)
    {
      return 0;
    }

  s = now >= 0 || wake <= INT64_MAX + now ? wake - now : INT64_MAX;
  if (s > ALARMS_ARM_MAX / 1000 + ALARMS_EARLY + 1)
    {
      return ALARMS_ARM_MAX;
    }

  ms = s * 1000 - nsec / 1000000;
  if (ms <= 0)
    {
      return 0;
    }

  if (ms > (ALARMS_EARLY + 5) * 1000)
    {
      ms -= ALARMS_EARLY * 1000;
    }

  return ms > ALARMS_ARM_MAX ? ALARMS_ARM_MAX : (uint32_t)ms;
}

/****************************************************************************
 * Name: alarms_file_max, alarms_encode, alarms_decode
 ****************************************************************************/

size_t alarms_file_max(FAR const struct alarms_store_s *store)
{
  return ALARMS_HEADER + (size_t)store->max * (PNUT_ALARM_SIZE + 2);
}

int alarms_encode(FAR const struct alarms_store_s *store, FAR uint8_t *buf,
                  size_t size)
{
  pb_ostream_t stream;
  uint16_t i;

  if (size < ALARMS_HEADER)
    {
      return -ENOSPC;
    }

  memcpy(buf, ALARMS_MAGIC, 4);
  buf[4] = ALARMS_VERSION;
  buf[5] = 0;
  buf[6] = (uint8_t)(store->count & 0xff);
  buf[7] = (uint8_t)(store->count >> 8);

  stream = pb_ostream_from_buffer(buf + ALARMS_HEADER,
                                  size - ALARMS_HEADER);
  for (i = 0; i < store->count; i++)
    {
      if (!pb_encode_delimited(&stream, PNUT_ALARM_FIELDS,
                               &store->alarms[i]))
        {
          return -ENOSPC;
        }
    }

  return (int)(ALARMS_HEADER + stream.bytes_written);
}

int alarms_decode(FAR struct alarms_store_s *store, FAR const uint8_t *buf,
                  size_t len)
{
  pb_istream_t stream;
  pnut_alarm_t alarm;
  uint16_t count;
  uint16_t i;
  uint16_t at;

  if (len < ALARMS_HEADER || memcmp(buf, ALARMS_MAGIC, 4) != 0 ||
      buf[4] != ALARMS_VERSION)
    {
      return -EINVAL;
    }

  memset(store->alarms, 0, store->max * sizeof(store->alarms[0]));
  memset(store->moves, 0, store->max);
  store->count = 0;
  count  = (uint16_t)(buf[6] | buf[7] << 8);
  stream = pb_istream_from_buffer(buf + ALARMS_HEADER, len - ALARMS_HEADER);

  for (i = 0; i < count && store->count < store->max; i++)
    {
      memset(&alarm, 0, sizeof(alarm));
      if (!pb_decode_delimited(&stream, PNUT_ALARM_FIELDS, &alarm))
        {
          break;
        }

      /* One that makes no sense, or one too many, is dropped */

      at = alarms_place(store, alarm.app, alarm.id);
      if (!alarms_check(&alarm) ||
          (at < store->count &&
           alarms_cmp(&store->alarms[at], alarm.app, alarm.id) == 0) ||
          alarms_app_count(store, alarm.app) >= ALARMS_PER_APP)
        {
          continue;
        }

      alarms_insert(store, at, &alarm, 0);
    }

  store->changed = false;
  return store->count;
}

/****************************************************************************
 * Name: alarms_write
 *
 * Description:
 *   Written beside the file, then renamed over it: a crash leaves the old
 *   file or the new one (as Time's state file, wallclock.c).
 *
 ****************************************************************************/

int alarms_write(FAR const char *path, FAR const uint8_t *buf, size_t len)
{
  char temp[PATH_MAX];
  struct stat st;
  ssize_t n;
  int ret = OK;
  int fd;

  if (snprintf(temp, sizeof(temp), "%s.new", path) >= (int)sizeof(temp))
    {
      return -ENAMETOOLONG;
    }

  unlink(temp);
  fd = open(temp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
            0600);
  if (fd < 0)
    {
      return -errno;
    }

  n = write(fd, buf, len);
  if (n != (ssize_t)len)
    {
      ret = n < 0 ? -errno : -EIO;
    }
  else if (fsync(fd) < 0 && errno != EINVAL && errno != ENOSYS)
    {
      ret = -errno;
    }

  close(fd);

  /* NuttX moves a file into a directory found at the name */

  if (ret == OK && lstat(path, &st) == 0 && !S_ISREG(st.st_mode))
    {
      ret = -EISDIR;
    }

  if (ret == OK && rename(temp, path) < 0)
    {
      ret = -errno;
    }

  if (ret < 0)
    {
      unlink(temp);
    }

  return ret;
}

/****************************************************************************
 * Name: alarms_read
 *
 * Description:
 *   NuttX removes the old file before renaming the new one over it: a
 *   crash between the two leaves the new one under its temporary name.
 *
 ****************************************************************************/

int alarms_read(FAR const char *path, FAR uint8_t *buf, size_t size)
{
  char temp[PATH_MAX];
  ssize_t n;
  int fd;

  fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0 && errno == ENOENT &&
      snprintf(temp, sizeof(temp), "%s.new", path) < (int)sizeof(temp))
    {
      fd = open(temp, O_RDONLY | O_CLOEXEC);
    }

  if (fd < 0)
    {
      return -errno;
    }

  n = read(fd, buf, size);
  close(fd);
  if (n < 0)
    {
      return -errno;
    }

  return (int)n;
}
