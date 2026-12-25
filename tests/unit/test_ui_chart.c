/****************************************************************************
 * pnut-os/tests/unit/test_ui_chart.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A Detail's headline and its chart (UiHeadline, UiChart, catalogue level
 * 6), shown by fake apps, a forecast's, a music player's, a battery's and
 * others': the headline's values each as the system UI writes them, in the
 * largest font with room, no focus taken, a time dated a day later; the
 * chart's scales, days, times, notes and dot at now, with negative values,
 * one point, all alike, and its times and days as summer time starts and
 * ends, in the owner's clock and in another place's; A and D (Find held
 * too) and taps on its halves moving its window, each move in one partial
 * refresh, never a full one, and told (value changed); the ends; a key held
 * one move; the owner's window kept through the app's Updates.  A headline
 * replaced by an Update: drawn as a Show draws it, only what changed, all
 * else on the screen kept.  The invalid refused, and what a newer app may
 * send skipped.  The pictures go to SCREENS_DIR.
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

#include "apptpl.h"
#include "blocks.h"
#include "chart.h"
#include "keymap.h"
#include "text.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SCREEN    7               /* The Detail's screen id */
#define CHART_ID  40
#define ITEM_ID   3
#define SHEET     8               /* A Confirm's, over it */

/* The start of 48 hours the last of which is the year 9999's last second */

#define LAST_START  (CHARTS_LAST - 47 * 3600)

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_templates[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_DETAIL,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM
};

static pnut_ui_show_request_t g_show;
static pnut_ui_update_request_t g_update;
static FAR const char *g_icon;    /* The app's, in its manifest */
static FAR const char *g_picture;
static bool g_seen[16];
static int g_from;
static int g_at;                  /* g_updates, g_fulls at a step */
static int g_fulls_at;
static int g_moves;
static lv_area_t g_head;          /* The headline's block, on screen */
static uint8_t g_was[FAKE_STRIDE * FAKE_HEIGHT];
static struct chart_s g_chart;    /* The chart as picture() saw it */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR struct tpl_detail_s *detail(void)
{
  return &((FAR struct app_scr_s *)ui_top(&g_ui)->state)->t.detail;
}

static FAR struct chart_s *chart(void)
{
  return &detail()->chart;
}

static FAR const char *page(void)
{
  return block_header_text(ui_top(&g_ui)->header, BLOCK_HEADER_PAGE);
}

/* The label that shows a text, or NULL */

static FAR lv_obj_t *label_in(FAR lv_obj_t *obj, FAR const char *text)
{
  FAR lv_obj_t *found;
  uint32_t i;

  if (obj == NULL || lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN))
    {
      return NULL;
    }

  if (lv_obj_check_type(obj, &lv_label_class) &&
      strcmp(lv_label_get_text(obj), text) == 0)
    {
      return obj;
    }

  for (i = 0; i < lv_obj_get_child_count(obj); i++)
    {
      found = label_in(lv_obj_get_child(obj, i), text);
      if (found != NULL)
        {
          return found;
        }
    }

  return NULL;
}

static bool shows(FAR const char *text)
{
  return label_in(ui_top(&g_ui)->root, text) != NULL;
}

/* Whether a text is shown in a font */

static bool shows_in(FAR const char *text, FAR const lv_font_t *font)
{
  FAR lv_obj_t *label = label_in(ui_top(&g_ui)->root, text);

  return label != NULL && lv_obj_get_style_text_font(label, 0) == font;
}

static void connect_app(void)
{
  app_connect(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, NULL, 64);
}

static void show(void)
{
  app_send_show(&g_app, &g_show);
}

/* The app's Update of the chart, drawn at once */

static void update_chart(void)
{
  g_update.screen = SCREEN;
  g_update.which_change = PNUT_UI_UPDATE_REQUEST_CHART_TAG;
  g_update.now = true;
  app_send_update(&g_app, &g_update);
}

/* The app's Update of the headline: one with now on is drawn at once */

static void update_headline(FAR const pnut_ui_headline_t *h, bool now)
{
  memset(&g_update, 0, sizeof(g_update));
  g_update.screen = SCREEN;
  g_update.which_change = PNUT_UI_UPDATE_REQUEST_HEADLINE_TAG;
  g_update.change.headline = *h;
  g_update.now = now;
  app_send_update(&g_app, &g_update);
}

static void mark(void)
{
  g_from = g_app.nevents;
  g_at = g_updates;
  g_fulls_at = g_fulls;
}

/* One partial refresh since mark(), no full one */

static bool one_partial(void)
{
  return g_updates == g_at + 1 && g_fulls == g_fulls_at;
}

/* The VALUE_CHANGED events since mark(): how many, the last one's window
 * (-1: none)
 */

static int moved(FAR int64_t *window)
{
  FAR const pnut_ui_input_t *in;
  int n = app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_VALUE_CHANGED,
                     &in);

  *window = -1;
  if (in != NULL)
    {
      assert_int_equal(in->screen, SCREEN);
      assert_int_equal(in->row, CHART_ID);
      assert_int_equal(in->which_value, PNUT_UI_INPUT_NUMBER_TAG);
      *window = in->value.number;
    }

  return n;
}

/* A point on the plot, a quarter in from its left (left) or its right */

static void tap_plot(bool left)
{
  lv_area_t a;

  lv_obj_get_coords(chart()->plot, &a);
  tap(left ? a.x1 + lv_area_get_width(&a) / 4 :
             a.x2 - lv_area_get_width(&a) / 4, (a.y1 + a.y2) / 2);
}

/* Find held and a letter */

static void steer(uint32_t letter)
{
  input_key(&g_input, KEYMAP_FIND, true, true);
  key(letter, false);
  input_key(&g_input, KEYMAP_FIND, true, false);
}

static void next(void)
{
  key('d', false);
}

static void down(void)
{
  key('s', false);
}

static void picture(void)
{
  g_chart = *chart();
  save(g_picture);
}

/* A Detail with nothing in it yet, of an app with this icon */

static FAR pnut_ui_detail_t *fresh(FAR const char *icon,
                                   FAR const char *title)
{
  g_icon = icon;
  memset(&g_show, 0, sizeof(g_show));
  g_show.screen = SCREEN;
  strcpy(g_show.title, title);
  g_show.which_content = PNUT_UI_SHOW_REQUEST_DETAIL_TAG;
  return &g_show.content.detail;
}

/* The forecast's Next 24 h: two windows, three notes for the first, one
 * for the second
 */

static FAR pnut_ui_detail_t *forecast(void)
{
  FAR pnut_ui_detail_t *d = fresh("weather", "Next 24 h");

  strcpy(g_show.middle, "Days");
  g_show.options_count = 1;
  g_show.options[0].id = 5;
  strcpy(g_show.options[0].label, "Update");
  strcpy(g_show.options[0].letter, "U");
  d->has_chart = true;
  charts_forecast(&d->chart, CHART_ID);
  charts_note(&d->chart, 0, 1, "Rain", "16:00\xe2\x80\x93" "22:00 \xc2\xb7 "
                                       "4 mm, most at 19:00");
  charts_note(&d->chart, 0, 1, "Wind", "W 5 m/s \xc2\xb7 gusts 12 m/s at "
                                       "19:00");
  charts_note(&d->chart, 0, 1, "Sun", "Sets 18:32 \xc2\xb7 rises 06:29");
  charts_note(&d->chart, 1, 2, "Rain", "05:00\xe2\x80\x93" "08:00 \xc2\xb7 "
                                       "1 mm, as snow");
  return d;
}

/* The forecast's Now, for a made-up place */

static FAR pnut_ui_detail_t *now(void)
{
  FAR pnut_ui_detail_t *d = fresh("weather", "Sample Ridge");

  d->has_headline = true;
  charts_headline(&d->headline, "wx-cloudy", "Rain from 16:00",
                  "Feels 1\xc2\xb0 \xc2\xb7 wind 5 m/s W", "Example data",
                  "");
  d->headline.which_value = PNUT_UI_HEADLINE_TEXT_TAG;
  strcpy(d->headline.value.text, "4\xc2\xb0");
  d->items_count = 3;
  charts_text(&d->items[0], 1, "Tonight", "0\xc2\xb0 \xc2\xb7 Rain 4 mm, "
              "stops 22:00", "chevron-right");
  charts_text(&d->items[1], 2, "Tomorrow, Wed 23", "6\xc2\xb0 0\xc2\xb0 "
              "\xc2\xb7 Showers, gusts 14 m/s", "chevron-right");
  charts_text(&d->items[2], 3, "Next days", "Thu 24 \xe2\x80\x93 Thu 1 "
              "\xc2\xb7 snow on Sun", "chevron-right");
  return d;
}

/* The battery's screen: a headline, a chart and two items */

static FAR pnut_ui_detail_t *battery(void)
{
  FAR pnut_ui_detail_t *d = fresh("settings", "Battery");

  d->has_headline = true;
  charts_headline(&d->headline, "", "About 1 day left",
                  "Full at 08:00 this morning", "Screen 41 %, network 22 %",
                  "");
  d->headline.which_value = PNUT_UI_HEADLINE_NUMBER_TAG;
  d->headline.value.number.value = 72;
  strcpy(d->headline.value.number.unit, " %");
  d->has_chart = true;
  charts_battery(&d->chart, CHART_ID);
  d->items_count = 2;
  charts_text(&d->items[0], ITEM_ID, "Uses most", "Example Maps",
              "chevron-right");
  charts_text(&d->items[1], ITEM_ID + 1, "Charged", "214 times", "");
  return d;
}

/* The Show in g_show, then its picture */

static void run_show(FAR const char *name)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 350, picture },
    { 450, NULL },
  };

  write_manifest(FAKE_NOTES, g_icon, 3, g_templates);
  g_picture = name;
  run(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/* Steps after a Show at 200 ms, from 1000 on */

static void run_steps(FAR const struct step_s *steps, int nsteps)
{
  write_manifest(FAKE_NOTES, g_icon, 3, g_templates);
  run(steps, nsteps);
}

/****************************************************************************
 * Name: test_headline_shown
 *
 * Description:
 *   The forecast's headline: its icon, its value in the Numerals M, the
 *   bold line, the lines, over the items, the first of which has the
 *   focus; nothing about it told to the app.
 ****************************************************************************/

static void headline_look(void)
{
  FAR lv_obj_t *head = lv_obj_get_child(detail()->list.box, 0);

  g_seen[0] = shows_in("4\xc2\xb0", &g_ui_num_m) &&
              shows_in("Rain from 16:00", &g_ui_text_bold) &&
              shows_in("Example data", &g_ui_text) &&
              block_id(head) == 0 &&
              lv_obj_get_height(head) == BLOCK_HEADLINE_H &&
              lv_obj_get_style_text_font(lv_obj_get_child(head, 1), 0) ==
              &g_ui_icons_44;
  g_seen[1] = ui_top(&g_ui)->focus == 1 && g_app.nevents == 1;
  save("app-headline");
  lv_obj_get_coords(head, &g_head);
  tap(120, (g_head.y1 + g_head.y2) / 2);
}

static void headline_tapped(void)
{
  g_seen[2] = ui_top(&g_ui)->focus == 1 && g_app.nevents == 1;
}

static void test_headline_shown(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 350, headline_look },
    { 900, headline_tapped },
    { 1000, NULL },
  };

  now();
  g_show.has_tag = true;
  strcpy(g_show.tag.text, "as of");
  g_show.tag.has_at = true;
  g_show.tag.at = CHARTS_HOUR - 1200;
  g_show.has_views = true;
  g_show.views.view = 1;
  g_show.views.views_count = 1;
  g_show.views.views[0].id = 1;
  strcpy(g_show.views.views[0].label, "Sample Ridge");
  run_steps(steps, 6);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
}

/****************************************************************************
 * Name: test_headline_values
 *
 * Description:
 *   Another app's headline, a music player's: a duration, "3:42".  A
 *   number with its unit, a minus and a decimal; a time today, as a row's;
 *   each in the largest font that draws all of it and has room: the
 *   Numerals M (digits, a colon, a minus, a degree), big (a percent sign,
 *   letters), large's bold, the text's bold, cut in that one.  Without an
 *   icon, the texts from the left.
 ****************************************************************************/

static FAR const char *g_value;
static FAR const lv_font_t *g_font;

static void values_look(void)
{
  FAR lv_obj_t *label = label_in(ui_top(&g_ui)->root, g_value);

  g_seen[0] = label != NULL &&
              lv_obj_get_style_text_font(label, 0) == g_font;
  g_seen[1] = label != NULL && lv_obj_get_x(label) == 8;
}

