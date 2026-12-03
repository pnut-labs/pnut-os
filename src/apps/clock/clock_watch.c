/****************************************************************************
 * pnut-os/src/apps/clock/clock_watch.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Clock's stopwatch (clock.md, Clock 4; CL5 as the note has it): a List,
 * the total first, then each lap, the newest first.  Rule 06: while it
 * runs, the total shows minutes, its row updated once a minute while the
 * view is on top; Lap and Stop show the exact time, to 0.1 s.  The left
 * softkey is always Options, so Start, Lap and Resume are the middle
 * action, Stop and Reset options.  Up to 20 laps, unnamed.
 *
 * It is kept in its file in the app's data, written at Start, Lap, Stop
 * and Reset beside the old and renamed over it, so that it runs on when
 * Clock is left (Back drops the resume token) and after a restart: what
 * ran before, and since when this run started, in wall-clock time.  A
 * step of the clock while it runs moves its total with it.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/timer.h>

#include "clockapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CLOCK_TIMEOUT    5000

/* The file: its mark and version, whether it runs, the laps, then this
 * run's start, what ran before, and each lap's total, little-endian.  A
 * path of the app's data at most WATCH_PATH_MAX - 5 long.
 */

#define WATCH_MAGIC      "pstw"
#define WATCH_VERSION    1
#define WATCH_HEADER     24
#define WATCH_FILE_MAX   (WATCH_HEADER + 8 * CLOCKAPP_LAPS)
#define WATCH_PATH_MAX   96

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A number in the app's files, little-endian (the timers' too) */

void clockapp_put64(FAR uint8_t *p, int64_t v)
{
  int i;

  for (i = 0; i < 8; i++)
    {
      p[i] = (uint8_t)((uint64_t)v >> (8 * i));
    }
}

int64_t clockapp_get64(FAR const uint8_t *p)
{
  uint64_t v = 0;
  int i;

  for (i = 0; i < 8; i++)
    {
      v |= (uint64_t)p[i] << (8 * i);
    }

  return (int64_t)v;
}

/* The folders of a path made, as far as its last part */

static int watch_mkdirs(FAR const char *path)
{
  char dir[WATCH_PATH_MAX];
  FAR char *p;

  if (strlcpy(dir, path, sizeof(dir)) >= sizeof(dir))
    {
      return -ENAMETOOLONG;
    }

  for (p = dir + 1; *p != '\0'; p++)
    {
      if (*p != '/')
        {
          continue;
        }

      *p = '\0';
      if (mkdir(dir, 0700) < 0 && errno != EEXIST)
        {
          return -errno;
        }

      *p = '/';
    }

  return OK;
}

/* A file of the app's data read whole, or a negated errno */

ssize_t clockapp_file_read(FAR const char *path, FAR uint8_t *buf,
                           size_t size)
{
  ssize_t got;
  int fd;

  fd = open(path, O_RDONLY);
  if (fd < 0)
    {
      return -errno;
    }

  got = read(fd, buf, size);
  if (got < 0)
    {
      got = -errno;
    }

  close(fd);
  return got;
}

/* The minute's timer: the total's row updated as each minute comes */

static void watch_tick_due(FAR struct pnut_loop_s *loop,
                           FAR struct pnut_timer_s *timer, FAR void *arg);

static void watch_tick_stop(FAR struct clockapp_s *d)
{
  if (d->tick != NULL)
    {
      pnut_timer_cancel(d->module.loop, d->tick);
      d->tick = NULL;
    }
}

static void watch_tick_arm(FAR struct clockapp_s *d)
{
  int64_t total;
  uint32_t wait;

  watch_tick_stop(d);
  if (!d->watch.running || d->screen != CLOCKAPP_WATCH_SCR || d->hidden)
    {
      return;
    }

  /* Just past the minute, so that a timer a little early still finds it
   * come
   */

  total = clockapp_watch_total(&d->watch, clockapp_now_ms(d));
  wait  = (uint32_t)(60000 - total % 60000) + 50;
  if (pnut_timer_start(d->module.loop, wait, 0, watch_tick_due, d,
                       &d->tick) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "no minute's timer");
    }
}

/* The total's row: minutes while it runs, the exact time otherwise */

static void watch_total_row(FAR struct clockapp_s *d,
                            FAR pnut_ui_row_t *row, int64_t now)
{
  FAR const struct clockapp_watch_s *w = &d->watch;
  int64_t total = clockapp_watch_total(w, now);
  char at[16];

  memset(row, 0, sizeof(*row));
  row->id = CLOCKAPP_ROW_TOTAL;
  if (w->running)
    {
      clockapp_minutes(total, row->title, sizeof(row->title));
      clockapp_at_seconds(d, w->start / 1000, at, sizeof(at));
      snprintf(row->detail, sizeof(row->detail), _("Running since %s"),
               at);
      return;
    }

  clockapp_exact(total, row->title, sizeof(row->title));
  strlcpy(row->detail, total == 0 && w->nlaps == 0 ?
          _("Exact to 0.1 s on Lap and Stop") : _("Stopped"),
          sizeof(row->detail));
}

