/****************************************************************************
 * pnut-os/tests/unit/test_ui_centre.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The notification centre and the history (RFC 0020, Cat-Notifications):
 * a heading per app, newest first, the rows of each; Open starts the app,
 * or brings it back, with the notification's action; X dismisses one;
 * Options: the focused one's second action, Clear all, History; Alt+N
 * and a tap on the header open it, never Alt+N while typing.  A fake
 * Notifications serves the lines a page at a time and publishes its
 * topic; a fake app sees what it is started with.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <fcntl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include "pnut/notifications.pnut.h"
#include "pnut/notifications.topics.h"

#include "blocks.h"
#include "icons.h"
#include "keymap.h"
#include "text.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NOTES      FAKE_NOTES             /* Its Messages, here */
#define MESH       "org.example.mesh"
#define GONE       "org.example.gone"     /* No manifest: never started */
#define LINES      16
#define HISTORY    48             /* The fake history's room */

#define QUIET      PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_QUIET
#define NORMAL     PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_NORMAL

/* 2026-09-22 in Warsaw, the fake's now 14:07: 13:52, 12:10, 11:03,
 * 10:40
 */

#define AT_1352    (FAKE_NOW - 900)
#define AT_1210    (FAKE_NOW - 7020)
#define AT_1103    (FAKE_NOW - 11040)
#define AT_1040    (FAKE_NOW - 12420)
#define DAY        86400          /* No change of the clocks near */

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_list[1] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST
};

/* The fake Notifications: the lines posted and the history, newest first;
 * what the owner did
 */

static struct pnut_notifications_server_s g_server;
static FAR struct pnut_publisher_s *g_info;
static pnut_notification_line_t g_lines[LINES];
static int g_count;
static pnut_notification_line_t g_hist[HISTORY];
static int g_hcount;
static uint32_t g_version;
static int g_lists;
static uint32_t g_dismissed;
static int g_clears;
static int g_hclears;                   /* ClearHistory's calls */
static int g_hcalls;                    /* History's calls */
static int g_close_at;                  /* History's call that closes */
static bool g_closed;                   /* Notifications gone */
static uint32_t g_opened;
static bool g_opened_extra;
static bool g_typing;

static char g_rows[1024];               /* The screen's, as text */
static char g_top[32];
static int g_depth;                     /* The stack's, as looked at */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void publish(void)
{
  pnut_notifications_info_t info;
  pb_size_t j;
  bool seen;
  int i;

  memset(&info, 0, sizeof(info));
  info.version = ++g_version;
  info.count   = g_count;
  info.newest  = g_count > 0 ? g_lines[0].id : 0;
  info.newest_level = g_count > 0 ? g_lines[0].level : 0;

  /* The indicator's apps, as Notifications names them */

  for (i = 0; i < g_count && info.noted_count < 3; i++)
    {
      for (seen = false, j = 0; j < info.noted_count; j++)
        {
          seen |= strcmp(info.noted[j], g_lines[i].app) == 0;
        }

      if (!seen && g_lines[i].level >= QUIET)
        {
          strcpy(info.noted[info.noted_count++], g_lines[i].app);
        }
    }

  assert_int_equal(pnut_notifications_info_publish(g_info, &info), 0);
}

/* A page as Notifications gives it: 4 lines after the cursor (the last
 * line's id); a cursor no longer there starts from the newest
 */

static void page(FAR const pnut_notification_line_t *lines, int count,
                 uint32_t after, FAR pnut_notifications_page_t *out)
{
  int i = 0;
  int k;

  for (k = 0; after != 0 && k < count; k++)
    {
      if (lines[k].id == after)
        {
          i = k + 1;
          break;
        }
    }

  memset(out, 0, sizeof(*out));
  for (; i < count && out->lines_count < 4; i++)
    {
      out->lines[out->lines_count++] = lines[i];
    }

  out->next = i < count ? out->lines[out->lines_count - 1].id : 0;
}

static int find(uint32_t id)
{
  int i;

  for (i = 0; i < g_count; i++)
    {
      if (g_lines[i].id == id)
        {
          return i;
        }
    }

  return -1;
}

/* Taken off the lines, to the history */

static void take(int i)
{
  memmove(&g_hist[1], &g_hist[0], sizeof(g_hist[0]) * (HISTORY - 1));
  g_hist[0] = g_lines[i];
  g_hcount += g_hcount < HISTORY ? 1 : 0;
  memmove(&g_lines[i], &g_lines[i + 1],
          sizeof(g_lines[0]) * (g_count - i - 1));
  g_count--;
}

static void fake_list(FAR struct pnut_notifications_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_notifications_page_request_t *in,
                      FAR void *arg)
{
  pnut_notifications_page_t out;

  g_lists++;
  page(g_lines, g_count, in->after, &out);
  pnut_notifications_list_reply(server, req, PNUT_STATUS_OK, &out);
}

static void fake_history(FAR struct pnut_notifications_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_notifications_page_request_t *in,
                         FAR void *arg)
{
  pnut_notifications_page_t out;

  page(g_hist, g_hcount, in->after, &out);
  pnut_notifications_history_reply(server, req, PNUT_STATUS_OK, &out);

  /* Gone right after this answer: the next call cannot be sent */

  if (++g_hcalls == g_close_at)
    {
      pnut_notifications_close(server);
      g_closed = true;
    }
}

static void fake_dismiss(FAR struct pnut_notifications_server_s *server,
                         FAR const struct pnut_request_s *req,
                         FAR const pnut_notifications_id_request_t *in,
                         FAR void *arg)
{
  pnut_notifications_reply_t out;
  int i = find(in->id);

  g_dismissed = in->id;
  if (i < 0 || g_lines[i].ongoing)
    {
      pnut_notifications_fail(server, req, PNUT_STATUS_NOTFOUND,
                              PNUT_NOTIFICATIONS_ERROR_CODE_NOT_FOUND, NULL);
      return;
    }

  take(i);
  memset(&out, 0, sizeof(out));
  pnut_notifications_dismiss_reply(server, req, PNUT_STATUS_OK, &out);
  publish();
}

static void fake_clear(FAR struct pnut_notifications_server_s *server,
                       FAR const struct pnut_request_s *req,
                       FAR const pnut_notifications_clear_request_t *in,
                       FAR void *arg)
{
  pnut_notifications_reply_t out;
  int i;

  g_clears++;
  for (i = g_count - 1; i >= 0; i--)
    {
      if (!g_lines[i].ongoing)
        {
          take(i);
        }
    }

  memset(&out, 0, sizeof(out));
  pnut_notifications_clear_reply(server, req, PNUT_STATUS_OK, &out);
  publish();
}

static void fake_clear_history(FAR struct pnut_notifications_server_s
                               *server, FAR const struct pnut_request_s *req,
                               FAR const pnut_notifications_clear_request_t
                               *in, FAR void *arg)
{
  pnut_notifications_reply_t out;

  g_hclears++;
  g_hcount = 0;
  memset(&out, 0, sizeof(out));
  pnut_notifications_clear_history_reply(server, req, PNUT_STATUS_OK, &out);
  publish();
}

/* Opened: the main action is "open" with the id's byte, the button's
 * "reply"; the notification stays posted (the system UI dismisses it
 * once its app was started or told)
 */

static void fake_opened(FAR struct pnut_notifications_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_notifications_id_request_t *in,
                        FAR void *arg)
{
  pnut_notification_opened_t out;
  int i = find(in->id);

  g_opened = in->id;
  g_opened_extra = in->extra;
  if (i < 0)
    {
      pnut_notifications_fail(server, req, PNUT_STATUS_NOTFOUND,
                              PNUT_NOTIFICATIONS_ERROR_CODE_NOT_FOUND, NULL);
      return;
    }

  memset(&out, 0, sizeof(out));
  out.id = in->id;
  strcpy(out.app, g_lines[i].app);
  out.has_action = true;
  strcpy(out.action.name, in->extra ? "reply" : "open");
  out.action.data.bytes[0] = (uint8_t)in->id;
  out.action.data.size = 1;
  pnut_notifications_opened_reply(server, req, PNUT_STATUS_OK, &out);
}

