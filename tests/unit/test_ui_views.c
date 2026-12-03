/****************************************************************************
 * pnut-os/tests/unit/test_ui_views.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The header's view menu (Cat-Chrome, Cat-List-View, phone.md): an app's
 * screen of any template declares its views, the title is marked ▾, a tap
 * on it or Options › View opens the menu, and the owner's choice goes to
 * the app.  A fake app shows the screens, the test presses keys and taps
 * and reads back the events; the screens are drawn to images, compared
 * with tests/screens.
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

#define SCREEN      7             /* The app's screen id */
#define SHEET       8
#define OPT_CLEAR   41

#define VIEW_DIAL     1
#define VIEW_RECENT   2
#define VIEW_CONTACTS 3

#define NTEMPLATES    (sizeof(g_all) / sizeof(g_all[0]))

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_all[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_EMPTY,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_DATE,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONVERSATION,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_FORM
};

/* What a step saw, kept while the loop runs */

static char g_title[64];
static char g_mark[8];
static char g_left[UI_TEXT_MAX];
static bool g_menu;
static uint8_t g_menu_focus;
static bool g_options;
static int g_noptions;
static char g_last_option[UI_TEXT_MAX];
static char g_last_letter;
static bool g_keys_hidden;
static int g_from;

/* What the next Show holds */

static int g_options_given = 1;
static bool g_counts;             /* T1b's filters, with their counts */
static bool g_empty;              /* An Empty, not a List */
static bool g_app_v;              /* The app's first option lettered V */
static uint32_t g_shown = VIEW_RECENT;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void set_view(FAR pnut_ui_view_t *v, uint32_t id,
                     FAR const char *label, FAR const char *icon)
{
  memset(v, 0, sizeof(*v));
  v->id = id;
  strlcpy(v->label, label, sizeof(v->label));
  strlcpy(v->icon, icon, sizeof(v->icon));
}

/* Phone's views (phone.md): Dial, Recent, Contacts; or T1b's filters of
 * an inbox, each with its count
 */

static void fill_views(FAR pnut_ui_views_t *views)
{
  memset(views, 0, sizeof(*views));
  if (g_counts)
    {
      views->views_count = 4;
      set_view(&views->views[0], 1, "All", "");
      set_view(&views->views[1], 2, "SMS", "messages");
      set_view(&views->views[2], 3, "Chat", "ai-chat");
      set_view(&views->views[3], 4, "LoRa", "lora");
      views->views[0].has_count = true;
      views->views[0].count = 6;
      views->views[1].has_count = true;
      views->views[1].count = 2;
      views->views[2].has_count = true;
      views->views[2].count = 3;
      views->views[3].has_count = true;
      views->views[3].count = 1;
      views->view = 1;
      return;
    }

  views->views_count = 3;
  set_view(&views->views[0], VIEW_DIAL, "Dial", "phone");
  set_view(&views->views[1], VIEW_RECENT, "Recent", "clock");
  set_view(&views->views[2], VIEW_CONTACTS, "Contacts", "contacts");
  views->view = g_shown;
}

static void show_screen(void)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_row_t *row;
  int i;

  memset(&in, 0, sizeof(in));
  in.screen = SCREEN;
  strcpy(in.title, g_counts ? "All" : "Recent");
  in.options_count = g_options_given;
  for (i = 0; i < g_options_given; i++)
    {
      in.options[i].id = OPT_CLEAR + i;
      snprintf(in.options[i].label, sizeof(in.options[i].label),
               i == 0 ? "Clear all" : "Option %d", i + 1);
      in.options[i].letter[0] = i == 0 ? (g_app_v ? 'v' : 'c') : 'f' + i;
    }

  in.has_views = true;
  fill_views(&in.views);

  if (g_empty)
    {
      in.which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
      strcpy(in.content.empty.heading, "No calls");
      strcpy(in.content.empty.text, "Calls stay here for 90 days.");
      strcpy(in.content.empty.icon, "phone");
      strcpy(in.middle, "Dial");
    }
  else
    {
      in.which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
      in.content.list.count = 3;
      in.content.list.rows_count = 3;
      for (i = 0; i < 3; i++)
        {
          row = &in.content.list.rows[i];
          row->id = 101 + i;
          row->initials = true;
          row->lead[0] = "ABC"[i];
          row->lead[1] = 'E';
          snprintf(row->title, sizeof(row->title), "%s Example",
                   i == 0 ? "Ada" : i == 1 ? "Bo" : "Cy");
          strcpy(row->detail, "Outgoing \xc2\xb7 mobile");
        }
    }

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

