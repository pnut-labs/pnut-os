/****************************************************************************
 * pnut-os/tests/unit/test_ui_notif_set.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Notifications' settings (Set-Notif, Set-Notif-App, Set-Notif-Channel)
 * and Focus modes (Set-Focus): the apps a page at a time with their
 * channels and answers; an app's permission changed; a channel's
 * importance; Do not disturb switched, the setting notifications.dnd.  A
 * fake Notifications answers Apps, Answer and SetLevel; Settings is the
 * real one.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <fcntl.h>
#include <libintl.h>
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

#include <pnut/language.h>
#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/timer.h>
#include <pnut/topic.h>

#include "pnut/manifest.pb.h"
#include "pnut/notifications.pnut.h"
#include "pnut/notifications.settings.h"
#include "pnut/notifications.topics.h"
#include "pnut/time.topics.h"

#include "blocks.h"
#include "icons.h"
#include "input.h"
#include "keymap.h"
#include "settings.h"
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

#ifndef SCREENS_DIR
#  define SCREENS_DIR  "screens"
#endif

#define CHAT      "org.example.chat"
#define MESH      "org.example.mesh"
#define NOTES     "org.example.notes"
#define CAL       "org.example.cal"
#define POD       "org.example.pod"

#define ALLOW     PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_ALLOW
#define QUIETLY   PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_QUIETLY
#define DENY      PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_DENY
#define ASK       PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_ASK

#define QUIET     PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_QUIET
#define NORMAL    PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_NORMAL
#define URGENT    PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_URGENT

#define NAPPS     5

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
};

static uint8_t g_frame[STRIDE * HEIGHT];
static struct ui_s g_ui;
static struct input_s g_input;
static struct settings_s g_settings;
static struct pnut_module_s g_owners;
static struct pnut_notifications_settings_s g_cache;
static struct pnut_module_s g_fake;
static struct pnut_notifications_server_s g_server;
static FAR struct pnut_publisher_s *g_time;
static FAR struct pnut_publisher_s *g_info;
static FAR struct pnut_loop_s *g_loop;
static char g_apps[64];
static char g_perms[64];                  /* The permissions' file */
static bool g_perms_fail;                 /* ... which cannot be written */
static FAR const char *g_perms_text;      /* ... what it says, or NULL */
static FAR const char *g_lang;            /* The run's language, or NULL */

/* Notifications' topic: its version, the apps waiting for an answer */

static uint32_t g_version;
static uint32_t g_asking;

/* Apps' answers held this long (0: at once), the one held */

static uint32_t g_hold;
static struct pnut_request_s g_held_req;
static uint32_t g_held_after;

/* Answer and SetLevel refused, as when Settings does not take them */

static bool g_refuse;

/* What Apps answers, and what the owner changed */

static pnut_notification_app_t g_list[NAPPS];
static uint32_t g_napps;
static int g_pages;
static char g_answered[65];
static int g_answer;
static char g_level_app[65];
static char g_level_channel[33];
static int g_level;
static bool g_reset;

static char g_rows[1024];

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

static FAR pnut_notification_app_t *find(FAR const char *app)
{
  int i;

  for (i = 0; i < (int)g_napps; i++)
    {
      if (strcmp(g_list[i].app, app) == 0)
        {
          return &g_list[i];
        }
    }

  return NULL;
}

static void apps_page(FAR const struct pnut_request_s *req, uint32_t after)
{
  pnut_notifications_apps_t out;
  uint32_t i;

  memset(&out, 0, sizeof(out));
  for (i = after; i < g_napps && out.apps_count < 4; i++)
    {
      out.apps[out.apps_count++] = g_list[i];
    }

  out.next = i < g_napps ? i : 0;
  pnut_notifications_apps_reply(&g_server, req, PNUT_STATUS_OK, &out);
}

static void apps_held(FAR struct pnut_loop_s *loop,
                      FAR struct pnut_timer_s *timer, FAR void *arg)
{
  apps_page(&g_held_req, g_held_after);
}

static int g_apps_fail;                 /* Apps refused, from now on */

static void fake_apps(FAR struct pnut_notifications_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_notifications_page_request_t *in,
                      FAR void *arg)
{
  g_pages++;
  if (g_apps_fail > 0)
    {
      g_apps_fail--;
      pnut_notifications_fail(server, req, PNUT_STATUS_UNAVAILABLE,
                              PNUT_NOTIFICATIONS_ERROR_CODE_NONE, NULL);
      return;
    }

  if (g_hold > 0)
    {
      g_held_req   = *req;
      g_held_after = in->after;
      assert_int_equal(pnut_timer_start(g_loop, g_hold, 0, apps_held, NULL,
                                        NULL), 0);
      g_hold = 0;
      return;
    }

  apps_page(req, in->after);
}

/* The topic moved: a post, or the apps asking */

static void publish_info(void)
{
  pnut_notifications_info_t info;

  memset(&info, 0, sizeof(info));
  info.version = ++g_version;
  info.asking  = g_asking;
  assert_int_equal(pnut_notifications_info_publish(g_info, &info), 0);
}

static void fake_answer(FAR struct pnut_notifications_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_notifications_answer_request_t *in,
                        FAR void *arg)
{
  pnut_notifications_reply_t out;

  strcpy(g_answered, in->app);
  g_answer = in->answer;
  if (g_refuse)
    {
      pnut_notifications_fail(server, req, PNUT_STATUS_UNAVAILABLE,
                              PNUT_NOTIFICATIONS_ERROR_CODE_NONE, NULL);
      return;
    }

  find(in->app)->answer = in->answer;
  memset(&out, 0, sizeof(out));
  pnut_notifications_answer_reply(server, req, PNUT_STATUS_OK, &out);
}

