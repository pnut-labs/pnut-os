/****************************************************************************
 * pnut-os/tests/unit/test_chessapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Chess app (chessapp.c, chesswords.c) against a fake system UI, which
 * keeps the screen as the app's Shows and Updates make it, and a fake
 * engine, which plays the moves a test gives and thinks for as long as it
 * is told to: the games' list, New game, moves typed, tapped, dragged and
 * made with the cursor, promotions, hints, moves taken back, draws, each
 * end's words, the moves' list; the games on flash, a restart in the middle
 * of one and of a think, a save or a delete that fails, a file that holds no
 * game, or one of a Chess to come; a sheet, which nothing but its answer
 * takes away.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/timer.h>

#include "chessapp.h"
#include "pnut_internal.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define DOT       " \xc2\xb7 "
#define ARROW     " \xe2\x86\x92 "
#define DOTS      "\xe2\x80\xa6"
#define THINKING  "thinking" DOTS

#define BOX       PNUT_UI_BOARD_MARK_BOX
#define TRIANGLES PNUT_UI_BOARD_MARK_TRIANGLES
#define BRACKETS  PNUT_UI_BOARD_MARK_BRACKETS
#define PICKED    PNUT_UI_BOARD_MARK_PICKED_UP
#define DASHED    PNUT_UI_BOARD_MARK_DASHED

/* The steps, one each so many ms, after the app has had time to open.  Not
 * while the worker writes or reads a game's file, or the fake engine finds
 * its move: a busy computer takes longer for these than a step, and the
 * tests' clock leaves out the pauses of the loop's thread alone.  A step
 * comes so many ms after such a job was last seen; after so many, anyway.
 */

#define STEP_FIRST    200
#define STEP_EVERY    80
#define STEP_LOOK     5
#define STEP_SETTLED  20
#define STEP_PATIENCE 10000
#define STEPS_MAX     64

#define THINKS_MAX  64
#define NOW         1790078820    /* 2026-09-22 12:07 UTC */

/****************************************************************************
 * Private Types
 ****************************************************************************/

typedef CODE void (*step_t)(void);

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[64];
static char g_games[80];
static FAR struct pnut_loop_s *g_loop;
static struct chessapp_s *g_app;
static uint32_t g_now;
static uint32_t g_random;
static step_t g_steps[STEPS_MAX];
static int g_step;                /* The next one */
static uint64_t g_step_at;        /* When it is due, by pnut_now() */
static uint64_t g_worked;         /* When the worker was last seen to work */

/* The fake system UI: the screen and the sheet over it as they stand */

static struct pnut_ui_server_s g_ui;
static struct pnut_stream_s g_stream;
static bool g_streaming;
static uint32_t g_level;
static pnut_ui_show_request_t g_screen;
static pnut_ui_show_request_t g_sheet;
static bool g_sheet_up;
static int g_shows;
static int g_updates;
static int g_leaves;
static uint32_t g_serial;         /* The last told */
static uint32_t g_answer;         /* The last answered */
static bool g_cleared;            /* Whether its text was taken off */
static bool g_refuse;             /* The next sheet is refused */
static uint8_t g_token[2];        /* The resume token, and its size */
static int g_ntoken;
static int g_reason;              /* Welcome's */

/* The fake engine: its moves in turn, NULL or none the first legal one */

static FAR const char *const *g_replies;
static int g_score;
static int g_depth;
static atomic_int g_thinks;
static atomic_bool g_hold;        /* It thinks until this is off */
static atomic_bool g_deaf;        /* ... though told to stop: a busy worker */
static atomic_int g_blank;        /* Thinks that give no move, to come */
static struct chess_think_s g_asked[THINKS_MAX];
static int g_no_engine;           /* Engines there is no memory for */

/* A game's file made slow, a FIFO, and what it holds in the end */

static char g_slow[96];
static bool g_slowed;
static uint8_t g_fed[CHESSSTORE_BUF];
static int g_nfed;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint32_t fake_now(void)
{
  return g_now;
}

static uint32_t fake_random(void)
{
  return g_random;
}

/* chess_engine_new(), as chessapp.c calls it (the linker's --wrap) */

FAR struct chess_engine_s *__real_chess_engine_new(size_t table);

FAR struct chess_engine_s *__wrap_chess_engine_new(size_t table)
{
  if (g_no_engine > 0)
    {
      g_no_engine--;
      return NULL;
    }

  return __real_chess_engine_new(table);
}

/* The slow file, whose reader waits, if there is one; it gets its bytes */

static void slow_start(void)
{
  assert_int_equal(unlink(g_slow), 0);
  assert_int_equal(mkfifo(g_slow, 0600), 0);
  g_slowed = true;
}

static void slow_end(void)
{
  struct stat st;
  int fd;

  g_slowed = false;
  if (stat(g_slow, &st) == 0 && S_ISFIFO(st.st_mode))
    {
      fd = open(g_slow, O_WRONLY | O_NONBLOCK);
      if (fd >= 0)
        {
          assert_int_equal(write(fd, g_fed, g_nfed), g_nfed);
          close(fd);
        }
    }
}

static void fake_think(FAR struct chess_engine_s *e,
                       FAR const struct chess_think_s *t,
                       FAR struct chess_result_s *r)
{
  int n = atomic_load(&g_thinks);
  struct chess_moves_s moves;
  struct chess_pos_s pos = t->pos;
  FAR const char *text = NULL;
  int i;

  assert_true(n < THINKS_MAX);
  g_asked[n] = *t;
  atomic_store(&g_thinks, n + 1);
  while (atomic_load(&g_hold) &&
         (atomic_load(&g_deaf) || !atomic_load(t->cancel)))
    {
      usleep(500);
    }

  if (atomic_load(&g_blank) > 0)
    {
      atomic_fetch_sub(&g_blank, 1);
      memset(r, 0, sizeof(*r));
      return;
    }

  for (i = 0; g_replies != NULL && g_replies[i] != NULL; i++)
    {
      text = i == n ? g_replies[i] : text;
    }

  memset(r, 0, sizeof(*r));
  chess_legal(&pos, &moves);
  r->move = text != NULL && n < i ? chess_parse(&pos, text) : moves.move[0];
  assert_int_not_equal(r->move, CHESS_NOMOVE);
  r->best       = r->move;
  r->score      = g_score;
  r->best_score = g_score;
  r->depth      = g_depth;
  r->stopped    = atomic_load(t->cancel);
}

static void ui_ready(FAR struct pnut_stream_s *stream, FAR void *arg)
{
}

static void ui_closed(FAR struct pnut_stream_s *stream, int status,
                      FAR void *arg)
{
  g_streaming = false;
}

static void push(FAR const pnut_ui_event_t *ev)
{
  assert_true(g_streaming);
  assert_int_equal(pnut_ui_open_push(&g_ui, &g_stream, ev), 0);
}

static void ui_open(FAR struct pnut_ui_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_ui_open_request_t *in, FAR void *arg)
{
  pnut_ui_event_t ev;

  g_level = in->level;
  assert_int_equal(pnut_ui_open_accept(server, req, &g_stream, ui_ready,
                                       ui_closed, NULL), 0);
  g_streaming = true;
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_WELCOME_TAG;
  ev.kind.welcome.level  = 7;
  ev.kind.welcome.reason = g_reason;
  if (g_reason == PNUT_UI_WELCOME_REASON_RESUMED)
    {
      ev.kind.welcome.token.size = g_ntoken;
      memcpy(ev.kind.welcome.token.bytes, g_token, g_ntoken);
    }

  push(&ev);
}

static void ui_ok(FAR const struct pnut_request_s *req,
                  CODE int (*reply)(FAR struct pnut_ui_server_s *,
                                    FAR const struct pnut_request_s *, int,
                                    FAR const pnut_ui_reply_t *))
{
  pnut_ui_reply_t out;

  memset(&out, 0, sizeof(out));
  reply(&g_ui, req, PNUT_STATUS_OK, &out);
}

static void board_taken(FAR const pnut_ui_board_t *b)
{
  int picked = 0;
  int i;

  assert_int_equal(b->rows, 8);
  assert_int_equal(b->columns, 8);
  assert_int_equal(b->shade, PNUT_UI_BOARD_SHADE_SHADED);
  assert_string_equal(b->pictures, "chess");
  assert_int_equal(strlen(b->squares), 64);
  for (i = 0; i < 64; i++)
    {
      picked += (b->marks.bytes[i] & PICKED) != 0;
    }

  assert_true(picked <= 1);
  if (b->answers != 0)
    {
      g_answer  = b->answers;
      g_cleared = b->clear;
    }
}

static void ui_show(FAR struct pnut_ui_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_ui_show_request_t *in, FAR void *arg)
{
  if (in->sheet && g_refuse)
    {
      g_refuse = false;
      pnut_ui_fail(server, req, PNUT_STATUS_INTERNAL, 0, "no memory");
      return;
    }

  g_shows++;
  if (in->sheet)
    {
      assert_false(g_sheet_up);   /* Never in the place of another */
      g_sheet    = *in;
      g_sheet_up = true;
    }
  else
    {
      g_screen   = *in;
      g_sheet_up = false;
      if (in->which_content == PNUT_UI_SHOW_REQUEST_BOARD_TAG)
        {
          board_taken(&in->content.board);
        }
    }

  ui_ok(req, pnut_ui_show_reply);
}

static void ui_update(FAR struct pnut_ui_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_ui_update_request_t *in,
                      FAR void *arg)
{
  FAR pnut_ui_list_t *list = &g_screen.content.list;
  int i;

  g_updates++;
  assert_int_equal(in->screen, g_screen.screen);
  assert_false(in->now);          /* The system UI's, never the app's */
  assert_false(in->quiet);
  switch (in->which_change)
    {
      case PNUT_UI_UPDATE_REQUEST_BOARD_TAG:
        assert_int_equal(g_screen.which_content,
                         PNUT_UI_SHOW_REQUEST_BOARD_TAG);
        g_screen.content.board = in->change.board;
        board_taken(&in->change.board);
        break;

      case PNUT_UI_UPDATE_REQUEST_MIDDLE_TAG:
        strcpy(g_screen.middle, in->change.middle.label);
        g_screen.middle_off = in->change.middle.off;
        break;

      case PNUT_UI_UPDATE_REQUEST_TAG_TAG:
        g_screen.tag = in->change.tag;
        break;

      case PNUT_UI_UPDATE_REQUEST_ROW_TAG:
        for (i = 0; list->rows[i].id != in->change.row.id; i++)
          {
            assert_true(i < list->rows_count);
          }

        list->rows[i] = in->change.row;
        break;

      default:
        fail();
    }

  ui_ok(req, pnut_ui_update_reply);
}

static void ui_rows(FAR struct pnut_ui_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_ui_rows_request_t *in, FAR void *arg)
{
  assert_int_equal(in->screen, CHESSAPP_GAMES);
  assert_int_equal(in->first, 20);
  g_screen.content.list.rows_count = in->rows_count;
  memcpy(g_screen.content.list.rows, in->rows, sizeof(in->rows));
  ui_ok(req, pnut_ui_rows_reply);
}

static void ui_resume(FAR struct pnut_ui_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_ui_resume_request_t *in, FAR void *arg)
{
  g_ntoken = in->token.size;
  assert_true(g_ntoken <= 2);
  memcpy(g_token, in->token.bytes, g_ntoken);
  ui_ok(req, pnut_ui_resume_reply);
}

static void ui_leave(FAR struct pnut_ui_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_ui_leave_request_t *in, FAR void *arg)
{
  g_leaves++;
  ui_ok(req, pnut_ui_leave_reply);
}

static const struct pnut_ui_handlers_s g_ui_handlers =
{
  .open   = ui_open,
  .show   = ui_show,
  .update = ui_update,
  .rows   = ui_rows,
  .resume = ui_resume,
  .leave  = ui_leave,
};

/* The board on screen, its squares by their names, whichever way it is
 * turned
 */

static FAR const pnut_ui_board_t *board(void)
{
  assert_int_equal(g_screen.which_content, PNUT_UI_SHOW_REQUEST_BOARD_TAG);
  return &g_screen.content.board;
}

static int at(FAR const char *name)
{
  FAR const pnut_ui_board_t *b = board();
  FAR const char *column = strchr(b->column_labels, name[0]);
  FAR const char *row = strchr(b->row_labels, name[1]);

  assert_non_null(column);
  assert_non_null(row);
  return (row - b->row_labels) * 8 + (column - b->column_labels);
}

static char piece(FAR const char *name)
{
  return board()->squares[at(name)];
}

static int marks(FAR const char *name)
{
  return board()->marks.bytes[at(name)];
}

/* How many squares have a mark */

static int marked(int mark)
{
  int n = 0;
  int i;

  for (i = 0; i < 64; i++)
    {
      n += (board()->marks.bytes[i] & mark) != 0;
    }

  return n;
}

static void line_is(FAR const char *left, FAR const char *right)
{
  assert_string_equal(board()->line.left, left);
  assert_string_equal(board()->line.right, right);
}

static bool option_there(uint32_t id, FAR const char *letter)
{
  int i;

  for (i = 0; i < g_screen.options_count; i++)
    {
      if (g_screen.options[i].id == id)
        {
          assert_string_equal(g_screen.options[i].letter, letter);
          return true;
        }
    }

  return false;
}

/* Events the fake system UI sends */

static void input_on(uint32_t screen, int action, uint32_t row,
                     uint32_t option)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = screen;
  ev.kind.input.action = action;
  ev.kind.input.row    = row;
  ev.kind.input.option = option;
  push(&ev);
}

static void input(int action, uint32_t row, uint32_t option)
{
  input_on(g_screen.screen, action, row, option);
}

static void squares(int action, FAR const char *from, FAR const char *to,
                    bool serial)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = CHESSAPP_BOARD;
  ev.kind.input.action = action;
  ev.kind.input.from   = from != NULL ? at(from) + 1 : 0;
  ev.kind.input.square = to != NULL ? at(to) + 1 : 0;
  ev.kind.input.serial = serial ? ++g_serial : 0;
  push(&ev);
}

static void chosen(FAR const char *to)
{
  squares(PNUT_UI_INPUT_ACTION_SQUARE_CHOSEN, NULL, to, true);
}

static void moved(FAR const char *from, FAR const char *to)
{
  squares(PNUT_UI_INPUT_ACTION_PIECE_MOVED, from, to, true);
}

