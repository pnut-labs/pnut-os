/****************************************************************************
 * pnut-os/tests/unit/fake_board.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* For the Board's tests (test_ui_board.c, test_ui_board_line.c): a made-up
 * app that plays a game of fake_games.h on it, its manifest and pictures
 * installed; what it shows and answers; the squares tapped and dragged; and
 * what it was told, looked at.  For one test program, as fake_app.h.
 */

#ifndef __PNUT_OS_TESTS_UNIT_FAKE_BOARD_H
#define __PNUT_OS_TESTS_UNIT_FAKE_BOARD_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include "fake_app.h"
#include "fake_games.h"

#include "apptpl.h"
#include "blocks.h"
#include "keymap.h"
#include "squares.h"
#include "text.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define BOARD     7               /* The Board's screen id */
#define SHEET     8
#define OTHER     9
#define OPT_UNDO  1
#define OPT_NEW   2
#define AREA_Y    44

#define DOT       " \xc2\xb7 "
#define CHOSEN    PNUT_UI_INPUT_ACTION_SQUARE_CHOSEN
#define MOVED     PNUT_UI_INPUT_ACTION_PIECE_MOVED
#define CURSOR    PNUT_UI_INPUT_ACTION_CURSOR_MOVED

/* The squares, from 0, by their names on a board of 8 by 8 whose rows are
 * 8 to 1 from the top
 */

#define SQ(name)  ((8 - ((name)[1] - '0')) * 8 + (name)[0] - 'a')

/****************************************************************************
 * Public Data
 ****************************************************************************/

static const int g_templates[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_BOARD,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST
};

static bool g_seen[16];
static struct game_s g_game;
static int g_from;                /* The first event not looked at */
static int g_played;              /* The first the app has not taken */
static pnut_ui_show_request_t g_show;
static pnut_ui_update_request_t g_update;
static FAR const char *g_middle;
static uint16_t g_credit;
static char g_folder[96];         /* The app's own files' */

/****************************************************************************
 * Inline Functions
 ****************************************************************************/

/* The app's manifest, with its three sets of pictures, the stones keeping
 * their colours, and their files, those the build made of pictures/; and
 * the internet, for its sheet
 */

static void install(void)
{
  static FAR const char * const names[] =
  {
    "men", "stones", "lamps"
  };

  static FAR const char * const files[] =
  {
    "draughts.pic", "reversi.pic", "lamps.pic"
  };

  static FAR const char * const letters[] =
  {
    "wWbB", "LD", "xX"
  };

  static const uint32_t sizes[] =
  {
    22, 20, 18
  };

  static pnut_app_manifest_t m;
  uint8_t buf[512];
  pb_ostream_t out = pb_ostream_from_buffer(buf, sizeof(buf));
  char cmd[512];
  char path[160];
  FILE *f;
  int i;

  memset(&m, 0, sizeof(m));
  strcpy(m.icon, "twofold");
  strcpy(m.name, "Games");
  m.templates_count = sizeof(g_templates) / sizeof(g_templates[0]);
  for (i = 0; i < m.templates_count; i++)
    {
      m.templates[i] = g_templates[i];
    }

  m.pictures_count = 3;
  for (i = 0; i < 3; i++)
    {
      strcpy(m.pictures[i].name, names[i]);
      strcpy(m.pictures[i].file, files[i]);
      strcpy(m.pictures[i].letters, letters[i]);
      m.pictures[i].size = sizes[i];
    }

  m.pictures[1].keep_colours = true;    /* The stones: whose is which */
  m.has_internet = true;
  m.internet.reasons_count = 1;
  strcpy(m.internet.reasons[0], "playing with a friend far away");
  m.internet.hosts_count = 1;
  strcpy(m.internet.hosts[0], "play.example.com");

  assert_true(pb_encode(&out, PNUT_APP_MANIFEST_FIELDS, &m));
  snprintf(path, sizeof(path), "%s/%s.manifest", g_apps, FAKE_NOTES);
  f = fopen(path, "wb");
  assert_non_null(f);
  assert_int_equal(fwrite(buf, 1, out.bytes_written, f), out.bytes_written);
  fclose(f);

  snprintf(g_folder, sizeof(g_folder), "%s/files", g_dir);
  snprintf(cmd, sizeof(cmd), "mkdir -p %s/%s && cp %s/*.pic %s/%s/",
           g_folder, FAKE_NOTES, PICTURES_DIR, g_folder, FAKE_NOTES);
  assert_int_equal(system(cmd), 0);
  g_files = g_folder;
}

