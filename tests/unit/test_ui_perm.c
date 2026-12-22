/****************************************************************************
 * pnut-os/tests/unit/test_ui_perm.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The system UI's own permission sheets (perm.c; RFC 0019, RFC 0015, RFC
 * 0035): an app asks with Ask, the sheet comes over its screen, the
 * owner's answer comes back as Permission and is kept in a file; Back
 * keeps nothing; an answer kept is given at once; a permission the
 * manifest does not name is refused; an app not open is not asked; a
 * sheet waits for the app's own options and its own sheet, and takes no
 * key while it is new; a second task of the app's changes nothing; the
 * hosts cut to what fits.  A fake app and a fake Service states on one
 * loop with the ui module.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include "blocks.h"
#include "keymap.h"
#include "perm.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NOTES      FAKE_NOTES
#define INBOX      1
#define SHEET      2
#define OTHER      "org.example.other"

#define ASK        PNUT_UI_ANSWER_UI_ANSWER_ASK
#define ALLOWED    PNUT_UI_ANSWER_UI_ANSWER_ALLOWED
#define DENIED     PNUT_UI_ANSWER_UI_ANSWER_DENIED
#define INTERNET   PNUT_UI_PERMISSION_KIND_UI_PERMISSION_INTERNET
#define LOCATION   PNUT_UI_PERMISSION_KIND_UI_PERMISSION_LOCATION

/* A question takes no input before (ms): the glass's time beside it */

#define ARMED      50

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* Ask's answers: how many, the last one's status, error code and answer */

static int g_asks;
static int g_ask_status;
static uint32_t g_ask_code;
static int g_ask_answer;
static bool g_ask_coming;

/* The permissions' file of a run */

static char g_file[128];

/* Another app's template */

static const int g_list = PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST;

/* What a step saw */

static bool g_sheet_seen;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The app's manifest: hosts of hostlen characters (0: two short ones),
 * approximate location or not
 */

static void manifest_perms(int nhosts, int hostlen, bool location,
                           FAR const char *any)
{
  static pnut_app_manifest_t m;
  static uint8_t buf[PNUT_APP_MANIFEST_SIZE];
  pb_ostream_t out = pb_ostream_from_buffer(buf, sizeof(buf));
  char path[160];
  FILE *f;
  int i;

  memset(&m, 0, sizeof(m));
  strcpy(m.icon, "notes");
  strcpy(m.name, "Notes");
  m.templates_count = 3;
  m.templates[0] = PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST;
  m.templates[1] = PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM;
  m.templates[2] = PNUT_UI_TEMPLATE_UI_TEMPLATE_BUSY;
  if (nhosts > 0)
    {
      m.has_internet = true;
      strcpy(m.internet.reason, "Syncs your notes.");
      m.internet.hosts_count = nhosts;
      for (i = 0; i < nhosts; i++)
        {
          if (hostlen == 0)
            {
              strcpy(m.internet.hosts[i], i == 0 ? "sync.example.com" :
                                                   "files.example.org");
            }
          else
            {
              /* "a1aaaa...aaa.example.com", hostlen long */

              memset(m.internet.hosts[i], 'a', hostlen - 12);
              m.internet.hosts[i][1] = '1' + i;
              strcpy(&m.internet.hosts[i][hostlen - 12], ".example.com");
            }
        }

      if (any != NULL)
        {
          strcpy(m.internet.hosts[nhosts - 1], any);
        }
    }

  if (location)
    {
      m.has_location = true;
      strcpy(m.location.approximate, "Notes where you wrote them.");
    }

  assert_true(pb_encode(&out, PNUT_APP_MANIFEST_FIELDS, &m));
  snprintf(path, sizeof(path), "%s/%s.manifest", g_apps, NOTES);
  f = fopen(path, "wb");
  assert_non_null(f);
  assert_int_equal(fwrite(buf, 1, out.bytes_written, f),
                   out.bytes_written);
  fclose(f);
}

static void connect_app(void)
{
  app_connect(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, NULL, 8);
}

static void show_inbox(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = INBOX;
  strcpy(in.title, "Inbox");
  in.options_count = 1;
  in.options[0].id = 1;
  strcpy(in.options[0].label, "Sync now");
  strcpy(in.options[0].letter, "x");
  in.which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  in.content.list.count = 1;
  in.content.list.rows_count = 1;
  in.content.list.rows[0].id = 1;
  strcpy(in.content.list.rows[0].title, "Shopping");
  app_send_show(&g_app, &in);
}

/* The app's own sheets: "Sync now?", Sync or Cancel; or a Busy */

static void show_confirm(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = SHEET;
  in.sheet  = true;
  in.which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  strcpy(in.content.confirm.question, "Sync now?");
  strcpy(in.content.confirm.detail, "Over Wi-Fi.");
  strcpy(in.content.confirm.confirm, "Sync");
  app_send_show(&g_app, &in);
}

static void show_busy(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = SHEET;
  in.sheet  = true;
  in.which_content = PNUT_UI_SHOW_REQUEST_BUSY_TAG;
  strcpy(in.content.busy.heading, "Syncing");
  app_send_show(&g_app, &in);
}

static void asked(FAR struct pnut_ui_client_s *client, int status,
                  FAR const pnut_ui_ask_reply_t *out,
                  FAR const pnut_error_t *err, FAR void *arg)
{
  g_asks++;
  g_ask_status = status;
  g_ask_code = err != NULL ? err->code : 0;
  g_ask_answer = out != NULL ? (int)out->answer : -1;
  g_ask_coming = out != NULL && out->coming;
}

static void ask(int kind)
{
  pnut_ui_ask_request_t in;

  memset(&in, 0, sizeof(in));
  in.kind = kind;
  assert_int_equal(pnut_ui_ask(&g_app.client, &in, 3000, asked, NULL), 0);
}

static void ask_internet(void)
{
  ask(INTERNET);
}

