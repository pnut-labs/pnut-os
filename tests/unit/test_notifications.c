/****************************************************************************
 * pnut-os/tests/unit/test_notifications.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Notifications (RFC 0020) in a loop with Settings and a fake Haptics:
 * who may post for whom, the owner asked first, answers and levels kept
 * as settings, quiet posts, typing and Do not disturb, one vibration for
 * a burst, cancelling a group, the topic.  Callers are named by a fake
 * Service states: the test sets g_program before each call.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include <cmocka.h>

#include <pb_encode.h>

#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/msg.h>
#include <pnut/timer.h>

#include "pnut/haptics.pnut.h"
#include "pnut/manifest.pb.h"
#include "pnut/notifications.pnut.h"
#include "pnut/notifications.topics.h"

#include "notifications.h"
#include "settings.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CHAT      "org.example.chat"
#define OTHER     "org.example.other"

#define SILENT    PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_SILENT
#define QUIET     PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_QUIET
#define NORMAL    PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_NORMAL
#define URGENT    PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_URGENT
#define ASK       PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_ASK
#define ALLOW     PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_ALLOW
#define QUIETLY   PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_QUIETLY
#define DENY      PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_DENY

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

static const struct settings_limits_s g_limits =
{
  .owners    = 4,
  .per_owner = 256,
  .secrets   = 1,
};

static char g_dir[64];
static char g_apps[96];
static char g_store[96];
static FAR const char *g_program = "ui";
static FAR struct pnut_loop_s *g_loop;
static struct settings_s g_settings;
static struct notifications_s g_notifs;
static struct pnut_module_s g_test;
static struct pnut_notifications_client_s g_client;
static struct pnut_haptics_server_s g_haptics;
static struct pnut_notifications_info_reader_s g_reader;
static pnut_notifications_info_t g_info;

/* Settings started late, by a step: what Notifications posts before it
 * has read its settings
 */

static bool g_settings_late;
static CODE int (*g_settings_start)(FAR struct pnut_module_s *module,
                                    FAR struct pnut_loop_s *loop);

/* Notifications stopped, for a run: Settings alone, and the test's module
 * writing Notifications' settings as another would (`settings set`)
 */

static bool g_notifs_stopped;
static struct pnut_notifications_settings_s g_stopped;
static CODE void (*g_stopped_write)(void);

static int g_effects;             /* Haptics' effects and patterns */
static int g_patterns;
static int g_status;              /* The last answer's */
static uint32_t g_code;
static uint32_t g_id;
static pnut_notifications_page_t g_page;
static pnut_notifications_questions_t g_questions;
static pnut_notifications_apps_t g_appsl;
static pnut_notification_opened_t g_opened;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Service states, faked: every caller is g_program; NULL: a command typed
 * in the developer's shell, a task of no program that the console started
 */

static int fake_who(FAR void *arg, pid_t pid, FAR const char **programp)
{
  *programp = g_program;
  return g_program != NULL ? OK : -ESRCH;
}

static int fake_origin(FAR void *arg, pid_t pid, FAR const char **programp)
{
  *programp = "console";
  return OK;
}

static int64_t fake_now(FAR void *arg)
{
  return 1795000000;
}

static bool fake_clock(FAR void *arg)
{
  return true;
}

/* Haptics, faked: counted */

static void fake_effect(FAR struct pnut_haptics_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_haptics_effect_request_t *in,
                        FAR void *arg)
{
  pnut_haptics_reply_t out;

  memset(&out, 0, sizeof(out));
  g_effects++;
  pnut_haptics_effect_reply(server, req, PNUT_STATUS_OK, &out);
}

static void fake_pattern(FAR struct pnut_haptics_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_haptics_pattern_request_t *in,
                         FAR void *arg)
{
  pnut_haptics_reply_t out;

  memset(&out, 0, sizeof(out));
  g_patterns++;
  pnut_haptics_pattern_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_haptics_handlers_s g_haptics_handlers =
{
  fake_effect, fake_pattern, NULL
};

/* An app's manifest, as tools/app-manifest writes it; its first
 * channel's level as given (manifest_level), else Normal
 */

static void manifest_level(FAR const char *app, int nchannels, int first)
{
  static const char * const ids[] =
  {
    "new", "loud"
  };

  int levels[] =
  {
    first, URGENT
  };

  pnut_app_manifest_t m;
  uint8_t buf[PNUT_APP_MANIFEST_SIZE];
  pb_ostream_t stream = pb_ostream_from_buffer(buf, sizeof(buf));
  char path[200];
  FILE *f;
  int i;

  memset(&m, 0, sizeof(m));
  strcpy(m.icon, "messages");
  strcpy(m.name, "Chat");
  for (i = 0; i < nchannels; i++)
    {
      strcpy(m.channels[i].id, ids[i]);
      strcpy(m.channels[i].name, ids[i]);
      strcpy(m.channels[i].description, "About it");
      m.channels[i].level = levels[i];
    }

  m.channels_count = nchannels;
  assert_true(pb_encode(&stream, PNUT_APP_MANIFEST_FIELDS, &m));
  snprintf(path, sizeof(path), "%s/%s.manifest", g_apps, app);
  f = fopen(path, "wb");
  assert_non_null(f);
  fwrite(buf, 1, stream.bytes_written, f);
  fclose(f);
}

static void manifest(FAR const char *app, int nchannels)
{
  manifest_level(app, nchannels, NORMAL);
}

/* The client's answers */

static void post_done(FAR struct pnut_notifications_client_s *client,
                      int status,
                      FAR const pnut_notifications_post_reply_t *out,
                      FAR const pnut_error_t *err, FAR void *arg)
{
  g_status = status;
  g_code   = err != NULL ? err->code : 0;
  g_id     = out != NULL ? out->id : 0;
}

static void reply_done(FAR struct pnut_notifications_client_s *client,
                       int status, FAR const pnut_notifications_reply_t *out,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  g_status = status;
  g_code   = err != NULL ? err->code : 0;
}

static void page_done(FAR struct pnut_notifications_client_s *client,
                      int status, FAR const pnut_notifications_page_t *out,
                      FAR const pnut_error_t *err, FAR void *arg)
{
  g_status = status;
  memset(&g_page, 0, sizeof(g_page));
  if (out != NULL)
    {
      g_page = *out;
    }
}

static void questions_done(FAR struct pnut_notifications_client_s *client,
                           int status,
                           FAR const pnut_notifications_questions_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  g_status = status;
  memset(&g_questions, 0, sizeof(g_questions));
  if (out != NULL)
    {
      g_questions = *out;
    }
}

static void apps_done(FAR struct pnut_notifications_client_s *client,
                      int status, FAR const pnut_notifications_apps_t *out,
                      FAR const pnut_error_t *err, FAR void *arg)
{
  g_status = status;
  memset(&g_appsl, 0, sizeof(g_appsl));
  if (out != NULL)
    {
      g_appsl = *out;
    }
}

static void opened_done(FAR struct pnut_notifications_client_s *client,
                        int status,
                        FAR const pnut_notification_opened_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  g_status = status;
  memset(&g_opened, 0, sizeof(g_opened));
  if (out != NULL)
    {
      g_opened = *out;
    }
}

static void on_info(FAR struct pnut_notifications_info_reader_s *reader,
                    FAR const pnut_notifications_info_t *msg, FAR void *arg)
{
  g_info = *msg;
}

/* The calls, as the program g_program names */

static void post_as(FAR const char *program, FAR const char *app,
                    FAR const char *channel, FAR const char *group,
                    bool quiet)
{
  pnut_notifications_post_request_t req;

  memset(&req, 0, sizeof(req));
  req.has_notification = true;
  strcpy(req.notification.app, app);
  strcpy(req.notification.channel, channel);
  strcpy(req.notification.group, group);
  strcpy(req.notification.title, "Ola");
  strcpy(req.notification.text, "Are we still on?");
  req.quiet = quiet;
  g_program = program;
  g_status  = -1;
  assert_int_equal(pnut_notifications_post(&g_client, &req, 0, post_done,
                                           NULL), 0);
}

static void post_ongoing(FAR const char *app, FAR const char *group)
{
  pnut_notifications_post_request_t req;

  memset(&req, 0, sizeof(req));
  req.has_notification = true;
  strcpy(req.notification.app, app);
  strcpy(req.notification.channel, "new");
  strcpy(req.notification.group, group);
  strcpy(req.notification.title, "Sending");
  req.notification.ongoing = true;
  req.quiet = true;
  g_program = "data";
  assert_int_equal(pnut_notifications_post(&g_client, &req, 0, post_done,
                                           NULL), 0);
}

static void answer_as(FAR const char *program, FAR const char *app,
                      int answer)
{
  pnut_notifications_answer_request_t req;

  memset(&req, 0, sizeof(req));
  strcpy(req.app, app);
  req.answer = answer;
  g_program = program;
  assert_int_equal(pnut_notifications_answer(&g_client, &req, 0,
                                             reply_done, NULL), 0);
}

static void answer_as_ui(FAR const char *app, int answer)
{
  answer_as("ui", app, answer);
}

static void list_as_ui(void)
{
  pnut_notifications_page_request_t req;

  memset(&req, 0, sizeof(req));
  g_program = "ui";
  assert_int_equal(pnut_notifications_list(&g_client, &req, 0, page_done,
                                           NULL), 0);
}

static void questions_as_ui(void)
{
  pnut_notifications_questions_request_t req;

  memset(&req, 0, sizeof(req));
  g_program = "ui";
  assert_int_equal(pnut_notifications_questions(&g_client, &req, 0,
                                                questions_done, NULL), 0);
}

static void cancel_as(FAR const char *app, FAR const char *group,
                      bool forget)
{
  pnut_notifications_cancel_request_t req;

  memset(&req, 0, sizeof(req));
  strcpy(req.app, app);
  strcpy(req.group, group);
  req.forget = forget;
  g_program  = "data";
  g_status   = -1;
  assert_int_equal(pnut_notifications_cancel(&g_client, &req, 0,
                                             reply_done, NULL), 0);
}

/* The loop: Settings, Notifications, the fake Haptics, the test's client */

static int late_start(FAR struct pnut_module_s *module,
                      FAR struct pnut_loop_s *loop)
{
  return 0;
}

static void settings_now(void)
{
  assert_int_equal(g_settings_start(&g_settings.module, g_loop), 0);
}

static int test_start(FAR struct pnut_module_s *module,
                      FAR struct pnut_loop_s *loop)
{
  assert_int_equal(pnut_haptics_serve(loop, "haptics", 4,
                                      &g_haptics_handlers, NULL,
                                      &g_haptics), 0);
  assert_int_equal(pnut_notifications_connect(loop, "notifications", NULL,
                                              NULL, &g_client), 0);
  assert_int_equal(pnut_notifications_info_subscribe(loop, on_info, NULL,
                                                     &g_reader), 0);
  pnut_module_ready(module);
  return 0;
}

static void test_stop(FAR struct pnut_module_s *module,
                      FAR struct pnut_loop_s *loop)
{
  pnut_notifications_info_unsubscribe(&g_reader);
  pnut_notifications_disconnect(&g_client);
  pnut_haptics_close(&g_haptics);
}

/* Notifications' settings opened by the test's module, written once read */

static void stopped_changed(FAR struct pnut_settings_cache_s *cache,
                            int index, FAR void *arg)
{
  if (index == PNUT_SETTINGS_CACHE_ALL && g_stopped_write != NULL)
    {
      g_stopped_write();
      g_stopped_write = NULL;
    }
}

static int stopped_start(FAR struct pnut_module_s *module,
                         FAR struct pnut_loop_s *loop)
{
  assert_int_equal(pnut_notifications_settings_open(module,
                                                    stopped_changed, NULL,
                                                    &g_stopped), 0);
  pnut_module_ready(module);
  return 0;
}

static void stopped_stop(FAR struct pnut_module_s *module,
                         FAR struct pnut_loop_s *loop)
{
  pnut_notifications_settings_close(&g_stopped);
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

static void run(FAR const struct step_s *steps, int nsteps, bool fresh)
{
  struct pnut_loop_config_s lconfig;
  struct settings_config_s sconfig;
  struct notifications_config_s nconfig;
  char cmd[160];
  int i;

  if (fresh)
    {
      snprintf(g_dir, sizeof(g_dir), "/tmp/pnut-notif-%d", (int)getpid());
      snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
      assert_int_equal(system(cmd), 0);
      assert_int_equal(mkdir(g_dir, 0700), 0);
      snprintf(g_apps, sizeof(g_apps), "%s/apps", g_dir);
      snprintf(g_store, sizeof(g_store), "%s/store", g_dir);
      assert_int_equal(mkdir(g_apps, 0700), 0);
      manifest(CHAT, 2);
      manifest(OTHER, 1);
    }

  pnut_loop_defaults(&lconfig);
  lconfig.rundir = g_dir;
  lconfig.timers = 64;            /* A step's timer each, beside the rest */
  assert_int_equal(pnut_loop_create(&lconfig, &g_loop), 0);

  memset(&sconfig, 0, sizeof(sconfig));
  sconfig.dir    = g_dir;
  sconfig.limits = g_limits;
  sconfig.delay  = 20;
  settings_init(&g_settings, &sconfig);
  if (g_settings_late)
    {
      g_settings_start         = g_settings.module.start;
      g_settings.module.start  = late_start;
    }

  assert_int_equal(pnut_module_add(g_loop, &g_settings.module), 0);

  memset(&nconfig, 0, sizeof(nconfig));
  nconfig.dir       = g_store;
  nconfig.apps      = g_apps;
  nconfig.who       = fake_who;
  nconfig.origin    = fake_origin;
  nconfig.shells    = "console adbd";
  nconfig.now       = fake_now;
  nconfig.clock_set = fake_clock;
  nconfig.gather_ms = 5000;
  if (!g_notifs_stopped)
    {
      notifications_init(&g_notifs, &nconfig);
      assert_int_equal(pnut_module_add(g_loop, &g_notifs.module), 0);
    }

  memset(&g_test, 0, sizeof(g_test));
  g_test.name  = "test";
  g_test.start = g_notifs_stopped ? stopped_start : test_start;
  g_test.stop  = g_notifs_stopped ? stopped_stop : test_stop;
  assert_int_equal(pnut_module_add(g_loop, &g_test), 0);

  g_effects  = 0;
  g_patterns = 0;
  memset(&g_info, 0, sizeof(g_info));
  for (i = 0; i < nsteps; i++)
    {
      assert_int_equal(pnut_timer_start(g_loop, steps[i].at, 0, step_timer,
                                        (FAR void *)&steps[i], NULL), 0);
    }

  assert_int_equal(pnut_loop_run(g_loop), 0);
  pnut_loop_destroy(g_loop);
  settings_deinit(&g_settings);
  g_settings_late  = false;
  g_notifs_stopped = false;
}

static void clean(void)
{
  char cmd[160];

  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
  assert_int_equal(system(cmd), 0);
}

/* test_notif_post_listed: allowed, a service posts for the app; listed,
 * one vibration, the topic counts it and carries no text
 */

static void listed_allow(void)
{
  answer_as_ui(CHAT, ALLOW);
}

static void listed_post(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  post_as("data", CHAT, "new", "7", false);
}

static void listed_list(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_true(g_id != 0);
  assert_int_equal(g_effects, 1);
  assert_int_equal(g_info.count, 1);
  assert_int_equal(g_info.newest, g_id);
  assert_int_equal(g_info.newest_level, NORMAL);
  list_as_ui();
}

static void listed_seen(void)
{
  pnut_notifications_page_request_t req;

  assert_int_equal(g_page.lines_count, 1);
  assert_string_equal(g_page.lines[0].title, "Ola");
  assert_string_equal(g_page.lines[0].app, CHAT);
  assert_int_equal(g_page.lines[0].level, NORMAL);

  /* Another program than the system UI reads nothing */

  memset(&req, 0, sizeof(req));
  g_program = "data";
  assert_int_equal(pnut_notifications_list(&g_client, &req, 0, page_done,
                                           NULL), 0);
}

static void listed_refused(void)
{
  assert_int_equal(g_status, PNUT_STATUS_DENIED);
}

static void test_notif_post_listed(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, listed_allow },
    { 500, listed_post },
    { 700, listed_list },
    { 900, listed_seen },
    { 1100, listed_refused },
    { 1200, NULL },
  };

  run(steps, 6, true);
  clean();
}

