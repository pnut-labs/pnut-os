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
 * key while it is new; no answer is highlighted until the owner moves to
 * one; a second task of the app's changes nothing; the app's reasons, a
 * list, cut to what fits, its hosts never.  A fake app and a fake Service
 * states on one loop with the ui module.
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

/* The sentences of Notes' sheets */

#define NET_TITLE  "Notes wants to use the internet for:"
#define LOC_TITLE  "Notes wants to use your rough location for:"
#define NET_PLAIN  "Not encrypted: your network can see it."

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

/* The app's reasons for the internet, as its manifest lists them, and
 * hosts: a few, or those of a manifest's limits (tools/app-manifest)
 */

static FAR const char * const g_why[PERM_REASONS] =
{
  "syncing your notes",
  "sharing a note by its link",
  "showing the maps in your notes"
};

static FAR const char * const g_few[2] =
{
  "sync.example.com", "files.example.org"
};

static FAR const char * const g_most[4] =
{
  "sync.notes.example.com", "share.notes.example.org",
  "tiles.maps.example.net", "files.eu-west.example.com"
};

/* Reasons too long for a line */

static FAR const char * const g_long[2] =
{
  "keeping a copy on the server you chose",
  "turning your handwriting into plain text"
};

/* Reasons and hosts put in a manifest's entry */

static void internet(FAR pnut_app_manifest_t *m, int nreasons,
                     FAR const char * const *hosts, int nhosts)
{
  int i;

  memset(&m->internet, 0, sizeof(m->internet));
  m->has_internet = nhosts > 0;
  m->internet.reasons_count = nreasons;
  for (i = 0; i < nreasons; i++)
    {
      strlcpy(m->internet.reasons[i], g_why[i],
              sizeof(m->internet.reasons[i]));
    }

  m->internet.hosts_count = nhosts;
  for (i = 0; i < nhosts; i++)
    {
      strlcpy(m->internet.hosts[i], hosts[i], sizeof(m->internet.hosts[i]));
    }
}

/* The app's manifest: the internet, with reasons and hosts, if any;
 * approximate location or not; the first reasons too long for a line, or
 * not
 */

static void manifest_write(int nreasons, FAR const char * const *hosts,
                           int nhosts, bool location, int nlong)
{
  static pnut_app_manifest_t m;
  static uint8_t buf[PNUT_APP_MANIFEST_SIZE];
  pb_ostream_t out = pb_ostream_from_buffer(buf, sizeof(buf));
  char path[160];
  FILE *f;

  memset(&m, 0, sizeof(m));
  strcpy(m.icon, "notes");
  strcpy(m.name, "Notes");
  m.templates_count = 3;
  m.templates[0] = PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST;
  m.templates[1] = PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM;
  m.templates[2] = PNUT_UI_TEMPLATE_UI_TEMPLATE_BUSY;
  internet(&m, nreasons, hosts, nhosts);
  while (nlong-- > 0)
    {
      strcpy(m.internet.reasons[nlong], g_long[nlong]);
    }

  if (location)
    {
      m.has_location = true;
      m.location.approximate_count = 1;
      strcpy(m.location.approximate[0], "marking where you wrote a note");
    }

  assert_true(pb_encode(&out, PNUT_APP_MANIFEST_FIELDS, &m));
  snprintf(path, sizeof(path), "%s/%s.manifest", g_apps, NOTES);
  f = fopen(path, "wb");
  assert_non_null(f);
  assert_int_equal(fwrite(buf, 1, out.bytes_written, f),
                   out.bytes_written);
  fclose(f);
}

