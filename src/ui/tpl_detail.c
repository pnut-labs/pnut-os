/****************************************************************************
 * pnut-os/src/ui/tpl_detail.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* An app's Detail (RFC 0037, the canvas's Cat-Detail): items of a label in
 * capitals over a value, in a column that scrolls; those the app numbers
 * take the focus, and the primary action opens the one focused, its icon
 * at its right saying what opening does.  With none focused it does
 * nothing, as in a List.  Where no item further takes the focus, W and S
 * scroll a row.
 *
 * A level (UiLevel: a volume) is a bar of steps under its label, changed
 * in place: focused, A and D step it down and up, a key held one step; a
 * tap on its bar's left or right half does the same.  Each step is drawn
 * at once, with the key's redraw, and sent to the app at once (value
 * changed, with the new value); none past its ends.  The primary action
 * on it is the screen's, as on any item; a tap on it elsewhere only
 * focuses it.  The app may replace an item (Update): a level the same as
 * drawn draws nothing.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include "apptpl.h"
#include "blocks.h"
#include "keymap.h"
#include "text.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR struct tpl_detail_s *tpl_detail_of(FAR struct screen_s *s)
{
  return &((FAR struct app_scr_s *)s->state)->t.detail;
}

/* The item focused: its index, or -1 */

static int tpl_detail_focused(FAR struct screen_s *s)
{
  FAR struct tpl_detail_s *t = tpl_detail_of(s);

  return t->list.focus != NULL ? block_id(t->list.focus) - 1 : -1;
}

static void tpl_detail_open(FAR struct screen_s *s)
{
  FAR struct tpl_detail_s *t = tpl_detail_of(s);
  int i = tpl_detail_focused(s);

  if (i >= 0 && app_primary_on(s))
    {
      app_input(s, PNUT_UI_INPUT_ACTION_ROW_OPENED, t->ids[i], 0);
    }
}

/* Whether an item holds together: a level's max 1 to BLOCK_LEVEL_MAX,
 * its value up to max
 */

static bool tpl_detail_ok(FAR const pnut_ui_item_t *item)
{
  FAR const pnut_ui_level_t *l = &item->value.level;

  return item->which_value != PNUT_UI_ITEM_LEVEL_TAG ||
         (l->max >= 1 && l->max <= BLOCK_LEVEL_MAX && l->value <= l->max);
}

/* Item i's block, made last in the column */

static FAR lv_obj_t *tpl_detail_block(FAR struct screen_s *s, int i,
                                      FAR const pnut_ui_item_t *item)
{
  FAR char *label = s->ui->texts[0];
  FAR char *value = s->ui->texts[1];
  FAR struct tpl_detail_s *t = tpl_detail_of(s);
  uint16_t id = item->id != 0 ? i + 1 : 0;

  t->ids[i]   = item->id;
  t->maxes[i] = 0;
  app_text(item->label, label, UI_TEXT_MAX);
  if (item->which_value == PNUT_UI_ITEM_LEVEL_TAG)
    {
      t->values[i] = item->value.level.value;
      t->maxes[i]  = item->value.level.max;
      return block_level(t->list.box, id, label, t->values[i],
                         t->maxes[i]);
    }

  return block_item(t->list.box, id, label,
                    item->which_value == PNUT_UI_ITEM_TEXT_TAG ?
                    app_text(item->value.text, value, UI_TEXT_MAX) : "",
                    item->id != 0 ? app_icon(item->icon) : NULL);
}

/* Level i stepped by one, down or up: drawn, then sent (the send may take
 * the app off, the screen with it); nothing past its ends, nor for an
 * item that is no level
 */

static void tpl_detail_step(FAR struct screen_s *s, int i, int by)
{
  FAR struct tpl_detail_s *t = tpl_detail_of(s);
  pnut_ui_input_t in;
  int value;

  if (i < 0 || t->maxes[i] == 0)
    {
      return;
    }

  value = t->values[i] + by;
  if (value < 0 || value > t->maxes[i])
    {
      return;
    }

  t->values[i] = value;
  block_level_set(list_find(&t->list, i + 1), NULL, value, t->maxes[i]);

  memset(&in, 0, sizeof(in));
  in.action       = PNUT_UI_INPUT_ACTION_VALUE_CHANGED;
  in.row          = t->ids[i];
  in.which_value  = PNUT_UI_INPUT_NUMBER_TAG;
  in.value.number = value;
  app_send_input(s, &in);
}

static int tpl_detail_check(FAR const pnut_ui_show_request_t *in)
{
  FAR const pnut_ui_detail_t *d = &in->content.detail;
  bool found = in->focus == 0;
  int i;
  int j;

  for (i = 0; i < d->items_count; i++)
    {
      if (!tpl_detail_ok(&d->items[i]))
        {
          return -EINVAL;
        }

      for (j = 0; d->items[i].id != 0 && j < i; j++)
        {
          if (d->items[j].id == d->items[i].id)
            {
              return -EINVAL;     /* Two items of one id */
            }
        }

      found = found || (in->focus != 0 && d->items[i].id == in->focus);
    }

  return found ? 0 : -EINVAL;
}