/* test_notif_app_for_other_denied: an app posts for itself only */

static void other_post(void)
{
  post_as(CHAT, OTHER, "new", "", false);
}

static void other_refused(void)
{
  assert_int_equal(g_status, PNUT_STATUS_DENIED);
  post_as(CHAT, CHAT, "nosuch", "", false);
}

static void other_no_channel(void)
{
  assert_int_equal(g_status, PNUT_STATUS_NOTFOUND);
  post_as("data", "org.example.none", "new", "", false);
}

static void other_no_app(void)
{
  assert_int_equal(g_status, PNUT_STATUS_NOTFOUND);
}

static void test_notif_app_for_other_denied(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, other_post },
    { 500, other_refused },
    { 700, other_no_channel },
    { 900, other_no_app },
    { 1000, NULL },
  };

  run(steps, 5, true);
  clean();
}

/* test_notif_caller_unknown: a program whose manifest is there but
 * cannot be read (does not decode, or cannot be opened) is no service
 * that may post or cancel for any app: it is told to try again
 * (UNAVAILABLE); a program with no manifest is a service (P6)
 */

#define BROKEN "org.example.broken"
#define LOOPED "org.example.looped"

static void unknown_post(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  post_as("data", CHAT, "new", "1", false);
}

static void unknown_cancel(void)
{
  pnut_notifications_cancel_request_t req;
  char path[200];
  FILE *f;

  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_info.count, 1);
  snprintf(path, sizeof(path), "%s/%s.manifest", g_apps, BROKEN);
  f = fopen(path, "wb");
  assert_non_null(f);
  fwrite("\xff\xff\xff", 1, 3, f);
  fclose(f);

  memset(&req, 0, sizeof(req));
  strcpy(req.app, CHAT);
  strcpy(req.group, "1");
  g_program = BROKEN;
  g_status  = -1;
  assert_int_equal(pnut_notifications_cancel(&g_client, &req, 0,
                                             reply_done, NULL), 0);
}

static void unknown_refused(void)
{
  assert_int_equal(g_status, PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(g_info.count, 1);
  post_as(BROKEN, CHAT, "new", "2", false);
}

static void unknown_post_refused(void)
{
  pnut_notifications_cancel_request_t req;
  char path[200];

  assert_int_equal(g_status, PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(g_info.count, 1);

  /* A manifest that cannot be opened (a link to itself) */

  snprintf(path, sizeof(path), "%s/%s.manifest", g_apps, LOOPED);
  assert_int_equal(symlink(LOOPED ".manifest", path), 0);
  memset(&req, 0, sizeof(req));
  strcpy(req.app, CHAT);
  strcpy(req.group, "1");
  g_program = LOOPED;
  g_status  = -1;
  assert_int_equal(pnut_notifications_cancel(&g_client, &req, 0,
                                             reply_done, NULL), 0);
}

static void unknown_looped(void)
{
  assert_int_equal(g_status, PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(g_info.count, 1);
}

static void test_notif_caller_unknown(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, listed_allow },
    { 500, unknown_post },
    { 700, unknown_cancel },
    { 900, unknown_refused },
    { 1100, unknown_post_refused },
    { 1300, unknown_looped },
    { 1400, NULL },
  };

  run(steps, 7, true);
  clean();
}

/* test_notif_manifest_level: a manifest whose channel's level is none of
 * the four is passed over, as one that does not decode: its app posts
 * nothing
 */

#define LOUD "org.example.loud"

static void level_post(void)
{
  manifest_level(LOUD, 1, 7);
  post_as("data", LOUD, "new", "1", false);
}

static void level_refused(void)
{
  assert_int_equal(g_status, PNUT_STATUS_NOTFOUND);
  assert_int_equal(g_info.held, 0);
  assert_int_equal(g_info.count, 0);

  /* One past Urgent, the first that is none */

  manifest_level(LOUD, 1, URGENT + 1);
  post_as("data", LOUD, "new", "1", false);
}

static void level_refused_again(void)
{
  assert_int_equal(g_status, PNUT_STATUS_NOTFOUND);
  assert_int_equal(g_info.held, 0);
  assert_int_equal(g_info.count, 0);
}

static void test_notif_manifest_level(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, level_post },
    { 500, level_refused },
    { 700, level_refused_again },
    { 800, NULL },
  };

  run(steps, 4, true);
  clean();
}

/* test_notif_ask_holds: not answered yet: held, the owner asked, no
 * vibration; allowed: posted, one vibration
 */

static void ask_post(void)
{
  post_as("data", CHAT, "new", "7", false);
}

static void ask_held(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_id, 0);
  assert_int_equal(g_info.asking, 1);
  assert_int_equal(g_info.held, 1);
  assert_int_equal(g_info.count, 0);
  assert_int_equal(g_effects, 0);

  /* Posting again while asked: held too, the count of held posts on */

  post_as("data", CHAT, "new", "8", false);
}

static void ask_again(void)
{
  assert_int_equal(g_info.asking, 1);
  assert_int_equal(g_info.held, 2);
  questions_as_ui();
}

static void ask_question(void)
{
  assert_int_equal(g_questions.questions_count, 1);
  assert_string_equal(g_questions.questions[0].app, CHAT);
  assert_string_equal(g_questions.questions[0].channel, "new");
  assert_int_equal(g_questions.questions[0].held, 2);  /* Moved (A3) */
  answer_as_ui(CHAT, ALLOW);
}

