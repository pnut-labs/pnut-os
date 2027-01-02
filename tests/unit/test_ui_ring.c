/****************************************************************************
 * pnut-os/tests/unit/test_ui_ring.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* An alarm ringing (ring.c, full.c; Clock-Ringing): the system UI's own
 * full screen of layer 5, raised by a fake Time's alarm topic, over Home,
 * an app or the SIM PIN, never under one; any key or tap snoozes, Enter or
 * the middle softkey held a second stops, each asked once of the fake's
 * Alarms service, the screen gone as the topic says; an app's
 * notification question, from a fake Notifications, never over it (nor
 * over the SIM PIN), asked once it goes.  The pictures go to SCREENS_DIR.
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
#include "pnut/notifications.pnut.h"
#include "pnut/notifications.topics.h"

#include "blocks.h"
#include "full.h"
#include "keymap.h"
#include "ring.h"
#include "text.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CLOCK      "org.pnut.clock"
#define CHAT       "org.example.chat"
#define TIME_MAX   8

/* The middle softkey's centre, the left one's, and a point of the screen
 * above them
 */

#define MIDDLE_X   120
#define MIDDLE_Y   (320 - 16)
#define LEFT_X     40
#define LEFT_Y     (320 - 16)
#define ABOVE_X    120
#define ABOVE_Y    200

/* Home's fourth shortcut (its row under the header and the clock) */

#define SHORTCUT_X (3 * 40 + 20)
#define SHORTCUT_Y (BLOCK_HEADER_H + 48 + 18)

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The fake Time: its alarms, the topic's count, what it was asked */

static struct pnut_alarms_server_s g_server;
static FAR struct pnut_publisher_s *g_topic;
static pnut_alarm_t g_alarms_kept[TIME_MAX];
static int g_kept;
static uint32_t g_seq;
static int g_lists;
static int g_stops;
static int g_snoozes;
static char g_asked_app[65];
static uint32_t g_asked_id;
static uint32_t g_asked_minutes;
static bool g_refuse;             /* Stop and Snooze refused */
static bool g_silent;             /* ... answered, the topic not told */

/* The fake Notifications (test_ring_question*): the chat app waiting for
 * its question, the posts held; Questions' next answer held back; what
 * the owner answered
 */

static struct pnut_notifications_server_s g_nf_server;
static FAR struct pnut_publisher_s *g_nf_info;
static uint32_t g_nf_version;
static uint32_t g_nf_asking;
static uint32_t g_nf_held;
static int g_nf_questions;
static bool g_nf_hold;
static bool g_nf_holding;
static struct pnut_request_s g_nf_req;
static int g_nf_answers;
static int g_nf_answer;

/* What a step saw, for the test to check after the run */

static bool g_seen[12];
static char g_top[16];
static int g_from;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR pnut_alarm_t *kept(FAR const char *app, uint32_t id)
{
  int i;

  for (i = 0; i < g_kept; i++)
    {
      if (g_alarms_kept[i].id == id &&
          strcmp(g_alarms_kept[i].app, app) == 0)
        {
          return &g_alarms_kept[i];
        }
    }

  return NULL;
}

/* An event on the topic, numbered as Time numbers them */

static void tell(int what, FAR const pnut_alarm_t *a, int64_t due)
{
  pnut_alarm_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.what = what;
  strcpy(ev.app, a->app);
  ev.id    = a->id;
  ev.kind  = a->kind;
  strcpy(ev.label, a->label);
  ev.due   = due;
  ev.until = a->until;
  ev.seq   = ++g_seq;
  assert_int_equal(pnut_alarm_event_publish(g_topic, &ev), 0);
}

/* An alarm of the fake's, ringing or not */

static FAR pnut_alarm_t *alarm_kept(FAR const char *app, uint32_t id,
                                    FAR const char *label, int kind,
                                    uint32_t snooze)
{
  FAR pnut_alarm_t *a = kept(app, id);

  if (a == NULL)
    {
      assert_true(g_kept < TIME_MAX);
      a = &g_alarms_kept[g_kept++];
    }

  memset(a, 0, sizeof(*a));
  strcpy(a->app, app);
  a->id     = id;
  strcpy(a->label, label);
  a->on     = true;
  a->kind   = kind;
  a->snooze = snooze;
  return a;
}

/* One goes off now (the tests' clock), as Time would tell it */

static void go_off(FAR const char *app, uint32_t id, FAR const char *label,
                   int kind, uint32_t snooze)
{
  FAR pnut_alarm_t *a = alarm_kept(app, id, label, kind, snooze);

  a->ringing = kind == PNUT_ALARM_KIND_RING;
  a->rang    = g_now;
  a->due     = g_now;
  tell(PNUT_ALARM_EVENT_WHAT_DUE, a, g_now);
}

static void time_set(FAR struct pnut_alarms_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_alarm_t *in, FAR void *arg)
{
  pnut_alarms_fail(server, req, PNUT_STATUS_DENIED, 0, "not here");
}

static void time_cancel(FAR struct pnut_alarms_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_alarms_id_request_t *in,
                        FAR void *arg)
{
  pnut_alarms_fail(server, req, PNUT_STATUS_DENIED, 0, "not here");
}

/* List, as the system UI asks it: every app's, by app and id, two to a
 * page (the UI reads on)
 */

static void time_list(FAR struct pnut_alarms_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_alarms_list_request_t *in,
                      FAR void *arg)
{
  static pnut_alarms_page_t out;
  bool after = in->after_app[0] == '\0';
  int i;

  g_lists++;
  assert_string_equal(in->app, "");
  memset(&out, 0, sizeof(out));
  for (i = 0; i < g_kept; i++)
    {
      if (!after)
        {
          after = strcmp(g_alarms_kept[i].app, in->after_app) == 0 &&
                  g_alarms_kept[i].id == in->after_id;
          continue;
        }

      if (out.alarms_count == 2)
        {
          out.more = true;
          break;
        }

      out.alarms[out.alarms_count++] = g_alarms_kept[i];
    }

  pnut_alarms_list_reply(server, req, PNUT_STATUS_OK, &out);
}

