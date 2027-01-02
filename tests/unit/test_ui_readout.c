/****************************************************************************
 * pnut-os/tests/unit/test_ui_readout.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Readout template (RFC 0037, #142), as the canvas draws it: the
 * calculator's (CA1) and the dialler's (PH1), shown by a fake app on the
 * Q20's keyboard; its typed line, the keys' printed symbols, the events it
 * sends.  Made-up numbers and names only.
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
#include "icons.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CALC        7             /* The screens' ids */
#define DIAL        8
#define SHEET       9
#define OPT_CLEAR   1
#define OPT_ROUND   2

#define ROW_CALL    11            /* The dialler's rows */
#define ROW_ADA     12
#define ROW_BEN     13
#define ROW_CY      14

/* CA1's touch keys: the second row's centre, the first's; a column's */

#define KEYS_Y1     231
#define KEYS_Y2     265
#define KEY_X(i)    (34 + (i) * 57)

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_all[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_READOUT,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM
};

/* What a step saw, kept while the loop runs */

static int g_from;
static char g_typed[200];
static char g_shown[200];
static bool g_typing;
static bool g_line;
static int g_focus;
static int g_fit;
static int g_lines;               /* History lines shown */
static bool g_newest;             /* ... the newest among them */
static bool g_home;
static bool g_note;               /* The small line shown */
static bool g_cut;                /* The typed line shows its end only */
static FAR const lv_font_t *g_font;
static FAR const lv_font_t *g_typed_font;
static bool g_seen[8];

/* What the next Show gives */

static bool g_live;
static bool g_off;
static uint32_t g_max;
static char g_given[200];
static FAR const char *g_first;   /* The oldest sum; NULL: a product */
static bool g_views;              /* The dialler's header views */
static char g_closed[200];        /* The line once the menu closed */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR struct tpl_readout_s *readout(void)
{
  return &((FAR struct app_scr_s *)ui_top(&g_ui)->state)->t.readout;
}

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

static void key_set(FAR pnut_ui_readout_key_t *k, FAR const char *label,
                    FAR const char *printed, bool enter)
{
  strlcpy(k->label, label, sizeof(k->label));
  strlcpy(k->printed, printed, sizeof(k->printed));
  k->enter = enter;
}

/* CA1's touch row: ( ) % / x - + = */

static void calc_keys(FAR pnut_ui_readout_t *r)
{
  r->keys_count = 8;
  key_set(&r->keys[0], "(", "", false);
  key_set(&r->keys[1], ")", "", false);
  key_set(&r->keys[2], "%", "", false);
  key_set(&r->keys[3], "\xc3\xb7", "/", false);
  key_set(&r->keys[4], "\xc3\x97", "*", false);
  key_set(&r->keys[5], "\xe2\x88\x92", "-", false);
  key_set(&r->keys[6], "+", "", false);
  key_set(&r->keys[7], "=", "", true);
}

static void line_set(FAR pnut_ui_readout_line_t *l, FAR const char *left,
                     FAR const char *right)
{
  strlcpy(l->left, left, sizeof(l->left));
  strlcpy(l->right, right, sizeof(l->right));
}

/* Calculator's screen: CA1 with its history, or as first opened */

static void calc_show(int lines, FAR const char *result,
                      FAR const char *note, FAR const char *hint)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_readout_t *r = &in.content.readout;
  int i;

  memset(&in, 0, sizeof(in));
  in.screen = CALC;
  strcpy(in.title, "Calculator");
  strcpy(in.middle, "=");
  in.middle_off = g_off;
  in.options_count = 2;
  in.options[0].id = OPT_CLEAR;
  strcpy(in.options[0].label, "Clear history");
  strcpy(in.options[0].letter, "h");
  in.options[1].id = OPT_ROUND;
  strcpy(in.options[1].label, "Round to 2 places");
  strcpy(in.options[1].letter, "r");
  in.which_content = PNUT_UI_SHOW_REQUEST_READOUT_TAG;
  r->lines_count = lines;
  for (i = 0; i < lines; i++)
    {
      line_set(&r->lines[i], i == 0 && g_first != NULL ? g_first :
               "2 \xc3\x97 14,90", "= 29,80");
    }

  if (lines >= 2)
    {
      line_set(&r->lines[lines - 1], "29,80 + 18", "= 47,80");
    }

  strlcpy(r->typed, g_given, sizeof(r->typed));
  strcpy(r->accept, "0123456789.,()+");
  r->max = g_max;
  r->live = g_live;
  r->has_result = true;
  strlcpy(r->result, result, sizeof(r->result));
  strlcpy(r->note, note, sizeof(r->note));
  strlcpy(r->hint, hint, sizeof(r->hint));
  strcpy(r->tag, "PL \xc2\xb7 1,5");
  calc_keys(r);
  app_send_show(&g_app, &in);
}

/* CA1, its oldest sum with the minus of its own touch key */

static void show_calc(void)
{
  g_first = "2 \xc3\x97 16 \xe2\x88\x92 2,20";
  calc_show(2, "= 15,9333", "", "");
}

static void show_first(void)
{
  calc_show(0, "0", "", "Letter keys type digits \xc2\xb7 Enter is =");
}

static void show_error(void)
{
  calc_show(2, "", "Can't divide by 0", "");
}

static void show_full(void)
{
  calc_show(6, "= 15,9333333333", "", "");
}

static void dial_row(FAR pnut_ui_row_t *row, uint32_t id,
                     FAR const char *lead, bool initials,
                     FAR const char *title, FAR const char *detail)
{
  memset(row, 0, sizeof(*row));
  row->id = id;
  strlcpy(row->lead, lead, sizeof(row->lead));
  row->initials = initials;
  strlcpy(row->title, title, sizeof(row->title));
  strlcpy(row->detail, detail, sizeof(row->detail));
}

/* Phone's Dial, as PH1: the number, the Call row, matching contacts */

static void dial_show(int rows, uint32_t focus)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_readout_t *r = &in.content.readout;

  memset(&in, 0, sizeof(in));
  in.screen = DIAL;
  in.focus = focus;
  strcpy(in.title, "Dial");
  strcpy(in.middle_icon, "phone");
  in.which_content = PNUT_UI_SHOW_REQUEST_READOUT_TAG;
  strcpy(r->typed, "+1000555");
  strcpy(r->accept, "0123456789*#+");
  r->max = 32;
  r->live = true;
  r->rows_count = rows;
  dial_row(&r->rows[0], ROW_CALL, "phone", false, "Call +1000555",
           "Number as typed");
  dial_row(&r->rows[1], ROW_ADA, "AE", true, "Ada Example",
           "mobile \xc2\xb7 +1 000 555 0100");
  dial_row(&r->rows[2], ROW_BEN, "BE", true, "Ben Example",
           "work \xc2\xb7 +1 000 555 0123");
  dial_row(&r->rows[3], ROW_CY, "CE", true, "Cy Example",
           "home \xc2\xb7 +1 000 555 0199");
  strcpy(r->hint, "Letter keys type their digit. Sym searches contacts "
         "by name.");
  if (g_views)
    {
      in.has_views = true;
      in.views.views_count = 3;
      in.views.views[0].id = 1;
      strcpy(in.views.views[0].label, "Dial");
      strcpy(in.views.views[0].icon, "phone");
      in.views.views[1].id = 2;
      strcpy(in.views.views[1].label, "Recent");
      strcpy(in.views.views[1].icon, "clock");
      in.views.views[2].id = 3;
      strcpy(in.views.views[2].label, "Contacts");
      strcpy(in.views.views[2].icon, "contacts");
      in.views.view = 1;
    }

  app_send_show(&g_app, &in);
}

