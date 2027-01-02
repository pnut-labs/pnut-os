/****************************************************************************
 * pnut-os/src/ui/app.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The open app's screen (RFC 0037): one screen on the system UI's stack,
 * the app's top screen as its last Show described it.  The header carries
 * the app's icon (its manifest's) and the screen's title; the softkeys,
 * Options when the app gave any, the primary action, Back.  Back and the
 * primary action go to the app; the template draws the content and takes
 * the other keys.  A new Show replaces the screen whole.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pnut/log.h>

#include "app.h"
#include "apps.h"
#include "apptpl.h"
#include "blocks.h"
#include "describe.h"
#include "full.h"
#include "glue.h"
#include "host.h"
#include "icons.h"
#include "keymap.h"
#include "text.h"
#include "theme.h"
#include "ui.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The sheet's frame (Cat-Confirm): above the softkeys, 6 px from the
 * left and 10 from the right, a 2 px border and the canvas's 4 px offset
 * shadow; its parts in a column, 10 px in, 8 apart
 */

#define APP_SHEET_X       6
#define APP_SHEET_W       (240 - APP_SHEET_X - 10)
#define APP_SHEET_FOOT    40
#define APP_SHEET_PAD     10
#define APP_SHEET_GAP     8
#define APP_SHEET_SHADOW  4

/* The views' menu (Cat-List-View): under the title, 150 px wide, its
 * heading 20 px, its rows 30; its rows' ids, and a tap outside it
 */

