/****************************************************************************
 * pnut-os/tests/unit/test_ui_editor.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* An app's Editor (RFC 0037, the canvas's Cat-Editor; Note-Edit and
 * Note-Read): the text written down in chunks after its Show and read
 * back after it is sent up (the apps' edtext.c on the fake app's side),
 * typing, the cursor, Done and Cancel, the text sent up after a pause and
 * before the app goes behind, read-only pages.  A fake app and a fake
 * Service states on one loop with the ui module, drawing into a frame in
 * memory.  The texts are made up.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <time.h>

#include <cmocka.h>

#include "fake_app.h"

#include "apptpl.h"
#include "blocks.h"
#include "edtext.h"
#include "keymap.h"
#include "text.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NOTE      5
#define SHEET     6
#define OPT_PIN   1

/* The note Note-Edit draws, as its file holds it */

#define PACKING \
  "# Packing list\n" \
  "\n" \
  "For Sat\xe2\x80\x93Sun at Base camp. Pack the night before, the bus " \
  "leaves at **06:40**.\n" \
  "\n" \
  "- [x] Sleeping bag\n" \
  "- [x] Stove and gas\n" \
  "- [ ] Head torch\n" \
  "- [ ] 2-person tent, poles\n" \
  "- [ ] Power bank"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_tpls[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_EDITOR,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM
};

/* The app's side: its text shown, its Editor's settings, what it was told
 * of the writing and the reading
 */

static struct edtext_s g_ed;
static char g_buf[EDTEXT_MAX + 1];
static char g_text[EDTEXT_MAX + 1];
static size_t g_text_len;
static bool g_read_only;
static bool g_required;
static bool g_live;
static bool g_has_cursor;
static uint32_t g_cursor;
static char g_line[65];
static char g_middle[17];
static bool g_middle_off;
static char g_title[49];
static int g_noptions;
static int g_written;             /* -1 until told */
static int g_read;                /* ... */
static pnut_ui_edited_t g_read_ev;
static char g_got[EDTEXT_MAX + 1];
static size_t g_got_len;

/* What a step saw, kept while the loop runs */

static char g_top[16];
static bool g_typing;
static bool g_loaded;
static char g_shown[EDTEXT_MAX + 1];
static uint32_t g_pos;            /* The cursor, in characters */
static bool g_in_view;            /* ... its line inside the frame */
static int32_t g_scroll;
static char g_lineshown[128];
static char g_keys[3][24];        /* The softkeys' labels */
static char g_page[12];
static int g_from;
static int g_status1;
static uint32_t g_code1;
static long g_key_us;             /* A key typed into 32 KB, µs */
static int g_nevents_at;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void written(FAR struct edtext_s *ed, int status)
{
  g_written = status;
}

static void read_back(FAR struct edtext_s *ed, int status,
                      FAR const pnut_ui_edited_t *ev, FAR const char *text,
                      size_t len)
{
  g_read = status;
  g_read_ev = *ev;
  g_got_len = len;
  if (text != NULL)
    {
      memcpy(g_got, text, len + 1);
    }
}

/* The app shows its Editor with g_text */

static void show(void)
{
  static pnut_ui_show_request_t in;
  FAR pnut_ui_editor_t *e = &in.content.editor;

  memset(&in, 0, sizeof(in));
  in.screen = NOTE;
  strlcpy(in.title, g_title, sizeof(in.title));
  strlcpy(in.middle, g_middle, sizeof(in.middle));
  in.middle_off = g_middle_off;
  if (g_noptions > 0)
    {
      in.options_count = 1;
      in.options[0].id = OPT_PIN;
      strcpy(in.options[0].label, "Pin");
      strcpy(in.options[0].letter, "p");
    }

  in.which_content = PNUT_UI_SHOW_REQUEST_EDITOR_TAG;
  e->read_only = g_read_only;
  e->required = g_required;
  e->live = g_live;
  strlcpy(e->line, g_line, sizeof(e->line));
  e->has_cursor = g_has_cursor;
  e->cursor = g_cursor;
  if (g_required)
    {
      strcpy(e->placeholder, "Note");
    }

  edtext_init(&g_ed, &g_app.client, g_buf, sizeof(g_buf), written,
              read_back, NULL);
  assert_int_equal(edtext_show(&g_ed, &in, g_text, g_text_len), 0);
}

static void connect_app(void)
{
  app_connect(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, NULL, 16);
}

static void mark(void)
{
  g_from = g_app.nevents;
}

/* A softkey's label, "" for a blank one */

static void softkey(FAR lv_obj_t *keys, int i, FAR char *out, size_t size)
{
  FAR lv_obj_t *cell = block_softkey(keys, i);
  FAR lv_obj_t *label;

  out[0] = '\0';
  if (lv_obj_get_child_count(cell) == 0)
    {
      return;
    }

  label = lv_obj_get_child(cell, 0);
  if (i == 1)
    {
      label = lv_obj_get_child(label, 0);
    }

  strlcpy(out, lv_label_get_text(label), size);
}

