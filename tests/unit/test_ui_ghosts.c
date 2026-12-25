/****************************************************************************
 * pnut-os/tests/unit/test_ui_ghosts.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Ghosts cleared on a screen changed in place (RFC 0019, Clearing ghosts
 * on e-paper), through the templates and the host: a full refresh due
 * comes with the redraw that answers the owner's move, option or value
 * submitted, on a Grid, a Detail, a Readout, a Month, a Conversation and a
 * screen of the system UI's own; never with a step, a level, the app's own
 * change, nor while the owner types.  Each case makes a full refresh due,
 * acts, has the fake app answer, and looks at what went to the glass.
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
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SCREEN        7           /* The app's screen, and its sheet */
#define SHEET         8
#define OTHER         9           /* Another screen of the app */
#define OPT_FIRST     1           /* Its options, lettered u and n */
#define OPT_SECOND    2
#define ROW_FIRST     11          /* A Detail's items */
#define ROW_LEVEL     12

#define CASES         16
#define CASE_FIRST    1000        /* When the first case acts (ms) */
#define CASE_MS       800         /* From a case to the next */
#define CASE_ANSWER   60          /* The app's answer, after the act */
#define CASE_LOOK     700         /* The key's window drawn long since */

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* What goes to the glass */

enum took_e
{
  TOOK_NONE = 0,
  TOOK_PARTIAL,
  TOOK_FULL
};

