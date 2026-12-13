/****************************************************************************
 * pnut-os/tests/unit/test_call.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Telephony's calls (RFC 0030, step 3) against a fake AT channel: each
 * command the call module sends is kept, and the test answers it as the
 * modem would; what it announces, when it wants the speaker, and Hold's
 * answers are kept.  Numbers are made up.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/module.h>

#include "call.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define T_CMDS  16                  /* Commands waiting for an answer */
#define T_MSGS  64                  /* Messages announced */

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct call_test_s
{
  FAR struct pnut_loop_s *loop;
  struct pnut_module_s module;
  struct call_s call;

  /* Commands sent and not answered, oldest first */

  char cmds[T_CMDS][64];
  at_done_t dones[T_CMDS];
  FAR void *args[T_CMDS];
  uint8_t flags[T_CMDS];
  int ncmds;
  bool full;                      /* The AT queue takes nothing */

  /* What was announced, and the speaker */

  pnut_telephony_call_t msgs[T_MSGS];
  int nmsgs;
  bool routed;
  int routes;

  /* Hold's answers; the AT channel taken by others, as the test says */

  int helds[8];
  int nhelds;
  bool busy;
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int call_test_command(FAR void *arg, FAR const char *command,
                             FAR const char *prefix, uint32_t timeout,
                             uint8_t flags, at_done_t done,
                             FAR void *done_arg)
{
  FAR struct call_test_s *t = arg;

  if (t->full)
    {
      return -EBUSY;
    }

  assert_true(t->ncmds < T_CMDS);
  assert_true(timeout > 0);
  strlcpy(t->cmds[t->ncmds], command, sizeof(t->cmds[0]));
  t->dones[t->ncmds] = done;
  t->args[t->ncmds]  = done_arg;
  t->flags[t->ncmds] = flags;
  t->ncmds++;
  return 0;
}

static void call_test_changed(FAR void *arg,
                              FAR const pnut_telephony_call_t *msg)
{
  FAR struct call_test_s *t = arg;

  assert_true(t->nmsgs < T_MSGS);
  t->msgs[t->nmsgs++] = *msg;
}

static void call_test_route(FAR void *arg, bool modem)
{
  FAR struct call_test_s *t = arg;

  assert_true(modem != t->routed);
  t->routed = modem;
  t->routes++;
}

static void call_test_held(FAR void *arg, int result)
{
  FAR struct call_test_s *t = arg;

  assert_true(t->nhelds < 8);
  t->helds[t->nhelds++] = result;
}

/* The AT channel free: no command waiting but the one being answered */

static bool call_test_idle(FAR void *arg)
{
  FAR struct call_test_s *t = arg;

  return t->ncmds == 0 && !t->busy;
}

static const struct call_ops_s g_call_test_ops =
{
  .command = call_test_command,
  .changed = call_test_changed,
  .route   = call_test_route,
  .held    = call_test_held,
  .idle    = call_test_idle,
};

static void call_test_init(FAR struct call_test_s *t)
{
  memset(t, 0, sizeof(*t));
  assert_int_equal(pnut_loop_create(NULL, &t->loop), 0);
  t->module.name = "telephony";
  assert_int_equal(pnut_module_add(t->loop, &t->module), 0);
  call_init(&t->call, &t->module, &g_call_test_ops, t);
}

static void call_test_end(FAR struct call_test_s *t)
{
  call_stop(&t->call);
  pnut_loop_destroy(t->loop);
}

/* The oldest command waiting must be cmd: answered with result, its
 * lines reply ("" for none)
 */

static void call_test_answer(FAR struct call_test_s *t, FAR const char *cmd,
                             int result, FAR const char *reply)
{
  at_done_t done;
  FAR void *arg;

  assert_true(t->ncmds > 0);
  assert_string_equal(t->cmds[0], cmd);

  /* Tones may be a PIN: never logged.  Nothing else is secret */

  assert_int_equal(t->flags[0],
                   strncmp(cmd, "AT+VTS", 6) == 0 ? AT_SECRET : 0);
  done = t->dones[0];
  arg  = t->args[0];
  t->ncmds--;
  memmove(t->cmds[0], t->cmds[1], t->ncmds * sizeof(t->cmds[0]));
  memmove(&t->dones[0], &t->dones[1], t->ncmds * sizeof(t->dones[0]));
  memmove(&t->args[0], &t->args[1], t->ncmds * sizeof(t->args[0]));
  memmove(&t->flags[0], &t->flags[1], t->ncmds * sizeof(t->flags[0]));
  done(arg, result, reply);
}

static FAR const pnut_telephony_call_t *call_test_last(
  FAR struct call_test_s *t)
{
  assert_true(t->nmsgs > 0);
  return &t->msgs[t->nmsgs - 1];
}

/* The modem on, no call listed */

static void call_test_ready(FAR struct call_test_s *t)
{
  call_ready(&t->call);
  call_test_answer(t, "AT+CLCC", 0, "");
  assert_int_equal(t->ncmds, 0);
  assert_int_equal(t->nmsgs, 0);
}

/****************************************************************************
 * Name: test_call_dial
 *
 * Description:
 *   A call dialled: refused while the modem is off; then DIALING at once,
 *   the speaker asked for; ALERTING and ACTIVE as AT+CLCC lists it;
 *   muted; tones sent one at a time; hung up here: ENDED, HUNG_UP, the
 *   microphone unmuted and the speaker given back.  CallInfo has its
 *   number, after its end too.
 *
 ****************************************************************************/

static void test_call_dial(void **state)
{
  FAR const pnut_telephony_call_t *m;
  struct call_test_s t;
  char number[TEL_NUMBER];
  uint32_t id = 0;

  call_test_init(&t);

  assert_int_equal(call_dial(&t.call, "+15550100", &id), -ENODEV);
  assert_int_equal(t.ncmds, 0);
  assert_int_equal(call_info(&t.call, number, sizeof(number)), 0);
  assert_string_equal(number, "");

  call_test_ready(&t);
  assert_int_equal(call_dial(&t.call, "+15550100", &id), 0);
  assert_int_equal(id, 1);
  assert_string_equal(t.cmds[0], "ATD+15550100;");
  m = call_test_last(&t);
  assert_int_equal(m->id, 1);
  assert_int_equal(m->state, PNUT_TELEPHONY_CALL_STATE_DIALING);
  assert_false(m->incoming);
  assert_true(m->began > 0);
  assert_int_equal(m->answered, 0);
  assert_int_equal(m->reason, PNUT_TELEPHONY_CALL_REASON_NOT_ENDED);
  assert_true(t.routed);
  assert_true(call_busy(&t.call));

  /* One at a time */

  assert_int_equal(call_dial(&t.call, "+15550111", &id), -EBUSY);
  assert_int_equal(t.ncmds, 1);

  call_test_answer(&t, "ATD+15550100;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0,
                   "+CLCC: 1,0,3,0,0,\"+15550100\",145\n");
  assert_int_equal(call_test_last(&t)->state,
                   PNUT_TELEPHONY_CALL_STATE_ALERTING);

  /* Nothing changed: nothing announced */

  call_poll(&t.call);
  call_test_answer(&t, "AT+CLCC", 0,
                   "+CLCC: 1,0,3,0,0,\"+15550100\",145\n");
  assert_int_equal(t.nmsgs, 2);

  call_poll(&t.call);
  call_test_answer(&t, "AT+CLCC", 0,
                   "+CLCC: 1,0,0,0,0,\"+15550100\",145\n");
  m = call_test_last(&t);
  assert_int_equal(m->state, PNUT_TELEPHONY_CALL_STATE_ACTIVE);
  assert_true(m->answered > 0);
  assert_int_equal(m->ended, 0);

  assert_int_equal(call_info(&t.call, number, sizeof(number)), 1);
  assert_string_equal(number, "+15550100");

  /* Muted, once the modem has it */

  assert_int_equal(call_mute(&t.call, 1, true), 0);
  assert_false(call_test_last(&t)->muted);
  call_test_answer(&t, "AT+CMUT=1", 0, "");
  assert_true(call_test_last(&t)->muted);
  assert_int_equal(call_mute(&t.call, 0, true), 0);
  assert_int_equal(t.ncmds, 0);

  /* Tones, one command each, in order; more while they go */

  assert_int_equal(call_tones(&t.call, 0, "1#"), 0);
  assert_int_equal(call_tones(&t.call, 1, "*a"), 0);
  call_test_answer(&t, "AT+VTS=1", 0, "");
  call_test_answer(&t, "AT+VTS=#", 0, "");
  call_test_answer(&t, "AT+VTS=*", -EIO, "ERROR\n");
  call_test_answer(&t, "AT+VTS=A", 0, "");
  assert_int_equal(t.ncmds, 0);

  /* Hung up here */

  assert_int_equal(call_hangup(&t.call, 1), 0);
  call_test_answer(&t, "AT+CHUP", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "");
  m = call_test_last(&t);
  assert_int_equal(m->id, 1);
  assert_int_equal(m->state, PNUT_TELEPHONY_CALL_STATE_ENDED);
  assert_int_equal(m->reason, PNUT_TELEPHONY_CALL_REASON_HUNG_UP);
  assert_true(m->ended >= m->answered);
  assert_false(m->muted);
  assert_false(t.routed);
  assert_int_equal(t.routes, 2);
  assert_false(call_busy(&t.call));
  call_test_answer(&t, "AT+CMUT=0", 0, "");
  assert_int_equal(t.ncmds, 0);

  /* Its number stays until the next call */

  assert_int_equal(call_info(&t.call, number, sizeof(number)), 1);
  assert_string_equal(number, "+15550100");
  assert_int_equal(call_hangup(&t.call, 1), -ENOENT);

  /* The next */

  assert_int_equal(call_dial(&t.call, "5550111", &id), 0);
  assert_int_equal(id, 2);
  assert_int_equal(call_info(&t.call, number, sizeof(number)), 2);
  assert_string_equal(number, "5550111");

  call_test_end(&t);
}

/****************************************************************************
 * Name: test_call_incoming
 *
 * Description:
 *   A call ringing here, from RING and +CLIP: answered, then ended by the
 *   other end (REMOTE); one with its number withheld, found by AT+CLCC
 *   alone, that the caller gives up on (MISSED); one declined here
 *   (DECLINED).
 *
 ****************************************************************************/

static void test_call_incoming(void **state)
{
  FAR const pnut_telephony_call_t *m;
  struct call_test_s t;
  char number[TEL_NUMBER];

  call_test_init(&t);
  call_test_ready(&t);

  assert_true(call_urc(&t.call, "RING"));
  assert_int_equal(t.nmsgs, 0);
  assert_true(call_urc(&t.call, "+CLIP: \"5550199\",129,,,,0"));
  m = call_test_last(&t);
  assert_int_equal(m->id, 1);
  assert_int_equal(m->state, PNUT_TELEPHONY_CALL_STATE_INCOMING);
  assert_true(m->incoming);
  assert_true(m->began > 0);
  assert_false(t.routed);
  assert_int_equal(call_info(&t.call, number, sizeof(number)), 1);
  assert_string_equal(number, "5550199");

  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,1,4,0,0,\"5550199\",129\n");
  assert_int_equal(t.nmsgs, 1);

  /* RING again: the same call */

  assert_true(call_urc(&t.call, "RING"));
  assert_int_equal(t.nmsgs, 1);

  assert_int_equal(call_answer(&t.call, 2), -ENOENT);
  assert_int_equal(call_tones(&t.call, 1, "1"), -ENOENT);
  assert_int_equal(call_mute(&t.call, 1, true), -ENOENT);
  assert_int_equal(call_answer(&t.call, 1), 0);
  call_test_answer(&t, "ATA", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,1,0,0,0,\"5550199\",129\n");
  m = call_test_last(&t);
  assert_int_equal(m->state, PNUT_TELEPHONY_CALL_STATE_ACTIVE);
  assert_true(m->answered > 0);
  assert_true(t.routed);

  /* The other end hangs up: VOICE CALL: END and NO CARRIER, both */

  assert_true(call_urc(&t.call, "VOICE CALL: END: 000042"));
  assert_true(call_urc(&t.call, "NO CARRIER"));
  call_test_answer(&t, "AT+CLCC", 0, "");
  m = call_test_last(&t);
  assert_int_equal(m->state, PNUT_TELEPHONY_CALL_STATE_ENDED);
  assert_int_equal(m->reason, PNUT_TELEPHONY_CALL_REASON_REMOTE);
  assert_false(t.routed);
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(t.ncmds, 0);
  assert_int_equal(call_test_last(&t)->reason,
                   PNUT_TELEPHONY_CALL_REASON_REMOTE);

  /* Withheld: RING, and AT+CLCC lists it with no number */

  assert_true(call_urc(&t.call, "RING"));
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,1,4,0,0,\"\",128\n");
  m = call_test_last(&t);
  assert_int_equal(m->id, 2);
  assert_int_equal(m->state, PNUT_TELEPHONY_CALL_STATE_INCOMING);
  assert_int_equal(call_info(&t.call, number, sizeof(number)), 2);
  assert_string_equal(number, "");

  assert_true(call_urc(&t.call, "NO CARRIER"));
  call_test_answer(&t, "AT+CLCC", 0, "");
  m = call_test_last(&t);
  assert_int_equal(m->state, PNUT_TELEPHONY_CALL_STATE_ENDED);
  assert_int_equal(m->reason, PNUT_TELEPHONY_CALL_REASON_MISSED);
  assert_int_equal(m->answered, 0);
  assert_true(m->ended > 0);

  /* Declined here */

  assert_true(call_urc(&t.call, "+CLIP: \"+15550123\",145"));
  assert_int_equal(call_test_last(&t)->id, 3);
  call_test_answer(&t, "AT+CLCC", 0,
                   "+CLCC: 1,1,4,0,0,\"+15550123\",145\n");
  assert_int_equal(call_hangup(&t.call, 0), 0);
  assert_int_equal(call_hangup(&t.call, 3), 0);
  call_test_answer(&t, "AT+CHUP", 0, "");
  assert_int_equal(t.ncmds, 1);
  call_test_answer(&t, "AT+CLCC", 0, "");
  m = call_test_last(&t);
  assert_int_equal(m->reason, PNUT_TELEPHONY_CALL_REASON_DECLINED);
  assert_false(t.routed);
  assert_int_equal(t.ncmds, 0);

  call_test_end(&t);
}