static void look(void)
{
  FAR struct screen_s *s = ui_top(&g_ui);
  FAR struct app_scr_s *st;
  FAR struct tpl_editor_s *t;
  FAR lv_obj_t *label;
  lv_point_t p;
  int32_t lh;
  int i;

  strlcpy(g_top, s->cls->name, sizeof(g_top));
  g_typing = s->typing;
  if (strcmp(g_top, "app") != 0)
    {
      return;
    }

  st = s->state;
  t = &st->t.editor;
  g_loaded = t->loaded;
  for (i = 0; i < 3; i++)
    {
      softkey(st->keys, i, g_keys[i], sizeof(g_keys[i]));
    }

  strlcpy(g_page, block_header_text(s->header, BLOCK_HEADER_PAGE),
          sizeof(g_page));
  strlcpy(g_lineshown, t->line != NULL ? lv_label_get_text(t->line) : "",
          sizeof(g_lineshown));
  g_scroll = lv_obj_get_scroll_y(t->area);
  if (t->read_only)
    {
      strlcpy(g_shown, lv_label_get_text(t->text), sizeof(g_shown));
      return;
    }

  strlcpy(g_shown, lv_textarea_get_text(t->area), sizeof(g_shown));
  g_pos = lv_textarea_get_cursor_pos(t->area);
  label = lv_textarea_get_label(t->area);
  lv_label_get_letter_pos(label, g_pos, &p);
  lh = lv_font_get_line_height(lv_obj_get_style_text_font(t->area, 0));
  g_in_view = p.y >= g_scroll &&
              p.y + lh <= g_scroll + lv_obj_get_content_height(t->area);
}

/* A text's characters, as LVGL counts its cursor */

static uint32_t chars(FAR const char *text)
{
  uint32_t n = 0;

  for (; *text != '\0'; text++)
    {
      n += ((uint8_t)*text & 0xc0) != 0x80;
    }

  return n;
}

static void type(FAR const char *text)
{
  for (; *text != '\0'; text++)
    {
      key((unsigned char)*text, false);
    }
}

/* Find held and a steering letter: the cursor, Done, Cancel */

static void steer(uint32_t letter)
{
  input_key(&g_input, KEYMAP_FIND, true, true);
  key(letter, false);
  input_key(&g_input, KEYMAP_FIND, true, false);
}

/* The Edited events since g_from: how many, and the last one */

static int edited(FAR const pnut_ui_edited_t **last)
{
  int n = 0;
  int i;

  *last = NULL;
  for (i = g_from; i < g_app.nevents; i++)
    {
      if (g_app.events[i].which_kind == PNUT_UI_EVENT_EDITED_TAG)
        {
          *last = &g_app.events[i].kind.edited;
          n++;
        }
    }

  return n;
}

/* The index of the first event of a kind since g_from, or -1 */

static int first_of(pb_size_t kind)
{
  int i;

  for (i = g_from; i < g_app.nevents; i++)
    {
      if (g_app.events[i].which_kind == kind)
        {
          return i;
        }
    }

  return -1;
}

/* The app reads the last text sent up */

static void read_it(void)
{
  FAR const pnut_ui_edited_t *ev;

  assert_true(edited(&ev) > 0);
  g_read = -1;
  assert_int_equal(edtext_edited(&g_ed, ev), 0);
}

/****************************************************************************
 * Name: test_edtext_size
 *
 * Description:
 *   An Edited whose size the app's buffer cannot hold, its NUL included,
 *   is refused before anything is read: UINT32_MAX too, which must not wrap
 *   past the check.
 ****************************************************************************/

static void test_edtext_size(void **state)
{
  static char buf[16];
  pnut_ui_edited_t ev;

  memset(&g_ed, 0, sizeof(g_ed));
  edtext_init(&g_ed, &g_app.client, buf, sizeof(buf), written, read_back,
              NULL);
  memset(&ev, 0, sizeof(ev));
  ev.size = UINT32_MAX;
  assert_int_equal(edtext_edited(&g_ed, &ev), -E2BIG);
  ev.size = sizeof(buf);
  assert_int_equal(edtext_edited(&g_ed, &ev), -E2BIG);
}

static int setup(void **state)
{
  fake_setup(state);
  memset(&g_ed, 0, sizeof(g_ed));
  strcpy(g_text, PACKING);
  g_text_len = strlen(PACKING);
  g_read_only = false;
  g_required = false;
  g_live = false;
  g_middle_off = false;
  g_has_cursor = false;
  g_cursor = 0;
  g_line[0] = '\0';
  g_middle[0] = '\0';
  strcpy(g_title, "Editing");
  g_noptions = 0;
  g_written = -1;
  g_read = -1;
  g_got[0] = '\0';
  g_got_len = 0;
  g_top[0] = '\0';
  g_typing = false;
  g_loaded = false;
  g_shown[0] = '\0';
  g_from = 0;
  g_key_us = -1;
  write_manifest(FAKE_NOTES, "notes", 2, g_tpls);
  return 0;
}

static int teardown(void **state)
{
  return fake_teardown(state);
}

/****************************************************************************
 * Name: test_editor_shown
 *
 * Description:
 *   A note in the Editor (Cat-Editor, Note-Edit): written down after the
 *   Show, shown whole, the cursor at its end, typing on; Done in the
 *   middle, Cancel at the right, the keys on the line under it.  The
 *   catalogue is level 4.
 ****************************************************************************/

static void img_shown(void)
{
  save("app-editor");
}

