/****************************************************************************
 * pnut-os/tests/unit/test_ui_rowact.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A List's rows of their own action (phone.md's Recent, Rem-Spec): Enter
 * and the middle softkey run it, E and a tap open the row; a box in the
 * lead (Rem-Today) is such an action, flipped at once.  A fake app
 * shows the List, the test presses keys and taps and reads back the
 * events; the screens are drawn to images, compared with tests/screens.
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
#include "icons.h"
#include "keymap.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define RECENT     7              /* The List's screen id */
#define TODAY      9
#define SHEET      8
#define OPT_REMOVE 41
#define OPT_NEW    42

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_all[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM
};

/* Recent's calls (made up), the last of them one that only opens */

static const char *const g_names[] =
{
  "Ada Example", "Bo Example", "+1 000 555 0100", "Cy Example"
};

static const char *const g_how[] =
{
  "Missed \xc2\xb7 mobile", "Outgoing \xc2\xb7 work \xc2\xb7 4 min",
  "Incoming \xc2\xb7 1 min", "Outgoing \xc2\xb7 mobile \xc2\xb7 12 min"
};

/* What a step saw, kept while the loop runs */

static char g_middle[UI_TEXT_MAX];
static char g_middles[4][UI_TEXT_MAX];
static int g_nmiddles;
static uint16_t g_focus;
static int g_from;
static bool g_off;                /* The middle softkey off */
static int g_rows = 4;            /* Rows shown */
static bool g_last_opens;         /* The last row has no action */
static char g_leads[3][8];        /* The first rows' leads, as drawn */
static int g_nleads;

/* Today's reminders (Rem-Today, made up): eight, so that a page turns;
 * the third done; the last one the way to Done, which only opens
 */

static const char *const g_todo[] =
{
  "Pay electricity bill", "Send Q3 figures to Ada", "Call the dentist",
  "Buy milk, bread", "Water the plants", "Return library books",
  "Renew car insurance", "Done today \xc2\xb7 2"
};

static const char *const g_due[] =
{
  "Overdue \xc2\xb7 Mon 21 \xc2\xb7 Home", "16:00 \xc2\xb7 Work",
  "Done just now \xc2\xb7 Home", "Today \xc2\xb7 Shopping",
  "Today \xc2\xb7 Home", "Today \xc2\xb7 Home", "Today \xc2\xb7 Home", ""
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void make_call(FAR pnut_ui_row_t *row, int i)
{
  memset(row, 0, sizeof(*row));
  row->id = 101 + i;
  strlcpy(row->title, g_names[i], sizeof(row->title));
  strlcpy(row->detail, g_how[i], sizeof(row->detail));
  if (g_names[i][0] == '+')
    {
      strlcpy(row->lead, "phone", sizeof(row->lead));
    }
  else
    {
      row->initials = true;
      row->lead[0] = g_names[i][0];
      row->lead[1] = 'E';
    }

  row->which_value = PNUT_UI_ROW_TEXT_TAG;
  strlcpy(row->value.text, i == 0 ? "12:41" : i == 1 ? "10:05" : "Mon",
          sizeof(row->value.text));
  row->unread = i == 0;           /* A missed call, bold */
  row->acts   = !(g_last_opens && i == g_rows - 1);
  row->trailer = g_how[i][0] == 'O' ? PNUT_UI_ROW_TRAILER_ARROW_OUT :
                                      PNUT_UI_ROW_TRAILER_ARROW_IN;
}

/* Recent: its calls, Call on the middle softkey, Remove in Options */

static void show_recent(void)
{
  static pnut_ui_show_request_t in;
  int i;

  memset(&in, 0, sizeof(in));
  in.screen = RECENT;
  strcpy(in.title, "Recent");
  strcpy(in.middle, "Call");
  in.middle_off = g_off;
  in.options_count = 1;
  in.options[0].id = OPT_REMOVE;
  strcpy(in.options[0].label, "Remove from Recent");
  strcpy(in.options[0].letter, "x");

  in.which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  in.content.list.count = g_rows;
  in.content.list.rows_count = g_rows;
  for (i = 0; i < g_rows; i++)
    {
      make_call(&in.content.list.rows[i], i);
    }

  app_send_show(&g_app, &in);
}

/* Today: its reminders, Done on the middle softkey, New reminder in
 * Options (Rem-Today)
 */

static void show_today(void)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_row_t *row;
  int i;

  memset(&in, 0, sizeof(in));
  in.screen = TODAY;
  strcpy(in.title, "Today");
  strcpy(in.middle, "Done");
  in.options_count = 1;
  in.options[0].id = OPT_NEW;
  strcpy(in.options[0].label, "New reminder");
  strcpy(in.options[0].letter, "n");
  in.which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  in.content.list.count = 8;
  in.content.list.rows_count = 8;
  for (i = 0; i < 8; i++)
    {
      row = &in.content.list.rows[i];
      row->id = 201 + i;
      strlcpy(row->title, g_todo[i], sizeof(row->title));
      strlcpy(row->detail, g_due[i], sizeof(row->detail));
      if (i == 7)
        {
          strlcpy(row->lead, "tick", sizeof(row->lead));
          row->trailer = PNUT_UI_ROW_TRAILER_CHEVRON;
          continue;
        }

      strlcpy(row->lead, "phone", sizeof(row->lead));   /* Not drawn */
      row->has_box = true;
      row->box     = i == 2;
      if (i == 0)
        {
          row->which_value = PNUT_UI_ROW_TEXT_TAG;
          strlcpy(row->value.text, "!!", sizeof(row->value.text));
        }
    }

  app_send_show(&g_app, &in);
}

