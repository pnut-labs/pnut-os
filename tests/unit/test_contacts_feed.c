/****************************************************************************
 * pnut-os/tests/unit/test_contacts_feed.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The call history's feed (contacts_feed.c): Telephony's call topic and a
 * fake Telephony's CallInfo into the real Contacts: each call that ended
 * kept once, with its number; one that ended before the feed started not
 * kept again.  No modem: the fake answers CallInfo only.  Made-up numbers
 * only.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/timer.h>

#include "contacts.h"
#include "contacts_feed.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NOW    1790078820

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

static char g_dir[] = "/tmp/pnut-cfeed-XXXXXX";
static FAR struct pnut_loop_s *g_loop;
static FAR struct contacts_s *g_contacts;
static FAR struct cfeed_s *g_feed;
static struct pnut_contacts_client_s g_client;
static FAR struct pnut_publisher_s *g_topic;
static uint64_t g_start;

/* The fake Telephony: the call CallInfo tells of, how often asked, and
 * how many asks to fail first (BUSY, as when four asks wait)
 */

static struct pnut_telephony_server_s g_tel;
static uint32_t g_info_id;
static char g_info_number[33];
static int g_infos;
static int g_info_fails;

/* An answer held back (as Telephony's, waiting on Services) until
 * release(): what CallInfo knew when asked
 */

static bool g_info_hold;
static bool g_held;
static struct pnut_request_s g_held_req;
static pnut_telephony_call_info_t g_held_out;

/* What Contacts' Calls gave at the end */

static pnut_contacts_calls_t g_calls;
static int g_status;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint64_t now_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void tel_info(FAR struct pnut_telephony_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_telephony_call_info_request_t *in,
                     FAR void *arg)
{
  pnut_telephony_call_info_t out;

  g_infos++;
  if (g_info_fails > 0)
    {
      g_info_fails--;
      pnut_telephony_fail(server, req, PNUT_STATUS_BUSY,
                          PNUT_TELEPHONY_ERROR_CODE_BUSY, NULL);
      return;
    }

  memset(&out, 0, sizeof(out));
  out.id = g_info_id;
  strcpy(out.number, g_info_number);
  if (g_info_hold)
    {
      g_info_hold = false;
      g_held = true;
      g_held_req = *req;
      g_held_out = out;
      return;
    }

  pnut_telephony_call_info_reply(server, req, PNUT_STATUS_OK, &out);
}

static void release(void)
{
  assert_true(g_held);
  g_held = false;
  pnut_telephony_call_info_reply(&g_tel, &g_held_req, PNUT_STATUS_OK,
                                 &g_held_out);
}

static const struct pnut_telephony_handlers_s g_tel_handlers =
{
  .call_info = tel_info,
};

static void publish_at(uint32_t id, int64_t began, int state,
                       bool incoming, int reason, uint64_t answered,
                       uint64_t ended)
{
  pnut_telephony_call_t msg;

  memset(&msg, 0, sizeof(msg));
  msg.id = id;
  msg.state = state;
  msg.incoming = incoming;
  msg.began = began;
  msg.answered = answered;
  msg.ended = ended;
  msg.reason = reason;
  assert_int_equal(pnut_telephony_call_publish(g_topic, &msg), 0);
}

static void publish(uint32_t id, int state, bool incoming, int reason,
                    uint64_t answered, uint64_t ended)
{
  publish_at(id, NOW - 60, state, incoming, reason, answered, ended);
}

static void contacts_state(FAR struct pnut_contacts_client_s *client,
                           bool connected, FAR void *arg)
{
}

static void calls_done(FAR struct pnut_contacts_client_s *client,
                       int status, FAR const pnut_contacts_calls_t *out,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  g_status = status;
  if (out != NULL)
    {
      g_calls = *out;
    }
}