static void test_editor_shown(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 400, look },
    { 410, img_shown },
    { 500, NULL },
  };

  run(steps, 6);
  assert_int_equal(g_app.events[0].which_kind, PNUT_UI_EVENT_WELCOME_TAG);
  assert_true(g_app.events[0].kind.welcome.level >= 4);  /* The Editor's */
  assert_int_equal(g_written, PNUT_STATUS_OK);
  assert_string_equal(g_top, "app");
  assert_true(g_loaded);
  assert_true(g_typing);
  assert_string_equal(g_shown, PACKING);
  assert_int_equal(g_pos, chars(PACKING));
  assert_true(g_in_view);
  assert_string_equal(g_keys[0], "");
  assert_string_equal(g_keys[1], "Done");
  assert_string_equal(g_keys[2], "Cancel");
  assert_string_equal(g_lineshown, UI_T_EDITOR_KEYS);
}

/****************************************************************************
 * Name: test_editor_one_draw
 *
 * Description:
 *   The Editor's Show and its text after it are drawn once, together, as
 *   the app's first screen (a full refresh): its empty frame is never on
 *   the glass alone.
 ****************************************************************************/

static int g_updates_at;
static int g_fulls_at;

static void count_draws(void)
{
  g_updates_at = g_updates;
  g_fulls_at = g_fulls;
}

static void test_editor_one_draw(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 150, count_draws },
    { 200, show },
    { 3000, look },
    { 3100, NULL },
  };

  run(steps, 6);
  assert_true(g_loaded);
  assert_int_equal(g_updates - g_updates_at, 1);
  assert_int_equal(g_fulls - g_fulls_at, 1);
}

/****************************************************************************
 * Name: test_editor_new
 *
 * Description:
 *   A new note: empty, shown at once with no chunk; Done off while the
 *   text is empty (required), on once a letter is typed, off again when it
 *   is deleted.
 ****************************************************************************/

static void new_note(void)
{
  g_text_len = 0;
  g_text[0] = '\0';
  g_required = true;
  strcpy(g_title, "New note");
  show();
}

static void img_new(void)
{
  save("app-editor-new");
}

static char g_keys_typed[24];

static void type_h(void)
{
  type("H");
  look();
  strlcpy(g_keys_typed, g_keys[1], sizeof(g_keys_typed));
}

static void delete(void)
{
  key(KEYMAP_BACKSPACE, true);
}

static void test_editor_new(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, new_note },
    { 300, look },
    { 310, img_new },
    { 400, type_h },
    { 500, delete },
    { 600, look },
    { 700, NULL },
  };

  run(steps, 9);
  assert_int_equal(g_written, PNUT_STATUS_OK);
  assert_string_equal(g_keys_typed, "Done");
  assert_string_equal(g_keys[1], "");     /* Off again */
  assert_string_equal(g_shown, "");
  assert_true(g_typing);
}

/****************************************************************************
 * Name: test_editor_keys
 *
 * Description:
 *   Letters type at the cursor, Enter makes a new line, Backspace deletes,
 *   Find held and A, D, W, S move the cursor; Find+E is Done: the text is
 *   sent up, and read back whole, byte for byte, with where the cursor was.
 ****************************************************************************/

static void two_lines(void)
{
  strcpy(g_text, "abc\ndef");
  g_text_len = 7;
  show();
}

static void edit(void)
{
  steer('a');
  steer('a');                     /* After "abc\nd" */
  type("X");                      /* "abc\ndXef" */
  key(KEYMAP_ENTER, true);        /* "abc\ndX\nef", at "ef"'s start */
  steer('w');                     /* Up: at "dX"'s start */
  steer('d');
  key(KEYMAP_BACKSPACE, true);    /* "d" goes */
  key(0x105, false);              /* "ą" */
  type("\\");                     /* "abc\ną\\X\nef" */
}

static void done(void)
{
  mark();
  steer('e');
}

static void test_editor_keys(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, two_lines },
    { 300, edit },
    { 400, look },
    { 410, done },
    { 500, read_it },
    { 700, NULL },
  };

  FAR const pnut_ui_edited_t *ev;

  run(steps, 8);
  assert_string_equal(g_shown, "abc\n\xc4\x85\\X\nef");
  assert_int_equal(edited(&ev), 1);
  assert_int_equal(ev->why, PNUT_UI_EDITED_WHY_DONE);
  assert_true(ev->edited);
  assert_int_equal(ev->screen, NOTE);
  assert_int_equal(ev->size, strlen(g_shown));
  assert_int_equal(ev->cursor, 7);        /* After "abc\ną\\" */
  assert_int_equal(g_read, PNUT_STATUS_OK);
  assert_int_equal(g_got_len, ev->size);
  assert_memory_equal(g_got, g_shown, g_got_len + 1);
}

/****************************************************************************
 * Name: test_editor_long
 *
 * Description:
 *   32 KB written down in eleven chunks of 3 KB at most, shown whole, the
 *   cursor at its end in sight; a letter past 32 KB is refused and the
 *   line says so; Backspace makes room.  Done sends it up and the app reads
 *   it back, byte for byte (backslashes, new lines, Polish letters).
 ****************************************************************************/

