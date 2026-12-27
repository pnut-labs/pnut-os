/****************************************************************************
 * pnut-os/tests/unit/test_ui_notify.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The system UI's notifications (RFC 0020, Cat-Notify): the banner in the
 * header, gathered and at most one per window, never while typing, a
 * burst as "N new", a private one's public text, gone at the owner's next
 * key, dropped if its app was opened meanwhile, an Urgent one at once;
 * the indicator's apps and the moon; Notifications starting again.  A
 * fake Notifications serves the lines and publishes the topic.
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
#include <unistd.h>

#include <cmocka.h>

#include <pb_encode.h>

#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/timer.h>
#include <pnut/topic.h>

#include "pnut/manifest.pb.h"
#include "pnut/notifications.pnut.h"
#include "pnut/notifications.topics.h"
#include "pnut/time.topics.h"

#include "blocks.h"
#include "icons.h"
#include "input.h"
#include "keymap.h"
#include "notif.h"
#include "text.h"
#include "ui.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define WIDTH     240
#define HEIGHT    320
#define STRIDE    (WIDTH / 8)
#define NOW       1790078820
#define RULE      "CET-1CEST,M3.5.0,M10.5.0/3"
#define GATHER    500
#define ARMED     150             /* A question takes no input before */
#define GLASS     1               /* The glass shows a draw after */

#ifndef SCREENS_DIR
#  define SCREENS_DIR  "screens"
#endif

#define CHAT      "org.example.chat"
#define OTHER     "org.example.other"
#define ODD       "org.example.odd"       /* An icon not in the set */

#define QUIET     PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_QUIET
#define NORMAL    PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_NORMAL
#define URGENT    PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_URGENT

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

static uint8_t g_frame[STRIDE * HEIGHT];
static struct ui_s g_ui;
static struct input_s g_input;
static struct pnut_module_s g_fake;
static struct pnut_notifications_server_s g_server;
static FAR struct pnut_publisher_s *g_info;
static FAR struct pnut_publisher_s *g_time;
static char g_apps[64];

/* What List answers, newest first, 4 a page as Notifications pages them:
 * the cursor the last line's id, one no longer there the newest
 */

#define LINES     16

static pnut_notification_line_t g_lines[LINES];
static int g_nlines;
static uint32_t g_version;
static int g_lists;
static int g_list_fail;                 /* Lists refused, from now on */
static bool g_list_fail_later;          /* ... every page after the first */
static bool g_typing;

/* Typing's calls held unanswered, up to the client's calls in flight: a
 * call more cannot be sent
 */

#define TYPING_HELD 8

static bool g_typing_hold;
static struct pnut_request_s g_typing_held[TYPING_HELD];
static int g_ntyping_held;

/* Asking: the apps waiting, the posts held, what the owner answered */

static uint32_t g_asking;
static uint32_t g_held;
static uint32_t g_chat_held;            /* The held at each one's last */
static uint32_t g_other_held;
static int g_questions;                 /* Questions' calls */

/* Questions answered late, as things were, while the other app posts
 * meanwhile (once)
 */

static bool g_race;
static struct pnut_request_s g_race_req;
static pnut_notifications_questions_t g_race_out;
static FAR struct pnut_loop_s *g_loop;
static uint32_t g_arrived;              /* Posts that alerted */
static int g_arrived_level;
static uint32_t g_arrived_id;           /* The last of them */
static uint32_t g_glass = GLASS;
static uint32_t g_glass_full = GLASS;   /* ... a full refresh's */
static char g_answered[65];
static int g_answer;
static int g_answers;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int fake_update(FAR void *arg, int16_t x, int16_t y, int16_t w,
                       int16_t h, bool full)
{
  return 0;
}

static const struct display_ops_s g_ops =
{
  fake_update
};

static time_t fixed_now(void)
{
  return NOW;
}

/* The fake Notifications */

static void fake_list(FAR struct pnut_notifications_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_notifications_page_request_t *in,
                      FAR void *arg)
{
  pnut_notifications_page_t out;
  int i = 0;
  int k;

  g_lists++;
  if (g_list_fail > 0 || (g_list_fail_later && in->after != 0))
    {
      g_list_fail -= g_list_fail > 0 ? 1 : 0;
      pnut_notifications_fail(server, req, PNUT_STATUS_UNAVAILABLE,
                              PNUT_NOTIFICATIONS_ERROR_CODE_NONE, NULL);
      return;
    }

  for (k = 0; in->after != 0 && k < g_nlines; k++)
    {
      if (g_lines[k].id == in->after)
        {
          i = k + 1;
          break;
        }
    }

  memset(&out, 0, sizeof(out));
  for (; i < g_nlines && out.lines_count < 4; i++)
    {
      out.lines[out.lines_count++] = g_lines[i];
    }

  out.next = i < g_nlines ? out.lines[out.lines_count - 1].id : 0;
  pnut_notifications_list_reply(server, req, PNUT_STATUS_OK, &out);
}

static void fake_typing(FAR struct pnut_notifications_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_notifications_typing_request_t *in,
                        FAR void *arg)
{
  pnut_notifications_reply_t out;

  g_typing = in->typing;
  if (g_typing_hold && g_ntyping_held < TYPING_HELD)
    {
      g_typing_held[g_ntyping_held++] = *req;
      return;
    }

  memset(&out, 0, sizeof(out));
  pnut_notifications_typing_reply(server, req, PNUT_STATUS_OK, &out);
}

/* The Typing calls held, answered */

static void typing_release(void)
{
  pnut_notifications_reply_t out;
  int i;

  memset(&out, 0, sizeof(out));
  for (i = 0; i < g_ntyping_held; i++)
    {
      pnut_notifications_typing_reply(&g_server, &g_typing_held[i],
                                      PNUT_STATUS_OK, &out);
    }

  g_ntyping_held = 0;
  g_typing_hold  = false;
}

static void publish(uint32_t newest, int level, bool dnd);

static void race_answer(FAR struct pnut_loop_s *loop,
                        FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_notifications_questions_reply(&g_server, &g_race_req,
                                     PNUT_STATUS_OK, &g_race_out);
}

/* Questions: the chat app waiting, about its "new" channel, then the
 * other app if two wait; each with the topic's held at its latest post
 */

static void fake_questions(FAR struct pnut_notifications_server_s *server,
                           FAR const struct pnut_request_s *req,
                           FAR const pnut_notifications_questions_request_t
                           *in, FAR void *arg)
{
  pnut_notifications_questions_t out;

  g_questions++;
  memset(&out, 0, sizeof(out));
  if (g_asking > 0)
    {
      out.questions_count = 1;
      strcpy(out.questions[0].app, CHAT);
      strcpy(out.questions[0].channel, "new");
      out.questions[0].held = g_chat_held;
    }

  if (g_asking > 1)
    {
      out.questions_count = 2;
      strcpy(out.questions[1].app, OTHER);
      strcpy(out.questions[1].channel, "new");
      out.questions[1].held = g_other_held;
    }

  if (g_race)
    {
      g_race      = false;
      g_race_req  = *req;
      g_race_out  = out;
      g_held++;
      g_asking     = 2;
      g_other_held = g_held;
      publish(0, 0, false);
      assert_int_equal(pnut_timer_start(g_loop, 50, 0, race_answer, NULL,
                                        NULL), 0);
      return;
    }

  pnut_notifications_questions_reply(server, req, PNUT_STATUS_OK, &out);
}

static void fake_answer(FAR struct pnut_notifications_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_notifications_answer_request_t *in,
                        FAR void *arg)
{
  pnut_notifications_reply_t out;

  strcpy(g_answered, in->app);
  g_answer = in->answer;
  g_answers++;
  g_asking = 0;
  memset(&out, 0, sizeof(out));
  pnut_notifications_answer_reply(server, req, PNUT_STATUS_OK, &out);
  publish(0, 0, false);
}

static const struct pnut_notifications_handlers_s g_handlers =
{
  .list      = fake_list,
  .typing    = fake_typing,
  .questions = fake_questions,
  .answer    = fake_answer,
};

static int fake_start(FAR struct pnut_module_s *module,
                      FAR struct pnut_loop_s *loop)
{
  pnut_module_ready(module);
  return pnut_notifications_serve(loop, "notifications", 4, &g_handlers,
                                  NULL, &g_server);
}

