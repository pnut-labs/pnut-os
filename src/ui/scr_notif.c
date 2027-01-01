/****************************************************************************
 * pnut-os/src/ui/scr_notif.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The notification centre and the history (RFC 0020, Cat-Notifications).
 * The centre: a heading per app ("Messages · 3"), the app of the newest
 * first, its notifications under it, newest first; a row's lead (its
 * initials, or the app's icon), title, text (a private one's public text
 * after a lock) and time (none before the clock was set).  Open starts
 * the app, or brings it back, with the notification's action; the centre
 * stays as it is until the app's screen is on top, then the notification
 * is dismissed and the centre goes.  If the app cannot be opened, at the
 * call or later, the notification stays and a line in the centre says so,
 * until Open is tried again, the centre is left, or that notification is
 * gone; if the owner stopped it, on the UI's Busy (R37), with Home or by
 * opening another app (R55), the notification simply stays and nothing is
 * logged.  X dismisses one; Options: its second action, Clear all,
 * History.  The history: the dismissed ones of the last days, newest
 * first, read only; Options: Clear history, once confirmed.  Both read
 * Notifications' pages afresh whenever its topic moves, the focus kept on
 * the same notification while it is there.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pnut/log.h>

#include "apptpl.h"
#include "blocks.h"
#include "describe.h"
#include "host.h"
#include "icons.h"
#include "keymap.h"
#include "list.h"
#include "manifest.h"
#include "notif.h"
#include "text.h"
#include "theme.h"
#include "ui.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Rows at most: the centre as many as Notifications keeps posted; the
 * history as many as it keeps, read so many at a time, more once the focus
 * comes so near the end
 */

#define NOTIF_SCR_ROWS     64
#define NOTIF_SCR_HISTORY  200
#define NOTIF_SCR_CHUNK    20
#define NOTIF_SCR_AHEAD    6
#define NOTIF_SCR_PAGE     4      /* Lines a page of List or History */

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* What a row stands for: its notification, its second action's label */

struct notif_row_s
{
  uint32_t id;
  char extra[sizeof(((FAR pnut_notification_line_t *)0)->extra)];
};

struct notif_scr_s
{
  struct list_s list;
  FAR lv_obj_t *keys;             /* The softkeys: Open only over a row */
  bool history;                   /* The history: read only */
  bool reading;                   /* Pages asked for, one at a time */
  bool again;                     /* The topic moved meanwhile */
  bool more;                      /* The reading adds older rows */
  uint32_t next;                  /* The history's next page, or 0 */

  /* The lines read so far, while reading: want of them, a page more room */

