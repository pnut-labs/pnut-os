/****************************************************************************
 * pnut-os/tests/unit/test_ui_names.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The apps' names in the language in use (RFC 0008, RFC 0017), wherever
 * the system says them: an app's own catalogue translates the name its
 * manifest gives.  First the rule itself, with made-up apps; then every
 * built-in app, from its own manifest and the packs' catalogues (make
 * packs), beside Menu, whose names are the system UI's; then the screens:
 * an app opening, hung and one that could not be opened, its Confirm with
 * answers, the notification centre, Settings' Notifications.  There its
 * notification channels too, whose names and descriptions its catalogue
 * translates as well: a made-up app's, then every built-in one's.  The
 * permissions' sheets are in test_ui_langs.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include <dirent.h>
#include <libintl.h>
#include <sys/param.h>

#include <pnut/language.h>

#include "pnut/notifications.pnut.h"
#include "pnut/notifications.topics.h"

#include "apps.h"
#include "apptpl.h"
#include "blocks.h"
#include "describe.h"
#include "icons.h"
#include "keymap.h"
#include "manifest.h"
#include "text.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define GARDEN     "org.example.garden"
#define ORCHARD    "org.example.orchard"  /* gettext keeps a catalogue */
#define BARN       "org.example.barn"
#define SHED       "org.example.shed"     /* With no catalogue */
#define WEATHER    "org.pnut.weather"
#define RADIO      "org.pnut.netradio"
#define MESSAGES   "org.pnut.messages"
#define PHONE      "org.pnut.phone"

#define APPS_MAX   32
#define PAGE_APPS  4                      /* Notifications' Apps' */

/* The timings these tests run with, in ms: an app opening, one that does
 * not answer
 */

#define T_OPENING  100
#define T_BUSY     300
#define T_HUNG     600

#define SCREEN     1                      /* The app's */

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct word_s
{
  FAR const char *english;
  FAR const char *translated;
};

/* A made-up app's channel */

struct channel_s
{
  FAR const char *name;
  FAR const char *description;
};

/* An app's own sentence with its name in it */

