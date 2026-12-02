/****************************************************************************
 * pnut-os/tests/unit/test_ui_form.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* RFC 0037's step 3 templates (#139), as the canvas draws them: Form
 * (Cat-Form), Choice (Cat-Choice) and the pickers Number
 * (Cat-Form-Number), Time (Cat-Time) and Date (Cat-Date), shown by a fake
 * app; the events they send.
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

#define LORA      7               /* The Form's screen id */
#define ALARM     8

/* The LoRa form's rows (Cat-Form) */

#define ROW_NAME    1
#define ROW_REGION  2
#define ROW_POWER   3
#define ROW_RELAY   4
#define ROW_HOPS    5
#define ROW_SHARE   6

#define ROW_DAY     11
#define ROW_TIME    12

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_all[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_FORM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CHOICE,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_DATE,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_TIME,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_NUMBER
};

static int g_from;
static uint16_t g_focus;
static bool g_typing;
static bool g_seen[8];            /* Texts a step looked for */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Whether a label shown under obj has this text */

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

static void form_row(FAR pnut_ui_form_row_t *row, uint32_t id, int kind,
                     FAR const char *label)
{
  memset(row, 0, sizeof(*row));
  row->id = id;
  row->kind = kind;
  strlcpy(row->label, label, sizeof(row->label));
}

static void row_text(FAR pnut_ui_form_row_t *row, FAR const char *text)
{
  row->which_value = PNUT_UI_FORM_ROW_TEXT_TAG;
  strlcpy(row->value.text, text, sizeof(row->value.text));
}

static void row_on(FAR pnut_ui_form_row_t *row, bool on)
{
  row->which_value = PNUT_UI_FORM_ROW_ON_TAG;
  row->value.on = on;
}

/* Cat-Form's LoRa settings */

static void show_lora(void)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_form_row_t *r = in.content.form.rows;

  memset(&in, 0, sizeof(in));
  in.screen = LORA;
  strcpy(in.title, "LoRa");
  in.options_count = 1;
  in.options[0].id = 1;
  strcpy(in.options[0].label, "Reset to defaults");
  in.which_content = PNUT_UI_SHOW_REQUEST_FORM_TAG;
  in.content.form.rows_count = 6;
  form_row(&r[0], ROW_NAME, PNUT_UI_FORM_ROW_KIND_TEXT, "Node name");
  row_text(&r[0], "M-7F3A");
  form_row(&r[1], ROW_REGION, PNUT_UI_FORM_ROW_KIND_CHOICE, "Region");
  row_text(&r[1], "EU 868");
  form_row(&r[2], ROW_POWER, PNUT_UI_FORM_ROW_KIND_VALUE, "Transmit power");
  row_text(&r[2], "14 dBm");
  form_row(&r[3], ROW_RELAY, PNUT_UI_FORM_ROW_KIND_SWITCH, "Relay messages");
  row_on(&r[3], true);
  form_row(&r[4], ROW_HOPS, PNUT_UI_FORM_ROW_KIND_VALUE, "Hop limit");
  row_text(&r[4], "3 hops");
  form_row(&r[5], ROW_SHARE, PNUT_UI_FORM_ROW_KIND_SWITCH, "Share location");
  row_on(&r[5], false);
  app_send_show(&g_app, &in);
}

/* An alarm: its day and time, formatted by the system UI */

static void show_alarm(void)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_form_row_t *r = in.content.form.rows;

  memset(&in, 0, sizeof(in));
  in.screen = ALARM;
  strcpy(in.title, "Alarm");
  in.which_content = PNUT_UI_SHOW_REQUEST_FORM_TAG;
  in.content.form.rows_count = 2;
  form_row(&r[0], ROW_DAY, PNUT_UI_FORM_ROW_KIND_DATE, "Day");
  r[0].which_value = PNUT_UI_FORM_ROW_DAY_TAG;
  r[0].value.day.year  = 2026;
  r[0].value.day.month = 9;
  r[0].value.day.day   = 25;
  form_row(&r[1], ROW_TIME, PNUT_UI_FORM_ROW_KIND_TIME, "Time");
  r[1].which_value = PNUT_UI_FORM_ROW_MINUTES_TAG;
  r[1].value.minutes = 6 * 60 + 30;
  app_send_show(&g_app, &in);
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

static void look(void)
{
  g_focus  = ui_top(&g_ui)->focus;
  g_typing = ui_top(&g_ui)->typing;
}