static void show_dial(void)
{
  dial_show(3, 0);
}

static void connect_app(void)
{
  input_set_layout(&g_input, "blackberry-q20");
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
  FAR struct tpl_readout_s *t = readout();
  int i;

  strlcpy(g_typed, t->typed, sizeof(g_typed));
  strlcpy(g_shown, lv_label_get_text(t->text), sizeof(g_shown));
  g_typing = ui_top(&g_ui)->typing;
  g_line   = g_input.state.line;
  g_focus  = t->focus;
  g_fit    = t->fit;
  g_note   = !lv_obj_has_flag(t->note, LV_OBJ_FLAG_HIDDEN);
  g_cut    = strncmp(g_shown, "\xe2\x80\xa6", 3) == 0;
  g_font   = t->result != NULL ?
             lv_obj_get_style_text_font(t->result, 0) : NULL;
  g_typed_font = lv_obj_get_style_text_font(t->text, 0);
  g_lines  = 0;
  for (i = 0; i < TPL_READOUT_LINES && t->lines[i] != NULL; i++)
    {
      if (!lv_obj_has_flag(t->lines[i], LV_OBJ_FLAG_HIDDEN))
        {
          g_lines++;
          g_newest = i + 1 == TPL_READOUT_LINES ||
                     t->lines[i + 1] == NULL;
        }
    }
}

static void type(FAR const char *text)
{
  for (; *text != '\0'; text++)
    {
      key((unsigned char)*text, false);
    }
}

static void enter(void)
{
  key(KEYMAP_ENTER, true);
}

static void del(void)
{
  key(KEYMAP_BACKSPACE, true);
}

/* Alt and Backspace tapped */

static void clear(void)
{
  input_key(&g_input, KEYMAP_ALT, true, true);
  key(KEYMAP_BACKSPACE, true);
  input_key(&g_input, KEYMAP_ALT, true, false);
}

/* Find held and a steering letter */

static void steer(uint32_t letter)
{
  input_key(&g_input, KEYMAP_FIND, true, true);
  key(letter, false);
  input_key(&g_input, KEYMAP_FIND, true, false);
}

static int setup(void **state)
{
  fake_setup(state);
  g_from = 0;
  g_typed[0] = '\0';
  g_shown[0] = '\0';
  g_given[0] = '\0';
  g_typing = false;
  g_line = false;
  g_focus = -2;
  g_fit = -1;
  g_lines = -1;
  g_newest = false;
  g_home = false;
  g_note = false;
  g_cut = false;
  g_font = NULL;
  g_typed_font = NULL;
  g_live = false;
  g_off = false;
  g_max = 0;
  g_first = NULL;
  g_views = false;
  memset(g_seen, 0, sizeof(g_seen));
  g_manifest_name = "Calculator";
  write_manifest(FAKE_NOTES, "calculator", 2, g_all);
  return 0;
}

static int teardown(void **state)
{
  return fake_teardown(state);
}

/****************************************************************************
 * Name: test_readout_calc
 *
 * Description:
 *   CA1: the history over the hairline, its minus as the touch key's,
 *   not its bytes; the typed line at the right, the large line, the touch
 *   row with = inverted, the language and separator at the header's
 *   right; the line has the keys, as a Readout's.
 ****************************************************************************/

static void calc_look(void)
{
  look();
  g_seen[0] = shows("2 \xc3\x97 16 \xe2\x88\x92 2,20") &&
              shows("= 29,80");
  g_seen[1] = shows("29,80 + 18") && shows("= 47,80");
  g_seen[2] = shows("= 15,9333");
  g_seen[3] = shows("PL \xc2\xb7 1,5");
  g_seen[4] = shows("\xc3\xb7") && shows("\xe2\x88\x92") && shows("%");
  g_seen[5] = shows("Options") && shows("=");
  save("app-readout");
}

static void test_readout_calc(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_calc },
    { 400, calc_look },
    { 450, NULL },
  };

  int i;

  strcpy(g_given, "47,80 \xc3\xb7 3");
  run(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  for (i = 0; i < 6; i++)
    {
      assert_true(g_seen[i]);
    }

  assert_string_equal(g_typed, "47,80 \xc3\xb7 3");
  assert_string_equal(g_shown, "47,80 \xc3\xb7 3");
  assert_true(g_typing);
  assert_true(g_line);
  assert_int_equal(g_focus, -1);          /* No rows */
  assert_int_equal(g_lines, 2);
  assert_ptr_equal(g_font, &g_ui_big);
}

/****************************************************************************
 * Name: test_readout_first
 *
 * Description:
 *   Calculator first opened (calculator.md's missing design): no history,
 *   the large line 0, the hint above the keys.
 ****************************************************************************/

static void first_look(void)
{
  look();
  g_seen[0] = shows("0");
  g_seen[1] = shows("Letter keys type digits \xc2\xb7 Enter is =");
  save("app-readout-first");
}

static void test_readout_first(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_first },
    { 400, first_look },
    { 450, NULL },
  };

  run(steps, 5);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_int_equal(g_lines, 0);
  assert_string_equal(g_typed, "");
}

/****************************************************************************
 * Name: test_readout_printed
 *
 * Description:
 *   Letter keys type what the Q20 prints on them with no Alt; a symbol a
 *   touch key names types its label (/ is the divide sign, * times, -
 *   minus); one the line does not accept is nothing (#, _, @, a space);
 *   0 types 0; a digit typed as one (Alt held, the driver's) stays itself.
 *   Delete takes a whole character off; a touch key types its label.
 ****************************************************************************/

static void printed_type(void)
{
  type("wgeariz");              /* 1 / 2 * 3 - 7 */
  type("otynm");                /* + ( ) , . */
  type("qup ");                 /* # _ @ space: not taken */
  type("05");
}

static void printed_look(void)
{
  look();
  del();
  del();
  del();                         /* The ".", the "5", the "0" */
}

static char g_typed2[200];

static void printed_after(void)
{
  look();
  strlcpy(g_typed2, g_typed, sizeof(g_typed2));
  tap(KEY_X(2), KEYS_Y1);         /* % */
  tap(KEY_X(1), KEYS_Y1);         /* ) */
}

static void test_readout_printed(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_first },
    { 300, printed_type },
    { 400, printed_look },
    { 500, printed_after },
    { 600, look },
    { 650, NULL },
  };

  run(steps, 8);
  assert_string_equal(g_typed2, "1\xc3\xb7" "2\xc3\x97" "3\xe2\x88\x92"
                               "7+(),");
  assert_string_equal(g_typed, "1\xc3\xb7" "2\xc3\x97" "3\xe2\x88\x92"
                               "7+(),%)");
  assert_string_equal(g_shown, g_typed);
}

/****************************************************************************
 * Name: test_readout_submit
 *
 * Description:
 *   Enter, the primary action's softkey and the = key submit the line as
 *   it stands, never live, with no row; an empty line is not submitted,
 *   nor any while the primary action is off.
 ****************************************************************************/

static void submit_empty(void)
{
  mark();
  enter();
}

static void submit_keys(void)
{
  type("wa");                     /* 1 * */
  enter();
  type("e");
  tap(120, 304);                  /* The middle softkey */
  type("r");
  tap(KEY_X(3), KEYS_Y2);         /* = */
}