static void ask_location(void)
{
  ask(LOCATION);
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

static bool sheet(FAR const char *title)
{
  return ui_options_open(&g_ui) && shown_in(g_ui.options.box, title);
}

/* The app's Permission events: how many, the last one */

static int permissions(FAR const pnut_ui_permission_t **last)
{
  int n = 0;
  int i;

  *last = NULL;
  for (i = 0; i < g_app.nevents; i++)
    {
      if (g_app.events[i].which_kind == PNUT_UI_EVENT_PERMISSION_TAG)
        {
          *last = &g_app.events[i].kind.permission;
          n++;
        }
    }

  return n;
}

static void read_file(FAR char *buf, size_t size)
{
  FILE *f = fopen(g_file, "r");
  size_t n;

  buf[0] = '\0';
  if (f != NULL)
    {
      n = fread(buf, 1, size - 1, f);
      buf[n] = '\0';
      fclose(f);
    }
}

static int setup(void **state)
{
  fake_setup(state);
  snprintf(g_file, sizeof(g_file), "%s/lib/permissions", g_dir);
  g_perms = g_file;
  g_question_armed = ARMED;
  g_asks = 0;
  g_ask_status = -1;
  g_ask_code = 0;
  g_ask_answer = -1;
  g_ask_coming = false;
  g_sheet_seen = false;
  manifest_perms(2, 0, true, NULL);
  return 0;
}

static int teardown(void **state)
{
  return fake_teardown(state);
}

/****************************************************************************
 * Name: test_perm_internet_allowed
 *
 * Description:
 *   Not asked yet: Ask answers ASK, and the Internet sheet comes over the
 *   app's screen, laid out as the notifications' is: PERMISSION, "Notes
 *   wants the internet", the app's reason, its hosts, each in one piece
 *   (none broken at a dot), the notice that the
 *   connection is not encrypted, Allow (Y) and Don't allow (N).  Y: the
 *   app is told ALLOWED, the answer kept and written; asked again,
 *   ALLOWED at once, no sheet, nothing more told.
 ****************************************************************************/

static void net_asked(void)
{
  assert_int_equal(g_asks, 1);
  assert_int_equal(g_ask_status, PNUT_STATUS_OK);
  assert_int_equal(g_ask_answer, ASK);
  assert_true(g_ask_coming);
}

static void net_sheet(void)
{
  assert_true(sheet("Notes wants the internet"));
  assert_true(shown_in(g_ui.options.box, "PERMISSION"));
  assert_true(shown_in(g_ui.options.box,
                       "Syncs your notes.\n"
                       "Only sync.example.com,\n"
                       "files.example.org.\n"
                       "Not encrypted: your network can see it."));
  assert_int_equal(g_ui.options.count, 2);
  assert_true(shown_in(g_ui.options.rows[0], "Allow"));
  assert_true(shown_in(g_ui.options.rows[0], "Y"));
  assert_true(shown_in(g_ui.options.rows[1], "Don\xe2\x80\x99t allow"));
  assert_true(shown_in(g_ui.options.rows[1], "N"));
  save("perm-internet");
}

static void key_y(void)
{
  key('y', false);
}

static void key_n(void)
{
  key('n', false);
}

static void key_back(void)
{
  key(KEYMAP_BACKSPACE, true);
}

static void net_allowed(void)
{
  FAR const pnut_ui_permission_t *p;
  char buf[128];

  assert_false(ui_options_open(&g_ui));
  assert_int_equal(permissions(&p), 1);
  assert_int_equal(p->kind, INTERNET);
  assert_int_equal(p->answer, ALLOWED);
  assert_int_equal(perm_answer(&g_ui.perm, NOTES, INTERNET), ALLOWED);
  assert_int_equal(perm_answer(&g_ui.perm, NOTES, LOCATION), ASK);
  read_file(buf, sizeof(buf));
  assert_string_equal(buf, NOTES " y-\n");
  ask(INTERNET);
}

static void net_again(void)
{
  FAR const pnut_ui_permission_t *p;

  assert_int_equal(g_asks, 2);
  assert_int_equal(g_ask_answer, ALLOWED);
  assert_false(g_ask_coming);
  assert_false(ui_options_open(&g_ui));
  assert_int_equal(permissions(&p), 1);
}

static void test_perm_internet_allowed(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 300, ask_internet },
    { 500, net_asked },
    { 600, net_sheet },
    { 3000, key_y },
    { 3200, net_allowed },
    { 3400, net_again },
    { 3500, NULL },
  };

  run(steps, 10);
}

/****************************************************************************
 * Name: test_perm_location_denied
 *
 * Description:
 *   The rough-location sheet: "Notes wants your rough location", the
 *   app's reason and how rough.  N: DENIED told and kept; asked again,
 *   DENIED at once with no sheet: never asked again until Settings.  The
 *   Internet's answer untouched.
 ****************************************************************************/

static void loc_sheet(void)
{
  assert_int_equal(g_ask_answer, ASK);
  assert_true(sheet("Notes wants your rough location"));
  assert_true(shown_in(g_ui.options.box,
                       "Notes where you wrote them.\n"
                       "To a few km, with no height, only while it is on "
                       "screen."));
  save("perm-location");
}

static void loc_denied(void)
{
  FAR const pnut_ui_permission_t *p;
  char buf[128];

  assert_int_equal(permissions(&p), 1);
  assert_int_equal(p->kind, LOCATION);
  assert_int_equal(p->answer, DENIED);
  read_file(buf, sizeof(buf));
  assert_string_equal(buf, NOTES " -n\n");
  ask(LOCATION);
}

static void loc_again(void)
{
  assert_int_equal(g_asks, 2);
  assert_int_equal(g_ask_answer, DENIED);
  assert_int_equal(perm_answer(&g_ui.perm, NOTES, INTERNET), ASK);
}

static void loc_still_none(void)
{
  assert_false(ui_options_open(&g_ui));
}