static void ask_calls(void)
{
  pnut_contacts_calls_request_t in;

  memset(&in, 0, sizeof(in));
  assert_int_equal(pnut_contacts_calls(&g_client, &in, 0, calls_done,
                                       NULL), 0);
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
  struct contacts_config_s cconfig;
  char store[96];
  int i;

  pnut_loop_defaults(&config);
  config.rundir = g_dir;
  config.timers = 32;
  assert_int_equal(pnut_loop_create(&config, &g_loop), 0);
  assert_int_equal(pnut_telephony_serve(g_loop, "telephony", 0,
                                        &g_tel_handlers, NULL, &g_tel), 0);
  assert_int_equal(pnut_telephony_call_advertise(g_loop, &g_topic), 0);

  /* The last run's call, ended before the feed starts: on the topic */

  publish(1, PNUT_TELEPHONY_CALL_STATE_ENDED, true,
          PNUT_TELEPHONY_CALL_REASON_MISSED, 0, g_start - 5000);

  snprintf(store, sizeof(store), "%s/store", g_dir);
  assert_int_equal(mkdir(store, 0755), 0);
  memset(&cconfig, 0, sizeof(cconfig));
  cconfig.dir     = store;
  cconfig.country = "48";
  contacts_init(g_contacts, &cconfig);
  assert_int_equal(pnut_module_add(g_loop, &g_contacts->module), 0);
  cfeed_init(g_feed, g_contacts, "telephony");
  assert_int_equal(pnut_module_add(g_loop, &g_feed->module), 0);
  assert_int_equal(pnut_contacts_connect(g_loop, CONTACTS_SERVICE,
                                         contacts_state, NULL, &g_client),
                   0);
  for (i = 0; i < nsteps; i++)
    {
      assert_int_equal(pnut_timer_start(g_loop, steps[i].at, 0,
                                        step_timer, (FAR void *)&steps[i],
                                        NULL), 0);
    }

  pnut_loop_run(g_loop);
  pnut_contacts_disconnect(&g_client);
  pnut_topic_unadvertise(g_topic);
  pnut_telephony_close(&g_tel);
  pnut_loop_destroy(g_loop);
  contacts_deinit(g_contacts);
}

