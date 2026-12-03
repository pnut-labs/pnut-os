/****************************************************************************
 * pnut-os/src/apps/calendar/calalert.c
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
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "calalert.h"
#include "calrepeat.h"
#include "journal.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CALALERT_SAME   (CALALERT_USED | CALALERT_SNOOZED | CALALERT_ALL_DAY)
#define CALALERT_FLAGS  (CALALERT_SAME | CALALERT_PENDING)

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* An event's occurrences walked for their reminders, into a list kept
 * earliest first
 */

struct calalert_walk_s
{
  FAR const pnut_calendar_event_t *ev;
  int64_t now;
  FAR struct calalert_s *out;
  size_t max;
  size_t n;
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A reminder put in its place in a list kept earliest first, of up to max:
 * the latest drops off a full one.  false when it is later than all of a
 * full list's.
 */

static bool calalert_insert(FAR struct calalert_s *out, size_t max,
                            FAR size_t *n, FAR const struct calalert_s *a)
{
  size_t i = *n;

  if (max == 0 || (*n == max && a->at >= out[max - 1].at))
    {
      return false;
    }

  if (*n < max)
    {
      (*n)++;
    }
  else
    {
      i = max - 1;
    }

  while (i > 0 && out[i - 1].at > a->at)
    {
      out[i] = out[i - 1];
      i--;
    }

  out[i] = *a;
  return true;
}

static bool calalert_each(FAR const struct calrepeat_occ_s *occ,
                          FAR void *arg)
{
  FAR struct calalert_walk_s *w = arg;
  struct calalert_s a;

  memset(&a, 0, sizeof(a));
  a.event = occ->id;
  a.date  = occ->date;
  a.start = occ->start;
  a.at    = occ->start + w->ev->reminder;
  a.flags = CALALERT_USED | (occ->all_day ? CALALERT_ALL_DAY : 0);
  if (a.at <= w->now)
    {
      return true;                /* Gone off, or going off now */
    }

  /* The occurrences come in order: once one is later than a full list's
   * latest, so are all after it
   */

  return calalert_insert(w->out, w->max, &w->n, &a);
}

static bool calalert_same(FAR const struct calalert_s *a,
                          FAR const struct calalert_s *b)
{
  return a->event == b->event && a->date == b->date && a->at == b->at &&
         (a->flags & CALALERT_SAME) == (b->flags & CALALERT_SAME);
}

static void calalert_put32(FAR uint8_t *p, uint32_t v)
{
  p[0] = v;
  p[1] = v >> 8;
  p[2] = v >> 16;
  p[3] = v >> 24;
}

static void calalert_put64(FAR uint8_t *p, uint64_t v)
{
  calalert_put32(p, (uint32_t)v);
  calalert_put32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t calalert_get32(FAR const uint8_t *p)
{
  return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
         (uint32_t)p[3] << 24;
}

static uint64_t calalert_get64(FAR const uint8_t *p)
{
  return calalert_get32(p) | (uint64_t)calalert_get32(p + 4) << 32;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

size_t calalert_next(FAR const pnut_calendar_event_t *events, uint32_t n,
                     FAR const struct pnut_tz_s *phone, int64_t now,
                     FAR struct calalert_s *out, size_t max)
{
  struct calalert_walk_s w;
  int64_t from;
  uint32_t i;

  memset(&w, 0, sizeof(w));
  w.now = now;
  w.out = out;
  w.max = max;
  for (i = 0; i < n; i++)
    {
      if (!events[i].has_reminder)
        {
          continue;
        }

      /* Those that start after now less the reminder go off after now */

      w.ev = &events[i];
      from = now - events[i].reminder + 1;
      calrepeat_each(&events[i], phone, from, from + CALALERT_HORIZON,
                     calalert_each, &w);
    }

  return w.n;
}

size_t calalert_want(FAR const struct calalert_plan_s *old,
                     FAR const pnut_calendar_event_t *events, uint32_t n,
                     FAR const struct pnut_tz_s *phone, int64_t now,
                     FAR struct calalert_s *out)
{
  struct calalert_s next[CALALERT_SLOTS];
  struct calrepeat_occ_s occ;
  FAR const struct calalert_s *a;
  struct calalert_s snoozed;
  size_t nout = 0;
  size_t nnext;
  size_t i;
  size_t j;
  uint32_t k;

  /* The snoozed, while their occurrence is there */

  for (i = 0; old != NULL && i < CALALERT_SLOTS; i++)
    {
      a = &old->slots[i];
      if ((a->flags & (CALALERT_USED | CALALERT_SNOOZED)) !=
          (CALALERT_USED | CALALERT_SNOOZED) || a->at <= now)
        {
          continue;
        }

      for (k = 0; k < n && events[k].id != a->event; k++)
        {
        }

      if (k < n && calrepeat_on(&events[k], phone, a->date, &occ))
        {
          snoozed = *a;
          snoozed.flags &= ~CALALERT_PENDING;
          calalert_insert(out, CALALERT_SLOTS, &nout, &snoozed);
        }
    }

  /* Then the next, an occurrence snoozed not twice */

  nnext = calalert_next(events, n, phone, now, next,
                        CALALERT_SLOTS - nout);
  for (i = 0; i < nnext; i++)
    {
      for (j = 0; j < nout; j++)
        {
          if ((out[j].flags & CALALERT_SNOOZED) != 0 &&
              out[j].event == next[i].event && out[j].date == next[i].date)
            {
              break;
            }
        }

      if (j == nout)
        {
          calalert_insert(out, CALALERT_SLOTS, &nout, &next[i]);
        }
    }

  return nout;
}

void calalert_assign(FAR const struct calalert_plan_s *old,
                     FAR const struct calalert_s *want, size_t nwant,
                     int64_t now, FAR struct calalert_plan_s *plan,
                     FAR uint8_t *ops)
{
  FAR const struct calalert_s *o;
  FAR const struct calalert_s *s;
  bool placed[CALALERT_SLOTS];
  bool taken[CALALERT_SLOTS];
  bool look;
  int best;
  size_t i;
  int j;

  memset(plan, 0, sizeof(*plan));
  memset(placed, 0, sizeof(placed));
  memset(taken, 0, sizeof(taken));
  memset(ops, CALALERT_KEEP, CALALERT_SLOTS);

  /* Those Time has already stay in their slots */

  for (i = 0; i < nwant; i++)
    {
      for (j = 0; j < CALALERT_SLOTS; j++)
        {
          o = &old->slots[j];
          if (!taken[j] && (o->flags & CALALERT_USED) != 0 &&
              calalert_same(o, &want[i]))
            {
              plan->slots[j] = want[i];
              taken[j]  = true;
              placed[i] = true;
              if ((o->flags & CALALERT_PENDING) != 0)
                {
                  ops[j] = CALALERT_SET;
                }

              break;
            }
        }
    }

  /* The others, the earliest first: a free slot, then one no longer
   * wanted, then the one that went off earliest, a day ago or more, then
   * the slot of a later one
   */

  for (i = 0; i < nwant; i++)
    {
      if (placed[i])
        {
          continue;
        }

      best = -1;
      for (j = 0; j < CALALERT_SLOTS && best < 0; j++)
        {
          if (!taken[j] && (old->slots[j].flags & CALALERT_USED) == 0)
            {
              best = j;
            }
        }

      for (j = 0; j < CALALERT_SLOTS && best < 0; j++)
        {
          if (!taken[j] && old->slots[j].at > now)
            {
              best = j;
            }
        }

      /* One that went off a day ago or more: a newer one's notification
       * may still be opened, and names its slot
       */

      look = best < 0;
      for (j = 0; j < CALALERT_SLOTS && look; j++)
        {
          if (!taken[j] && old->slots[j].at <= now - CALALERT_KEPT &&
              (best < 0 || old->slots[j].at < old->slots[best].at))
            {
              best = j;
            }
        }

      /* None: the one still to come that goes off last gives way, as it
       * is past those the plan holds now, and waits for a later plan; not
       * one snoozed, which no other place holds
       */

      look = best < 0;
      for (j = 0; j < CALALERT_SLOTS && look; j++)
        {
          s = &plan->slots[j];
          if (taken[j] && (s->flags & CALALERT_SNOOZED) == 0 &&
              s->at > want[i].at &&
              (best < 0 || s->at > plan->slots[best].at))
            {
              best = j;
            }
        }

      /* The soonest, with none to give way (the others went off within a
       * day, or are snoozed): the one that went off earliest gives way all
       * the same, that Time has the soonest
       */

      look = best < 0 && i == 0;
      for (j = 0; j < CALALERT_SLOTS && look; j++)
        {
          if (!taken[j] &&
              (best < 0 || old->slots[j].at < old->slots[best].at))
            {
              best = j;
            }
        }

      if (best < 0)
        {
          break;                  /* The rest are later still: they wait */
        }

      plan->slots[best] = want[i];
      taken[best] = true;
      ops[best] = CALALERT_SET;
    }

  /* What is left: those still to go off removed; those that went off
   * kept, for their notification
   */

  for (j = 0; j < CALALERT_SLOTS; j++)
    {
      o = &old->slots[j];
      if (taken[j] || (o->flags & CALALERT_USED) == 0)
        {
          continue;
        }

      if (o->at > now)
        {
          ops[j] = CALALERT_CANCEL;
        }
      else
        {
          plan->slots[j] = *o;
        }
    }
}

int calalert_snooze(FAR struct calalert_plan_s *plan,
                    FAR const struct calalert_s *a, int64_t at,
                    int64_t now)
{
  FAR struct calalert_s *s;
  bool earliest;
  int best = -1;
  int j;

  /* Its own slot; a free one; the one that went off earliest */

  for (j = 0; j < CALALERT_SLOTS && best < 0; j++)
    {
      s = &plan->slots[j];
      if ((s->flags & CALALERT_USED) != 0 && s->event == a->event &&
          s->date == a->date)
        {
          best = j;
        }
    }

  for (j = 0; j < CALALERT_SLOTS && best < 0; j++)
    {
      if ((plan->slots[j].flags & CALALERT_USED) == 0)
        {
          best = j;
        }
    }

  earliest = best < 0;
  for (j = 0; j < CALALERT_SLOTS && earliest; j++)
    {
      if (plan->slots[j].at <= now &&
          (best < 0 || plan->slots[j].at < plan->slots[best].at))
        {
          best = j;
        }
    }

  /* All 32 still to go off: the one that goes off last gives way, as it
   * is past the next 32 now; the next run plans it again
   */

  if (best < 0)
    {
      best = 0;
      for (j = 1; j < CALALERT_SLOTS; j++)
        {
          if (plan->slots[j].at > plan->slots[best].at)
            {
              best = j;
            }
        }

      if (plan->slots[best].at <= at)
        {
          return -ENOSPC;
        }
    }

  /* Pending: Time has it not yet, the next sync sets it */

  s = &plan->slots[best];
  s->event = a->event;
  s->date  = a->date;
  s->start = a->start;
  s->at    = at;
  s->flags = (a->flags & CALALERT_ALL_DAY) | CALALERT_USED |
             CALALERT_SNOOZED | CALALERT_PENDING;
  return 0;
}

void calalert_touch(FAR struct calalert_plan_s *plan, uint64_t event)
{
  int j;

  for (j = 0; j < CALALERT_SLOTS; j++)
    {
      if ((plan->slots[j].flags & CALALERT_USED) != 0 &&
          (event == 0 || plan->slots[j].event == event))
        {
          plan->slots[j].flags |= CALALERT_PENDING;
        }
    }
}

FAR const struct calalert_s *
calalert_find(FAR const struct calalert_plan_s *plan, uint32_t alarm,
              int64_t now)
{
  FAR const struct calalert_s *latest = NULL;
  FAR const struct calalert_s *s;
  int j;

  if (alarm >= 1 && alarm <= CALALERT_SLOTS)
    {
      s = &plan->slots[alarm - 1];
      if ((s->flags & CALALERT_USED) != 0 && s->at <= now)
        {
          return s;
        }
    }

  for (j = 0; j < CALALERT_SLOTS; j++)
    {
      s = &plan->slots[j];
      if ((s->flags & CALALERT_USED) != 0 && s->at <= now &&
          (latest == NULL || s->at > latest->at))
        {
          latest = s;
        }
    }

  return latest;
}

void calalert_alarm(FAR const struct calalert_s *a, uint32_t slot,
                    FAR const char *title,
                    FAR const struct pnut_tz_s *phone,
                    FAR pnut_alarm_t *out)
{
  struct tm tm;
  size_t len;

  memset(out, 0, sizeof(*out));
  out->id   = slot + 1;
  out->on   = true;
  out->kind = PNUT_ALARM_KIND_NOTIFY;
  strlcpy(out->channel, "reminders", sizeof(out->channel));

  /* The title, cut on a character's start */

  len = strlen(title);
  if (len >= sizeof(out->label))
    {
      len = sizeof(out->label) - 1;
      while (len > 0 && ((uint8_t)title[len] & 0xc0) == 0x80)
        {
          len--;
        }
    }

  memcpy(out->label, title, len);
  out->label[len] = '\0';

  if ((a->flags & (CALALERT_ALL_DAY | CALALERT_SNOOZED)) ==
      CALALERT_ALL_DAY)
    {
      pnut_tz_local(phone, (time_t)a->at, &tm, NULL);
      out->date   = (uint32_t)(tm.tm_year + 1900) * 10000 +
                    (uint32_t)(tm.tm_mon + 1) * 100 + (uint32_t)tm.tm_mday;
      out->minute = (uint32_t)(tm.tm_hour * 60 + tm.tm_min);
    }
  else
    {
      out->at = a->at;
    }
}

int calalert_load(FAR const char *path, FAR struct calalert_plan_s *plan)
{
  uint8_t buf[CALALERT_FILE + 1];
  FAR const uint8_t *p;
  FAR struct calalert_s *s;
  ssize_t got;
  size_t len = 0;
  int fd;
  int j;

  memset(plan, 0, sizeof(*plan));
  journal_recover(path);
  fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    {
      return errno == ENOENT ? -ENOENT : -errno;
    }

  while (len < sizeof(buf))
    {
      got = read(fd, buf + len, sizeof(buf) - len);
      if (got < 0 && errno == EINTR)
        {
          continue;
        }

      if (got <= 0)
        {
          break;
        }

      len += got;
    }

  close(fd);
  if (len != CALALERT_FILE || calalert_get32(buf) != CALALERT_MAGIC ||
      buf[4] != CALALERT_VERSION || buf[5] != CALALERT_SLOTS)
    {
      return -ENOENT;
    }

  plan->unsynced = buf[6] != 0;
  for (j = 0; j < CALALERT_SLOTS; j++)
    {
      p = buf + 8 + j * CALALERT_RECORD;
      s = &plan->slots[j];
      s->flags = p[28] & CALALERT_FLAGS;
      if ((s->flags & CALALERT_USED) == 0)
        {
          s->flags = 0;
          continue;
        }

      s->event = calalert_get64(p);
      s->at    = (int64_t)calalert_get64(p + 8);
      s->start = (int64_t)calalert_get64(p + 16);
      s->date  = calalert_get32(p + 24);
    }

  return 0;
}

int calalert_save(FAR const char *path,
                  FAR const struct calalert_plan_s *plan)
{
  uint8_t buf[CALALERT_FILE];
  FAR const struct calalert_s *s;
  FAR uint8_t *p;
  int j;

  memset(buf, 0, sizeof(buf));
  calalert_put32(buf, CALALERT_MAGIC);
  buf[4] = CALALERT_VERSION;
  buf[5] = CALALERT_SLOTS;
  buf[6] = plan->unsynced;
  for (j = 0; j < CALALERT_SLOTS; j++)
    {
      s = &plan->slots[j];
      if ((s->flags & CALALERT_USED) == 0)
        {
          continue;
        }

      p = buf + 8 + j * CALALERT_RECORD;
      calalert_put64(p, s->event);
      calalert_put64(p + 8, (uint64_t)s->at);
      calalert_put64(p + 16, (uint64_t)s->start);
      calalert_put32(p + 24, s->date);
      p[28] = s->flags & CALALERT_FLAGS;
    }

  return journal_save(path, buf, sizeof(buf));
}