static void test_readout_submit(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_first },
    { 300, submit_empty },
    { 400, submit_keys },
    { 500, NULL },
  };

  static const struct step_s off[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_first },
    { 300, mark },
    { 310, submit_keys },
    { 500, NULL },
  };

  FAR const pnut_ui_text_t *t;

  run(steps, 6);
  assert_int_equal(app_texts(&g_app, g_from, false, &t), 3);
  assert_string_equal(t->text, "1\xc3\x97" "23");
  assert_int_equal(t->row, 0);
  assert_int_equal(t->screen, CALC);
  assert_true(t->submitted);
  assert_int_equal(app_texts(&g_app, g_from, true, &t), 0);

  teardown(state);
  setup(state);
  g_off = true;
  run(off, 6);
  assert_int_equal(app_texts(&g_app, g_from, false, &t), 0);
}

/****************************************************************************
 * Name: test_readout_clear
 *
 * Description:
 *   Alt and Backspace tapped clears the line; held, it goes Home, the app
 *   kept behind.  Backspace alone deletes.
 ****************************************************************************/

static void clear_type(void)
{
  type("wer");
  del();
  clear();
}

static void hold_home(void)
{
  look();
  type("w");
  input_key(&g_input, KEYMAP_ALT, true, true);
  input_key(&g_input, KEYMAP_BACKSPACE, true, true);
}

static void hold_home_release(void)
{
  input_key(&g_input, KEYMAP_BACKSPACE, true, false);
  input_key(&g_input, KEYMAP_ALT, true, false);
  g_home = ui_top(&g_ui)->cls == &g_scr_home;
}

static void test_readout_clear(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_first },
    { 300, clear_type },
    { 400, hold_home },
    { 1100, hold_home_release },
    { 1200, NULL },
  };

  run(steps, 7);
  assert_string_equal(g_typed, "");
  assert_true(g_home);
}

/****************************************************************************
 * Name: test_readout_live
 *
 * Description:
 *   A live line echoes its text at most every 0.5 s, never at every key;
 *   the line submitted is the line as it stands, though no echo told it.
 ****************************************************************************/

static void live_abc(void)
{
  type("wer");                    /* 1 2 3 */
}

static void live_d(void)
{
  type("s");                      /* 4 */
}

static void live_submit(void)
{
  type("d");                      /* 5, then at once Enter */
  enter();
}

static void test_readout_live(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_first },
    { 300, mark },
    { 310, live_abc },
    { 1000, live_d },
    { 1500, live_submit },
    { 2200, NULL },
  };

  FAR const pnut_ui_text_t *t;

  g_live = true;
  run(steps, 8);
  assert_int_equal(app_texts(&g_app, g_from, true, &t), 2);
  assert_string_equal(t->text, "1234");  /* The submit owed no echo */
  assert_int_equal(app_texts(&g_app, g_from, false, &t), 1);
  assert_string_equal(t->text, "12345");
}

/****************************************************************************
 * Name: test_readout_echo_drops
 *
 * Description:
 *   An echo that takes its app off (its events wait, HOST_EVENTS of them)
 *   leaves no timer on the screen that went: none fires on it after.
 ****************************************************************************/

static FAR void *g_screen;        /* The Readout, while it was on top */
static int g_waiting;             /* Events waiting before the echo */
static int g_ended;               /* ... and the app's end then */
static bool g_armed;              /* A timer armed on the screen gone */

static void open_two(void)
{
  app_open(&g_app, NULL, 2);
}

/* Enter until the app's events wait, as many as the host keeps */

static void fill(void)
{
  FAR struct host_app_s *app = host_app(&g_ui.host);
  int i;

  for (i = 0; i < 2 * HOST_EVENTS && app->count < HOST_EVENTS; i++)
    {
      enter();
    }

  g_screen  = ui_top(&g_ui);
  g_waiting = app->count;
  g_ended   = g_app.ended;
  type("w");                      /* 1, echoed 0.5 s on: one too many */
}

static void armed_look(void)
{
  FAR struct pnut_timer_s *timer;

  g_armed = false;
  for (timer = g_loop->armed; timer != NULL; timer = timer->next)
    {
      g_armed |= timer->arg == g_screen;
    }
}

static void test_readout_echo_drops(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_two },
    { 200, show_dial },
    { 300, fill },
    { 1050, armed_look },         /* The echo was due at 800 */
    { 1900, NULL },
  };

  g_manifest_name = "Phone";
  write_manifest(FAKE_NOTES, "phone", 2, g_all);
  run(steps, 6);
  assert_int_equal(g_waiting, HOST_EVENTS);
  assert_int_equal(g_ended, -1);
  assert_int_equal(g_app.ended, PNUT_STATUS_BUSY);
  assert_false(g_armed);
}

/****************************************************************************
 * Name: test_readout_error
 *
 * Description:
 *   Can't calculate (calculator.md's missing design): the large line
 *   empty, the sum kept to fix, the small line under it saying why; the
 *   next key takes the small line off.
 ****************************************************************************/

static void error_look(void)
{
  look();
  g_seen[0] = g_note && shows("Can't divide by 0");
  save("app-readout-error");
  type("w");
}

static void test_readout_error(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_error },
    { 400, error_look },
    { 500, look },
    { 550, NULL },
  };

  strcpy(g_given, "47,80 \xc3\xb7 0");
  run(steps, 6);
  assert_true(g_seen[0]);
  assert_false(g_note);
  assert_string_equal(g_typed, "47,80 \xc3\xb7 01");
}

/****************************************************************************
 * Name: test_readout_long
 *
 * Description:
 *   A sum as long as the line holds (64 characters) shows its end, the
 *   caret in view; one more key is refused.  The result in big, which
 *   holds it whole (test_readout_fit steps it down).  Six lines of history
 *   over the keys: the newest that fit.
 ****************************************************************************/

static void long_look(void)
{
  look();
  save("app-readout-long");
  type("w");
}

static void test_readout_long(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_full },
    { 400, long_look },
    { 500, look },
    { 550, NULL },
  };

  int i;

  for (i = 0; i < 64; i++)
    {
      g_given[i] = "1234567890+"[i % 11];
    }

  g_given[64] = '\0';
  run(steps, 6);
  assert_int_equal(strlen(g_typed), 64);  /* The 65th refused */
  assert_true(g_cut);                     /* "...", then the end */
  assert_true(strlen(g_shown) > 3 && strlen(g_shown) < 64);
  assert_string_equal(g_shown + 3,
                      g_typed + strlen(g_typed) - (strlen(g_shown) - 3));
  assert_ptr_equal(g_font, &g_ui_big);
  assert_true(g_lines > 0 && g_lines < 6);
  assert_true(g_newest);
}

/****************************************************************************
 * Name: test_readout_fit
 *
 * Description:
 *   The large line in the largest of its fonts that holds it whole, as
 *   the Calc board draws it: big (26 px), else large's bold (16), else
 *   the text's bold (13), in which one too wide still shows its end after
 *   an ellipsis (the result's 32 bytes of 9s: 222 px, the room 220).
 ****************************************************************************/

static FAR const char *g_result;
static char g_result_shown[UI_TEXT_MAX];

static void show_result(void)
{
  calc_show(2, g_result, "", "");
}

