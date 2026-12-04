/****************************************************************************
 * pnut-os/tests/unit/test_ui_month.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Month template (tpl_month.c; Cal-Month), catalogue level 4, shown by
 * a fake app: the grid with the app's marks, the day focused and its
 * events, the moves the system UI makes and tells (one unanswered at
 * most), the day chosen, an event opened.  The pictures go to SCREENS_DIR.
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
#include "describe.h"
#include "keymap.h"
#include "text.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MONTH     5               /* The Month's screen id */
#define OPT_TODAY 1
#define EV_AWAY   31
#define EV_OLA    32

/* The grid: its first week's top, a cell's size, 4 px in */

#define GRID_Y    (44 + 16)
#define CELL_W    33
#define CELL_H    24

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_templates[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_MONTH
};

static bool g_seen[12];
static int g_from;
static uint32_t g_focus[3];       /* The Show's focus: year, month, day */
static int g_more;                /* The Show's extra events past two */
static bool g_bad;                /* A Show that does not hold together */
static int g_bads;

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

static FAR struct tpl_month_s *month(void)
{
  return &((FAR struct app_scr_s *)ui_top(&g_ui)->state)->t.month;
}

static bool title_is(FAR const char *title, FAR const char *year)
{
  FAR lv_obj_t *header = ui_top(&g_ui)->header;

  return strcmp(block_header_text(header, BLOCK_HEADER_TITLE), title) == 0 &&
         strcmp(block_header_text(header, BLOCK_HEADER_PAGE), year) == 0;
}

/* A cell's middle: day d of the month shown */

static void tap_day(int d)
{
  FAR struct tpl_month_s *m = month();
  int i = (describe_weekday_of(m->date.year, m->date.month, 1) + 6) % 7 +
          d - 1;

  tap(4 + (i % 7) * CELL_W + CELL_W / 2, GRID_Y + (i / 7) * CELL_H + 10);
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

static void day_marks(FAR pnut_ui_month_t *m, uint32_t day, uint32_t dots,
                      int bar)
{
  FAR pnut_ui_month_day_t *d = &m->days[m->days_count++];

  d->day  = day;
  d->dots = dots;
  d->bar  = bar;
}

/* September 2026's marks, as Cal-Month draws them */

static void september(FAR pnut_ui_month_t *m)
{
  day_marks(m, 1, 1, PNUT_UI_MONTH_DAY_BAR_NONE);
  day_marks(m, 3, 2, PNUT_UI_MONTH_DAY_BAR_NONE);
  day_marks(m, 8, 1, PNUT_UI_MONTH_DAY_BAR_NONE);
  day_marks(m, 10, 1, PNUT_UI_MONTH_DAY_BAR_NONE);
  day_marks(m, 15, 1, PNUT_UI_MONTH_DAY_BAR_NONE);
  day_marks(m, 17, 2, PNUT_UI_MONTH_DAY_BAR_NONE);
  day_marks(m, 21, 1, PNUT_UI_MONTH_DAY_BAR_NONE);
  day_marks(m, 22, 3, PNUT_UI_MONTH_DAY_BAR_ONE);
  day_marks(m, 23, 2, PNUT_UI_MONTH_DAY_BAR_FIRST);
  day_marks(m, 24, 1, PNUT_UI_MONTH_DAY_BAR_MIDDLE);
  day_marks(m, 25, 5, PNUT_UI_MONTH_DAY_BAR_LAST);
  day_marks(m, 26, 0, PNUT_UI_MONTH_DAY_BAR_FIRST);
  day_marks(m, 27, 0, PNUT_UI_MONTH_DAY_BAR_LAST);
  day_marks(m, 29, 1, PNUT_UI_MONTH_DAY_BAR_NONE);
}

/* The day's events: Tomek away all day (2 / 3), Meet Ola 18:00-19:00 */

static void events(FAR pnut_ui_month_t *m)
{
  FAR pnut_ui_month_event_t *e;

  e = &m->events[m->events_count++];
  e->id = EV_AWAY;
  e->all_day = true;
  strcpy(e->title, "Tomek away");
  strcpy(e->value, "2 / 3");

  e = &m->events[m->events_count++];
  e->id = EV_OLA;
  e->start = 18 * 60;
  e->has_end = true;
  e->end = 19 * 60;
  strcpy(e->title, "Meet Ola");
  strcpy(e->detail, "The station");
}

static void show_month(void)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_month_t *m = &in.content.month;

  memset(&in, 0, sizeof(in));
  in.screen = MONTH;
  strcpy(in.title, "Calendar");
  strcpy(in.middle, "Day");
  in.options_count = 1;
  in.options[0].id = OPT_TODAY;
  strcpy(in.options[0].label, "Today");
  strcpy(in.options[0].letter, "t");
  in.which_content = PNUT_UI_SHOW_REQUEST_MONTH_TAG;
  m->has_focus   = true;
  m->focus.year  = g_focus[0];
  m->focus.month = g_focus[1];
  m->focus.day   = g_focus[2];
  if (g_focus[1] == 9)
    {
      september(m);
    }

  events(m);
  m->more = g_more;
  if (g_bad)
    {
      m->days_count = 0;
      day_marks(m, 31, 1, PNUT_UI_MONTH_DAY_BAR_NONE);
    }

  app_send_show(&g_app, &in);
}

