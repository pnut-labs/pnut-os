/****************************************************************************
 * pnut-os/src/ui/tpl_form.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Form template (RFC 0037, the canvas's Cat-Form): rows the owner
 * changes, one under the other.  A text row is typed in place: Enter, the
 * middle softkey or a tap gives it the keys, and Enter, Back or leaving it
 * commits it (Text, with the row; submitted by Enter or the middle
 * softkey, not by leaving).  A switch toggles in place (value changed,
 * with its new value).  A choice, a value, a day and a time open
 * (row opened): the app answers with its picker, then replaces the row.
 * The system UI formats a day and a time.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "apptpl.h"
#include "blocks.h"
#include "describe.h"
#include "keymap.h"
#include "text.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FORM_MINUTES  (24 * 60)

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR struct tpl_form_s *form_of(FAR struct screen_s *s)
{
  return &((FAR struct app_scr_s *)s->state)->t.form;
}

/* The row focused: its index, or -1 */

static int form_focused(FAR struct tpl_form_s *t)
{
  return t->list.focus != NULL ? block_id(t->list.focus) - 1 : -1;
}

/* Whether a row holds together: an id, and the value its kind takes */

static bool form_row_ok(FAR const pnut_ui_form_row_t *r)
{
  FAR const pnut_ui_day_t *d = &r->value.day;

  if (r->id == 0)
    {
      return false;
    }

  switch (r->kind)
    {
      case PNUT_UI_FORM_ROW_KIND_TEXT:
      case PNUT_UI_FORM_ROW_KIND_CHOICE:
      case PNUT_UI_FORM_ROW_KIND_VALUE:
        return r->which_value == 0 ||
               r->which_value == PNUT_UI_FORM_ROW_TEXT_TAG;

      case PNUT_UI_FORM_ROW_KIND_SWITCH:
        return r->which_value == PNUT_UI_FORM_ROW_ON_TAG;

      case PNUT_UI_FORM_ROW_KIND_DATE:
        return r->which_value == PNUT_UI_FORM_ROW_DAY_TAG &&
               d->year >= 1900 && d->year <= 9999 &&
               d->month >= 1 && d->month <= 12 &&
               d->day >= 1 && d->day <= 31;

      case PNUT_UI_FORM_ROW_KIND_TIME:
        return r->which_value == PNUT_UI_FORM_ROW_MINUTES_TAG &&
               r->value.minutes < FORM_MINUTES;

      default:
        return false;
    }
}

/* A row's value as drawn */

static FAR const char *form_value(FAR const pnut_ui_form_row_t *r,
                                  FAR char *out, size_t size)
{
  switch (r->which_value)
    {
      case PNUT_UI_FORM_ROW_TEXT_TAG:
        return app_text(r->value.text, out, size);

      case PNUT_UI_FORM_ROW_DAY_TAG:
        describe_day(r->value.day.year, r->value.day.month,
                     r->value.day.day, out, size);
        return out;

      case PNUT_UI_FORM_ROW_MINUTES_TAG:
        snprintf(out, size, "%02u:%02u",
                 (unsigned int)(r->value.minutes / 60),
                 (unsigned int)(r->value.minutes % 60));
        return out;

      default:
        out[0] = '\0';
        return out;
    }
}

/* Row i's block, made in the list at its place */

static FAR lv_obj_t *form_block(FAR struct screen_s *s, int i)
{
  FAR struct tpl_form_s *t = form_of(s);
  FAR const pnut_ui_form_row_t *r = &t->rows[i];
  FAR char *label = s->ui->texts[0];
  FAR char *value = s->ui->texts[1];
  FAR lv_obj_t *row;

  app_text(r->label, label, UI_TEXT_MAX);
  form_value(r, value, UI_TEXT_MAX);

  switch (r->kind)
    {
      case PNUT_UI_FORM_ROW_KIND_TEXT:
        row = block_form_text(t->list.box, i + 1, label, value);
        break;

      case PNUT_UI_FORM_ROW_KIND_CHOICE:
        row = block_row(t->list.box, i + 1, NULL, label, value);
        block_row_chevron(row);
        break;

      case PNUT_UI_FORM_ROW_KIND_SWITCH:
        row = block_switch_row(t->list.box, i + 1, label, r->value.on);
        break;

      default:
        row = block_row(t->list.box, i + 1, NULL, label, NULL);
        block_row_more(row, value);
        break;
    }

  block_keep_weights(row);              /* Cat-Form: focus inverts only */
  lv_obj_move_to_index(row, i);
  return row;
}