struct sentence_s
{
  FAR const char *app;
  FAR const char *name;
  FAR const char *text;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static FAR const char * const g_langs[2] =
{
  "pl", "fr"
};

static FAR const char *g_lang;            /* The run's, or NULL */

/* The built-in apps' ids, in their order */

static char g_ids[APPS_MAX][MANIFEST_ID_MAX + 1];
static int g_nids;

/* The fake Notifications: two posts of Messages and one of Phone, and the
 * built-in apps
 */

static struct pnut_notifications_server_s g_server;
static FAR struct pnut_publisher_s *g_info;
static pnut_notification_line_t g_lines[3];

static int g_checked;                     /* Steps that looked */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The slot empty, English in use */

static void slot_empty(void)
{
  char cmd[512];
  size_t i;

  mkdir(CONFIG_LIBC_LOCALE_PATH, 0755);
  for (i = 0; i < sizeof(g_langs) / sizeof(g_langs[0]); i++)
    {
      snprintf(cmd, sizeof(cmd), "rm -rf %s/%s", CONFIG_LIBC_LOCALE_PATH,
               g_langs[i]);              /* A link, or a folder */
      assert_int_equal(system(cmd), 0);
    }

  assert_int_equal(pnut_language_choose(CONFIG_LIBC_LOCALE_PATH, NULL), 0);
}

/* The slot holding the pack of lang, chosen; none for NULL */

static void slot(FAR const char *lang)
{
  char path[256];
  char pack[256];

  slot_empty();
  g_lang = lang;
  if (lang != NULL)
    {
      snprintf(path, sizeof(path), "%s/%s", CONFIG_LIBC_LOCALE_PATH, lang);
      snprintf(pack, sizeof(pack), "%s/%s", PACKS_DIR, lang);
      assert_int_equal(symlink(pack, path), 0);
      assert_int_equal(pnut_language_choose(CONFIG_LIBC_LOCALE_PATH, lang),
                       0);
    }
}

/* A made-up app's catalogue in the slot beside the pack's, which is a
 * folder then, of links: words sorted by their English, as gettext
 * searches them, the first the header
 */

static void catalogue(FAR const char *app, FAR const struct word_s *words,
                      int n)
{
  static uint32_t mo[512];
  size_t at = 28 + 2 * n * 8;
  char path[512];
  FILE *f;
  int col;
  int i;

  snprintf(path, sizeof(path), "cd %s && rm %s && cp -rs %s/%s %s",
           CONFIG_LIBC_LOCALE_PATH, g_lang, PACKS_DIR, g_lang, g_lang);
  assert_int_equal(system(path), 0);

  memset(mo, 0, sizeof(mo));
  mo[0] = 0x950412de;
  mo[2] = n;
  mo[3] = 28;
  mo[4] = 28 + n * 8;
  for (col = 0; col < 2; col++)
    {
      for (i = 0; i < n; i++)
        {
          FAR const char *t = col == 0 ? words[i].english :
                                         words[i].translated;

          mo[7 + (col * n + i) * 2]     = strlen(t);
          mo[7 + (col * n + i) * 2 + 1] = at;
          assert_true(at + strlen(t) < sizeof(mo));
          strcpy((FAR char *)mo + at, t);
          at += strlen(t) + 1;
        }
    }

  snprintf(path, sizeof(path), "%s/%s/LC_MESSAGES/%s.mo",
           CONFIG_LIBC_LOCALE_PATH, g_lang, app);
  f = fopen(path, "wb");
  assert_non_null(f);
  assert_int_equal(fwrite(mo, 1, at, f), at);
  fclose(f);
}

/* The built-in apps with their own manifests, as on the device */

static int ids_order(FAR const void *a, FAR const void *b)
{
  return strcmp(a, b);
}

static void apps_listed(void)
{
  FAR struct dirent *e;
  FAR char *dot;
  FAR DIR *d;

  g_nids = 0;
  d = opendir(g_apps);
  assert_non_null(d);
  while ((e = readdir(d)) != NULL)
    {
      dot = strrchr(e->d_name, '.');
      if (dot != NULL && strcmp(dot, ".manifest") == 0)
        {
          assert_true(g_nids < APPS_MAX);
          snprintf(g_ids[g_nids++], sizeof(g_ids[0]), "%.*s",
                   (int)(dot - e->d_name), e->d_name);
        }
    }

  closedir(d);
  assert_true(g_nids > 0);
  qsort(g_ids, g_nids, sizeof(g_ids[0]), ids_order);
}

static void built_in(void)
{
  char cmd[512];

  snprintf(cmd, sizeof(cmd), "cp %s/*.manifest %s/", APPS_DIR, g_apps);
  assert_int_equal(system(cmd), 0);
  apps_listed();
}

/* A made-up app's manifest, its channels' ids their English names, or as
 * much as an id has room for
 */

static void made_up(FAR const char *app, FAR const char *name,
                    FAR const struct channel_s *channels, int n)
{
  static uint8_t buf[PNUT_APP_MANIFEST_SIZE];
  static pnut_app_manifest_t m;
  pb_ostream_t out = pb_ostream_from_buffer(buf, sizeof(buf));
  char path[256];
  FILE *f;
  int i;

  memset(&m, 0, sizeof(m));
  strcpy(m.name, name);
  m.channels_count = n;
  for (i = 0; i < n; i++)
    {
      snprintf(m.channels[i].id, sizeof(m.channels[i].id), "%s",
               channels[i].name);
      strcpy(m.channels[i].name, channels[i].name);
      strcpy(m.channels[i].description, channels[i].description);
    }

  assert_true(pb_encode(&out, PNUT_APP_MANIFEST_FIELDS, &m));
  snprintf(path, sizeof(path), "%s/%s.manifest", g_apps, app);
  f = fopen(path, "wb");
  assert_non_null(f);
  assert_int_equal(fwrite(buf, 1, out.bytes_written, f), out.bytes_written);
  fclose(f);
}

static bool polish(void)
{
  return strcmp(g_lang, "pl") == 0;
}

static FAR const char *weather(void)
{
  return polish() ? "Pogoda" : "M\xc3\xa9t\xc3\xa9o";
}

/* A screen kept, named for the language */

static void save_lang(FAR const char *name)
{
  char full[64];

  snprintf(full, sizeof(full), "%s-%s", g_lang, name);
  save(full);
}

static FAR const char *header(void)
{
  return block_header_text(ui_top(&g_ui)->header, BLOCK_HEADER_TITLE);
}

/* Whether the UI's Busy or its like is on top, for Weather: its name in
 * the header, and in the UI's sentence
 */

static void busy_says(FAR const char *cls, FAR const char *sentence)
{
  FAR struct screen_s *s = ui_top(&g_ui);
  char want[UI_TEXT_MAX];

  assert_string_equal(s->cls->name, cls);
  assert_string_equal(header(), weather());
  snprintf(want, sizeof(want), sentence, weather());
  assert_string_equal(lv_label_get_text(((FAR struct tpl_busy_s *)
                                         s->state)->heading), want);
  g_checked++;
}

/* The top list's row's text, its labels joined by "|" */

static void labels(FAR lv_obj_t *obj, FAR char *buf, size_t size)
{
  uint32_t i;

  if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN))
    {
      return;
    }

  if (lv_obj_check_type(obj, &lv_label_class))
    {
      strlcat(buf, lv_label_get_text(obj), size);
      strlcat(buf, "|", size);
      return;
    }

  for (i = 0; i < lv_obj_get_child_count(obj); i++)
    {
      labels(lv_obj_get_child(obj, i), buf, size);
    }
}

/* A row of the top list, the first that starts with a title: whether there
 * is one
 */

static bool find_row(FAR const char *title, FAR char *row, size_t size)
{
  FAR lv_obj_t *list = lv_obj_get_child(ui_top(&g_ui)->root, 1);
  char start[UI_TEXT_MAX + 1];
  uint32_t i;

  snprintf(start, sizeof(start), "%s|", title);
  for (i = 0; i < lv_obj_get_child_count(list); i++)
    {
      row[0] = '\0';
      labels(lv_obj_get_child(list, i), row, size);
      if (strncmp(row, start, strlen(start)) == 0)
        {
          return true;
        }
    }

  return false;
}