static void result_look(void)
{
  look();
  strlcpy(g_result_shown, lv_label_get_text(readout()->result),
          sizeof(g_result_shown));
}

static void test_readout_fit(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_result },
    { 400, result_look },
    { 450, NULL },
  };

  static const char wide[] = "= 999999999999999999999999999999";

  strcpy(g_given, "47,80 \xc3\xb7 3");
  g_result = "= 15,9333333333";
  run(steps, 5);
  assert_ptr_equal(g_font, &g_ui_big);
  assert_string_equal(g_result_shown, g_result);

  g_result = "= 15,933333333333";
  run(steps, 5);
  assert_ptr_equal(g_font, &g_ui_large_bold);
  assert_string_equal(g_result_shown, g_result);

  g_result = "= 1 234 567 890 123 456 789,93";
  run(steps, 5);
  assert_ptr_equal(g_font, &g_ui_text_bold);
  assert_string_equal(g_result_shown, g_result);

  g_result = wide;
  run(steps, 5);
  assert_ptr_equal(g_font, &g_ui_text_bold);
  assert_memory_equal(g_result_shown, "\xe2\x80\xa6", 3);
  assert_string_equal(g_result_shown + strlen(g_result_shown) - 9,
                      wide + strlen(wide) - 9);
}

/****************************************************************************
 * Name: test_readout_max
 *
 * Description:
 *   The line holds the app's most characters: a character of several
 *   bytes counts once.
 ****************************************************************************/

static void max_type(void)
{
  type("wawaw");                  /* 1 * 1 * 1: five characters */
  type("e");                      /* Refused */
}

static void test_readout_max(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_first },
    { 300, max_type },
    { 400, look },
    { 450, NULL },
  };

  g_max = 5;
  run(steps, 6);
  assert_string_equal(g_typed, "1\xc3\x97" "1\xc3\x97" "1");
}

/****************************************************************************
 * Name: test_readout_dial
 *
 * Description:
 *   PH1: the number large at the top, the Call row focused, contacts
 *   under it, the hint at the foot, the call icon on the primary action.
 *   Letter keys type digits, and #, * and +; Find and S move the focus;
 *   Enter submits the number with the row focused; a tap on a row submits
 *   with it.
 ****************************************************************************/

static void dial_look(void)
{
  look();
  g_seen[0] = shows("Call +1000555") && shows("Number as typed");
  g_seen[1] = shows("Ada Example") && shows("AE");
  g_seen[2] = shows("Letter keys type their digit. Sym searches contacts "
                    "by name.");
  g_seen[3] = shows(UI_ICON_PHONE);
  save("app-readout-dial");
}

static void dial_keys(void)
{
  mark();
  type("qao");                    /* # * + */
  steer('s');
  enter();
}

static void dial_tap(void)
{
  look();
  tap(120, BLOCK_HEADER_H + 48 + 2 * BLOCK_ROW_H + BLOCK_ROW_H / 2);
}

static void test_readout_dial(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_dial },
    { 400, dial_look },
    { 500, dial_keys },
    { 600, dial_tap },
    { 700, NULL },
  };

  FAR const pnut_ui_text_t *t;

  g_manifest_name = "Phone";
  write_manifest(FAKE_NOTES, "phone", 2, g_all);
  run(steps, 7);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_true(g_seen[3]);
  assert_string_equal(g_typed, "+1000555#*+");
  assert_int_equal(g_focus, 1);
  assert_int_equal(app_texts(&g_app, g_from, false, &t), 2);
  assert_int_equal(t->row, ROW_BEN);
  assert_string_equal(t->text, "+1000555#*+");
  assert_int_equal(g_app.events[g_from].which_kind,
                   PNUT_UI_EVENT_TEXT_TAG);
}

/****************************************************************************
 * Name: test_readout_dial_font
 *
 * Description:
 *   PH1's typed line as the boards draw it: a number in Numerals S
 *   (Proto-Dialer), the caret as tall as its digits; one too long for
 *   them in big, its end after an ellipsis; a code with a * or # in big
 *   (Phone-USSD-Dial), which the Numerals lack.
 ****************************************************************************/

static int32_t caret_h(void)
{
  FAR struct tpl_readout_s *t = readout();

  lv_obj_update_layout(t->line);
  return lv_obj_get_height(t->caret);
}

static void dial_font_number(void)
{
  look();
  g_seen[0] = g_typed_font == &g_ui_num_s && !g_cut &&
              strcmp(g_shown, "+1000555") == 0 &&
              caret_h() == lv_font_get_line_height(&g_ui_num_s) -
                           g_ui_num_s.base_line;
  type("wwwwwwww");
}

static void dial_font_longer(void)
{
  look();
  g_seen[1] = g_typed_font == &g_ui_num_s && !g_cut &&
              strcmp(g_shown, "+100055511111111") == 0;
  type("wwwwwwww");
}

static void dial_font_long(void)
{
  look();
  g_seen[2] = g_typed_font == &g_ui_big && g_cut &&
              caret_h() == lv_font_get_line_height(&g_ui_big) -
                           g_ui_big.base_line;
  save("app-readout-dial-long");
}

static void dial_font_code(void)
{
  type("a");                      /* * */
}

static void dial_font_code_look(void)
{
  look();
  g_seen[3] = g_typed_font == &g_ui_big &&
              strcmp(g_shown, "+1000555*") == 0;
}

static void test_readout_dial_font(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_dial },
    { 400, dial_font_number },
    { 500, dial_font_longer },
    { 600, dial_font_long },
    { 700, NULL },
  };

  static const struct step_s code[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_dial },
    { 400, dial_font_code },
    { 500, dial_font_code_look },
    { 600, NULL },
  };

  g_manifest_name = "Phone";
  write_manifest(FAKE_NOTES, "phone", 2, g_all);
  run(steps, 7);
  assert_true(g_seen[0]);                 /* A number: Numerals S */
  assert_true(g_seen[1]);                 /* Longer, still fits */
  assert_true(g_seen[2]);                 /* Too long: big, cut */
  assert_string_equal(g_typed, "+1000555" "1111111111111111");

  run(code, 6);
  assert_true(g_seen[3]);                 /* A code: big */
}

/****************************************************************************
 * Name: test_readout_dial_full
 *
 * Description:
 *   Four rows and the hint: the rows that fit whole show, the focus stays
 *   among them; Show's focus names a row by its id.
 ****************************************************************************/

static void show_dial_full(void)
{
  dial_show(4, ROW_BEN);
}

static void full_look(void)
{
  look();
  save("app-readout-dial-full");
  steer('s');
  steer('s');
}

static void test_readout_dial_full(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_dial_full },
    { 400, full_look },
    { 500, look },
    { 550, NULL },
  };

  g_manifest_name = "Phone";
  write_manifest(FAKE_NOTES, "phone", 2, g_all);
  run(steps, 6);
  assert_int_equal(g_fit, 3);
  assert_int_equal(g_focus, 2);           /* Ben, the last that fits */
}

/****************************************************************************
 * Name: test_readout_grouped
 *
 * Description:
 *   PH1's number in threes ("601 234 5"; Phone-Spec, numbers grouped),
 *   the app asking it: drawn so only, typed, deleted, echoed and submitted
 *   as the digits are; a line with a + is drawn as typed.
 ****************************************************************************/

static char g_shown1[200];        /* As shown: given, typed, deleted */
static char g_shown2[200];
static char g_echo[200];          /* The live echo */