#define APP_MENU_X        22
#define APP_MENU_Y        40
#define APP_MENU_W        150
#define APP_MENU_HEAD     20
#define APP_MENU_ROW      30
#define APP_MENU_ID       0x300
#define APP_MENU_OUTSIDE  (APP_MENU_ID + 0xff)

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct app_icon_s
{
  FAR const char *name;
  FAR const char *glyph;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct app_icon_s g_app_icons[] =
{
  UI_ICON_TABLE
};

/* The letters the key map steers with (RFC 0019's suggested map): never
 * an option's
 */

static const char g_app_steering[] = "wasdqe";

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR struct app_scr_s *app_state(FAR struct screen_s *s)
{
  return s->state;
}

/* The template a Show names, or NULL */

static FAR const struct app_tpl_s *
app_template(FAR const pnut_ui_show_request_t *in)
{
  switch (in->which_content)
    {
      case PNUT_UI_SHOW_REQUEST_LIST_TAG:
        return &g_tpl_list;

      case PNUT_UI_SHOW_REQUEST_DETAIL_TAG:
        return &g_tpl_detail;

      case PNUT_UI_SHOW_REQUEST_EMPTY_TAG:
        return &g_tpl_empty;

      case PNUT_UI_SHOW_REQUEST_BUSY_TAG:
        return &g_tpl_busy;

      case PNUT_UI_SHOW_REQUEST_CONVERSATION_TAG:
        return &g_tpl_conversation;

      case PNUT_UI_SHOW_REQUEST_FORM_TAG:
        return &g_tpl_form;

      case PNUT_UI_SHOW_REQUEST_CHOICE_TAG:
        return &g_tpl_choice;

      case PNUT_UI_SHOW_REQUEST_EDITOR_TAG:
        return &g_tpl_editor;
      case PNUT_UI_SHOW_REQUEST_READOUT_TAG:
        return &g_tpl_readout;
      case PNUT_UI_SHOW_REQUEST_MONTH_TAG:
        return &g_tpl_month;
      case PNUT_UI_SHOW_REQUEST_GRID_TAG:
        return &g_tpl_grid;
      case PNUT_UI_SHOW_REQUEST_BOARD_TAG:
        return &g_tpl_board;

      default:
        return NULL;
    }
}

/* The app's screen on the stack, or NULL */

static FAR struct screen_s *app_screen(FAR struct ui_s *ui)
{
  int i;

  for (i = ui->depth - 1; i >= 0; i--)
    {
      if (ui->stack[i]->cls == &g_scr_app)
        {
          return ui->stack[i];
        }
    }

  return NULL;
}

/* The letters of count options, or of a Confirm's answers: one that
 * steers, one that is no letter, or one used already among them is left off
 * ('\0'), and logged
 */

static void app_letters(FAR struct screen_s *s,
                        FAR const pnut_ui_option_t *in, int count,
                        FAR char *letters)
{
  FAR struct host_app_s *app = host_app(&s->ui->host);
  char c;
  int i;
  int j;

  for (i = 0; i < count; i++)
    {
      c = in[i].letter[0];
      if (c >= 'A' && c <= 'Z')
        {
          c = c - 'A' + 'a';
        }

      if (c != '\0' && (c < 'a' || c > 'z' ||
                        strchr(g_app_steering, c) != NULL))
        {
          c = '\0';
        }

      for (j = 0; c != '\0' && j < i; j++)
        {
          if (letters[j] == c)
            {
              c = '\0';
            }
        }

      if (c == '\0' && in[i].letter[0] != '\0')
        {
          pnut_log(&s->ui->module, PNUT_LOG_WARNING,
                   "app %s: option %d drawn without its letter",
                   app != NULL ? app->id : "?", i);
        }

      letters[i] = c;
    }
}

static void app_options(FAR struct screen_s *s,
                        FAR const pnut_ui_show_request_t *in)
{
  FAR struct app_scr_s *st = app_state(s);
  int i;

  st->noptions = in->options_count;
  for (i = 0; i < st->noptions; i++)
    {
      st->option_ids[i] = in->options[i].id;
      strlcpy(st->options[i], in->options[i].label,
              sizeof(st->options[i]));
    }

  app_letters(s, in->options, st->noptions, st->letters);
}

/* Whether a sheet over the whole screen, a picker, has the header */

static bool app_picker(FAR struct app_scr_s *st)
{
  return st->sheet.screen != 0 && (st->sheet.kind == APP_SHEET_TIME ||
                                   st->sheet.kind == APP_SHEET_DATE);
}

/* Whether views hold together (UiViews): ids not 0 and apart, labels,
 * the view shown among them; beside 7 of the app's options at most, as
 * Options › View is one more
 */

static int app_views_check(FAR const pnut_ui_views_t *v, uint32_t noptions)
{
  bool shown = v->view == 0;
  int i;
  int j;

  if (v->views_count == 0)
    {
      return shown ? 0 : -EINVAL;
    }

  if (noptions >= APP_OPTIONS)
    {
      return -EINVAL;
    }

  for (i = 0; i < v->views_count; i++)
    {
      if (v->views[i].id == 0 || v->views[i].label[0] == '\0')
        {
          return -EINVAL;
        }

      for (j = 0; j < i; j++)
        {
          if (v->views[j].id == v->views[i].id)
            {
              return -EINVAL;
            }
        }

      shown = shown || v->views[i].id == v->view;
    }

  return shown ? 0 : -EINVAL;
}

/* Whether a header's tag has nothing to show: no words, no time */

static bool app_tag_empty(FAR const pnut_ui_tag_t *tag)
{
  return tag->text[0] == '\0' && !tag->has_at;
}

/* Whether a header's tag holds together: a time that can be written */

static bool app_tag_ok(FAR const pnut_ui_tag_t *tag)
{
  return !tag->has_at || describe_time_ok(tag->at);
}

/* The header's tag as it stands: the app's, its time written here; none
 * given, a Readout's own.  A picker over the whole screen has its own
 * title, and no tag.
 */

static void app_tag_draw(FAR struct screen_s *s)
{
  FAR struct app_scr_s *st = app_state(s);
  FAR const struct ui_status_s *status = &s->ui->status;
  char words[sizeof(st->tag.text) * 4];
  char time[32];
  struct tm now;
  struct tm at;

  if (s->header == NULL)
    {
      return;
    }

  words[0] = '\0';
  time[0]  = '\0';
  if (app_picker(st))
    {
      block_header_tag(s->header, "");
      return;
    }

  if (app_tag_empty(&st->tag))
    {
      app_text(st->own_tag, words, sizeof(words));
    }
  else
    {
      app_text(st->tag.text, words, sizeof(words));
    }

  if (st->tag.has_at)
    {
      status_local(status, status_now(status), &now);
      status_local(status, (time_t)st->tag.at, &at);
      describe_stamp(&now, &at, time, sizeof(time));
    }

  block_header_tag_at(s->header, words, time);
}

/* The softkeys as the screen stands: Options when the app gave any, the
 * primary action's label (blank while it is off), Back; made again on a
 * change (the update comes from a request, never from LVGL's handlers)
 */

static void app_softkeys(FAR struct screen_s *s)
{
  FAR struct app_scr_s *st = app_state(s);
  FAR const char *middle = st->middle[0] != '\0' ? st->middle :
                           st->tpl != NULL ? _(st->tpl->middle) : "";

  if (st->middle_icon != NULL)
    {
      middle = st->middle_icon;   /* The app's icon, in place of a label */
    }

  /* A List's row with no action of its own, among rows with one: Open,
   * what the softkey does on it (tpl_list.c)
   */

  if (st->tpl == &g_tpl_list && st->t.list.opens)
    {
      middle = _(g_tpl_list.middle);
    }

  /* A Board's own: what the softkey does as the board stands */

  if (st->tpl == &g_tpl_board && st->middle[0] == '\0' &&
      st->middle_icon == NULL)
    {
      middle = tpl_board_middle(s);
    }

  if (st->keys != NULL)
    {
      lv_obj_delete(st->keys);
    }

  /* A Busy screen has Cancel alone, when the app allows it (Cat-Busy) */

  if (st->tpl == &g_tpl_busy)
    {
      st->keys = block_softkeys(s->root, "", "",
                                st->cancel ? UI_T_CANCEL : "");
    }
  else
    {
      st->keys = block_softkeys(s->root,
                                st->noptions > 0 ||
                                st->views.views_count > 0 ?
                                UI_T_OPTIONS : "",
                                st->middle_off ? "" : middle,
                                st->tpl == &g_tpl_editor ?
                                tpl_editor_right(s) :
                                st->tpl == &g_tpl_board ?
                                tpl_board_right(s) : UI_T_BACK);
    }

  /* Under an open sheet, or the views' menu, whose own softkeys show */

  if (st->sheet.screen != 0 || st->menu.box != NULL)
    {
      lv_obj_add_flag(st->keys, LV_OBJ_FLAG_HIDDEN);
    }
}

/* The app's own sheet or menu gone: a permission's sheet, notifications'
 * too, that waited for it is asked now
 */

static void app_answered(FAR struct screen_s *s)
{
  ui_ask_waiting(s->ui);
}

/* The views' menu off, the screen's softkeys back: at once (now) for an
 * app's request, else after LVGL is done with the key or tap
 */

static void app_menu_close(FAR struct screen_s *s, bool now)
{
  FAR struct app_scr_s *st = app_state(s);
  FAR struct app_menu_s *m = &st->menu;
  bool typing = m->typing;

  if (m->box == NULL)
    {
      return;
    }

  if (now)
    {
      lv_obj_delete(m->keys);
      lv_obj_delete(m->box);
      lv_obj_delete(m->shadow);
      lv_obj_delete(m->catcher);
    }
  else
    {
      lv_obj_delete_async(m->keys);
      lv_obj_delete_async(m->box);
      lv_obj_delete_async(m->shadow);
      lv_obj_delete_async(m->catcher);
    }

  memset(m, 0, sizeof(*m));
  if (st->keys != NULL && st->sheet.screen == 0)
    {
      lv_obj_remove_flag(st->keys, LV_OBJ_FLAG_HIDDEN);
    }

  if (typing && st->sheet.screen == 0)
    {
      /* The field's keys again; a Readout's line and a Board's, as their
       * own (Alt and Backspace clear them)
       */

      if (st->tpl == &g_tpl_readout)
        {
          tpl_readout_typing(s, true);
        }
      else if (st->tpl == &g_tpl_board)
        {
          tpl_board_typing(s);
        }
      else
        {
          ui_typing(s, true);
        }
    }

  app_answered(s);
}

static void app_menu_focus(FAR struct app_scr_s *st, uint8_t focus)
{
  int i;

  st->menu.focus = focus;
  for (i = 0; i < st->views.views_count; i++)
    {
      theme_inverted(st->menu.rows[i], i == focus);
    }
}

/* The views' menu (Cat-List-View): a frame under the title, its heading,
 * a row a view (its icon, its name, bold for the view shown, its count),
 * the focus on the view of id focus, or else on the one shown; Select and
 * Cancel over the screen's softkeys
 */

static void app_menu_open(FAR struct screen_s *s, uint32_t focus)
{
  FAR struct app_scr_s *st = app_state(s);
  FAR struct app_menu_s *m = &st->menu;
  FAR const pnut_ui_view_t *v;
  FAR const char *icon;
  FAR lv_obj_t *label;
  char count[12];
  int32_t h = 2 + APP_MENU_HEAD +
              st->views.views_count * APP_MENU_ROW + 2;
  uint8_t at = 0;
  int i;

  if (m->box != NULL || st->views.views_count == 0)
    {
      return;
    }

  /* A Form's text, committed, as a sheet over it would; another field's
   * keys steer the menu until it closes
   */

  if (st->tpl == &g_tpl_form)
    {
      tpl_form_commit(s);
    }

  if (s->typing)
    {
      ui_typing(s, false);
      m->typing = true;
    }

  m->catcher = lv_obj_create(s->root);
  theme_box(m->catcher);
  lv_obj_set_pos(m->catcher, 0, 0);
  lv_obj_set_size(m->catcher, 240, 320 - BLOCK_FOOTER_H);
  block_tappable(m->catcher, APP_MENU_OUTSIDE);

  m->shadow = lv_obj_create(s->root);
  theme_box(m->shadow);
  lv_obj_set_style_bg_color(m->shadow, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(m->shadow, LV_OPA_COVER, 0);
  lv_obj_set_pos(m->shadow, APP_MENU_X + APP_SHEET_SHADOW,
                 APP_MENU_Y + APP_SHEET_SHADOW);
  lv_obj_set_size(m->shadow, APP_MENU_W, h);

  m->box = lv_obj_create(s->root);
  theme_box(m->box);
  lv_obj_set_style_bg_color(m->box, lv_color_white(), 0);
  lv_obj_set_style_bg_opa(m->box, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(m->box, 2, 0);
  lv_obj_set_style_border_color(m->box, lv_color_black(), 0);
  lv_obj_add_flag(m->box, LV_OBJ_FLAG_CLICKABLE);    /* Taps stop here */
  lv_obj_set_pos(m->box, APP_MENU_X, APP_MENU_Y);
  lv_obj_set_size(m->box, APP_MENU_W, h);

  label = lv_label_create(m->box);
  theme_caps(label);
  lv_label_set_text(label, UI_T_VIEWS_HEAD);
  lv_obj_set_pos(label, 8, (APP_MENU_HEAD -
                            lv_font_get_line_height(&g_ui_small)) / 2);

  for (i = 0; i < st->views.views_count; i++)
    {
      v = &st->views.views[i];
      if (v->id == focus || (focus == 0 && v->id == st->views.view))
        {
          at = i;
        }

      m->rows[i] = lv_obj_create(m->box);
      theme_box(m->rows[i]);
      lv_obj_set_pos(m->rows[i], 0, APP_MENU_HEAD + i * APP_MENU_ROW);
      lv_obj_set_size(m->rows[i], APP_MENU_W - 4, APP_MENU_ROW);
      block_rule(m->rows[i], 0, 0, APP_MENU_W - 4, true);
      block_tappable(m->rows[i], APP_MENU_ID + i);

      icon = app_icon(v->icon);
      if (icon != NULL)
        {
          label = lv_label_create(m->rows[i]);
          theme_label(label, &g_ui_icons_14);
          lv_label_set_text(label, icon);
          lv_obj_align(label, LV_ALIGN_LEFT_MID, 8 + 2, 0);
        }

      label = lv_label_create(m->rows[i]);
      theme_label(label, v->id == st->views.view ? &g_ui_text_bold :
                                                   &g_ui_text);
      lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
      lv_obj_set_width(label, APP_MENU_W - 4 - 32 - 40);
      lv_label_set_text(label, app_text(v->label, s->ui->texts[0],
                                        UI_TEXT_MAX));
      lv_obj_align(label, LV_ALIGN_LEFT_MID, 32, 0);

      if (v->has_count)
        {
          snprintf(count, sizeof(count), "%" PRIu32, v->count);
          label = lv_label_create(m->rows[i]);
          theme_label(label, &g_ui_small);
          lv_label_set_text(label, count);
          lv_obj_align(label, LV_ALIGN_RIGHT_MID, -8, 0);
        }
    }

  m->keys = block_softkeys(s->root, UI_T_SELECT, "", UI_T_CANCEL);
  if (st->keys != NULL)
    {
      lv_obj_add_flag(st->keys, LV_OBJ_FLAG_HIDDEN);
    }

  app_menu_focus(st, at);
}

/* The template changed under the open menu (an Update, the older
 * bubbles) and gave its field the keys: the menu keeps them, the field
 * has them as the menu closes
 */

static void app_menu_keep(FAR struct screen_s *s)
{
  FAR struct app_scr_s *st = app_state(s);

  if (st->menu.box != NULL && s->typing)
    {
      st->menu.typing = true;
      ui_typing(s, false);
    }
}

/* The view focused chosen: the menu closes; the app is told, unless it
 * is the one shown
 */

static void app_menu_choose(FAR struct screen_s *s)
{
  FAR struct app_scr_s *st = app_state(s);
  pnut_ui_input_t in;
  uint32_t id = st->views.views[st->menu.focus].id;

  app_menu_close(s, false);
  if (id != st->views.view)
    {
      memset(&in, 0, sizeof(in));
      in.action = PNUT_UI_INPUT_ACTION_VIEW_CHOSEN;
      in.view   = id;
      app_send_input(s, &in);
    }
}

/* A key while the menu is open: W and S move, Select, Enter and E choose,
 * Cancel, Back and Options close it
 */

static void app_menu_key(FAR struct screen_s *s, uint8_t action)
{
  FAR struct app_scr_s *st = app_state(s);
  uint8_t focus = st->menu.focus;

  switch (action)
    {
      case UI_ACT_UP:
        app_menu_focus(st, focus > 0 ? focus - 1 : 0);
        break;

      case UI_ACT_DOWN:
        app_menu_focus(st, focus + 1 < st->views.views_count ?
                           focus + 1 : focus);
        break;

      case UI_ACT_OPEN:
      case UI_ACT_ENTER:
      case UI_ACT_CONFIRM:
      case UI_ACT_SOFT_LEFT:
      case UI_ACT_SOFT_MIDDLE:
        app_menu_choose(s);
        break;

      case UI_ACT_BACK:
      case UI_ACT_SOFT_RIGHT:
      case UI_ACT_OPTIONS:
        app_menu_close(s, false);
        break;

      default:
        break;
    }
}

/* The views replaced (a Show's, an Update's): the title's mark, Options;
 * an open menu drawn again, its focus kept on its view
 */

static void app_views_set(FAR struct screen_s *s,
                          FAR const pnut_ui_views_t *v)
{
  FAR struct app_scr_s *st = app_state(s);
  uint32_t focus = 0;
  bool open = st->menu.box != NULL;

  if (open)
    {
      focus = st->views.views[st->menu.focus].id;
      app_menu_close(s, true);
    }

  st->views = *v;
  block_header_views(s->header, v->views_count > 0 && !app_picker(st));
  if (st->keys != NULL)
    {
      app_softkeys(s);            /* Options may come or go */
    }

  if (open && st->sheet.screen == 0)
    {
      app_menu_open(s, focus);
    }
}

/* An event about one of the app's screens or its sheet */

static void app_input_on(FAR struct screen_s *s, uint32_t screen,
                         int action, uint32_t row, uint32_t option)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = screen;
  ev.kind.input.action = action;
  ev.kind.input.row    = row;
  ev.kind.input.option = option;
  host_event(&s->ui->host, &ev);
}

/* The sheet's softkeys over the screen's: a Confirm's answer and Cancel;
 * a Busy's Cancel, when the app allows it.  Made again on an Update (a
 * request, never LVGL's handlers: deleted at once, as app_softkeys()).
 */

static void app_sheet_keys(FAR struct screen_s *s)
{
  FAR struct app_sheet_s *sh = &app_state(s)->sheet;
  int64_t value;

  if (sh->keys != NULL)
    {
      lv_obj_delete(sh->keys);
    }

  switch (sh->kind)
    {
      case APP_SHEET_BUSY:
        sh->keys = block_softkeys(s->root, "", "",
                                  sh->cancel ? UI_T_CANCEL : "");
        break;

      case APP_SHEET_CHOICE:
        sh->keys = block_softkeys(s->root, "", UI_T_SELECT, UI_T_CANCEL);
        break;

      case APP_SHEET_ANSWERS:
        sh->keys = block_softkeys(s->root, UI_T_SELECT, "", UI_T_BACK);
        break;

      case APP_SHEET_NUMBER:
        sh->keys = block_softkeys(s->root, "",
                                  tpl_number_value(&sh->number, &value) ?
                                  UI_T_SET : "", UI_T_CANCEL);
        break;

      case APP_SHEET_TIME:
        sh->keys = block_softkeys(s->root, "", UI_T_SET, UI_T_CANCEL);
        break;

      case APP_SHEET_DATE:
        sh->keys = block_softkeys(s->root, "", UI_T_SELECT,
                                  tpl_date_days(&sh->date) ? UI_T_CANCEL :
                                                             UI_T_BACK);
        break;

      default:
        sh->keys = block_softkeys(s->root, sh->confirm, "", UI_T_CANCEL);
        break;
    }
}

/* The sheet off, the screen's softkeys back.  Its objects go after LVGL
 * is done with the key or tap that may have closed it; at once (now) for
 * an app's request, so that what they leave is drawn as the request asks,
 * not by their deletion later, as a change nobody's key caused.
 */

static void app_sheet_close(FAR struct screen_s *s, bool now)
{
  FAR struct app_scr_s *st = app_state(s);
  FAR struct app_sheet_s *sh = &st->sheet;
  bool picker;

  if (sh->screen == 0)
    {
      return;
    }

  if (now)
    {
      lv_obj_delete(sh->keys);
      lv_obj_delete(sh->box);
      lv_obj_delete(sh->shadow);
    }
  else
    {
      lv_obj_delete_async(sh->keys);
      lv_obj_delete_async(sh->box);
      lv_obj_delete_async(sh->shadow);
    }

  if (sh->kind == APP_SHEET_NUMBER)
    {
      ui_typing(s, false);        /* The keys steer again */
    }

  if (st->tpl == &g_tpl_readout)
    {
      tpl_readout_typing(s, true);    /* The line has the keys again */
    }

  picker = app_picker(st);
  if (picker && s->header != NULL)
    {
      block_header_title(s->header, sh->title);
      block_header_icon(s->header, sh->icon);
      block_header_views(s->header, st->views.views_count > 0);
    }

  explicit_bzero(sh->number.field.text, sizeof(sh->number.field.text));
  free(sh->asked);
  memset(sh, 0, sizeof(*sh));
  if (picker)
    {
      app_tag_draw(s);            /* The screen's again */
    }

  if (st->keys != NULL)
    {
      lv_obj_remove_flag(st->keys, LV_OBJ_FLAG_HIDDEN);
    }

  if (st->tpl == &g_tpl_editor)
    {
      tpl_editor_typing(s);       /* Typing goes to it again */
    }

  if (st->tpl == &g_tpl_board)
    {
      tpl_board_typing(s);
    }

  if (st->tpl == &g_tpl_conversation)
    {
      tpl_conv_typing(s);
    }

  app_answered(s);
}

/* The shadow under the sheet's frame, as large as the frame is once laid
 * out: a Busy's longer line grows the frame upwards
 */

static void app_sheet_shadow(FAR struct app_sheet_s *sh)
{
  if (sh->kind == APP_SHEET_TIME || sh->kind == APP_SHEET_DATE)
    {
      lv_obj_add_flag(sh->shadow, LV_OBJ_FLAG_HIDDEN);    /* No frame */
      return;
    }

  lv_obj_update_layout(sh->box);
  lv_obj_set_pos(sh->shadow, lv_obj_get_x(sh->box) + APP_SHEET_SHADOW,
                 lv_obj_get_y(sh->box) + APP_SHEET_SHADOW);
  lv_obj_set_size(sh->shadow, lv_obj_get_width(sh->box),
                  lv_obj_get_height(sh->box));
}

static void app_answers_focus(FAR struct app_sheet_s *sh, uint8_t focus)
{
  int i;

  sh->answer = focus;
  for (i = 0; i < sh->nanswers; i++)
    {
      ui_option_focus(sh->answer_rows[i], i == focus);
    }
}

/* Whether a Confirm's answers hold together (UiConfirm): ids not 0 and
 * apart, labels, the focus on one of them, or on none
 */

static int app_answers_check(FAR const pnut_ui_show_request_t *in)
{
  FAR const pnut_ui_confirm_t *c = &in->content.confirm;
  bool focus = in->focus == 0 || c->answers_count == 0;
  int i;
  int j;

  for (i = 0; i < c->answers_count; i++)
    {
      if (c->answers[i].id == 0 || c->answers[i].label[0] == '\0')
        {
          return -EINVAL;
        }

      for (j = 0; j < i; j++)
        {
          if (c->answers[j].id == c->answers[i].id)
            {
              return -EINVAL;
            }
        }

      focus = focus || c->answers[i].id == in->focus;
    }

  return focus ? 0 : -EINVAL;
}

/* Whether a Show of a sheet is a Confirm with answers that is open already
 * and asks the same: every text, answer and the focus.  A new sheet takes
 * no answer for a while (app_answers_key()), and an app that shows the same
 * one again and again would never let the owner give one.  With no memory
 * for what the open one asks (app_answers_open()) it is taken for another,
 * and waits again.
 */

static bool app_answers_same(FAR const struct app_sheet_s *sh,
                             FAR const pnut_ui_show_request_t *in)
{
  FAR const pnut_ui_confirm_t *c = &in->content.confirm;
  FAR const struct app_asked_s *a = sh->asked;
  int i;

  if (a == NULL || sh->screen != in->screen ||
      in->which_content != PNUT_UI_SHOW_REQUEST_CONFIRM_TAG ||
      a->focus != in->focus ||
      a->confirm.answers_count != c->answers_count ||
      strcmp(a->confirm.heading, c->heading) != 0 ||
      strcmp(a->confirm.question, c->question) != 0 ||
      strcmp(a->confirm.detail, c->detail) != 0)
    {
      return false;
    }

  for (i = 0; i < c->answers_count; i++)
    {
      if (a->confirm.answers[i].id != c->answers[i].id ||
          strcmp(a->confirm.answers[i].label, c->answers[i].label) != 0 ||
          strcmp(a->confirm.answers[i].letter, c->answers[i].letter) != 0)
        {
          return false;
        }
    }

  return true;
}

/* The heading of a Confirm with answers, in capitals, into out: the app's
 * name first, the system UI's to write, so that no app's sheet passes for
 * the system's own; then the app's words, in what room it leaves
 */

static void app_answers_heading(FAR struct screen_s *s,
                                FAR const char *words, FAR char *out,
                                size_t size)
{
  FAR struct host_app_s *app = host_app(&s->ui->host);
  FAR char *text = s->ui->texts[2];
  FAR char *caps = s->ui->texts[3];
  int32_t room = UI_QUESTION_W;
  size_t len;

  out[0] = '\0';
  if (app != NULL)
    {
      app_name(app->id, app->manifest.name, text, UI_TEXT_MAX);
      full_caps(caps, UI_TEXT_MAX, text);
      block_cut(caps, &g_ui_small, THEME_CAPS_SPACE, room, out, size);
      strlcpy(caps, UI_DOT, UI_TEXT_MAX);
    }
  else
    {
      caps[0] = '\0';
    }

  if (words[0] == '\0')
    {
      return;
    }

  /* The dot and some of the words, or neither */

  len = strlen(caps);
  full_caps(caps + len, UI_TEXT_MAX - len,
            app_text(words, text, UI_TEXT_MAX));
  room -= lv_text_get_width(out, strlen(out), &g_ui_small,
                            THEME_CAPS_SPACE);
  block_cut(caps, &g_ui_small, THEME_CAPS_SPACE, room, text, UI_TEXT_MAX);
  if (strcmp(text, caps) == 0 ||
      strlen(text) > len + strlen("\xe2\x80\xa6"))
    {
      strlcat(out, text, size);
    }
}

/* A Confirm with answers, in its box, as the system's permission sheets
 * are laid out: what is too long for the screen is cut, the question to 3
 * lines and the detail to what they leave, so that the header is seen, and
 * whose screen it is.  What it asks is kept while it is open, to know it
 * should the app show it again.
 */

static void app_answers_open(FAR struct screen_s *s,
                             FAR const pnut_ui_show_request_t *in)
{
  FAR const pnut_ui_confirm_t *c = &in->content.confirm;
  FAR struct app_sheet_s *sh = &app_state(s)->sheet;
  FAR char *heading = s->ui->texts[0];
  FAR char *question = s->ui->texts[1];
  FAR char *detail = s->ui->text_long;
  int32_t room;
  int32_t rest;
  int32_t top;
  int i;

  app_answers_heading(s, c->heading, heading, UI_TEXT_MAX);
  app_text(c->question, question, UI_TEXT_MAX);
  app_text(c->detail, detail, UI_TEXT_LONG);
  room = 320 - BLOCK_HEADER_H - UI_OPTIONS_FOOT - 4 -
         c->answers_count * UI_OPTIONS_ROW - 2 * UI_QUESTION_PAD -
         2 * UI_QUESTION_GAP - lv_font_get_line_height(&g_ui_small);
  rest = room - block_cut_lines(detail, UI_TEXT_LONG, &g_ui_text,
                                UI_QUESTION_W, LV_COORD_MAX);
  room -= block_cut_lines(question, UI_TEXT_MAX, &g_ui_text_bold,
                          UI_QUESTION_W,
                          LV_MAX(rest, 3 * lv_font_get_line_height(
                                             &g_ui_text_bold)));
  block_cut_lines(detail, UI_TEXT_LONG, &g_ui_text, UI_QUESTION_W, room);

  lv_obj_set_layout(sh->box, LV_LAYOUT_NONE);
  lv_obj_set_style_pad_all(sh->box, 0, 0);
  top = ui_question(sh->box, heading, question, detail);
  lv_obj_set_size(sh->box, UI_OPTIONS_W,
                  2 + top + c->answers_count * UI_OPTIONS_ROW + 2);

  sh->asked = malloc(sizeof(*sh->asked));
  if (sh->asked != NULL)
    {
      sh->asked->focus   = in->focus;
      sh->asked->confirm = *c;
    }

  sh->nanswers = c->answers_count;
  sh->answer   = 0;
  sh->armed    = UI_ARMED_UNDRAWN;
  app_letters(s, c->answers, sh->nanswers, sh->answer_letters);
  for (i = 0; i < sh->nanswers; i++)
    {
      sh->answer_ids[i]  = c->answers[i].id;
      sh->answer_rows[i] = ui_option(sh->box, top + i * UI_OPTIONS_ROW,
                                     app_text(c->answers[i].label, question,
                                              UI_TEXT_MAX),
                                     sh->answer_letters[i]);
      block_tappable(sh->answer_rows[i], APP_ANSWER_ID + i);
      sh->answer = sh->answer_ids[i] == in->focus ? i : sh->answer;
    }

  app_answers_focus(sh, sh->answer);
}

/* A sheet over the screen (Cat-Confirm's frame): a Confirm's heading,
 * question and what it means; a Busy's parts.  One at a time: a new one
 * replaces the one open, but for the same answers asked again.
 */

static void app_sheet_open(FAR struct screen_s *s,
                           FAR const pnut_ui_show_request_t *in)
{
  FAR char *text = s->ui->text_long;
  FAR struct app_scr_s *st = app_state(s);
  FAR struct app_sheet_s *sh = &st->sheet;
  FAR const pnut_ui_confirm_t *c = &in->content.confirm;
  FAR lv_obj_t *label;

  if (app_answers_same(sh, in))
    {
      return;
    }

  app_sheet_close(s, true);      /* A request: one sheet replaces another */
  app_menu_close(s, true);
  ui_options_shut(s->ui, s);
  if (st->tpl == &g_tpl_form)
    {
      tpl_form_commit(s);         /* What was typed, before it is covered */
    }

  if (st->tpl == &g_tpl_readout)
    {
      tpl_readout_typing(s, false);   /* The sheet's keys steer */
    }

  if (st->tpl == &g_tpl_board)
    {
      tpl_board_drop(s, true);    /* Its squares were for the board */
    }

  if (st->tpl == &g_tpl_grid)
    {
      tpl_grid_drop(s, true);
    }

  sh->screen = in->screen;
  switch (in->which_content)
    {
      case PNUT_UI_SHOW_REQUEST_BUSY_TAG:
        sh->kind = APP_SHEET_BUSY;
        break;

      case PNUT_UI_SHOW_REQUEST_CHOICE_TAG:
        sh->kind = APP_SHEET_CHOICE;
        break;

      case PNUT_UI_SHOW_REQUEST_NUMBER_TAG:
        sh->kind = APP_SHEET_NUMBER;
        break;

      case PNUT_UI_SHOW_REQUEST_TIME_TAG:
        sh->kind = APP_SHEET_TIME;
        break;

      case PNUT_UI_SHOW_REQUEST_DATE_TAG:
        sh->kind = APP_SHEET_DATE;
        break;

      default:
        sh->kind = c->answers_count > 0 ? APP_SHEET_ANSWERS :
                                          APP_SHEET_CONFIRM;
        break;
    }

  sh->cancel = sh->kind == APP_SHEET_BUSY && in->content.busy.cancel;
  strlcpy(sh->confirm, sh->kind == APP_SHEET_CONFIRM &&
                       c->confirm[0] != '\0' ?
                       app_text(c->confirm, text, sizeof(sh->confirm)) :
                       UI_T_OK, sizeof(sh->confirm));

  sh->shadow = lv_obj_create(s->root);
  theme_box(sh->shadow);
  lv_obj_set_style_bg_color(sh->shadow, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(sh->shadow, LV_OPA_COVER, 0);

  sh->box = lv_obj_create(s->root);
  theme_box(sh->box);
  lv_obj_set_size(sh->box, APP_SHEET_W, LV_SIZE_CONTENT);
  lv_obj_set_style_bg_color(sh->box, lv_color_white(), 0);
  lv_obj_set_style_bg_opa(sh->box, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(sh->box, 2, 0);
  lv_obj_set_style_border_color(sh->box, lv_color_black(), 0);
  lv_obj_set_style_pad_all(sh->box, APP_SHEET_PAD, 0);
  lv_obj_set_style_pad_bottom(sh->box, APP_SHEET_PAD + 2, 0);
  lv_obj_set_style_pad_row(sh->box, APP_SHEET_GAP, 0);
  lv_obj_set_flex_flow(sh->box, LV_FLEX_FLOW_COLUMN);
  lv_obj_add_flag(sh->box, LV_OBJ_FLAG_CLICKABLE);    /* Taps stop here */
  lv_obj_align(sh->box, LV_ALIGN_BOTTOM_LEFT, APP_SHEET_X, -APP_SHEET_FOOT);

  /* A picker over the whole screen: no frame, the content's place, the
   * header's title and icon its own until it closes
   */

  if (sh->kind == APP_SHEET_TIME || sh->kind == APP_SHEET_DATE)
    {
      lv_obj_set_style_border_width(sh->box, 0, 0);
      lv_obj_set_style_pad_all(sh->box, 0, 0);
      lv_obj_set_style_pad_row(sh->box, 0, 0);
      lv_obj_set_size(sh->box, 240,
                      320 - BLOCK_HEADER_H - BLOCK_FOOTER_H);
      lv_obj_align(sh->box, LV_ALIGN_TOP_LEFT, 0, BLOCK_HEADER_H);
      if (s->header != NULL)
        {
          strlcpy(sh->title, block_header_text(s->header,
                                               BLOCK_HEADER_TITLE),
                  sizeof(sh->title));
          strlcpy(sh->icon, block_header_text(s->header,
                                              BLOCK_HEADER_ICON),
                  sizeof(sh->icon));
          block_header_title(s->header,
                             app_text(in->title, text, UI_TEXT_MAX));
          block_header_icon(s->header, sh->kind == APP_SHEET_TIME ?
                                       UI_ICON_CLOCK : UI_ICON_CALENDAR);
          block_header_views(s->header, false);     /* Not the picker's */
          app_tag_draw(s);
        }
    }

  if (sh->kind == APP_SHEET_BUSY)
    {
      tpl_busy_parts(s, &sh->parts, sh->box, &in->content.busy);
    }
  else if (sh->kind == APP_SHEET_CHOICE)
    {
      /* The sheet's frame, its heading, the title, the items' rows in a
       * box of their own that scrolls past four
       */

      label = lv_label_create(sh->box);
      theme_caps(label);
      lv_label_set_text(label, UI_T_CHOICE_HEAD);

      label = lv_label_create(sh->box);
      theme_label(label, &g_ui_text_bold);
      lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
      lv_obj_set_width(label, lv_pct(100));
      lv_label_set_text(label, app_text(in->title, text, UI_TEXT_LONG));

      label = lv_obj_create(sh->box);
      theme_box(label);
      lv_obj_set_size(label, lv_pct(100), LV_SIZE_CONTENT);
      lv_obj_set_style_max_height(label, 4 * BLOCK_ROW_H, 0);
      lv_obj_set_flex_flow(label, LV_FLEX_FLOW_COLUMN);
      lv_obj_add_flag(label, LV_OBJ_FLAG_SCROLLABLE);
      lv_obj_set_scroll_dir(label, LV_DIR_VER);
      lv_obj_set_scrollbar_mode(label, LV_SCROLLBAR_MODE_OFF);
      tpl_choice_rows(s, &sh->choice, label, in, BLOCK_ROW_H,
                      TPL_CHOICE_SHEET);
    }
  else if (sh->kind == APP_SHEET_NUMBER)
    {
      tpl_number_parts(s, &sh->number, sh->box, in);
      ui_typing(s, true);         /* Letter keys type its digits */
    }
  else if (sh->kind == APP_SHEET_TIME)
    {
      tpl_time_parts(s, &sh->time, sh->box, in);
    }
  else if (sh->kind == APP_SHEET_DATE)
    {
      tpl_date_parts(s, &sh->date, sh->box, in);
    }
  else if (sh->kind == APP_SHEET_ANSWERS)
    {
      app_answers_open(s, in);
    }
  else
    {
      label = lv_label_create(sh->box);
      theme_caps(label);
      lv_label_set_text(label, UI_T_CONFIRM_HEAD);

      label = lv_label_create(sh->box);
      theme_label(label, &g_ui_text_bold);
      lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
      lv_obj_set_width(label, lv_pct(100));
      lv_label_set_text(label, app_text(c->question, text, UI_TEXT_LONG));

      label = lv_label_create(sh->box);
      theme_label(label, &g_ui_text);
      lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
      lv_obj_set_width(label, lv_pct(100));
      lv_label_set_text(label, app_text(c->detail, text, UI_TEXT_LONG));
    }

  app_sheet_shadow(sh);

  if (st->keys != NULL)
    {
      lv_obj_add_flag(st->keys, LV_OBJ_FLAG_HIDDEN);
    }

  /* An Editor's typing, a Board's and a composer's wait under it: the
   * sheet's keys are its own
   */

  if (s->typing && sh->kind != APP_SHEET_NUMBER)
    {
      ui_typing(s, false);
    }

  app_sheet_keys(s);
}

/* A Choice sheet's item focused, chosen: the sheet closes as the app is
 * told
 */

static void app_sheet_chosen(FAR struct screen_s *s)
{
  FAR struct app_sheet_s *sh = &app_state(s)->sheet;
  uint32_t screen = sh->screen;
  uint32_t id = tpl_choice_focused(&sh->choice);

  if (id != 0)
    {
      app_sheet_close(s, false);
      app_input_on(s, screen, PNUT_UI_INPUT_ACTION_CHOICE_MADE, id, 0);
    }
}

/* A Number sheet's value, set when it is one in the range, or a Time
 * sheet's time: the sheet closes as the app is told
 */

static void app_sheet_set(FAR struct screen_s *s)
{
  FAR struct app_sheet_s *sh = &app_state(s)->sheet;
  uint32_t screen = sh->screen;
  pnut_ui_input_t in;
  int64_t value;

  memset(&in, 0, sizeof(in));
  in.screen = screen;
  if (sh->kind == APP_SHEET_DATE)
    {
      in.action      = PNUT_UI_INPUT_ACTION_DATE_CHOSEN;
      in.which_value = PNUT_UI_INPUT_DAY_TAG;
      tpl_date_value(&sh->date, &in.value.day);
    }
  else if (sh->kind == APP_SHEET_TIME)
    {
      in.action        = PNUT_UI_INPUT_ACTION_TIME_SET;
      in.which_value   = PNUT_UI_INPUT_MINUTES_TAG;
      in.value.minutes = tpl_time_value(&sh->time);
    }
  else if (tpl_number_value(&sh->number, &value))
    {
      in.action       = PNUT_UI_INPUT_ACTION_VALUE_SET;
      in.which_value  = PNUT_UI_INPUT_NUMBER_TAG;
      in.value.number = value;
    }
  else
    {
      return;
    }

  app_sheet_close(s, false);
  app_send_input(s, &in);
}

/* An answer of a Confirm's chosen: the sheet closes as the app is told */

static void app_answer_told(FAR struct screen_s *s, int i)
{
  FAR struct app_sheet_s *sh = &app_state(s)->sheet;
  uint32_t screen = sh->screen;
  uint32_t id = sh->answer_ids[i];

  app_sheet_close(s, false);
  app_input_on(s, screen, PNUT_UI_INPUT_ACTION_ANSWER_CHOSEN, 0, id);
}

/* A key on a Confirm with answers: W and S move, Select, Enter and E
 * choose, an answer's letter its answer, Back cancels; none while the sheet
 * is new, meant for the screen beneath
 */

static void app_answers_key(FAR struct screen_s *s, uint8_t action,
                            uint32_t ch)
{
  FAR struct app_sheet_s *sh = &app_state(s)->sheet;
  uint32_t screen = sh->screen;
  int i;

  if (glue_now() < sh->armed)
    {
      return;
    }

  switch (action)
    {
      case UI_ACT_UP:
        app_answers_focus(sh, sh->answer > 0 ? sh->answer - 1 : 0);
        break;

      case UI_ACT_DOWN:
        app_answers_focus(sh, sh->answer + 1 < sh->nanswers ?
                              sh->answer + 1 : sh->answer);
        break;

      case UI_ACT_OPEN:
      case UI_ACT_SOFT_LEFT:
        app_answer_told(s, sh->answer);
        break;

      case UI_ACT_BACK:
      case UI_ACT_SOFT_RIGHT:
        app_sheet_close(s, false);
        app_input_on(s, screen, PNUT_UI_INPUT_ACTION_CANCELLED, 0, 0);
        break;

      case UI_ACT_CHAR:
        for (i = 0; i < sh->nanswers; i++)
          {
            if (sh->answer_letters[i] != '\0' &&
                (uint32_t)sh->answer_letters[i] == ch)
              {
                app_answer_told(s, i);
                break;
              }
          }

        break;

      default:
        break;
    }
}

/* A key while the sheet is open: its own.  A Confirm is answered by its
 * left softkey, Enter or E; a Choice's item is chosen by Select, Enter or
 * E; both are cancelled by Cancel or Back; a Busy is cancelled, when the
 * app allows it; the sheet closes as it is answered.
 */

static void app_sheet_key(FAR struct screen_s *s, uint8_t action,
                          uint32_t ch)
{
  FAR struct app_sheet_s *sh = &app_state(s)->sheet;
  uint32_t screen = sh->screen;
  bool cancel = action == UI_ACT_BACK || action == UI_ACT_SOFT_RIGHT;
  bool confirm = sh->kind == APP_SHEET_CONFIRM &&
                 (action == UI_ACT_OPEN || action == UI_ACT_SOFT_LEFT);

  if (sh->kind == APP_SHEET_ANSWERS)
    {
      app_answers_key(s, action, ch);
      return;
    }

  if (sh->kind == APP_SHEET_DATE)
    {
      switch (tpl_date_key(s, &sh->date, action, ch))
        {
          case TPL_DATE_CHOSEN:
            app_sheet_set(s);
            return;

          case TPL_DATE_TAKEN:
            app_sheet_keys(s);    /* Cancel, or Back from the months */
            return;

          default:
            break;                /* Cancel or Back, from the days */
        }
    }

  if (sh->kind == APP_SHEET_TIME)
    {
      if (tpl_time_key(&sh->time, action, ch))
        {
          return;
        }

      if (action == UI_ACT_OPEN || action == UI_ACT_SOFT_MIDDLE)
        {
          app_sheet_set(s);
          return;
        }
    }

  if (sh->kind == APP_SHEET_NUMBER)
    {
      if (tpl_number_key(s, &sh->number, action, ch))
        {
          app_sheet_keys(s);      /* Set comes and goes with the range */
          return;
        }

      if (action == UI_ACT_CONFIRM || action == UI_ACT_OPEN ||
          action == UI_ACT_SOFT_MIDDLE)
        {
          app_sheet_set(s);
          return;
        }
    }

  if (sh->kind == APP_SHEET_CHOICE)
    {
      if (action == UI_ACT_UP || action == UI_ACT_DOWN)
        {
          list_move(&sh->choice.list, action == UI_ACT_DOWN ? 1 : -1);
          return;
        }

      if (action == UI_ACT_OPEN || action == UI_ACT_SOFT_MIDDLE)
        {
          app_sheet_chosen(s);
          return;
        }
    }

  if (confirm || (cancel && (sh->kind != APP_SHEET_BUSY || sh->cancel)))
    {
      app_sheet_close(s, false);
      app_input_on(s, screen, confirm ? PNUT_UI_INPUT_ACTION_CONFIRMED :
                                        PNUT_UI_INPUT_ACTION_CANCELLED,
                   0, 0);
    }
}

/* The screen from a Show that holds together */

static void app_build_from(FAR struct screen_s *s,
                           FAR const pnut_ui_show_request_t *in)
{
  FAR char *title = s->ui->texts[0];
  FAR struct app_scr_s *st = app_state(s);
  FAR struct host_app_s *app = host_app(&s->ui->host);

  st->screen = in->screen;
  st->tpl    = app_template(in);
  strlcpy(st->middle, in->middle, sizeof(st->middle));
  st->middle_off = in->middle_off;
  st->middle_icon = app_icon(in->middle_icon);
  app_options(s, in);

  ui_header(s, app != NULL ? app_icon(app->manifest.icon) : NULL,
            app_text(in->title, title, UI_TEXT_MAX));
  if (in->has_views)
    {
      app_views_set(s, &in->views);
    }

  if (in->has_tag)
    {
      st->tag = in->tag;
    }

  if (st->tpl->build(s, in) < 0)
    {
      st->tpl = NULL;             /* No memory: nothing to keep */
      s->failed = true;
    }

  app_tag_draw(s);

  app_softkeys(s);
}

static void app_build(FAR struct screen_s *s)
{
  app_build_from(s, s->arg);
  s->arg = NULL;                  /* The request is the server's buffer */
}

static void app_chosen(FAR struct screen_s *s, int index)
{
  FAR struct app_scr_s *st = app_state(s);
  FAR const pnut_ui_row_t *row = NULL;
  uint32_t id = 0;
  int item;

  /* Options › View, the system UI's own, after the app's */

  if (index >= st->noptions)
    {
      app_menu_open(s, 0);
      return;
    }

  /* With the row or item focused, when the template has one */

  if (st->tpl == &g_tpl_list)
    {
      row = applist_focused(&st->t.list.list);
      id  = row != NULL ? row->id : 0;
    }
  else if (st->tpl == &g_tpl_detail && st->t.detail.list.focus != NULL)
    {
      item = block_id(st->t.detail.list.focus) - 1;
      id   = item >= 0 ? st->t.detail.ids[item] : 0;
    }
  else if (st->tpl == &g_tpl_conversation)
    {
      id = tpl_conv_focused(s);
    }
  else if (st->tpl == &g_tpl_form && st->t.form.list.focus != NULL)
    {
      item = block_id(st->t.form.list.focus) - 1;
      id   = item >= 0 ? st->t.form.rows[item].id : 0;
    }
  else if (st->tpl == &g_tpl_editor && host_app(&s->ui->host) != NULL)
    {
      /* What was typed reaches the app before the option */

      tpl_editor_out(s, host_app(&s->ui->host),
                     PNUT_UI_EDITED_WHY_LEAVING, false);
    }
  else if (st->tpl == &g_tpl_readout)
    {
      id = tpl_readout_focused(s);
    }

  app_input(s, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, id,
            st->option_ids[index]);
}

static bool app_key(FAR struct screen_s *s, uint8_t action, uint32_t ch)
{
  FAR struct app_scr_s *st = app_state(s);
  FAR const char *items[APP_OPTIONS];
  char letters[APP_OPTIONS];
  int n;

  /* The views' menu, while it is open, takes every key */

  if (st->menu.box != NULL)
    {
      app_menu_key(s, action);
      return true;
    }

  /* Enter apart from E on a List's rows alone (tpl_list.c) */

  if (action == UI_ACT_ENTER &&
      (st->sheet.screen != 0 || st->tpl != &g_tpl_list))
    {
      action = UI_ACT_OPEN;
    }

  if (st->sheet.screen != 0)
    {
      app_sheet_key(s, action, ch);
      return true;
    }

  /* A field of a Form being typed takes every key, Back included: it
   * leaves the field, never the screen
   */

  if (st->tpl == &g_tpl_form && s->typing)
    {
      return st->tpl->key(s, action, ch);
    }

  /* A Busy screen: Cancel or Back cancels, when the app allows it */

  if (st->tpl == &g_tpl_busy)
    {
      if (st->cancel &&
          (action == UI_ACT_BACK || action == UI_ACT_SOFT_RIGHT))
        {
          app_input(s, PNUT_UI_INPUT_ACTION_CANCELLED, 0, 0);
        }

      return true;
    }

  switch (action)
    {
      case UI_ACT_BACK:
      case UI_ACT_SOFT_RIGHT:
        if (st->tpl == &g_tpl_editor)
          {
            tpl_editor_back(s);   /* Its text first, and whether typed */
            return true;
          }

        /* While a Board's line holds text, the softkey reads Clear */

        if (st->tpl == &g_tpl_board && action == UI_ACT_SOFT_RIGHT &&
            tpl_board_clear(s))
          {
            return true;
          }

        app_input(s, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
        return true;

      case UI_ACT_OPTIONS:
      case UI_ACT_SOFT_LEFT:
        for (n = 0; n < st->noptions; n++)
          {
            items[n]   = st->options[n];
            letters[n] = st->letters[n];
          }

        /* With views, View last, lettered V unless the app's use it.  A
         * screen's views are checked beside at most 7 options wherever
         * they are set (app_views_check); the bound keeps the arrays safe
         * if that ever changes
         */

        if (st->views.views_count > 0 && n < APP_OPTIONS)
          {
            items[n]   = UI_T_VIEW;
            letters[n] = memchr(st->letters, 'v', st->noptions) != NULL ?
                         '\0' : 'v';
            n++;
          }

        if (n > 0)
          {
            ui_options_lettered(s, items, letters, n, app_chosen);
          }

        return true;

      default:
        if (st->tpl != NULL)
          {
            st->tpl->key(s, action, ch);
          }

        return true;              /* The app's screen is never popped */
    }
}

static void app_event(FAR struct screen_s *s, uint16_t id)
{
  FAR struct app_scr_s *st = app_state(s);

  FAR lv_obj_t *row;

  /* The views' menu, while it is open: a row chosen, or else it closes;
   * the title tapped opens it, but under a sheet
   */

  if (st->menu.box != NULL)
    {
      if (id >= APP_MENU_ID && id < APP_MENU_ID + st->views.views_count)
        {
          app_menu_focus(st, id - APP_MENU_ID);
          app_menu_choose(s);
        }
      else
        {
          app_menu_close(s, false);
        }

      return;
    }

  if (id == BLOCK_ID_VIEWS)
    {
      if (st->sheet.screen == 0)
        {
          app_menu_open(s, 0);
        }

      return;
    }

  /* A Choice sheet's item tapped: focused, and chosen */

  if (st->sheet.screen != 0 && st->sheet.kind == APP_SHEET_DATE)
    {
      switch (tpl_date_tap(s, &st->sheet.date, id))
        {
          case TPL_DATE_CHOSEN:
            app_sheet_set(s);
            break;

          case TPL_DATE_TAKEN:
            app_sheet_keys(s);
            break;

          default:
            break;
        }

      return;
    }

  /* A Confirm's answer tapped, once the sheet is no longer new */

  if (st->sheet.screen != 0 && st->sheet.kind == APP_SHEET_ANSWERS)
    {
      if (id >= APP_ANSWER_ID && id < APP_ANSWER_ID + st->sheet.nanswers &&
          glue_now() >= st->sheet.armed)
        {
          app_answer_told(s, id - APP_ANSWER_ID);
        }

      return;
    }

  if (st->sheet.screen != 0)
    {
      row = st->sheet.kind == APP_SHEET_CHOICE ?
            list_find(&st->sheet.choice.list, id) : NULL;
      if (row != NULL && id > TPL_CHOICE_SHEET)
        {
          list_focus(&st->sheet.choice.list, row);
          app_sheet_chosen(s);
        }

      return;
    }

  if (st->tpl != NULL && st->tpl->event != NULL)
    {
      st->tpl->event(s, id);
    }
}

/* A minute passed, or the zone changed: the tag's time (its clock today is
 * its day tomorrow), a headline's, and a chart's now
 */

static void app_status(FAR struct screen_s *s, uint8_t what)
{
  if ((what & STATUS_TIME) != 0)
    {
      app_tag_draw(s);
      if (app_state(s)->tpl == &g_tpl_detail)
        {
          tpl_detail_tick(s);
        }
    }
}

static void app_leave(FAR struct screen_s *s)
{
  FAR struct app_scr_s *st = app_state(s);

  if (st->tpl != NULL && st->tpl->leave != NULL)
    {
      st->tpl->leave(s);
    }

  free(st->sheet.asked);          /* A sheet open as the screen goes */
  st->sheet.asked = NULL;
}

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct screen_class_s g_scr_app =
{
  "app",
  app_build,
  app_key,
  app_event,
  app_status,
  app_leave,
  sizeof(struct app_scr_s)
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void app_own_tag(FAR struct screen_s *s, FAR const char *tag)
{
  FAR struct app_scr_s *st = app_state(s);

  strlcpy(st->own_tag, tag, sizeof(st->own_tag));
  app_tag_draw(s);
}

void app_input(FAR struct screen_s *s, int action, uint32_t row,
               uint32_t option)
{
  app_input_on(s, app_state(s)->screen, action, row, option);
}

void app_page_needed(FAR struct screen_s *s, uint32_t first)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_PAGE_TAG;
  ev.kind.page.screen = app_state(s)->screen;
  ev.kind.page.first  = first;
  host_event(&s->ui->host, &ev);
}

/* A Conversation's newest asked back, after older pages dropped them */

void app_newest_needed(FAR struct screen_s *s)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_PAGE_TAG;
  ev.kind.page.screen = app_state(s)->screen;
  ev.kind.page.newer  = true;
  host_event(&s->ui->host, &ev);
}

void app_text_event(FAR struct screen_s *s, FAR const char *text, bool live)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_TEXT_TAG;
  ev.kind.text.screen = app_state(s)->screen;
  strlcpy(ev.kind.text.text, text, sizeof(ev.kind.text.text));
  ev.kind.text.live      = live;
  ev.kind.text.submitted = !live;     /* Not an echo: the composer's */
  host_event(&s->ui->host, &ev);
}

void app_text_row(FAR struct screen_s *s, uint32_t row,
                  FAR const char *text, bool held, bool submitted)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_TEXT_TAG;
  ev.kind.text.screen    = app_state(s)->screen;
  ev.kind.text.row       = row;
  ev.kind.text.held      = held;
  ev.kind.text.submitted = submitted;
  strlcpy(ev.kind.text.text, text, sizeof(ev.kind.text.text));
  host_event(&s->ui->host, &ev);
}

void app_text_board(FAR struct screen_s *s, FAR const char *text,
                    size_t len, bool submitted, uint32_t serial)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_TEXT_TAG;
  ev.kind.text.screen    = app_state(s)->screen;
  ev.kind.text.live      = !submitted;
  ev.kind.text.submitted = submitted;
  ev.kind.text.serial    = serial;
  memcpy(ev.kind.text.text, text, len);
  host_event(&s->ui->host, &ev);
}

void app_send_input(FAR struct screen_s *s, FAR pnut_ui_input_t *in)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input = *in;
  if (ev.kind.input.screen == 0)
    {
      ev.kind.input.screen = app_state(s)->screen;
    }

  host_event(&s->ui->host, &ev);
}