static void look(void)
{
  FAR struct screen_s *s = ui_top(&g_ui);
  FAR struct app_scr_s *st = s->state;
  FAR struct ui_options_s *o = &g_ui.options;
  FAR lv_obj_t *cell;

  strlcpy(g_title, block_header_text(s->header, BLOCK_HEADER_TITLE),
          sizeof(g_title));
  strlcpy(g_mark, block_header_text(s->header, BLOCK_HEADER_VIEWS),
          sizeof(g_mark));
  g_menu = st->menu.box != NULL;
  g_menu_focus = st->menu.focus;
  g_options = ui_options_open(&g_ui);
  g_noptions = g_options ? o->count : 0;
  if (g_options)
    {
      strlcpy(g_last_option,
              lv_label_get_text(lv_obj_get_child(o->rows[o->count - 1],
                                                 0)),
              sizeof(g_last_option));
      g_last_letter = o->letters[o->count - 1];
    }

  g_keys_hidden = lv_obj_has_flag(st->keys, LV_OBJ_FLAG_HIDDEN);
  cell = block_softkey(st->keys, 0);
  g_left[0] = '\0';
  if (lv_obj_get_child_count(cell) > 0)
    {
      strlcpy(g_left, lv_label_get_text(lv_obj_get_child(cell, 0)),
              sizeof(g_left));
    }
}

static void mark(void)
{
  g_from = g_app.nevents;
}

static void tap_title(void)
{
  tap(60, 3 + 13 + 13);
}

static void tap_outside(void)
{
  tap(220, 250);
}

static void enter(void)
{
  key(KEYMAP_ENTER, true);
}

static void down(void)
{
  key('s', false);
}

static void back(void)
{
  key('q', false);
}

static void options(void)
{
  key(KEYMAP_F1, true);
}

static void select_key(void)
{
  key(KEYMAP_F1, true);
}

static void letter_v(void)
{
  key('v', false);
}

static void img_title(void)
{
  save("app-views");
}

static void img_menu(void)
{
  save("app-views-menu");
}

static void img_counts(void)
{
  save("app-views-counts");
}

static void img_options(void)
{
  save("app-views-options");
}

static void img_empty(void)
{
  save("app-views-empty");
}

static void reset(void)
{
  g_options_given = 1;
  g_counts = false;
  g_empty  = false;
  g_app_v  = false;
  g_shown  = VIEW_RECENT;
}

/****************************************************************************
 * Name: test_views_title
 *
 * Description:
 *   A List with views: its title as the app gave it, marked ▾; a tap on
 *   it opens the menu on the view shown, its own softkeys over the
 *   screen's; S and Enter choose Contacts, which the app is told, and the
 *   menu closes.
 ****************************************************************************/

static FAR const char *g_seen_title;
static bool g_menu_was;
static uint8_t g_focus_was;
static bool g_hidden_was;

static void look_open(void)
{
  look();
  g_menu_was = g_menu;
  g_focus_was = g_menu_focus;
  g_hidden_was = g_keys_hidden;
}

static void look_title(void)
{
  look();
  g_seen_title = g_mark[0] != '\0' ? "marked" : "plain";
}