static void ask_posted(void)
{
  assert_int_equal(g_info.asking, 0);
  assert_int_equal(g_info.count, 2);
  assert_int_equal(g_effects, 1);
}

static void test_notif_ask_holds(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, ask_post },
    { 500, ask_held },
    { 600, ask_again },
    { 700, ask_question },
    { 900, ask_posted },
    { 1000, NULL },
  };

  run(steps, 6, true);
  clean();
}

/* test_notif_question_held: a question says when its app last posted
 * (the topic's held then), so that the system UI can tell which app
 * posted again (A3): another app's post leaves it, and it never comes
 * back to an earlier number, though the app's waiting place went with its
 * cancelled posts
 */

static FAR const pnut_notification_question_t *question_of(FAR const char
                                                           *app)
{
  int i;

  for (i = 0; i < g_questions.questions_count; i++)
    {
      if (strcmp(g_questions.questions[i].app, app) == 0)
        {
          return &g_questions.questions[i];
        }
    }

  return NULL;
}

static void held_first(void)
{
  post_as("data", CHAT, "new", "1", false);
}

static void held_asked(void)
{
  assert_int_equal(g_info.held, 1);
  questions_as_ui();
}

static void held_one(void)
{
  assert_non_null(question_of(CHAT));
  assert_int_equal(question_of(CHAT)->held, 1);
  post_as("data", OTHER, "new", "x", false);
}

static void held_other(void)
{
  assert_int_equal(g_info.held, 2);
  questions_as_ui();
}

static void held_two(void)
{
  pnut_notifications_cancel_request_t req;

  assert_int_equal(g_questions.questions_count, 2);
  assert_int_equal(question_of(CHAT)->held, 1);
  assert_int_equal(question_of(OTHER)->held, 2);

  /* Its posts taken back: its waiting place goes */

  memset(&req, 0, sizeof(req));
  strcpy(req.app, CHAT);
  strcpy(req.group, "1");
  g_program = "data";
  assert_int_equal(pnut_notifications_cancel(&g_client, &req, 0,
                                             reply_done, NULL), 0);
}

static void held_cancelled(void)
{
  assert_int_equal(g_info.asking, 1);
  post_as("data", CHAT, "new", "2", false);
}

static void held_again(void)
{
  assert_int_equal(g_info.held, 3);
  questions_as_ui();
}

static void held_three(void)
{
  assert_int_equal(question_of(CHAT)->held, 3);
  assert_int_equal(question_of(OTHER)->held, 2);
}

static void test_notif_question_held(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, held_first },
    { 500, held_asked },
    { 700, held_one },
    { 900, held_other },
    { 1100, held_two },
    { 1300, held_cancelled },
    { 1500, held_again },
    { 1700, held_three },
    { 1800, NULL },
  };

  run(steps, 9, true);
  clean();
}

/* test_notif_deny_never_asks_again: Don't allow: refused, never asked */

static void deny_answer(void)
{
  answer_as_ui(CHAT, DENY);
}

static void deny_post(void)
{
  post_as("data", CHAT, "new", "", false);
}

static void deny_refused(void)
{
  assert_int_equal(g_status, PNUT_STATUS_DENIED);
  assert_int_equal(g_code,
                   PNUT_NOTIFICATIONS_ERROR_CODE_NOT_ALLOWED);
  assert_int_equal(g_info.asking, 0);
  questions_as_ui();
}

static void deny_none(void)
{
  assert_int_equal(g_questions.questions_count, 0);
  assert_int_equal(g_effects, 0);
}

static void test_notif_deny_never_asks_again(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, deny_answer },
    { 500, deny_post },
    { 700, deny_refused },
    { 900, deny_none },
    { 1000, NULL },
  };

  run(steps, 5, true);
  clean();
}

/* test_notif_shell_allows_nothing: a command typed in the developer's shell
 * (notify answer) allows no app, quietly or not: refused, and the owner
 * still asked.  It may refuse one, and have the owner asked again.
 */

static void shell_allow(void)
{
  assert_int_equal(g_info.asking, 1);
  answer_as(NULL, CHAT, ALLOW);
}

static void shell_quietly(void)
{
  assert_int_equal(g_status, PNUT_STATUS_DENIED);
  answer_as(NULL, CHAT, QUIETLY);
}

static void shell_deny(void)
{
  assert_int_equal(g_status, PNUT_STATUS_DENIED);
  assert_int_equal(g_info.asking, 1);
  assert_int_equal(g_info.count, 0);
  answer_as(NULL, CHAT, DENY);
}

static void shell_denied(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_info.asking, 0);
  answer_as(NULL, CHAT, ASK);
}

static void shell_asked(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  deny_post();
}

static void shell_still(void)
{
  assert_int_equal(g_info.asking, 1);
}

static void test_notif_shell_allows_nothing(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, deny_post },
    { 500, shell_allow },
    { 700, shell_quietly },
    { 900, shell_deny },
    { 1100, shell_denied },
    { 1300, shell_asked },
    { 1500, shell_still },
    { 1600, NULL },
  };

  run(steps, 8, true);
  clean();
}

/* test_notif_deny_removes: Don't allow drops the posts held for the
 * answer, and takes back every notification the app posted, ongoing ones
 * too, not to the history (D7); another app's stay
 */

static void removes_post(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  post_as("data", CHAT, "new", "1", false);
  post_ongoing(CHAT, "2");
  post_as("data", OTHER, "new", "x", false);
}

static void removes_held(void)
{
  assert_int_equal(g_info.count, 2);
  assert_int_equal(g_info.asking, 1);
  answer_as_ui(OTHER, DENY);
}

static void removes_chat(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_info.asking, 0);
  assert_int_equal(g_info.count, 2);
  assert_int_equal(g_info.arrived, 1);      /* The held one not posted */
  answer_as_ui(CHAT, DENY);
}

static void removes_seen(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_info.count, 0);
  assert_int_equal(g_info.noted_count, 0);
  assert_int_equal(g_notifs.store.nhistory, 0);
}

static void test_notif_deny_removes(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, listed_allow },
    { 500, removes_post },
    { 800, removes_held },
    { 1000, removes_chat },
    { 1200, removes_seen },
    { 1300, NULL },
  };

  run(steps, 6, true);
  clean();
}

/* An app's answer slot as mirrored, or -1 */

static int app_slot(FAR const char *app)
{
  int i;

  for (i = 0; i < NOTIFICATIONS_APP_SLOTS; i++)
    {
      if (strcmp(g_notifs.apps[i].app, app) == 0)
        {
          return i;
        }
    }

  return -1;
}

/* test_notif_deny_in_settings: a Don't allow that comes as a settings
 * change (`settings set`, not an Answer) removes as Answer does, once
 * Settings has it (D7): every one the app posted, ongoing ones too, not
 * to the history; a waiting app's held posts dropped, never posted
 */

static void setting_text_in(FAR struct pnut_settings_cache_s *cache,
                            int index, FAR const char *text)
{
  pnut_setting_value_t v;

  memset(&v, 0, sizeof(v));
  v.which_value = PNUT_SETTING_VALUE_TEXT_TAG;
  strlcpy(v.value.text, text, sizeof(v.value.text));
  assert_int_equal(pnut_settings_cache_set(cache, index, &v, NULL, NULL),
                   0);
}

static void setting_text(int index, FAR const char *text)
{
  setting_text_in(&g_notifs.settings.cache, index, text);
}

static void insettings_post(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  post_as("data", CHAT, "new", "1", false);
  post_ongoing(CHAT, "2");
  post_as("data", OTHER, "new", "x", false);
}

static void insettings_deny(void)
{
  int other = app_slot("");

  assert_int_equal(g_info.count, 2);
  assert_int_equal(g_info.asking, 1);
  assert_int_equal(g_info.arrived, 1);
  setting_text(PNUT_NOTIFICATIONS_SETTINGS_ANSWER_0 + app_slot(CHAT),
               "deny");
  setting_text(PNUT_NOTIFICATIONS_SETTINGS_ANSWER_0 + other, "deny");
  setting_text(PNUT_NOTIFICATIONS_SETTINGS_APP_0 + other, OTHER);
}

static void insettings_removed(void)
{
  assert_int_equal(g_info.count, 0);
  assert_int_equal(g_info.asking, 0);
  assert_int_equal(g_info.arrived, 1);
  assert_int_equal(g_notifs.store.nhistory, 0);
}

static void test_notif_deny_in_settings(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, listed_allow },
    { 500, insettings_post },
    { 700, insettings_deny },
    { 1000, insettings_removed },
    { 1100, NULL },
  };

  run(steps, 5, true);
  clean();
}

/* test_notif_held_quiet: a quiet post held while the settings are not
 * read yet (Messages posting again at a restart) is posted quietly once
 * they are: no arrival, no vibration
 */

static void held_quiet_post(void)
{
  post_as("data", CHAT, "new", "1", true);
}

static void held_quiet_held(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_id, 0);              /* Held, not posted */
  assert_int_equal(g_info.count, 0);
  assert_int_equal(g_info.held, 1);
}

static void held_quiet_seen(void)
{
  assert_int_equal(g_info.count, 1);
  assert_int_equal(g_info.arrived, 0);
  assert_int_equal(g_effects + g_patterns, 0);
}

static void test_notif_held_quiet(void **state)
{
  static const struct step_s first[] =
  {
    { 300, listed_allow },
    { 500, NULL },
  };

  static const struct step_s again[] =
  {
    { 20, held_quiet_post },
    { 40, held_quiet_held },
    { 50, settings_now },
    { 900, held_quiet_seen },
    { 1000, NULL },
  };

  run(first, 2, true);
  g_settings_late = true;
  run(again, 5, false);
  clean();
}

/* test_notif_held_replaced: a held post replaced by one of its group is
 * released quietly only if both were quiet (finding 0): quiet over loud
 * and loud over quiet alert, quiet over quiet does not, also on the
 * owner's Allow; a held one taken back moves the others up with their
 * quiet
 */

static void replaced_post(void)
{
  post_as("data", CHAT, "new", "1", false);
  post_as("data", CHAT, "new", "1", true);
  post_as("data", CHAT, "new", "2", true);
  post_as("data", CHAT, "new", "2", false);
  post_as("data", CHAT, "new", "3", true);
  post_as("data", CHAT, "new", "3", true);
}

static void replaced_other(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_info.held, 6);
  post_as("data", OTHER, "new", "1", true);
  post_as("data", OTHER, "new", "2", false);
}

static void replaced_cancel(void)
{
  assert_int_equal(g_info.held, 8);
  cancel_as(OTHER, "1", false);
}

static void replaced_allow(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_info.count, 0);
  answer_as_ui(CHAT, ALLOW);
}

static void replaced_released(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_info.count, 3);
  assert_int_equal(g_info.arrived, 2);
  answer_as_ui(OTHER, ALLOW);
}

static void replaced_moved(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_info.count, 4);
  assert_int_equal(g_info.arrived, 3);
}