void app_middle_changed(FAR struct screen_s *s)
{
  FAR struct app_scr_s *st = app_state(s);

  /* Not yet made, as the screen is built: made after its content.  From a
   * key's or a tap's handler: the old ones go once LVGL is done with it, and
   * are not seen meanwhile, should a draw be due before.
   */

  if (st->keys != NULL)
    {
      lv_obj_add_flag(st->keys, LV_OBJ_FLAG_HIDDEN);
      lv_obj_delete_async(st->keys);
      st->keys = NULL;
      app_softkeys(s);
    }
}

void app_right_changed(FAR struct screen_s *s)
{
  if (app_state(s)->keys != NULL)     /* Not yet, as the screen is built */
    {
      app_softkeys(s);
    }
}

bool app_primary_on(FAR struct screen_s *s)
{
  return !app_state(s)->middle_off;
}

void app_primary_off(FAR struct screen_s *s, bool off)
{
  FAR struct app_scr_s *st = app_state(s);

  if (st->middle_off != off)
    {
      st->middle_off = off;
      app_softkeys(s);
    }
}

FAR const char *app_text(FAR const char *in, FAR char *out, size_t size)
{
  describe_text(in, out, size);
  return out;
}

FAR const char *app_name(FAR const char *app, FAR const char *name,
                         FAR char *out, size_t size)
{
  char own[sizeof(((FAR struct manifest_s *)0)->name)];

  /* No name is not looked up: gettext has the catalogue's header for "" */

  if (name == NULL || name[0] == '\0')
    {
      describe_name(app, out, size);
    }
  else
    {
      describe_cut(ui_trd(app, name), own, sizeof(own));
      describe_name(own, out, size);
    }

  return out;
}

