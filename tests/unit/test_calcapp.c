/****************************************************************************
 * pnut-os/tests/unit/test_calcapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Calculator app (RFC 0037; CA1, calculator.md) against a fake system
 * UI: the screen it shows, what it does with the sums the owner submits
 * and the line it echoes, its options, its place.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/timer.h>

#include "calcapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FAKE_SHOWS    16
#define FAKE_UPDATES  32
#define THIRD         "0.333333333333"    /* 1 / 3, as the line holds it */

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct step_s
{
  uint32_t at;
  CODE void (*run)(void);
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[] = "/tmp/pnut-calcapp-XXXXXX";
static FAR struct pnut_loop_s *g_loop;
static struct calcapp_s *g_app;

/* The fake system UI: what it says in Welcome, what the app sent */

static struct pnut_ui_server_s g_ui;
static struct pnut_stream_s g_stream;
static bool g_streaming;
static uint32_t g_level;
static int g_reason;
static char g_language[8];
static pnut_ui_welcome_token_t g_token;
static pnut_ui_show_request_t g_shows[FAKE_SHOWS];
static int g_nshows;
static pnut_ui_show_request_t g_show;     /* The last Show */
static pnut_ui_update_request_t g_updates[FAKE_UPDATES];
static int g_nupdates;
static pnut_ui_resume_request_t g_resume;
static int g_resumes;
static int g_resumes_left;                /* Resumes before Leave */
static int g_leaves;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void ui_ready(FAR struct pnut_stream_s *stream, FAR void *arg)
{
}

static void ui_closed(FAR struct pnut_stream_s *stream, int status,
                      FAR void *arg)
{
  g_streaming = false;
}

static void push(FAR const pnut_ui_event_t *ev)
{
  assert_true(g_streaming);
  assert_int_equal(pnut_ui_open_push(&g_ui, &g_stream, ev), 0);
}

static void ui_open(FAR struct pnut_ui_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_ui_open_request_t *in, FAR void *arg)
{
  pnut_ui_event_t ev;

  g_level = in->level;
  assert_int_equal(pnut_ui_open_accept(server, req, &g_stream, ui_ready,
                                       ui_closed, NULL), 0);
  g_streaming = true;
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_WELCOME_TAG;
  ev.kind.welcome.level = 4;
  ev.kind.welcome.reason = g_reason;
  ev.kind.welcome.token = g_token;
  ev.kind.welcome.languages_count = 1;
  strcpy(ev.kind.welcome.languages[0], g_language);
  push(&ev);
}

static void ui_ok(FAR const struct pnut_request_s *req,
                  CODE int (*reply)(FAR struct pnut_ui_server_s *,
                                    FAR const struct pnut_request_s *, int,
                                    FAR const pnut_ui_reply_t *))
{
  pnut_ui_reply_t out;

  memset(&out, 0, sizeof(out));
  reply(&g_ui, req, PNUT_STATUS_OK, &out);
}

static void ui_show(FAR struct pnut_ui_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_ui_show_request_t *in, FAR void *arg)
{
  g_show = *in;
  if (g_nshows < FAKE_SHOWS)
    {
      g_shows[g_nshows] = *in;
    }

  g_nshows++;
  ui_ok(req, pnut_ui_show_reply);
}

static void ui_update(FAR struct pnut_ui_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_ui_update_request_t *in,
                      FAR void *arg)
{
  assert_true(g_nupdates < FAKE_UPDATES);
  g_updates[g_nupdates++] = *in;
  ui_ok(req, pnut_ui_update_reply);
}

static void ui_resume(FAR struct pnut_ui_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_ui_resume_request_t *in, FAR void *arg)
{
  g_resume = *in;
  g_resumes++;
  ui_ok(req, pnut_ui_resume_reply);
}

static void ui_leave(FAR struct pnut_ui_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_ui_leave_request_t *in, FAR void *arg)
{
  g_leaves++;
  g_resumes_left = g_resumes;
  ui_ok(req, pnut_ui_leave_reply);
}

static const struct pnut_ui_handlers_s g_ui_handlers =
{
  .open    = ui_open,
  .show    = ui_show,
  .update  = ui_update,
  .leave   = ui_leave,
  .resume  = ui_resume,
};

/* Events the fake system UI sends */

static void input(uint32_t screen, int action, uint32_t option)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = screen;
  ev.kind.input.action = action;
  ev.kind.input.option = option;
  push(&ev);
}