static void test_notif_held_replaced(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, replaced_post },
    { 500, replaced_other },
    { 700, replaced_cancel },
    { 900, replaced_allow },
    { 1100, replaced_released },
    { 1300, replaced_moved },
    { 1400, NULL },
  };

  run(steps, 7, true);
  clean();
}

/* test_notif_post_cut: a title whose last character was cut (a poster
 * cutting at a byte) is posted, and listed, ending before it (finding 38)
 */

static void cut_post(void)
{
  pnut_notifications_post_request_t req;

  assert_int_equal(g_status, PNUT_STATUS_OK);
  memset(&req, 0, sizeof(req));
  req.has_notification = true;
  strcpy(req.notification.app, CHAT);
  strcpy(req.notification.channel, "new");
  strcpy(req.notification.title, "Ola \xe2\x82");    /* A euro sign's start */
  strcpy(req.notification.text, "ok");
  g_program = "data";
  assert_int_equal(pnut_notifications_post(&g_client, &req, 0, post_done,
                                           NULL), 0);
}

static void cut_list(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  list_as_ui();
}

static void cut_seen(void)
{
  assert_int_equal(g_page.lines_count, 1);
  assert_string_equal(g_page.lines[0].title, "Ola ");
}

static void test_notif_post_cut(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, listed_allow },
    { 500, cut_post },
    { 700, cut_list },
    { 900, cut_seen },
    { 1000, NULL },
  };

  run(steps, 5, true);
  clean();
}

/* test_notif_quiet_place: a quiet replacement keeps its place (D1); a
 * quiet post carrying its time is stamped with it and placed among the
 * others by it (D11, R6), new or a replacement; List gives them newest
 * first in that order
 */

#define NOW_FAKE 1795000000

static uint32_t g_place[3];

static void post_timed(FAR const char *group, int64_t time, bool quiet)
{
  pnut_notifications_post_request_t req;

  memset(&req, 0, sizeof(req));
  req.has_notification = true;
  strcpy(req.notification.app, CHAT);
  strcpy(req.notification.channel, "new");
  strcpy(req.notification.group, group);
  strcpy(req.notification.title, group);
  req.notification.time = time;
  req.quiet = quiet;
  g_program = "data";
  g_status  = -1;
  assert_int_equal(pnut_notifications_post(&g_client, &req, 0, post_done,
                                           NULL), 0);
}

static void assert_listed(FAR const char *first, FAR const char *second,
                          FAR const char *third)
{
  assert_int_equal(g_page.lines_count, 3);
  assert_string_equal(g_page.lines[0].title, first);
  assert_string_equal(g_page.lines[1].title, second);
  assert_string_equal(g_page.lines[2].title, third);
}

static void place_a(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  post_timed("a", 0, false);
}

static void place_b(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  g_place[0] = g_id;
  post_timed("b", 0, false);
}

static void place_a_again(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  g_place[1] = g_id;
  post_timed("a", 0, true);
}

static void place_c(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_id, g_place[0]);
  assert_int_equal(g_info.newest, g_place[1]);
  post_timed("c", NOW_FAKE - 3600, true);
}

static void place_list(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  g_place[2] = g_id;
  list_as_ui();
}

static void place_listed(void)
{
  assert_listed("b", "a", "c");
  assert_int_equal(g_page.lines[0].level, NORMAL);
  assert_int_equal(g_page.lines[2].time, NOW_FAKE - 3600);
  post_timed("b", NOW_FAKE - 60, true);
}

static void place_moved(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_id, g_place[1]);
  list_as_ui();
}

static void place_seen(void)
{
  assert_listed("a", "b", "c");
  assert_int_equal(g_page.lines[1].time, NOW_FAKE - 60);
  assert_int_equal(g_info.newest, g_place[0]);
  assert_int_equal(g_info.arrived, 2);
}

static void test_notif_quiet_place(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, listed_allow },
    { 500, place_a },
    { 600, place_b },
    { 700, place_a_again },
    { 800, place_c },
    { 900, place_list },
    { 1000, place_listed },
    { 1100, place_moved },
    { 1200, place_seen },
    { 1300, NULL },
  };

  run(steps, 10, true);
  clean();
}

/* test_notif_quiet_no_alert, test_notif_typing_no_alert and
 * test_notif_dnd_silent: posted, no vibration.  While the owner types, a
 * post keeps its channel's level and counts as arrived (the system UI
 * holds its banner until the field is left), but nothing vibrates, then
 * or after (R13).
 */

static void quiet_post(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  post_as("data", CHAT, "new", "1", true);
}

static void quiet_seen(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_info.count, 1);
  assert_int_equal(g_effects, 0);
}

/* test_notif_arrived: the topic counts the posts that alert, a
 * replacement too, one posted while the owner types too (its level kept,
 * R13), never a quiet one nor a dismissal; and the last one's level and
 * id (D2)
 */

static uint32_t g_first;

static void typing_set(bool typing)
{
  pnut_notifications_typing_request_t req;

  memset(&req, 0, sizeof(req));
  req.typing = typing;
  g_program  = "ui";
  assert_int_equal(pnut_notifications_typing(&g_client, &req, 0,
                                             reply_done, NULL), 0);
}

static void arrived_first(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  post_as("data", CHAT, "new", "7", false);
}

static void arrived_quiet(void)
{
  assert_int_equal(g_info.arrived, 1);
  assert_int_equal(g_info.arrived_level, NORMAL);
  assert_int_equal(g_info.arrived_id, g_id);
  g_first = g_id;
  post_as("data", CHAT, "new", "8", true);
}

static void arrived_typing(void)
{
  assert_int_equal(g_info.count, 2);
  assert_int_equal(g_info.arrived, 1);
  assert_int_equal(g_info.arrived_id, g_first);
  typing_set(true);
}

static void arrived_typed(void)
{
  post_as("data", CHAT, "new", "9", false);
}

static void arrived_untyped(void)
{
  assert_int_equal(g_info.count, 3);
  assert_int_equal(g_info.newest_level, NORMAL);
  assert_int_equal(g_info.arrived, 2);
  assert_int_equal(g_info.arrived_level, NORMAL);
  assert_int_equal(g_info.arrived_id, g_id);
  typing_set(false);
}

static void arrived_replace(void)
{
  post_as("data", CHAT, "new", "7", false);
}

static void arrived_dismiss(void)
{
  pnut_notifications_id_request_t req;

  assert_int_equal(g_id, g_first);          /* Replaced: its id kept */
  assert_int_equal(g_info.count, 3);
  assert_int_equal(g_info.arrived, 3);
  assert_int_equal(g_info.arrived_id, g_first);
  assert_int_equal(g_info.newest, g_first);
  memset(&req, 0, sizeof(req));
  req.id = g_first;
  g_program = "ui";
  assert_int_equal(pnut_notifications_dismiss(&g_client, &req, 0,
                                              reply_done, NULL), 0);
}

static void arrived_after(void)
{
  assert_int_equal(g_info.count, 2);
  assert_int_equal(g_info.arrived, 3);
  assert_true(g_info.newest != g_first);
}

static void test_notif_arrived(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, listed_allow },
    { 500, arrived_first },
    { 700, arrived_quiet },
    { 800, arrived_typing },
    { 900, arrived_typed },
    { 1000, arrived_untyped },
    { 1100, arrived_replace },
    { 1300, arrived_dismiss },
    { 1500, arrived_after },
    { 1600, NULL },
  };

  run(steps, 10, true);
  clean();
}

static void test_notif_quiet_no_alert(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, listed_allow },
    { 500, quiet_post },
    { 700, quiet_seen },
    { 800, NULL },
  };

  run(steps, 4, true);
  clean();
}

static void typing_on(void)
{
  typing_set(true);
}

static void typing_post(void)
{
  post_as("data", CHAT, "new", "1", false);
}

static void typing_seen(void)
{
  assert_int_equal(g_info.count, 1);
  assert_int_equal(g_info.newest_level, NORMAL);
  assert_int_equal(g_info.arrived, 1);
  assert_int_equal(g_info.arrived_level, NORMAL);
  assert_int_equal(g_info.arrived_id, g_id);
  assert_int_equal(g_effects + g_patterns, 0);
  typing_set(false);
}

static void typing_after(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_effects + g_patterns, 0);
}

static void test_notif_typing_no_alert(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, listed_allow },
    { 400, typing_on },
    { 500, typing_post },
    { 700, typing_seen },
    { 900, typing_after },
    { 1000, NULL },
  };

  run(steps, 6, true);
  clean();
}

static void dnd_on(void)
{
  g_program = "ui";
  assert_int_equal(pnut_notifications_settings_set_dnd(
                   &g_notifs.settings, true, NULL, NULL), 0);
}

static void dnd_post(void)
{
  assert_true(g_info.dnd);
  post_as("data", CHAT, "loud", "1", false);
}

static void dnd_seen(void)
{
  assert_int_equal(g_info.count, 1);
  assert_int_equal(g_info.newest_level, SILENT);
  assert_int_equal(g_effects + g_patterns, 0);
}

static void test_notif_dnd_silent(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, listed_allow },
    { 400, dnd_on },
    { 700, dnd_post },
    { 900, dnd_seen },
    { 1000, NULL },
  };

  run(steps, 5, true);
  clean();
}

/* test_notif_answer_kept_in_settings: an answer and a level, as
 * settings, there after a restart
 */

static void kept_level(void)
{
  pnut_notifications_level_request_t req;

  assert_int_equal(g_status, PNUT_STATUS_OK);
  memset(&req, 0, sizeof(req));
  strcpy(req.app, CHAT);
  strcpy(req.channel, "new");
  req.level = URGENT;
  g_program = "ui";
  assert_int_equal(pnut_notifications_set_level(&g_client, &req, 0,
                                                reply_done, NULL), 0);
}

static void kept_apps(void)
{
  pnut_notifications_page_request_t req;

  memset(&req, 0, sizeof(req));
  g_program = "ui";
  assert_int_equal(pnut_notifications_apps(&g_client, &req, 0, apps_done,
                                           NULL), 0);
}

static void kept_seen(void)
{
  int i;
  int chat = -1;

  for (i = 0; i < g_appsl.apps_count; i++)
    {
      if (strcmp(g_appsl.apps[i].app, CHAT) == 0)
        {
          chat = i;
        }
    }

  assert_true(chat >= 0);
  assert_int_equal(g_appsl.apps[chat].answer, ALLOW);
  assert_int_equal(g_appsl.apps[chat].channels_count, 2);
  assert_string_equal(g_appsl.apps[chat].channels[0].id, "new");
  assert_int_equal(g_appsl.apps[chat].channels[0].level, URGENT);
  assert_true(g_appsl.apps[chat].channels[0].owners);
  assert_int_equal(g_appsl.apps[chat].channels[1].level, URGENT);
  assert_false(g_appsl.apps[chat].channels[1].owners);
}