/* The app's answer for a day: its events, the month's marks */

static void answer(uint32_t month, uint32_t day, bool marks)
{
  static pnut_ui_update_request_t in;
  FAR pnut_ui_month_t *m = &in.change.month;

  memset(&in, 0, sizeof(in));
  in.screen = MONTH;
  in.which_change = PNUT_UI_UPDATE_REQUEST_MONTH_TAG;
  m->has_focus   = true;
  m->focus.year  = 2026;
  m->focus.month = month;
  m->focus.day   = day;
  if (marks && month == 9)
    {
      september(m);
    }
  else if (marks)
    {
      day_marks(m, 2, 2, PNUT_UI_MONTH_DAY_BAR_NONE);
      day_marks(m, day, 1, PNUT_UI_MONTH_DAY_BAR_ONE);
    }

  events(m);
  app_send_update(&g_app, &in);
}

/* The DAY_FOCUSED events since g_from: how many, the last one's day */

static int told(FAR uint32_t *month, FAR uint32_t *day)
{
  FAR const pnut_ui_input_t *in;
  int n = app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_DAY_FOCUSED, &in);

  if (in != NULL)
    {
      assert_int_equal(in->screen, MONTH);
      assert_int_equal(in->which_value, PNUT_UI_INPUT_DAY_TAG);
      *month = in->value.day.month;
      *day   = in->value.day.day;
    }

  return n;
}

/****************************************************************************
 * Name: test_month_shown
 *
 * Description:
 *   Cal-Month: the month's name as the title, its year at the right; the
 *   weekdays from Monday; the days, today (22 September, the tests'
 *   clock) underlined, the one focused inverted; the app's dots and bars;
 *   the day focused named under the grid ("THU 24 SEP") and its events,
 *   all day and timed; Options, the app's primary action, Back.
 ****************************************************************************/

static void shown_look(void)
{
  FAR struct tpl_month_s *m = month();

  g_seen[0] = title_is("September", "2026");
  g_seen[1] = shows("M") && shows("30") && shows("THU 24 SEP") &&
              shows("ALL DAY") && shows("Tomek away") && shows("2 / 3") &&
              shows("18:00") && shows("19:00") && shows("Meet Ola") &&
              shows("The station");
  g_seen[2] = shows(UI_T_OPTIONS) && shows("Day") && shows(UI_T_BACK);
  g_seen[3] = m->dots[24] == 3 && m->bars[21] == 1 && m->weeks == 5 &&
              m->date.today_day == 22;
  save("app-month");
}

static void test_month_shown(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_month },
    { 350, shown_look },
    { 450, NULL },
  };

  write_manifest(FAKE_NOTES, "calendar", 1, g_templates);
  run(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_true(g_seen[3]);
}

/****************************************************************************
 * Name: test_month_moves
 *
 * Description:
 *   D moves a day, at once: the day's events go, the app is told (25
 *   September).  A second D before the app answers is drawn but not told;
 *   the answer for the 25th, no longer focused, brings its marks, not its
 *   events; the 26th is told then, and its answer shows its events.
 ****************************************************************************/

static void moves_d(void)
{
  mark();
  key('d', false);
}

static void moves_told(void)
{
  uint32_t mon = 0;
  uint32_t day = 0;

  g_seen[0] = told(&mon, &day) == 1 && mon == 9 && day == 25 &&
              shows("FRI 25 SEP") && !shows("Meet Ola") &&
              month()->dots[24] == 3;
  key('d', false);
}