static void test_perm_location_denied(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 300, ask_location },
    { 600, loc_sheet },
    { 3000, key_n },
    { 3200, loc_denied },
    { 3400, loc_again },
    { 4000, loc_still_none },
    { 4100, NULL },
  };

  run(steps, 10);
}

/****************************************************************************
 * Name: test_perm_back
 *
 * Description:
 *   Back on the sheet keeps nothing: the app is told ASK, the file not
 *   written, no sheet comes back by itself; the app's next Ask is ASK
 *   again, and the sheet with it.
 ****************************************************************************/

static void back_told(void)
{
  FAR const pnut_ui_permission_t *p;
  char buf[128];

  assert_false(ui_options_open(&g_ui));
  assert_int_equal(permissions(&p), 1);
  assert_int_equal(p->kind, INTERNET);
  assert_int_equal(p->answer, ASK);
  assert_int_equal(perm_answer(&g_ui.perm, NOTES, INTERNET), ASK);
  read_file(buf, sizeof(buf));
  assert_string_equal(buf, "");
}

static void back_none(void)
{
  assert_false(ui_options_open(&g_ui));
  ask(INTERNET);
}

static void back_asked_again(void)
{
  assert_int_equal(g_ask_answer, ASK);
  assert_true(sheet("Notes wants the internet"));
}

static void test_perm_back(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 300, ask_internet },
    { 3000, key_back },
    { 3200, back_told },
    { 4000, back_none },
    { 6000, back_asked_again },
    { 6100, NULL },
  };

  run(steps, 9);
}

/****************************************************************************
 * Name: test_perm_refused
 *
 * Description:
 *   A permission the manifest does not name: denied, NOT_LISTED, no
 *   sheet; none at all: invalid, MALFORMED.
 ****************************************************************************/

static void ask_none(void)
{
  ask(0);
}

static void refused_not_listed(void)
{
  assert_int_equal(g_ask_status, PNUT_STATUS_DENIED);
  assert_int_equal(g_ask_code, PNUT_UI_ERROR_CODE_NOT_LISTED);
  assert_false(ui_options_open(&g_ui));
  ask_none();
}

static void refused_malformed(void)
{
  assert_int_equal(g_asks, 2);
  assert_int_equal(g_ask_status, PNUT_STATUS_INVALID);
  assert_int_equal(g_ask_code, PNUT_UI_ERROR_CODE_MALFORMED);
  assert_false(ui_options_open(&g_ui));
}

static void test_perm_refused(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 300, ask_location },
    { 500, refused_not_listed },
    { 700, refused_malformed },
    { 800, NULL },
  };

  manifest_perms(2, 0, false, NULL);
  run(steps, 7);
}

/****************************************************************************
 * Name: test_perm_kept
 *
 * Description:
 *   Answers in the file from an earlier run are given at once, with no
 *   sheet; lines that are not one of ours are dropped, one too long with
 *   all of it.  A line with fewer letters (written before a kind was
 *   added) keeps what it has, one with more (written by a newer version)
 *   the kinds known.
 ****************************************************************************/

static void write_file(FAR const char *text)
{
  char dir[160];
  FILE *f;

  snprintf(dir, sizeof(dir), "%s/lib", g_dir);
  assert_int_equal(mkdir(dir, 0700), 0);
  f = fopen(g_file, "w");
  assert_non_null(f);
  fputs(text, f);
  fclose(f);
}

static void kept_internet(void)
{
  assert_int_equal(g_ask_answer, ALLOWED);
  ask(LOCATION);
}

static void kept_location(void)
{
  int apps = 0;
  int i;

  assert_int_equal(g_asks, 2);
  assert_int_equal(g_ask_answer, DENIED);
  assert_false(ui_options_open(&g_ui));

  assert_int_equal(perm_answer(&g_ui.perm, "org.example.other", INTERNET),
                   ALLOWED);
  assert_int_equal(perm_answer(&g_ui.perm, "org.example.older", INTERNET),
                   DENIED);
  assert_int_equal(perm_answer(&g_ui.perm, "org.example.older", LOCATION),
                   ASK);
  assert_int_equal(perm_answer(&g_ui.perm, "org.example.newer", INTERNET),
                   DENIED);
  assert_int_equal(perm_answer(&g_ui.perm, "org.example.newer", LOCATION),
                   ALLOWED);

  /* Those four alone */

  for (i = 0; i < PERM_APPS; i++)
    {
      apps += g_ui.perm.apps[i].app[0] != '\0';
    }

  assert_int_equal(apps, 4);
}

static void test_perm_kept(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 300, ask_internet },
    { 500, kept_internet },
    { 700, kept_location },
    { 800, NULL },
  };

  char text[512];
  size_t n;

  /* A line longer than any: its rest would read as a line of its own */

  strcpy(text, "not an app\n"
               "org.example.other yy\n"
               "Bad.Id yy\n"
               "org.example.letters yx\n"
               "org.example.none \n"
               "org.example.older n\n"
               "org.example.newer nyy\n");
  n = strlen(text);
  memset(text + n, 'x', 120);
  strcpy(text + n + 120, ".example.rest yy\n"
                         NOTES " yn\n"
                         NOTES " ny\n"
                         "org.example.cut yy");
  write_file(text);
  run(steps, 7);
}

/****************************************************************************
 * Name: test_perm_full
 *
 * Description:
 *   Answers for PERM_APPS apps kept already: one more app's takes the slot
 *   of one with no manifest any more; with a manifest for each, there is
 *   none (-ENOSPC): nothing kept, the answers there untouched.
 ****************************************************************************/