static void fake_typing(FAR struct pnut_notifications_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_notifications_typing_request_t *in,
                        FAR void *arg)
{
  pnut_notifications_reply_t out;

  g_typing = in->typing;
  memset(&out, 0, sizeof(out));
  pnut_notifications_typing_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_notifications_handlers_s g_handlers =
{
  .list    = fake_list,
  .dismiss = fake_dismiss,
  .clear   = fake_clear,
  .opened  = fake_opened,
  .history = fake_history,
  .typing  = fake_typing,
  .clear_history = fake_clear_history,
};

static void centre_before(FAR struct pnut_loop_s *loop)
{
  assert_int_equal(pnut_notifications_info_advertise(loop, &g_info), 0);
  publish();
  assert_int_equal(pnut_notifications_serve(loop, "notifications", 4,
                                            &g_handlers, NULL, &g_server),
                   0);
}

static void centre_after(void)
{
  if (!g_closed)
    {
      pnut_notifications_close(&g_server);
    }

  pnut_topic_unadvertise(g_info);
}

/* A line, appended (the lines are newest first) */

static void line(uint32_t id, FAR const char *app, FAR const char *title,
                 FAR const char *text, int64_t at)
{
  FAR pnut_notification_line_t *l = &g_lines[g_count++];

  memset(l, 0, sizeof(*l));
  l->id = id;
  strcpy(l->app, app);
  strcpy(l->channel, "new");
  strcpy(l->title, title);
  strcpy(l->text, text);
  l->time  = at;
  l->level = NORMAL;
}

/* Canvas's Cat-Notifications: three of Messages, one of MeshCore */

static void four_lines(void)
{
  line(4, NOTES, "Ola", "Still on for Thursday?", AT_1352);
  strcpy(g_lines[0].lead, "OL");
  line(3, NOTES, "Tomek", "Invoice 09/2026 attached", AT_1210);
  strcpy(g_lines[1].lead, "TK");
  strcpy(g_lines[1].extra, "Reply");
  line(2, NOTES, "Bank", "", AT_1103);
  strcpy(g_lines[2].lead, "BK");
  g_lines[2].private = true;
  line(1, MESH, "Base camp", "Reached the hut, all fine", AT_1040);
  g_lines[3].level = QUIET;
}

static void mesh_manifest(void)
{
  g_manifest_name = "MeshCore";
  write_manifest(MESH, "lora", 1, g_list);
  g_manifest_name = "Messages";
  write_manifest(NOTES, "messages", 1, g_list);
}

static void look(void)
{
  FAR struct screen_s *s = ui_top(&g_ui);

  strlcpy(g_top, s->cls->name, sizeof(g_top));
  g_depth = g_ui.depth;
  g_rows[0] = '\0';
  if (s->cls == &g_scr_notifs || s->cls == &g_scr_history)
    {
      scr_notif_rows(s, g_rows, sizeof(g_rows));
    }
}

static void alt(uint32_t code, bool special)
{
  input_key(&g_input, KEYMAP_ALT, true, true);
  key(code, special);
  input_key(&g_input, KEYMAP_ALT, true, false);
}

static void alt_n(void)
{
  alt('n', false);
}

static void options(void)
{
  alt(KEYMAP_ENTER, true);
}

static void enter(void)
{
  key(KEYMAP_ENTER, true);
}

static void down(void)
{
  key('s', false);
}

static void x(void)
{
  key('x', false);
}

static void back(void)
{
  key(KEYMAP_BACKSPACE, true);
}

/* The app's first screen: its inbox */

static void show_inbox(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = 1;
  strcpy(in.title, "Inbox");
  in.which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  in.content.list.count = 1;
  in.content.list.rows_count = 1;
  in.content.list.rows[0].id = 1;
  strcpy(in.content.list.rows[0].title, "Shopping");
  app_send_show(&g_app, &in);
}

/* The line an app that could not be opened leaves, first in the centre */

static bool failed_line(FAR const char *name)
{
  char line[96];

  snprintf(line, sizeof(line), "Couldn\xe2\x80\x99t open %s\n", name);
  return strncmp(g_rows, line, strlen(line)) == 0;
}

/* The lines the UI logs go to a file while a test runs, then back to the
 * standard error (as test_notifications.c's); those with what are
 * counted, and an assertion's message seen there is passed on
 */

#define NOT_OPENED "not opened"           /* The WARNING of a failed Open */

static int g_stderr = -1;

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

/* Grouped: a heading per app, the app of the newest first; a private one
 * with no public text says so; a time before the clock was set is none
 */

static void grouped_post(void)
{
  publish_time();
  four_lines();
  line(9, MESH, "Old", "From before the clock", 600);
  publish();
}

static void grouped_shown(void)
{
  look();
  save("notifications");
}

static void test_centre_grouped(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, grouped_post },
    { 150, alt_n },
    { 300, grouped_shown },
    { 400, NULL },
  };

  mesh_manifest();
  run(steps, 4);
  assert_string_equal(g_top, "notifications");
  assert_string_equal(g_rows,
                      "# MESSAGES \xc2\xb7 3\n"
                      "OL|Ola|Still on for Thursday?|13:52\n"
                      "TK|Tomek|Invoice 09/2026 attached|12:10\n"
                      "BK|Bank|" UI_ICON_LOCK " Private notification|11:03\n"
                      "# MESHCORE \xc2\xb7 2\n"
                      UI_ICON_LORA "|Base camp|Reached the hut, all fine|"
                      "10:40\n"
                      UI_ICON_LORA "|Old|From before the clock|\n");
}

/* When each was: today the clock, the six days before it their weekday,
 * then the date (Cat-Rows)
 */

static void days_post(void)
{
  publish_time();
  line(4, NOTES, "Ola", "Still on for Thursday?", AT_1352);
  line(3, NOTES, "Tomek", "Invoice 09/2026 attached", FAKE_NOW - DAY);
  line(2, MESH, "Base camp", "Reached the hut, all fine",
       FAKE_NOW - 6 * DAY);
  line(1, MESH, "Ada Example", "Setting off now", FAKE_NOW - 7 * DAY);
  publish();
}

static void days_shown(void)
{
  look();
  save("notifications-days");
}

static void test_centre_days(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, days_post },
    { 150, alt_n },
    { 300, days_shown },
    { 400, NULL },
  };

  mesh_manifest();
  run(steps, 4);
  assert_string_equal(g_rows,
                      "# MESSAGES \xc2\xb7 2\n"
                      UI_ICON_MESSAGES "|Ola|Still on for Thursday?|13:52\n"
                      UI_ICON_MESSAGES "|Tomek|Invoice 09/2026 attached|"
                      "Mon\n"
                      "# MESHCORE \xc2\xb7 2\n"
                      UI_ICON_LORA "|Base camp|Reached the hut, all fine|"
                      "Wed\n"
                      UI_ICON_LORA "|Ada Example|Setting off now|15 Sep\n");
}

/* Open: the app started with NOTIFIED, the action and its data; the
 * centre unchanged until the app's first screen is on top, then the
 * notification dismissed and the centre gone (D3)
 */

static void open_post(void)
{
  publish_time();
  four_lines();
  publish();
}

static void open_connect(void)
{
  assert_int_equal(g_opened, 4);
  assert_false(g_opened_extra);
  assert_int_equal(g_starts, 1);
  assert_string_equal(g_started, NOTES);
  app_connect_unstarted(&g_app);
}

static void open_open(void)
{
  app_open(&g_app, NULL, 4);
}

/* The app connected and welcomed, its screen not shown yet: the centre as
 * it was
 */

static void open_waits(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_int_equal(g_dismissed, 0);
  assert_non_null(strstr(g_rows, "OL|Ola|Still on for Thursday?|13:52\n"));
}

/* Open with no line shown reads nothing again */

static int g_lists_at;

static void open_counted(void)
{
  g_lists_at = g_lists;
  enter();
}

static void open_not_read(void)
{
  assert_int_equal(g_lists, g_lists_at);
}

static void test_centre_open_starts_app(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, open_post },
    { 150, alt_n },
    { 300, open_counted },
    { 400, open_connect },
    { 420, open_open },
    { 500, open_waits },
    { 510, open_not_read },
    { 520, show_inbox },
    { 650, look },
    { 700, NULL },
  };

  mesh_manifest();
  run(steps, 10);
  assert_int_equal(g_app.events[0].which_kind, PNUT_UI_EVENT_WELCOME_TAG);
  assert_int_equal(g_app.events[0].kind.welcome.reason,
                   PNUT_UI_WELCOME_REASON_NOTIFIED);
  assert_string_equal(g_app.events[0].kind.welcome.action, "open");
  assert_int_equal(g_app.events[0].kind.welcome.action_data.size, 1);
  assert_int_equal(g_app.events[0].kind.welcome.action_data.bytes[0], 4);
  assert_int_equal(g_app.events[0].kind.welcome.notification, 4);
  assert_string_equal(g_top, "app");
  assert_int_equal(g_depth, 2);           /* Home, the app: no centre */
  assert_int_equal(g_dismissed, 4);       /* Once its screen was on top */
}

/* A warm app brought back by its notification: Shown, with the action;
 * dismissed once it answered Shown with its screen
 */

static void warm_start(void)
{
  publish_time();
  host_start(&g_ui.host, NOTES);
}

static void warm_connect(void)
{
  app_connect_unstarted(&g_app);
}

static void warm_open(void)
{
  app_open(&g_app, NULL, 4);
}

static void warm_home(void)
{
  ui_home(&g_ui);
  four_lines();
  publish();
}