static void row_of(FAR const char *title, FAR char *row, size_t size)
{
  if (!find_row(title, row, size))
    {
      fail_msg("no row %s", title);
    }
}

static int setup(void **state)
{
  fake_setup(state);
  textdomain(UI_DOMAIN);
  ui_times_default(&g_times);
  g_times.opening = T_OPENING;
  g_times.busy    = T_BUSY;
  g_times.hung    = T_HUNG;
  strcpy(g_named, WEATHER);
  g_checked = 0;
  return 0;
}

static int teardown(void **state)
{
  slot(NULL);
  return fake_teardown(state);
}

/****************************************************************************
 * Name: test_names_shown
 *
 * Description:
 *   app_name(): the name in the app's own catalogue, never the system
 *   UI's, which has a word for "Notes" too; the English where the app has
 *   no translation, or no catalogue; the id for no name (gettext gives a
 *   catalogue's header for ""); a translation longer than a manifest's
 *   name may be cut at a character, one that could pass for a Latin name
 *   shown as its bytes.
 ****************************************************************************/

static void shows(FAR const char *app, FAR const char *name,
                  FAR const char *want)
{
  char out[UI_TEXT_MAX];

  assert_ptr_equal(app_name(app, name, out, sizeof(out)), out);
  assert_string_equal(out, want);
}

static void look_shown(void)
{
  char out[8];

  assert_string_equal(_("Notes"), "Notatki");
  shows(GARDEN, "Notes", "Zapiski");
  shows(GARDEN, "Garden", "Garden");
  shows(SHED, "Notes", "Notes");
  shows(GARDEN, "", GARDEN);
  shows(GARDEN, NULL, GARDEN);

  /* 34 bytes, the 32nd the first of a letter's two */

  shows(GARDEN, "Long", "Pami\xc4\x99tnik ogrodnika, i s\xc4\x85siad");
  shows(GARDEN, "Home",
        "\\xd0\\x9d\\xd0\\x9e\\xd0\\x9c\\xd0\\x95");

  /* No more than the room given, NUL and all */

  app_name(GARDEN, "Notes", out, sizeof(out));
  assert_string_equal(out, "Zapiski");
  app_name(GARDEN, "Notes", out, 4);
  assert_string_equal(out, "Zap");
  g_checked++;
}

static void test_names_shown(void **state)
{
  static const struct word_s words[] =
  {
    { "", "Content-Type: text/plain; charset=UTF-8\n" },
    { "Home", "\xd0\x9d\xd0\x9e\xd0\x9c\xd0\x95" },
    { "Long", "Pami\xc4\x99tnik ogrodnika, i s\xc4\x85siad\xc3\xb3w" },
    { "Notes", "Zapiski" },
  };

  static const struct step_s steps[] =
  {
    { 50, look_shown },
    { 100, NULL },
  };

  assert_int_equal(strlen(words[2].translated), 34);
  slot("pl");
  catalogue(GARDEN, words, sizeof(words) / sizeof(words[0]));
  run(steps, 2);
  assert_int_equal(g_checked, 1);
}

/****************************************************************************
 * Name: test_names_built_in
 *
 * Description:
 *   Every built-in app has its name in its own catalogue, in every pack's
 *   language, whole and in letters every font has.  Menu, whose table's
 *   names the system UI's catalogue translates, says the same: an app's
 *   tile has its manifest's name, another one a name of the app's own
 *   (Contacts, Phone's), each in the words of the app's catalogue.  So do
 *   an app's own sentences that say where Settings has it.
 ****************************************************************************/

static FAR const char *own(FAR const char *app, FAR const char *name)
{
  FAR const char *t = dgettext(app, name);

  if (g_lang != NULL && t == name)
    {
      fail_msg("%s has no %s for its name, %s", app, g_lang, name);
    }

  return t;
}

/* An app's tiles in a folder and those in it: how many; named, whether one
 * has the manifest's name
 */

static int tiles(FAR const struct ui_folder_s *folder, FAR const char *app,
                 FAR const char *name, FAR bool *named)
{
  FAR const struct ui_app_s *a;
  int n = 0;
  uint8_t i;

  for (i = 0; i < folder->count; i++)
    {
      a = &folder->apps[i];
      if (a->folder != NULL)
        {
          n += tiles(a->folder, app, name, named);
        }
      else if (a->id != NULL && strcmp(a->id, app) == 0)
        {
          assert_string_equal(_(a->name), own(app, a->name));
          *named |= strcmp(a->name, name) == 0;
          n++;
        }
    }

  return n;
}