static void cursor(FAR const char *to)
{
  squares(PNUT_UI_INPUT_ACTION_CURSOR_MOVED, NULL, to, false);
}

static void middle(FAR const char *on)
{
  squares(PNUT_UI_INPUT_ACTION_MIDDLE, NULL, on, false);
}

static void typed(FAR const char *text, bool submitted)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_TEXT_TAG;
  ev.kind.text.screen    = CHESSAPP_BOARD;
  ev.kind.text.live      = !submitted;
  ev.kind.text.submitted = submitted;
  ev.kind.text.serial    = ++g_serial;
  strcpy(ev.kind.text.text, text);
  push(&ev);
}

static void event(pb_size_t kind)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = kind;
  push(&ev);
}

static void option(uint32_t id)
{
  input(PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 0, id);
}

static void sheet(int action, uint32_t row)
{
  g_sheet_up = false;
  input_on(g_sheet.screen, action, row, 0);
}

static void asks(FAR const char *question)
{
  assert_true(g_sheet_up);
  assert_string_equal(g_sheet.content.confirm.question, question);
}

static void back(void)
{
  input(PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static void stop(void)
{
  event(PNUT_UI_EVENT_STOP_TAG);
}

static void nothing(void)
{
}

/* Whether the worker is at something that ends by itself: not a think held,
 * nor the engine's own, nor a file made slow
 */

static bool working(void)
{
  switch (g_app->busy)
    {
      case CHESSAPP_IDLE:
        return false;

      case CHESSAPP_THINKING:
        return g_app->brain.think == fake_think && !atomic_load(&g_hold);

      default:
        return !g_slowed;
    }
}

static void step_timer(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  uint64_t now = pnut_now();
  step_t step;

  if (working())
    {
      g_worked = now;
    }

  if (now < g_step_at || (now < g_worked + STEP_SETTLED &&
                          now < g_step_at + STEP_PATIENCE))
    {
      return;
    }

  step      = g_steps[g_step++];
  g_step_at = now + STEP_EVERY;
  if (step != NULL)
    {
      step();
    }
  else
    {
      pnut_timer_cancel(loop, timer);
      pnut_loop_stop(loop, 0);
    }
}

/* The run over, by itself or by a step that failed */

static void run_end(void)
{
  slow_end();
  atomic_store(&g_deaf, false);
  atomic_store(&g_app->brain.cancel, true);
  pnut_ui_close(&g_ui);
  pnut_loop_destroy(g_loop);
  chessapp_free(g_app);
  free(g_app);
  g_app = NULL;
}

/* The app run, a step each STEP_EVERY ms, then stopped as a program is told
 * to (SIGTERM): the loop, without the system UI's Stop
 */

static void run_steps(FAR const step_t *steps, int nsteps)
{
  struct pnut_loop_config_s config;

  assert_true(nsteps < STEPS_MAX);
  memcpy(g_steps, steps, nsteps * sizeof(steps[0]));
  g_steps[nsteps] = NULL;
  g_step   = 0;
  g_worked = 0;
  g_slowed = false;
  memset(&g_screen, 0, sizeof(g_screen));
  g_sheet_up = false;
  g_serial   = 0;
  g_answer   = 0;
  atomic_store(&g_thinks, 0);

  g_app = calloc(1, sizeof(*g_app));
  assert_non_null(g_app);
  pnut_loop_defaults(&config);
  config.rundir  = g_dir;
  config.timers  = 9;
  config.workers = 1;
  config.jobs    = 2;
  assert_int_equal(pnut_loop_create(&config, &g_loop), 0);
  assert_int_equal(pnut_ui_serve(g_loop, CHESSAPP_UI, 0, &g_ui_handlers,
                                 NULL, &g_ui), 0);
  chessapp_init(g_app);
  g_app->dir         = g_games;
  g_app->now         = fake_now;
  g_app->random      = fake_random;
  g_app->brain.think = fake_think;
  assert_int_equal(pnut_module_add(g_loop, &g_app->module), 0);
  g_step_at = pnut_now() + STEP_FIRST;
  assert_int_equal(pnut_timer_start(g_loop, STEP_LOOK, STEP_LOOK, step_timer,
                                    NULL, NULL), 0);
  pnut_loop_run(g_loop);
  run_end();
}

#define RUN(steps) run_steps(steps, sizeof(steps) / sizeof((steps)[0]))

/* A game on flash before the app starts: from the start, or from a FEN, its
 * moves as typed, "" for none.  The game a number has there now.
 */

static struct chess_game_s g_kept;

static void keep_game(uint16_t number)
{
  uint8_t buf[CHESSSTORE_BUF];
  int n = chess_game_save(&g_kept, buf, sizeof(buf));

  assert_true(n > 0);
  assert_int_equal(chessstore_write(g_games, number, buf, n), 0);
}

static void make(int level, int colour, FAR const char *fen,
                 FAR const char *moves)
{
  char one[16];
  size_t n;

  if (fen != NULL)
    {
      assert_int_equal(chess_game_new_fen(&g_kept, fen), 0);
    }
  else
    {
      chess_game_new(&g_kept);
    }

  g_kept.meta.level   = level;
  g_kept.meta.colour  = colour;
  g_kept.meta.started = NOW - 1000;
  g_kept.meta.last    = NOW - 1000;
  for (; *moves != '\0'; moves += n + (moves[n] == ' '))
    {
      n = strcspn(moves, " ");
      memcpy(one, moves, n);
      one[n] = '\0';
      assert_int_equal(chess_game_play(&g_kept,
                                       chess_parse(&g_kept.pos, one)), 0);
    }
}

static void keep(uint16_t number, int level, int colour,
                 FAR const char *fen, FAR const char *moves)
{
  make(level, colour, fen, moves);
  keep_game(number);
}

static FAR const struct chess_game_s *kept(uint16_t number)
{
  static uint8_t buf[CHESSSTORE_BUF];
  int n = chessstore_read(g_games, number, buf);

  assert_true(n > 0);
  assert_int_equal(chess_game_load(&g_kept, buf, n), 0);
  return &g_kept;
}

/* The first game of the list opened */

static void open_first(void)
{
  input(PNUT_UI_INPUT_ACTION_ROW_OPENED,
        g_screen.content.list.rows[0].id, 0);
}

static int setup(void **state)
{
  strcpy(g_dir, "/tmp/pnut-chessapp-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  snprintf(g_games, sizeof(g_games), "%s/data/games", g_dir);
  g_now     = NOW;
  g_random  = 0;
  g_replies = NULL;
  g_score   = 0;
  g_depth   = 1;
  atomic_store(&g_hold, false);
  atomic_store(&g_deaf, false);
  atomic_store(&g_blank, 0);
  g_no_engine = 0;
  g_slow[0] = '\0';
  g_refuse  = false;
  g_ntoken  = 0;
  g_reason  = PNUT_UI_WELCOME_REASON_OPENED;
  g_shows = g_updates = g_leaves = 0;
  return 0;
}

static int teardown(void **state)
{
  char cmd[192];

  if (g_app != NULL)
    {
      run_end();
    }

  snprintf(cmd, sizeof(cmd), "chmod -R u+rwx %s && rm -rf %s", g_dir, g_dir);
  assert_int_equal(system(cmd), 0);
  return 0;
}

/****************************************************************************
 * Name: test_chessapp_new
 *
 * Description:
 *   No games yet: the list has New game alone, "Against the phone", its
 *   option N, no Delete.  New game: the level, 3 of 8, and a random colour;
 *   each row's Choice, the one chosen marked; Start is the middle key's.
 *   The board from White's side, move 1, "your move", the pieces, the
 *   king's pawn the cursor's first square, the options; the game on flash
 *   at once, and named in the resume token.
 ****************************************************************************/

static void new_list(void)
{
  FAR const pnut_ui_list_t *l = &g_screen.content.list;

  assert_int_equal(g_level, 7);
  assert_int_equal(g_screen.screen, CHESSAPP_GAMES);
  assert_string_equal(g_screen.title, "Chess");
  assert_int_equal(l->count, 1);
  assert_string_equal(l->rows[0].title, "New game");
  assert_string_equal(l->rows[0].detail, "Against the phone");
  assert_string_equal(l->rows[0].lead, "plus");
  assert_true(option_there(CHESSAPP_OPT_NEW, "n"));
  assert_int_equal(g_screen.options_count, 1);
  open_first();
}

static void new_level(void)
{
  FAR const pnut_ui_list_t *l = &g_screen.content.list;

  assert_int_equal(g_screen.screen, CHESSAPP_NEW);
  assert_string_equal(g_screen.title, "New game");
  assert_string_equal(g_screen.middle, "Start");
  assert_int_equal(l->count, 2);
  assert_string_equal(l->rows[0].title, "Level");
  assert_string_equal(l->rows[0].detail, "3 of 8" DOT "up to 5 s");
  assert_string_equal(l->rows[1].title, "You play");
  assert_string_equal(l->rows[1].detail, "Random colour");
  assert_true(l->rows[0].acts && l->rows[1].acts);
  input(PNUT_UI_INPUT_ACTION_ROW_OPENED, CHESSAPP_ROW_LEVEL, 0);
}

static void new_level_choose(void)
{
  FAR const pnut_ui_choice_t *c = &g_sheet.content.choice;

  assert_true(g_sheet_up);
  assert_int_equal(g_sheet.which_content, PNUT_UI_SHOW_REQUEST_CHOICE_TAG);
  assert_int_equal(c->items_count, 8);
  assert_int_equal(c->chosen, 3);
  assert_string_equal(c->items[0].title, "Level 1");
  assert_string_equal(c->items[0].detail, "up to 2 s a move");
  assert_string_equal(c->items[7].detail, "up to 20 s a move");
  sheet(PNUT_UI_INPUT_ACTION_CHOICE_MADE, 6);
}

static void new_colour(void)
{
  assert_string_equal(g_screen.content.list.rows[0].detail,
                      "6 of 8" DOT "up to 5 s");
  input(PNUT_UI_INPUT_ACTION_ROW_OPENED, CHESSAPP_ROW_COLOUR, 0);
}

static void new_colour_cancel(void)
{
  FAR const pnut_ui_choice_t *c = &g_sheet.content.choice;

  assert_true(g_sheet_up);
  assert_int_equal(c->items_count, 3);
  assert_int_equal(c->chosen, CHESSAPP_RANDOM);
  assert_string_equal(c->items[2].title, "Black");
  sheet(PNUT_UI_INPUT_ACTION_CANCELLED, 0);
}

static void new_start(void)
{
  assert_string_equal(g_screen.content.list.rows[1].detail,
                      "Random colour");
  input(PNUT_UI_INPUT_ACTION_MIDDLE, CHESSAPP_ROW_LEVEL, 0);
}

static void new_board(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_BOARD);
  assert_string_equal(g_screen.title, "You vs phone");
  assert_string_equal(g_screen.tag.text, "1" DOT "white");
  assert_string_equal(g_screen.middle, "Moves");
  assert_string_equal(board()->squares,
                      "rnbqkbnrpppppppp................................"
                      "PPPPPPPPRNBQKBNR");
  assert_string_equal(board()->row_labels, "87654321");
  assert_string_equal(board()->column_labels, "abcdefgh");
  assert_string_equal(board()->accept, CHESS_INPUT_CHARS);
  assert_string_equal(board()->right, "");
  assert_false(board()->line.inverted);
  assert_int_equal(marked(0xff), 0);
  line_is("", "your move");
  assert_int_equal(g_screen.focus, at("e2") + 1);
  assert_int_equal(g_screen.options_count, 7);
  assert_true(option_there(CHESSAPP_OPT_UNDO, "u"));
  assert_true(option_there(CHESSAPP_OPT_HINT, "h"));
  assert_true(option_there(CHESSAPP_OPT_MOVES, "m"));
  assert_true(option_there(CHESSAPP_OPT_FLIP, "f"));
  assert_true(option_there(CHESSAPP_OPT_DRAW, "o"));
  assert_true(option_there(CHESSAPP_OPT_RESIGN, "r"));
  assert_true(option_there(CHESSAPP_OPT_LEVEL, "l"));
  assert_int_equal(atomic_load(&g_thinks), 0);
  assert_int_equal(kept(1)->plies, 0);
  assert_int_equal(g_kept.meta.level, 6);
  assert_int_equal(g_kept.meta.colour, CHESS_WHITE);
  assert_int_equal(g_kept.meta.started, NOW);
  assert_int_equal(g_ntoken, 2);
  assert_int_equal(g_token[0], 1);
}

static void test_chessapp_new(void **state)
{
  static const step_t steps[] =
  {
    new_list, new_level, new_level_choose, new_colour, new_colour_cancel,
    new_start, new_board
  };

  RUN(steps);
}

/****************************************************************************
 * Name: test_chessapp_black
 *
 * Description:
 *   A random colour that comes out Black, and Black chosen: the board
 *   turned, its labels too, and the phone thinks of the first move at once,
 *   at the game's level, its clock and its claims set; its move comes in an
 *   Update that names no serial, "1. d4".
 ****************************************************************************/

static void black_new(void)
{
  option(CHESSAPP_OPT_NEW);
}

static void black_start(void)
{
  g_random = 7;
  atomic_store(&g_hold, true);
  input(PNUT_UI_INPUT_ACTION_MIDDLE, CHESSAPP_ROW_LEVEL, 0);
}

static void black_thinking(void)
{
  assert_string_equal(board()->row_labels, "12345678");
  assert_string_equal(board()->column_labels, "hgfedcba");
  assert_string_equal(board()->squares,
                      "RNBKQBNRPPPPPPPP................................"
                      "pppppppprnbkqbnr");
  assert_string_equal(g_screen.tag.text, "1" DOT "black");
  assert_true(board()->line.inverted);
  line_is("", THINKING);
  assert_int_equal(g_screen.focus, at("e7") + 1);
  assert_int_equal(atomic_load(&g_thinks), 1);
  assert_int_equal(g_asked[0].level, 3);
  assert_int_equal(g_asked[0].seed, 7);
  assert_int_equal(g_asked[0].vary, CHESS_VARY);
  assert_true(g_asked[0].claims);
  assert_non_null(g_asked[0].clock);
  atomic_store(&g_hold, false);
}

static void black_replied(void)
{
  assert_int_equal(piece("d4"), 'P');
  assert_int_equal(piece("d2"), '.');
  assert_int_equal(marks("d2"), BRACKETS);
  assert_int_equal(marks("d4"), BRACKETS);
  assert_false(board()->line.inverted);
  line_is("1. d4", "your move");
  assert_int_equal(g_answer, 0);
  assert_int_equal(kept(1)->plies, 1);
}

static void test_chessapp_black(void **state)
{
  static FAR const char *const replies[] =
  {
    "d4", NULL
  };

  static const step_t steps[] =
  {
    black_new, black_start, black_thinking, black_replied
  };

  g_replies = replies;
  RUN(steps);
}

/****************************************************************************
 * Name: test_chessapp_typed
 *
 * Description:
 *   A move typed: each key answered by its serial; "e" as the board is, the
 *   middle key Move; "e4" its pawn dashed, its square a box, "pawn e2 →
 *   e4", Enter.  Submitted: played, the text taken off the line, the line
 *   inverted, "1. e4", "thinking…", Moves; on flash before the phone has
 *   thought.  Its move then, the tag's number up.  A capture's triangles.
 *   Nothing that is no move is played: it stays, "No such move", as it does
 *   while typed.
 ****************************************************************************/

static void typed_e(void)
{
  typed("e", false);
}

static void typed_e_look(void)
{
  assert_int_equal(g_answer, g_serial);
  assert_int_equal(marked(0xff), 0);
  assert_string_equal(g_screen.middle, "Move");
  line_is("", "your move");
  typed("e4", false);
}

static void typed_e4_look(void)
{
  assert_int_equal(g_answer, g_serial);
  assert_int_equal(marks("e2"), DASHED);
  assert_int_equal(marks("e4"), BOX);
  assert_int_equal(marked(0xff), 2);
  line_is("pawn e2" ARROW "e4", "Enter");
  assert_false(g_cleared);
  atomic_store(&g_hold, true);
  typed("e4", true);
}

static void typed_played(void)
{
  assert_int_equal(g_answer, g_serial);
  assert_true(g_cleared);
  assert_int_equal(piece("e4"), 'P');
  assert_true(board()->line.inverted);
  line_is("1. e4", THINKING);
  assert_string_equal(g_screen.middle, "Moves");
  assert_string_equal(g_screen.tag.text, "1" DOT "white");
  assert_int_equal(atomic_load(&g_thinks), 1);
  assert_int_equal(kept(1)->plies, 1);
  assert_int_equal(g_kept.meta.last, NOW);
  atomic_store(&g_hold, false);
}

static void typed_replied(void)
{
  assert_int_equal(piece("d5"), 'p');
  line_is("1" DOTS " d5", "your move");
  assert_string_equal(g_screen.tag.text, "2" DOT "white");
  assert_int_equal(kept(1)->plies, 2);
  typed("exd5", false);
}

static void typed_capture(void)
{
  assert_int_equal(marks("d5"), BRACKETS | TRIANGLES);
  assert_int_equal(marks("e4"), DASHED);
  typed("exd6", false);
}

static void typed_none(void)
{
  assert_int_equal(marked(DASHED | BOX | TRIANGLES), 0);
  line_is("No such move", "your move");
  typed("exd6", true);
}

static void typed_none_submitted(void)
{
  assert_int_equal(g_answer, g_serial);
  assert_false(g_cleared);
  assert_int_equal(piece("d5"), 'p');
  line_is("No such move", "your move");
  typed("N", true);
}

static void typed_partial(void)
{
  line_is("No such move", "your move");
  typed("", false);
}

static void typed_empty(void)
{
  line_is("1" DOTS " d5", "your move");
  assert_string_equal(g_screen.middle, "Moves");
  typed("bb5", true);             /* No pawn's: the bishop needs Shift */
}

static void typed_bishop(void)
{
  line_is("No such move", "your move");
  typed("Bb5+", true);
}

static void typed_checked(void)
{
  assert_int_equal(piece("b5"), 'B');
  line_is("2" DOTS " c6", "your move");
  assert_int_equal(kept(1)->plies, 4);
}

static void test_chessapp_typed(void **state)
{
  static FAR const char *const replies[] =
  {
    "d5", "c6", NULL
  };

  static const step_t steps[] =
  {
    open_first, typed_e, typed_e_look, typed_e4_look, typed_played,
    typed_replied, typed_capture, typed_none, typed_none_submitted,
    typed_partial, typed_empty, typed_bishop, typed_checked
  };

  keep(1, 3, CHESS_WHITE, NULL, "");
  g_replies = replies;
  RUN(steps);
}

/****************************************************************************
 * Name: test_chessapp_which
 *
 * Description:
 *   A move two pieces can make: both dashed, their square a box, "Nbd2 or
 *   Nfd2? Type b or f"; submitted so it stays.  The letter decides: "Nd2b".
 *   Three queens to one square: "Which one? Type", and a letter for each.
 ****************************************************************************/

static void which_type(void)
{
  typed("Nd2", false);
}

static void which_look(void)
{
  assert_int_equal(marks("b1"), DASHED);
  assert_int_equal(marks("f3"), DASHED);
  assert_int_equal(marks("d2"), BOX);
  assert_int_equal(marked(DASHED), 2);
  line_is("Nbd2 or Nfd2? Type b or f", "");
  typed("Nd2", true);
}

static void which_stays(void)
{
  assert_false(g_cleared);
  assert_int_equal(piece("b1"), 'N');
  line_is("Nbd2 or Nfd2? Type b or f", "");
  typed("Nd2b", true);
}

static void which_played(void)
{
  assert_true(g_cleared);
  assert_int_equal(piece("b1"), '.');
  assert_int_equal(piece("d2"), 'N');
  assert_int_equal(piece("f3"), 'N');
  assert_int_equal(kept(1)->plies, 14);
}

static void which_three(void)
{
  FAR const char *left = board()->line.left;

  assert_int_equal(marked(DASHED), 3);
  assert_int_equal(strncmp(left, "Which one? Type ", 16), 0);
  assert_non_null(strstr(left, ", "));
  assert_non_null(strstr(left, " or "));
}

static void which_three_type(void)
{
  typed("Qd4", false);
}

static void test_chessapp_which(void **state)
{
  static const step_t steps[] =
  {
    open_first, which_type, which_look, which_stays, which_played
  };

  static const step_t three[] =
  {
    open_first, which_three_type, which_three
  };

  keep(1, 3, CHESS_WHITE, NULL,
       "e4 e5 Nf3 Nc6 Bc4 Bc5 c3 Nf6 d3 d6 O-O O-O");
  RUN(steps);
  keep(1, 3, CHESS_WHITE, "8/5k2/8/8/Q7/8/7K/3Q2Q1 w - - 0 1", "");
  RUN(three);
}

/****************************************************************************
 * Name: test_chessapp_cursor
 *
 * Description:
 *   The cursor's words: its square, the piece on it, Enter where it can be
 *   picked up.  Chosen, a knight is picked up: its squares boxes, what it
 *   can take in triangles, the last move's corners still there, Cancel on
 *   the right; "Cursor · knight f3 → g5?" over one of them.  Back puts it
 *   down, and shows no other screen.  The middle key chooses the cursor's
 *   square too, and plays the move.
 ****************************************************************************/

static void cursor_show(void)
{
  cursor("f3");
}

static void cursor_pick(void)
{
  line_is("Cursor" DOT "knight f3", "Enter");
  assert_string_equal(g_screen.middle, "Move");
  chosen("f3");
}

static void cursor_picked(void)
{
  static FAR const char *const boxes[] =
  {
    "g5", "d4", "h4", "d2", "e1"
  };

  size_t i;

  assert_int_equal(g_answer, g_serial);
  assert_int_equal(marks("f3"), PICKED);
  for (i = 0; i < sizeof(boxes) / sizeof(boxes[0]); i++)
    {
      assert_int_equal(marks(boxes[i]), BOX);
    }

  assert_int_equal(marked(BOX), 5);
  assert_int_equal(marks("e5"), TRIANGLES);
  assert_int_equal(marks("e8"), BRACKETS);
  assert_int_equal(marks("g8"), BRACKETS);
  assert_string_equal(board()->right, "Cancel");
  line_is("Cursor" DOT "knight f3" ARROW DOTS, "your move");
  cursor("g5");
}

static void cursor_over(void)
{
  line_is("Cursor" DOT "knight f3" ARROW "g5?", "Enter");
  cursor("a5");
}

static void cursor_off(void)
{
  line_is("Cursor" DOT "knight f3" ARROW DOTS, "your move");
  back();
}

static void cursor_put_down(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_BOARD);
  assert_int_equal(marked(PICKED | BOX | TRIANGLES), 0);
  assert_string_equal(board()->right, "");
  line_is("Cursor" DOT "a5", "your move");
  cursor("c5");
}

static void cursor_theirs(void)
{
  line_is("Cursor" DOT "bishop c5", "your move");
  middle("f3");
}

static void cursor_middle_picked(void)
{
  assert_int_equal(marks("f3"), PICKED);
  middle("g5");
}

static void cursor_middle_played(void)
{
  assert_int_equal(piece("g5"), 'N');
  assert_int_equal(marked(PICKED), 0);
  cursor(NULL);
}

static void cursor_hidden(void)
{
  assert_string_equal(g_screen.middle, "Moves");
  assert_int_equal(strncmp(board()->line.left, "7" DOTS, 4), 0);
}

static void test_chessapp_cursor(void **state)
{
  static const step_t steps[] =
  {
    open_first, cursor_show, cursor_pick, cursor_picked, cursor_over,
    cursor_off, cursor_put_down, cursor_theirs, cursor_middle_picked,
    cursor_middle_played, cursor_hidden
  };

  keep(1, 3, CHESS_WHITE, NULL,
       "e4 e5 Nf3 Nc6 Bc4 Bc5 c3 Nf6 d3 d6 O-O O-O");
  RUN(steps);
}

/****************************************************************************
 * Name: test_chessapp_burst
 *
 * Description:
 *   More of the cursor's steps at once than there is room for answers, a
 *   piece chosen among them: the square's answer is not lost, and the board
 *   ends as the last step has it.
 ****************************************************************************/

static void burst_steps(void)
{
  static FAR const char *const walk[] =
  {
    "e2", "d2", "c2", "b2", "b1", "c1", "d1", "e1", "f1", "g1", "g2", "h2"
  };

  size_t i;

  for (i = 0; i < 12; i++)
    {
      cursor(walk[i]);
      if (i == 8)
        {
          chosen("g1");
        }
    }
}

static void burst_look(void)
{
  assert_int_equal(g_answer, g_serial);
  assert_int_equal(marks("g1"), PICKED);
  line_is("Cursor" DOT "knight g1" ARROW DOTS, "your move");
  cursor("f3");
}

static void burst_after(void)
{
  line_is("Cursor" DOT "knight g1" ARROW "f3?", "Enter");
  assert_string_equal(g_screen.middle, "Move");
}

static void test_chessapp_burst(void **state)
{
  static const step_t steps[] =
  {
    open_first, burst_steps, burst_look, burst_after
  };

  keep(1, 3, CHESS_WHITE, NULL, "");
  RUN(steps);
}

/****************************************************************************
 * Name: test_chessapp_touch
 *
 * Description:
 *   Taps and drags: a piece tapped is picked up, tapped again put down;
 *   another of the owner's in its place; a square it cannot go to: "No such
 *   move", still picked up; the move by two taps, told as one from the
 *   piece.  One that has no move: "It can't move".  A drag plays at once; a
 *   drag of the phone's piece, on its turn too, or onto one of the owner's,
 *   plays nothing.  Every one of them answered by its serial, while the
 *   phone thinks too.  A move typed ahead then: the middle key, which could
 *   not play it, off until the phone has moved.
 ****************************************************************************/

static void touch_pick(void)
{
  chosen("b1");
}

static void touch_again(void)
{
  assert_int_equal(marks("b1"), PICKED);
  assert_int_equal(marked(BOX), 2);
  line_is("knight b1" ARROW DOTS, "your move");
  chosen("b1");
}

static void touch_other(void)
{
  assert_int_equal(marked(PICKED), 0);
  chosen("b1");
}

static void touch_instead(void)
{
  moved("b1", "g1");
}

static void touch_wrong(void)
{
  assert_int_equal(marks("g1"), PICKED);
  assert_int_equal(marks("b1"), 0);
  moved("g1", "g3");
}

static void touch_stuck(void)
{
  assert_int_equal(marks("g1"), PICKED);
  line_is("No such move", "your move");
  moved("g1", "a1");
}

static void touch_stuck_look(void)
{
  assert_int_equal(marked(PICKED), 0);
  line_is("It can\xe2\x80\x99t move", "your move");
  moved("e7", "e5");
}

static void touch_theirs(void)
{
  assert_int_equal(piece("e7"), 'p');
  line_is("No such move", "your move");
  moved("d1", "c1");
}

static void touch_drag(void)
{
  assert_int_equal(marked(PICKED), 0);
  assert_int_equal(g_answer, g_serial);
  chosen("d5");
}

static void touch_empty(void)
{
  assert_int_equal(g_answer, g_serial);
  line_is("", "your move");
  atomic_store(&g_hold, true);
  moved("g1", "f3");
}

static void touch_thinking(void)
{
  assert_int_equal(piece("f3"), 'N');
  assert_int_equal(g_answer, g_serial);
  line_is("1. Nf3", THINKING);
  chosen("e2");
}

static void touch_not_yet(void)
{
  assert_int_equal(g_answer, g_serial);
  assert_int_equal(marked(PICKED), 0);
  assert_true(board()->line.inverted);
  moved("e7", "e5");
}

static void touch_not_his(void)
{
  /* The phone's move is not the owner's to make */

  assert_int_equal(g_answer, g_serial);
  assert_int_equal(piece("e7"), 'p');
  assert_int_equal(piece("e5"), '.');
  line_is("1. Nf3", THINKING);
  assert_int_equal(kept(1)->plies, 1);
  typed("d4", true);
}

static void touch_typed_ahead(void)
{
  assert_int_equal(g_answer, g_serial);
  assert_false(g_cleared);
  assert_int_equal(piece("d4"), '.');
  line_is("1. Nf3", THINKING);
  assert_true(g_screen.middle_off);
  atomic_store(&g_hold, false);
}

static void touch_ahead_look(void)
{
  /* The phone has moved: what was typed ahead is read now, and may be
   * played
   */

  assert_string_equal(g_screen.middle, "Move");
  assert_false(g_screen.middle_off);
  assert_int_equal(marks("d2"), DASHED);
  assert_int_equal(marks("d4"), BOX);
  line_is("pawn d2" ARROW "d4", "Enter");
}

static void test_chessapp_touch(void **state)
{
  static FAR const char *const replies[] =
  {
    "Nc6", NULL
  };

  static const step_t steps[] =
  {
    open_first, touch_pick, touch_again, touch_other, touch_instead,
    touch_wrong, touch_stuck, touch_stuck_look, touch_theirs, touch_drag,
    touch_empty, touch_thinking, touch_not_yet, touch_not_his,
    touch_typed_ahead, touch_ahead_look
  };

  keep(1, 3, CHESS_WHITE, NULL, "");
  g_replies = replies;
  RUN(steps);
}

/****************************************************************************
 * Name: test_chessapp_promote
 *
 * Description:
 *   A pawn's last step, by two taps: "The pawn becomes", the queen first;
 *   cancelled, the piece is still picked up; a knight chosen, the board
 *   names no serial, as the sheet ended the answer owed.  Typed without its
 *   piece, "b8": asked too, and the text taken off the line by its serial;
 *   with it, "b8=R", played at once.
 ****************************************************************************/

static void promote_move(void)
{
  chosen("b7");
}

static void promote_ask(void)
{
  assert_int_equal(marks("b8"), BOX);
  moved("b7", "b8");
}

static void promote_cancel(void)
{
  FAR const pnut_ui_choice_t *c = &g_sheet.content.choice;

  assert_true(g_sheet_up);
  assert_string_equal(g_sheet.title, "The pawn becomes");
  assert_int_equal(c->items_count, 4);
  assert_string_equal(c->items[0].title, "Queen");
  assert_string_equal(c->items[1].title, "Rook");
  assert_string_equal(c->items[2].title, "Bishop");
  assert_string_equal(c->items[3].title, "Knight");
  assert_int_equal(c->chosen, CHESS_QUEEN);
  sheet(PNUT_UI_INPUT_ACTION_CANCELLED, 0);
}

static void promote_again(void)
{
  assert_int_equal(piece("b7"), 'P');
  assert_int_equal(marks("b7"), PICKED);
  g_answer = 0;
  moved("b7", "b8");
}

static void promote_knight(void)
{
  sheet(PNUT_UI_INPUT_ACTION_CHOICE_MADE, CHESS_KNIGHT);
}

static void promote_done(void)
{
  assert_int_equal(piece("b8"), 'N');
  assert_int_equal(g_answer, 0);
  assert_int_equal(marked(PICKED), 0);
}

static void promote_typed(void)
{
  typed("b8", false);
}

static void promote_typed_look(void)
{
  line_is("pawn b7" ARROW "b8", "Enter");
  typed("b8", true);
}

static void promote_typed_queen(void)
{
  assert_true(g_sheet_up);
  assert_int_not_equal(g_answer, g_serial);
  sheet(PNUT_UI_INPUT_ACTION_CHOICE_MADE, CHESS_QUEEN);
}

static void promote_typed_done(void)
{
  assert_int_equal(piece("b8"), 'Q');
  assert_int_equal(kept(1)->moves[0], CHESS_MOVE(49, 57, 9));
}

static void promote_refuse(void)
{
  /* A sheet the system UI has no memory for: the square is answered, and
   * the piece may be moved again
   */

  g_refuse = true;
  moved("b7", "b8");
}

static void promote_refused(void)
{
  assert_false(g_sheet_up);
  assert_int_equal(g_answer, g_serial);
  assert_int_equal(marks("b7"), PICKED);
  moved("b7", "b8");
}

static void promote_cleared(void)
{
  assert_int_equal(g_answer, g_serial);
  assert_true(g_cleared);
  atomic_store(&g_hold, false);
}

static void promote_hold(void)
{
  atomic_store(&g_hold, true);
}

static void promote_rook(void)
{
  typed("b8=R", true);
}

static void promote_rook_done(void)
{
  assert_false(g_sheet_up);
  assert_int_equal(piece("b8"), 'R');
}

static void test_chessapp_promote(void **state)
{
  static const step_t taps[] =
  {
    open_first, promote_move, promote_ask, promote_cancel, promote_refuse,
    promote_refused, promote_cancel, promote_again, promote_knight,
    promote_done
  };

  static const step_t text[] =
  {
    open_first, promote_hold, promote_typed, promote_typed_look,
    promote_typed_queen, promote_cleared, promote_typed_done
  };

  static const step_t rook[] =
  {
    open_first, promote_rook, promote_rook_done
  };

  FAR const char *fen = "7k/1P6/8/8/8/8/8/K7 w - - 0 1";

  keep(1, 3, CHESS_WHITE, fen, "");
  RUN(taps);
  keep(1, 3, CHESS_WHITE, fen, "");
  RUN(text);
  keep(1, 3, CHESS_WHITE, fen, "");
  RUN(rook);
}

/****************************************************************************
 * Name: test_chessapp_hint
 *
 * Description:
 *   A hint: the same search on the owner's turn, not varied, "thinking" at
 *   the right, the line not inverted; the piece shown picked up, its one
 *   square a box, its words in the line whatever is under the cursor, the
 *   middle key Move, which plays it.  Back puts it down.  A move made
 *   meanwhile stops the search, and what it found is dropped.
 ****************************************************************************/

static void hint_ask(void)
{
  atomic_store(&g_hold, true);
  option(CHESSAPP_OPT_HINT);
}

static void hint_thinking(void)
{
  assert_false(board()->line.inverted);
  line_is("", THINKING);
  assert_int_equal(atomic_load(&g_thinks), 1);
  assert_int_equal(g_asked[0].vary, 0);
  assert_int_equal(g_asked[0].level, 3);
  atomic_store(&g_hold, false);
}

static void hint_shown(void)
{
  assert_int_equal(marks("g1"), PICKED);
  assert_int_equal(marks("f3"), BOX);
  assert_int_equal(marked(BOX), 1);
  assert_string_equal(board()->right, "Cancel");
  assert_string_equal(g_screen.middle, "Move");
  line_is("Hint" DOT "knight g1" ARROW "f3", "Enter");
  cursor("a2");
}

static void hint_cursor(void)
{
  /* The hint's words stay; Enter is the cursor's now */

  line_is("Hint" DOT "knight g1" ARROW "f3", "your move");
  cursor(NULL);
}

static void hint_back(void)
{
  line_is("Hint" DOT "knight g1" ARROW "f3", "Enter");
  back();
}

static void hint_gone(void)
{
  assert_int_equal(marked(0xff), 0);
  assert_int_equal(g_screen.screen, CHESSAPP_BOARD);
  option(CHESSAPP_OPT_HINT);
}

static void hint_play(void)
{
  middle(NULL);
}

static void hint_played(void)
{
  assert_int_equal(piece("f3"), 'N');
  line_is("1" DOTS " e5", "your move");
  atomic_store(&g_hold, true);
  option(CHESSAPP_OPT_HINT);
}

static void hint_moved(void)
{
  assert_int_equal(atomic_load(&g_thinks), 4);
  moved("d2", "d4");
}

static void hint_dropped(void)
{
  /* The phone's turn is thought of in its place */

  assert_int_equal(atomic_load(&g_thinks), 5);
  assert_int_equal(g_asked[4].pos.side, CHESS_BLACK);
  assert_int_equal(marked(PICKED), 0);
  line_is("2. d4", THINKING);
  atomic_store(&g_hold, false);
}

static void hint_done(void)
{
  line_is("2" DOTS " d6", "your move");
  assert_int_equal(marked(PICKED), 0);
}

static void test_chessapp_hint(void **state)
{
  static FAR const char *const replies[] =
  {
    "Nf3", "Nf3", "e5", "Nc3", "d6", NULL
  };

  static const step_t steps[] =
  {
    open_first, hint_ask, hint_thinking, hint_shown, hint_cursor,
    hint_back, hint_gone, hint_play,
    hint_played, hint_moved, hint_dropped, hint_done
  };

  keep(1, 3, CHESS_WHITE, NULL, "");
  g_replies = replies;
  RUN(steps);
}

/****************************************************************************
 * Name: test_chessapp_undo
 *
 * Description:
 *   Undo takes back the owner's last move and the phone's after it; while
 *   the phone thinks, the owner's alone, the thinking stopped; with nothing
 *   of the owner's to take back, "Nothing to take back", as Black after the
 *   phone's first move too.  After a mate, the mate.
 ****************************************************************************/

static void undo_ask(void)
{
  option(CHESSAPP_OPT_UNDO);
}

static void undo_back(void)
{
  line_is("1" DOTS " e5", "your move");
  assert_int_equal(piece("g1"), 'N');
  assert_int_equal(piece("b8"), 'n');
  assert_string_equal(g_screen.tag.text, "2" DOT "white");
  assert_int_equal(kept(1)->plies, 2);
  atomic_store(&g_hold, true);
  moved("d2", "d4");
}

static void undo_thinking(void)
{
  assert_int_equal(atomic_load(&g_thinks), 1);
  option(CHESSAPP_OPT_UNDO);
}

static void undo_stopped(void)
{
  assert_false(board()->line.inverted);
  assert_int_equal(piece("d2"), 'P');
  assert_int_equal(kept(1)->plies, 2);
  atomic_store(&g_hold, false);
}

static void undo_still(void)
{
  assert_int_equal(kept(1)->plies, 2);
  line_is("1" DOTS " e5", "your move");
  option(CHESSAPP_OPT_UNDO);
}

static void undo_none(void)
{
  line_is("", "your move");
  assert_string_equal(g_screen.tag.text, "1" DOT "white");
  option(CHESSAPP_OPT_UNDO);
}

static void undo_none_look(void)
{
  line_is("Nothing to take back", "your move");
}

/* Typed while the phone finds the mate: gone with the game, and not there
 * when the mate is taken back
 */

static void undo_mated_type(void)
{
  atomic_store(&g_hold, true);
  moved("g2", "g4");
}

static void undo_mated_typed(void)
{
  typed("Nf", false);
}

static void undo_mated_go(void)
{
  assert_true(g_screen.middle_off);
  atomic_store(&g_hold, false);
}

static void undo_mated(void)
{
  line_is("2" DOTS " Qh4#", "Checkmate" DOT "you lost");
  assert_string_equal(g_screen.middle, "New");
  assert_false(g_screen.middle_off);
  option(CHESSAPP_OPT_UNDO);
}

static void undo_mated_look(void)
{
  line_is("1" DOTS " e5", "your move");
  assert_string_equal(g_screen.middle, "Moves");
  assert_string_equal(board()->accept, CHESS_INPUT_CHARS);
}

static void undo_black(void)
{
  line_is("Nothing to take back", "your move");
  assert_int_equal(piece("e4"), 'P');
}

static void undo_mate(void)
{
  line_is("4. Qxf7#", "Checkmate" DOT "you won");
  assert_true(option_there(CHESSAPP_OPT_UNDO, "u"));
  option(CHESSAPP_OPT_UNDO);
}

static void undo_mate_look(void)
{
  line_is("3" DOTS " Nf6", "your move");
  assert_string_equal(g_screen.middle, "Moves");
  assert_true(option_there(CHESSAPP_OPT_HINT, "h"));
}

static void test_chessapp_undo(void **state)
{
  static const step_t steps[] =
  {
    open_first, undo_ask, undo_back, undo_thinking, undo_stopped, undo_still,
    undo_none, undo_none_look
  };

  static const step_t black[] =
  {
    open_first, undo_ask, undo_black
  };

  static const step_t mate[] =
  {
    open_first, undo_mate, undo_mate_look
  };

  static const step_t mated[] =
  {
    open_first, undo_mated_type, undo_mated_typed, undo_mated_go, undo_mated,
    undo_mated_look
  };

  static FAR const char *const replies[] =
  {
    "Qh4#", NULL
  };

  keep(1, 3, CHESS_WHITE, NULL, "e4 e5 Nf3 Nc6");
  RUN(steps);
  keep(1, 3, CHESS_BLACK, NULL, "e4");
  RUN(black);
  keep(1, 3, CHESS_WHITE, NULL, "e4 e5 Bc4 Nc6 Qh5 Nf6 Qxf7");
  RUN(mate);
  keep(1, 3, CHESS_WHITE, NULL, "f3 e5");
  g_replies = replies;
  RUN(mated);
}

/****************************************************************************
 * Name: test_chessapp_draw
 *
 * Description:
 *   A draw offered on the owner's turn is answered with the phone's next
 *   move: declined where it does not stand clearly worse, and said once;
 *   agreed where it does, though not on a think that ended no half-move.
 *   Offered while it thinks, answered by that think.  Where one may be
 *   claimed, the option is Claim a draw, C, and ends the game; so too at
 *   once after the owner's own move that makes it so, the phone thinking.
 ****************************************************************************/

static void draw_offer(void)
{
  option(CHESSAPP_OPT_DRAW);
}

static void draw_offered(void)
{
  line_is("1" DOTS " e5", "draw offered");
  assert_int_equal(kept(1)->meta.offer, 1);
  g_score = CHESS_DRAW_ACCEPT + 1;
  moved("g1", "f3");
}

static void draw_declined(void)
{
  line_is("2" DOTS " Nf6" DOT "draw declined", "your move");
  assert_int_equal(kept(1)->meta.offer, 0);
  atomic_store(&g_hold, true);
  moved("f3", "e5");
}

static void draw_said_once(void)
{
  line_is("3. Nxe5", THINKING);
  g_score = CHESS_DRAW_ACCEPT;
  g_depth = 0;
  option(CHESSAPP_OPT_DRAW);
}

static void draw_let_go(void)
{
  atomic_store(&g_hold, false);
}

static void draw_unsure(void)
{
  line_is("3" DOTS " Nc6" DOT "draw declined", "your move");
  g_depth = 1;
  option(CHESSAPP_OPT_DRAW);
}

static void draw_move(void)
{
  moved("e5", "c6");
}

static void draw_agreed(void)
{
  line_is("4. Nxc6", "Draw agreed");
  assert_false(board()->line.inverted);
  assert_int_equal(kept(1)->end, CHESS_END_AGREED);
  assert_string_equal(g_screen.middle, "New");
  assert_string_equal(board()->accept, "");
  assert_false(option_there(CHESSAPP_OPT_DRAW, "o"));
  assert_false(option_there(CHESSAPP_OPT_UNDO, "u"));
}

static void draw_claimable(void)
{
  assert_true(option_there(CHESSAPP_OPT_DRAW, "c"));
  option(CHESSAPP_OPT_DRAW);
}

static void draw_claimed(void)
{
  line_is("4" DOTS " Ng8", "Draw" DOT "repetition");
  assert_int_equal(kept(1)->end, CHESS_END_REPETITION);
}

static void draw_own(void)
{
  assert_true(option_there(CHESSAPP_OPT_DRAW, "o"));
  atomic_store(&g_hold, true);
  moved("b1", "b2");
}

static void draw_own_claim(void)
{
  line_is("90. Kb2", THINKING);
  assert_true(option_there(CHESSAPP_OPT_DRAW, "c"));
  option(CHESSAPP_OPT_DRAW);
}

static void draw_own_claimed(void)
{
  line_is("90. Kb2", "Draw" DOT "50 moves");
  assert_int_equal(kept(1)->end, CHESS_END_FIFTY);
  assert_int_equal(g_kept.plies, 1);
}

static void draw_becomes(void)
{
  /* The phone's move makes the position the third of its kind: the board is
   * shown anew, for the option
   */

  assert_true(option_there(CHESSAPP_OPT_DRAW, "o"));
  moved("f3", "g1");
}

static void draw_becomes_look(void)
{
  line_is("4" DOTS " Ng8", "your move");
  assert_int_equal(g_answer, g_serial);
  assert_true(option_there(CHESSAPP_OPT_DRAW, "c"));
}

static void test_chessapp_draw(void **state)
{
  static FAR const char *const replies[] =
  {
    "Nf6", "Nc6", "dxc6", NULL
  };

  static FAR const char *const repeats[] =
  {
    "Ng8", NULL
  };

  static const step_t steps[] =
  {
    open_first, draw_offer, draw_offered, draw_declined, draw_said_once,
    draw_let_go, draw_unsure, draw_move, draw_agreed
  };

  static const step_t claim[] =
  {
    open_first, draw_claimable, draw_claimed
  };

  static const step_t becomes[] =
  {
    open_first, draw_becomes, draw_becomes_look
  };

  static const step_t own[] =
  {
    open_first, draw_own, draw_own_claim, draw_own_claimed
  };

  keep(1, 3, CHESS_WHITE, NULL, "e4 e5");
  g_replies = replies;
  RUN(steps);

  keep(1, 3, CHESS_WHITE, NULL, "Nf3 Nf6 Ng1 Ng8 Nf3 Nf6 Ng1 Ng8");
  RUN(claim);

  keep(1, 3, CHESS_WHITE, NULL, "Nf3 Nf6 Ng1 Ng8 Nf3 Nf6");
  g_replies = repeats;
  g_score = 0;
  RUN(becomes);

  g_replies = NULL;
  keep(1, 3, CHESS_WHITE, "7k/r7/8/8/8/8/8/1K1R4 w - - 99 90", "");
  RUN(own);
}

/****************************************************************************
 * Name: test_chessapp_resign
 *
 * Description:
 *   Resign asks first: cancelled, the game goes on; confirmed, it is over,
 *   the phone's thinking stopped.  New, the middle key: New game at that
 *   game's level.  An option pressed as the sheet comes does nothing under
 *   it; a sheet the system UI refuses leaves the board usable.
 ****************************************************************************/

static void resign_ask(void)
{
  option(CHESSAPP_OPT_RESIGN);
}

static void resign_cancel(void)
{
  assert_true(g_sheet_up);
  assert_string_equal(g_sheet.content.confirm.question,
                      "Resign this game?");
  assert_string_equal(g_sheet.content.confirm.confirm, "Resign");
  option(CHESSAPP_OPT_UNDO);
  sheet(PNUT_UI_INPUT_ACTION_CANCELLED, 0);
}

static void resign_again(void)
{
  assert_int_equal(kept(1)->plies, 2);
  g_refuse = true;
  option(CHESSAPP_OPT_RESIGN);
}

static void resign_refused(void)
{
  assert_false(g_sheet_up);
  atomic_store(&g_hold, true);
  moved("g1", "f3");
}

static void resign_thinking(void)
{
  assert_int_equal(piece("f3"), 'N');
  option(CHESSAPP_OPT_RESIGN);
}

static void resign_confirm(void)
{
  sheet(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
}

static void resign_done(void)
{
  line_is("2. Nf3", "You resigned");
  assert_int_equal(kept(1)->end, CHESS_END_RESIGNED);
  assert_int_equal(g_kept.result, CHESS_BLACK_WINS);
  assert_int_equal(g_kept.plies, 3);
  middle(NULL);
}

static void resign_new(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_NEW);
  assert_string_equal(g_screen.content.list.rows[0].detail,
                      "7 of 8" DOT "up to 10 s");
  back();
}

static void resign_list(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_GAMES);
  assert_string_equal(g_screen.content.list.rows[0].detail,
                      "You lost" DOT "2 moves");
  assert_int_equal(g_ntoken, 0);
}