static void time_stop(FAR struct pnut_alarms_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_alarms_id_request_t *in,
                      FAR void *arg)
{
  pnut_alarms_reply_t out;
  FAR pnut_alarm_t *a = kept(in->app, in->id);

  g_stops++;
  strcpy(g_asked_app, in->app);
  g_asked_id = in->id;
  if (g_refuse || a == NULL)
    {
      pnut_alarms_fail(server, req, PNUT_STATUS_INVALID,
                       PNUT_ALARMS_ERROR_CODE_NOT_RINGING, "no");
      return;
    }

  a->ringing = false;
  memset(&out, 0, sizeof(out));
  pnut_alarms_stop_reply(server, req, PNUT_STATUS_OK, &out);
  if (!g_silent)
    {
      tell(PNUT_ALARM_EVENT_WHAT_STOPPED, a, a->due);
    }
}

static void time_snooze(FAR struct pnut_alarms_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_alarms_snooze_request_t *in,
                        FAR void *arg)
{
  pnut_alarms_reply_t out;
  FAR pnut_alarm_t *a = kept(in->app, in->id);

  uint32_t minutes;

  g_snoozes++;
  strcpy(g_asked_app, in->app);
  g_asked_id = in->id;
  g_asked_minutes = in->minutes;

  /* As Time's store: the minutes asked, or the alarm's own; three times
   * at most
   */

  minutes = a == NULL ? 0 : in->minutes != 0 ? in->minutes : a->snooze;
  if (g_refuse || a == NULL || minutes == 0 || a->snoozed >= 3)
    {
      pnut_alarms_fail(server, req, PNUT_STATUS_INVALID,
                       PNUT_ALARMS_ERROR_CODE_NO_SNOOZE, "no");
      return;
    }

  a->ringing = false;
  a->until   = g_now + minutes * 60;
  a->snoozed++;
  memset(&out, 0, sizeof(out));
  pnut_alarms_snooze_reply(server, req, PNUT_STATUS_OK, &out);
  if (!g_silent)
    {
      tell(PNUT_ALARM_EVENT_WHAT_SNOOZED, a, a->due);
    }
}

static const struct pnut_alarms_handlers_s g_handlers =
{
  time_set,
  time_cancel,
  time_list,
  time_stop,
  time_snooze
};

static void time_before(FAR struct pnut_loop_s *loop)
{
  assert_int_equal(pnut_alarm_event_advertise(loop, &g_topic), 0);
  assert_int_equal(pnut_alarms_serve(loop, "alarms", 4, &g_handlers, NULL,
                                     &g_server), 0);
}

static void time_after(void)
{
  pnut_alarms_close(&g_server);
  pnut_topic_unadvertise(g_topic);
}

/* The fake Notifications' topic: the apps waiting, the posts held */