static void down(void)
{
  key('s', false);
}

static void enter(void)
{
  key(KEYMAP_ENTER, true);
}

/* A row's middle, at y of the row index i under the header */

static void tap_row(int i)
{
  tap(120, BLOCK_HEADER_H + i * BLOCK_ROW_H + BLOCK_ROW_H / 2);
}

/****************************************************************************
 * Name: test_form_shown
 *
 * Description:
 *   Cat-Form: the six rows, the first focused; the middle is the
 *   template's own, Change; Transmit power focused as the board draws it.
 ****************************************************************************/

static void shown_look(void)
{
  look();
  g_seen[0] = shows("Node name") && shows("M-7F3A");
  g_seen[1] = shows("Region") && shows("EU 868");
  g_seen[2] = shows("14 dBm") && shows("3 hops");
  g_seen[3] = shows(UI_T_ON) && shows(UI_T_OFF);
  g_seen[4] = shows(UI_T_CHANGE);
}

static void down2(void)
{
  down();
  down();
}

static void img_form(void)
{
  look();
  save("app-form");
}

static void test_form_shown(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_lora },
    { 300, shown_look },
    { 310, down2 },
    { 900, img_form },
    { 950, NULL },
  };

  write_manifest(FAKE_NOTES, "settings", 5, g_all);
  run(steps, 7);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_true(g_seen[3]);
  assert_true(g_seen[4]);
  assert_int_equal(g_focus, 3);           /* Transmit power */
}

/****************************************************************************
 * Name: test_form_switch
 *
 * Description:
 *   A switch toggles in place, by Enter or a tap, and says its new value.
 ****************************************************************************/

static void switch_relay(void)
{
  mark();
  down();
  down();
  down();
  enter();
}

static void switch_look(void)
{
  g_seen[0] = shows(UI_T_OFF);
  tap_row(5);                             /* Share location */
}

static void test_form_switch(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_lora },
    { 300, switch_relay },
    { 400, switch_look },
    { 500, NULL },
  };

  FAR const pnut_ui_input_t *in;

  write_manifest(FAKE_NOTES, "settings", 5, g_all);
  run(steps, 6);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_VALUE_CHANGED, &in), 2);
  assert_int_equal(g_app.events[g_from].kind.input.row, ROW_RELAY);
  assert_int_equal(g_app.events[g_from].kind.input.which_value,
                   PNUT_UI_INPUT_ON_TAG);
  assert_false(g_app.events[g_from].kind.input.value.on);
  assert_int_equal(in->row, ROW_SHARE);
  assert_true(in->value.on);
  assert_true(g_seen[0]);
}

/****************************************************************************
 * Name: test_form_open
 *
 * Description:
 *   A choice, a value, a day or a time is opened: the app answers with its
 *   picker.  By Enter, the middle softkey, and a tap.
 ****************************************************************************/

static void open_region(void)
{
  mark();
  down();
  enter();
}

static void open_power(void)
{
  down();
  key(KEYMAP_F2, true);                   /* The middle softkey */
}

static void open_hops(void)
{
  tap_row(4);
}

static void test_form_open(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_lora },
    { 300, open_region },
    { 400, open_power },
    { 500, open_hops },
    { 600, NULL },
  };

  FAR const pnut_ui_input_t *in;

  write_manifest(FAKE_NOTES, "settings", 5, g_all);
  run(steps, 7);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_ROW_OPENED, &in), 3);
  assert_int_equal(g_app.events[g_from].kind.input.row, ROW_REGION);
  assert_int_equal(in->row, ROW_HOPS);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_VALUE_CHANGED, &in), 0);
}

/****************************************************************************
 * Name: test_form_text
 *
 * Description:
 *   A text row typed in place: Enter takes the keys, letters type, Enter
 *   commits (Text, with the row); Back leaves the field, and commits too,
 *   never leaving the screen.
 ****************************************************************************/

static void text_start(void)
{
  save("app-form-text");                  /* The text row focused */
  mark();
  enter();
}

static void text_type(void)
{
  look();
  key('x', false);
  key('y', false);
  key(KEYMAP_BACKSPACE, true);            /* Delete: the y */
  enter();
}

static void text_again(void)
{
  look();
  g_seen[0] = g_typing;
  enter();
  key('z', false);
  key(KEYMAP_F3, true);                   /* Back: leaves the field */
}