static void test_chessapp_resign(void **state)
{
  static const step_t steps[] =
  {
    open_first, resign_ask, resign_cancel, resign_again, resign_refused,
    resign_thinking, resign_confirm, resign_done, resign_new, resign_list
  };

  keep(1, 7, CHESS_WHITE, NULL, "e4 e5");
  RUN(steps);
}

/****************************************************************************
 * Name: test_chessapp_ends
 *
 * Description:
 *   How each end is said, at the line's right, of games kept so: mate for
 *   either side, stalemate, and each draw; check, while the game goes on.
 ****************************************************************************/

static FAR const char *g_right;

static void ends_look(void)
{
  assert_string_equal(board()->line.right, g_right);
  assert_false(board()->line.inverted);
}

static void ends_are(FAR const char *right)
{
  static const step_t steps[] =
  {
    open_first, ends_look
  };

  keep_game(1);
  g_right = right;
  RUN(steps);
}

static void test_chessapp_ends(void **state)
{
  int i;

  make(3, CHESS_BLACK, NULL, "e4 e5 Bc4 Nc6 Qh5 Nf6 Qxf7");
  ends_are("Checkmate" DOT "you lost");

  make(3, CHESS_WHITE, "7k/8/8/6Q1/8/8/8/K7 w - - 0 1", "Qg6");
  ends_are("Stalemate" DOT "draw");

  make(3, CHESS_WHITE, "7k/8/8/8/8/8/6r1/K5N1 b - - 0 1", "Rxg1");
  assert_int_equal(g_kept.result, CHESS_ONGOING);
  ends_are("Check");

  make(3, CHESS_WHITE, "7k/6r1/8/8/8/8/8/K5R1 w - - 0 1", "Rxg7 Kxg7");
  ends_are("Draw" DOT "neither can mate");

  make(3, CHESS_WHITE, NULL, "");
  for (i = 0; i < 16; i++)
    {
      static FAR const char *const walk[] =
      {
        "Nf3", "Nf6", "Ng1", "Ng8"
      };

      assert_int_equal(chess_game_play(&g_kept, chess_parse(&g_kept.pos,
                                                            walk[i % 4])),
                       0);
    }

  ends_are("Draw" DOT "fivefold repetition");

  make(3, CHESS_WHITE, "7k/r7/8/8/8/8/8/1K1R4 w - - 149 90", "Kb2");
  ends_are("Draw" DOT "75 moves");

  make(3, CHESS_WHITE, "7k/r7/8/8/8/8/8/1K1R4 w - - 99 90", "Kb2 Rb7");
  assert_int_equal(chess_game_claim(&g_kept, CHESS_NOMOVE), 0);
  ends_are("Draw" DOT "50 moves");

  make(3, CHESS_WHITE, NULL, "e4");
  assert_int_equal(chess_game_resign(&g_kept, CHESS_BLACK), 0);
  ends_are("You won");

  make(3, CHESS_WHITE, NULL, "e4");
  assert_int_equal(chess_game_time_out(&g_kept, CHESS_WHITE), 0);
  ends_are("You lost");
}