FAR const char *app_icon(FAR const char *name)
{
  size_t i;

  for (i = 0; name != NULL && name[0] != '\0' &&
              i < sizeof(g_app_icons) / sizeof(g_app_icons[0]); i++)
    {
      if (strcmp(g_app_icons[i].name, name) == 0)
        {
          return g_app_icons[i].glyph;
        }
    }

  return NULL;
}

int app_show(FAR struct ui_s *ui, FAR const pnut_ui_show_request_t *in)
{
  FAR const struct app_tpl_s *tpl = app_template(in);
  struct tpl_board_keep_s keep;
  FAR struct screen_s *s;
  bool kept = false;
  int ret;

  /* A sheet: a Confirm or a Busy over the app's screen, with an id of its
   * own
   */

  /* The header's views: a screen's alone, holding together */

  if (in->has_views &&
      (in->sheet ? in->views.views_count > 0 || in->views.view != 0 :
       app_views_check(&in->views, in->options_count) < 0))
    {
      return -EINVAL;
    }

  /* The header's tag: the same */

  if (in->has_tag && (in->sheet ? !app_tag_empty(&in->tag) :
                                  !app_tag_ok(&in->tag)))
    {
      return -EINVAL;
    }

  if (in->sheet)
    {
      switch (in->which_content)
        {
          case PNUT_UI_SHOW_REQUEST_CONFIRM_TAG:
            if (app_answers_check(in) < 0)
              {
                return -EINVAL;
              }

            break;

          case PNUT_UI_SHOW_REQUEST_BUSY_TAG:
            if (g_tpl_busy.check(in) < 0)
              {
                return -EINVAL;
              }

            break;

          case PNUT_UI_SHOW_REQUEST_CHOICE_TAG:
            if (tpl_choice_check(in) < 0)
              {
                return -EINVAL;
              }

            break;

          case PNUT_UI_SHOW_REQUEST_NUMBER_TAG:
            if (tpl_number_check(in) < 0)
              {
                return -EINVAL;
              }

            break;

          case PNUT_UI_SHOW_REQUEST_TIME_TAG:
            if (tpl_time_check(in) < 0)
              {
                return -EINVAL;
              }

            break;

          case PNUT_UI_SHOW_REQUEST_DATE_TAG:
            if (tpl_date_check(in) < 0)
              {
                return -EINVAL;
              }

            break;

          default:
            return -EINVAL;       /* Not a sheet's template */
        }

      s = app_screen(ui);
      if (in->screen == 0 || s == NULL ||
          app_state(s)->screen == in->screen)
        {
          return -EINVAL;
        }

      app_sheet_open(s, in);
      ui_place(ui);
      return 0;
    }

  if (tpl == NULL || in->screen == 0 || tpl->check(in) < 0)
    {
      return -EINVAL;
    }

  /* The first screen goes on top, or in place of the UI's Busy while
   * the app opened; beneath the SIM PIN or an alarm ringing, which are the
   * system's (RFC 0037, layer 5)
   */

  s = app_screen(ui);
  if (s != NULL)
    {
      kept = tpl_board_keep(s, in, &keep);
    }
  else
    {
      s = app_opening_screen(ui, host_app(&ui->host));
    }

  if (s != NULL)
    {
      ret = ui_replace(ui, s, &g_scr_app, in);
      if (ret < 0)
        {
          tpl_board_back(s);      /* It stays, its pixels its own again */
        }
    }
  else if (ui_over(ui))
    {
      ret = ui_insert(ui, ui_under(ui), &g_scr_app, in);
    }
  else
    {
      ret = ui_push(ui, &g_scr_app, in);
    }

  /* No room for the template's content: no screen of its own, or the one
   * before (ui_replace()), and the app told
   */

  s = app_screen(ui);
  if (ret == 0 && s != NULL && app_state(s)->tpl == NULL)
    {
      ui_remove(ui, s);
      ret = -ENOMEM;
    }
  else if (ret == 0 && s != NULL && kept)
    {
      tpl_board_carry(s, in, &keep);
    }

  return ret;
}

