/****************************************************************************
 * pnut-os/src/ui/tpl_conversation.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* An app's Conversation (RFC 0037, the canvas's Cat-Conversation): its
 * bubbles in a column that scrolls, the newest at the foot, the owner's on
 * the right framed solid, others' on the left dotted, each with a line of
 * its network's icon, its time (formatted here), a few words more and the
 * owner's mark; under them the composer, the network it goes by and the
 * field, with the app's hint under it.
 *
 * The composer has the keys first: letters type, Enter or the primary
 * action submits the text (never an empty one), Find and W leave it for
 * the newest bubble.  On the bubbles W and S move, S past the newest goes
 * back to the composer, W past the oldest asks the app for the older page
 * once, until it answers (an empty page, more still set, lets W ask
 * again); Enter or E opens the bubble focused (row opened, its id: the
 * app shows the whole message), the middle softkey, the composer's, does
 * nothing there; Options name the bubble focused.  A live composer echoes
 * its text at most every 0.5 s, the first echo 0.5 s after the first key.
 *
 * It holds 30 bubbles: past them the far end makes room.  An older page
 * drops the newest, and while they are gone S past the newest held asks
 * the app for the thread again (its newest, the composer: a Show, which
 * answers it) and a new bubble is not added; a new bubble drops the
 * oldest.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pnut/timer.h>

#include "apptpl.h"
#include "blocks.h"
#include "describe.h"
#include "icons.h"
#include "keymap.h"
#include "status.h"
#include "text.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Cat-Conversation: bubbles 176 px at most, 8 px in, 6 apart; the
 * composer's row 34 px, its hint's line 12 more
 */

#define CONV_BUBBLE_W    176
#define CONV_PAD         8
#define CONV_GAP         6
#define CONV_ROW_H       34
#define CONV_HINT_H      12
#define CONV_ECHO_MS     500
#define CONV_DRAFT       481      /* ui.proto's UiField.text */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR struct tpl_conv_s *conv_of(FAR struct screen_s *s)
{
  return &((FAR struct app_scr_s *)s->state)->t.conv;
}

/* A dotted frame: Cat-Conversation's others' bubbles */

static void conv_dotted(FAR lv_event_t *e)
{
  FAR lv_obj_t *obj = lv_event_get_current_target(e);
  FAR lv_layer_t *layer = lv_event_get_layer(e);
  lv_draw_line_dsc_t dsc;
  lv_area_t a;

  lv_obj_get_coords(obj, &a);
  lv_draw_line_dsc_init(&dsc);
  dsc.color      = lv_color_black();
  dsc.width      = 1;
  dsc.dash_width = 1;
  dsc.dash_gap   = 1;

  dsc.p1.x = a.x1;
  dsc.p1.y = a.y1;
  dsc.p2.x = a.x2;
  dsc.p2.y = a.y1;
  lv_draw_line(layer, &dsc);
  dsc.p1.y = a.y2;
  dsc.p2.y = a.y2;
  lv_draw_line(layer, &dsc);
  dsc.p1.x = a.x1;
  dsc.p1.y = a.y1;
  dsc.p2.x = a.x1;
  dsc.p2.y = a.y2;
  lv_draw_line(layer, &dsc);
  dsc.p1.x = a.x2;
  dsc.p2.x = a.x2;
  lv_draw_line(layer, &dsc);
}

/* The mark's icon: Msg-Spec's clock, tick, two ticks, a disc with a "!" */

static FAR const char *conv_mark(int mark)
{
  switch (mark)
    {
      case PNUT_UI_BUBBLE_MARK_SENDING:
        return UI_ICON_CLOCK;

      case PNUT_UI_BUBBLE_MARK_DELIVERED:
        return UI_ICON_TICK;

      case PNUT_UI_BUBBLE_MARK_READ:
        return UI_ICON_TICKS;

      case PNUT_UI_BUBBLE_MARK_FAILED:
        return UI_ICON_ALERT;

      default:
        return NULL;
    }
}