/****************************************************************************
 * Name: test_chessapp_games
 *
 * Description:
 *   The games, the last changed first, each with the opponent and its
 *   level, whose move it is and its number, or how it ended after how many
 *   moves; New game the last row.  Delete asks, naming the game: its file
 *   goes, the focus on the next.  A game played goes to the top, and is
 *   focused as the list is shown again.
 ****************************************************************************/

static void games_look(void)
{
  FAR const pnut_ui_list_t *l = &g_screen.content.list;

  assert_int_equal(l->count, 5);
  assert_int_equal(l->rows[0].id, 2);
  assert_string_equal(l->rows[0].title, "Phone, level 5");
  assert_string_equal(l->rows[0].detail, "You\xe2\x80\x99re black" DOT
                      "your move" DOT "1");
  assert_string_equal(l->rows[0].lead, "chess");
  assert_int_equal(l->rows[0].which_value, PNUT_UI_ROW_AT_TAG);
  assert_int_equal(l->rows[0].value.at, NOW - 100);
  assert_string_equal(l->rows[1].detail, "You\xe2\x80\x99re white" DOT
                      "its move" DOT "1");
  assert_string_equal(l->rows[2].detail, "You won" DOT "4 moves");
  assert_string_equal(l->rows[3].detail, "Draw" DOT "1 move");
  assert_int_equal(l->rows[4].id, CHESSAPP_ROW_NEW);
  assert_int_equal(g_screen.focus, 0);
  assert_true(option_there(CHESSAPP_OPT_DELETE, "x"));
  input(PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, CHESSAPP_ROW_NEW,
        CHESSAPP_OPT_DELETE);
}