static void nf_publish(void)
{
  pnut_notifications_info_t info;

  memset(&info, 0, sizeof(info));
  info.version = ++g_nf_version;
  info.asking  = g_nf_asking;
  info.held    = g_nf_held;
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

static void nf_typing(FAR struct pnut_notifications_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_notifications_typing_request_t *in,
                      FAR void *arg)
{
  pnut_notifications_reply_t out;

  memset(&out, 0, sizeof(out));
  pnut_notifications_typing_reply(server, req, PNUT_STATUS_OK, &out);
}

/* Questions: the chat app, about its "new" channel, while it waits */

static void nf_waiting(FAR pnut_notifications_questions_t *out)
{
  memset(out, 0, sizeof(*out));
  if (g_nf_asking > 0)
    {
      out->questions_count = 1;
      strcpy(out->questions[0].app, CHAT);
      strcpy(out->questions[0].channel, "new");
      out->questions[0].held = g_nf_held;
    }
}

static void nf_questions(FAR struct pnut_notifications_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_notifications_questions_request_t
                         *in, FAR void *arg)
{
  pnut_notifications_questions_t out;

  g_nf_questions++;
  if (g_nf_hold)
    {
      g_nf_hold    = false;
      g_nf_holding = true;
      g_nf_req     = *req;
      return;
    }

  nf_waiting(&out);
  pnut_notifications_questions_reply(server, req, PNUT_STATUS_OK, &out);
}

/* The Questions held back, answered as things are now */

static void nf_release(void)
{
  pnut_notifications_questions_t out;

  assert_true(g_nf_holding);
  g_nf_holding = false;
  nf_waiting(&out);
  pnut_notifications_questions_reply(&g_nf_server, &g_nf_req,
                                     PNUT_STATUS_OK, &out);
}

static void nf_answer(FAR struct pnut_notifications_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_notifications_answer_request_t *in,
                      FAR void *arg)
{
  pnut_notifications_reply_t out;

  g_nf_answers++;
  g_nf_answer = in->answer;
  g_nf_asking = 0;
  memset(&out, 0, sizeof(out));
  pnut_notifications_answer_reply(server, req, PNUT_STATUS_OK, &out);
  nf_publish();
}

static const struct pnut_notifications_handlers_s g_nf_handlers =
{
  .list      = nf_list,
  .questions = nf_questions,
  .answer    = nf_answer,
  .typing    = nf_typing,
};

/* Time and Notifications, both */

static void both_before(FAR struct pnut_loop_s *loop)
{
  time_before(loop);
  assert_int_equal(pnut_notifications_info_advertise(loop, &g_nf_info),
                   0);
  nf_publish();
  assert_int_equal(pnut_notifications_serve(loop, "notifications", 4,
                                            &g_nf_handlers, NULL,
                                            &g_nf_server), 0);
}

static void both_after(void)
{
  pnut_notifications_close(&g_nf_server);
  pnut_topic_unadvertise(g_nf_info);
  time_after();
}

/* The chat app posts its first: it waits to be asked */

static void nf_asks(void)
{
  g_nf_asking = 1;
  g_nf_held++;
  nf_publish();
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

/* The chat app's question open over the top screen; answered by its
 * letter, its arming waited out (and the screen's beneath, after the
 * ringing screen went: test_ring_after's)
 */

static bool asked(void)
{
  return ui_options_open(&g_ui) && g_ui.options.screen == ui_top(&g_ui) &&
         shows(UI_T_PERMISSION_HEAD) && shows(UI_T_ALLOW);
}

static void answer(uint32_t letter)
{
  g_ui.options.armed = 0;
  g_ui.armed = 0;
  key(letter, false);
}

/* The ringing screen takes input at once (its arming is test_ring_new's) */

static void ready(void)
{
  if (strcmp(top(), "ring") == 0)
    {
      ui_top(&g_ui)->armed = 0;
    }
}

static void enter_down(void)
{
  input_key(&g_input, KEYMAP_ENTER, true, true);
}

static void enter_up(void)
{
  input_key(&g_input, KEYMAP_ENTER, true, false);
}

static void middle_down(void)
{
  input_touch(&g_input, MIDDLE_X, MIDDLE_Y, true);
}

static void middle_up(void)
{
  input_touch(&g_input, MIDDLE_X, MIDDLE_Y, false);
}

static void clock_rings(void)
{
  go_off(CLOCK, 1, "Work", PNUT_ALARM_KIND_RING, 10);
}

static void connect_app(void)
{
  app_connect(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, NULL, 32);
}

static void show_list(uint32_t screen, FAR const char *title)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = screen;
  strcpy(in.title, title);
  in.which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
  strcpy(in.content.empty.heading, title);
  app_send_show(&g_app, &in);
}

/****************************************************************************
 * Name: test_ring_shown
 *
 * Description:
 *   An alarm goes off with Home open: the ringing screen over it, as
 *   Clock-Ringing draws it: no header, the status line, "ALARM · WORK",
 *   the time it went off in large digits, its day, how to answer it;
 *   Snooze and the held middle softkey.  Time is asked what rings (List,
 *   paged).  Any key then snoozes it, once: Time's SNOOZED takes the
 *   screen off, Home is back.
 ****************************************************************************/

static void shown_look(void)
{
  FAR struct full_s *full = ui_top(&g_ui)->state;  /* The state's first */

  strlcpy(g_top, top(), sizeof(g_top));
  g_seen[0] = shows("ALARM \xc2\xb7 WORK") && shows("14:07") &&
              shows("Tue, 22 Sep") && shows(UI_T_RING_HOW) &&
              shows(UI_T_SNOOZE) && shows(UI_T_HOLD);
  g_seen[1] = ui_top(&g_ui)->header == NULL &&
              strncmp(full_clock(full), "14:07 ", 6) == 0;
  g_seen[2] = g_lists >= 1 && g_ui.ring.count == 1;
  save("ring");
  ready();
  key('x', false);                        /* Any key */
  key('w', false);                        /* ... once */
}

static void shown_gone(void)
{
  strlcpy(g_top + 8, top(), sizeof(g_top) - 8);
}

static void test_ring_shown(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, clock_rings },
    { 400, shown_look },
    { 600, shown_gone },
    { 700, NULL },
  };

  run(steps, 4);
  assert_string_equal(g_top, "ring");
  assert_string_equal(g_top + 8, "home");
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_int_equal(g_snoozes, 1);
  assert_int_equal(g_stops, 0);
  assert_string_equal(g_asked_app, CLOCK);
  assert_int_equal(g_asked_id, 1);
  assert_int_equal(g_asked_minutes, 0);  /* The alarm's own */
}

/****************************************************************************
 * Name: test_ring_hold
 *
 * Description:
 *   Enter tapped snoozes, not on its press but as it is let go; held a
 *   second, it stops the alarm instead; the middle softkey (F2) the same.
 ****************************************************************************/

static void hold_ready(void)
{
  ready();
  enter_down();
}

static void hold_still(void)
{
  g_seen[0] = g_stops == 0 && g_snoozes == 0 &&
              strcmp(top(), "ring") == 0;
}

static void hold_up(void)
{
  enter_up();
}

static void hold_again(void)
{
  g_seen[1] = g_stops == 1 && g_snoozes == 0 && strcmp(top(), "home") == 0;
  clock_rings();
}

static void hold_tap(void)
{
  ready();
  key(KEYMAP_F2, true);                   /* Tapped: snoozed */
}

static void hold_f2(void)
{
  g_seen[2] = g_snoozes == 1 && strcmp(top(), "home") == 0;
  clock_rings();
}

static void hold_f2_down(void)
{
  ready();
  input_key(&g_input, KEYMAP_F2, true, true);
}

static void hold_f2_up(void)
{
  input_key(&g_input, KEYMAP_F2, true, false);
}

static void test_ring_hold(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, clock_rings },
    { 400, hold_ready },
    { 1200, hold_still },
    { 1600, hold_up },
    { 1800, hold_again },
    { 2100, hold_tap },
    { 2300, hold_f2 },
    { 2600, hold_f2_down },
    { 3800, hold_f2_up },
    { 4000, NULL },
  };

  run(steps, 10);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_int_equal(g_stops, 2);
  assert_int_equal(g_snoozes, 1);
}

/****************************************************************************
 * Name: test_ring_touch
 *
 * Description:
 *   A tap anywhere snoozes; the middle softkey touched and held a second
 *   stops, with no touch read meanwhile (the pointer is read only as it
 *   changes); touched and let go sooner, it snoozes.
 ****************************************************************************/

static void touch_tap(void)
{
  ready();
  tap(ABOVE_X, ABOVE_Y);
}

static void touch_snoozed(void)
{
  g_seen[0] = g_snoozes == 1 && strcmp(top(), "home") == 0;
  clock_rings();
}

static void touch_down(void)
{
  ready();
  middle_down();
}

static void touch_held(void)
{
  g_seen[1] = g_stops == 1 && g_snoozes == 1;
  middle_up();
}

