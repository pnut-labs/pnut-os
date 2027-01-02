/****************************************************************************
 * pnut-os/src/ui/scr_notif_set.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Settings › Notifications and Focus modes (RFC 0020). Notifications
 * (Set-Notif): the apps with a manifest, as Notifications' Apps gives them,
 * in the order of their names, each its name and its channels' names, in
 * the words of its own catalogue (RFC 0008, RFC 0017), and the owner's
 * answer.  An app (Set-Notif-App): its permission (Allow, Allow quietly,
 * Don't allow, on the sheet that asks it); the internet and approximate
 * location, for a manifest that names them, each on its own sheet, as the
 * app asks it, with its hosts and the notice (perm.c: until the apps' own
 * screen in Settings is built, the one place an app's permissions are);
 * then its channels, if it has any, each its name, description and
 * importance.  A channel (Set-Notif-Channel): its importance, one of the
 * four, as RFC 0020 describes them.  Focus modes (Set-Focus): Do not
 * disturb, a switch, the setting notifications.dnd; schedules, places and
 * other modes come later.  Each reads Notifications afresh when it comes
 * back on top, when the apps asking for an answer change (one answered on
 * the question), and when Notifications starts again; not for every
 * notification.  The rows open what they show while a new read is out.  A
 * permission or an importance Notifications refuses (Settings did not take
 * it) leaves the old one, and a line under it says "Not saved", as
 * Cellular's does, until the next try; one of the sheets' that could not be
 * written holds until the phone restarts, and a line under it says so.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pnut/log.h>

#include "apptpl.h"
#include "blocks.h"
#include "describe.h"
#include "icons.h"
#include "keymap.h"
#include "list.h"
#include "manifest.h"
#include "notif.h"
#include "setting.h"
#include "text.h"
#include "theme.h"
#include "ui.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NSET_APPS       64        /* Notifications' answers' slots */
#define NSET_ID_PERM    1         /* An app's: its permission */
#define NSET_ID_CHAN    2         /* ... its first channel */
#define NSET_ID_DND     1         /* Focus modes': Do not disturb */
#define NSET_ID_NET     100       /* An app's: the internet (perm.c) */
#define NSET_ID_LOC     101       /* ... approximate location */

#define NSET_SILENT     PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_SILENT
#define NSET_URGENT     PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_URGENT

#define NSET_ALLOW      PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_ALLOW
#define NSET_QUIETLY    PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_QUIETLY
#define NSET_DENY       PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_DENY

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* What an app's or a channel's screen is opened with */

struct nset_arg_s
{
  char app[sizeof(((FAR pnut_notification_app_t *)0)->app)];
  char channel[sizeof(((FAR pnut_notification_channel_level_t *)0)->id)];
};

/* A row of the apps' list as it is made */

struct nset_row_s
{
  char name[DESCRIBE_NAME_MAX];
  char channels[UI_TEXT_MAX];
  uint16_t app;                   /* Its place in the screen's apps */
};

struct nset_scr_s
{
  struct list_s list;
  struct nset_arg_s arg;          /* Its own copy */
  struct nset_arg_s child;        /* What the screen above was opened with */
  bool reading;                   /* Apps' pages asked for */
  bool again;
  FAR pnut_notification_app_t *apps;  /* Shown, NSET_APPS of them */
  uint16_t napps;
  FAR pnut_notification_app_t *fresh; /* Being read */
  uint16_t nfresh;

  /* The topic as of the last read, or that read failed: read again */

  uint32_t version;
  uint32_t asking;
  bool stale;
  bool not_saved;                 /* The owner's last change refused */
  uint8_t kind;                   /* The permission whose sheet is up */
  uint8_t not_kept;               /* The one whose last answer was not
                                   * written, or 0 */

  /* Focus modes: Do not disturb's setting */