static int tpl_detail_build(FAR struct screen_s *s,
                            FAR const pnut_ui_show_request_t *in)
{
  FAR struct tpl_detail_s *t = tpl_detail_of(s);
  FAR const pnut_ui_detail_t *d = &in->content.detail;
  FAR lv_obj_t *row;
  int i;

  list_init(&t->list, s->root);
  t->count = d->items_count;
  for (i = 0; i < d->items_count; i++)
    {
      row = tpl_detail_block(s, i, &d->items[i]);
      if (in->focus != 0 && d->items[i].id == in->focus)
        {
          list_focus(&t->list, row);
        }
    }

  if (t->list.focus == NULL)
    {
      list_move(&t->list, 1);
    }

  s->focus = tpl_detail_focused(s) + 1;
  return 0;
}

static bool tpl_detail_key(FAR struct screen_s *s, uint8_t action,
                           uint32_t ch)
{
  FAR struct tpl_detail_s *t = tpl_detail_of(s);
  FAR struct input_s *in = s->ui->config.input;

  switch (action)
    {
      case UI_ACT_UP:
      case UI_ACT_DOWN:
        if (!list_move(&t->list, action == UI_ACT_DOWN ? 1 : -1))
          {
            /* Items that take no focus beyond: a row more of them */

            lv_obj_scroll_by_bounded(t->list.box, 0,
                                     action == UI_ACT_DOWN ? -BLOCK_ROW_H :
                                     BLOCK_ROW_H, LV_ANIM_OFF);
          }

        s->focus = tpl_detail_focused(s) + 1;
        return true;

      /* A level focused: a step, but not a held key's repeats, each of
       * which would be sent faster than an app answers
       */

      case UI_ACT_LEFT:
      case UI_ACT_RIGHT:
        if (in == NULL || !input_repeated(in))
          {
            tpl_detail_step(s, tpl_detail_focused(s),
                            action == UI_ACT_RIGHT ? 1 : -1);
          }

        return true;

      case UI_ACT_OPEN:
      case UI_ACT_SOFT_MIDDLE:
        tpl_detail_open(s);
        return true;

      default:
        return false;
    }
}

/* A tap on an item that takes the focus: focused, and opened; on a level,
 * focused only, and on its bar's halves stepped
 */

static void tpl_detail_event(FAR struct screen_s *s, uint16_t id)
{
  FAR struct tpl_detail_s *t = tpl_detail_of(s);
  uint16_t n = id & ~(BLOCK_ID_LESS | BLOCK_ID_MORE);
  FAR lv_obj_t *row = n != 0 ? list_find(&t->list, n) : NULL;

  if (row == NULL)
    {
      return;
    }

  list_focus(&t->list, row);
  s->focus = n;
  if (n != id)
    {
      tpl_detail_step(s, n - 1, (id & BLOCK_ID_MORE) != 0 ? 1 : -1);
    }
  else if (t->maxes[n - 1] == 0)
    {
      tpl_detail_open(s);
    }
}

/* An Update: the item of that id replaced, the focus kept; a level that
 * stays one set in place, drawn only where it changed
 */

static int tpl_detail_update(FAR struct screen_s *s,
                             FAR const pnut_ui_update_request_t *in)
{
  FAR struct tpl_detail_s *t = tpl_detail_of(s);
  FAR const pnut_ui_item_t *item = &in->change.item;
  FAR lv_obj_t *old;
  FAR lv_obj_t *row;
  bool focused;
  int i;

  if (in->which_change != PNUT_UI_UPDATE_REQUEST_ITEM_TAG ||
      item->id == 0 || !tpl_detail_ok(item))
    {
      return -EINVAL;
    }

  for (i = 0; i < t->count && t->ids[i] != item->id; i++)
    {
    }

  old = i < t->count ? list_find(&t->list, i + 1) : NULL;
  if (old == NULL)
    {
      return -EINVAL;
    }

  if (t->maxes[i] != 0 && item->which_value == PNUT_UI_ITEM_LEVEL_TAG)
    {
      t->values[i] = item->value.level.value;
      t->maxes[i]  = item->value.level.max;
      block_level_set(old, app_text(item->label, s->ui->texts[0],
                                    UI_TEXT_MAX),
                      t->values[i], t->maxes[i]);
      return 0;
    }

  focused = old == t->list.focus;
  row = tpl_detail_block(s, i, item);
  lv_obj_move_to_index(row, i);
  lv_obj_delete(old);
  if (focused)
    {
      t->list.focus = NULL;
      list_focus(&t->list, row);
    }

  return 0;
}

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct app_tpl_s g_tpl_detail =
{
  tpl_detail_check,
  tpl_detail_build,
  tpl_detail_key,
  tpl_detail_event,
  tpl_detail_update,
  NULL,
  NULL,
  N_("Open")                      /* Translated where drawn */
};