static void manifest_perms(int nreasons, FAR const char * const *hosts,
                           int nhosts, bool location)
{
  manifest_write(nreasons, hosts, nhosts, location, 0);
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
  static FAR const char * const titles[5] =
  {
    "Shopping", "Packing list", "Books to read", "Garden", "Recipes"
  };

  static pnut_ui_show_request_t in;
  int i;

  memset(&in, 0, sizeof(in));
  in.screen = INBOX;
  strcpy(in.title, "Notes");
  in.options_count = 1;
  in.options[0].id = 1;
  strcpy(in.options[0].label, "Sync now");
  strcpy(in.options[0].letter, "x");
  in.which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  in.content.list.count = 5;
  in.content.list.rows_count = 5;
  for (i = 0; i < 5; i++)
    {
      in.content.list.rows[i].id = i + 1;
      strcpy(in.content.list.rows[i].title, titles[i]);
    }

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

/* A sheet's words measured, with two answers */

static int32_t top_of(FAR const struct perm_words_s *w)
{
  struct ui_question_s q;

  perm_question(w, &q);
  return ui_options_asked_top(&q, 2);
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
  manifest_perms(1, g_few, 2, true);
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
 *   app's screen: PERMISSION, "Notes wants to use the internet for:", the
 *   app's reason after a bullet, its hosts, each in one piece (none broken
 *   at a dot), the notice that the connection is not encrypted, Allow (Y)
 *   and Don't allow (N), neither highlighted.  Y at once: the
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
  assert_true(sheet(NET_TITLE));
  assert_true(shown_in(g_ui.options.box, "PERMISSION"));
  assert_true(shown_in(g_ui.options.box, "syncing your notes"));
  assert_true(shown_in(g_ui.options.box,
                       "Only sync.example.com,\n"
                       "files.example.org.\n" NET_PLAIN));
  assert_int_equal(g_ui.options.count, 2);
  assert_int_equal(g_ui.options.focus, UI_OPTIONS_NONE);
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
 *   The rough-location sheet: "Notes wants to use your rough location
 *   for:", the app's reason and how rough.  N: DENIED told and kept;
 *   asked again, DENIED at once with no sheet: never asked again until
 *   Settings.  The Internet's answer untouched.
 ****************************************************************************/

static void loc_sheet(void)
{
  assert_int_equal(g_ask_answer, ASK);
  assert_true(sheet(LOC_TITLE));
  assert_true(shown_in(g_ui.options.box, "marking where you wrote a note"));
  assert_true(shown_in(g_ui.options.box,
                       "To a few km, with no height, only while\n"
                       "it is on screen."));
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
  assert_true(sheet(NET_TITLE));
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
  assert_true(sheet(NET_TITLE));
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
  assert_false(sheet(NET_TITLE));
  key_back();
}

static void options_sheet(void)
{
  assert_true(sheet(NET_TITLE));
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
  assert_true(sheet(NET_TITLE));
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
 *   Back do nothing.  After it, W and Enter choose Don't allow.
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
  key('w', false);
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
  assert_true(sheet(NET_TITLE));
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

  assert_true(sheet(LOC_TITLE));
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
 * Name: test_perm_none_highlighted
 *
 * Description:
 *   No answer is highlighted as the sheet opens, and Enter, E and the
 *   middle softkey do nothing, so that a key pressed for something else
 *   gives nothing away.  S comes to the first answer, Allow, and W, from
 *   none, to the last; then they move, and Enter chooses.
 ****************************************************************************/

static void none_enter(void)
{
  assert_int_equal(g_ui.options.focus, UI_OPTIONS_NONE);
  key(KEYMAP_ENTER, true);
  key('e', false);
  key(KEYMAP_F2, true);
}

static void none_still(void)
{
  FAR const pnut_ui_permission_t *p;

  assert_true(sheet(NET_TITLE));
  assert_int_equal(permissions(&p), 0);
  key('s', false);
  assert_int_equal(g_ui.options.focus, 0);
}

static void first_shown(void)
{
  save("perm-internet-chosen");
  key('s', false);
  assert_int_equal(g_ui.options.focus, 1);
  key('s', false);
  assert_int_equal(g_ui.options.focus, 1);
  key('w', false);
  assert_int_equal(g_ui.options.focus, 0);
  key(KEYMAP_ENTER, true);
}

static void first_chosen(void)
{
  assert_int_equal(perm_answer(&g_ui.perm, NOTES, INTERNET), ALLOWED);
  ask(LOCATION);
}

static void last_chosen(void)
{
  assert_true(sheet(LOC_TITLE));
  assert_int_equal(g_ui.options.focus, UI_OPTIONS_NONE);
  key('w', false);
  assert_int_equal(g_ui.options.focus, 1);
  key(KEYMAP_ENTER, true);
}

static void last_denied(void)
{
  assert_int_equal(perm_answer(&g_ui.perm, NOTES, LOCATION), DENIED);
}

static void test_perm_none_highlighted(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 300, ask_internet },
    { 3000, none_enter },
    { 3200, none_still },
    { 3400, first_shown },
    { 3600, first_chosen },
    { 6600, last_chosen },
    { 6800, last_denied },
    { 6900, NULL },
  };

  run(steps, 11);
}

/****************************************************************************
 * Name: test_perm_reasons
 *
 * Description:
 *   Two reasons and three, each a line of the list, in the manifest's
 *   order.  With more hosts, two too long for a line: the first wrapped,
 *   indented past its bullet, the second cut to a line.
 ****************************************************************************/