static void fake_level(FAR struct pnut_notifications_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_notifications_level_request_t *in,
                       FAR void *arg)
{
  FAR pnut_notification_app_t *a = find(in->app);
  pnut_notifications_reply_t out;
  pb_size_t i;

  strcpy(g_level_app, in->app);
  strcpy(g_level_channel, in->channel);
  g_level = in->level;
  g_reset = in->reset;
  if (g_refuse)
    {
      pnut_notifications_fail(server, req, PNUT_STATUS_UNAVAILABLE,
                              PNUT_NOTIFICATIONS_ERROR_CODE_NONE, NULL);
      return;
    }

  for (i = 0; i < a->channels_count; i++)
    {
      if (strcmp(a->channels[i].id, in->channel) == 0)
        {
          a->channels[i].level  = in->reset ? NORMAL : in->level;
          a->channels[i].owners = !in->reset;
        }
    }

  memset(&out, 0, sizeof(out));
  pnut_notifications_set_level_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_notifications_handlers_s g_handlers =
{
  .apps      = fake_apps,
  .answer    = fake_answer,
  .set_level = fake_level,
};

static int fake_start(FAR struct pnut_module_s *module,
                      FAR struct pnut_loop_s *loop)
{
  pnut_module_ready(module);
  return pnut_notifications_serve(loop, "notifications", 4, &g_handlers,
                                  NULL, &g_server);
}

static bool g_closed;                   /* Notifications gone */

static void fake_stop(FAR struct pnut_module_s *module,
                      FAR struct pnut_loop_s *loop)
{
  if (!g_closed)
    {
      pnut_notifications_close(&g_server);
    }
}

/* Notifications' settings registered, as its program would */

static void owner_changed(FAR struct pnut_settings_cache_s *cache,
                          int index, FAR void *arg)
{
}

static int owners_start(FAR struct pnut_module_s *module,
                        FAR struct pnut_loop_s *loop)
{
  pnut_module_ready(module);
  assert_int_equal(pnut_notifications_settings_open(module, owner_changed,
                                                    NULL, &g_cache), 0);
  return 0;
}

static void owners_stop(FAR struct pnut_module_s *module,
                        FAR struct pnut_loop_s *loop)
{
  pnut_notifications_settings_close(&g_cache);
}

/* An app's manifest: its name, and its channels as id:name:description */

static void manifest(FAR const char *app, FAR const char *name,
                     int nchannels, FAR const char * const *channels)
{
  static pnut_app_manifest_t m;
  static uint8_t buf[PNUT_APP_MANIFEST_SIZE];
  pb_ostream_t stream = pb_ostream_from_buffer(buf, sizeof(buf));
  char path[128];
  FILE *f;
  int i;

  memset(&m, 0, sizeof(m));
  strcpy(m.icon, "messages");
  strcpy(m.name, name);

  /* Podcasts asks for the internet and approximate location too */

  if (strcmp(app, POD) == 0)
    {
      m.has_internet = true;
      m.internet.reasons_count = 2;
      strcpy(m.internet.reasons[0], "finding new episodes");
      strcpy(m.internet.reasons[1], "playing what you pick");
      m.internet.hosts_count = 2;
      strcpy(m.internet.hosts[0], "feeds.example.com");
      strcpy(m.internet.hosts[1], "cdn.example.org");
      m.has_location = true;
      m.location.approximate_count = 1;
      strcpy(m.location.approximate[0], "finding live shows near you");
    }

  m.channels_count = nchannels;
  for (i = 0; i < nchannels; i++)
    {
      sscanf(channels[i], "%32[^:]:%48[^:]:%64[^\n]", m.channels[i].id,
             m.channels[i].name, m.channels[i].description);
    }

  assert_true(pb_encode(&stream, PNUT_APP_MANIFEST_FIELDS, &m));
  snprintf(path, sizeof(path), "%s/%s.manifest", g_apps, app);
  f = fopen(path, "wb");
  assert_non_null(f);
  fwrite(buf, 1, stream.bytes_written, f);
  fclose(f);
}

static void app(int i, FAR const char *id, int answer, int nchannels,
                FAR const char * const *channels)
{
  FAR pnut_notification_app_t *a = &g_list[i];
  int j;

  memset(a, 0, sizeof(*a));
  strcpy(a->app, id);
  a->answer = answer;
  a->channels_count = nchannels;
  for (j = 0; j < nchannels; j++)
    {
      sscanf(channels[j], "%32[^:]", a->channels[j].id);
      a->channels[j].level = NORMAL;
    }
}

static void apps(void)
{
  static const char * const chat[3] =
  {
    "new:New:All conversations",
    "failed:Failed:Messages not sent",
    "full:Full:Storage full",
  };

  static const char * const mesh[1] =
  {
    "msg:Channel:Messages on a channel",
  };

  static const char * const notes[1] =
  {
    "sync:Sync:Sync conflicts",
  };

  static const char * const cal[2] =
  {
    "event:Events:Coming events",
    "invite:Invitations:Invitations",
  };

  static const char * const pod[1] =
  {
    "ep:Episodes:New episodes",
  };

  manifest(CHAT, "Messages", 3, chat);
  manifest(MESH, "MeshCore", 1, mesh);
  manifest(NOTES, "Notes", 1, notes);
  manifest(CAL, "Calendar", 2, cal);
  manifest(POD, "Podcasts", 1, pod);
  app(0, CHAT, ALLOW, 3, chat);
  app(1, MESH, QUIETLY, 1, mesh);
  app(2, NOTES, DENY, 1, notes);
  app(3, CAL, ASK, 2, cal);
  app(4, POD, ALLOW, 1, pod);
  g_list[1].channels[0].level = URGENT;
  g_napps = NAPPS;
}

/* An app removed: its manifest, and it in Apps' answer */

static void app_removed(FAR const char *id)
{
  FAR pnut_notification_app_t *a = find(id);
  char path[128];

  snprintf(path, sizeof(path), "%s/%s.manifest", g_apps, id);
  assert_int_equal(unlink(path), 0);
  g_napps--;
  memmove(a, a + 1, (g_list + g_napps - a) * sizeof(*a));
}

static void publish_time(void)
{
  pnut_time_change_t time;

  memset(&time, 0, sizeof(time));
  strcpy(time.zone, "Europe/Warsaw");
  strcpy(time.rule, RULE);
  assert_int_equal(pnut_time_change_publish(g_time, &time), 0);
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

static void down(void)
{
  key('s', false);
}

static void enter(void)
{
  key(KEYMAP_ENTER, true);
}

static FAR const char *top(void)
{
  return ui_top(&g_ui)->cls->name;
}

/* A list's row as text: its labels shown, joined by "|" */

static void labels(FAR lv_obj_t *obj, FAR char *buf, size_t size)
{
  FAR const char *text;
  uint32_t i;

  if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN))
    {
      return;
    }

  if (lv_obj_check_type(obj, &lv_label_class))
    {
      text = lv_label_get_text(obj);
      if (text[0] != '\0')
        {
          if (buf[0] != '\0' && buf[strlen(buf) - 1] != '\n')
            {
              strlcat(buf, "|", size);
            }

          strlcat(buf, text, size);
        }

      return;
    }

  for (i = 0; i < lv_obj_get_child_count(obj); i++)
    {
      labels(lv_obj_get_child(obj, i), buf, size);
    }
}