  FAR pnut_notification_line_t *lines;
  uint16_t want;
  uint16_t nread;
  uint16_t count;                 /* Rows */
  struct notif_row_s rows[NOTIF_SCR_HISTORY];
  bool opt_extra;                 /* Options' first: the second action */
  char opt_label[UI_TEXT_MAX];
  char failed[UI_TEXT_MAX];       /* "Couldn't open <app>", or empty */
  uint32_t failed_id;             /* ... its notification */
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR struct notif_s *notif_scr_of(
  FAR struct pnut_notifications_client_s *client)
{
  return (FAR struct notif_s *)((FAR char *)client -
                                offsetof(struct notif_s, client));
}

/* The row focused, or NULL */

static FAR struct notif_row_s *notif_scr_focused(FAR struct screen_s *s)
{
  FAR struct notif_scr_s *st = s->state;
  uint16_t id = st->list.focus != NULL ? block_id(st->list.focus) : 0;

  return id >= 1 && id <= st->count ? &st->rows[id - 1] : NULL;
}

/* When it was posted: its clock today, its weekday or its day before; none
 * when the clock was not set then, nor is now
 */

static void notif_scr_when(FAR struct screen_s *s, int64_t at,
                           FAR char *buf, size_t size)
{
  struct tm now;
  struct tm tm;

  buf[0] = '\0';
  if (!s->ui->status.has_time || at < NOTIF_TIME_KNOWN)
    {
      return;
    }

  ui_local(s->ui, &now);
  status_local(&s->ui->status, (time_t)at, &tm);
  describe_when(&now, &tm, buf, size);
}

/* A row: its lead, title, text and time, as the app gave them */

static void notif_scr_row(FAR struct screen_s *s,
                          FAR const pnut_notification_line_t *l)
{
  FAR struct notif_scr_s *st = s->state;
  FAR struct notif_row_s *r = &st->rows[st->count];
  FAR lv_obj_t *row;
  char lead[UI_TEXT_MAX];
  char title[UI_TEXT_MAX];
  char text[UI_TEXT_MAX];
  char detail[UI_TEXT_MAX + 8];
  char when[32];
  bool initials = l->lead[0] != '\0';

  if (st->count >= NOTIF_SCR_HISTORY)
    {
      return;
    }

  if (initials)
    {
      app_text(l->lead, lead, sizeof(lead));
    }
  else
    {
      strlcpy(lead, notif_icon(&s->ui->notif, l->app), sizeof(lead));
    }

  app_text(l->title, title, sizeof(title));
  app_text(l->text, text, sizeof(text));
  if (l->private)
    {
      snprintf(detail, sizeof(detail), "%s %s", UI_ICON_LOCK,
               text[0] != '\0' ? text : UI_T_NOTIF_PRIVATE);
    }
  else
    {
      strlcpy(detail, text, sizeof(detail));
    }

  notif_scr_when(s, l->time, when, sizeof(when));

  r->id = l->id;
  strlcpy(r->extra, l->extra, sizeof(r->extra));
  st->count++;

  row = block_app_row(st->list.box, st->count);
  block_app_row_set(row, lead, initials, title, detail, when, false,
                    BLOCK_TRAILER_NONE);
  if (l->private)
    {
      /* The lock, a glyph of the icons, in the detail's line */

      lv_obj_set_style_text_font(lv_obj_get_child(lv_obj_get_child(row, 1),
                                                   1),
                                 &g_ui_text_marks, 0);
    }
}

/* An app's heading: its name, and how many it has */

static void notif_scr_heading(FAR struct screen_s *s, FAR const char *app,
                              unsigned int count)
{
  FAR struct notif_scr_s *st = s->state;
  char text[UI_TEXT_MAX];
  char number[12];

  notif_app_name(&s->ui->notif, app, text, sizeof(text));
  snprintf(number, sizeof(number), "%u", count);
  strlcat(text, UI_DOT, sizeof(text));
  strlcat(text, number, sizeof(text));
  block_heading(st->list.box, text);
}

/* The rows made afresh from the lines read; the focus kept on the same
 * notification, else on the row where it was
 */

static void notif_scr_fill(FAR struct screen_s *s)
{
  FAR struct notif_scr_s *st = s->state;
  FAR const pnut_notification_line_t *l = st->lines;
  FAR struct notif_row_s *was = notif_scr_focused(s);
  FAR lv_obj_t *label;
  FAR lv_obj_t *row = NULL;
  uint32_t focus = was != NULL ? was->id : 0;
  uint16_t index = was != NULL ? (uint16_t)(was - st->rows) : 0;
  unsigned int count;
  uint16_t i;
  uint16_t j;
  bool seen;

  lv_obj_clean(st->list.box);
  st->list.focus = NULL;
  st->count = 0;
  s->focus = 0;

  if (!st->history && st->nread == 0)
    {
      lv_obj_add_flag(block_softkey(st->keys, 1), LV_OBJ_FLAG_HIDDEN);
    }
  else if (!st->history)
    {
      lv_obj_remove_flag(block_softkey(st->keys, 1), LV_OBJ_FLAG_HIDDEN);
    }

  /* An app that could not be opened, first; or none at all */

  if (st->failed[0] != '\0' || st->nread == 0)
    {
      label = lv_label_create(st->list.box);
      theme_label(label, &g_ui_text);
      lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
      lv_obj_set_width(label, lv_pct(100));
      lv_obj_set_style_pad_hor(label, 8, 0);
      lv_obj_set_style_pad_ver(label, 8, 0);
      lv_label_set_text(label, st->failed[0] != '\0' ? st->failed :
                                                       UI_T_NOTIF_NONE);
    }

  if (st->nread == 0)
    {
      return;
    }

  /* The history in its order; the centre an app at a time, the app of
   * the newest first
   */

  for (i = 0; i < st->nread; i++)
    {
      if (st->history)
        {
          notif_scr_row(s, &l[i]);
          continue;
        }

      for (seen = false, j = 0; j < i && !seen; j++)
        {
          seen = strcmp(l[j].app, l[i].app) == 0;
        }

      if (seen)
        {
          continue;
        }

      for (count = 0, j = i; j < st->nread; j++)
        {
          count += strcmp(l[j].app, l[i].app) == 0 ? 1 : 0;
        }

      notif_scr_heading(s, l[i].app, count);
      for (j = i; j < st->nread; j++)
        {
          if (strcmp(l[j].app, l[i].app) == 0)
            {
              notif_scr_row(s, &l[j]);
            }
        }
    }

  for (i = 0; i < st->count && focus != 0; i++)
    {
      if (st->rows[i].id == focus)
        {
          index = i;
          break;
        }
    }

  index = index < st->count ? index : st->count - 1;
  row = list_find(&st->list, index + 1);
  list_focus(&st->list, row);
  s->focus = row != NULL ? index + 1 : 0;
}

static void notif_scr_read(FAR struct screen_s *s);
static void notif_scr_page(FAR struct screen_s *s, uint32_t after);
static void notif_scr_more(FAR struct screen_s *s);

/* Older rows of the history added, the focus where it is */

static void notif_scr_add(FAR struct screen_s *s)
{
  FAR struct notif_scr_s *st = s->state;
  uint16_t i;

  for (i = 0; i < st->nread; i++)
    {
      notif_scr_row(s, &st->lines[i]);
    }
}

/* The lines' room: want of them and a page, from the heap */

static bool notif_scr_room(FAR struct screen_s *s, uint16_t want)
{
  FAR struct notif_scr_s *st = s->state;

  free(st->lines);
  st->want  = want;
  st->nread = 0;
  st->lines = malloc(sizeof(*st->lines) * (want + NOTIF_SCR_PAGE));
  if (st->lines == NULL)
    {
      pnut_log(&s->ui->module, PNUT_LOG_WARNING,
               "No memory to read the notifications");
      return false;
    }

  return true;
}

/* A row of this notification is shown already */

static bool notif_scr_shown(FAR struct notif_scr_s *st, uint32_t id)
{
  uint16_t i;

  for (i = 0; i < st->count; i++)
    {
      if (st->rows[i].id == id)
        {
          return true;
        }
    }

  return false;
}

/* A notification among the lines read */

static bool notif_scr_read_has(FAR struct notif_scr_s *st, uint32_t id)
{
  uint16_t i;

  for (i = 0; i < st->nread; i++)
    {
      if (st->lines[i].id == id)
        {
          return true;
        }
    }

  return false;
}

/* A page read: the next asked for, or the rows made */

static void notif_scr_paged(FAR struct pnut_notifications_client_s *client,
                            int status,
                            FAR const pnut_notifications_page_t *out,
                            FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct ui_s *ui = notif_scr_of(client)->ui;
  FAR struct screen_s *s = ui_find(ui, (uint32_t)(uintptr_t)arg);
  FAR struct notif_scr_s *st;
  bool again = false;
  uint32_t next;
  pb_size_t i;

  if (s == NULL)
    {
      return;                     /* It went: its lines with it */
    }

  st = s->state;
  st->next = 0;
  if (status == PNUT_STATUS_OK && out != NULL)
    {
      /* A page whole, never cut: the next page's cursor follows it.  Older
       * rows read on bring none shown already: one that does means the
       * cursor went (expired), and Notifications began again from the
       * newest, so the history is read to its end.
       */

      for (i = 0; i < out->lines_count &&
                  st->nread < st->want + NOTIF_SCR_PAGE; i++)
        {
          if (st->more && notif_scr_shown(st, out->lines[i].id))
            {
              again = true;
              continue;
            }

          st->lines[st->nread++] = out->lines[i];
        }

      next     = again ? 0 : out->next;
      st->next = st->history ? next : 0;
      if (next != 0 && st->nread < st->want && !st->again)
        {
          notif_scr_page(s, next);
          return;
        }
    }
  else
    {
      pnut_log(&ui->module, PNUT_LOG_INFO, "Notifications not read: %d",
               status);
    }

  st->reading = false;
  if (st->again)
    {
      notif_scr_read(s);
      return;
    }

  /* Read whole: the line of one that could not be opened goes with it */

  if (!st->more && st->failed_id != 0 && status == PNUT_STATUS_OK &&
      out != NULL && !notif_scr_read_has(st, st->failed_id))
    {
      st->failed[0] = '\0';
      st->failed_id = 0;
    }

  if (st->more)
    {
      notif_scr_add(s);
    }
  else
    {
      notif_scr_fill(s);
    }

  free(st->lines);
  st->lines = NULL;
  notif_scr_more(s);              /* Still near the end: more */
  ui_place(ui);
}

static void notif_scr_page(FAR struct screen_s *s, uint32_t after)
{
  FAR struct notif_scr_s *st = s->state;
  FAR struct pnut_notifications_client_s *client = &s->ui->notif.client;
  FAR void *serial = (FAR void *)(uintptr_t)s->serial;
  pnut_notifications_page_request_t req;
  int ret;

  memset(&req, 0, sizeof(req));
  req.after = after;
  ret = st->history ?
        pnut_notifications_history(client, &req, 0, notif_scr_paged,
                                   serial) :
        pnut_notifications_list(client, &req, 0, notif_scr_paged, serial);
  if (ret < 0)
    {
      /* The lines read so far shown: the next read goes on from them */

      pnut_log(&s->ui->module, PNUT_LOG_INFO,
               "Notifications not asked: %d", ret);
      st->reading = false;
      st->again = false;
      if (!st->more)
        {
          notif_scr_fill(s);
        }
      else
        {
          notif_scr_add(s);
        }

      free(st->lines);
      st->lines = NULL;
      ui_place(s->ui);
    }
}

/* Read from the first page (the history as far as it was shown, a chunk
 * at least); once more after, if it is being read
 */

static void notif_scr_read(FAR struct screen_s *s)
{
  FAR struct notif_scr_s *st = s->state;
  uint16_t want = NOTIF_SCR_ROWS;

  if (st->reading)
    {
      st->again = true;
      return;
    }

  st->again = false;
  st->more  = false;
  st->nread = 0;
  if (!s->ui->notif_open)
    {
      notif_scr_fill(s);
      return;
    }

  if (st->history)
    {
      want = st->count > NOTIF_SCR_CHUNK ? st->count : NOTIF_SCR_CHUNK;
    }

  if (!notif_scr_room(s, want))
    {
      return;
    }

  st->reading = true;
  notif_scr_page(s, 0);
}

/* The history's next chunk, once the focus nears its end */

static void notif_scr_more(FAR struct screen_s *s)
{
  FAR struct notif_scr_s *st = s->state;
  uint16_t at = st->list.focus != NULL ? block_id(st->list.focus) : 0;

  if (!st->history || st->next == 0 || st->reading ||
      st->count >= NOTIF_SCR_HISTORY || at + NOTIF_SCR_AHEAD < st->count ||
      !notif_scr_room(s, NOTIF_SCR_CHUNK))
    {
      return;
    }

  st->more    = true;
  st->reading = true;
  notif_scr_page(s, st->next);
}

/* Dismiss, Clear all: the topic moving reads them again; a failure at
 * once
 */

static void notif_scr_done(FAR struct pnut_notifications_client_s *client,
                           int status,
                           FAR const pnut_notifications_reply_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct ui_s *ui = notif_scr_of(client)->ui;
  FAR struct screen_s *s = ui_find(ui, (uint32_t)(uintptr_t)arg);

  if (status != PNUT_STATUS_OK && s != NULL)
    {
      pnut_log(&ui->module, PNUT_LOG_INFO, "Not done: %d", status);
      notif_scr_read(s);
    }
}

/* Dismissed once opened: NOTFOUND for an ongoing one, which stays */

static void notif_scr_cleared(FAR struct pnut_notifications_client_s
                              *client, int status,
                              FAR const pnut_notifications_reply_t *out,
                              FAR const pnut_error_t *err, FAR void *arg)
{
  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&notif_scr_of(client)->ui->module, PNUT_LOG_DEBUG,
               "Opened, not dismissed: %d", status);
    }
}