static void test_notif_answer_kept_in_settings(void **state)
{
  static const struct step_s first[] =
  {
    { 300, listed_allow },
    { 500, kept_level },
    { 900, NULL },
  };

  static const struct step_s again[] =
  {
    { 400, kept_apps },
    { 600, kept_seen },
    { 700, NULL },
  };

  run(first, 3, true);
  run(again, 3, false);
  clean();
}

/* test_notif_opened: Opened answers the app and the action asked for,
 * the main one or the button's, and leaves the notification posted: the
 * system UI dismisses it once the app was started or told (D3)
 */

static void opened_post(void)
{
  pnut_notifications_post_request_t req;

  assert_int_equal(g_status, PNUT_STATUS_OK);
  memset(&req, 0, sizeof(req));
  req.has_notification = true;
  strcpy(req.notification.app, CHAT);
  strcpy(req.notification.channel, "new");
  strcpy(req.notification.group, "7");
  strcpy(req.notification.title, "Ola");
  req.notification.has_main = true;
  strcpy(req.notification.main.name, "open");
  req.notification.main.data.size = 1;
  req.notification.main.data.bytes[0] = 7;
  req.notification.has_extra = true;
  strcpy(req.notification.extra.name, "reply");
  strcpy(req.notification.extra.label, "Reply");
  g_program = "data";
  assert_int_equal(pnut_notifications_post(&g_client, &req, 0, post_done,
                                           NULL), 0);
}

static void opened_ask(bool extra)
{
  pnut_notifications_id_request_t req;

  memset(&req, 0, sizeof(req));
  req.id    = g_id;
  req.extra = extra;
  g_program = "ui";
  assert_int_equal(pnut_notifications_opened(&g_client, &req, 0,
                                             opened_done, NULL), 0);
}

static void opened_main(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_true(g_id != 0);
  opened_ask(false);
}

static void opened_seen(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_opened.id, g_id);
  assert_string_equal(g_opened.app, CHAT);
  assert_string_equal(g_opened.action.name, "open");
  assert_int_equal(g_opened.action.data.size, 1);
  assert_int_equal(g_opened.action.data.bytes[0], 7);
  assert_int_equal(g_info.count, 1);
  assert_int_equal(g_notifs.store.nhistory, 0);
  opened_ask(true);
}

static void opened_extra(void)
{
  pnut_notifications_id_request_t req;

  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_string_equal(g_opened.action.name, "reply");
  assert_int_equal(g_info.count, 1);

  /* The app opened: the system UI dismisses it, to the history */

  memset(&req, 0, sizeof(req));
  req.id = g_id;
  assert_int_equal(pnut_notifications_dismiss(&g_client, &req, 0,
                                              reply_done, NULL), 0);
}

static void opened_dismissed(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_info.count, 0);
  assert_int_equal(g_notifs.store.nhistory, 1);
}

static void test_notif_opened(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, listed_allow },
    { 500, opened_post },
    { 700, opened_main },
    { 900, opened_seen },
    { 1100, opened_extra },
    { 1300, opened_dismissed },
    { 1400, NULL },
  };

  run(steps, 7, true);
  clean();
}

/* test_notif_clear_history: an app's cancel of a group leaves the history
 * as it is; with forget it takes the group out of the history too (D9,
 * R2); Clear history (the system UI's) empties it
 */

static void dismiss_as_ui(uint32_t id)
{
  pnut_notifications_id_request_t req;

  memset(&req, 0, sizeof(req));
  req.id    = id;
  g_program = "ui";
  assert_int_equal(pnut_notifications_dismiss(&g_client, &req, 0,
                                              reply_done, NULL), 0);
}

static void history_as_ui(void)
{
  pnut_notifications_page_request_t req;

  memset(&req, 0, sizeof(req));
  g_program = "ui";
  assert_int_equal(pnut_notifications_history(&g_client, &req, 0,
                                              page_done, NULL), 0);
}

static void cleared_post1(void)
{
  post_as("data", CHAT, "new", "1", false);
}

static void cleared_dismiss(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  dismiss_as_ui(g_id);
}

static void cleared_post2(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  post_as("data", CHAT, "new", "2", false);
}

static void cleared_keep(void)
{
  assert_int_equal(g_page.lines_count, 2);
  assert_string_equal(g_page.lines[0].group, "2");
  cancel_as(CHAT, "1", false);
}

static void cleared_kept(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  history_as_ui();
}

static void cleared_both(void)
{
  assert_int_equal(g_page.lines_count, 2);
  assert_string_equal(g_page.lines[0].group, "2");
  cancel_as(CHAT, "2", true);
}

static void cleared_one(void)
{
  pnut_notifications_clear_request_t req;

  assert_int_equal(g_page.lines_count, 1);
  assert_string_equal(g_page.lines[0].group, "1");

  /* Another program than the system UI clears nothing */

  memset(&req, 0, sizeof(req));
  g_program = "data";
  assert_int_equal(pnut_notifications_clear_history(&g_client, &req, 0,
                                                    reply_done, NULL), 0);
}

static void cleared_refused(void)
{
  pnut_notifications_clear_request_t req;

  assert_int_equal(g_status, PNUT_STATUS_DENIED);
  memset(&req, 0, sizeof(req));
  g_program = "ui";
  assert_int_equal(pnut_notifications_clear_history(&g_client, &req, 0,
                                                    reply_done, NULL), 0);
}

static void cleared_done(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  history_as_ui();
}

static void cleared_seen(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_page.lines_count, 0);
}

static void test_notif_clear_history(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, listed_allow },
    { 500, cleared_post1 },
    { 700, cleared_dismiss },
    { 900, cleared_post2 },
    { 1100, cleared_dismiss },
    { 1300, history_as_ui },
    { 1500, cleared_keep },
    { 1700, cleared_kept },
    { 1900, cleared_both },
    { 2100, history_as_ui },
    { 2300, cleared_one },
    { 2500, cleared_refused },
    { 2700, cleared_done },
    { 2900, cleared_seen },
    { 3000, NULL },
  };

  run(steps, 15, true);
  clean();
}

/* test_notif_unwritten: a post whose file cannot be written, its id not
 * reservable either, is posted for this run: answered OK with its id,
 * counted, alerting, listed (R1); Clear history that cannot be written is
 * done in memory, answered OK (R23).  Each failure logged once while
 * files fail, again once they were written; gone after a restart.
 */

#define UNWRITTEN "Not written to flash"

static int g_stderr = -1;         /* The standard error, while it goes to
                                   * the log file */

/* The store's files made unwritable (as test_notifs_store.c's) */

static void store_unwritable(FAR const char *name, bool on)
{
  char path[200];
  int fd;

  snprintf(path, sizeof(path), "%s/%s", g_store, name);
  if (strcmp(name, "now") == 0)
    {
      assert_int_equal(on ? rmdir(path) : unlink(path), 0);
      if (on)
        {
          fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
          assert_true(fd >= 0);
          close(fd);
        }
      else
        {
          assert_int_equal(mkdir(path, 0700), 0);
        }
    }
  else
    {
      assert_int_equal(on ? mkdir(path, 0700) : rmdir(path), 0);
    }
}

/* Lines logged go to a file, then back to the standard error; what went
 * to the file is counted, and an assertion's message seen there is
 * passed on
 */

static void log_to_file(void)
{
  char path[160];
  int fd;

  snprintf(path, sizeof(path), "%s/log", g_dir);
  fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  assert_true(fd >= 0);
  fflush(stderr);
  g_stderr = dup(2);
  assert_true(g_stderr >= 0);
  assert_int_equal(dup2(fd, 2), 2);
  close(fd);
}

static int log_back(FAR const char *what)
{
  char path[160];
  char line[256];
  int count = 0;
  FILE *f;

  if (g_stderr < 0)
    {
      return 0;
    }

  fflush(stderr);
  dup2(g_stderr, 2);
  close(g_stderr);
  g_stderr = -1;
  snprintf(path, sizeof(path), "%s/log", g_dir);
  f = fopen(path, "r");
  while (f != NULL && fgets(line, sizeof(line), f) != NULL)
    {
      count += strstr(line, what) != NULL;
      if (strstr(line, "ERROR") != NULL || strstr(line, "LINE") != NULL)
        {
          fputs(line, stderr);
        }
    }

  if (f != NULL)
    {
      fclose(f);
    }

  return count;
}

static int log_teardown(void **state)
{
  log_back("");
  return 0;
}

static uint32_t g_unwritten;

static void unwritten_post(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  store_unwritable("now", true);
  store_unwritable("next.new", true);
  log_to_file();
  post_as("data", CHAT, "new", "1", false);
}

static void unwritten_posted(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_true(g_id != 0);
  assert_int_equal(g_info.count, 1);
  assert_int_equal(g_info.arrived, 1);
  assert_int_equal(g_info.arrived_id, g_id);
  assert_int_equal(g_effects, 1);
  g_unwritten = g_id;
  post_as("data", CHAT, "new", "2", false);
}

static void unwritten_again(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_true(g_id != 0 && g_id != g_unwritten);
  assert_int_equal(g_info.count, 2);
  list_as_ui();
}

static void unwritten_listed(void)
{
  pnut_notifications_clear_request_t req;

  assert_int_equal(g_page.lines_count, 2);
  assert_string_equal(g_page.lines[0].group, "2");

  /* Written again: then Clear history unwritable */

  store_unwritable("now", false);
  store_unwritable("next.new", false);
  post_as("data", CHAT, "new", "3", false);
  store_unwritable("history.new", true);
  memset(&req, 0, sizeof(req));
  g_program = "ui";
  assert_int_equal(pnut_notifications_clear_history(&g_client, &req, 0,
                                                    reply_done, NULL), 0);
}

static void unwritten_cleared(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_info.count, 3);
  store_unwritable("history.new", false);
  assert_int_equal(log_back(UNWRITTEN), 2);
}

static void unwritten_restarted(void)
{
  assert_int_equal(g_info.count, 1);
}

static void test_notif_unwritten(void **state)
{
  static const struct step_s first[] =
  {
    { 300, listed_allow },
    { 500, unwritten_post },
    { 700, unwritten_posted },
    { 900, unwritten_again },
    { 1100, unwritten_listed },
    { 1300, unwritten_cleared },
    { 1400, NULL },
  };

  static const struct step_s again[] =
  {
    { 400, unwritten_restarted },
    { 500, NULL },
  };

  run(first, 7, true);
  run(again, 2, false);
  clean();
}

/* test_notif_unwritten_again: a file's writes fail, then one is written,
 * then they fail again: logged once for each failing spell, so twice
 * (R30)
 */

static void clear_history_as_ui(void)
{
  pnut_notifications_clear_request_t req;

  memset(&req, 0, sizeof(req));
  g_program = "ui";
  g_status  = -1;
  assert_int_equal(pnut_notifications_clear_history(&g_client, &req, 0,
                                                    reply_done, NULL), 0);
}

static void spell_post(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  post_as("data", CHAT, "new", "1", false);
}

static void spell_fail(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  g_unwritten = g_id;
  log_to_file();
  store_unwritable("history.new", true);
  clear_history_as_ui();
}