static void two_sheet(void)
{
  assert_true(sheet(NET_TITLE));
  assert_true(shown_in(g_ui.options.box, g_why[0]));
  assert_true(shown_in(g_ui.options.box, g_why[1]));
  assert_false(shown_in(g_ui.options.box, g_why[2]));
  save("perm-internet-two");
}

static void three_sheet(void)
{
  assert_true(shown_in(g_ui.options.box, g_why[0]));
  assert_true(shown_in(g_ui.options.box, g_why[1]));
  assert_true(shown_in(g_ui.options.box, g_why[2]));
  save("perm-internet-three");
}

static void cut_sheet(void)
{
  assert_true(shown_in(g_ui.options.box,
                       "keeping a copy on the server you\nchose"));
  assert_true(shown_in(g_ui.options.box,
                       "turning your handwriting into plain\xe2\x80\xa6"));
  assert_true(shown_in(g_ui.options.box, g_why[2]));
  save("perm-internet-cut");
}

static void test_perm_reasons(void **state)
{
  static const struct step_s two[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 300, ask_internet },
    { 600, two_sheet },
    { 700, NULL },
  };

  static const struct step_s three[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 300, ask_internet },
    { 600, three_sheet },
    { 700, NULL },
  };

  static const struct step_s cut[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 300, ask_internet },
    { 600, cut_sheet },
    { 700, NULL },
  };

  manifest_perms(2, g_few, 2, false);
  run(two, 6);
  manifest_perms(3, g_few, 2, false);
  run(three, 6);
  manifest_write(3, g_most, 3, false, 2);
  run(cut, 6);
}

/****************************************************************************
 * Name: test_perm_tallest
 *
 * Description:
 *   Three reasons and the most hosts a manifest may name: all of them on
 *   the sheet, which covers the header's title but not the status bar.
 *   It is as tall as it was measured.
 ****************************************************************************/

static void tallest_sheet(void)
{
  FAR const struct perm_words_s *w = &g_ui.perm.words;
  int i;

  assert_true(sheet(NET_TITLE));
  assert_int_equal(w->nreasons, 3);
  for (i = 0; i < 3; i++)
    {
      assert_string_equal(w->reasons[i], g_why[i]);
      assert_true(shown_in(g_ui.options.box, g_why[i]));
    }

  for (i = 0; i < 4; i++)
    {
      assert_non_null(strstr(w->text, g_most[i]));
    }

  assert_non_null(strstr(w->text, NET_PLAIN));
  assert_int_equal(top_of(w), lv_obj_get_y(g_ui.options.box));
  assert_in_range(lv_obj_get_y(g_ui.options.box), 30, BLOCK_HEADER_H - 1);
  save("perm-internet-many");
}

static void test_perm_tallest(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 300, ask_internet },
    { 600, tallest_sheet },
    { 700, NULL },
  };

  manifest_perms(3, g_most, 4, false);
  run(steps, 6);
}

/****************************************************************************
 * Name: test_perm_lora
 *
 * Description:
 *   The form with the words the LoRa permission will have, the line for an
 *   app that may answer other phones by itself among them: no app asks for
 *   it yet, so the words are the test's own.
 ****************************************************************************/

static void lora_sheet(void)
{
  static struct perm_words_s w;
  FAR const char *items[2];
  struct ui_question_s q;

  strcpy(w.title, "Notes wants to use LoRa for:");
  strcpy(w.reasons[0], "passing a note to a friend");
  strcpy(w.reasons[1], "keeping a shared list up to date");
  w.nreasons = 2;
  strcpy(w.text, "Short data, with contacts you pick. It can\xe2\x80\x99t "
                 "read your messages.\n"
                 "It may answer other phones by itself, without a key "
                 "press.");
  assert_int_equal(perm_fit(&w, 2), 0);
  assert_int_equal(w.nreasons, 2);
  perm_question(&w, &q);
  items[0] = "Allow";
  items[1] = "Don\xe2\x80\x99t allow";
  assert_int_equal(ui_options_asked(ui_top(&g_ui), &q, items, "yn", 2, NULL,
                                    NULL), 0);
  save("perm-lora");
}

static void test_perm_lora(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 40, open_app },
    { 80, show_inbox },
    { 600, lora_sheet },
    { 700, NULL },
  };

  run(steps, 5);
}

/****************************************************************************
 * Name: test_perm_words
 *
 * Description:
 *   A sheet's words from a manifest: a permission it does not name, or
 *   names with no reason, has none; "any" is every site, no host named;
 *   notifications' reasons, and an app's that gives none, or has no
 *   manifest: its id for a name.
 ****************************************************************************/