/* The app takes a tick: the row again, as done */

static void update_done(void)
{
  static pnut_ui_update_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = TODAY;
  in.which_change = PNUT_UI_UPDATE_REQUEST_ROW_TAG;
  in.change.row.id = 201;
  strlcpy(in.change.row.title, g_todo[0], sizeof(in.change.row.title));
  strlcpy(in.change.row.detail, "Done just now \xc2\xb7 Home",
          sizeof(in.change.row.detail));
  in.change.row.has_box = true;
  in.change.row.box     = true;
  app_send_update(&g_app, &in);
}

static void show_confirm(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = SHEET;
  in.sheet  = true;
  in.which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  strcpy(in.content.confirm.question, "Clear all calls?");
  strcpy(in.content.confirm.confirm, "Clear");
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

/* The middle softkey's label, as drawn; the first two rows' trailers */

static char g_trailers[2][8];

static void look(void)
{
  FAR struct screen_s *s = ui_top(&g_ui);
  FAR struct app_scr_s *st = s->state;
  FAR lv_obj_t *cell = block_softkey(st->keys, 1);
  int i;

  for (i = 0; i < 2; i++)
    {
      strlcpy(g_trailers[i],
              lv_label_get_text(lv_obj_get_child(st->t.list.rows[i], 3)),
              sizeof(g_trailers[i]));
    }

  g_middle[0] = '\0';
  if (lv_obj_get_child_count(cell) > 0)
    {
      strlcpy(g_middle,
              lv_label_get_text(lv_obj_get_child(lv_obj_get_child(cell, 0),
                                                 0)),
              sizeof(g_middle));
    }

  g_focus = s->focus;
}

static void look_middle(void)
{
  look();
  strlcpy(g_middles[g_nmiddles++], g_middle, sizeof(g_middles[0]));
}

/* The first three rows' leads, as drawn */

static void look_leads(void)
{
  FAR struct screen_s *s = ui_top(&g_ui);
  FAR struct app_scr_s *st = s->state;
  int i;

  for (i = 0; i < 3; i++)
    {
      strlcpy(g_leads[i],
              lv_label_get_text(lv_obj_get_child(st->t.list.rows[i], 0)),
              sizeof(g_leads[i]));
    }

  g_nleads++;
  look();
}

static void mark(void)
{
  g_from = g_app.nevents;
}

static void enter(void)
{
  key(KEYMAP_ENTER, true);
}

static void e_key(void)
{
  key('e', false);
}

static void middle(void)
{
  key(KEYMAP_F2, true);
}

static void options(void)
{
  key(KEYMAP_F1, true);
}

static void down(void)
{
  key('s', false);
}

static void up(void)
{
  key('w', false);
}

static void tap_third(void)
{
  tap(120, BLOCK_HEADER_H + 2 * BLOCK_ROW_H + BLOCK_ROW_H / 2);
}

static void tap_second_box(void)
{
  tap(8 + BLOCK_LEAD_W / 2, BLOCK_HEADER_H + BLOCK_ROW_H + BLOCK_ROW_H / 2);
}

static void page_next(void)
{
  key(' ', false);
}

/* Up from the second page's first row: the first page again */

static void page_prev(void)
{
  key('w', false);
}

static void img_today(void)
{
  save("app-list-box");
}

static void tap_middle(void)
{
  tap(120, 320 - BLOCK_FOOTER_H / 2);
}

static void img_recent(void)
{
  save("app-list-acts");
}

static void img_opens(void)
{
  save("app-list-acts-open");
}

/****************************************************************************
 * Name: test_acts
 *
 * Description:
 *   Recent's calls act: Enter, the middle softkey and a tap on it call
 *   back (MIDDLE with the row); E and a tap on the row open it.  The
 *   middle softkey names the app's action; the calls' arrows say which
 *   way they went (Phone-Recent).
 ****************************************************************************/

static void test_acts(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_recent },
    { 300, look },
    { 310, img_recent },
    { 320, mark },
    { 330, enter },
    { 400, e_key },
    { 500, middle },
    { 600, tap_middle },
    { 700, tap_third },
    { 800, look },
    { 900, NULL },
  };

  FAR const pnut_ui_input_t *in;

  g_off = false;
  g_rows = 4;
  g_last_opens = false;
  write_manifest(FAKE_NOTES, "phone", 5, g_all);
  run(steps, 13);

  assert_string_equal(g_middle, "Call");
  assert_string_equal(g_trailers[0], UI_ICON_ARROW_IN);   /* Missed */
  assert_string_equal(g_trailers[1], UI_ICON_ARROW_OUT);
  assert_int_equal(app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_MIDDLE,
                              &in), 3);
  assert_int_equal(in->row, 101);
  assert_int_equal(in->screen, RECENT);
  assert_int_equal(in->which_value, 0);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_ROW_OPENED, &in), 2);
  assert_int_equal(in->row, 103);   /* The tap, on the third */
  assert_int_equal(g_focus, 2);
}

