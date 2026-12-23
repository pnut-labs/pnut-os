/****************************************************************************
 * pnut-os/tests/unit/test_appperm.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The apps' permission helper (src/apps/common/appperm.c) against a fake
 * system UI: nothing allowed until it says so; an answer at once, or with
 * the sheet's Permission; one ask at a time; refused, not coming, Back, and
 * the connection lost, each of which allows nothing.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/timer.h>

#include "appperm.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NAME       "ui"
#define INTERNET   APPPERM_INTERNET
#define LOCATION   APPPERM_LOCATION
#define ASK        PNUT_UI_ANSWER_UI_ANSWER_ASK
#define ALLOWED    PNUT_UI_ANSWER_UI_ANSWER_ALLOWED
#define DENIED     PNUT_UI_ANSWER_UI_ANSWER_DENIED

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

static FAR struct pnut_loop_s *g_loop;
static struct pnut_ui_server_s g_server;
static struct pnut_ui_client_s g_client;
static struct appperm_s g_perm;

/* What the fake answers Ask, and how often it was asked */

static int g_status;
static int g_reply;
static bool g_coming;
static int g_asks;
static int g_asked_kind;

/* What the app was told: how often, the last one */

static int g_told;
static int g_told_kind;
static int g_told_answer;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void fake_ask(FAR struct pnut_ui_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_ui_ask_request_t *in, FAR void *arg)
{
  pnut_ui_ask_reply_t out;

  g_asks++;
  g_asked_kind = in->kind;
  if (g_status != PNUT_STATUS_OK)
    {
      pnut_ui_fail(server, req, g_status, PNUT_UI_ERROR_CODE_NOT_LISTED,
                   "not named");
      return;
    }

  memset(&out, 0, sizeof(out));
  out.answer = g_reply;
  out.coming = g_coming;
  pnut_ui_ask_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_ui_handlers_s g_handlers =
{
  .ask = fake_ask,
};

static void state_changed(FAR struct pnut_ui_client_s *client,
                          bool connected, FAR void *arg)
{
}

static void answered(int kind, pnut_ui_answer_t answer, FAR void *arg)
{
  assert_ptr_equal(arg, &g_perm);
  g_told++;
  g_told_kind   = kind;
  g_told_answer = answer;
}

static void told(int times, int kind, int answer)
{
  assert_int_equal(g_told, times);
  assert_int_equal(g_told_kind, kind);
  assert_int_equal(g_told_answer, answer);
}

static void permission(int kind, int answer)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_PERMISSION_TAG;
  ev.kind.permission.kind   = kind;
  ev.kind.permission.answer = answer;
  appperm_event(&g_perm, &ev);
}

static void ask_internet(void)
{
  assert_false(appperm_allowed(&g_perm, INTERNET));
  assert_int_equal(appperm_ask(&g_perm, INTERNET), 0);
  assert_false(appperm_allowed(&g_perm, INTERNET));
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
  char dir[] = "/tmp/pnut-appperm-XXXXXX";
  char cmd[64];
  int i;

  assert_non_null(mkdtemp(dir));
  pnut_loop_defaults(&config);
  config.rundir = dir;
  assert_int_equal(pnut_loop_create(&config, &g_loop), 0);
  assert_int_equal(pnut_ui_serve(g_loop, NAME, 0, &g_handlers, NULL,
                                 &g_server), 0);
  assert_int_equal(pnut_ui_connect(g_loop, NAME, state_changed, NULL,
                                   &g_client), 0);
  g_asks = 0;
  g_told = 0;
  appperm_init(&g_perm, &g_client, answered, &g_perm);
  for (i = 0; i < nsteps; i++)
    {
      assert_int_equal(pnut_timer_start(g_loop, steps[i].at, 0, step_timer,
                                        (FAR void *)&steps[i], NULL), 0);
    }

  assert_int_equal(pnut_loop_run(g_loop), 0);
  pnut_ui_disconnect(&g_client);
  pnut_ui_close(&g_server);
  pnut_loop_destroy(g_loop);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
  assert_int_equal(system(cmd), 0);
}

static int setup(void **state)
{
  g_status = PNUT_STATUS_OK;
  g_reply  = ASK;
  g_coming = false;
  return 0;
}

/* An answer the owner gave before comes at once; for that permission
 * alone; Settings' change of it is followed
 */

