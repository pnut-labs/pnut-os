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
 *
 * Above the items, a headline (UiHeadline), which takes no focus, its time
 * kept as the days pass, and which the app may replace in place, drawn only
 * where it changed; and a chart (UiChart, chart.c), the first to take the
 * focus.  Focused, A and D move the chart's window as they step a level: at
 * once, a key held one move, the app told (value changed, with the
 * window's number), the header's page showing it.  The window the owner
 * moved to stays through the app's Updates of the chart, until its next
 * Show.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include "apptpl.h"
#include "blocks.h"
#include "describe.h"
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

/* Focus an item or the chart.  The first of them brings the headline over
 * it back into view, where both have room: of a chart, whose notes may
 * need more than the screen, its plot.
 */

static void tpl_detail_focus(FAR struct screen_s *s, FAR lv_obj_t *row)
{
  FAR struct tpl_detail_s *t = tpl_detail_of(s);
  FAR lv_obj_t *first;
  uint32_t i = 0;

  if (row == t->list.focus)
    {
      return;
    }

  list_focus(&t->list, row);
  s->focus = tpl_detail_focused(s) + 1;
  if (!t->headed)
    {
      return;
    }

  while ((first = lv_obj_get_child(t->list.box, i)) != row &&
         block_id(first) == 0)
    {
      i++;
    }

  if (first == row)
    {
      lv_obj_scroll_to_y(t->list.box, 0, LV_ANIM_OFF);
      lv_obj_scroll_to_view(row == t->chart.block ? t->chart.plot : row,
                            LV_ANIM_OFF);
    }
}

/* The chart shows a window: its number in the header, in the page's place,
 * from two on; and the column, if the window has fewer notes and is
 * scrolled past its end, scrolled back to it
 */

static void tpl_detail_page(FAR struct screen_s *s)
{
  FAR struct tpl_detail_s *t = tpl_detail_of(s);

  lv_obj_update_layout(t->list.box);
  lv_obj_readjust_scroll(t->list.box, LV_ANIM_OFF);
  if (s->header != NULL)
    {
      block_header_page(s->header, t->chart.window, t->chart.windows);
    }
}

/* Whether a headline holds together: a time that can be written, a number's
 * decimals no more than are.  One with nothing in it is drawn empty: its
 * value may be of a kind only a newer system UI knows.
 */

static bool tpl_detail_headline_ok(FAR const pnut_ui_headline_t *h)
{
  switch (h->which_value)
    {
      case PNUT_UI_HEADLINE_AT_TAG:
        return describe_time_ok(h->value.at);

      case PNUT_UI_HEADLINE_NUMBER_TAG:
        return h->value.number.decimals <= CHART_DECIMALS;

      default:
        return true;
    }
}

/* A headline's time as it is written now, into the first of the texts */

static FAR const char *tpl_detail_at(FAR struct screen_s *s, int64_t at)
{
  FAR const struct ui_status_s *status = &s->ui->status;
  FAR char *value = s->ui->texts[0];
  struct tm now;
  struct tm tm;

  status_local(status, status_now(status), &now);
  status_local(status, (time_t)at, &tm);
  describe_when(&now, &tm, value, UI_TEXT_MAX);
  return value;
}

/* A headline's value and its lines each have a text of the system UI's */

#if BLOCK_HEADLINE_LINES >= UI_TEXTS
#  error "A headline has more lines than there are texts"
#endif

/* The headline as the app gives it, in a Show or an Update, written into
 * its block, made last in the column if there is none yet
 */

static void tpl_detail_headline(FAR struct screen_s *s,
                                FAR const pnut_ui_headline_t *h)
{
  FAR struct tpl_detail_s *t = tpl_detail_of(s);
  FAR char *value = s->ui->texts[0];
  FAR const char *lines[BLOCK_HEADLINE_LINES];
  char unit[sizeof(h->value.number.unit) * 4];
  char bold[sizeof(h->bold) * 4];
  int i;

  value[0] = '\0';
  switch (h->which_value)
    {
      case PNUT_UI_HEADLINE_TEXT_TAG:
        app_text(h->value.text, value, UI_TEXT_MAX);
        break;

      case PNUT_UI_HEADLINE_AT_TAG:
        tpl_detail_at(s, h->value.at);
        break;

      case PNUT_UI_HEADLINE_NUMBER_TAG:
        app_text(h->value.number.unit, unit, sizeof(unit));
        describe_number(h->value.number.value, h->value.number.decimals,
                        unit, value, UI_TEXT_MAX);
        break;

      case PNUT_UI_HEADLINE_DURATION_TAG:
        describe_duration(h->value.duration, value, UI_TEXT_MAX);
        break;

      default:
        break;                    /* None, or a newer system UI's */
    }

  for (i = 0; i < BLOCK_HEADLINE_LINES; i++)
    {
      lines[i] = i < h->lines_count ?
                 app_text(h->lines[i], s->ui->texts[1 + i],
                          UI_TEXT_MAX) : "";
    }

  if (t->head == NULL)
    {
      t->head = block_headline(t->list.box);
    }

  block_headline_set(t->head, app_icon(h->icon), value,
                     app_text(h->bold, bold, sizeof(bold)), lines);
  t->timed = h->which_value == PNUT_UI_HEADLINE_AT_TAG;
  t->at    = t->timed ? h->value.at : 0;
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

/* The chart's window moved by one, back or on: drawn, then sent, as a
 * level's step; nothing past the first or the last
 */

static void tpl_detail_window(FAR struct screen_s *s, int by)
{
  FAR struct tpl_detail_s *t = tpl_detail_of(s);
  pnut_ui_input_t in;

  if (!chart_move(&t->chart, by))
    {
      return;
    }

  t->moved = true;
  tpl_detail_page(s);

  memset(&in, 0, sizeof(in));
  in.action       = PNUT_UI_INPUT_ACTION_VALUE_CHANGED;
  in.row          = t->ids[TPL_DETAIL_CHART];
  in.which_value  = PNUT_UI_INPUT_NUMBER_TAG;
  in.value.number = t->chart.window + 1;
  app_send_input(s, &in);
}

/* A and D, or a tap on its left or right half, on what has the focus */

static void tpl_detail_side(FAR struct screen_s *s, int i, int by)
{
  if (i == TPL_DETAIL_CHART)
    {
      tpl_detail_window(s, by);
    }
  else
    {
      tpl_detail_step(s, i, by);
    }
}

static int tpl_detail_check(FAR const pnut_ui_show_request_t *in)
{
  FAR const pnut_ui_detail_t *d = &in->content.detail;
  bool found = in->focus == 0 || (d->has_chart && d->chart.id == in->focus);
  int i;
  int j;

  if ((d->has_headline && !tpl_detail_headline_ok(&d->headline)) ||
      (d->has_chart && !chart_ok(&d->chart)))
    {
      return -EINVAL;
    }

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

      if (d->has_chart && d->items[i].id == d->chart.id)
        {
          return -EINVAL;         /* The chart's (never 0) */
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
  t->headed = d->has_headline || d->has_chart;
  if (d->has_headline)
    {
      tpl_detail_headline(s, &d->headline);
    }

  if (d->has_chart)
    {
      t->ids[TPL_DETAIL_CHART] = d->chart.id;
      chart_make(&t->chart, t->list.box, TPL_DETAIL_CHART + 1,
                 &s->ui->status);
      chart_set(&t->chart, &d->chart, 0);
      tpl_detail_page(s);
    }

  t->count = d->items_count;
  for (i = 0; i < d->items_count; i++)
    {
      row = tpl_detail_block(s, i, &d->items[i]);
      if (in->focus != 0 && d->items[i].id == in->focus)
        {
          tpl_detail_focus(s, row);
        }
    }

  /* The one named, or the first: the chart, if there is one */

  if (t->list.focus == NULL)
    {
      row = list_beside(&t->list, 1);
      if (row != NULL)
        {
          tpl_detail_focus(s, row);
        }
    }

  return 0;
}

static bool tpl_detail_key(FAR struct screen_s *s, uint8_t action,
                           uint32_t ch)
{
  FAR struct tpl_detail_s *t = tpl_detail_of(s);
  FAR struct input_s *in = s->ui->config.input;
  FAR lv_obj_t *row;

  switch (action)
    {
      case UI_ACT_UP:
      case UI_ACT_DOWN:
        row = list_beside(&t->list, action == UI_ACT_DOWN ? 1 : -1);
        if (row != NULL)
          {
            tpl_detail_focus(s, row);
          }
        else
          {
            /* Items that take no focus beyond: a row more of them */

            lv_obj_scroll_by_bounded(t->list.box, 0,
                                     action == UI_ACT_DOWN ? -BLOCK_ROW_H :
                                     BLOCK_ROW_H, LV_ANIM_OFF);
          }

        return true;

      /* A level focused: a step; the chart: its window; but not a held
       * key's repeats, each of which would be sent faster than an app
       * answers
       */

      case UI_ACT_LEFT:
      case UI_ACT_RIGHT:
        if (in == NULL || !input_repeated(in))
          {
            tpl_detail_side(s, tpl_detail_focused(s),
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

/* A tap on an item that takes the focus: focused, and opened; on a level
 * or the chart, focused only, and on its bar's or its plot's halves
 * stepped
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

  tpl_detail_focus(s, row);
  if (n != id)
    {
      tpl_detail_side(s, n - 1, (id & BLOCK_ID_MORE) != 0 ? 1 : -1);
    }
  else if (t->maxes[n - 1] == 0 && n - 1 != TPL_DETAIL_CHART)
    {
      tpl_detail_open(s);
    }
}

/* The headline replaced in place: no other block moves, as its height is
 * the same whatever it holds
 */

static int tpl_detail_update_headline(FAR struct screen_s *s,
                                      FAR const pnut_ui_headline_t *h)
{
  if (tpl_detail_of(s)->head == NULL || !tpl_detail_headline_ok(h))
    {
      return -EINVAL;
    }

  tpl_detail_headline(s, h);
  return 0;
}

/* The chart of that id replaced in place: the focus kept, and the window
 * the owner moved to, or the last if there are fewer now
 */

static int tpl_detail_update_chart(FAR struct screen_s *s,
                                   FAR const pnut_ui_chart_t *in)
{
  FAR struct tpl_detail_s *t = tpl_detail_of(s);

  if (t->chart.block == NULL || in->id != t->ids[TPL_DETAIL_CHART] ||
      !chart_ok(in))
    {
      return -EINVAL;
    }

  chart_set(&t->chart, in, t->moved ? t->chart.window + 1 : 0);
  tpl_detail_page(s);
  return 0;
}

/* An Update: the item of that id replaced, the focus kept; a level that
 * stays one set in place, drawn only where it changed; or the headline, or
 * the chart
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

  if (in->which_change == PNUT_UI_UPDATE_REQUEST_HEADLINE_TAG)
    {
      return tpl_detail_update_headline(s, &in->change.headline);
    }

  if (in->which_change == PNUT_UI_UPDATE_REQUEST_CHART_TAG)
    {
      return tpl_detail_update_chart(s, &in->change.chart);
    }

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
  lv_obj_move_to_index(row, lv_obj_get_index(old));
  lv_obj_delete(old);
  if (focused)
    {
      t->list.focus = NULL;
      list_focus(&t->list, row);
    }

  return 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void tpl_detail_tick(FAR struct screen_s *s)
{
  FAR struct tpl_detail_s *t = tpl_detail_of(s);

  if (t->timed)
    {
      block_headline_value(t->head, tpl_detail_at(s, t->at));
    }

  if (t->chart.block != NULL)
    {
      chart_tick(&t->chart);
    }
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