static void fill_long(void)
{
  static const char line[] =
    "Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 g\xc4\x99\xc5\x9bl\xc4\x85 "
    "ja\xc5\xba\xc5\x84 \\ C:\\tmp line of the long note\n";
  size_t n = strlen(line);
  size_t i;

  for (i = 0; i + n <= EDTEXT_MAX; i += n)
    {
      memcpy(g_text + i, line, n);
    }

  memset(g_text + i, 'z', EDTEXT_MAX - i);
  g_text_len = EDTEXT_MAX;
  g_text[g_text_len] = '\0';
}

static void show_long(void)
{
  fill_long();
  show();
}

static void img_long(void)
{
  save("app-editor-long");
}

static char g_full_line[128];

static void too_much(void)
{
  struct timespec a;
  struct timespec b;

  type("x");
  look();
  strlcpy(g_full_line, g_lineshown, sizeof(g_full_line));

  /* Backspace, then a letter, timed: a key at 32 KB */

  key(KEYMAP_BACKSPACE, true);
  clock_gettime(CLOCK_MONOTONIC, &a);
  type("y");
  clock_gettime(CLOCK_MONOTONIC, &b);
  g_key_us = (b.tv_sec - a.tv_sec) * 1000000L +
             (b.tv_nsec - a.tv_nsec) / 1000;
}

static void test_editor_long(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_long },
    { 800, look },
    { 810, img_long },
    { 900, too_much },
    { 1000, look },
    { 1100, done },
    { 1200, read_it },
    { 1800, NULL },
  };

  FAR const pnut_ui_edited_t *ev;

  run(steps, 10);
  assert_int_equal(g_written, PNUT_STATUS_OK);
  assert_true(g_loaded);
  assert_true(g_in_view);
  assert_true(g_scroll > 0);
  assert_string_equal(g_full_line, UI_T_EDITOR_FULL);
  assert_string_equal(g_lineshown, UI_T_EDITOR_KEYS);
  assert_int_equal(strlen(g_shown), EDTEXT_MAX);
  assert_int_equal(g_shown[EDTEXT_MAX - 1], 'y');
  assert_memory_equal(g_shown, g_text, EDTEXT_MAX - 1);

  assert_int_equal(edited(&ev), 1);
  assert_int_equal(ev->size, EDTEXT_MAX);
  assert_int_equal(g_read, PNUT_STATUS_OK);
  assert_int_equal(g_got_len, EDTEXT_MAX);
  assert_memory_equal(g_got, g_shown, EDTEXT_MAX);
  print_message("a key typed into 32 KB: %ld us\n", g_key_us);
}

/****************************************************************************
 * Name: test_editor_pause
 *
 * Description:
 *   The text goes up after a pause in typing, at most so often: typed
 *   again soon after, it goes up once the time since the last is long
 *   enough.
 ****************************************************************************/

static void type_a(void)
{
  mark();
  type("a");
}

static void type_b(void)
{
  type("b");
}

static void count_at(void)
{
  FAR const pnut_ui_edited_t *ev;

  g_nevents_at = edited(&ev);
}

static void test_editor_pause(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, type_a },
    { 700, type_b },              /* Sent up at ~500: the next at ~1500 */
    { 1300, count_at },
    { 1900, NULL },
  };

  FAR const pnut_ui_edited_t *ev;

  ui_times_default(&g_times);
  g_times.pause = 200;
  g_times.saves = 1000;
  run(steps, 7);
  assert_int_equal(g_nevents_at, 1);
  assert_int_equal(edited(&ev), 2);
  assert_int_equal(ev->why, PNUT_UI_EDITED_WHY_PAUSE);
  assert_int_equal(ev->size, strlen(PACKING) + 2);
}

/****************************************************************************
 * Name: test_editor_live
 *
 * Description:
 *   A live text goes up as it is typed, not after a pause: twice in the
 *   0.9 s of keys that never pause, though texts are saved every 10 s; the
 *   app then changes the line and turns Done on, which typing leaves so.
 *   Nothing more goes up once the owner stops.
 ****************************************************************************/

static void live_key(void)
{
  type("1");
}

static void show_live(void)
{
  g_live = true;
  strcpy(g_middle, "Next");
  g_middle_off = true;
  mark();
  show();
}

static void live_answer(void)
{
  static pnut_ui_update_request_t in;

  look();
  strcpy(g_keys_typed, g_keys[1]);
  memset(&in, 0, sizeof(in));
  in.screen = NOTE;
  in.which_change = PNUT_UI_UPDATE_REQUEST_LINE_TAG;
  strcpy(in.change.line, "Whole key");
  app_send_update(&g_app, &in);
  in.which_change = PNUT_UI_UPDATE_REQUEST_MIDDLE_TAG;
  memset(&in.change, 0, sizeof(in.change));
  strcpy(in.change.middle.label, "Next");
  app_send_update(&g_app, &in);
}