/****************************************************************************
 * Name: test_acts_mixed
 *
 * Description:
 *   On a list with rows of their own action, a row with none opens on
 *   Enter too, and the middle softkey names Open on it; back on a row
 *   that acts, the app's label again.
 ****************************************************************************/

static void test_acts_mixed(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_recent },
    { 300, look_middle },
    { 310, down },
    { 320, down },
    { 330, down },
    { 400, look_middle },
    { 410, img_opens },
    { 420, mark },
    { 430, enter },
    { 500, middle },
    { 600, up },
    { 700, look_middle },
    { 800, NULL },
  };

  FAR const pnut_ui_input_t *in;

  g_off = false;
  g_rows = 4;
  g_last_opens = true;
  g_nmiddles = 0;
  write_manifest(FAKE_NOTES, "phone", 5, g_all);
  run(steps, 15);

  assert_int_equal(g_nmiddles, 3);
  assert_string_equal(g_middles[0], "Call");
  assert_string_equal(g_middles[1], "Open");
  assert_string_equal(g_middles[2], "Call");
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_ROW_OPENED, &in), 2);
  assert_int_equal(in->row, 104);
  assert_int_equal(app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_MIDDLE,
                              &in), 0);
}

/****************************************************************************
 * Name: test_acts_off
 *
 * Description:
 *   The middle softkey off: Enter and the softkey do nothing on a row of
 *   its own action, which E still opens (opening it is not its action).
 ****************************************************************************/