static void test_centre_open_brings_back(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, warm_start },
    { 100, warm_connect },
    { 120, warm_open },
    { 200, show_inbox },
    { 300, warm_home },
    { 400, alt_n },
    { 500, enter },
    { 600, open_waits },
    { 620, show_inbox },
    { 750, look },
    { 800, NULL },
  };

  mesh_manifest();
  run(steps, 11);
  assert_string_equal(g_top, "app");
  assert_int_equal(g_depth, 2);
  assert_int_equal(g_opened, 4);
  assert_int_equal(g_starts, 1);          /* Not started again */
  assert_int_equal(g_app.nevents, 4);     /* Welcome, Hidden at Home,
                                           * Shown, Notified */
  assert_int_equal(g_app.events[1].which_kind, PNUT_UI_EVENT_HIDDEN_TAG);
  assert_int_equal(g_app.events[2].which_kind, PNUT_UI_EVENT_SHOWN_TAG);
  assert_int_equal(g_app.events[3].which_kind,
                   PNUT_UI_EVENT_NOTIFIED_TAG);
  assert_string_equal(g_app.events[3].kind.notified.action, "open");
  assert_int_equal(g_app.events[3].kind.notified.action_data.size, 1);
  assert_int_equal(g_app.events[3].kind.notified.notification, 4);
  assert_int_equal(g_dismissed, 4);       /* Once its screen was on top */
}

/* The app open under the centre: Hidden as the centre covers it; Open
 * on its notification: Shown first, as the centre goes, then Notified
 * (R36), as for an app brought back
 */

static void open_posted(void)
{
  four_lines();
  publish();
}

static void test_centre_open_app_notified(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, warm_start },
    { 100, warm_connect },
    { 120, warm_open },
    { 200, show_inbox },
    { 300, open_posted },
    { 400, alt_n },
    { 500, enter },
    { 650, look },
    { 700, NULL },
  };

  mesh_manifest();
  run(steps, 9);
  assert_int_equal(g_opened, 4);
  assert_int_equal(g_starts, 1);
  assert_int_equal(g_app.nevents, 4);     /* Welcome, Hidden, Shown,
                                           * Notified */
  assert_int_equal(g_app.events[1].which_kind, PNUT_UI_EVENT_HIDDEN_TAG);
  assert_int_equal(g_app.events[2].which_kind, PNUT_UI_EVENT_SHOWN_TAG);
  assert_int_equal(g_app.events[3].which_kind,
                   PNUT_UI_EVENT_NOTIFIED_TAG);
  assert_string_equal(g_app.events[3].kind.notified.action, "open");
  assert_string_equal(g_top, "app");
  assert_int_equal(g_dismissed, 4);
}

/* The app open with no screen yet, the centre over Home: nothing of it is
 * covered, so it is told neither Hidden nor Shown; Open on its
 * notification sends Notified alone, and its screen, once it comes, takes
 * the notification and the centre off (R36)
 */

static void test_centre_open_app_unshown(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, warm_start },
    { 100, warm_connect },
    { 120, warm_open },
    { 300, open_posted },
    { 400, alt_n },
    { 500, enter },
    { 600, open_waits },
    { 620, show_inbox },
    { 700, look },
    { 800, NULL },
  };

  mesh_manifest();
  run(steps, 10);
  assert_int_equal(g_opened, 4);
  assert_int_equal(g_starts, 1);
  assert_int_equal(g_app.nevents, 2);     /* Welcome, Notified */
  assert_int_equal(g_app.events[1].which_kind,
                   PNUT_UI_EVENT_NOTIFIED_TAG);
  assert_int_equal(g_app.events[1].kind.notified.notification, 4);
  assert_string_equal(g_top, "app");
  assert_int_equal(g_depth, 2);           /* Home, the app: no centre */
  assert_int_equal(g_dismissed, 4);
}

/* The warm app brought back by its notification, then a developer's
 * program opened before it shows its screen: the app goes behind again,
 * which the owner did not ask for, so the centre says it could not be
 * opened and the notification stays (R37: other failures keep the line)
 */

static void warm_open_more(void)
{
  app_open(&g_app, NULL, 8);              /* Room for the events after */
}

static void shell_connect(void)
{
  g_who = WHO_SHELL;
  app_connect_unstarted(&g_app2);
}

static void shell_open(void)
{
  app_open(&g_app2, "org.pnut.demo", 4);
}

static void shell_failed(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_int_equal(g_dismissed, 0);
  assert_true(failed_line("Messages"));
  assert_non_null(strstr(g_rows, "OL|Ola|Still on for Thursday?|13:52\n"));
}

static void test_centre_open_shell_hides(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, warm_start },
    { 100, warm_connect },
    { 120, warm_open_more },
    { 200, show_inbox },
    { 300, warm_home },
    { 400, alt_n },
    { 500, enter },
    { 600, open_waits },
    { 650, shell_connect },
    { 700, shell_open },
    { 850, shell_failed },
    { 900, NULL },
  };

  mesh_manifest();
  log_to_file();
  run(steps, 12);
  assert_int_equal(log_back(NOT_OPENED), 1);
  assert_int_equal(g_app2.opened, PNUT_STATUS_OK);
  assert_int_equal(g_app.nevents, 5);     /* Welcome, Hidden at Home,
                                           * Shown, Notified, Hidden */
  assert_int_equal(g_app.events[3].which_kind,
                   PNUT_UI_EVENT_NOTIFIED_TAG);
  assert_int_equal(g_app.events[4].which_kind, PNUT_UI_EVENT_HIDDEN_TAG);
}

/* The centre over the open app: Hidden; Back, the app's screen on top
 * again: Shown, which it answers with its screen (R36)
 */

static void covered_hidden(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_int_equal(g_app.nevents, 2);     /* Welcome, Hidden */
  assert_int_equal(g_app.events[1].which_kind, PNUT_UI_EVENT_HIDDEN_TAG);
}

static void covered_shown(void)
{
  look();
  assert_string_equal(g_top, "app");
  assert_int_equal(g_app.nevents, 3);     /* ... Shown */
  assert_int_equal(g_app.events[2].which_kind, PNUT_UI_EVENT_SHOWN_TAG);
  show_inbox();
}

static void test_centre_covers_app(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, warm_start },
    { 100, warm_connect },
    { 120, warm_open },
    { 200, show_inbox },
    { 300, alt_n },
    { 400, covered_hidden },
    { 450, back },
    { 550, covered_shown },
    { 700, look },
    { 800, NULL },
  };

  mesh_manifest();
  run(steps, 10);
  assert_string_equal(g_top, "app");
  assert_int_equal(g_depth, 2);
  assert_int_equal(g_app.nevents, 3);
}

/* Covered, then Home: no second Hidden; its tile then: Shown once (R36) */

static void covered_home(void)
{
  ui_home(&g_ui);
}

static void covered_tile(void)
{
  assert_int_equal(host_start(&g_ui.host, NOTES), 0);
}

static void test_centre_covered_home(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, warm_start },
    { 100, warm_connect },
    { 120, warm_open },
    { 200, show_inbox },
    { 300, alt_n },
    { 400, covered_hidden },
    { 450, covered_home },
    { 550, covered_tile },
    { 650, show_inbox },
    { 750, look },
    { 800, NULL },
  };

  mesh_manifest();
  run(steps, 11);
  assert_string_equal(g_top, "app");
  assert_int_equal(g_app.nevents, 3);     /* Welcome, Hidden, Shown */
  assert_int_equal(g_app.events[1].which_kind, PNUT_UI_EVENT_HIDDEN_TAG);
  assert_int_equal(g_app.events[2].which_kind, PNUT_UI_EVENT_SHOWN_TAG);
}

/* Another app opened from the centre, then the centre left: the open app
 * on top again, Shown; the other app's Busy, a screen of the system UI's
 * own, then comes over it: Hidden.  The other app never opens and its
 * Busy goes: Shown (R36).
 */

static void other_open(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  down();
  down();
  down();                                 /* MeshCore's */
  enter();
}

static void other_left(void)
{
  look();
  assert_string_equal(g_top, "app");
  assert_int_equal(g_starts, 2);          /* MeshCore starting */
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_SHOWN_TAG), 1);
  show_inbox();
}

static void other_busy(void)
{
  look();
  assert_string_equal(g_top, "opening");
  assert_string_equal(g_ui.stack[g_ui.depth - 2]->cls->name, "app");
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_HIDDEN_TAG), 2);
}

static void test_centre_other_busy_covers(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, warm_start },
    { 100, warm_connect },
    { 120, warm_open_more },
    { 200, show_inbox },
    { 250, open_posted },
    { 300, alt_n },
    { 400, other_open },
    { 500, back },
    { 600, other_left },
    { 900, other_busy },
    { 1300, look },
    { 1400, NULL },
  };

  ui_times_default(&g_times);
  g_times.opening = 400;                  /* MeshCore's Busy at 800 */
  g_times.open    = 800;                  /* ... stopped at 1200 */
  mesh_manifest();
  run(steps, 12);
  assert_string_equal(g_top, "app");
  assert_int_equal(g_stops, 1);           /* MeshCore, never opened */
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_HIDDEN_TAG), 2);
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_SHOWN_TAG), 2);
}