static void values_check(FAR const char *value, FAR const lv_font_t *font)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, values_look },
    { 400, NULL },
  };

  g_value = value;
  g_font = font;
  g_seen[0] = false;
  run_steps(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_true(g_seen[0]);
}

static void test_headline_values(void **state)
{
  FAR pnut_ui_detail_t *d = fresh("music", "Now playing");
  FAR pnut_ui_headline_t *h = &d->headline;

  d->has_headline = true;
  charts_headline(h, "music", "Paper Boats", "The Example Band",
                  "Harbour Songs", "3 of 9");
  h->which_value = PNUT_UI_HEADLINE_DURATION_TAG;
  h->value.duration = 222;
  d->items_count = 2;
  d->items[0].id = 1;
  strcpy(d->items[0].label, "Volume");
  d->items[0].which_value = PNUT_UI_ITEM_LEVEL_TAG;
  d->items[0].value.level.value = 6;
  d->items[0].value.level.max = 10;
  charts_text(&d->items[1], 2, "Next", "Tin Lighthouse", "");
  strcpy(g_show.middle, "Pause");
  run_show("app-headline-music");
  values_check("3:42", &g_ui_num_m);
  assert_false(g_seen[1]);                /* Beside the icon */

  h->value.duration = 3 * 3600 + 5;
  values_check("3:00:05", &g_ui_num_m);

  h->icon[0] = '\0';
  memset(&h->value, 0, sizeof(h->value));
  h->which_value = PNUT_UI_HEADLINE_NUMBER_TAG;
  h->value.number.value = -45;
  h->value.number.decimals = 1;
  strcpy(h->value.number.unit, "\xc2\xb0");
  values_check("\xe2\x88\x92" "4.5\xc2\xb0", &g_ui_num_m);
  assert_true(g_seen[1]);                 /* No icon: from the left */

  strcpy(h->value.number.unit, " hPa");
  h->value.number.value = 10132;
  values_check("1013.2 hPa", &g_ui_big);

  memset(&h->value, 0, sizeof(h->value));
  h->which_value = PNUT_UI_HEADLINE_AT_TAG;
  h->value.at = CHARTS_HOUR - 1200;
  values_check("13:40", &g_ui_num_m);

  memset(&h->value, 0, sizeof(h->value));
  h->which_value = PNUT_UI_HEADLINE_TEXT_TAG;
  strcpy(h->value.text, "Nothing until tomorrow, 7");
  values_check("Nothing until tomorrow, 7", &g_ui_large_bold);
  strcpy(h->icon, "music");
  values_check("Nothing until tomorrow, 7", &g_ui_text_bold);
}

/****************************************************************************
 * Name: test_headline_time
 *
 * Description:
 *   A headline's time a day later, as the minute that passes finds it,
 *   with no Update: its day, in the font that draws it; nothing drawn by a
 *   minute that changes nothing.
 ****************************************************************************/

static void time_same(void)
{
  lv_obj_get_coords(lv_obj_get_child(detail()->list.box, 0), &g_head);
  g_seen[0] = shows_in("13:40", &g_ui_num_m);
  updates_mark();
  g_now += 60;
  publish_time();
}

static void time_later(void)
{
  g_seen[1] = shows_in("13:40", &g_ui_num_m) && g_upd_bottom >= 0 &&
              g_upd_bottom < g_head.y1;   /* The header's clock alone */
  g_now += CHARTS_DAY;
  publish_time();
}

static void time_day(void)
{
  g_seen[2] = shows_in("22 Sep", &g_ui_big) && !shows("13:40") &&
              g_upd_bottom >= g_head.y1;
}

static void test_headline_time(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 1000, time_same },
    { 1600, time_later },
    { 2200, time_day },
    { 2300, NULL },
  };

  FAR pnut_ui_detail_t *d = fresh("weather", "Sample Ridge");

  d->has_headline = true;
  charts_headline(&d->headline, "wx-rain", "Rain from then", "", "", "");
  d->headline.which_value = PNUT_UI_HEADLINE_AT_TAG;
  d->headline.value.at = CHARTS_HOUR - 1200;
  run_steps(steps, 7);
  g_now = FAKE_NOW;
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
}

/****************************************************************************
 * Name: test_headline_cut
 *
 * Description:
 *   A bold line, a line and a value too long are cut after a letter, an
 *   ellipsis right after it, no space between.
 ****************************************************************************/

static void cut_look(void)
{
  g_seen[0] = shows("Rain from the early noon\xe2\x80\xa6") &&
              shows("Feels colder than it is, as the\xe2\x80\xa6") &&
              shows("Nothing until the day on\xe2\x80\xa6");
}

static void test_headline_cut(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, cut_look },
    { 400, NULL },
  };

  FAR pnut_ui_detail_t *d = fresh("weather", "Sample Ridge");

  d->has_headline = true;
  charts_headline(&d->headline, "wx-rain",
                  "Rain from the early noon Wednesday",
                  "Feels colder than it is, as the wind blows", "", "");
  d->headline.which_value = PNUT_UI_HEADLINE_TEXT_TAG;
  strcpy(d->headline.value.text, "Nothing until the day on Wed 23");
  run_steps(steps, 5);
  assert_true(g_seen[0]);
}

/****************************************************************************
 * Name: test_headline_escaped
 *
 * Description:
 *   Three lines of 64 bytes that are each drawn as four characters
 *   ("\x01"), the longest an app can send: written in the texts' own room,
 *   nothing of the system UI's after it touched.
 ****************************************************************************/

#define TEXTS_END  (offsetof(struct ui_s, text_long) + UI_TEXT_LONG)

static uint8_t g_past[4];        /* What follows the texts */

static void escaped_show(void)
{
  memcpy(g_past, (FAR uint8_t *)&g_ui + TEXTS_END, sizeof(g_past));
  show();
}

static void escaped_look(void)
{
  g_seen[0] = g_app.status == PNUT_STATUS_OK && shows("Escaped") &&
              memcmp(g_past, (FAR uint8_t *)&g_ui + TEXTS_END,
                     sizeof(g_past)) == 0;
}

static void test_headline_escaped(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, escaped_show },
    { 300, escaped_look },
    { 400, NULL },
  };

  FAR pnut_ui_detail_t *d = fresh("weather", "Sample Ridge");
  char line[65];

  memset(line, '\x01', sizeof(line) - 1);
  line[sizeof(line) - 1] = '\0';
  d->has_headline = true;
  charts_headline(&d->headline, "wx-rain", "Escaped", line, line, line);
  run_steps(steps, 5);
  assert_true(g_seen[0]);
}

/****************************************************************************
 * Name: test_headline_scrolls
 *
 * Description:
 *   A headline over more items than fit: S to the last scrolls it away; W
 *   back to the first item brings it back whole.
 ****************************************************************************/

static void scrolls_down(void)
{
  int i;

  g_seen[0] = lv_obj_get_scroll_y(detail()->list.box) == 0;
  for (i = 0; i < 5; i++)
    {
      down();
    }

  g_seen[1] = ui_top(&g_ui)->focus == 6 &&
              lv_obj_get_scroll_y(detail()->list.box) > 90;
  for (i = 0; i < 5; i++)
    {
      key('w', false);
    }
}

static void scrolls_up(void)
{
  g_seen[2] = ui_top(&g_ui)->focus == 1 &&
              lv_obj_get_scroll_y(detail()->list.box) == 0;
}

static void test_headline_scrolls(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, scrolls_down },
    { 400, scrolls_up },
    { 500, NULL },
  };

  FAR pnut_ui_detail_t *d = now();
  int i;

  d->items_count = 6;
  for (i = 3; i < 6; i++)
    {
      charts_text(&d->items[i], i + 1, "More", "An item", "");
    }

  run_steps(steps, 6);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
}

/****************************************************************************
 * Name: test_headline_update
 *
 * Description:
 *   The app's Update of the headline: one line grows to three, under the
 *   same icon, value and bold line.  Its block and the items under it stay
 *   where they are, the focus too; the two new lines are all that goes to
 *   the screen, in one partial refresh.  The same Update again draws
 *   nothing.
 ****************************************************************************/

static lv_area_t g_item;          /* The first item, on screen */
static int g_areas;

static void item_area(FAR lv_area_t *a)
{
  lv_obj_get_coords(lv_obj_get_child(detail()->list.box, 1), a);
}

/* Something is to be drawn again, whether the screen then differs or not */

static void area_counted(lv_event_t *e)
{
  g_areas++;
}

static void grows_send(void)
{
  pnut_ui_headline_t h = g_show.content.detail.headline;

  lv_obj_get_coords(detail()->head, &g_head);
  item_area(&g_item);
  g_seen[0] = shows("Feels 1\xc2\xb0 \xc2\xb7 wind 5 m/s W") &&
              !shows("Example data");
  h.lines_count = 3;
  strcpy(h.lines[1], "Example data");
  strcpy(h.lines[2], "Snow above 1200 m");
  mark();
  updates_mark();
  update_headline(&h, true);
}

static void grows_seen(void)
{
  int32_t line = lv_font_get_line_height(&g_ui_text);
  int32_t second = g_head.y1 + 34 + 2 * line;   /* The value's, the bold's */
  lv_area_t head;
  lv_area_t item;

  lv_obj_get_coords(detail()->head, &head);
  item_area(&item);
  g_seen[1] = g_app.status == PNUT_STATUS_OK && one_partial() &&
              shows("Feels 1\xc2\xb0 \xc2\xb7 wind 5 m/s W") &&
              shows("Example data") && shows("Snow above 1200 m");
  g_seen[2] = memcmp(&head, &g_head, sizeof(head)) == 0 &&
              memcmp(&item, &g_item, sizeof(item)) == 0 &&
              ui_top(&g_ui)->focus == 3 && g_app.nevents == g_from;
  g_seen[3] = g_upd_top >= second && g_upd_bottom < second + 2 * line;
  mark();
  g_areas = 0;
  lv_display_add_event_cb(g_ui.display.disp, area_counted,
                          LV_EVENT_INVALIDATE_AREA, NULL);
  app_send_update(&g_app, &g_update);
}

static void grows_same(void)
{
  g_seen[4] = g_app.status == PNUT_STATUS_OK && g_app.replies == 3 &&
              g_updates == g_at && g_areas == 0;
}