static void text(FAR const char *t, bool live)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_TEXT_TAG;
  ev.kind.text.screen = CALCAPP_SCREEN;
  ev.kind.text.live = live;
  strlcpy(ev.kind.text.text, t, sizeof(ev.kind.text.text));
  push(&ev);
}

static void event(pb_size_t kind)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = kind;
  push(&ev);
}

static void step_timer(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR const struct step_s *s = arg;

  if (s->run != NULL)
    {
      s->run();
    }
  else
    {
      pnut_loop_stop(loop, 0);
    }
}

static void run(FAR const struct step_s *steps, int nsteps)
{
  struct pnut_loop_config_s config;
  int i;

  pnut_loop_defaults(&config);
  config.rundir = g_dir;
  config.timers = 64;
  assert_int_equal(pnut_loop_create(&config, &g_loop), 0);
  assert_int_equal(pnut_ui_serve(g_loop, CALCAPP_UI, 0, &g_ui_handlers,
                                 NULL, &g_ui), 0);
  calcapp_init(g_app);
  assert_int_equal(pnut_module_add(g_loop, &g_app->module), 0);
  for (i = 0; i < nsteps; i++)
    {
      assert_int_equal(pnut_timer_start(g_loop, steps[i].at, 0,
                                        step_timer, (FAR void *)&steps[i],
                                        NULL), 0);
    }

  pnut_loop_run(g_loop);
  pnut_ui_close(&g_ui);
  pnut_loop_destroy(g_loop);
}

static int setup(void **state)
{
  strcpy(g_dir, "/tmp/pnut-calcapp-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  unsetenv("LANG");               /* The language Welcome names */
  g_app = calloc(1, sizeof(*g_app));
  assert_non_null(g_app);
  g_streaming = false;
  g_level = 0;
  g_reason = PNUT_UI_WELCOME_REASON_OPENED;
  strcpy(g_language, "en");
  memset(&g_token, 0, sizeof(g_token));
  g_nshows = g_nupdates = g_resumes = g_resumes_left = g_leaves = 0;
  memset(&g_show, 0, sizeof(g_show));
  return 0;
}

static int teardown(void **state)
{
  char cmd[64];

  free(g_app);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
  assert_int_equal(system(cmd), 0);
  return 0;
}

/****************************************************************************
 * Name: test_calcapp_first
 *
 * Description:
 *   As first opened (calculator.md, missing designs): a Readout at
 *   catalogue level 4, no history, the large line 0, the hint; the touch
 *   row ( ) % ÷ × − + and =; the middle =; the line live, 64 characters,
 *   the letter keys' digits, point, comma, brackets and plus; the header's
 *   EN · 1.5.  Back leaves.
 ****************************************************************************/

static void press_back(void)
{
  input(CALCAPP_SCREEN, PNUT_UI_INPUT_ACTION_BACK, 0);
}

static void test_calcapp_first(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, press_back },
    { 600, NULL },
  };

  FAR const pnut_ui_readout_t *r = &g_shows[0].content.readout;

  run(steps, 2);
  assert_int_equal(g_level, 4);
  assert_int_equal(g_nshows, 1);
  assert_int_equal(g_shows[0].screen, CALCAPP_SCREEN);
  assert_string_equal(g_shows[0].title, "Calculator");
  assert_string_equal(g_shows[0].middle, "=");
  assert_int_equal(g_shows[0].which_content,
                   PNUT_UI_SHOW_REQUEST_READOUT_TAG);
  assert_int_equal(r->lines_count, 0);
  assert_true(r->has_result);
  assert_string_equal(r->result, "0");
  assert_string_equal(r->note, "");
  assert_string_equal(r->typed, "");
  assert_string_equal(r->hint,
                      "Letter keys type digits \xc2\xb7 Enter is =");
  assert_string_equal(r->accept, "0123456789.,()+");
  assert_int_equal(r->max, 64);
  assert_true(r->live);
  assert_string_equal(r->tag, "EN \xc2\xb7 1.5");
  assert_int_equal(r->keys_count, 8);
  assert_string_equal(r->keys[0].label, "(");
  assert_string_equal(r->keys[3].label, "\xc3\xb7");
  assert_string_equal(r->keys[3].printed, "/");
  assert_string_equal(r->keys[4].label, "\xc3\x97");
  assert_string_equal(r->keys[4].printed, "*");
  assert_string_equal(r->keys[5].label, "\xe2\x88\x92");
  assert_string_equal(r->keys[5].printed, "-");
  assert_false(r->keys[6].enter);
  assert_string_equal(r->keys[7].label, "=");
  assert_true(r->keys[7].enter);
  assert_int_equal(g_leaves, 1);
}