  struct setting_watch_s watch;
  struct setting_s dnd;
  bool watch_open;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The importances, as RFC 0020 describes them */

static const char * const g_nset_levels[4] =
{
  NC_("importance", "Silent"),
  NC_("importance", "Quiet"),
  NC_("importance", "Normal"),
  NC_("importance", "Urgent"),
};

static const char * const g_nset_does[4] =
{
  N_("In the list only"),
  N_("Also the status bar, no sound"),
  N_("Also a banner, sound or vibration"),
  N_("Also wakes the screen at once"),
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR struct ui_s *nset_ui(FAR struct pnut_notifications_client_s *c)
{
  return ((FAR struct notif_s *)((FAR char *)c -
                                 offsetof(struct notif_s, client)))->ui;
}

static FAR const char *nset_level(int level)
{
  return level >= NSET_SILENT && level <= NSET_URGENT ?
         ui_trk(g_nset_levels[level]) : UI_T_UNKNOWN;
}

/* The owner's answer: short in the apps' list, whole on the app's */

static FAR const char *nset_answer(int answer, bool whole)
{
  switch (answer)
    {
      case NSET_ALLOW:
        return UI_T_ANSWER_ALLOWED;

      case NSET_QUIETLY:
        return whole ? UI_T_ANSWER_QUIETLY : UI_T_ANSWER_QUIETLY_SHORT;

      case NSET_DENY:
        return UI_T_OFF;

      default:
        return UI_T_ANSWER_ASK;
    }
}

/* A permission of the system's other sheets, as perm.c keeps it */

static FAR const char *nset_perm(int answer)
{
  return answer == PERM_ALLOWED ? UI_T_PERM_ALLOWED :
         answer == PERM_DENIED ? UI_T_PERM_DENIED : UI_T_ANSWER_ASK;
}

static FAR const pnut_notification_app_t *
nset_in(FAR const pnut_notification_app_t *apps, uint16_t napps,
        FAR const char *app)
{
  uint16_t i;

  for (i = 0; i < napps; i++)
    {
      if (strcmp(apps[i].app, app) == 0)
        {
          return &apps[i];
        }
    }

  return NULL;
}

/* The page's own app, or its channel's */

static FAR const pnut_notification_app_t *nset_find(FAR struct screen_s *s)
{
  FAR struct nset_scr_s *st = s->state;

  return nset_in(st->apps, st->napps, st->arg.app);
}

/* A channel's place among an app's, or -1 */

static int nset_channel_at(FAR const pnut_notification_app_t *a,
                           FAR const char *channel)
{
  pb_size_t i;

  for (i = 0; a != NULL && i < a->channels_count; i++)
    {
      if (strcmp(a->channels[i].id, channel) == 0)
        {
          return i;
        }
    }

  return -1;
}

/* An app's manifest, from the heap; NULL without one */

static FAR pnut_app_manifest_t *nset_manifest(FAR struct screen_s *s,
                                              FAR const char *app)
{
  FAR pnut_app_manifest_t *m;

  if (s->ui->config.apps == NULL)
    {
      return NULL;
    }

  m = malloc(sizeof(*m));
  if (m != NULL && manifest_decode(s->ui->config.apps, app, m) < 0)
    {
      free(m);
      m = NULL;
    }

  return m;
}

/* A channel's name and description in an app's manifest, which the app's
 * own catalogue translates, as its name (app_name()); its id without
 */

static void nset_channel(FAR const char *app,
                         FAR const pnut_app_manifest_t *m,
                         FAR const char *id, FAR char *name, size_t nsize,
                         FAR char *desc, size_t dsize)
{
  pb_size_t i;

  app_text(id, name, nsize);
  desc[0] = '\0';
  for (i = 0; m != NULL && i < m->channels_count; i++)
    {
      if (strcmp(m->channels[i].id, id) == 0)
        {
          app_text(ui_trd(app, m->channels[i].name), name, nsize);
          app_text(ui_trd(app, m->channels[i].description), desc, dsize);
          return;
        }
    }
}

/* A line under what the owner's last change changed: not saved */

static void nset_line(FAR struct screen_s *s, FAR const char *text)
{
  FAR struct nset_scr_s *st = s->state;
  FAR lv_obj_t *label;

  label = lv_label_create(st->list.box);
  theme_label(label, &g_ui_text);
  lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(label, lv_pct(100));
  lv_obj_set_style_pad_hor(label, 8, 0);
  lv_obj_set_style_pad_ver(label, 4, 0);
  lv_label_set_text(label, text);
}

/* "Not saved": the owner's last change refused */

static void nset_not_saved(FAR struct screen_s *s)
{
  if (((FAR struct nset_scr_s *)s->state)->not_saved)
    {
      nset_line(s, UI_T_NOT_SAVED);
    }
}

/* A permission of the system's other sheets, for a manifest that names
 * it: the owner's answer, changed on its sheet
 */

static void nset_perm_row(FAR struct screen_s *s,
                          FAR const pnut_app_manifest_t *m,
                          FAR const char *app, int kind, uint16_t id,
                          FAR const char *title)
{
  FAR struct nset_scr_s *st = s->state;

  if (!s->ui->perm_open || m == NULL || !perm_names(m, kind))
    {
      return;
    }

  block_app_row_set(block_app_row(st->list.box, id), NULL, false, title,
                    nset_perm(perm_stands(&s->ui->perm, app, kind, m)),
                    NULL, false, BLOCK_TRAILER_CHEVRON);
  if (st->not_kept == kind)
    {
      nset_line(s, UI_T_PERM_NOT_KEPT);
    }
}

/* An app's row: its name, and its channels' names one after the other.  The
 * first always has room; one that has none any more, nor any after it, is
 * left out: the row is cut long before it.
 */

static void nset_row(FAR struct screen_s *s,
                     FAR const pnut_notification_app_t *a,
                     FAR struct nset_row_s *row)
{
  FAR pnut_app_manifest_t *m = nset_manifest(s, a->app);
  char name[UI_TEXT_MAX];
  char desc[UI_TEXT_MAX];
  FAR const char *comma;
  size_t len = 0;
  pb_size_t i;

  app_name(a->app, m != NULL ? m->name : NULL, row->name,
           sizeof(row->name));
  row->channels[0] = '\0';
  for (i = 0; i < a->channels_count; i++)
    {
      nset_channel(a->app, m, a->channels[i].id, name, sizeof(name), desc,
                   sizeof(desc));
      comma = i > 0 ? ", " : "";
      if (len + strlen(comma) + strlen(name) >= sizeof(row->channels))
        {
          break;
        }

      len += snprintf(row->channels + len, sizeof(row->channels) - len,
                      "%s%s", comma, name);
    }

  free(m);
}

/* By their names; two of the same name as Notifications gives them */

static int nset_row_cmp(FAR const void *a, FAR const void *b)
{
  FAR const struct nset_row_s *x = a;
  FAR const struct nset_row_s *y = b;
  int ret = describe_order(x->name, y->name);

  return ret != 0 ? ret : x->app - y->app;
}

/* The rows made afresh, in the order of the apps' names; a row's id is its
 * app's place in st->apps, from 1 (nset_moved())
 */

static void nset_fill_apps(FAR struct screen_s *s)
{
  FAR struct nset_scr_s *st = s->state;
  FAR struct nset_row_s *rows;
  FAR lv_obj_t *row;
  uint16_t i;

  if (st->napps == 0)
    {
      return;
    }

  rows = malloc(sizeof(*rows) * st->napps);
  if (rows == NULL)
    {
      pnut_log(&s->ui->module, PNUT_LOG_WARNING, "No memory for the apps");
      return;
    }

  for (i = 0; i < st->napps; i++)
    {
      rows[i].app = i;
      nset_row(s, &st->apps[i], &rows[i]);
    }

  qsort(rows, st->napps, sizeof(*rows), nset_row_cmp);
  for (i = 0; i < st->napps; i++)
    {
      row = block_app_row(st->list.box, rows[i].app + 1);
      block_app_row_set(row, NULL, false, rows[i].name, rows[i].channels,
                        nset_answer(st->apps[rows[i].app].answer, false),
                        false, BLOCK_TRAILER_CHEVRON);
    }

  free(rows);
}

static void nset_fill_app(FAR struct screen_s *s)
{
  FAR struct nset_scr_s *st = s->state;
  FAR const pnut_notification_app_t *a = nset_find(s);
  FAR pnut_app_manifest_t *m;
  FAR lv_obj_t *row;
  char name[UI_TEXT_MAX];
  char desc[UI_TEXT_MAX];
  pb_size_t j;

  if (a == NULL)
    {
      return;
    }

  row = block_app_row(st->list.box, NSET_ID_PERM);
  block_app_row_set(row, NULL, false, UI_T_PERMISSION,
                    nset_answer(a->answer, true), NULL, false,
                    BLOCK_TRAILER_CHEVRON);
  nset_not_saved(s);

  m = nset_manifest(s, a->app);
  nset_perm_row(s, m, a->app, PERM_INTERNET, NSET_ID_NET, UI_T_INTERNET);
  nset_perm_row(s, m, a->app, PERM_LOCATION, NSET_ID_LOC, UI_T_LOCATION);

  if (a->channels_count > 0)
    {
      block_heading(st->list.box, UI_T_CHANNELS);
    }

  for (j = 0; j < a->channels_count; j++)
    {
      nset_channel(a->app, m, a->channels[j].id, name, sizeof(name), desc,
                   sizeof(desc));
      row = block_app_row(st->list.box, NSET_ID_CHAN + j);
      block_app_row_set(row, NULL, false, name, desc,
                        nset_level(a->channels[j].level), false,
                        BLOCK_TRAILER_CHEVRON);
    }

  free(m);
}

static void nset_fill_channel(FAR struct screen_s *s)
{
  FAR struct nset_scr_s *st = s->state;
  FAR const pnut_notification_app_t *a = nset_find(s);
  int j = nset_channel_at(a, st->arg.channel);
  int level = j >= 0 ? a->channels[j].level : -1;
  int i;

  block_heading(st->list.box, UI_T_IMPORTANCE);
  for (i = NSET_SILENT; i <= NSET_URGENT; i++)
    {
      block_row(st->list.box, i + 1,
                i == level ? UI_ICON_RADIO_ON : UI_ICON_RADIO,
                ui_trk(g_nset_levels[i]), _(g_nset_does[i]));
    }

  nset_not_saved(s);
}

/* The id of the row focused, or 0 */

static uint16_t nset_focus(FAR const struct nset_scr_s *st)
{
  return st->list.focus != NULL ? block_id(st->list.focus) : 0;
}

/* The rows made afresh and the one with the id focus focused; one not there
 * is the first, and 0 too, but on a channel's screen the chosen level's
 */

static void nset_fill_at(FAR struct screen_s *s, uint16_t focus)
{
  FAR struct nset_scr_s *st = s->state;
  FAR lv_obj_t *row;

  lv_obj_clean(st->list.box);
  st->list.focus = NULL;
  if (s->cls == &g_scr_notif_apps)
    {
      nset_fill_apps(s);
    }
  else if (s->cls == &g_scr_notif_app)
    {
      nset_fill_app(s);
    }
  else
    {
      nset_fill_channel(s);
      if (focus == 0)
        {
          /* The chosen level's row; past the rows (the end, or the line
           * under them, whose id is 0) none, and the first is focused
           */

          row = lv_obj_get_child(st->list.box, 1);
          while (row != NULL && block_id(row) != 0 &&
                 strcmp(lv_label_get_text(lv_obj_get_child(row, 0)),
                        UI_ICON_RADIO_ON) != 0)
            {
              row = lv_obj_get_child(st->list.box,
                                     lv_obj_get_index(row) + 1);
            }

          focus = row != NULL ? block_id(row) : 0;
        }
    }

  row = focus != 0 ? list_find(&st->list, focus) : NULL;
  if (row != NULL)
    {
      list_focus(&st->list, row);
    }
  else
    {
      list_move(&st->list, 1);
    }

  s->focus = nset_focus(st);
  ui_place(s->ui);
}

static void nset_fill(FAR struct screen_s *s)
{
  nset_fill_at(s, nset_focus(s->state));
}

/* The id, in the answer just read, of the app or channel whose row's id was
 * id: one that came or went moves those after it.  0 for one no longer
 * there; the other rows' ids stay.
 */

static uint16_t nset_moved(FAR struct screen_s *s, uint16_t id)
{
  FAR struct nset_scr_s *st = s->state;
  FAR const pnut_notification_app_t *a;
  int i;

  if (s->cls == &g_scr_notif_apps && id != 0)
    {
      a = nset_in(st->fresh, st->nfresh, st->apps[id - 1].app);
      return a != NULL ? a - st->fresh + 1 : 0;
    }

  a = nset_find(s);
  if (s->cls == &g_scr_notif_app && a != NULL && id >= NSET_ID_CHAN &&
      id - NSET_ID_CHAN < a->channels_count)
    {
      i = nset_channel_at(nset_in(st->fresh, st->nfresh, st->arg.app),
                          a->channels[id - NSET_ID_CHAN].id);
      return i >= 0 ? NSET_ID_CHAN + i : 0;
    }

  return id;
}

/* Whether what the page is of is no longer there, by a whole answer: an app
 * removed, or a channel that an update took away
 */

static bool nset_gone(FAR struct screen_s *s)
{
  FAR struct nset_scr_s *st = s->state;
  FAR const pnut_notification_app_t *a = nset_find(s);

  return s->cls == &g_scr_notif_app ? a == NULL :
         s->cls == &g_scr_notif_chan ?
         nset_channel_at(a, st->arg.channel) < 0 : false;
}

static void nset_read(FAR struct screen_s *s);
static void nset_page(FAR struct screen_s *s, uint32_t after);

static void nset_paged(FAR struct pnut_notifications_client_s *client,
                       int status, FAR const pnut_notifications_apps_t *out,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct ui_s *ui = nset_ui(client);
  FAR struct screen_s *s = ui_find(ui, (uint32_t)(uintptr_t)arg);
  FAR struct nset_scr_s *st;
  bool whole = false;
  uint16_t focus;
  pb_size_t i;

  if (s == NULL)
    {
      return;
    }

  st = s->state;
  if (status == PNUT_STATUS_OK && out != NULL)
    {
      for (i = 0; i < out->apps_count && st->nfresh < NSET_APPS; i++)
        {
          st->fresh[st->nfresh++] = out->apps[i];
        }

      if (out->next != 0 && st->nfresh < NSET_APPS && !st->again)
        {
          nset_page(s, out->next);
          return;
        }

      whole = out->next == 0;
    }
  else
    {
      pnut_log(&ui->module, PNUT_LOG_INFO, "Apps not read: %d", status);
      st->stale = true;
    }

  st->reading = false;
  if (st->again)
    {
      nset_read(s);
      return;
    }

  /* Read whole: shown, the focus with its app; else what was shown stays */

  focus = nset_focus(st);
  if (!st->stale)
    {
      focus = nset_moved(s, focus);
      free(st->apps);
      st->apps  = st->fresh;
      st->napps = st->nfresh;
      st->fresh = NULL;

      /* What the page is of is gone: the page goes, and the one beneath
       * takes no key meant for it.  Under another, once that one went: it
       * is read again then.
       */

      if (whole && nset_gone(s) && s == ui_top(ui))
        {
          ui->armed = UI_ARMED_UNDRAWN;
          ui_pop(ui);
          ui_place(ui);
          return;
        }
    }

  free(st->fresh);
  st->fresh = NULL;
  nset_fill_at(s, focus);
}

static void nset_page(FAR struct screen_s *s, uint32_t after)
{
  FAR struct nset_scr_s *st = s->state;
  pnut_notifications_page_request_t req;

  memset(&req, 0, sizeof(req));
  req.after = after;
  if (pnut_notifications_apps(&s->ui->notif.client, &req, 0, nset_paged,
                              (FAR void *)(uintptr_t)s->serial) < 0)
    {
      st->reading = false;
      st->stale   = true;
      free(st->fresh);
      st->fresh = NULL;
      nset_fill(s);
    }
}

/* Apps read afresh into a list of their own; the rows show the last until
 * it is whole
 */

static void nset_read(FAR struct screen_s *s)
{
  FAR struct nset_scr_s *st = s->state;
  FAR struct notif_s *n = &s->ui->notif;

  if (st->reading)
    {
      st->again = true;
      return;
    }

  st->again   = false;
  st->stale   = false;
  st->version = n->info.version;
  st->asking  = n->info.asking;
  free(st->fresh);
  st->nfresh = 0;
  st->fresh  = s->ui->notif_open ?
               malloc(sizeof(*st->fresh) * NSET_APPS) : NULL;
  if (st->fresh == NULL)
    {
      if (s->ui->notif_open)
        {
          pnut_log(&s->ui->module, PNUT_LOG_WARNING,
                   "No memory for the apps");
        }

      st->stale = true;
      nset_fill(s);
      return;
    }

  st->reading = true;
  nset_page(s, 0);
}

/* An Answer or a SetLevel answered: read again; refused, "Not saved" */

static void nset_done(FAR struct pnut_notifications_client_s *client,
                      int status, FAR const pnut_notifications_reply_t *out,
                      FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct ui_s *ui = nset_ui(client);
  FAR struct screen_s *s = ui_find(ui, (uint32_t)(uintptr_t)arg);

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&ui->module, PNUT_LOG_WARNING, "Not changed: %d", status);
    }