/* As above, but the open app does not answer its Shown: its own "Waiting
 * for" comes over the other app's Busy.  That Busy then goes from beneath
 * it: only the app's own Busy is over its screen, which covers nothing,
 * so it is told Shown (R36).
 */

static void other_left_silent(void)
{
  look();
  assert_string_equal(g_top, "app");
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_SHOWN_TAG), 1);
}

static void other_under_waiting(void)
{
  look();
  assert_string_equal(g_top, "opening");  /* Waiting for Messages */
  assert_ptr_equal(ui_top(&g_ui)->arg, host_app(&g_ui.host));
  assert_string_equal(g_ui.stack[g_ui.depth - 2]->cls->name, "opening");
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_HIDDEN_TAG), 2);
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_SHOWN_TAG), 1);
}

static void other_gone_under(void)
{
  look();
  assert_string_equal(g_top, "opening");
  assert_ptr_equal(ui_top(&g_ui)->arg, host_app(&g_ui.host));
  assert_string_equal(g_ui.stack[g_ui.depth - 2]->cls->name, "app");
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_HIDDEN_TAG), 2);
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_SHOWN_TAG), 2);
}

static void test_centre_other_busy_goes_under(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, warm_start },
    { 100, warm_connect },
    { 120, warm_open_more },
    { 200, show_inbox },
    { 250, open_posted },
    { 300, alt_n },
    { 400, other_open },
    { 500, back },
    { 600, other_left_silent },
    { 900, other_busy },
    { 1200, other_under_waiting },
    { 1800, other_gone_under },
    { 1900, NULL },
  };

  ui_times_default(&g_times);
  g_times.opening = 400;                  /* MeshCore's Busy at 800 */
  g_times.open    = 1200;                 /* ... stopped at 1600 */
  g_times.busy    = 500;                  /* Waiting for Messages at 1000 */
  mesh_manifest();
  run(steps, 13);
  assert_int_equal(g_stops, 1);           /* MeshCore, never opened */
}

/* An app that cannot be started: the centre stays, the notification
 * too, and a line says so, also after the rows are read again (D3)
 */

static void gone_post(void)
{
  publish_time();
  line(5, GONE, "Gone", "Its app is not there", AT_1352);
  four_lines();
  publish();
}

static void gone_failed(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_int_equal(g_opened, 5);
  assert_int_equal(g_starts, 0);
  assert_int_equal(g_dismissed, 0);
  assert_non_null(strstr(g_rows, "|Gone|Its app is not there|13:52\n"));
  assert_memory_equal(g_rows, "Couldn\xe2\x80\x99t open org.example.gone\n",
                      strlen("Couldn\xe2\x80\x99t open org.example.gone\n"));
  publish();                              /* Read again: the line stays */
}

static void gone_kept(void)
{
  look();
  assert_memory_equal(g_rows, "Couldn\xe2\x80\x99t open org.example.gone\n",
                      strlen("Couldn\xe2\x80\x99t open org.example.gone\n"));
  assert_non_null(strstr(g_rows, "|Gone|Its app is not there|13:52\n"));
}

static void test_centre_open_fails(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, gone_post },
    { 150, alt_n },
    { 300, enter },
    { 500, gone_failed },
    { 700, gone_kept },
    { 800, NULL },
  };

  mesh_manifest();
  run(steps, 6);
}

/* Service states refuses the start later: the centre and the notification
 * stay, and the line says so (R14)
 */

static void late_waiting(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_int_equal(g_starts, 1);
  assert_false(failed_line("Messages"));
}

static void late_failed(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_int_equal(g_dismissed, 0);
  assert_true(failed_line("Messages"));
  assert_non_null(strstr(g_rows, "OL|Ola|Still on for Thursday?|13:52\n"));
}

static void test_centre_open_fails_late(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, open_post },
    { 150, alt_n },
    { 300, enter },
    { 400, late_waiting },
    { 600, late_failed },
    { 700, NULL },
  };

  g_start_fail_first = 150;
  mesh_manifest();
  log_to_file();
  run(steps, 6);
  assert_int_equal(log_back(NOT_OPENED), 1);    /* Logged, once */
}

/* The app never opens: its Busy over the centre, then, past its Open's
 * deadline, stopped, the centre as it was, and the line (R14)
 */

static void never_busy(void)
{
  look();
  assert_string_equal(g_top, "opening");
  assert_string_equal(g_ui.stack[g_ui.depth - 2]->cls->name,
                      "notifications");
  assert_int_equal(g_dismissed, 0);
}

static void test_centre_open_never_opens(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, open_post },
    { 150, alt_n },
    { 300, enter },
    { 500, never_busy },
    { 900, late_failed },
    { 1000, NULL },
  };

  ui_times_default(&g_times);
  g_times.opening = 100;
  g_times.open    = 400;
  mesh_manifest();
  run(steps, 6);
  assert_int_equal(g_stops, 1);
}

/* The centre left before the start fails: the notification simply stays,
 * and a centre opened again has no line (R14, R25)
 */

static void left_failed(void)
{
  look();
  assert_string_equal(g_top, "home");
  assert_int_equal(g_dismissed, 0);
  alt_n();
}

static void left_none(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_false(failed_line("Messages"));
  assert_non_null(strstr(g_rows, "OL|Ola|Still on for Thursday?|13:52\n"));
}

static void test_centre_left_then_fails(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, open_post },
    { 150, alt_n },
    { 300, enter },
    { 400, back },
    { 900, left_failed },
    { 1100, left_none },
    { 1200, NULL },
  };

  g_start_fail_first = 300;
  mesh_manifest();
  log_to_file();
  run(steps, 7);
  assert_int_equal(log_back(NOT_OPENED), 1);    /* Not the owner's */
  assert_int_equal(g_starts, 1);
}

/* The warm app brought back, then Home before it shows its screen: the
 * notification stays, also once the app shows a screen later, for its own
 * tile (R24).  Home is the owner stopping it: nothing logged (R55).
 */

static void home_first(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  ui_home(&g_ui);
}

static void home_then_tile(void)
{
  look();
  assert_string_equal(g_top, "home");
  assert_int_equal(host_start(&g_ui.host, NOTES), 0);
}

static void test_centre_open_home_first(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, warm_start },
    { 100, warm_connect },
    { 120, warm_open },
    { 200, show_inbox },
    { 300, warm_home },
    { 400, alt_n },
    { 500, enter },
    { 600, home_first },
    { 700, home_then_tile },
    { 750, show_inbox },
    { 900, look },
    { 1000, NULL },
  };

  mesh_manifest();
  log_to_file();
  run(steps, 12);
  assert_int_equal(log_back(NOT_OPENED), 0);
  assert_string_equal(g_top, "app");
  assert_int_equal(g_dismissed, 0);
}

/* Home while the app started for a notification is still opening: it is
 * cancelled, which is the owner stopping it, so nothing is logged and the
 * notification stays, with no line in the centre opened again (R55)
 */

static void stopped_none(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_int_equal(g_dismissed, 0);
  assert_false(failed_line("Messages"));
  assert_non_null(strstr(g_rows, "OL|Ola|Still on for Thursday?|13:52\n"));
}

static void home_cold(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_int_equal(g_starts, 1);
  ui_home(&g_ui);
}

static void cold_gone(void)
{
  look();
  assert_string_equal(g_top, "home");
  assert_null(host_app(&g_ui.host));
  assert_int_equal(g_stops, 1);           /* Cancelled */
  alt_n();
}

static void test_centre_open_home_cold(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, open_post },
    { 150, alt_n },
    { 300, enter },
    { 400, home_cold },
    { 500, cold_gone },
    { 700, stopped_none },
    { 800, NULL },
  };

  mesh_manifest();
  log_to_file();
  run(steps, 7);
  assert_int_equal(log_back(NOT_OPENED), 0);
}

/* The centre left while the app started for a notification opens, then
 * another app's tile: the newer tap cancels it, which is the owner
 * stopping it: nothing logged, the notification stays (R55)
 */

static void tap_mesh(void)
{
  look();
  assert_string_equal(g_top, "home");
  strcpy(g_named, MESH);
  assert_int_equal(host_start(&g_ui.host, MESH), 0);
}

static void tapped_cold(void)
{
  assert_int_equal(g_starts, 2);
  assert_string_equal(g_started, MESH);
  assert_int_equal(g_stops, 1);           /* Messages, cancelled */
  alt_n();
}

static void test_centre_open_tile_cold(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, open_post },
    { 150, alt_n },
    { 300, enter },
    { 400, back },
    { 500, tap_mesh },
    { 600, tapped_cold },
    { 800, stopped_none },
    { 900, NULL },
  };

  mesh_manifest();
  log_to_file();
  run(steps, 8);
  assert_int_equal(log_back(NOT_OPENED), 0);
}

