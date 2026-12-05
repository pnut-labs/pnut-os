/****************************************************************************
 * pnut-os/tests/unit/test_ui_level.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A Detail's level (UiLevel), shown by a fake app: a bar of steps under
 * its label, its number at the right, focused and not, at 0 and at 20 of
 * 20; A and D (Find held too) and taps on the bar's halves stepping it,
 * each step drawn in one partial refresh and sent at once (value
 * changed); its ends; a key held one step; the app's Update of it, the
 * same level drawing nothing; the invalid refused.  The pictures go to
 * SCREENS_DIR.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include "apptpl.h"
#include "blocks.h"
#include "keymap.h"
#include "text.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define PLAYING   7               /* The Detail's screen id */
#define ITEM_NOW  1
#define ITEM_VOL  2
#define ITEM_RATE 3

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_templates[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_DETAIL
};

static bool g_seen[12];
static int g_from;
static uint32_t g_value;          /* The Show's volume, of g_max */
static uint32_t g_max;
static uint32_t g_focus;          /* The Show's focus */
static int g_bads;
static int g_at;                  /* g_updates, g_fulls at a step */
static int g_fulls_at;
static FAR lv_obj_t *g_row;       /* The volume's block, kept */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool shown_in(FAR lv_obj_t *obj, FAR const char *text)
{
  uint32_t i;

  if (obj == NULL || lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN))
    {
      return false;
    }

  if (lv_obj_check_type(obj, &lv_label_class) &&
      strcmp(lv_label_get_text(obj), text) == 0)
    {
      return true;
    }

  for (i = 0; i < lv_obj_get_child_count(obj); i++)
    {
      if (shown_in(lv_obj_get_child(obj, i), text))
        {
          return true;
        }
    }

  return false;
}

static bool shows(FAR const char *text)
{
  return shown_in(ui_top(&g_ui)->root, text);
}

static FAR struct tpl_detail_s *detail(void)
{
  return &((FAR struct app_scr_s *)ui_top(&g_ui)->state)->t.detail;
}

/* The volume's row (the second item's block), its bar and its number */

static FAR lv_obj_t *volume(void)
{
  return list_find(&detail()->list, 2);
}

static FAR lv_obj_t *volume_bar(void)
{
  return lv_obj_get_child(lv_obj_get_child(lv_obj_get_child(volume(), 0),
                                           1), 0);
}

static FAR const char *volume_number(void)
{
  return lv_label_get_text(lv_obj_get_child(
                           lv_obj_get_child(lv_obj_get_child(volume(), 0),
                                            1), 1));
}

/* A point on the bar, a quarter in from its left (left) or its right */

static void tap_bar(bool left)
{
  lv_area_t a;

  lv_obj_get_coords(volume_bar(), &a);
  tap(left ? a.x1 + lv_area_get_width(&a) / 4 :
             a.x2 - lv_area_get_width(&a) / 4,
      (a.y1 + a.y2) / 2);
}

static void connect_app(void)
{
  app_connect(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, NULL, 32);
}

static void mark(void)
{
  g_from = g_app.nevents;
}

static void level(FAR pnut_ui_item_t *item, uint32_t id,
                  FAR const char *label, uint32_t value, uint32_t max)
{
  memset(item, 0, sizeof(*item));
  item->id = id;
  strcpy(item->label, label);
  item->which_value = PNUT_UI_ITEM_LEVEL_TAG;
  item->value.level.value = value;
  item->value.level.max = max;
}

static void text(FAR pnut_ui_item_t *item, uint32_t id,
                 FAR const char *label, FAR const char *value)
{
  memset(item, 0, sizeof(*item));
  item->id = id;
  strcpy(item->label, label);
  item->which_value = PNUT_UI_ITEM_TEXT_TAG;
  strcpy(item->value.text, value);
}

/* The radio's Playing: its state, the volume, a buffer's level only shown
 * (no id), the bitrate
 */

static void show_playing(void)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_detail_t *d = &in.content.detail;

  memset(&in, 0, sizeof(in));
  in.screen = PLAYING;
  strcpy(in.title, "Classical FM");
  strcpy(in.middle, "Stop");
  in.focus = g_focus;
  in.which_content = PNUT_UI_SHOW_REQUEST_DETAIL_TAG;
  d->items_count = 4;
  text(&d->items[0], ITEM_NOW, "Now", "Playing");
  level(&d->items[1], ITEM_VOL, "Volume", g_value, g_max);
  level(&d->items[2], 0, "Buffer", 3, 5);
  text(&d->items[3], ITEM_RATE, "Bitrate", "128 kbps");
  app_send_show(&g_app, &in);
}