  if (s != NULL)
    {
      ((FAR struct nset_scr_s *)s->state)->not_saved =
        status != PNUT_STATUS_OK;
      nset_read(s);
    }
}

/* A change asked for: the last "Not saved" goes with its answer; one that
 * cannot be sent is not saved either
 */

static void nset_sent(FAR struct screen_s *s, int ret)
{
  FAR struct nset_scr_s *st = s->state;

  if (ret < 0)
    {
      pnut_log(&s->ui->module, PNUT_LOG_WARNING, "Not sent: %d", ret);
      st->not_saved = true;
      nset_fill(s);
    }
}

/* The app's permission chosen, on its sheet */

static void nset_answered(FAR struct screen_s *s, int index)
{
  FAR struct nset_scr_s *st = s->state;
  pnut_notifications_answer_request_t req;

  memset(&req, 0, sizeof(req));
  strlcpy(req.app, st->arg.app, sizeof(req.app));
  req.answer = index == 0 ? NSET_ALLOW : index == 1 ? NSET_QUIETLY :
                                                      NSET_DENY;
  nset_sent(s, pnut_notifications_answer(&s->ui->notif.client, &req, 0,
                                         nset_done,
                                         (FAR void *)(uintptr_t)s->serial));
}

/* The internet or location answered on its sheet: kept at once, the app
 * told if it runs
 */