static void text_after(void)
{
  look();
  g_seen[1] = strcmp(ui_top(&g_ui)->cls->name, "app") == 0 &&
              shows("M-7F3Axz");
}

static void test_form_text(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_lora },
    { 300, text_start },
    { 400, text_type },
    { 500, text_again },
    { 600, text_after },
    { 700, NULL },
  };

  FAR const pnut_ui_text_t *t;
  FAR const pnut_ui_input_t *in;

  write_manifest(FAKE_NOTES, "settings", 5, g_all);
  g_typing = false;
  run(steps, 8);
  assert_false(g_typing);                 /* After Back: no longer typing */
  assert_false(g_seen[0]);                /* After the first Enter: done */
  assert_true(g_seen[1]);                 /* Still the Form, as typed */
  assert_int_equal(app_texts(&g_app, g_from, false, &t), 2);
  assert_int_equal(t->row, ROW_NAME);
  assert_string_equal(t->text, "M-7F3Axz");
  assert_int_equal(app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_BACK,
                              &in), 0);
}

/****************************************************************************
 * Name: test_form_values
 *
 * Description:
 *   A day and a time, formatted by the system UI; a row replaced by an
 *   Update; an Update of a row that is not there is refused.
 ****************************************************************************/

static void values_look(void)
{
  g_seen[0] = shows("Fri, 25 Sep 2026");
  g_seen[1] = shows("06:30");
}

static void update_time(void)
{
  static pnut_ui_update_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = ALARM;
  in.which_change = PNUT_UI_UPDATE_REQUEST_FORM_ROW_TAG;
  form_row(&in.change.form_row, ROW_TIME, PNUT_UI_FORM_ROW_KIND_TIME,
           "Time");
  in.change.form_row.which_value = PNUT_UI_FORM_ROW_MINUTES_TAG;
  in.change.form_row.value.minutes = 7 * 60 + 5;
  app_send_update(&g_app, &in);
}

static void updated_look(void)
{
  g_seen[2] = shows("07:05");
  g_seen[3] = !shows("06:30");
}

static void update_missing(void)
{
  static pnut_ui_update_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = ALARM;
  in.which_change = PNUT_UI_UPDATE_REQUEST_FORM_ROW_TAG;
  form_row(&in.change.form_row, 99, PNUT_UI_FORM_ROW_KIND_TIME, "Time");
  in.change.form_row.which_value = PNUT_UI_FORM_ROW_MINUTES_TAG;
  app_send_update(&g_app, &in);
}

static void test_form_values(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_alarm },
    { 300, values_look },
    { 310, update_time },
    { 400, updated_look },
    { 410, update_missing },
    { 500, NULL },
  };

  write_manifest(FAKE_NOTES, "clock", 5, g_all);
  run(steps, 8);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_true(g_seen[3]);
  assert_int_equal(g_app.status, PNUT_STATUS_INVALID);
}

/****************************************************************************
 * Name: test_form_invalid
 *
 * Description:
 *   A Form that does not hold together is refused: a row of id 0, two of
 *   one id, a switch without its on, a day without its day, a focus on no
 *   row.
 ****************************************************************************/

static int g_bad;

static void show_bad(void)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_form_row_t *r = in.content.form.rows;

  memset(&in, 0, sizeof(in));
  in.screen = LORA;
  strcpy(in.title, "LoRa");
  in.which_content = PNUT_UI_SHOW_REQUEST_FORM_TAG;
  in.content.form.rows_count = 2;
  form_row(&r[0], ROW_NAME, PNUT_UI_FORM_ROW_KIND_TEXT, "Node name");
  row_text(&r[0], "M-7F3A");
  form_row(&r[1], ROW_RELAY, PNUT_UI_FORM_ROW_KIND_SWITCH, "Relay");
  row_on(&r[1], true);

  switch (g_bad)
    {
      case 0:
        r[1].id = 0;
        break;

      case 1:
        r[1].id = ROW_NAME;
        break;

      case 2:
        row_text(&r[1], "On");
        break;

      case 3:
        r[1].kind = PNUT_UI_FORM_ROW_KIND_DATE;
        break;

      default:
        in.focus = 99;
        break;
    }

  app_send_show(&g_app, &in);
}