/* Phone's Dial with a number of digits alone, grouped; rows to match */

static void grouped_readout(FAR pnut_ui_readout_t *r,
                            FAR const char *call)
{
  strcpy(r->accept, "0123456789*#+");
  r->max = 32;
  r->live = true;
  r->group = true;
  r->rows_count = 2;
  dial_row(&r->rows[0], ROW_CALL, "phone", false, call, "Number as typed");
  dial_row(&r->rows[1], ROW_ADA, "AE", true, "Ada Example",
           "mobile \xc2\xb7 555 010 100");
  strcpy(r->hint, "Letter keys type their digit. Sym searches contacts "
         "by name.");
}

static void show_grouped(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = DIAL;
  strcpy(in.title, "Dial");
  strcpy(in.middle_icon, "phone");
  in.which_content = PNUT_UI_SHOW_REQUEST_READOUT_TAG;
  grouped_readout(&in.content.readout, "Call 555 010");
  strcpy(in.content.readout.typed, "555010");
  app_send_show(&g_app, &in);
}

static void grouped_type(void)
{
  look();
  strlcpy(g_shown1, g_shown, sizeof(g_shown1));
  mark();
  type("w");                      /* 1, echoed at 800 */
}

/* The app's answer to the echo: the rows for the number */

static void grouped_rows(void)
{
  static pnut_ui_update_request_t in;
  FAR const pnut_ui_text_t *t;

  if (app_texts(&g_app, g_from, true, &t) > 0)
    {
      strlcpy(g_echo, t->text, sizeof(g_echo));
    }

  memset(&in, 0, sizeof(in));
  in.screen = DIAL;
  in.which_change = PNUT_UI_UPDATE_REQUEST_READOUT_TAG;
  grouped_readout(&in.change.readout, "Call 555 010 1");
  app_send_update(&g_app, &in);
}

static void grouped_look(void)
{
  look();
  strlcpy(g_shown2, g_shown, sizeof(g_shown2));
  g_seen[0] = shows("Call 555 010 1");
  save("app-readout-dial-grouped");
  del();
}

static void grouped_enter(void)
{
  look();
  mark();
  enter();
}

static void grouped_plus(void)
{
  static pnut_ui_update_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = DIAL;
  in.which_change = PNUT_UI_UPDATE_REQUEST_TYPED_TAG;
  strcpy(in.change.typed, "+10005550100");
  app_send_update(&g_app, &in);
}

static void test_readout_grouped(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_grouped },
    { 300, grouped_type },
    { 1050, grouped_rows },
    { 1150, grouped_look },
    { 1250, grouped_enter },
    { 1350, grouped_plus },
    { 1450, look },
    { 1500, NULL },
  };

  FAR const pnut_ui_text_t *t;

  g_manifest_name = "Phone";
  write_manifest(FAKE_NOTES, "phone", 2, g_all);
  run(steps, 10);
  assert_string_equal(g_shown1, "555 010");
  assert_string_equal(g_echo, "5550101");
  assert_string_equal(g_shown2, "555 010 1");
  assert_true(g_seen[0]);
  assert_int_equal(app_texts(&g_app, g_from, false, &t), 1);
  assert_string_equal(t->text, "555010");  /* Deleted: a digit */
  assert_int_equal(t->row, ROW_CALL);
  assert_string_equal(g_typed, "+10005550100");
  assert_string_equal(g_shown, "+10005550100");
}

/****************************************************************************
 * Name: test_readout_update
 *
 * Description:
 *   An Update replaces all but the typed line, the focus kept on the same
 *   row by its id; the typed line replaced alone; rows of one id refused.
 ****************************************************************************/

static int g_status1;

static void update_readout(void)
{
  static pnut_ui_update_request_t in;
  FAR pnut_ui_readout_t *r = &in.change.readout;

  type("w");                      /* The line: +10005551 */
  steer('s');                     /* Ada */
  memset(&in, 0, sizeof(in));
  in.screen = DIAL;
  in.which_change = PNUT_UI_UPDATE_REQUEST_READOUT_TAG;
  strcpy(r->accept, "0123456789*#+");
  r->rows_count = 2;
  dial_row(&r->rows[0], ROW_ADA, "AE", true, "Ada Example", "mobile");
  dial_row(&r->rows[1], ROW_CALL, "phone", false, "Call +10005551", "");
  app_send_update(&g_app, &in);
}

static void update_look(void)
{
  look();
  g_seen[0] = shows("Call +10005551") && !shows("Ben Example");
  g_status1 = g_app.status;
}

static void update_typed(void)
{
  static pnut_ui_update_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = DIAL;
  in.which_change = PNUT_UI_UPDATE_REQUEST_TYPED_TAG;
  strcpy(in.change.typed, "+10005550100");
  app_send_update(&g_app, &in);
}

static char g_updated[200];

static void update_typed_look(void)
{
  look();
  strlcpy(g_updated, g_typed, sizeof(g_updated));
}

static void update_bad(void)
{
  static pnut_ui_update_request_t in;
  FAR pnut_ui_readout_t *r = &in.change.readout;

  memset(&in, 0, sizeof(in));
  in.screen = DIAL;
  in.which_change = PNUT_UI_UPDATE_REQUEST_READOUT_TAG;
  r->rows_count = 2;
  dial_row(&r->rows[0], ROW_ADA, "AE", true, "Ada Example", "");
  dial_row(&r->rows[1], ROW_ADA, "AE", true, "Ada Example", "");
  app_send_update(&g_app, &in);
}

static void test_readout_update(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_dial },
    { 300, update_readout },
    { 400, update_look },
    { 450, update_typed },
    { 550, update_typed_look },
    { 600, update_bad },
    { 700, NULL },
  };

  g_manifest_name = "Phone";
  write_manifest(FAKE_NOTES, "phone", 2, g_all);
  run(steps, 9);
  assert_int_equal(g_status1, PNUT_STATUS_OK);
  assert_true(g_seen[0]);
  assert_int_equal(g_focus, 0);           /* Ada, now first */
  assert_string_equal(g_updated, "+10005550100");
  assert_int_equal(g_app.status, PNUT_STATUS_INVALID);
}

/****************************************************************************
 * Name: test_readout_times
 *
 * Description:
 *   A row's value as a time, by the List's rule: its clock today, its
 *   weekday on one of the six days before, then its date.
 ****************************************************************************/

static char g_times_at[3][16];

static void show_times(void)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_readout_t *r = &in.content.readout;
  int i;

  memset(&in, 0, sizeof(in));
  in.screen = DIAL;
  strcpy(in.title, "Dial");
  in.which_content = PNUT_UI_SHOW_REQUEST_READOUT_TAG;
  r->rows_count = 3;
  dial_row(&r->rows[0], ROW_ADA, "AE", true, "Ada Example", "mobile");
  dial_row(&r->rows[1], ROW_BEN, "BE", true, "Ben Example", "work");
  dial_row(&r->rows[2], ROW_CY, "CE", true, "Cy Example", "home");
  for (i = 0; i < 3; i++)
    {
      r->rows[i].which_value = PNUT_UI_ROW_AT_TAG;
    }

  r->rows[0].value.at = FAKE_NOW - 15 * 60;
  r->rows[1].value.at = FAKE_NOW - 24 * 3600;
  r->rows[2].value.at = FAKE_NOW - 7 * 24 * 3600;
  app_send_show(&g_app, &in);
}