static void test_views_title(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_screen },
    { 300, look_title },
    { 310, img_title },
    { 320, mark },
    { 330, tap_title },
    { 400, look_open },
    { 410, img_menu },
    { 420, down },
    { 500, enter },
    { 600, look },
    { 700, NULL },
  };

  FAR const pnut_ui_input_t *in;

  reset();
  write_manifest(FAKE_NOTES, "phone", NTEMPLATES, g_all);
  run(steps, 13);

  assert_string_equal(g_title, "Recent");
  assert_string_equal(g_seen_title, "marked");
  assert_true(g_menu_was);
  assert_int_equal(g_focus_was, 1);
  assert_true(g_hidden_was);
  assert_false(g_menu);
  assert_false(g_keys_hidden);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_VIEW_CHOSEN, &in), 1);
  assert_int_equal(in->view, VIEW_CONTACTS);
  assert_int_equal(in->screen, SCREEN);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_MIDDLE, &in), 0);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_ROW_OPENED, &in), 0);
}

/****************************************************************************
 * Name: test_views_close
 *
 * Description:
 *   The menu closes with nothing told: the view shown chosen again, Back,
 *   a tap outside it, a tap on the title; the screen's keys come back.
 ****************************************************************************/

static void test_views_close(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_screen },
    { 300, mark },
    { 310, tap_title },
    { 400, enter },
    { 500, tap_title },
    { 600, back },
    { 700, tap_title },
    { 800, tap_outside },
    { 900, tap_title },
    { 1000, tap_title },
    { 1100, look },
    { 1200, NULL },
  };

  reset();
  write_manifest(FAKE_NOTES, "phone", NTEMPLATES, g_all);
  run(steps, 14);

  assert_false(g_menu);
  assert_false(g_keys_hidden);
  assert_int_equal(g_app.nevents, g_from);
}

/****************************************************************************
 * Name: test_views_options
 *
 * Description:
 *   Options › View, the system UI's own, after the app's options, with
 *   its letter V, opens the menu; its Select (the left softkey) chooses.
 *   T1b's filters show their counts.
 ****************************************************************************/

static int g_noptions_was;
static char g_last_was[UI_TEXT_MAX];
static char g_letter_was;

static void look_options(void)
{
  look();
  g_noptions_was = g_noptions;
  strlcpy(g_last_was, g_last_option, sizeof(g_last_was));
  g_letter_was = g_last_letter;
}

static void test_views_options(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_screen },
    { 300, options },
    { 400, look_options },
    { 410, img_options },
    { 420, mark },
    { 430, letter_v },
    { 500, look_open },
    { 510, img_counts },
    { 520, down },
    { 600, select_key },
    { 700, look },
    { 800, NULL },
  };

  FAR const pnut_ui_input_t *in;

  reset();
  g_counts = true;
  write_manifest(FAKE_NOTES, "messages", NTEMPLATES, g_all);
  run(steps, 14);

  assert_int_equal(g_noptions_was, 2);
  assert_string_equal(g_last_was, "View");
  assert_int_equal(g_letter_was, 'v');
  assert_true(g_menu_was);
  assert_int_equal(g_focus_was, 0);
  assert_false(g_menu);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_VIEW_CHOSEN, &in), 1);
  assert_int_equal(in->view, 2);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, &in), 0);
}

/****************************************************************************
 * Name: test_views_letter
 *
 * Description:
 *   An app's option lettered V keeps its letter: Options › View, last,
 *   goes without one, and V chooses the app's option, the menu shut.
 ****************************************************************************/

static void test_views_letter(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_screen },
    { 300, options },
    { 400, look_options },
    { 420, mark },
    { 430, letter_v },
    { 500, look_open },
    { 600, NULL },
  };

  FAR const pnut_ui_input_t *in;

  reset();
  g_app_v = true;
  write_manifest(FAKE_NOTES, "phone", NTEMPLATES, g_all);
  run(steps, 9);

  assert_int_equal(g_noptions_was, 2);
  assert_string_equal(g_last_was, "View");
  assert_int_equal(g_letter_was, '\0');
  assert_false(g_menu_was);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, &in), 1);
  assert_int_equal(in->option, OPT_CLEAR);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_VIEW_CHOSEN, &in), 0);
}