static int setup(void **state)
{
  strcpy(g_dir, "/tmp/pnut-cfeed-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  g_contacts = calloc(1, sizeof(*g_contacts));
  g_feed = calloc(1, sizeof(*g_feed));
  assert_non_null(g_contacts);
  assert_non_null(g_feed);
  g_start = now_ms();
  g_info_id = 0;
  g_info_number[0] = '\0';
  g_infos = 0;
  g_info_fails = 0;
  g_info_hold = false;
  g_held = false;
  memset(&g_calls, 0, sizeof(g_calls));
  g_status = -1;
  return 0;
}

static int teardown(void **state)
{
  char cmd[64];

  free(g_contacts);
  free(g_feed);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
  assert_int_equal(system(cmd), 0);
  return 0;
}

/****************************************************************************
 * Name: test_cfeed_mapping
 *
 * Description:
 *   A call that ended, as the history keeps it: answered and for how
 *   long; in and not answered, missed, or declined; out and not
 *   answered.
 ****************************************************************************/

static void test_cfeed_mapping(void **state)
{
  pnut_telephony_call_t in;
  pnut_contacts_call_t out;

  memset(&in, 0, sizeof(in));
  in.id = 4;
  in.incoming = true;
  in.began = NOW;
  in.answered = 10000;
  in.ended = 75400;
  in.reason = PNUT_TELEPHONY_CALL_REASON_REMOTE;
  cfeed_to_call(&in, "+48600000001", &out);
  assert_int_equal(out.direction, PNUT_CONTACTS_CALL_DIRECTION_IN);
  assert_int_equal(out.result, PNUT_CONTACTS_CALL_RESULT_ANSWERED);
  assert_int_equal(out.seconds, 65);
  assert_int_equal(out.began, NOW);
  assert_string_equal(out.number, "+48600000001");
  assert_int_equal(out.id, 0);            /* Contacts' to give */

  in.answered = 0;
  in.reason = PNUT_TELEPHONY_CALL_REASON_MISSED;
  cfeed_to_call(&in, "", &out);
  assert_int_equal(out.result, PNUT_CONTACTS_CALL_RESULT_MISSED);
  assert_int_equal(out.seconds, 0);
  assert_string_equal(out.number, "");

  in.reason = PNUT_TELEPHONY_CALL_REASON_DECLINED;
  cfeed_to_call(&in, "", &out);
  assert_int_equal(out.result, PNUT_CONTACTS_CALL_RESULT_DECLINED);

  in.reason = PNUT_TELEPHONY_CALL_REASON_LOST;
  cfeed_to_call(&in, "", &out);
  assert_int_equal(out.result, PNUT_CONTACTS_CALL_RESULT_MISSED);

  in.incoming = false;
  in.reason = PNUT_TELEPHONY_CALL_REASON_BUSY;
  cfeed_to_call(&in, "", &out);
  assert_int_equal(out.direction, PNUT_CONTACTS_CALL_DIRECTION_OUT);
  assert_int_equal(out.result, PNUT_CONTACTS_CALL_RESULT_UNANSWERED);
}

/****************************************************************************
 * Name: test_cfeed_calls
 *
 * Description:
 *   The last run's call on the topic is not kept again; a call ringing is
 *   asked its number once, and kept missed once it ended (the ended
 *   message again changes nothing); one dialled, answered, ended, kept
 *   with how long it lasted.
 ****************************************************************************/

static void ringing(void)
{
  g_info_id = 2;
  strcpy(g_info_number, "+48600000001");
  publish(2, PNUT_TELEPHONY_CALL_STATE_INCOMING, true,
          PNUT_TELEPHONY_CALL_REASON_NOT_ENDED, 0, 0);
}

static void missed(void)
{
  publish(2, PNUT_TELEPHONY_CALL_STATE_ENDED, true,
          PNUT_TELEPHONY_CALL_REASON_MISSED, 0, now_ms());
}

static void ringing_same(void)
{
  publish(2, PNUT_TELEPHONY_CALL_STATE_INCOMING, true,
          PNUT_TELEPHONY_CALL_REASON_NOT_ENDED, 0, 0);
}

static void missed_again(void)
{
  publish(2, PNUT_TELEPHONY_CALL_STATE_ENDED, true,
          PNUT_TELEPHONY_CALL_REASON_MISSED, 0, now_ms());
}

static void dialled_ended(void)
{
  uint64_t t = now_ms();

  /* Ended at once: its number asked once it ended */

  g_info_id = 3;
  strcpy(g_info_number, "600000002");
  publish(3, PNUT_TELEPHONY_CALL_STATE_ENDED, false,
          PNUT_TELEPHONY_CALL_REASON_HUNG_UP, t, t + 65000);
}

static void test_cfeed_calls(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, ringing },
    { 400, missed },
    { 500, missed_again },
    { 700, dialled_ended },
    { 1000, ask_calls },
    { 1200, NULL },
  };

  run(steps, 6);
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_calls.calls_count, 2);
  assert_int_equal(g_calls.calls[0].direction,
                   PNUT_CONTACTS_CALL_DIRECTION_OUT);
  assert_int_equal(g_calls.calls[0].result,
                   PNUT_CONTACTS_CALL_RESULT_ANSWERED);
  assert_int_equal(g_calls.calls[0].seconds, 65);
  assert_string_equal(g_calls.calls[0].number, "600000002");
  assert_int_equal(g_calls.calls[1].result,
                   PNUT_CONTACTS_CALL_RESULT_MISSED);
  assert_string_equal(g_calls.calls[1].number, "+48600000001");
  assert_int_equal(g_calls.calls[1].began, NOW - 60);
  assert_int_equal(g_infos, 2);
}

/****************************************************************************
 * Name: test_cfeed_restart
 *
 * Description:
 *   Telephony started again counts its calls from 1 again: a call is told
 *   apart by its id and when it began.  Its first call, id 1 as the last
 *   run's, is asked its number and kept; another id 1 that ended at once,
 *   kept too; and after the id 0 Telephony gives as it starts, one more.
 ****************************************************************************/

static void again_ringing(void)
{
  g_info_id = 1;
  strcpy(g_info_number, "+48600000003");
  publish_at(1, NOW, PNUT_TELEPHONY_CALL_STATE_INCOMING, true,
             PNUT_TELEPHONY_CALL_REASON_NOT_ENDED, 0, 0);
}

static void again_missed(void)
{
  publish_at(1, NOW, PNUT_TELEPHONY_CALL_STATE_ENDED, true,
             PNUT_TELEPHONY_CALL_REASON_MISSED, 0, now_ms());
}