static void full_taken(void)
{
  char buf[4096];

  assert_int_equal(perm_set(&g_ui.perm, NOTES, INTERNET, DENIED), 0);
  assert_int_equal(perm_answer(&g_ui.perm, NOTES, INTERNET), DENIED);
  assert_int_equal(perm_answer(&g_ui.perm, "org.example.a00", INTERNET),
                   ALLOWED);
  assert_int_equal(perm_answer(&g_ui.perm, "org.example.a07", INTERNET),
                   ASK);                  /* The one with no manifest */
  assert_int_equal(perm_answer(&g_ui.perm, "org.example.a63", INTERNET),
                   ALLOWED);
  read_file(buf, sizeof(buf));
  assert_non_null(strstr(buf, NOTES " n-\n"));
  assert_null(strstr(buf, "org.example.a07"));

  /* Every slot's app has a manifest now: none to take */

  assert_int_equal(perm_set(&g_ui.perm, "org.example.last", INTERNET,
                            DENIED), -ENOSPC);
  assert_int_equal(perm_answer(&g_ui.perm, "org.example.last", INTERNET),
                   ASK);
  assert_int_equal(perm_answer(&g_ui.perm, NOTES, INTERNET), DENIED);
}

static void test_perm_full(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, full_taken },
    { 200, NULL },
  };

  static char text[4096];
  char id[32];
  int i;

  text[0] = '\0';
  for (i = 0; i < PERM_APPS; i++)
    {
      snprintf(id, sizeof(id), "org.example.a%02d", i);
      strcat(strcat(text, id), " y-\n");
      if (i != 7)
        {
          write_manifest(id, "notes", 1, &g_list);
        }
    }

  write_file(text);
  run(steps, 2);
}

/****************************************************************************
 * Name: test_perm_not_written
 *
 * Description:
 *   The file cannot be written: perm_set() says so, the answer holds for
 *   the run, and the app is told it.
 ****************************************************************************/

static void unwritten_deny(void)
{
  assert_true(perm_set(&g_ui.perm, NOTES, INTERNET, DENIED) < 0);
  assert_int_equal(perm_answer(&g_ui.perm, NOTES, INTERNET), DENIED);
}

static void unwritten_told(void)
{
  FAR const pnut_ui_permission_t *p;

  assert_int_equal(permissions(&p), 1);
  assert_int_equal(p->answer, DENIED);
}

static void test_perm_not_written(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 300, unwritten_deny },
    { 500, unwritten_told },
    { 600, NULL },
  };

  char path[160];
  FILE *f;

  /* A file where its folder would be */

  snprintf(path, sizeof(path), "%s/lib", g_dir);
  f = fopen(path, "w");
  assert_non_null(f);
  fclose(f);
  run(steps, 6);
}

/****************************************************************************
 * Name: test_perm_not_open
 *
 * Description:
 *   An app behind (Home) that asks is answered ASK, no sheet coming, and
 *   not asked: no sheet then, nor once it is on top again.
 ****************************************************************************/

static void go_home(void)
{
  ui_home(&g_ui);
}

static void bring_back(void)
{
  assert_int_equal(g_ask_answer, ASK);
  assert_false(g_ask_coming);
  assert_false(ui_options_open(&g_ui));
  host_start(&g_ui.host, NOTES);
}

static void none_on_top(void)
{
  assert_false(ui_options_open(&g_ui));
  assert_int_equal(perm_answer(&g_ui.perm, NOTES, INTERNET), ASK);
}

static void test_perm_not_open(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 300, go_home },
    { 500, ask_internet },
    { 700, bring_back },
    { 900, show_inbox },
    { 1500, none_on_top },
    { 1600, NULL },
  };

  run(steps, 9);
}

/****************************************************************************
 * Name: test_perm_before_screen
 *
 * Description:
 *   Asked as the app opens, before its first screen: the sheet waits for
 *   that screen, then comes over it.
 ****************************************************************************/

static void early_none(void)
{
  assert_int_equal(g_ask_answer, ASK);
  assert_false(ui_options_open(&g_ui));
}

static void early_sheet(void)
{
  assert_true(sheet("Notes wants the internet"));
}

static void test_perm_before_screen(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 60, ask_internet },
    { 150, early_none },
    { 200, show_inbox },
    { 500, early_sheet },
    { 600, NULL },
  };

  run(steps, 7);
}

/****************************************************************************
 * Name: test_perm_waits_for_options
 *
 * Description:
 *   One question over the screen at a time: asked while the app's own
 *   options are open, the sheet comes once they close.  Asked twice, one
 *   sheet.
 ****************************************************************************/

static void options_key(void)
{
  input_key(&g_input, KEYMAP_ALT, true, true);
  key(KEYMAP_ENTER, true);
  input_key(&g_input, KEYMAP_ALT, true, false);
}

static void options_then_ask(void)
{
  assert_true(ui_options_open(&g_ui));
  ask(INTERNET);
  ask(INTERNET);
}

static void options_still(void)
{
  assert_int_equal(g_asks, 2);
  assert_true(ui_options_open(&g_ui));
  assert_false(sheet("Notes wants the internet"));
  key_back();
}

static void options_sheet(void)
{
  assert_true(sheet("Notes wants the internet"));
  assert_int_equal(g_ui.perm.npending, 0);        /* The one, shown */
  assert_string_equal(g_ui.perm.asking.app->id, NOTES);
}

static void test_perm_waits_for_options(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 1500, options_key },
    { 1700, options_then_ask },
    { 1900, options_still },
    { 2300, options_sheet },
    { 2400, NULL },
  };

  run(steps, 8);
}

/****************************************************************************
 * Name: test_perm_waits_for_confirm
 *
 * Description:
 *   Asked while the app's own Confirm waits for the owner: the sheet stays
 *   back, Enter answers the Confirm, not the permission, and the sheet
 *   comes once it is gone.  A Confirm the app shows over the sheet takes
 *   its place, and the sheet comes back after it, once.  Not so a Busy's
 *   sheet, which asks nothing: the sheet comes over it.
 ****************************************************************************/