static void times_look(void)
{
  int i;

  for (i = 0; i < 3; i++)
    {
      strlcpy(g_times_at[i], block_row_value(readout()->rows[i]),
              sizeof(g_times_at[i]));
    }
}

static void test_readout_times(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_times },
    { 400, times_look },
    { 500, NULL },
  };

  g_manifest_name = "Phone";
  write_manifest(FAKE_NOTES, "phone", 2, g_all);
  run(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_string_equal(g_times_at[0], "13:52");   /* FAKE_NOW: 14:07 */
  assert_string_equal(g_times_at[1], "Mon");     /* ... a Tuesday */
  assert_string_equal(g_times_at[2], "15 Sep");
}

/****************************************************************************
 * Name: test_readout_hold
 *
 * Description:
 *   A row the app marks to be held (choice 2B, phone.md: Dial's Call row
 *   of 112): with it focused, Enter tapped, the primary action, Find and
 *   E submit nothing, nor does a tap on it.  A tap on a row not marked
 *   (Ada's ordinary number, which holds 112) submits the line with it at
 *   once, not held.  Enter held half a second submits it once, held, with
 *   the marked row focused, and nothing more when let go.  An edit takes
 *   the marks off until the app's next Update: Enter tapped submits again,
 *   not held.
 ****************************************************************************/

static int g_tapped;              /* Submitted by the keys that may not */
static int g_by_hold;             /* ... by Enter held, before let go */
static pnut_ui_text_t g_text;     /* The held submit */
static int g_by_ada;              /* ... by a tap on Ada's row */
static pnut_ui_text_t g_ada;
static char g_hint[200];

static void hold_readout(FAR pnut_ui_readout_t *r)
{
  strcpy(r->accept, "0123456789*#+");
  r->max = 32;
  r->live = true;
  r->group = true;
  r->hold_count = 1;
  r->hold[0] = ROW_CALL;
  r->rows_count = 2;
  dial_row(&r->rows[0], ROW_CALL, "phone", false, "Call 112",
           "Emergency number");
  dial_row(&r->rows[1], ROW_ADA, "AE", true, "Ada Example",
           "mobile \xc2\xb7 555 112 100");
  strcpy(r->hint, "Hold Enter to call.");
}

static void show_hold(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = DIAL;
  strcpy(in.title, "Dial");
  strcpy(in.middle_icon, "phone");
  in.which_content = PNUT_UI_SHOW_REQUEST_READOUT_TAG;
  hold_readout(&in.content.readout);
  strcpy(in.content.readout.typed, "112");
  app_send_show(&g_app, &in);
}

/* The keys that may not submit the Call row's line; what they sent is
 * counted a step later, once it has reached the app
 */

static void hold_tapped(void)
{
  g_seen[0] = shows("Hold Enter to call.");
  mark();
  enter();
  tap(120, 304);                  /* The middle softkey */
  steer('e');
}

static void hold_tap_ada(void)
{
  FAR const pnut_ui_text_t *t;

  g_tapped = app_texts(&g_app, g_from, false, &t);
  mark();
  tap(120, BLOCK_HEADER_H + 48 + BLOCK_ROW_H + BLOCK_ROW_H / 2);  /* Ada */
  look();
  g_seen[1] = g_focus == 1;
}

static void hold_tap_call(void)
{
  FAR const pnut_ui_text_t *t;

  g_by_ada = app_texts(&g_app, g_from, false, &t);
  if (t != NULL)
    {
      g_ada = *t;
    }

  mark();
  tap(120, BLOCK_HEADER_H + 48 + BLOCK_ROW_H / 2);   /* Call 112 */
  look();
  g_seen[2] = g_focus == 0;       /* Focused by the tap, not submitted */
}

static void hold_press(void)
{
  FAR const pnut_ui_text_t *t;

  g_tapped += app_texts(&g_app, g_from, false, &t);
  mark();
  input_key(&g_input, KEYMAP_ENTER, true, true);
}

static void hold_fired(void)
{
  FAR const pnut_ui_text_t *t;

  g_by_hold = app_texts(&g_app, g_from, false, &t);
  if (t != NULL)
    {
      g_text = *t;
    }

  input_key(&g_input, KEYMAP_ENTER, true, false);
}

/* Typed on: the ask off, though the app has not answered yet */

static void hold_edited(void)
{
  FAR const pnut_ui_text_t *t;

  g_lines = app_texts(&g_app, g_from, false, &t);
  mark();
  type("w");                      /* 1121 */
  enter();
}

static void test_readout_hold(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_hold },
    { 300, hold_tapped },
    { 400, hold_tap_ada },
    { 500, hold_tap_call },
    { 600, hold_press },                  /* Due at 1100 */
    { 1400, hold_fired },
    { 1500, hold_edited },
    { 1600, NULL },
  };

  FAR const pnut_ui_text_t *t;

  g_manifest_name = "Phone";
  write_manifest(FAKE_NOTES, "phone", 2, g_all);
  run(steps, 10);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_int_equal(g_tapped, 0);
  assert_int_equal(g_by_ada, 1);          /* Not marked: submitted */
  assert_false(g_ada.held);
  assert_true(g_ada.submitted);           /* By a tap on its row */
  assert_int_equal(g_ada.row, ROW_ADA);
  assert_string_equal(g_ada.text, "112");
  assert_int_equal(g_by_hold, 1);
  assert_true(g_text.held);
  assert_true(g_text.submitted);
  assert_int_equal(g_text.row, ROW_CALL);
  assert_string_equal(g_text.text, "112");
  assert_int_equal(g_text.screen, DIAL);
  assert_int_equal(g_lines, 1);           /* Let go: nothing more */
  assert_int_equal(app_texts(&g_app, g_from, false, &t), 1);
  assert_false(t->held);
  assert_string_equal(t->text, "1121");
}

/****************************************************************************
 * Name: test_readout_hold_any
 *
 * Description:
 *   A line the app does not ask to be held (the calculator's): Enter held
 *   submits it held all the same, once, the app free to take it as Enter;
 *   tapped, as ever.  Another key down before Enter is let go: Enter was
 *   tapped, submitted first, then the key typed.  Options over the line:
 *   Enter held chooses, as tapped.
 ****************************************************************************/

static void any_held(void)
{
  type("we");                     /* 12 */
  mark();
  input_key(&g_input, KEYMAP_ENTER, true, true);
}

static void any_released(void)
{
  FAR const pnut_ui_text_t *t;

  g_by_hold = app_texts(&g_app, g_from, false, &t);
  if (t != NULL)
    {
      g_text = *t;
    }

  input_key(&g_input, KEYMAP_ENTER, true, false);
}

static void any_rolled(void)
{
  FAR const pnut_ui_text_t *t;

  g_tapped = app_texts(&g_app, g_from, false, &t);
  mark();
  input_key(&g_input, KEYMAP_ENTER, true, true);
  input_key(&g_input, 'r', false, true);  /* 3, Enter still down */
  input_key(&g_input, KEYMAP_ENTER, true, false);
  input_key(&g_input, 'r', false, false);
  look();
}

static void any_options(void)
{
  FAR const pnut_ui_text_t *t;

  g_lines = app_texts(&g_app, g_from, false, &t);
  if (t != NULL)
    {
      strlcpy(g_hint, t->text, sizeof(g_hint));
      g_seen[0] = t->held;
    }

  mark();
  input_key(&g_input, KEYMAP_ALT, true, true);
  key(KEYMAP_ENTER, true);        /* The options */
  input_key(&g_input, KEYMAP_ALT, true, false);
  input_key(&g_input, KEYMAP_ENTER, true, true);
}