/* The app's Update of an item, drawn at once */

static void update_item(FAR const pnut_ui_item_t *item)
{
  static pnut_ui_update_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = PLAYING;
  in.which_change = PNUT_UI_UPDATE_REQUEST_ITEM_TAG;
  in.change.item = *item;
  in.now = true;
  app_send_update(&g_app, &in);
}

/* The VALUE_CHANGED events since g_from: how many, the last one's number
 * (-1: none)
 */

static int stepped(FAR int64_t *number)
{
  FAR const pnut_ui_input_t *in;
  int n = app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_VALUE_CHANGED,
                     &in);

  *number = -1;
  if (in != NULL)
    {
      assert_int_equal(in->screen, PLAYING);
      assert_int_equal(in->row, ITEM_VOL);
      assert_int_equal(in->which_value, PNUT_UI_INPUT_NUMBER_TAG);
      *number = in->value.number;
    }

  return n;
}

/* The display's updates counted from here */

static void count(void)
{
  g_at = g_updates;
  g_fulls_at = g_fulls;
}

/* One partial refresh since count(), no full one */

static bool one_partial(void)
{
  return g_updates == g_at + 1 && g_fulls == g_fulls_at;
}

/* Find held and a letter */

static void steer(uint32_t letter)
{
  input_key(&g_input, KEYMAP_FIND, true, true);
  key(letter, false);
  input_key(&g_input, KEYMAP_FIND, true, false);
}

/****************************************************************************
 * Name: test_level_shown
 *
 * Description:
 *   The volume focused, 6 of 10: its label in capitals over a bar of ten
 *   steps, six filled, inverted with the row; its number at the right; a
 *   level without an id only shown.  Unfocused, the bar in black.  At 0 of
 *   10, and at 20 of 20, the most steps.
 ****************************************************************************/

static void shown_look(void)
{
  g_seen[0] = shows("VOLUME") && shows("BUFFER") &&
              strcmp(volume_number(), "6") == 0 && shows("3");
  g_seen[1] = ui_top(&g_ui)->focus == 2 && detail()->values[1] == 6 &&
              detail()->maxes[1] == 10 && detail()->maxes[2] == 5 &&
              detail()->maxes[0] == 0;
  save("app-level");
  mark();
  key('w', false);                        /* To Now */
}

static void shown_off(void)
{
  int64_t number;

  g_seen[2] = ui_top(&g_ui)->focus == 1 && stepped(&number) == 0;
  save("app-level-off");
}

static void shown_zero(void)
{
  g_seen[3] = strcmp(volume_number(), "0") == 0;
  save("app-level-0");
}

static void shown_max(void)
{
  g_seen[4] = strcmp(volume_number(), "20") == 0;
  save("app-level-max");
}

static void test_level_shown(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_playing },
    { 350, shown_look },
    { 1000, shown_off },
    { 1100, NULL },
  };

  static const struct step_s zero[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_playing },
    { 350, shown_zero },
    { 450, NULL },
  };

  static const struct step_s most[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_playing },
    { 350, shown_max },
    { 450, NULL },
  };

  write_manifest(FAKE_NOTES, "settings", 1, g_templates);
  run(steps, 6);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  g_value = 0;
  run(zero, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  g_value = 20;
  g_max = 20;
  run(most, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_true(g_seen[3]);
  assert_true(g_seen[4]);
}

/****************************************************************************
 * Name: test_level_steps
 *
 * Description:
 *   D steps the volume up, A down, Find+D too: each step sent at once
 *   (value changed, the item's id, the new number) and drawn with the
 *   key's redraw, one partial refresh; two keys within one redraw, one
 *   refresh.
 ****************************************************************************/

static void steps_up(void)
{
  mark();
  count();
  key('d', false);
}

static void steps_drawn(void)
{
  int64_t number;

  g_seen[0] = stepped(&number) == 1 && number == 7 &&
              strcmp(volume_number(), "7") == 0 &&
              detail()->values[1] == 7 && one_partial();
  count();
  key('a', false);
  key('a', false);
}

static void steps_down(void)
{
  int64_t number;

  g_seen[1] = stepped(&number) == 3 && number == 5 &&
              strcmp(volume_number(), "5") == 0 && one_partial();
  steer('d');
}

static void steps_steered(void)
{
  int64_t number;

  g_seen[2] = stepped(&number) == 4 && number == 6 &&
              ui_top(&g_ui)->focus == 2;
}

static void test_level_steps(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_playing },
    { 1000, steps_up },
    { 1600, steps_drawn },
    { 2200, steps_down },
    { 2800, steps_steered },
    { 2900, NULL },
  };

  write_manifest(FAKE_NOTES, "settings", 1, g_templates);
  run(steps, 8);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
}