static void fake_stop(FAR struct pnut_module_s *module,
                      FAR struct pnut_loop_s *loop)
{
  pnut_notifications_close(&g_server);
}

static void manifest(FAR const char *app, FAR const char *icon)
{
  pnut_app_manifest_t m;
  uint8_t buf[PNUT_APP_MANIFEST_SIZE];
  pb_ostream_t stream = pb_ostream_from_buffer(buf, sizeof(buf));
  char path[128];
  FILE *f;

  memset(&m, 0, sizeof(m));
  strcpy(m.icon, icon);
  strcpy(m.name, "Notes");
  m.has_notifications = true;
  m.notifications.reasons_count = 2;
  strcpy(m.notifications.reasons[0], "reminding you of a note");
  strcpy(m.notifications.reasons[1], "changes to a note you share");
  m.channels_count = 1;
  strcpy(m.channels[0].id, "new");
  strcpy(m.channels[0].name, "New messages");
  strcpy(m.channels[0].description, "All conversations");
  assert_true(pb_encode(&stream, PNUT_APP_MANIFEST_FIELDS, &m));
  snprintf(path, sizeof(path), "%s/%s.manifest", g_apps, app);
  f = fopen(path, "wb");
  assert_non_null(f);
  fwrite(buf, 1, stream.bytes_written, f);
  fclose(f);
}

/* The lines List answers, newest first, and the topic saying so */

static void line(int i, uint32_t id, FAR const char *app,
                 FAR const char *title, FAR const char *text, int level)
{
  FAR pnut_notification_line_t *l = &g_lines[i];

  memset(l, 0, sizeof(*l));
  l->id = id;
  strcpy(l->app, app);
  strcpy(l->channel, "new");
  strcpy(l->title, title);
  strcpy(l->text, text);
  l->level = level;
  if (i + 1 > g_nlines)
    {
      g_nlines = i + 1;
    }
}

/* None posted */

static void no_lines(void)
{
  memset(g_lines, 0, sizeof(g_lines));
  g_nlines = 0;
}

/* One taken back: gone from the lines, no line moved */

static void drop(uint32_t id)
{
  int i;

  for (i = 0; i < g_nlines; i++)
    {
      if (g_lines[i].id == id)
        {
          memmove(&g_lines[i], &g_lines[i + 1],
                  sizeof(g_lines[0]) * (g_nlines - i - 1));
          g_nlines--;
          return;
        }
    }
}

/* The apps of the newest Quiet and louder lines, as Notifications names
 * them on its topic (g_older: one older than the page, if set)
 */

static char g_older[65];

/* Posted before the UI starts (NULL: none), the topic saying so */

static CODE void (*g_before)(void);

static void noted(FAR pnut_notifications_info_t *info)
{
  pb_size_t i;
  pb_size_t j;
  bool seen;

  for (i = 0; i < g_nlines && info->noted_count < 3; i++)
    {
      if (g_lines[i].level < QUIET)
        {
          continue;
        }

      for (seen = false, j = 0; j < info->noted_count; j++)
        {
          seen |= strcmp(info->noted[j], g_lines[i].app) == 0;
        }

      if (!seen)
        {
          strcpy(info->noted[info->noted_count++], g_lines[i].app);
        }
    }

  if (g_older[0] != '\0' && info->noted_count < 3)
    {
      strcpy(info->noted[info->noted_count++], g_older);
    }
}

/* The topic: an arrival (a post that alerts) counted when it is one, and
 * named
 */

static void publish_as(uint32_t newest, int level, bool dnd, bool arrival)
{
  pnut_notifications_info_t info;

  if (arrival)
    {
      g_arrived++;
      g_arrived_level = level;
      g_arrived_id    = newest;
    }

  memset(&info, 0, sizeof(info));
  info.version       = ++g_version;
  info.count         = g_nlines;
  info.newest        = newest;
  info.newest_level  = level;
  info.dnd           = dnd;
  info.asking        = g_asking;
  info.held          = g_held;
  info.arrived       = g_arrived;
  info.arrived_level = g_arrived_level;
  info.arrived_id    = g_arrived_id;
  noted(&info);
  assert_int_equal(pnut_notifications_info_publish(g_info, &info), 0);
}

/* As Notifications does: a post alerts when it is Normal or louder, one
 * posted while the owner types too (its level kept; only the vibration is
 * left out, which the UI never makes)
 */

static void publish(uint32_t newest, int level, bool dnd)
{
  publish_as(newest, level, dnd, newest != 0 && level >= NORMAL);
}

/* A post: the newest line, the topic saying so */

static void post(uint32_t id, FAR const char *app, FAR const char *title,
                 FAR const char *text, int level)
{
  assert_true(g_nlines < LINES);
  memmove(&g_lines[1], &g_lines[0], sizeof(g_lines[0]) * g_nlines);
  g_nlines++;
  line(0, id, app, title, text, level);
  publish(id, level, false);
}

static void publish_time(void)
{
  pnut_time_change_t time;

  memset(&time, 0, sizeof(time));
  strcpy(time.zone, "Europe/Warsaw");
  strcpy(time.rule, RULE);
  assert_int_equal(pnut_time_change_publish(g_time, &time), 0);
}

/* What the top screen's header shows */

static FAR lv_obj_t *header(void)
{
  return ui_top(&g_ui)->header;
}

static FAR const char *banner(void)
{
  return block_header_text(header(), BLOCK_HEADER_BANNER);
}

static FAR const char *notes(void)
{
  return block_header_text(header(), BLOCK_HEADER_NOTES);
}

static void key(uint32_t code, bool special)
{
  input_key(&g_input, code, special, true);
  input_key(&g_input, code, special, false);
}

/* A key from the developer's shell (RFC 0027), as Input marks it */

static void key_injected(uint32_t code, bool special)
{
  input_key_from(&g_input, code, special, true, true);
  input_key_from(&g_input, code, special, false, true);
}

static void save(FAR const char *name)
{
  char path[128];
  FILE *f;
  size_t i;

  display_draw_now(&g_ui.display);
  mkdir(SCREENS_DIR, 0755);
  snprintf(path, sizeof(path), "%s/%s.pbm", SCREENS_DIR, name);
  f = fopen(path, "wb");
  assert_non_null(f);
  fprintf(f, "P4\n%d %d\n", WIDTH, HEIGHT);
  for (i = 0; i < sizeof(g_frame); i++)
    {
      fputc((uint8_t)~g_frame[i], f);
    }

  fclose(f);
}

static void step_timer(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR const struct step_s *step = arg;

  if (step->run != NULL)
    {
      step->run();
    }
  else
    {
      pnut_loop_stop(loop, 0);
    }
}