/* The top screen's list (its second child: the header, then the list),
 * a row a line
 */

static void look(void)
{
  FAR lv_obj_t *list = lv_obj_get_child(ui_top(&g_ui)->root, 1);
  uint32_t i;

  g_rows[0] = '\0';
  for (i = 0; i < lv_obj_get_child_count(list); i++)
    {
      labels(lv_obj_get_child(list, i), g_rows, sizeof(g_rows));
      strlcat(g_rows, "\n", sizeof(g_rows));
    }
}

/* The slot holding the pack of lang, chosen; none for NULL */

static void slot(FAR const char *lang)
{
  char path[256];
  char pack[256];

  g_lang = lang;
  mkdir(CONFIG_LIBC_LOCALE_PATH, 0755);
  unlink(CONFIG_LIBC_LOCALE_PATH "/pl");  /* Links, made here */
  unlink(CONFIG_LIBC_LOCALE_PATH "/fr");
  assert_int_equal(pnut_language_choose(CONFIG_LIBC_LOCALE_PATH, NULL), 0);
  if (lang != NULL)
    {
      snprintf(path, sizeof(path), "%s/%s", CONFIG_LIBC_LOCALE_PATH, lang);
      snprintf(pack, sizeof(pack), "%s/%s", PACKS_DIR, lang);
      assert_int_equal(symlink(pack, path), 0);
      assert_int_equal(pnut_language_choose(CONFIG_LIBC_LOCALE_PATH, lang),
                       0);
    }
}

/* The frame as a picture, named for the language too */

static void save(FAR const char *name)
{
  char path[128];
  FILE *f;
  size_t i;

  display_draw_now(&g_ui.display);
  mkdir(SCREENS_DIR, 0755);
  snprintf(path, sizeof(path), "%s/%s%s%s.pbm", SCREENS_DIR,
           g_lang != NULL ? g_lang : "", g_lang != NULL ? "-" : "", name);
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
  struct settings_config_s sconfig;
  struct display_config_s screen;
  struct input_config_s iconfig;
  struct ui_config_s uconfig;
  FAR struct pnut_loop_s *loop;
  char dir[] = "/tmp/pnut-uinset-XXXXXX";
  char cmd[64];
  int fd;
  int i;

  assert_non_null(mkdtemp(dir));
  snprintf(g_apps, sizeof(g_apps), "%s/apps", dir);
  snprintf(g_perms, sizeof(g_perms), "%s/ui/permissions", dir);
  assert_int_equal(mkdir(g_apps, 0700), 0);
  apps();
  if (g_perms_fail)
    {
      /* A file where the permissions' folder would be */

      snprintf(cmd, sizeof(cmd), "%s/ui", dir);
      fd = open(cmd, O_CREAT | O_WRONLY, 0600);
      assert_true(fd >= 0);
      close(fd);
    }

  if (g_perms_text != NULL)
    {
      snprintf(cmd, sizeof(cmd), "%s/ui", dir);
      assert_int_equal(mkdir(cmd, 0700), 0);
      fd = open(g_perms, O_CREAT | O_WRONLY, 0600);
      assert_true(fd >= 0);
      assert_int_equal(write(fd, g_perms_text, strlen(g_perms_text)),
                       strlen(g_perms_text));
      close(fd);
    }

  textdomain(UI_DOMAIN);
  pnut_loop_defaults(&lconfig);
  lconfig.rundir = dir;
  lconfig.timers = 48;
  assert_int_equal(pnut_loop_create(&lconfig, &loop), 0);
  assert_int_equal(pnut_time_change_advertise(loop, &g_time), 0);
  assert_int_equal(pnut_notifications_info_advertise(loop, &g_info), 0);
  g_loop    = loop;
  g_version = 0;
  g_asking  = 1;                          /* The calendar asks */
  g_hold    = 0;
  publish_info();

  memset(&sconfig, 0, sizeof(sconfig));
  sconfig.dir    = dir;
  sconfig.limits = g_limits;
  sconfig.delay  = 20;
  settings_init(&g_settings, &sconfig);
  assert_int_equal(pnut_module_add(loop, &g_settings.module), 0);

  memset(&g_owners, 0, sizeof(g_owners));
  g_owners.name  = "notifications";
  g_owners.start = owners_start;
  g_owners.stop  = owners_stop;
  assert_int_equal(pnut_module_add(loop, &g_owners), 0);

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
  uconfig.perms         = g_perms;
  uconfig.notifications = "notifications";
  ui_init(&g_ui, &uconfig);
  assert_int_equal(pnut_module_add(loop, &g_ui.module), 0);
  assert_int_equal(pnut_module_add(loop, &g_input.module), 0);

  g_pages = 0;
  g_apps_fail = 0;
  g_refuse = false;
  g_closed = false;
  g_answer = -1;
  g_answered[0] = '\0';
  g_level = -1;
  g_reset = false;
  g_level_app[0] = '\0';
  g_level_channel[0] = '\0';
  g_rows[0] = '\0';
  for (i = 0; i < nsteps; i++)
    {
      assert_int_equal(pnut_timer_start(loop, steps[i].at, 0, step_timer,
                                        (FAR void *)&steps[i], NULL), 0);
    }

  assert_int_equal(pnut_loop_run(loop), 0);
  pnut_topic_unadvertise(g_time);
  pnut_topic_unadvertise(g_info);
  pnut_loop_destroy(loop);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
  assert_int_equal(system(cmd), 0);
}

/* Settings → Notifications: the apps, two pages of Apps, in the order of
 * their names, not of Notifications' answer, each its name, its channels'
 * names, its answer
 */

static void to_settings(void)
{
  publish_time();
  ui_push(&g_ui, &g_scr_settings, NULL);
}

static void to_notifications(void)
{
  down();                                 /* Cellular */
  down();                                 /* Language */
  down();                                 /* Notifications */
  enter();
}