/****************************************************************************
 * Name: test_level_ends
 *
 * Description:
 *   At 0, A sends nothing and draws nothing; D steps up to the max, 3,
 *   and no further.
 ****************************************************************************/

static void ends_below(void)
{
  mark();
  count();
  key('a', false);
}

static void ends_up(void)
{
  int64_t number;

  g_seen[0] = stepped(&number) == 0 && g_updates == g_at &&
              strcmp(volume_number(), "0") == 0;
  key('d', false);
  key('d', false);
  key('d', false);
  key('d', false);
}

static void ends_top(void)
{
  int64_t number;

  g_seen[1] = stepped(&number) == 3 && number == 3 &&
              strcmp(volume_number(), "3") == 0 &&
              detail()->values[1] == 3;
}

static void test_level_ends(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_playing },
    { 1000, ends_below },
    { 1600, ends_up },
    { 2200, ends_top },
    { 2300, NULL },
  };

  g_value = 0;
  g_max = 3;
  write_manifest(FAKE_NOTES, "settings", 1, g_templates);
  run(steps, 7);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
}

/****************************************************************************
 * Name: test_level_held
 *
 * Description:
 *   D held 1.5 s is one step, its repeats none (each would be sent, faster
 *   than an app answers); D pressed again, a second step.
 ****************************************************************************/

static void held_down(void)
{
  mark();
  input_key(&g_input, 'd', false, true);
}

static void held_up(void)
{
  int64_t number;

  input_key(&g_input, 'd', false, false);
  g_seen[0] = stepped(&number) == 1 && number == 7 && g_app.up;
}

static void held_again(void)
{
  key('d', false);
}

static void held_twice(void)
{
  int64_t number;

  g_seen[1] = stepped(&number) == 2 && number == 8;
}

static void test_level_held(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_playing },
    { 300, held_down },
    { 1800, held_up },
    { 1900, held_again },
    { 2000, held_twice },
    { 2100, NULL },
  };

  write_manifest(FAKE_NOTES, "settings", 1, g_templates);
  run(steps, 8);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
}

/****************************************************************************
 * Name: test_level_taps
 *
 * Description:
 *   Now focused, A and D send nothing.  A tap on the bar's left half
 *   focuses the volume and steps it down, on its right half up; a tap on
 *   its number only focuses it, nothing sent; Enter on it opens it, as any
 *   item (the primary action is the app's); a tap on Now still opens Now.
 ****************************************************************************/

static void taps_keys(void)
{
  mark();
  key('a', false);
  key('d', false);
}

static void taps_left(void)
{
  int64_t number;

  g_seen[0] = stepped(&number) == 0 && ui_top(&g_ui)->focus == 1;
  tap_bar(true);
}

static void taps_right(void)
{
  int64_t number;

  g_seen[1] = stepped(&number) == 1 && number == 5 &&
              ui_top(&g_ui)->focus == 2 &&
              strcmp(volume_number(), "5") == 0;
  tap_bar(false);
}

static void taps_number(void)
{
  int64_t number;
  lv_area_t a;

  g_seen[2] = stepped(&number) == 2 && number == 6;
  key('w', false);                        /* Back to Now */
  lv_obj_get_coords(lv_obj_get_child(lv_obj_get_parent(volume_bar()), 1),
                    &a);
  g_at = g_app.nevents;
  tap((a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2);
}

static void taps_enter(void)
{
  int64_t number;

  g_seen[3] = ui_top(&g_ui)->focus == 2 && g_app.nevents == g_at &&
              stepped(&number) == 2;
  key(KEYMAP_ENTER, true);
}

static void taps_now(void)
{
  tap(120, BLOCK_HEADER_H + BLOCK_ROW_H / 2);
}

static void test_level_taps(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_playing },
    { 300, taps_keys },
    { 400, taps_left },
    { 500, taps_right },
    { 600, taps_number },
    { 700, taps_enter },
    { 800, taps_now },
    { 900, NULL },
  };

  FAR const pnut_ui_input_t *in;

  g_focus = ITEM_NOW;
  write_manifest(FAKE_NOTES, "settings", 1, g_templates);
  run(steps, 10);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_true(g_seen[3]);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_ROW_OPENED, &in), 2);
  assert_int_equal(g_app.events[g_app.nevents - 2].kind.input.row,
                   ITEM_VOL);
  assert_int_equal(in->row, ITEM_NOW);
}