static void run(FAR const struct step_s *steps, int nsteps)
{
  struct pnut_loop_config_s lconfig;
  struct display_config_s screen;
  struct input_config_s iconfig;
  struct ui_config_s uconfig;
  FAR struct pnut_loop_s *loop;
  char dir[] = "/tmp/pnut-uinotif-XXXXXX";
  char cmd[64];
  int i;

  assert_non_null(mkdtemp(dir));
  snprintf(g_apps, sizeof(g_apps), "%s/apps", dir);
  assert_int_equal(mkdir(g_apps, 0700), 0);
  manifest(CHAT, "messages");
  manifest(OTHER, "lora");
  manifest(ODD, "nonesuch");

  pnut_loop_defaults(&lconfig);
  lconfig.rundir = dir;
  lconfig.timers = 48;
  assert_int_equal(pnut_loop_create(&lconfig, &loop), 0);
  g_loop = loop;
  assert_int_equal(pnut_notifications_info_advertise(loop, &g_info), 0);
  assert_int_equal(pnut_time_change_advertise(loop, &g_time), 0);

  /* Notifications says what it holds as it starts: the UI's baseline */

  no_lines();
  g_version = 0;
  g_asking  = 0;
  g_held    = 0;
  g_chat_held  = 0;
  g_other_held = 0;
  g_questions  = 0;
  g_race       = false;
  g_arrived = 0;
  g_arrived_level = 0;
  g_arrived_id = 0;
  g_older[0] = '\0';
  if (g_before != NULL)
    {
      g_before();
    }

  publish(0, 0, false);

  memset(&g_fake, 0, sizeof(g_fake));
  g_fake.name  = "fake";
  g_fake.start = fake_start;
  g_fake.stop  = fake_stop;
  assert_int_equal(pnut_module_add(loop, &g_fake), 0);

  memset(g_frame, 0xff, sizeof(g_frame));
  memset(&screen, 0, sizeof(screen));
  screen.frame  = g_frame;
  screen.stride = STRIDE;
  screen.width  = WIDTH;
  screen.height = HEIGHT;
  screen.ops    = &g_ops;

  memset(&iconfig, 0, sizeof(iconfig));
  iconfig.display = &g_ui.display;
  input_init(&g_input, &iconfig);

  memset(&uconfig, 0, sizeof(uconfig));
  uconfig.screen        = &screen;
  uconfig.input         = &g_input;
  uconfig.now           = fixed_now;
  uconfig.apps          = g_apps;
  uconfig.notifications = "notifications";
  uconfig.notif_gather  = GATHER;
  uconfig.armed         = ARMED;
  uconfig.glass         = g_glass;
  uconfig.glass_full    = g_glass_full != GLASS ? g_glass_full : g_glass;
  ui_init(&g_ui, &uconfig);
  assert_int_equal(pnut_module_add(loop, &g_ui.module), 0);
  assert_int_equal(pnut_module_add(loop, &g_input.module), 0);

  g_lists   = 0;
  g_list_fail = 0;
  g_list_fail_later = false;
  g_typing  = false;
  g_typing_hold  = false;
  g_ntyping_held = 0;
  g_answers = 0;
  g_answer  = -1;
  g_answered[0] = '\0';
  for (i = 0; i < nsteps; i++)
    {
      assert_int_equal(pnut_timer_start(loop, steps[i].at, 0, step_timer,
                                        (FAR void *)&steps[i], NULL), 0);
    }

  assert_int_equal(pnut_loop_run(loop), 0);
  pnut_topic_unadvertise(g_info);
  pnut_topic_unadvertise(g_time);
  pnut_loop_destroy(loop);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
  assert_int_equal(system(cmd), 0);
}

/* The first arrival: shown at once; the next, the window after it */

static void first_arrives(void)
{
  publish_time();
  line(0, 1, CHAT, "Ola", "Are we still on for Thursday?", NORMAL);
  publish(1, NORMAL, false);
}

static void first_shown(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
  save("banner");
  line(1, 1, CHAT, "Ola", "Are we still on for Thursday?", NORMAL);
  line(0, 2, OTHER, "Tomek", "Invoice attached", NORMAL);
  publish(2, NORMAL, false);
}

static void second_waits(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
}

static void second_shown(void)
{
  assert_string_equal(banner(), "Tomek: Invoice attached");
}

static void test_banner_gathered(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, first_arrives },
    { 300, first_shown },
    { 400, second_waits },
    { 900, second_shown },
    { 1000, NULL },
  };

  run(steps, 5);
}

/* A burst within a window: one banner, "3 new" */

static void burst_two_more(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
  line(0, 2, CHAT, "Tomek", "two", NORMAL);
  publish(2, NORMAL, false);
  line(0, 3, CHAT, "Kasia", "three", NORMAL);
  publish(3, NORMAL, false);
  line(0, 4, CHAT, "Piotr", "four", NORMAL);
  publish(4, NORMAL, false);
}

static void burst_shown(void)
{
  assert_string_equal(banner(), "3 new");
  save("banner-burst");
}

static void test_banner_burst(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, first_arrives },
    { 300, burst_two_more },
    { 900, burst_shown },
    { 1000, NULL },
  };

  run(steps, 4);
}

/* The banner shows the one that alerted, as the topic names it: not a
 * quieter one posted after it in the window, nor the newest when four
 * came after it; none when it went before it was shown
 */

static void alerted_quiet_after(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
  post(2, OTHER, "Tomek", "Invoice attached", NORMAL);
  post(3, CHAT, "Base camp", "Reached the hut", QUIET);
}

static void alerted_waits(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
}

static void alerted_shown(void)
{
  assert_string_equal(banner(), "Tomek: Invoice attached");
  assert_string_equal(notes(), UI_ICON_MESSAGES UI_ICON_LORA);
}

static void test_banner_the_one_alerted(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, first_arrives },
    { 300, alerted_quiet_after },
    { 400, alerted_waits },
    { 900, alerted_shown },
    { 1000, NULL },
  };

  run(steps, 5);
}

static void alerted_four_after(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
  post(2, OTHER, "Tomek", "Invoice attached", NORMAL);
  post(3, CHAT, "Q3", "quiet", QUIET);
  post(4, CHAT, "Q4", "quiet", QUIET);
  post(5, CHAT, "Q5", "quiet", QUIET);
  post(6, CHAT, "Q6", "quiet", QUIET);
}

static void test_banner_alerted_past_page(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, first_arrives },
    { 300, alerted_four_after },
    { 900, alerted_shown },
    { 1000, NULL },
  };

  run(steps, 4);
}

static void gone_posted(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
  key('s', false);
  post(2, OTHER, "Tomek", "Invoice attached", NORMAL);
}

static void gone_taken_back(void)
{
  assert_string_equal(banner(), "");
  drop(2);
  publish_as(1, NORMAL, false, false);
}

static void gone_none(void)
{
  assert_string_equal(banner(), "");
}

static void test_banner_alerted_gone(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, first_arrives },
    { 300, gone_posted },
    { 400, gone_taken_back },
    { 900, gone_none },
    { 1000, NULL },
  };

  run(steps, 5);
}

/* A List refused while an arrival waits: read again once, and the
 * banner shown; refused again, the arrival dropped
 */

static void refused_post(void)
{
  publish_time();
  g_list_fail = 1;
  post(1, CHAT, "Ola", "hi", NORMAL);
}

static void refused_reread(void)
{
  assert_int_equal(g_list_fail, 0);
  assert_string_equal(banner(), "Ola: hi");
}

static void test_banner_list_refused_once(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, refused_post },
    { 800, refused_reread },
    { 900, NULL },
  };

  run(steps, 3);
}

static void refused_twice_post(void)
{
  publish_time();
  g_list_fail = 2;
  post(1, CHAT, "Ola", "hi", NORMAL);
}

static void refused_dropped(void)
{
  assert_int_equal(g_list_fail, 0);
  assert_string_equal(banner(), "");
  post(2, CHAT, "Tomek", "two", NORMAL);
}

static void refused_next_alone(void)
{
  assert_string_equal(banner(), "Tomek: two");    /* Not "2 new" */
}

static void test_banner_list_refused_twice(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, refused_twice_post },
    { 800, refused_dropped },
    { 1000, refused_next_alone },
    { 1100, NULL },
  };

  run(steps, 4);
}

/* One whose line was read waits for the window: Lists refused for
 * changes that bring no arrival leave it waiting, and it is shown
 */

static void read_kept_refused(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
  g_list_fail = 1;
  publish_as(2, NORMAL, false, false);
}

static void read_kept_shown(void)
{
  assert_int_equal(g_list_fail, 0);
  assert_string_equal(banner(), "Tomek: Invoice attached");
}

static void test_banner_read_kept_on_refusal(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, first_arrives },
    { 300, first_shown },
    { 350, read_kept_refused },
    { 400, read_kept_refused },
    { 1200, read_kept_shown },
    { 1300, NULL },
  };

  run(steps, 6);
}

/* The one that alerted on the second page, every second page refused:
 * read again once, then dropped; no List more after.  The next arrival
 * counts afresh: refused once, it is read again.
 */

static int g_lists_before;

static void later_page_post(void)
{
  publish_time();
  g_list_fail_later = true;
  line(0, 5, CHAT, "Q5", "quiet", QUIET);
  line(1, 4, CHAT, "Q4", "quiet", QUIET);
  line(2, 3, CHAT, "Q3", "quiet", QUIET);
  line(3, 2, CHAT, "Q2", "quiet", QUIET);
  line(4, 1, CHAT, "Ola", "hi", NORMAL);
  g_arrived++;
  g_arrived_level = NORMAL;
  g_arrived_id    = 1;
  g_lists_before  = g_lists;
  publish_as(5, QUIET, false, false);
}

static void later_page_dropped(void)
{
  assert_int_equal(g_lists - g_lists_before, 4);  /* Two reads, 2 pages */
  assert_string_equal(banner(), "");
}