/****************************************************************************
 * Name: test_calcapp_polish
 *
 * Description:
 *   In Polish, the comma: the header's PL · 1,5; the language the loop
 *   gave gettext comes before Welcome's.
 ****************************************************************************/

static void test_calcapp_polish(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, NULL },
  };

  strcpy(g_language, "pl");
  run(steps, 1);
  assert_string_equal(g_show.content.readout.tag, "PL \xc2\xb7 1,5");

  setenv("LANG", "uk", 1);
  strcpy(g_language, "en");
  g_nshows = 0;
  run(steps, 1);
  assert_string_equal(g_show.content.readout.tag, "UK \xc2\xb7 1,5");
  unsetenv("LANG");
}

/****************************************************************************
 * Name: test_calcapp_shown
 *
 * Description:
 *   Back on top (Shown): the screen shown again.  Stopped: it leaves.
 ****************************************************************************/

static void hide_show(void)
{
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

static void stop(void)
{
  event(PNUT_UI_EVENT_STOP_TAG);
}

static void test_calcapp_shown(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, hide_show },
    { 400, stop },
    { 700, NULL },
  };

  run(steps, 3);
  assert_int_equal(g_nshows, 2);
  assert_int_equal(g_shows[1].screen, CALCAPP_SCREEN);
  assert_int_equal(g_leaves, 1);
}

/* The last Update of a kind, or NULL */

static FAR const pnut_ui_update_request_t *updated(pb_size_t kind)
{
  int i;

  for (i = g_nupdates - 1; i >= 0; i--)
    {
      if (g_updates[i].which_change == kind)
        {
          return &g_updates[i];
        }
    }

  return NULL;
}

static int updates_of(pb_size_t kind)
{
  int n = 0;
  int i;

  for (i = 0; i < g_nupdates; i++)
    {
      n += g_updates[i].which_change == kind;
    }

  return n;
}

static FAR const pnut_ui_readout_t *last_readout(void)
{
  FAR const pnut_ui_update_request_t *u =
    updated(PNUT_UI_UPDATE_REQUEST_READOUT_TAG);

  assert_non_null(u);
  assert_int_equal(u->screen, CALCAPP_SCREEN);
  return &u->change.readout;
}

/****************************************************************************
 * Name: test_calcapp_sum
 *
 * Description:
 *   Enter calculates (Polish: the comma): the sum, tidied, and its result
 *   up into the history, the result large and carried on into the line;
 *   the next sum starts from it.  The hint goes once there is history; the
 *   place is given.
 ****************************************************************************/

static void sum_first(void)
{
  text("2*14.90", false);
}

static void sum_next(void)
{
  text("29,8+18", false);
}