static void confirm_still(void)
{
  assert_int_equal(g_ask_answer, ASK);
  assert_true(g_ask_coming);
  assert_false(ui_options_open(&g_ui));
  assert_int_equal(g_ui.perm.npending, 1);
  key(KEYMAP_ENTER, true);
}

static void confirm_answered(void)
{
  FAR const pnut_ui_permission_t *p;
  FAR const pnut_ui_input_t *in;

  assert_int_equal(app_inputs(&g_app, 0, PNUT_UI_INPUT_ACTION_CONFIRMED,
                              &in), 1);
  assert_int_equal(in->screen, SHEET);
  assert_int_equal(permissions(&p), 0);
  assert_true(sheet("Notes wants the internet"));
}

static void confirm_over(void)
{
  FAR const pnut_ui_permission_t *p;

  assert_false(ui_options_open(&g_ui));
  assert_int_equal(g_ui.perm.npending, 1);
  assert_int_equal(permissions(&p), 0);
  key_back();                             /* The Confirm's Cancel */
}

static void test_perm_waits_for_confirm(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 300, show_confirm },
    { 500, ask_internet },
    { 900, confirm_still },
    { 1200, confirm_answered },
    { 1300, show_confirm },
    { 1600, confirm_over },
    { 1900, early_sheet },
    { 2000, NULL },
  };

  static const struct step_s busy[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 300, show_busy },
    { 500, ask_internet },
    { 900, early_sheet },
    { 1000, NULL },
  };

  run(steps, 11);
  run(busy, 7);
}

/****************************************************************************
 * Name: test_perm_new_takes_no_key
 *
 * Description:
 *   A key meant for the app's screen as the sheet comes up is nobody's:
 *   until the glass shows the sheet, and a while after, Enter, Y, N and
 *   Back do nothing.  After it, S and Enter choose Don't allow.
 ****************************************************************************/

static void new_keys(void)
{
  early_sheet();
  key(KEYMAP_ENTER, true);
  key_y();
  key_n();
  key_back();
  early_sheet();
}

static void new_none(void)
{
  FAR const pnut_ui_permission_t *p;

  early_sheet();
  assert_int_equal(permissions(&p), 0);
  assert_int_equal(perm_answer(&g_ui.perm, NOTES, INTERNET), ASK);
}

static void old_enter(void)
{
  key('s', false);
  key(KEYMAP_ENTER, true);
}

static void old_denied(void)
{
  assert_false(ui_options_open(&g_ui));
  assert_int_equal(perm_answer(&g_ui.perm, NOTES, INTERNET), DENIED);
}

static void test_perm_new_takes_no_key(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 1500, ask_internet },
    { 1700, new_keys },
    { 3000, new_keys },
    { 3100, new_none },
    { 6500, old_enter },
    { 6700, old_denied },
    { 6800, NULL },
  };

  g_question_armed = 2000;
  run(steps, 10);
}

/****************************************************************************
 * Name: test_perm_home
 *
 * Description:
 *   Home with the sheet up: it goes, nothing answered, and comes back with
 *   the app's screen, not asked for again.
 ****************************************************************************/

static void home_none(void)
{
  FAR const pnut_ui_permission_t *p;

  assert_false(ui_options_open(&g_ui));
  assert_int_equal(permissions(&p), 0);
  host_start(&g_ui.host, NOTES);
}

static void test_perm_home(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 300, ask_internet },
    { 500, early_sheet },
    { 600, go_home },
    { 900, home_none },
    { 1100, show_inbox },
    { 1500, early_sheet },
    { 1600, NULL },
  };

  run(steps, 10);
}

/****************************************************************************
 * Name: test_perm_sim_pin
 *
 * Description:
 *   Never over a screen of layer 5: asked under the SIM's PIN, the sheet
 *   comes once it goes.
 ****************************************************************************/

static void pin_up(void)
{
  publish_sim(PNUT_TELEPHONY_INFO_SIM_NEEDS_PIN);
}

static void pin_ask(void)
{
  assert_true(ui_over(&g_ui));
  ask(INTERNET);
}

static void pin_none(void)
{
  assert_true(ui_over(&g_ui));
  assert_true(g_ask_coming);
  assert_false(ui_options_open(&g_ui));
  publish_sim(PNUT_TELEPHONY_INFO_SIM_READY);
}

static void test_perm_sim_pin(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 300, pin_up },
    { 600, pin_ask },
    { 900, pin_none },
    { 1300, early_sheet },
    { 1400, NULL },
  };

  run(steps, 8);
}

/****************************************************************************
 * Name: test_perm_second_task
 *
 * Description:
 *   A second task of the same app, told to stop, comes and goes while the
 *   app's sheet is up: the sheet still answers for the app, which is told,
 *   the other never; nor when the other's slot is the first of the two,
 *   and Settings changes the answer.
 ****************************************************************************/

static void second_connect(void)
{
  early_sheet();
  app_connect_unstarted(&g_app2);
}

static void second_open(void)
{
  app_open(&g_app2, NULL, 8);
}

static void second_goes(void)
{
  assert_int_equal(app_events_of(&g_app2, PNUT_UI_EVENT_STOP_TAG), 1);
  pnut_ui_disconnect(&g_app2.client);
}

static void second_gone(void)
{
  early_sheet();
  key_y();
}

static void second_told(void)
{
  FAR const pnut_ui_permission_t *p;

  assert_int_equal(permissions(&p), 1);
  assert_int_equal(p->answer, ALLOWED);
  assert_int_equal(perm_answer(&g_ui.perm, NOTES, INTERNET), ALLOWED);
  assert_int_equal(app_events_of(&g_app2, PNUT_UI_EVENT_PERMISSION_TAG), 0);
}

/* Another app first, in the first slot, which the second task then takes */

static void other_connect(void)
{
  strcpy(g_named, OTHER);
  app_connect(&g_app2);
}

static void other_open(void)
{
  app_open(&g_app2, NULL, 8);
}