static void games_delete(void)
{
  assert_false(g_sheet_up);
  input(PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 3, CHESSAPP_OPT_DELETE);
}

static void games_delete_ask(void)
{
  assert_true(g_sheet_up);
  assert_string_equal(g_sheet.content.confirm.question,
                      "Delete this game?");
  assert_string_equal(g_sheet.content.confirm.detail,
                      "Phone, level 8. You won" DOT "4 moves. This "
                      "can\xe2\x80\x99t be undone.");
  assert_string_equal(g_sheet.content.confirm.confirm, "Delete");
  sheet(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
}

static void games_deleted(void)
{
  uint8_t buf[CHESSSTORE_BUF];

  assert_int_equal(g_screen.content.list.count, 4);
  assert_int_equal(g_screen.focus, 4);
  assert_int_equal(chessstore_read(g_games, 3, buf), -ENOENT);
  assert_true(chessstore_read(g_games, 1, buf) > 0);
  input(PNUT_UI_INPUT_ACTION_ROW_OPENED, 2, 0);
}

static void games_play(void)
{
  g_now = NOW + 60;
  assert_string_equal(board()->row_labels, "12345678");
  moved("e7", "e5");
}

static void games_back(void)
{
  assert_string_equal(g_screen.tag.text, "2" DOT "black");
  back();
}

static void games_again(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_GAMES);
  assert_int_equal(g_screen.focus, 2);
  assert_int_equal(g_screen.content.list.rows[0].value.at, NOW + 60);
  assert_string_equal(g_screen.content.list.rows[0].detail,
                      "You\xe2\x80\x99re black" DOT "your move" DOT "2");
  back();
}

static void test_chessapp_games(void **state)
{
  static const step_t steps[] =
  {
    games_look, games_delete, games_delete_ask, games_deleted, games_play,
    games_back, games_again, nothing
  };

  make(3, CHESS_WHITE, NULL, "e4");
  g_kept.meta.last = NOW - 200;
  keep_game(1);
  make(5, CHESS_BLACK, NULL, "e4");
  g_kept.meta.last = NOW - 100;
  keep_game(2);
  make(8, CHESS_WHITE, NULL, "e4 e5 Bc4 Nc6 Qh5 Nf6 Qxf7");
  g_kept.meta.last = NOW - 300;
  keep_game(3);
  make(1, CHESS_WHITE, NULL, "e4 e5");
  assert_int_equal(chess_game_agree(&g_kept), 0);
  g_kept.meta.last = NOW - 400;
  keep_game(4);
  RUN(steps);
  assert_int_equal(g_leaves, 1);
}

/****************************************************************************
 * Name: test_chessapp_many
 *
 * Description:
 *   As many games as Chess keeps: their rows a page at a time, New game the
 *   last; another is refused, saying how many; once one is deleted, its
 *   number is the new one's.
 ****************************************************************************/

static void many_page(void)
{
  pnut_ui_event_t ev;

  assert_int_equal(g_screen.content.list.count, CHESSSTORE_MAX + 1);
  assert_int_equal(g_screen.content.list.rows_count, 20);
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_PAGE_TAG;
  ev.kind.page.screen = CHESSAPP_GAMES;
  ev.kind.page.first  = 20;
  push(&ev);
}

static void many_new(void)
{
  assert_int_equal(g_screen.content.list.rows_count, 20);
  assert_int_equal(g_screen.content.list.rows[0].id, CHESSSTORE_MAX - 20);
  option(CHESSAPP_OPT_NEW);
}

static void many_refused(void)
{
  assert_true(g_sheet_up);
  assert_int_equal(g_screen.screen, CHESSAPP_GAMES);
  assert_string_equal(g_sheet.content.confirm.question,
                      "No room for another game");
  assert_string_equal(g_sheet.content.confirm.detail,
                      "Chess keeps 199 games. Delete one first.");
  sheet(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
}

static void many_delete(void)
{
  input(PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 77, CHESSAPP_OPT_DELETE);
}

static void many_confirm(void)
{
  sheet(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
}

static void many_start(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_NEW);
  input(PNUT_UI_INPUT_ACTION_MIDDLE, CHESSAPP_ROW_LEVEL, 0);
}

static void many_started(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_BOARD);
  assert_int_equal(kept(77)->meta.started, NOW);
}

static void many_new_again(void)
{
  option(CHESSAPP_OPT_NEW);
}

static void test_chessapp_many(void **state)
{
  static const step_t steps[] =
  {
    nothing, nothing, many_page, many_new, many_refused, many_delete,
    many_confirm, many_new_again, many_start, many_started
  };

  int i;

  make(3, CHESS_WHITE, NULL, "");
  for (i = 1; i <= CHESSSTORE_MAX; i++)
    {
      g_kept.meta.last = NOW - CHESSSTORE_MAX + i;
      keep_game(i);
    }

  RUN(steps);
}

