/****************************************************************************
 * pnut-os/tests/unit/test_ui_callscr.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A call (callscr.c; the boards T15, PH17, PH18 and PH6): the system UI's
 * own full screen of layer 5, raised by a fake Telephony's call topic over
 * Home; the other end's number asked of the fake's CallInfo, its name of a
 * fake Contacts' Match; Enter answers and Q declines a call ringing here,
 * Q ends one under way, each asked of the fake; the tiles Mute and Hold
 * flipped through the fake and shown as its topic says, the call volume
 * stepped through a real Settings, Audio's settings registered as Audio
 * would; the screen changed in place as the call moves on and gone once it
 * ends; a call that ends while its name is awaited never shown, nor one
 * that ended before the UI started.  Nothing dials: the Telephony is the
 * test's own fake, and the numbers and names are made up.  The pictures go
 * to SCREENS_DIR.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include "pnut/audio.settings.h"
#include "pnut/contacts.pnut.h"
#include "pnut/telephony.pnut.h"
#include "pnut/telephony.topics.h"

#include "settings.h"

#include "blocks.h"
#include "callscr.h"
#include "keymap.h"
#include "text.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The other end: a made-up number and the made-up contact holding it */

#define NUMBER        "+48600000001"
#define NUMBER_SHOWN  "+48 600 000 001"
#define NAME          "Ola Nowak"
#define OTHER         "+48600000002"
#define OTHER_SHOWN   "+48 600 000 002"

/* The softkeys' centres; the tiles' (PH6: under the column, 70 px wide,
 * 6 px apart, in the middle)
 */

#define MIDDLE_X      120
#define RIGHT_X       200
#define KEYS_Y        (320 - 16)
#define MUTE_X        (9 + 35)
#define HOLD_X        (9 + 2 * 76 + 35)
#define TILES_Y       (BLOCK_HEADER_H + 113 + 27)

/* The tiles, as callscr.c numbers them */

#define TILE_MUTE     0
#define TILE_VOLUME   1
#define TILE_HOLD     2

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The fake Telephony: the call as it publishes it, the other end's number
 * CallInfo gives once the call says it is known; what it was asked;
 * CallInfo's answer held back
 */

static struct pnut_telephony_server_s g_tel_server;
static FAR struct pnut_publisher_s *g_call_topic;
static pnut_telephony_call_t g_call;
static char g_number[33];
static int g_infos;
static int g_answers;
static int g_hangups;
static int g_mutes;
static int g_holds;
static int g_tone_sends;
static char g_tones_sent[33];
static uint32_t g_asked_id;
static bool g_info_hold;
static bool g_info_holding;
static struct pnut_request_s g_info_req;

/* The fake Contacts: the number its contact holds; Match's answer held
 * back; what it was asked
 */

static struct pnut_contacts_server_s g_ct_server;
static char g_ct_number[33];
static int g_matches;
static char g_match_asked[33];
static bool g_match_hold;
static bool g_match_holding;
static struct pnut_request_s g_match_req;

/* Settings, real, and Audio's settings registered as Audio's program
 * would (test_call_tiles)
 */

static const struct settings_limits_s g_limits =
{
  .owners    = 4,
  .per_owner = 64,
};

static struct settings_s g_settings;
static struct pnut_module_s g_owner;
static struct pnut_audio_settings_s g_audio;

/* What a step saw, for the test to check after the run */

static bool g_seen[12];
static uint32_t g_serial;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint64_t now_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* The call on the topic, in a state */

static void tell(int state)
{
  g_call.state = state;
  assert_int_equal(pnut_telephony_call_publish(g_call_topic, &g_call), 0);
}

/* A new call, its number known or not yet */

static void call_new(uint32_t id, bool incoming, bool known)
{
  memset(&g_call, 0, sizeof(g_call));
  g_call.id           = id;
  g_call.incoming     = incoming;
  g_call.began        = g_now;
  g_call.number_known = known;
}

/* The call ended, for a reason */

static void call_end(int reason)
{
  g_call.reason = reason;
  g_call.ended  = now_ms();
  tell(PNUT_TELEPHONY_CALL_STATE_ENDED);
}

/* Answered so long ago (ms), as Telephony stamps it (the monotonic
 * clock)
 */

static void call_answered(uint64_t ago)
{
  g_call.answered = now_ms() - ago;
  tell(PNUT_TELEPHONY_CALL_STATE_ACTIVE);
}

/* Answer: the call answered, now */