int app_update(FAR struct ui_s *ui, FAR const pnut_ui_update_request_t *in)
{
  FAR struct screen_s *s = app_screen(ui);
  FAR struct app_scr_s *st;

  if (s == NULL)
    {
      return 0;
    }

  /* The sheet's: a Busy's text, progress and cancel */

  st = app_state(s);
  if (st->sheet.screen != 0 && st->sheet.screen == in->screen)
    {
      if (in->which_change != PNUT_UI_UPDATE_REQUEST_BUSY_TAG ||
          st->sheet.kind != APP_SHEET_BUSY ||
          (in->change.busy.has_progress && in->change.busy.progress > 100))
        {
          return -EINVAL;
        }

      tpl_busy_set(s, &st->sheet.parts, &in->change.busy);
      st->sheet.cancel = in->change.busy.cancel;
      app_sheet_shadow(&st->sheet);
      app_sheet_keys(s);
      ui_place(ui);
      return 0;
    }

  if (st->screen != in->screen)
    {
      return 0;                   /* Another screen's: dropped */
    }

  switch (in->which_change)
    {
      case PNUT_UI_UPDATE_REQUEST_TITLE_TAG:
        block_header_title(s->header,
                           app_text(in->change.title, ui->texts[0],
                                    UI_TEXT_MAX));
        break;

      case PNUT_UI_UPDATE_REQUEST_MIDDLE_TAG:
        strlcpy(st->middle, in->change.middle.label, sizeof(st->middle));
        st->middle_off = in->change.middle.off;
        app_softkeys(s);
        break;

      case PNUT_UI_UPDATE_REQUEST_VIEWS_TAG:
        if (app_views_check(&in->change.views, st->noptions) < 0)
          {
            return -EINVAL;
          }

        app_views_set(s, &in->change.views);
        break;

      case PNUT_UI_UPDATE_REQUEST_TAG_TAG:
        if (!app_tag_ok(&in->change.tag))
          {
            return -EINVAL;
          }

        st->tag = in->change.tag;
        app_tag_draw(s);
        break;

      default:
        if (st->tpl == NULL || st->tpl->update == NULL ||
            st->tpl->update(s, in) < 0)
          {
            return -EINVAL;
          }

        app_menu_keep(s);         /* The menu's keys, while it is open */
        if (st->tpl == &g_tpl_busy)
          {
            app_softkeys(s);      /* Cancel may come or go */
          }

        break;
    }

  ui_place(ui);
  return 0;
}