static void test_perm_words(void **state)
{
  static FAR const char * const any[1] =
  {
    "any"
  };

  static pnut_app_manifest_t m;
  static struct perm_words_s w;

  memset(&m, 0, sizeof(m));
  strcpy(m.name, "Notes");
  assert_int_equal(perm_words(&m, NOTES, INTERNET, &w), -ENOENT);
  assert_int_equal(perm_words(&m, NOTES, LOCATION, &w), -ENOENT);
  internet(&m, 0, g_few, 1);
  assert_int_equal(perm_words(&m, NOTES, INTERNET, &w), -ENOENT);

  internet(&m, 1, g_few, 1);
  assert_int_equal(perm_words(&m, NOTES, INTERNET, &w), 0);
  assert_string_equal(w.title, NET_TITLE);
  assert_int_equal(w.nreasons, 1);
  assert_string_equal(w.reasons[0], "syncing your notes");
  assert_string_equal(w.text, "Only sync.example.com.\n" NET_PLAIN);

  internet(&m, 1, any, 1);
  assert_int_equal(perm_words(&m, NOTES, INTERNET, &w), 0);
  assert_string_equal(w.text, "Any site on the internet.\n" NET_PLAIN);

  assert_int_equal(perm_words(&m, NOTES, PERM_NOTIFY, &w), 0);
  assert_string_equal(w.title, "Notes wants to use notifications");
  assert_int_equal(w.nreasons, 0);
  m.has_notifications = true;
  m.notifications.reasons_count = 1;
  strcpy(m.notifications.reasons[0], "a note\xe2\x80\x99s reminder");
  assert_int_equal(perm_words(&m, NOTES, PERM_NOTIFY, &w), 0);
  assert_string_equal(w.title, "Notes wants to use notifications for:");
  assert_string_equal(w.reasons[0], "a note\xe2\x80\x99s reminder");
  assert_string_equal(w.text, "You can change each kind later in\n"
                              "Settings.");

  memset(&m, 0, sizeof(m));
  assert_int_equal(perm_words(&m, OTHER, PERM_NOTIFY, &w), 0);
  assert_string_equal(w.title, OTHER " wants to use notifications");
}

/****************************************************************************
 * Name: test_perm_words_cut
 *
 * Description:
 *   Too tall: the last reason of more than a line is cut to one, with an
 *   ellipsis, before any other, and only as many as it takes; one with
 *   room is whole.  Then the last is left out, never the first.  Each host
 *   and the notice stay whole; a sheet that cannot hold them is refused.
 ****************************************************************************/

static void hosts_whole(FAR const pnut_app_manifest_t *m,
                        FAR const struct perm_words_s *w)
{
  char text[PERM_TEXT_MAX];
  int i;

  for (i = 0; w->text[i] != '\0'; i++)
    {
      text[i] = w->text[i] == '\n' ? ' ' : w->text[i];
    }

  text[i] = '\0';
  for (i = 0; i < m->internet.hosts_count; i++)
    {
      assert_non_null(strstr(text, m->internet.hosts[i]));
    }

  assert_non_null(strstr(text, " " NET_PLAIN));
}

static void test_perm_words_cut(void **state)
{
  static pnut_app_manifest_t m;
  static struct perm_words_s w;
  int i;

  /* Two lines each, with room for both */

  memset(&m, 0, sizeof(m));
  strcpy(m.name, "Notes");
  internet(&m, 3, g_few, 1);
  for (i = 0; i < 2; i++)
    {
      assert_int_equal(ui_options_asked_lines(g_long[i]), 2);
      strcpy(m.internet.reasons[i], g_long[i]);
    }

  assert_int_equal(perm_words(&m, NOTES, INTERNET, &w), 0);
  assert_string_equal(w.reasons[0],
                      "keeping a copy on the server you\nchose");
  assert_string_equal(w.reasons[1],
                      "turning your handwriting into plain\ntext");
  assert_int_equal(w.nreasons, 3);

  /* Three lines of hosts: the second cut, the first whole */

  internet(&m, 3, g_most, 3);
  strcpy(m.internet.reasons[0], g_long[0]);
  strcpy(m.internet.reasons[1], g_long[1]);
  assert_int_equal(perm_words(&m, NOTES, INTERNET, &w), 0);
  assert_string_equal(w.reasons[0],
                      "keeping a copy on the server you\nchose");
  assert_string_equal(w.reasons[1],
                      "turning your handwriting into plain\xe2\x80\xa6");
  assert_string_equal(w.reasons[2], g_why[2]);
  assert_int_equal(w.nreasons, 3);
  hosts_whole(&m, &w);
  assert_true(top_of(&w) >= 30);

  /* More hosts than the tool lets a manifest name: the last reasons left
   * out, every host there
   */

  internet(&m, 3, g_most, 4);
  m.internet.hosts_count = 6;
  strcpy(m.internet.hosts[4], "images.pages.example.org");
  strcpy(m.internet.hosts[5], "videos.pages.example.net");
  assert_int_equal(perm_words(&m, NOTES, INTERNET, &w), 0);
  assert_int_equal(w.nreasons, 1);
  assert_string_equal(w.reasons[0], g_why[0]);
  hosts_whole(&m, &w);
  assert_true(top_of(&w) >= 30);

  /* Eight of the longest: not asked, since they cannot all be shown */

  m.internet.hosts_count = 8;
  for (i = 0; i < 8; i++)
    {
      memset(m.internet.hosts[i], 'a', 51);
      strcpy(&m.internet.hosts[i][51], ".example.com");
      m.internet.hosts[i][1] = '1' + i;
    }

  assert_int_equal(perm_words(&m, NOTES, INTERNET, &w), -E2BIG);
}