/* The app's old task still exits (it crashed: its slot kept until the
 * services topic says the task is gone): Open waits with it, "Opening"
 * over the centre at once, the centre and the notification kept; once
 * the task is gone the app starts with NOTIFIED and the action, and the
 * notification is dismissed once its screen is on top (D3, R14, R24)
 */

static void notes_crashes(void)
{
  pnut_ui_disconnect(&g_app.client);      /* Its task not seen gone */
}

static void waits_busy(void)
{
  look();
  assert_string_equal(g_top, "opening");
  assert_string_equal(g_ui.stack[g_ui.depth - 2]->cls->name,
                      "notifications");
  assert_int_equal(g_starts, 1);          /* Not yet */
  assert_int_equal(g_dismissed, 0);
}

static void notes_exits(void)
{
  task_exits(NOTES);
}

static void waited_connect(void)
{
  assert_int_equal(g_starts, 2);
  assert_string_equal(g_started, NOTES);
  app_connect_unstarted(&g_app);
}

static void waited_open(void)
{
  app_open(&g_app, NULL, 4);
}

static void waited_kept(void)
{
  look();
  assert_string_equal(g_top, "opening");  /* No screen yet */
  assert_int_equal(g_dismissed, 0);
}

static void test_centre_open_waits_task(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, warm_start },
    { 100, warm_connect },
    { 120, warm_open },
    { 200, show_inbox },
    { 250, notes_crashes },
    { 300, open_posted },
    { 400, alt_n },
    { 500, enter },
    { 600, waits_busy },
    { 700, notes_exits },
    { 750, waited_connect },
    { 770, waited_open },
    { 850, waited_kept },
    { 870, show_inbox },
    { 950, look },
    { 1000, NULL },
  };

  mesh_manifest();
  log_to_file();
  run(steps, 16);
  assert_int_equal(log_back(NOT_OPENED), 0);
  assert_int_equal(g_app.events[0].which_kind, PNUT_UI_EVENT_WELCOME_TAG);
  assert_int_equal(g_app.events[0].kind.welcome.reason,
                   PNUT_UI_WELCOME_REASON_NOTIFIED);
  assert_string_equal(g_app.events[0].kind.welcome.action, "open");
  assert_int_equal(g_app.events[0].kind.welcome.notification, 4);
  assert_string_equal(g_top, "app");
  assert_int_equal(g_depth, 2);           /* Home, the app: no centre */
  assert_int_equal(g_dismissed, 4);
}

/* Home, or another app's tile, while the app opened for a notification
 * waits for its old task: the owner stopped it, so nothing is logged,
 * the notification stays with no line, and the app is not started when
 * its old task is gone (R37, R55)
 */

static void waits_home(void)
{
  waits_busy();
  ui_home(&g_ui);
}

static void waits_tile(void)
{
  waits_busy();
  strcpy(g_named, MESH);
  assert_int_equal(host_start(&g_ui.host, MESH), 0);
}

static void waited_given_up(void)
{
  assert_int_equal(g_dismissed, 0);
  ui_home(&g_ui);
  alt_n();
}

static void test_centre_open_waits_home(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, warm_start },
    { 100, warm_connect },
    { 120, warm_open },
    { 200, show_inbox },
    { 250, notes_crashes },
    { 300, open_posted },
    { 400, alt_n },
    { 500, enter },
    { 600, waits_home },
    { 700, notes_exits },
    { 800, waited_given_up },
    { 900, stopped_none },
    { 1000, NULL },
  };

  mesh_manifest();
  log_to_file();
  run(steps, 13);
  assert_int_equal(log_back(NOT_OPENED), 0);
  assert_int_equal(g_starts, 1);
}

static void test_centre_open_waits_tile(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, warm_start },
    { 100, warm_connect },
    { 120, warm_open },
    { 200, show_inbox },
    { 250, notes_crashes },
    { 300, open_posted },
    { 400, alt_n },
    { 500, enter },
    { 600, waits_tile },
    { 700, notes_exits },
    { 800, waited_given_up },
    { 900, stopped_none },
    { 1000, NULL },
  };

  mesh_manifest();
  log_to_file();
  run(steps, 13);
  assert_int_equal(log_back(NOT_OPENED), 0);
  assert_int_equal(g_starts, 2);          /* MeshCore's alone */
  assert_string_equal(g_started, MESH);
}

/* The warm app brought back by its notification, not shown yet, the
 * centre left, then another app's tile: that app starts and, once open,
 * sends the first behind; the owner stopped it with the tap: nothing
 * logged, the notification stays (R55)
 */

static void mesh_connect(void)
{
  app_connect_unstarted(&g_app2);
}

static void mesh_open(void)
{
  app_open(&g_app2, NULL, 8);
}

static void mesh_on_top(void)
{
  assert_int_equal(g_app2.opened, PNUT_STATUS_OK);
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_HIDDEN_TAG), 2);
  alt_n();
}

static void test_centre_open_tile_connects(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, warm_start },
    { 100, warm_connect },
    { 120, warm_open_more },
    { 200, show_inbox },
    { 300, warm_home },
    { 400, alt_n },
    { 500, enter },
    { 600, back },
    { 700, tap_mesh },
    { 750, mesh_connect },
    { 770, mesh_open },
    { 900, mesh_on_top },
    { 1100, stopped_none },
    { 1200, NULL },
  };

  mesh_manifest();
  log_to_file();
  run(steps, 14);
  assert_int_equal(log_back(NOT_OPENED), 0);
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_NOTIFIED_TAG), 1);
}

/* The warm app brought back by its notification while another was open,
 * the centre left, then that other app's tile: it is brought back, the
 * first sent behind; the owner stopped it: nothing logged (R55)
 */

static void tap_notes_first(void)
{
  publish_time();
  assert_int_equal(host_start(&g_ui.host, NOTES), 0);
}

static void mesh_first(void)
{
  look();
  assert_string_equal(g_top, "app");
  strcpy(g_named, MESH);
  assert_int_equal(host_start(&g_ui.host, MESH), 0);
  four_lines();
  publish();
}

static void show_mesh(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = 1;
  strcpy(in.title, "Base camp");
  in.which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  in.content.list.count = 1;
  in.content.list.rows_count = 1;
  in.content.list.rows[0].id = 1;
  strcpy(in.content.list.rows[0].title, "Hut");
  app_send_show(&g_app2, &in);
}

static void mesh_shown(void)
{
  look();
  assert_string_equal(g_top, "app");
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_HIDDEN_TAG), 1);
  alt_n();
}

static void tap_mesh_warm(void)
{
  look();
  assert_string_equal(g_top, "home");
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_NOTIFIED_TAG), 1);
  assert_int_equal(app_events_of(&g_app2, PNUT_UI_EVENT_HIDDEN_TAG), 1);
  assert_int_equal(host_start(&g_ui.host, MESH), 0);
}

static void mesh_back(void)
{
  assert_int_equal(app_events_of(&g_app2, PNUT_UI_EVENT_SHOWN_TAG), 1);
  assert_int_equal(app_events_of(&g_app, PNUT_UI_EVENT_HIDDEN_TAG), 2);
  alt_n();
}

static void test_centre_open_tile_warm(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, tap_notes_first },
    { 100, warm_connect },
    { 120, warm_open_more },
    { 200, show_inbox },
    { 300, mesh_first },
    { 350, mesh_connect },
    { 370, mesh_open },
    { 450, show_mesh },
    { 550, mesh_shown },
    { 650, enter },
    { 750, back },
    { 850, tap_mesh_warm },
    { 950, mesh_back },
    { 1150, stopped_none },
    { 1250, NULL },
  };

  mesh_manifest();
  log_to_file();
  run(steps, 15);
  assert_int_equal(log_back(NOT_OPENED), 0);
}

/* The warm app brought back by its tile, its screen not shown again yet,
 * when its notification is opened: dismissed once it shows its screen
 */

static void tile_back(void)
{
  look();
  assert_string_equal(g_top, "home");
  assert_int_equal(host_start(&g_ui.host, NOTES), 0);
}

static void test_centre_open_after_tile(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, warm_start },
    { 100, warm_connect },
    { 120, warm_open },
    { 200, show_inbox },
    { 300, warm_home },
    { 400, tile_back },
    { 450, alt_n },
    { 550, enter },
    { 650, open_waits },
    { 700, show_inbox },
    { 850, look },
    { 900, NULL },
  };

  mesh_manifest();
  run(steps, 12);
  assert_string_equal(g_top, "app");
  assert_int_equal(g_dismissed, 4);
}

/* Open again on another app's notification while the first app opens:
 * the first is cancelled for it, which is no failure to show
 */

static void newer_open(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_int_equal(g_starts, 1);
  down();
  down();
  down();                                 /* MeshCore's */
  enter();
}