/* The third in the list, Messages, opened */

static void to_chat(void)
{
  down();                                 /* MeshCore */
  down();                                 /* Messages */
  enter();
}

static void apps_shown(void)
{
  assert_string_equal(top(), "notif-apps");
  look();
  save("notif-apps");
}

static void test_set_apps_listed(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, to_settings },
    { 200, to_notifications },
    { 400, apps_shown },
    { 500, NULL },
  };

  run(steps, 4);
  assert_int_equal(g_pages, 2);
  assert_string_equal(g_rows,
                      "Calendar|Events, Invitations|Not asked|"
                      UI_ICON_CHEVRON_RIGHT "\n"
                      "MeshCore|Channel|Quietly|" UI_ICON_CHEVRON_RIGHT "\n"
                      "Messages|New, Failed, Full|Allowed|"
                      UI_ICON_CHEVRON_RIGHT "\n"
                      "Notes|Sync|Off|" UI_ICON_CHEVRON_RIGHT "\n"
                      "Podcasts|Episodes|Allowed|" UI_ICON_CHEVRON_RIGHT
                      "\n");
}

/* An app: its permission, its channels; the permission changed */

static void app_shown(void)
{
  assert_string_equal(top(), "notif-app");
  look();
  assert_string_equal(g_rows,
                      "Permission|Allowed|" UI_ICON_CHEVRON_RIGHT "\n"
                      "CHANNELS\n"
                      "New|All conversations|Normal|"
                      UI_ICON_CHEVRON_RIGHT "\n"
                      "Failed|Messages not sent|Normal|"
                      UI_ICON_CHEVRON_RIGHT "\n"
                      "Full|Storage full|Normal|" UI_ICON_CHEVRON_RIGHT
                      "\n");
  save("notif-app");
  enter();                                /* Permission: the choice */
}

static void sheet_shows(FAR const char *text);

/* The sheet its first post brings; a key from the developer's shell does
 * not allow here either, loudly or quietly
 */

static void app_quietly(void)
{
  sheet_shows("PERMISSION|Messages wants to use notifications|"
              "You can change each kind later in\nSettings.|"
              "Allow|Y|Allow quietly|U|Don\xe2\x80\x99t allow|N");
  assert_int_equal(g_ui.options.focus, UI_OPTIONS_NONE);
  key_injected('y', false);
  key_injected('u', false);
  key_injected('s', false);
  key_injected(KEYMAP_ENTER, true);
  assert_true(ui_options_open(&g_ui));
  assert_int_equal(g_ui.options.focus, UI_OPTIONS_NONE);
  key('u', false);                        /* Allow quietly */
}

static void app_changed(void)
{
  assert_string_equal(g_answered, CHAT);
  assert_int_equal(g_answer, QUIETLY);
  look();
  assert_non_null(strstr(g_rows, "Permission|Allowed quietly|"));
}

static void test_set_answer_changed(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, to_settings },
    { 200, to_notifications },
    { 400, to_chat },
    { 600, app_shown },
    { 3000, app_quietly },
    { 3200, app_changed },
    { 3300, NULL },
  };

  run(steps, 7);
}

/* An app whose manifest names the internet and approximate location:
 * their rows under the notifications' permission, "Not asked"; each opens
 * the sheet the app's ask would, the internet's with the hosts and the
 * notice, for an answer not given yet and for one changed; kept and
 * written, the other untouched
 */

static void pod_open(void)
{
  down();                                 /* MeshCore */
  down();                                 /* Messages */
  down();                                 /* Notes */
  down();                                 /* Podcasts */
  enter();
}

static void pod_shown(void)
{
  assert_string_equal(top(), "notif-app");
  look();
  assert_string_equal(g_rows,
                      "Permission|Allowed|" UI_ICON_CHEVRON_RIGHT "\n"
                      "Internet|Not asked|" UI_ICON_CHEVRON_RIGHT "\n"
                      "Location|Not asked|" UI_ICON_CHEVRON_RIGHT "\n"
                      "CHANNELS\n"
                      "Episodes|New episodes|Normal|"
                      UI_ICON_CHEVRON_RIGHT "\n");
  save("notif-app-perms");
  down();                                 /* Internet */
  enter();
}

/* The sheet's title, its reason and what the system says */

static void sheet_shows(FAR const char *text)
{
  char buf[512];

  assert_true(ui_options_open(&g_ui));
  buf[0] = '\0';
  labels(g_ui.options.box, buf, sizeof(buf));
  assert_string_equal(buf, text);
}

static void pod_allow(void)
{
  sheet_shows("PERMISSION|Podcasts wants to use the internet for:|"
              "finding new episodes|playing what you pick|"
              "Only feeds.example.com,\n"
              "cdn.example.org.|"
              "Not encrypted: your network can see it.|"
              "Allow|Y|Don\xe2\x80\x99t allow|N");
  save("notif-app-perm-sheet");
  key('y', false);                        /* Allow */
}

static void pod_allowed(void)
{
  char buf[64];
  FILE *f;

  assert_false(ui_options_open(&g_ui));
  assert_int_equal(perm_answer(&g_ui.perm, POD, PERM_INTERNET),
                   PERM_ALLOWED);
  assert_int_equal(perm_answer(&g_ui.perm, POD, PERM_LOCATION), PERM_ASK);
  look();
  assert_non_null(strstr(g_rows, "Internet|Allowed|"));
  assert_non_null(strstr(g_rows, "Location|Not asked|"));
  f = fopen(g_perms, "r");
  assert_non_null(f);
  assert_non_null(fgets(buf, sizeof(buf), f));
  fclose(f);
  assert_string_equal(buf, POD " y- feeds.example.com,cdn.example.org\n");
  down();                                 /* Location */
  enter();
}

static void pod_deny(void)
{
  sheet_shows("PERMISSION|Podcasts wants to use your rough location for:|"
              "finding live shows near you|"
              "To a few km, with no height, only while\n"
              "it is on screen.|"
              "Allow|Y|Don\xe2\x80\x99t allow|N");
  key('n', false);                        /* Don't allow */
}

static void pod_denied(void)
{
  assert_int_equal(perm_answer(&g_ui.perm, POD, PERM_LOCATION),
                   PERM_DENIED);
  look();
  assert_non_null(strstr(g_rows, "Location|Not allowed|"));
  enter();                                /* Location again, focused */
}