static void test_form_invalid(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_bad },
    { 300, NULL },
  };

  write_manifest(FAKE_NOTES, "settings", 5, g_all);
  for (g_bad = 0; g_bad < 5; g_bad++)
    {
      run(steps, 4);
      assert_int_equal(g_app.status, PNUT_STATUS_INVALID);
    }
}

/****************************************************************************
 * Name: test_choice_screen
 *
 * Description:
 *   Cat-Choice: the items with their radios, the one chosen marked and
 *   focused, what each means, the note under them; Select (the template's
 *   own) makes a choice, Back goes to the app.
 ****************************************************************************/

#define REFRESH   9
#define REGION    10

static void choice_item(FAR pnut_ui_choice_item_t *it, uint32_t id,
                        FAR const char *title, FAR const char *detail)
{
  memset(it, 0, sizeof(*it));
  it->id = id;
  strlcpy(it->title, title, sizeof(it->title));
  strlcpy(it->detail, detail, sizeof(it->detail));
}

static void show_refresh(void)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_choice_t *c = &in.content.choice;

  memset(&in, 0, sizeof(in));
  in.screen = REFRESH;
  strcpy(in.title, "Refresh mode");
  in.which_content = PNUT_UI_SHOW_REQUEST_CHOICE_TAG;
  c->items_count = 3;
  choice_item(&c->items[0], 1, "Quality",
              "4 greys \xc2\xb7 slowest, cleanest");
  choice_item(&c->items[1], 2, "Balanced", "Greys to read, fast to type");
  choice_item(&c->items[2], 3, "Fast",
              "Black and white \xc2\xb7 most ghosting");
  c->chosen = 2;
  strcpy(c->note, "A full refresh still cleans up after every 5 page "
                  "turns.");
  app_send_show(&g_app, &in);
}

static void choice_look(void)
{
  look();
  g_seen[0] = shows("Balanced") && shows("Greys to read, fast to type");
  g_seen[1] = shows(UI_T_SELECT);
  g_seen[2] = shows("A full refresh still cleans up after every 5 page "
                    "turns.");
  save("app-choice");
  mark();
  down();
  enter();
}

static void choice_back(void)
{
  key(KEYMAP_F3, true);
}

static void test_choice_screen(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_refresh },
    { 300, choice_look },
    { 400, choice_back },
    { 500, NULL },
  };

  FAR const pnut_ui_input_t *in;

  write_manifest(FAKE_NOTES, "settings", 5, g_all);
  run(steps, 6);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_int_equal(g_focus, 2);           /* The one chosen */
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_CHOICE_MADE, &in), 1);
  assert_int_equal(in->screen, REFRESH);
  assert_int_equal(in->row, 3);           /* Fast */
  assert_int_equal(app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_BACK,
                              &in), 1);
}

/****************************************************************************
 * Name: test_choice_sheet
 *
 * Description:
 *   Choice as a sheet over the Form: its own id; Select answers it and
 *   closes it; Cancel and Back cancel it; the Form stays beneath.
 ****************************************************************************/

static void show_region(void)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_choice_t *c = &in.content.choice;

  memset(&in, 0, sizeof(in));
  in.screen = REGION;
  in.sheet  = true;
  strcpy(in.title, "Region");
  in.which_content = PNUT_UI_SHOW_REQUEST_CHOICE_TAG;
  c->items_count = 3;
  choice_item(&c->items[0], 1, "EU 868", "");
  choice_item(&c->items[1], 2, "US 915", "");
  choice_item(&c->items[2], 3, "AU 915", "");
  c->chosen = 1;
  app_send_show(&g_app, &in);
}

static void sheet_choose(void)
{
  save("app-choice-sheet");
  mark();
  down();
  enter();
}

static void sheet_after(void)
{
  FAR struct app_scr_s *st = ui_top(&g_ui)->state;

  g_seen[0] = st->sheet.screen == 0 && shows("Node name");
}

static void sheet_cancel(void)
{
  key(KEYMAP_F3, true);
}

static void sheet_back(void)
{
  key(KEYMAP_BACKSPACE, true);
}

static void test_choice_sheet(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_lora },
    { 250, show_region },
    { 350, sheet_choose },
    { 450, sheet_after },
    { 500, show_region },
    { 600, sheet_cancel },
    { 650, show_region },
    { 750, sheet_back },
    { 850, NULL },
  };

  FAR const pnut_ui_input_t *in;

  write_manifest(FAKE_NOTES, "settings", 5, g_all);
  run(steps, 11);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_CHOICE_MADE, &in), 1);
  assert_int_equal(in->screen, REGION);
  assert_int_equal(in->row, 2);
  assert_true(g_seen[0]);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_CANCELLED, &in), 2);
  assert_int_equal(in->screen, REGION);
  assert_int_equal(app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_BACK,
                              &in), 0);
}