static void moves_twice(void)
{
  uint32_t mon = 0;
  uint32_t day = 0;

  g_seen[1] = told(&mon, &day) == 1 && shows("SAT 26 SEP") &&
              month()->date.day == 26;
  answer(9, 25, true);
}

static void moves_answered(void)
{
  uint32_t mon = 0;
  uint32_t day = 0;

  g_seen[2] = told(&mon, &day) == 2 && day == 26 && !shows("Meet Ola");
  answer(9, 26, true);
}

static void moves_shown(void)
{
  g_seen[3] = shows("SAT 26 SEP") && shows("Meet Ola");
  key('s', false);                        /* A week: 3 October */
}

static void moves_week(void)
{
  uint32_t mon = 0;
  uint32_t day = 0;

  g_seen[4] = told(&mon, &day) == 3 && mon == 10 && day == 3 &&
              title_is("October", "2026") && month()->dots[24] == 0;
  answer(10, 3, true);
}

static void moves_marked(void)
{
  g_seen[5] = month()->dots[1] == 2 && month()->bars[2] == 1 &&
              shows("SAT 3 OCT");
  key('w', false);                        /* 26 September */
}

static void moves_back(void)
{
  g_seen[6] = title_is("September", "2026") && month()->date.day == 26 &&
              month()->dots[24] == 0;
}

static void test_month_moves(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_month },
    { 300, moves_d },
    { 400, moves_told },
    { 500, moves_twice },
    { 600, moves_answered },
    { 700, moves_shown },
    { 800, moves_week },
    { 900, moves_marked },
    { 1000, moves_back },
    { 1100, NULL },
  };

  int i;

  write_manifest(FAKE_NOTES, "calendar", 1, g_templates);
  run(steps, 12);
  for (i = 0; i < 7; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_month_pages
 *
 * Description:
 *   Space a month on, Shift+Space one back, the day kept within the month
 *   (31 January 2027 to 28 February); A from the 1st a month back.
 ****************************************************************************/

static void shift_space(void)
{
  input_key(&g_input, KEYMAP_SHIFT, true, true);
  key(' ', false);
  input_key(&g_input, KEYMAP_SHIFT, true, false);
}

static void pages_next(void)
{
  mark();
  key(' ', false);
}

static void pages_feb(void)
{
  g_seen[0] = title_is("February", "2027") && month()->date.day == 28 &&
              month()->weeks == 4;
  save("app-month-feb");
  answer(2, 28, false);                   /* Not 2027's: dropped */
  shift_space();
}

static void pages_back(void)
{
  g_seen[1] = title_is("January", "2027") && month()->date.day == 28;
  key('a', false);
  key('a', false);
}

static void test_month_pages(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_month },
    { 300, pages_next },
    { 400, pages_feb },
    { 500, pages_back },
    { 600, NULL },
  };

  write_manifest(FAKE_NOTES, "calendar", 1, g_templates);
  g_focus[0] = 2027;
  g_focus[1] = 1;
  g_focus[2] = 31;
  run(steps, 7);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_month_chosen
 *
 * Description:
 *   Enter chooses the day focused (date chosen); a day tapped is focused
 *   (and told), tapped again chosen; an event tapped is opened (row
 *   opened, its id); an option chosen names the option.
 ****************************************************************************/

static void chosen_enter(void)
{
  mark();
  key(KEYMAP_ENTER, true);
}

static void chosen_tap(void)
{
  tap_day(10);
}

static void chosen_again(void)
{
  tap_day(10);
}

static void chosen_event(void)
{
  answer(9, 10, true);
}

static void chosen_tap_event(void)
{
  tap(120, 44 + 16 + 5 * CELL_H + 6 + 20 + 28 + 20);    /* Meet Ola */
}

static void test_month_chosen(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_month },
    { 300, chosen_enter },
    { 400, chosen_tap },
    { 500, chosen_again },
    { 600, chosen_event },
    { 700, chosen_tap_event },
    { 800, NULL },
  };

  FAR const pnut_ui_input_t *in;
  uint32_t mon;
  uint32_t day;

  write_manifest(FAKE_NOTES, "calendar", 1, g_templates);
  run(steps, 9);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_DATE_CHOSEN, &in), 2);
  assert_int_equal(in->screen, MONTH);
  assert_int_equal(in->value.day.year, 2026);
  assert_int_equal(in->value.day.month, 9);
  assert_int_equal(in->value.day.day, 10);
  assert_int_equal(told(&mon, &day), 1);
  assert_int_equal(day, 10);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_ROW_OPENED, &in), 1);
  assert_int_equal(in->row, EV_OLA);
}