static void touch_short(void)
{
  g_seen[2] = strcmp(top(), "home") == 0;
  clock_rings();
}

static void touch_short_down(void)
{
  ready();
  middle_down();
}

static void test_ring_touch(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, clock_rings },
    { 400, touch_tap },
    { 600, touch_snoozed },
    { 900, touch_down },
    { 2100, touch_held },
    { 2300, touch_short },
    { 2600, touch_short_down },
    { 2800, middle_up },
    { 3000, NULL },
  };

  run(steps, 9);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_int_equal(g_stops, 1);
  assert_int_equal(g_snoozes, 2);
}

/****************************************************************************
 * Name: test_ring_new
 *
 * Description:
 *   A key pressed as the screen comes (meant for the screen beneath) is
 *   not its: the screen takes keys only once the glass shows it and half
 *   a second more (a full refresh, about 1 s, after the draw).
 ****************************************************************************/

static void new_key(void)
{
  g_seen[0] = strcmp(top(), "ring") == 0;
  key('x', false);
}

static void new_kept(void)
{
  g_seen[1] = g_snoozes == 0 && strcmp(top(), "ring") == 0;
  key('x', false);
}

static void test_ring_new(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, clock_rings },
    { 300, new_key },
    { 3000, new_kept },
    { 3300, NULL },
  };

  run(steps, 4);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_int_equal(g_snoozes, 1);
}

/****************************************************************************
 * Name: test_ring_over_app
 *
 * Description:
 *   Over an open app: the app is told it is hidden; a new screen it shows
 *   meanwhile goes beneath the ringing screen; Home (Alt and Backspace
 *   held) and Alt+N are the ringing screen's keys, and snooze it; once it
 *   goes, the app's screen is on top and told it is shown.
 ****************************************************************************/

static void over_show(void)
{
  show_list(7, "Inbox");
}

static void over_ring(void)
{
  strlcpy(g_top, top(), sizeof(g_top));
  g_from = g_app.nevents;
  clock_rings();
}

static void over_rang(void)
{
  g_seen[0] = strcmp(top(), "ring") == 0 &&
              app_events_of(&g_app, PNUT_UI_EVENT_HIDDEN_TAG) == 1;
  show_list(8, "Archive");              /* Goes beneath */
}

static void over_beneath(void)
{
  g_seen[1] = strcmp(top(), "ring") == 0 &&
              strcmp(g_ui.stack[g_ui.depth - 2]->cls->name, "app") == 0;
  ready();

  /* Home: Alt and Backspace held */

  input_key(&g_input, KEYMAP_ALT, true, true);
  input_key(&g_input, KEYMAP_BACKSPACE, true, true);
}

static void over_home_held(void)
{
  input_key(&g_input, KEYMAP_BACKSPACE, true, false);
  input_key(&g_input, KEYMAP_ALT, true, false);
}

static void over_snoozed(void)
{
  g_seen[2] = g_snoozes == 1 && strcmp(top(), "app") == 0 &&
              app_events_of(&g_app, PNUT_UI_EVENT_SHOWN_TAG) >= 1;
  clock_rings();
}

static void over_alt_n(void)
{
  ready();
  input_key(&g_input, KEYMAP_ALT, true, true);
  key('n', false);
  input_key(&g_input, KEYMAP_ALT, true, false);
}

static void over_end(void)
{
  g_seen[3] = g_snoozes == 2 && strcmp(top(), "app") == 0;
}

static void test_ring_over_app(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, over_show },
    { 400, over_ring },
    { 700, over_rang },
    { 900, over_beneath },
    { 1600, over_home_held },
    { 1800, over_snoozed },
    { 2100, over_alt_n },
    { 2300, over_end },
    { 2400, NULL },
  };

  static const int templates[] =
  {
    PNUT_UI_TEMPLATE_UI_TEMPLATE_EMPTY
  };

  write_manifest(FAKE_NOTES, "notes", 1, templates);
  run(steps, 11);
  assert_string_equal(g_top, "app");
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
  assert_true(g_seen[3]);
}

/****************************************************************************
 * Name: test_ring_back_held
 *
 * Description:
 *   Back held on an alarm ringing over an app snoozes it, and does nothing
 *   more: the app, whose screen is back, is told of no Back until it is
 *   pressed again.
 ****************************************************************************/

static int held_backs(void)
{
  FAR const pnut_ui_input_t *last;

  return app_inputs(&g_app, 0, PNUT_UI_INPUT_ACTION_BACK, &last);
}

static void held_down(void)
{
  ready();
  input_key(&g_input, KEYMAP_BACKSPACE, true, true);
}

static void held_up(void)
{
  g_seen[0] = strcmp(top(), "app") == 0 && g_snoozes == 1 &&
              held_backs() == 0;
  input_key(&g_input, KEYMAP_BACKSPACE, true, false);
}

static void held_anew(void)
{
  g_seen[1] = held_backs() == 0;
  key(KEYMAP_BACKSPACE, true);
}

static void held_told(void)
{
  g_seen[2] = held_backs() == 1;
}

static void test_ring_back_held(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, over_show },
    { 400, clock_rings },
    { 900, held_down },
    { 1100, over_show },                  /* Its answer to Shown */
    { 4200, held_up },                    /* On the glass by now */
    { 4250, held_anew },
    { 4300, held_told },
    { 4350, NULL },
  };

  static const int templates[] =
  {
    PNUT_UI_TEMPLATE_UI_TEMPLATE_EMPTY
  };

  write_manifest(FAKE_NOTES, "notes", 1, templates);
  run(steps, 10);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
}

/****************************************************************************
 * Name: test_ring_pin
 *
 * Description:
 *   The SIM PIN and an alarm, both of layer 5: an alarm rings over the
 *   PIN, which is back once it goes; the SIM asking for its PIN while one
 *   rings goes beneath it.
 ****************************************************************************/