static void test_editor_live(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_live },
    { 300, live_key },
    { 450, live_key },
    { 600, live_key },
    { 750, live_key },            /* The first echo, at ~800 */
    { 900, live_key },
    { 1050, live_key },
    { 1200, count_at },
    { 1210, live_answer },
    { 1300, live_key },           /* The second, at ~1400 */
    { 1700, look },
    { 2600, NULL },
  };

  FAR const pnut_ui_edited_t *ev;

  g_text_len = 0;
  g_text[0] = '\0';
  run(steps, 14);
  assert_int_equal(g_nevents_at, 1);
  assert_int_equal(edited(&ev), 2);
  assert_int_equal(ev->why, PNUT_UI_EDITED_WHY_PAUSE);
  assert_int_equal(ev->size, 7);
  assert_string_equal(g_keys_typed, "");
  assert_string_equal(g_keys[1], "Next");
  assert_string_equal(g_lineshown, "Whole key");
}

/****************************************************************************
 * Name: test_editor_reread
 *
 * Description:
 *   The app's side: a newer Edited while a reading is out takes its place;
 *   the answer for the older is dropped and the newer read from its start.
 ****************************************************************************/

static bool g_busy;

static void type_more(void)
{
  type("cd");
  key(KEYMAP_F2, true);           /* Done: sent up again */
}

static void read_both(void)
{
  FAR const pnut_ui_edited_t *first = NULL;
  FAR const pnut_ui_edited_t *ev;
  int i;

  for (i = g_from; i < g_app.nevents; i++)
    {
      if (g_app.events[i].which_kind == PNUT_UI_EVENT_EDITED_TAG)
        {
          first = &g_app.events[i].kind.edited;
          break;
        }
    }

  assert_int_equal(edited(&ev), 2);
  assert_non_null(first);
  g_read = -1;
  assert_int_equal(edtext_edited(&g_ed, first), 0);
  assert_int_equal(edtext_edited(&g_ed, ev), 0);
  g_busy = edtext_busy(&g_ed);
}

static void test_editor_reread(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, type_a },
    { 700, type_more },           /* The pause's went up at ~500 */
    { 800, read_both },
    { 1000, NULL },
  };

  FAR const pnut_ui_edited_t *ev;

  ui_times_default(&g_times);
  g_times.pause = 200;
  g_times.saves = 200;
  run(steps, 7);
  assert_true(g_busy);
  assert_int_equal(edited(&ev), 2);
  assert_int_equal(g_read, PNUT_STATUS_OK);
  assert_int_equal(g_read_ev.serial, ev->serial);
  assert_int_equal(g_read_ev.why, PNUT_UI_EDITED_WHY_DONE);
  assert_string_equal(g_got, PACKING "acd");
  assert_false(edtext_busy(&g_ed));
}

/****************************************************************************
 * Name: test_editor_back
 *
 * Description:
 *   Cancel (the right softkey) and Find+Q are Back: typed into, the text
 *   goes up first, and Back says it was; not typed into, Back alone.
 ****************************************************************************/

static void cancel(void)
{
  key(KEYMAP_F3, true);
}

static void type_and_cancel(void)
{
  mark();
  type("!");
  cancel();
}

static void test_editor_back(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, type_and_cancel },
    { 500, NULL },
  };

  FAR const pnut_ui_input_t *in;
  FAR const pnut_ui_edited_t *ev;

  run(steps, 5);
  assert_int_equal(edited(&ev), 1);
  assert_int_equal(ev->why, PNUT_UI_EDITED_WHY_LEAVING);
  assert_int_equal(app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_BACK,
                              &in), 1);
  assert_true(in->edited);
  assert_true(first_of(PNUT_UI_EVENT_EDITED_TAG) <
              first_of(PNUT_UI_EVENT_INPUT_TAG));
}

static void quit(void)
{
  mark();
  steer('q');
}

static void test_editor_back_untouched(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, quit },
    { 400, NULL },
  };

  FAR const pnut_ui_input_t *in;
  FAR const pnut_ui_edited_t *ev;

  run(steps, 5);
  assert_int_equal(edited(&ev), 0);
  assert_int_equal(app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_BACK,
                              &in), 1);
  assert_false(in->edited);
}

/****************************************************************************
 * Name: test_editor_hidden
 *
 * Description:
 *   Home with a note typed into: its text goes up before Hidden, and the
 *   app reads it while kept warm.  Then, opened again and typed into,
 *   stopped: the text goes up before Stop, and the app reads it while it
 *   stops.
 ****************************************************************************/

static void type_home(void)
{
  mark();
  type("Q");
  ui_home(&g_ui);
}

static int g_hidden_at;
static int g_edited_at;

static void order(void)
{
  g_edited_at = first_of(PNUT_UI_EVENT_EDITED_TAG);
  g_hidden_at = first_of(PNUT_UI_EVENT_HIDDEN_TAG);
}

static void test_editor_hidden(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, type_home },
    { 400, order },
    { 410, read_it },
    { 600, NULL },
  };

  FAR const pnut_ui_edited_t *ev;

  run(steps, 7);
  assert_true(g_edited_at >= 0);
  assert_true(g_hidden_at > g_edited_at);
  assert_int_equal(edited(&ev), 1);
  assert_int_equal(ev->why, PNUT_UI_EDITED_WHY_LEAVING);
  assert_int_equal(g_read, PNUT_STATUS_OK);
  assert_string_equal(g_got, PACKING "Q");
}

static void type_stop(void)
{
  mark();
  type("S");
  host_cancel(host_app(&g_ui.host));
}