static void test_headline_update(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 1000, grows_send },
    { 1600, grows_seen },
    { 2200, grows_same },
    { 2300, NULL },
  };

  int i;

  now()->headline.lines_count = 1;
  g_show.focus = 3;                       /* The last item */
  run_steps(steps, 7);
  for (i = 0; i < 5; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_headline_redrawn
 *
 * Description:
 *   A headline after an Update is drawn, pixel for pixel, as a Show of it
 *   draws it: its icon gone, and come back, which moves its texts; the same
 *   value where the room, and so the font, is another; each kind of value
 *   after another; its longest lines, cut; all of it empty, and full again.
 ****************************************************************************/

#define TURNS  9

static int g_turn;

static FAR pnut_ui_headline_t *turn(int i)
{
  static pnut_ui_headline_t h;

  charts_headline(&h, "wx-rain", "Rain from 16:00", "Feels colder", "", "");
  h.which_value = PNUT_UI_HEADLINE_TEXT_TAG;
  strcpy(h.value.text, "4\xc2\xb0");
  switch (i)
    {
      case 1:
        h.icon[0] = '\0';
        break;

      case 2:
        h.icon[0] = '\0';
        strcpy(h.value.text, "Nothing until tomorrow, 7");
        break;

      case 3:
        strcpy(h.icon, "wx-snow");
        strcpy(h.value.text, "Nothing until tomorrow, 7");
        break;

      case 4:
        memset(&h.value, 0, sizeof(h.value));
        h.which_value = PNUT_UI_HEADLINE_AT_TAG;
        h.value.at = CHARTS_HOUR - 1200;
        h.lines_count = 0;
        break;

      case 5:
        memset(&h.value, 0, sizeof(h.value));
        h.which_value = PNUT_UI_HEADLINE_DURATION_TAG;
        h.value.duration = 3725;
        strcpy(h.lines[2], "The third line alone");
        break;

      case 6:
        memset(&h.value, 0, sizeof(h.value));
        h.which_value = PNUT_UI_HEADLINE_NUMBER_TAG;
        h.value.number.value = -45;
        h.value.number.decimals = 1;
        strcpy(h.value.number.unit, " mm");
        strcpy(h.bold, "Rain from the early noon Wednesday");
        strcpy(h.lines[0], "Feels colder than it is, as the wind blows");
        break;

      case 7:
        memset(&h, 0, sizeof(h));
        break;

      default:
        break;
    }

  return &h;
}

static void redrawn_from(void)
{
  g_show.content.detail.headline = *turn(g_turn);
  show();
}

static void redrawn_update(void)
{
  g_seen[0] = g_seen[0] && g_app.status == PNUT_STATUS_OK;
  update_headline(turn(g_turn + 1), true);
}

static void redrawn_show(void)
{
  g_seen[0] = g_seen[0] && g_app.status == PNUT_STATUS_OK;
  display_draw_now(&g_ui.display);
  memcpy(g_was, g_frame, sizeof(g_was));
  g_show.content.detail.headline = *turn(g_turn + 1);
  show();
}

static void redrawn_same(void)
{
  display_draw_now(&g_ui.display);
  if (memcmp(g_was, g_frame, sizeof(g_was)) != 0)
    {
      printf("turn %d: an Update is not drawn as a Show\n", g_turn);
      g_seen[0] = false;
    }

  g_turn++;
}

static void test_headline_redrawn(void **state)
{
  static struct step_s steps[2 + 4 * (TURNS - 1) + 1];
  int n = 0;
  int i;

  steps[n].at    = 20;
  steps[n++].run = connect_app;
  steps[n].at    = 60;
  steps[n++].run = open_app;
  for (i = 0; i < 4 * (TURNS - 1); i++)
    {
      steps[n].at    = 200 + 60 * i;
      steps[n++].run = i % 4 == 0 ? redrawn_from :
                       i % 4 == 1 ? redrawn_update :
                       i % 4 == 2 ? redrawn_show : redrawn_same;
    }

  steps[n].at    = 200 + 60 * i;
  steps[n++].run = NULL;

  now();
  g_turn = 0;
  g_seen[0] = true;
  run_steps(steps, n);
  assert_true(g_seen[0]);
  assert_int_equal(g_turn, TURNS - 1);
}

/****************************************************************************
 * Name: test_headline_kept
 *
 * Description:
 *   All else on the screen stays through an Update of the headline: the
 *   window the owner moved the chart to, the focus on the last item and
 *   the column scrolled down to it, where the headline, out of view, sends
 *   nothing to the screen; the options, and the views' menu, open over it,
 *   their focus too, and drawn over the new headline as over any; a sheet.
 *   Each gone, the new headline is there.
 ****************************************************************************/

static int32_t g_scrolled;

static FAR struct app_scr_s *app_scr(void)
{
  return ui_top(&g_ui)->state;
}

static void kept_bold(FAR const char *bold)
{
  pnut_ui_headline_t h = g_show.content.detail.headline;

  strcpy(h.bold, bold);
  mark();
  update_headline(&h, true);
}

static void kept_down(void)
{
  int i;

  next();
  for (i = 0; i < 3; i++)
    {
      down();
    }
}

static void kept_scrolled(void)
{
  g_scrolled = lv_obj_get_scroll_y(detail()->list.box);
  g_seen[0] = ui_top(&g_ui)->focus == 3 && chart()->window == 1 &&
              g_scrolled >= BLOCK_HEADLINE_H;
  kept_bold("Out of view");
}

static void kept_last(void)
{
  g_seen[1] = g_app.status == PNUT_STATUS_OK && shows("Out of view") &&
              g_updates == g_at && ui_top(&g_ui)->focus == 3 &&
              lv_obj_get_scroll_y(detail()->list.box) == g_scrolled &&
              chart()->window == 1 && strcmp(page(), "2/2") == 0;
  key('w', false);
  key('w', false);
  key('w', false);
}

static void kept_top(void)
{
  g_seen[2] = ui_top(&g_ui)->focus == TPL_DETAIL_CHART + 1 &&
              lv_obj_get_scroll_y(detail()->list.box) == 0;
  kept_bold("Under the options");
}

/* The options, or the views' menu, open with its second row focused; the
 * frame is taken, then the headline goes, and comes back as it was: were
 * it drawn over them, the frame would be another
 */

static void kept_options(void)
{
  g_seen[3] = one_partial() && chart()->window == 1 &&
              strcmp(page(), "2/2") == 0;
  key(KEYMAP_F1, true);
  down();
}

static void kept_close(void)
{
  key(KEYMAP_F3, true);
}

static void kept_menu(void)
{
  g_seen[10] = g_ui.options.box == NULL;
  tap(60, 3 + 13 + 13);                   /* The title */
  down();
}

static void kept_other(void)
{
  display_draw_now(&g_ui.display);
  memcpy(g_was, g_frame, sizeof(g_was));
  kept_bold("Another");
}

static void kept_back(void)
{
  g_seen[4] = g_app.status == PNUT_STATUS_OK && shows("Another") &&
              (g_ui.options.box != NULL ? g_ui.options.focus == 1 :
               app_scr()->menu.box != NULL && app_scr()->menu.focus == 1);
  g_seen[g_ui.options.box != NULL ? 5 : 6] = g_seen[4];
  kept_bold("Under the options");
}

static void kept_same(void)
{
  display_draw_now(&g_ui.display);
  g_seen[7] = memcmp(g_was, g_frame, sizeof(g_was)) == 0;
  g_seen[g_ui.options.box != NULL ? 8 : 9] = g_seen[7];
}

static void kept_sheet(void)
{
  static pnut_ui_show_request_t sheet;

  g_seen[10] = g_seen[10] && app_scr()->menu.box == NULL;
  memset(&sheet, 0, sizeof(sheet));
  sheet.screen = SHEET;
  sheet.sheet = true;
  sheet.which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  strcpy(sheet.content.confirm.question, "Update now?");
  strcpy(sheet.content.confirm.confirm, "Update");
  app_send_show(&g_app, &sheet);
}

static void kept_under(void)
{
  g_seen[11] = app_scr()->sheet.screen == SHEET;
  kept_bold("Under the sheet");
}

static void kept_cancel(void)
{
  g_seen[12] = g_app.status == PNUT_STATUS_OK && shows("Update now?") &&
               app_scr()->sheet.screen == SHEET &&
               shows("Under the sheet");
  key(KEYMAP_F3, true);
}

static void kept_end(void)
{
  g_seen[13] = app_scr()->sheet.screen == 0 && !shows("Update now?") &&
               shows("Under the sheet") && chart()->window == 1 &&
               ui_top(&g_ui)->focus == TPL_DETAIL_CHART + 1;
}

static void test_headline_kept(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 1000, kept_down },
    { 1700, kept_scrolled },
    { 2300, kept_last },
    { 3000, kept_top },
    { 3600, kept_options },
    { 3700, kept_other },
    { 3800, kept_back },
    { 3900, kept_same },
    { 4000, kept_close },
    { 4100, kept_menu },
    { 4200, kept_other },
    { 4300, kept_back },
    { 4400, kept_same },
    { 4500, kept_close },
    { 4600, kept_sheet },
    { 4700, kept_under },
    { 4800, kept_cancel },
    { 4900, kept_end },
    { 5000, NULL },
  };

  FAR pnut_ui_detail_t *d = forecast();
  int i;

  d->has_headline = true;
  charts_headline(&d->headline, "wx-rain", "Rain from 16:00", "Feels colder",
                  "Example data", "");
  d->items_count = 3;
  for (i = 0; i < 3; i++)
    {
      charts_text(&d->items[i], i + 1, "More", "An item", "");
    }

  g_show.options_count = 2;
  g_show.options[1].id = 6;
  strcpy(g_show.options[1].label, "Places");
  g_show.has_views = true;
  g_show.views.view = 1;
  g_show.views.views_count = 2;
  g_show.views.views[0].id = 1;
  strcpy(g_show.views.views[0].label, "Hours");
  g_show.views.views[1].id = 2;
  strcpy(g_show.views.views[1].label, "Days");
  run_steps(steps, 22);
  for (i = 0; i < 14; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_headline_answers
 *
 * Description:
 *   An Update of the headline is drawn when the others are.  Nobody's key
 *   having caused it, it is gathered: for 1 s.  In a key's window it is
 *   drawn with the key's redraw, one refresh for both: an option chosen,
 *   whose answer it is; the chart's window moved, nine times, never a full
 *   refresh, though one is long due.
 ****************************************************************************/

static void answers_bold(FAR const char *bold)
{
  pnut_ui_headline_t h = g_show.content.detail.headline;

  strcpy(h.bold, bold);
  update_headline(&h, false);
}

static void answers_idle(void)
{
  mark();
  answers_bold("Gathered");
}

static void answers_waits(void)
{
  g_seen[0] = shows("Gathered") && g_updates == g_at;
}

static void answers_drawn(void)
{
  g_seen[1] = one_partial();
  key(KEYMAP_F1, true);
}

static void answers_option(void)
{
  mark();
  key('u', false);
}

static void answers_answer(void)
{
  FAR const pnut_ui_input_t *in;

  g_seen[2] = app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN,
                         &in) == 1;
  answers_bold("Updated");
}

static void answers_once(void)
{
  g_seen[3] = one_partial() && shows("Updated") &&
              g_ui.options.box == NULL;
}

static void answers_move(void)
{
  if (g_moves++ == 0)
    {
      mark();
    }

  key(chart()->window == 0 ? 'd' : 'a', false);
  answers_bold(g_moves % 2 == 0 ? "Even" : "Odd");
}

static void answers_moved(void)
{
  g_seen[4] = g_updates == g_at + 9 && g_fulls == g_fulls_at &&
              shows("Odd");
}

static void test_headline_answers(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 3000, answers_idle },
    { 3700, answers_waits },
    { 4300, answers_drawn },
    { 5000, answers_option },
    { 5050, answers_answer },
    { 6800, answers_once },
    { 7000, answers_move },
    { 7600, answers_move },
    { 8200, answers_move },
    { 8800, answers_move },
    { 9400, answers_move },
    { 10000, answers_move },
    { 10600, answers_move },
    { 11200, answers_move },
    { 11800, answers_move },
    { 12400, answers_moved },
    { 12500, NULL },
  };

  FAR pnut_ui_detail_t *d = forecast();
  int i;

  assert_true(REDRAW_FULL_AFTER < 9);
  d->has_headline = true;
  charts_headline(&d->headline, "wx-rain", "Rain from 16:00", "Feels colder",
                  "Example data", "");
  run_steps(steps, 20);
  for (i = 0; i < 5; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_headline_retimed
 *
 * Description:
 *   A time given by an Update ages as a Show's; one an Update replaced by
 *   words is written no more.
 ****************************************************************************/

static void retimed_time(void)
{
  pnut_ui_headline_t h = g_show.content.detail.headline;

  memset(&h.value, 0, sizeof(h.value));
  h.which_value = PNUT_UI_HEADLINE_AT_TAG;
  h.value.at = CHARTS_HOUR - 1200;
  update_headline(&h, true);
}

static void retimed_later(void)
{
  g_seen[0] = shows_in("13:40", &g_ui_num_m);
  g_now += CHARTS_DAY;
  publish_time();
}

static void retimed_words(void)
{
  g_seen[1] = shows_in("22 Sep", &g_ui_big);
  update_headline(&g_show.content.detail.headline, true);
}

static void retimed_after(void)
{
  g_seen[2] = shows_in("4\xc2\xb0", &g_ui_num_m) && !shows("22 Sep");
  g_now += CHARTS_DAY;
  publish_time();
}

static void retimed_kept(void)
{
  g_seen[3] = shows_in("4\xc2\xb0", &g_ui_num_m) && !shows("22 Sep");
}

static void test_headline_retimed(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, retimed_time },
    { 400, retimed_later },
    { 500, retimed_words },
    { 600, retimed_after },
    { 700, retimed_kept },
    { 800, NULL },
  };

  int i;

  now();
  run_steps(steps, 9);
  g_now = FAKE_NOW;
  for (i = 0; i < 4; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_headline_refused
 *
 * Description:
 *   An Update of the headline is refused, invalid with MALFORMED: on a
 *   Detail shown without one, which stays so, also right after one that
 *   had it; on another template; with five decimals, or a time no date is
 *   written for, the headline shown before kept, whole.  One for a screen
 *   no longer on top is dropped.
 ****************************************************************************/

static int g_no;                  /* Which of them */
static FAR const char *g_kept;

/* A new Show of the same Detail, its headline gone */

static void no_again(void)
{
  if (g_no == 5)
    {
      g_show.content.detail.has_headline = false;
      show();
    }
}

static void no_send(void)
{
  pnut_ui_headline_t h;

  g_seen[0] = g_app.status == PNUT_STATUS_OK && shows(g_kept);
  charts_headline(&h, "music", "Refused", "Refused", "", "");
  if (g_no == 2)
    {
      h.which_value = PNUT_UI_HEADLINE_NUMBER_TAG;
      h.value.number.decimals = 5;
    }
  else if (g_no == 3 || g_no == 4)
    {
      h.which_value = PNUT_UI_HEADLINE_AT_TAG;
      h.value.at = g_no == 3 ? -1 : CHARTS_LAST + 1;
    }

  mark();
  update_headline(&h, true);
}

static void no_look(void)
{
  g_seen[1] = g_app.status == PNUT_STATUS_INVALID &&
              g_app.code == PNUT_UI_ERROR_CODE_MALFORMED &&
              shows(g_kept) && !shows("Refused") && g_updates == g_at;
  g_update.screen = SCREEN + 1;
  app_send_update(&g_app, &g_update);
}

static void no_other(void)
{
  g_seen[2] = g_app.status == PNUT_STATUS_OK && shows(g_kept) &&
              !shows("Refused");
}

static void test_headline_refused(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 600, no_again },
    { 1000, no_send },
    { 1100, no_look },
    { 1200, no_other },
    { 1300, NULL },
  };

  FAR pnut_ui_list_t *l = &g_show.content.list;
  int i;

  for (g_no = 0; g_no < 6; g_no++)
    {
      memset(g_seen, 0, sizeof(g_seen));
      g_kept = "Rain from 16:00";
      now();
      if (g_no == 0)
        {
          g_show.content.detail.has_headline = false;
          g_kept = "TONIGHT";
        }
      else if (g_no == 1)
        {
          fresh("weather", "Sample Ridge");
          g_show.which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
          l->count = 1;
          l->rows_count = 1;
          l->rows[0].id = 1;
          strcpy(l->rows[0].title, "Today");
          g_kept = "Today";
        }
      else if (g_no == 5)
        {
          g_kept = "TONIGHT";
        }

      run_steps(steps, 8);
      for (i = 0; i < 3; i++)
        {
          assert_true(g_seen[i]);
        }
    }
}