/****************************************************************************
 * Name: test_chessapp_damaged
 *
 * Description:
 *   A file that holds no game, or half of one: a row at the end, "Damaged
 *   game"; opened, asked whether to delete it; one whose moves alone are
 *   wrong is found so as it is opened.  The other games are as they were.
 *   A game whose writing was cut short, the new file whole, is the new one.
 ****************************************************************************/

static void damaged_look(void)
{
  FAR const pnut_ui_list_t *l = &g_screen.content.list;

  assert_int_equal(l->count, 4);
  assert_int_equal(l->rows[0].id, 1);
  assert_string_equal(l->rows[0].detail, "You\xe2\x80\x99re white" DOT
                      "your move" DOT "2");
  assert_int_equal(l->rows[1].id, 3);
  assert_int_equal(l->rows[2].id, 2);
  assert_string_equal(l->rows[2].title, "Damaged game");
  assert_string_equal(l->rows[2].detail, "It can\xe2\x80\x99t be read");
  assert_string_equal(l->rows[2].lead, "alert");
  assert_int_equal(l->rows[2].which_value, 0);
  input(PNUT_UI_INPUT_ACTION_ROW_OPENED, 3, 0);
}

static void damaged_moves(void)
{
  assert_true(g_sheet_up);
  assert_int_equal(g_screen.screen, CHESSAPP_GAMES);
  assert_string_equal(g_sheet.content.confirm.question,
                      "This game can\xe2\x80\x99t be read");
  sheet(PNUT_UI_INPUT_ACTION_CANCELLED, 0);
  input(PNUT_UI_INPUT_ACTION_ROW_OPENED, 2, 0);
}

static void damaged_delete(void)
{
  assert_true(g_sheet_up);
  sheet(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
}

static void damaged_deleted(void)
{
  uint8_t buf[CHESSSTORE_BUF];

  assert_int_equal(g_screen.content.list.count, 3);
  assert_int_equal(chessstore_read(g_games, 2, buf), -ENOENT);
  assert_true(chessstore_read(g_games, 3, buf) > 0);
  input(PNUT_UI_INPUT_ACTION_ROW_OPENED, 1, 0);
}

static void damaged_other(void)
{
  line_is("1" DOTS " e5", "your move");
}

static uint32_t crc(FAR const uint8_t *p, size_t n)
{
  uint32_t c = 0xffffffff;
  int k;

  while (n-- > 0)
    {
      c ^= *p++;
      for (k = 0; k < 8; k++)
        {
          c = c & 1 ? (c >> 1) ^ 0xedb88320u : c >> 1;
        }
    }

  return ~c;
}

static void test_chessapp_damaged(void **state)
{
  static const step_t steps[] =
  {
    damaged_look, damaged_moves, damaged_delete, damaged_deleted,
    damaged_other
  };

  uint8_t buf[CHESSSTORE_BUF];
  char path[128];
  uint32_t c;
  FILE *f;
  int n;

  /* 1: its next bytes whole beside it; 2: half a game; 3: a move that is
   * none, its CRC right
   */

  keep(1, 3, CHESS_WHITE, NULL, "e4");
  make(3, CHESS_WHITE, NULL, "e4 e5");
  g_kept.meta.last = NOW;
  n = chess_game_save(&g_kept, buf, sizeof(buf));
  snprintf(path, sizeof(path), "%s/1.game.new", g_games);
  f = fopen(path, "wb");
  assert_non_null(f);
  assert_int_equal(fwrite(buf, 1, n, f), n);
  fclose(f);
  assert_int_equal(chessstore_write(g_games, 2, buf, n / 2), 0);

  keep(3, 3, CHESS_WHITE, NULL, "e4 e5");
  n = chessstore_read(g_games, 3, buf);
  buf[n - 6] = 0;                 /* The second move: a1 to a1 */
  buf[n - 5] = 0;
  c = crc(buf, n - 4);
  buf[n - 4] = c;
  buf[n - 3] = c >> 8;
  buf[n - 2] = c >> 16;
  buf[n - 1] = c >> 24;
  assert_int_equal(chessstore_write(g_games, 3, buf, n), 0);
  RUN(steps);
}

/****************************************************************************
 * Name: test_chessapp_restart
 *
 * Description:
 *   The app stopped while the phone thinks: it leaves at once, the think
 *   told to stop, the owner's move kept.  Started again by its token, it
 *   opens that game, not the list, and the phone thinks of its move then.
 *   Ended without the system UI's Stop (SIGTERM), the same.  A token of a
 *   game gone: the list.
 ****************************************************************************/

static void restart_move(void)
{
  atomic_store(&g_hold, true);
  moved("e2", "e4");
}

static void restart_stop(void)
{
  assert_int_equal(atomic_load(&g_thinks), 1);
  assert_int_equal(kept(1)->plies, 1);
  stop();
}

static void restart_again(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_BOARD);
  assert_int_equal(g_shows, 1);
  line_is("1. e4", THINKING);
  assert_int_equal(atomic_load(&g_thinks), 1);
}

static void restart_go_on(void)
{
  atomic_store(&g_hold, false);
}

static void restart_replied(void)
{
  line_is("1" DOTS " c5", "your move");
  assert_int_equal(kept(1)->plies, 2);
}

static void restart_list(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_GAMES);
  assert_false(g_sheet_up);
}

static void test_chessapp_restart(void **state)
{
  static FAR const char *const replies[] =
  {
    "c5", NULL
  };

  static const step_t first[] =
  {
    open_first, restart_move, restart_stop, nothing, nothing
  };

  static const step_t killed[] =
  {
    restart_again
  };

  static const step_t resumed[] =
  {
    restart_again, restart_go_on, restart_replied
  };

  static const step_t gone[] =
  {
    restart_list
  };

  keep(1, 3, CHESS_WHITE, NULL, "");
  g_replies = replies;
  RUN(first);
  assert_int_equal(g_leaves, 1);
  assert_int_equal(kept(1)->plies, 1);
  assert_int_equal(g_ntoken, 2);

  g_reason = PNUT_UI_WELCOME_REASON_RESUMED;
  g_shows  = 0;
  RUN(killed);
  assert_int_equal(kept(1)->plies, 1);

  g_shows  = 0;
  RUN(resumed);

  g_token[0] = 9;
  g_ntoken   = 2;
  RUN(gone);
}

/****************************************************************************
 * Name: test_chessapp_engine
 *
 * Description:
 *   Chess's own engine in the fake one's place: at level 1 it answers with
 *   a legal move; at level 8, stopped in the middle of its 20 s, the app
 *   has left within a second, the owner's move kept.
 ****************************************************************************/

static struct timespec g_stopped;

static void engine_own(void)
{
  g_app->brain.think = chess_think;
  open_first();
}

static void engine_replied(void)
{
  assert_int_equal(kept(1)->plies, 2);
  assert_false(board()->line.inverted);
}

static void engine_stop(void)
{
  line_is("1. e4", THINKING);
  clock_gettime(CLOCK_MONOTONIC, &g_stopped);
  stop();
}

static void test_chessapp_engine(void **state)
{
  static const step_t level1[] =
  {
    engine_own, restart_move, nothing, nothing, nothing, engine_replied
  };

  static const step_t level8[] =
  {
    engine_own, restart_move, nothing, nothing, engine_stop, nothing,
    nothing, nothing, nothing, nothing, nothing, nothing, nothing, nothing,
    nothing, nothing, nothing, nothing, nothing, nothing, nothing, nothing
  };

  struct timespec now;

  keep(1, 1, CHESS_WHITE, NULL, "");
  RUN(level1);
  keep(1, 8, CHESS_WHITE, NULL, "");
  g_leaves = 0;
  RUN(level8);
  clock_gettime(CLOCK_MONOTONIC, &now);
  assert_int_equal(g_leaves, 1);
  assert_true((now.tv_sec - g_stopped.tv_sec) * 1000 +
              (now.tv_nsec - g_stopped.tv_nsec) / 1000000 < 1000);
  assert_int_equal(kept(1)->plies, 1);
}

/****************************************************************************
 * Name: test_chessapp_left
 *
 * Description:
 *   Back to the games while the phone thinks stops it, and its move does
 *   not come; the row says it is the phone's.  Opened again, the game goes
 *   on where it was, the phone thinking.  Another game opened: the engine is
 *   asked of that one.
 ****************************************************************************/

static void left_back(void)
{
  assert_int_equal(atomic_load(&g_thinks), 1);
  back();
}

static void left_list(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_GAMES);
  assert_string_equal(g_screen.content.list.rows[0].detail,
                      "You\xe2\x80\x99re white" DOT "its move" DOT "1");
  assert_int_equal(kept(1)->plies, 1);
  input(PNUT_UI_INPUT_ACTION_ROW_OPENED, 1, 0);
}

static void left_again(void)
{
  line_is("1. e4", THINKING);
  assert_int_equal(atomic_load(&g_thinks), 2);
  back();
}

static void left_other(void)
{
  input(PNUT_UI_INPUT_ACTION_ROW_OPENED, 2, 0);
}

static void left_other_look(void)
{
  assert_int_equal(atomic_load(&g_thinks), 3);
  assert_int_equal(g_asked[2].level, 8);
  assert_int_equal(g_asked[2].pos.fullmove, 2);
  line_is("2. Nf3", THINKING);
}

static void test_chessapp_left(void **state)
{
  static const step_t steps[] =
  {
    open_first, restart_move, left_back, left_list, left_again, left_other,
    left_other_look
  };

  keep(2, 8, CHESS_WHITE, NULL, "e4 e5 Nf3");
  make(3, CHESS_WHITE, NULL, "");
  g_kept.meta.last = NOW;
  keep_game(1);
  RUN(steps);
}

/****************************************************************************
 * Name: test_chessapp_hidden
 *
 * Description:
 *   Behind (Home), the phone thinks on and its move is kept, nothing shown;
 *   on top again, the board is shown whole, the reply on it, what was typed
 *   forgotten.
 ****************************************************************************/

static int g_shown_before;

static void hidden_type(void)
{
  typed("d", false);
}

static void hidden_go(void)
{
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  g_shown_before = g_shows + g_updates;
  atomic_store(&g_hold, false);
}

static void hidden_back(void)
{
  assert_int_equal(g_shows + g_updates, g_shown_before);
  assert_int_equal(kept(1)->plies, 2);
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

static void hidden_look(void)
{
  assert_int_equal(g_shows + g_updates, g_shown_before + 1);
  line_is("1" DOTS " c5", "your move");
  assert_string_equal(g_screen.middle, "Moves");
}

static void test_chessapp_hidden(void **state)
{
  static FAR const char *const replies[] =
  {
    "c5", NULL
  };

  static const step_t steps[] =
  {
    open_first, restart_move, hidden_type, hidden_go, hidden_back,
    hidden_look
  };

  keep(1, 3, CHESS_WHITE, NULL, "");
  g_replies = replies;
  RUN(steps);
}

/****************************************************************************
 * Name: test_chessapp_unsaved
 *
 * Description:
 *   A folder that takes no writes: the game goes on, "Not saved" in the
 *   line, and a sheet says so once the owner leaves the game; each move
 *   tries again, and once the folder takes it, all of the game is kept.
 ****************************************************************************/

static void unsaved_move(void)
{
  assert_int_equal(chmod(g_games, 0500), 0);
  moved("e2", "e4");
}

static void unsaved_said(void)
{
  assert_int_equal(piece("e4"), 'P');
  line_is("Not saved", "your move");
  assert_int_equal(kept(1)->plies, 0);
  back();
}

static void unsaved_sheet(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_GAMES);
  assert_true(g_sheet_up);
  assert_string_equal(g_sheet.content.confirm.question,
                      "Couldn\xe2\x80\x99t save the game");
  sheet(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
  input(PNUT_UI_INPUT_ACTION_ROW_OPENED, 1, 0);
}

static void unsaved_open(void)
{
  assert_int_equal(piece("e4"), 'P');
  assert_int_equal(chmod(g_games, 0700), 0);
  moved("g1", "f3");
}

static void unsaved_saved(void)
{
  assert_int_equal(strncmp(board()->line.left, "2" DOTS, 4), 0);
  assert_int_equal(kept(1)->plies, 4);
}

static void test_chessapp_unsaved(void **state)
{
  static const step_t steps[] =
  {
    open_first, unsaved_move, unsaved_said, unsaved_sheet, unsaved_open,
    unsaved_saved
  };

  if (geteuid() == 0)
    {
      skip();                     /* Root writes in a read-only folder */
    }

  keep(1, 3, CHESS_WHITE, NULL, "");
  RUN(steps);
}

/****************************************************************************
 * Name: test_chessapp_pending
 *
 * Description:
 *   A change made while the phone thinks (the board turned) waits for the
 *   worker.  It is written before the program ends, however that comes: the
 *   loop told to stop (SIGTERM), or the system UI's Stop; and before another
 *   game is opened in its place.
 ****************************************************************************/

static void pending_flip(void)
{
  assert_int_equal(atomic_load(&g_thinks), 1);
  option(CHESSAPP_OPT_FLIP);
}

static void pending_waits(void)
{
  assert_string_equal(board()->row_labels, "12345678");
  assert_false(kept(1)->meta.flipped);
}

static void pending_stop(void)
{
  pending_waits();
  stop();
}

static void pending_back(void)
{
  pending_waits();
  back();
}

/* The worker busy, with a think that goes on though told to stop: what is
 * asked of the files waits
 */

static void busy_move(void)
{
  atomic_store(&g_hold, true);
  atomic_store(&g_deaf, true);
  moved("e2", "e4");
}

static void busy_done(void)
{
  atomic_store(&g_hold, false);
}

static void pending_other(void)
{
  assert_string_equal(g_screen.tag.text, "2" DOT "white");
  assert_true(kept(1)->meta.flipped);
}

static void test_chessapp_pending(void **state)
{
  static const step_t ended[] =
  {
    open_first, restart_move, pending_flip, pending_waits
  };

  static const step_t stopped[] =
  {
    open_first, restart_move, pending_flip, pending_stop, nothing, nothing
  };

  static const step_t other[] =
  {
    open_first, busy_move, pending_flip, pending_back, left_other,
    busy_done, pending_other
  };

  keep(1, 3, CHESS_WHITE, NULL, "");
  RUN(ended);
  assert_int_equal(kept(1)->plies, 1);
  assert_true(g_kept.meta.flipped);

  keep(1, 3, CHESS_WHITE, NULL, "");
  RUN(stopped);
  assert_int_equal(g_leaves, 1);
  assert_int_equal(kept(1)->plies, 1);
  assert_true(g_kept.meta.flipped);

  keep(2, 8, CHESS_WHITE, NULL, "e4 e5");
  make(3, CHESS_WHITE, NULL, "");
  g_kept.meta.last = NOW;
  keep_game(1);
  RUN(other);
}

/****************************************************************************
 * Name: test_chessapp_undeleted
 *
 * Description:
 *   A game that cannot be deleted: its row is back and focused, and a sheet
 *   says so, which stays until it is answered; deleted once the folder takes
 *   it.  While the owner is asked about another game that question stays: he
 *   is told after it, over the list as it is by then.  Another game opened
 *   meanwhile: told first, then that game.  Another one deleted while the
 *   games are read anew does not come back with them.  A folder that cannot
 *   be read either: read again once the app is back on top.
 ****************************************************************************/

static bool there(uint16_t number)
{
  char path[128];

  snprintf(path, sizeof(path), "%s/%u.game", g_games, number);
  return access(path, F_OK) == 0;
}

static void undeleted_ask(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_GAMES);
  input(PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 1, CHESSAPP_OPT_DELETE);
}