static void order_stop(void)
{
  g_edited_at = first_of(PNUT_UI_EVENT_EDITED_TAG);
  g_hidden_at = first_of(PNUT_UI_EVENT_STOP_TAG);
}

static void test_editor_stopped(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, type_stop },
    { 400, order_stop },
    { 410, read_it },
    { 600, NULL },
  };

  ui_times_default(&g_times);
  g_times.stop = 5000;            /* Still stopping when it reads */
  run(steps, 7);
  assert_true(g_edited_at >= 0);
  assert_true(g_hidden_at > g_edited_at);
  assert_int_equal(g_read, PNUT_STATUS_OK);
  assert_string_equal(g_got, PACKING "S");
}

/****************************************************************************
 * Name: test_editor_covered
 *
 * Description:
 *   The SIM PIN comes over a note typed into: its text goes up before
 *   Hidden, and the app reads it while covered.
 ****************************************************************************/

static char g_covered_top[16];

static void type_pin(void)
{
  mark();
  type("P");
  publish_sim(PNUT_TELEPHONY_INFO_SIM_NEEDS_PIN);
}

static void order_covered(void)
{
  strlcpy(g_covered_top, ui_top(&g_ui)->cls->name, sizeof(g_covered_top));
  order();
}

static void test_editor_covered(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, type_pin },
    { 500, order_covered },
    { 510, read_it },
    { 700, NULL },
  };

  run(steps, 7);
  assert_string_equal(g_covered_top, g_scr_pin.name);
  assert_true(g_edited_at >= 0);
  assert_true(g_hidden_at > g_edited_at);
  assert_int_equal(g_read, PNUT_STATUS_OK);
  assert_string_equal(g_got, PACKING "P");
}

/****************************************************************************
 * Name: test_editor_events_wait
 *
 * Description:
 *   An app that reads no event, its queue all but full: Home with a note
 *   typed into sends no Edited, which would take the app off; it is kept
 *   warm, Hidden its last event.
 ****************************************************************************/

static void open_no_credit(void)
{
  app_open(&g_app, NULL, 1);      /* Welcome, then nothing read */
}

static void backs(void)
{
  int i;

  for (i = 0; i < HOST_EVENTS - 1; i++)
    {
      cancel();                   /* Back, each waiting */
    }

  type("W");
  ui_home(&g_ui);
}

static uint8_t g_slot_state;
static bool g_slot_connected;
static uint8_t g_slot_count;

static void look_slot(void)
{
  int i;

  for (i = 0; i < HOST_APPS; i++)
    {
      if (strcmp(g_ui.host.slots[i].id, FAKE_NOTES) == 0)
        {
          g_slot_state = g_ui.host.slots[i].state;
          g_slot_connected = g_ui.host.slots[i].connected;
          g_slot_count = g_ui.host.slots[i].count;
        }
    }
}

static void test_editor_events_wait(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_no_credit },
    { 200, show },
    { 400, backs },
    { 500, look_slot },
    { 600, NULL },
  };

  run(steps, 6);
  assert_int_equal(g_written, PNUT_STATUS_OK);
  assert_int_equal(g_slot_state, HOST_WARM);
  assert_true(g_slot_connected);
  assert_int_equal(g_slot_count, HOST_EVENTS);  /* The Backs and Hidden */
  assert_int_equal(g_app.ended, -1);
}

/****************************************************************************
 * Name: test_editor_read_only
 *
 * Description:
 *   Read-only (Note-Read, choice 1B): no frame, no cursor, no typing; whole
 *   lines in pages, Space and Shift+Space, S and W turning them, the page
 *   in the header; the app's line under a hairline; Enter is the app's
 *   primary action (Middle), Back plain; nothing goes up.
 ****************************************************************************/

static void show_read(void)
{
  int i;

  g_text[0] = '\0';
  for (i = 0; i < 6; i++)
    {
      strlcat(g_text, PACKING "\n\n", sizeof(g_text));
    }

  g_text_len = strlen(g_text);
  g_read_only = true;
  strcpy(g_title, "Packing list");
  strcpy(g_middle, "Edit");
  strcpy(g_line, "Trips \xc2\xb7 #hike \xc2\xb7 edited 13:40");
  show();
}

static void img_read(void)
{
  save("app-editor-read");
}

static char g_page1[12];
static char g_page2[12];
static int32_t g_scroll2;

static void page_on(void)
{
  look();
  strlcpy(g_page1, g_page, sizeof(g_page1));
  key(' ', false);
  look();
  strlcpy(g_page2, g_page, sizeof(g_page2));
  g_scroll2 = g_scroll;
}

static void img_read_2(void)
{
  save("app-editor-read-2");
}

static void page_back(void)
{
  input_key(&g_input, KEYMAP_SHIFT, true, true);
  key(' ', false);
  input_key(&g_input, KEYMAP_SHIFT, true, false);
  key('s', false);
  key('w', false);
}

static void enter_back(void)
{
  mark();
  key(KEYMAP_ENTER, true);
  key(KEYMAP_F3, true);
}