/* The app's screen is on top: the notification dismissed (Notifications
 * keeps an ongoing one), the centre it was opened from gone
 */

static void notif_scr_on_top(FAR struct ui_s *ui, uint32_t id,
                             FAR struct screen_s *s)
{
  pnut_notifications_id_request_t req;

  memset(&req, 0, sizeof(req));
  req.id = id;
  pnut_notifications_dismiss(&ui->notif.client, &req, 0, notif_scr_cleared,
                             NULL);
  if (s != NULL)
    {
      ui_remove(ui, s);
    }
}

/* The app could not be opened: the notification stays, and the centre, if
 * it is still there, says so
 */

static void notif_scr_failed(FAR struct ui_s *ui, FAR const char *app,
                             uint32_t id, FAR struct screen_s *s)
{
  FAR struct notif_scr_s *st;
  char name[UI_TEXT_MAX];

  if (s != NULL)
    {
      st = s->state;
      notif_app_name(&ui->notif, app, name, sizeof(name));
      snprintf(st->failed, sizeof(st->failed), UI_T_OPEN_FAILED, name);
      st->failed_id = id;
      notif_scr_read(s);
    }
}

/* Opened: the app starts or comes back with the action.  Once its screen
 * is on top, the notification is dismissed and the centre goes (at once
 * for the app open under the centre); until then the centre stays as it
 * is.  If the app cannot be, both stay, and the centre says so.
 */