int app_rows(FAR struct ui_s *ui, FAR const pnut_ui_rows_request_t *in)
{
  FAR struct screen_s *s = app_screen(ui);

  if (s != NULL && app_state(s)->screen == in->screen &&
      app_state(s)->tpl != NULL && app_state(s)->tpl->rows != NULL &&
      app_state(s)->tpl->rows(s, in) == 0)
    {
      ui_place(ui);
      return 1;
    }

  return 0;                       /* Not the screen's, or not asked */
}

int app_bubbles(FAR struct ui_s *ui,
                FAR const pnut_ui_bubbles_request_t *in)
{
  FAR struct screen_s *s = app_screen(ui);

  if (s != NULL && app_state(s)->screen == in->screen &&
      app_state(s)->tpl == &g_tpl_conversation)
    {
      tpl_conv_bubbles(s, in);
      app_menu_keep(s);
      ui_place(ui);
    }

  return 0;                       /* Not the screen's: dropped */
}

int app_text_chunk(FAR struct ui_s *ui,
                   FAR const pnut_ui_text_request_t *in)
{
  FAR struct screen_s *s = app_screen(ui);
  int ret;

  if (s == NULL || app_state(s)->screen != in->screen)
    {
      return 0;                   /* Not the screen's: dropped */
    }

  if (app_state(s)->tpl != &g_tpl_editor)
    {
      return -EINVAL;
    }

  ret = tpl_editor_text(s, in);
  if (ret == 0)
    {
      ui_place(ui);
    }

  return ret;
}

