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
 * would; the keypad's tones sent through the fake, one a key; the screen
 * changed in place as the call moves on, Call ended once it ends, closed
 * by a key (none in its first 500 ms) or after 5 s; the ring played
 * through a fake Audio and a fake Haptics, again every 2.5 s, none under a
 * fake Notifications' Do not disturb; an alarm of a fake Time snoozed by a
 * call, and one that rings during a call beneath it; a call that ends
 * while its name is awaited never shown, nor one that ended before the UI
 * started.  Nothing dials: the Telephony is the test's own fake, and the
 * numbers and names are made up.  The pictures go to SCREENS_DIR.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include "pnut/alarms.pnut.h"
#include "pnut/alarms.topics.h"
#include "pnut/audio.pnut.h"
#include "pnut/audio.settings.h"
#include "pnut/contacts.pnut.h"
#include "pnut/haptics.pnut.h"
#include "pnut/notifications.pnut.h"
#include "pnut/notifications.topics.h"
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
#define TILES_TOP     (BLOCK_HEADER_H + 113)
#define TILES_BOTTOM  (TILES_TOP + 54 - 1)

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

/* The fake Audio and Haptics: the sounds played, the last's handle and
 * what it was; the sounds stopped, the last's handle; the effects, the
 * last; the stops, the last's use
 */

static struct pnut_audio_server_s g_au_server;
static int g_plays;
static uint32_t g_handle;
static char g_play_name[17];
static int g_play_use;
static bool g_play_loop;
static int g_au_stops;
static uint32_t g_au_stopped;
static struct pnut_haptics_server_s g_hp_server;
static int g_effects;
static int g_hp_effect;
static int g_hp_use;
static int g_hp_stops;
static int g_hp_stop_use;

/* The fake Notifications' topic: Do not disturb */

static struct pnut_notifications_server_s g_nf_server;
static FAR struct pnut_publisher_s *g_nf_info;
static uint32_t g_nf_version;

/* The fake Time: one alarm, ringing or not; its Snoozes */

static struct pnut_alarms_server_s g_tm_server;
static FAR struct pnut_publisher_s *g_tm_topic;
static pnut_alarm_t g_alarm;
static uint32_t g_tm_seq;
static int g_snoozes;

/* What a step saw, for the test to check after the run */

static bool g_seen[16];
static uint32_t g_serial;
static int g_at;                  /* g_updates at a step */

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

/* Audio's Play and Stop, Haptics' Effect and Stop */

static void au_play(FAR struct pnut_audio_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_audio_play_request_t *in, FAR void *arg)
{
  pnut_audio_play_reply_t out;

  g_plays++;
  strcpy(g_play_name, in->name);
  g_play_use  = in->use;
  g_play_loop = in->loop;
  memset(&out, 0, sizeof(out));
  out.handle = ++g_handle;
  pnut_audio_play_reply(server, req, PNUT_STATUS_OK, &out);
}