/* The field's text gone, its box's label left as it is */

static void form_wipe(FAR struct tpl_form_s *t)
{
  explicit_bzero(t->field.text, sizeof(t->field.text));
  explicit_bzero(t->field.shown, sizeof(t->field.shown));
  t->field.len   = 0;
  t->field.label = NULL;
}

/* The text row being typed: committed (submitted, or the row left), or
 * (cancel) left as it was
 */

static void form_stop(FAR struct screen_s *s, bool commit, bool submitted)
{
  FAR struct tpl_form_s *t = form_of(s);
  FAR pnut_ui_form_row_t *r;
  int i = t->editing;

  if (i < 0)
    {
      return;
    }

  r = &t->rows[i];
  t->editing = -1;
  if (commit)
    {
      strlcpy(r->value.text, t->field.text, sizeof(r->value.text));
      r->which_value = PNUT_UI_FORM_ROW_TEXT_TAG;
      app_text_row(s, r->id, r->value.text, false, submitted);
    }

  lv_label_set_text(t->field.label,
                    form_value(r, s->ui->texts[1], UI_TEXT_MAX));
  form_wipe(t);
  if (t->list.focus != NULL)
    {
      block_focus(t->list.focus, true);
    }

  ui_typing(s, false);
}

/* The focused text row given the keys: its text in the field, over the
 * box's label, with the cursor
 */

static void form_edit(FAR struct screen_s *s, int i)
{
  FAR struct tpl_form_s *t = form_of(s);
  FAR const pnut_ui_form_row_t *r = &t->rows[i];
  FAR lv_obj_t *row = t->list.focus;

  memset(&t->field, 0, sizeof(t->field));
  t->field.max = BLOCK_FIELD_MAX;
  if (r->which_value == PNUT_UI_FORM_ROW_TEXT_TAG)
    {
      strlcpy(t->field.text, r->value.text, sizeof(t->field.text));
      t->field.len = strlen(t->field.text);
    }

  t->field.label   = block_form_text_label(row);
  t->field.focused = true;
  t->editing       = i;
  block_focus(row, false);
  block_field_show(&t->field);
  ui_typing(s, true);
}

/* The primary action on the focused row */

static void form_act(FAR struct screen_s *s)
{
  FAR struct tpl_form_s *t = form_of(s);
  FAR pnut_ui_form_row_t *r;
  pnut_ui_input_t in;
  int i = form_focused(t);

  if (i < 0 || !app_primary_on(s))
    {
      return;
    }

  r = &t->rows[i];
  switch (r->kind)
    {
      case PNUT_UI_FORM_ROW_KIND_TEXT:
        form_edit(s, i);
        break;

      case PNUT_UI_FORM_ROW_KIND_SWITCH:
        r->value.on = !r->value.on;
        block_switch_set(t->list.focus, r->value.on);
        memset(&in, 0, sizeof(in));
        in.action      = PNUT_UI_INPUT_ACTION_VALUE_CHANGED;
        in.row         = r->id;
        in.which_value = PNUT_UI_INPUT_ON_TAG;
        in.value.on    = r->value.on;
        app_send_input(s, &in);
        break;

      default:
        app_input(s, PNUT_UI_INPUT_ACTION_ROW_OPENED, r->id, 0);
        break;
    }
}

static void form_move(FAR struct screen_s *s, int by)
{
  FAR struct tpl_form_s *t = form_of(s);

  list_move(&t->list, by);
  s->focus = form_focused(t) + 1;
}

static int form_check(FAR const pnut_ui_show_request_t *in)
{
  FAR const pnut_ui_form_t *f = &in->content.form;
  bool found = in->focus == 0;
  int i;
  int j;

  if (f->rows_count == 0)
    {
      return -EINVAL;
    }

  for (i = 0; i < f->rows_count; i++)
    {
      if (!form_row_ok(&f->rows[i]))
        {
          return -EINVAL;
        }

      for (j = 0; j < i; j++)
        {
          if (f->rows[j].id == f->rows[i].id)
            {
              return -EINVAL;     /* Two rows of one id */
            }
        }

      found = found || f->rows[i].id == in->focus;
    }

  return found ? 0 : -EINVAL;
}