/****************************************************************************
 * Name: test_chart_shown
 *
 * Description:
 *   The forecast's 48 hours, 24 at a time: the chart focused, the first
 *   window, "1/2" in the header's page place, its days, its scales (over
 *   both windows), its notes under it, the dot at now's place; nothing
 *   told.  D: the second window, its days and its one note.
 ****************************************************************************/

static void shown_look(void)
{
  FAR struct chart_s *ch = chart();

  g_seen[0] = ui_top(&g_ui)->focus == TPL_DETAIL_CHART + 1 &&
              detail()->list.focus == ch->block && g_app.nevents == 1;
  g_seen[1] = ch->window == 0 && ch->windows == 2 && ch->per == 24 &&
              strcmp(page(), "1/2") == 0;
  g_seen[2] = strcmp(ch->days, "Tue 22 \xe2\x80\x93 Wed 23") == 0 &&
              ch->times[0] == 14 * 60 && ch->times[10] == 0 &&
              ch->starts == 1ull << 10 && ch->now == 0;
  g_seen[3] = strcmp(ch->line.hi_text, "6\xc2\xb0") == 0 &&
              strcmp(ch->line.lo_text, "\xe2\x88\x92" "4\xc2\xb0") == 0 &&
              strcmp(ch->bars.hi_text, "1.0 mm") == 0;
  g_seen[4] = shows("RAIN") && shows("WIND") && shows("SUN") &&
              shows("Sets 18:32 \xc2\xb7 rises 06:29");
  save("app-chart");
}

static void shown_next(void)
{
  FAR struct chart_s *ch = chart();

  g_seen[5] = ch->window == 1 && strcmp(page(), "2/2") == 0 &&
              strcmp(ch->days, "Wed 23 \xe2\x80\x93 Thu 24") == 0 &&
              ch->now == -1;
  g_seen[6] = shows("RAIN") && !shows("WIND") && !shows("SUN") &&
              shows("05:00\xe2\x80\x93" "08:00 \xc2\xb7 1 mm, as snow");
  save("app-chart-next");
}

static void test_chart_shown(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 350, shown_look },
    { 1000, next },
    { 1600, shown_next },
    { 1700, NULL },
  };

  int i;

  forecast();
  run_steps(steps, 7);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  for (i = 0; i < 7; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_chart_moves
 *
 * Description:
 *   D moves the window on, A back, Find held with them too: each drawn
 *   with the key's redraw, one partial refresh, and told, value changed,
 *   the chart's id and the window's number; past the last and before the
 *   first nothing is drawn nor told.
 ****************************************************************************/

static void moves_on(void)
{
  mark();
  next();
}

static void moves_past(void)
{
  int64_t window;

  g_seen[0] = moved(&window) == 1 && window == 2 && one_partial() &&
              chart()->window == 1;
  mark();
  next();
}

static void moves_back(void)
{
  int64_t window;

  g_seen[1] = moved(&window) == 0 && g_updates == g_at &&
              chart()->window == 1;
  mark();
  key('a', false);
}

static void moves_before(void)
{
  int64_t window;

  g_seen[2] = moved(&window) == 1 && window == 1 && one_partial() &&
              strcmp(page(), "1/2") == 0;
  mark();
  key('a', false);
}

static void moves_find(void)
{
  int64_t window;

  g_seen[3] = moved(&window) == 0 && g_updates == g_at;
  mark();
  steer('d');
}

static void moves_found(void)
{
  int64_t window;

  g_seen[4] = moved(&window) == 1 && window == 2;
}

static void test_chart_moves(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 1000, moves_on },
    { 1600, moves_past },
    { 2200, moves_back },
    { 2800, moves_before },
    { 3400, moves_find },
    { 4000, moves_found },
    { 4100, NULL },
  };

  int i;

  forecast();
  run_steps(steps, 10);
  for (i = 0; i < 5; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_chart_never_full
 *
 * Description:
 *   A window moved is a step, not an action that takes a full refresh due
 *   (RFC 0019, Clearing ghosts on e-paper): nine moves, the due one long
 *   past, are nine partial refreshes, though the app answers each with an
 *   Update of the chart, in the key's window.
 ****************************************************************************/

static void full_on(void)
{
  if (g_moves++ == 0)
    {
      mark();
    }

  key(chart()->window == 0 ? 'd' : 'a', false);
  g_update.change.chart = g_show.content.detail.chart;
  g_update.change.chart.line.values[0] = g_moves;
  update_chart();
}

static void full_none(void)
{
  g_seen[0] = g_updates == g_at + 9 && g_fulls == g_fulls_at;
}

static void test_chart_never_full(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 1000, full_on },
    { 1600, full_on },
    { 2200, full_on },
    { 2800, full_on },
    { 3400, full_on },
    { 4000, full_on },
    { 4600, full_on },
    { 5200, full_on },
    { 5800, full_on },
    { 6400, full_none },
    { 6500, NULL },
  };

  assert_true(REDRAW_FULL_AFTER < 9);
  forecast();
  run_steps(steps, 14);
  assert_true(g_seen[0]);
}

/****************************************************************************
 * Name: test_chart_held
 *
 * Description:
 *   A key held 1.5 s is one move, its repeats none, as a level's.
 ****************************************************************************/

static void held_down(void)
{
  mark();
  input_key(&g_input, 'd', false, true);
}

static void held_up(void)
{
  int64_t window;

  input_key(&g_input, 'd', false, false);
  g_seen[0] = moved(&window) == 1 && window == 2 && chart()->windows == 4;
}

static void test_chart_held(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, held_down },
    { 1800, held_up },
    { 1900, NULL },
  };

  forecast()->chart.window = 12;
  run_steps(steps, 6);
  assert_true(g_seen[0]);
}

/****************************************************************************
 * Name: test_chart_taps
 *
 * Description:
 *   A tap on the plot's right half moves the window on, on its left half
 *   back, and focuses the chart; one on a note only focuses it.  Enter on
 *   it is the screen's primary action, with the chart's id; an option is
 *   sent with it too.
 ****************************************************************************/

static void taps_right(void)
{
  g_seen[0] = ui_top(&g_ui)->focus == 1;  /* The item named */
  mark();
  tap_plot(false);
}

static void taps_left(void)
{
  int64_t window;

  g_seen[1] = moved(&window) == 1 && window == 2 &&
              ui_top(&g_ui)->focus == TPL_DETAIL_CHART + 1;
  tap_plot(true);
}

static void taps_item(void)
{
  int64_t window;

  g_seen[2] = moved(&window) == 2 && window == 1;
  down();                                 /* To the item under it */
  g_seen[3] = ui_top(&g_ui)->focus == 1;
  key('w', false);
  down();
  mark();
}

static void taps_note(void)
{
  lv_area_t a;

  lv_obj_get_coords(chart()->notes[0], &a);
  tap(120, (a.y1 + a.y2) / 2);
}

static void taps_enter(void)
{
  int64_t window;

  g_seen[4] = moved(&window) == 0 && g_app.nevents == g_from &&
              ui_top(&g_ui)->focus == TPL_DETAIL_CHART + 1;
  key(KEYMAP_ENTER, true);
}

static void taps_option(void)
{
  FAR const pnut_ui_input_t *in;

  g_seen[5] = app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_ROW_OPENED,
                         &in) == 1 && in->row == CHART_ID;
  key(KEYMAP_F1, true);
  key('u', false);
}

static void taps_chosen(void)
{
  FAR const pnut_ui_input_t *in;

  g_seen[6] = app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN,
                         &in) == 1 && in->row == CHART_ID &&
              in->option == 5;
}

static void test_chart_taps(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, taps_right },
    { 400, taps_left },
    { 500, taps_item },
    { 600, taps_note },
    { 700, taps_enter },
    { 800, taps_option },
    { 900, taps_chosen },
    { 1000, NULL },
  };

  FAR pnut_ui_detail_t *d = forecast();
  int i;

  d->chart.notes[0].notes_count = 1;      /* The item on screen too */
  d->items_count = 1;
  charts_text(&d->items[0], ITEM_ID, "Data", "Made up", "");
  g_show.focus = ITEM_ID;
  run_steps(steps, 11);
  for (i = 0; i < 7; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_chart_battery
 *
 * Description:
 *   Another app's: a headline and a chart on one Detail, its 48 half hours
 *   all at once, so no page, their times with minutes; both in view, the
 *   chart focused.  S to the item under it: no frame, the item in view; W
 *   back to it, the headline in view again.  An item replaced stays under
 *   the headline and the chart.
 ****************************************************************************/

static void battery_look(void)
{
  g_seen[0] = lv_obj_get_scroll_y(detail()->list.box) == 0 &&
              ui_top(&g_ui)->focus == TPL_DETAIL_CHART + 1 &&
              strcmp(page(), "") == 0 && chart()->windows == 1 &&
              chart()->times[0] == 14 * 60 + 30 && chart()->now == 47;
  save("app-chart-battery");
  mark();
  next();
  down();
}

static void battery_below(void)
{
  int64_t window;

  g_seen[1] = moved(&window) == 0 && ui_top(&g_ui)->focus == 1 &&
              !lv_obj_has_state(chart()->block, BLOCK_STATE_FOCUSED);
  save("app-chart-battery-item");
  charts_text(&g_update.change.item, ITEM_ID, "Uses most", "Example Radio",
              "chevron-right");
  g_update.screen = SCREEN;
  g_update.which_change = PNUT_UI_UPDATE_REQUEST_ITEM_TAG;
  app_send_update(&g_app, &g_update);
}

static void battery_replaced(void)
{
  g_seen[2] = g_app.status == PNUT_STATUS_OK && shows("Example Radio") &&
              lv_obj_get_index(detail()->list.focus) == 2 &&
              ui_top(&g_ui)->focus == 1;
  key('w', false);
  g_seen[3] = lv_obj_get_scroll_y(detail()->list.box) == 0 &&
              ui_top(&g_ui)->focus == TPL_DETAIL_CHART + 1;
}

static void test_chart_battery(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 350, battery_look },
    { 1000, battery_below },
    { 1100, battery_replaced },
    { 1200, NULL },
  };

  battery();
  run_steps(steps, 7);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_true(g_seen[3]);
}