static void notif_scr_opened(FAR struct pnut_notifications_client_s *client,
                             int status,
                             FAR const pnut_notification_opened_t *out,
                             FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct ui_s *ui = notif_scr_of(client)->ui;
  FAR struct notif_s *notif = &ui->notif;
  FAR struct screen_s *s = ui_find(ui, (uint32_t)(uintptr_t)arg);
  struct host_notified_s n;
  int ret;

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      pnut_log(&ui->module, PNUT_LOG_INFO, "Not opened: %d", status);
      if (s != NULL)
        {
          notif_scr_read(s);      /* It went meanwhile */
        }

      return;
    }

  memset(&n, 0, sizeof(n));
  n.notification = out->id;
  strlcpy(n.action, out->action.name, sizeof(n.action));
  n.len = out->action.data.size < sizeof(n.data) ?
          (uint8_t)out->action.data.size : sizeof(n.data);
  memcpy(n.data, out->action.data.bytes, n.len);

  /* A newer Open: one still waiting that the host gives up for it (its app
   * cancelled, or sent behind) is no failure to show; refused before that,
   * the one waiting still waits
   */

  notif->superseding = true;
  ret = host_start_notified(&ui->host, out->app, &n);
  notif->superseding = false;
  if (ret < 0)
    {
      pnut_log(&ui->module, PNUT_LOG_WARNING, "app %s not opened: %d",
               out->app, ret);
      notif_scr_failed(ui, out->app, out->id, s);
    }
  else if (ret == HOST_LATER)
    {
      notif->opening = out->id;
      strlcpy(notif->opening_app, out->app, sizeof(notif->opening_app));
      notif->opening_centre = s != NULL ? s->serial : 0;
    }
  else
    {
      notif_scr_on_top(ui, out->id, s);
    }

  ui_place(ui);
}