static void tel_answer(FAR struct pnut_telephony_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_telephony_call_request_t *in,
                       FAR void *arg)
{
  pnut_telephony_reply_t out;

  g_answers++;
  g_asked_id = in->id;
  memset(&out, 0, sizeof(out));
  pnut_telephony_answer_reply(server, req, PNUT_STATUS_OK, &out);
  call_answered(0);
}

/* HangUp: a call ringing here declined, any other hung up */

static void tel_hang_up(FAR struct pnut_telephony_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_telephony_call_request_t *in,
                        FAR void *arg)
{
  pnut_telephony_reply_t out;

  g_hangups++;
  g_asked_id = in->id;
  memset(&out, 0, sizeof(out));
  pnut_telephony_hang_up_reply(server, req, PNUT_STATUS_OK, &out);
  call_end(g_call.state == PNUT_TELEPHONY_CALL_STATE_INCOMING ?
           PNUT_TELEPHONY_CALL_REASON_DECLINED :
           PNUT_TELEPHONY_CALL_REASON_HUNG_UP);
}

/* Mute: the microphone as asked, on the topic */

static void tel_mute(FAR struct pnut_telephony_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_telephony_mute_request_t *in,
                     FAR void *arg)
{
  pnut_telephony_reply_t out;

  g_mutes++;
  g_asked_id = in->id;
  memset(&out, 0, sizeof(out));
  pnut_telephony_mute_reply(server, req, PNUT_STATUS_OK, &out);
  g_call.muted = in->muted;
  tell(g_call.state);
}

/* Hold: only once answered, as Telephony; then on the topic */

static void tel_hold(FAR struct pnut_telephony_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_telephony_hold_request_t *in,
                     FAR void *arg)
{
  pnut_telephony_reply_t out;

  g_holds++;
  g_asked_id = in->id;
  if (g_call.state != PNUT_TELEPHONY_CALL_STATE_ACTIVE)
    {
      pnut_telephony_fail(server, req, PNUT_STATUS_INVALID,
                          PNUT_TELEPHONY_ERROR_CODE_NO_CALL, "no call");
      return;
    }

  memset(&out, 0, sizeof(out));
  pnut_telephony_hold_reply(server, req, PNUT_STATUS_OK, &out);
  g_call.held = in->held;
  tell(g_call.state);
}

/* SendTones: the tones kept for the test, as sent */

static void tel_tones(FAR struct pnut_telephony_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_telephony_tones_request_t *in,
                      FAR void *arg)
{
  pnut_telephony_reply_t out;

  g_tone_sends++;
  g_asked_id = in->id;
  strlcat(g_tones_sent, in->tones, sizeof(g_tones_sent));
  memset(&out, 0, sizeof(out));
  pnut_telephony_send_tones_reply(server, req, PNUT_STATUS_OK, &out);
}

static void tel_info_now(FAR const struct pnut_request_s *req)
{
  pnut_telephony_call_info_t out;

  memset(&out, 0, sizeof(out));
  out.id = g_call.id;
  if (g_call.number_known)
    {
      strcpy(out.number, g_number);
    }

  pnut_telephony_call_info_reply(&g_tel_server, req, PNUT_STATUS_OK, &out);
}

static void tel_info(FAR struct pnut_telephony_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_telephony_call_info_request_t *in,
                     FAR void *arg)
{
  g_infos++;
  if (g_info_hold)
    {
      g_info_hold    = false;
      g_info_holding = true;
      g_info_req     = *req;
      return;
    }

  tel_info_now(req);
}

static const struct pnut_telephony_handlers_s g_tel_handlers =
{
  .answer    = tel_answer,
  .hang_up   = tel_hang_up,
  .mute      = tel_mute,
  .send_tones = tel_tones,
  .call_info = tel_info,
  .hold      = tel_hold,
};

/* Match: the contact, for its number */

static void ct_match_now(FAR const struct pnut_request_s *req)
{
  pnut_contacts_match_t out;

  memset(&out, 0, sizeof(out));
  if (strcmp(g_match_asked, g_ct_number) == 0)
    {
      out.id = 7;
      strcpy(out.name, NAME);
    }

  pnut_contacts_match_reply(&g_ct_server, req, PNUT_STATUS_OK, &out);
}