static void look_built_in(void)
{
  static const struct sentence_s settings[] =
  {
    { WEATHER, "Weather", "Notifications, then Weather" },
    { WEATHER, "Weather",
      "Allow it in Settings: Notifications, then Weather." },
    { RADIO, "Radio",
      "Allow it in Settings: Notifications, then Radio." },
  };

  static pnut_app_manifest_t m;
  char shown[UI_TEXT_MAX];
  bool named;
  size_t k;
  int i;

  for (i = 0; i < g_nids; i++)
    {
      assert_int_equal(manifest_decode(g_apps, g_ids[i], &m), 0);
      app_name(g_ids[i], m.name, shown, sizeof(shown));
      assert_string_equal(shown, own(g_ids[i], m.name));
      named = false;
      assert_true(tiles(&g_ui_menu, g_ids[i], m.name, &named) == 0 ||
                  named);
      if (strcmp(g_ids[i], WEATHER) == 0)
        {
          assert_string_equal(shown, g_lang != NULL ? weather() :
                                                      "Weather");
          g_checked++;
        }
    }

  for (k = 0; k < sizeof(settings) / sizeof(settings[0]); k++)
    {
      app_name(settings[k].app, settings[k].name, shown, sizeof(shown));
      assert_non_null(strstr(own(settings[k].app, settings[k].text),
                             shown));
    }
}

static void test_names_built_in(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, look_built_in },
    { 100, NULL },
  };

  int i;

  built_in();
  run(steps, 2);                          /* English */
  for (i = 0; i < 2; i++)
    {
      slot(g_langs[i]);
      run(steps, 2);
    }

  assert_int_equal(g_checked, 3);
}

/****************************************************************************
 * Name: test_names_busy
 *
 * Description:
 *   Weather opened, in Polish and in French: "Opening" with its name while
 *   it starts; not answering, "isn't responding"; another time, its start
 *   refused, "Couldn't open"; and from Menu, its start failing at the tile
 *   (Service states gone), "Couldn't open" with the tile's name.
 ****************************************************************************/

/* An app's entry in a folder or in those in it; NULL for none */

static FAR const struct ui_app_s *entry(FAR const struct ui_folder_s *folder,
                                        FAR const char *app)
{
  FAR const struct ui_app_s *a;
  uint8_t i;

  for (i = 0; i < folder->count; i++)
    {
      a = &folder->apps[i];
      if (a->folder != NULL)
        {
          a = entry(a->folder, app);
          if (a != NULL)
            {
              return a;
            }
        }
      else if (a->id != NULL && strcmp(a->id, app) == 0)
        {
          return a;
        }
    }

  return NULL;
}

/* Menu's own entry for Weather, alone in a Menu, opened */

static void press_tile(void)
{
  static struct ui_folder_s menu;

  menu.name  = "Menu";
  menu.icon  = UI_ICON_MENU;
  menu.apps  = entry(&g_ui_menu, WEATHER);
  menu.count = 1;
  assert_non_null(menu.apps);
  ui_push(&g_ui, &g_scr_menu, &menu);
  key(KEYMAP_ENTER, true);
}

static void tile_failed_shown(void)
{
  busy_says("failed", UI_T_OPEN_FAILED);
}

static void start(void)
{
  assert_true(host_start(&g_ui.host, WEATHER) >= 0);
}

static void opening_shown(void)
{
  busy_says("opening", UI_T_OPENING);
  save_lang("app-opening");
}

static void connect(void)
{
  app_connect_unstarted(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, NULL, 4);
}

static void show_app(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = SCREEN;
  strcpy(in.title, weather());
  in.which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  in.content.list.count = 1;
  in.content.list.rows_count = 1;
  in.content.list.rows[0].id = 1;
  strcpy(in.content.list.rows[0].title, "Exampleton");
  app_send_show(&g_app, &in);
}

static void key_back(void)
{
  key(KEYMAP_BACKSPACE, true);
}

static void hung_shown(void)
{
  busy_says("opening", UI_T_HUNG);
  save_lang("app-hung");
}

static void failed_shown(void)
{
  busy_says("failed", UI_T_OPEN_FAILED);
  save_lang("app-open-failed");
}

static void test_names_busy(void **state)
{
  static const struct step_s hung[] =
  {
    { 20, start },
    { 100 + T_OPENING, opening_shown },
    { 150 + T_OPENING, connect },
    { 160 + T_OPENING, open_app },
    { 200 + T_OPENING, show_app },
    { 300 + T_OPENING, key_back },
    { 400 + T_OPENING + T_HUNG, hung_shown },
    { 500 + T_OPENING + T_HUNG, NULL },
  };

  static const struct step_s refused[] =
  {
    { 20, start },
    { 200 + T_OPENING, failed_shown },
    { 300 + T_OPENING, NULL },
  };

  static const struct step_s at_tile[] =
  {
    { 20, fake_services_down },
    { 200, press_tile },
    { 250, tile_failed_shown },
    { 300, NULL },
  };

  int i;

  built_in();
  for (i = 0; i < 2; i++)
    {
      slot(g_langs[i]);
      g_start_fail_first = 0;
      run(hung, 8);
      g_start_fail_first = 50 + T_OPENING;
      g_starts = 0;
      run(refused, 3);
      g_starts = 0;
      run(at_tile, 4);
      assert_int_equal(g_starts, 0);
    }

  assert_int_equal(g_checked, 8);
}

/****************************************************************************
 * Name: test_names_stopped
 *
 * Description:
 *   Messages, crashed three times in a row, opened from Menu: "stopped
 *   working" with its name, in Polish and in French.
 ****************************************************************************/