static void other_show(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = INBOX;
  strcpy(in.title, "Other");
  in.which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  app_send_show(&g_app2, &in);
  strcpy(g_named, NOTES);
}

static void other_leave(void)
{
  assert_string_equal(g_ui.host.slots[0].id, OTHER);
  assert_string_equal(host_app(&g_ui.host)->id, NOTES);
  app_leave(&g_app2);
}

static void other_exits(void)
{
  task_exits(OTHER);
}

static void other_gone(void)
{
  pnut_ui_disconnect(&g_app2.client);
  assert_int_equal(g_ui.host.slots[0].state, HOST_FREE);
  app_connect_unstarted(&g_app2);
}

static void second_first(void)
{
  assert_string_equal(g_ui.host.slots[0].id, NOTES);
  assert_int_equal(g_ui.host.slots[0].state, HOST_STOPPING);
  assert_int_equal(perm_set(&g_ui.perm, NOTES, INTERNET, ALLOWED), 0);
}

static void test_perm_second_task(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 300, ask_internet },
    { 2600, second_connect },
    { 2700, second_open },
    { 2900, second_goes },
    { 3000, second_gone },
    { 3100, second_told },
    { 3200, NULL },
  };

  static const struct step_s earlier[] =
  {
    { 20, other_connect },
    { 60, other_open },
    { 100, other_show },
    { 400, connect_app },
    { 500, open_app },
    { 600, show_inbox },
    { 900, other_leave },
    { 1000, other_exits },
    { 1100, other_gone },
    { 1300, second_open },
    { 1500, second_first },
    { 1600, second_told },
    { 1700, NULL },
  };

  run(steps, 10);
  write_manifest(OTHER, "notes", 1, &g_list);
  run(earlier, 13);
}

/****************************************************************************
 * Name: test_perm_typing
 *
 * Description:
 *   Never while the owner types: the sheet waits until the keys go back.
 ****************************************************************************/

static void typing_ask(void)
{
  ui_typing(ui_top(&g_ui), true);
  ask(INTERNET);
}

static void typing_none(void)
{
  assert_false(ui_options_open(&g_ui));
  ui_typing(ui_top(&g_ui), false);
}

static void test_perm_typing(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 300, typing_ask },
    { 500, typing_none },
    { 700, early_sheet },
    { 800, NULL },
  };

  run(steps, 7);
}

/****************************************************************************
 * Name: test_perm_app_leaves
 *
 * Description:
 *   The app leaves with its sheet up: the sheet goes with its screen,
 *   nothing kept; started again, it is not asked until it asks.
 ****************************************************************************/

static void leave_now(void)
{
  assert_true(sheet("Notes wants the internet"));
  app_leave(&g_app);
}

static void left(void)
{
  g_sheet_seen = ui_options_open(&g_ui);
  assert_false(g_sheet_seen);
  assert_int_equal(g_ui.perm.npending, 0);
  assert_int_equal(perm_answer(&g_ui.perm, NOTES, INTERNET), ASK);
  pnut_ui_disconnect(&g_app.client);
}

static void restarted_none(void)
{
  assert_false(ui_options_open(&g_ui));
}

static void test_perm_app_leaves(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 300, ask_internet },
    { 600, leave_now },
    { 800, left },
    { 1000, connect_app },
    { 1100, open_app },
    { 1200, show_inbox },
    { 1600, restarted_none },
    { 1700, NULL },
  };

  run(steps, 11);
}

/****************************************************************************
 * Name: test_perm_settings_tells
 *
 * Description:
 *   An answer changed in Settings (perm_set()) while the app runs: it is
 *   told with Permission, and its next Ask gets the new answer.
 ****************************************************************************/

static void settings_deny(void)
{
  assert_int_equal(perm_set(&g_ui.perm, NOTES, INTERNET, DENIED), 0);
}

static void settings_told(void)
{
  FAR const pnut_ui_permission_t *p;

  assert_int_equal(permissions(&p), 1);
  assert_int_equal(p->kind, INTERNET);
  assert_int_equal(p->answer, DENIED);
  ask(INTERNET);
}

static void settings_asked(void)
{
  assert_int_equal(g_ask_answer, DENIED);
  assert_false(ui_options_open(&g_ui));
}

static void test_perm_settings_tells(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 300, settings_deny },
    { 500, settings_told },
    { 700, settings_asked },
    { 800, NULL },
  };

  run(steps, 7);
}

/****************************************************************************
 * Name: test_perm_settings_first
 *
 * Description:
 *   An ask still waiting for its sheet (the app's options are open) when
 *   the owner answers in Settings: no sheet comes, the app is told.  The
 *   other permission's ask still gets its sheet.
 ****************************************************************************/

static void settings_ask_both(void)
{
  assert_true(ui_options_open(&g_ui));
  ask(INTERNET);
  ask(LOCATION);
}

static void settings_allow(void)
{
  assert_int_equal(g_asks, 2);
  assert_int_equal(g_ui.perm.npending, 2);
  assert_int_equal(perm_set(&g_ui.perm, NOTES, INTERNET, ALLOWED), 0);
  assert_int_equal(g_ui.perm.npending, 1);
  key_back();
}

static void settings_other(void)
{
  FAR const pnut_ui_permission_t *p;

  assert_true(sheet("Notes wants your rough location"));
  assert_int_equal(permissions(&p), 1);
  assert_int_equal(p->kind, INTERNET);
  assert_int_equal(p->answer, ALLOWED);
}

static void test_perm_settings_first(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 1500, options_key },
    { 1700, settings_ask_both },
    { 1900, settings_allow },
    { 2300, settings_other },
    { 2400, NULL },
  };

  run(steps, 8);
}

/****************************************************************************
 * Name: test_perm_many_hosts
 *
 * Description:
 *   Eight hosts of 63 characters cannot all be named: as many as fit,
 *   measured as drawn, the rest counted ("and 7 more"); the notice and
 *   the answers whole, the sheet below the screen's header.  "any"
 *   alone: every site, no host named.
 ****************************************************************************/