static void ct_match(FAR struct pnut_contacts_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_contacts_match_request_t *in,
                     FAR void *arg)
{
  g_matches++;
  strcpy(g_match_asked, in->number);
  if (g_match_hold)
    {
      g_match_hold    = false;
      g_match_holding = true;
      g_match_req     = *req;
      return;
    }

  ct_match_now(req);
}

static const struct pnut_contacts_handlers_s g_ct_handlers =
{
  .match = ct_match,
};

static void calls_before(FAR struct pnut_loop_s *loop)
{
  assert_int_equal(pnut_telephony_call_advertise(loop, &g_call_topic), 0);
  assert_int_equal(pnut_telephony_serve(loop, "telephony", 4,
                                        &g_tel_handlers, NULL,
                                        &g_tel_server), 0);
  assert_int_equal(pnut_contacts_serve(loop, "contacts", 4, &g_ct_handlers,
                                       NULL, &g_ct_server), 0);
}

static void calls_after(void)
{
  pnut_contacts_close(&g_ct_server);
  pnut_telephony_close(&g_tel_server);
  pnut_topic_unadvertise(g_call_topic);
}

/* Settings, and Audio's settings registered, beside the fakes */

static void owner_changed(FAR struct pnut_settings_cache_s *cache,
                          int index, FAR void *arg)
{
}

static int owner_start(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  pnut_module_ready(module);
  assert_int_equal(pnut_audio_settings_open(module, owner_changed, NULL,
                                            &g_audio), 0);
  return 0;
}

static void owner_stop(FAR struct pnut_module_s *module,
                       FAR struct pnut_loop_s *loop)
{
  pnut_audio_settings_close(&g_audio);
}

static void settings_before(FAR struct pnut_loop_s *loop)
{
  struct settings_config_s sconfig;

  calls_before(loop);
  memset(&sconfig, 0, sizeof(sconfig));
  sconfig.dir    = g_dir;
  sconfig.limits = g_limits;
  sconfig.delay  = 20;
  settings_init(&g_settings, &sconfig);
  assert_int_equal(pnut_module_add(loop, &g_settings.module), 0);

  memset(&g_owner, 0, sizeof(g_owner));
  g_owner.name  = "audio";
  g_owner.start = owner_start;
  g_owner.stop  = owner_stop;
  assert_int_equal(pnut_module_add(loop, &g_owner), 0);
}

/* What the screen shows */

static FAR const char *top(void)
{
  return ui_top(&g_ui)->cls->name;
}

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

static FAR const char *value(int tile)
{
  return callscr_value(ui_top(&g_ui), tile);
}

static FAR const char *title(void)
{
  FAR struct screen_s *s = ui_top(&g_ui);

  return s->header != NULL ? block_header_text(s->header,
                                               BLOCK_HEADER_TITLE) : "";
}

/* The call screen takes input at once (its arming is the UI's, as the
 * ringing screen's)
 */

static void ready(void)
{
  if (strcmp(top(), "call") == 0)
    {
      ui_top(&g_ui)->armed = 0;
    }
}

static void enter(void)
{
  key(KEYMAP_ENTER, true);
}

/* A call rings here, from the contact's number */