static void notif_scr_open(FAR struct screen_s *s, bool extra)
{
  FAR struct notif_scr_s *st = s->state;
  FAR struct notif_row_s *r = notif_scr_focused(s);
  pnut_notifications_id_request_t req;

  if (r == NULL || !s->ui->notif_open)
    {
      return;
    }

  /* Tried again: its line goes now, and is said again if it fails */

  if (st->failed[0] != '\0')
    {
      st->failed[0] = '\0';
      st->failed_id = 0;
      notif_scr_read(s);
    }

  memset(&req, 0, sizeof(req));
  req.id    = r->id;
  req.extra = extra;
  pnut_notifications_opened(&s->ui->notif.client, &req, 0,
                            notif_scr_opened,
                            (FAR void *)(uintptr_t)s->serial);
}

static void notif_scr_dismiss(FAR struct screen_s *s)
{
  FAR struct notif_row_s *r = notif_scr_focused(s);
  pnut_notifications_id_request_t req;

  if (r == NULL || !s->ui->notif_open)
    {
      return;
    }

  memset(&req, 0, sizeof(req));
  req.id = r->id;
  pnut_notifications_dismiss(&s->ui->notif.client, &req, 0, notif_scr_done,
                             (FAR void *)(uintptr_t)s->serial);
}