/****************************************************************************
 * Name: test_chart_notes_scrolled
 *
 * Description:
 *   Under a headline, a chart's three notes need more than the screen: with
 *   nothing below to focus, S scrolls to them, a row a time.  D then moves
 *   to a window without notes: the column, all on screen now, is not left
 *   scrolled past its end.
 ****************************************************************************/

static void notes_down(void)
{
  int i;

  g_seen[0] = lv_obj_get_scroll_y(detail()->list.box) == 0;
  for (i = 0; i < 4; i++)
    {
      down();
    }
}

static void notes_seen(void)
{
  FAR lv_obj_t *box = detail()->list.box;
  lv_area_t a;

  lv_obj_get_coords(chart()->notes[2], &a);
  g_seen[1] = a.y2 < 320 - BLOCK_FOOTER_H && lv_obj_get_scroll_y(box) > 90 &&
              lv_obj_get_scroll_bottom(box) == 0;
  next();
}

static void notes_gone(void)
{
  g_seen[2] = chart()->window == 1 && !shows("WIND") &&
              lv_obj_get_scroll_y(detail()->list.box) == 0;
}

static void test_chart_notes_scrolled(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, notes_down },
    { 1000, notes_seen },
    { 1700, notes_gone },
    { 1800, NULL },
  };

  FAR pnut_ui_detail_t *d = forecast();

  d->chart.notes_count = 1;
  d->has_headline = true;
  charts_headline(&d->headline, "wx-rain", "Rain from 16:00", "", "", "");
  run_steps(steps, 7);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
}

/****************************************************************************
 * Name: test_chart_looks
 *
 * Description:
 *   Values below 0, the line's and the bars', and bars alone; bars of 30
 *   days, a day each, named by their dates, not one dotted line; one point
 *   alone; all points equal, and no rain at all; the last window half
 *   empty.
 ****************************************************************************/

static void test_chart_looks(void **state)
{
  static const int32_t cold[24] =
  {
    -2, -3, -4, -6, -7, -7, -8, -9, -9, -8, -6, -3, 0, 2, 3, 3, 2, 1, -1,
    -2, -2, -3, -4, -5
  };

  static const int32_t net[24] =
  {
    -120, -80, -340, -410, -90, -60, -60, -60, -60, 250, 480, 500, 460, 310,
    120, 0, -70, -210, -90, -300, -150, -80, -60, -60
  };

  static const int32_t daily[30] =
  {
    120, 85, 0, 240, 310, 95, 60, 44, 150, 820, 130, 75, 20, 0, 0, 210, 180,
    99, 133, 64, 48, 512, 77, 61, 90, 140, 38, 27, 101, 56
  };

  static const int32_t flat[24] =
  {
    7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7
  };

  FAR pnut_ui_detail_t *d = fresh("settings", "Current");

  d->has_chart = true;
  charts_forecast(&d->chart, CHART_ID);
  charts_series(&d->chart.line, cold, 24, 1, " \xc2\xb0" "C");
  charts_series(&d->chart.bars, net, 24, 0, " mA");
  run_show("app-chart-negative");
  assert_string_equal(g_chart.line.lo_text,
                      "\xe2\x88\x92" "0.9 \xc2\xb0" "C");
  assert_string_equal(g_chart.line.hi_text, "0.3 \xc2\xb0" "C");
  assert_string_equal(g_chart.bars.lo_text, "\xe2\x88\x92" "410 mA");
  assert_string_equal(g_chart.bars.hi_text, "500 mA");
  d->chart.has_line = false;
  run_show("app-chart-negative-bars");
  assert_false(g_chart.line.any);

  /* The most a value may be, with its decimals: whole, without its unit */

  d->chart.bars.values[0] = -999999999;
  d->chart.bars.values[1] = 999999999;
  d->chart.has_line = true;
  d->chart.line = d->chart.bars;
  d->chart.line.decimals = 4;
  d->chart.start = LAST_START;
  run_show("app-chart-widest");
  assert_string_equal(g_chart.line.lo_text, "\xe2\x88\x92" "99999.9999");
  assert_string_equal(g_chart.line.hi_text, "99999.9999");
  assert_string_equal(g_chart.bars.hi_text, "999999999 mA");

  d = fresh("settings", "Data used");
  d->has_chart = true;
  charts_forecast(&d->chart, CHART_ID);
  d->chart.has_line = false;
  d->chart.start = CHARTS_HOUR - 29 * CHARTS_DAY;
  d->chart.step = CHARTS_DAY;
  d->chart.window = 0;
  d->chart.label_every = 5;
  strcpy(d->chart.source, "This phone");
  charts_series(&d->chart.bars, daily, 30, 0, " MB");
  charts_note(&d->chart, 0, 1, "In all", "4.1 GB of 10 GB");
  run_show("app-chart-days");
  assert_true(g_chart.daily);
  assert_true(g_chart.starts == 0);
  assert_int_equal(g_chart.windows, 1);
  assert_int_equal(g_chart.times[0], 24);
  assert_int_equal(g_chart.now, 29);
  assert_string_equal(g_chart.days, "24 Aug \xe2\x80\x93 22 Sep");

  d = fresh("weather", "One point");
  d->has_chart = true;
  charts_forecast(&d->chart, CHART_ID);
  charts_series(&d->chart.line, flat, 1, 0, "\xc2\xb0");
  charts_series(&d->chart.bars, flat, 1, 1, " mm");
  d->chart.start += 5 * 3600;
  run_show("app-chart-one");
  assert_string_equal(g_chart.days, "Tue 22");
  assert_int_equal(g_chart.windows, 1);
  assert_int_equal(g_chart.now, -1);

  d = fresh("weather", "All the same");
  d->has_chart = true;
  charts_forecast(&d->chart, CHART_ID);
  charts_series(&d->chart.line, flat, 24, 0, "\xc2\xb0");
  memset(d->chart.bars.values, 0, sizeof(d->chart.bars.values));
  d->chart.bars.values_count = 24;
  run_show("app-chart-flat");
  assert_int_equal(g_chart.line.lo, g_chart.line.hi);
  assert_string_equal(g_chart.bars.hi_text, "0.0 mm");

  d = forecast();
  d->chart.line.values_count = 34;
  d->chart.bars.values_count = 32;
  d->chart.shown = 2;
  run_show("app-chart-part");
  assert_int_equal(g_chart.window, 1);
  assert_int_equal(g_chart.windows, 2);
  assert_string_equal(g_chart.days, "Wed 23");    /* To its last point */
}

/****************************************************************************
 * Name: test_chart_focus
 *
 * Description:
 *   A Show whose focus names the chart has it on the chart; one that names
 *   an item, on the item, the chart over it.
 ****************************************************************************/

static void focus_look(void)
{
  g_seen[0] = g_app.status == PNUT_STATUS_OK && chart()->in.id == CHART_ID &&
              ui_top(&g_ui)->focus == TPL_DETAIL_CHART + 1 &&
              detail()->list.focus == chart()->block;
  g_show.focus = ITEM_ID + 1;
  show();
}

static void focus_item(void)
{
  g_seen[1] = g_app.status == PNUT_STATUS_OK && chart()->in.id == CHART_ID &&
              ui_top(&g_ui)->focus == 2;
}

static void test_chart_focus(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, focus_look },
    { 400, focus_item },
    { 500, NULL },
  };

  battery();
  g_show.focus = CHART_ID;
  run_steps(steps, 6);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
}

/****************************************************************************
 * Name: test_chart_update
 *
 * Description:
 *   The app's Update of the chart: the focus kept.  Before the owner moved
 *   the window, the one it names; after, the one shown, by its number, or
 *   the last if there are fewer.  The same chart again sends nothing to
 *   the screen.  A new Show starts at the window it names.
 ****************************************************************************/

static void update_named(void)
{
  g_update.change.chart = g_show.content.detail.chart;
  g_update.change.chart.shown = 3;
  update_chart();
}

static void update_moved(void)
{
  g_seen[0] = g_app.status == PNUT_STATUS_OK && chart()->window == 2 &&
              strcmp(page(), "3/4") == 0;
  key('a', false);
}

static void update_kept(void)
{
  g_update.change.chart.shown = 4;
  g_update.change.chart.line.values[12] = -20;
  mark();
  update_chart();
}

static void update_same(void)
{
  g_seen[1] = chart()->window == 1 && strcmp(page(), "2/4") == 0 &&
              one_partial() && chart()->line.lo == -20 &&
              ui_top(&g_ui)->focus == TPL_DETAIL_CHART + 1 &&
              g_app.nevents == g_from;
  mark();
  update_chart();
}

static void update_on(void)
{
  g_seen[2] = g_updates == g_at && g_app.status == PNUT_STATUS_OK;
  next();
  next();
}

static void update_fewer(void)
{
  g_seen[3] = chart()->window == 3;
  g_update.change.chart.line.values_count = 20;
  g_update.change.chart.bars.values_count = 13;
  g_update.change.chart.notes_count = 0;
  g_update.change.chart.shown = 1;
  update_chart();
}

static void update_more(void)
{
  g_seen[4] = chart()->window == 1 && strcmp(page(), "2/2") == 0;
  g_update.change.chart = g_show.content.detail.chart;
  update_chart();
}

static void update_again(void)
{
  g_seen[5] = chart()->window == 1 && strcmp(page(), "2/4") == 0;
  show();
}

static void update_shown(void)
{
  g_seen[6] = chart()->window == 0 && strcmp(page(), "1/4") == 0;
  update_named();
}

static void update_forgot(void)
{
  g_seen[7] = chart()->window == 2;
}