static void test_calcapp_sum(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, sum_first },
    { 300, sum_next },
    { 500, NULL },
  };

  FAR const pnut_ui_readout_t *r;
  FAR const pnut_ui_update_request_t *u;

  strcpy(g_language, "pl");
  run(steps, 3);
  r = last_readout();
  assert_int_equal(r->lines_count, 2);
  assert_string_equal(r->lines[0].left, "2 \xc3\x97 14,90");
  assert_string_equal(r->lines[0].right, "= 29,8");
  assert_string_equal(r->lines[1].left, "29,8 + 18");
  assert_string_equal(r->lines[1].right, "= 47,8");
  assert_true(r->has_result);
  assert_string_equal(r->result, "= 47,8");
  assert_string_equal(r->note, "");
  assert_string_equal(r->hint, "");
  u = updated(PNUT_UI_UPDATE_REQUEST_TYPED_TAG);
  assert_non_null(u);
  assert_string_equal(u->change.typed, "47,8");
  assert_int_equal(updates_of(PNUT_UI_UPDATE_REQUEST_TYPED_TAG), 2);
  assert_int_equal(g_resumes, 0);         /* Given behind, or stopped */
  assert_int_equal(g_nshows, 1);
}

/****************************************************************************
 * Name: test_calcapp_echo
 *
 * Description:
 *   As it is typed: a number alone says nothing; a whole sum, what it
 *   comes to; one being typed, nothing; an echo that changes nothing sends
 *   nothing; the line cleared, 0.
 ****************************************************************************/

static FAR const char *g_seen[4];
static char g_results[4][34];

static void see(int i)
{
  strlcpy(g_results[i], last_readout()->result, sizeof(g_results[i]));
}

static void echo_number(void)
{
  text("47.80", true);
}

static void echo_sum(void)
{
  see(0);
  text("47.80\xc3\xb7" "3", true);
}

static void echo_open(void)
{
  see(1);
  text("47.80\xc3\xb7", true);
}

static void echo_same(void)
{
  see(2);
  g_seen[0] = (FAR const char *)(intptr_t)g_nupdates;
  text("47.80\xc3\xb7(", true);
}

static void echo_cleared(void)
{
  g_seen[1] = (FAR const char *)(intptr_t)g_nupdates;
  text("", true);
}

static void test_calcapp_echo(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, echo_number },
    { 300, echo_sum },
    { 400, echo_open },
    { 500, echo_same },
    { 600, echo_cleared },
    { 800, NULL },
  };

  run(steps, 6);
  assert_string_equal(g_results[0], "");
  assert_string_equal(g_results[1], "= 15.9333333333");
  assert_string_equal(g_results[2], "");
  assert_int_equal((intptr_t)g_seen[1], (intptr_t)g_seen[0]);
  assert_string_equal(last_readout()->result, "0");
  assert_int_equal(last_readout()->lines_count, 0);
  assert_int_equal(updates_of(PNUT_UI_UPDATE_REQUEST_TYPED_TAG), 0);
  assert_int_equal(g_resumes, 0);
}

/****************************************************************************
 * Name: test_calcapp_carried
 *
 * Description:
 *   A result carried on into the line is calculated with by its value,
 *   not its 12 digits: 1 ÷ 3, Enter, × 3 comes to 1, as it is typed and
 *   on Enter.  A digit typed on after it makes another number, and the
 *   line cleared forgets it: the text as typed, 0.999999999999.
 ****************************************************************************/

static void carry_divide(void)
{
  text("1/3", false);
}

static void carry_echo(void)
{
  text(THIRD "\xc3\x97" "3", true);
}

static void carry_enter(void)
{
  see(0);
  text(THIRD "\xc3\x97" "3", false);
}

static void carry_digit(void)
{
  see(1);
  text("1/3", false);
  text(THIRD "1\xc3\x97" "3", false);
}

static void carry_cleared(void)
{
  see(2);
  text("1/3", false);
  text("", true);
}

static void carry_retyped(void)
{
  text(THIRD "\xc3\x97" "3", false);
}

static void carry_seen(void)
{
  see(3);
}

static void test_calcapp_carried(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, carry_divide },
    { 300, carry_echo },
    { 400, carry_enter },
    { 500, carry_digit },
    { 600, carry_cleared },
    { 700, carry_retyped },
    { 800, carry_seen },
    { 900, NULL },
  };

  FAR const pnut_ui_readout_t *r;

  memset(g_results, 0, sizeof(g_results));
  run(steps, 8);
  assert_string_equal(g_results[0], "= 1");
  assert_string_equal(g_results[1], "= 1");
  assert_string_equal(g_results[2], "= 0.999999999999");
  assert_string_equal(g_results[3], "= 0.999999999999");
  r = last_readout();
  assert_string_equal(r->lines[1].left, THIRD " \xc3\x97 3");
  assert_string_equal(r->lines[1].right, "= 1");
}