bool app_again(FAR struct screen_s *old, FAR struct screen_s *s)
{
  FAR struct host_app_s *app = host_app(&s->ui->host);

  return old->cls == &g_scr_app && s->cls == &g_scr_app &&
         app_state(old)->screen == app_state(s)->screen &&
         app_state(old)->tpl == app_state(s)->tpl &&
         (app == NULL || !app->back);
}

/* A Readout's line and a Conversation's composer have the keys though
 * nothing is typed in them; a sheet's field, a Form's row and an Editor's
 * text have them to be typed in.  A Board's line holds what is typed while
 * its cursor has the keys too.
 */

bool app_filled(FAR struct screen_s *s)
{
  FAR struct app_scr_s *st = app_state(s);

  if (st->sheet.screen == 0 && st->tpl == &g_tpl_board)
    {
      return tpl_board_filled(s);
    }

  if (!s->typing)
    {
      return false;
    }

  if (st->sheet.screen == 0 && st->tpl == &g_tpl_readout)
    {
      return tpl_readout_filled(s);
    }

  if (st->sheet.screen == 0 && st->tpl == &g_tpl_conversation)
    {
      return tpl_conv_filled(s);
    }

  return true;
}

void app_drawn(FAR struct screen_s *s, uint64_t armed)
{
  FAR struct app_sheet_s *sh = &app_state(s)->sheet;

  if (sh->armed == UI_ARMED_UNDRAWN)
    {
      sh->armed = armed;
    }
}

