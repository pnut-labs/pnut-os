/****************************************************************************
 * pnut-os/tests/unit/test_ui_tag.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The header's tag (UiTag, catalogue level 6), given with a Show and
 * changed with an Update, by fake apps: words, a time the system UI
 * writes, or both; beside a list's page and what else a template puts in
 * its place, a chart's window, a Month's year; in place of a Readout's own
 * tag; the title cut to the room it leaves; a day on, the time dated; not
 * over a picker, nor on a sheet; a time no date has room for refused.  The
 * pictures go to SCREENS_DIR.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"
#include "fake_charts.h"

#include "blocks.h"
#include "keymap.h"
#include "text.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SCREEN    7
#define SHEET     8
#define DOT       " \xc2\xb7 "

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_templates[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_DETAIL,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_READOUT,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_MONTH,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_DATE,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM
};

static pnut_ui_show_request_t g_show;
static bool g_seen[8];
static int g_at;
static int g_fulls_at;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR lv_obj_t *header(void)
{
  return ui_top(&g_ui)->header;
}

/* The header's right, as drawn */

static bool right(FAR const char *text)
{
  return strcmp(block_header_text(header(), BLOCK_HEADER_PAGE), text) == 0;
}

static void connect_app(void)
{
  app_connect(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, NULL, 32);
}

static void show(void)
{
  app_send_show(&g_app, &g_show);
}

static void fresh(FAR const char *title, pb_size_t content)
{
  memset(&g_show, 0, sizeof(g_show));
  g_show.screen = SCREEN;
  strcpy(g_show.title, title);
  g_show.which_content = content;
}

static void tag(FAR const char *text, int64_t at)
{
  g_show.has_tag = true;
  strcpy(g_show.tag.text, text);
  g_show.tag.has_at = at != 0;
  g_show.tag.at = at;
}

/* The app's Update of the tag alone, drawn at once */

static void update_tag(FAR const char *text, int64_t at)
{
  static pnut_ui_update_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = SCREEN;
  in.which_change = PNUT_UI_UPDATE_REQUEST_TAG_TAG;
  strcpy(in.change.tag.text, text);
  in.change.tag.has_at = at != 0;
  in.change.tag.at = at;
  in.now = true;
  g_at = g_updates;
  g_fulls_at = g_fulls;
  app_send_update(&g_app, &in);
}

static bool one_partial(void)
{
  return g_updates == g_at + 1 && g_fulls == g_fulls_at;
}

/* A forecast's days, two pages of six */

static void days(void)
{
  static FAR const char * const names[] =
  {
    "Today", "Wed 23", "Thu 24", "Fri 25", "Sat 26", "Sun 27", "Mon 28",
    "Tue 29", "Wed 30", "Thu 1"
  };

  FAR pnut_ui_list_t *l = &g_show.content.list;
  int i;

  fresh("Sample Ridge Hut", PNUT_UI_SHOW_REQUEST_LIST_TAG);
  l->count = 10;
  l->rows_count = 10;
  for (i = 0; i < 10; i++)
    {
      l->rows[i].id = i + 1;
      strcpy(l->rows[i].lead, i % 3 == 0 ? "wx-rain" : "wx-cloudy");
      strcpy(l->rows[i].title, names[i]);
      strcpy(l->rows[i].detail, i % 3 == 0 ? "Rain 4 mm" : "Cloudy");
      l->rows[i].which_value = PNUT_UI_ROW_TEXT_TAG;
      strcpy(l->rows[i].value.text, "6\xc2\xb0 0\xc2\xb0");
    }
}

/****************************************************************************
 * Name: test_tag_list
 *
 * Description:
 *   Words beside a list's page, "tag · 1/2", kept as the page changes; the
 *   title cut with an ellipsis to the room left, whole for the rest (its
 *   views' mark after it).  An Update of the tag redraws the header alone,
 *   one partial refresh; emptied, the page alone, the title whole.
 ****************************************************************************/

static FAR const char *title_shown(void)
{
  return block_header_text(header(), BLOCK_HEADER_TITLE_CUT);
}

static void list_look(void)
{
  g_seen[0] = right("Example data" DOT "1/2") &&
              strcmp(block_header_text(header(), BLOCK_HEADER_TITLE),
                     "Sample Ridge Hut") == 0;
  g_seen[1] = strstr(title_shown(), "\xe2\x80\xa6") != NULL &&
              strncmp(title_shown(), "Sample", 6) == 0;
  save("app-tag-list");
  key(' ', false);
}

static void list_page(void)
{
  g_seen[2] = right("Example data" DOT "2/2");
  update_tag("", 0);
}

static void list_none(void)
{
  g_seen[3] = right("2/2") && one_partial() &&
              strcmp(title_shown(), "Sample Ridge Hut") == 0;
  update_tag("as of", CHARTS_HOUR - 1200);
}