/****************************************************************************
 * Name: test_calcapp_errors
 *
 * Description:
 *   A sum that gives no result (calculator.md, missing designs): the
 *   large line empty, why under it, the sum kept (the line not replaced),
 *   nothing in the history; the next echo takes the small line off.
 *   Nothing typed: Enter does nothing.
 ****************************************************************************/

static FAR const char * const g_error_sums[] =
{
  "1/0",
  "(1+2",
  "2+",
  "1E+300*1E+300",
  "1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1",
};

static FAR const char * const g_error_whys[] =
{
  "Can\xe2\x80\x99t divide by 0",
  "A bracket is missing",
  "Can\xe2\x80\x99t calculate this",
  "Too large",
  "Too long",
};

static char g_notes[5][66];
static int g_error;

static void error_next(void)
{
  if (g_error > 0)
    {
      strlcpy(g_notes[g_error - 1], last_readout()->note,
              sizeof(g_notes[0]));
      assert_string_equal(last_readout()->result, "");
    }

  if (g_error < 5)
    {
      text(g_error_sums[g_error], false);
    }

  g_error++;
}

static void error_empty(void)
{
  g_seen[0] = (FAR const char *)(intptr_t)g_nupdates;
  text("", false);
}

static void error_typed(void)
{
  g_seen[1] = (FAR const char *)(intptr_t)g_nupdates;
  text("1/2", true);
}

static void test_calcapp_errors(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, error_next },
    { 250, error_next },
    { 300, error_next },
    { 350, error_next },
    { 400, error_next },
    { 450, error_next },
    { 500, error_empty },
    { 600, error_typed },
    { 800, NULL },
  };

  int i;

  g_error = 0;
  run(steps, 9);
  for (i = 0; i < 5; i++)
    {
      assert_string_equal(g_notes[i], g_error_whys[i]);
    }

  assert_int_equal((intptr_t)g_seen[1], (intptr_t)g_seen[0]);
  assert_string_equal(last_readout()->note, "");
  assert_string_equal(last_readout()->result, "= 0.5");
  assert_int_equal(last_readout()->lines_count, 0);
  assert_int_equal(updates_of(PNUT_UI_UPDATE_REQUEST_TYPED_TAG), 0);
}

/****************************************************************************
 * Name: test_calcapp_full
 *
 * Description:
 *   The history holds six lines: a seventh sum takes the oldest off.
 ****************************************************************************/

static int g_sums;

static void next_sum(void)
{
  char sum[32];

  g_sums++;
  snprintf(sum, sizeof(sum), "%d+%d", g_sums, g_sums);
  text(sum, false);
}

static void test_calcapp_full(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, next_sum },
    { 250, next_sum },
    { 300, next_sum },
    { 350, next_sum },
    { 400, next_sum },
    { 450, next_sum },
    { 500, next_sum },
    { 700, NULL },
  };

  FAR const pnut_ui_readout_t *r;

  g_sums = 0;
  run(steps, 8);
  r = last_readout();
  assert_int_equal(r->lines_count, 6);
  assert_string_equal(r->lines[0].left, "2 + 2");
  assert_string_equal(r->lines[5].left, "7 + 7");
  assert_string_equal(r->lines[5].right, "= 14");
}

/****************************************************************************
 * Name: test_calcapp_clear
 *
 * Description:
 *   Options: Clear history, which asks first (a Confirm); Cancel keeps
 *   it, Clear empties it, the large line as the line comes to, the hint
 *   back.  With no history, it asks nothing.
 ****************************************************************************/

static void clear_empty(void)
{
  input(CALCAPP_SCREEN, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN,
        CALCAPP_OPT_CLEAR);
}

static void clear_sum(void)
{
  g_seen[0] = (FAR const char *)(intptr_t)g_nshows;
  text("1+2", false);
  input(CALCAPP_SCREEN, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN,
        CALCAPP_OPT_CLEAR);
}