static void pin_asks(void)
{
  publish_sim(PNUT_TELEPHONY_INFO_SIM_NEEDS_PIN);
}

static void pin_then_ring(void)
{
  g_seen[0] = strcmp(top(), "pin") == 0;
  clock_rings();
}

static void pin_over(void)
{
  g_seen[1] = strcmp(top(), "ring") == 0 &&
              strcmp(g_ui.stack[g_ui.depth - 2]->cls->name, "pin") == 0;
  ready();
  key('x', false);
}

static void pin_back(void)
{
  g_seen[2] = strcmp(top(), "pin") == 0;
  publish_sim(PNUT_TELEPHONY_INFO_SIM_READY);
}

static void pin_ring_first(void)
{
  g_seen[3] = strcmp(top(), "home") == 0;
  clock_rings();
}

static void pin_beneath(void)
{
  g_seen[4] = strcmp(top(), "ring") == 0;
  pin_asks();
}

static void pin_under(void)
{
  g_seen[5] = strcmp(top(), "ring") == 0 &&
              strcmp(g_ui.stack[g_ui.depth - 2]->cls->name, "pin") == 0;
  ready();
  key('x', false);
}

static void pin_last(void)
{
  g_seen[6] = strcmp(top(), "pin") == 0;
}

static void test_ring_pin(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, pin_asks },
    { 200, pin_then_ring },
    { 500, pin_over },
    { 700, pin_back },
    { 900, pin_ring_first },
    { 1200, pin_beneath },
    { 1400, pin_under },
    { 1600, pin_last },
    { 1700, NULL },
  };

  int i;

  run(steps, 9);
  for (i = 0; i < 7; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_ring_list
 *
 * Description:
 *   The topic's first event, however old, is not trusted: an alarm Time
 *   told of before the UI started, stopped since, shows nothing; one still
 *   ringing (List says so) shows, its snooze as List gives it: none left,
 *   no Snooze, a key does nothing, a hold stops it.  A notify alarm never
 *   rings.  A gap in the events' count asks List again.
 ****************************************************************************/

static void list_before(FAR struct pnut_loop_s *loop)
{
  FAR pnut_alarm_t *a;

  time_before(loop);

  /* Rang, then stopped, before the UI: the topic's last is its DUE */

  a = alarm_kept(CLOCK, 1, "Work", PNUT_ALARM_KIND_RING, 10);
  a->rang = g_now - 120;
  tell(PNUT_ALARM_EVENT_WHAT_DUE, a, g_now - 120);
}

static void list_first(void)
{
  g_seen[0] = strcmp(top(), "home") == 0 && g_lists >= 1;

  /* A notify alarm (Calendar's) */

  go_off("org.pnut.calendar", 4, "Dentist", PNUT_ALARM_KIND_NOTIFY, 0);
}

static void list_notify(void)
{
  FAR pnut_alarm_t *a;

  g_seen[1] = strcmp(top(), "home") == 0;

  /* A ring alarm with no snooze left, its DUE lost: the next event's
   * count shows the gap
   */

  a = alarm_kept(CLOCK, 2, "Gym", PNUT_ALARM_KIND_RING, 5);
  a->ringing = true;
  a->rang    = g_now;
  a->snoozed = 3;
  g_seq++;
  tell(PNUT_ALARM_EVENT_WHAT_STOPPED, &g_alarms_kept[0], g_now);
}

static void list_gap(void)
{
  g_seen[2] = strcmp(top(), "ring") == 0 && shows("ALARM \xc2\xb7 GYM") &&
              shows(UI_T_RING_HOW_STOP) && !shows(UI_T_SNOOZE);
  save("ring-no-snooze");
  ready();
  key('x', false);                        /* Nothing: no snooze */
}

static void list_kept(void)
{
  g_seen[3] = strcmp(top(), "ring") == 0 && g_snoozes == 0;
  ready();
  input_key(&g_input, KEYMAP_ENTER, true, true);
}

static void list_held(void)
{
  input_key(&g_input, KEYMAP_ENTER, true, false);
  g_seen[4] = g_stops == 1 && g_asked_id == 2;
}

static void list_end(void)
{
  g_seen[5] = strcmp(top(), "home") == 0;
}

static void test_ring_list(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, list_first },
    { 500, list_notify },
    { 800, list_gap },
    { 1000, list_kept },
    { 2200, list_held },
    { 2400, list_end },
    { 2500, NULL },
  };

  int i;

  g_before = list_before;
  run(steps, 7);
  for (i = 0; i < 6; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_ring_two
 *
 * Description:
 *   Two ring at once: the newest shown; once it is stopped, the other.  A
 *   Stop Time refuses leaves the screen as it was, to be asked again.
 ****************************************************************************/

static void two_second(void)
{
  go_off(CLOCK, 2, "Gym", PNUT_ALARM_KIND_RING, 10);
}

static void two_look(void)
{
  g_seen[0] = shows("ALARM \xc2\xb7 GYM") && g_ui.ring.count == 2;
  ready();
  g_refuse = true;
  enter_down();
}

static void two_refused(void)
{
  enter_up();
  g_seen[1] = g_stops == 1 && shows("ALARM \xc2\xb7 GYM");
  g_refuse = false;
  ready();
  enter_down();
}

static void two_stopped(void)
{
  enter_up();
  g_seen[2] = g_stops == 2 && shows("ALARM \xc2\xb7 WORK");
}

static void test_ring_two(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, clock_rings },
    { 200, two_second },
    { 500, two_look },
    { 1700, two_refused },
    { 2900, two_stopped },
    { 3100, NULL },
  };

  run(steps, 6);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
}

/****************************************************************************
 * Name: test_ring_silent
 *
 * Description:
 *   Time answers a Snooze but its topic drops the event (it keeps 4): the
 *   answer alone takes the screen off.
 ****************************************************************************/

static void silent_key(void)
{
  ready();
  g_silent = true;
  key('x', false);
}