static void again_dialled_ended(void)
{
  uint64_t t = now_ms();

  g_info_id = 1;
  strcpy(g_info_number, "+48600000004");
  publish_at(1, NOW + 120, PNUT_TELEPHONY_CALL_STATE_ENDED, false,
             PNUT_TELEPHONY_CALL_REASON_HUNG_UP, t, t + 5000);
}

static void started(void)
{
  publish_at(0, 0, PNUT_TELEPHONY_CALL_STATE_IDLE, false,
             PNUT_TELEPHONY_CALL_REASON_NOT_ENDED, 0, 0);
}

static void started_ringing(void)
{
  g_info_id = 1;
  strcpy(g_info_number, "+48600000005");
  publish_at(1, NOW + 240, PNUT_TELEPHONY_CALL_STATE_INCOMING, true,
             PNUT_TELEPHONY_CALL_REASON_NOT_ENDED, 0, 0);
}

static void started_missed(void)
{
  publish_at(1, NOW + 240, PNUT_TELEPHONY_CALL_STATE_ENDED, true,
             PNUT_TELEPHONY_CALL_REASON_MISSED, 0, now_ms());
}

static void test_cfeed_restart(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, again_ringing },
    { 400, again_missed },
    { 500, again_missed },
    { 600, again_dialled_ended },
    { 800, started },
    { 900, started_ringing },
    { 1000, started_missed },
    { 1300, ask_calls },
    { 1500, NULL },
  };

  run(steps, 9);
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_calls.calls_count, 3);
  assert_string_equal(g_calls.calls[0].number, "+48600000005");
  assert_int_equal(g_calls.calls[0].began, NOW + 240);
  assert_int_equal(g_calls.calls[0].result,
                   PNUT_CONTACTS_CALL_RESULT_MISSED);
  assert_string_equal(g_calls.calls[1].number, "+48600000004");
  assert_int_equal(g_calls.calls[1].began, NOW + 120);
  assert_int_equal(g_calls.calls[1].direction,
                   PNUT_CONTACTS_CALL_DIRECTION_OUT);
  assert_string_equal(g_calls.calls[2].number, "+48600000003");
  assert_int_equal(g_calls.calls[2].began, NOW);
  assert_int_equal(g_infos, 3);
}

/****************************************************************************
 * Name: test_cfeed_info_fails
 *
 * Description:
 *   CallInfo refused while the call rang and as it ended (BUSY): asked
 *   once more a little later, and the call kept with its number.
 ****************************************************************************/

static void test_cfeed_info_fails(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, ringing },
    { 400, missed },
    { 2000, ask_calls },
    { 2200, NULL },
  };

  g_info_fails = 2;
  run(steps, 4);
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_calls.calls_count, 1);
  assert_string_equal(g_calls.calls[0].number, "+48600000001");
  assert_int_equal(g_calls.calls[0].result,
                   PNUT_CONTACTS_CALL_RESULT_MISSED);
  assert_int_equal(g_infos, 3);
}

/****************************************************************************
 * Name: test_cfeed_info_down
 *
 * Description:
 *   CallInfo refused every time: the call kept once, without its number,
 *   after one ask more than it rang and ended with.
 ****************************************************************************/

static void test_cfeed_info_down(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, ringing },
    { 400, missed },
    { 500, missed_again },
    { 2000, ask_calls },
    { 2200, NULL },
  };

  g_info_fails = 100;
  run(steps, 5);
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_calls.calls_count, 1);
  assert_string_equal(g_calls.calls[0].number, "");
  assert_int_equal(g_infos, 3);
}

/****************************************************************************
 * Name: test_cfeed_number_late
 *
 * Description:
 *   Telephony began the call from AT+CLCC before +CLIP told its number:
 *   CallInfo answers it empty while it rings, so it is asked again once it
 *   ended, and kept with the number.  A number withheld stays empty after
 *   that one ask more.
 ****************************************************************************/

static void ringing_unlisted(void)
{
  g_info_id = 2;
  g_info_number[0] = '\0';
  publish(2, PNUT_TELEPHONY_CALL_STATE_INCOMING, true,
          PNUT_TELEPHONY_CALL_REASON_NOT_ENDED, 0, 0);
}