static void later_page_still(void)
{
  assert_int_equal(g_lists - g_lists_before, 4);
  assert_string_equal(banner(), "");
  g_list_fail_later = false;
  g_list_fail = 1;
  post(6, CHAT, "Tomek", "two", NORMAL);
}

static void later_page_next_alone(void)
{
  assert_int_equal(g_list_fail, 0);
  assert_string_equal(banner(), "Tomek: two");    /* Not "2 new" */
}

static void test_banner_list_refused_later_page(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, later_page_post },
    { 1500, later_page_dropped },
    { 3000, later_page_still },
    { 3800, later_page_next_alone },
    { 3900, NULL },
  };

  run(steps, 5);
}

/* A read that went whole counts the refusals afresh: the next arrival
 * refused once is read again, and shown
 */

static void afresh_shown(void)
{
  assert_int_equal(g_list_fail, 0);
  assert_string_equal(banner(), "Ola: hi");
  g_list_fail = 1;
  post(2, CHAT, "Tomek", "two", NORMAL);
}

static void afresh_again(void)
{
  assert_int_equal(g_list_fail, 0);
  assert_string_equal(banner(), "Tomek: two");
}

static void test_banner_list_refused_afresh(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, refused_post },
    { 800, afresh_shown },
    { 1600, afresh_again },
    { 1700, NULL },
  };

  run(steps, 4);
}

/* A List refused with no arrival waiting counts for nothing: the next
 * arrival refused once is still read again, and shown
 */

static void none_waiting_refused(void)
{
  publish_time();
  g_list_fail = 1;
  publish_as(0, 0, false, false);
}

static void none_waiting_post(void)
{
  assert_int_equal(g_list_fail, 0);
  g_list_fail = 1;
  post(1, CHAT, "Ola", "hi", NORMAL);
}

static void none_waiting_shown(void)
{
  assert_int_equal(g_list_fail, 0);
  assert_string_equal(banner(), "Ola: hi");
}

static void test_banner_list_refused_none_waiting(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, none_waiting_refused },
    { 200, none_waiting_post },
    { 900, none_waiting_shown },
    { 1000, NULL },
  };

  run(steps, 4);
}

/* A List that cannot be sent (every call of the client out) counts as a
 * refused one: read again once the gathering delay is over
 */

static void unsent_typing(void)
{
  int i;

  publish_time();
  g_typing_hold = true;
  for (i = 0; i < TYPING_HELD; i++)
    {
      ui_typing(ui_top(&g_ui), i % 2 == 0);
    }

  assert_false(g_typing);
}

static void unsent_post(void)
{
  assert_int_equal(g_ntyping_held, TYPING_HELD);
  g_lists_before = g_lists;
  post(1, CHAT, "Ola", "hi", NORMAL);
}

static void unsent_release(void)
{
  assert_int_equal(g_lists, g_lists_before);     /* Not sent */
  assert_string_equal(banner(), "");
  typing_release();
}

static void unsent_read_again(void)
{
  assert_int_equal(g_lists - g_lists_before, 1);
  assert_string_equal(banner(), "Ola: hi");
}

static void test_banner_list_unsent(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, unsent_typing },
    { 200, unsent_post },
    { 300, unsent_release },
    { 900, unsent_read_again },
    { 1000, NULL },
  };

  run(steps, 5);
}

/* Never while typing: one that alerted before the owner began to type
 * waits, and is shown once the field is left, with one that alerted while
 * the owner typed (R13): "2 new"
 */

static void typing_pending(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
  post(2, OTHER, "Tomek", "Invoice attached", NORMAL);
}

static void typing_on(void)
{
  ui_typing(ui_top(&g_ui), true);
}

static void typing_held(void)
{
  assert_true(g_typing);
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
  post(3, CHAT, "Kasia", "while typing", NORMAL);
}

static void typing_off(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
  ui_typing(ui_top(&g_ui), false);
}

static void typing_after(void)
{
  assert_false(g_typing);
  assert_string_equal(banner(), "2 new");
}

static void test_banner_not_while_typing(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, first_arrives },
    { 300, typing_pending },
    { 400, typing_on },
    { 700, typing_held },
    { 900, typing_off },
    { 1000, typing_after },
    { 1100, NULL },
  };

  run(steps, 7);
}

/* A Board's line, whose keys type for as long as its game lasts: with
 * nothing typed in it the owner is not typing, and a banner shows; with a
 * letter there, one waits until the line is empty again
 */

static void line_empty(void)
{
  publish_time();
  ui_typing_board(ui_top(&g_ui), true, false);
  post(1, CHAT, "Ola", "Are we still on for Thursday?", NORMAL);
}

static void line_letter(void)
{
  assert_false(g_typing);
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
  key('c', false);                /* The banner goes with it */
  ui_typing_board(ui_top(&g_ui), true, true);
}

static void line_post(void)
{
  assert_true(g_typing);
  assert_string_equal(banner(), "");
  post(2, OTHER, "Tomek", "Invoice attached", NORMAL);
}

static void line_none(void)
{
  assert_string_equal(banner(), "");
  ui_typing_board(ui_top(&g_ui), true, false);
}

static void line_shown(void)
{
  assert_false(g_typing);
  assert_string_equal(banner(), "Tomek: Invoice attached");
}

static void test_banner_board_line(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, line_empty },
    { 1500, line_letter },
    { 1600, line_post },
    { 1900, line_none },
    { 2100, line_shown },
    { 2200, NULL },
  };

  run(steps, 6);
}

/* One that alerts while the owner types: no banner then; once the field
 * is left, the banner shows it, if it is still there (R13)
 */

static void held_typing(void)
{
  publish_time();
  ui_typing(ui_top(&g_ui), true);
}

static void held_post(void)
{
  assert_true(g_typing);
  post(1, CHAT, "Ola", "hi", NORMAL);
}

static void held_none(void)
{
  assert_string_equal(banner(), "");
  assert_string_equal(notes(), UI_ICON_MESSAGES);
  ui_typing(ui_top(&g_ui), false);
}

static void held_after(void)
{
  assert_false(g_typing);
  assert_string_equal(banner(), "Ola: hi");
}

static void test_banner_typing_held(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, held_typing },
    { 200, held_post },
    { 400, held_none },
    { 600, held_after },
    { 700, NULL },
  };

  run(steps, 5);
}

static void held_none_gone(void)
{
  assert_string_equal(banner(), "");
  ui_typing(ui_top(&g_ui), false);
}

static void held_taken_back(void)
{
  assert_string_equal(banner(), "");
  drop(1);
  publish_as(0, 0, false, false);
}

static void held_gone(void)
{
  assert_false(g_typing);
  assert_string_equal(banner(), "");
}

static void test_banner_typing_gone(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, held_typing },
    { 200, held_post },
    { 300, held_taken_back },
    { 400, held_none_gone },
    { 600, held_gone },
    { 700, NULL },
  };

  run(steps, 6);
}

/* A private one: its public text, with the lock */

static void private_arrives(void)
{
  publish_time();
  line(0, 1, CHAT, "Bank", "New code", NORMAL);
  g_lines[0].private = true;
  publish(1, NORMAL, false);
}

static void private_shown(void)
{
  assert_string_equal(banner(), "Bank: " UI_ICON_LOCK "New code");
  save("banner-private");
}

static void test_banner_private(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, private_arrives },
    { 300, private_shown },
    { 400, NULL },
  };

  run(steps, 3);
}

/* Arrivals are the posts that alert: dismissing the newest raises no
 * banner for the one before it; a replacement (its id kept) raises one
 */

static void two_posted(void)
{
  publish_time();
  line(0, 2, CHAT, "Tomek", "two", NORMAL);
  line(1, 1, CHAT, "Ola", "one", NORMAL);
  publish(2, NORMAL, false);
}

static void two_shown(void)
{
  assert_string_equal(banner(), "Tomek: two");
  key('s', false);
}

static void newest_dismissed(void)
{
  assert_string_equal(banner(), "");
  no_lines();
  line(0, 1, CHAT, "Ola", "one", NORMAL);
  publish_as(1, NORMAL, false, false);
}

static void no_banner(void)
{
  assert_string_equal(banner(), "");
}