static void spell_failing(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  clear_history_as_ui();
}

static void spell_written(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  store_unwritable("history.new", false);
  dismiss_as_ui(g_unwritten);
}

static void spell_fail_again(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_notifs.store.nhistory, 1);
  assert_false(g_notifs.store.history_stale);
  store_unwritable("history.new", true);
  clear_history_as_ui();
}

static void spell_logged(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_notifs.store.nhistory, 0);
  store_unwritable("history.new", false);
  assert_int_equal(log_back(UNWRITTEN), 2);
}

static void test_notif_unwritten_again(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, listed_allow },
    { 500, spell_post },
    { 700, spell_fail },
    { 800, spell_failing },
    { 900, spell_written },
    { 1100, spell_fail_again },
    { 1300, spell_logged },
    { 1400, NULL },
  };

  run(steps, 8, true);
  clean();
}

/* test_notif_history_cursor_gone: a History cursor no longer there (its
 * line expired or cleared) gives an empty last page, not the newest again
 * (finding 13: the system UI then stops)
 */

static void gone_dismiss(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  dismiss_as_ui(g_id);
}

static void gone_ask(void)
{
  pnut_notifications_page_request_t req;

  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_notifs.store.nhistory, 1);
  memset(&req, 0, sizeof(req));
  req.after = g_id + 1000;
  g_program = "ui";
  g_status  = -1;
  g_page.next = 1;
  assert_int_equal(pnut_notifications_history(&g_client, &req, 0,
                                              page_done, NULL), 0);
}

static void gone_seen(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_page.lines_count, 0);
  assert_int_equal(g_page.next, 0);
}

static void test_notif_history_cursor_gone(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, listed_allow },
    { 500, cleared_post1 },
    { 700, gone_dismiss },
    { 900, gone_ask },
    { 1100, gone_seen },
    { 1200, NULL },
  };

  run(steps, 6, true);
  clean();
}

/* test_notif_apps_far_cursor: a cursor past every app, or past what an
 * int holds, gives an empty last page, never a read outside the list
 */

static void far_apps(void)
{
  pnut_notifications_page_request_t req;

  memset(&req, 0, sizeof(req));
  req.after = 0x80000001u;
  g_program = "ui";
  g_status  = -1;
  assert_int_equal(pnut_notifications_apps(&g_client, &req, 0, apps_done,
                                           NULL), 0);
}

static void far_seen(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_appsl.apps_count, 0);
  assert_int_equal(g_appsl.next, 0);
}

static void test_notif_apps_far_cursor(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, far_apps },
    { 500, far_seen },
    { 600, NULL },
  };

  run(steps, 3, true);
  clean();
}

/* test_notif_flood_one_vibration: 50 posts at once, one vibration; the
 * app's 16 newest posted, the rest in the history (Review Focus 2, the
 * owner's share of 16 for each app)
 */

/* Sent as the client has room (8 calls in flight), every 5 ms: all
 * within one gathering window
 */

static int g_flood;

static void flood_tick(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_notifications_post_request_t req;

  memset(&req, 0, sizeof(req));
  req.has_notification = true;
  strcpy(req.notification.app, CHAT);
  strcpy(req.notification.channel, "new");
  strcpy(req.notification.title, "x");
  g_program = "data";
  while (g_flood < 50)
    {
      snprintf(req.notification.group, sizeof(req.notification.group),
               "%d", g_flood);
      if (pnut_notifications_post(&g_client, &req, 0, post_done,
                                  NULL) < 0)
        {
          return;                 /* No room: the next tick */
        }

      g_flood++;
    }

  pnut_timer_cancel(loop, timer);
}

static void flood_post(void)
{
  g_flood = 0;
  assert_int_equal(pnut_timer_start(g_loop, 5, 5, flood_tick, NULL, NULL),
                   0);
}

static void flood_seen(void)
{
  assert_int_equal(g_info.count, NOTIFS_APP_MAX);
  assert_int_equal(g_notifs.store.nhistory, 50 - NOTIFS_APP_MAX);
  assert_int_equal(g_effects, 1);
}

static void test_notif_flood_one_vibration(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, listed_allow },
    { 500, flood_post },
    { 1500, flood_seen },
    { 1600, NULL },
  };

  run(steps, 4, true);
  clean();
}

/* test_notif_no_room: an app's 16 all ongoing, a new post of it is
 * refused as no room (UNAVAILABLE, FULL), with no alert and no arrival
 * (R4); a replacement of one of them still goes in
 */

static void room_post(int from)
{
  char group[16];
  int i;

  for (i = from; i < from + 8; i++)
    {
      snprintf(group, sizeof(group), "%d", i);
      post_ongoing(CHAT, group);
    }
}

static void room_first(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  room_post(0);
}

static void room_second(void)
{
  room_post(8);
}

static void room_full(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_info.count, NOTIFS_APP_MAX);
  post_as("data", CHAT, "new", "x", false);
}

static void room_refused(void)
{
  assert_int_equal(g_status, PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(g_code, PNUT_NOTIFICATIONS_ERROR_CODE_FULL);
  assert_int_equal(g_info.count, NOTIFS_APP_MAX);
  assert_int_equal(g_info.arrived, 0);
  assert_int_equal(g_effects + g_patterns, 0);
  post_as("data", CHAT, "new", "3", false);
}

static void room_replaced(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_info.count, NOTIFS_APP_MAX);
  assert_int_equal(g_info.arrived, 1);
}

static void test_notif_no_room(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, listed_allow },
    { 500, room_first },
    { 700, room_second },
    { 900, room_full },
    { 1100, room_refused },
    { 1300, room_replaced },
    { 1400, NULL },
  };

  run(steps, 7, true);
  clean();
}

/* test_notif_no_room_logged: refusals for no room are logged once while
 * they go on, again only after a post was taken (R31): refused twice, an
 * ongoing one replaced, refused again: two lines
 */

#define NO_ROOM "No room"

static void spell_room_full(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_info.count, NOTIFS_APP_MAX);
  log_to_file();
  post_as("data", CHAT, "new", "x", false);
}

static void spell_room_refused(void)
{
  assert_int_equal(g_status, PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(g_code, PNUT_NOTIFICATIONS_ERROR_CODE_FULL);
  post_as("data", CHAT, "new", "y", false);
}

static void spell_room_taken(void)
{
  assert_int_equal(g_status, PNUT_STATUS_UNAVAILABLE);
  g_status = -1;
  post_ongoing(CHAT, "3");
}

static void spell_room_again(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_info.count, NOTIFS_APP_MAX);
  post_as("data", CHAT, "new", "z", false);
}

static void spell_room_logged(void)
{
  assert_int_equal(g_status, PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(g_code, PNUT_NOTIFICATIONS_ERROR_CODE_FULL);
  assert_int_equal(log_back(NO_ROOM), 2);
}

static void test_notif_no_room_logged(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, listed_allow },
    { 500, room_first },
    { 700, room_second },
    { 900, spell_room_full },
    { 1100, spell_room_refused },
    { 1300, spell_room_taken },
    { 1500, spell_room_again },
    { 1700, spell_room_logged },
    { 1800, NULL },
  };

  run(steps, 9, true);
  clean();
}

/* test_notif_noted: the topic names the apps of the newest Quiet and
 * louder notifications, newest first, each once (an app with two among
 * the newest), 3 at most (A11): a replacement that alerts makes its app
 * newer, a Silent one's app is not named
 */

#define APP_C "org.example.c"
#define APP_D "org.example.d"
#define APP_E "org.example.e"

static void set_level_as_ui(FAR const char *app, FAR const char *channel,
                            int level, bool reset)
{
  pnut_notifications_level_request_t req;

  memset(&req, 0, sizeof(req));
  strcpy(req.app, app);
  strcpy(req.channel, channel);
  req.level = level;
  req.reset = reset;
  g_program = "ui";
  assert_int_equal(pnut_notifications_set_level(&g_client, &req, 0,
                                                reply_done, NULL), 0);
}

static void noted_allow(void)
{
  manifest(APP_C, 1);
  manifest(APP_D, 1);
  manifest(APP_E, 1);
  answer_as_ui(CHAT, ALLOW);
  answer_as_ui(OTHER, ALLOW);
  answer_as_ui(APP_C, ALLOW);
}

static void noted_allow2(void)
{
  answer_as_ui(APP_D, ALLOW);
  answer_as_ui(APP_E, ALLOW);
}

static void noted_silent(void)
{
  set_level_as_ui(APP_E, "new", SILENT, false);
}

static void noted_post(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  post_as("data", CHAT, "new", "1", true);
  post_as("data", OTHER, "new", "1", true);
  post_as("data", CHAT, "new", "1", false);
  post_as("data", APP_C, "new", "1", true);
  post_as("data", APP_D, "new", "1", true);
  post_as("data", APP_D, "new", "2", true);
  post_as("data", APP_E, "new", "1", true);
}

static void noted_seen(void)
{
  assert_int_equal(g_info.count, 6);
  assert_int_equal(g_info.noted_count, 3);
  assert_string_equal(g_info.noted[0], APP_D);
  assert_string_equal(g_info.noted[1], APP_C);
  assert_string_equal(g_info.noted[2], CHAT);
}

static void test_notif_noted(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, noted_allow },
    { 400, noted_allow2 },
    { 500, noted_silent },
    { 700, noted_post },
    { 1000, noted_seen },
    { 1100, NULL },
  };

  run(steps, 6, true);
  clean();
}

/* test_notif_clear_spares_ongoing: Clear all dismisses every one to the
 * history but the ongoing ones, which X does not dismiss either
 */

static void spares_post(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  post_as("data", CHAT, "new", "1", false);
  post_ongoing(CHAT, "2");
}

static void spares_clear(void)
{
  pnut_notifications_clear_request_t req;

  assert_int_equal(g_info.count, 2);
  memset(&req, 0, sizeof(req));
  g_program = "ui";
  assert_int_equal(pnut_notifications_clear(&g_client, &req, 0,
                                            reply_done, NULL), 0);
}

static void spares_cleared(void)
{
  pnut_notifications_id_request_t req;

  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_info.count, 1);
  assert_int_equal(g_notifs.store.nhistory, 1);
  assert_true(g_notifs.store.now[0].ongoing);
  memset(&req, 0, sizeof(req));
  req.id = g_notifs.store.now[0].id;
  g_program = "ui";
  assert_int_equal(pnut_notifications_dismiss(&g_client, &req, 0,
                                              reply_done, NULL), 0);
}

static void spares_kept(void)
{
  assert_int_equal(g_status, PNUT_STATUS_NOTFOUND);
  assert_int_equal(g_info.count, 1);
}

static void test_notif_clear_spares_ongoing(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, listed_allow },
    { 500, spares_post },
    { 700, spares_clear },
    { 900, spares_cleared },
    { 1100, spares_kept },
    { 1200, NULL },
  };

  run(steps, 6, true);
  clean();
}