static void pod_allow_location(void)
{
  assert_true(ui_options_open(&g_ui));
  key('y', false);
}

static void pod_location_back(void)
{
  assert_int_equal(perm_answer(&g_ui.perm, POD, PERM_LOCATION),
                   PERM_ALLOWED);
  assert_int_equal(perm_answer(&g_ui.perm, POD, PERM_INTERNET),
                   PERM_ALLOWED);
  assert_int_equal(perm_answer(&g_ui.perm, CHAT, PERM_INTERNET), PERM_ASK);
  enter();
}

/* Back on the sheet changes nothing */

static void pod_back(void)
{
  assert_true(ui_options_open(&g_ui));
  key(KEYMAP_BACKSPACE, true);
  assert_false(ui_options_open(&g_ui));
  assert_string_equal(top(), "notif-app");
  assert_int_equal(perm_answer(&g_ui.perm, POD, PERM_LOCATION),
                   PERM_ALLOWED);
}

static void test_set_permissions(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, to_settings },
    { 200, to_notifications },
    { 400, pod_open },
    { 600, pod_shown },
    { 3000, pod_allow },
    { 3200, pod_allowed },
    { 5600, pod_deny },
    { 5800, pod_denied },
    { 8200, pod_allow_location },
    { 8400, pod_location_back },
    { 10800, pod_back },
    { 10900, NULL },
  };

  run(steps, 12);
}

static void to_internet(void)
{
  down();
  enter();
}

static void allow(void)
{
  assert_true(ui_options_open(&g_ui));
  key('y', false);
}

/* Allowed before an update of the app named another host: not answered
 * any more, until the owner allows it again on the sheet, which has the
 * new list
 */

static void update_stale(void)
{
  look();
  assert_non_null(strstr(g_rows, "Internet|Not asked|"));
  assert_non_null(strstr(g_rows, "Location|Not allowed|"));
  to_internet();
}

static void update_allowed(void)
{
  look();
  assert_non_null(strstr(g_rows, "Internet|Allowed|"));
  assert_non_null(strstr(g_rows, "Location|Not allowed|"));
}

static void test_set_permission_new_host(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, to_settings },
    { 200, to_notifications },
    { 400, pod_open },
    { 600, update_stale },
    { 3000, allow },
    { 3200, update_allowed },
    { 3300, NULL },
  };

  g_perms_text = POD " yn feeds.example.com\n";
  run(steps, 7);
}

/* An answer that cannot be written holds for the run, and a line under
 * its row says so, until the next that is
 */

static void unwritten_shown(void)
{
  char dir[64];

  assert_int_equal(perm_answer(&g_ui.perm, POD, PERM_INTERNET),
                   PERM_ALLOWED);
  look();
  assert_string_equal(g_rows,
                      "Permission|Allowed|" UI_ICON_CHEVRON_RIGHT "\n"
                      "Internet|Allowed|" UI_ICON_CHEVRON_RIGHT "\n"
                      "Not saved: holds until the phone restarts\n"
                      "Location|Not asked|" UI_ICON_CHEVRON_RIGHT "\n"
                      "CHANNELS\n"
                      "Episodes|New episodes|Normal|"
                      UI_ICON_CHEVRON_RIGHT "\n");
  save("notif-app-perm-not-kept");

  /* The file in the folder's place gone */

  strlcpy(dir, g_perms, sizeof(dir));
  *strrchr(dir, '/') = '\0';
  assert_int_equal(unlink(dir), 0);
  enter();                                /* Internet again, focused */
}

static void unwritten_deny(void)
{
  assert_true(ui_options_open(&g_ui));
  key('n', false);
}

static void written_shown(void)
{
  look();
  assert_null(strstr(g_rows, "Not saved"));
  assert_non_null(strstr(g_rows, "Internet|Not allowed|"));
}

static void test_set_permission_not_written(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, to_settings },
    { 200, to_notifications },
    { 400, pod_open },
    { 600, to_internet },
    { 3000, allow },
    { 3200, unwritten_shown },
    { 5600, unwritten_deny },
    { 5800, written_shown },
    { 5900, NULL },
  };

  g_perms_fail = true;
  run(steps, 9);
}

/* The page and its line in Polish and in French, both answered: the
 * answers read of an access, whatever the row's gender and number
 */

static void langs_answer(void)
{
  assert_true(perm_set(&g_ui.perm, POD, PERM_LOCATION, PERM_DENIED,
                       NULL) < 0);
  pod_open();
}

static void langs_shown(void)
{
  look();
  assert_non_null(strstr(g_rows, strcmp(g_lang, "pl") == 0 ?
                         "Internet|Zezwolono|" :
                         "Internet|Acc\xc3\xa8s autoris\xc3\xa9|"));
  assert_non_null(strstr(g_rows, strcmp(g_lang, "pl") == 0 ?
                         "|Nie zezwolono|" :
                         "|Acc\xc3\xa8s refus\xc3\xa9|"));
  save("notif-app-perms");
}

static void test_set_permissions_langs(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, to_settings },
    { 200, to_notifications },
    { 400, langs_answer },
    { 600, to_internet },
    { 3000, allow },
    { 3200, langs_shown },
    { 3300, NULL },
  };

  g_perms_fail = true;
  slot("pl");
  run(steps, 7);
  slot("fr");
  run(steps, 7);
}

/* The chat app's manifest names neither: no rows for them */

static void chat_no_perms(void)
{
  look();
  assert_null(strstr(g_rows, "Internet|"));
  assert_null(strstr(g_rows, "Location|"));
}

static void test_set_no_permissions(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, to_settings },
    { 200, to_notifications },
    { 400, to_chat },
    { 600, chat_no_perms },
    { 700, NULL },
  };

  run(steps, 5);
}

/* A permission Settings does not take: "Not saved", the old one shown;
 * the line gone at the next try (R22)
 */

static void refused_quietly(void)
{
  g_refuse = true;
  key('u', false);                        /* Allow quietly */
}