/****************************************************************************
 * Name: test_views_empty
 *
 * Description:
 *   Views on another template than the List: an Empty (Recent with no
 *   calls), with no options of the app's: Options shows, View alone in
 *   them; the title's tap opens the menu.
 ****************************************************************************/

static void test_views_empty(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_screen },
    { 300, look_title },
    { 310, img_empty },
    { 320, options },
    { 400, look_options },
    { 410, back },
    { 500, mark },
    { 510, tap_title },
    { 600, look_open },
    { 610, enter },
    { 700, NULL },
  };

  FAR const pnut_ui_input_t *in;

  reset();
  g_empty = true;
  g_options_given = 0;
  write_manifest(FAKE_NOTES, "phone", NTEMPLATES, g_all);
  run(steps, 13);

  assert_string_equal(g_seen_title, "marked");
  assert_string_equal(g_left, "Options");
  assert_int_equal(g_noptions_was, 1);
  assert_string_equal(g_last_was, "View");
  assert_true(g_menu_was);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_MIDDLE, &in), 0);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_VIEW_CHOSEN, &in), 0);
}

/****************************************************************************
 * Name: test_views_invalid
 *
 * Description:
 *   Views that do not hold together are refused (MALFORMED): eight options
 *   of the app's beside them, an id 0, an id twice, a view shown not among
 *   them, a label empty, views on a sheet.
 ****************************************************************************/

static int g_case;
static int g_refused;

static void show_bad(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = SCREEN + g_case;
  strcpy(in.title, "Recent");
  in.has_views = true;
  fill_views(&in.views);
  in.which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
  strcpy(in.content.empty.heading, "No calls");

  switch (g_case)
    {
      case 0:
        in.options_count = 8;
        for (int i = 0; i < 8; i++)
          {
            in.options[i].id = OPT_CLEAR + i;
            strcpy(in.options[i].label, "Clear all");
          }

        break;

      case 1:
        in.views.views[1].id = 0;
        break;

      case 2:
        in.views.views[2].id = VIEW_DIAL;
        break;

      case 3:
        in.views.view = 9;
        break;

      case 4:
        in.views.views[0].label[0] = '\0';
        break;

      default:
        in.sheet = true;
        in.which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
        strcpy(in.content.confirm.question, "Clear all calls?");
        break;
    }

  app_send_show(&g_app, &in);
}

static void count_refused(void)
{
  g_refused += g_app.status == PNUT_STATUS_INVALID;
  g_app.status = PNUT_STATUS_OK;
  g_case++;
}

static void test_views_invalid(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 150, show_screen },
    { 200, show_bad },
    { 250, count_refused },
    { 300, show_bad },
    { 350, count_refused },
    { 400, show_bad },
    { 450, count_refused },
    { 500, show_bad },
    { 550, count_refused },
    { 600, show_bad },
    { 650, count_refused },
    { 700, show_bad },
    { 750, count_refused },
    { 800, look },
    { 900, NULL },
  };

  reset();
  g_case = 0;
  g_refused = 0;
  write_manifest(FAKE_NOTES, "phone", NTEMPLATES, g_all);
  run(steps, 17);

  assert_int_equal(g_refused, 6);
  assert_string_equal(g_title, "Recent");
}

/****************************************************************************
 * Name: test_views_update
 *
 * Description:
 *   The views replaced by an Update while the menu is open: drawn again,
 *   the focus kept on its view; views taken away: no mark, no menu, no
 *   Options (the app has none).
 ****************************************************************************/

static void update_views(void)
{
  static pnut_ui_update_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = SCREEN;
  in.which_change = PNUT_UI_UPDATE_REQUEST_VIEWS_TAG;
  fill_views(&in.change.views);
  in.change.views.views[2].has_count = true;
  in.change.views.views[2].count = 12;
  app_send_update(&g_app, &in);
}

static void update_none(void)
{
  static pnut_ui_update_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = SCREEN;
  in.which_change = PNUT_UI_UPDATE_REQUEST_VIEWS_TAG;
  app_send_update(&g_app, &in);
}