static void conv_label(FAR lv_obj_t *parent, FAR const lv_font_t *font,
                       FAR const char *text)
{
  FAR lv_obj_t *label = lv_label_create(parent);

  theme_label(label, font);
  lv_label_set_text(label, text);
}

/* A bubble's look: its frame, inverted when focused */

static void conv_paint(FAR struct tpl_conv_s *t, int i)
{
  FAR lv_obj_t *frame = lv_obj_get_child(t->items[i], t->froms & (1 << i) ?
                                         1 : 0);
  bool focused = t->focus == i;

  lv_obj_set_style_bg_opa(frame, focused ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
  lv_obj_set_style_bg_color(frame, lv_color_black(), 0);
  lv_obj_set_style_text_color(frame, focused ? lv_color_white() :
                                              lv_color_black(), 0);
}

/* A bubble's column made, as the n-th of the column (oldest first) */

static FAR lv_obj_t *conv_make(FAR struct screen_s *s,
                               FAR const pnut_ui_bubble_t *b, int n,
                               FAR bool *from)
{
  FAR struct tpl_conv_s *t = conv_of(s);
  FAR char *text = s->ui->text_long;
  FAR char *line = s->ui->texts[0];
  FAR const char *mark;
  FAR lv_obj_t *item;
  FAR lv_obj_t *frame;
  FAR lv_obj_t *label;
  FAR lv_obj_t *meta;
  struct tm now;
  struct tm at;
  size_t len;

  item = lv_obj_create(t->box);
  theme_box(item);
  lv_obj_move_to_index(item, n + 1);    /* After the spacer */
  lv_obj_set_size(item, lv_pct(100), LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(item, LV_FLEX_FLOW_COLUMN);
  /* The track, as wide as its widest part, at the right for the owner's,
   * its parts at its right too
   */

  lv_obj_set_flex_align(item, LV_FLEX_ALIGN_START,
                        b->out ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START,
                        b->out ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START);
  lv_obj_set_style_pad_row(item, 2, 0);

  /* A group's sender, over the bubble (Msg-Thread-Quiet) */

  *from = b->from[0] != '\0';
  if (*from)
    {
      conv_label(item, &g_ui_small,
                 app_text(b->from, line, UI_TEXT_MAX));
    }

  frame = lv_obj_create(item);
  theme_box(frame);
  lv_obj_set_size(frame, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  lv_obj_set_style_max_width(frame, CONV_BUBBLE_W, 0);
  lv_obj_set_style_pad_hor(frame, CONV_PAD, 0);
  lv_obj_set_style_pad_ver(frame, 5, 0);
  if (b->out)
    {
      lv_obj_set_style_border_width(frame, 1, 0);
      lv_obj_set_style_border_color(frame, lv_color_black(), 0);
    }
  else
    {
      lv_obj_add_event_cb(frame, conv_dotted, LV_EVENT_DRAW_MAIN_END,
                          NULL);
    }

  /* Its text, an ellipsis after it when the app cut it */

  app_text(b->text, text, UI_TEXT_LONG);
  len = strlen(text);
  if (b->cut && len + 4 < UI_TEXT_LONG)
    {
      strlcpy(text + len, "\xe2\x80\xa6", UI_TEXT_LONG - len);
    }

  label = lv_label_create(frame);
  theme_label(label, &g_ui_text);
  lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
  lv_obj_set_style_max_width(label, CONV_BUBBLE_W - 2 * CONV_PAD, 0);
  lv_obj_set_width(label, LV_SIZE_CONTENT);
  lv_label_set_text(label, text);

  /* The line under it: the network's icon, the time, more, the mark */

  meta = lv_obj_create(item);
  theme_box(meta);
  lv_obj_set_size(meta, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(meta, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(meta, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(meta, 4, 0);
  if (app_icon(b->icon) != NULL)
    {
      conv_label(meta, &g_ui_icons_11, app_icon(b->icon));
    }

  if (b->at != 0)
    {
      status_local(&s->ui->status, status_now(&s->ui->status), &now);
      status_local(&s->ui->status, (time_t)b->at, &at);
      describe_stamp_week(&now, &at, line, UI_TEXT_MAX);
      conv_label(meta, &g_ui_small, line);
    }

  if (b->meta[0] != '\0')
    {
      conv_label(meta, &g_ui_small,
                 app_text(b->meta, line, UI_TEXT_MAX));
    }

  mark = b->out ? conv_mark(b->mark) : NULL;
  if (mark != NULL)
    {
      conv_label(meta, &g_ui_icons_12, mark);
    }

  return item;
}

/* The index of a bubble's id, or -1 */

static int conv_find(FAR struct tpl_conv_s *t, uint32_t id)
{
  int i;

  for (i = 0; id != 0 && i < t->count; i++)
    {
      if (t->ids[i] == id)
        {
          return i;
        }
    }

  return -1;
}

/* Take the bubble at i off, the focus kept on the same bubble */

static void conv_drop(FAR struct tpl_conv_s *t, int i)
{
  uint32_t froms = t->froms;

  lv_obj_delete(t->items[i]);
  memmove(&t->items[i], &t->items[i + 1],
          (t->count - i - 1) * sizeof(t->items[0]));
  memmove(&t->ids[i], &t->ids[i + 1],
          (t->count - i - 1) * sizeof(t->ids[0]));
  t->froms = (froms & ((1u << i) - 1)) | ((froms >> 1) & ~((1u << i) - 1));
  t->count--;
  if (t->focus == i)
    {
      t->focus = i < t->count ? i : t->count - 1;  /* -1: none left */
    }
  else if (t->focus > i)
    {
      t->focus--;
    }
}

/* Put a bubble at index n (0: the oldest; count: the newest); full, the
 * far end makes room
 */

static void conv_put(FAR struct screen_s *s, FAR const pnut_ui_bubble_t *b,
                     int n)
{
  FAR struct tpl_conv_s *t = conv_of(s);
  bool from;

  if (t->count == TPL_CONV_KEPT)
    {
      if (n == 0)
        {
          conv_drop(t, t->count - 1);   /* An older one: the newest goes */
          t->newer = true;
        }
      else
        {
          conv_drop(t, 0);              /* A newer one: the oldest goes */
          t->more = true;
          n--;
        }
    }

  memmove(&t->items[n + 1], &t->items[n],
          (t->count - n) * sizeof(t->items[0]));
  memmove(&t->ids[n + 1], &t->ids[n], (t->count - n) * sizeof(t->ids[0]));
  t->froms = (t->froms & ((1u << n) - 1)) |
             ((t->froms << 1) & ~((1u << (n + 1)) - 1));
  t->items[n] = conv_make(s, b, n, &from);
  t->ids[n] = b->id;
  t->froms |= from ? 1u << n : 0;
  t->count++;
  if (t->focus >= n)
    {
      t->focus++;
    }

  conv_paint(t, n);
}

/* The focus on a bubble (its index) or the composer (-1) */

static void conv_focus(FAR struct screen_s *s, int i)
{
  FAR struct tpl_conv_s *t = conv_of(s);
  int old = t->focus;

  t->focus = i;
  if (old >= 0 && old < t->count)
    {
      conv_paint(t, old);
    }

  if (i >= 0)
    {
      conv_paint(t, i);
      lv_obj_update_layout(t->box);
      lv_obj_scroll_to_view(t->items[i], LV_ANIM_OFF);
    }
  else if (t->count > 0)
    {
      lv_obj_update_layout(t->box);
      lv_obj_scroll_to_view(t->items[t->count - 1], LV_ANIM_OFF);
    }

  if (t->has_field)
    {
      block_text_focus(&t->field, i < 0);
    }

  tpl_conv_typing(s);
  s->focus = i < 0 ? 0 : i + 1;
}

/* The live echo: the text as it is now, if it changed.  The next echo's
 * timer is started before the event is sent: a send may take the app off
 * (its events wait), the screen with it, whose leave then cancels the
 * timer; nothing of the screen is touched after the send.
 */

static void conv_echo_due(FAR struct pnut_loop_s *loop,
                          FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct screen_s *s = arg;
  FAR struct tpl_conv_s *t = conv_of(s);

  t->echo = NULL;
  if (t->typed)
    {
      t->typed = false;
      pnut_timer_start(loop, CONV_ECHO_MS, 0, conv_echo_due, s, &t->echo);
      app_text_event(s, t->field.text, true);
    }
}

static void conv_typed(FAR struct screen_s *s)
{
  FAR struct tpl_conv_s *t = conv_of(s);

  if (!t->live)
    {
      return;
    }

  t->typed = true;
  if (t->echo == NULL)
    {
      pnut_timer_start(s->ui->module.loop, CONV_ECHO_MS, 0, conv_echo_due,
                       s, &t->echo);
    }
}

static void conv_submit(FAR struct screen_s *s)
{
  FAR struct tpl_conv_s *t = conv_of(s);

  if (t->has_field && t->focus < 0 && t->field.len > 0 &&
      app_primary_on(s))
    {
      t->typed = false;
      app_text_event(s, t->field.text, false);
    }
}

static int conv_check(FAR const pnut_ui_show_request_t *in)
{
  FAR const pnut_ui_conversation_t *c = &in->content.conversation;
  int i;
  int j;

  for (i = 0; i < c->bubbles_count; i++)
    {
      for (j = 0; c->bubbles[i].id != 0 && j < i; j++)
        {
          if (c->bubbles[j].id == c->bubbles[i].id)
            {
              return -EINVAL;     /* Two bubbles of one id */
            }
        }
    }

  return c->has_field && c->field.max > CONV_DRAFT - 1 ? -EINVAL : 0;
}

static int conv_build(FAR struct screen_s *s,
                      FAR const pnut_ui_show_request_t *in)
{
  FAR const pnut_ui_conversation_t *c = &in->content.conversation;
  FAR struct tpl_conv_s *t = conv_of(s);
  FAR char *line = s->ui->texts[0];
  FAR lv_obj_t *row;
  int32_t composer = c->has_field ? CONV_ROW_H + CONV_HINT_H : 0;
  int32_t content = 320 - BLOCK_HEADER_H - BLOCK_FOOTER_H;
  int i;

  t->more = c->more;
  t->has_field = c->has_field;
  t->live = c->has_field && c->field.live;
  t->focus = -1;

  t->box = lv_obj_create(s->root);
  theme_box(t->box);
  lv_obj_set_pos(t->box, 0, BLOCK_HEADER_H);
  lv_obj_set_size(t->box, 240, content - composer);
  lv_obj_set_flex_flow(t->box, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(t->box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                        LV_FLEX_ALIGN_START);
  lv_obj_set_style_pad_row(t->box, CONV_GAP, 0);
  lv_obj_set_style_pad_hor(t->box, CONV_PAD, 0);
  lv_obj_set_style_pad_ver(t->box, CONV_GAP, 0);
  lv_obj_add_flag(t->box, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_scroll_dir(t->box, LV_DIR_VER);
  lv_obj_set_scrollbar_mode(t->box, LV_SCROLLBAR_MODE_OFF);

  /* A spacer that takes what the bubbles leave: few of them sit at the
   * foot; more scroll, from the foot up (content above the top would not)
   */

  row = lv_obj_create(t->box);
  theme_box(row);
  lv_obj_set_size(row, lv_pct(100), 0);
  lv_obj_set_flex_grow(row, 1);

  for (i = 0; i < c->bubbles_count; i++)
    {
      conv_put(s, &c->bubbles[i], t->count);
    }

  /* The composer: the network it goes by, the field, the hint under it */

  if (c->has_field)
    {
      t->draft = malloc(CONV_DRAFT);
      if (t->draft == NULL)
        {
          return -ENOMEM;
        }

      row = lv_obj_create(s->root);
      theme_box(row);
      lv_obj_set_pos(row, 0, BLOCK_HEADER_H + content - composer);
      lv_obj_set_size(row, 240, CONV_ROW_H);
      lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
      lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                            LV_FLEX_ALIGN_CENTER);
      lv_obj_set_style_pad_hor(row, CONV_PAD, 0);
      lv_obj_set_style_pad_column(row, 6, 0);
      block_rule(s->root, 0, BLOCK_HEADER_H + content - composer, 240,
                 true);

      if (c->field.via[0] != '\0')
        {
          if (app_icon(c->field.via_icon) != NULL)
            {
              conv_label(row, &g_ui_icons_12, app_icon(c->field.via_icon));
            }

          conv_label(row, &g_ui_small,
                     app_text(c->field.via, line, UI_TEXT_MAX));
        }

      block_text(row, &t->field, t->draft, CONV_DRAFT,
                 c->field.max != 0 ? c->field.max : CONV_DRAFT - 1,
                 app_text(c->field.placeholder, t->placeholder,
                          sizeof(t->placeholder)));
      lv_obj_set_flex_grow(t->field.box, 1);
      block_text_set(&t->field, c->field.text);

      t->hint = lv_label_create(s->root);
      theme_label(t->hint, &g_ui_small);
      lv_obj_set_width(t->hint, 240 - 2 * CONV_PAD);
      lv_obj_set_style_text_align(t->hint, LV_TEXT_ALIGN_RIGHT, 0);
      lv_obj_set_pos(t->hint, CONV_PAD,
                     BLOCK_HEADER_H + content - CONV_HINT_H);
      lv_label_set_text(t->hint, app_text(c->field.hint, line,
                                          UI_TEXT_MAX));
      conv_focus(s, -1);
    }
  else
    {
      conv_focus(s, t->count - 1);
    }

  return 0;
}

static bool conv_key(FAR struct screen_s *s, uint8_t action)
{
  FAR struct tpl_conv_s *t = conv_of(s);

  /* The composer's: typing, submitting, leaving it upwards */

  if (t->has_field && t->focus < 0)
    {
      switch (action)
        {
          case UI_ACT_CONFIRM:
          case UI_ACT_OPEN:
          case UI_ACT_SOFT_MIDDLE:
            conv_submit(s);
            return true;

          case UI_ACT_UP:
          case UI_ACT_LEAVE_FIELD:
            if (t->count > 0)
              {
                conv_focus(s, t->count - 1);
              }

            return true;

          default:
            return false;
        }
    }

  switch (action)
    {
      case UI_ACT_UP:
        if (t->focus > 0)
          {
            conv_focus(s, t->focus - 1);
          }
        else if (t->more && !t->asked)
          {
            t->asked = true;
            app_page_needed(s, t->count);
          }

        return true;

      case UI_ACT_OPEN:
        if (t->focus >= 0 && t->focus < t->count)
          {
            app_input(s, PNUT_UI_INPUT_ACTION_ROW_OPENED, t->ids[t->focus],
                      0);
          }

        return true;

      case UI_ACT_DOWN:
        if (t->focus < t->count - 1)
          {
            conv_focus(s, t->focus + 1);
          }
        else if (t->newer)
          {
            if (!t->asked)
              {
                t->asked = true;      /* The thread comes again */
                app_newest_needed(s);
              }
          }
        else if (t->has_field)
          {
            conv_focus(s, -1);
          }

        return true;

      default:
        return false;
    }
}

/* A typed character or Delete: the field's, when it has the keys */

static bool conv_char(FAR struct screen_s *s, uint8_t action, uint32_t ch)
{
  FAR struct tpl_conv_s *t = conv_of(s);

  if (!t->has_field || t->focus >= 0 ||
      (action != UI_ACT_CHAR && action != UI_ACT_DELETE))
    {
      return false;
    }

  block_text_key(&t->field, action, ch);
  conv_typed(s);
  return true;
}

static int conv_update(FAR struct screen_s *s,
                       FAR const pnut_ui_update_request_t *in)
{
  FAR struct tpl_conv_s *t = conv_of(s);
  FAR char *line = s->ui->texts[0];
  uint32_t was = t->focus >= 0 ? t->ids[t->focus] : 0;
  bool focused;
  int i;

  switch (in->which_change)
    {
      case PNUT_UI_UPDATE_REQUEST_BUBBLE_TAG:
        i = conv_find(t, in->change.bubble.id);
        if (i >= 0)
          {
            /* Replaced in its place, the focus kept on it: Options name
             * the bubble drawn focused, never its neighbour
             */

            focused = t->focus == i;
            conv_drop(t, i);
            conv_put(s, &in->change.bubble, i);
            if (focused)
              {
                t->focus = i;
              }
          }
        else if (t->newer)
          {
            return 0;             /* Newer than those held: not added */
          }
        else
          {
            conv_put(s, &in->change.bubble, t->count);
            i = t->count - 1;
          }

        /* Drawn again where the focus is now: on the bubble replaced, or
         * on another when the one focused made room
         */

        if (t->focus < 0 || t->focus == i || t->ids[t->focus] != was)
          {
            conv_focus(s, t->focus);
          }

        return 0;

      case PNUT_UI_UPDATE_REQUEST_REMOVED_TAG:
        i = conv_find(t, in->change.removed);
        if (i >= 0)
          {
            conv_drop(t, i);
            conv_focus(s, t->count == 0 ? -1 : t->focus);
          }

        return 0;

      case PNUT_UI_UPDATE_REQUEST_HINT_TAG:
        if (t->has_field)
          {
            lv_label_set_text(t->hint, app_text(in->change.hint, line,
                                                UI_TEXT_MAX));
          }

        return 0;

      case PNUT_UI_UPDATE_REQUEST_DRAFT_TAG:
        if (t->has_field)
          {
            block_text_set(&t->field, in->change.draft);
            t->typed = false;
          }

        return 0;

      default:
        return -EINVAL;
    }
}

static void conv_leave(FAR struct screen_s *s)
{
  FAR struct tpl_conv_s *t = conv_of(s);

  if (t->echo != NULL)
    {
      pnut_timer_cancel(s->ui->module.loop, t->echo);
      t->echo = NULL;
    }

  if (t->draft != NULL)
    {
      explicit_bzero(t->draft, CONV_DRAFT);
      free(t->draft);
      t->draft = NULL;
    }
}

static bool conv_keys(FAR struct screen_s *s, uint8_t action, uint32_t ch)
{
  return conv_char(s, action, ch) || conv_key(s, action);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

uint32_t tpl_conv_focused(FAR struct screen_s *s)
{
  FAR struct tpl_conv_s *t = conv_of(s);

  return t->focus >= 0 ? t->ids[t->focus] : 0;
}

void tpl_conv_typing(FAR struct screen_s *s)
{
  FAR struct app_scr_s *st = s->state;
  FAR struct tpl_conv_s *t = conv_of(s);

  if (st->sheet.screen == 0)
    {
      ui_typing(s, t->has_field && t->focus < 0);
    }
}

bool tpl_conv_filled(FAR struct screen_s *s)
{
  return conv_of(s)->field.len > 0;
}

void tpl_conv_bubbles(FAR struct screen_s *s,
                      FAR const pnut_ui_bubbles_request_t *in)
{
  FAR struct tpl_conv_s *t = conv_of(s);
  int i;

  /* Only the page asked, from where it was asked; one from elsewhere (a
   * bubble came or went meanwhile) is dropped, and W asks again
   */

  if (!t->asked || in->first != t->count)
    {
      t->asked = false;
      return;
    }

  t->asked = false;
  t->more  = in->more;
  for (i = in->bubbles_count - 1; i >= 0; i--)
    {
      if (conv_find(t, in->bubbles[i].id) < 0)
        {
          conv_put(s, &in->bubbles[i], 0);
        }
    }

  if (t->focus >= 0)
    {
      conv_focus(s, t->focus);
    }
}

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct app_tpl_s g_tpl_conversation =
{
  conv_check,
  conv_build,
  conv_keys,
  NULL,
  conv_update,
  NULL,
  conv_leave,
  N_("Send")                      /* Translated where drawn */
};