static void refused_shown(void)
{
  assert_string_equal(g_answered, CHAT);
  assert_int_equal(g_answer, QUIETLY);
  look();
  assert_string_equal(g_rows,
                      "Permission|Allowed|" UI_ICON_CHEVRON_RIGHT "\n"
                      "Not saved: Settings did not take it\n"
                      "CHANNELS\n"
                      "New|All conversations|Normal|"
                      UI_ICON_CHEVRON_RIGHT "\n"
                      "Failed|Messages not sent|Normal|"
                      UI_ICON_CHEVRON_RIGHT "\n"
                      "Full|Storage full|Normal|" UI_ICON_CHEVRON_RIGHT
                      "\n");
  save("notif-app-not-saved");
  g_refuse = false;
  enter();
}

static void refused_again(void)
{
  key('u', false);
}

static void refused_then_taken(void)
{
  look();
  assert_null(strstr(g_rows, "Not saved"));
  assert_non_null(strstr(g_rows, "Permission|Allowed quietly|"));
}

static void test_set_answer_refused(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, to_settings },
    { 200, to_notifications },
    { 400, to_chat },
    { 600, enter },
    { 3000, refused_quietly },
    { 3200, refused_shown },
    { 5600, refused_again },
    { 5800, refused_then_taken },
    { 5900, NULL },
  };

  run(steps, 9);
}

/* A channel: its importance, the four levels; Quiet chosen */

static void to_channel(void)
{
  assert_string_equal(top(), "notif-app");
  down();                                 /* New */
  enter();
}

static void channel_shown(void)
{
  assert_string_equal(top(), "notif-channel");
  look();
  assert_string_equal(g_rows,
                      "IMPORTANCE\n"
                      UI_ICON_RADIO "|Silent|In the list only\n"
                      UI_ICON_RADIO "|Quiet|Also the status bar, no sound\n"
                      UI_ICON_RADIO_ON "|Normal|"
                      "Also a banner, sound or vibration\n"
                      UI_ICON_RADIO "|Urgent|Also wakes the screen at once"
                      "\n");
  save("notif-channel");
  key('w', false);                        /* Quiet */
  enter();
}

static void channel_changed(void)
{
  assert_string_equal(g_level_app, CHAT);
  assert_string_equal(g_level_channel, "new");
  assert_int_equal(g_level, QUIET);
  look();
  assert_non_null(strstr(g_rows, UI_ICON_RADIO_ON "|Quiet|"));
}

static void test_set_channel_level(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, to_settings },
    { 200, to_notifications },
    { 400, to_chat },
    { 600, to_channel },
    { 800, channel_shown },
    { 1000, channel_changed },
    { 1100, NULL },
  };

  run(steps, 7);
}

/* A level Settings does not take: "Not saved", the old one shown (R22) */

static void level_refused(void)
{
  assert_string_equal(top(), "notif-channel");
  g_refuse = true;
  key('w', false);                        /* Quiet */
  enter();
}

static void level_kept(void)
{
  assert_int_equal(g_level, QUIET);
  look();
  assert_string_equal(g_rows,
                      "IMPORTANCE\n"
                      UI_ICON_RADIO "|Silent|In the list only\n"
                      UI_ICON_RADIO "|Quiet|Also the status bar, no sound\n"
                      UI_ICON_RADIO_ON "|Normal|"
                      "Also a banner, sound or vibration\n"
                      UI_ICON_RADIO "|Urgent|Also wakes the screen at once"
                      "\n"
                      "Not saved: Settings did not take it\n");
}

static void test_set_level_refused(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, to_settings },
    { 200, to_notifications },
    { 400, to_chat },
    { 600, to_channel },
    { 800, level_refused },
    { 1000, level_kept },
    { 1100, NULL },
  };

  run(steps, 7);
}

/* ... and one that cannot be asked for (Notifications gone) */

static void level_unsent(void)
{
  assert_string_equal(top(), "notif-channel");
  pnut_notifications_close(&g_server);
  g_closed = true;
}

static void level_unsent_chosen(void)
{
  key('w', false);                        /* Quiet */
  enter();
}

static void level_unsent_shown(void)
{
  assert_int_equal(g_level, -1);
  look();
  assert_non_null(strstr(g_rows, UI_ICON_RADIO_ON "|Normal|"));
  assert_non_null(strstr(g_rows, "\nNot saved: Settings did not take it\n"));
}

static void test_set_level_unsent(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, to_settings },
    { 200, to_notifications },
    { 400, to_chat },
    { 600, to_channel },
    { 800, level_unsent },
    { 900, level_unsent_chosen },
    { 1000, level_unsent_shown },
    { 1100, NULL },
  };

  run(steps, 8);
}

/* A reset refused before the channel was ever read, then its read
 * refused: the four levels, none chosen, the line under them, and the
 * focus on the first (the walk for the chosen one stops at the rows)
 */

static void unread_channel(void)
{
  g_hold = 300;                           /* The channel's read held */
  to_channel();
}

static void unread_options(void)
{
  assert_string_equal(top(), "notif-channel");
  input_key(&g_input, KEYMAP_ALT, true, true);
  key(KEYMAP_ENTER, true);                /* Options */
  input_key(&g_input, KEYMAP_ALT, true, false);
}

static void unread_reset(void)
{
  assert_true(ui_options_open(&g_ui));
  g_refuse    = true;
  g_apps_fail = 1;                        /* The read after it refused */
  enter();                                /* Reset to the app's level */
}

static void unread_shown(void)
{
  assert_true(g_reset);
  assert_int_equal(g_apps_fail, 0);
  look();
  assert_string_equal(g_rows,
                      "IMPORTANCE\n"
                      UI_ICON_RADIO "|Silent|In the list only\n"
                      UI_ICON_RADIO "|Quiet|Also the status bar, no sound\n"
                      UI_ICON_RADIO "|Normal|"
                      "Also a banner, sound or vibration\n"
                      UI_ICON_RADIO "|Urgent|Also wakes the screen at once"
                      "\n"
                      "Not saved: Settings did not take it\n");
  assert_int_equal(ui_top(&g_ui)->focus, 1);
}

static void test_set_reset_refused_unread(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, to_settings },
    { 200, to_notifications },
    { 400, to_chat },
    { 600, unread_channel },
    { 700, unread_options },
    { 750, unread_reset },
    { 1100, unread_shown },
    { 1200, NULL },
  };

  run(steps, 8);
}

/* A channel set back to the app's level: Options › Reset */