static void newer_shown(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_int_equal(g_opened, 1);
  assert_int_equal(g_starts, 2);
  assert_string_equal(g_started, MESH);
  assert_int_equal(g_stops, 1);           /* Messages, cancelled */
  assert_false(failed_line("Messages"));
  assert_int_equal(g_dismissed, 0);
}

static void test_centre_open_newer_wins(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, open_post },
    { 150, alt_n },
    { 300, enter },
    { 400, newer_open },
    { 600, newer_shown },
    { 700, NULL },
  };

  mesh_manifest();
  run(steps, 6);
}

/* Open again on another app's notification that is refused at the call,
 * while the first app opens: the first still opens, and its notification
 * is dismissed once its screen is on top (R24)
 */

static void other_open_first(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  down();                                 /* Ola's */
  enter();
}

static void other_open_refused(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_int_equal(g_opened, 4);
  assert_int_equal(g_starts, 1);
  key('w', false);                        /* The Gone app's */
  enter();
}

static void other_refused_shown(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_int_equal(g_opened, 5);
  assert_int_equal(g_starts, 1);
  assert_int_equal(g_stops, 0);           /* Messages still opens */
  assert_true(failed_line("org.example.gone"));
  app_connect_unstarted(&g_app);
}

static void other_first_on_top(void)
{
  look();
  assert_string_equal(g_top, "app");
  assert_int_equal(g_depth, 2);           /* Home, the app: no centre */
  assert_int_equal(g_dismissed, 4);
}

static void test_centre_open_other_refused(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, gone_post },
    { 150, alt_n },
    { 300, other_open_first },
    { 400, other_open_refused },
    { 500, other_refused_shown },
    { 520, open_open },
    { 600, show_inbox },
    { 750, other_first_on_top },
    { 800, NULL },
  };

  mesh_manifest();
  run(steps, 9);
  assert_int_equal(g_app.events[0].kind.welcome.notification, 4);
}

/* Open again on another notification of the app still opening: it waits
 * for the same app, now with that notification, which is dismissed once
 * the app's screen is on top (R24)
 */

static void same_open_again(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_int_equal(g_opened, 4);
  assert_int_equal(g_starts, 1);
  down();                                 /* Tomek's */
  enter();
}

static void same_waits(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_int_equal(g_opened, 3);
  assert_int_equal(g_starts, 1);          /* Not started again */
  assert_int_equal(g_dismissed, 0);
  assert_false(failed_line("Messages"));
  assert_non_null(strstr(g_rows, "|Tomek|Invoice 09/2026 attached|"));
  app_connect_unstarted(&g_app);
}

static void same_on_top(void)
{
  look();
  assert_string_equal(g_top, "app");
  assert_int_equal(g_depth, 2);
  assert_int_equal(g_dismissed, 3);
}

static void test_centre_open_while_opening(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, open_post },
    { 150, alt_n },
    { 300, enter },
    { 400, same_open_again },
    { 500, same_waits },
    { 520, open_open },
    { 600, show_inbox },
    { 750, same_on_top },
    { 800, NULL },
  };

  mesh_manifest();
  run(steps, 9);
  assert_int_equal(g_app.events[0].kind.welcome.notification, 3);
  assert_int_equal(g_app.events[0].kind.welcome.action_data.bytes[0], 3);
}

/* The open app taken off as it is told Notified (HOST_EVENTS of its
 * events waiting, no credit given, Hidden and Shown among them): the
 * notification stays, and the line
 */

static void off_open(void)
{
  app_open(&g_app, NULL, 0);
}

static void off_flood(void)
{
  pnut_ui_event_t ev;
  int i;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = 1;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_MIDDLE;
  for (i = 0; i < HOST_EVENTS - 3; i++)  /* Its Welcome waits too, and
                                          * Hidden, Shown to come */
    {
      assert_int_equal(host_event(&g_ui.host, &ev), 0);
    }

  four_lines();
  publish();
}

static void off_centre(void)
{
  look();
  assert_string_equal(g_top, "app");
  assert_int_equal(g_app.ended, -1);
  alt_n();
}

static void off_failed(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_int_equal(g_opened, 4);
  assert_int_equal(g_app.ended, PNUT_STATUS_BUSY);
  assert_null(host_app(&g_ui.host));
  assert_int_equal(g_dismissed, 0);
  assert_true(failed_line("Messages"));
  assert_non_null(strstr(g_rows, "OL|Ola|Still on for Thursday?|13:52\n"));
}

static void test_centre_open_taken_off(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, warm_start },
    { 100, warm_connect },
    { 120, off_open },
    { 200, show_inbox },
    { 250, off_flood },
    { 350, off_centre },
    { 500, enter },
    { 650, off_failed },
    { 700, NULL },
  };

  mesh_manifest();
  run(steps, 9);
  assert_int_equal(g_starts, 1);
}

/* The open app taken off as it is told Hidden under the centre, or Shown
 * as the centre goes (HOST_EVENTS of its events waiting, no credit
 * given): the stack stays whole, the centre or Home on top (R36)
 */

static void off_fill(int n)
{
  pnut_ui_event_t ev;
  int i;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = 1;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_MIDDLE;
  for (i = 0; i < n; i++)
    {
      assert_int_equal(host_event(&g_ui.host, &ev), 0);
    }
}

static void off_full(void)
{
  off_fill(HOST_EVENTS - 1);              /* Its Welcome waits too */
}

static void off_all_but_one(void)
{
  off_fill(HOST_EVENTS - 2);              /* Room for Hidden alone */
}

static void off_gone(void)
{
  look();
  assert_int_equal(g_app.ended, PNUT_STATUS_BUSY);
  assert_null(host_app(&g_ui.host));
}

static void test_centre_cover_takes_off(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, warm_start },
    { 100, warm_connect },
    { 120, off_open },
    { 200, show_inbox },
    { 250, off_full },
    { 350, alt_n },
    { 500, off_gone },
    { 600, NULL },
  };

  mesh_manifest();
  run(steps, 8);
  assert_string_equal(g_top, "notifications");
  assert_int_equal(g_depth, 2);           /* Home, the centre */
}

static void off_covered(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_non_null(host_app(&g_ui.host));  /* Hidden fitted */
  assert_true(host_app(&g_ui.host)->hidden);
}

static void test_centre_uncover_takes_off(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, warm_start },
    { 100, warm_connect },
    { 120, off_open },
    { 200, show_inbox },
    { 250, off_all_but_one },
    { 350, alt_n },
    { 450, off_covered },
    { 460, back },
    { 600, off_gone },
    { 700, NULL },
  };

  mesh_manifest();
  run(steps, 10);
  assert_string_equal(g_top, "home");
  assert_int_equal(g_depth, 1);
}

/* The app connected but slow: its Busy over the centre, Back on it stops
 * the app; the centre as it was, with no line: the owner stopped it, the
 * notification simply stays (R37)
 */

static void cancel_busy(void)
{
  look();
  assert_string_equal(g_top, "opening");
  back();
}

static void cancel_failed(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_int_equal(g_dismissed, 0);
  assert_false(failed_line("Messages"));
  assert_non_null(strstr(g_rows, "OL|Ola|Still on for Thursday?|13:52\n"));
}

static void test_centre_open_cancelled(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, open_post },
    { 150, alt_n },
    { 300, enter },
    { 400, open_connect },
    { 420, open_open },
    { 1100, cancel_busy },
    { 1300, cancel_failed },
    { 1400, NULL },
  };

  mesh_manifest();
  run(steps, 8);
  assert_int_equal(g_app.events[g_app.nevents - 1].which_kind,
                   PNUT_UI_EVENT_STOP_TAG);
}

/* A warm app brought back by its notification that does not answer
 * Shown: "Waiting for Messages…" over the centre, its Cancel closes the
 * app; "Messages isn't responding", its Close closes it.  The owner
 * stopped it: no line, the notification stays (R37).
 */

#define T_BUSY     200
#define T_HUNG     400

static void soft_right(void)
{
  key(KEYMAP_F3, true);
}

static void slow_waiting(void)
{
  look();
  assert_string_equal(g_top, "opening");
  assert_non_null(host_app(&g_ui.host));
  assert_int_equal(host_app(&g_ui.host)->wait, HOST_WAIT_WAITING);
  soft_right();
}

static void slow_hung(void)
{
  look();
  assert_string_equal(g_top, "opening");
  assert_non_null(host_app(&g_ui.host));
  assert_int_equal(host_app(&g_ui.host)->wait, HOST_WAIT_HUNG);
  soft_right();
}

static void slow_stopped(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_null(host_app(&g_ui.host));
  assert_int_equal(g_dismissed, 0);
  assert_false(failed_line("Messages"));
  assert_non_null(strstr(g_rows, "OL|Ola|Still on for Thursday?|13:52\n"));
}

static void slow_open(void)
{
  app_open(&g_app, NULL, 8);              /* Room for Stop at the end */
}

static void slow_times(void)
{
  ui_times_default(&g_times);
  g_times.busy = T_BUSY;
  g_times.hung = T_HUNG;
}