static void test_chart_update(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 1000, update_named },
    { 1600, update_moved },
    { 2200, update_kept },
    { 2800, update_same },
    { 3400, update_on },
    { 4000, update_fewer },
    { 4100, update_more },
    { 4200, update_again },
    { 4300, update_shown },
    { 4400, update_forgot },
    { 4500, NULL },
  };

  int i;

  forecast()->chart.window = 12;
  run_steps(steps, 14);
  for (i = 0; i < 8; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_chart_now
 *
 * Description:
 *   The dot at now goes on with the hours, drawn with the minute's redraw;
 *   within the hour nothing is drawn; past the window it is in none, and
 *   with the window it is in it is there.
 ****************************************************************************/

static void now_same(void)
{
  g_seen[0] = chart()->now == 0;
  mark();
  chart_tick(chart());
}

static void now_later(void)
{
  g_seen[1] = g_updates == g_at;
  g_now += 3 * 3600;
  publish_time();
}

static void now_gone(void)
{
  g_seen[2] = chart()->now == 3 && g_updates == g_at + 1;
  g_now += 24 * 3600;
  publish_time();
}

static void now_next(void)
{
  g_seen[3] = chart()->now == -1;
  next();
}

static void now_there(void)
{
  g_seen[4] = chart()->now == 3 && chart()->window == 1;
}

static void test_chart_now(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 1000, now_same },
    { 1600, now_later },
    { 2200, now_gone },
    { 2800, now_next },
    { 2900, now_there },
    { 3000, NULL },
  };

  int i;

  forecast();
  run_steps(steps, 9);
  g_now = FAKE_NOW;
  for (i = 0; i < 5; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_chart_clock
 *
 * Description:
 *   The night summer time ends in Warsaw, 25 October 2026, half an hour a
 *   point from 22:00: 02:00 comes twice, and one day starts, not two; the
 *   spring's, 29 March 2026, has no 02:00.
 ****************************************************************************/

static void test_chart_clock(void **state)
{
  FAR pnut_ui_detail_t *d = forecast();

  d->chart.notes_count = 0;
  d->chart.start = 1792872000;            /* 24 Oct 2026, 20:00 UTC */
  d->chart.step = 1800;
  run_show("chart-autumn");
  assert_int_equal(g_chart.times[0], 22 * 60);
  assert_true(g_chart.starts == 1ull << 4);
  assert_int_equal(g_chart.times[8], 2 * 60);
  assert_int_equal(g_chart.times[9], 2 * 60 + 30);
  assert_int_equal(g_chart.times[10], 2 * 60);

  d->chart.start = 1774731600;            /* 28 Mar 2026, 21:00 UTC */
  run_show("chart-spring");
  assert_int_equal(g_chart.times[0], 22 * 60);
  assert_true(g_chart.starts == 1ull << 4);
  assert_int_equal(g_chart.times[7], 60 + 30);
  assert_int_equal(g_chart.times[8], 3 * 60);

  /* Only looked at here: no picture of them is kept */

  assert_int_equal(remove(SCREENS_DIR "/chart-autumn.pbm"), 0);
  assert_int_equal(remove(SCREENS_DIR "/chart-spring.pbm"), 0);
}

/****************************************************************************
 * Name: test_chart_times
 *
 * Description:
 *   The times under the axis stay evenly apart: where they do not all have
 *   room, every second is written, or every third, each under its tick.
 *   Every third hour of 24 has room as whole hours, not at half past; each
 *   of the 24 has none even so.
 ****************************************************************************/

#define PLACES     48             /* Of one window */

static int32_t g_ticks[PLACES];   /* The axis' ticks: their columns */
static int32_t g_texts[PLACES];   /* ... the middles of the times */
static int32_t g_day;             /* The day's dotted line: its column */
static int g_nticks;
static int g_ntexts;

static bool ink(int32_t x, int32_t y)
{
  return (g_frame[y * FAKE_STRIDE + x / 8] & 0x80 >> x % 8) == 0;
}

/* The axis as drawn: a tick is 3 px down from it, the times 5 px, with 3
 * px at least between two of them; and over it the one line dotted down to
 * it from the days' names, where a day starts (-1: none)
 */

static void axis_look(void)
{
  lv_area_t a;
  int32_t from = -1;
  int32_t to = -1;
  int32_t x;
  int32_t y;

  g_chart = *chart();
  display_draw_now(&g_ui.display);
  lv_obj_get_coords(chart()->plot, &a);
  g_day    = -1;
  g_nticks = 0;
  g_ntexts = 0;
  for (x = 8; x < FAKE_WIDTH - 5; x++)
    {
      for (y = 18; y < 96 && ink(x, a.y1 + y) == (y % 2 == 0); y++)
        {
        }

      g_day = y == 96 ? x : g_day;
      if (ink(x, a.y1 + 97) && ink(x, a.y1 + 98) && ink(x, a.y1 + 99))
        {
          assert_true(g_nticks < PLACES);
          g_ticks[g_nticks++] = x;
        }

      for (y = a.y1 + 101; y < a.y1 + 116 && !ink(x, y); y++)
        {
        }

      if (y < a.y1 + 116)
        {
          from = from < 0 ? x : from;
          to   = x;
        }
      else if (from >= 0 && x - to > 3)
        {
          assert_true(g_ntexts < PLACES);
          g_texts[g_ntexts++] = (from + to) / 2;
          from = -1;
        }
    }
}

static void run_axis(void)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 350, axis_look },
    { 450, NULL },
  };

  run_steps(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/* So many times written, at every so many ticks */

static void axis_check(int texts, int ticks)
{
  int i;

  assert_int_equal(g_ntexts, texts);
  for (i = 0; i < texts; i++)
    {
      assert_in_range(g_texts[i], g_ticks[i * ticks] - 2,
                      g_ticks[i * ticks] + 2);
    }
}

static void test_chart_times(void **state)
{
  FAR pnut_ui_chart_t *c = &forecast()->chart;

  run_axis();
  assert_int_equal(g_nticks, 8);
  axis_check(8, 1);

  c->start += 1800;
  run_axis();
  assert_int_equal(g_nticks, 8);
  axis_check(4, 2);

  c->start -= 1800;
  c->label_every = 1;
  run_axis();
  assert_int_equal(g_nticks, 24);
  axis_check(12, 2);
}

/****************************************************************************
 * Name: test_chart_place
 *
 * Description:
 *   A chart in another place's clock, a quarter of an hour off (+05:45),
 *   the phone's by FAKE_RULE (+02:00): its times and days are that place's,
 *   a day starting at its midnight, 20:15 here; the dot stays at the point
 *   it is at in the phone's clock.  By the zone's name or by its offset,
 *   the same picture.  The ends of what an offset may be, and UTC's 0.
 ****************************************************************************/

/* 24 points with nothing drawn over the axis, a tick at each */

static FAR pnut_ui_chart_t *bare(int64_t start, uint32_t step,
                                 FAR const char *zone)
{
  FAR pnut_ui_detail_t *d = fresh("weather", "Sample Ridge");

  d->has_chart = true;
  d->chart.id = CHART_ID;
  d->chart.start = start;
  d->chart.step = step;
  d->chart.label_every = 1;
  d->chart.has_bars = true;
  d->chart.bars.values_count = 24;
  if (zone != NULL)
    {
      d->chart.which_clock = PNUT_UI_CHART_ZONE_TAG;
      strcpy(d->chart.clock.zone, zone);
    }

  return &d->chart;
}

static void offset(FAR pnut_ui_chart_t *c, int32_t seconds)
{
  memset(&c->clock, 0, sizeof(c->clock));
  c->which_clock = PNUT_UI_CHART_UTC_OFFSET_TAG;
  c->clock.utc_offset = seconds;
}

static void test_chart_place(void **state)
{
  FAR pnut_ui_chart_t *c = &forecast()->chart;
  int32_t gap;

  /* What an app says in its own words: whose times they are, and its
   * notes' in the same clock
   */

  c->which_clock = PNUT_UI_CHART_ZONE_TAG;
  strcpy(c->clock.zone, "Asia/Kathmandu");
  strcpy(c->source, "Times at Sample Ridge");
  memset(c->notes, 0, sizeof(c->notes));
  c->notes_count = 0;
  charts_note(c, 0, 1, "Rain", "19:45\xe2\x80\x93" "01:45 \xc2\xb7 "
                               "4 mm, most at 22:45");
  charts_note(c, 0, 1, "Wind", "W 5 m/s \xc2\xb7 gusts 12 m/s at 22:45");
  charts_note(c, 0, 1, "Sun", "Sets 18:02 \xc2\xb7 rises 05:49");
  run_show("app-chart-place");
  assert_int_equal(g_chart.times[0], 17 * 60 + 45);
  assert_int_equal(g_chart.times[7], 45);
  assert_true(g_chart.starts == 1ull << 7);
  assert_string_equal(g_chart.days, "Tue 22 \xe2\x80\x93 Wed 23");
  assert_int_equal(g_chart.now, 0);
  memcpy(g_was, g_frame, sizeof(g_was));

  offset(c, 20700);
  run_show("app-chart-place");
  assert_memory_equal(g_was, g_frame, sizeof(g_was));

  /* Its midnight, 45 min before the point at 00:45 */

  bare(CHARTS_HOUR + 3600, 3600, "Asia/Kathmandu");
  run_axis();
  assert_int_equal(g_nticks, 24);
  assert_int_equal(g_chart.times[6], 45);
  gap = g_ticks[6] - g_ticks[5];
  assert_in_range(g_ticks[6] - g_day, gap * 3 / 4 - 1, gap * 3 / 4 + 1);

  /* 02:00 of the day after, and 00:00 of the same one, where here it is
   * 14:00; UTC's
   */

  c = bare(CHARTS_HOUR, 3600, NULL);
  offset(c, 14 * 3600);
  run_axis();
  assert_int_equal(g_chart.times[0], 2 * 60);
  assert_string_equal(g_chart.days, "Wed 23 \xe2\x80\x93 Thu 24");
  assert_int_equal(g_chart.now, 0);
  offset(c, -12 * 3600);
  run_axis();
  assert_int_equal(g_chart.times[0], 0);
  assert_string_equal(g_chart.days, "Tue 22");
  assert_int_equal(g_chart.now, 0);
  offset(c, 0);
  run_axis();
  assert_int_equal(g_chart.times[0], 12 * 60);
}

/****************************************************************************
 * Name: test_chart_place_changes
 *
 * Description:
 *   The clock changes there, not here: New York's, 8 March 2026, when it
 *   has no 02:00, and 1 November, when 01:00 comes twice; by its offset
 *   nothing changes.  Lord Howe's change of half an hour.  Cairo's, 24
 *   April 2026, skips midnight itself: the day starts at 01:00, and so its
 *   line.  A day that starts before the change, its first point after it:
 *   the line is where midnight was.
 ****************************************************************************/

#define MAR_7_NY    1772938800LL  /* 7 Mar 2026, 22:00 in New York */
#define OCT_31_NY   1793498400LL  /* 31 Oct 2026, 22:00 there */
#define OCT_31_NY18 1793484000LL  /* 31 Oct 2026, 18:00 there */
#define OCT_4_LHI   1791034200LL  /* 4 Oct 2026, 00:00 on Lord Howe */
#define APR_23_CAI  1776974400LL  /* 23 Apr 2026, 22:00 in Cairo */

static void test_chart_place_changes(void **state)
{
  int32_t gap;

  bare(MAR_7_NY, 1800, "America/New_York");
  run_axis();
  assert_int_equal(g_chart.times[0], 22 * 60);
  assert_true(g_chart.starts == 1ull << 4);
  assert_int_equal(g_chart.times[7], 60 + 30);
  assert_int_equal(g_chart.times[8], 3 * 60);
  assert_int_equal(g_day, g_ticks[4]);

  bare(OCT_31_NY, 1800, "America/New_York");
  run_axis();
  assert_int_equal(g_chart.times[0], 22 * 60);
  assert_true(g_chart.starts == 1ull << 4);
  assert_int_equal(g_chart.times[7], 60 + 30);
  assert_int_equal(g_chart.times[8], 60);
  assert_int_equal(g_chart.times[9], 60 + 30);
  assert_int_equal(g_chart.times[10], 2 * 60);

  offset(bare(OCT_31_NY, 1800, NULL), -4 * 3600);
  run_axis();
  assert_int_equal(g_chart.times[0], 22 * 60);
  assert_int_equal(g_chart.times[8], 2 * 60);

  bare(OCT_4_LHI, 1800, "Australia/Lord_Howe");
  run_axis();
  assert_int_equal(g_chart.times[0], 0);
  assert_int_equal(g_chart.times[3], 60 + 30);
  assert_int_equal(g_chart.times[4], 2 * 60 + 30);
  assert_true(g_chart.starts == 0);

  bare(APR_23_CAI, 3600, "Africa/Cairo");
  run_axis();
  assert_int_equal(g_chart.times[1], 23 * 60);
  assert_int_equal(g_chart.times[2], 60);
  assert_true(g_chart.starts == 1ull << 2);
  assert_int_equal(g_day, g_ticks[2]);

  /* 22:00, then 01:00, the second one: midnight was two hours before */

  bare(OCT_31_NY18, 4 * 3600, "America/New_York")->bars.values_count = 5;
  run_axis();
  assert_int_equal(g_nticks, 5);
  assert_int_equal(g_chart.times[1], 22 * 60);
  assert_int_equal(g_chart.times[2], 60);
  gap = g_ticks[2] - g_ticks[1];
  assert_in_range(g_ticks[2] - g_day, gap / 2 - 1, gap / 2 + 1);
}

/****************************************************************************
 * Name: test_chart_place_days
 *
 * Description:
 *   A point a day, in another place's clock: from its midnight, when here
 *   it is the evening before, each day of its calendar is named once,
 *   though summer time starts or ends there among them.  The dot is at the
 *   day it is there: at 20:30 here, the next one.
 ****************************************************************************/

#define OCT_23_KTM  1792692900LL  /* 23 Oct 2026, 00:00 in Kathmandu */
#define MAR_4_NY    1772600400LL  /* 4 Mar 2026, 00:00 in New York */
#define OCT_29_NY   1793246400LL  /* 29 Oct 2026, 00:00 there */

static void place_days(int64_t start, FAR const char *zone, int first,
                       int last)
{
  int i;

  bare(start, CHARTS_DAY, zone)->bars.values_count = 8;
  run_axis();
  assert_true(g_chart.daily);
  for (i = 0; i < 8; i++)
    {
      assert_int_equal(g_chart.times[i], (first + i - 1) % last + 1);
    }
}

static void test_chart_place_days(void **state)
{
  place_days(OCT_23_KTM, "Asia/Kathmandu", 23, 31);
  assert_string_equal(g_chart.days, "23 Oct \xe2\x80\x93 30 Oct");
  place_days(OCT_23_KTM, NULL, 22, 31);
  place_days(MAR_4_NY, "America/New_York", 4, 31);
  place_days(OCT_29_NY, "America/New_York", 29, 31);
  assert_string_equal(g_chart.days, "29 Oct \xe2\x80\x93 5 Nov");

  g_now = CHARTS_HOUR + 6 * 3600 + 1800;  /* 18:30 UTC, 00:15 there */
  place_days(CHARTS_HOUR - 2 * CHARTS_DAY, "Asia/Kathmandu", 20, 30);
  assert_int_equal(g_chart.now, 3);
  place_days(CHARTS_HOUR - 2 * CHARTS_DAY, NULL, 20, 30);
  assert_int_equal(g_chart.now, 2);
  g_now = FAKE_NOW;
}

/****************************************************************************
 * Name: test_chart_place_stays
 *
 * Description:
 *   The owner goes to another zone: a chart in its own place's clock keeps
 *   its times, and nothing of it is drawn; an Update without a clock gives
 *   it the owner's, which then follows.  The dot goes on with the minutes
 *   in either.
 ****************************************************************************/

static void owner_zone(FAR const char *zone, FAR const char *rule)
{
  pnut_time_change_t change;

  memset(&change, 0, sizeof(change));
  strcpy(change.zone, zone);
  strcpy(change.rule, rule);
  assert_int_equal(pnut_time_change_publish(g_time, &change), 0);
}

static void stays_moved(void)
{
  g_seen[0] = chart()->times[0] == 17 * 60 + 45 && chart()->now == 0;
  updates_mark();
  owner_zone("America/New_York", "EST5EDT,M3.2.0,M11.1.0");
}

static void stays_later(void)
{
  g_seen[1] = chart()->times[0] == 17 * 60 + 45 && g_upd_bottom >= 0 &&
              g_upd_bottom < BLOCK_HEADER_H;    /* The header's clock */
  g_now += 3600;
  owner_zone("America/New_York", "EST5EDT,M3.2.0,M11.1.0");
}

static void stays_update(void)
{
  g_seen[2] = chart()->times[0] == 17 * 60 + 45 && chart()->now == 1;
  g_update.change.chart = g_show.content.detail.chart;
  g_update.change.chart.which_clock = 0;
  update_chart();
}

static void stays_owner(void)
{
  g_seen[3] = g_app.status == PNUT_STATUS_OK &&
              chart()->times[0] == 8 * 60 && chart()->now == 1;
  owner_zone("Europe/Warsaw", FAKE_RULE);
}

static void stays_follows(void)
{
  g_seen[4] = chart()->times[0] == 14 * 60 && chart()->now == 1;
}

static void test_chart_place_stays(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 1000, stays_moved },
    { 1600, stays_later },
    { 2200, stays_update },
    { 2300, stays_owner },
    { 2400, stays_follows },
    { 2500, NULL },
  };

  FAR pnut_ui_chart_t *c = &forecast()->chart;
  int i;

  c->which_clock = PNUT_UI_CHART_ZONE_TAG;
  strcpy(c->clock.zone, "Asia/Kathmandu");
  run_steps(steps, 9);
  g_now = FAKE_NOW;
  for (i = 0; i < 5; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_chart_refused
 *
 * Description:
 *   Refused, invalid with MALFORMED: a headline with five decimals, or a
 *   time before 1970 or past the year 9999; a chart that does not hold
 *   together, in a Show and in an Update, one in a zone the phone does not
 *   know or an offset no zone has too; a focus on nothing.  An Update
 *   of another chart, of an item by the chart's id, or of a chart on a
 *   Detail without one, too.  None of them takes the screen shown before
 *   off.
 ****************************************************************************/

static int g_bad;

static void spoil(FAR pnut_ui_chart_t *c)
{
  switch (g_bad)
    {
      case 0:
        c->id = 0;
        break;

      case 1:
        c->has_line = false;              /* No point at all */
        c->bars.values_count = 0;
        c->notes_count = 0;
        c->step = 1;
        break;

      case 2:
        c->step = 0;
        break;

      case 3:
        c->start = -1;
        break;

      case 4:
        c->start = LAST_START + 1;        /* Into the year 10000 */
        break;

      case 5:
        c->shown = 3;                     /* Of two windows */
        break;

      case 6:
        c->window = 49;
        c->notes_count = 1;               /* None past its one window */
        break;

      case 7:
        c->notes[1].window = 0;
        break;

      case 8:
        c->notes[1].window = 3;
        break;

      case 9:
        c->notes[1].window = 1;           /* Its notes twice */
        break;

      case 10:
        c->line.decimals = 5;
        break;

      case 11:
        c->bars.values[47] = 1000000000;
        break;

      case 12:
        c->line.values[0] = INT32_MIN;
        break;

      case 13:
        c->step = 86400;                  /* The last named the next day */
        c->start = CHARTS_LAST - 47 * 86400 - 3599;
        break;

      case 14:
        c->which_clock = PNUT_UI_CHART_ZONE_TAG;  /* No name */
        break;

      case 15:
        c->which_clock = PNUT_UI_CHART_ZONE_TAG;  /* An old name */
        strcpy(c->clock.zone, "Asia/Katmandu");
        break;

      case 16:
        c->which_clock = PNUT_UI_CHART_ZONE_TAG;
        strcpy(c->clock.zone, "asia/kathmandu");
        break;

      case 17:
        offset(c, 14 * 3600 + 900);
        break;

      case 18:
        offset(c, -12 * 3600 - 900);
        break;

      case 19:
        offset(c, INT32_MIN);
        break;

      case 20:
        offset(c, 345);                   /* +05:45 in minutes */
        break;

      case 21:
        offset(c, -5 * 3600 + 1);
        break;

      default:
        c->line.values_count = 30;        /* Its last window's rest */
        c->bars.values_count = 30;
        c->start = LAST_START + 1;
        break;
    }
}

#define BAD_CHARTS  23

static void refused_show(void)
{
  g_seen[0] = g_app.status == PNUT_STATUS_OK;
  spoil(&g_show.content.detail.chart);
  show();
}

static void refused_update(void)
{
  g_seen[1] = g_app.status == PNUT_STATUS_INVALID &&
              g_app.code == PNUT_UI_ERROR_CODE_MALFORMED;
  g_app.status = PNUT_STATUS_OK;
  g_app.code = 0;
  forecast();
  g_update.change.chart = g_show.content.detail.chart;
  spoil(&g_update.change.chart);
  update_chart();
}

static void refused_look(void)
{
  g_seen[2] = g_app.status == PNUT_STATUS_INVALID &&
              g_app.code == PNUT_UI_ERROR_CODE_MALFORMED &&
              strcmp(page(), "1/2") == 0 && chart()->in.id == CHART_ID;
}

static void refused_other(void)
{
  static const int64_t times[] =
  {
    -1, CHARTS_LAST + 1, INT64_MIN, INT64_MAX
  };

  FAR pnut_ui_detail_t *d = &g_show.content.detail;

  switch (g_bad)
    {
      case 0:
      case 6:
      case 7:
      case 8:
        d->has_headline = true;
        d->headline.which_value = PNUT_UI_HEADLINE_AT_TAG;
        d->headline.value.at = times[g_bad != 0 ? g_bad - 5 : 0];
        break;

      case 1:
        d->has_headline = true;
        strcpy(d->headline.icon, "music");
        d->headline.which_value = PNUT_UI_HEADLINE_NUMBER_TAG;
        d->headline.value.number.decimals = 5;
        break;

      case 2:
        d->items_count = 1;               /* An item of the chart's id */
        charts_text(&d->items[0], CHART_ID, "Data", "Made up", "");
        break;

      case 3:
        g_show.focus = CHART_ID + 1;      /* Nothing there */
        break;

      case 4:
        g_update.change.chart = d->chart;
        g_update.change.chart.id = CHART_ID + 1;
        update_chart();
        return;

      default:
        charts_text(&g_update.change.item, CHART_ID, "Data", "Made up", "");
        g_update.screen = SCREEN;
        g_update.which_change = PNUT_UI_UPDATE_REQUEST_ITEM_TAG;
        app_send_update(&g_app, &g_update);
        return;
    }

  show();
}

static void test_chart_refused(void **state)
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

  static const struct step_s other[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, refused_other },
    { 400, refused_look },
    { 500, NULL },
  };

  static const struct step_s none[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, update_named },
    { 400, NULL },
  };

  for (g_bad = 0; g_bad < BAD_CHARTS; g_bad++)
    {
      memset(g_seen, 0, sizeof(g_seen));
      forecast();
      run_steps(steps, 7);
      assert_true(g_seen[0]);
      assert_true(g_seen[1]);
      assert_true(g_seen[2]);
    }

  for (g_bad = 0; g_bad < 9; g_bad++)
    {
      memset(g_seen, 0, sizeof(g_seen));
      forecast();
      run_steps(other, 6);
      assert_true(g_seen[2]);
    }

  now();
  charts_forecast(&g_show.content.detail.chart, CHART_ID);
  run_steps(none, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_INVALID);
  assert_int_equal(g_app.code, PNUT_UI_ERROR_CODE_MALFORMED);
}