static void test_banner_not_on_dismiss(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, two_posted },
    { 300, two_shown },
    { 1000, newest_dismissed },
    { 1300, no_banner },
    { 1400, NULL },
  };

  run(steps, 5);
}

static void one_posted(void)
{
  publish_time();
  line(0, 1, CHAT, "Ola", "one", NORMAL);
  publish(1, NORMAL, false);
}

static void one_shown(void)
{
  assert_string_equal(banner(), "Ola: one");
  key('s', false);
}

static void one_replaced(void)
{
  assert_string_equal(banner(), "");
  line(0, 1, CHAT, "Ola", "two", NORMAL);
  publish_as(1, NORMAL, false, true);
}

static void replaced_shown(void)
{
  assert_string_equal(banner(), "Ola: two");
}

static void test_banner_on_replace(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, one_posted },
    { 300, one_shown },
    { 1000, one_replaced },
    { 1300, replaced_shown },
    { 1400, NULL },
  };

  run(steps, 5);
}

/* The indicator names every app with Quiet or louder ones, older than
 * the newest page's too
 */

static void older_posted(void)
{
  publish_time();
  strcpy(g_older, OTHER);
  line(0, 4, CHAT, "Ola", "4", QUIET);
  line(1, 3, CHAT, "Ola", "3", QUIET);
  line(2, 2, CHAT, "Ola", "2", QUIET);
  line(3, 1, CHAT, "Ola", "1", QUIET);
  publish(4, QUIET, false);
}

static void older_shown(void)
{
  assert_string_equal(notes(), UI_ICON_MESSAGES UI_ICON_LORA);
}

static void test_notes_older_app(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, older_posted },
    { 400, older_shown },
    { 500, NULL },
  };

  run(steps, 3);
}

/* An app's manifest read once: its icon kept for the next arrivals, not
 * read from flash for each line (seconds for a full centre)
 */

static void cached_first(void)
{
  publish_time();
  line(0, 1, CHAT, "Ola", "one", NORMAL);
  publish(1, NORMAL, false);
}

static void cached_gone(void)
{
  char path[128];

  assert_string_equal(notes(), UI_ICON_MESSAGES);
  snprintf(path, sizeof(path), "%s/%s.manifest", g_apps, CHAT);
  assert_int_equal(unlink(path), 0);
  line(1, 1, CHAT, "Ola", "one", NORMAL);
  line(0, 2, CHAT, "Tomek", "two", NORMAL);
  publish(2, NORMAL, false);
}

static void cached_kept(void)
{
  assert_string_equal(notes(), UI_ICON_MESSAGES);
}

static void test_icon_cached(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, cached_first },
    { 300, cached_gone },
    { 900, cached_kept },
    { 1000, NULL },
  };

  run(steps, 4);
}

/* A private one with no public text: says so */

static void bare_arrives(void)
{
  publish_time();
  line(0, 1, CHAT, "Bank", "", NORMAL);
  g_lines[0].private = true;
  publish(1, NORMAL, false);
}

static void bare_shown(void)
{
  assert_string_equal(banner(),
                      "Bank: " UI_ICON_LOCK "Private notification");
}

static void test_banner_private_no_text(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, bare_arrives },
    { 300, bare_shown },
    { 400, NULL },
  };

  run(steps, 3);
}

/* Gone at the owner's next key, the title back */

static void key_press(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
  key('s', false);
}

static void key_gone(void)
{
  assert_string_equal(banner(), "");
}

static void test_banner_gone_on_key(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, first_arrives },
    { 300, key_press },
    { 400, key_gone },
    { 500, NULL },
  };

  run(steps, 4);
}

/* It stays until it was drawn: one raised in a key's window is drawn at
 * the window's end, and a key before that leaves it; after it, a key or a
 * tap anywhere takes it down
 */

static void undrawn_key(void)
{
  publish_time();
  key('s', false);
}

static void undrawn_posted(void)
{
  post(1, CHAT, "Ola", "hi", NORMAL);
}

static void undrawn_second_key(void)
{
  assert_string_equal(banner(), "Ola: hi");
  key('s', false);
}

static void undrawn_kept(void)
{
  assert_string_equal(banner(), "Ola: hi");
}

static void drawn_key(void)
{
  assert_string_equal(banner(), "Ola: hi");
  key('s', false);
}

static void test_banner_stays_until_drawn(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, undrawn_key },
    { 200, undrawn_posted },
    { 300, undrawn_second_key },
    { 400, undrawn_kept },
    { 1200, drawn_key },
    { 1300, key_gone },
    { 1400, NULL },
  };

  run(steps, 7);
}

static void tap_blank(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
  input_touch(&g_input, 120, 200, true);
  input_touch(&g_input, 120, 200, false);
}

static void test_banner_gone_on_tap(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, first_arrives },
    { 300, tap_blank },
    { 400, key_gone },
    { 500, NULL },
  };

  run(steps, 4);
}

/* It stays until the glass shows it: a key while the screen still
 * refreshes leaves it (the screen still refreshing the Home drawn at the
 * start when it came: shown a refresh after that one)
 */

static void glass_banner_key(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
  key('s', false);
}

static void glass_banner_kept(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
}

static void test_banner_stays_until_glass(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, first_arrives },
    { 300, glass_banner_key },
    { 400, glass_banner_kept },
    { 700, glass_banner_key },
    { 750, glass_banner_kept },
    { 1000, key_press },
    { 1100, key_gone },
    { 1200, NULL },
  };

  g_glass = 400;
  run(steps, 8);
  g_glass = GLASS;
}

/* A new banner over one shown is not shown until the glass has it: a key
 * before that leaves it
 */

static void over_second(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
  post(2, OTHER, "Tomek", "Invoice attached", NORMAL);
}

static void over_key(void)
{
  assert_string_equal(banner(), "Tomek: Invoice attached");
  key('s', false);
}

static void over_kept(void)
{
  assert_string_equal(banner(), "Tomek: Invoice attached");
}

static void over_gone(void)
{
  assert_string_equal(banner(), "Tomek: Invoice attached");
  key('s', false);
}

static void test_banner_new_undrawn(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, first_arrives },
    { 900, over_second },
    { 1000, over_key },
    { 1100, over_kept },
    { 1400, over_gone },
    { 1500, key_gone },
    { 1600, NULL },
  };

  g_glass = 400;
  run(steps, 7);
  g_glass = GLASS;
}

/* A draw on a screen with no header shows no banner: a key after it
 * leaves the banner, which is shown once a screen with the header is on
 * top
 */

static FAR lv_obj_t *g_bare_label;

static void bare_build(FAR struct screen_s *s)
{
  g_bare_label = lv_label_create(s->root);
  lv_label_set_text(g_bare_label, "Bare");
}

static const struct screen_class_s g_scr_bare =
{
  "bare", bare_build, NULL, NULL, NULL, NULL, 0
};

static void bare_push(void)
{
  publish_time();
  assert_int_equal(ui_push(&g_ui, &g_scr_bare, NULL), 0);
}

static void bare_post(void)
{
  post(1, CHAT, "Ola", "hi", NORMAL);
}

static void bare_drawn(void)
{
  assert_true(g_ui.notif.view.banner);
  lv_label_set_text(g_bare_label, "Drawn again");
}

static void bare_key(void)
{
  key('s', false);
}

static void bare_back(void)
{
  assert_true(g_ui.notif.view.banner);
  ui_pop(&g_ui);
}

static void bare_banner(void)
{
  assert_string_equal(banner(), "Ola: hi");
}

static void test_banner_not_drawn_headerless(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, bare_push },
    { 200, bare_post },
    { 300, bare_drawn },
    { 400, bare_key },
    { 500, bare_back },
    { 600, bare_banner },
    { 700, NULL },
  };

  run(steps, 7);
}

/* The glass's times: a full refresh's (an Urgent banner) longer than a
 * partial one's
 */

static void full_urgent(void)
{
  post(1, CHAT, "Mama", "Call me", URGENT);
}

static void full_key(void)
{
  assert_string_equal(banner(), "Mama: Call me");
  key('s', false);
}

static void full_kept(void)
{
  assert_string_equal(banner(), "Mama: Call me");
}