/****************************************************************************
 * Name: test_month_six
 *
 * Description:
 *   A month of six weeks (November 2026, from a Sunday): the grid's rows
 *   fit; under it room for the all-day event alone, the other counted at
 *   the heading's right, with those the app did not send.
 ****************************************************************************/

static void six_look(void)
{
  FAR struct tpl_month_s *m = month();
  lv_area_t area;

  lv_obj_update_layout(ui_top(&g_ui)->root);
  lv_obj_get_coords(m->events, &area);
  g_seen[0] = m->weeks == 6 && shows("Tomek away") && !shows("Meet Ola") &&
              shows("+3") && area.y1 < 320 - 32;
  save("app-month-six");
}

static void test_month_six(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_month },
    { 350, six_look },
    { 450, NULL },
  };

  write_manifest(FAKE_NOTES, "calendar", 1, g_templates);
  g_focus[0] = 2026;
  g_focus[1] = 11;
  g_focus[2] = 26;
  g_more = 2;
  run(steps, 5);
  assert_true(g_seen[0]);
}

/****************************************************************************
 * Name: test_month_held
 *
 * Description:
 *   D held a second, the app answering nothing: the focus moves on every
 *   repeat, the app is told once, and stays on (its events never pile up
 *   past its queue).
 ****************************************************************************/

static void held_down(void)
{
  mark();
  input_key(&g_input, 'd', false, true);
}

static void held_up(void)
{
  uint32_t mon = 0;
  uint32_t day = 0;

  input_key(&g_input, 'd', false, false);
  g_seen[0] = told(&mon, &day) == 1 && day == 25 &&
              month()->date.month == 10 && g_app.up;
}

static void test_month_held(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_month },
    { 300, held_down },
    { 1800, held_up },
    { 1900, NULL },
  };

  write_manifest(FAKE_NOTES, "calendar", 1, g_templates);
  run(steps, 6);
  assert_true(g_seen[0]);
}

/****************************************************************************
 * Name: test_month_invalid
 *
 * Description:
 *   Refused: no focus, a day that is not one, marks on a day past the
 *   month's end, a bar not of the five, a start past midnight; an Update
 *   of another kind.
 ****************************************************************************/

static void show_bad(void)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_month_t *m = &in.content.month;

  memset(&in, 0, sizeof(in));
  in.screen = MONTH;
  in.which_content = PNUT_UI_SHOW_REQUEST_MONTH_TAG;
  m->has_focus   = true;
  m->focus.year  = 2026;
  m->focus.month = 9;
  m->focus.day   = 24;
  switch (g_bads)
    {
      case 0:
        m->has_focus = false;
        break;

      case 1:
        m->focus.month = 2;
        m->focus.day   = 29;
        break;

      case 2:
        day_marks(m, 31, 1, PNUT_UI_MONTH_DAY_BAR_NONE);
        break;

      case 3:
        day_marks(m, 3, 1, 7);
        break;

      default:
        m->events_count = 1;
        m->events[0].start = 24 * 60;
        break;
    }

  app_send_show(&g_app, &in);
}

static void update_bad(void)
{
  static pnut_ui_update_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = MONTH;
  in.which_change = PNUT_UI_UPDATE_REQUEST_FORM_ROW_TAG;
  in.change.form_row.id = 1;
  app_send_update(&g_app, &in);
}

static void test_month_invalid(void **state)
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
    { 200, show_month },
    { 300, update_bad },
    { 400, NULL },
  };

  write_manifest(FAKE_NOTES, "calendar", 1, g_templates);
  for (g_bads = 0; g_bads < 5; g_bads++)
    {
      run(steps, 4);
      assert_int_equal(g_app.status, PNUT_STATUS_INVALID);
    }

  run(update, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_INVALID);
}

static int setup(void **state)
{
  fake_setup(state);
  memset(g_seen, 0, sizeof(g_seen));
  g_focus[0] = 2026;
  g_focus[1] = 9;
  g_focus[2] = 24;
  g_more = 0;
  g_bad = false;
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
    cmocka_unit_test_setup_teardown(test_month_shown, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_month_moves, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_month_pages, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_month_chosen, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_month_six, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_month_held, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_month_invalid, setup,
                                    fake_teardown),
  };

  return cmocka_run_group_tests_name("ui_month", tests, NULL, NULL);
}