static void test_views_update(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_screen },
    { 300, tap_title },
    { 400, down },
    { 500, update_views },
    { 600, look_open },
    { 700, update_none },
    { 800, look_title },
    { 900, NULL },
  };

  reset();
  g_options_given = 0;
  write_manifest(FAKE_NOTES, "phone", NTEMPLATES, g_all);
  run(steps, 10);

  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_true(g_menu_was);
  assert_int_equal(g_focus_was, 2);
  assert_false(g_menu);
  assert_string_equal(g_seen_title, "plain");
  assert_string_equal(g_left, "");
}

/****************************************************************************
 * Name: test_views_sheet
 *
 * Description:
 *   A sheet over the screen closes the menu; a Date picker, which takes
 *   the header's title, takes the mark off it too; the mark comes back as
 *   it closes.
 ****************************************************************************/

static char g_mark_picker[8];
static char g_title_picker[64];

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

static void show_date(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = SHEET + 1;
  in.sheet  = true;
  strcpy(in.title, "Go to date");
  in.which_content = PNUT_UI_SHOW_REQUEST_DATE_TAG;
  in.content.date.has_day = true;
  in.content.date.day.year = 2026;
  in.content.date.day.month = 9;
  in.content.date.day.day = 22;
  app_send_show(&g_app, &in);
}

static void look_picker(void)
{
  look();
  strlcpy(g_mark_picker, g_mark, sizeof(g_mark_picker));
  strlcpy(g_title_picker, g_title, sizeof(g_title_picker));
}

static void cancel(void)
{
  key(KEYMAP_F3, true);
}

static void test_views_sheet(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_screen },
    { 300, tap_title },
    { 400, show_confirm },
    { 500, look_open },
    { 510, cancel },
    { 600, show_date },
    { 700, look_picker },
    { 800, cancel },
    { 900, look_title },
    { 1000, NULL },
  };

  reset();
  write_manifest(FAKE_NOTES, "phone", NTEMPLATES, g_all);
  run(steps, 12);

  assert_false(g_menu_was);
  assert_string_equal(g_mark_picker, "");
  assert_string_equal(g_title_picker, "Go to date");
  assert_string_equal(g_seen_title, "marked");
  assert_string_equal(g_title, "Recent");
  assert_false(g_menu);
}

/****************************************************************************
 * Name: test_views_typing
 *
 * Description:
 *   Over a field that has the keys, the menu takes them: W and S steer
 *   it, and as it closes the field has them again (a Conversation's
 *   composer).  A message coming, or bubbles going, under the menu leave
 *   it the keys: S still steers it, Backspace closes it, and the composer
 *   has them as it closes, also when the focus came back to it under the
 *   menu.  A Form's text being typed is committed first, as a sheet over
 *   it would.
 ****************************************************************************/

static bool g_typing[8];
static bool g_menus[8];
static int g_ntyping;

static void show_thread(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = SCREEN;
  strcpy(in.title, "Ada Example");
  in.has_views = true;
  fill_views(&in.views);
  in.which_content = PNUT_UI_SHOW_REQUEST_CONVERSATION_TAG;
  in.content.conversation.bubbles_count = 1;
  in.content.conversation.bubbles[0].id = 1;
  strcpy(in.content.conversation.bubbles[0].text, "See you at six");
  in.content.conversation.has_field = true;
  strcpy(in.content.conversation.field.placeholder, "Message");
  app_send_show(&g_app, &in);
}

static void show_form(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = SCREEN + 1;
  strcpy(in.title, "New contact");
  in.has_views = true;
  fill_views(&in.views);
  in.which_content = PNUT_UI_SHOW_REQUEST_FORM_TAG;
  in.content.form.rows_count = 1;
  in.content.form.rows[0].id = 1;
  in.content.form.rows[0].kind = PNUT_UI_FORM_ROW_KIND_TEXT;
  strcpy(in.content.form.rows[0].label, "Name");
  app_send_show(&g_app, &in);
}

static void look_typing(void)
{
  look_open();
  g_menus[g_ntyping] = g_menu;
  g_typing[g_ntyping++] = ui_top(&g_ui)->typing;
}