static void nset_perm_chosen(FAR struct screen_s *s, int index)
{
  FAR struct nset_scr_s *st = s->state;
  int ret;

  ret = perm_set(&s->ui->perm, st->arg.app, st->kind,
                 index == 0 ? PERM_ALLOWED : PERM_DENIED,
                 s->ui->perm.words.list);
  if (ret < 0)
    {
      pnut_log(&s->ui->module, PNUT_LOG_WARNING, "Permission not kept: %d",
               ret);
    }

  st->not_saved = false;
  st->not_kept  = ret < 0 ? st->kind : 0;
  nset_fill(s);
}

/* A channel's level set, or (reset) the app's own again */

static void nset_set_level(FAR struct screen_s *s, int level, bool reset)
{
  FAR struct nset_scr_s *st = s->state;
  pnut_notifications_level_request_t req;

  memset(&req, 0, sizeof(req));
  strlcpy(req.app, st->arg.app, sizeof(req.app));
  strlcpy(req.channel, st->arg.channel, sizeof(req.channel));
  req.level = level;
  req.reset = reset;
  nset_sent(s, pnut_notifications_set_level(&s->ui->notif.client, &req, 0,
                                            nset_done,
                                            (FAR void *)(uintptr_t)
                                            s->serial));
}

static void nset_reset_chosen(FAR struct screen_s *s, int index)
{
  if (index == 0)
    {
      nset_set_level(s, 0, true);
    }
}