static void test_editor_read_only(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_read },
    { 400, look },
    { 410, img_read },
    { 500, page_on },
    { 510, img_read_2 },
    { 600, page_back },
    { 700, look },
    { 800, enter_back },
    { 900, NULL },
  };

  FAR const pnut_ui_input_t *in;
  FAR const pnut_ui_edited_t *ev;
  int n;

  run(steps, 11);
  assert_int_equal(g_written, PNUT_STATUS_OK);
  assert_false(g_typing);
  assert_string_equal(g_shown, g_text);
  assert_string_equal(g_keys[1], "Edit");
  assert_string_equal(g_keys[2], "Back");
  assert_string_equal(g_lineshown, g_line);
  assert_true(sscanf(g_page1, "1/%d", &n) == 1 && n > 2);
  assert_string_equal(g_page2 + 1, g_page1 + 1);  /* "2/n" */
  assert_int_equal(g_page2[0], '2');
  assert_int_equal(g_scroll2 % lv_font_get_line_height(&g_ui_text), 0);
  assert_string_equal(g_page, g_page1);   /* Back on the first */
  assert_int_equal(g_scroll, 0);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_MIDDLE, &in), 1);
  assert_int_equal(app_inputs(&g_app, g_from, PNUT_UI_INPUT_ACTION_BACK,
                              &in), 1);
  assert_false(in->edited);
  assert_int_equal(edited(&ev), 0);
}

/****************************************************************************
 * Name: test_editor_malformed
 *
 * Description:
 *   A Show past 32 KB, a chunk at another offset or past the size, does
 *   not hold together; a text sent up is not found by another serial, nor
 *   past its end.
 ****************************************************************************/

static void done_status(FAR struct pnut_ui_client_s *client, int status,
                        FAR const pnut_ui_reply_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  g_status1 = status;
  g_code1 = err != NULL ? err->code : 0;
}

static void show_too_long(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = NOTE;
  in.which_content = PNUT_UI_SHOW_REQUEST_EDITOR_TAG;
  in.content.editor.size = EDTEXT_MAX + 1;
  app_send_show(&g_app, &in);
}

static int g_too_long_status;
static uint32_t g_too_long_code;

static void show_ten(void)
{
  static pnut_ui_show_request_t in;

  g_too_long_status = g_app.status;
  g_too_long_code = g_app.code;
  memset(&in, 0, sizeof(in));
  in.screen = NOTE;
  in.which_content = PNUT_UI_SHOW_REQUEST_EDITOR_TAG;
  in.content.editor.size = 10;
  app_send_show(&g_app, &in);
}

static void chunk(uint32_t offset, size_t n)
{
  static pnut_ui_text_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = NOTE;
  in.offset = offset;
  in.text.size = n;
  memset(in.text.bytes, 'k', n);
  assert_int_equal(pnut_ui_text(&g_app.client, &in, 3000, done_status,
                                NULL), 0);
}

static int g_offset_status;
static int g_past_status;

static void chunk_elsewhere(void)
{
  chunk(5, 2);
}

static void chunk_past(void)
{
  g_offset_status = g_status1;
  chunk(0, 11);
}

static void read_status(FAR struct pnut_ui_client_s *client, int status,
                        FAR const pnut_ui_text_chunk_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  *(FAR int *)arg = status;
}

static int g_serial_status;
static int g_end_status;

static void read_wrong(void)
{
  pnut_ui_read_text_request_t in;
  FAR const pnut_ui_edited_t *ev;

  assert_int_equal(edited(&ev), 1);
  memset(&in, 0, sizeof(in));
  in.serial = ev->serial + 1;
  assert_int_equal(pnut_ui_read_text(&g_app.client, &in, 3000, read_status,
                                     &g_serial_status), 0);
  in.serial = ev->serial;
  in.offset = ev->size + 1;
  assert_int_equal(pnut_ui_read_text(&g_app.client, &in, 3000, read_status,
                                     &g_end_status), 0);
}

static void ten_and_done(void)
{
  g_past_status = g_status1;
  chunk(0, 10);
}

static void test_editor_malformed(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_too_long },
    { 300, show_ten },
    { 400, chunk_elsewhere },
    { 500, chunk_past },
    { 600, ten_and_done },
    { 700, done },
    { 800, read_wrong },
    { 900, look },
    { 1000, NULL },
  };

  run(steps, 11);
  assert_int_equal(g_too_long_status, PNUT_STATUS_INVALID);
  assert_int_equal(g_too_long_code, PNUT_UI_ERROR_CODE_MALFORMED);
  assert_int_equal(g_offset_status, PNUT_STATUS_INVALID);
  assert_int_equal(g_past_status, PNUT_STATUS_INVALID);
  assert_int_equal(g_status1, PNUT_STATUS_OK);
  assert_string_equal(g_shown, "kkkkkkkkkk");
  assert_int_equal(g_serial_status, PNUT_STATUS_NOTFOUND);
  assert_int_equal(g_end_status, PNUT_STATUS_INVALID);
}

/****************************************************************************
 * Name: test_editor_clean
 *
 * Description:
 *   A text with a NUL and a byte of no character is shown with "?" in
 *   their places, as it goes back up; the rest byte for byte.
 ****************************************************************************/

static void show_dirty(void)
{
  memcpy(g_text, "a\0b\xff" "c\\d\xc4", 8);
  g_text_len = 8;
  show();
}