static void clip(void)
{
  strcpy(g_info_number, "+48600000001");
}

static void withheld_ringing(void)
{
  g_info_id = 3;
  g_info_number[0] = '\0';
  publish(3, PNUT_TELEPHONY_CALL_STATE_INCOMING, true,
          PNUT_TELEPHONY_CALL_REASON_NOT_ENDED, 0, 0);
}

static void withheld_missed(void)
{
  publish(3, PNUT_TELEPHONY_CALL_STATE_ENDED, true,
          PNUT_TELEPHONY_CALL_REASON_MISSED, 0, now_ms());
}

static void test_cfeed_number_late(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, ringing_unlisted },
    { 350, clip },
    { 400, missed },
    { 600, withheld_ringing },
    { 700, withheld_missed },
    { 1000, ask_calls },
    { 1200, NULL },
  };

  run(steps, 7);
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_calls.calls_count, 2);
  assert_string_equal(g_calls.calls[0].number, "");
  assert_string_equal(g_calls.calls[1].number, "+48600000001");
  assert_int_equal(g_infos, 4);
}

/****************************************************************************
 * Name: test_cfeed_rings_again
 *
 * Description:
 *   A call under way again with the id and the time of one kept (Telephony
 *   started again within that second) is another: asked its number, and
 *   kept too.
 ****************************************************************************/

static void other_number(void)
{
  strcpy(g_info_number, "+48600000009");
}

static void test_cfeed_rings_again(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, ringing },
    { 400, missed },
    { 450, other_number },
    { 500, missed_again },
    { 600, ringing_same },
    { 700, missed },
    { 1000, ask_calls },
    { 1200, NULL },
  };

  run(steps, 8);
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_calls.calls_count, 2);
  assert_string_equal(g_calls.calls[0].number, "+48600000009");
  assert_string_equal(g_calls.calls[1].number, "+48600000001");
  assert_int_equal(g_infos, 2);
}

/****************************************************************************
 * Name: test_cfeed_held
 *
 * Description:
 *   A call's ask still out as the next call rings and ends: that answer,
 *   the last call's, is not the next one's last word: the next is asked
 *   again, and kept with its number.
 ****************************************************************************/

static void held_dialled_ended(void)
{
  uint64_t t = now_ms();

  g_info_id = 2;
  strcpy(g_info_number, "+48600000002");
  g_info_hold = true;
  publish(2, PNUT_TELEPHONY_CALL_STATE_ENDED, false,
          PNUT_TELEPHONY_CALL_REASON_HUNG_UP, t, t + 5000);
}

static void next_ringing(void)
{
  g_info_id = 3;
  strcpy(g_info_number, "+48600000003");
  publish(3, PNUT_TELEPHONY_CALL_STATE_INCOMING, true,
          PNUT_TELEPHONY_CALL_REASON_NOT_ENDED, 0, 0);
}

static void next_missed(void)
{
  publish(3, PNUT_TELEPHONY_CALL_STATE_ENDED, true,
          PNUT_TELEPHONY_CALL_REASON_MISSED, 0, now_ms());
}

static void test_cfeed_held(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, held_dialled_ended },
    { 400, next_ringing },
    { 500, next_missed },
    { 600, release },
    { 1000, ask_calls },
    { 1200, NULL },
  };

  run(steps, 6);
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_calls.calls_count, 2);
  assert_string_equal(g_calls.calls[0].number, "+48600000003");
  assert_int_equal(g_calls.calls[0].result,
                   PNUT_CONTACTS_CALL_RESULT_MISSED);
  assert_string_equal(g_calls.calls[1].number, "");
  assert_int_equal(g_infos, 2);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_cfeed_mapping),
    cmocka_unit_test_setup_teardown(test_cfeed_calls, setup, teardown),
    cmocka_unit_test_setup_teardown(test_cfeed_restart, setup, teardown),
    cmocka_unit_test_setup_teardown(test_cfeed_info_fails, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_cfeed_info_down, setup, teardown),
    cmocka_unit_test_setup_teardown(test_cfeed_number_late, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_cfeed_rings_again, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_cfeed_held, setup, teardown),
  };

  return cmocka_run_group_tests_name("contacts_feed", tests, NULL, NULL);
}