/* The row focused opened */

static void nset_open(FAR struct screen_s *s)
{
  FAR struct nset_scr_s *st = s->state;
  FAR const pnut_notification_app_t *a;
  uint16_t id = nset_focus(st);

  if (id == 0 || !s->ui->notif_open)
    {
      return;
    }

  memset(&st->child, 0, sizeof(st->child));
  if (s->cls == &g_scr_notif_apps && id <= st->napps)
    {
      strlcpy(st->child.app, st->apps[id - 1].app, sizeof(st->child.app));
      ui_push(s->ui, &g_scr_notif_app, &st->child);
    }
  else if (s->cls == &g_scr_notif_app && id == NSET_ID_PERM)
    {
      /* The sheet its first post brings, its reasons on it: here too only
       * a person's own key or tap allows
       */

      if (s->ui->perm_open)
        {
          perm_sheet(&s->ui->perm, s, st->arg.app, PERM_NOTIFY,
                     nset_answered, NULL);
        }
    }
  else if (s->cls == &g_scr_notif_app &&
           (id == NSET_ID_NET || id == NSET_ID_LOC))
    {
      /* The sheet the app's ask brings, its hosts and the notice on it */

      st->kind = id == NSET_ID_NET ? PERM_INTERNET : PERM_LOCATION;
      perm_sheet(&s->ui->perm, s, st->arg.app, st->kind, nset_perm_chosen,
                 NULL);
    }
  else if (s->cls == &g_scr_notif_app && (a = nset_find(s)) != NULL &&
           id - NSET_ID_CHAN < a->channels_count)
    {
      strlcpy(st->child.app, a->app, sizeof(st->child.app));
      strlcpy(st->child.channel, a->channels[id - NSET_ID_CHAN].id,
              sizeof(st->child.channel));
      ui_push(s->ui, &g_scr_notif_chan, &st->child);
    }
  else if (s->cls == &g_scr_notif_chan)
    {
      nset_set_level(s, id - 1, false);
    }
}