static void many_sheet(void)
{
  FAR const char *text = g_ui.perm.text;

  assert_true(sheet("Notes wants the internet"));
  assert_non_null(strstr(text, " more.") != NULL ? strstr(text, " more.") :
                                                   strstr(text, "\nmore."));
  assert_non_null(strstr(text, "Not encrypted: your network can see it."));
  assert_non_null(strstr(text, "a1aaaa"));
  assert_null(strstr(text, "a8aaaa"));
  assert_true(ui_options_asked_top("PERMISSION", g_ui.perm.title, text,
                                   2) == lv_obj_get_y(g_ui.options.box));
  assert_true(lv_obj_get_y(g_ui.options.box) >= BLOCK_HEADER_H);
  assert_int_equal(g_ui.options.count, 2);
  save("perm-internet-many");
}

static void test_perm_many_hosts(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 300, ask_internet },
    { 600, many_sheet },
    { 700, NULL },
  };

  manifest_perms(8, 63, false, NULL);
  run(steps, 6);
}

static void test_perm_sheet_text(void **state)
{
  static pnut_app_manifest_t m;
  char title[PERM_TITLE_MAX];
  char text[PERM_TEXT_MAX];
  char more[32];
  int i;

  memset(&m, 0, sizeof(m));
  strcpy(m.name, "Maps");
  assert_int_equal(perm_sheet_text(&m, INTERNET, title, sizeof(title),
                                   text, sizeof(text)), -ENOENT);
  assert_int_equal(perm_sheet_text(&m, LOCATION, title, sizeof(title),
                                   text, sizeof(text)), -ENOENT);

  m.has_internet = true;
  m.internet.hosts_count = 2;
  strcpy(m.internet.hosts[0], "tiles.example.com");
  strcpy(m.internet.hosts[1], "any");
  assert_int_equal(perm_sheet_text(&m, INTERNET, title, sizeof(title),
                                   text, sizeof(text)), 0);
  assert_string_equal(title, "Maps wants the internet");
  assert_string_equal(text, "Any site on the internet.\n"
                            "Not encrypted: your network can see it.");

  m.internet.hosts_count = 1;
  assert_int_equal(perm_sheet_text(&m, INTERNET, title, sizeof(title),
                                   text, sizeof(text)), 0);
  assert_string_equal(text, "Only tiles.example.com.\n"
                            "Not encrypted: your network can see it.");

  /* Eight hosts of an everyday length: some named, each in one piece, and
   * the rest counted
   */

  m.internet.hosts_count = 8;
  for (i = 0; i < 8; i++)
    {
      snprintf(m.internet.hosts[i], sizeof(m.internet.hosts[i]),
               "tiles%d.maps.example.com", i + 1);
    }

  assert_int_equal(perm_sheet_text(&m, INTERNET, title, sizeof(title),
                                   text, sizeof(text)), 0);
  assert_true(ui_options_asked_top("PERMISSION", title, text, 2) >=
              BLOCK_HEADER_H);
  for (i = 0; i < 8 && strstr(text, m.internet.hosts[i]) != NULL; i++)
    {
    }

  assert_in_range(i, 2, 7);
  snprintf(more, sizeof(more), "and %d more.\n", 8 - i);
  assert_non_null(strstr(text, more));
}

/****************************************************************************
 * Name: test_perm_sheet_reason
 *
 * Description:
 *   The app's own words never take the place of the hosts: a reason of
 *   three lines with eight short hosts is cut to two before a host is left
 *   out, and more hosts are named than there would be beside it whole.
 *   Where there is room, it is whole.
 ****************************************************************************/

static void test_perm_sheet_reason(void **state)
{
  static const char reason[] =
    "Syncs your notes with the server you chose, and keeps a copy there "
    "every night.";

  static pnut_app_manifest_t m;
  char title[PERM_TITLE_MAX];
  char text[PERM_TEXT_MAX];
  FAR char *end;
  int i;

  memset(&m, 0, sizeof(m));
  strcpy(m.name, "Notes");
  m.has_internet = true;
  strcpy(m.internet.reason, reason);
  m.internet.hosts_count = 1;
  strcpy(m.internet.hosts[0], "sync.example.com");
  assert_int_equal(perm_sheet_text(&m, INTERNET, title, sizeof(title),
                                   text, sizeof(text)), 0);
  assert_ptr_equal(strstr(text, reason), text);
  assert_int_equal(ui_options_asked_lines(reason), 3);

  m.internet.hosts_count = 8;
  for (i = 0; i < 8; i++)
    {
      snprintf(m.internet.hosts[i], sizeof(m.internet.hosts[i]),
               "sync%d.example.net", i + 1);
    }

  assert_int_equal(perm_sheet_text(&m, INTERNET, title, sizeof(title),
                                   text, sizeof(text)), 0);
  assert_true(ui_options_asked_top("PERMISSION", title, text, 2) >=
              BLOCK_HEADER_H);
  for (i = 0; i < 8 && strstr(text, m.internet.hosts[i]) != NULL; i++)
    {
    }

  assert_in_range(i, 4, 8);
  end = strstr(text, "\xe2\x80\xa6\nOnly");
  assert_non_null(end);
  end[3] = '\0';
  assert_int_equal(ui_options_asked_lines(text), 2);
}

/****************************************************************************
 * Name: test_perm_sheet_wide_host
 *
 * Description:
 *   A host wider than a line is broken inside a label, never at its dot or
 *   hyphen, where the name would seem to end.  Its letters are all there.
 ****************************************************************************/