static void press_messages(void)
{
  ui_push(&g_ui, &g_scr_stopped, (FAR void *)entry(&g_ui_menu, MESSAGES));
}

static void stopped_shown(void)
{
  FAR struct screen_s *s = ui_top(&g_ui);

  assert_string_equal(s->cls->name, "stopped");
  assert_string_equal(header(), polish() ? "Wiadomo\xc5\x9b" "ci" :
                                           "Messages");
  assert_string_equal(lv_label_get_text(((FAR struct tpl_busy_s *)
                                         s->state)->heading),
                      polish() ?
                      "Aplikacja Wiadomo\xc5\x9b" "ci nie dzia\xc5\x82" "a" :
                      "Messages a cess\xc3\xa9 de fonctionner");
  save_lang("app-stopped");
  g_checked++;
}

static void test_names_stopped(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, press_messages },
    { 200, stopped_shown },
    { 300, NULL },
  };

  int i;

  for (i = 0; i < 2; i++)
    {
      slot(g_langs[i]);
      run(steps, 3);
    }

  assert_int_equal(g_checked, 2);
}

/****************************************************************************
 * Name: test_names_polish
 *
 * Description:
 *   The system's sentences whose verb goes with the app's name begin with
 *   "Aplikacja" in Polish, so that they read right with a name that is a
 *   plural (Messages, Reminders, Files), or of another gender.
 ****************************************************************************/

static void look_polish(void)
{
  static const struct word_s ends[] =
  {
    { "%s isn\xe2\x80\x99t responding", "nie odpowiada" },
    { "%s stopped working", "nie dzia\xc5\x82" "a" },
    { "%s wants to use the internet for:",
      "chce korzysta\xc4\x87 z internetu, aby:" },
    { "%s wants to use your rough location for:",
      "chce korzysta\xc4\x87 z twojej przybli\xc5\xbconej lokalizacji, "
      "aby:" },
    { "%s wants to use notifications for:",
      "chce korzysta\xc4\x87 z powiadomie\xc5\x84, aby:" },
    { "%s wants to use notifications",
      "chce korzysta\xc4\x87 z powiadomie\xc5\x84" },
  };

  char want[UI_TEXT_MAX];
  size_t i;

  for (i = 0; i < sizeof(ends) / sizeof(ends[0]); i++)
    {
      snprintf(want, sizeof(want), "Aplikacja %%s %s", ends[i].translated);
      assert_string_equal(gettext(ends[i].english), want);
    }

  g_checked++;
}

static void test_names_polish(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, look_polish },
    { 100, NULL },
  };

  slot("pl");
  run(steps, 2);
  assert_int_equal(g_checked, 1);
}

/****************************************************************************
 * Name: test_names_answers
 *
 * Description:
 *   A Confirm with answers of its own: the name the system UI writes first
 *   in the heading, so that no app's sheet passes for its own, is in
 *   Polish and in French too.
 ****************************************************************************/

static void show_sheet(void)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_confirm_t *c = &in.content.confirm;

  memset(&in, 0, sizeof(in));
  in.screen = SCREEN + 1;
  in.sheet  = true;
  in.which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  strcpy(c->heading, "Exampleton");
  strcpy(c->question, "?");
  c->answers_count = 1;
  c->answers[0].id = 1;
  strcpy(c->answers[0].label, "OK");
  strcpy(c->answers[0].letter, "o");
  app_send_show(&g_app, &in);
}

static void sheet_shown(void)
{
  FAR struct app_scr_s *st = ui_top(&g_ui)->state;
  FAR lv_obj_t *head = lv_obj_get_child(st->sheet.box, 0);

  assert_string_equal(lv_label_get_text(lv_obj_get_child(head, 0)),
                      polish() ? "POGODA \xc2\xb7 EXAMPLETON" :
                                 "M\xc3\x89T\xc3\x89O \xc2\xb7 EXAMPLETON");
  g_checked++;
}

static void test_names_answers(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, start },
    { 30, connect },
    { 40, open_app },
    { 80, show_app },
    { 150, show_sheet },
    { 250, sheet_shown },
    { 300, NULL },
  };

  int i;

  built_in();
  for (i = 0; i < 2; i++)
    {
      slot(g_langs[i]);
      run(steps, 7);
    }

  assert_int_equal(g_checked, 2);
}

/****************************************************************************
 * Name: test_names_notified
 *
 * Description:
 *   The notification centre's headings, and Settings' Notifications: its
 *   list of the built-in apps and an app's own page, each app by its name
 *   in Polish and in French.
 ****************************************************************************/

static void fake_list(FAR struct pnut_notifications_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_notifications_page_request_t *in,
                      FAR void *arg)
{
  pnut_notifications_page_t out;
  int i;

  memset(&out, 0, sizeof(out));
  for (i = 0; i < 3; i++)
    {
      out.lines[out.lines_count++] = g_lines[i];
    }

  pnut_notifications_list_reply(server, req, PNUT_STATUS_OK, &out);
}

/* The apps with a manifest by their ids, as Notifications gives them */