static void list_time(void)
{
  g_seen[4] = right("as of 13:40" DOT "2/2");
}

static void test_tag_list(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 350, list_look },
    { 1000, list_page },
    { 1600, list_none },
    { 1700, list_time },
    { 1800, NULL },
  };

  int i;

  days();
  tag("Example data", 0);
  run(steps, 8);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  for (i = 0; i < 5; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_tag_time
 *
 * Description:
 *   A time alone, then with words: the clock today; the day and the clock
 *   once it is another day, as the minute that passes finds it, with no
 *   Update; the date for another year.  Beside a chart's window.  Too wide
 *   with its words, the words are cut, never the time nor the page.
 ****************************************************************************/

static void time_look(void)
{
  g_seen[0] = right("13:40" DOT "1/2");
  update_tag("as of", CHARTS_HOUR - 1200);
}

static void time_words(void)
{
  g_seen[1] = right("as of 13:40" DOT "1/2");
  g_now += CHARTS_DAY;
  publish_time();
}

static void time_dated(void)
{
  g_seen[2] = right("as of 22 Sep 13:40" DOT "1/2");
  save("app-tag-dated");
  update_tag("Last downloaded:", CHARTS_HOUR - 1200);
}

static void time_cut(void)
{
  FAR const char *shown = block_header_text(header(), BLOCK_HEADER_PAGE);

  g_seen[3] = strncmp(shown, "Last", 4) == 0 &&
              strstr(shown, "\xe2\x80\xa6 22 Sep 13:40" DOT "1/2") != NULL;
  g_seen[4] = strcmp(title_shown(), "Next 24 h") != 0 &&
              title_shown()[0] == 'N';
  update_tag("", CHARTS_HOUR - 365 * CHARTS_DAY);
}

static void time_year(void)
{
  g_seen[5] = right("22 Sep 2025" DOT "1/2");
}

static void test_tag_time(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, time_look },
    { 400, time_words },
    { 500, time_dated },
    { 600, time_cut },
    { 700, time_year },
    { 800, NULL },
  };

  int i;

  fresh("Next 24 h", PNUT_UI_SHOW_REQUEST_DETAIL_TAG);
  g_show.content.detail.has_chart = true;
  charts_forecast(&g_show.content.detail.chart, 1);
  tag("", CHARTS_HOUR - 1200);
  run(steps, 9);
  for (i = 0; i < 6; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_tag_readout
 *
 * Description:
 *   A Readout's own tag is drawn while the header has none: with none
 *   given, as apps built before the header's tag; not with one; again once
 *   an Update empties it.  An Update of the Readout changes its own.
 ****************************************************************************/

static void readout_own(void)
{
  g_seen[0] = right("PL" DOT "1,5");
  update_tag("Degrees", 0);
}

static void readout_given(void)
{
  static pnut_ui_update_request_t in;

  g_seen[1] = right("Degrees");
  memset(&in, 0, sizeof(in));
  in.screen = SCREEN;
  in.which_change = PNUT_UI_UPDATE_REQUEST_READOUT_TAG;
  strcpy(in.change.readout.tag, "EN" DOT "1.5");
  app_send_update(&g_app, &in);
}

static void readout_kept(void)
{
  g_seen[2] = right("Degrees") && g_app.status == PNUT_STATUS_OK;
  update_tag("", 0);
}

static void readout_back(void)
{
  g_seen[3] = right("EN" DOT "1.5");
  tag("Radians", 0);
  show();
}

static void readout_shown(void)
{
  g_seen[4] = right("Radians");
}

static void test_tag_readout(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, readout_own },
    { 400, readout_given },
    { 500, readout_kept },
    { 600, readout_back },
    { 700, readout_shown },
    { 800, NULL },
  };

  int i;

  fresh("Calculator", PNUT_UI_SHOW_REQUEST_READOUT_TAG);
  strcpy(g_show.content.readout.tag, "PL" DOT "1,5");
  run(steps, 9);
  for (i = 0; i < 5; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_tag_month
 *
 * Description:
 *   Beside a Month's year, which stays as the month changes; a picker over
 *   the whole screen, with its own title, hides it, and gives it back.  On
 *   a sheet it is refused (MALFORMED), as the views are; an empty one is
 *   not.
 ****************************************************************************/

static void month_look(void)
{
  g_seen[0] = right("Work" DOT "2026");
  save("app-tag-month");
  fresh("Go to", PNUT_UI_SHOW_REQUEST_DATE_TAG);
  g_show.screen = SHEET;
  g_show.sheet = true;
  g_show.content.date.has_day = true;
  g_show.content.date.day.year = 2026;
  g_show.content.date.day.month = 9;
  g_show.content.date.day.day = 22;
  tag("Work", 0);
  show();
}

static void month_refused(void)
{
  g_seen[1] = g_app.status == PNUT_STATUS_INVALID &&
              g_app.code == PNUT_UI_ERROR_CODE_MALFORMED &&
              right("Work" DOT "2026");
  tag("", 0);
  g_app.status = -1;
  show();
}

static void month_picker(void)
{
  g_seen[2] = g_app.status == PNUT_STATUS_OK && right("2026") &&
              strcmp(block_header_text(header(), BLOCK_HEADER_TITLE),
                     "Go to") == 0;
  update_tag("Home", 0);
}

static void month_under(void)
{
  g_seen[3] = right("2026");
  key(KEYMAP_F3, true);
}

static void month_back(void)
{
  g_seen[4] = right("Home" DOT "2026");
}

static void test_tag_month(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 350, month_look },
    { 450, month_refused },
    { 550, month_picker },
    { 650, month_under },
    { 750, month_back },
    { 850, NULL },
  };

  int i;

  fresh("Month", PNUT_UI_SHOW_REQUEST_MONTH_TAG);
  g_show.content.month.has_focus = true;
  g_show.content.month.focus.year = 2026;
  g_show.content.month.focus.month = 9;
  g_show.content.month.focus.day = 22;
  tag("Work", 0);
  run(steps, 9);
  for (i = 0; i < 5; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_tag_refused
 *
 * Description:
 *   A time before 1970 or past the year 9999 is refused, MALFORMED, in a
 *   Show and in an Update, the tag there before kept; the first and the
 *   last one allowed are drawn.
 ****************************************************************************/

static int64_t g_bad_at;

static bool refused(void)
{
  return g_app.status == PNUT_STATUS_INVALID &&
         g_app.code == PNUT_UI_ERROR_CODE_MALFORMED &&
         right("Mine");
}

static void refused_show(void)
{
  g_seen[0] = g_app.status == PNUT_STATUS_OK && right("Mine");
  tag("as of", g_bad_at);
  show();
}

static void refused_update(void)
{
  g_seen[1] = refused();
  g_app.status = -1;
  g_app.code = 0;
  update_tag("as of", g_bad_at);
}

static void refused_look(void)
{
  g_seen[2] = refused();
}

static void allowed_look(void)
{
  g_seen[0] = g_app.status == PNUT_STATUS_OK && right("1 Jan 1970");
  update_tag("", CHARTS_LAST - 86400);
}

static void allowed_last(void)
{
  g_seen[1] = g_app.status == PNUT_STATUS_OK && right("31 Dec 9999");
  update_tag("", CHARTS_LAST);
}

static void allowed_end(void)
{
  g_seen[2] = g_app.status == PNUT_STATUS_OK;
}

static void test_tag_refused(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, refused_show },
    { 400, refused_update },
    { 500, refused_look },
    { 600, NULL },
  };

  static const struct step_s allowed[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, allowed_look },
    { 400, allowed_last },
    { 500, allowed_end },
    { 600, NULL },
  };

  static const int64_t bad[] =
  {
    -1, CHARTS_LAST + 1, INT64_MIN, INT64_MAX
  };

  size_t i;
  int j;

  for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
    {
      memset(g_seen, 0, sizeof(g_seen));
      g_bad_at = bad[i];
      fresh("Sample Ridge", PNUT_UI_SHOW_REQUEST_READOUT_TAG);
      tag("Mine", 0);
      run(steps, 7);
      for (j = 0; j < 3; j++)
        {
          assert_true(g_seen[j]);
        }
    }

  memset(g_seen, 0, sizeof(g_seen));
  fresh("Sample Ridge", PNUT_UI_SHOW_REQUEST_READOUT_TAG);
  tag("", 0);
  g_show.tag.has_at = true;
  run(allowed, 7);
  for (j = 0; j < 3; j++)
    {
      assert_true(g_seen[j]);
    }
}

static int setup(void **state)
{
  fake_setup(state);
  memset(g_seen, 0, sizeof(g_seen));
  g_now = FAKE_NOW;
  write_manifest(FAKE_NOTES, "weather", 6, g_templates);
  return 0;
}

static int teardown(void **state)
{
  g_now = FAKE_NOW;
  return fake_teardown(state);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_tag_list, setup, teardown),
    cmocka_unit_test_setup_teardown(test_tag_time, setup, teardown),
    cmocka_unit_test_setup_teardown(test_tag_readout, setup, teardown),
    cmocka_unit_test_setup_teardown(test_tag_month, setup, teardown),
    cmocka_unit_test_setup_teardown(test_tag_refused, setup, teardown),
  };

  return cmocka_run_group_tests_name("ui_tag", tests, NULL, NULL);
}