static void test_perm_sheet_wide_host(void **state)
{
  static const char * const hosts[] =
  {
    "accounts.example.com.signin-check.example.net",
    "accounts.example.com.a-a-a-a-a-a-a-a-a-a-a-a-a-a.example.net",
    "wwwwwwwwwwwwwwwwwwww.wwwwwwwwwwwwwwwwwwww.example.net",
  };

  static pnut_app_manifest_t m;
  char title[PERM_TITLE_MAX];
  char text[PERM_TEXT_MAX];
  char joined[PERM_TEXT_MAX];
  size_t len;
  size_t i;
  char *p;

  for (i = 0; i < sizeof(hosts) / sizeof(hosts[0]); i++)
    {
      memset(&m, 0, sizeof(m));
      strcpy(m.name, "Notes");
      m.has_internet = true;
      m.internet.hosts_count = 1;
      strcpy(m.internet.hosts[0], hosts[i]);
      assert_int_equal(perm_sheet_text(&m, INTERNET, title, sizeof(title),
                                       text, sizeof(text)), 0);
      assert_ptr_equal(strstr(text, "Only\n"), text);
      p   = text + 5;
      len = 0;
      while (strncmp(p, "Not encrypted", 13) != 0)
        {
          if (*p == '\n' && p[1] != 'N')
            {
              assert_null(strchr(".-", *(p - 1)));
              assert_null(strchr(".-", p[1]));
            }
          else if (*p != '\n')
            {
              joined[len++] = *p;
            }

          p++;
        }

      joined[len] = '\0';
      assert_int_equal(joined[len - 1], '.');
      joined[len - 1] = '\0';
      assert_string_equal(joined, hosts[i]);

      /* As drawn: no line of it left for LVGL to break */

      p = strstr(text, "\nNot encrypted");
      *p = '\0';
      len = 1;
      for (p = text; (p = strchr(p, '\n')) != NULL; p++)
        {
          len++;
        }

      assert_int_equal(ui_options_asked_lines(text), len);
    }
}

/****************************************************************************
 * Name: test_perm_sheet_longest
 *
 * Description:
 *   The longest reason and hosts a manifest holds: the sheet still fits
 *   below the header, the reason cut with an ellipsis, the system's own
 *   lines whole.  The longest name too, all in the widest letters: on the
 *   screen whole.
 ****************************************************************************/

static void test_perm_sheet_longest(void **state)
{
  static pnut_app_manifest_t m;
  char title[PERM_TITLE_MAX];
  char text[PERM_TEXT_MAX];
  int spaces;
  int i;

  for (spaces = 0; spaces < 2; spaces++)
    {
      memset(&m, 0, sizeof(m));
      strcpy(m.name, "Maps");
      m.has_internet = true;
      m.has_location = true;
      memset(m.internet.reason, 'W', sizeof(m.internet.reason) - 1);
      for (i = 5; spaces && i < (int)sizeof(m.internet.reason) - 2; i += 6)
        {
          m.internet.reason[i] = ' ';
        }

      strcpy(m.location.approximate, m.internet.reason);
      m.internet.hosts_count = 8;
      for (i = 0; i < 8; i++)
        {
          memset(m.internet.hosts[i], 'a', 63);
        }

      assert_int_equal(perm_sheet_text(&m, INTERNET, title, sizeof(title),
                                       text, sizeof(text)), 0);
      assert_true(ui_options_asked_top("PERMISSION", title, text, 2) >=
                  BLOCK_HEADER_H);
      assert_non_null(strstr(text, "\xe2\x80\xa6\nOnly"));
      assert_non_null(strstr(text, "7 more."));
      assert_non_null(strstr(text,
                             "\nNot encrypted: your network can see it."));

      memset(m.name, 'W', sizeof(m.name) - 1);
      assert_int_equal(perm_sheet_text(&m, LOCATION, title, sizeof(title),
                                       text, sizeof(text)), 0);
      assert_true(ui_options_asked_top("PERMISSION", title, text, 2) >=
                  BLOCK_HEADER_H);
      assert_non_null(strstr(text, "To a few km, with no height, only "
                                   "while it is on screen."));
    }

  /* The name whole and a host of the widest letters too: no reason left,
   * the sheet over the header, still on the screen whole
   */

  memset(m.internet.hosts[0], 'w', 63);
  assert_int_equal(perm_sheet_text(&m, INTERNET, title, sizeof(title),
                                   text, sizeof(text)), 0);
  assert_true(ui_options_asked_top("PERMISSION", title, text, 2) >= 0);
  assert_ptr_equal(strstr(text, "Only"), text);
  assert_non_null(strstr(text, "\nNot encrypted: your network can see it."));
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_perm_internet_allowed, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_perm_location_denied, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_perm_back, setup, teardown),
    cmocka_unit_test_setup_teardown(test_perm_refused, setup, teardown),
    cmocka_unit_test_setup_teardown(test_perm_kept, setup, teardown),
    cmocka_unit_test_setup_teardown(test_perm_not_open, setup, teardown),
    cmocka_unit_test_setup_teardown(test_perm_before_screen, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_perm_waits_for_options, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_perm_full, setup, teardown),
    cmocka_unit_test_setup_teardown(test_perm_not_written, setup, teardown),
    cmocka_unit_test_setup_teardown(test_perm_waits_for_confirm, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_perm_new_takes_no_key, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_perm_home, setup, teardown),
    cmocka_unit_test_setup_teardown(test_perm_sim_pin, setup, teardown),
    cmocka_unit_test_setup_teardown(test_perm_second_task, setup, teardown),
    cmocka_unit_test_setup_teardown(test_perm_typing, setup, teardown),
    cmocka_unit_test_setup_teardown(test_perm_app_leaves, setup, teardown),
    cmocka_unit_test_setup_teardown(test_perm_settings_tells, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_perm_settings_first, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_perm_many_hosts, setup, teardown),
    cmocka_unit_test(test_perm_sheet_text),
    cmocka_unit_test(test_perm_sheet_reason),
    cmocka_unit_test(test_perm_sheet_wide_host),
    cmocka_unit_test(test_perm_sheet_longest),
  };

  return cmocka_run_group_tests_name("ui_perm", tests, NULL, NULL);
}