static void fake_apps(FAR struct pnut_notifications_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_notifications_page_request_t *in,
                      FAR void *arg)
{
  static pnut_app_manifest_t m;
  FAR pnut_notification_app_t *a;
  pnut_notifications_apps_t out;
  uint32_t i;
  pb_size_t c;

  memset(&out, 0, sizeof(out));
  for (i = in->after; i < (uint32_t)g_nids && out.apps_count < PAGE_APPS;
       i++)
    {
      a = &out.apps[out.apps_count++];
      strcpy(a->app, g_ids[i]);
      a->answer = PNUT_NOTIFICATION_ANSWER_NOTIFICATION_ANSWER_ASK;
      assert_int_equal(manifest_decode(g_apps, g_ids[i], &m), 0);
      for (c = 0; c < m.channels_count; c++)
        {
          strcpy(a->channels[c].id, m.channels[c].id);
          a->channels[c].level = m.channels[c].level;
          a->channels_count++;
        }
    }

  out.next = i < (uint32_t)g_nids ? i : 0;
  pnut_notifications_apps_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_notifications_handlers_s g_handlers =
{
  .list = fake_list,
  .apps = fake_apps,
};

static void notif_before(FAR struct pnut_loop_s *loop)
{
  pnut_notifications_info_t info;

  assert_int_equal(pnut_notifications_info_advertise(loop, &g_info), 0);
  memset(&info, 0, sizeof(info));
  info.version = 1;
  info.count   = 3;
  assert_int_equal(pnut_notifications_info_publish(g_info, &info), 0);
  assert_int_equal(pnut_notifications_serve(loop, "notifications", 4,
                                            &g_handlers, NULL, &g_server),
                   0);
}

static void notif_after(void)
{
  pnut_notifications_close(&g_server);
  pnut_topic_unadvertise(g_info);
}

static void line(FAR pnut_notification_line_t *l, uint32_t id,
                 FAR const char *app, FAR const char *title,
                 FAR const char *text, int64_t ago)
{
  memset(l, 0, sizeof(*l));
  l->id = id;
  strcpy(l->app, app);
  strcpy(l->title, title);
  strcpy(l->text, text);
  l->time  = FAKE_NOW - ago;
  l->level = PNUT_NOTIFICATION_LEVEL_NOTIFICATION_LEVEL_NORMAL;
}

static void open_centre(void)
{
  ui_push(&g_ui, &g_scr_notifs, NULL);
}

static void centre_shown(void)
{
  static char rows[1024];
  FAR struct screen_s *s = ui_top(&g_ui);

  assert_string_equal(s->cls->name, "notifications");
  rows[0] = '\0';
  scr_notif_rows(s, rows, sizeof(rows));
  assert_non_null(strstr(rows, polish() ?
                         "# WIADOMO\xc5\x9a" "CI \xc2\xb7 2\n" :
                         "# MESSAGES \xc2\xb7 2\n"));
  assert_non_null(strstr(rows, polish() ?
                         "# TELEFON \xc2\xb7 1\n" :
                         "# T\xc3\x89L\xc3\x89PHONE \xc2\xb7 1\n"));
  save_lang("notifications");
  g_checked++;
}

static void open_apps(void)
{
  ui_push(&g_ui, &g_scr_notif_apps, NULL);
}

/* The focus taken to an app's row, whose id is its place in the list
 * Notifications gives
 */

static void focus_app(FAR const char *app)
{
  int n;
  int i;

  for (i = 0; strcmp(g_ids[i], app) != 0; i++)
    {
      assert_true(i + 1 < g_nids);
    }

  for (n = 0; n < g_nids; n++)
    {
      key('w', false);                    /* To the top */
    }

  for (n = 0; ui_top(&g_ui)->focus != i + 1; n++)
    {
      assert_true(n < g_nids);
      key('s', false);
    }
}

/* Every app there, its row starting with its name, in the names' order;
 * the focus then taken to Weather
 */

static void apps_shown(void)
{
  static pnut_app_manifest_t m;
  FAR struct screen_s *s = ui_top(&g_ui);
  FAR lv_obj_t *list = lv_obj_get_child(s->root, 1);
  char row[2 * UI_TEXT_MAX];
  char last[UI_TEXT_MAX];
  char name[UI_TEXT_MAX];
  int i;

  assert_string_equal(s->cls->name, "notif-apps");
  assert_int_equal(lv_obj_get_child_count(list), g_nids);
  for (i = 0; i < g_nids; i++)
    {
      assert_int_equal(manifest_decode(g_apps, g_ids[i], &m), 0);
      row_of(own(g_ids[i], m.name), row, sizeof(row));
    }

  last[0] = '\0';
  for (i = 0; i < g_nids; i++)
    {
      row[0] = '\0';
      labels(lv_obj_get_child(list, i), row, sizeof(row));
      snprintf(name, sizeof(name), "%.*s", (int)strcspn(row, "|"), row);
      if (describe_order(last, name) >= 0)
        {
          fail_msg("%s is not before %s", last, name);
        }

      strcpy(last, name);
    }

  save_lang("notif-apps");
  focus_app(WEATHER);
  key(KEYMAP_ENTER, true);
  g_checked++;
}

static void app_shown(void)
{
  assert_string_equal(ui_top(&g_ui)->cls->name, "notif-app");
  assert_string_equal(header(), weather());
  save_lang("notif-app");
  g_checked++;
}

static void test_names_notified(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, publish_time },
    { 150, open_centre },
    { 300, centre_shown },
    { 350, open_apps },
    { 550, apps_shown },
    { 800, app_shown },
    { 900, NULL },
  };

  int i;

  built_in();
  g_before = notif_before;
  g_after  = notif_after;
  g_notifications = "notifications";
  for (i = 0; i < 2; i++)
    {
      slot(g_langs[i]);
      line(&g_lines[0], 3, MESSAGES, "Ola", polish() ?
           "Nadal w czwartek?" : "Toujours pour jeudi\xe2\x80\xaf?", 900);
      line(&g_lines[1], 2, PHONE, "Ola", polish() ?
           "Nieodebrane po\xc5\x82\xc4\x85" "czenie" :
           "Appel manqu\xc3\xa9", 7020);
      line(&g_lines[2], 1, MESSAGES, "Tomek", polish() ?
           "Faktura 09/2026" : "Facture 09/2026", 11040);
      run(steps, 7);
    }

  assert_int_equal(g_checked, 6);
}