static void any_chosen(void)
{
  input_key(&g_input, KEYMAP_ENTER, true, false);
  g_seen[1] = ui_options_open(&g_ui);
}

static void test_readout_hold_any(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_first },
    { 300, any_held },
    { 1100, any_released },
    { 1200, any_rolled },
    { 1300, any_options },
    { 2100, any_chosen },
    { 2200, NULL },
  };

  FAR const pnut_ui_input_t *in;

  g_seen[0] = true;
  g_seen[1] = true;
  run(steps, 9);
  assert_int_equal(g_by_hold, 1);
  assert_true(g_text.held);
  assert_string_equal(g_text.text, "12");
  assert_int_equal(g_tapped, 1);          /* Let go: nothing more */
  assert_int_equal(g_lines, 1);           /* Enter, before the 3 */
  assert_string_equal(g_hint, "12");
  assert_false(g_seen[0]);
  assert_string_equal(g_typed, "123");
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, &in), 1);
  assert_int_equal(in->option, OPT_CLEAR);
  assert_false(g_seen[1]);
}

/****************************************************************************
 * Name: test_readout_hold_waiting
 *
 * Description:
 *   Dial's 112, Enter tapped while the loop was busy: its release still
 *   waits on the keyboard when the hold comes due.  Read first (Input's
 *   pending), it was a tap, and the line asks for Enter held: nothing is
 *   submitted, held or not, then or when the waiting key is gone.
 ****************************************************************************/

static bool g_let_go;             /* Enter's release waiting */

static void hold_waiting_read(FAR struct input_s *in)
{
  if (g_let_go)
    {
      g_let_go = false;
      input_key(in, KEYMAP_ENTER, true, false);
    }
}

static void hold_waiting_press(void)
{
  g_let_go = false;
  g_input.pending = hold_waiting_read;
  mark();
  input_key(&g_input, KEYMAP_ENTER, true, true);
}

static void hold_waiting_let_go(void)
{
  g_let_go = true;                /* Let go, not read yet */
}

static void hold_waiting_check(void)
{
  FAR const pnut_ui_text_t *t;

  g_by_hold = app_texts(&g_app, g_from, false, &t);
  g_seen[0] = g_let_go;
}

static void test_readout_hold_waiting(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_hold },
    { 300, hold_waiting_press },          /* Due at 800 */
    { 400, hold_waiting_let_go },
    { 1300, hold_waiting_check },
    { 1400, NULL },
  };

  g_manifest_name = "Phone";
  write_manifest(FAKE_NOTES, "phone", 2, g_all);
  g_by_hold = -1;
  g_seen[0] = true;
  run(steps, 7);
  assert_int_equal(g_by_hold, 0);
  assert_false(g_seen[0]);                /* Read when the hold was due */
}

/****************************************************************************
 * Name: test_readout_hold_f2
 *
 * Description:
 *   The middle softkey's key (F2) on Dial's marked Call row, as Enter
 *   (choice 2B: "Enter or the middle softkey held"): tapped, nothing is
 *   submitted; held half a second, the line is submitted held, once, with
 *   that row.  On a line with no row marked, F2 tapped submits it, as it
 *   is let go.
 ****************************************************************************/

static void f2_tapped(void)
{
  mark();
  key(KEYMAP_F2, true);
}

static void f2_press(void)
{
  FAR const pnut_ui_text_t *t;

  g_tapped = app_texts(&g_app, g_from, false, &t);
  mark();
  input_key(&g_input, KEYMAP_F2, true, true);
}

static void f2_fired(void)
{
  FAR const pnut_ui_text_t *t;

  g_by_hold = app_texts(&g_app, g_from, false, &t);
  if (t != NULL)
    {
      g_text = *t;
    }

  input_key(&g_input, KEYMAP_F2, true, false);
  mark();
  type("w");                      /* 1121: the marks off */
  key(KEYMAP_F2, true);
}

static void f2_after(void)
{
  FAR const pnut_ui_text_t *t;

  g_lines = app_texts(&g_app, g_from, false, &t);
  if (t != NULL)
    {
      g_ada = *t;
    }
}

static void test_readout_hold_f2(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_hold },
    { 300, f2_tapped },
    { 400, f2_press },                    /* Due at 900 */
    { 1200, f2_fired },
    { 1300, f2_after },
    { 1400, NULL },
  };

  g_manifest_name = "Phone";
  write_manifest(FAKE_NOTES, "phone", 2, g_all);
  run(steps, 8);
  assert_int_equal(g_tapped, 0);
  assert_int_equal(g_by_hold, 1);
  assert_true(g_text.held);
  assert_int_equal(g_text.row, ROW_CALL);
  assert_string_equal(g_text.text, "112");
  assert_int_equal(g_lines, 1);           /* Tapped, the marks off */
  assert_false(g_ada.held);
  assert_string_equal(g_ada.text, "1121");
}

/****************************************************************************
 * Name: test_readout_sheet
 *
 * Description:
 *   Options open over the line and a letter chooses one; a Confirm over it
 *   takes the keys (Enter confirms), the line none; once answered the line
 *   has them again, Alt and Backspace clearing it.
 ****************************************************************************/

static void sheet_options(void)
{
  mark();
  type("w");
  input_key(&g_input, KEYMAP_ALT, true, true);
  key(KEYMAP_ENTER, true);
  input_key(&g_input, KEYMAP_ALT, true, false);
  key('h', false);
}

static void sheet_confirm(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = SHEET;
  in.sheet = true;
  in.which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  strcpy(in.content.confirm.question, "Clear the history?");
  strcpy(in.content.confirm.confirm, "Clear");
  app_send_show(&g_app, &in);
}

static void sheet_look(void)
{
  g_seen[0] = ui_top(&g_ui)->typing || g_input.state.typing;
  g_seen[1] = g_input.state.line;
  enter();
}

static void sheet_after(void)
{
  look();
  type("e");
}

static void test_readout_sheet(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_first },
    { 300, sheet_options },
    { 400, sheet_confirm },
    { 500, sheet_look },
    { 600, sheet_after },
    { 700, look },
    { 750, NULL },
  };

  FAR const pnut_ui_input_t *in;

  run(steps, 9);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, &in), 1);
  assert_int_equal(in->option, OPT_CLEAR);
  assert_false(g_seen[0]);                /* The sheet's keys steer */
  assert_false(g_seen[1]);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_CONFIRMED, &in), 1);
  assert_int_equal(in->screen, SHEET);
  assert_true(g_typing);
  assert_true(g_line);
  assert_string_equal(g_typed, "12");
}

/****************************************************************************
 * Name: test_readout_options
 *
 * Description:
 *   Options over the line, whose letters come as letters: W and S move,
 *   E chooses, Q and Backspace close them; Backspace held on does not
 *   repeat into the line, which keeps what it had.
 ****************************************************************************/

static void options_open(void)
{
  input_key(&g_input, KEYMAP_ALT, true, true);
  key(KEYMAP_ENTER, true);
  input_key(&g_input, KEYMAP_ALT, true, false);
}

static void options_steer(void)
{
  mark();
  type("w");                      /* 1, in the line */
  options_open();
  type("sswe");                   /* Down, down (the last), up, choose */
}