static void undeleted_confirm(void)
{
  asks("Delete this game?");
  sheet(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
}

static void undeleted_locked(void)
{
  assert_int_equal(chmod(g_games, 0500), 0);
  undeleted_confirm();
}

static void undeleted_told(void)
{
  asks("Couldn\xe2\x80\x99t delete the game");
  assert_int_equal(g_screen.content.list.count, 4);
  assert_int_equal(g_screen.focus, 1);
}

static void undeleted_still(void)
{
  undeleted_told();
  assert_int_equal(chmod(g_games, 0700), 0);
  sheet(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
  undeleted_ask();
}

static void undeleted_gone(void)
{
  assert_false(g_sheet_up);
  assert_int_equal(g_screen.content.list.count, 3);
  assert_false(there(1));
}

static void undeleted_other(void)
{
  input(PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 2, CHESSAPP_OPT_DELETE);
}

static void undeleted_same(void)
{
  asks("Delete this game?");
  assert_int_equal(strncmp(g_sheet.content.confirm.detail,
                           "Phone, level 4. ", 16), 0);
  assert_true(there(1));
  assert_int_equal(chmod(g_games, 0700), 0);
}

static void undeleted_cancel(void)
{
  undeleted_same();
  sheet(PNUT_UI_INPUT_ACTION_CANCELLED, 0);
}

static void undeleted_second(void)
{
  undeleted_same();
  sheet(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
}

static void undeleted_after(void)
{
  FAR const pnut_ui_list_t *l = &g_screen.content.list;

  asks("Couldn\xe2\x80\x99t delete the game");
  assert_int_equal(l->rows[0].id, 1);
  assert_int_equal(l->rows[1].id, there(2) ? 2 : 3);
  assert_int_equal(l->count, 2 + there(2) + there(3));
  sheet(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
}

static void undeleted_quiet(void)
{
  assert_false(g_sheet_up);
}

static void undeleted_open(void)
{
  input(PNUT_UI_INPUT_ACTION_ROW_OPENED, 3, 0);
}

static void undeleted_first(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_GAMES);
  undeleted_after();
}

static void undeleted_opened(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_BOARD);
  assert_false(g_sheet_up);
}

/* The second's file is slow as the games are listed anew, and the third is
 * deleted meanwhile
 */

static void undeleted_slow(void)
{
  slow_start();
  undeleted_ask();
}

static void undeleted_third(void)
{
  assert_false(g_sheet_up);       /* It comes with the row */
  assert_int_equal(chmod(g_games, 0700), 0);
  input(PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 3, CHESSAPP_OPT_DELETE);
}

static void undeleted_listed(void)
{
  assert_false(g_sheet_up);
  slow_end();
  assert_int_equal(unlink(g_slow), 0);
  assert_int_equal(chessstore_write(g_games, 2, g_fed, g_nfed), 0);
}

static void undeleted_both(void)
{
  assert_false(there(3));
  undeleted_after();
}

/* The folder cannot be read either, until the app is on top again */

static void undeleted_unreadable(void)
{
  assert_int_equal(chmod(g_games, 0), 0);
  undeleted_confirm();
}

static void undeleted_home(void)
{
  asks("Couldn\xe2\x80\x99t delete the game");
  assert_int_equal(g_screen.which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  assert_int_equal(chmod(g_games, 0700), 0);
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  g_sheet_up = false;
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

static void undeleted_home_look(void)
{
  assert_false(g_sheet_up);
  assert_int_equal(g_screen.which_content, PNUT_UI_SHOW_REQUEST_LIST_TAG);
  assert_int_equal(g_screen.content.list.count, 4);
}

static void undeleted_games(void)
{
  keep(3, 5, CHESS_WHITE, NULL, "");
  keep(2, 4, CHESS_WHITE, NULL, "");
  g_kept.meta.last++;
  keep_game(2);
  snprintf(g_slow, sizeof(g_slow), "%s/2.game", g_games);
  g_nfed = chessstore_read(g_games, 2, g_fed);
  make(3, CHESS_WHITE, NULL, "");
  g_kept.meta.last = NOW;
  keep_game(1);
}

static void test_chessapp_undeleted(void **state)
{
  static const step_t steps[] =
  {
    undeleted_ask, undeleted_locked, undeleted_told, undeleted_still,
    undeleted_confirm, undeleted_gone
  };

  static const step_t cancelled[] =
  {
    open_first, busy_move, back, undeleted_ask, undeleted_locked,
    undeleted_other, busy_done, undeleted_cancel, undeleted_after,
    undeleted_quiet
  };

  static const step_t both[] =
  {
    open_first, busy_move, back, undeleted_ask, undeleted_locked,
    undeleted_other, busy_done, undeleted_second, undeleted_after,
    undeleted_quiet
  };

  static const step_t opened[] =
  {
    open_first, busy_move, back, undeleted_ask, undeleted_locked,
    undeleted_open, busy_done, undeleted_first, undeleted_opened
  };

  static const step_t listing[] =
  {
    undeleted_slow, undeleted_locked, undeleted_third, undeleted_confirm,
    undeleted_listed, undeleted_both, undeleted_quiet
  };

  static const step_t unreadable[] =
  {
    undeleted_ask, undeleted_unreadable, undeleted_home, undeleted_home_look
  };

  if (geteuid() == 0)
    {
      skip();
    }

  undeleted_games();
  RUN(steps);
  undeleted_games();
  RUN(cancelled);
  assert_true(there(1) && there(2) && there(3));
  undeleted_games();
  RUN(both);
  assert_true(there(1) && !there(2) && there(3));
  undeleted_games();
  RUN(opened);
  assert_int_equal(chmod(g_games, 0700), 0);
  undeleted_games();
  RUN(listing);
  undeleted_games();
  RUN(unreadable);
}

/****************************************************************************
 * Name: test_chessapp_asked
 *
 * Description:
 *   A sheet stays until it is answered, and what the owner did last is what
 *   he gets.  A file is slow to open, and he asks to delete another game: he
 *   is asked that and no more, whether the file turns out to be damaged or a
 *   game, and the one he chose is deleted; asked while the worker is busy,
 *   the file is not opened at all, nor if he goes to New game.  Another game
 *   opened meanwhile: that one, and no word of the first; the same one
 *   twice: once.  An answer to a sheet that is gone is none to the one up.
 *   The game before cannot be written: said first, and the one he opened, or
 *   started, comes once that is answered; not said of a game he deletes.
 ****************************************************************************/

static void asked_slow(void)
{
  slow_start();
  input(PNUT_UI_INPUT_ACTION_ROW_OPENED, 2, 0);
}

static void asked_ask(void)
{
  input(PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 1, CHESSAPP_OPT_DELETE);
}

static void asked_same(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_GAMES);
  asks("Delete this game?");
  assert_int_equal(strncmp(g_sheet.content.confirm.detail,
                           "Phone, level 7. ", 16), 0);
}

static void asked_read(void)
{
  asked_same();
  slow_end();
}

static void asked_confirm(void)
{
  asked_same();
  sheet(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
}

static void asked_deleted(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_GAMES);
  assert_false(g_sheet_up);
  assert_int_equal(g_screen.content.list.count, 2);
  assert_false(there(1));
  assert_true(there(2));
}

static void asked_open(void)
{
  input(PNUT_UI_INPUT_ACTION_ROW_OPENED, 2, 0);
}

static void asked_cancel(void)
{
  asked_same();
  sheet(PNUT_UI_INPUT_ACTION_CANCELLED, 0);
}

static void asked_list(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_GAMES);
  assert_false(g_sheet_up);
}

static void asked_first(void)
{
  input(PNUT_UI_INPUT_ACTION_ROW_OPENED, 1, 0);
}

static void asked_board(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_BOARD);
  assert_string_equal(g_screen.tag.text, "1" DOT "white");
  assert_int_equal(g_shows, 2);   /* The games, the board, nothing else */
}

static void asked_again(void)
{
  input(PNUT_UI_INPUT_ACTION_ROW_OPENED, 1, 0);
}

static void asked_new_stays(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_NEW);
}

static void asked_late(void)
{
  asks("This game can\xe2\x80\x99t be read");
  input_on(CHESSAPP_SHEET + CHESSAPP_ASK_DELETE,
           PNUT_UI_INPUT_ACTION_CONFIRMED, 0, 0);
}

static void asked_not(void)
{
  asks("This game can\xe2\x80\x99t be read");
  assert_true(there(1) && there(2));
  sheet(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
}

static void asked_answered(void)
{
  assert_false(g_sheet_up);
  assert_true(there(1) && !there(2));
}

static void asked_unwritable(void)
{
  assert_int_equal(chmod(g_games, 0500), 0);
  option(CHESSAPP_OPT_FLIP);
}

static void asked_unsaved(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_GAMES);
  asks("Couldn\xe2\x80\x99t save the game");
}

static void asked_unsaved_ok(void)
{
  asked_unsaved();
  assert_int_equal(chmod(g_games, 0700), 0);
  sheet(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
}

static void asked_gone(void)
{
  assert_int_equal(chmod(g_games, 0700), 0);
  asked_confirm();
}

static void asked_opened(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_BOARD);
  assert_false(g_sheet_up);
  assert_string_equal(g_screen.tag.text, "2" DOT "white");
}

static void asked_new(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_NEW);
  input(PNUT_UI_INPUT_ACTION_MIDDLE, CHESSAPP_ROW_LEVEL, 0);
}

static void asked_new_unsaved(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_NEW);
  asks("Couldn\xe2\x80\x99t save the game");
  assert_int_equal(chmod(g_games, 0700), 0);
  sheet(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
}

static void asked_started(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_BOARD);
  assert_false(g_sheet_up);
  line_is("", "your move");
  assert_int_equal(kept(3)->plies, 0);
}

/* Two games, the first at level 7, and what the second's file holds: a
 * game, or not
 */

static void asked_games(bool damaged)
{
  assert_int_equal(chessstore_delete(g_games, 3), 0);
  make(7, CHESS_WHITE, NULL, "");
  g_kept.meta.last = NOW;
  keep_game(1);
  keep(2, 4, CHESS_WHITE, NULL, "e4 e5");
  snprintf(g_slow, sizeof(g_slow), "%s/2.game", g_games);
  g_nfed = chessstore_read(g_games, 2, g_fed);
  assert_true(g_nfed > 0);
  if (damaged)
    {
      g_nfed /= 2;
      assert_int_equal(chessstore_write(g_games, 2, g_fed, g_nfed), 0);
    }
}

static void test_chessapp_asked(void **state)
{
  static const step_t slow[] =
  {
    asked_slow, asked_ask, asked_read, asked_same, asked_confirm,
    asked_deleted
  };

  static const step_t queued[] =
  {
    open_first, busy_move, back, asked_open, asked_ask, busy_done,
    asked_cancel, asked_list
  };

  static const step_t another[] =
  {
    asked_slow, asked_first, slow_end, asked_board
  };

  static const step_t late[] =
  {
    asked_open, asked_late, asked_not, asked_answered
  };

  static const step_t unsaved[] =
  {
    open_first, busy_move, asked_unwritable, back, asked_open, busy_done,
    asked_unsaved, asked_unsaved_ok, asked_opened
  };

  static const step_t started[] =
  {
    open_first, busy_move, asked_unwritable, back, black_new, asked_new,
    busy_done, asked_new_unsaved, asked_started
  };

  static const step_t twice[] =
  {
    asked_slow, asked_open, slow_end, asked_opened
  };

  static const step_t instead[] =
  {
    open_first, busy_move, back, asked_again, black_new, busy_done,
    asked_new_stays
  };

  static const step_t gone[] =
  {
    open_first, busy_move, asked_unwritable, back, asked_ask, busy_done,
    asked_gone, asked_deleted
  };

  int i;

  asked_games(false);
  RUN(twice);
  asked_games(false);
  RUN(instead);
  for (i = 0; i < 2; i++)
    {
      asked_games(i == 0);
      RUN(slow);
      asked_games(i == 0);
      RUN(queued);
      asked_games(i == 0);
      g_shows = 0;
      RUN(another);
    }

  asked_games(true);
  RUN(late);
  if (geteuid() != 0)             /* Root writes in a read-only folder */
    {
      asked_games(false);
      RUN(unsaved);
      asked_games(false);
      RUN(started);
      asked_games(false);
      RUN(gone);
    }
}

/****************************************************************************
 * Name: test_chessapp_under
 *
 * Description:
 *   The phone's move that ends the game, or makes a draw one to claim, comes
 *   while a sheet asks: the board under it is as it stands, and the sheet
 *   stays.  Resign confirmed then resigns nothing, and the level chosen is
 *   not that game's any more; the options are the board's once it is
 *   answered.
 ****************************************************************************/

static void under_mate(void)
{
  atomic_store(&g_hold, true);
  moved("g2", "g4");
}

static void under_level_up(void)
{
  assert_true(g_sheet_up);
  assert_string_equal(g_sheet.title, "Level");
}

static void under_mated(void)
{
  assert_true(g_sheet_up);
  line_is("2" DOTS " Qh4#", "Checkmate" DOT "you lost");
}