static void given(void)
{
  told(1, INTERNET, ALLOWED);
  assert_int_equal(g_asked_kind, INTERNET);
  assert_true(appperm_allowed(&g_perm, INTERNET));
  assert_false(appperm_allowed(&g_perm, LOCATION));

  permission(INTERNET, DENIED);
  told(2, INTERNET, DENIED);
  assert_false(appperm_allowed(&g_perm, INTERNET));

  g_reply = DENIED;
  assert_int_equal(appperm_ask(&g_perm, LOCATION), 0);
}

static void given_location(void)
{
  told(3, LOCATION, DENIED);
  assert_int_equal(g_asked_kind, LOCATION);
  permission(LOCATION, ALLOWED);
  assert_true(appperm_allowed(&g_perm, LOCATION));
  assert_false(appperm_allowed(&g_perm, INTERNET));

  /* No such permission: never allowed, never asked */

  assert_int_equal(appperm_ask(&g_perm, 0), -EINVAL);
  assert_int_equal(appperm_ask(&g_perm, 3), -EINVAL);
  assert_false(appperm_allowed(&g_perm, 0));
  assert_false(appperm_allowed(&g_perm, 3));
  permission(0, ALLOWED);
  permission(3, ALLOWED);
  assert_int_equal(g_told, 4);
}

static void test_appperm_given(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, ask_internet },
    { 200, given },
    { 300, given_location },
    { 400, NULL },
  };

  g_reply = ALLOWED;
  run(steps, 4);
  assert_int_equal(g_asks, 2);
}

/* The sheet to come: nothing told until it is answered, and asked again
 * meanwhile, nothing sent; Back allows nothing, and the next ask goes out
 */

static void waiting(void)
{
  assert_int_equal(g_asks, 1);
  assert_int_equal(g_told, 0);
  ask_internet();
}

static void back(void)
{
  assert_int_equal(g_asks, 1);
  permission(INTERNET, ASK);
  told(1, INTERNET, ASK);
  ask_internet();
}

static void allow(void)
{
  assert_int_equal(g_asks, 2);
  permission(INTERNET, ALLOWED);
  told(2, INTERNET, ALLOWED);
  assert_true(appperm_allowed(&g_perm, INTERNET));
}

static void test_appperm_sheet(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, ask_internet },
    { 200, waiting },
    { 300, back },
    { 400, allow },
    { 500, NULL },
  };

  g_coming = true;
  run(steps, 5);
}

/* Not open, so that no sheet comes; or refused: told ASK, not left
 * waiting, and asked again.  The system UI not answering is told so too,
 * and marked: the owner took nothing back.
 */

static void not_coming(void)
{
  told(1, INTERNET, ASK);
  assert_false(g_perm.failed);
  g_status = PNUT_STATUS_DENIED;
  ask_internet();
}

static void refused(void)
{
  assert_int_equal(g_asks, 2);
  told(2, INTERNET, ASK);
  assert_false(appperm_allowed(&g_perm, INTERNET));
  assert_false(g_perm.failed);
  g_status = PNUT_STATUS_UNAVAILABLE;
  ask_internet();
}

static void unanswered(void)
{
  told(3, INTERNET, ASK);
  assert_true(g_perm.failed);
  permission(INTERNET, ASK);      /* Back, on the sheet */
  told(4, INTERNET, ASK);
  assert_false(g_perm.failed);
}

static void test_appperm_no_sheet(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, ask_internet },
    { 200, not_coming },
    { 300, refused },
    { 400, unanswered },
    { 500, NULL },
  };

  run(steps, 5);
}

/* The connection lost: what was allowed is not, and an ask out is over */

static void lose(void)
{
  told(1, INTERNET, ALLOWED);
  appperm_lost(&g_perm);
  assert_false(appperm_allowed(&g_perm, INTERNET));
  ask_internet();
  appperm_lost(&g_perm);          /* Before its answer */
}

static void lost(void)
{
  assert_int_equal(g_asks, 2);
  assert_int_equal(g_told, 1);
  assert_false(appperm_allowed(&g_perm, INTERNET));
}

static void test_appperm_lost(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, ask_internet },
    { 200, lose },
    { 300, lost },
    { 400, NULL },
  };

  g_reply = ALLOWED;
  run(steps, 4);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup(test_appperm_given, setup),
    cmocka_unit_test_setup(test_appperm_sheet, setup),
    cmocka_unit_test_setup(test_appperm_no_sheet, setup),
    cmocka_unit_test_setup(test_appperm_lost, setup),
  };

  return cmocka_run_group_tests_name("appperm", tests, NULL, NULL);
}
