/****************************************************************************
 * pnut-os/src/ui/scr_language.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Settings › Language (RFC 0037, #88), as the canvas's Cat-Choice:
 * English, built in, then the pack in the slot (or each pack, should more
 * be copied in, in the order of their codes), each by its own name, the
 * one in use marked.  Another chosen, the owner confirms ("Restart in
 * Polski"), the choice is written and Power restarts the device; refused,
 * or not answered, the choice is put back and the owner told, so the
 * device never runs with a language saved but not in use.  An empty slot:
 * English alone, and a line saying so; packs come from outside (copied
 * into the slot by hand for now).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>

#include <pnut/language.h>
#include <pnut/log.h>

#include "blocks.h"
#include "icons.h"
#include "keymap.h"
#include "list.h"
#include "text.h"
#include "theme.h"
#include "ui.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define LANG_ENGLISH  1
#define LANG_PACK     2           /* The first pack's; the next ones' on */
#define LANG_PACKS    8           /* Packs offered at most */

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct lang_scr_s
{
  struct list_s list;
  FAR lv_obj_t *message;
  struct pnut_language_s packs[LANG_PACKS];
  int npacks;
  int using;                      /* The one in use: its pack, -1 English */
  int to;                         /* The one the offer is for, alike */
  char offer[UI_TEXT_MAX];        /* "Restart in Polski" */
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR struct ui_s *lang_ui(FAR struct pnut_power_client_s *client)
{
  return (FAR struct ui_s *)((FAR char *)client -
                             offsetof(struct ui_s, power));
}

static void lang_message(FAR struct screen_s *s, FAR const char *text)
{
  FAR struct lang_scr_s *st = s->state;

  block_set_text(st->message, text);
  lv_obj_remove_flag(st->message, LV_OBJ_FLAG_HIDDEN);
}

/* Power's answer: restarting, or the choice put back */

static void lang_restart_done(FAR struct pnut_power_client_s *client,
                              int status, FAR const pnut_power_reply_t *out,
                              FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct ui_s *ui = lang_ui(client);
  FAR struct screen_s *s = ui_find(ui, (uint32_t)(uintptr_t)arg);
  int ret;

  if (!ui->restarting)
    {
      return;
    }

  if (status == PNUT_STATUS_OK)
    {
      if (s != NULL)
        {
          lang_message(s, UI_T_RESTARTING);
        }

      return;                     /* Power stops this program next */
    }

  ui->restarting = false;
  ret = pnut_language_choose(ui_locale(ui), ui->lang_back);
  pnut_log(&ui->module, PNUT_LOG_WARNING,
           "Power did not restart: %d; the language stays (%d)", status,
           ret);
  if (s != NULL)
    {
      lang_message(s, UI_T_RESTART_FAILED);
    }
}

/* Confirmed: the choice written, then Power asked */

static void lang_restart(FAR struct screen_s *s)
{
  FAR struct lang_scr_s *st = s->state;
  FAR struct ui_s *ui = s->ui;
  FAR struct pnut_power_client_s *power = ui_power(ui);
  pnut_power_restart_request_t req;
  int ret;

  if (ui->restarting)
    {
      return;
    }

  strlcpy(ui->lang_back, st->using < 0 ? "" : st->packs[st->using].code,
          sizeof(ui->lang_back));
  ret = pnut_language_choose(ui_locale(ui),
                             st->to < 0 ? NULL : st->packs[st->to].code);
  if (ret < 0)
    {
      pnut_log(&ui->module, PNUT_LOG_WARNING,
               "Cannot write the language: %d", ret);
      lang_message(s, UI_T_RESTART_FAILED);
      return;
    }

  memset(&req, 0, sizeof(req));
  ui->restarting = true;
  if (power == NULL ||
      pnut_power_restart(power, &req, 0, lang_restart_done,
                         (FAR void *)(uintptr_t)s->serial) < 0)
    {
      lang_restart_done(&ui->power, PNUT_STATUS_UNAVAILABLE, NULL, NULL,
                        (FAR void *)(uintptr_t)s->serial);
    }
}

static void lang_chosen(FAR struct screen_s *s, int index)
{
  if (index == 0)
    {
      lang_restart(s);
    }
}

/* A row chosen: the language in use, nothing; another, the offer */

static void lang_open(FAR struct screen_s *s)
{
  FAR struct lang_scr_s *st = s->state;
  FAR const char * const items[2] =
  {
    st->offer, UI_T_CANCEL
  };

  int to;

  if (st->list.focus == NULL || s->ui->restarting)
    {
      return;
    }

  to = (int)block_id(st->list.focus) - LANG_PACK;   /* English: -1 */
  if (to == st->using || to >= st->npacks)
    {
      return;
    }

  st->to = to;
  snprintf(st->offer, sizeof(st->offer), UI_T_LANG_RESTART,
           to < 0 ? UI_T_ENGLISH : st->packs[to].name);
  ui_options(s, items, 2, lang_chosen);
}

/* The packs, and which one is in use; that one is offered even past the
 * most a list holds, in place of the last
 */

static void lang_packs(FAR struct lang_scr_s *st, FAR const char *dir)
{
  char using[PNUT_LANGUAGE_MAX];
  int i;

  st->npacks = pnut_language_list(dir, st->packs, LANG_PACKS);
  st->using  = -1;
  if (pnut_language_load(dir, using, sizeof(using)) < 0)
    {
      return;
    }

  for (i = 0; i < st->npacks; i++)
    {
      if (strcmp(st->packs[i].code, using) == 0)
        {
          st->using = i;
          return;
        }
    }

  st->using = st->npacks < LANG_PACKS ? st->npacks++ : LANG_PACKS - 1;
  strlcpy(st->packs[st->using].code, using,
          sizeof(st->packs[st->using].code));
  pnut_language_name(dir, using, st->packs[st->using].name,
                     sizeof(st->packs[st->using].name));
}

static void lang_build(FAR struct screen_s *s)
{
  FAR struct lang_scr_s *st = s->state;
  int i;

  lang_packs(st, ui_locale(s->ui));

  /* Connected now, so that it is by the time the owner confirms */

  ui_power(s->ui);

  ui_header(s, UI_ICON_SETTINGS, UI_T_LANGUAGE);
  list_init(&st->list, s->root);
  block_row(st->list.box, LANG_ENGLISH,
            st->using < 0 ? UI_ICON_RADIO_ON : UI_ICON_RADIO, UI_T_ENGLISH,
            NULL);
  for (i = 0; i < st->npacks; i++)
    {
      block_row(st->list.box, LANG_PACK + i,
                i == st->using ? UI_ICON_RADIO_ON : UI_ICON_RADIO,
                st->packs[i].name, NULL);
    }

  st->message = lv_label_create(st->list.box);
  theme_label(st->message, &g_ui_sans_12);
  lv_label_set_long_mode(st->message, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(st->message, lv_pct(100));
  lv_obj_set_style_pad_hor(st->message, 8, 0);
  lv_obj_set_style_pad_ver(st->message, 4, 0);
  if (st->npacks > 0)
    {
      lv_obj_add_flag(st->message, LV_OBJ_FLAG_HIDDEN);
    }
  else
    {
      block_set_text(st->message, UI_T_LANG_NONE);
    }

  block_softkeys(s->root, "", UI_T_SELECT, UI_T_BACK);
  list_move(&st->list, 1);
  s->focus = LANG_ENGLISH;
}

static bool lang_key(FAR struct screen_s *s, uint8_t action, uint32_t ch)
{
  FAR struct lang_scr_s *st = s->state;

  switch (action)
    {
      case UI_ACT_UP:
      case UI_ACT_DOWN:
        list_move(&st->list, action == UI_ACT_DOWN ? 1 : -1);
        s->focus = block_id(st->list.focus);
        return true;

      case UI_ACT_OPEN:
      case UI_ACT_SOFT_MIDDLE:
        lang_open(s);
        return true;

      default:
        return false;
    }
}

static void lang_event(FAR struct screen_s *s, uint16_t id)
{
  FAR struct lang_scr_s *st = s->state;
  FAR lv_obj_t *row = list_find(&st->list, id);

  if (row != NULL)
    {
      list_focus(&st->list, row);
      s->focus = id;
      lang_open(s);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void ui_language_name(FAR struct ui_s *ui, FAR char *name, size_t size)
{
  FAR const char *dir = ui_locale(ui);
  char using[PNUT_LANGUAGE_MAX];

  if (pnut_language_load(dir, using, sizeof(using)) < 0)
    {
      strlcpy(name, UI_T_ENGLISH, size);
    }
  else
    {
      pnut_language_name(dir, using, name, size);
    }
}

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct screen_class_s g_scr_language =
{
  "language",
  lang_build,
  lang_key,
  lang_event,
  NULL,
  NULL,
  sizeof(struct lang_scr_s)
};