void app_unseen(FAR struct ui_s *ui)
{
  FAR struct screen_s *s = app_screen(ui);

  if (s != NULL && app_state(s)->tpl == &g_tpl_board)
    {
      tpl_board_drop(s, false);
    }

  if (s != NULL && app_state(s)->tpl == &g_tpl_grid)
    {
      tpl_grid_drop(s, false);
    }
}

void app_editor_out(FAR struct ui_s *ui, FAR struct host_app_s *app)
{
  FAR struct screen_s *s = app_screen(ui);

  if (s != NULL && app_state(s)->tpl == &g_tpl_editor)
    {
      tpl_editor_out(s, app, PNUT_UI_EDITED_WHY_LEAVING, false);
    }
}

void app_launch(FAR struct ui_s *ui, FAR const struct ui_app_s *a)
{
  int ret;

  if (a->settings)
    {
      ui_push(ui, &g_scr_settings, a);
    }
  else if (a->id == NULL)
    {
      ui_push(ui, &g_scr_unavailable, a);
    }
  else
    {
      /* With no room, or while the app's old task exits, it waits to
       * start, its Busy up; with no manifest, the app is not there;
       * disabled, the owner is asked to try again; failing otherwise
       * (logged), it could not be opened (the owner, L52)
       */

      ret = host_start_view(&ui->host, a->id, a->view);
      if (ret == -ENOENT || ret == -EINVAL || ret == -ENODEV)
        {
          ui_push(ui, &g_scr_unavailable, a);
        }
      else if (ret == -EACCES)
        {
          ui_push(ui, &g_scr_stopped, a);
        }
      else if (ret < 0)
        {
          app_failed(ui, NULL, a->icon, _(a->name));
        }
    }
}

int app_covered(FAR struct ui_s *ui, FAR const struct host_app_s *app)
{
  FAR struct screen_s *s;
  int i;
  int j;

  for (i = ui->depth - 1; i >= 0; i--)
    {
      if (ui->stack[i]->cls == &g_scr_app)
        {
          break;
        }
    }

  if (i < 0)
    {
      return -1;
    }

  for (j = i + 1; j < ui->depth; j++)
    {
      s = ui->stack[j];
      if (s->cls != &g_scr_opening || s->arg != app)
        {
          return 1;
        }
    }

  return 0;
}

bool app_answering(FAR struct ui_s *ui)
{
  FAR struct screen_s *s = ui_top(ui);
  FAR struct app_scr_s *st;

  if (s == NULL || s->cls != &g_scr_app)
    {
      return false;
    }

  st = app_state(s);
  return st->menu.box != NULL ||
         (st->sheet.screen != 0 && st->sheet.kind != APP_SHEET_BUSY);
}

FAR const void *app_menu(FAR struct screen_s *s)
{
  return app_state(s)->menu.box;
}

void app_gone(FAR struct ui_s *ui, bool back)
{
  FAR struct screen_s *s = app_screen(ui);

  /* A switch to it not drawn yet is not taken on the screen beneath: the
   * app never reached the glass.  Drawn, the way back from it is a switch
   * of its own, beneath the SIM PIN taken when the PIN goes (as L21).
   */

  back = back && s != NULL && !display_switching(&ui->display);
  display_unswitch(&ui->display);
  if (s != NULL)
    {
      ui_remove(ui, s);
    }

  if (back)
    {
      display_switch(&ui->display);
    }
}