static void letter_x(void)
{
  key('x', false);
}

static void backspace(void)
{
  key(KEYMAP_BACKSPACE, true);
}

/* Find held and W: the composer left for the newest bubble */

static void steer_up(void)
{
  input_key(&g_input, KEYMAP_FIND, true, true);
  key('w', false);
  input_key(&g_input, KEYMAP_FIND, true, false);
}

/* The app's Updates of the thread: a message come, bubbles gone */

static void new_bubble(void)
{
  static pnut_ui_update_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = SCREEN;
  in.which_change = PNUT_UI_UPDATE_REQUEST_BUBBLE_TAG;
  in.change.bubble.id = 2;
  strcpy(in.change.bubble.text, "On my way");
  app_send_update(&g_app, &in);
}

static void remove_bubble(uint32_t id)
{
  static pnut_ui_update_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = SCREEN;
  in.which_change = PNUT_UI_UPDATE_REQUEST_REMOVED_TAG;
  in.change.removed = id;
  app_send_update(&g_app, &in);
}

static void remove_newest(void)
{
  remove_bubble(2);
}

static void remove_oldest(void)
{
  remove_bubble(1);
}

static uint8_t g_focus_moved;
static uint8_t g_focus_updated;

static void look_moved(void)
{
  look();
  g_focus_moved = g_menu_focus;
}

static void look_updated(void)
{
  look();
  g_focus_updated = g_menu_focus;
}

static void test_views_typing(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_thread },
    { 300, look_typing },
    { 310, tap_title },
    { 400, look_typing },
    { 410, down },
    { 420, look_moved },
    { 430, back },
    { 500, look_typing },
    { 510, tap_title },
    { 520, new_bubble },
    { 600, look_typing },
    { 610, down },
    { 620, look_updated },
    { 630, backspace },
    { 700, look_typing },
    { 710, steer_up },
    { 720, tap_title },
    { 730, remove_newest },
    { 740, remove_oldest },
    { 800, look_typing },
    { 810, backspace },
    { 900, look_typing },
    { 910, show_form },
    { 1000, enter },
    { 1010, letter_x },
    { 1020, mark },
    { 1030, tap_title },
    { 1100, look_typing },
    { 1110, enter },
    { 1200, NULL },
  };

  FAR const pnut_ui_input_t *in;
  FAR const pnut_ui_text_t *text;

  reset();
  g_ntyping = 0;
  write_manifest(FAKE_NOTES, "phone", NTEMPLATES, g_all);
  run(steps, 32);

  assert_int_equal(g_ntyping, 8);
  assert_true(g_typing[0]);         /* The composer */
  assert_false(g_typing[1]);        /* The menu's keys */
  assert_int_equal(g_focus_moved, 2);
  assert_true(g_typing[2]);         /* The composer's again */

  /* A message come under the menu: the menu keeps the keys, S moves its
   * focus, Backspace closes it, and the composer has them again
   */

  assert_true(g_menus[3]);
  assert_false(g_typing[3]);
  assert_int_equal(g_focus_updated, 2);
  assert_false(g_menus[4]);
  assert_true(g_typing[4]);

  /* Opened on a bubble, both bubbles gone under it: the menu keeps the
   * keys, and as it closes the composer, focused now, has them
   */

  assert_true(g_menus[5]);
  assert_false(g_typing[5]);
  assert_false(g_menus[6]);
  assert_true(g_typing[6]);

  assert_false(g_typing[7]);        /* The Form's text committed */
  assert_int_equal(app_texts(&g_app, g_from, false, &text), 1);
  assert_int_equal(text->row, 1);
  assert_string_equal(text->text, "x");
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_VIEW_CHOSEN, &in), 0);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_views_title, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_views_close, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_views_options, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_views_letter, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_views_empty, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_views_invalid, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_views_update, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_views_sheet, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_views_typing, fake_setup,
                                    fake_teardown),
  };

  return cmocka_run_group_tests_name("ui_views", tests, NULL, NULL);
}