/****************************************************************************
 * Name: test_call_failed
 *
 * Description:
 *   Calls dialled that end before an answer: ATD refused with BUSY, or an
 *   error (FAILED); BUSY or NO ANSWER said while it rings there; ringing
 *   there, then gone (NO_ANSWER); never listed by AT+CLCC (FAILED, a
 *   while after ATD's answer, and AT+CHUP sent); hung up here before the
 *   other end rang (HUNG_UP).
 *
 ****************************************************************************/

static void test_call_failed(void **state)
{
  struct call_test_s t;
  uint32_t id;

  call_test_init(&t);
  call_test_ready(&t);

  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  call_test_answer(&t, "ATD5550100;", -EIO, "BUSY\n");
  assert_int_equal(call_test_last(&t)->state,
                   PNUT_TELEPHONY_CALL_STATE_ENDED);
  assert_int_equal(call_test_last(&t)->reason,
                   PNUT_TELEPHONY_CALL_REASON_BUSY);
  assert_false(t.routed);
  assert_int_equal(t.ncmds, 0);

  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  call_test_answer(&t, "ATD5550100;", -EIO, "+CME ERROR: 3\n");
  assert_int_equal(call_test_last(&t)->reason,
                   PNUT_TELEPHONY_CALL_REASON_FAILED);

  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  call_test_answer(&t, "ATD5550100;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,3,0,0,\"5550100\",129\n");
  assert_true(call_urc(&t.call, "BUSY"));
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(call_test_last(&t)->reason,
                   PNUT_TELEPHONY_CALL_REASON_BUSY);

  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  call_test_answer(&t, "ATD5550100;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,3,0,0,\"5550100\",129\n");
  assert_true(call_urc(&t.call, "NO ANSWER"));
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(call_test_last(&t)->reason,
                   PNUT_TELEPHONY_CALL_REASON_NO_ANSWER);

  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  call_test_answer(&t, "ATD5550100;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,3,0,0,\"5550100\",129\n");
  assert_true(call_urc(&t.call, "NO CARRIER"));
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(call_test_last(&t)->reason,
                   PNUT_TELEPHONY_CALL_REASON_NO_ANSWER);

  /* Not listed yet: kept a while from ATD's answer, a slow one too;
   * then failed, and AT+CHUP sent in case the modem places it after all
   */

  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  assert_int_equal(id, 6);
  t.call.since -= CALL_UNSEEN_MS;
  call_test_answer(&t, "ATD5550100;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(call_test_last(&t)->state,
                   PNUT_TELEPHONY_CALL_STATE_DIALING);
  assert_int_equal(t.ncmds, 0);
  t.call.since -= CALL_UNSEEN_MS;
  call_poll(&t.call);
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(call_test_last(&t)->state,
                   PNUT_TELEPHONY_CALL_STATE_ENDED);
  assert_int_equal(call_test_last(&t)->reason,
                   PNUT_TELEPHONY_CALL_REASON_FAILED);
  assert_false(t.routed);
  assert_int_equal(t.ncmds, 1);
  call_test_answer(&t, "AT+CHUP", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(t.ncmds, 0);
  assert_int_equal(call_test_last(&t)->reason,
                   PNUT_TELEPHONY_CALL_REASON_FAILED);

  /* The same, the modem placing it after all: listed once more, taken up
   * as a call to hang up
   */

  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  call_test_answer(&t, "ATD5550100;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "");
  t.call.since -= CALL_UNSEEN_MS;
  call_poll(&t.call);
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(call_test_last(&t)->reason,
                   PNUT_TELEPHONY_CALL_REASON_FAILED);
  call_test_answer(&t, "AT+CHUP", -EIO, "ERROR\n");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,3,0,0,\"5550100\",129\n");
  assert_int_equal(call_test_last(&t)->id, id + 1);
  assert_int_equal(call_test_last(&t)->state,
                   PNUT_TELEPHONY_CALL_STATE_ALERTING);
  assert_int_equal(call_hangup(&t.call, 0), 0);
  call_test_answer(&t, "AT+CHUP", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(call_test_last(&t)->reason,
                   PNUT_TELEPHONY_CALL_REASON_HUNG_UP);
  assert_int_equal(t.ncmds, 0);

  /* Never listed, but a call ringing here is: FAILED, and no AT+CHUP,
   * which would turn the caller away
   */

  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  call_test_answer(&t, "ATD5550100;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "");
  t.call.since -= CALL_UNSEEN_MS;
  call_poll(&t.call);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,1,4,0,0,\"5550199\",129\n");
  assert_int_equal(t.msgs[t.nmsgs - 2].id, id);
  assert_int_equal(t.msgs[t.nmsgs - 2].reason,
                   PNUT_TELEPHONY_CALL_REASON_FAILED);
  assert_int_equal(call_test_last(&t)->id, id + 1);
  assert_int_equal(call_test_last(&t)->state,
                   PNUT_TELEPHONY_CALL_STATE_INCOMING);
  assert_int_equal(t.ncmds, 0);
  assert_int_equal(call_hangup(&t.call, 0), 0);
  call_test_answer(&t, "AT+CHUP", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(call_test_last(&t)->reason,
                   PNUT_TELEPHONY_CALL_REASON_DECLINED);

  /* Hung up before ATD's answer */

  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  assert_int_equal(call_hangup(&t.call, id), 0);
  call_test_answer(&t, "ATD5550100;", 0, "");
  call_test_answer(&t, "AT+CHUP", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(t.ncmds, 1);
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(call_test_last(&t)->reason,
                   PNUT_TELEPHONY_CALL_REASON_HUNG_UP);

  /* AT+CHUP refused: ATH */

  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  call_test_answer(&t, "ATD5550100;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  assert_int_equal(call_hangup(&t.call, id), 0);
  call_test_answer(&t, "AT+CHUP", -EIO, "ERROR\n");
  call_test_answer(&t, "ATH", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(call_test_last(&t)->reason,
                   PNUT_TELEPHONY_CALL_REASON_HUNG_UP);
  assert_int_equal(t.ncmds, 0);

  call_test_end(&t);
}

/****************************************************************************
 * Name: test_call_refused
 *
 * Description:
 *   What is refused: numbers not of a phone's characters, codes ending in
 *   '#' (and so a PIN's change); requests with no such call, or not in
 *   its state; tones not of DTMF's; a full AT queue, which leaves no call.
 *   An emergency number is any number: dialled.
 *
 ****************************************************************************/

static void test_call_refused(void **state)
{
  struct call_test_s t;
  uint32_t id = 0;

  call_test_init(&t);
  call_test_ready(&t);

  assert_int_equal(call_dial(&t.call, "", &id), -EINVAL);
  assert_int_equal(call_dial(&t.call, "555 0100", &id), -EINVAL);
  assert_int_equal(call_dial(&t.call, "5550100;H", &id), -EINVAL);
  assert_int_equal(call_dial(&t.call, "55+50100", &id), -EINVAL);
  assert_int_equal(call_dial(&t.call, "*#06#", &id), -ENOTSUP);
  assert_int_equal(call_dial(&t.call, "**04*1111*2222*2222#", &id),
                   -ENOTSUP);
  assert_int_equal(t.ncmds, 0);
  assert_int_equal(t.nmsgs, 0);

  assert_int_equal(call_answer(&t.call, 0), -ENOENT);
  assert_int_equal(call_hangup(&t.call, 0), -ENOENT);
  assert_int_equal(call_mute(&t.call, 0, true), -ENOENT);
  assert_int_equal(call_tones(&t.call, 0, "1"), -ENOENT);

  t.full = true;
  assert_int_equal(call_dial(&t.call, "112", &id), -EAGAIN);
  assert_int_equal(t.nmsgs, 0);
  t.full = false;

  assert_int_equal(call_dial(&t.call, "112", &id), 0);
  call_test_answer(&t, "ATD112;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,2,0,0,\"112\",129\n");
  assert_int_equal(call_answer(&t.call, id), -ENOENT);
  assert_int_equal(call_tones(&t.call, id, "1"), -ENOENT);
  call_poll(&t.call);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"112\",129\n");
  assert_int_equal(call_tones(&t.call, id, ""), -EINVAL);
  assert_int_equal(call_tones(&t.call, id, "1x"), -EINVAL);
  assert_int_equal(call_tones(&t.call, id,
                              "123456789012345678901234567890123"),
                   -EINVAL);
  assert_int_equal(call_tones(&t.call, id + 1, "1"), -ENOENT);

  t.full = true;
  assert_int_equal(call_hangup(&t.call, id), -EAGAIN);
  t.full = false;
  assert_int_equal(call_hangup(&t.call, id), 0);
  call_test_answer(&t, "AT+CHUP", 0, "");

  call_test_end(&t);
}

/****************************************************************************
 * Name: test_call_lost
 *
 * Description:
 *   The modem goes while a call is under way: ENDED, LOST, at once, and
 *   nothing dialled until it is back; airplane mode comes on: LOST when
 *   the call goes.  A call already ringing as the modem comes on is
 *   found, and one already answered (Telephony restarted, the modem left
 *   on); the caller's number asked for (AT+CLIP=1) once the SIM is ready
 *   or its phone book read, once each time the modem comes.
 *
 ****************************************************************************/

static void test_call_lost(void **state)
{
  FAR const pnut_telephony_call_t *m;
  struct call_test_s t;
  char number[TEL_NUMBER];
  uint32_t id;
  int n;

  call_test_init(&t);
  call_test_ready(&t);

  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  call_test_answer(&t, "ATD5550100;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  call_gone(&t.call);
  m = call_test_last(&t);
  assert_int_equal(m->state, PNUT_TELEPHONY_CALL_STATE_ENDED);
  assert_int_equal(m->reason, PNUT_TELEPHONY_CALL_REASON_LOST);
  assert_false(t.routed);
  assert_int_equal(call_dial(&t.call, "5550100", &id), -ENODEV);
  assert_false(call_urc(&t.call, "+CMTI: \"ME\",3"));

  /* Back, with a call ringing */

  call_ready(&t.call);
  call_test_answer(&t, "AT+CLCC", 0,
                   "+CLCC: 1,1,4,0,0,\"+15550123\",145\n");
  m = call_test_last(&t);
  assert_int_equal(m->id, 2);
  assert_int_equal(m->state, PNUT_TELEPHONY_CALL_STATE_INCOMING);
  assert_int_equal(call_info(&t.call, number, sizeof(number)), 2);
  assert_string_equal(number, "+15550123");

  assert_int_equal(call_answer(&t.call, 2), 0);
  call_test_answer(&t, "ATA", 0, "");
  call_test_answer(&t, "AT+CLCC", 0,
                   "+CLCC: 1,1,0,0,0,\"+15550123\",145\n");
  call_off_air(&t.call);
  assert_true(call_urc(&t.call, "NO CARRIER"));
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(call_test_last(&t)->reason,
                   PNUT_TELEPHONY_CALL_REASON_LOST);

  /* The caller's number shown: asked again until taken, then not */

  call_sim(&t.call);
  call_sim(&t.call);
  call_test_answer(&t, "AT+CLIP=1", -EIO, "+CME ERROR: SIM busy\n");
  assert_int_equal(t.ncmds, 0);
  assert_true(call_urc(&t.call, "PB DONE"));
  call_test_answer(&t, "AT+CLIP=1", 0, "");
  call_sim(&t.call);
  assert_true(call_urc(&t.call, "PB DONE"));
  assert_int_equal(t.ncmds, 0);

  /* The modem gone and back, a call answered on it: taken up; AT+CLIP
   * asked again
   */

  call_gone(&t.call);
  n = t.nmsgs;
  call_ready(&t.call);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  m = call_test_last(&t);
  assert_int_equal(t.nmsgs, n + 2);
  assert_int_equal(m->id, 3);
  assert_int_equal(m->state, PNUT_TELEPHONY_CALL_STATE_ACTIVE);
  assert_false(m->incoming);
  assert_true(m->answered > 0);
  assert_true(t.routed);
  assert_int_equal(call_hangup(&t.call, 3), 0);
  call_test_answer(&t, "AT+CHUP", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(call_test_last(&t)->reason,
                   PNUT_TELEPHONY_CALL_REASON_HUNG_UP);
  call_sim(&t.call);
  call_test_answer(&t, "AT+CLIP=1", 0, "");
  assert_int_equal(t.ncmds, 0);

  call_test_end(&t);
}

/****************************************************************************
 * Name: test_call_waiting
 *
 * Description:
 *   A second call while one is under way is left alone: not announced,
 *   nothing sent to it.  Once the first ends, it rings as any call, also
 *   when the modem still lists it as waiting; it is declined, or answered.
 *
 ****************************************************************************/

static void test_call_waiting(void **state)
{
  FAR const pnut_telephony_call_t *m;
  struct call_test_s t;
  uint32_t id;
  int n;

  call_test_init(&t);
  call_test_ready(&t);

  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  call_test_answer(&t, "ATD5550100;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  n = t.nmsgs;

  assert_true(call_urc(&t.call, "+CLIP: \"5550199\",129,,,,0"));
  call_poll(&t.call);
  call_test_answer(&t, "AT+CLCC", 0,
                   "+CLCC: 1,0,0,0,0,\"5550100\",129\n"
                   "+CLCC: 2,1,5,0,0,\"5550199\",129\n");
  assert_int_equal(t.nmsgs, n);
  assert_int_equal(t.ncmds, 0);

  /* Ours ends; the other rings */

  assert_true(call_urc(&t.call, "NO CARRIER"));
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 2,1,4,0,0,\"5550199\",129\n");
  m = &t.msgs[t.nmsgs - 2];
  assert_int_equal(m->id, 1);
  assert_int_equal(m->reason, PNUT_TELEPHONY_CALL_REASON_REMOTE);
  m = call_test_last(&t);
  assert_int_equal(m->id, 2);
  assert_int_equal(m->state, PNUT_TELEPHONY_CALL_STATE_INCOMING);
  assert_int_equal(call_hangup(&t.call, 2), 0);
  call_test_answer(&t, "AT+CHUP", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(call_test_last(&t)->reason,
                   PNUT_TELEPHONY_CALL_REASON_DECLINED);

  /* Again, the other still listed as waiting once ours ends: it rings
   * all the same, is answered, and followed by its index
   */

  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  call_test_answer(&t, "ATD5550100;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  call_poll(&t.call);
  call_test_answer(&t, "AT+CLCC", 0,
                   "+CLCC: 1,0,0,0,0,\"5550100\",129\n"
                   "+CLCC: 2,1,5,0,0,\"5550199\",129\n");
  assert_true(call_urc(&t.call, "NO CARRIER"));
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 2,1,5,0,0,\"5550199\",129\n");
  m = call_test_last(&t);
  assert_int_equal(m->id, 4);
  assert_int_equal(m->state, PNUT_TELEPHONY_CALL_STATE_INCOMING);
  assert_true(m->incoming);
  assert_int_equal(t.msgs[t.nmsgs - 2].id, 3);

  call_poll(&t.call);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 2,1,5,0,0,\"5550199\",129\n");
  assert_int_equal(call_test_last(&t)->state,
                   PNUT_TELEPHONY_CALL_STATE_INCOMING);
  assert_int_equal(call_answer(&t.call, 4), 0);
  call_test_answer(&t, "ATA", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 2,1,0,0,0,\"5550199\",129\n");
  m = call_test_last(&t);
  assert_int_equal(m->id, 4);
  assert_int_equal(m->state, PNUT_TELEPHONY_CALL_STATE_ACTIVE);

  call_test_end(&t);
}

/****************************************************************************
 * Name: test_call_hold
 *
 * Description:
 *   Hold: refused before the call is answered; once answered, the
 *   modem's list read first (AT+CLCC), and AT+CHLD=2 sent only from its
 *   answer, the call held once AT+CLCC lists it so (stat 1), announced;
 *   asked as it is, nothing sent; taken off hold the same way; a refused
 *   AT+CHLD changes nothing; refused at once while a second call is
 *   known to wait; cleared at the end.
 *
 ****************************************************************************/

static void test_call_hold(void **state)
{
  FAR const pnut_telephony_call_t *m;
  struct call_test_s t;
  uint32_t id;
  int n;

  call_test_init(&t);
  call_test_ready(&t);

  assert_int_equal(call_hold(&t.call, 0, true), -ENOENT);
  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  assert_int_equal(call_hold(&t.call, 0, true), -ENOENT);
  call_test_answer(&t, "ATD5550100;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,3,0,0,\"5550100\",129\n");
  assert_int_equal(call_hold(&t.call, id, true), -ENOENT);
  call_poll(&t.call);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  m = call_test_last(&t);
  assert_int_equal(m->state, PNUT_TELEPHONY_CALL_STATE_ACTIVE);
  assert_false(m->held);
  assert_int_equal(t.ncmds, 0);

  /* The list first; AT+CHLD=2 from its answer; held once listed so */

  assert_int_equal(call_hold(&t.call, 0, true), -EINPROGRESS);
  assert_int_equal(call_hold(&t.call, 0, true), -EAGAIN);
  assert_int_equal(t.ncmds, 1);
  n = t.nmsgs;
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  assert_int_equal(t.nhelds, 1);
  assert_int_equal(t.helds[0], 0);
  call_test_answer(&t, "AT+CHLD=2", 0, "");
  assert_int_equal(t.nmsgs, n);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,1,0,0,\"5550100\",129\n");
  assert_int_equal(t.nmsgs, n + 1);
  m = call_test_last(&t);
  assert_true(m->held);
  assert_int_equal(m->state, PNUT_TELEPHONY_CALL_STATE_ACTIVE);

  /* As it is: nothing sent; listed again so, nothing announced */

  assert_int_equal(call_hold(&t.call, 0, true), 0);
  assert_int_equal(t.ncmds, 0);
  call_poll(&t.call);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,1,0,0,\"5550100\",129\n");
  assert_int_equal(t.nmsgs, n + 1);

  /* Off hold */

  assert_int_equal(call_hold(&t.call, id, false), -EINPROGRESS);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,1,0,0,\"5550100\",129\n");
  call_test_answer(&t, "AT+CHLD=2", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  assert_int_equal(t.nmsgs, n + 2);
  assert_false(call_test_last(&t)->held);
  assert_int_equal(t.nhelds, 2);
  assert_int_equal(t.helds[1], 0);

  /* Refused: the call read again, as it was */

  assert_int_equal(call_hold(&t.call, 0, true), -EINPROGRESS);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  call_test_answer(&t, "AT+CHLD=2", -EIO, "ERROR\n");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  assert_int_equal(t.nmsgs, n + 2);
  assert_false(call_test_last(&t)->held);

  /* Held, and a second call known to wait: refused, nothing sent */

  call_poll(&t.call);
  call_test_answer(&t, "AT+CLCC", 0,
                   "+CLCC: 1,0,1,0,0,\"5550100\",129\n"
                   "+CLCC: 2,1,5,0,0,\"5550199\",129\n");
  assert_true(call_test_last(&t)->held);
  assert_int_equal(call_hold(&t.call, 0, false), -EALREADY);
  assert_int_equal(t.ncmds, 0);

  /* Ended while held: no longer held */

  assert_int_equal(call_hangup(&t.call, 0), 0);
  call_test_answer(&t, "AT+CHUP", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "");
  m = call_test_last(&t);
  assert_int_equal(m->state, PNUT_TELEPHONY_CALL_STATE_ENDED);
  assert_false(m->held);
  assert_int_equal(call_hold(&t.call, 0, false), -ENOENT);

  call_test_end(&t);
}

/****************************************************************************
 * Name: test_call_hold_waiter
 *
 * Description:
 *   A second call that the last read did not list: found waiting by the
 *   list Hold reads first, no AT+CHLD=2 (it would answer it), WAITING;
 *   the call gone by then, NO_CALL.  A RING or a +CLIP while a call is
 *   under way marks a second call waiting at once, and a +CLIP's number
 *   is not taken for the call under way; Hold is refused then without a
 *   command.  The list no longer showing it, Hold goes.  The modem gone
 *   while the list is read: the answer still comes.
 *
 ****************************************************************************/

static void test_call_hold_waiter(void **state)
{
  struct call_test_s t;
  char number[TEL_NUMBER];

  call_test_init(&t);
  call_test_ready(&t);

  /* A withheld call answered */

  assert_true(call_urc(&t.call, "RING"));
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,1,4,0,0,\"\",128\n");
  assert_int_equal(call_answer(&t.call, 0), 0);
  call_test_answer(&t, "ATA", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,1,0,0,0,\"\",128\n");
  assert_int_equal(call_test_last(&t)->state,
                   PNUT_TELEPHONY_CALL_STATE_ACTIVE);

  /* Only the list Hold reads shows the waiter */

  assert_int_equal(call_hold(&t.call, 0, true), -EINPROGRESS);
  call_test_answer(&t, "AT+CLCC", 0,
                   "+CLCC: 1,1,0,0,0,\"\",128\n"
                   "+CLCC: 2,1,5,0,0,\"5550199\",129\n");
  assert_int_equal(t.ncmds, 0);
  assert_int_equal(t.nhelds, 1);
  assert_int_equal(t.helds[0], -EALREADY);
  assert_false(call_test_last(&t)->held);

  /* Gone from the list: Hold goes */

  call_poll(&t.call);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,1,0,0,0,\"\",128\n");
  assert_int_equal(call_hold(&t.call, 0, true), -EINPROGRESS);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,1,0,0,0,\"\",128\n");
  assert_int_equal(t.helds[1], 0);
  call_test_answer(&t, "AT+CHLD=2", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,1,1,0,0,\"\",128\n");
  assert_true(call_test_last(&t)->held);

  /* A second caller's RING, then its +CLIP: waiting at once, refused
   * without a command; its number not taken for this call.  Listed no
   * more, the RING still refuses Hold a while; then no longer
   */

  assert_true(call_urc(&t.call, "RING"));
  assert_int_equal(call_hold(&t.call, 0, false), -EALREADY);
  call_poll(&t.call);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,1,1,0,0,\"\",128\n");
  assert_int_equal(call_hold(&t.call, 0, false), -EALREADY);
  assert_int_equal(t.ncmds, 0);
  t.call.second_at -= CALL_SECOND_MS;
  assert_int_equal(call_hold(&t.call, 0, false), -EINPROGRESS);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,1,1,0,0,\"\",128\n");
  call_test_answer(&t, "AT+CHLD=2", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,1,0,0,0,\"\",128\n");
  assert_false(call_test_last(&t)->held);

  assert_true(call_urc(&t.call, "+CLIP: \"5550123\",129,,,,0"));
  assert_int_equal(call_hold(&t.call, 0, true), -EALREADY);
  assert_int_equal(t.ncmds, 0);
  assert_false(call_test_last(&t)->number_known);
  call_info(&t.call, number, sizeof(number));
  assert_string_equal(number, "");

  /* The call gone by the time the list is read: NO_CALL */

  call_poll(&t.call);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,1,0,0,0,\"\",128\n");
  t.call.second_at -= CALL_SECOND_MS;
  assert_int_equal(call_hold(&t.call, 0, true), -EINPROGRESS);
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(t.ncmds, 0);
  assert_int_equal(t.nhelds, 4);
  assert_int_equal(t.helds[3], -ENOENT);
  assert_int_equal(call_test_last(&t)->state,
                   PNUT_TELEPHONY_CALL_STATE_ENDED);

  /* The modem gone while the list is read: answered all the same */

  assert_true(call_urc(&t.call, "+CLIP: \"5550123\",129,,,,0"));
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,1,4,0,0,\"5550123\",129\n");
  assert_int_equal(call_answer(&t.call, 0), 0);
  call_test_answer(&t, "ATA", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,1,0,0,0,\"5550123\",129\n");
  assert_int_equal(call_hold(&t.call, 0, true), -EINPROGRESS);
  call_gone(&t.call);
  call_test_answer(&t, "AT+CLCC", -ECANCELED, "");
  assert_int_equal(t.nhelds, 5);
  assert_int_equal(t.helds[4], -ENODEV);

  call_test_end(&t);
}