static void rings(void)
{
  call_new(1, true, true);
  tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

/****************************************************************************
 * Name: test_call_incoming
 *
 * Description:
 *   A call rings here with Home open: the call screen over it, as T15
 *   draws it: "Incoming call", "CELLULAR", the contact's name, the number
 *   under it, Answer and Decline (the left softkey blank).  The number
 *   was CallInfo's, the name Match's on it.  E does not answer; Enter
 *   does, once, and the same screen becomes PH6: "Call", "IN A CALL ·
 *   CELLULAR", "Started 14:04 · 2 min"; Q ends it, and Home is back.
 ****************************************************************************/

static void incoming_look(void)
{
  g_seen[0] = strcmp(top(), "call") == 0 &&
              strcmp(title(), UI_T_CALL_INCOMING) == 0 &&
              shows("CELLULAR") && shows(NAME) && shows(NUMBER_SHOWN) &&
              shows(UI_T_ANSWER) && shows(UI_T_DECLINE) &&
              !shows(UI_T_END);
  g_seen[1] = g_infos == 1 && g_matches == 1 &&
              strcmp(g_match_asked, NUMBER) == 0;
  g_serial = ui_top(&g_ui)->serial;
  save("call-incoming");
  ready();
  key('e', false);                        /* Not an answer */
}

static void incoming_answer(void)
{
  g_seen[2] = g_answers == 0;
  enter();
}

static void incoming_active(void)
{
  g_seen[3] = g_answers == 1 && g_asked_id == 1;
  call_answered(150000);                  /* 2 min 30 s ago */
}

static void incoming_active_look(void)
{
  g_seen[4] = strcmp(top(), "call") == 0 &&
              ui_top(&g_ui)->serial == g_serial &&
              strcmp(title(), UI_T_CALL) == 0 &&
              shows("IN A CALL \xc2\xb7 CELLULAR") && shows(NAME) &&
              shows(NUMBER_SHOWN) &&
              shows("Started 14:04 \xc2\xb7 2 min") && shows(UI_T_END) &&
              !shows(UI_T_ANSWER);
  save("call-active");
  key('q', false);
}

static void incoming_gone(void)
{
  g_seen[5] = g_hangups == 1 && g_asked_id == 1 &&
              strcmp(top(), "home") == 0;
}

static void test_call_incoming(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, rings },
    { 700, incoming_look },
    { 800, incoming_answer },
    { 900, incoming_active },
    { 1000, incoming_active_look },
    { 1100, incoming_gone },
    { 1200, NULL },
  };

  int i;

  run(steps, 7);
  for (i = 0; i < 6; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_call_decline
 *
 * Description:
 *   Q declines a call ringing here, and its screen goes; another call's
 *   right softkey, tapped, declines it too; the middle one, tapped,
 *   answers a third, and Enter held a second (the full screen's hold)
 *   answers a fourth.
 ****************************************************************************/

static void decline_q(void)
{
  ready();
  key('q', false);
}

static void decline_gone(void)
{
  g_seen[0] = g_hangups == 1 && g_answers == 0 &&
              g_call.reason == PNUT_TELEPHONY_CALL_REASON_DECLINED &&
              strcmp(top(), "home") == 0;
  call_new(2, true, true);
  tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

static void decline_tap(void)
{
  g_seen[1] = strcmp(top(), "call") == 0;
  ready();
  tap(RIGHT_X, KEYS_Y);
}

static void decline_tapped(void)
{
  g_seen[2] = g_hangups == 2 && g_asked_id == 2 &&
              strcmp(top(), "home") == 0;
  call_new(3, true, true);
  tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

static void decline_middle(void)
{
  ready();
  tap(MIDDLE_X, KEYS_Y);
}

static void decline_answered(void)
{
  g_seen[3] = g_answers == 1 && g_asked_id == 3 &&
              strcmp(top(), "call") == 0;
  call_end(PNUT_TELEPHONY_CALL_REASON_REMOTE);
  call_new(4, true, true);
  tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

static void decline_hold(void)
{
  ready();
  input_key(&g_input, KEYMAP_ENTER, true, true);
}

static void decline_held(void)
{
  input_key(&g_input, KEYMAP_ENTER, true, false);
  g_seen[4] = g_answers == 2 && g_asked_id == 4;
}

static void test_call_decline(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, rings },
    { 600, decline_q },
    { 700, decline_gone },
    { 1200, decline_tap },
    { 1300, decline_tapped },
    { 1800, decline_middle },
    { 1900, decline_answered },
    { 2400, decline_hold },
    { 3600, decline_held },
    { 3700, NULL },
  };

  int i;

  run(steps, 10);
  for (i = 0; i < 5; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_call_outgoing
 *
 * Description:
 *   A call dialled here (PH17): "Call", "CALLING · CELLULAR", the name,
 *   the number, "Calling…", End; the other end rings (PH18): "RINGING ·
 *   CELLULAR", "Ringing…"; answered (PH6): the minutes.  One screen all
 *   along, changed in place; the other end hangs up and it goes.
 ****************************************************************************/

static void outgoing_dial(void)
{
  call_new(5, false, true);
  tell(PNUT_TELEPHONY_CALL_STATE_DIALING);
}

static void outgoing_calling(void)
{
  g_seen[0] = strcmp(top(), "call") == 0 &&
              strcmp(title(), UI_T_CALL) == 0 &&
              shows("CALLING \xc2\xb7 CELLULAR") && shows(NAME) &&
              shows(NUMBER_SHOWN) && shows(UI_T_CALL_CALLING) &&
              shows(UI_T_END) && !shows(UI_T_ANSWER);
  g_serial = ui_top(&g_ui)->serial;
  save("call-calling");
  tell(PNUT_TELEPHONY_CALL_STATE_ALERTING);
}

static void outgoing_ringing(void)
{
  g_seen[1] = ui_top(&g_ui)->serial == g_serial &&
              shows("RINGING \xc2\xb7 CELLULAR") &&
              shows(UI_T_CALL_RINGING) && !shows(UI_T_CALL_CALLING);
  save("call-ringing");
  call_answered(30000);
}

static void outgoing_active(void)
{
  g_seen[2] = ui_top(&g_ui)->serial == g_serial &&
              shows("Started 14:06 \xc2\xb7 under 1 min");
  call_end(PNUT_TELEPHONY_CALL_REASON_REMOTE);
}

static void outgoing_gone(void)
{
  g_seen[3] = strcmp(top(), "home") == 0 && g_hangups == 0;
}

static void test_call_outgoing(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, outgoing_dial },
    { 700, outgoing_calling },
    { 800, outgoing_ringing },
    { 900, outgoing_active },
    { 1000, outgoing_gone },
    { 1100, NULL },
  };

  int i;

  run(steps, 6);
  for (i = 0; i < 4; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_call_private
 *
 * Description:
 *   A call rings with its number not known yet: "Private number", no
 *   line under it, Contacts not asked.  The number comes (the call
 *   announced again, number_known): CallInfo asked again, the name
 *   matched and drawn in place, the same screen.  A number no contact
 *   holds shows in the name's place, alone.
 ****************************************************************************/

static void private_rings(void)
{
  call_new(1, true, false);
  tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

static void private_look(void)
{
  g_seen[0] = strcmp(top(), "call") == 0 &&
              shows(UI_T_CALL_PRIVATE) && !shows(NUMBER_SHOWN) &&
              g_infos == 1 && g_matches == 0;
  g_serial = ui_top(&g_ui)->serial;
  save("call-incoming-private");
  g_call.number_known = true;
  tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

static void private_known(void)
{
  g_seen[1] = ui_top(&g_ui)->serial == g_serial && g_infos == 2 &&
              g_matches == 1 && shows(NAME) && shows(NUMBER_SHOWN) &&
              !shows(UI_T_CALL_PRIVATE);
  call_end(PNUT_TELEPHONY_CALL_REASON_MISSED);
  strcpy(g_number, OTHER);
  call_new(2, true, true);
  tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

static void private_other(void)
{
  g_seen[2] = strcmp(top(), "call") == 0 && shows(OTHER_SHOWN) &&
              !shows(NAME) && !shows(UI_T_CALL_PRIVATE);
}

static void test_call_private(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, private_rings },
    { 700, private_look },
    { 900, private_known },
    { 1600, private_other },
    { 1700, NULL },
  };

  int i;

  run(steps, 5);
  for (i = 0; i < 3; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_call_waits
 *
 * Description:
 *   The first draw waits for the name: not drawn while Match has not
 *   answered (under 0.3 s), drawn with it once it does.  Contacts that
 *   never answer: drawn after 0.3 s with the number, the name in place
 *   later.  A call that rings and stops while its name is awaited is
 *   never shown, and its late answer shows nothing.
 ****************************************************************************/

static void waits_rings(void)
{
  g_match_hold = true;
  rings();
}

static void waits_held(void)
{
  g_seen[0] = g_match_holding && strcmp(top(), "home") == 0;
  g_match_holding = false;
  ct_match_now(&g_match_req);
}

static void waits_named(void)
{
  g_seen[1] = strcmp(top(), "call") == 0 && shows(NAME);
  call_end(PNUT_TELEPHONY_CALL_REASON_MISSED);
  g_match_hold = true;
  call_new(2, true, true);
  tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

static void waits_late(void)
{
  g_seen[2] = g_match_holding && strcmp(top(), "call") == 0 &&
              shows(NUMBER_SHOWN) && !shows(NAME);
  g_match_holding = false;
  ct_match_now(&g_match_req);
}

static void waits_late_named(void)
{
  g_seen[3] = shows(NAME) && shows(NUMBER_SHOWN);
  call_end(PNUT_TELEPHONY_CALL_REASON_MISSED);
  g_match_hold = true;
  call_new(3, true, true);
  tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

static void waits_missed(void)
{
  g_seen[4] = g_match_holding && strcmp(top(), "home") == 0;
  call_end(PNUT_TELEPHONY_CALL_REASON_MISSED);
}

static void waits_answer_late(void)
{
  g_match_holding = false;
  ct_match_now(&g_match_req);
}

static void waits_nothing(void)
{
  g_seen[5] = strcmp(top(), "home") == 0;
}

static void test_call_waits(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, waits_rings },
    { 250, waits_held },
    { 350, waits_named },
    { 1000, waits_late },
    { 1100, waits_late_named },
    { 1250, waits_missed },
    { 1400, waits_answer_late },
    { 2000, waits_nothing },
    { 2100, NULL },
  };

  int i;

  run(steps, 9);
  for (i = 0; i < 6; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_call_info_late
 *
 * Description:
 *   CallInfo's answer comes after the call ended (MISSED): nothing shown,
 *   and the number of the next call is its own, not the old answer's.
 ****************************************************************************/

static void late_rings(void)
{
  g_info_hold = true;
  rings();
}

static void late_missed(void)
{
  g_seen[0] = g_info_holding;
  call_end(PNUT_TELEPHONY_CALL_REASON_MISSED);
}

static void late_answer(void)
{
  g_seen[1] = strcmp(top(), "home") == 0;
  g_info_holding = false;
  tel_info_now(&g_info_req);
}

static void late_after(void)
{
  g_seen[2] = strcmp(top(), "home") == 0 && g_matches == 0;
}

static void test_call_info_late(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, late_rings },
    { 200, late_missed },
    { 500, late_answer },
    { 900, late_after },
    { 1000, NULL },
  };

  int i;

  run(steps, 5);
  for (i = 0; i < 3; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_call_restart
 *
 * Description:
 *   The UI starts with the topic's last call one that ended before: no
 *   screen.  Started again with a call under way (the UI restarted mid
 *   call): the call screen, its minutes, its name.
 ****************************************************************************/

static void ended_before(FAR struct pnut_loop_s *loop)
{
  calls_before(loop);
  call_new(9, true, true);
  call_end(PNUT_TELEPHONY_CALL_REASON_REMOTE);
}

static void active_before(FAR struct pnut_loop_s *loop)
{
  calls_before(loop);
  call_new(9, true, true);
  call_answered(4 * 60000 + 30000);
}

static void restart_none(void)
{
  g_seen[0] = strcmp(top(), "home") == 0 && g_infos == 0;
}

static void restart_shown(void)
{
  g_seen[1] = strcmp(top(), "call") == 0 && shows(NAME) &&
              shows("Started 14:02 \xc2\xb7 4 min");
}

static void test_call_restart(void **state)
{
  static const struct step_s none[] =
  {
    { 700, restart_none },
    { 800, NULL },
  };

  static const struct step_s shown[] =
  {
    { 700, restart_shown },
    { 800, NULL },
  };

  g_before = ended_before;
  run(none, 2);
  g_before = active_before;
  run(shown, 2);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
}

/****************************************************************************
 * Name: test_call_minute
 *
 * Description:
 *   A call answered 59.7 s ago shows "under 1 min"; a moment later,
 *   with nothing told, "1 min": the minute's tick.
 ****************************************************************************/

static void minute_answered(void)
{
  call_new(1, false, true);
  call_answered(59700);
}

static void minute_under(void)
{
  g_seen[0] = shows("Started 14:06 \xc2\xb7 under 1 min");
}

static void minute_one(void)
{
  g_seen[1] = shows("Started 14:06 \xc2\xb7 1 min");
}

static void test_call_minute(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, minute_answered },
    { 200, minute_under },
    { 700, minute_one },
    { 800, NULL },
  };

  run(steps, 4);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
}

/****************************************************************************
 * Name: test_call_tiles
 *
 * Description:
 *   A call dialled: PH17's tiles, Mute focused, "Off"; Volume as the
 *   setting says (6: "3 / 5"); Hold grey, "Not yet".  E flips Mute
 *   through Telephony, shown "On" once the topic says so; Hold is not
 *   asked before the call is answered, and the Keypad softkey is grey.
 *   Answered: Hold no longer grey, D D then E holds it.  A on Volume, E
 *   does nothing; W steps the setting to 8 ("4 / 5"), S five times to 0,
 *   never below.  A tap on Mute flips it back.
 ****************************************************************************/

static void tiles_dial(void)
{
  call_new(5, false, true);
  tell(PNUT_TELEPHONY_CALL_STATE_DIALING);
}

static void tiles_look(void)
{
  FAR struct screen_s *s = ui_top(&g_ui);

  g_seen[0] = strcmp(top(), "call") == 0 && g_ui.calls.focus == TILE_MUTE &&
              shows(UI_T_MUTE) && shows(UI_T_VOLUME) &&
              shows(UI_T_CALL_HOLD) &&
              strcmp(value(TILE_MUTE), UI_T_OFF) == 0 &&
              strcmp(value(TILE_VOLUME), "3 / 5") == 0 &&
              strcmp(value(TILE_HOLD), UI_T_NOT_YET) == 0 &&
              callscr_tile_grey(s, TILE_HOLD) &&
              !callscr_tile_grey(s, TILE_MUTE) && callscr_keypad_grey(s);
  save("call-calling");
  ready();
  key('e', false);
}

static void tiles_muted(void)
{
  g_seen[1] = g_mutes == 1 && g_call.muted &&
              strcmp(value(TILE_MUTE), UI_T_ON) == 0;
  key('d', false);
  key('d', false);
  key('e', false);                        /* Hold: not yet */
}

static void tiles_not_yet(void)
{
  g_seen[2] = g_ui.calls.focus == TILE_HOLD && g_holds == 0;
  call_answered(150000);
}

static void tiles_active(void)
{
  FAR struct screen_s *s = ui_top(&g_ui);

  g_seen[3] = !callscr_tile_grey(s, TILE_HOLD) &&
              !callscr_keypad_grey(s) &&
              strcmp(value(TILE_HOLD), UI_T_OFF) == 0;
  key('e', false);
}

static void tiles_held(void)
{
  g_seen[4] = g_holds == 1 && g_call.held &&
              strcmp(value(TILE_HOLD), UI_T_ON) == 0 &&
              strcmp(value(TILE_MUTE), UI_T_ON) == 0;
  save("call-active-muted-held");
  key('a', false);
  key('e', false);                        /* Volume: nothing */
  key('w', false);
}

static void tiles_louder(void)
{
  g_seen[5] = g_ui.calls.focus == TILE_VOLUME && g_mutes == 1 &&
              g_holds == 1 && strcmp(value(TILE_VOLUME), "4 / 5") == 0 &&
              g_audio.values.volume_call == 8;
  key('s', false);
  key('s', false);
  key('s', false);
  key('s', false);
  key('s', false);
}

static void tiles_quiet(void)
{
  g_seen[6] = strcmp(value(TILE_VOLUME), "0 / 5") == 0 &&
              g_audio.values.volume_call == 0;
  tap(MUTE_X, TILES_Y);
}

static void tiles_tapped(void)
{
  g_seen[7] = g_mutes == 2 && !g_call.muted &&
              g_ui.calls.focus == TILE_MUTE &&
              strcmp(value(TILE_MUTE), UI_T_OFF) == 0;
}

static void test_call_tiles(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, tiles_dial },
    { 900, tiles_look },
    { 1000, tiles_muted },
    { 1100, tiles_not_yet },
    { 1200, tiles_active },
    { 1300, tiles_held },
    { 1600, tiles_louder },
    { 2000, tiles_quiet },
    { 2200, tiles_tapped },
    { 2300, NULL },
  };

  int i;

  g_before = settings_before;
  run(steps, 10);
  for (i = 0; i < 8; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_call_keypad
 *
 * Description:
 *   Dialled, Enter opens no keypad (its softkey grey).  Answered, Enter
 *   opens it over the call (PH21): the name and the minutes in the
 *   header, the number, "in a call", "TONES SENT", the 12 keys, Hide and
 *   End.  Letter keys send their digits as Dial types them, one
 *   SendTones each: E 2, W 1, Q # (not End), A *; O (+) sends nothing; a
 *   tap on 5 sends 5.  Enter hides it, and opens it again with the tones
 *   still shown; the right softkey ends the call, and the tones are gone.
 ****************************************************************************/

static void keypad_dial(void)
{
  input_set_layout(&g_input, "blackberry-q20");
  call_new(5, false, true);
  tell(PNUT_TELEPHONY_CALL_STATE_DIALING);
}

static void keypad_not_yet(void)
{
  ready();
  enter();
}

static void keypad_answered(void)
{
  g_seen[0] = !g_ui.calls.keypad && !shows(UI_T_TONES_HOW);
  call_answered(90000);
}

static void keypad_open(void)
{
  enter();
}

static void keypad_look(void)
{
  FAR struct screen_s *s = ui_top(&g_ui);

  g_seen[1] = g_ui.calls.keypad && strcmp(title(), NAME) == 0 &&
              strcmp(block_header_text(s->header, BLOCK_HEADER_PAGE),
                     "1 min") == 0 &&
              shows(NUMBER_SHOWN) && shows(UI_T_IN_A_CALL) &&
              shows("TONES SENT") && shows(UI_T_TONES_HOW) &&
              shows("1") && shows("5") && shows("JKL") && shows("#") &&
              shows("WXYZ") && shows(UI_T_HIDE) && shows(UI_T_END) &&
              !shows(UI_T_MUTE);
  key('e', false);
  key('w', false);
  key('q', false);
  key('o', false);
  key('a', false);
}

static void keypad_sent(void)
{
  g_seen[2] = g_tone_sends == 4 && strcmp(g_tones_sent, "21#*") == 0 &&
              g_hangups == 0 && shows("2 1 # *") && g_asked_id == 5;
  save("call-keypad");
  tap(120, BLOCK_HEADER_H + 24 + 6 + 13 + 6 + 30 + 6 + 30 + 13);
}

static void keypad_tapped(void)
{
  g_seen[3] = g_tone_sends == 5 && strcmp(g_tones_sent, "21#*5") == 0;
  enter();
}

static void keypad_hidden(void)
{
  g_seen[4] = !g_ui.calls.keypad && strcmp(title(), UI_T_CALL) == 0 &&
              shows(UI_T_MUTE) && !shows(UI_T_TONES_HOW);
  enter();
}

static void keypad_again(void)
{
  g_seen[5] = g_ui.calls.keypad && shows("2 1 # * 5");
  key(KEYMAP_F3, true);
}

static void keypad_ended(void)
{
  g_seen[6] = g_hangups == 1 && g_ui.calls.tones[0] == '\0' &&
              !g_ui.calls.keypad;
}

static void test_call_keypad(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, keypad_dial },
    { 700, keypad_not_yet },
    { 800, keypad_answered },
    { 900, keypad_open },
    { 1000, keypad_look },
    { 1100, keypad_sent },
    { 1200, keypad_tapped },
    { 1300, keypad_hidden },
    { 1400, keypad_again },
    { 1500, keypad_ended },
    { 1600, NULL },
  };

  int i;

  run(steps, 11);
  for (i = 0; i < 7; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_call_rearm
 *
 * Description:
 *   A new call while the screen shows another (here one under way that
 *   Telephony replaced): the screen new again, so Enter at once (meant
 *   for the last call) answers nothing; after its arming (the glass and
 *   UI_ARMED_MS), Enter answers the new call.
 ****************************************************************************/

static void rearm_first(void)
{
  call_new(1, false, true);
  call_answered(30000);
}

static void rearm_new(void)
{
  ready();
  call_new(2, true, true);
  tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

static void rearm_dropped(void)
{
  g_seen[0] = g_answers == 0 && strcmp(top(), "call") == 0 &&
              strcmp(title(), UI_T_CALL_INCOMING) == 0;
}

static void rearm_answered(void)
{
  g_seen[1] = g_answers == 1 && g_asked_id == 2;
}

static void test_call_rearm(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, rearm_first },
    { 700, rearm_new },
    { 750, enter },
    { 900, rearm_dropped },
    { 3300, enter },
    { 3400, rearm_answered },
    { 3500, NULL },
  };

  int i;

  run(steps, 7);
  for (i = 0; i < 2; i++)
    {
      assert_true(g_seen[i]);
    }
}

static int setup(void **state)
{
  fake_setup(state);
  g_before = calls_before;
  g_after  = calls_after;
  g_call_service = "telephony";
  memset(&g_call, 0, sizeof(g_call));
  strcpy(g_number, NUMBER);
  strcpy(g_ct_number, NUMBER);
  g_infos   = 0;
  g_answers = 0;
  g_hangups = 0;
  g_mutes   = 0;
  g_holds   = 0;
  g_tone_sends = 0;
  g_tones_sent[0] = '\0';
  g_asked_id = 0;
  g_info_hold = false;
  g_info_holding = false;
  g_matches = 0;
  g_match_asked[0] = '\0';
  g_match_hold = false;
  g_match_holding = false;
  memset(g_seen, 0, sizeof(g_seen));
  g_serial = 0;
  return 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_call_incoming, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_decline, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_outgoing, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_private, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_waits, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_info_late, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_restart, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_minute, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_tiles, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_rearm, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_keypad, setup,
                                    fake_teardown),
  };

  return cmocka_run_group_tests_name("ui_callscr", tests, NULL, NULL);
}