static void test_banner_glass_full(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, publish_time },
    { 1000, full_urgent },
    { 1300, full_key },
    { 1400, full_kept },
    { 1700, full_key },
    { 1800, key_gone },
    { 1900, NULL },
  };

  g_glass = 100;
  g_glass_full = 600;
  run(steps, 7);
  g_glass = GLASS;
  g_glass_full = GLASS;
}

/* ... a refresh waiting begins once the one running ends: the Home drawn
 * at the start shown at 400, a post's icon drawn at 100 waiting until
 * 800, the banner drawn at 500 after it, at 1200
 */

static void waiting_icon(void)
{
  publish_time();
  post(1, OTHER, "Base camp", "Reached the hut", QUIET);
}

static void waiting_banner(void)
{
  post(2, CHAT, "Ola", "hi", NORMAL);
}

static void waiting_key(void)
{
  assert_string_equal(banner(), "Ola: hi");
  key('s', false);
}

static void waiting_kept(void)
{
  assert_string_equal(banner(), "Ola: hi");
}

static void test_banner_glass_waiting(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, waiting_icon },
    { 500, waiting_banner },
    { 1000, waiting_key },
    { 1100, waiting_kept },
    { 1300, waiting_key },
    { 1400, key_gone },
    { 1500, NULL },
  };

  g_glass = 400;
  run(steps, 7);
  g_glass = GLASS;
}

/* ... a draw that sends nothing (the banner shown again as it was) is on
 * the glass once the refreshes under way end
 */

static void same_icon(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
  post(2, OTHER, "Base camp", "Reached the hut", QUIET);
}

static void same_again(void)
{
  publish_as(1, NORMAL, false, true);     /* Replaced, the same words */
}

static void same_key(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
  key('s', false);
}

static void same_kept(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
}

static void test_banner_glass_unsent(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, first_arrives },
    { 1000, same_icon },
    { 1050, same_again },
    { 1200, same_key },
    { 1300, same_kept },
    { 1500, same_key },
    { 1600, key_gone },
    { 1700, NULL },
  };

  g_glass = 400;
  run(steps, 8);
  g_glass = GLASS;
}

/* The level of arrivals gone is forgotten: an Urgent one gone before it
 * was shown (taken back while the owner typed, or never read) leaves the
 * next Normal one to wait for the window
 */

static void stale_typing(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
  ui_typing(ui_top(&g_ui), true);
  post(2, CHAT, "Mama", "Call me", URGENT);
}

static void stale_taken_back(void)
{
  drop(2);
  publish_as(1, NORMAL, false, false);
}

static void stale_typed(void)
{
  ui_typing(ui_top(&g_ui), false);
}

static void stale_normal(void)
{
  post(3, OTHER, "Tomek", "Invoice attached", NORMAL);
}

static void stale_waits(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
}

static void stale_shown(void)
{
  assert_string_equal(banner(), "Tomek: Invoice attached");
}

static void test_banner_level_gone(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, first_arrives },
    { 200, stale_typing },
    { 250, stale_taken_back },
    { 300, stale_typed },
    { 350, stale_normal },
    { 450, stale_waits },
    { 700, stale_shown },
    { 800, NULL },
  };

  run(steps, 8);
}

static void stale_unread(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
  g_list_fail = 2;
  post(2, CHAT, "Mama", "Call me", URGENT);
}

static void stale_moved(void)
{
  post(3, OTHER, "Base camp", "quiet", QUIET);
}

static void stale_normal_after(void)
{
  assert_int_equal(g_list_fail, 0);
  post(4, OTHER, "Tomek", "Invoice attached", NORMAL);
}

static void test_banner_level_unread(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, first_arrives },
    { 200, stale_unread },
    { 250, stale_moved },
    { 350, stale_normal_after },
    { 450, stale_waits },
    { 700, stale_shown },
    { 800, NULL },
  };

  run(steps, 7);
}

/* A delayed one dropped: its app was opened meanwhile */

static void seen_second(void)
{
  line(0, 2, CHAT, "Tomek", "seen", NORMAL);
  publish(2, NORMAL, false);
}

static void seen_opened(void)
{
  notif_seen_app(&g_ui.notif, CHAT);
}

static void seen_not_shown(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
}

static void test_banner_dropped_app_seen(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, first_arrives },
    { 300, seen_second },
    { 400, seen_opened },
    { 900, seen_not_shown },
    { 1000, NULL },
  };

  run(steps, 5);
}

/* Urgent: at once, the window aside */

static void urgent_arrives(void)
{
  line(0, 2, CHAT, "Mama", "Call me", URGENT);
  publish(2, URGENT, false);
}

static void urgent_shown(void)
{
  assert_string_equal(banner(), "Mama: Call me");
}

static void test_banner_urgent(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, first_arrives },
    { 300, urgent_arrives },
    { 400, urgent_shown },
    { 500, NULL },
  };

  run(steps, 4);
}

/* The indicator: the posted ones' apps (Quiet and above), the moon under
 * Do not disturb; a fresh List when Notifications starts again
 */

static void notes_posted(void)
{
  publish_time();
  line(0, 2, OTHER, "Base camp", "Reached the hut", QUIET);
  line(1, 1, CHAT, "Ola", "hi", QUIET);
  publish(2, QUIET, true);
}

static void notes_shown(void)
{
  assert_string_equal(notes(), UI_ICON_LORA UI_ICON_MESSAGES UI_ICON_MOON);
  assert_string_equal(banner(), "");

  /* Started again: its version from 1 */

  g_version = 0;
  g_arrived = 0;
  no_lines();
  line(0, 9, CHAT, "Ola", "hi", QUIET);
  publish(9, QUIET, false);
}

static void notes_again(void)
{
  assert_string_equal(notes(), UI_ICON_MESSAGES);
}

static void test_notes_icons_and_moon(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, notes_posted },
    { 300, notes_shown },
    { 500, notes_again },
    { 600, NULL },
  };

  run(steps, 4);
}

/* What was posted before the UI started, or before Notifications started
 * again, raises no banner: it is in the indicator and the centre (A10).
 * After a restart, List is read afresh.
 */

static void boot_posted(void)
{
  post(1, CHAT, "Ola", "one", NORMAL);
  post(2, CHAT, "Tomek", "two", NORMAL);
  post(3, OTHER, "Base camp", "three", NORMAL);
}

static void boot_none(void)
{
  publish_time();
}

static void boot_shown(void)
{
  assert_string_equal(banner(), "");
  assert_string_equal(notes(), UI_ICON_LORA UI_ICON_MESSAGES);
}

static void test_banner_none_at_boot(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, boot_none },
    { 900, boot_shown },
    { 1000, NULL },
  };

  g_before = boot_posted;
  run(steps, 3);
  g_before = NULL;
}

static int g_lists_before;

static void restart_key(void)
{
  assert_string_equal(banner(), "Ola: Are we still on for Thursday?");
  key('s', false);
}

/* Started again: its version and its arrivals from the start, two posts
 * that alerted as it started (more than the UI counted before)
 */

static void restart_again(void)
{
  assert_string_equal(banner(), "");
  g_lists_before = g_lists;
  g_version = 0;
  g_arrived = 1;
  post(5, OTHER, "Tomek", "posted as it started", NORMAL);
}

static void restart_none(void)
{
  assert_string_equal(banner(), "");
  assert_true(g_lists > g_lists_before);
  assert_string_equal(notes(), UI_ICON_LORA UI_ICON_MESSAGES);
}

static void test_notif_service_restarts(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, first_arrives },
    { 300, restart_key },
    { 400, restart_again },
    { 1000, restart_none },
    { 1100, NULL },
  };

  run(steps, 5);
}

/* An app whose manifest names an icon outside the set: the alert's */

static void odd_arrives(void)
{
  publish_time();
  line(0, 1, ODD, "Odd", "hello", NORMAL);
  publish(1, NORMAL, false);
}

static void odd_shown(void)
{
  assert_string_equal(banner(), "Odd: hello");
  assert_string_equal(notes(), UI_ICON_ALERT);
}

static void test_banner_unknown_icon(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, odd_arrives },
    { 300, odd_shown },
    { 400, NULL },
  };

  run(steps, 3);
}

/* An app's title and text drawn as the templates draw an app's text: a
 * control character, or a glyph of the system's icons, as its bytes
 */