static void test_editor_clean(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_dirty },
    { 300, look },
    { 310, done },
    { 400, read_it },
    { 600, NULL },
  };

  run(steps, 7);
  assert_string_equal(g_shown, "a?b?c\\d?");
  assert_int_equal(g_read, PNUT_STATUS_OK);
  assert_string_equal(g_got, "a?b?c\\d?");
  assert_false(g_read_ev.edited);
}

/****************************************************************************
 * Name: test_editor_sheet
 *
 * Description:
 *   A Confirm over the Editor takes the keys: typing waits under it, Enter
 *   confirms; once it is gone, letters type again.
 ****************************************************************************/

static void confirm_sheet(void)
{
  static pnut_ui_show_request_t in;

  memset(&in, 0, sizeof(in));
  in.screen = SHEET;
  in.sheet = true;
  in.which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  strcpy(in.content.confirm.question, "Discard your changes?");
  strcpy(in.content.confirm.detail, "The note goes back to how it was when "
         "you opened it.");
  strcpy(in.content.confirm.confirm, "Discard");
  app_send_show(&g_app, &in);
}

static bool g_typing_under;

static void enter_sheet(void)
{
  look();
  g_typing_under = g_typing;
  mark();
  key(KEYMAP_ENTER, true);
}

static void type_after(void)
{
  type("z");
}

static void test_editor_sheet(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show },
    { 300, confirm_sheet },
    { 400, enter_sheet },
    { 500, type_after },
    { 600, look },
    { 700, NULL },
  };

  FAR const pnut_ui_input_t *in;

  run(steps, 8);
  assert_false(g_typing_under);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_CONFIRMED, &in), 1);
  assert_int_equal(in->screen, SHEET);
  assert_true(g_typing);
  assert_string_equal(g_shown, PACKING "z");
}

/****************************************************************************
 * Name: test_editor_option
 *
 * Description:
 *   An option chosen with the text typed into: the text goes up first.
 ****************************************************************************/

static void show_options(void)
{
  g_noptions = 1;
  show();
}

static void type_option(void)
{
  mark();
  type("+");
  input_key(&g_input, KEYMAP_ALT, true, true);
  key(KEYMAP_ENTER, true);
  input_key(&g_input, KEYMAP_ALT, true, false);
}

static void choose(void)
{
  type("p");
}

static void test_editor_option(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_options },
    { 300, type_option },
    { 1000, choose },
    { 1100, look },
    { 1200, NULL },
  };

  FAR const pnut_ui_input_t *in;
  FAR const pnut_ui_edited_t *ev;

  run(steps, 7);
  assert_int_equal(app_inputs(&g_app, g_from,
                              PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, &in), 1);
  assert_int_equal(in->option, OPT_PIN);
  assert_int_equal(edited(&ev), 1);
  assert_true(first_of(PNUT_UI_EVENT_EDITED_TAG) <
              first_of(PNUT_UI_EVENT_INPUT_TAG));
  assert_string_equal(g_shown, PACKING "+");
  assert_string_equal(g_keys[0], "Options");
}

/****************************************************************************
 * Name: test_editor_cursor_given
 *
 * Description:
 *   The cursor where the app puts it (a byte offset, inside a character
 *   counting as after it): typing goes there.
 ****************************************************************************/

static void show_at(void)
{
  strcpy(g_text, "\xc4\x85" "bc");
  g_text_len = 4;
  g_has_cursor = true;
  g_cursor = 2;                   /* After "ą" */
  show();
}

static void type_x(void)
{
  type("x");
}

static void test_editor_cursor_given(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_at },
    { 300, type_x },
    { 400, look },
    { 500, NULL },
  };

  run(steps, 6);
  assert_string_equal(g_shown, "\xc4\x85" "xbc");
  assert_int_equal(g_pos, 2);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_editor_shown, setup, teardown),
    cmocka_unit_test_setup_teardown(test_editor_one_draw, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_editor_new, setup, teardown),
    cmocka_unit_test_setup_teardown(test_editor_keys, setup, teardown),
    cmocka_unit_test_setup_teardown(test_editor_long, setup, teardown),
    cmocka_unit_test_setup_teardown(test_editor_pause, setup, teardown),
    cmocka_unit_test_setup_teardown(test_editor_live, setup, teardown),
    cmocka_unit_test_setup_teardown(test_editor_reread, setup, teardown),
    cmocka_unit_test_setup_teardown(test_editor_back, setup, teardown),
    cmocka_unit_test_setup_teardown(test_editor_back_untouched, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_editor_hidden, setup, teardown),
    cmocka_unit_test_setup_teardown(test_editor_stopped, setup, teardown),
    cmocka_unit_test_setup_teardown(test_editor_covered, setup, teardown),
    cmocka_unit_test_setup_teardown(test_editor_events_wait, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_editor_read_only, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_editor_malformed, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_editor_clean, setup, teardown),
    cmocka_unit_test(test_edtext_size),
    cmocka_unit_test_setup_teardown(test_editor_sheet, setup, teardown),
    cmocka_unit_test_setup_teardown(test_editor_option, setup, teardown),
    cmocka_unit_test_setup_teardown(test_editor_cursor_given, setup,
                                    teardown),
  };

  return cmocka_run_group_tests_name("ui_editor", tests, NULL, NULL);
}