/* The answer is owed from the Enter: Waiting at 500 + T_BUSY, not
 * responding at 500 + T_HUNG.  Waiting is looked at halfway between.
 */

static void test_centre_open_waiting_cancelled(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, warm_start },
    { 100, warm_connect },
    { 120, slow_open },
    { 200, show_inbox },
    { 300, warm_home },
    { 400, alt_n },
    { 500, enter },
    { 600 + T_BUSY, slow_waiting },
    { 700 + T_BUSY, slow_stopped },
    { 800 + T_BUSY, NULL },
  };

  slow_times();
  mesh_manifest();
  run(steps, 10);
  assert_int_equal(g_app.events[g_app.nevents - 1].which_kind,
                   PNUT_UI_EVENT_STOP_TAG);
}

static void test_centre_open_hung_closed(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, warm_start },
    { 100, warm_connect },
    { 120, slow_open },
    { 200, show_inbox },
    { 300, warm_home },
    { 400, alt_n },
    { 500, enter },
    { 700 + T_BUSY + T_HUNG, slow_hung },
    { 800 + T_BUSY + T_HUNG, slow_stopped },
    { 900 + T_BUSY + T_HUNG, NULL },
  };

  slow_times();
  mesh_manifest();
  run(steps, 10);
  assert_int_equal(g_app.events[g_app.nevents - 1].which_kind,
                   PNUT_UI_EVENT_STOP_TAG);
}

/* The line goes with its notification: dismissed with X, no line (R25) */

static void failed_x(void)
{
  look();
  assert_true(failed_line("org.example.gone"));
  x();                                    /* The one that failed */
}

static void failed_x_gone(void)
{
  look();
  assert_int_equal(g_dismissed, 5);
  assert_false(failed_line("org.example.gone"));
  assert_null(strstr(g_rows, "|Gone|"));
  assert_non_null(strstr(g_rows, "|Ola|Still on for Thursday?|13:52\n"));
}

static void test_centre_failed_line_dismissed(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, gone_post },
    { 150, alt_n },
    { 300, enter },
    { 500, failed_x },
    { 700, failed_x_gone },
    { 800, NULL },
  };

  mesh_manifest();
  run(steps, 6);
}

/* The line goes when Open is tried again, while that Open waits for its
 * app (R25)
 */

static void again_failed(void)
{
  look();
  assert_true(failed_line("org.example.gone"));
  down();                                 /* Ola's */
  enter();
}

static void again_waiting(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_int_equal(g_opened, 4);
  assert_int_equal(g_starts, 1);
  assert_false(failed_line("org.example.gone"));
  assert_non_null(strstr(g_rows, "|Gone|Its app is not there|13:52\n"));
  assert_non_null(strstr(g_rows, "|Ola|Still on for Thursday?|13:52\n"));
}

static void test_centre_failed_line_tried_again(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, gone_post },
    { 150, alt_n },
    { 300, enter },
    { 500, again_failed },
    { 700, again_waiting },
    { 800, NULL },
  };

  mesh_manifest();
  run(steps, 6);
}

/* Whether a label under obj shows text */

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

/* The second action, from Options: its label first; called as Open is */

static void extra_options(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  down();
  options();
}

static void extra_listed(void)
{
  assert_true(ui_options_open(&g_ui));
  assert_int_equal(g_ui.options.count, 3);
  assert_true(shown_in(g_ui.options.rows[0], "Reply"));
  assert_true(shown_in(g_ui.options.rows[1], UI_T_CLEAR_ALL));
  assert_true(shown_in(g_ui.options.rows[2], UI_T_HISTORY));
}

static void test_centre_extra_action(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, open_post },
    { 150, alt_n },
    { 300, extra_options },
    { 350, extra_listed },
    { 400, enter },
    { 500, NULL },
  };

  mesh_manifest();
  run(steps, 6);
  assert_int_equal(g_opened, 3);
  assert_true(g_opened_extra);
  assert_int_equal(g_starts, 1);
  assert_string_equal(g_started, NOTES);
}

/* X dismisses the focused one: the centre reads again */

static void x_shown(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  x();
}

static void test_centre_x_dismisses(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, open_post },
    { 150, alt_n },
    { 300, x_shown },
    { 500, look },
    { 600, NULL },
  };

  mesh_manifest();
  run(steps, 5);
  assert_int_equal(g_dismissed, 4);
  assert_string_equal(g_rows,
                      "# MESSAGES \xc2\xb7 2\n"
                      "TK|Tomek|Invoice 09/2026 attached|12:10\n"
                      "BK|Bank|" UI_ICON_LOCK " Private notification|11:03\n"
                      "# MESHCORE \xc2\xb7 1\n"
                      UI_ICON_LORA "|Base camp|Reached the hut, all fine|"
                      "10:40\n");
}

/* Options → Clear all: none left but an ongoing one */

static void clear_options(void)
{
  options();
}

static void clear_shown(void)
{
  look();
  save("notifications-empty");
}

static void test_centre_clear_all(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, open_post },
    { 150, alt_n },
    { 300, clear_options },
    { 400, enter },                       /* Clear all: no second action */
    { 600, clear_shown },
    { 700, NULL },
  };

  mesh_manifest();
  run(steps, 6);
  assert_int_equal(g_clears, 1);
  assert_string_equal(g_rows, "No notifications\n");
}

/* Options → History: the dismissed ones, newest first, read only */

static void history_post(void)
{
  publish_time();
  four_lines();
  take(3);
  take(1);
  publish();
}

static void history_options(void)
{
  options();
  down();                                 /* History, under Clear all */
}

static void history_shown(void)
{
  look();
  save("history");
  enter();                                /* Read only: nothing */
}

static void test_history_lists(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, history_post },
    { 150, alt_n },
    { 300, history_options },
    { 350, enter },
    { 500, history_shown },
    { 600, look },
    { 700, NULL },
  };

  mesh_manifest();
  run(steps, 7);
  assert_string_equal(g_top, "history");
  assert_int_equal(g_opened, 0);
  assert_string_equal(g_rows,
                      "TK|Tomek|Invoice 09/2026 attached|12:10\n"
                      UI_ICON_LORA "|Base camp|Reached the hut, all fine|"
                      "10:40\n");
}

/* History › Options › Clear history, once confirmed: none left; kept if
 * not (D9)
 */

static void history_clear_options(void)
{
  look();
  assert_string_equal(g_top, "history");
  options();
}

static void history_clear_listed(void)
{
  assert_true(ui_options_open(&g_ui));
  assert_int_equal(g_ui.options.count, 1);
  assert_true(shown_in(g_ui.options.rows[0], UI_T_CLEAR_HISTORY));
  enter();
}

static void history_clear_asked(void)
{
  assert_true(ui_options_open(&g_ui));
  assert_int_equal(g_ui.options.count, 2);
  assert_true(shown_in(g_ui.options.rows[0], UI_T_CLEAR_HISTORY_YES));
  assert_true(shown_in(g_ui.options.rows[1], UI_T_KEEP));
}

static void history_clear_keep(void)
{
  history_clear_asked();
  down();
  enter();
}

static void history_clear_kept(void)
{
  look();
  assert_int_equal(g_hclears, 0);
  assert_string_equal(g_rows,
                      "TK|Tomek|Invoice 09/2026 attached|12:10\n"
                      UI_ICON_LORA "|Base camp|Reached the hut, all fine|"
                      "10:40\n");
  options();
}

static void history_clear_yes(void)
{
  history_clear_asked();
  enter();
}

static void history_cleared(void)
{
  look();
  assert_int_equal(g_hclears, 1);
  assert_string_equal(g_top, "history");
  assert_string_equal(g_rows, "No notifications\n");
}

static void test_history_clear(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, history_post },
    { 150, alt_n },
    { 300, history_options },
    { 350, enter },
    { 500, history_clear_options },
    { 550, history_clear_listed },
    { 600, history_clear_keep },
    { 800, history_clear_kept },
    { 850, history_clear_listed },
    { 900, history_clear_yes },
    { 1100, history_cleared },
    { 1200, NULL },
  };

  mesh_manifest();
  run(steps, 12);
}

/* A long history: its newest first, older ones read as the focus comes
 * near the end, every one in the end
 */

static int rows_shown(void)
{
  int n = 0;
  FAR const char *p;

  look();
  for (p = g_rows; (p = strchr(p, '\n')) != NULL; p++)
    {
      n++;
    }

  return n;
}

static void long_history(void)
{
  int i;

  publish_time();
  g_hcount = 45;
  for (i = 0; i < 45; i++)
    {
      memset(&g_hist[i], 0, sizeof(g_hist[i]));
      g_hist[i].id = 100 - i;
      strcpy(g_hist[i].app, MESH);
      snprintf(g_hist[i].title, sizeof(g_hist[i].title), "Old %d", i);
      g_hist[i].level = NORMAL;
    }

  publish();
  ui_push(&g_ui, &g_scr_history, NULL);
}