static void notif_scr_clear(FAR struct screen_s *s)
{
  pnut_notifications_clear_request_t req;

  if (!s->ui->notif_open)
    {
      return;
    }

  memset(&req, 0, sizeof(req));
  pnut_notifications_clear(&s->ui->notif.client, &req, 0, notif_scr_done,
                           (FAR void *)(uintptr_t)s->serial);
}

static void notif_scr_chosen(FAR struct screen_s *s, int index)
{
  FAR struct notif_scr_s *st = s->state;

  if (st->opt_extra)
    {
      if (index == 0)
        {
          notif_scr_open(s, true);
          return;
        }

      index--;
    }

  if (index == 0)
    {
      notif_scr_clear(s);
    }
  else if (index == 1)
    {
      ui_push(s->ui, &g_scr_history, NULL);
    }
}

/* The history's Options: Clear history, then "Yes, clear it" or "No,
 * keep it", as a destructive option asks
 */

static void notif_scr_clear_history(FAR struct screen_s *s, int index)
{
  pnut_notifications_clear_request_t req;

  if (index != 0 || !s->ui->notif_open)
    {
      return;
    }

  memset(&req, 0, sizeof(req));
  pnut_notifications_clear_history(&s->ui->notif.client, &req, 0,
                                   notif_scr_done,
                                   (FAR void *)(uintptr_t)s->serial);
}

static void notif_scr_history_chosen(FAR struct screen_s *s, int index)
{
  FAR const char *items[2];

  if (index == 0)
    {
      items[0] = UI_T_CLEAR_HISTORY_YES;
      items[1] = UI_T_KEEP;
      ui_options(s, items, 2, notif_scr_clear_history);
    }
}

static void notif_scr_history_options(FAR struct screen_s *s)
{
  FAR const char *items[1];

  items[0] = UI_T_CLEAR_HISTORY;
  ui_options(s, items, 1, notif_scr_history_chosen);
}

/* Options: the focused one's second action, by its label; Clear all;
 * History
 */

static void notif_scr_options(FAR struct screen_s *s)
{
  FAR struct notif_scr_s *st = s->state;
  FAR struct notif_row_s *r = notif_scr_focused(s);
  FAR const char *items[3];
  uint8_t n = 0;

  st->opt_extra = r != NULL && r->extra[0] != '\0';
  if (st->opt_extra)
    {
      app_text(r->extra, st->opt_label, sizeof(st->opt_label));
      items[n++] = st->opt_label;
    }

  items[n++] = UI_T_CLEAR_ALL;
  items[n++] = UI_T_HISTORY;
  ui_options(s, items, n, notif_scr_chosen);
}

static void notif_scr_build(FAR struct screen_s *s)
{
  FAR struct notif_scr_s *st = s->state;

  st->history = s->cls == &g_scr_history;
  ui_header(s, UI_ICON_BELL, st->history ? UI_T_HISTORY :
                                           UI_T_NOTIFICATIONS);
  list_init(&st->list, s->root);
  st->keys = block_softkeys(s->root, UI_T_OPTIONS,
                            st->history ? "" : UI_T_OPEN, UI_T_BACK);
  notif_scr_read(s);
}