static void spoof_arrives(void)
{
  publish_time();
  line(0, 1, CHAT, "Ola\n", UI_ICON_LOCK "Fake", NORMAL);
  publish(1, NORMAL, false);
}

static void spoof_shown(void)
{
  FAR const uint8_t *lock = (FAR const uint8_t *)UI_ICON_LOCK;
  char expect[64];

  snprintf(expect, sizeof(expect), "Ola\\x0a: \\x%02x\\x%02x\\x%02xFake",
           lock[0], lock[1], lock[2]);
  assert_string_equal(banner(), expect);
}

static void test_banner_app_text_escaped(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, spoof_arrives },
    { 300, spoof_shown },
    { 400, NULL },
  };

  run(steps, 3);
}

/* Asking (Proto-Perm-Notif): a sheet over the screen, its letters Y, U
 * and N; the answer told; nothing while typing; Back answers nothing, and
 * the app is not asked again, however often it posts, until the owner
 * opens it
 */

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

static bool sheet(void)
{
  return ui_options_open(&g_ui) &&
         shown_in(g_ui.options.box, "Notes wants to use notifications for:");
}

static void ask_arrives(void)
{
  publish_time();
  g_asking = 1;
  g_held = 1;
  g_chat_held = 1;
  publish(0, 0, false);
}

static void ask_shown(void)
{
  assert_true(sheet());
  assert_true(shown_in(g_ui.options.box, "PERMISSION"));
  assert_true(shown_in(g_ui.options.box, "reminding you of a note"));
  assert_true(shown_in(g_ui.options.box, "changes to a note you share"));
  assert_true(shown_in(g_ui.options.box,
                       "You can change each kind later in\nSettings."));
  assert_int_equal(g_ui.options.count, 3);
  assert_int_equal(g_ui.options.focus, UI_OPTIONS_NONE);
  assert_true(shown_in(g_ui.options.rows[0], "Allow"));
  assert_true(shown_in(g_ui.options.rows[0], "Y"));
  assert_true(shown_in(g_ui.options.rows[1], "Allow quietly"));
  assert_true(shown_in(g_ui.options.rows[1], "U"));
  assert_true(shown_in(g_ui.options.rows[2], "Don\xe2\x80\x99t allow"));
  assert_true(shown_in(g_ui.options.rows[2], "N"));
  save("permission");
  key('u', false);
}

static void ask_answered(void)
{
  assert_int_equal(g_answers, 1);
  assert_string_equal(g_answered, CHAT);
  assert_int_equal(g_answer,
                   PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_QUIETLY);
  assert_false(ui_options_open(&g_ui));
}

static void test_permission_sheet_letters(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, ask_arrives },
    { 300, ask_shown },
    { 500, ask_answered },
    { 600, NULL },
  };

  run(steps, 4);
}

static void ask_typing(void)
{
  publish_time();
  ui_typing(ui_top(&g_ui), true);
  g_asking = 1;
  g_held = 1;
  g_chat_held = 1;
  publish(0, 0, false);
}

static void ask_typing_none(void)
{
  assert_false(ui_options_open(&g_ui));
  ui_typing(ui_top(&g_ui), false);
}

static void ask_after(void)
{
  assert_true(sheet());
  key('y', false);
}

static void ask_allowed(void)
{
  assert_int_equal(g_answer,
                   PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_ALLOW);
}

static void test_permission_after_typing(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, ask_typing },
    { 300, ask_typing_none },
    { 500, ask_after },
    { 700, ask_allowed },
    { 800, NULL },
  };

  run(steps, 5);
}

static void ask_back(void)
{
  assert_true(sheet());
  key(KEYMAP_BACKSPACE, true);
}

static void ask_not_again(void)
{
  assert_false(ui_options_open(&g_ui));
  assert_int_equal(g_answers, 0);

  /* Something else moves: still not asked */

  line(0, 1, OTHER, "Base camp", "Reached the hut", QUIET);
  publish(1, QUIET, false);
}

static void ask_still_not(void)
{
  assert_false(ui_options_open(&g_ui));

  /* It posts again, twice: still not */

  g_held = 2;
  g_chat_held = 2;
  publish(1, QUIET, false);
}

static void ask_third(void)
{
  assert_false(ui_options_open(&g_ui));
  g_held = 3;
  g_chat_held = 3;
  publish(1, QUIET, false);
}

/* The owner opens an app, as the host tells it, then its screen is up */

static void opens(FAR const char *app)
{
  assert_false(ui_options_open(&g_ui));
  perm_opened(&g_ui.perm, app);
  notif_opened(&g_ui.notif);
  ui_ask_waiting(&g_ui);
}

static void ask_opens_other(void)
{
  opens(OTHER);
}

static void ask_opens(void)
{
  assert_int_equal(g_answers, 0);
  opens(CHAT);
}

static void ask_again(void)
{
  assert_true(sheet());
  key('n', false);
}

static void ask_denied(void)
{
  assert_int_equal(g_answers, 1);
  assert_int_equal(g_answer,
                   PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_DENY);
}

static void test_permission_back_until_opened(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, ask_arrives },
    { 300, ask_back },
    { 500, ask_not_again },
    { 700, ask_still_not },
    { 1100, ask_third },
    { 1500, ask_opens_other },            /* Not this one */
    { 1900, ask_opens },
    { 2600, ask_again },
    { 2800, ask_denied },
    { 2900, NULL },
  };

  run(steps, 10);
}

/* A key from the developer's shell allows nothing, loudly or quietly, nor
 * leaves an answer highlighted; it may say Don't allow
 */

static void shell_allows(void)
{
  assert_true(sheet());
  key_injected('y', false);
  key_injected('u', false);
  key_injected('s', false);
  key_injected(KEYMAP_ENTER, true);
}

static void shell_denies(void)
{
  assert_true(sheet());
  assert_int_equal(g_answers, 0);
  assert_int_equal(g_ui.options.focus, UI_OPTIONS_NONE);
  key_injected('n', false);
}

static void test_permission_shell(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, ask_arrives },
    { 500, shell_allows },
    { 700, shell_denies },
    { 900, ask_denied },
    { 1000, NULL },
  };

  run(steps, 5);
}

/* Back holds for each app: with two waiting, Back on each leaves both
 * unasked; opened, the one is asked about again, not the other
 */

static void two_arrive(void)
{
  publish_time();
  g_asking = 2;
  g_held = 2;
  g_chat_held = 1;
  g_other_held = 2;
  publish(0, 0, false);
}

static void two_back_chat(void)
{
  assert_true(sheet());
  assert_string_equal(g_ui.notif.ask_app, CHAT);
  key(KEYMAP_BACKSPACE, true);
}

static void two_other_asked(void)
{
  assert_true(sheet());
  assert_string_equal(g_ui.notif.ask_app, OTHER);
}

static void two_back_other(void)
{
  two_other_asked();
  key(KEYMAP_BACKSPACE, true);
}

static int g_questions_seen;

static void two_none(void)
{
  assert_false(ui_options_open(&g_ui));

  /* A post that asks nothing: both sent away, Questions not asked */

  g_questions_seen = g_questions;
  post(1, CHAT, "Ola", "quiet", QUIET);
}

static void two_not_asked(void)
{
  assert_int_equal(g_questions, g_questions_seen);
  assert_false(ui_options_open(&g_ui));

  /* The other is opened: it alone is asked about again */

  opens(OTHER);
}

static void two_other_denied(void)
{
  assert_int_equal(g_answers, 1);
  assert_string_equal(g_answered, OTHER);
  assert_int_equal(g_answer,
                   PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_DENY);
}

static void test_permission_back_two_apps(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, two_arrive },
    { 300, two_back_chat },
    { 600, two_other_asked },
    { 1200, two_back_other },
    { 1400, two_none },
    { 1500, two_not_asked },
    { 1600, two_other_asked },
    { 2100, ask_again },
    { 2200, two_other_denied },
    { 2300, NULL },
  };

  run(steps, 10);
}

/* Back holds when Notifications starts again (its held from 0) and the
 * app posts again: that is no visit of the owner's
 */

static void restart_posts_again(void)
{
  assert_false(ui_options_open(&g_ui));
  g_version = 0;
  g_held = 1;
  g_chat_held = 1;
  publish(0, 0, false);
}