static void long_down(void)
{
  int i;

  for (i = 0; i < 25; i++)
    {
      down();
    }
}

static void long_first(void)
{
  assert_int_equal(rows_shown(), 20);
  assert_string_equal(g_top, "history");
  long_down();                            /* To the end, the next read */
}

static void long_second(void)
{
  assert_int_equal(rows_shown(), 40);
  long_down();
}

static void long_all(void)
{
  assert_int_equal(rows_shown(), 45);
  assert_non_null(strstr(g_rows, "|Old 44|"));
}

static void test_history_pages(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, long_history },
    { 300, long_first },
    { 600, long_second },
    { 900, long_all },
    { 1000, NULL },
  };

  mesh_manifest();
  run(steps, 5);
}

/* Notifications started again under the centre: its rows read afresh;
 * a row gone meanwhile, opened, starts nothing (Notifications answers
 * NOTFOUND), and the rows are read again
 */

static void restarted(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  g_version = 0;
  g_count = 0;
  line(11, NOTES, "Kasia", "After the restart", AT_1352);
  publish();
}

static void restarted_shown(void)
{
  look();
  assert_string_equal(g_rows,
                      "# MESSAGES \xc2\xb7 1\n"
                      UI_ICON_MESSAGES "|Kasia|After the restart|13:52\n");

  /* Gone without a word: the row opened is no longer there */

  g_count = 0;
  line(21, NOTES, "Piotr", "Newer still", AT_1352);
}

static void restarted_after(void)
{
  look();
  assert_int_equal(g_opened, 11);
  assert_int_equal(g_starts, 0);
  assert_string_equal(g_top, "notifications");
  assert_string_equal(g_rows,
                      "# MESSAGES \xc2\xb7 1\n"
                      UI_ICON_MESSAGES "|Piotr|Newer still|13:52\n");
}

static void test_centre_service_restarts(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, open_post },
    { 150, alt_n },
    { 300, restarted },
    { 500, restarted_shown },
    { 550, enter },
    { 750, restarted_after },
    { 800, NULL },
  };

  mesh_manifest();
  run(steps, 7);
}

/* The history read on while its cursor went (the oldest expired):
 * Notifications starts again from the newest, which is not added twice
 */

static void gone_cursor(void)
{
  assert_int_equal(rows_shown(), 20);
  g_hcount = 19;                          /* The 20th shown and older gone */
  long_down();
}

static void gone_cursor_once(void)
{
  assert_int_equal(rows_shown(), 20);
  assert_non_null(strstr(g_rows, "|Old 0|"));
  assert_null(strstr(strstr(g_rows, "|Old 0|") + 1, "|Old 0|"));
}

static void test_history_cursor_gone(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, long_history },
    { 300, gone_cursor },
    { 600, gone_cursor_once },
    { 700, NULL },
  };

  mesh_manifest();
  run(steps, 4);
}

/* A page that cannot be asked for in the middle of reading older ones
 * (Notifications gone): those read so far are added, not dropped
 */

static void refused_more(void)
{
  assert_int_equal(rows_shown(), 20);
  g_close_at = g_hcalls + 1;
  long_down();
}

static void refused_kept(void)
{
  assert_true(g_closed);
  assert_int_equal(rows_shown(), 24);
  assert_non_null(strstr(g_rows, "|Old 23|"));
}

static void test_history_page_refused(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, long_history },
    { 300, refused_more },
    { 600, refused_kept },
    { 700, NULL },
  };

  mesh_manifest();
  run(steps, 4);
}

/* Alt+N opens it, never while a text field has the keys; a tap on the
 * header too
 */

static void typing_on(void)
{
  publish_time();
  ui_typing(ui_top(&g_ui), true);
}

static void typing_alt_n(void)
{
  alt_n();
  look();
  assert_string_equal(g_top, "home");
  ui_typing(ui_top(&g_ui), false);
}

static void typing_off_alt_n(void)
{
  alt_n();
}

static void typing_back(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_string_equal(g_rows, "No notifications\n");
  key(KEYMAP_BACKSPACE, true);
}

static void header_tap(void)
{
  look();
  assert_string_equal(g_top, "home");
  tap(120, 10);
}

static void test_alt_n_opens_not_while_typing(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, typing_on },
    { 150, typing_alt_n },
    { 250, typing_off_alt_n },
    { 400, typing_back },
    { 500, header_tap },
    { 650, look },
    { 700, NULL },
  };

  run(steps, 7);
  assert_string_equal(g_top, "notifications");
}

/* Alt+N or a tap on the header from the history: back to the centre
 * under it, not a second centre (D4)
 */

static void history_alt_n(void)
{
  look();
  assert_string_equal(g_top, "history");
  alt_n();
}

static void history_back_to_centre(void)
{
  look();
  assert_string_equal(g_top, "notifications");
  assert_int_equal(g_ui.depth, 2);
  ui_push(&g_ui, &g_scr_history, NULL);
}

static void history_tap(void)
{
  look();
  assert_string_equal(g_top, "history");
  tap(120, 10);
}

static void test_alt_n_history_to_centre(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, history_post },
    { 150, alt_n },
    { 300, history_options },
    { 350, enter },
    { 500, history_alt_n },
    { 650, history_back_to_centre },
    { 800, history_tap },
    { 950, history_back_to_centre },
    { 1000, NULL },
  };

  mesh_manifest();
  run(steps, 9);
}

/* Over the SIM PIN screen neither does anything (D4) */

static void pin_asks(void)
{
  publish_sim(PNUT_TELEPHONY_INFO_SIM_NEEDS_PIN);
}

static void pin_tap(void)
{
  look();
  assert_string_equal(g_top, "pin");
  tap(120, 10);
}

static void pin_alt_n(void)
{
  look();
  assert_string_equal(g_top, "pin");
  alt_n();
}

static void pin_kept(void)
{
  look();
  assert_string_equal(g_top, "pin");
}

static void test_alt_n_not_over_pin(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, pin_asks },
    { 200, pin_tap },
    { 350, pin_alt_n },
    { 500, pin_kept },
    { 600, NULL },
  };

  run(steps, 5);
}

static int setup(void **state)
{
  fake_setup(state);
  g_before = centre_before;
  g_after = centre_after;
  g_notifications = "notifications";
  g_count = 0;
  g_hcount = 0;
  g_version = 0;
  g_lists = 0;
  g_dismissed = 0;
  g_clears = 0;
  g_hclears = 0;
  g_hcalls = 0;
  g_close_at = 0;
  g_closed = false;
  g_opened = 0;
  g_opened_extra = false;
  g_typing = false;
  g_rows[0] = '\0';
  g_top[0] = '\0';
  return 0;
}

static int teardown(void **state)
{
  return fake_teardown(state);
}

static int log_teardown(void **state)
{
  log_back("");
  return teardown(state);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_centre_grouped, setup, teardown),
    cmocka_unit_test_setup_teardown(test_centre_days, setup, teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_starts_app, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_brings_back, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_app_notified, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_app_unshown, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_shell_hides, setup,
                                    log_teardown),
    cmocka_unit_test_setup_teardown(test_centre_covers_app, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_covered_home, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_other_busy_covers, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_other_busy_goes_under, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_extra_action, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_fails, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_fails_late, setup,
                                    log_teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_never_opens, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_left_then_fails, setup,
                                    log_teardown),
    cmocka_unit_test_setup_teardown(test_centre_failed_line_tried_again,
                                    setup, teardown),
    cmocka_unit_test_setup_teardown(test_centre_failed_line_dismissed,
                                    setup, teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_home_first, setup,
                                    log_teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_home_cold, setup,
                                    log_teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_tile_cold, setup,
                                    log_teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_tile_connects, setup,
                                    log_teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_waits_task, setup,
                                    log_teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_waits_home, setup,
                                    log_teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_waits_tile, setup,
                                    log_teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_tile_warm, setup,
                                    log_teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_after_tile, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_newer_wins, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_other_refused, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_while_opening, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_taken_off, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_cancelled, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_cover_takes_off, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_uncover_takes_off, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_waiting_cancelled,
                                    setup, teardown),
    cmocka_unit_test_setup_teardown(test_centre_open_hung_closed, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_x_dismisses, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_clear_all, setup, teardown),
    cmocka_unit_test_setup_teardown(test_history_lists, setup, teardown),
    cmocka_unit_test_setup_teardown(test_history_pages, setup, teardown),
    cmocka_unit_test_setup_teardown(test_history_clear, setup, teardown),
    cmocka_unit_test_setup_teardown(test_history_cursor_gone, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_history_page_refused, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_centre_service_restarts, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_alt_n_opens_not_while_typing,
                                    setup, teardown),
    cmocka_unit_test_setup_teardown(test_alt_n_history_to_centre, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_alt_n_not_over_pin, setup,
                                    teardown),
  };

  return cmocka_run_group_tests_name("ui_centre", tests, NULL, NULL);
}