/* The row at index i: the total, then the laps, the newest first */

static void watch_row(FAR struct clockapp_s *d, FAR pnut_ui_row_t *row,
                      uint32_t i, int64_t now)
{
  FAR const struct clockapp_watch_s *w = &d->watch;
  unsigned int n;
  int64_t lap;

  if (i == 0)
    {
      watch_total_row(d, row, now);
      return;
    }

  n   = w->nlaps - (i - 1);
  lap = w->laps[n - 1] - (n >= 2 ? w->laps[n - 2] : 0);
  memset(row, 0, sizeof(*row));
  row->id = CLOCKAPP_ROW_LAP + n;
  snprintf(row->title, sizeof(row->title), _("Lap %u"), n);
  row->which_value = PNUT_UI_ROW_TEXT_TAG;
  clockapp_exact(lap, row->value.text, sizeof(row->value.text));
}

static void watch_tick_due(FAR struct pnut_loop_s *loop,
                           FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct clockapp_s *d = arg;
  FAR pnut_ui_update_request_t *up = &d->update;

  d->tick = NULL;
  if (!d->watch.running || d->screen != CLOCKAPP_WATCH_SCR || d->hidden)
    {
      return;
    }

  memset(up, 0, sizeof(*up));
  up->screen = CLOCKAPP_WATCH_SCR;
  up->which_change = PNUT_UI_UPDATE_REQUEST_ROW_TAG;
  watch_total_row(d, &up->change.row, clockapp_now_ms(d));
  if (pnut_ui_update(&d->ui, up, CLOCK_TIMEOUT, clockapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "minute not shown");
    }

  watch_tick_arm(d);
}

/* What the owner did to it: kept in its file, and shown */

static void watch_changed(FAR struct clockapp_s *d)
{
  int ret = clockapp_watch_save(d);

  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "stopwatch not kept: %d",
               ret);
    }

  clockapp_show_watch(d);
}

static void watch_start(FAR struct clockapp_s *d, int64_t now)
{
  d->watch.running = true;
  d->watch.start   = now;
  watch_changed(d);
}

static void watch_lap(FAR struct clockapp_s *d, int64_t now)
{
  FAR struct clockapp_watch_s *w = &d->watch;

  if (w->nlaps >= CLOCKAPP_LAPS)
    {
      return;
    }

  w->laps[w->nlaps++] = clockapp_watch_total(w, now);
  watch_changed(d);
}