/****************************************************************************
 * Name: test_names_channels
 *
 * Description:
 *   The names and descriptions of a made-up app's notification channels in
 *   its own catalogue's words, in Settings' Notifications: in the list,
 *   on the app's page, over the channel's.  One with no translation stays
 *   in English, one with no description has none (gettext gives a
 *   catalogue's header for ""), and so does all of an app with no
 *   catalogue.
 ****************************************************************************/

static FAR const char *g_to;              /* The app opened */

static void open_to(void)
{
  assert_string_equal(ui_top(&g_ui)->cls->name, "notif-apps");
  focus_app(g_to);
  key(KEYMAP_ENTER, true);
}

/* The top list has a row of these words, whole: more may follow them */

static void has_row(FAR const char *title, FAR const char *detail)
{
  char row[2 * UI_TEXT_MAX];
  char want[2 * UI_TEXT_MAX];

  row_of(title, row, sizeof(row));
  snprintf(want, sizeof(want), "%s|%s|", title, detail);
  row[MIN(strlen(want), sizeof(row) - 1)] = '\0';
  assert_string_equal(row, want);
}

static void orchard_listed(void)
{
  has_row("Sad", "Mr\xc3\xb3z, Watering");
  has_row("Shed", "Tools");
  g_to = ORCHARD;
  open_to();
}

static void orchard_shown(void)
{
  char row[UI_TEXT_MAX];

  assert_string_equal(header(), "Sad");
  has_row("Mr\xc3\xb3z", "Gdy w nocy marznie");
  row_of("Watering", row, sizeof(row));   /* No description: its level */
  assert_null(strstr(row, "Content-Type"));
  key('s', false);
  key(KEYMAP_ENTER, true);
}

static void channel_shown(void)
{
  assert_string_equal(ui_top(&g_ui)->cls->name, "notif-channel");
  assert_string_equal(header(), "Mr\xc3\xb3z");
  key(KEYMAP_BACKSPACE, true);
}

static void go_back(void)
{
  key(KEYMAP_BACKSPACE, true);
}

static void shed_opened(void)
{
  g_to = SHED;
  open_to();
}

static void shed_shown(void)
{
  assert_string_equal(header(), "Shed");
  has_row("Tools", "Borrowed ones");
  g_checked++;
}

static void test_names_channels(void **state)
{
  static const struct word_s words[] =
  {
    { "", "Content-Type: text/plain; charset=UTF-8\n" },
    { "Frost", "Mr\xc3\xb3z" },
    { "Orchard", "Sad" },
    { "When the night freezes", "Gdy w nocy marznie" },
  };

  static const struct channel_s orchard[] =
  {
    { "Frost", "When the night freezes" },
    { "Watering", "" },
  };

  static const struct channel_s shed[] =
  {
    { "Tools", "Borrowed ones" },
  };

  static const struct step_s steps[] =
  {
    { 50, publish_time },
    { 100, open_apps },
    { 300, orchard_listed },
    { 500, orchard_shown },
    { 700, channel_shown },
    { 900, go_back },
    { 1100, shed_opened },
    { 1300, shed_shown },
    { 1400, NULL },
  };

  made_up(ORCHARD, "Orchard", orchard, 2);
  made_up(SHED, "Shed", shed, 1);
  apps_listed();
  g_before = notif_before;
  g_after  = notif_after;
  g_notifications = "notifications";
  slot("pl");
  catalogue(ORCHARD, words, sizeof(words) / sizeof(words[0]));
  run(steps, 9);
  assert_int_equal(g_checked, 1);
}

/****************************************************************************
 * Name: test_names_channels_long
 *
 * Description:
 *   Channels' names longer than the apps' list's row holds: the first is
 *   there, cut at a letter, though its translation alone is longer than
 *   the row, or all of them are together.
 ****************************************************************************/