/****************************************************************************
 * Name: test_choice_invalid
 *
 * Description:
 *   A Choice without items, with an item of id 0, two of one id, or a
 *   chosen one not among them, is refused.
 ****************************************************************************/

static void show_bad_choice(void)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_choice_t *c = &in.content.choice;

  memset(&in, 0, sizeof(in));
  in.screen = REFRESH;
  strcpy(in.title, "Refresh mode");
  in.which_content = PNUT_UI_SHOW_REQUEST_CHOICE_TAG;
  c->items_count = 2;
  choice_item(&c->items[0], 1, "Quality", "");
  choice_item(&c->items[1], 2, "Fast", "");
  switch (g_bad)
    {
      case 0:
        c->items_count = 0;
        break;

      case 1:
        c->items[1].id = 0;
        break;

      case 2:
        c->items[1].id = 1;
        break;

      default:
        c->chosen = 7;
        break;
    }

  app_send_show(&g_app, &in);
}

static void test_choice_invalid(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_bad_choice },
    { 300, NULL },
  };

  write_manifest(FAKE_NOTES, "settings", 5, g_all);
  for (g_bad = 0; g_bad < 4; g_bad++)
    {
      run(steps, 4);
      assert_int_equal(g_app.status, PNUT_STATUS_INVALID);
    }
}

/****************************************************************************
 * Name: test_number
 *
 * Description:
 *   Cat-Form-Number: the sheet over the Form, NUMBER, the title, the value
 *   with its unit, the range as the hint; digits typed (letter keys type
 *   them, as the SIM PIN screen's), Delete; a value out of the range is
 *   not set; Set (Enter, the middle softkey) sets it, Cancel and Back
 *   cancel; the keys go back to steering as it closes.
 ****************************************************************************/

#define POWER     13

static void show_power(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = POWER;
  in.sheet  = true;
  strcpy(in.title, "Transmit power");
  in.which_content = PNUT_UI_SHOW_REQUEST_NUMBER_TAG;
  in.content.number.value = 14;
  in.content.number.min   = 1;
  in.content.number.max   = 22;
  strcpy(in.content.number.unit, "dBm");
  app_send_show(&g_app, &in);
}

static void number_look(void)
{
  look();
  g_seen[0] = g_typing && shows("14") && shows("dBm");
  g_seen[1] = shows("Transmit power") && shows(UI_T_SET);
  g_seen[2] = shows("Whole number, 1 to 22");
  save("app-number");
  mark();
  key(KEYMAP_BACKSPACE, true);            /* Delete, twice */
  key(KEYMAP_BACKSPACE, true);
  key('3', false);
  key('0', false);
  enter();                                /* 30: out of the range */
}

static void number_set(void)
{
  g_seen[3] = shows("30");
  key(KEYMAP_BACKSPACE, true);
  enter();                                /* 3 */
}

static void number_after(void)
{
  FAR struct app_scr_s *st = ui_top(&g_ui)->state;

  look();
  g_seen[4] = st->sheet.screen == 0 && !g_typing;
}

static void number_cancel(void)
{
  key(KEYMAP_F3, true);
}

static void test_number(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_lora },
    { 250, show_power },
    { 350, number_look },
    { 450, number_set },
    { 550, number_after },
    { 600, show_power },
    { 700, number_cancel },
    { 800, NULL },
  };

  FAR const pnut_ui_input_t *in;

  write_manifest(FAKE_NOTES, "settings", 5, g_all);
  run(steps, 10);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_true(g_seen[3]);
  assert_true(g_seen[4]);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_VALUE_SET, &in), 1);
  assert_int_equal(in->screen, POWER);
  assert_int_equal(in->which_value, PNUT_UI_INPUT_NUMBER_TAG);
  assert_int_equal(in->value.number, 3);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_CANCELLED, &in), 1);
}

/* A range the wrong way round, a value outside it: refused */

static void show_bad_number(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = POWER;
  in.sheet  = true;
  in.which_content = PNUT_UI_SHOW_REQUEST_NUMBER_TAG;
  in.content.number.min = g_bad == 0 ? 22 : 1;
  in.content.number.max = g_bad == 0 ? 1 : 22;
  in.content.number.value = g_bad == 0 ? 5 : 40;
  app_send_show(&g_app, &in);
}

