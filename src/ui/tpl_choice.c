/****************************************************************************
 * pnut-os/src/ui/tpl_choice.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Choice template (RFC 0037, the canvas's Cat-Choice): one of
 * several, each item with its radio, its title and what it means, the one
 * chosen marked and focused first; a note under them.  Select (the middle
 * softkey, Enter, a tap) makes the choice; the radio moves to it as the
 * app is told.  On a screen, Back is the app's; as a sheet (app.c), Back
 * and Cancel cancel it.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include "apptpl.h"
#include "blocks.h"
#include "icons.h"
#include "keymap.h"
#include "text.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CHOICE_ROW_H  52          /* Cat-Choice's, with what each means */
#define CHOICE_NOTE_PAD  10       /* Around the note */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR struct tpl_choice_s *choice_of(FAR struct screen_s *s)
{
  return &((FAR struct app_scr_s *)s->state)->t.choice;
}

/* The radios: the one of index i marked, the others not */

static void choice_mark(FAR struct tpl_choice_s *t, int chosen)
{
  FAR lv_obj_t *row;
  int i;

  for (i = 0; i < t->count; i++)
    {
      row = list_find(&t->list, t->base + i + 1);
      if (row != NULL)
        {
          block_set_text(lv_obj_get_child(row, 0), i == chosen ?
                         UI_ICON_RADIO_ON : UI_ICON_RADIO);
        }
    }
}

static void choice_made(FAR struct screen_s *s)
{
  FAR struct tpl_choice_s *t = choice_of(s);
  uint32_t id = tpl_choice_focused(t);

  if (id != 0 && app_primary_on(s))
    {
      choice_mark(t, block_id(t->list.focus) - t->base - 1);
      app_input(s, PNUT_UI_INPUT_ACTION_CHOICE_MADE, id, 0);
    }
}

static int choice_build(FAR struct screen_s *s,
                        FAR const pnut_ui_show_request_t *in)
{
  FAR struct tpl_choice_s *t = choice_of(s);
  FAR lv_obj_t *note;

  list_init(&t->list, s->root);
  tpl_choice_rows(s, t, t->list.box, in, CHOICE_ROW_H, 0);
  if (in->content.choice.note[0] != '\0')
    {
      /* Under the items, at the foot of the screen (Cat-Choice): more of
       * them than fit above it scroll, and never run under it
       */

      note = lv_label_create(s->root);
      theme_label(note, &g_ui_text);
      lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
      lv_obj_set_width(note, 240 - 2 * CHOICE_NOTE_PAD);
      lv_label_set_text(note, app_text(in->content.choice.note,
                                       s->ui->text_long, UI_TEXT_LONG));
      lv_obj_align(note, LV_ALIGN_BOTTOM_LEFT, CHOICE_NOTE_PAD,
                   -BLOCK_FOOTER_H - CHOICE_NOTE_PAD);
      lv_obj_update_layout(note);
      lv_obj_set_height(t->list.box, 320 - BLOCK_HEADER_H -
                                     BLOCK_FOOTER_H - 2 * CHOICE_NOTE_PAD -
                                     lv_obj_get_height(note));
      if (t->list.focus != NULL)
        {
          lv_obj_update_layout(t->list.box);
          lv_obj_scroll_to_view(t->list.focus, LV_ANIM_OFF);
        }
    }

  s->focus = t->list.focus != NULL ? block_id(t->list.focus) : 0;
  return 0;
}

static bool choice_key(FAR struct screen_s *s, uint8_t action, uint32_t ch)
{
  FAR struct tpl_choice_s *t = choice_of(s);

  switch (action)
    {
      case UI_ACT_UP:
      case UI_ACT_DOWN:
        list_move(&t->list, action == UI_ACT_DOWN ? 1 : -1);
        s->focus = block_id(t->list.focus);
        return true;

      case UI_ACT_OPEN:
      case UI_ACT_SOFT_MIDDLE:
        choice_made(s);
        return true;

      default:
        return false;
    }
}

static void choice_event(FAR struct screen_s *s, uint16_t id)
{
  FAR struct tpl_choice_s *t = choice_of(s);
  FAR lv_obj_t *row = list_find(&t->list, id);

  if (row != NULL)
    {
      list_focus(&t->list, row);
      s->focus = id;
      choice_made(s);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int tpl_choice_check(FAR const pnut_ui_show_request_t *in)
{
  FAR const pnut_ui_choice_t *c = &in->content.choice;
  bool chosen = c->chosen == 0;
  bool focus = in->focus == 0;
  int i;
  int j;

  if (c->items_count == 0)
    {
      return -EINVAL;
    }

  for (i = 0; i < c->items_count; i++)
    {
      if (c->items[i].id == 0)
        {
          return -EINVAL;
        }

      for (j = 0; j < i; j++)
        {
          if (c->items[j].id == c->items[i].id)
            {
              return -EINVAL;
            }
        }

      chosen = chosen || c->items[i].id == c->chosen;
      focus  = focus || c->items[i].id == in->focus;
    }

  return chosen && focus ? 0 : -EINVAL;
}

void tpl_choice_rows(FAR struct screen_s *s, FAR struct tpl_choice_s *t,
                     FAR lv_obj_t *parent,
                     FAR const pnut_ui_show_request_t *in, int32_t h,
                     uint16_t base)
{
  FAR const pnut_ui_choice_t *c = &in->content.choice;
  FAR char *title = s->ui->texts[0];
  FAR char *detail = s->ui->texts[1];
  FAR lv_obj_t *focus = NULL;
  FAR lv_obj_t *row;
  uint32_t want = in->focus != 0 ? in->focus : c->chosen;
  int i;

  t->list.box   = parent;
  t->list.focus = NULL;
  t->count      = c->items_count;
  t->base       = base;
  for (i = 0; i < c->items_count; i++)
    {
      t->ids[i] = c->items[i].id;
      row = block_row(parent, base + i + 1,
                      c->items[i].id == c->chosen ? UI_ICON_RADIO_ON :
                                                    UI_ICON_RADIO,
                      app_text(c->items[i].title, title, UI_TEXT_MAX),
                      c->items[i].detail[0] != '\0' ?
                      app_text(c->items[i].detail, detail, UI_TEXT_MAX) :
                      NULL);
      block_row_height(row, h);
      if (c->items[i].id == want)
        {
          focus = row;
        }
    }

  if (focus != NULL)
    {
      list_focus(&t->list, focus);
    }
  else
    {
      list_move(&t->list, 1);
    }
}

uint32_t tpl_choice_focused(FAR struct tpl_choice_s *t)
{
  int i = t->list.focus != NULL ?
          block_id(t->list.focus) - t->base - 1 : -1;

  return i >= 0 && i < t->count ? t->ids[i] : 0;
}

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct app_tpl_s g_tpl_choice =
{
  tpl_choice_check,
  choice_build,
  choice_key,
  choice_event,
  NULL,
  NULL,
  NULL,
  N_("Select")                    /* Translated where drawn */
};