static bool notif_scr_key(FAR struct screen_s *s, uint8_t action,
                          uint32_t ch)
{
  FAR struct notif_scr_s *st = s->state;

  switch (action)
    {
      case UI_ACT_UP:
      case UI_ACT_DOWN:
        list_move(&st->list, action == UI_ACT_DOWN ? 1 : -1);
        s->focus = st->list.focus != NULL ? block_id(st->list.focus) : 0;
        notif_scr_more(s);
        return true;

      case UI_ACT_OPEN:
      case UI_ACT_SOFT_MIDDLE:
        if (!st->history)
          {
            notif_scr_open(s, false);
          }

        return true;

      case UI_ACT_OPTIONS:
      case UI_ACT_SOFT_LEFT:
        if (st->history)
          {
            notif_scr_history_options(s);
          }
        else
          {
            notif_scr_options(s);
          }

        return true;

      case UI_ACT_CHAR:
        if (!st->history && ch == 'x')
          {
            notif_scr_dismiss(s);   /* X: this one cleared */
          }

        return true;

      default:
        return false;
    }
}

/* A tap on a row: the centre's opened, the history's focused */

static void notif_scr_event(FAR struct screen_s *s, uint16_t id)
{
  FAR struct notif_scr_s *st = s->state;
  FAR lv_obj_t *row = list_find(&st->list, id);

  if (row != NULL)
    {
      list_focus(&st->list, row);
      s->focus = id;
      if (!st->history)
        {
          notif_scr_open(s, false);
        }
    }
}

static void notif_scr_status(FAR struct screen_s *s, uint8_t what)
{
  if (what & UI_NOTIFS)
    {
      notif_scr_read(s);
    }
}

static void notif_scr_leave(FAR struct screen_s *s)
{
  FAR struct notif_scr_s *st = s->state;

  free(st->lines);
  st->lines = NULL;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void scr_notif_opened(FAR struct ui_s *ui, FAR const char *app,
                      uint32_t id, uint8_t how)
{
  FAR struct notif_s *n = &ui->notif;
  FAR struct screen_s *s;

  if (!ui->notif_open || n->opening == 0 || n->opening != id ||
      strcmp(n->opening_app, app) != 0)
    {
      return;                     /* Not the one waiting: a newer Open */
    }

  n->opening = 0;
  if (n->superseding)
    {
      return;                     /* Given up for a newer Open */
    }

  s = n->opening_centre != 0 ? ui_find(ui, n->opening_centre) : NULL;
  if (how == UI_OPENED_SHOWN)
    {
      notif_scr_on_top(ui, id, s);
    }
  else if (how == UI_OPENED_FAILED)
    {
      pnut_log(&ui->module, PNUT_LOG_WARNING, "app %s not opened", app);
      notif_scr_failed(ui, app, id, s);
    }

  ui_place(ui);
}

void scr_notif_rows(FAR struct screen_s *s, FAR char *buf, size_t size)
{
  FAR struct notif_scr_s *st = s->state;
  uint32_t n = lv_obj_get_child_count(st->list.box);
  FAR lv_obj_t *item;
  FAR lv_obj_t *col;
  uint32_t i;

  buf[0] = '\0';
  for (i = 0; i < n; i++)
    {
      item = lv_obj_get_child(st->list.box, i);
      if (lv_obj_check_type(item, &lv_label_class))
        {
          strlcat(buf, lv_label_get_text(item), size);
        }
      else if (block_id(item) == 0)
        {
          strlcat(buf, "# ", size);
          strlcat(buf, lv_label_get_text(lv_obj_get_child(item, 0)), size);
        }
      else
        {
          col = lv_obj_get_child(item, 1);
          strlcat(buf, lv_label_get_text(lv_obj_get_child(item, 0)), size);
          strlcat(buf, "|", size);
          strlcat(buf, lv_label_get_text(lv_obj_get_child(col, 0)), size);
          strlcat(buf, "|", size);
          strlcat(buf, lv_label_get_text(lv_obj_get_child(col, 1)), size);
          strlcat(buf, "|", size);
          strlcat(buf, lv_label_get_text(lv_obj_get_child(item, 2)), size);
        }

      strlcat(buf, "\n", size);
    }
}

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct screen_class_s g_scr_notifs =
{
  "notifications",
  notif_scr_build,
  notif_scr_key,
  notif_scr_event,
  notif_scr_status,
  notif_scr_leave,
  sizeof(struct notif_scr_s)
};

const struct screen_class_s g_scr_history =
{
  "history",
  notif_scr_build,
  notif_scr_key,
  notif_scr_event,
  notif_scr_status,
  notif_scr_leave,
  sizeof(struct notif_scr_s)
};