static void test_number_invalid(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_lora },
    { 250, show_bad_number },
    { 350, NULL },
  };

  write_manifest(FAKE_NOTES, "settings", 5, g_all);
  for (g_bad = 0; g_bad < 2; g_bad++)
    {
      run(steps, 5);
      assert_int_equal(g_app.status, PNUT_STATUS_INVALID);
    }
}

/****************************************************************************
 * Name: test_time
 *
 * Description:
 *   Cat-Time, over the whole screen: the header's title and icon its own
 *   while it is open; the hours and the minutes in their boxes, the one
 *   changed inverted; W and S change it (round the clock), A and D
 *   switch; digits typed fill it; Set sets the time, Cancel cancels, and
 *   the screen's title comes back.
 ****************************************************************************/

#define ALARM_TIME  14

static char g_header[64];

static void show_alarm_time(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = ALARM_TIME;
  in.sheet  = true;
  strcpy(in.title, "Alarm time");
  in.which_content = PNUT_UI_SHOW_REQUEST_TIME_TAG;
  in.content.time.minutes = 23 * 60 + 30;
  app_send_show(&g_app, &in);
}

static void time_look(void)
{
  strlcpy(g_header, block_header_text(ui_top(&g_ui)->header,
                                      BLOCK_HEADER_TITLE),
          sizeof(g_header));
  g_seen[0] = shows("23") && shows("30") && shows(UI_T_SET);
  save("app-time");
  mark();
  key('w', false);                        /* 23 to 00 */
  key('w', false);                        /* 01 */
  key('d', false);                        /* The minutes */
  key('s', false);                        /* 29 */
}

static void time_type(void)
{
  g_seen[1] = shows("01") && shows("29");
  key('4', false);
  key('5', false);                        /* 45 */
}

static void time_set(void)
{
  g_seen[2] = shows("45");
  enter();
}

static void time_after(void)
{
  FAR struct app_scr_s *st = ui_top(&g_ui)->state;

  g_seen[3] = st->sheet.screen == 0 &&
              strcmp(block_header_text(ui_top(&g_ui)->header,
                                       BLOCK_HEADER_TITLE), "Alarm") == 0;
}

static void test_time(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_alarm },
    { 250, show_alarm_time },
    { 350, time_look },
    { 450, time_type },
    { 550, time_set },
    { 650, time_after },
    { 700, show_alarm_time },
    { 800, sheet_cancel },
    { 900, NULL },
  };

  FAR const pnut_ui_input_t *in;

  write_manifest(FAKE_NOTES, "clock", 5, g_all);
  run(steps, 11);
  assert_string_equal(g_header, "Alarm time");
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_true(g_seen[3]);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_TIME_SET, &in), 1);
  assert_int_equal(in->screen, ALARM_TIME);
  assert_int_equal(in->which_value, PNUT_UI_INPUT_MINUTES_TAG);
  assert_int_equal(in->value.minutes, 1 * 60 + 45);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_CANCELLED, &in), 1);
}

/****************************************************************************
 * Name: test_time_one_digit
 *
 * Description:
 *   An hour no second digit can follow (3 to 9) is whole at once: the
 *   minutes are typed next, so "930" sets 09:30.
 ****************************************************************************/

static void time_type_short(void)
{
  key('9', false);
  key('3', false);
  key('0', false);
}

static void time_look_short(void)
{
  g_seen[0] = shows("09") && shows("30");
  enter();
}

static void test_time_one_digit(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_alarm },
    { 250, show_alarm_time },
    { 350, time_type_short },
    { 450, time_look_short },
    { 550, NULL },
  };

  FAR const pnut_ui_input_t *in;

  write_manifest(FAKE_NOTES, "clock", 5, g_all);
  run(steps, 7);
  assert_true(g_seen[0]);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_TIME_SET, &in), 1);
  assert_int_equal(in->value.minutes, 9 * 60 + 30);
}

/* A time past the day's end: refused */

static void show_bad_time(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = ALARM_TIME;
  in.sheet  = true;
  in.which_content = PNUT_UI_SHOW_REQUEST_TIME_TAG;
  in.content.time.minutes = 24 * 60;
  app_send_show(&g_app, &in);
}