static void under_confirm(void)
{
  under_mated();
  asks("Resign this game?");
  sheet(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
}

static void under_choose(void)
{
  under_mated();
  under_level_up();
  sheet(PNUT_UI_INPUT_ACTION_CHOICE_MADE, 8);
}

static void under_over(void)
{
  assert_false(g_sheet_up);
  line_is("2" DOTS " Qh4#", "Checkmate" DOT "you lost");
  assert_true(option_there(CHESSAPP_OPT_NEW, "n"));
  assert_false(option_there(CHESSAPP_OPT_RESIGN, "r"));
  assert_int_equal(kept(1)->end, CHESS_END_MATE);
  assert_int_equal(g_kept.meta.level, 3);
}

static void under_repeat(void)
{
  atomic_store(&g_hold, true);
  moved("f3", "g1");
}

static void under_level(void)
{
  option(CHESSAPP_OPT_LEVEL);
}

static void under_cancel(void)
{
  under_level_up();
  line_is("4" DOTS " Ng8", "your move");
  sheet(PNUT_UI_INPUT_ACTION_CANCELLED, 0);
}

static void under_claimable(void)
{
  assert_false(g_sheet_up);
  assert_true(option_there(CHESSAPP_OPT_DRAW, "c"));
}

static void test_chessapp_under(void **state)
{
  static FAR const char *const mate[] =
  {
    "Qh4#", NULL
  };

  static FAR const char *const repeat[] =
  {
    "Ng8", NULL
  };

  static const step_t resign[] =
  {
    open_first, under_mate, resign_ask, busy_done, under_confirm, under_over
  };

  static const step_t level[] =
  {
    open_first, under_mate, under_level, busy_done, under_choose, under_over
  };

  static const step_t claim[] =
  {
    open_first, under_repeat, under_level, busy_done, under_cancel,
    under_claimable
  };

  g_replies = mate;
  keep(1, 3, CHESS_WHITE, NULL, "f3 e5");
  RUN(resign);
  keep(1, 3, CHESS_WHITE, NULL, "f3 e5");
  RUN(level);
  g_replies = repeat;
  keep(1, 3, CHESS_WHITE, NULL, "Nf3 Nf6 Ng1 Ng8 Nf3 Nf6");
  RUN(claim);
}

/****************************************************************************
 * Name: test_chessapp_newer
 *
 * Description:
 *   A game a later version of Chess saved, or one against a person, which
 *   this Chess has no opponent for: a row of its own, not a damaged one's;
 *   opened, the owner is told why it cannot be, and is not asked to delete
 *   it.
 ****************************************************************************/

static void newer_look(void)
{
  FAR const pnut_ui_list_t *l = &g_screen.content.list;
  int i;

  assert_int_equal(l->count, 5);
  assert_int_equal(l->rows[0].id, 1);
  for (i = 1; i < 3; i++)
    {
      assert_string_equal(l->rows[i].title, "Game of a newer Chess");
      assert_string_equal(l->rows[i].detail, "It can\xe2\x80\x99t be opened "
                          "here");
      assert_string_equal(l->rows[i].lead, "alert");
      assert_int_equal(l->rows[i].which_value, 0);
    }

  assert_string_equal(l->rows[3].title, "Damaged game");
}

static void newer_open(void)
{
  newer_look();
  input(PNUT_UI_INPUT_ACTION_ROW_OPENED, 2, 0);
}

static void newer_told(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_GAMES);
  asks("Couldn\xe2\x80\x99t open the game");
  assert_string_equal(g_sheet.content.confirm.detail,
                      "A newer version of Chess made it.");
  assert_string_equal(g_sheet.content.confirm.confirm, "OK");
  sheet(PNUT_UI_INPUT_ACTION_CONFIRMED, 0);
}

static void newer_person(void)
{
  assert_true(there(2));
  input(PNUT_UI_INPUT_ACTION_ROW_OPENED, 3, 0);
}

static void newer_kept(void)
{
  assert_true(there(2) && there(3));
  newer_look();
}

static void test_chessapp_newer(void **state)
{
  static const step_t steps[] =
  {
    newer_open, newer_told, newer_person, newer_told, newer_kept
  };

  uint8_t buf[CHESSSTORE_BUF];
  int n;

  keep(1, 3, CHESS_WHITE, NULL, "e4 e5");
  n = chessstore_read(g_games, 1, buf);
  assert_true(n > 0);
  assert_int_equal(chessstore_write(g_games, 4, buf, n / 2), 0);
  buf[4]++;                       /* The version, after "pchs" */
  assert_int_equal(chessstore_write(g_games, 2, buf, n), 0);

  chess_game_new(&g_kept);
  g_kept.meta.opponent = CHESS_VS_LORA;
  keep_game(3);
  RUN(steps);
}

/****************************************************************************
 * Name: test_chessapp_retried
 *
 * Description:
 *   A think that gives no move, and no memory for the engine: the phone
 *   tries again in a while, and plays.  Without memory the line says what it
 *   waits for, and Undo takes the owner's move back as ever.
 ****************************************************************************/

#define RETRY  200

static void retried_blank(void)
{
  g_app->again = RETRY;
  atomic_store(&g_blank, 1);
  moved("e2", "e4");
}

static void retried_waits(void)
{
  line_is("1. e4", THINKING);
  assert_int_equal(atomic_load(&g_thinks), 1);
}

static void retried_played(void)
{
  line_is("1" DOTS " c5", "your move");
  assert_int_equal(atomic_load(&g_thinks), 2);
  assert_int_equal(kept(1)->plies, 2);
}

static void retried_none(void)
{
  g_app->again = RETRY;
  g_no_engine  = 2;
  moved("e2", "e4");
}

static void retried_no_memory(void)
{
  assert_true(board()->line.inverted);
  line_is("1. e4", "waiting for memory");
  assert_int_equal(atomic_load(&g_thinks), 0);
}

static void retried_first(void)
{
  line_is("1" DOTS " c5", "your move");
  assert_int_equal(atomic_load(&g_thinks), 1);
}

static void retried_undo(void)
{
  retried_no_memory();
  option(CHESSAPP_OPT_UNDO);
}

static void retried_undone(void)
{
  line_is("", "your move");
  moved("d2", "d4");
}

static void retried_after(void)
{
  line_is("1" DOTS " c5", "your move");
  assert_int_equal(piece("d4"), 'P');
}

static void test_chessapp_retried(void **state)
{
  static FAR const char *const second[] =
  {
    "a6", "c5", NULL              /* The first think gives nothing */
  };

  static FAR const char *const replies[] =
  {
    "c5", NULL
  };

  static const step_t blank[] =
  {
    open_first, retried_blank, retried_waits, nothing, nothing,
    retried_played
  };

  static const step_t memory[] =
  {
    open_first, retried_none, retried_no_memory, nothing, nothing,
    retried_no_memory, nothing, nothing, retried_first
  };

  static const step_t undo[] =
  {
    open_first, retried_none, retried_undo, retried_undone, nothing,
    nothing, nothing, retried_after
  };

  keep(1, 3, CHESS_WHITE, NULL, "");
  g_replies = second;
  RUN(blank);
  keep(1, 3, CHESS_WHITE, NULL, "");
  g_replies = replies;
  RUN(memory);
  keep(1, 3, CHESS_WHITE, NULL, "");
  RUN(undo);
}

/****************************************************************************
 * Name: test_chessapp_moves
 *
 * Description:
 *   The moves: a row a pair, the newest at the foot and focused, no key to
 *   open one, the board's tag; Back shows the board whole.  Of a long game
 *   the last 20 rows, the others by Earlier moves (P) and Later moves (N).
 *   Without a move yet, the line says so.  The board turned, and turned
 *   back; the level changed, for the next think and the row.
 ****************************************************************************/

static void moves_ask(void)
{
  option(CHESSAPP_OPT_MOVES);
}

static void moves_look(void)
{
  FAR const pnut_ui_list_t *l = &g_screen.content.list;

  assert_int_equal(g_screen.screen, CHESSAPP_MOVES);
  assert_string_equal(g_screen.title, "Moves");
  assert_string_equal(g_screen.tag.text, "3" DOT "white");
  assert_true(g_screen.middle_off);
  assert_int_equal(g_screen.options_count, 0);
  assert_int_equal(l->count, 3);
  assert_string_equal(l->rows[0].title, "1. e4 e5");
  assert_string_equal(l->rows[1].title, "2. Nf3 Nc6");
  assert_string_equal(l->rows[2].title, "3. Bb5");
  assert_int_equal(g_screen.focus, l->rows[2].id);
  back();
}

static void moves_back(void)
{
  assert_int_equal(g_screen.screen, CHESSAPP_BOARD);
  assert_int_equal(g_screen.focus, at("e2") + 1);
}

static void moves_none(void)
{
  line_is("No moves yet", "your move");
  option(CHESSAPP_OPT_FLIP);
}

static void moves_flipped(void)
{
  assert_string_equal(board()->row_labels, "12345678");
  assert_int_equal(piece("e1"), 'K');
  assert_true(kept(1)->meta.flipped);
  option(CHESSAPP_OPT_FLIP);
}

static void moves_level(void)
{
  assert_string_equal(board()->row_labels, "87654321");
  option(CHESSAPP_OPT_LEVEL);
}

static void moves_level_choose(void)
{
  assert_int_equal(g_sheet.content.choice.chosen, 3);
  sheet(PNUT_UI_INPUT_ACTION_CHOICE_MADE, 8);
}

static void moves_level_set(void)
{
  assert_int_equal(kept(1)->meta.level, 8);
  moved("e2", "e4");
}

static void moves_level_asked(void)
{
  assert_int_equal(atomic_load(&g_thinks), 1);
  assert_int_equal(g_asked[0].level, 8);
}

static void moves_long(void)
{
  FAR const pnut_ui_list_t *l = &g_screen.content.list;

  assert_int_equal(l->count, 20);
  assert_string_equal(l->rows[0].title, "26. Ng1 Ng8");
  assert_int_equal(strncmp(l->rows[19].title, "45. ", 4), 0);
  assert_int_equal(g_screen.focus, 20);
  assert_true(option_there(CHESSAPP_OPT_EARLIER, "p"));
  assert_false(option_there(CHESSAPP_OPT_LATER, "n"));
  option(CHESSAPP_OPT_EARLIER);
}

static void moves_earlier(void)
{
  assert_int_equal(strncmp(g_screen.content.list.rows[0].title, "6. ", 3),
                   0);
  assert_true(option_there(CHESSAPP_OPT_LATER, "n"));
  option(CHESSAPP_OPT_EARLIER);
}

static void moves_first(void)
{
  assert_int_equal(strncmp(g_screen.content.list.rows[0].title, "1. ", 3),
                   0);
  assert_int_equal(g_screen.content.list.count, 20);
  assert_false(option_there(CHESSAPP_OPT_EARLIER, "p"));
  option(CHESSAPP_OPT_LATER);
}

static void moves_later(void)
{
  assert_int_equal(strncmp(g_screen.content.list.rows[0].title, "21. ", 4),
                   0);
  option(CHESSAPP_OPT_LATER);
}

static void moves_last(void)
{
  assert_int_equal(strncmp(g_screen.content.list.rows[19].title, "45. ", 4),
                   0);
}

static void test_chessapp_moves(void **state)
{
  static const step_t steps[] =
  {
    open_first, moves_ask, moves_look, moves_back
  };

  static const step_t none[] =
  {
    open_first, moves_ask, moves_none, moves_flipped, moves_level,
    moves_level_choose, moves_level_set, moves_level_asked
  };

  static const step_t many[] =
  {
    open_first, moves_ask, moves_long, moves_earlier, moves_first,
    moves_later, moves_last
  };

  static FAR const char *const walk[] =
  {
    "Nf3", "Nf6", "Nc3", "Nc6", "Ng1", "Ng8", "Nb1", "Nb8"
  };

  static FAR const char *const pawns[] =
  {
    "a3", "a6", "b3", "b6", "g3", "g6", "h3", "h6", "a4", "a5"
  };

  int i;

  atomic_store(&g_hold, true);
  keep(1, 3, CHESS_WHITE, NULL, "e4 e5 Nf3 Nc6 Bb5");
  RUN(steps);
  keep(1, 3, CHESS_WHITE, NULL, "");
  RUN(none);

  /* 90 half-moves, a pawn's now and then, so that nothing is drawn */

  make(3, CHESS_WHITE, NULL, "");
  for (i = 0; i < 90; i++)
    {
      FAR const char *text = i % 18 < 2 ? pawns[i / 18 * 2 + i % 18] :
                                          walk[(i % 18 - 2) % 8];

      assert_int_equal(chess_game_play(&g_kept, chess_parse(&g_kept.pos,
                                                            text)), 0);
    }

  keep_game(1);
  RUN(many);
}

/****************************************************************************
 * Name: test_chessapp_unread
 *
 * Description:
 *   A folder that cannot be read: said so, no New game, which could write
 *   over a game; read again once the app is back on top.
 ****************************************************************************/

static void unread_look(void)
{
  assert_int_equal(g_screen.which_content, PNUT_UI_SHOW_REQUEST_EMPTY_TAG);
  assert_string_equal(g_screen.content.empty.heading,
                      "Couldn\xe2\x80\x99t read the games");
  assert_true(g_screen.middle_off);
  assert_int_equal(g_screen.options_count, 0);
  assert_int_equal(chmod(g_games, 0700), 0);
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

static void unread_again(void)
{
  assert_int_equal(g_screen.content.list.count, 2);
}

static void test_chessapp_unread(void **state)
{
  static const step_t steps[] =
  {
    unread_look, unread_again
  };

  if (geteuid() == 0)
    {
      skip();
    }

  keep(1, 3, CHESS_WHITE, NULL, "");
  assert_int_equal(chmod(g_games, 0), 0);
  RUN(steps);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_chessapp_new, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_black, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_typed, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_which, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_cursor, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_burst, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_touch, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_promote, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_hint, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_undo, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_draw, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_resign, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_ends, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_games, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_many, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_damaged, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_restart, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_engine, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_left, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_hidden, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_unsaved, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_pending, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_undeleted, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_asked, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_under, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_newer, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_retried, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_moves, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chessapp_unread, setup, teardown),
  };

  return cmocka_run_group_tests_name("chessapp", tests, NULL, NULL);
}