/****************************************************************************
 * Name: test_chart_days
 *
 * Description:
 *   A step of a whole day makes each point a day of the calendar, though
 *   the clock changes among them: 23 to 30 October 2026 in Warsaw (summer
 *   time ends on the 25th), 27 March to 3 April (it starts on the 29th).
 *   An app counts its days of 86400 s from the first one's midnight, or
 *   back from the last one's, or from any hour: each named once, none
 *   twice.  The dot is at today's, from its midnight to its end.  A step
 *   of weeks goes on by weeks; one of a day and a half is no day's, and
 *   each point has its own date.  In another zone, its days.
 ****************************************************************************/

#define OCT_23      1792706400LL  /* 23 Oct 2026, 00:00 in Warsaw */
#define OCT_30      1793314800LL  /* 30 Oct 2026, 00:00 */
#define MAR_27      1774566000LL  /* 27 Mar 2026, 00:00 */
#define APR_3       1775167200LL  /* 3 Apr 2026, 00:00 */

static void days_check(int64_t start, uint32_t step, FAR const int *days,
                       FAR const char *head)
{
  static const int32_t used[8] =
  {
    120, 85, 0, 240, 310, 95, 60, 44
  };

  FAR pnut_ui_detail_t *d = fresh("settings", "Data used");
  int i;

  d->has_chart = true;
  d->chart.id = CHART_ID;
  d->chart.start = start;
  d->chart.step = step;
  d->chart.label_every = 1;
  d->chart.has_bars = true;
  charts_series(&d->chart.bars, used, 8, 0, " MB");
  run_show("chart-days-clock");
  assert_true(g_chart.daily);
  for (i = 0; i < 8; i++)
    {
      assert_int_equal(g_chart.times[i], days[i]);
    }

  assert_string_equal(g_chart.days, head);

  /* Only looked at here: no picture of them is kept */

  assert_int_equal(remove(SCREENS_DIR "/chart-days-clock.pbm"), 0);
}

/* The owner in New York: 23 October's midnight in Warsaw is there 18:00 of
 * the day before
 */

static void days_zone(void)
{
  pnut_time_change_t change;

  g_seen[0] = chart()->times[0] == 23;
  memset(&change, 0, sizeof(change));
  strcpy(change.zone, "America/New_York");
  strcpy(change.rule, "EST5EDT,M3.2.0,M11.1.0");
  assert_int_equal(pnut_time_change_publish(g_time, &change), 0);
}

static void days_moved(void)
{
  g_seen[1] = chart()->times[0] == 22 && chart()->times[7] == 29 &&
              strcmp(chart()->days, "22 Oct \xe2\x80\x93 29 Oct") == 0;
}