static void nset_build(FAR struct screen_s *s)
{
  FAR struct nset_scr_s *st = s->state;
  FAR pnut_app_manifest_t *m;
  char title[UI_TEXT_MAX];
  char desc[UI_TEXT_MAX];

  if (s->arg != NULL)
    {
      st->arg = *(FAR const struct nset_arg_s *)s->arg;
    }

  if (s->cls == &g_scr_notif_apps)
    {
      strlcpy(title, UI_T_NOTIFICATIONS, sizeof(title));
    }
  else
    {
      m = nset_manifest(s, st->arg.app);
      if (s->cls == &g_scr_notif_app)
        {
          app_name(st->arg.app, m != NULL ? m->name : NULL, title,
                   sizeof(title));
        }
      else
        {
          nset_channel(st->arg.app, m, st->arg.channel, title,
                       sizeof(title), desc, sizeof(desc));
        }

      free(m);
    }

  ui_header(s, UI_ICON_BELL, title);
  list_init(&st->list, s->root);
  block_softkeys(s->root,
                 s->cls == &g_scr_notif_chan ? UI_T_OPTIONS : "",
                 s->cls == &g_scr_notif_chan ? UI_T_SELECT : UI_T_OPEN,
                 UI_T_BACK);
  nset_read(s);
}