static void reset_options(void)
{
  assert_string_equal(top(), "notif-channel");
  key('w', false);                        /* Quiet */
  enter();
}

static void reset_chosen(void)
{
  assert_int_equal(g_level, QUIET);
  input_key(&g_input, KEYMAP_ALT, true, true);
  key(KEYMAP_ENTER, true);                /* Options */
  input_key(&g_input, KEYMAP_ALT, true, false);
}

static void reset_listed(void)
{
  assert_true(ui_options_open(&g_ui));
  enter();                                /* Reset to the app's level */
}

static void reset_done(void)
{
  assert_true(g_reset);
  look();
  assert_non_null(strstr(g_rows, UI_ICON_RADIO_ON "|Normal|"));
}

static void test_set_channel_reset(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, to_settings },
    { 200, to_notifications },
    { 400, to_chat },
    { 600, to_channel },
    { 800, reset_options },
    { 1000, reset_chosen },
    { 1100, reset_listed },
    { 1300, reset_done },
    { 1400, NULL },
  };

  run(steps, 9);
}

/* Read again only when what it shows can change: not for a post, but
 * when an app's answer was given on the question (the apps asking move)
 */

static int g_pages_shown;

static void posted(void)
{
  assert_string_equal(top(), "notif-apps");
  g_pages_shown = g_pages;
  publish_info();                         /* A post: asking as it was */
}

static void answered_on_sheet(void)
{
  assert_int_equal(g_pages, g_pages_shown);
  g_list[3].answer = ALLOW;               /* The calendar, on the sheet */
  g_asking = 0;
  publish_info();
}

static void answer_shown(void)
{
  assert_int_equal(g_pages, g_pages_shown + 2);
  look();
  assert_non_null(strstr(g_rows, "Calendar|Events, Invitations|Allowed|"));
}

static void test_set_read_when_answered(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, to_settings },
    { 200, to_notifications },
    { 400, posted },
    { 600, answered_on_sheet },
    { 800, answer_shown },
    { 900, NULL },
  };

  run(steps, 6);
}

/* ... when Notifications started again (its version from 1), though the
 * apps asking look the same
 */

static void restart_read(void)
{
  assert_string_equal(top(), "notif-apps");
  g_asking = 0;                           /* Answered: read at version 2 */
  publish_info();
}

static void restart_again(void)
{
  g_pages_shown = g_pages;
  g_version = 0;
  g_list[3].answer = ALLOW;               /* Read from its files anew */
  publish_info();
}

static void restart_shown(void)
{
  assert_int_equal(g_pages, g_pages_shown + 2);
  look();
  assert_non_null(strstr(g_rows, "Calendar|Events, Invitations|Allowed|"));
}

static void test_set_read_after_restart(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, to_settings },
    { 200, to_notifications },
    { 400, restart_read },
    { 600, restart_again },
    { 800, restart_shown },
    { 900, NULL },
  };

  run(steps, 6);
}

/* ... after a read that failed, at the next change */

static void failed_first(void)
{
  publish_time();
  g_apps_fail = 1;
  ui_push(&g_ui, &g_scr_settings, NULL);
}

static void failed_empty(void)
{
  assert_string_equal(top(), "notif-apps");
  assert_int_equal(g_apps_fail, 0);
  look();
  assert_null(strstr(g_rows, "Messages|"));
  publish_info();                         /* A post: asking as it was */
}

static void failed_read_again(void)
{
  look();
  assert_non_null(strstr(g_rows, "Messages|New, Failed, Full|Allowed|"));
}

static void test_set_read_after_failure(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, failed_first },
    { 200, to_notifications },
    { 400, failed_empty },
    { 600, failed_read_again },
    { 700, NULL },
  };

  run(steps, 5);
}

/* ... and when back on top: an app's permission changed on its screen
 * is in the list after Back, the focus still on the app
 */

static void back_changed(void)
{
  assert_string_equal(g_answered, CHAT);
  key(KEYMAP_BACKSPACE, true);
}

static void back_shown(void)
{
  assert_string_equal(top(), "notif-apps");
  look();
  assert_non_null(strstr(g_rows, "Messages|New, Failed, Full|Quietly|"));
  enter();
  assert_string_equal(block_header_text(ui_top(&g_ui)->header,
                                        BLOCK_HEADER_TITLE), "Messages");
}

static void test_set_read_back_on_top(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, to_settings },
    { 200, to_notifications },
    { 400, to_chat },
    { 600, app_shown },
    { 3000, app_quietly },
    { 3200, back_changed },
    { 3400, back_shown },
    { 3500, NULL },
  };

  run(steps, 8);
}

/* ... and an app removed and one installed, which move the others in
 * Notifications' answer: the focus stays with its app, in the list and
 * under the app's page; the app itself removed, it is on the first row
 */

static FAR const char *focused(void)
{
  FAR struct screen_s *s = ui_top(&g_ui);
  FAR lv_obj_t *list = lv_obj_get_child(s->root, 1);
  static char row[256];
  uint32_t i;

  row[0] = '\0';
  for (i = 0; i < lv_obj_get_child_count(list); i++)
    {
      if (block_id(lv_obj_get_child(list, i)) == s->focus)
        {
          labels(lv_obj_get_child(list, i), row, sizeof(row));
        }
    }

  row[strcspn(row, "|")] = '\0';
  return row;
}

static void set_changed(void)
{
  g_asking = !g_asking;
  publish_info();
}

static void moved_first(void)
{
  assert_string_equal(top(), "notif-apps");
  down();                                 /* MeshCore */
  down();                                 /* Messages */
  down();                                 /* Notes */
  assert_string_equal(focused(), "Notes");
  app_removed(MESH);
  set_changed();
}

static void moved_kept(void)
{
  look();
  assert_null(strstr(g_rows, "MeshCore|"));
  assert_string_equal(focused(), "Notes");
  enter();
}

static void moved_opened(void)
{
  assert_string_equal(top(), "notif-app");
  assert_string_equal(block_header_text(ui_top(&g_ui)->header,
                                        BLOCK_HEADER_TITLE), "Notes");
  apps();                                 /* MeshCore again */
  key(KEYMAP_BACKSPACE, true);
}

static void moved_back(void)
{
  look();
  assert_non_null(strstr(g_rows, "MeshCore|"));
  assert_string_equal(focused(), "Notes");
  app_removed(MESH);
  app_removed(NOTES);
  set_changed();
}