static void au_stop(FAR struct pnut_audio_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_audio_stop_request_t *in, FAR void *arg)
{
  pnut_audio_reply_t out;

  g_au_stops++;
  g_au_stopped = in->handle;
  memset(&out, 0, sizeof(out));
  pnut_audio_stop_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_audio_handlers_s g_au_handlers =
{
  .play = au_play,
  .stop = au_stop,
};

static void hp_effect(FAR struct pnut_haptics_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_haptics_effect_request_t *in,
                      FAR void *arg)
{
  pnut_haptics_reply_t out;

  g_effects++;
  g_hp_effect = in->effect;
  g_hp_use    = in->use;
  memset(&out, 0, sizeof(out));
  pnut_haptics_effect_reply(server, req, PNUT_STATUS_OK, &out);
}

static void hp_stop(FAR struct pnut_haptics_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_haptics_stop_request_t *in,
                    FAR void *arg)
{
  pnut_haptics_reply_t out;

  g_hp_stops++;
  g_hp_stop_use = in->use;
  memset(&out, 0, sizeof(out));
  pnut_haptics_stop_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_haptics_handlers_s g_hp_handlers =
{
  .effect = hp_effect,
  .stop   = hp_stop,
};

/* Notifications: its topic, with Do not disturb or not; nothing posted */

static void nf_publish(bool dnd)
{
  pnut_notifications_info_t info;

  memset(&info, 0, sizeof(info));
  info.version = ++g_nf_version;
  info.dnd     = dnd;
  assert_int_equal(pnut_notifications_info_publish(g_nf_info, &info), 0);
}

static void nf_list(FAR struct pnut_notifications_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_notifications_page_request_t *in,
                    FAR void *arg)
{
  pnut_notifications_page_t out;

  memset(&out, 0, sizeof(out));
  pnut_notifications_list_reply(server, req, PNUT_STATUS_OK, &out);
}

static void nf_questions(FAR struct pnut_notifications_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_notifications_questions_request_t
                         *in, FAR void *arg)
{
  pnut_notifications_questions_t out;

  memset(&out, 0, sizeof(out));
  pnut_notifications_questions_reply(server, req, PNUT_STATUS_OK, &out);
}

static void nf_typing(FAR struct pnut_notifications_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_notifications_typing_request_t *in,
                      FAR void *arg)
{
  pnut_notifications_reply_t out;

  memset(&out, 0, sizeof(out));
  pnut_notifications_typing_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_notifications_handlers_s g_nf_handlers =
{
  .list      = nf_list,
  .questions = nf_questions,
  .typing    = nf_typing,
};

/* Time: the alarm's events, its List and Snooze as Time answers them */

static void tm_tell(int what)
{
  pnut_alarm_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.what = what;
  strcpy(ev.app, g_alarm.app);
  ev.id    = g_alarm.id;
  ev.kind  = g_alarm.kind;
  strcpy(ev.label, g_alarm.label);
  ev.due   = g_alarm.due;
  ev.seq   = ++g_tm_seq;
  assert_int_equal(pnut_alarm_event_publish(g_tm_topic, &ev), 0);
}

static void alarm_rings(void)
{
  memset(&g_alarm, 0, sizeof(g_alarm));
  strcpy(g_alarm.app, "org.pnut.clock");
  g_alarm.id      = 1;
  strcpy(g_alarm.label, "Work");
  g_alarm.on      = true;
  g_alarm.kind    = PNUT_ALARM_KIND_RING;
  g_alarm.snooze  = 10;
  g_alarm.ringing = true;
  g_alarm.rang    = g_now;
  g_alarm.due     = g_now;
  tm_tell(PNUT_ALARM_EVENT_WHAT_DUE);
}

static void tm_list(FAR struct pnut_alarms_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_alarms_list_request_t *in,
                    FAR void *arg)
{
  pnut_alarms_page_t out;

  memset(&out, 0, sizeof(out));
  if (g_alarm.id != 0)
    {
      out.alarms[out.alarms_count++] = g_alarm;
    }

  pnut_alarms_list_reply(server, req, PNUT_STATUS_OK, &out);
}

static void tm_snooze(FAR struct pnut_alarms_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_alarms_snooze_request_t *in,
                      FAR void *arg)
{
  pnut_alarms_reply_t out;

  g_snoozes++;
  g_alarm.ringing = false;
  g_alarm.snoozed++;
  memset(&out, 0, sizeof(out));
  pnut_alarms_snooze_reply(server, req, PNUT_STATUS_OK, &out);
  tm_tell(PNUT_ALARM_EVENT_WHAT_SNOOZED);
}

static const struct pnut_alarms_handlers_s g_tm_handlers =
{
  .list   = tm_list,
  .snooze = tm_snooze,
};

/* The ring's fakes, beside the calls': Audio, Haptics, Notifications */

static void ring_before(FAR struct pnut_loop_s *loop)
{
  calls_before(loop);
  assert_int_equal(pnut_audio_serve(loop, "audio", 4, &g_au_handlers, NULL,
                                    &g_au_server), 0);
  assert_int_equal(pnut_haptics_serve(loop, "haptics", 4, &g_hp_handlers,
                                      NULL, &g_hp_server), 0);
  assert_int_equal(pnut_notifications_info_advertise(loop, &g_nf_info), 0);
  nf_publish(false);
  assert_int_equal(pnut_notifications_serve(loop, "notifications", 4,
                                            &g_nf_handlers, NULL,
                                            &g_nf_server), 0);
}

static void ring_after(void)
{
  pnut_notifications_close(&g_nf_server);
  pnut_topic_unadvertise(g_nf_info);
  pnut_haptics_close(&g_hp_server);
  pnut_audio_close(&g_au_server);
  calls_after();
}

/* Time, beside the calls' */

static void time_before(FAR struct pnut_loop_s *loop)
{
  calls_before(loop);
  assert_int_equal(pnut_alarm_event_advertise(loop, &g_tm_topic), 0);
  assert_int_equal(pnut_alarms_serve(loop, "alarms", 4, &g_tm_handlers,
                                     NULL, &g_tm_server), 0);
}

static void time_after(void)
{
  pnut_alarms_close(&g_tm_server);
  pnut_topic_unadvertise(g_tm_topic);
  calls_after();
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
 *   CELLULAR", "Started 14:04 · 2 min"; Q ends it: Call ended.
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
              strcmp(top(), "call") == 0 &&
              shows("CALL ENDED \xc2\xb7 CELLULAR");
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
 *   along, changed in place; the other end hangs up: Call ended.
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
  g_seen[3] = strcmp(top(), "call") == 0 &&
              shows("CALL ENDED \xc2\xb7 CELLULAR") && g_hangups == 0;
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
 * Name: test_call_match_late
 *
 * Description:
 *   Match's answer for a call that rang and stopped comes once the next
 *   call rings, its number withheld: that call stays "Private number",
 *   never the last caller's name.
 ****************************************************************************/

static void match_late_missed(void)
{
  g_seen[0] = g_match_holding;
  call_end(PNUT_TELEPHONY_CALL_REASON_MISSED);
  call_new(2, true, false);
  tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

static void match_late_answer(void)
{
  g_match_holding = false;
  ct_match_now(&g_match_req);
}

static void match_late_look(void)
{
  g_seen[1] = strcmp(top(), "call") == 0 && shows(UI_T_CALL_PRIVATE) &&
              !shows(NAME);
}

static void test_call_match_late(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, waits_rings },
    { 200, match_late_missed },
    { 300, match_late_answer },
    { 900, match_late_look },
    { 1000, NULL },
  };

  run(steps, 5);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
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
 * Name: test_call_ended
 *
 * Description:
 *   A call answered 4 min 30 s ago ends at the other end: Call ended
 *   (PH19), "CALL ENDED · CELLULAR", the name, the number, "14:02 – 14:07
 *   · 4 min", Close; no tiles, no End.  A key at once (the glass not yet
 *   showing it) does nothing; then any key closes it.  A call dialled
 *   that finds the other end busy: "BUSY · CELLULAR", when it was
 *   dialled; gone by itself after 5 s.  No answer, failed while its name
 *   was awaited, and lost unanswered say so; lost once answered, "Call
 *   ended".
 ****************************************************************************/

static void ended_call(void)
{
  call_new(1, true, true);
  call_answered(270000);
}

static void ended_remote(void)
{
  ready();                                /* Its first arming over */
  call_end(PNUT_TELEPHONY_CALL_REASON_REMOTE);
}

static void ended_at_once(void)
{
  key('x', false);                        /* New again: nothing */
}

static void ended_look(void)
{
  g_seen[0] = strcmp(top(), "call") == 0 &&
              shows("CALL ENDED \xc2\xb7 CELLULAR") && shows(NAME) &&
              shows(NUMBER_SHOWN) &&
              shows("14:02 \xe2\x80\x93 14:07 \xc2\xb7 4 min") &&
              shows(UI_T_CLOSE) && !shows(UI_T_END) && !shows(UI_T_MUTE);
  save("call-ended");
  ready();
  key('x', false);
}

static void ended_closed(void)
{
  g_seen[1] = strcmp(top(), "home") == 0 && g_hangups == 0;
  call_new(2, false, true);
  tell(PNUT_TELEPHONY_CALL_STATE_DIALING);
}

static void ended_busy(void)
{
  call_end(PNUT_TELEPHONY_CALL_REASON_BUSY);
}

static void ended_busy_look(void)
{
  g_seen[2] = strcmp(top(), "call") == 0 &&
              shows("BUSY \xc2\xb7 CELLULAR") && shows("14:07") &&
              shows(UI_T_CLOSE);
  save("call-ended-busy");
}

static void ended_busy_gone(void)
{
  g_seen[3] = strcmp(top(), "home") == 0;
  call_new(3, false, true);
  tell(PNUT_TELEPHONY_CALL_STATE_DIALING);
}

static void ended_no_answer(void)
{
  call_end(PNUT_TELEPHONY_CALL_REASON_NO_ANSWER);
}

static void ended_no_answer_look(void)
{
  g_seen[4] = shows("NO ANSWER \xc2\xb7 CELLULAR");
  g_match_hold = true;
  call_new(4, false, true);
  tell(PNUT_TELEPHONY_CALL_STATE_DIALING);
  call_end(PNUT_TELEPHONY_CALL_REASON_FAILED);
}

static void ended_failed(void)
{
  g_seen[5] = strcmp(top(), "call") == 0 &&
              shows("CALL FAILED \xc2\xb7 CELLULAR");
  call_new(5, false, true);
  tell(PNUT_TELEPHONY_CALL_STATE_DIALING);
  call_end(PNUT_TELEPHONY_CALL_REASON_LOST);
}

static void ended_lost(void)
{
  g_seen[6] = shows("CALL FAILED \xc2\xb7 CELLULAR");
  call_new(6, false, true);
  call_answered(1000);
  call_end(PNUT_TELEPHONY_CALL_REASON_LOST);
}

static void ended_lost_answered(void)
{
  g_seen[7] = shows("CALL ENDED \xc2\xb7 CELLULAR");
}

static void test_call_ended(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, ended_call },
    { 700, ended_remote },
    { 750, ended_at_once },
    { 800, ended_look },
    { 900, ended_closed },
    { 1500, ended_busy },
    { 1700, ended_busy_look },
    { 7000, ended_busy_gone },
    { 7600, ended_no_answer },
    { 7800, ended_no_answer_look },
    { 8000, ended_failed },
    { 8200, ended_lost },
    { 8400, ended_lost_answered },
    { 8500, NULL },
  };

  int i;

  run(steps, 14);
  for (i = 0; i < 8; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_call_ring
 *
 * Description:
 *   A call ringing here rings: Audio's "ring" of the use RING, not looped,
 *   at once and again 2.5 s later; Haptics' ring effect once.  Answered,
 *   the last sound stopped by its handle, the vibration by its use.  A
 *   call declined and one missed stop it too.  Under Do not disturb, a
 *   call rings silently: no sound, no vibration.
 ****************************************************************************/

static void ring_rings(void)
{
  g_hp_stops = 0;                         /* The UI's at its start */
  rings();
}

static void ring_first(void)
{
  g_seen[0] = g_plays == 1 && strcmp(g_play_name, "ring") == 0 &&
              g_play_use == PNUT_AUDIO_USE_AUDIO_USE_RING && !g_play_loop &&
              g_effects == 1 &&
              g_hp_effect == PNUT_HAPTICS_EFFECT_NAME_HAPTICS_EFFECT_RING &&
              g_hp_use == PNUT_HAPTICS_USE_HAPTICS_USE_RING &&
              g_au_stops == 0 && g_hp_stops == 0;
}

static void ring_again(void)
{
  g_seen[1] = g_plays == 2 && g_effects == 1;
  ready();
  enter();
}

static void ring_answered(void)
{
  g_seen[2] = g_answers == 1 && g_au_stops == 1 && g_au_stopped == 2 &&
              g_hp_stops == 1 &&
              g_hp_stop_use == PNUT_HAPTICS_USE_HAPTICS_USE_RING;
  call_end(PNUT_TELEPHONY_CALL_REASON_REMOTE);
  call_new(2, true, true);
  tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

static void ring_decline(void)
{
  g_seen[3] = g_plays == 3 && g_effects == 2;
  ready();
  key('q', false);
}

static void ring_declined(void)
{
  g_seen[4] = g_au_stops == 2 && g_au_stopped == 3 && g_hp_stops == 2;
  call_new(3, true, true);
  tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

static void ring_miss(void)
{
  call_end(PNUT_TELEPHONY_CALL_REASON_MISSED);
}

static void ring_missed(void)
{
  g_seen[5] = g_plays == 4 && g_au_stops == 3 && g_au_stopped == 4 &&
              g_hp_stops == 3 && strcmp(top(), "home") == 0;
  nf_publish(true);
}

static void ring_dnd(void)
{
  call_new(4, true, true);
  tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

static void ring_silent(void)
{
  g_seen[6] = strcmp(top(), "call") == 0 && g_plays == 4 &&
              g_effects == 3;
}

static void test_call_ring(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, ring_rings },
    { 500, ring_first },
    { 3000, ring_again },
    { 3200, ring_answered },
    { 3800, ring_decline },
    { 4000, ring_declined },
    { 4400, ring_miss },
    { 4600, ring_missed },
    { 4800, ring_dnd },
    { 5600, ring_silent },
    { 5700, NULL },
  };

  int i;

  g_before = ring_before;
  g_after  = ring_after;
  g_notifications = "notifications";
  run(steps, 11);
  for (i = 0; i < 7; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_call_snooze
 *
 * Description:
 *   An alarm rings; a call comes: the alarm snoozed (once, as a key on its
 *   screen would), the call's screen on top.  An alarm that rings during
 *   a call goes beneath the call's screen, which stays on top; once the
 *   call ended and Call ended closed, the alarm's screen is there.
 ****************************************************************************/

static void snooze_alarm(void)
{
  alarm_rings();
}

static void snooze_call(void)
{
  g_seen[0] = strcmp(top(), "ring") == 0;
  rings();
}

static void snooze_look(void)
{
  g_seen[1] = g_snoozes == 1 && strcmp(top(), "call") == 0 &&
              g_ui.ring.count == 0;
  ready();
  enter();
}

static void snooze_again(void)
{
  alarm_rings();
}

static void snooze_beneath(void)
{
  g_seen[2] = strcmp(top(), "call") == 0 && g_ui.depth >= 3 &&
              strcmp(g_ui.stack[g_ui.depth - 2]->cls->name, "ring") == 0 &&
              g_snoozes == 1;
  call_end(PNUT_TELEPHONY_CALL_REASON_REMOTE);
}

static void snooze_close(void)
{
  ready();
  key('x', false);
}

static void snooze_ring(void)
{
  g_seen[3] = strcmp(top(), "ring") == 0 && g_snoozes == 1;
}

static void test_call_snooze(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, snooze_alarm },
    { 500, snooze_call },
    { 1000, snooze_look },
    { 1200, snooze_again },
    { 1600, snooze_beneath },
    { 1800, snooze_close },
    { 2000, snooze_ring },
    { 2100, NULL },
  };

  int i;

  g_before = time_before;
  g_after  = time_after;
  g_alarms = "alarms";
  run(steps, 8);
  for (i = 0; i < 4; i++)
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
 * Name: test_call_tel_gone
 *
 * Description:
 *   Telephony goes with a call under way (no topic says so): Call ended,
 *   never left up, and gone after its 5 s.  Telephony back, started again,
 *   its first call is id 1 again: shown as a new call, its number asked
 *   again, though call 1 was the one whose Call ended closed.
 ****************************************************************************/

static void gone_call(void)
{
  call_new(1, true, true);
  call_answered(60000);
}

static void gone_tel(void)
{
  g_seen[0] = strcmp(top(), "call") == 0 && g_infos == 1;
  pnut_telephony_close(&g_tel_server);
}

static void gone_look(void)
{
  g_seen[1] = strcmp(top(), "call") == 0 &&
              shows("CALL ENDED \xc2\xb7 CELLULAR");
  assert_int_equal(pnut_telephony_serve(g_loop, "telephony", 4,
                                        &g_tel_handlers, NULL,
                                        &g_tel_server), 0);
}

static void gone_closed(void)
{
  g_seen[2] = strcmp(top(), "home") == 0;
  call_new(1, true, true);
  tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

static void gone_again(void)
{
  g_seen[3] = strcmp(top(), "call") == 0 &&
              strcmp(title(), UI_T_CALL_INCOMING) == 0 && g_infos == 2 &&
              shows(NAME);
}

static void test_call_tel_gone(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, gone_call },
    { 700, gone_tel },
    { 900, gone_look },
    { 6200, gone_closed },
    { 7500, gone_again },
    { 7600, NULL },
  };

  int i;

  run(steps, 6);
  for (i = 0; i < 4; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_call_rearm
 *
 * Description:
 *   A new call while the screen shows another (here one under way, its
 *   keypad open, that Telephony replaced): the screen new again, the
 *   keypad closed with its typing, so Enter at once (meant for the last
 *   call) answers nothing; after its arming (the glass and UI_ARMED_MS),
 *   Enter answers the new call.  The same with the last call's
 *   Call ended still up.
 ****************************************************************************/

static void rearm_first(void)
{
  call_new(1, false, true);
  call_answered(30000);
}

static void rearm_keypad(void)
{
  ready();
  enter();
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
              !g_ui.calls.keypad && !shows(UI_T_TONES_HOW) &&
              strcmp(title(), UI_T_CALL_INCOMING) == 0;
}

static void rearm_answered(void)
{
  g_seen[1] = g_answers == 1 && g_asked_id == 2;
  call_end(PNUT_TELEPHONY_CALL_REASON_REMOTE);
}

static void rearm_after_end(void)
{
  g_seen[2] = shows("CALL ENDED \xc2\xb7 CELLULAR");
  ready();
  call_new(3, true, true);
  tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

static void rearm_dropped_again(void)
{
  g_seen[3] = g_answers == 1 && strcmp(top(), "call") == 0 &&
              strcmp(title(), UI_T_CALL_INCOMING) == 0;
}

static void rearm_answered_again(void)
{
  g_seen[4] = g_answers == 2 && g_asked_id == 3;
}

static void test_call_rearm(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, rearm_first },
    { 600, rearm_keypad },
    { 700, rearm_new },
    { 750, enter },
    { 900, rearm_dropped },
    { 3300, enter },
    { 3400, rearm_answered },
    { 3600, rearm_after_end },
    { 3650, enter },
    { 3800, rearm_dropped_again },
    { 6200, enter },
    { 6300, rearm_answered_again },
    { 6400, NULL },
  };

  int i;

  run(steps, 13);
  for (i = 0; i < 5; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_call_quiet
 *
 * Description:
 *   Only what changes reaches the glass: a key that changes nothing (A on
 *   Mute, the first tile) and the topic telling the call again as it is
 *   send no update; Mute flipped sends one within the tiles' row.
 ****************************************************************************/

static void quiet_call(void)
{
  call_new(1, false, true);
  call_answered(30000);
}

static void quiet_still(void)
{
  ready();
  g_at = g_updates;
  key('a', false);
  tell(PNUT_TELEPHONY_CALL_STATE_ACTIVE);
}

static void quiet_none(void)
{
  g_seen[0] = g_updates == g_at && g_ui.calls.focus == TILE_MUTE;
  updates_mark();
  g_at = g_updates;
  key('e', false);
}

static void quiet_flip(void)
{
  g_seen[1] = g_updates > g_at && g_upd_top >= TILES_TOP &&
              g_upd_bottom <= TILES_BOTTOM &&
              strcmp(value(TILE_MUTE), UI_T_ON) == 0;
}

static void test_call_quiet(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, quiet_call },
    { 2500, quiet_still },
    { 2900, quiet_none },
    { 3300, quiet_flip },
    { 3400, NULL },
  };

  run(steps, 5);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
}

/****************************************************************************
 * Name: test_call_forget
 *
 * Description:
 *   A key pressed for the screen beneath acts on no call screen armed
 *   after it.  An alarm rings; Enter goes down to snooze it; a call comes,
 *   its screen over the alarm's (both take holds); Enter let go once the
 *   call's screen takes keys answers nothing (nor snoozes again).  Call
 *   ended up, Enter down; a new call redraws it in place; Enter held past
 *   its second (its hold, which answers) answers nothing either.  A fresh
 *   Enter then answers.  Call ended up again, a finger on Close; a new
 *   call makes that softkey Decline; the finger lifted declines nothing,
 *   a fresh tap does.
 ****************************************************************************/

static void enter_down(void)
{
  input_key(&g_input, KEYMAP_ENTER, true, true);
}

static void enter_up(void)
{
  input_key(&g_input, KEYMAP_ENTER, true, false);
}

static void forget_alarm_down(void)
{
  g_seen[0] = strcmp(top(), "ring") == 0;
  ui_top(&g_ui)->armed = 0;
  enter_down();
  rings();
}

static void forget_ready(void)
{
  g_seen[1] = strcmp(top(), "call") == 0 && g_snoozes == 1;
  ready();                                /* Its arming over */
}

static void forget_released(void)
{
  enter_up();
}

static void forget_nothing(void)
{
  g_seen[2] = g_answers == 0 && g_snoozes == 1 &&
              strcmp(top(), "call") == 0;
  ready();
  enter();
}

static void forget_answered(void)
{
  g_seen[3] = g_answers == 1 && g_asked_id == 1;
  call_end(PNUT_TELEPHONY_CALL_REASON_REMOTE);
}

static void forget_ended_down(void)
{
  g_seen[4] = shows("CALL ENDED \xc2\xb7 CELLULAR");
  ready();
  enter_down();
  call_new(2, true, true);
  tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

static void forget_held(void)
{
  g_seen[5] = g_answers == 1 && strcmp(title(), UI_T_CALL_INCOMING) == 0;
  enter_up();
}

static void forget_fresh(void)
{
  ready();
  enter();
}

static void forget_end(void)
{
  g_seen[6] = g_answers == 2 && g_asked_id == 2;
  call_end(PNUT_TELEPHONY_CALL_REASON_REMOTE);
}

static void forget_touch_down(void)
{
  ready();
  input_touch(&g_input, RIGHT_X, KEYS_Y, true);
  call_new(3, true, true);
  tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

static void forget_lifted(void)
{
  ready();
  input_touch(&g_input, RIGHT_X, KEYS_Y, false);
}

static void forget_tap(void)
{
  g_seen[7] = g_hangups == 0 && strcmp(title(), UI_T_CALL_INCOMING) == 0;
  tap(RIGHT_X, KEYS_Y);
}

static void forget_declined(void)
{
  g_seen[8] = g_hangups == 1 && g_asked_id == 3;
}

static void test_call_forget(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, alarm_rings },
    { 500, forget_alarm_down },
    { 900, forget_ready },
    { 950, forget_released },
    { 1100, forget_nothing },
    { 1300, forget_answered },
    { 1600, forget_ended_down },
    { 1700, ready },
    { 2800, forget_held },
    { 2900, forget_fresh },
    { 3000, forget_end },
    { 3300, forget_touch_down },
    { 3500, forget_lifted },
    { 3700, forget_tap },
    { 3900, forget_declined },
    { 4000, NULL },
  };

  int i;

  g_before = time_before;
  g_after  = time_after;
  g_alarms = "alarms";
  run(steps, 16);
  for (i = 0; i < 9; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_call_contacts_back
 *
 * Description:
 *   Contacts goes while its Match is out (the call failed as the
 *   connection goes): the call shows its number; Contacts back, the name
 *   is asked again and drawn.
 ****************************************************************************/

static void back_gone(void)
{
  g_seen[0] = g_match_holding && g_matches == 1;
  g_match_holding = false;
  pnut_contacts_close(&g_ct_server);
  assert_int_equal(pnut_contacts_serve(g_loop, "contacts", 4,
                                       &g_ct_handlers, NULL, &g_ct_server),
                   0);
}

static void back_number(void)
{
  g_seen[1] = strcmp(top(), "call") == 0 && shows(NUMBER_SHOWN);
}

static void back_named(void)
{
  g_seen[2] = g_matches == 2 && shows(NAME) && shows(NUMBER_SHOWN);
}

static void test_call_contacts_back(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, waits_rings },
    { 200, back_gone },
    { 600, back_number },
    { 4000, back_named },
    { 4100, NULL },
  };

  int i;

  run(steps, 5);
  for (i = 0; i < 3; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_call_started_kept
 *
 * Description:
 *   The time a call was answered is worked out once: the wall clock set
 *   two minutes on mid call (the network's time came) leaves "Started
 *   14:04" as it was, its minutes the monotonic clock's.
 ****************************************************************************/

static void kept_call(void)
{
  call_new(1, false, true);
  call_answered(150000);
}

static void kept_shown(void)
{
  g_seen[0] = shows("Started 14:04 \xc2\xb7 2 min");
  g_now += 120;
  tell(PNUT_TELEPHONY_CALL_STATE_ACTIVE);
}

static void kept_still(void)
{
  g_seen[1] = shows("Started 14:04 \xc2\xb7 2 min");
}

static void test_call_started_kept(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, kept_call },
    { 700, kept_shown },
    { 900, kept_still },
    { 1000, NULL },
  };

  run(steps, 4);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
}

/****************************************************************************
 * Name: test_call_beneath_both
 *
 * Description:
 *   An alarm rings during a call (beneath the call's screen); an app's
 *   first screen comes then: beneath both, not between them; the call
 *   ends and its Call ended is closed: the alarm's screen is on top, the
 *   app's under it.
 ****************************************************************************/

static void both_connect(void)
{
  g_seen[0] = strcmp(top(), "call") == 0 &&
              strcmp(g_ui.stack[g_ui.depth - 2]->cls->name, "ring") == 0;
  app_connect(&g_app);
}

static void both_open(void)
{
  app_open(&g_app, NULL, 32);
}

static void both_show(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = 7;
  strcpy(in.title, "Inbox");
  in.which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
  strcpy(in.content.empty.heading, "Inbox");
  app_send_show(&g_app, &in);
}

static void both_end(void)
{
  g_seen[1] = strcmp(top(), "call") == 0 && g_ui.depth >= 4 &&
              strcmp(g_ui.stack[g_ui.depth - 2]->cls->name, "ring") == 0 &&
              strcmp(g_ui.stack[g_ui.depth - 3]->cls->name, "app") == 0;
  call_end(PNUT_TELEPHONY_CALL_REASON_REMOTE);
}

static void both_close(void)
{
  ready();
  key('x', false);
}

static void both_ring(void)
{
  g_seen[2] = strcmp(top(), "ring") == 0 &&
              strcmp(g_ui.stack[g_ui.depth - 2]->cls->name, "app") == 0;
}

static void test_call_beneath_both(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, minute_answered },
    { 700, alarm_rings },
    { 1000, both_connect },
    { 1100, both_open },
    { 1500, both_show },
    { 1900, both_end },
    { 2100, both_close },
    { 2300, both_ring },
    { 2400, NULL },
  };

  static const int templates[] =
  {
    PNUT_UI_TEMPLATE_UI_TEMPLATE_EMPTY
  };

  int i;

  g_before = time_before;
  g_after  = time_after;
  g_alarms = "alarms";
  write_manifest(FAKE_NOTES, "notes", 1, templates);
  run(steps, 9);
  for (i = 0; i < 3; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_call_back_held
 *
 * Description:
 *   Back held on a call ringing over an app declines it, and does nothing
 *   more: the app, whose screen is back, is told of no Back.  Held in a
 *   call it ends it, and leaves Call ended up, which takes the key pressed
 *   again; the app is told of none of it.
 ****************************************************************************/

static int held_backs(void)
{
  FAR const pnut_ui_input_t *last;

  return app_inputs(&g_app, 0, PNUT_UI_INPUT_ACTION_BACK, &last);
}

static void held_connect(void)
{
  app_connect(&g_app);
}

static void held_down(void)
{
  ready();
  input_key(&g_input, KEYMAP_BACKSPACE, true, true);
}

static void held_declined(void)
{
  g_seen[0] = strcmp(top(), "app") == 0 && g_hangups == 1 &&
              held_backs() == 0;
  input_key(&g_input, KEYMAP_BACKSPACE, true, false);
}

static void held_ended(void)
{
  g_seen[1] = strcmp(top(), "call") == 0 && g_hangups == 2 &&
              shows(UI_T_CLOSE);
  input_key(&g_input, KEYMAP_BACKSPACE, true, false);
  input_key(&g_input, KEYMAP_BACKSPACE, true, true);
}

static void held_closed(void)
{
  g_seen[2] = strcmp(top(), "app") == 0 && g_hangups == 2 &&
              held_backs() == 0;
  input_key(&g_input, KEYMAP_BACKSPACE, true, false);
  key(KEYMAP_BACKSPACE, true);
}

static void held_told(void)
{
  g_seen[3] = held_backs() == 1;
}

static void test_call_back_held(void **state)
{
  static const struct step_s ringing[] =
  {
    { 20, held_connect },
    { 60, both_open },
    { 200, both_show },
    { 400, rings },
    { 900, held_down },
    { 1100, both_show },                  /* Its answer to Shown */
    { 4200, held_declined },              /* On the glass by now */
    { 4250, NULL },
  };

  static const struct step_s ending[] =
  {
    { 20, held_connect },
    { 60, both_open },
    { 200, both_show },
    { 400, minute_answered },
    { 900, held_down },
    { 3000, held_ended },                 /* Gone by itself after 5 s */
    { 3200, both_show },
    { 6200, held_closed },
    { 6250, held_told },
    { 6300, NULL },
  };

  static const int templates[] =
  {
    PNUT_UI_TEMPLATE_UI_TEMPLATE_EMPTY
  };

  write_manifest(FAKE_NOTES, "notes", 1, templates);
  run(ringing, 8);
  run(ending, 10);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_true(g_seen[3]);
}

/****************************************************************************
 * Name: test_call_unreached
 *
 * Description:
 *   The UI starts with the topic's last call under way and Telephony not
 *   running (it went, its last word that call): the call shown, then,
 *   Telephony not reached in 5 s, taken as lost: Call ended, which
 *   closes, never left up over Home.
 ****************************************************************************/

static void stale_before(FAR struct pnut_loop_s *loop)
{
  assert_int_equal(pnut_telephony_call_advertise(loop, &g_call_topic), 0);
  assert_int_equal(pnut_contacts_serve(loop, "contacts", 4, &g_ct_handlers,
                                       NULL, &g_ct_server), 0);
  call_new(9, true, true);
  call_answered(60000);
}

static void stale_after(void)
{
  pnut_contacts_close(&g_ct_server);
  pnut_topic_unadvertise(g_call_topic);
}

static void stale_shown(void)
{
  g_seen[0] = strcmp(top(), "call") == 0 &&
              shows("IN A CALL \xc2\xb7 CELLULAR");
}

static void stale_lost(void)
{
  g_seen[1] = strcmp(top(), "call") == 0 &&
              shows("CALL ENDED \xc2\xb7 CELLULAR");
}

static void stale_gone(void)
{
  g_seen[2] = strcmp(top(), "home") == 0;
}

static void test_call_unreached(void **state)
{
  static const struct step_s steps[] =
  {
    { 700, stale_shown },
    { 5600, stale_lost },
    { 11000, stale_gone },
    { 11100, NULL },
  };

  int i;

  g_before = stale_before;
  g_after  = stale_after;
  run(steps, 4);
  for (i = 0; i < 3; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_call_shell_keys
 *
 * Description:
 *   A key of the developer shell's virtual keyboard (RFC 0027) may end or
 *   decline a call, never answer it, open the keypad, send a tone or flip
 *   Mute or Hold.  Ringing here: Enter, the middle softkey and Enter held
 *   past its second from the shell answer nothing; Enter by hand answers.
 *   In the call: E on Mute, E on Hold (A and D still move), Enter and the
 *   middle softkey (the keypad) from the shell do nothing, and each by
 *   hand acts; on the keypad a letter from the shell sends no tone, by
 *   hand it does.  Q from the shell ends the call; another call, Q from
 *   the shell declines it; a third, the right softkey from the shell.
 ****************************************************************************/

static void shell_rings(void)
{
  input_set_layout(&g_input, "blackberry-q20");
  rings();
}

static void shell_answer(void)
{
  ready();
  key_injected(KEYMAP_ENTER, true);
  key_injected(KEYMAP_F2, true);
}

static void shell_hold(void)
{
  g_seen[0] = g_answers == 0 && strcmp(top(), "call") == 0;
  input_key_from(&g_input, KEYMAP_ENTER, true, true, true);
}

static void shell_let_go(void)
{
  input_key_from(&g_input, KEYMAP_ENTER, true, false, true);
}

static void shell_by_hand(void)
{
  g_seen[1] = g_answers == 0;
  enter();
}

static void shell_mute(void)
{
  g_seen[2] = g_answers == 1 && g_asked_id == 1 &&
              g_call.state == PNUT_TELEPHONY_CALL_STATE_ACTIVE;
  key_injected('e', false);
}

static void shell_mute_hand(void)
{
  g_seen[3] = g_mutes == 0;
  key('e', false);
}

static void shell_hold_tile(void)
{
  g_seen[4] = g_mutes == 1 && g_call.muted;
  key_injected('d', false);
  key_injected('d', false);
  key_injected('e', false);
}

static void shell_hold_hand(void)
{
  g_seen[5] = g_ui.calls.focus == TILE_HOLD && g_holds == 0;
  key('e', false);
}

static void shell_keypad(void)
{
  g_seen[6] = g_holds == 1 && g_call.held;
  key_injected(KEYMAP_ENTER, true);
}

static void shell_keypad_softkey(void)
{
  g_seen[15] = !g_ui.calls.keypad;
  key_injected(KEYMAP_F2, true);
}

static void shell_keypad_hand(void)
{
  g_seen[7] = !g_ui.calls.keypad;
  enter();
}

static void shell_tone(void)
{
  g_seen[8] = g_ui.calls.keypad;
  key_injected('w', false);
}

static void shell_tone_hand(void)
{
  g_seen[9] = g_tone_sends == 0;
  key('w', false);
}

static void shell_hide(void)
{
  g_seen[10] = g_tone_sends == 1 && strcmp(g_tones_sent, "1") == 0;
  enter();                                /* Hide */
}

static void shell_end(void)
{
  g_seen[11] = !g_ui.calls.keypad && g_hangups == 0;
  key_injected('q', false);
}

static void shell_another(void)
{
  g_seen[12] = g_hangups == 1 && g_asked_id == 1;
  call_new(2, true, true);
  tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

static void shell_decline(void)
{
  ready();
  key_injected('q', false);
}

static void shell_third(void)
{
  g_seen[13] = g_hangups == 2 && g_asked_id == 2 && g_answers == 1;
  call_new(3, true, true);
  tell(PNUT_TELEPHONY_CALL_STATE_INCOMING);
}

static void shell_softkey(void)
{
  ready();
  key_injected(KEYMAP_F3, true);
}

static void shell_done(void)
{
  g_seen[14] = g_hangups == 3 && g_asked_id == 3 && g_answers == 1;
}

static void test_call_shell_keys(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, shell_rings },
    { 700, shell_answer },
    { 800, shell_hold },
    { 2000, shell_let_go },
    { 2100, shell_by_hand },
    { 2200, shell_mute },
    { 2300, shell_mute_hand },
    { 2400, shell_hold_tile },
    { 2500, shell_hold_hand },
    { 2600, shell_keypad },
    { 2650, shell_keypad_softkey },
    { 2700, shell_keypad_hand },
    { 2800, shell_tone },
    { 2900, shell_tone_hand },
    { 3000, shell_hide },
    { 3100, shell_end },
    { 3300, shell_another },
    { 3800, shell_decline },
    { 4000, shell_third },
    { 4500, shell_softkey },
    { 4700, shell_done },
    { 4800, NULL },
  };

  int i;

  run(steps, 22);
  for (i = 0; i < 16; i++)
    {
      assert_true(g_seen[i]);
    }
}

static int setup(void **state)
{
  fake_setup(state);
  g_now = FAKE_NOW;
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
  g_plays   = 0;
  g_handle  = 0;
  g_play_name[0] = '\0';
  g_play_use  = -1;
  g_play_loop = true;
  g_au_stops  = 0;
  g_au_stopped = 0;
  g_effects   = 0;
  g_hp_effect = -1;
  g_hp_use    = -1;
  g_hp_stops  = 0;
  g_hp_stop_use = -1;
  g_nf_version = 0;
  memset(&g_alarm, 0, sizeof(g_alarm));
  g_tm_seq    = 0;
  g_snoozes   = 0;
  g_asked_id = 0;
  g_info_hold = false;
  g_info_holding = false;
  g_matches = 0;
  g_match_asked[0] = '\0';
  g_match_hold = false;
  g_match_holding = false;
  memset(g_seen, 0, sizeof(g_seen));
  g_serial = 0;
  g_at     = 0;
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
    cmocka_unit_test_setup_teardown(test_call_match_late, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_restart, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_minute, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_tiles, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_rearm, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_quiet, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_keypad, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_ended, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_ring, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_snooze, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_tel_gone, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_forget, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_contacts_back, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_started_kept, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_beneath_both, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_back_held, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_unreached, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_call_shell_keys, setup,
                                    fake_teardown),
  };

  return cmocka_run_group_tests_name("ui_callscr", tests, NULL, NULL);
}