static void silent_gone(void)
{
  g_seen[0] = g_snoozes == 1 && strcmp(top(), "home") == 0 &&
              g_ui.ring.count == 0;
}

static void test_ring_silent(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, clock_rings },
    { 400, silent_key },
    { 600, silent_gone },
    { 700, NULL },
  };

  run(steps, 4);
  assert_true(g_seen[0]);
}

/****************************************************************************
 * Name: test_ring_timer
 *
 * Description:
 *   A timer (Clock's countdown) goes off: Time's List says it is a
 *   timer's, "TIMER · EGGS"; no Snooze, the left softkey +1 min, the
 *   middle one Stop, the hint saying so (clock.md, Timer ringing).  A key
 *   while it is new does nothing; then any key but the left softkey
 *   stops it, a tap the next (a timer with a snooze set too: never
 *   snoozed), Enter held the third.
 ****************************************************************************/

static void timer_goes(uint32_t id, FAR const char *label, uint32_t snooze)
{
  FAR pnut_alarm_t *a = alarm_kept(CLOCK, id, label, PNUT_ALARM_KIND_RING,
                                   snooze);

  a->countdown = true;
  a->ringing   = true;
  a->rang      = g_now;
  a->due       = g_now;
  tell(PNUT_ALARM_EVENT_WHAT_DUE, a, g_now);
}

static void timer_rings(void)
{
  timer_goes(2, "Eggs", 0);
}

static void timer_look(void)
{
  g_seen[0] = g_lists >= 1 && shows("TIMER \xc2\xb7 EGGS") &&
              shows("14:07") && shows(UI_T_RING_HOW_PLUS) &&
              shows(UI_T_PLUS_MINUTE) && !shows(UI_T_SNOOZE) &&
              !shows(UI_T_HOLD) && shows(UI_T_STOP);
  save("ring-timer");
  key('x', false);                        /* New: nothing */
}

static void timer_new(void)
{
  g_seen[1] = g_stops == 0 && strcmp(top(), "ring") == 0;
  ready();
  key('x', false);                        /* Any key: stopped */
}

static void timer_keyed(void)
{
  g_seen[2] = g_stops == 1 && g_asked_id == 2 &&
              strcmp(top(), "home") == 0;
  timer_goes(3, "Tea", 10);
}

static void timer_tap(void)
{
  g_seen[3] = strcmp(top(), "ring") == 0 && g_lists >= 2 &&
              shows(UI_T_RING_HOW_PLUS) && !shows(UI_T_SNOOZE);
  ready();
  tap(ABOVE_X, ABOVE_Y);                  /* A tap: stopped */
}

static void timer_tapped(void)
{
  g_seen[4] = g_stops == 2 && g_asked_id == 3 &&
              strcmp(top(), "home") == 0;
  timer_rings();
}

static void timer_held(void)
{
  ready();
  enter_down();
}

static void timer_up(void)
{
  enter_up();
}

static void timer_gone(void)
{
  g_seen[5] = g_stops == 3 && g_asked_id == 2 &&
              strcmp(top(), "home") == 0;
}

static void test_ring_timer(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, timer_rings },
    { 400, timer_look },
    { 600, timer_new },
    { 800, timer_keyed },
    { 1100, timer_tap },
    { 1300, timer_tapped },
    { 1600, timer_held },
    { 2800, timer_up },
    { 3000, timer_gone },
    { 3100, NULL },
  };

  int i;

  run(steps, 10);
  for (i = 0; i < 6; i++)
    {
      assert_true(g_seen[i]);
    }

  assert_int_equal(g_snoozes, 0);
}

/****************************************************************************
 * Name: test_ring_timer_plus
 *
 * Description:
 *   A timer's left softkey, +1 min, pressed or tapped: Time asked to
 *   snooze it for one minute (Clock's Timer, clock.md), the screen gone
 *   as Time says so; with three used, no +1 min, the hint "Stop: any key
 *   or tap.", and the left softkey stops it as any key does.
 ****************************************************************************/

static void plus_rings(void)
{
  timer_goes(4, "Pasta", 0);
}

static void plus_press(void)
{
  g_seen[0] = strcmp(top(), "ring") == 0 && shows(UI_T_PLUS_MINUTE);
  ready();
  key(KEYMAP_F1, true);
}

static void plus_done(void)
{
  g_seen[1] = g_snoozes == 1 && g_asked_minutes == 1 &&
              g_asked_id == 4 && g_stops == 0 &&
              strcmp(top(), "home") == 0;
  timer_goes(6, "Tea", 0);
}

static void plus_tap(void)
{
  g_seen[4] = strcmp(top(), "ring") == 0 && shows(UI_T_PLUS_MINUTE);
  ready();
  tap(LEFT_X, LEFT_Y);                    /* +1 min, touched */
}

static void plus_tapped(void)
{
  FAR pnut_alarm_t *a;

  g_seen[5] = g_snoozes == 2 && g_asked_minutes == 1 &&
              g_asked_id == 6 && g_stops == 0 &&
              strcmp(top(), "home") == 0;

  /* Rice, its three minutes used */

  a = alarm_kept(CLOCK, 5, "Rice", PNUT_ALARM_KIND_RING, 0);
  a->countdown = true;
  a->ringing   = true;
  a->snoozed   = 3;
  a->rang      = g_now;
  a->due       = g_now;
  tell(PNUT_ALARM_EVENT_WHAT_DUE, a, g_now);
}

static void spent_look(void)
{
  g_seen[2] = strcmp(top(), "ring") == 0 && shows(UI_T_RING_HOW_TIMER) &&
              !shows(UI_T_PLUS_MINUTE) && shows(UI_T_STOP);
  save("ring-timer-spent");
  ready();
  key(KEYMAP_F1, true);                   /* As any key: stopped */
}

static void spent_gone(void)
{
  g_seen[3] = g_stops == 1 && g_asked_id == 5 && g_snoozes == 2 &&
              strcmp(top(), "home") == 0;
}