/****************************************************************************
 * Name: test_call_hold_fresh
 *
 * Description:
 *   What Hold's own read cannot see: a second call's RING between Hold's
 *   AT+CLCC and its answer refuses it (WAITING) though the list is clean;
 *   another call in the list that is not waiting (held, or active)
 *   refuses it too, since AT+CHLD=2 would swap to it; other commands
 *   waiting on the AT channel as the list comes: read again behind them,
 *   AT+CHLD=2 only once nothing else waits; the channel never free:
 *   given up, BUSY.
 *
 ****************************************************************************/

static void test_call_hold_fresh(void **state)
{
  struct call_test_s t;
  uint32_t id;
  int i;

  call_test_init(&t);
  call_test_ready(&t);
  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  call_test_answer(&t, "ATD5550100;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");

  /* A RING while the list is read */

  assert_int_equal(call_hold(&t.call, 0, true), -EINPROGRESS);
  assert_true(call_urc(&t.call, "RING"));
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  assert_int_equal(t.ncmds, 0);
  assert_int_equal(t.nhelds, 1);
  assert_int_equal(t.helds[0], -EALREADY);
  t.call.second_at -= CALL_SECOND_MS;

  /* Another call, held: not waiting, refused all the same */

  assert_int_equal(call_hold(&t.call, 0, true), -EINPROGRESS);
  call_test_answer(&t, "AT+CLCC", 0,
                   "+CLCC: 1,0,0,0,0,\"5550100\",129\n"
                   "+CLCC: 2,1,1,0,0,\"5550199\",129\n");
  assert_int_equal(t.ncmds, 0);
  assert_int_equal(t.helds[1], -EALREADY);
  assert_int_equal(call_hold(&t.call, 0, true), -EALREADY);
  call_poll(&t.call);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");

  /* A tone waits behind the list: read again, AT+CHLD=2 after */

  assert_int_equal(call_hold(&t.call, 0, true), -EINPROGRESS);
  assert_int_equal(call_tones(&t.call, 0, "5"), 0);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  assert_int_equal(t.nhelds, 2);
  assert_int_equal(t.ncmds, 2);
  assert_string_equal(t.cmds[1], "AT+CLCC");
  call_test_answer(&t, "AT+VTS=5", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  assert_int_equal(t.nhelds, 3);
  assert_int_equal(t.helds[2], 0);
  call_test_answer(&t, "AT+CHLD=2", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,1,0,0,\"5550100\",129\n");
  assert_true(call_test_last(&t)->held);

  /* The channel never free: given up after so many reads */

  assert_int_equal(call_hold(&t.call, 0, false), -EINPROGRESS);
  t.busy = true;
  for (i = 0; i < CALL_HOLD_READS; i++)
    {
      assert_int_equal(t.nhelds, 3);
      call_test_answer(&t, "AT+CLCC", 0,
                       "+CLCC: 1,0,1,0,0,\"5550100\",129\n");
    }

  assert_int_equal(t.nhelds, 4);
  assert_int_equal(t.helds[3], -EAGAIN);
  assert_int_equal(t.ncmds, 0);
  t.busy = false;

  call_test_end(&t);
}

/****************************************************************************
 * Name: test_call_number_late
 *
 * Description:
 *   A caller's number that comes after the ring: the call announced
 *   without it (number_known false), then again with it, still ringing,
 *   once +CLIP brings it, or once AT+CLCC lists it; CallInfo has it from
 *   then, and nothing more is announced when it is listed again.  A
 *   number known from the start (+CLIP first, or dialled) is announced
 *   so.
 *
 ****************************************************************************/

static void test_call_number_late(void **state)
{
  FAR const pnut_telephony_call_t *m;
  struct call_test_s t;
  char number[TEL_NUMBER];
  uint32_t id;
  int n;

  call_test_init(&t);
  call_test_ready(&t);

  /* RING, listed without its number; +CLIP brings it */

  assert_true(call_urc(&t.call, "RING"));
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,1,4,0,0,\"\",128\n");
  m = call_test_last(&t);
  assert_int_equal(m->id, 1);
  assert_int_equal(m->state, PNUT_TELEPHONY_CALL_STATE_INCOMING);
  assert_false(m->number_known);
  n = t.nmsgs;

  assert_true(call_urc(&t.call, "+CLIP: \"5550199\",129,,,,0"));
  assert_int_equal(t.nmsgs, n + 1);
  m = call_test_last(&t);
  assert_int_equal(m->id, 1);
  assert_int_equal(m->state, PNUT_TELEPHONY_CALL_STATE_INCOMING);
  assert_true(m->number_known);
  assert_int_equal(call_info(&t.call, number, sizeof(number)), 1);
  assert_string_equal(number, "5550199");

  call_poll(&t.call);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,1,4,0,0,\"5550199\",129\n");
  assert_int_equal(t.nmsgs, n + 1);
  assert_true(call_urc(&t.call, "NO CARRIER"));
  call_test_answer(&t, "AT+CLCC", 0, "");
  m = call_test_last(&t);
  assert_int_equal(m->reason, PNUT_TELEPHONY_CALL_REASON_MISSED);
  assert_true(m->number_known);

  /* RING, listed without it; AT+CLCC brings it */

  assert_true(call_urc(&t.call, "RING"));
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,1,4,0,0,\"\",128\n");
  m = call_test_last(&t);
  assert_int_equal(m->id, 2);
  assert_false(m->number_known);
  n = t.nmsgs;

  call_poll(&t.call);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,1,4,0,0,\"5550123\",129\n");
  assert_int_equal(t.nmsgs, n + 1);
  m = call_test_last(&t);
  assert_int_equal(m->state, PNUT_TELEPHONY_CALL_STATE_INCOMING);
  assert_true(m->number_known);
  assert_int_equal(call_info(&t.call, number, sizeof(number)), 2);
  assert_string_equal(number, "5550123");
  assert_true(call_urc(&t.call, "NO CARRIER"));
  call_test_answer(&t, "AT+CLCC", 0, "");

  /* Known from the start */

  assert_true(call_urc(&t.call, "+CLIP: \"+15550111\",145"));
  m = call_test_last(&t);
  assert_int_equal(m->id, 3);
  assert_true(m->number_known);
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(call_test_last(&t)->state,
                   PNUT_TELEPHONY_CALL_STATE_ENDED);

  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  assert_true(call_test_last(&t)->number_known);

  call_test_end(&t);
}