static void options_close(void)
{
  options_open();
  type("q");
  g_seen[0] = ui_options_open(&g_ui);
  type("e");                      /* 2, in the line */
  options_open();
  input_key(&g_input, KEYMAP_BACKSPACE, true, true);
}

static void options_held(void)
{
  g_seen[1] = ui_options_open(&g_ui);
  input_key(&g_input, KEYMAP_BACKSPACE, true, false);
}

static void test_readout_options(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_first },
    { 300, options_steer },
    { 400, options_close },
    { 1200, options_held },
    { 1300, look },
    { 1350, NULL },
  };

  FAR const pnut_ui_input_t *in;

  g_seen[0] = true;
  g_seen[1] = true;
  run(steps, 8);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, &in), 1);
  assert_int_equal(in->option, OPT_CLEAR);
  assert_false(g_seen[0]);
  assert_false(g_seen[1]);
  assert_string_equal(g_typed, "12");
}

/****************************************************************************
 * Name: test_readout_restored
 *
 * Description:
 *   A screen of the system UI's over the line (the SIM PIN) takes the keys
 *   as its own; once it goes, the line has them again, a Readout's: Alt
 *   and Backspace tapped clears it.
 ****************************************************************************/

static void restored_type(void)
{
  type("we");
}

static void restored_pin(void)
{
  publish_sim(PNUT_TELEPHONY_INFO_SIM_NEEDS_PIN);
}

static void restored_covered(void)
{
  g_seen[0] = ui_top(&g_ui)->cls == &g_scr_pin && !g_input.state.line;
  publish_sim(PNUT_TELEPHONY_INFO_SIM_READY);
}

static void restored_clear(void)
{
  g_seen[1] = ui_top(&g_ui)->cls == &g_scr_app;
  clear();
}

static void test_readout_restored(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_first },
    { 250, restored_type },
    { 300, restored_pin },
    { 400, restored_covered },
    { 500, restored_clear },
    { 600, look },
    { 650, NULL },
  };

  run(steps, 9);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_line);
  assert_string_equal(g_typed, "");
}

/****************************************************************************
 * Name: test_readout_views
 *
 * Description:
 *   The header's view menu over the dialler's line, opened by a tap on
 *   the title and by Options' View, takes the keys while open; once
 *   closed, the line has them again as a Readout's: Alt and Backspace
 *   tapped clears it, a letter key types its digit.
 ****************************************************************************/

static bool menu_open(void)
{
  return ((FAR struct app_scr_s *)ui_top(&g_ui)->state)->menu.box != NULL;
}

static void views_show(void)
{
  g_views = true;
  dial_show(3, 0);
}

static void views_tap(void)
{
  tap(60, 3 + 13 + 13);
}

static void views_open(void)
{
  g_seen[0] = menu_open() &&
              !g_input.state.typing;
  type("q");                      /* Back: the menu closes */
}

static void views_closed(void)
{
  g_seen[1] = !menu_open();
  clear();
  type("w");                      /* 1 */
}

static void views_options(void)
{
  look();
  strlcpy(g_closed, g_typed, sizeof(g_closed));
  input_key(&g_input, KEYMAP_ALT, true, true);
  key(KEYMAP_ENTER, true);
  input_key(&g_input, KEYMAP_ALT, true, false);
  key('v', false);                /* View */
}

static void views_cancel(void)
{
  g_seen[2] = menu_open();
  key(KEYMAP_F3, true);           /* Cancel */
}

static void views_again(void)
{
  clear();
  type("e");                      /* 2 */
}

static void test_readout_views(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, views_show },
    { 300, views_tap },
    { 400, views_open },
    { 500, views_closed },
    { 600, views_options },
    { 700, views_cancel },
    { 800, views_again },
    { 900, look },
    { 950, NULL },
  };

  run(steps, 11);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_string_equal(g_closed, "1");     /* Cleared, then 1 */
  assert_true(g_line);
  assert_true(g_typing);
  assert_string_equal(g_typed, "2");
}

/****************************************************************************
 * Name: test_readout_invalid
 *
 * Description:
 *   A Readout as a sheet, rows of one id, a row of no id: invalid.
 ****************************************************************************/

static int g_statuses[3];

static void bad_show(int which)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_readout_t *r = &in.content.readout;

  memset(&in, 0, sizeof(in));
  in.screen = DIAL;
  strcpy(in.title, "Dial");
  in.which_content = PNUT_UI_SHOW_REQUEST_READOUT_TAG;
  r->rows_count = 2;
  dial_row(&r->rows[0], ROW_ADA, "AE", true, "Ada Example", "");
  dial_row(&r->rows[1], ROW_BEN, "BE", true, "Ben Example", "");
  switch (which)
    {
      case 0:
        in.sheet = true;
        break;

      case 1:
        r->rows[1].id = ROW_ADA;
        break;

      default:
        r->rows[1].id = 0;
        break;
    }

  app_send_show(&g_app, &in);
}

static void bad_sheet(void)
{
  bad_show(0);
}

static void bad_twice(void)
{
  g_statuses[0] = g_app.status;
  bad_show(1);
}

static void bad_none(void)
{
  g_statuses[1] = g_app.status;
  bad_show(2);
}

static void bad_end(void)
{
  g_statuses[2] = g_app.status;
}

static void test_readout_invalid(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, bad_sheet },
    { 300, bad_twice },
    { 400, bad_none },
    { 500, bad_end },
    { 550, NULL },
  };

  int i;

  run(steps, 7);
  for (i = 0; i < 3; i++)
    {
      assert_int_equal(g_statuses[i], PNUT_STATUS_INVALID);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_readout_calc, setup, teardown),
    cmocka_unit_test_setup_teardown(test_readout_first, setup, teardown),
    cmocka_unit_test_setup_teardown(test_readout_printed, setup, teardown),
    cmocka_unit_test_setup_teardown(test_readout_submit, setup, teardown),
    cmocka_unit_test_setup_teardown(test_readout_clear, setup, teardown),
    cmocka_unit_test_setup_teardown(test_readout_live, setup, teardown),
    cmocka_unit_test_setup_teardown(test_readout_echo_drops, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_readout_error, setup, teardown),
    cmocka_unit_test_setup_teardown(test_readout_long, setup, teardown),
    cmocka_unit_test_setup_teardown(test_readout_fit, setup, teardown),
    cmocka_unit_test_setup_teardown(test_readout_max, setup, teardown),
    cmocka_unit_test_setup_teardown(test_readout_dial, setup, teardown),
    cmocka_unit_test_setup_teardown(test_readout_dial_font, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_readout_dial_full, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_readout_grouped, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_readout_update, setup, teardown),
    cmocka_unit_test_setup_teardown(test_readout_times, setup, teardown),
    cmocka_unit_test_setup_teardown(test_readout_hold, setup, teardown),
    cmocka_unit_test_setup_teardown(test_readout_hold_any, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_readout_hold_waiting, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_readout_hold_f2, setup, teardown),
    cmocka_unit_test_setup_teardown(test_readout_sheet, setup, teardown),
    cmocka_unit_test_setup_teardown(test_readout_options, setup, teardown),
    cmocka_unit_test_setup_teardown(test_readout_restored, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_readout_views, setup, teardown),
    cmocka_unit_test_setup_teardown(test_readout_invalid, setup, teardown),
  };

  return cmocka_run_group_tests_name("ui_readout", tests, NULL, NULL);
}