static void test_chart_days(void **state)
{
  static const struct step_s zone[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, days_zone },
    { 400, days_moved },
    { 500, NULL },
  };

  static const int autumn[8] =
  {
    23, 24, 25, 26, 27, 28, 29, 30
  };

  static const int spring[8] =
  {
    27, 28, 29, 30, 31, 1, 2, 3
  };

  static const int weeks[8] =
  {
    23, 30, 6, 13, 20, 27, 4, 11
  };

  static const int longer[8] =
  {
    23, 24, 25, 27, 28, 30, 31, 2
  };

  static FAR const char * const heads[2] =
  {
    "23 Oct \xe2\x80\x93 30 Oct", "27 Mar \xe2\x80\x93 3 Apr"
  };

  days_check(OCT_23, CHARTS_DAY, autumn, heads[0]);
  days_check(OCT_30 - 7 * CHARTS_DAY, CHARTS_DAY, autumn, heads[0]);
  days_check(OCT_23 + 12 * 3600, CHARTS_DAY, autumn, heads[0]);
  days_check(OCT_23 + 22 * 3600 + 1800, CHARTS_DAY, autumn, heads[0]);
  days_check(MAR_27, CHARTS_DAY, spring, heads[1]);
  days_check(APR_3 - 7 * CHARTS_DAY, CHARTS_DAY, spring, heads[1]);
  days_check(MAR_27 + 12 * 3600, CHARTS_DAY, spring, heads[1]);
  days_check(OCT_23, 7 * CHARTS_DAY, weeks,
             "23 Oct \xe2\x80\x93 11 Dec");
  days_check(OCT_23, 36 * 3600, longer, "23 Oct \xe2\x80\x93 2 Nov");

  /* Another zone, as the owner travels: its days */

  g_show.content.detail.chart.step = CHARTS_DAY;
  run_steps(zone, 6);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);

  /* The dot: 23:59 on the 24th, the 27th, and the midnight after it */

  g_now = OCT_23 + 2 * CHARTS_DAY - 60;
  days_check(OCT_23, CHARTS_DAY, autumn, heads[0]);
  assert_int_equal(g_chart.now, 1);
  g_now = OCT_30 - 2 * CHARTS_DAY - 60;
  days_check(OCT_23, CHARTS_DAY, autumn, heads[0]);
  assert_int_equal(g_chart.now, 4);
  g_now = OCT_30 - 2 * CHARTS_DAY;
  days_check(OCT_23, CHARTS_DAY, autumn, heads[0]);
  assert_int_equal(g_chart.now, 5);

  /* In spring, once the clock went on: 00:00 on 1 April, 23:59 on it */

  g_now = APR_3 - 2 * CHARTS_DAY;
  days_check(MAR_27, CHARTS_DAY, spring, heads[1]);
  assert_int_equal(g_chart.now, 5);
  g_now = APR_3 - CHARTS_DAY - 60;
  days_check(MAR_27, CHARTS_DAY, spring, heads[1]);
  assert_int_equal(g_chart.now, 5);

  /* The day before the first, and the one after the last: at none */

  g_now = OCT_23 - 60;
  days_check(OCT_23, CHARTS_DAY, autumn, heads[0]);
  assert_int_equal(g_chart.now, -1);
  g_now = OCT_30 + CHARTS_DAY;
  days_check(OCT_23, CHARTS_DAY, autumn, heads[0]);
  assert_int_equal(g_chart.now, -1);
  g_now = FAKE_NOW;
}

/****************************************************************************
 * Name: test_chart_too_large
 *
 * Description:
 *   49 points are never sent by the client the library gives the apps
 *   (-EINVAL), and are refused, invalid, from one that sends them all the
 *   same; so is a chart with the notes of three windows, or four notes for
 *   one.  At their limits the same bytes are drawn.
 ****************************************************************************/

struct bytes_s
{
  uint8_t b[1024];
  size_t n;
};

static struct bytes_s g_raw;
static int g_points;
static int g_groups;
static int g_lines;
static int g_raw_status;

static void put_varint(FAR struct bytes_s *to, uint64_t v)
{
  do
    {
      to->b[to->n++] = (v & 0x7f) | (v > 0x7f ? 0x80 : 0);
      v >>= 7;
    }
  while (v != 0);
}

/* A field, by the protocol buffers' wire format: a number, or bytes */

static void put_number(FAR struct bytes_s *to, int field, uint64_t v)
{
  put_varint(to, field << 3);
  put_varint(to, v);
}

static void put_bytes(FAR struct bytes_s *to, int field, FAR const void *p,
                      size_t n)
{
  put_varint(to, field << 3 | 2);
  put_varint(to, n);
  memcpy(to->b + to->n, p, n);
  to->n += n;
}

static void raw_done(FAR struct pnut_client_s *client, int status,
                     FAR const uint8_t *payload, uint16_t len, FAR void *arg)
{
  g_raw_status = status;
}

static void raw_send(void)
{
  g_raw_status = -1;
  assert_int_equal(pnut_call(g_app.client.client, PNUT_UI_IFACE,
                             PNUT_UI_SHOW, 1, g_raw.b, g_raw.n, 3000,
                             raw_done, NULL), 0);
}

/* A Show of a Detail with only a chart, as another program may write it */

static void raw_chart(void)
{
  struct bytes_s values;
  struct bytes_s line;
  struct bytes_s chart;
  struct bytes_s detail;
  struct bytes_s group;
  struct bytes_s note;
  int i;
  int j;

  values.n = 0;
  line.n   = 0;
  chart.n  = 0;
  detail.n = 0;
  for (i = 0; i < g_points; i++)
    {
      put_varint(&values, 2 * (i % 9));   /* sint32: zigzag */
    }

  put_bytes(&line, PNUT_UI_SERIES_VALUES_TAG, values.b, values.n);
  put_number(&chart, PNUT_UI_CHART_ID_TAG, CHART_ID);
  put_number(&chart, PNUT_UI_CHART_START_TAG, CHARTS_HOUR);
  put_number(&chart, PNUT_UI_CHART_STEP_TAG, 3600);
  put_number(&chart, PNUT_UI_CHART_WINDOW_TAG, 12);
  put_bytes(&chart, PNUT_UI_CHART_LINE_TAG, line.b, line.n);
  for (i = 0; i < g_groups; i++)
    {
      group.n = 0;
      put_number(&group, PNUT_UI_CHART_NOTES_WINDOW_TAG, i + 1);
      for (j = 0; j < g_lines; j++)
        {
          note.n = 0;
          put_bytes(&note, PNUT_UI_NOTE_LABEL_TAG, "Label", 5);
          put_bytes(&note, PNUT_UI_NOTE_VALUE_TAG, "Value", 5);
          put_bytes(&group, PNUT_UI_CHART_NOTES_NOTES_TAG, note.b, note.n);
        }

      put_bytes(&chart, PNUT_UI_CHART_NOTES_TAG, group.b, group.n);
    }

  put_bytes(&detail, PNUT_UI_DETAIL_CHART_TAG, chart.b, chart.n);
  g_raw.n = 0;
  put_number(&g_raw, PNUT_UI_SHOW_REQUEST_SCREEN_TAG, SCREEN);
  put_bytes(&g_raw, PNUT_UI_SHOW_REQUEST_DETAIL_TAG, detail.b, detail.n);
}

static void large_client(void)
{
  forecast()->chart.line.values_count = 49;
  assert_int_equal(pnut_ui_show(&g_app.client, &g_show, 3000, app_done,
                                &g_app), -EINVAL);
}

static void large_limits(void)
{
  g_points = 48;
  g_groups = 2;
  g_lines = 3;
  raw_chart();
  raw_send();
}

static void large_points(void)
{
  g_seen[0] = g_raw_status == PNUT_STATUS_OK && chart()->windows == 4 &&
              shows("LABEL");
  g_points = 49;
  raw_chart();
  raw_send();
}

static void large_groups(void)
{
  g_seen[1] = g_raw_status == PNUT_STATUS_INVALID;
  g_points = 48;
  g_groups = 3;
  raw_chart();
  raw_send();
}

static void large_notes(void)
{
  g_seen[2] = g_raw_status == PNUT_STATUS_INVALID;
  g_groups = 1;
  g_lines = 4;
  raw_chart();
  raw_send();
}

static void large_look(void)
{
  g_seen[3] = g_raw_status == PNUT_STATUS_INVALID && chart()->windows == 4;
}

static void test_chart_too_large(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, large_client },
    { 300, large_limits },
    { 400, large_points },
    { 500, large_groups },
    { 600, large_notes },
    { 700, large_look },
    { 800, NULL },
  };

  forecast();
  run_steps(steps, 9);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_true(g_seen[3]);
}

/****************************************************************************
 * Name: test_chart_newer
 *
 * Description:
 *   What an app gets from a system UI older than its block, seen with a
 *   block no level has yet: a Detail with it is drawn without it; a Show
 *   whose focus names it, and an Update of it, are refused, MALFORMED.  A
 *   headline of nothing but a kind of value no level has yet is drawn
 *   empty, its room kept, as one of nothing at all.
 *   test_ui_proto.c has a level 5 system UI read a headline and a chart.
 ****************************************************************************/

static void newer_send(uint32_t focus)
{
  struct bytes_s block;
  struct bytes_s item;
  struct bytes_s detail;

  block.n  = 0;
  item.n   = 0;
  detail.n = 0;
  put_number(&block, 1, CHART_ID);
  put_bytes(&block, 2, "Later", 5);
  put_number(&item, PNUT_UI_ITEM_ID_TAG, ITEM_ID);
  put_bytes(&item, PNUT_UI_ITEM_LABEL_TAG, "Kept", 4);
  put_bytes(&detail, PNUT_UI_DETAIL_ITEMS_TAG, item.b, item.n);
  put_bytes(&detail, 15, block.b, block.n);
  g_raw.n = 0;
  put_number(&g_raw, PNUT_UI_SHOW_REQUEST_SCREEN_TAG, SCREEN);
  put_bytes(&g_raw, PNUT_UI_SHOW_REQUEST_DETAIL_TAG, detail.b, detail.n);
  if (focus != 0)
    {
      put_number(&g_raw, PNUT_UI_SHOW_REQUEST_FOCUS_TAG, focus);
    }

  raw_send();
}

static void newer_show(void)
{
  newer_send(0);
}

static void newer_focus(void)
{
  g_seen[0] = g_raw_status == PNUT_STATUS_OK && shows("KEPT");
  newer_send(CHART_ID);
}

static void newer_update(void)
{
  g_seen[1] = g_raw_status == PNUT_STATUS_INVALID && shows("KEPT");
  g_raw.n = 0;
  put_number(&g_raw, PNUT_UI_UPDATE_REQUEST_SCREEN_TAG, SCREEN);
  put_bytes(&g_raw, 60, "Later", 5);
  g_raw_status = -1;
  assert_int_equal(pnut_call(g_app.client.client, PNUT_UI_IFACE,
                             PNUT_UI_UPDATE, 1, g_raw.b, g_raw.n, 3000,
                             raw_done, NULL), 0);
}

static void newer_value(void)
{
  struct bytes_s value;
  struct bytes_s head;
  struct bytes_s detail;

  g_seen[2] = g_raw_status == PNUT_STATUS_INVALID && shows("KEPT");
  value.n  = 0;
  head.n   = 0;
  detail.n = 0;
  put_number(&value, 1, 45);
  put_bytes(&head, 15, value.b, value.n);
  put_bytes(&detail, PNUT_UI_DETAIL_HEADLINE_TAG, head.b, head.n);
  g_raw.n = 0;
  put_number(&g_raw, PNUT_UI_SHOW_REQUEST_SCREEN_TAG, SCREEN);
  put_bytes(&g_raw, PNUT_UI_SHOW_REQUEST_DETAIL_TAG, detail.b, detail.n);
  raw_send();
}

static bool headline_empty(void)
{
  FAR lv_obj_t *head = lv_obj_get_child(detail()->list.box, 0);

  return !shows("KEPT") && head != NULL &&
         lv_obj_get_height(head) == BLOCK_HEADLINE_H;
}

static void newer_empty(void)
{
  g_seen[3] = g_raw_status == PNUT_STATUS_OK && headline_empty();
  fresh("weather", "Sample Ridge")->has_headline = true;
  show();
}

static void newer_look(void)
{
  g_seen[4] = g_app.status == PNUT_STATUS_OK && headline_empty();
}

static void test_chart_newer(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, newer_show },
    { 300, newer_focus },
    { 400, newer_update },
    { 500, newer_value },
    { 600, newer_empty },
    { 700, newer_look },
    { 800, NULL },
  };

  int i;

  g_icon = "weather";
  g_app.status = -1;
  run_steps(steps, 9);
  for (i = 0; i < 5; i++)
    {
      assert_true(g_seen[i]);
    }
}

static int setup(void **state)
{
  fake_setup(state);
  memset(g_seen, 0, sizeof(g_seen));
  memset(&g_update, 0, sizeof(g_update));
  g_from = 0;
  g_moves = 0;
  g_now = FAKE_NOW;
  return 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_headline_shown, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_headline_values, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_headline_time, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_headline_cut, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_headline_escaped, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_headline_scrolls, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_headline_update, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_headline_redrawn, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_headline_kept, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_headline_answers, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_headline_retimed, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_headline_refused, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_chart_shown, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_chart_moves, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_chart_never_full, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_chart_held, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_chart_taps, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_chart_battery, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_chart_notes_scrolled, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_chart_looks, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_chart_focus, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_chart_update, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_chart_now, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_chart_clock, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_chart_days, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_chart_times, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_chart_place, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_chart_place_changes, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_chart_place_days, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_chart_place_stays, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_chart_refused, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_chart_too_large, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_chart_newer, setup, fake_teardown),
  };

  return cmocka_run_group_tests_name("ui_chart", tests, NULL, NULL);
}