static void clear_cancel(void)
{
  input(CALCAPP_SHEET, PNUT_UI_INPUT_ACTION_CANCELLED, 0);
  input(CALCAPP_SCREEN, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN,
        CALCAPP_OPT_CLEAR);
}

static void clear_confirm(void)
{
  g_seen[1] = (FAR const char *)(intptr_t)last_readout()->lines_count;
  input(CALCAPP_SHEET, PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
}

static void test_calcapp_clear(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, clear_empty },
    { 300, clear_sum },
    { 400, clear_cancel },
    { 500, clear_confirm },
    { 700, NULL },
  };

  FAR const pnut_ui_readout_t *r;

  run(steps, 5);
  assert_int_equal((intptr_t)g_seen[0], 1);       /* No sheet asked */
  assert_int_equal(g_nshows, 3);
  assert_true(g_shows[1].sheet);
  assert_int_equal(g_shows[1].screen, CALCAPP_SHEET);
  assert_string_equal(g_shows[1].content.confirm.question,
                      "Clear the history?");
  assert_string_equal(g_shows[1].content.confirm.confirm, "Clear");
  assert_int_equal((intptr_t)g_seen[1], 1);       /* Kept on Cancel */
  r = last_readout();
  assert_int_equal(r->lines_count, 0);
  assert_string_equal(r->result, "= 3");          /* The line's 3 */
  assert_string_equal(r->hint,
                      "Letter keys type digits \xc2\xb7 Enter is =");
  assert_int_equal(g_shows[0].options_count, 1);
  assert_int_equal(g_shows[0].options[0].id, CALCAPP_OPT_CLEAR);
  assert_string_equal(g_shows[0].options[0].label, "Clear history");
}

/****************************************************************************
 * Name: test_calcapp_place
 *
 * Description:
 *   Behind (Hidden), its place: the line as last echoed and the history;
 *   started again with it (RESUMED), both are back.  Stopped, the place is
 *   given before it leaves.  Back on top (Shown), the line as echoed.
 ****************************************************************************/

static void place_first(void)
{
  text("2*3", false);
}

static void place_second(void)
{
  text("6+1", false);
}

static void place_typed(void)
{
  text("7\xe2\x88\x92" "2", true);
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

static void test_calcapp_place(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, place_first },
    { 250, place_second },
    { 300, place_typed },
    { 400, stop },
    { 700, NULL },
  };

  static const struct step_s again[] =
  {
    { 300, NULL },
  };

  FAR const pnut_ui_readout_t *r;

  run(steps, 5);
  assert_int_equal(g_nshows, 2);
  assert_string_equal(g_shows[1].content.readout.typed,
                      "7\xe2\x88\x92" "2");
  assert_int_equal(g_leaves, 1);
  assert_int_equal(g_resumes_left, g_resumes);
  assert_int_equal(g_resume.token.bytes[0], 1);

  g_token.size = g_resume.token.size;
  memcpy(g_token.bytes, g_resume.token.bytes, g_token.size);
  g_reason = PNUT_UI_WELCOME_REASON_RESUMED;
  g_nshows = 0;
  run(again, 1);
  r = &g_shows[0].content.readout;
  assert_string_equal(r->typed, "7\xe2\x88\x92" "2");
  assert_int_equal(r->lines_count, 2);
  assert_string_equal(r->lines[0].left, "2 \xc3\x97 3");
  assert_string_equal(r->lines[1].left, "6 + 1");
  assert_string_equal(r->lines[1].right, "= 7");
  assert_string_equal(r->result, "= 5");

  /* A token that does not hold: as first opened */

  g_token.bytes[g_token.size - 1] = 'x';
  g_nshows = 0;
  run(again, 1);
  assert_int_equal(g_shows[0].content.readout.lines_count, 0);
  assert_string_equal(g_shows[0].content.readout.typed, "");
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_calcapp_first, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calcapp_polish, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calcapp_shown, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calcapp_sum, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calcapp_echo, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calcapp_carried, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calcapp_errors, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calcapp_full, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calcapp_clear, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calcapp_place, setup, teardown),
  };

  return cmocka_run_group_tests_name("calcapp", tests, NULL, NULL);
}