/****************************************************************************
 * Name: test_level_update
 *
 * Description:
 *   The app's Update of the volume as it is draws nothing, its block set
 *   in place; another value is drawn, in one partial refresh, the focus
 *   kept, and the next step goes on from it.  An Update of a text item
 *   replaces it, the focus staying on the volume.
 ****************************************************************************/

static void update_same(void)
{
  pnut_ui_item_t item;

  count();
  g_row = volume();
  level(&item, ITEM_VOL, "Volume", 6, 10);
  update_item(&item);
}

static void update_other(void)
{
  pnut_ui_item_t item;

  g_seen[0] = g_updates == g_at && g_app.status == PNUT_STATUS_OK &&
              volume() == g_row;          /* Set in place, not made anew */
  count();
  level(&item, ITEM_VOL, "Volume", 3, 10);
  update_item(&item);
}

static void update_step(void)
{
  g_seen[1] = one_partial() && strcmp(volume_number(), "3") == 0 &&
              ui_top(&g_ui)->focus == 2 &&
              lv_obj_get_style_bg_opa(volume(), 0) == LV_OPA_COVER;
  mark();
  key('d', false);
}

static void update_text(void)
{
  pnut_ui_item_t item;
  int64_t number;

  g_seen[2] = stepped(&number) == 1 && number == 4;
  text(&item, ITEM_NOW, "Now", "Buffering");
  update_item(&item);
}

static void update_look(void)
{
  g_seen[3] = shows("Buffering") && !shows("Playing") &&
              ui_top(&g_ui)->focus == 2 && detail()->list.focus == volume();
}

static void test_level_update(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_playing },
    { 1000, update_same },
    { 1500, update_other },
    { 2000, update_step },
    { 2600, update_text },
    { 3100, update_look },
    { 3200, NULL },
  };

  write_manifest(FAKE_NOTES, "settings", 1, g_templates);
  run(steps, 9);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_true(g_seen[3]);
}

/****************************************************************************
 * Name: test_level_invalid
 *
 * Description:
 *   Refused: a level of max 0 or 21, or of a value past its max; an
 *   Update of an item of id 0, of no item's id, of a level that does not
 *   hold together, or of another kind.
 ****************************************************************************/

static void show_bad(void)
{
  switch (g_bads)
    {
      case 0:
        g_max = 0;
        g_value = 0;
        break;

      case 1:
        g_max = 21;
        break;

      default:
        g_value = 11;
        break;
    }

  show_playing();
}

static void update_bad(void)
{
  static pnut_ui_update_request_t in;
  pnut_ui_item_t item;

  switch (g_bads)
    {
      case 0:
        level(&item, 0, "Volume", 6, 10);
        update_item(&item);
        break;

      case 1:
        level(&item, 9, "Volume", 6, 10);
        update_item(&item);
        break;

      case 2:
        level(&item, ITEM_VOL, "Volume", 6, 21);
        update_item(&item);
        break;

      default:
        memset(&in, 0, sizeof(in));
        in.screen = PLAYING;
        in.which_change = PNUT_UI_UPDATE_REQUEST_FORM_ROW_TAG;
        in.change.form_row.id = ITEM_VOL;
        app_send_update(&g_app, &in);
        break;
    }
}

static void test_level_invalid(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_bad },
    { 300, NULL },
  };

  static const struct step_s update[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_playing },
    { 300, update_bad },
    { 400, NULL },
  };

  write_manifest(FAKE_NOTES, "settings", 1, g_templates);
  for (g_bads = 0; g_bads < 3; g_bads++)
    {
      g_value = 6;
      g_max = 10;
      run(steps, 4);
      assert_int_equal(g_app.status, PNUT_STATUS_INVALID);
    }

  g_value = 6;
  g_max = 10;
  for (g_bads = 0; g_bads < 4; g_bads++)
    {
      run(update, 5);
      assert_int_equal(g_app.status, PNUT_STATUS_INVALID);
    }
}

static int setup(void **state)
{
  fake_setup(state);
  memset(g_seen, 0, sizeof(g_seen));
  g_value = 6;
  g_max = 10;
  g_focus = ITEM_VOL;
  g_bads = 0;
  g_from = 0;
  return 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_level_shown, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_level_steps, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_level_ends, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_level_held, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_level_taps, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_level_update, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_level_invalid, setup,
                                    fake_teardown),
  };

  return cmocka_run_group_tests_name("ui_level", tests, NULL, NULL);
}