static void watch_stop(FAR struct clockapp_s *d, int64_t now)
{
  FAR struct clockapp_watch_s *w = &d->watch;

  w->base    = clockapp_watch_total(w, now);
  w->running = false;
  w->start   = 0;
  watch_changed(d);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int64_t clockapp_watch_total(FAR const struct clockapp_watch_s *w,
                             int64_t now)
{
  int64_t total = w->base;

  if (w->running && now > w->start)
    {
      total += now - w->start;
    }

  return total;
}

int clockapp_watch_load(FAR struct clockapp_s *d)
{
  FAR struct clockapp_watch_s *w = &d->watch;
  char temp[WATCH_PATH_MAX];
  uint8_t buf[WATCH_FILE_MAX];
  ssize_t got;
  int i;

  memset(w, 0, sizeof(*w));
  got = clockapp_file_read(d->watch_path, buf, sizeof(buf));
  if (got == -ENOENT)
    {
      /* NuttX removes the old file before renaming the new over it: a
       * restart between the two leaves only the new
       */

      snprintf(temp, sizeof(temp), "%s.new", d->watch_path);
      got = clockapp_file_read(temp, buf, sizeof(buf));
    }

  if (got < 0)
    {
      return got == -ENOENT ? OK : (int)got;
    }

  if (got < WATCH_HEADER || memcmp(buf, WATCH_MAGIC, 4) != 0 ||
      buf[4] != WATCH_VERSION || buf[6] > CLOCKAPP_LAPS ||
      got < WATCH_HEADER + 8 * buf[6])
    {
      return -EINVAL;
    }

  w->running = buf[5] != 0;
  w->nlaps   = buf[6];
  w->start   = clockapp_get64(buf + 8);
  w->base    = clockapp_get64(buf + 16);
  for (i = 0; i < w->nlaps; i++)
    {
      w->laps[i] = clockapp_get64(buf + WATCH_HEADER + 8 * i);
    }

  if (w->base < 0 || (w->running && w->start <= 0))
    {
      memset(w, 0, sizeof(*w));
      return -EINVAL;
    }

  return OK;
}

/* A file of the app's data written whole: beside the old, renamed over
 * it, its folders made first
 */

int clockapp_file_write(FAR const char *path, FAR const uint8_t *buf,
                        size_t len)
{
  char temp[WATCH_PATH_MAX];
  ssize_t put;
  int ret;
  int fd;

  if (snprintf(temp, sizeof(temp), "%s.new", path) >= (int)sizeof(temp))
    {
      return -ENAMETOOLONG;
    }

  ret = watch_mkdirs(path);
  if (ret < 0)
    {
      return ret;
    }

  fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0)
    {
      return -errno;
    }

  put = write(fd, buf, len);
  ret = put == (ssize_t)len ? OK : put < 0 ? -errno : -EIO;
  if (close(fd) < 0 && ret == OK)
    {
      ret = -errno;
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

int clockapp_watch_save(FAR struct clockapp_s *d)
{
  FAR const struct clockapp_watch_s *w = &d->watch;
  uint8_t buf[WATCH_FILE_MAX];
  size_t len = WATCH_HEADER + 8 * w->nlaps;
  int i;

  memset(buf, 0, sizeof(buf));
  memcpy(buf, WATCH_MAGIC, 4);
  buf[4] = WATCH_VERSION;
  buf[5] = w->running ? 1 : 0;
  buf[6] = w->nlaps;
  clockapp_put64(buf + 8, w->start);
  clockapp_put64(buf + 16, w->base);
  for (i = 0; i < w->nlaps; i++)
    {
      clockapp_put64(buf + WATCH_HEADER + 8 * i, w->laps[i]);
    }

  return clockapp_file_write(d->watch_path, buf, len);
}

void clockapp_build_watch(FAR struct clockapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR const struct clockapp_watch_s *w = &d->watch;
  FAR pnut_ui_option_t *o;
  int64_t now = clockapp_now_ms(d);
  uint32_t i;

  memset(in, 0, sizeof(*in));
  in->screen = CLOCKAPP_WATCH_SCR;
  strlcpy(in->title, _("Stopwatch"), sizeof(in->title));

  /* Start, Lap or Resume in the middle; Stop or Reset in Options, their
   * letters none that steers (W A S D Q E) nor V, the view menu's
   */

  if (w->running)
    {
      strlcpy(in->middle, _("Lap"), sizeof(in->middle));
      in->middle_off = w->nlaps >= CLOCKAPP_LAPS;
      o = &in->options[in->options_count++];
      o->id = CLOCKAPP_OPT_STOP;
      strlcpy(o->label, _("Stop"), sizeof(o->label));
      strlcpy(o->letter, "p", sizeof(o->letter));
    }
  else if (w->base == 0 && w->nlaps == 0)
    {
      strlcpy(in->middle, _("Start"), sizeof(in->middle));
    }
  else
    {
      strlcpy(in->middle, _("Resume"), sizeof(in->middle));
      o = &in->options[in->options_count++];
      o->id = CLOCKAPP_OPT_RESET;
      strlcpy(o->label, _("Reset"), sizeof(o->label));
      strlcpy(o->letter, "r", sizeof(o->letter));
    }

  clockapp_views(in, CLOCKAPP_WATCH_SCR);
  in->which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  in->content.list.count = 1 + w->nlaps;
  for (i = 0; i <= w->nlaps && i < CLOCKAPP_ROWS; i++)
    {
      watch_row(d, &in->content.list.rows[i], i, now);
    }

  in->content.list.rows_count = i;
}

/* The Stopwatch view shown, its minute's timer armed while it runs; its
 * place given as the view changes
 */

void clockapp_show_watch(FAR struct clockapp_s *d)
{
  bool moved = d->view != CLOCKAPP_WATCH_SCR ||
               d->screen != CLOCKAPP_WATCH_SCR;

  d->view = CLOCKAPP_WATCH_SCR;
  clockapp_build_watch(d);
  clockapp_send(d);
  if (moved)
    {
      clockapp_place(d);
    }

  watch_tick_arm(d);
}

void clockapp_watch_input(FAR struct clockapp_s *d,
                          FAR const pnut_ui_input_t *in)
{
  FAR const struct clockapp_watch_s *w = &d->watch;
  int64_t now = clockapp_now_ms(d);

  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_ROW_OPENED:
        if (w->running)
          {
            watch_lap(d, now);
          }
        else
          {
            watch_start(d, now);
          }

        break;

      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
        if (in->option == CLOCKAPP_OPT_STOP && w->running)
          {
            watch_stop(d, now);
          }
        else if (in->option == CLOCKAPP_OPT_RESET && !w->running)
          {
            memset(&d->watch, 0, sizeof(d->watch));
            watch_changed(d);
          }

        break;

      default:
        break;
    }
}

/* A page of its rows asked: the laps past the first page */

void clockapp_watch_rows(FAR struct clockapp_s *d, uint32_t first)
{
  FAR pnut_ui_rows_request_t *in = &d->rows;
  int64_t now = clockapp_now_ms(d);
  uint32_t i;

  memset(in, 0, sizeof(*in));
  in->screen = CLOCKAPP_WATCH_SCR;
  in->first = first;
  for (i = first; i <= d->watch.nlaps && in->rows_count < CLOCKAPP_ROWS;
       i++)
    {
      watch_row(d, &in->rows[in->rows_count++], i, now);
    }

  if (pnut_ui_rows(&d->ui, in, CLOCK_TIMEOUT, clockapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "rows not sent");
    }
}

/* Behind, or the app ending: no minute's timer */

void clockapp_watch_idle(FAR struct clockapp_s *d)
{
  watch_tick_stop(d);
}