static void moved_gone(void)
{
  look();
  assert_null(strstr(g_rows, "Notes|"));
  assert_string_equal(focused(), "Calendar");
}

static void test_set_focus_with_app(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, to_settings },
    { 200, to_notifications },
    { 400, moved_first },
    { 600, moved_kept },
    { 800, moved_opened },
    { 1000, moved_back },
    { 1200, moved_gone },
    { 1300, NULL },
  };

  run(steps, 8);
}

/* An update that takes a channel away: the focus stays with its own, on the
 * app's page.  The app removed, its page closes, a channel's page over it
 * too; and a channel's page when the channel goes.  The key that comes at
 * once was meant for the page that went.
 */

static void channel_removed(FAR const char *id, int which)
{
  FAR pnut_notification_app_t *a = find(id);

  a->channels_count--;
  memmove(&a->channels[which], &a->channels[which + 1],
          (a->channels_count - which) * sizeof(a->channels[0]));
}

static void gone_page(void)
{
  down();                                 /* MeshCore */
  down();                                 /* Messages */
  enter();
}

static void gone_third(void)
{
  assert_string_equal(top(), "notif-app");
  down();                                 /* New */
  down();                                 /* Failed */
  down();                                 /* Full */
  assert_string_equal(focused(), "Full");
  channel_removed(CHAT, 1);
  set_changed();
}

static void gone_kept(void)
{
  assert_string_equal(top(), "notif-app");
  assert_string_equal(focused(), "Full");
  channel_removed(CHAT, 1);
  set_changed();
}

static void gone_focused(void)
{
  assert_string_equal(top(), "notif-app");
  assert_string_equal(focused(), "Permission");
  down();                                 /* New */
  enter();
}

static void gone_channel(void)
{
  assert_string_equal(top(), "notif-channel");
  channel_removed(CHAT, 0);
  set_changed();
}

static void gone_to_app(void)
{
  assert_string_equal(top(), "notif-app");
  app_removed(CHAT);
  set_changed();
}

static void gone_to_list(void)
{
  assert_string_equal(top(), "notif-apps");
  assert_string_equal(focused(), "Calendar");
  enter();                                /* Before the glass shows it */
}

static void gone_still(void)
{
  assert_string_equal(top(), "notif-apps");
}

static void gone_deep(void)
{
  assert_string_equal(top(), "notif-app");
  down();                                 /* Events */
  enter();
}

static void gone_both(void)
{
  assert_string_equal(top(), "notif-channel");
  app_removed(CAL);
  set_changed();
}

static void gone_all(void)
{
  assert_string_equal(top(), "notif-apps");
  look();
  assert_null(strstr(g_rows, "Calendar|"));
}

static void test_set_gone(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, to_settings },
    { 200, to_notifications },
    { 400, gone_page },
    { 600, gone_third },
    { 800, gone_kept },
    { 1000, gone_focused },
    { 1200, gone_channel },
    { 1400, gone_to_app },
    { 1600, gone_to_list },
    { 1800, gone_still },
    { 3400, enter },
    { 3600, gone_deep },
    { 3800, gone_both },
    { 4000, gone_all },
    { 4100, NULL },
  };

  run(steps, 15);
}

/* Read again, its rows still open what they show until the new are in */

static void reading_slowly(void)
{
  assert_string_equal(top(), "notif-apps");
  g_hold = 400;
  g_asking = 0;
  publish_info();
}

static void opened_while_reading(void)
{
  assert_int_equal(g_hold, 0);            /* The read is out */
  enter();
}

static void opened_app(void)
{
  assert_string_equal(top(), "notif-app");
}

static void test_set_open_while_reading(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, to_settings },
    { 200, to_notifications },
    { 400, reading_slowly },
    { 600, opened_while_reading },
    { 700, opened_app },
    { 800, NULL },
  };

  run(steps, 6);
}

/* Settings → Focus modes: Do not disturb switched on, the setting */

static void to_focus(void)
{
  down();
  down();
  down();
  down();                                 /* Focus modes */
  enter();
}

static void focus_shown(void)
{
  assert_string_equal(top(), "focus");
  look();
  assert_string_equal(g_rows,
                      "Do not disturb|Everything waits in the centre|"
                      "Off\n");
  enter();
}

static void focus_on(void)
{
  assert_true(g_cache.values.dnd);
  look();
  assert_string_equal(g_rows,
                      "Do not disturb|Everything waits in the centre|"
                      "On\n");
  save("focus-modes");
}

static void test_focus_dnd_switch(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, to_settings },
    { 300, to_focus },
    { 500, focus_shown },
    { 800, focus_on },
    { 900, NULL },
  };

  run(steps, 5);
}

/* English, and the file written: after a test that chose otherwise, passed
 * or not, and before the first, whatever an earlier run left
 */

static int plain(void **state)
{
  g_perms_fail = false;
  g_perms_text = NULL;
  slot(NULL);
  return 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_set_apps_listed),
    cmocka_unit_test(test_set_answer_changed),
    cmocka_unit_test(test_set_answer_refused),
    cmocka_unit_test(test_set_channel_level),
    cmocka_unit_test(test_set_level_refused),
    cmocka_unit_test(test_set_level_unsent),
    cmocka_unit_test(test_set_reset_refused_unread),
    cmocka_unit_test(test_set_channel_reset),
    cmocka_unit_test(test_set_read_when_answered),
    cmocka_unit_test(test_set_read_after_restart),
    cmocka_unit_test(test_set_read_after_failure),
    cmocka_unit_test(test_set_read_back_on_top),
    cmocka_unit_test(test_set_focus_with_app),
    cmocka_unit_test(test_set_gone),
    cmocka_unit_test(test_set_open_while_reading),
    cmocka_unit_test(test_focus_dnd_switch),
    cmocka_unit_test(test_set_permissions),
    cmocka_unit_test_teardown(test_set_permission_new_host, plain),
    cmocka_unit_test_teardown(test_set_permission_not_written, plain),
    cmocka_unit_test_teardown(test_set_permissions_langs, plain),
    cmocka_unit_test(test_set_no_permissions),
  };

  return cmocka_run_group_tests_name("ui_notif_set", tests, plain, NULL);
}