static FAR struct tpl_board_s *board(void)
{
  return &((FAR struct app_scr_s *)ui_top(&g_ui)->state)->t.board;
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

/* The middle of a square on the screen */

static void square_at(int i, FAR int16_t *x, FAR int16_t *y)
{
  FAR struct squares_s *b = &board()->squares;

  *x = b->x + i % b->columns * b->side + b->side / 2;
  *y = AREA_Y + b->y + i / b->columns * b->side + b->side / 2;
}

static void tap_square(int i)
{
  int16_t x;
  int16_t y;

  square_at(i, &x, &y);
  tap(x, y);
}

static void drag(int from, int to)
{
  int16_t x0;
  int16_t y0;
  int16_t x1;
  int16_t y1;

  square_at(from, &x0, &y0);
  square_at(to, &x1, &y1);
  input_touch(&g_input, x0, y0, true);
  input_touch(&g_input, (x0 + x1) / 2, (y0 + y1) / 2, true);
  input_touch(&g_input, x1, y1, true);
  input_touch(&g_input, x1, y1, false);
}

static void connect_app(void)
{
  app_connect(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, NULL, g_credit);
}

static void mark(void)
{
  g_from = g_app.nevents;
}

/* The n-th event told since mark(), of those that are not the cursor's:
 * what it is, its squares by their numbers from 0, -1 for none
 */

static FAR const pnut_ui_input_t *told(int n)
{
  int i;

  for (i = g_from; i < g_app.nevents; i++)
    {
      if (g_app.events[i].which_kind == PNUT_UI_EVENT_INPUT_TAG &&
          g_app.events[i].kind.input.action != CURSOR && n-- == 0)
        {
          return &g_app.events[i].kind.input;
        }
    }

  return NULL;
}

static bool is_told(int n, int action, int from, int square)
{
  FAR const pnut_ui_input_t *in = told(n);

  return in != NULL && in->action == action && in->screen == BOARD &&
         (int)in->from - 1 == from && (int)in->square - 1 == square &&
         in->serial != 0;
}

/* The n-th text told since mark(), and whether it is this one */

static FAR const pnut_ui_text_t *typed(int n)
{
  int i;

  for (i = g_from; i < g_app.nevents; i++)
    {
      if (g_app.events[i].which_kind == PNUT_UI_EVENT_TEXT_TAG && n-- == 0)
        {
          return &g_app.events[i].kind.text;
        }
    }

  return NULL;
}

static bool is_typed(int n, FAR const char *text, bool submitted)
{
  FAR const pnut_ui_text_t *in = typed(n);

  return in != NULL && in->screen == BOARD && in->serial != 0 &&
         in->live == !submitted && in->submitted == submitted &&
         strcmp(in->text, text) == 0;
}

/* A Show of the board, and an Update of it, of the game as it stands; and
 * of a board made by hand
 */

static FAR pnut_ui_show_request_t *show_begin(void)
{
  FAR pnut_ui_show_request_t *in = &g_show;

  memset(in, 0, sizeof(*in));
  in->screen = BOARD;
  strcpy(in->title, "You vs Rowan");
  strcpy(in->middle, g_middle);
  in->options_count = 2;
  in->options[0].id = OPT_UNDO;
  strcpy(in->options[0].label, "Undo");
  strcpy(in->options[0].letter, "u");
  in->options[1].id = OPT_NEW;
  strcpy(in->options[1].label, "New game");
  strcpy(in->options[1].letter, "n");
  in->has_tag = true;
  strcpy(in->tag.text, "7" DOT "white");
  in->which_content = PNUT_UI_SHOW_REQUEST_BOARD_TAG;
  return in;
}

static FAR pnut_ui_update_request_t *update_begin(void)
{
  FAR pnut_ui_update_request_t *in = &g_update;

  memset(in, 0, sizeof(*in));
  in->screen = BOARD;
  in->which_change = PNUT_UI_UPDATE_REQUEST_BOARD_TAG;
  return in;
}

static void show_game(void)
{
  FAR pnut_ui_show_request_t *in = show_begin();

  game_board(&g_game, &in->content.board, 0);
  g_played = g_app.nevents;
  app_send_show(&g_app, in);
}

/* The app takes the squares told since it last did, and the texts typed,
 * and answers each; a move typed and played goes off the line, and while
 * one is typed the middle softkey is named for it
 */

static void play(void)
{
  FAR const pnut_ui_input_t *in;
  FAR const pnut_ui_text_t *text;
  FAR pnut_ui_update_request_t *out;
  bool played;

  for (; g_played < g_app.nevents; g_played++)
    {
      text = &g_app.events[g_played].kind.text;
      if (g_app.events[g_played].which_kind == PNUT_UI_EVENT_TEXT_TAG)
        {
          played = game_text(&g_game, text);
          out = update_begin();
          out->which_change = PNUT_UI_UPDATE_REQUEST_MIDDLE_TAG;
          strcpy(out->change.middle.label, g_game.typed[0] != '\0' ?
                                           "Move" : g_middle);
          app_send_update(&g_app, out);
          out = update_begin();
          game_board(&g_game, &out->change.board, text->serial);
          out->change.board.clear = played;
          app_send_update(&g_app, out);
          continue;
        }

      in = &g_app.events[g_played].kind.input;
      if (g_app.events[g_played].which_kind == PNUT_UI_EVENT_INPUT_TAG &&
          (in->action == CHOSEN || in->action == MOVED))
        {
          game_take(&g_game, in);
          out = update_begin();
          game_board(&g_game, &out->change.board, in->serial);
          app_send_update(&g_app, out);
        }
    }
}

/* The serial of the square told and not answered, 0 for none, or with no
 * board on screen; the square drawn picked up, from 0
 */

static uint32_t board_asked(void)
{
  return ui_top(&g_ui)->cls == &g_scr_app ? board()->asked : 0;
}

static int board_picked_up(void)
{
  int i;

  for (i = 0; i < board()->in.marks.size; i++)
    {
      if ((board()->in.marks.bytes[i] &
           PNUT_UI_BOARD_MARK_PICKED_UP) != 0)
        {
          return i;
        }
    }

  return GAME_NONE;
}

/* The board as it is, naming a serial, or none */

static void answer(uint32_t serial)
{
  FAR pnut_ui_update_request_t *out = update_begin();

  game_board(&g_game, &out->change.board, serial);
  app_send_update(&g_app, out);
}

/* Where the cursor was last told to be since mark(), and how many times */

static int g_cursors;

static FAR const pnut_ui_input_t *cursor_last(void)
{
  FAR const pnut_ui_input_t *in;

  g_cursors = app_inputs(&g_app, g_from, CURSOR, &in);
  return in;
}

/* Whether the system UI waits for the app: its "Waiting for", or the like */

static bool waiting_up(void)
{
  return ui_top(&g_ui)->cls == &g_scr_opening;
}

static int board_setup(void **state)
{
  fake_setup(state);
  memset(g_seen, 0, sizeof(g_seen));
  game_start(&g_game, false);
  g_middle = "Moves";
  g_credit = 48;
  g_from = 0;
  g_played = 0;
  install();
  return 0;
}

#endif /* __PNUT_OS_TESTS_UNIT_FAKE_BOARD_H */