static void test_time_invalid(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_alarm },
    { 250, show_bad_time },
    { 350, NULL },
  };

  write_manifest(FAKE_NOTES, "clock", 5, g_all);
  run(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_INVALID);
}

/****************************************************************************
 * Name: test_date
 *
 * Description:
 *   Cat-Date, over the whole screen: the month's name between its arrows,
 *   the weekdays from Monday, the days, today underlined (22 September,
 *   the tests' clock) and the one chosen inverted, its day written under
 *   them.  D and A move a day, S and W a week, across months; Space and
 *   Shift+Space a month; Select chooses it (date chosen); Cancel cancels.
 ****************************************************************************/

#define DATE_SHEET  15

static uint32_t g_day[3];

static void show_date(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = DATE_SHEET;
  in.sheet  = true;
  strcpy(in.title, "Date");
  in.which_content = PNUT_UI_SHOW_REQUEST_DATE_TAG;
  in.content.date.has_day = true;
  in.content.date.day.year  = g_day[0];
  in.content.date.day.month = g_day[1];
  in.content.date.day.day   = g_day[2];
  app_send_show(&g_app, &in);
}

static void shift_space(void)
{
  input_key(&g_input, KEYMAP_SHIFT, true, true);
  key(' ', false);
  input_key(&g_input, KEYMAP_SHIFT, true, false);
}

static void date_look(void)
{
  strlcpy(g_header, block_header_text(ui_top(&g_ui)->header,
                                      BLOCK_HEADER_TITLE),
          sizeof(g_header));
  g_seen[0] = shows("September 2026") && shows("25") && shows("M") &&
              shows(UI_T_SELECT);
  g_seen[1] = shows("Fri, 25 Sep 2026 \xc2\xb7 tap the month to jump");
  save("app-date");
  mark();
  key('d', false);                        /* 26 September */
  key('s', false);                        /* 3 October */
}

static void date_moved(void)
{
  g_seen[2] = shows("October 2026") &&
              shows("Sat, 3 Oct 2026 \xc2\xb7 tap the month to jump");
  key('a', false);                        /* 2 October */
  shift_space();                          /* 2 September */
  enter();
}

static void test_date(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_alarm },
    { 250, show_date },
    { 350, date_look },
    { 450, date_moved },
    { 550, show_date },
    { 650, sheet_cancel },
    { 750, NULL },
  };

  FAR const pnut_ui_input_t *in;

  write_manifest(FAKE_NOTES, "clock", 5, g_all);
  g_day[0] = 2026;
  g_day[1] = 9;
  g_day[2] = 25;
  run(steps, 9);
  assert_string_equal(g_header, "Date");
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_DATE_CHOSEN, &in), 1);
  assert_int_equal(in->screen, DATE_SHEET);
  assert_int_equal(in->which_value, PNUT_UI_INPUT_DAY_TAG);
  assert_int_equal(in->value.day.year, 2026);
  assert_int_equal(in->value.day.month, 9);
  assert_int_equal(in->value.day.day, 2);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_CANCELLED, &in), 1);
}

/****************************************************************************
 * Name: test_date_views
 *
 * Description:
 *   W from the first week reaches the month's name; Enter there opens the
 *   months (Cat-Date-Month), and their year's name the years
 *   (Cat-Date-Year), 2020 to 2031; four digits typed jump to a year;
 *   Enter opens its months, a month its days, the day kept (the 4th, as
 *   the cursor went up through the weeks); Back steps back a view, never
 *   cancelling.
 ****************************************************************************/

static void views_up(void)
{
  mark();
  key('w', false);                        /* 18 */
  key('w', false);                        /* 11 */
  key('w', false);                        /* 4 */
  key('w', false);                        /* The month's name */
  enter();
}

static void views_months(void)
{
  g_seen[0] = shows("2026") && shows("Sep") && shows("Dec");
  save("app-date-month");
  key('d', false);                        /* October */
  key(KEYMAP_BACKSPACE, true);            /* Back: the days again */
}

static void views_back(void)
{
  g_seen[1] = shows("September 2026");
  key('w', false);
  key('w', false);
  key('w', false);
  key('w', false);
  enter();                                /* The months */
  key('w', false);                        /* Jan, Feb, Mar's row: Sep */
  key('w', false);                        /* Jun */
  key('w', false);                        /* Mar */
  key('w', false);                        /* The year's name */
  enter();
}