/****************************************************************************
 * Name: test_perm_words_limits
 *
 * Description:
 *   A manifest's limits (tools/app-manifest) in every font pack: three
 *   reasons of 40 characters, four hosts of 100 together.  The sheet keeps
 *   off the status bar, every host and the notice whole; the reasons all
 *   there but in UW ttyp0, the last and widest, which has room for one.
 ****************************************************************************/

static void test_perm_words_limits(void **state)
{
  static FAR const char * const hosts[4] =
  {
    "accounts.notes.example.com", "pictures.notes.example.com",
    "sync.eu-west.example.org", "tiles.maps.example.net.a"
  };

  FAR const struct theme_pack_s *pack = g_theme_pack;
  static pnut_app_manifest_t m;
  static struct perm_words_s w;
  int i;

  memset(&m, 0, sizeof(m));
  strcpy(m.name, "Trail Notes");
  internet(&m, 3, hosts, 4);
  assert_int_equal(strlen(hosts[0]) + strlen(hosts[1]) + strlen(hosts[2]) +
                   strlen(hosts[3]), 100);
  for (i = 0; i < 3; i++)
    {
      strcpy(m.internet.reasons[i],
             "keeping a copy of notes on a server home");
      assert_int_equal(strlen(m.internet.reasons[i]), 40);
    }

  for (i = 0; i < THEME_PACKS; i++)
    {
      g_theme_pack = &g_theme_packs[i];
      assert_int_equal(perm_words(&m, NOTES, INTERNET, &w), 0);
      hosts_whole(&m, &w);
      assert_int_equal(w.nreasons, i < THEME_PACKS - 1 ? 3 : 1);
      assert_true(top_of(&w) >= 30);
    }

  g_theme_pack = pack;
}

/****************************************************************************
 * Name: test_perm_words_wide_host
 *
 * Description:
 *   A host wider than a line is broken inside a label, never at its dot or
 *   hyphen, where the name would seem to end.  Its letters are all there.
 ****************************************************************************/

static void test_perm_words_wide_host(void **state)
{
  static FAR const char * const hosts[] =
  {
    "accounts.example.com.signin-check.example.net",
    "accounts.example.com.a-a-a-a-a-a-a-a-a-a-a-a-a-a.example.net",
    "wwwwwwwwwwwwwwwwwwww.wwwwwwwwwwwwwwwwwwww.example.net",
  };

  static pnut_app_manifest_t m;
  static struct perm_words_s w;
  char joined[PERM_TEXT_MAX];
  size_t len;
  size_t i;
  char *p;

  for (i = 0; i < sizeof(hosts) / sizeof(hosts[0]); i++)
    {
      memset(&m, 0, sizeof(m));
      strcpy(m.name, "Notes");
      internet(&m, 1, &hosts[i], 1);
      assert_int_equal(perm_words(&m, NOTES, INTERNET, &w), 0);
      assert_ptr_equal(strstr(w.text, "Only\n"), w.text);
      p   = w.text + 5;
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
    }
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
    cmocka_unit_test_setup_teardown(test_perm_none_highlighted, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_perm_reasons, setup, teardown),
    cmocka_unit_test_setup_teardown(test_perm_tallest, setup, teardown),
    cmocka_unit_test_setup_teardown(test_perm_lora, setup, teardown),
    cmocka_unit_test(test_perm_words),
    cmocka_unit_test(test_perm_words_cut),
    cmocka_unit_test(test_perm_words_limits),
    cmocka_unit_test(test_perm_words_wide_host),
  };

  return cmocka_run_group_tests_name("ui_perm", tests, NULL, NULL);
}