static void long_listed(void)
{
  FAR const char *p;
  char row[2 * UI_TEXT_MAX];
  int n = 0;

  row_of("Barn", row, sizeof(row));
  for (p = row + strlen("Barn|"); strncmp(p, "\xc5\xbc", 2) == 0; p += 2)
    {
      n++;
    }

  assert_in_range(n, 10, 40);             /* Some of its 300 */
  assert_memory_equal(p, "...|", 4);
  row_of("Shed", row, sizeof(row));
  assert_memory_equal(row, "Shed|10000", 10);
  g_checked++;
}

static void test_names_channels_long(void **state)
{
  static const struct channel_s barn[] =
  {
    { "Frost", "" },
    { "Watering", "" },
  };

  static const struct step_s steps[] =
  {
    { 50, publish_time },
    { 100, open_apps },
    { 300, long_listed },
    { 400, NULL },
  };

  static char names[8][49];
  static char frost[601];
  struct channel_s shed[8];
  struct word_s words[] =
  {
    { "", "Content-Type: text/plain; charset=UTF-8\n" },
    { "Frost", frost },
  };

  int i;

  frost[0] = '\0';
  for (i = 0; i < 300; i++)
    {
      strcat(frost, "\xc5\xbc");
    }

  for (i = 0; i < 8; i++)
    {
      memset(names[i], '0', sizeof(names[i]) - 1);
      names[i][0] = '1' + i;
      shed[i].name        = names[i];
      shed[i].description = "";
    }

  made_up(BARN, "Barn", barn, 2);
  made_up(SHED, "Shed", shed, 8);
  apps_listed();
  g_before = notif_before;
  g_after  = notif_after;
  g_notifications = "notifications";
  slot("pl");
  catalogue(BARN, words, sizeof(words) / sizeof(words[0]));
  run(steps, 4);
  assert_int_equal(g_checked, 1);
}

/****************************************************************************
 * Name: test_names_channels_built_in
 *
 * Description:
 *   Every built-in app's page in Settings' Notifications, in English, in
 *   Polish and in French: each of its channels by the name and the
 *   description its own catalogue has for the manifest's, both whole on
 *   their lines, under a heading that an app without channels does not
 *   have.
 ****************************************************************************/

static int g_at;                          /* The app's place in g_ids */
static int g_bare;                        /* Apps without channels seen */

static void next_opened(void)
{
  g_to = g_ids[g_at];
  open_to();
}

static void next_shown(void)
{
  static pnut_app_manifest_t m;
  char name[UI_TEXT_MAX];
  pb_size_t c;

  assert_string_equal(ui_top(&g_ui)->cls->name, "notif-app");
  assert_int_equal(manifest_decode(g_apps, g_to, &m), 0);
  assert_string_equal(header(), own(g_to, m.name));
  assert_int_equal(find_row(g_lang == NULL ? "CHANNELS" :
                            polish() ? "KANA\xc5\x81Y" : "CANAUX",
                            name, sizeof(name)), m.channels_count > 0);
  g_bare += m.channels_count == 0;
  for (c = 0; c < m.channels_count; c++)
    {
      strcpy(name, own(g_to, m.channels[c].name));
      has_row(name, own(g_to, m.channels[c].description));
      g_checked++;
    }

  if (g_lang != NULL && strcmp(g_to, MESSAGES) == 0)
    {
      save_lang("notif-app-channels");
    }

  g_at++;
}

static void test_names_channels_built_in(void **state)
{
  static struct step_s steps[2 + 3 * APPS_MAX + 1];
  uint32_t at = 300;
  int n = 0;
  int i;

  built_in();
  g_before = notif_before;
  g_after  = notif_after;
  g_notifications = "notifications";
  steps[n++] = (struct step_s)
    {
      50, publish_time
    };

  steps[n++] = (struct step_s)
    {
      100, open_apps
    };

  for (i = 0; i < g_nids; i++)
    {
      steps[n++] = (struct step_s)
        {
          at, next_opened
        };

      steps[n++] = (struct step_s)
        {
          at + 150, next_shown
        };

      steps[n++] = (struct step_s)
        {
          at + 200, go_back
        };

      at += 350;
    }

  steps[n++] = (struct step_s)
    {
      at, NULL
    };

  for (i = -1; i < 2; i++)
    {
      slot(i < 0 ? NULL : g_langs[i]);
      g_at = 0;
      run(steps, n);
      assert_int_equal(g_at, g_nids);
    }

  assert_true(g_checked > 0 && g_bare > 0);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_names_shown, setup, teardown),
    cmocka_unit_test_setup_teardown(test_names_built_in, setup, teardown),
    cmocka_unit_test_setup_teardown(test_names_busy, setup, teardown),
    cmocka_unit_test_setup_teardown(test_names_stopped, setup, teardown),
    cmocka_unit_test_setup_teardown(test_names_polish, setup, teardown),
    cmocka_unit_test_setup_teardown(test_names_answers, setup, teardown),
    cmocka_unit_test_setup_teardown(test_names_notified, setup, teardown),
    cmocka_unit_test_setup_teardown(test_names_channels, setup, teardown),
    cmocka_unit_test_setup_teardown(test_names_channels_long, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_names_channels_built_in, setup,
                                    teardown),
  };

  return cmocka_run_group_tests_name("ui_names", tests, NULL, NULL);
}