static void views_years(void)
{
  g_seen[2] = shows("2020 \xe2\x80\x93 2031") && shows("2026");
  save("app-date-year");
  key('2', false);
  key('0', false);
  key('3', false);
  key('5', false);                        /* 2035 */
  enter();                                /* Its months */
}

static void views_into(void)
{
  g_seen[3] = shows("2035");
  enter();                                /* September 2035 */
}

static void views_day(void)
{
  g_seen[4] = shows("September 2035");
  enter();                                /* 4 September 2035 */
}

static void test_date_views(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_alarm },
    { 250, show_date },
    { 350, views_up },
    { 450, views_months },
    { 550, views_back },
    { 650, views_years },
    { 750, views_into },
    { 850, views_day },
    { 950, NULL },
  };

  FAR const pnut_ui_input_t *in;

  write_manifest(FAKE_NOTES, "clock", 5, g_all);
  g_day[0] = 2026;
  g_day[1] = 9;
  g_day[2] = 25;
  run(steps, 11);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_true(g_seen[3]);
  assert_true(g_seen[4]);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_CANCELLED, &in), 0);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_DATE_CHOSEN, &in), 1);
  assert_int_equal(in->value.day.year, 2035);
  assert_int_equal(in->value.day.month, 9);
  assert_int_equal(in->value.day.day, 4);
}

/****************************************************************************
 * Name: test_date_month_end
 *
 * Description:
 *   A month on from 31 January 2024 is the 29th of February, a leap
 *   year's; a day on from it the 1st of March.
 ****************************************************************************/

static void end_next(void)
{
  mark();
  key(' ', false);
  enter();
}

static void test_date_month_end(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_alarm },
    { 250, show_date },
    { 350, end_next },
    { 450, NULL },
  };

  FAR const pnut_ui_input_t *in;

  write_manifest(FAKE_NOTES, "clock", 5, g_all);
  g_day[0] = 2024;
  g_day[1] = 1;
  g_day[2] = 31;
  run(steps, 6);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_DATE_CHOSEN, &in), 1);
  assert_int_equal(in->value.day.month, 2);
  assert_int_equal(in->value.day.day, 29);
}

/****************************************************************************
 * Name: test_date_six_weeks
 *
 * Description:
 *   A month over six weeks (November 2026, from a Sunday): the line at the
 *   foot still within the area, above the softkeys (found on the phone).
 ****************************************************************************/

static void six_look(void)
{
  FAR struct app_scr_s *st = ui_top(&g_ui)->state;
  FAR lv_obj_t *area = st->sheet.date.area;
  lv_area_t box;
  lv_area_t line;

  lv_obj_update_layout(area);
  lv_obj_get_coords(area, &box);
  lv_obj_get_coords(lv_obj_get_child(area, -1), &line);
  g_seen[0] = shows("November 2026") && line.y2 <= box.y2;
  save("app-date-six");
}

static void test_date_six_weeks(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_alarm },
    { 250, show_date },
    { 350, six_look },
    { 450, NULL },
  };

  write_manifest(FAKE_NOTES, "clock", 5, g_all);
  g_day[0] = 2026;
  g_day[1] = 11;
  g_day[2] = 26;
  run(steps, 6);
  assert_true(g_seen[0]);
}

/* A day that is not one: refused */

static void test_date_invalid(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_alarm },
    { 250, show_date },
    { 350, NULL },
  };

  /* Year, month and day, four times */

  static const uint32_t bad[12] =
  {
    2026, 2, 29, 2026, 13, 1, 1066, 10, 14, 2026, 4, 0
  };

  int i;

  write_manifest(FAKE_NOTES, "clock", 5, g_all);
  for (i = 0; i < 4; i++)
    {
      memcpy(g_day, &bad[3 * i], sizeof(g_day));
      run(steps, 5);
      assert_int_equal(g_app.status, PNUT_STATUS_INVALID);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_form_shown, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_form_switch, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_form_open, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_form_text, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_form_values, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_form_invalid, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_choice_screen, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_choice_sheet, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_choice_invalid, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_number, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_number_invalid, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_time, fake_setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_time_one_digit, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_time_invalid, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_date, fake_setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_date_views, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_date_month_end, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_date_six_weeks, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_date_invalid, fake_setup,
                                    fake_teardown),
  };

  return cmocka_run_group_tests_name("ui_form", tests, NULL, NULL);
}