static void test_ring_timer_plus(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, plus_rings },
    { 400, plus_press },
    { 600, plus_done },
    { 900, plus_tap },
    { 1100, plus_tapped },
    { 1400, spent_look },
    { 1600, spent_gone },
    { 1700, NULL },
  };

  int i;

  run(steps, 8);
  for (i = 0; i < 6; i++)
    {
      assert_true(g_seen[i]);
    }

  assert_int_equal(kept(CLOCK, 4)->until, g_now + 60);
  assert_int_equal(kept(CLOCK, 6)->until, g_now + 60);
}

/****************************************************************************
 * Name: test_ring_after
 *
 * Description:
 *   The way out: snoozed, the ringing screen goes at once, while the glass
 *   still shows it; a tap or a key meanwhile, from the same sleepy hand,
 *   is not the screen beneath's (Home's header tapped, Alt+N: no centre;
 *   a shortcut tapped: not focused, nothing opened), until the glass
 *   shows Home and half a second more.
 ****************************************************************************/

static void alt_n(void)
{
  input_key(&g_input, KEYMAP_ALT, true, true);
  key('n', false);
  input_key(&g_input, KEYMAP_ALT, true, false);
}

static void after_snooze(void)
{
  ready();
  key('x', false);
}

static void after_tap(void)
{
  g_seen[0] = g_snoozes == 1 && strcmp(top(), "home") == 0;
  tap(120, 10);                           /* Home's header: the centre */
}

static void after_key(void)
{
  g_seen[1] = strcmp(top(), "home") == 0;
  alt_n();
}

static void after_kept(void)
{
  g_seen[2] = strcmp(top(), "home") == 0;
  tap(SHORTCUT_X, SHORTCUT_Y);            /* A block's tap */
}

static void after_tile(void)
{
  g_seen[3] = strcmp(top(), "home") == 0 && ui_top(&g_ui)->focus == 0;
}

static void after_later(void)
{
  g_seen[4] = strcmp(top(), "home") == 0;
  alt_n();
}

static void after_centre(void)
{
  g_seen[5] = strcmp(top(), "notifications") == 0;
}

static void test_ring_after(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, clock_rings },
    { 400, after_snooze },
    { 600, after_tap },
    { 750, after_key },
    { 900, after_kept },
    { 1050, after_tile },
    { 3400, after_later },
    { 3600, after_centre },
    { 3700, NULL },
  };

  int i;

  run(steps, 9);
  for (i = 0; i < 6; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_ring_question
 *
 * Description:
 *   An app's notification question (Proto-Perm-Notif) open over Home as
 *   an alarm rings: the ringing screen closes it and it is not asked
 *   again over the ring, whose keys stay the ring's ('y', the question's
 *   Allow, snoozes); once the ring goes the question is back over Home,
 *   unanswered, and answered there.
 ****************************************************************************/

static void question_home(void)
{
  g_seen[0] = strcmp(top(), "home") == 0 && asked() &&
              g_nf_questions == 1;
  clock_rings();
}

static void question_ring(void)
{
  g_seen[1] = strcmp(top(), "ring") == 0 && !ui_options_open(&g_ui);
  ready();
  key('y', false);                        /* The ring's: snoozes */
}

static void question_back(void)
{
  g_seen[2] = g_snoozes == 1 && g_nf_answers == 0 &&
              strcmp(top(), "home") == 0 && asked();
  answer('y');
}

static void question_answered(void)
{
  g_seen[3] = g_nf_answers == 1 &&
              g_nf_answer ==
              PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_ALLOW &&
              !ui_options_open(&g_ui);
}

static void test_ring_question(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, nf_asks },
    { 400, question_home },
    { 700, question_ring },
    { 900, question_back },
    { 1100, question_answered },
    { 1200, NULL },
  };

  int i;

  g_before = both_before;
  g_after  = both_after;
  g_notifications = "notifications";
  run(steps, 6);
  for (i = 0; i < 4; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_ring_question_tap
 *
 * Description:
 *   An app posts its first while an alarm rings: it is not asked over the
 *   ringing screen, so a tap above the softkeys snoozes, as the screen
 *   says, and does not send the app away; once the ring goes it is asked
 *   over Home.
 ****************************************************************************/

static void question_tap(void)
{
  g_seen[0] = strcmp(top(), "ring") == 0 && !ui_options_open(&g_ui) &&
              g_nf_questions == 0;
  ready();
  tap(ABOVE_X, ABOVE_Y);
}

static void question_tapped(void)
{
  g_seen[1] = g_snoozes == 1 && g_nf_answers == 0 &&
              strcmp(top(), "home") == 0 && asked();
  answer('u');
}

static void question_quietly(void)
{
  g_seen[2] = g_nf_answers == 1 &&
              g_nf_answer ==
              PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_QUIETLY;
}

static void test_ring_question_tap(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, clock_rings },
    { 400, nf_asks },
    { 700, question_tap },
    { 900, question_tapped },
    { 1100, question_quietly },
    { 1200, NULL },
  };

  int i;

  g_before = both_before;
  g_after  = both_after;
  g_notifications = "notifications";
  run(steps, 6);
  for (i = 0; i < 3; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_ring_question_late
 *
 * Description:
 *   Notifications answers Questions only after an alarm began ringing:
 *   the question waits for the ring to go.  No options open over the
 *   ringing screen, whoever asks: its keys and taps are its own.
 ****************************************************************************/

static void late_chosen(FAR struct screen_s *s, int index)
{
}

static void late_ask(void)
{
  g_nf_hold = true;
  nf_asks();
}

static void late_ring(void)
{
  g_seen[0] = g_nf_holding && !ui_options_open(&g_ui);
  clock_rings();
}

static void late_answer(void)
{
  g_seen[1] = strcmp(top(), "ring") == 0;
  nf_release();
}

static void late_waits(void)
{
  static FAR const char * const items[1] =
  {
    "Example"
  };

  g_seen[2] = strcmp(top(), "ring") == 0 && !ui_options_open(&g_ui);
  g_seen[3] = ui_options(ui_top(&g_ui), items, 1, late_chosen) < 0 &&
              !ui_options_open(&g_ui);
  ready();
  key('x', false);
}

static void late_home(void)
{
  g_seen[4] = g_snoozes == 1 && strcmp(top(), "home") == 0 && asked() &&
              g_nf_questions == 2;
}

static void test_ring_question_late(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, late_ask },
    { 300, late_ring },
    { 600, late_answer },
    { 800, late_waits },
    { 1000, late_home },
    { 1100, NULL },
  };

  int i;

  g_before = both_before;
  g_after  = both_after;
  g_notifications = "notifications";
  run(steps, 6);
  for (i = 0; i < 5; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_ring_question_pin
 *
 * Description:
 *   The SIM PIN, the other screen of layer 5, is not covered by a question
 *   either: not while it asks for the code (the owner types), nor once the
 *   SIM is blocked (nothing typed); an app waiting is asked once the PIN
 *   screen goes.
 ****************************************************************************/

static void qpin_blocked(void)
{
  publish_sim(PNUT_TELEPHONY_INFO_SIM_BLOCKED);
}

static void qpin_ask(void)
{
  g_seen[0] = strcmp(top(), "pin") == 0 && shows(UI_T_SIM_BLOCKED);
  nf_asks();
}

static void qpin_waits(void)
{
  g_seen[1] = strcmp(top(), "pin") == 0 && !ui_options_open(&g_ui);
  publish_sim(PNUT_TELEPHONY_INFO_SIM_READY);
}

static void qpin_gone(void)
{
  g_seen[2] = strcmp(top(), "home") == 0 && asked();
}

static void test_ring_question_pin(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, pin_asks },
    { 150, qpin_blocked },
    { 300, qpin_ask },
    { 600, qpin_waits },
    { 800, qpin_gone },
    { 900, NULL },
  };

  int i;

  g_before = both_before;
  g_after  = both_after;
  g_notifications = "notifications";
  run(steps, 6);
  for (i = 0; i < 3; i++)
    {
      assert_true(g_seen[i]);
    }
}