static void test_acts_off(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_recent },
    { 300, mark },
    { 310, enter },
    { 400, middle },
    { 500, e_key },
    { 600, look },
    { 700, NULL },
  };

  FAR const pnut_ui_input_t *in;

  g_off = true;
  g_rows = 4;
  g_last_opens = false;
  write_manifest(FAKE_NOTES, "phone", 5, g_all);
  run(steps, 9);

  assert_string_equal(g_middle, "");
  assert_int_equal(app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_MIDDLE,
                              &in), 0);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_ROW_OPENED, &in), 1);
  assert_int_equal(in->row, 101);
}

/****************************************************************************
 * Name: test_acts_over
 *
 * Description:
 *   Enter is the primary action, as ever, over a List of rows that act:
 *   in the options it chooses the one focused, on a Confirm it confirms;
 *   the row's action is not run.
 ****************************************************************************/

static void test_acts_over(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_recent },
    { 300, mark },
    { 310, options },
    { 400, enter },
    { 500, show_confirm },
    { 600, enter },
    { 700, NULL },
  };

  FAR const pnut_ui_input_t *in;

  g_off = false;
  g_rows = 4;
  g_last_opens = false;
  write_manifest(FAKE_NOTES, "phone", 5, g_all);
  run(steps, 9);

  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, &in), 1);
  assert_int_equal(in->option, OPT_REMOVE);
  assert_int_equal(in->row, 101);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_CONFIRMED, &in), 1);
  assert_int_equal(in->screen, SHEET);
  assert_int_equal(app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_MIDDLE,
                              &in), 0);
}

/****************************************************************************
 * Name: test_box
 *
 * Description:
 *   Today's reminders: Enter ticks the focused box at once and tells the
 *   app (MIDDLE, on), and again empties it; a tap on a box focuses its row
 *   and ticks it; E opens the row.  The box stays as the page turns and
 *   comes back, and as the app sends the row again.  The last row, with no
 *   box, opens on Enter, the middle softkey naming Open.
 ****************************************************************************/

static void last_row(void)
{
  key('s', false);
}

static void test_box(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_today },
    { 300, look_leads },
    { 310, mark },
    { 320, enter },
    { 400, look_leads },
    { 410, enter },
    { 500, enter },
    { 600, tap_second_box },
    { 700, e_key },
    { 800, page_next },
    { 900, page_prev },
    { 1000, look_leads },
    { 1010, img_today },
    { 1020, update_done },
    { 1100, page_next },
    { 1200, last_row },
    { 1300, look_middle },
    { 1310, enter },
    { 1400, NULL },
  };

  FAR const pnut_ui_input_t *in;
  int n;
  int i;

  g_nleads = 0;
  g_nmiddles = 0;
  write_manifest(FAKE_NOTES, "reminders", 5, g_all);
  run(steps, 21);

  /* Enter ticks the first, Enter empties it, Enter ticks it again, the tap
   * ticks the second; back from page 2, all three ticked
   */

  assert_int_equal(g_nleads, 3);
  n = app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_MIDDLE, &in);
  assert_int_equal(n, 4);
  for (i = g_from, n = 0; i < g_app.nevents; i++)
    {
      in = &g_app.events[i].kind.input;
      if (g_app.events[i].which_kind != PNUT_UI_EVENT_INPUT_TAG ||
          in->action != PNUT_UI_INPUT_ACTION_MIDDLE)
        {
          continue;
        }

      assert_int_equal(in->which_value, PNUT_UI_INPUT_ON_TAG);
      assert_int_equal(in->row, n < 3 ? 201 : 202);
      assert_int_equal(in->value.on, n != 1);
      n++;
    }

  assert_string_equal(g_leads[0], UI_ICON_BOX_TICKED);
  assert_string_equal(g_leads[1], UI_ICON_BOX_TICKED);
  assert_string_equal(g_leads[2], UI_ICON_BOX_TICKED);
  assert_int_equal(g_focus, 7);
  assert_int_equal(g_nmiddles, 1);
  assert_string_equal(g_middles[0], "Open");

  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_ROW_OPENED, &in), 2);
  assert_int_equal(in->row, 208);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_acts, fake_setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_acts_mixed, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_acts_off, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_acts_over, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_box, fake_setup, fake_teardown),
  };

  return cmocka_run_group_tests_name("ui_rowact", tests, NULL, NULL);
}