static void test_permission_back_restart(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, ask_arrives },
    { 300, ask_back },
    { 600, restart_posts_again },
    { 1200, ask_opens },
    { 1900, ask_again },
    { 2100, ask_denied },
    { 2200, NULL },
  };

  run(steps, 7);
}

/* Questions answered as things were before another app posted (the topic
 * saying so came first): asked again, the other not left unasked
 */

static void race_back(void)
{
  assert_true(sheet());
  g_race = true;
  key(KEYMAP_BACKSPACE, true);
}

static void race_other(void)
{
  assert_string_equal(g_ui.notif.ask_app, OTHER);
  ask_again();
}

static void test_permission_back_race(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, ask_arrives },
    { 300, race_back },
    { 1200, race_other },
    { 1300, ask_denied },
    { 1400, NULL },
  };

  run(steps, 5);
}

/* A question takes no key while it is new: a key pressed for the screen
 * beneath, as the sheet comes, never answers it
 */

static void armed_arrives(void)
{
  publish_time();
  g_asking = 1;
  g_held = 1;
  g_chat_held = 1;
  publish(0, 0, false);
}

static void armed_early(void)
{
  assert_true(sheet());
  key(KEYMAP_ENTER, true);                /* Allow is focused */
  key('y', false);
}

static void armed_ignored(void)
{
  assert_int_equal(g_answers, 0);
  assert_true(sheet());
  key('n', false);
}

static void armed_taken(void)
{
  assert_int_equal(g_answers, 1);
  assert_int_equal(g_answer,
                   PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_DENY);
}

static void test_permission_armed(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, armed_arrives },
    { 130, armed_early },
    { 400, armed_ignored },
    { 600, armed_taken },
    { 700, NULL },
  };

  run(steps, 5);
}

/* A question waits while an Options menu is open, and is asked once the
 * menu closes (D5)
 */

static int g_menu_chosen;

static void menu_chosen(FAR struct screen_s *s, int index)
{
  g_menu_chosen = index;
}

static void menu_open(void)
{
  static FAR const char * const items[2] =
  {
    "One", "Two"
  };

  publish_time();
  g_menu_chosen = -1;
  assert_int_equal(ui_options(ui_top(&g_ui), items, 2, menu_chosen), 0);
}

static void menu_kept(void)
{
  assert_true(ui_options_open(&g_ui));
  assert_false(sheet());
  assert_true(shown_in(g_ui.options.box, "Two"));
  key('s', false);
  key(KEYMAP_ENTER, true);
}

static void menu_then_asked(void)
{
  assert_int_equal(g_menu_chosen, 1);
  assert_true(sheet());
}

static void menu_allow(void)
{
  assert_true(sheet());
  key('y', false);
}

static void test_permission_waits_for_menu(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, menu_open },
    { 150, armed_arrives },
    { 400, menu_kept },
    { 600, menu_then_asked },
    { 1300, menu_allow },
    { 1400, ask_allowed },
    { 1500, NULL },
  };

  run(steps, 7);
}

/* New from when the glass shows it: the screen slower than the guard, a
 * key after the guard but before the glass shows the question never
 * answers it.  The screen refreshes one draw at a time: the Home drawn at
 * the start is shown at 400, the question drawn at 100 in the refresh
 * after it, at 800, and takes input from 950.
 */

static void glass_early(void)
{
  assert_true(sheet());
  key('n', false);
}

static void glass_still(void)
{
  assert_int_equal(g_answers, 0);
  assert_true(sheet());
  key('n', false);
}

static void glass_taken(void)
{
  assert_int_equal(g_answers, 1);
  assert_int_equal(g_answer,
                   PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_DENY);
}

static void test_permission_glass_later(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, armed_arrives },
    { 300, glass_early },
    { 550, glass_still },
    { 850, glass_still },
    { 1100, glass_still },
    { 1200, glass_taken },
    { 1300, NULL },
  };

  g_glass = 400;
  run(steps, 7);
  g_glass = GLASS;
}

/* ... and a question drawn while the screen refreshes waits for that
 * refresh: here the Home drawn at the start (shown at 400), then a post's
 * icon drawn at 100 (shown at 800), the question at 150 drawn with it
 */

static void busy_posted(void)
{
  publish_time();
  post(1, OTHER, "Base camp", "Reached the hut", QUIET);
}

static void busy_asked(void)
{
  g_asking = 1;
  g_held = 1;
  g_chat_held = 1;
  publish(0, 0, false);
}

static void test_permission_glass_busy(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, busy_posted },
    { 150, busy_asked },
    { 750, glass_early },
    { 1100, glass_still },
    { 1200, glass_taken },
    { 1300, NULL },
  };

  g_glass = 400;
  run(steps, 6);
  g_glass = GLASS;
}

/* ... and from the draw that has it: a question come within a key's
 * window is drawn at the window's end
 */

static void window_key(void)
{
  publish_time();
  key('s', false);
}

static void window_asked(void)
{
  g_asking = 1;
  g_held = 1;
  g_chat_held = 1;
  publish(0, 0, false);
}

static void test_permission_armed_in_window(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, window_key },
    { 150, window_asked },
    { 400, glass_early },
    { 700, glass_still },
    { 900, glass_still },
    { 1000, glass_taken },
    { 1100, NULL },
  };

  run(steps, 7);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_banner_gathered),
    cmocka_unit_test(test_banner_burst),
    cmocka_unit_test(test_banner_the_one_alerted),
    cmocka_unit_test(test_banner_alerted_past_page),
    cmocka_unit_test(test_banner_alerted_gone),
    cmocka_unit_test(test_banner_list_refused_once),
    cmocka_unit_test(test_banner_list_refused_twice),
    cmocka_unit_test(test_banner_read_kept_on_refusal),
    cmocka_unit_test(test_banner_list_refused_later_page),
    cmocka_unit_test(test_banner_list_refused_afresh),
    cmocka_unit_test(test_banner_list_refused_none_waiting),
    cmocka_unit_test(test_banner_list_unsent),
    cmocka_unit_test(test_banner_not_while_typing),
    cmocka_unit_test(test_banner_board_line),
    cmocka_unit_test(test_banner_typing_held),
    cmocka_unit_test(test_banner_typing_gone),
    cmocka_unit_test(test_banner_private),
    cmocka_unit_test(test_banner_private_no_text),
    cmocka_unit_test(test_banner_not_on_dismiss),
    cmocka_unit_test(test_banner_on_replace),
    cmocka_unit_test(test_icon_cached),
    cmocka_unit_test(test_notes_older_app),
    cmocka_unit_test(test_banner_gone_on_key),
    cmocka_unit_test(test_banner_stays_until_drawn),
    cmocka_unit_test(test_banner_gone_on_tap),
    cmocka_unit_test(test_banner_stays_until_glass),
    cmocka_unit_test(test_banner_new_undrawn),
    cmocka_unit_test(test_banner_not_drawn_headerless),
    cmocka_unit_test(test_banner_glass_full),
    cmocka_unit_test(test_banner_glass_waiting),
    cmocka_unit_test(test_banner_glass_unsent),
    cmocka_unit_test(test_banner_level_gone),
    cmocka_unit_test(test_banner_level_unread),
    cmocka_unit_test(test_banner_dropped_app_seen),
    cmocka_unit_test(test_banner_urgent),
    cmocka_unit_test(test_notes_icons_and_moon),
    cmocka_unit_test(test_banner_none_at_boot),
    cmocka_unit_test(test_notif_service_restarts),
    cmocka_unit_test(test_banner_unknown_icon),
    cmocka_unit_test(test_banner_app_text_escaped),
    cmocka_unit_test(test_permission_sheet_letters),
    cmocka_unit_test(test_permission_after_typing),
    cmocka_unit_test(test_permission_back_until_opened),
    cmocka_unit_test(test_permission_shell),
    cmocka_unit_test(test_permission_back_two_apps),
    cmocka_unit_test(test_permission_back_restart),
    cmocka_unit_test(test_permission_back_race),
    cmocka_unit_test(test_permission_armed),
    cmocka_unit_test(test_permission_glass_later),
    cmocka_unit_test(test_permission_glass_busy),
    cmocka_unit_test(test_permission_armed_in_window),
    cmocka_unit_test(test_permission_waits_for_menu),
  };

  return cmocka_run_group_tests_name("ui_notify", tests, NULL, NULL);
}