/****************************************************************************
 * Name: test_ring_caps
 *
 * Description:
 *   The label's capitals, and the Month's day's, in the owner's language:
 *   Polish and French letters made capitals (Latin-1, Latin Extended-A),
 *   the sharp s, the dotless i and what is not a letter as they are; a
 *   label cut at a character's end, never inside it; a stray byte kept.
 ****************************************************************************/

static void test_ring_caps(void **state)
{
  char buf[16];

  full_caps(buf, sizeof(buf), "Si\xc5\x82ownia");
  assert_string_equal(buf, "SI\xc5\x81OWNIA");
  full_caps(buf, sizeof(buf), "\xc5\x9br. 14 pa\xc5\xba");
  assert_string_equal(buf, "\xc5\x9aR. 14 PA\xc5\xb9");
  full_caps(buf, sizeof(buf), "\xc4\x85\xc4\x87\xc4\x99\xc5\x84\xc3\xb3"
            "\xc5\xbc");
  assert_string_equal(buf, "\xc4\x84\xc4\x86\xc4\x98\xc5\x83\xc3\x93"
                      "\xc5\xbb");
  full_caps(buf, sizeof(buf), "f\xc3\xa9vr. ao\xc3\xbbt");
  assert_string_equal(buf, "F\xc3\x89VR. AO\xc3\x9bT");
  full_caps(buf, sizeof(buf), "\xc5\x93\xc3\xa7\xc3\xbf"
            "\xc3\x9f\xc4\xb1\xc2\xb7");
  assert_string_equal(buf, "\xc5\x92\xc3\x87\xc5\xb8"
                      "\xc3\x9f\xc4\xb1\xc2\xb7");

  /* 15 bytes of room: the fourth L with stroke, at the 15th and 16th, is
   * left out whole
   */

  full_caps(buf, sizeof(buf), "abcdefgh\xc5\x82\xc5\x82"
            "\xc5\x82\xc5\x82");
  assert_string_equal(buf, "ABCDEFGH\xc5\x81\xc5\x81\xc5\x81");
  full_caps(buf, 4, "ab\xc5\x82");
  assert_string_equal(buf, "AB");
  full_caps(buf, sizeof(buf), "a\xff" "b\xc5");
  assert_string_equal(buf, "A\xff" "B\xc5");
  full_caps(buf, 1, "abc");
  assert_string_equal(buf, "");
}

static int setup(void **state)
{
  fake_setup(state);
  g_before  = time_before;
  g_after   = time_after;
  g_alarms  = "alarms";
  g_kept    = 0;
  g_seq     = 0;
  g_lists   = 0;
  g_stops   = 0;
  g_snoozes = 0;
  g_refuse  = false;
  g_silent  = false;
  g_asked_app[0] = '\0';
  g_asked_id = 0;
  g_asked_minutes = 99;
  g_nf_version = 0;
  g_nf_asking  = 0;
  g_nf_held    = 0;
  g_nf_questions = 0;
  g_nf_hold    = false;
  g_nf_holding = false;
  g_nf_answers = 0;
  g_nf_answer  = 0;
  memset(g_seen, 0, sizeof(g_seen));
  memset(g_top, 0, sizeof(g_top));
  return 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_ring_shown, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_ring_hold, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_ring_touch, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_ring_new, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_ring_over_app, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_ring_back_held, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_ring_pin, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_ring_list, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_ring_two, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_ring_silent, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_ring_timer, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_ring_timer_plus, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_ring_after, setup, fake_teardown),
    cmocka_unit_test_setup_teardown(test_ring_question, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_ring_question_tap, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_ring_question_late, setup,
                                    fake_teardown),
    cmocka_unit_test_setup_teardown(test_ring_question_pin, setup,
                                    fake_teardown),
    cmocka_unit_test(test_ring_caps),
  };

  return cmocka_run_group_tests_name("ui_ring", tests, NULL, NULL);
}