/****************************************************************************
 * Name: test_call_hangup_again
 *
 * Description:
 *   A hang-up that does not end the call can be tried again: AT+CHUP and
 *   ATH both refused, the call still listed: HangUp sends AT+CHUP again.
 *   AT+CHUP answered OK, the call still listed: HangUp sends ATH.  While a
 *   hang-up is out, a second HangUp sends nothing.  The end is HUNG_UP.
 *
 ****************************************************************************/

static void test_call_hangup_again(void **state)
{
  struct call_test_s t;
  uint32_t id;

  call_test_init(&t);
  call_test_ready(&t);

  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  call_test_answer(&t, "ATD5550100;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");

  /* Both refused: listed still, and tried again */

  assert_int_equal(call_hangup(&t.call, id), 0);
  assert_int_equal(call_hangup(&t.call, id), 0);
  assert_int_equal(t.ncmds, 1);
  call_test_answer(&t, "AT+CHUP", -EIO, "ERROR\n");
  assert_int_equal(call_hangup(&t.call, id), 0);
  assert_int_equal(t.ncmds, 1);
  call_test_answer(&t, "ATH", -EIO, "ERROR\n");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  assert_int_equal(call_test_last(&t)->state,
                   PNUT_TELEPHONY_CALL_STATE_ACTIVE);
  assert_int_equal(t.ncmds, 0);

  assert_int_equal(call_hangup(&t.call, id), 0);
  assert_int_equal(t.ncmds, 1);
  call_test_answer(&t, "AT+CHUP", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  assert_int_equal(t.ncmds, 0);

  /* AT+CHUP taken, the call still listed: ATH */

  assert_int_equal(call_hangup(&t.call, id), 0);
  call_test_answer(&t, "ATH", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(call_test_last(&t)->state,
                   PNUT_TELEPHONY_CALL_STATE_ENDED);
  assert_int_equal(call_test_last(&t)->reason,
                   PNUT_TELEPHONY_CALL_REASON_HUNG_UP);
  assert_int_equal(t.ncmds, 0);

  /* The next call starts with AT+CHUP again */

  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  call_test_answer(&t, "ATD5550100;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,3,0,0,\"5550100\",129\n");
  assert_int_equal(call_hangup(&t.call, id), 0);
  call_test_answer(&t, "AT+CHUP", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(call_test_last(&t)->reason,
                   PNUT_TELEPHONY_CALL_REASON_HUNG_UP);

  /* The modem gone with a hang-up out: none out once it is back */

  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  call_test_answer(&t, "ATD5550100;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  assert_int_equal(call_hangup(&t.call, id), 0);
  call_gone(&t.call);
  call_test_answer(&t, "AT+CHUP", -ECANCELED, "");
  call_ready(&t.call);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  id = call_test_last(&t)->id;
  assert_int_equal(call_hangup(&t.call, id), 0);
  call_test_answer(&t, "AT+CHUP", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(call_test_last(&t)->reason,
                   PNUT_TELEPHONY_CALL_REASON_HUNG_UP);
  assert_int_equal(t.ncmds, 0);

  call_test_end(&t);
}

/****************************************************************************
 * Name: test_call_unmute_owed
 *
 * Description:
 *   The unmute after a muted call refused (outside a call, some firmware
 *   refuses AT+CMUT): sent again once the next call is ACTIVE.  Refused
 *   again: Mute(false) sends it.  A call muted before it is answered
 *   keeps its mute: the unmute owed waits for that call's end.
 *
 ****************************************************************************/

static void test_call_unmute_owed(void **state)
{
  struct call_test_s t;
  uint32_t id;

  call_test_init(&t);
  call_test_ready(&t);

  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  call_test_answer(&t, "ATD5550100;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  assert_int_equal(call_mute(&t.call, id, true), 0);
  call_test_answer(&t, "AT+CMUT=1", 0, "");
  assert_int_equal(call_hangup(&t.call, id), 0);
  call_test_answer(&t, "AT+CHUP", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "");
  call_test_answer(&t, "AT+CMUT=0", -EIO,
                   "+CME ERROR: operation not allowed\n");
  assert_int_equal(t.ncmds, 0);

  /* The next call: unmuted once ACTIVE, not before */

  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  call_test_answer(&t, "ATD5550100;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,3,0,0,\"5550100\",129\n");
  assert_int_equal(t.ncmds, 0);
  call_poll(&t.call);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  assert_int_equal(call_test_last(&t)->state,
                   PNUT_TELEPHONY_CALL_STATE_ACTIVE);
  assert_false(call_test_last(&t)->muted);
  assert_int_equal(t.ncmds, 1);
  call_test_answer(&t, "AT+CMUT=0", -EIO,
                   "+CME ERROR: operation not allowed\n");

  /* Refused again: Mute(false) sends it, and once taken, no more */

  assert_int_equal(call_mute(&t.call, id, false), 0);
  call_test_answer(&t, "AT+CMUT=0", 0, "");
  assert_false(call_test_last(&t)->muted);
  assert_int_equal(call_mute(&t.call, id, false), 0);
  assert_int_equal(t.ncmds, 0);
  assert_int_equal(call_hangup(&t.call, id), 0);
  call_test_answer(&t, "AT+CHUP", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(t.ncmds, 0);

  /* Owed again; the next call muted while it rings there: its mute is
   * kept when it is answered
   */

  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  call_test_answer(&t, "ATD5550100;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  assert_int_equal(call_mute(&t.call, id, true), 0);
  call_test_answer(&t, "AT+CMUT=1", 0, "");
  assert_int_equal(call_hangup(&t.call, id), 0);
  call_test_answer(&t, "AT+CHUP", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "");
  call_test_answer(&t, "AT+CMUT=0", -EIO, "ERROR\n");

  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  call_test_answer(&t, "ATD5550100;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,3,0,0,\"5550100\",129\n");
  assert_int_equal(call_mute(&t.call, id, true), 0);
  call_poll(&t.call);
  call_test_answer(&t, "AT+CMUT=1", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  assert_int_equal(call_test_last(&t)->state,
                   PNUT_TELEPHONY_CALL_STATE_ACTIVE);
  assert_true(call_test_last(&t)->muted);
  assert_int_equal(t.ncmds, 0);

  /* A mute on its way as it is answered: no unmute behind it */

  assert_int_equal(call_hangup(&t.call, id), 0);
  call_test_answer(&t, "AT+CHUP", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "");
  call_test_answer(&t, "AT+CMUT=0", -EIO, "ERROR\n");
  assert_int_equal(call_dial(&t.call, "5550100", &id), 0);
  call_test_answer(&t, "ATD5550100;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,3,0,0,\"5550100\",129\n");
  call_poll(&t.call);
  assert_int_equal(call_mute(&t.call, id, true), 0);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"5550100\",129\n");
  assert_int_equal(t.ncmds, 1);
  call_test_answer(&t, "AT+CMUT=1", 0, "");
  assert_true(call_test_last(&t)->muted);
  assert_int_equal(t.ncmds, 0);

  call_test_end(&t);
}

/****************************************************************************
 * Name: test_call_emergency_after
 *
 * Description:
 *   An emergency number while a call is under way, ringing here or
 *   answered: Telephony knows no emergency numbers, so Dial answers
 *   -EBUSY (IN_CALL) as for any number; which side ends the other call
 *   first is the owner's choice (phone.md P4).  The way that works today:
 *   HangUp, ENDED, then Dial, which goes at once; also when the first
 *   hang-up did not take.
 *
 ****************************************************************************/

static void test_call_emergency_after(void **state)
{
  struct call_test_s t;
  uint32_t id = 0;
  uint32_t in;

  call_test_init(&t);
  call_test_ready(&t);

  /* Ringing here */

  assert_true(call_urc(&t.call, "RING"));
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,1,4,0,0,\"5550199\",129\n");
  in = call_test_last(&t)->id;
  assert_int_equal(call_dial(&t.call, "112", &id), -EBUSY);
  assert_int_equal(t.ncmds, 0);

  /* Declined; refused once, and the call still listed: declined again */

  assert_int_equal(call_hangup(&t.call, in), 0);
  assert_int_equal(call_dial(&t.call, "112", &id), -EBUSY);
  call_test_answer(&t, "AT+CHUP", -EIO, "ERROR\n");
  call_test_answer(&t, "ATH", -EIO, "ERROR\n");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,1,4,0,0,\"5550199\",129\n");
  assert_int_equal(call_hangup(&t.call, in), 0);
  call_test_answer(&t, "AT+CHUP", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(call_test_last(&t)->state,
                   PNUT_TELEPHONY_CALL_STATE_ENDED);
  assert_int_equal(call_test_last(&t)->reason,
                   PNUT_TELEPHONY_CALL_REASON_DECLINED);

  /* ENDED: the emergency number goes at once */

  assert_int_equal(call_dial(&t.call, "112", &id), 0);
  assert_int_equal(id, in + 1);
  assert_int_equal(t.ncmds, 1);
  call_test_answer(&t, "ATD112;", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,2,0,0,\"112\",129\n");
  assert_int_equal(call_test_last(&t)->state,
                   PNUT_TELEPHONY_CALL_STATE_DIALING);
  call_poll(&t.call);
  call_test_answer(&t, "AT+CLCC", 0, "+CLCC: 1,0,0,0,0,\"112\",129\n");
  assert_int_equal(call_test_last(&t)->state,
                   PNUT_TELEPHONY_CALL_STATE_ACTIVE);

  /* Answered, then hung up: the same */

  assert_int_equal(call_dial(&t.call, "911", &in), -EBUSY);
  assert_int_equal(call_hangup(&t.call, id), 0);
  call_test_answer(&t, "AT+CHUP", 0, "");
  call_test_answer(&t, "AT+CLCC", 0, "");
  assert_int_equal(call_test_last(&t)->reason,
                   PNUT_TELEPHONY_CALL_REASON_HUNG_UP);
  assert_int_equal(call_dial(&t.call, "911", &in), 0);
  call_test_answer(&t, "ATD911;", 0, "");

  call_test_end(&t);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_call_dial),
    cmocka_unit_test(test_call_incoming),
    cmocka_unit_test(test_call_failed),
    cmocka_unit_test(test_call_refused),
    cmocka_unit_test(test_call_lost),
    cmocka_unit_test(test_call_waiting),
    cmocka_unit_test(test_call_hold),
    cmocka_unit_test(test_call_hold_waiter),
    cmocka_unit_test(test_call_hold_fresh),
    cmocka_unit_test(test_call_number_late),
    cmocka_unit_test(test_call_hangup_again),
    cmocka_unit_test(test_call_unmute_owed),
    cmocka_unit_test(test_call_emergency_after),
  };

  return cmocka_run_group_tests_name("call", tests, NULL, NULL);
}