/* test_notif_level_reset: a channel's level set by the owner, then reset:
 * the manifest's again, not the owner's, after a restart too
 */

static void reset_set(void)
{
  set_level_as_ui(CHAT, "new", URGENT, false);
}

static void reset_reset(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  set_level_as_ui(CHAT, "new", SILENT, true);
}

static void reset_apps(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  kept_apps();
}

static void reset_seen(void)
{
  int i;
  int chat = -1;

  for (i = 0; i < g_appsl.apps_count; i++)
    {
      if (strcmp(g_appsl.apps[i].app, CHAT) == 0)
        {
          chat = i;
        }
    }

  assert_true(chat >= 0);
  assert_string_equal(g_appsl.apps[chat].channels[0].id, "new");
  assert_int_equal(g_appsl.apps[chat].channels[0].level, NORMAL);
  assert_false(g_appsl.apps[chat].channels[0].owners);
}

static void test_notif_level_reset(void **state)
{
  static const struct step_s first[] =
  {
    { 300, reset_set },
    { 500, reset_reset },
    { 700, reset_apps },
    { 900, reset_seen },
    { 1000, NULL },
  };

  static const struct step_s again[] =
  {
    { 400, kept_apps },
    { 600, reset_seen },
    { 700, NULL },
  };

  run(first, 5, true);
  run(again, 3, false);
  clean();
}

/* test_notif_quietly_urgent: allowed quietly, an Urgent channel's post is
 * Quiet, with no vibration; allowed, it vibrates with the Urgent pattern
 * (Ruling 6)
 */

static void urgent_quietly(void)
{
  answer_as_ui(CHAT, QUIETLY);
}

static void urgent_post(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  post_as("data", CHAT, "loud", "1", false);
}

static void urgent_quiet_seen(void)
{
  assert_int_equal(g_info.count, 1);
  assert_int_equal(g_info.newest_level, QUIET);
  assert_int_equal(g_effects + g_patterns, 0);
  answer_as_ui(CHAT, ALLOW);
}

static void urgent_post2(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  post_as("data", CHAT, "loud", "2", false);
}

static void urgent_seen(void)
{
  assert_int_equal(g_info.count, 2);
  assert_int_equal(g_info.newest_level, URGENT);
  assert_int_equal(g_patterns, 1);
  assert_int_equal(g_effects, 0);
}

static void test_notif_quietly_urgent(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, urgent_quietly },
    { 500, urgent_post },
    { 700, urgent_quiet_seen },
    { 900, urgent_post2 },
    { 1100, urgent_seen },
    { 1200, NULL },
  };

  run(steps, 6, true);
  clean();
}

/* test_notif_answer_whole: an answer changed for an app already answered
 * is taken or refused whole: after a restart, Settings keeps the new
 * answer of each one told OK and the old one of each one refused
 */

static FAR const char * const g_whole_apps[] =
{
  CHAT, OTHER, APP_C, APP_D
};

static int g_whole_status[4];

static void whole_done(FAR struct pnut_notifications_client_s *client,
                       int status, FAR const pnut_notifications_reply_t *out,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  g_whole_status[(int)(intptr_t)arg] = status;
}

static void whole_allow(void)
{
  manifest(APP_C, 1);
  manifest(APP_D, 1);
  answer_as_ui(CHAT, ALLOW);
  answer_as_ui(OTHER, ALLOW);
}

static void whole_allow2(void)
{
  answer_as_ui(APP_C, ALLOW);
  answer_as_ui(APP_D, ALLOW);
}

static void whole_level(void)
{
  set_level_as_ui(CHAT, "new", QUIET, false);
}

/* At once: a reset (one write), then Don't allow for the four, so that
 * Settings' places for writes run out inside an answer
 */

static void whole_burst(void)
{
  pnut_notifications_answer_request_t req;
  int i;

  set_level_as_ui(CHAT, "new", SILENT, true);
  for (i = 0; i < 4; i++)
    {
      memset(&req, 0, sizeof(req));
      strcpy(req.app, g_whole_apps[i]);
      req.answer = DENY;
      g_whole_status[i] = -1;
      assert_int_equal(pnut_notifications_answer(&g_client, &req, 0,
                                                 whole_done,
                                                 (FAR void *)(intptr_t)i),
                       0);
    }
}

static void whole_kept(void)
{
  int i;
  int j;

  for (i = 0; i < 4; i++)
    {
      assert_true(g_whole_status[i] == PNUT_STATUS_OK ||
                  g_whole_status[i] == PNUT_STATUS_UNAVAILABLE);
      for (j = 0; j < NOTIFICATIONS_APP_SLOTS &&
           strcmp(g_notifs.apps[j].app, g_whole_apps[i]) != 0; j++)
        {
        }

      assert_true(j < NOTIFICATIONS_APP_SLOTS);
      assert_int_equal(g_notifs.apps[j].answer,
                       g_whole_status[i] == PNUT_STATUS_OK ? DENY : ALLOW);
    }
}

static void test_notif_answer_whole(void **state)
{
  static const struct step_s first[] =
  {
    { 300, whole_allow },
    { 400, whole_allow2 },
    { 500, whole_level },
    { 700, whole_burst },
    { 1000, NULL },
  };

  static const struct step_s again[] =
  {
    { 600, whole_kept },
    { 700, NULL },
  };

  run(first, 5, true);
  run(again, 2, false);
  clean();
}

/* test_notif_settings_refused: Settings' places for writes (8) taken but
 * one, an answer or a level is taken or refused whole, as told: a new
 * app's answer whose app id is refused names no slot after a restart (the
 * answer written first, findings 2/26); a Don't allow refused removes
 * nothing (D7: only once Settings has taken it); a level changed is one
 * write, taken; a reset refused is told so and keeps the owner's level,
 * at once and after a restart; a level changed and refused keeps the one
 * before it
 */

static int g_burst[4];

static void burst_done(FAR struct pnut_notifications_client_s *client,
                       int status, FAR const pnut_notifications_reply_t *out,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  g_burst[(int)(intptr_t)arg] = status;
}

/* Settings' places taken by writes of Do not disturb as it is, but free */

static void settings_busy(int free)
{
  int i;

  for (i = 0; i < 8 - free; i++)
    {
      assert_int_equal(pnut_notifications_settings_set_dnd(
                       &g_notifs.settings, false, NULL, NULL), 0);
    }
}

static void burst_answer(int i, FAR const char *app, int answer)
{
  pnut_notifications_answer_request_t req;

  memset(&req, 0, sizeof(req));
  strcpy(req.app, app);
  req.answer  = answer;
  g_burst[i]  = -1;
  g_program   = "ui";
  assert_int_equal(pnut_notifications_answer(&g_client, &req, 0,
                                             burst_done,
                                             (FAR void *)(intptr_t)i), 0);
}

static void burst_level(int i, FAR const char *channel, int level,
                        bool reset)
{
  pnut_notifications_level_request_t req;

  memset(&req, 0, sizeof(req));
  strcpy(req.app, CHAT);
  strcpy(req.channel, channel);
  req.level  = level;
  req.reset  = reset;
  g_burst[i] = -1;
  g_program  = "ui";
  assert_int_equal(pnut_notifications_set_level(&g_client, &req, 0,
                                                burst_done,
                                                (FAR void *)(intptr_t)i),
                   0);
}

static int chan_level(FAR const char *key)
{
  int i;

  for (i = 0; i < NOTIFICATIONS_CHAN_SLOTS; i++)
    {
      if (strcmp(g_notifs.chans[i].key, key) == 0)
        {
          return g_notifs.chans[i].level;
        }
    }

  return -1;
}

static void refused_levels(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  manifest(APP_C, 1);
  set_level_as_ui(CHAT, "new", QUIET, false);
  set_level_as_ui(CHAT, "loud", QUIET, false);
}

static void refused_post(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  post_as("data", CHAT, "new", "1", false);
}

static void refused_answers(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_info.count, 1);
  settings_busy(1);
  burst_answer(0, APP_C, ALLOW);
  burst_answer(1, CHAT, DENY);
}