struct case_s
{
  FAR const char *what;
  CODE void (*act)(void);         /* The owner's; NULL: nothing */
  CODE void (*answer)(void);      /* The app's; NULL: nothing */
  enum took_e took;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_templates[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_GRID,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_DETAIL,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_READOUT,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_MONTH,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONVERSATION,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_EDITOR,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CHOICE,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_DATE,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_TIME,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_NUMBER,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_EMPTY
};

static FAR const struct case_s *g_cases;
static int g_case;                /* The one running */
static enum took_e g_took[CASES];
static int g_updates_at;
static int g_fulls_at;
static unsigned int g_n;          /* Each change the app draws differs */
static pnut_ui_show_request_t g_show;
static pnut_ui_update_request_t g_update;
static FAR lv_obj_t *g_own;       /* The own screen's label */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void connect_app(void)
{
  input_set_layout(&g_input, "blackberry-q20");
  app_connect(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, NULL, 48);
}

/* The keys */

static void key_a(void)
{
  key('a', false);
}

static void key_d(void)
{
  key('d', false);
}

static void key_s(void)
{
  key('s', false);
}

static void key_w(void)
{
  key('w', false);
}

static void key_u(void)
{
  key('u', false);
}

static void key_n(void)
{
  key('n', false);
}

static void key_space(void)
{
  key(' ', false);
}

static void key_enter(void)
{
  key(KEYMAP_ENTER, true);
}

static void key_options(void)
{
  key(KEYMAP_F1, true);
}

static void key_right(void)
{
  key(KEYMAP_F3, true);
}

static void key_left(void)
{
  key(KEYMAP_F1, true);
}

/* Alt and Backspace: a line cleared */

static void key_clear(void)
{
  input_key(&g_input, KEYMAP_ALT, true, true);
  key(KEYMAP_BACKSPACE, true);
  input_key(&g_input, KEYMAP_ALT, true, false);
}

static void swipe_left(void)
{
  input_touch(&g_input, 200, 150, true);
  input_touch(&g_input, 130, 150, true);
  input_touch(&g_input, 60, 150, true);
  input_touch(&g_input, 60, 150, false);
}

static void tap_cell(void)
{
  tap(40, 100);
}

/* The title, which opens the views' menu */

static void tap_title(void)
{
  tap(60, 28);
}

/* A Show of SCREEN, with its two options */

static FAR pnut_ui_show_request_t *show_begin(pb_size_t content)
{
  FAR pnut_ui_show_request_t *in = &g_show;

  memset(in, 0, sizeof(*in));
  in->screen = SCREEN;
  strcpy(in->title, "Example");
  strcpy(in->middle, "Undo");
  in->options_count = 2;
  in->options[0].id = OPT_FIRST;
  strcpy(in->options[0].label, "Undo");
  strcpy(in->options[0].letter, "u");
  in->options[1].id = OPT_SECOND;
  strcpy(in->options[1].label, "New");
  strcpy(in->options[1].letter, "n");
  in->which_content = content;
  return in;
}

static FAR pnut_ui_update_request_t *update_begin(pb_size_t change)
{
  FAR pnut_ui_update_request_t *in = &g_update;

  memset(in, 0, sizeof(*in));
  in->screen = SCREEN;
  in->which_change = change;
  g_n++;
  return in;
}

/* A sheet over the screen */

static FAR pnut_ui_show_request_t *sheet_begin(pb_size_t content)
{
  FAR pnut_ui_show_request_t *in = &g_show;

  memset(in, 0, sizeof(*in));
  in->screen = SHEET;
  in->sheet = true;
  in->now = true;
  strcpy(in->title, "Example");
  in->which_content = content;
  return in;
}

/* A Confirm, in answer to an option */

static void show_sheet(void)
{
  FAR pnut_ui_show_request_t *in =
    sheet_begin(PNUT_UI_SHOW_REQUEST_CONFIRM_TAG);

  strcpy(in->content.confirm.question, "New game?");
  strcpy(in->content.confirm.confirm, "New");
  app_send_show(&g_app, in);
}

/* The pickers: each has a value, which Enter gives */

static void show_choice(void)
{
  FAR pnut_ui_show_request_t *in =
    sheet_begin(PNUT_UI_SHOW_REQUEST_CHOICE_TAG);

  in->content.choice.items_count = 2;
  in->content.choice.items[0].id = 1;
  strcpy(in->content.choice.items[0].title, "Four");
  in->content.choice.items[1].id = 2;
  strcpy(in->content.choice.items[1].title, "Five");
  in->content.choice.chosen = 1;
  app_send_show(&g_app, in);
}

static void show_date(void)
{
  FAR pnut_ui_show_request_t *in =
    sheet_begin(PNUT_UI_SHOW_REQUEST_DATE_TAG);

  in->content.date.has_day = true;
  in->content.date.day.year = 2026;
  in->content.date.day.month = 9;
  in->content.date.day.day = 10;
  app_send_show(&g_app, in);
}

static void show_time(void)
{
  FAR pnut_ui_show_request_t *in =
    sheet_begin(PNUT_UI_SHOW_REQUEST_TIME_TAG);

  in->content.time.minutes = 7 * 60 + 30;
  app_send_show(&g_app, in);
}

static void show_number(void)
{
  FAR pnut_ui_show_request_t *in =
    sheet_begin(PNUT_UI_SHOW_REQUEST_NUMBER_TAG);

  in->content.number.value = 14;
  in->content.number.min = 1;
  in->content.number.max = 22;
  app_send_show(&g_app, in);
}

/* The Grid: 4 by 4, a cell of its second row changed, which the options
 * cover while they are open
 */

static void grid(FAR pnut_ui_grid_t *g)
{
  g->rows = 4;
  g->columns = 4;
  g->cells_count = 16;
  snprintf(g->cells[10].text, sizeof(g->cells[10].text), "%u", g_n % 100);
  g->cells[10].style = PNUT_UI_GRID_CELL_STYLE_BOLD;
  strcpy(g->status, "Score 12");
}

static void show_grid(void)
{
  FAR pnut_ui_show_request_t *in =
    show_begin(PNUT_UI_SHOW_REQUEST_GRID_TAG);

  grid(&in->content.grid);
  app_send_show(&g_app, in);
}

/* ... with two views */

static void show_grid_views(void)
{
  FAR pnut_ui_show_request_t *in =
    show_begin(PNUT_UI_SHOW_REQUEST_GRID_TAG);

  grid(&in->content.grid);
  in->has_views = true;
  in->views.views_count = 2;
  in->views.views[0].id = 1;
  strcpy(in->views.views[0].label, "Board");
  in->views.views[1].id = 2;
  strcpy(in->views.views[1].label, "Scores");
  in->views.view = 1;
  app_send_show(&g_app, in);
}

static void answer_grid(void)
{
  FAR pnut_ui_update_request_t *in =
    update_begin(PNUT_UI_UPDATE_REQUEST_GRID_TAG);

  in->now = true;
  grid(&in->change.grid);
  app_send_update(&g_app, in);
}

static void answer_grid_gathered(void)
{
  FAR pnut_ui_update_request_t *in =
    update_begin(PNUT_UI_UPDATE_REQUEST_GRID_TAG);

  grid(&in->change.grid);
  app_send_update(&g_app, in);
}

/* The board as it is: a move into a wall */

static void answer_grid_same(void)
{
  g_n--;
  answer_grid();
}

/* A counter: drawn with whatever is drawn next */

static void answer_grid_quiet(void)
{
  FAR pnut_ui_update_request_t *in =
    update_begin(PNUT_UI_UPDATE_REQUEST_GRID_TAG);

  in->quiet = true;
  grid(&in->change.grid);
  app_send_update(&g_app, in);
}

/* The Detail: what plays, the volume's level */

static void item(FAR pnut_ui_item_t *i, uint32_t id)
{
  i->id = id;
  if (id == ROW_LEVEL)
    {
      strcpy(i->label, "Volume");
      i->which_value = PNUT_UI_ITEM_LEVEL_TAG;
      i->value.level.value = 2 + g_n % 5;
      i->value.level.max = 10;
    }
  else
    {
      strcpy(i->label, "Now");
      i->which_value = PNUT_UI_ITEM_TEXT_TAG;
      snprintf(i->value.text, sizeof(i->value.text), "Song %u", g_n);
    }
}

static void show_detail(void)
{
  FAR pnut_ui_show_request_t *in =
    show_begin(PNUT_UI_SHOW_REQUEST_DETAIL_TAG);

  in->content.detail.items_count = 2;
  item(&in->content.detail.items[0], ROW_FIRST);
  item(&in->content.detail.items[1], ROW_LEVEL);
  app_send_show(&g_app, in);
}

static void answer_item(void)
{
  FAR pnut_ui_update_request_t *in =
    update_begin(PNUT_UI_UPDATE_REQUEST_ITEM_TAG);

  item(&in->change.item, ROW_FIRST);
  app_send_update(&g_app, in);
}

static void answer_level(void)
{
  FAR pnut_ui_update_request_t *in =
    update_begin(PNUT_UI_UPDATE_REQUEST_ITEM_TAG);

  item(&in->change.item, ROW_LEVEL);
  app_send_update(&g_app, in);
}

/* ... under a headline, which the app's answers change */

static void headline(FAR pnut_ui_headline_t *h)
{
  strcpy(h->icon, "music");
  h->which_value = PNUT_UI_HEADLINE_DURATION_TAG;
  h->value.duration = 222;
  snprintf(h->bold, sizeof(h->bold), "Song %u", g_n);
}

static void show_headline(void)
{
  FAR pnut_ui_show_request_t *in =
    show_begin(PNUT_UI_SHOW_REQUEST_DETAIL_TAG);

  in->content.detail.items_count = 2;
  item(&in->content.detail.items[0], ROW_FIRST);
  item(&in->content.detail.items[1], ROW_LEVEL);
  in->content.detail.has_headline = true;
  headline(&in->content.detail.headline);
  app_send_show(&g_app, in);
}

static void answer_headline(void)
{
  FAR pnut_ui_update_request_t *in =
    update_begin(PNUT_UI_UPDATE_REQUEST_HEADLINE_TAG);

  headline(&in->change.headline);
  app_send_update(&g_app, in);
}

static void answer_headline_now(void)
{
  FAR pnut_ui_update_request_t *in =
    update_begin(PNUT_UI_UPDATE_REQUEST_HEADLINE_TAG);

  in->now = true;
  headline(&in->change.headline);
  app_send_update(&g_app, in);
}

/* The Readout: a sum's line, echoed; its answer to Enter the result, then
 * the result carried on into the line, as Calculator's
 */

static void readout(FAR pnut_ui_readout_t *r)
{
  strcpy(r->accept, "0123456789+");
  r->live = true;
  r->has_result = true;
  snprintf(r->result, sizeof(r->result), "= %u", g_n);
}

static void show_readout(void)
{
  FAR pnut_ui_show_request_t *in =
    show_begin(PNUT_UI_SHOW_REQUEST_READOUT_TAG);

  readout(&in->content.readout);
  app_send_show(&g_app, in);
}

static void answer_readout(void)
{
  FAR pnut_ui_update_request_t *in =
    update_begin(PNUT_UI_UPDATE_REQUEST_READOUT_TAG);

  readout(&in->change.readout);
  app_send_update(&g_app, in);
}

static void answer_sum(void)
{
  FAR pnut_ui_update_request_t *in;

  answer_readout();
  in = update_begin(PNUT_UI_UPDATE_REQUEST_TYPED_TAG);
  snprintf(in->change.typed, sizeof(in->change.typed), "%u", 100 + g_n);
  app_send_update(&g_app, in);
}

/* The answer to the line's echo, which comes half a second after the key,
 * once its redraw is drawn
 */

static void echo_answer(FAR struct pnut_loop_s *loop,
                        FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR pnut_ui_update_request_t *in =
    update_begin(PNUT_UI_UPDATE_REQUEST_READOUT_TAG);

  in->now = true;
  readout(&in->change.readout);
  app_send_update(&g_app, in);
}

static void answer_echo(void)
{
  assert_int_equal(pnut_timer_start(g_loop, 520, 0, echo_answer, NULL,
                                    NULL), 0);
}

/* ... and the next sum begun before it is drawn */

static void answer_sum_typed_on(void)
{
  answer_sum();
  key_w();
}

/* The Month, with a day's marks */

static void month(FAR pnut_ui_month_t *m, uint32_t mon, uint32_t day)
{
  m->has_focus = true;
  m->focus.year = 2026;
  m->focus.month = mon;
  m->focus.day = day;
  m->days_count = 1;
  m->days[0].day = 1 + g_n % 9;
  m->days[0].dots = 1;
}

static void show_month(void)
{
  FAR pnut_ui_show_request_t *in =
    show_begin(PNUT_UI_SHOW_REQUEST_MONTH_TAG);

  month(&in->content.month, 9, 10);
  app_send_show(&g_app, in);
}

static void answer_month(void)
{
  FAR struct tpl_month_s *m =
    &((FAR struct app_scr_s *)ui_top(&g_ui)->state)->t.month;
  FAR pnut_ui_update_request_t *in =
    update_begin(PNUT_UI_UPDATE_REQUEST_MONTH_TAG);

  month(&in->change.month, m->date.month, m->date.day);
  app_send_update(&g_app, in);
}

/* An Editor, empty, with the keys */

static void show_editor(void)
{
  FAR pnut_ui_show_request_t *in =
    show_begin(PNUT_UI_SHOW_REQUEST_EDITOR_TAG);

  app_send_show(&g_app, in);
}

/* A Conversation: the thread again, one more bubble, an empty composer */

static void thread(bool now)
{
  FAR pnut_ui_show_request_t *in =
    show_begin(PNUT_UI_SHOW_REQUEST_CONVERSATION_TAG);
  FAR pnut_ui_conversation_t *c = &in->content.conversation;

  g_n++;
  c->bubbles_count = 1;
  c->bubbles[0].id = g_n;
  c->bubbles[0].out = true;
  snprintf(c->bubbles[0].text, sizeof(c->bubbles[0].text), "Example %u",
           g_n);
  c->bubbles[0].at = FAKE_NOW;
  c->has_field = true;
  strcpy(c->field.placeholder, "Message");
  in->now = now;
  app_send_show(&g_app, in);
}

static void show_thread(void)
{
  thread(false);
}

/* A message comes: drawn at once, not gathered for a second */

static void show_message(void)
{
  thread(true);
}

/* The Detail shown again, whole, at once: the same screen, or another */

static void show_again(void)
{
  FAR pnut_ui_show_request_t *in =
    show_begin(PNUT_UI_SHOW_REQUEST_DETAIL_TAG);

  g_n++;
  in->now = true;
  in->content.detail.items_count = 1;
  item(&in->content.detail.items[0], ROW_FIRST);
  app_send_show(&g_app, in);
}

static void show_other(void)
{
  FAR pnut_ui_show_request_t *in =
    show_begin(PNUT_UI_SHOW_REQUEST_DETAIL_TAG);

  g_n++;
  in->screen = OTHER;
  in->now = true;
  in->content.detail.items_count = 1;
  item(&in->content.detail.items[0], ROW_FIRST);
  app_send_show(&g_app, in);
}

/* The same screen id in another template: nothing in it any more */

static void show_empty(void)
{
  FAR pnut_ui_show_request_t *in =
    show_begin(PNUT_UI_SHOW_REQUEST_EMPTY_TAG);

  in->now = true;
  strcpy(in->content.empty.heading, "Nothing here");
  app_send_show(&g_app, in);
}

/* The title, which every template has */

static void answer_title(void)
{
  FAR pnut_ui_update_request_t *in =
    update_begin(PNUT_UI_UPDATE_REQUEST_TITLE_TAG);

  snprintf(in->change.title, sizeof(in->change.title), "Example %u", g_n);
  app_send_update(&g_app, in);
}

/* A screen of the system UI's own: S changes it, O opens its options */

static void own_draw(void)
{
  lv_label_set_text_fmt(g_own, "Example %u", ++g_n);
}

static void own_chosen(FAR struct screen_s *s, int index)
{
  own_draw();
}

static void own_build(FAR struct screen_s *s)
{
  g_own = lv_label_create(s->root);
  theme_label(g_own, &g_ui_text);
  lv_obj_set_pos(g_own, 8, 100);
  own_draw();
}

static bool own_key(FAR struct screen_s *s, uint8_t action, uint32_t ch)
{
  static FAR const char * const items[] =
  {
    "Clear", "Keep"
  };

  if (action == UI_ACT_DOWN)
    {
      own_draw();
    }
  else if (action == UI_ACT_OPTIONS || action == UI_ACT_SOFT_LEFT)
    {
      ui_options(s, items, 2, own_chosen);
    }

  return true;
}

static const struct screen_class_s g_scr_own =
{
  "own", own_build, own_key
};

static void show_own(void)
{
  assert_int_equal(ui_push(&g_ui, &g_scr_own, NULL), 0);
}

static void close_own(void)
{
  ui_pop(&g_ui);
}

/* The cases, one after the other on one screen */

static void case_act(void)
{
  FAR const struct case_s *c = &g_cases[g_case];

  g_ui.display.redraw.partials = REDRAW_FULL_AFTER;
  g_updates_at = g_updates;
  g_fulls_at = g_fulls;
  if (c->act != NULL)
    {
      c->act();
    }
}

static void case_answer(void)
{
  if (g_cases[g_case].answer != NULL)
    {
      g_cases[g_case].answer();
    }
}

static void case_look(void)
{
  g_took[g_case++] = g_fulls > g_fulls_at ? TOOK_FULL :
                     g_updates > g_updates_at ? TOOK_PARTIAL : TOOK_NONE;
}

static void step_add(FAR struct step_s *step, uint32_t at,
                     CODE void (*run)(void))
{
  step->at  = at;
  step->run = run;
}

static void cases_run(CODE void (*show)(void),
                      FAR const struct case_s *cases, int ncases)
{
  static FAR const char * const names[] =
  {
    "nothing", "a partial refresh", "a full refresh"
  };

  static struct step_s steps[4 + 3 * CASES];
  int bad = 0;
  int n = 0;
  int i;

  assert_true(ncases <= CASES);
  if (show != show_own)
    {
      step_add(&steps[n++], 20, connect_app);
      step_add(&steps[n++], 60, open_app);
    }

  step_add(&steps[n++], 200, show);
  for (i = 0; i < ncases; i++)
    {
      uint32_t at = CASE_FIRST + i * CASE_MS;

      step_add(&steps[n++], at, case_act);
      step_add(&steps[n++], at + CASE_ANSWER, case_answer);
      step_add(&steps[n++], at + CASE_LOOK, case_look);
    }

  step_add(&steps[n++], CASE_FIRST + ncases * CASE_MS, NULL);

  write_manifest(FAKE_NOTES, "calendar",
                 sizeof(g_templates) / sizeof(g_templates[0]), g_templates);
  g_cases = cases;
  g_case = 0;
  g_n = 1;
  run(steps, n);
  assert_int_equal(g_case, ncases);
  for (i = 0; i < ncases; i++)
    {
      if (g_took[i] != cases[i].took)
        {
          printf("%s: took %s, not %s\n", cases[i].what, names[g_took[i]],
                 names[cases[i].took]);
          bad++;
        }
    }

  assert_int_equal(bad, 0);
}

/****************************************************************************
 * Name: test_ghosts_grid
 *
 * Description:
 *   A move, a swipe, an option (by its letter, and chosen in the
 *   options), the primary action, a cell chosen, an option answered by a
 *   sheet and the sheet confirmed: full.  The options opened, a step in
 *   them, a sheet cancelled, Back answered in place, the app's own change:
 *   partial.  A cell or a move that changes nothing: no refresh at all.
 ****************************************************************************/

static void test_ghosts_grid(void **state)
{
  static const struct case_s cases[] =
  {
    { "a move", key_d, answer_grid, TOOK_FULL },
    { "a swipe", swipe_left, answer_grid_gathered, TOOK_FULL },
    { "an option's letter", key_u, answer_grid, TOOK_FULL },
    { "the options opened", key_options, NULL, TOOK_PARTIAL },
    { "a step in the options", key_s, NULL, TOOK_PARTIAL },
    { "an option chosen in them", key_enter, answer_grid, TOOK_FULL },
    { "the primary action", key_enter, answer_grid, TOOK_FULL },
    { "a cell chosen", tap_cell, answer_grid, TOOK_FULL },
    { "a cell, nothing changed", tap_cell, answer_grid_same, TOOK_NONE },
    { "a move, nothing changed", key_d, answer_grid_same, TOOK_NONE },
    { "the app's own, now", NULL, answer_grid, TOOK_PARTIAL },
    { "a sheet for an option", key_n, show_sheet, TOOK_FULL },
    { "a sheet cancelled", key_right, answer_grid, TOOK_PARTIAL },
    { "a sheet again", key_n, show_sheet, TOOK_FULL },
    { "a sheet confirmed", key_left, answer_grid, TOOK_FULL },
    { "Back, the app staying", key_right, answer_grid, TOOK_PARTIAL },
  };

  cases_run(show_grid, cases, 16);
}

/****************************************************************************
 * Name: test_ghosts_late
 *
 * Description:
 *   An app that answers late, or never: nothing drawn, or the options
 *   closed, in a partial refresh; the late answer's is partial too, and
 *   the full one comes with the next move answered in time.  A quiet
 *   change is no answer.
 ****************************************************************************/

static void test_ghosts_late(void **state)
{
  static const struct case_s cases[] =
  {
    { "a move not answered", key_d, NULL, TOOK_NONE },
    { "its answer, late", NULL, answer_grid, TOOK_PARTIAL },
    { "the options opened", key_options, NULL, TOOK_PARTIAL },
    { "an option not answered", key_u, NULL, TOOK_PARTIAL },
    { "its answer, late", NULL, answer_grid, TOOK_PARTIAL },
    { "a move with a quiet change", key_a, answer_grid_quiet,
      TOOK_PARTIAL },
    { "a move, answered", key_d, answer_grid, TOOK_FULL },
  };

  cases_run(show_grid, cases, 7);
}

/****************************************************************************
 * Name: test_ghosts_waiting
 *
 * Description:
 *   A move made while another is not answered waits, and is told with the
 *   answer to it, within the same request.  That answer, late, is late all
 *   the same: partial, though a move has just been told.  The move told
 *   then has a time of its own: answered in it, full; late, partial.
 ****************************************************************************/

static void test_ghosts_waiting(void **state)
{
  static const struct case_s cases[] =
  {
    { "a move not answered", key_d, NULL, TOOK_NONE },
    { "a second, waiting", key_a, NULL, TOOK_NONE },
    { "the first's answer, late", NULL, answer_grid, TOOK_PARTIAL },
    { "the second's answer, late", NULL, answer_grid, TOOK_PARTIAL },
    { "a move not answered", key_d, NULL, TOOK_NONE },
    { "a second, waiting", key_a, NULL, TOOK_NONE },
    { "the first's late, the second's in time", answer_grid, answer_grid,
      TOOK_FULL },
  };

  cases_run(show_grid, cases, 7);
}

/****************************************************************************
 * Name: test_ghosts_picked
 *
 * Description:
 *   A value chosen in each of the pickers' sheets, a view in the views'
 *   menu: full.  The sheet or the menu opened, a step in it: partial.
 ****************************************************************************/

static void test_ghosts_picked(void **state)
{
  static const struct case_s cases[] =
  {
    { "a Choice, the app's own", NULL, show_choice, TOOK_PARTIAL },
    { "a step in it", key_s, NULL, TOOK_PARTIAL },
    { "its item chosen", key_enter, answer_grid, TOOK_FULL },
    { "a Date, the app's own", NULL, show_date, TOOK_PARTIAL },
    { "its day chosen", key_enter, answer_grid, TOOK_FULL },
    { "a Time, the app's own", NULL, show_time, TOOK_PARTIAL },
    { "it set", key_enter, answer_grid, TOOK_FULL },
    { "a Number, the app's own", NULL, show_number, TOOK_PARTIAL },
    { "it set", key_enter, answer_grid, TOOK_FULL },
    { "the views' menu", tap_title, NULL, TOOK_PARTIAL },
    { "a step in it", key_s, NULL, TOOK_PARTIAL },
    { "a view chosen", key_enter, answer_grid, TOOK_FULL },
  };

  cases_run(show_grid_views, cases, 12);
}

/****************************************************************************
 * Name: test_ghosts_detail
 *
 * Description:
 *   The primary action on an item, an option: full.  The focus moved, a
 *   level stepped (the app's correction of it too), the app's own change
 *   of an item: partial.
 ****************************************************************************/

static void test_ghosts_detail(void **state)
{
  static const struct case_s cases[] =
  {
    { "an item's action", key_enter, answer_item, TOOK_FULL },
    { "the focus moved", key_s, NULL, TOOK_PARTIAL },
    { "a level stepped", key_d, NULL, TOOK_PARTIAL },
    { "a level corrected", key_d, answer_level, TOOK_PARTIAL },
    { "the options opened", key_options, NULL, TOOK_PARTIAL },
    { "an option", key_u, answer_item, TOOK_FULL },
    { "the focus moved, the app's own", key_w, answer_item,
      TOOK_PARTIAL },
  };

  cases_run(show_detail, cases, 7);
}

/****************************************************************************
 * Name: test_ghosts_headline
 *
 * Description:
 *   A Detail's headline replaced (UiUpdateRequest's headline) is an answer
 *   as an item's is: to the primary action or an option, full; to a level
 *   stepped, or of the app's own, partial.
 ****************************************************************************/

static void test_ghosts_headline(void **state)
{
  static const struct case_s cases[] =
  {
    { "an item's action", key_enter, answer_headline, TOOK_FULL },
    { "the focus moved", key_s, NULL, TOOK_PARTIAL },
    { "a level stepped", key_d, answer_headline, TOOK_PARTIAL },
    { "the app's own", NULL, answer_headline_now, TOOK_PARTIAL },
    { "the options opened", key_options, NULL, TOOK_PARTIAL },
    { "an option", key_u, answer_headline, TOOK_FULL },
    { "the app's own, soon after", NULL, answer_headline_now,
      TOOK_PARTIAL },
  };

  cases_run(show_headline, cases, 7);
}

/****************************************************************************
 * Name: test_ghosts_readout
 *
 * Description:
 *   A sum typed, its preview: partial.  Submitted: full, though the
 *   result is carried on into the line; partial when the next sum is
 *   begun before that is drawn.  An option while the line holds what was
 *   typed: partial; so is the line cleared, and its echo answered; an
 *   option, the line empty: full; but partial when a sheet with a field
 *   of its own answers it.
 ****************************************************************************/

static void test_ghosts_readout(void **state)
{
  static const struct case_s cases[] =
  {
    { "typed", key_w, answer_readout, TOOK_PARTIAL },
    { "submitted", key_enter, answer_sum, TOOK_FULL },
    { "typed on", key_w, NULL, TOOK_PARTIAL },
    { "submitted and typed on", key_enter, answer_sum_typed_on,
      TOOK_PARTIAL },
    { "the options opened", key_options, NULL, TOOK_PARTIAL },
    { "an option, the line typed", key_u, answer_readout, TOOK_PARTIAL },
    { "the line cleared", key_clear, answer_echo, TOOK_PARTIAL },
    { "the options opened again", key_options, NULL, TOOK_PARTIAL },
    { "an option, the line empty", key_u, answer_readout, TOOK_FULL },
    { "the options opened once more", key_options, NULL, TOOK_PARTIAL },
    { "an option, a field's sheet", key_u, show_number, TOOK_PARTIAL },
  };

  cases_run(show_readout, cases, 11);
}

/****************************************************************************
 * Name: test_ghosts_editor
 *
 * Description:
 *   An Editor has the keys to be typed in: an option there never brings a
 *   full refresh, its answer in time.
 ****************************************************************************/

static void test_ghosts_editor(void **state)
{
  static const struct case_s cases[] =
  {
    { "a letter typed", key_a, NULL, TOOK_PARTIAL },
    { "the options opened", key_options, NULL, TOOK_PARTIAL },
    { "an option, text typed", key_enter, answer_title, TOOK_PARTIAL },
  };

  cases_run(show_editor, cases, 3);
}

/****************************************************************************
 * Name: test_ghosts_month
 *
 * Description:
 *   A day's step and a month's, each answered: partial.  The day chosen,
 *   an option: full.
 ****************************************************************************/

static void test_ghosts_month(void **state)
{
  static const struct case_s cases[] =
  {
    { "a day on", key_d, answer_month, TOOK_PARTIAL },
    { "a month on", key_space, answer_month, TOOK_PARTIAL },
    { "the day chosen", key_enter, answer_month, TOOK_FULL },
    { "the options opened", key_options, NULL, TOOK_PARTIAL },
    { "an option", key_u, answer_month, TOOK_FULL },
  };

  cases_run(show_month, cases, 5);
}

/****************************************************************************
 * Name: test_ghosts_conversation
 *
 * Description:
 *   An option with an empty composer: full; with a message being typed:
 *   partial.  The message sent, the thread shown with it and the composer
 *   empty: full; a message that comes: partial.
 ****************************************************************************/

static void test_ghosts_conversation(void **state)
{
  static const struct case_s cases[] =
  {
    { "the options opened", key_options, NULL, TOOK_PARTIAL },
    { "an option, nothing typed", key_u, answer_title, TOOK_FULL },
    { "a letter typed", key_a, NULL, TOOK_PARTIAL },
    { "the options opened again", key_options, NULL, TOOK_PARTIAL },
    { "an option, a message typed", key_u, answer_title, TOOK_PARTIAL },
    { "the message sent", key_enter, show_thread, TOOK_FULL },
    { "a message comes", NULL, show_message, TOOK_PARTIAL },
  };

  cases_run(show_thread, cases, 7);
}

/****************************************************************************
 * Name: test_ghosts_shown_again
 *
 * Description:
 *   The app shows the screen on top again, whole: of its own (a message
 *   that came), it is a change in place: partial, in a step's redraw too,
 *   and once the system UI's own screen over it is gone.  Answering Back,
 *   it is another screen to the owner (a folder's parent under the same
 *   id): full; so is the answer to an action.  Of its own, but another
 *   screen, or the same in another template: a change of screen, full.
 ****************************************************************************/

static void test_ghosts_shown_again(void **state)
{
  static const struct case_s cases[] =
  {
    { "shown again of its own", NULL, show_again, TOOK_PARTIAL },
    { "a step, shown again", key_s, show_again, TOOK_PARTIAL },
    { "Back, shown again", key_right, show_again, TOOK_FULL },
    { "of its own, after Back", NULL, show_again, TOOK_PARTIAL },
    { "an action, shown again", key_enter, show_again, TOOK_FULL },
    { "covered by another", show_own, NULL, TOOK_FULL },
    { "uncovered", close_own, NULL, TOOK_FULL },
    { "shown again, told Shown", NULL, show_again, TOOK_PARTIAL },
    { "another screen", NULL, show_other, TOOK_FULL },
    { "the first again", NULL, show_again, TOOK_FULL },
    { "another template", NULL, show_empty, TOOK_FULL },
  };

  cases_run(show_detail, cases, 11);
}

/****************************************************************************
 * Name: test_ghosts_own
 *
 * Description:
 *   A screen of the system UI's own: an option of its is answered in the
 *   key's own redraw: full.  A step, its options opened, a change of its
 *   own: partial.
 ****************************************************************************/

static void test_ghosts_own(void **state)
{
  static const struct case_s cases[] =
  {
    { "a step", key_s, NULL, TOOK_PARTIAL },
    { "its options opened", key_options, NULL, TOOK_PARTIAL },
    { "an option", key_enter, NULL, TOOK_FULL },
    { "a change of its own", NULL, own_draw, TOOK_PARTIAL },
  };

  cases_run(show_own, cases, 4);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_ghosts_grid, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_ghosts_late, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_ghosts_waiting, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_ghosts_picked, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_ghosts_headline, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_ghosts_detail, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_ghosts_readout, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_ghosts_editor, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_ghosts_month, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_ghosts_conversation, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_ghosts_shown_again, fake_setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_ghosts_own, fake_setup,
                                    fake_teardown),
  };

  return cmocka_run_group_tests_name("ui_ghosts", tests, NULL, NULL);
}