static bool nset_key(FAR struct screen_s *s, uint8_t action, uint32_t ch)
{
  FAR struct nset_scr_s *st = s->state;
  FAR const char *items[1];

  switch (action)
    {
      case UI_ACT_UP:
      case UI_ACT_DOWN:
        list_move(&st->list, action == UI_ACT_DOWN ? 1 : -1);
        s->focus = nset_focus(st);
        return true;

      case UI_ACT_OPEN:
      case UI_ACT_SOFT_MIDDLE:
        nset_open(s);
        return true;

      case UI_ACT_OPTIONS:
      case UI_ACT_SOFT_LEFT:
        if (s->cls == &g_scr_notif_chan && s->ui->notif_open)
          {
            items[0] = UI_T_RESET_LEVEL;
            ui_options(s, items, 1, nset_reset_chosen);
          }

        return true;

      default:
        return false;
    }
}

static void nset_event(FAR struct screen_s *s, uint16_t id)
{
  FAR struct nset_scr_s *st = s->state;
  FAR lv_obj_t *row = list_find(&st->list, id);

  if (row != NULL)
    {
      list_focus(&st->list, row);
      s->focus = id;
      nset_open(s);
    }
}

/* Back on top: read again, what the screen above changed with it.  A
 * change of the notifications: only when an app's answer can have changed
 * (the apps asking moved), Notifications started again, or the last read
 * failed.
 */

