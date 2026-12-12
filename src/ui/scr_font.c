/****************************************************************************
 * pnut-os/src/ui/scr_font.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Settings › Font (Proto-Settings-Font): the font packs, Pnut Pixel
 * first, each row its name in the text, as every row's (bold for the one
 * in use, which is marked), what it draws in Small, and a line of sample
 * in the pack's own text.  Another chosen, the owner confirms ("Restart
 * with ttyp0"), the choice is written and Power restarts the device, as a
 * language is (scr_language.c): the pack is read once, at the start, so a
 * screen's fonts never change under it.  Refused, or not answered, the
 * pack in use is written back and the owner told.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>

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

#define FONT_ROW     1            /* The first pack's row; the next ones' on */

/* Every pack's sample, in its own font, as the board shows it: Polish,
 * Ukrainian, and a time
 */

#define FONT_SAMPLE  "Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 \xc2\xb7 " \
                     "\xd0\x87\xd0\xb6\xd0\xb0\xd0\xba \xc2\xb7 14:07"

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct font_scr_s
{
  struct list_s list;
  FAR lv_obj_t *message;
  int to;                         /* The pack the offer is for */
  char offer[UI_TEXT_MAX];        /* "Restart with ttyp0" */
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR struct ui_s *font_ui(FAR struct pnut_power_client_s *client)
{
  return (FAR struct ui_s *)((FAR char *)client -
                             offsetof(struct ui_s, power));
}

/* A word under the rows, the board's none until a restart is asked */

static void font_message(FAR struct screen_s *s, FAR const char *text)
{
  FAR struct font_scr_s *st = s->state;

  block_set_text(st->message, text);
  lv_obj_remove_flag(st->message, LV_OBJ_FLAG_HIDDEN);
}

/* Power's answer: restarting, or the pack in use written back */

static void font_restart_done(FAR struct pnut_power_client_s *client,
                              int status, FAR const pnut_power_reply_t *out,
                              FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct ui_s *ui = font_ui(client);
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
          font_message(s, UI_T_RESTARTING);
        }

      return;                     /* Power stops this program next */
    }

  ui->restarting = false;
  ret = theme_pack_save(ui->config.font, g_theme_pack->id);
  pnut_log(&ui->module, PNUT_LOG_WARNING,
           "Power did not restart: %d; the font stays (%d)", status, ret);
  if (s != NULL)
    {
      font_message(s, UI_T_FONT_FAILED);
    }
}

/* Confirmed: the choice written, then Power asked */

static void font_restart(FAR struct screen_s *s)
{
  FAR struct font_scr_s *st = s->state;
  FAR struct ui_s *ui = s->ui;
  FAR struct pnut_power_client_s *power = ui_power(ui);
  pnut_power_restart_request_t req;
  int ret;

  if (ui->restarting)
    {
      return;
    }

  ret = theme_pack_save(ui->config.font, g_theme_packs[st->to].id);
  if (ret < 0)
    {
      pnut_log(&ui->module, PNUT_LOG_WARNING,
               "Cannot write the font: %d", ret);
      font_message(s, UI_T_FONT_FAILED);
      return;
    }

  memset(&req, 0, sizeof(req));
  ui->restarting = true;
  if (power == NULL ||
      pnut_power_restart(power, &req, 0, font_restart_done,
                         (FAR void *)(uintptr_t)s->serial) < 0)
    {
      font_restart_done(&ui->power, PNUT_STATUS_UNAVAILABLE, NULL, NULL,
                        (FAR void *)(uintptr_t)s->serial);
    }
}

static void font_chosen(FAR struct screen_s *s, int index)
{
  if (index == 0)
    {
      font_restart(s);
    }
}

/* A row chosen: the pack in use, nothing; another, the offer */

static void font_open(FAR struct screen_s *s)
{
  FAR struct font_scr_s *st = s->state;
  FAR const char * const items[2] =
  {
    st->offer, UI_T_CANCEL
  };

  int to;

  if (st->list.focus == NULL || s->ui->restarting)
    {
      return;
    }

  to = (int)block_id(st->list.focus) - FONT_ROW;
  if (to < 0 || to >= THEME_PACKS || &g_theme_packs[to] == g_theme_pack)
    {
      return;
    }

  st->to = to;
  snprintf(st->offer, sizeof(st->offer), UI_T_FONT_RESTART,
           g_theme_packs[to].name);
  ui_options(s, items, 2, font_chosen);
}

static void font_build(FAR struct screen_s *s)
{
  FAR struct font_scr_s *st = s->state;
  FAR const struct theme_pack_s *pack;
  FAR lv_obj_t *row;
  int i;

  /* Connected now, so that it is by the time the owner confirms */

  ui_power(s->ui);

  ui_header(s, UI_ICON_SETTINGS, UI_T_FONT);
  list_init(&st->list, s->root);
  for (i = 0; i < THEME_PACKS; i++)
    {
      pack = &g_theme_packs[i];
      row  = block_row(st->list.box, FONT_ROW + i,
                       pack == g_theme_pack ? UI_ICON_RADIO_ON :
                                              UI_ICON_RADIO,
                       pack->name, _(pack->about));
      block_row_fonts(row, pack == g_theme_pack ? &g_ui_text_bold :
                                                  &g_ui_text, &g_ui_small);
      block_row_sample(row, pack->text, FONT_SAMPLE);
    }

  st->message = lv_label_create(st->list.box);
  theme_label(st->message, &g_ui_text);
  lv_label_set_long_mode(st->message, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(st->message, lv_pct(100));
  lv_obj_set_style_pad_hor(st->message, 8, 0);
  lv_obj_set_style_pad_ver(st->message, 4, 0);
  lv_label_set_text(st->message, "");
  lv_obj_add_flag(st->message, LV_OBJ_FLAG_HIDDEN);

  block_softkeys(s->root, "", UI_T_SELECT, UI_T_BACK);
  list_move(&st->list, 1);
  s->focus = FONT_ROW;
}

static bool font_key(FAR struct screen_s *s, uint8_t action, uint32_t ch)
{
  FAR struct font_scr_s *st = s->state;

  switch (action)
    {
      case UI_ACT_UP:
      case UI_ACT_DOWN:
        list_move(&st->list, action == UI_ACT_DOWN ? 1 : -1);
        s->focus = block_id(st->list.focus);
        return true;

      case UI_ACT_OPEN:
      case UI_ACT_SOFT_MIDDLE:
        font_open(s);
        return true;

      default:
        return false;
    }
}

static void font_event(FAR struct screen_s *s, uint16_t id)
{
  FAR struct font_scr_s *st = s->state;
  FAR lv_obj_t *row = list_find(&st->list, id);

  if (row != NULL)
    {
      list_focus(&st->list, row);
      s->focus = id;
      font_open(s);
    }
}

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct screen_class_s g_scr_font =
{
  "font",
  font_build,
  font_key,
  font_event,
  NULL,
  NULL,
  sizeof(struct font_scr_s)
};