static void refused_answered(void)
{
  assert_int_equal(g_burst[0], PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(g_burst[1], PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(g_info.count, 1);
  assert_true(app_slot(APP_C) < 0);
  assert_int_equal(g_notifs.apps[app_slot(CHAT)].answer, ALLOW);
  settings_busy(1);
  burst_level(0, "new", URGENT, false);
  burst_level(1, "loud", SILENT, true);
}

/* The reset refused: the owner's level still taken, not the channel's */

static void refused_leveled(void)
{
  assert_int_equal(g_burst[0], PNUT_STATUS_OK);
  assert_int_equal(g_burst[1], PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(chan_level(CHAT "/new"), URGENT);
  assert_int_equal(chan_level(CHAT "/loud"), QUIET);
}

/* A level changed, refused: the one before it still taken */

static void refused_change(void)
{
  settings_busy(0);
  burst_level(2, "loud", URGENT, false);
}

static void refused_changed(void)
{
  assert_int_equal(g_burst[2], PNUT_STATUS_UNAVAILABLE);
  assert_int_equal(chan_level(CHAT "/loud"), QUIET);
}

/* After a restart: Settings holds what was told OK, and only that */

static void refused_kept(void)
{
  assert_true(app_slot(APP_C) < 0);
  assert_int_equal(g_notifs.apps[app_slot(CHAT)].answer, ALLOW);
  assert_int_equal(chan_level(CHAT "/new"), URGENT);
  assert_int_equal(chan_level(CHAT "/loud"), QUIET);
  assert_int_equal(g_info.count, 1);
}

static void test_notif_settings_refused(void **state)
{
  static const struct step_s first[] =
  {
    { 300, listed_allow },
    { 500, refused_levels },
    { 700, refused_post },
    { 900, refused_answers },
    { 1100, refused_answered },
    { 1300, refused_leveled },
    { 1500, refused_change },
    { 1700, refused_changed },
    { 1900, NULL },
  };

  static const struct step_s again[] =
  {
    { 600, refused_kept },
    { 700, NULL },
  };

  run(first, 9, true);
  run(again, 2, false);
  clean();
}

/* test_notif_64_apps: 64 apps' answers kept, the 65th refused FULL; sent
 * in bursts, an answer refused for a moment (Settings busy) is sent
 * again, and every one told OK is in Settings after a restart
 * (test_notif_63_channels: the same for 63 channels' levels, the 64th
 * and 65th refused)
 */

#define SLOTS_APPS 65

enum
{
  SLOT_TO_SEND = 0,
  SLOT_SENT,
  SLOT_OK,
  SLOT_FULL
};

static uint8_t g_slots[SLOTS_APPS];
static bool g_slots_levels;       /* SetLevel, not Answer */
static int g_slots_busy;          /* Refused for a moment, sent again */

static int slots_count(int state)
{
  int count = 0;
  int i;

  for (i = 0; i < SLOTS_APPS; i++)
    {
      count += g_slots[i] == state;
    }

  return count;
}

static void slots_done(FAR struct pnut_notifications_client_s *client,
                       int status, FAR const pnut_notifications_reply_t *out,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  int i = (int)(intptr_t)arg;

  if (status == PNUT_STATUS_OK)
    {
      g_slots[i] = SLOT_OK;
    }
  else if (err != NULL &&
           err->code == PNUT_NOTIFICATIONS_ERROR_CODE_FULL)
    {
      g_slots[i] = SLOT_FULL;
    }
  else
    {
      g_slots[i] = SLOT_TO_SEND;
      g_slots_busy++;
    }
}

static void slots_tick(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_notifications_answer_request_t answer;
  pnut_notifications_level_request_t level;
  int ret;
  int i;

  g_program = "ui";
  for (i = 0; i < SLOTS_APPS; i++)
    {
      if (g_slots[i] != SLOT_TO_SEND)
        {
          continue;
        }

      if (g_slots_levels)
        {
          memset(&level, 0, sizeof(level));
          snprintf(level.app, sizeof(level.app), "org.example.a%02d", i);
          strcpy(level.channel, "new");
          level.level = QUIET;
          ret = pnut_notifications_set_level(&g_client, &level, 0,
                                             slots_done,
                                             (FAR void *)(intptr_t)i);
        }
      else
        {
          memset(&answer, 0, sizeof(answer));
          snprintf(answer.app, sizeof(answer.app), "org.example.a%02d", i);
          answer.answer = ALLOW;
          ret = pnut_notifications_answer(&g_client, &answer, 0,
                                          slots_done,
                                          (FAR void *)(intptr_t)i);
        }

      if (ret < 0)
        {
          return;                 /* No room: the next tick */
        }

      g_slots[i] = SLOT_SENT;
    }
}

static void slots_send(bool levels)
{
  char app[32];
  int i;

  for (i = 0; i < SLOTS_APPS; i++)
    {
      snprintf(app, sizeof(app), "org.example.a%02d", i);
      manifest(app, 1);
    }

  memset(g_slots, 0, sizeof(g_slots));
  g_slots_levels = levels;
  g_slots_busy   = 0;
  assert_int_equal(pnut_timer_start(g_loop, 5, 5, slots_tick, NULL, NULL),
                   0);
}

static void slots_answer(void)
{
  slots_send(false);
}

static void slots_level(void)
{
  slots_send(true);
}

static void slots_seen(void)
{
  int slots = g_slots_levels ? NOTIFICATIONS_CHAN_SLOTS :
                               NOTIFICATIONS_APP_SLOTS;

  assert_int_equal(slots_count(SLOT_OK), slots);
  assert_int_equal(slots_count(SLOT_FULL), SLOTS_APPS - slots);
  assert_true(g_slots_busy > 0);  /* Some were refused, and sent again */
}

/* After a restart, the slots as Settings has them: each app told OK in
 * one, with its answer or its channel's level
 */

static void slots_kept(void)
{
  char key[sizeof(g_notifs.chans[0].key)];
  int i;
  int j;

  for (i = 0; i < SLOTS_APPS; i++)
    {
      if (g_slots[i] != SLOT_OK)
        {
          continue;
        }

      if (g_slots_levels)
        {
          snprintf(key, sizeof(key), "org.example.a%02d/new", i);
          for (j = 0; j < NOTIFICATIONS_CHAN_SLOTS &&
               strcmp(g_notifs.chans[j].key, key) != 0; j++)
            {
            }

          assert_true(j < NOTIFICATIONS_CHAN_SLOTS);
          assert_int_equal(g_notifs.chans[j].level, QUIET);
        }
      else
        {
          snprintf(key, sizeof(key), "org.example.a%02d", i);
          for (j = 0; j < NOTIFICATIONS_APP_SLOTS &&
               strcmp(g_notifs.apps[j].app, key) != 0; j++)
            {
            }

          assert_true(j < NOTIFICATIONS_APP_SLOTS);
          assert_int_equal(g_notifs.apps[j].answer, ALLOW);
        }
    }
}

static void test_notif_64_apps(void **state)
{
  static const struct step_s first[] =
  {
    { 300, slots_answer },
    { 2500, slots_seen },
    { 2600, NULL },
  };

  static const struct step_s again[] =
  {
    { 600, slots_kept },
    { 700, NULL },
  };

  run(first, 3, true);
  run(again, 2, false);
  clean();
}

static void test_notif_63_channels(void **state)
{
  static const struct step_s first[] =
  {
    { 300, slots_level },
    { 2500, slots_seen },
    { 2600, NULL },
  };

  static const struct step_s again[] =
  {
    { 600, slots_kept },
    { 700, NULL },
  };

  run(first, 3, true);
  run(again, 2, false);
  clean();
}

/* test_notif_cancel_group: a service takes one group back */

static void cancel_posts(void)
{
  post_as("data", CHAT, "new", "1", true);
  post_as("data", CHAT, "new", "2", true);
}

static void cancel_one(void)
{
  pnut_notifications_cancel_request_t req;

  assert_int_equal(g_info.count, 2);
  memset(&req, 0, sizeof(req));
  strcpy(req.app, CHAT);
  strcpy(req.group, "1");
  g_program = "data";
  assert_int_equal(pnut_notifications_cancel(&g_client, &req, 0,
                                             reply_done, NULL), 0);
}

static void cancel_seen(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  assert_int_equal(g_info.count, 1);
}

static void test_notif_cancel_group(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, listed_allow },
    { 500, cancel_posts },
    { 700, cancel_one },
    { 900, cancel_seen },
    { 1000, NULL },
  };

  run(steps, 5, true);
  clean();
}

/* test_notif_deny_at_start: Don't allow written to Settings while
 * Notifications is stopped, found at its first settings read: what the
 * app posted goes, ongoing ones too, as for an Answer (D7, R29); the
 * history's lines stay, another app's notifications stay
 */

static int g_start_slot;

static void start_allow(void)
{
  answer_as_ui(CHAT, ALLOW);
  answer_as_ui(OTHER, ALLOW);
}

static void start_post_one(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  post_as("data", CHAT, "new", "3", false);
}

static void start_dismiss(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  dismiss_as_ui(g_id);
}

static void start_post(void)
{
  assert_int_equal(g_status, PNUT_STATUS_OK);
  post_as("data", CHAT, "new", "1", false);
  post_ongoing(CHAT, "2");
  post_as("data", OTHER, "new", "x", false);
}

static void start_posted(void)
{
  assert_int_equal(g_info.count, 3);
  assert_int_equal(g_notifs.store.nhistory, 1);
  g_start_slot = app_slot(CHAT);
  assert_true(g_start_slot >= 0);
}

/* Written by the test's module while Notifications is stopped */

static void start_deny(void)
{
  setting_text_in(&g_stopped.cache,
                  PNUT_NOTIFICATIONS_SETTINGS_ANSWER_0 + g_start_slot,
                  "deny");
}

static void start_denied(void)
{
  FAR const char *text = (FAR const char *)&g_stopped.values +
    g_pnut_notifications_settings_desc.decls[
      PNUT_NOTIFICATIONS_SETTINGS_ANSWER_0 + g_start_slot].offset;

  assert_string_equal(text, "deny");
}

/* The posts' files, still on flash before Notifications starts again */

static int start_files(void)
{
  char path[200];
  FAR struct dirent *e;
  FAR DIR *d;
  int count = 0;

  snprintf(path, sizeof(path), "%s/now", g_store);
  d = opendir(path);
  assert_non_null(d);
  while ((e = readdir(d)) != NULL)
    {
      count += e->d_name[0] != '.';
    }

  closedir(d);
  return count;
}

static void start_removed(void)
{
  assert_int_equal(g_info.count, 1);
  assert_int_equal(g_notifs.store.nnow, 1);
  assert_string_equal(g_notifs.store.now[0].app, OTHER);
  assert_int_equal(g_notifs.store.nhistory, 1);
  assert_int_equal(g_notifs.apps[g_start_slot].answer, DENY);
}

static void test_notif_deny_at_start(void **state)
{
  static const struct step_s first[] =
  {
    { 300, start_allow },
    { 500, start_post_one },
    { 600, start_dismiss },
    { 700, start_post },
    { 900, start_posted },
    { 1000, NULL },
  };

  static const struct step_s stopped[] =
  {
    { 500, start_denied },
    { 600, NULL },
  };

  static const struct step_s again[] =
  {
    { 400, start_removed },
    { 500, NULL },
  };

  run(first, 6, true);
  g_notifs_stopped = true;
  g_stopped_write  = start_deny;
  run(stopped, 2, false);
  assert_int_equal(start_files(), 3);
  run(again, 2, false);
  clean();
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_notif_post_listed),
    cmocka_unit_test(test_notif_app_for_other_denied),
    cmocka_unit_test(test_notif_caller_unknown),
    cmocka_unit_test(test_notif_manifest_level),
    cmocka_unit_test(test_notif_ask_holds),
    cmocka_unit_test(test_notif_question_held),
    cmocka_unit_test(test_notif_deny_never_asks_again),
    cmocka_unit_test(test_notif_shell_allows_nothing),
    cmocka_unit_test(test_notif_deny_removes),
    cmocka_unit_test(test_notif_deny_in_settings),
    cmocka_unit_test(test_notif_deny_at_start),
    cmocka_unit_test(test_notif_arrived),
    cmocka_unit_test(test_notif_quiet_no_alert),
    cmocka_unit_test(test_notif_held_replaced),
    cmocka_unit_test(test_notif_held_quiet),
    cmocka_unit_test(test_notif_quiet_place),
    cmocka_unit_test(test_notif_post_cut),
    cmocka_unit_test(test_notif_typing_no_alert),
    cmocka_unit_test(test_notif_dnd_silent),
    cmocka_unit_test(test_notif_answer_kept_in_settings),
    cmocka_unit_test(test_notif_flood_one_vibration),
    cmocka_unit_test(test_notif_no_room),
    cmocka_unit_test_teardown(test_notif_no_room_logged, log_teardown),
    cmocka_unit_test_teardown(test_notif_unwritten, log_teardown),
    cmocka_unit_test_teardown(test_notif_unwritten_again, log_teardown),
    cmocka_unit_test(test_notif_64_apps),
    cmocka_unit_test(test_notif_63_channels),
    cmocka_unit_test(test_notif_noted),
    cmocka_unit_test(test_notif_clear_spares_ongoing),
    cmocka_unit_test(test_notif_level_reset),
    cmocka_unit_test(test_notif_quietly_urgent),
    cmocka_unit_test(test_notif_answer_whole),
    cmocka_unit_test(test_notif_settings_refused),
    cmocka_unit_test(test_notif_cancel_group),
    cmocka_unit_test(test_notif_apps_far_cursor),
    cmocka_unit_test(test_notif_opened),
    cmocka_unit_test(test_notif_clear_history),
    cmocka_unit_test(test_notif_history_cursor_gone),
  };

  return cmocka_run_group_tests_name("notifications", tests, NULL, NULL);
}