static int form_build(FAR struct screen_s *s,
                      FAR const pnut_ui_show_request_t *in)
{
  FAR struct tpl_form_s *t = form_of(s);
  FAR const pnut_ui_form_t *f = &in->content.form;
  FAR lv_obj_t *row;
  int i;

  t->count   = f->rows_count;
  t->editing = -1;
  memcpy(t->rows, f->rows, sizeof(t->rows[0]) * f->rows_count);
  list_init(&t->list, s->root);
  for (i = 0; i < t->count; i++)
    {
      row = form_block(s, i);
      if (in->focus != 0 && t->rows[i].id == in->focus)
        {
          list_focus(&t->list, row);
        }
    }

  if (t->list.focus == NULL)
    {
      list_move(&t->list, 1);
    }

  s->focus = form_focused(t) + 1;
  return 0;
}

static bool form_key(FAR struct screen_s *s, uint8_t action, uint32_t ch)
{
  FAR struct tpl_form_s *t = form_of(s);

  /* A text row being typed: characters and Delete are its own; left and
   * right (Find held with A or D, an Editor's cursor) nothing, as it has
   * no cursor; Enter, the middle softkey and Find+E submit it; Back, the
   * Options key and leaving it commit it, not submitted
   */

  if (t->editing >= 0)
    {
      switch (action)
        {
          case UI_ACT_CHAR:
          case UI_ACT_DELETE:
            block_field_key(&t->field, action, ch);
            return true;

          case UI_ACT_LEFT:
          case UI_ACT_RIGHT:
            return true;          /* Still typed */

          case UI_ACT_UP:
          case UI_ACT_DOWN:
            form_stop(s, true, false);
            form_move(s, action == UI_ACT_DOWN ? 1 : -1);
            return true;

          case UI_ACT_CONFIRM:
          case UI_ACT_SOFT_MIDDLE:
          case UI_ACT_OPEN:
            form_stop(s, true, true);
            return true;

          default:
            form_stop(s, true, false);
            return true;          /* Never the screen's Back */
        }
    }

  switch (action)
    {
      case UI_ACT_UP:
      case UI_ACT_DOWN:
        form_move(s, action == UI_ACT_DOWN ? 1 : -1);
        return true;

      case UI_ACT_OPEN:
      case UI_ACT_SOFT_MIDDLE:
        form_act(s);
        return true;

      default:
        return false;
    }
}

/* A tap on a row: focused, and its action; a tap elsewhere while typing
 * commits the text
 */

static void form_event(FAR struct screen_s *s, uint16_t id)
{
  FAR struct tpl_form_s *t = form_of(s);
  FAR lv_obj_t *row = list_find(&t->list, id);

  if (t->editing >= 0)
    {
      if (t->editing == id - 1)
        {
          return;
        }

      form_stop(s, true, false);
    }

  if (row != NULL)
    {
      list_focus(&t->list, row);
      s->focus = id;
      form_act(s);
    }
}

/* An Update: the row of that id replaced, typing in it given up */

static int form_update(FAR struct screen_s *s,
                       FAR const pnut_ui_update_request_t *in)
{
  FAR struct tpl_form_s *t = form_of(s);
  FAR const pnut_ui_form_row_t *r = &in->change.form_row;
  FAR lv_obj_t *old;
  FAR lv_obj_t *row;
  bool focused;
  int i;

  if (in->which_change != PNUT_UI_UPDATE_REQUEST_FORM_ROW_TAG ||
      !form_row_ok(r))
    {
      return -EINVAL;
    }

  for (i = 0; i < t->count && t->rows[i].id != r->id; i++)
    {
    }

  if (i == t->count)
    {
      return -EINVAL;
    }

  if (t->editing == i)
    {
      form_stop(s, false, false);
    }

  old     = list_find(&t->list, i + 1);
  focused = old != NULL && old == t->list.focus;
  t->rows[i] = *r;
  row = form_block(s, i);
  if (old != NULL)
    {
      lv_obj_delete(old);
    }

  if (focused)
    {
      t->list.focus = NULL;
      list_focus(&t->list, row);
    }

  return 0;
}

static void form_leave(FAR struct screen_s *s)
{
  FAR struct tpl_form_s *t = form_of(s);

  form_wipe(t);
  t->editing = -1;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void tpl_form_commit(FAR struct screen_s *s)
{
  form_stop(s, true, false);
}

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct app_tpl_s g_tpl_form =
{
  form_check,
  form_build,
  form_key,
  form_event,
  form_update,
  NULL,
  form_leave,
  N_("Change")                    /* Translated where drawn */
};