static void nset_status(FAR struct screen_s *s, uint8_t what)
{
  FAR struct nset_scr_s *st = s->state;
  FAR struct notif_s *n = &s->ui->notif;

  if (what == UI_STATUS_ALL ||
      ((what & UI_NOTIFS) &&
       (st->stale || n->info.version < st->version ||
        n->info.asking != st->asking)))
    {
      nset_read(s);
    }
}

static void nset_leave(FAR struct screen_s *s)
{
  FAR struct nset_scr_s *st = s->state;

  free(st->apps);
  st->apps = NULL;
  free(st->fresh);
  st->fresh = NULL;
}

/* Focus modes: Do not disturb, a switch */

static void focus_show(FAR struct screen_s *s)
{
  FAR struct nset_scr_s *st = s->state;
  FAR lv_obj_t *row = list_find(&st->list, NSET_ID_DND);

  block_app_row_set(row, NULL, false, UI_T_DND, UI_T_DND_DETAIL, NULL,
                    false, !st->dnd.known ? BLOCK_TRAILER_NONE :
                    st->dnd.value.value.boolean ? BLOCK_TRAILER_ON :
                                                  BLOCK_TRAILER_OFF);
}

static void focus_changed(FAR void *arg, int index)
{
  FAR struct screen_s *s = arg;

  focus_show(s);
  ui_place(s->ui);
}

static void focus_set_done(FAR void *arg, int status, uint32_t code)
{
  FAR struct screen_s *s = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&s->ui->module, PNUT_LOG_WARNING,
               "Do not disturb not set: %d", status);
    }
}

static void focus_build(FAR struct screen_s *s)
{
  FAR struct nset_scr_s *st = s->state;

  ui_header(s, UI_ICON_MOON, UI_T_FOCUS_MODES);
  list_init(&st->list, s->root);
  block_app_row(st->list.box, NSET_ID_DND);
  block_softkeys(s->root, "", UI_T_OPEN, UI_T_BACK);
  focus_show(s);
  list_move(&st->list, 1);
  s->focus = NSET_ID_DND;

  st->dnd.owner = "notifications";
  st->dnd.key   = "dnd";
  st->watch_open = setting_open(&st->watch, s->ui->module.loop, &st->dnd,
                                1, focus_changed, s) >= 0;
}

static bool focus_key(FAR struct screen_s *s, uint8_t action, uint32_t ch)
{
  FAR struct nset_scr_s *st = s->state;

  switch (action)
    {
      case UI_ACT_UP:
      case UI_ACT_DOWN:
        return true;

      case UI_ACT_OPEN:
      case UI_ACT_SOFT_MIDDLE:
        if (st->dnd.known)
          {
            setting_set_bool(&st->watch, 0, !st->dnd.value.value.boolean,
                             focus_set_done, s);
          }

        return true;

      default:
        return false;
    }
}

static void focus_event(FAR struct screen_s *s, uint16_t id)
{
  focus_key(s, UI_ACT_OPEN, 0);
}

static void focus_leave(FAR struct screen_s *s)
{
  FAR struct nset_scr_s *st = s->state;

  if (st->watch_open)
    {
      setting_close(&st->watch);
      st->watch_open = false;
    }
}

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct screen_class_s g_scr_notif_apps =
{
  "notif-apps",
  nset_build,
  nset_key,
  nset_event,
  nset_status,
  nset_leave,
  sizeof(struct nset_scr_s)
};

const struct screen_class_s g_scr_notif_app =
{
  "notif-app",
  nset_build,
  nset_key,
  nset_event,
  nset_status,
  nset_leave,
  sizeof(struct nset_scr_s)
};

const struct screen_class_s g_scr_notif_chan =
{
  "notif-channel",
  nset_build,
  nset_key,
  nset_event,
  nset_status,
  nset_leave,
  sizeof(struct nset_scr_s)
};

const struct screen_class_s g_scr_focus =
{
  "focus",
  focus_build,
  focus_key,
  focus_event,
  NULL,
  focus_leave,
  sizeof(struct nset_scr_s)
};
