/****************************************************************************
 * pnut-os/src/apps/chess/chessapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Chess app (RFC 0037), org.pnut.chess, against the phone: the games
 * kept, New game, and the board, a Board of the system UI's with pictures of
 * the app's own.  Moves are typed, made with the cursor, tapped or dragged;
 * what each means is read here, and answered with the board at once.  The
 * phone's move is thought of in a background job (pnut/worker.h) and comes
 * later, in an Update of its own.
 *
 * One worker does it all, a job at a time (chessapp_pump()): a game is
 * written at each move, before the phone thinks of its own, so that a crash
 * or a power cut loses the move being written at most.  A think that is no
 * longer wanted (a move taken back, the game left, the app stopped) is told
 * to stop and hurried, and what it found dropped.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/msg.h>
#include <pnut/worker.h>

#include "chessapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CHESSAPP_CREDIT   16
#define CHESSAPP_TIMEOUT  5000
#define CHESSAPP_ASKS     7       /* The Board: catalogue level 7 */
#define CHESSAPP_RETRY    5000    /* No memory to think: again after, ms */

#ifndef CONFIG_PNUT_APP_CHESS_TABLE_KB
#  define CONFIG_PNUT_APP_CHESS_TABLE_KB  256
#endif

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void chessapp_pump(FAR struct chessapp_s *d);
static void chessapp_again(FAR struct chessapp_s *d);
static void chessapp_answer(FAR struct chessapp_s *d, uint32_t answers,
                            bool clear);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint32_t chessapp_random(void)
{
  uint32_t v;

  arc4random_buf(&v, sizeof(v));
  return v;
}

static uint32_t chessapp_now(void)
{
  return (uint32_t)time(NULL);
}

/* The think's clock, read on the worker */

static uint32_t chessapp_clock(FAR void *arg)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint32_t)ts.tv_sec * 1000 + (uint32_t)(ts.tv_nsec / 1000000);
}

/* The system UI answered a request: a refusal is logged, and the board, if
 * that is the screen, shown whole the next time.  There is room for one that
 * had none, such as after a burst of the cursor's steps: the screen as it
 * stands now.
 */

static void chessapp_done(FAR struct pnut_ui_client_s *client, int status,
                          FAR const pnut_ui_reply_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct chessapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "ui refused: %d, %u", status,
               err != NULL ? (unsigned)err->code : 0);
      d->shown_board = false;
    }

  if (d->stale)
    {
      d->stale = false;
      if (d->screen == CHESSAPP_BOARD)
        {
          chessapp_answer(d, 0, false);
        }
      else
        {
          chessapp_again(d);
        }
    }
}

/* A request not sent: sent again once another is answered, if it was for
 * want of room; any other failure is logged, the connection's among them
 */

static void chessapp_unsent(FAR struct chessapp_s *d, int ret)
{
  if (ret == -EBUSY)
    {
      d->stale = true;
    }
  else
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "not sent: %d", ret);
    }
}

/* What d->show holds, shown; nothing while behind, as Shown asks for the
 * screen anew
 */

static bool chessapp_show(FAR struct chessapp_s *d)
{
  int ret;

  if (d->hidden || d->leaving)
    {
      return false;
    }

  ret = pnut_ui_show(&d->ui, &d->show, CHESSAPP_TIMEOUT, chessapp_done, d);
  if (ret < 0)
    {
      chessapp_unsent(d, ret);
    }

  return ret >= 0;
}

static bool chessapp_update(FAR struct chessapp_s *d, uint32_t screen,
                            pb_size_t what)
{
  int ret;

  d->update.screen       = screen;
  d->update.which_change = what;
  ret = pnut_ui_update(&d->ui, &d->update, CHESSAPP_TIMEOUT, chessapp_done,
                       d);
  if (ret < 0)
    {
      chessapp_unsent(d, ret);
    }

  return ret >= 0;
}

/* The game open, for the system UI to give back if the app is stopped
 * behind (RFC 0037); nothing for the games' list
 */

static void chessapp_place(FAR struct chessapp_s *d)
{
  uint16_t number = d->screen == CHESSAPP_BOARD ||
                    d->screen == CHESSAPP_MOVES ? d->number : 0;

  memset(&d->resume, 0, sizeof(d->resume));
  if (number != 0)
    {
      d->resume.token.size = 2;
      d->resume.token.bytes[0] = number & 0xff;
      d->resume.token.bytes[1] = number >> 8;
    }

  if (pnut_ui_resume(&d->ui, &d->resume, CHESSAPP_TIMEOUT, chessapp_done,
                     d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "place not kept");
    }
}

/* A sheet over the screen: while it asks, what is done under it is none of
 * the owner's.  It ends an answer owed; one that is not shown asks nothing,
 * and leaves that answer to give.
 */

static void chessapp_not_asked(FAR struct chessapp_s *d)
{
  d->ask = CHESSAPP_ASK_NONE;
  if (d->owed != 0)
    {
      chessapp_answer(d, 0, false);
    }
}

static void chessapp_asked(FAR struct pnut_ui_client_s *client, int status,
                           FAR const pnut_ui_reply_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct chessapp_s *d = arg;

  chessapp_done(client, status, out, err, arg);
  if (status != PNUT_STATUS_OK)
    {
      chessapp_not_asked(d);
    }
  else if (d->ask != CHESSAPP_ASK_NONE)
    {
      d->owed = 0;
    }
}

static void chessapp_ask(FAR struct chessapp_s *d, uint8_t ask)
{
  if (d->hidden || d->leaving)
    {
      return;
    }

  d->ask = ask;
  chessapp_build_ask(d);
  if (pnut_ui_show(&d->ui, &d->show, CHESSAPP_TIMEOUT, chessapp_asked,
                   d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "sheet not shown");
      chessapp_not_asked(d);
    }
}

static void chessapp_show_games(FAR struct chessapp_s *d)
{
  d->screen = CHESSAPP_GAMES;
  d->ask    = CHESSAPP_ASK_NONE;
  chessapp_build_games(d);
  chessapp_show(d);
}

static void chessapp_show_new(FAR struct chessapp_s *d)
{
  d->screen = CHESSAPP_NEW;
  d->ask    = CHESSAPP_ASK_NONE;
  chessapp_build_new(d);
  chessapp_show(d);
}

static void chessapp_show_moves(FAR struct chessapp_s *d)
{
  d->screen = CHESSAPP_MOVES;
  d->ask    = CHESSAPP_ASK_NONE;
  chessapp_build_moves(d);
  chessapp_show(d);
}

/* The board shown whole, the text that is played taken off its line.  Any
 * sheet over it goes with it.  Whether it was sent.
 */

static bool chessapp_show_board(FAR struct chessapp_s *d, uint32_t answers,
                                bool clear)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  chessapp_build_board(d);
  in->content.board.answers = answers;
  in->content.board.clear   = clear;
  if (!d->shown_board)
    {
      in->focus = d->at + 1;      /* Another screen before it */
    }

  d->ask = CHESSAPP_ASK_NONE;
  if (!chessapp_show(d))
    {
      return false;
    }

  d->shown_board   = true;
  d->shown_options = chessapp_options(d);
  strlcpy(d->shown_middle, in->middle, sizeof(d->shown_middle));
  strlcpy(d->shown_tag, in->tag.text, sizeof(d->shown_tag));
  return true;
}

/* The board's changes, each an Update of its own: the middle key's label,
 * the tag, the board.  Whether all were sent.
 */

static bool chessapp_update_board(FAR struct chessapp_s *d, uint32_t answers,
                                  bool clear)
{
  FAR const char *middle = chessapp_middle(d);

  if (strcmp(d->shown_middle, middle) != 0)
    {
      memset(&d->update, 0, sizeof(d->update));
      strlcpy(d->update.change.middle.label, middle,
              sizeof(d->update.change.middle.label));
      if (!chessapp_update(d, CHESSAPP_BOARD,
                           PNUT_UI_UPDATE_REQUEST_MIDDLE_TAG))
        {
          return false;
        }

      strlcpy(d->shown_middle, middle, sizeof(d->shown_middle));
    }

  memset(&d->update, 0, sizeof(d->update));
  chessapp_tag(d, d->update.change.tag.text,
               sizeof(d->update.change.tag.text));
  if (strcmp(d->shown_tag, d->update.change.tag.text) != 0)
    {
      if (!chessapp_update(d, CHESSAPP_BOARD,
                           PNUT_UI_UPDATE_REQUEST_TAG_TAG))
        {
          return false;
        }

      strlcpy(d->shown_tag, d->update.change.tag.text,
              sizeof(d->shown_tag));
    }

  memset(&d->update, 0, sizeof(d->update));
  chessapp_board(d, &d->update.change.board);
  d->update.change.board.answers = answers;
  d->update.change.board.clear   = clear;
  return chessapp_update(d, CHESSAPP_BOARD,
                         PNUT_UI_UPDATE_REQUEST_BOARD_TAG);
}

/* The board as the game stands: what was told under a serial answered, or
 * of the app's own accord (0).  An answer that could not be sent goes with
 * the next board: the system UI waits for it.  Its options change with a
 * Show alone: the game over, or a draw that may be claimed.
 */

static void chessapp_answer(FAR struct chessapp_s *d, uint32_t answers,
                            bool clear)
{
  bool sent;

  if (answers != 0)
    {
      d->owed       = answers;
      d->owed_clear = clear;
    }

  if (d->screen != CHESSAPP_BOARD || d->hidden || d->leaving)
    {
      return;
    }

  sent = !d->shown_board || d->shown_options != chessapp_options(d) ?
         chessapp_show_board(d, d->owed, d->owed_clear) :
         chessapp_update_board(d, d->owed, d->owed_clear);
  if (sent)
    {
      d->owed       = 0;
      d->owed_clear = false;
    }
}

/* Nothing picked up, hinted or said */

static void chessapp_put_down(FAR struct chessapp_s *d)
{
  d->picked = CHESSAPP_NOWHERE;
  d->hint   = CHESS_NOMOVE;
  d->said   = CHESSAPP_SAID_NONE;
}

/* The board as another screen, or Home, leaves it: the system UI's line
 * empty, its cursor hidden
 */

static void chessapp_afresh(FAR struct chessapp_s *d)
{
  chessapp_put_down(d);
  d->typed[0]    = '\0';
  d->cursor      = CHESSAPP_NOWHERE;
  d->shown_board = false;
  d->owed        = 0;
  d->owed_clear  = false;
}

/* The game's row, in the order of the list */

static void chessapp_enter(FAR struct chessapp_s *d)
{
  int i;

  for (i = 0; i < d->ngames && d->games[i].number != d->number; i++)
    {
    }

  if (i == d->ngames && d->ngames < CHESSSTORE_MAX)
    {
      d->ngames++;
    }

  if (i < d->ngames)
    {
      chessstore_of(&d->games[i], d->number, &d->game);
      qsort(d->games, d->ngames, sizeof(d->games[0]), chessstore_compare);
    }
}

/* The game changed: to write, tried again though the last time failed;
 * played: a move of it, or an end
 */

static void chessapp_changed(FAR struct chessapp_s *d, bool played)
{
  if (d->game.result != CHESS_ONGOING)
    {
      d->typed[0] = '\0';         /* The board takes no more */
    }

  d->changed = true;
  d->unsaved = 0;
  if (played)
    {
      d->game.meta.last = d->now();
      chessapp_last(d);
    }

  chessapp_enter(d);
}

/* The think under way no longer wanted: told to stop, and hurried */

static void chessapp_halt(FAR struct chessapp_s *d)
{
  d->think = CHESSAPP_THINK_NONE;
  if (d->busy == CHESSAPP_THINKING)
    {
      d->brain.halted = true;
      atomic_store(&d->brain.cancel, true);
      pnut_job_hurry(d->module.loop);
    }

  if (d->retry != NULL)
    {
      pnut_timer_cancel(d->module.loop, d->retry);
      d->retry = NULL;
    }
}

/* A hint is dropped by whatever the owner does on the board */

static void chessapp_no_hint(FAR struct chessapp_s *d)
{
  if (chessapp_hinting(d))
    {
      chessapp_halt(d);
    }
}

/* The game goes on: the phone thinks if it is its turn */

static void chessapp_go_on(FAR struct chessapp_s *d)
{
  if (d->game.result == CHESS_ONGOING && !chessapp_turn(d))
    {
      d->think = CHESSAPP_THINK_MOVE;
    }

  chessapp_pump(d);
}

/* The owner's move, legal: played, answered at once, then written and
 * answered by the phone's
 */

static void chessapp_play(FAR struct chessapp_s *d, uint16_t move,
                          uint32_t answers, bool typed)
{
  chessapp_halt(d);
  if (chess_game_play(&d->game, move) < 0)
    {
      d->said = CHESSAPP_SAID_NO_MOVE;
      chessapp_answer(d, answers, false);
      return;
    }

  chessapp_put_down(d);
  d->declined = false;
  if (typed)
    {
      d->typed[0] = '\0';
    }

  chessapp_changed(d, true);
  chessapp_answer(d, answers, typed);
  chessapp_go_on(d);
}

/* A pawn's last move, its piece to ask for: the sheet ends the answer owed,
 * but a text's serial still serves to take it off the line once played
 */

static void chessapp_promote(FAR struct chessapp_s *d, uint16_t move,
                             uint32_t answers, bool typed)
{
  d->from   = CHESS_FROM(move);
  d->to     = CHESS_TO(move);
  d->serial = typed ? answers : 0;
  if (answers != 0)
    {
      d->owed       = answers;
      d->owed_clear = false;
    }

  chessapp_ask(d, CHESSAPP_ASK_PROMOTE);
}

/* A square chosen (from NOWHERE), or a move from one to another, two squares
 * tapped or a drag: played if it is a move; else a piece of the owner's is
 * picked up, or put down again
 */

static void chessapp_chosen(FAR struct chessapp_s *d, int from, int to,
                            uint32_t answers)
{
  FAR struct chess_pos_s *pos = &d->game.pos;
  int piece = chess_at(pos, to);
  int before = d->picked;
  uint64_t quiet;
  uint64_t captures;
  uint16_t move;

  if (!chessapp_turn(d))
    {
      chessapp_answer(d, answers, false);
      return;
    }

  chessapp_no_hint(d);
  if (from >= 0)
    {
      move = chess_find(pos, from, to, 0);
      if (move != CHESS_NOMOVE && chess_promotion(move) != 0)
        {
          chessapp_promote(d, move, answers, false);
          return;
        }

      if (move != CHESS_NOMOVE)
        {
          chessapp_play(d, move, answers, false);
          return;
        }
    }

  /* Another piece of the owner's in place of the one picked up; a drag
   * onto one is no move
   */

  if (piece != 0 && CHESS_SIDE(piece) == d->game.meta.colour &&
      (from < 0 || from == before))
    {
      chessapp_put_down(d);
      chess_targets(pos, to, &quiet, &captures);
      if ((quiet | captures) == 0)
        {
          d->said = CHESSAPP_SAID_STUCK;
        }
      else if (to != before)
        {
          d->picked = to;
        }
    }
  else
    {
      d->said = from >= 0 ? CHESSAPP_SAID_NO_MOVE : CHESSAPP_SAID_NONE;
    }

  chessapp_answer(d, answers, false);
}

/* What is typed, at each key, and submitted */

static void chessapp_text(FAR struct chessapp_s *d,
                          FAR const pnut_ui_text_t *t)
{
  struct chess_input_s in;

  chessapp_no_hint(d);
  chessapp_put_down(d);
  strlcpy(d->typed, t->text, sizeof(d->typed));
  if (t->submitted && chessapp_turn(d))
    {
      chess_input(&d->game.pos, d->typed, &in);
      if (in.state == CHESS_INPUT_MOVE)
        {
          chessapp_play(d, in.move, t->serial, true);
          return;
        }

      if (in.state == CHESS_INPUT_PROMOTE)
        {
          chessapp_promote(d, in.move, t->serial, true);
          return;
        }

      if (in.state != CHESS_INPUT_AMBIGUOUS)
        {
          d->said = CHESSAPP_SAID_NO_MOVE;
        }
    }

  chessapp_answer(d, t->serial, false);
}

/* The last moves back to one of the owner's, that one too */

static void chessapp_undo(FAR struct chessapp_s *d)
{
  FAR struct chess_game_s *g = &d->game;
  int side = g->pos.side;
  int plies = g->plies;

  if (g->end >= CHESS_END_RESIGNED)
    {
      return;                     /* Ended by word: it stands */
    }

  chessapp_no_hint(d);
  chessapp_put_down(d);

  /* The one before the last was the owner's if he is to move */

  plies -= side == g->meta.colour ? 2 : 1;
  if (plies < 0)
    {
      d->said = CHESSAPP_SAID_NO_UNDO;
      chessapp_answer(d, 0, false);
      return;
    }

  chessapp_halt(d);
  while (g->plies > plies && chess_game_undo(g) == 0)
    {
    }

  d->declined = false;
  chessapp_changed(d, true);
  chessapp_answer(d, 0, false);
  chessapp_go_on(d);
}

static void chessapp_ask_hint(FAR struct chessapp_s *d)
{
  if (chessapp_turn(d))
    {
      chessapp_put_down(d);
      d->think = CHESSAPP_THINK_HINT;
      chessapp_answer(d, 0, false);
      chessapp_pump(d);
    }
}

/* The moves so far, the newest page of them */

static void chessapp_moves(FAR struct chessapp_s *d)
{
  int pairs = chessapp_pairs(d);

  if (d->game.plies == 0)
    {
      chessapp_put_down(d);
      d->said = CHESSAPP_SAID_NO_MOVES;
      chessapp_answer(d, 0, false);
      return;
    }

  chessapp_no_hint(d);
  chessapp_afresh(d);
  d->first = pairs > CHESSAPP_ROWS ? pairs - CHESSAPP_ROWS : 0;
  chessapp_show_moves(d);
}

/* A draw claimed where one may be; else offered, for the phone to answer
 * with its next move
 */

static void chessapp_draw(FAR struct chessapp_s *d)
{
  if (chess_game_claim_allowed(&d->game) != CHESS_CLAIM_NONE)
    {
      chessapp_halt(d);
      chess_game_claim(&d->game, CHESS_NOMOVE);
      chessapp_put_down(d);
    }
  else if (chess_game_offer(&d->game, d->game.meta.colour) < 0)
    {
      return;
    }

  d->declined = false;
  chessapp_changed(d, true);
  chessapp_answer(d, 0, false);
  chessapp_pump(d);
}

static void chessapp_resign(FAR struct chessapp_s *d)
{
  chessapp_halt(d);
  if (chess_game_resign(&d->game, d->game.meta.colour) == 0)
    {
      chessapp_put_down(d);
      d->declined = false;
      chessapp_changed(d, true);
    }

  chessapp_answer(d, 0, false);
  chessapp_pump(d);
}

/* New game, at a level at first */

static void chessapp_new_game(FAR struct chessapp_s *d, uint8_t level)
{
  if (d->ngames >= CHESSSTORE_MAX)
    {
      chessapp_ask(d, CHESSAPP_ASK_FULL);
      return;
    }

  d->level  = level;
  d->colour = CHESSAPP_RANDOM;
  chessapp_afresh(d);
  chessapp_show_new(d);
  chessapp_place(d);
}

/* The app's own action: a new game once this one is over; the move hinted;
 * with the cursor, its square chosen; else the moves
 */

static void chessapp_middle_key(FAR struct chessapp_s *d, uint32_t square)
{
  if (d->game.result != CHESS_ONGOING)
    {
      chessapp_new_game(d, d->game.meta.level);
    }
  else if (square != 0 && chessapp_turn(d))
    {
      square = chessapp_flip(d, square - 1);
      chessapp_chosen(d, d->picked == (int)square ? CHESSAPP_NOWHERE :
                         d->picked, square, 0);
    }
  else if (d->hint != CHESS_NOMOVE)
    {
      if (chess_promotion(d->hint) != 0)
        {
          chessapp_promote(d, d->hint, 0, false);
        }
      else
        {
          chessapp_play(d, d->hint, 0, false);
        }
    }
  else
    {
      chessapp_moves(d);
    }
}

/* Back from the board: a piece picked up put down, else the games, the
 * phone thinking no more
 */

static void chessapp_back(FAR struct chessapp_s *d)
{
  if (d->picked >= 0)
    {
      chessapp_put_down(d);
      chessapp_answer(d, 0, false);
      return;
    }

  chessapp_halt(d);
  chessapp_afresh(d);
  d->focus = d->number;
  chessapp_show_games(d);
  chessapp_place(d);
  if (d->unsaved != 0)
    {
      chessapp_ask(d, CHESSAPP_ASK_NOT_SAVED);
    }
}

/* A game asked to be opened, or a new one to be started, once the one
 * before is written
 */

static void chessapp_want(FAR struct chessapp_s *d, uint8_t want,
                          uint16_t number)
{
  d->want        = want;
  d->want_number = number;
  d->unsaved     = 0;             /* Its last chance */
  chessapp_pump(d);
}

/* The game in d->game on the board, the phone thinking if it is its turn */

static void chessapp_opened(FAR struct chessapp_s *d)
{
  chessapp_afresh(d);
  d->declined = false;
  d->screen   = CHESSAPP_BOARD;
  d->at       = chessapp_flip(d, d->game.meta.colour == CHESS_WHITE ?
                                 12 : 52);         /* The king's pawn */
  chessapp_last(d);
  chessapp_answer(d, 0, false);
  chessapp_place(d);
  chessapp_go_on(d);
}

/* New game's Start.  Written at once, so that its number is taken. */

static void chessapp_start_game(FAR struct chessapp_s *d)
{
  FAR struct chess_meta_s *meta = &d->game.meta;

  chess_game_new(&d->game);
  meta->opponent = CHESS_VS_PHONE;
  meta->level    = d->level;
  meta->colour   = d->colour == CHESSAPP_WHITE ? CHESS_WHITE :
                   d->colour == CHESSAPP_BLACK ? CHESS_BLACK :
                   (d->random() & 1) != 0 ? CHESS_BLACK : CHESS_WHITE;
  meta->started  = d->now();
  d->number      = chessstore_free(d->games, d->ngames);
  d->fresh       = true;
  chessapp_changed(d, true);
  chessapp_opened(d);
}

/* The jobs, on the worker: each touches nothing but what it was handed */

static void chessapp_run_list(FAR void *arg)
{
  FAR struct chessapp_file_s *f = arg;

  f->ret = chessstore_list(f->dir, f->buf, f->list);
}

static void chessapp_run_read(FAR void *arg)
{
  FAR struct chessapp_file_s *f = arg;

  f->ret = chessstore_read(f->dir, f->number, f->buf);
  if (f->ret >= 0)
    {
      f->ret = chess_game_load(&f->game, f->buf, f->ret);
    }

  if (f->ret >= 0 && f->game.meta.opponent != CHESS_VS_PHONE)
    {
      f->ret = -ENOTSUP;          /* Of a Chess to come */
    }
}

static void chessapp_run_save(FAR void *arg)
{
  FAR struct chessapp_file_s *f = arg;

  f->ret = f->len > 0 ? chessstore_write(f->dir, f->number, f->buf,
                                         f->len) : -EINVAL;
}

static void chessapp_run_delete(FAR void *arg)
{
  FAR struct chessapp_file_s *f = arg;

  f->ret = chessstore_delete(f->dir, f->number);
}

static void chessapp_run_think(FAR void *arg)
{
  FAR struct chessapp_brain_s *b = arg;

  b->think(b->engine, &b->ask, &b->found);
}

/* A game read: on the board; or why not */

static void chessapp_read_done(FAR struct chessapp_s *d)
{
  FAR struct chessapp_file_s *f = &d->file;

  if (d->stopping || d->finishing ||
      (d->screen != 0 && d->screen != CHESSAPP_GAMES))
    {
      return;                     /* The owner has gone on */
    }

  if (f->ret >= 0)
    {
      d->game    = f->game;
      d->number  = f->number;
      d->changed = false;
      d->unsaved = 0;
      d->fresh   = true;
      chessapp_enter(d);
      chessapp_opened(d);
      return;
    }

  pnut_log(&d->module, PNUT_LOG_WARNING, "game %u not read: %d", f->number,
           f->ret);
  d->focus = f->number;
  chessapp_show_games(d);
  d->subject = f->number;
  chessapp_ask(d, f->ret == -EINVAL ? CHESSAPP_ASK_DAMAGED :
                                      CHESSAPP_ASK_NOT_OPENED);
}

static void chessapp_save_done(FAR struct chessapp_s *d)
{
  if (d->file.ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "game %u not saved: %d",
               d->file.number, d->file.ret);
      if (d->file.number == d->number)
        {
          d->changed = true;
          d->unsaved = d->file.ret;
          chessapp_answer(d, 0, false);
          if (d->screen == CHESSAPP_GAMES && d->ask == CHESSAPP_ASK_NONE)
            {
              chessapp_ask(d, CHESSAPP_ASK_NOT_SAVED);
            }
        }
    }
}

/* The games listed: shown, unless one is to be opened at once */

static void chessapp_list_done(FAR struct chessapp_s *d)
{
  int ret = d->file.ret;
  int i;

  d->listed = ret >= 0;
  d->ngames = ret >= 0 ? ret : 0;
  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "games not read: %d", ret);
    }

  memcpy(d->games, d->file.list, d->ngames * sizeof(d->games[0]));
  for (i = 0; i < d->ngames && d->games[i].number != d->want_number; i++)
    {
    }

  if (d->want == CHESSAPP_WANT_OPEN && i == d->ngames)
    {
      d->want = CHESSAPP_WANT_NONE;       /* Gone since */
    }

  if (d->want == CHESSAPP_WANT_NONE && !d->stopping && !d->finishing &&
      (d->screen == 0 || d->screen == CHESSAPP_GAMES))
    {
      chessapp_show_games(d);
    }
}

/* A job on a file is done: what it was for, then the next */

static void chessapp_file_done(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct chessapp_s *d = ((FAR struct chessapp_file_s *)arg)->app;
  uint8_t busy = d->busy;

  d->busy = CHESSAPP_IDLE;
  switch (busy)
    {
      case CHESSAPP_LISTING:
        chessapp_list_done(d);
        break;

      case CHESSAPP_READING:
        chessapp_read_done(d);
        break;

      case CHESSAPP_SAVING:
        chessapp_save_done(d);
        break;

      default:
        if (d->file.ret < 0)
          {
            pnut_log(&d->module, PNUT_LOG_WARNING, "game %u not deleted: %d",
                     d->file.number, d->file.ret);
            d->relist = true;     /* It is still there */
            if (d->screen == CHESSAPP_GAMES)
              {
                chessapp_ask(d, CHESSAPP_ASK_NOT_DELETED);
              }
          }

        break;
    }

  chessapp_pump(d);
}

/* What was thought of: the phone's move, or its answer to a draw offered;
 * or the owner's hint
 */

static void chessapp_think_done(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct chessapp_brain_s *b = arg;
  FAR struct chessapp_s *d = b->app;
  FAR struct chess_game_s *g = &d->game;
  uint8_t think = d->think;
  bool offered;
  int ret;

  d->busy = CHESSAPP_IDLE;
  if (b->halted)
    {
      chessapp_pump(d);
      return;
    }

  d->think = CHESSAPP_THINK_NONE;
  if (think == CHESSAPP_THINK_HINT)
    {
      if (chess_is_legal(&g->pos, b->found.best))
        {
          d->hint   = b->found.best;
          d->picked = CHESS_FROM(d->hint);
        }

      chessapp_answer(d, 0, false);
      chessapp_pump(d);
      return;
    }

  offered = g->meta.offer != 0;
  if (offered && b->found.depth > 0 &&
      chess_accepts_draw(b->found.best_score))
    {
      ret = chess_game_agree(g);
    }
  else
    {
      ret = chess_think_play(g, &b->found);
      d->declined = offered && g->result == CHESS_ONGOING;
    }

  if (ret < 0)
    {
      pnut_log(&d->module, PNUT_LOG_ERROR, "no move of the phone's: %d",
               ret);
    }

  chessapp_put_down(d);
  chessapp_changed(d, true);
  chessapp_answer(d, 0, false);
  chessapp_pump(d);
}

static void chessapp_retry(FAR struct pnut_loop_s *loop,
                           FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct chessapp_s *d = arg;

  d->retry = NULL;
  chessapp_pump(d);
}

/* The engine asked, or, when there is no memory for it, in a while */

static int chessapp_start_think(FAR struct chessapp_s *d)
{
  FAR struct chessapp_brain_s *b = &d->brain;
  int ret;

  if (b->engine == NULL)
    {
      b->engine = chess_engine_new((size_t)CONFIG_PNUT_APP_CHESS_TABLE_KB *
                                   1024);
      if (b->engine == NULL)
        {
          return -ENOMEM;
        }
    }

  if (d->fresh)
    {
      chess_engine_clear(b->engine);
      d->fresh = false;
    }

  chess_think_game(&b->ask, &d->game);
  b->ask.level  = d->game.meta.level;
  b->ask.seed   = d->random();
  b->ask.clock  = chessapp_clock;
  b->ask.cancel = &b->cancel;
  if (d->think == CHESSAPP_THINK_HINT)
    {
      b->ask.vary = 0;            /* The best move, not one close to it */
    }

  atomic_store(&b->cancel, false);
  b->halted = false;
  ret = pnut_job_submit_background(d->module.loop, chessapp_run_think,
                                   chessapp_think_done, b);
  if (ret == 0)
    {
      d->busy = CHESSAPP_THINKING;
    }

  return ret;
}

/* A job on the files handed to the worker */

static void chessapp_start_file(FAR struct chessapp_s *d, uint8_t busy,
                                uint16_t number, pnut_job_run_t run)
{
  int ret;

  d->busy        = busy;
  d->file.number = number;
  d->file.dir    = d->dir;
  ret = pnut_job_submit(d->module.loop, run, chessapp_file_done, &d->file);
  if (ret < 0)
    {
      d->file.ret = ret;
      chessapp_file_done(d->module.loop, &d->file);
    }
}

/* The game's bytes, made here and written there.  A game that gives none
 * (one that saving forbids: none that is played here) fails as a write does.
 */

static void chessapp_start_save(FAR struct chessapp_s *d)
{
  int ret = chess_game_save(&d->game, d->file.buf, sizeof(d->file.buf));

  d->changed  = false;
  d->file.len = ret > 0 ? ret : 0;
  chessapp_start_file(d, CHESSAPP_SAVING, d->number, chessapp_run_save);
}

static void chessapp_left(FAR struct pnut_ui_client_s *client, int status,
                          FAR const pnut_ui_reply_t *out,
                          FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct chessapp_s *d = arg;

  pnut_loop_stop(d->module.loop, d->ret);
}

/* The next job, once the worker is free: a game deleted before its number
 * is taken again, the game written before another is opened in its place,
 * and all of them before a think, which may take long.  Stopping, what is to
 * be written alone, then the app goes.
 */

static void chessapp_pump(FAR struct chessapp_s *d)
{
  pnut_ui_leave_request_t leave;
  bool write = d->changed && d->unsaved == 0;
  uint8_t want = d->want;

  if (d->busy != CHESSAPP_IDLE)
    {
      return;
    }

  if (d->remove != 0)
    {
      uint16_t number = d->remove;

      d->remove = 0;
      chessapp_start_file(d, CHESSAPP_DELETING, number,
                          chessapp_run_delete);
    }
  else if (write)
    {
      chessapp_start_save(d);
    }
  else if (d->finishing)
    {
      pnut_module_finished(&d->module);
    }
  else if (d->stopping)
    {
      if (!d->leaving)
        {
          d->leaving = true;
          memset(&leave, 0, sizeof(leave));
          if (pnut_ui_leave(&d->ui, &leave, CHESSAPP_TIMEOUT, chessapp_left,
                            d) < 0)
            {
              pnut_loop_stop(d->module.loop, d->ret);
            }
        }
    }
  else if (d->relist)
    {
      d->relist = false;
      chessapp_start_file(d, CHESSAPP_LISTING, 0, chessapp_run_list);
    }
  else if (want == CHESSAPP_WANT_NEW)
    {
      d->want = CHESSAPP_WANT_NONE;
      chessapp_start_game(d);
    }
  else if (want == CHESSAPP_WANT_OPEN)
    {
      d->want = CHESSAPP_WANT_NONE;
      if (d->want_number == d->number)
        {
          chessapp_opened(d);     /* As it was left */
        }
      else
        {
          chessapp_start_file(d, CHESSAPP_READING, d->want_number,
                              chessapp_run_read);
        }
    }
  else if (d->think != CHESSAPP_THINK_NONE && d->retry == NULL &&
           chessapp_start_think(d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "no memory to think");
      if (pnut_timer_start(d->module.loop, CHESSAPP_RETRY, 0,
                           chessapp_retry, d, &d->retry) < 0)
        {
          d->retry = NULL;
        }
    }
}

/* The app goes, once what is to be written is */

static void chessapp_leave(FAR struct chessapp_s *d)
{
  d->stopping = true;
  d->unsaved  = 0;                /* Its last chance */
  chessapp_halt(d);
  chessapp_pump(d);
}

/* A game deleted, the one open among them */

static void chessapp_delete(FAR struct chessapp_s *d)
{
  int i;

  for (i = 0; i < d->ngames && d->games[i].number != d->subject; i++)
    {
    }

  if (i == d->ngames)
    {
      return;
    }

  if (d->remove != 0)
    {
      chessapp_ask(d, CHESSAPP_ASK_NOT_DELETED);  /* One is on its way */
      return;
    }

  /* The focus on the game after it, or before it for the last */

  d->ngames--;
  memmove(&d->games[i], &d->games[i + 1],
          (d->ngames - i) * sizeof(d->games[0]));
  d->focus = d->ngames == 0 ? 0 :
             d->games[i < d->ngames ? i : i - 1].number;
  if (d->number == d->subject)
    {
      d->number  = 0;
      d->changed = false;
      d->unsaved = 0;
    }

  if (d->want == CHESSAPP_WANT_OPEN && d->want_number == d->subject)
    {
      d->want = CHESSAPP_WANT_NONE;
    }

  d->remove = d->subject;
  chessapp_show_games(d);
  chessapp_pump(d);
}

/* New game's row changed */

static void chessapp_new_changed(FAR struct chessapp_s *d, uint32_t id)
{
  memset(&d->update, 0, sizeof(d->update));
  chessapp_new_row(d, &d->update.change.row, id);
  chessapp_update(d, CHESSAPP_NEW, PNUT_UI_UPDATE_REQUEST_ROW_TAG);
}

/* The sheet answered: it has closed */

static void chessapp_answered(FAR struct chessapp_s *d,
                              FAR const pnut_ui_input_t *in)
{
  uint8_t ask = d->ask;
  uint16_t move;

  d->ask = CHESSAPP_ASK_NONE;
  if (in->action == PNUT_UI_INPUT_ACTION_CONFIRMED)
    {
      if (ask == CHESSAPP_ASK_RESIGN)
        {
          chessapp_resign(d);
        }
      else if (ask == CHESSAPP_ASK_DELETE || ask == CHESSAPP_ASK_DAMAGED)
        {
          chessapp_delete(d);
        }

      return;
    }

  if (in->action != PNUT_UI_INPUT_ACTION_CHOICE_MADE)
    {
      return;                     /* Cancelled: the screen as it was */
    }

  switch (ask)
    {
      case CHESSAPP_ASK_LEVEL:
        d->level = in->row;
        chessapp_new_changed(d, CHESSAPP_ROW_LEVEL);
        break;

      case CHESSAPP_ASK_COLOUR:
        d->colour = in->row;
        chessapp_new_changed(d, CHESSAPP_ROW_COLOUR);
        break;

      case CHESSAPP_ASK_RELEVEL:
        if (d->game.meta.level != in->row)
          {
            d->game.meta.level = in->row;
            chessapp_changed(d, false);
            chessapp_pump(d);
          }

        break;

      case CHESSAPP_ASK_PROMOTE:
        move = chess_find(&d->game.pos, d->from, d->to, in->row);
        if (move != CHESS_NOMOVE)
          {
            chessapp_play(d, move, d->serial, d->serial != 0);
          }

        break;

      default:
        break;
    }
}

static void chessapp_option(FAR struct chessapp_s *d, uint32_t option)
{
  switch (option)
    {
      case CHESSAPP_OPT_UNDO:
        chessapp_undo(d);
        break;

      case CHESSAPP_OPT_HINT:
        chessapp_ask_hint(d);
        break;

      case CHESSAPP_OPT_MOVES:
        chessapp_moves(d);
        break;

      case CHESSAPP_OPT_FLIP:
        d->game.meta.flipped = !d->game.meta.flipped;
        chessapp_changed(d, false);
        chessapp_answer(d, 0, false);
        chessapp_pump(d);
        break;

      case CHESSAPP_OPT_DRAW:
        chessapp_draw(d);
        break;

      case CHESSAPP_OPT_RESIGN:
        chessapp_ask(d, CHESSAPP_ASK_RESIGN);
        break;

      case CHESSAPP_OPT_LEVEL:
        chessapp_ask(d, CHESSAPP_ASK_RELEVEL);
        break;

      case CHESSAPP_OPT_NEW:
        chessapp_middle_key(d, 0);
        break;

      default:
        break;
    }
}

/* What was done on the board */

static void chessapp_board_input(FAR struct chessapp_s *d,
                                 FAR const pnut_ui_input_t *in)
{
  if (d->screen != CHESSAPP_BOARD)
    {
      return;                     /* Told as the app left it */
    }

  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_SQUARE_CHOSEN:
        chessapp_chosen(d, CHESSAPP_NOWHERE,
                        chessapp_flip(d, in->square - 1), in->serial);
        break;

      case PNUT_UI_INPUT_ACTION_PIECE_MOVED:
        chessapp_chosen(d, chessapp_flip(d, in->from - 1),
                        chessapp_flip(d, in->square - 1), in->serial);
        break;

      case PNUT_UI_INPUT_ACTION_CURSOR_MOVED:
        d->cursor = (int)in->square - 1;
        d->at     = d->cursor >= 0 ? d->cursor : d->at;
        d->said   = CHESSAPP_SAID_NONE;
        chessapp_answer(d, 0, false);
        break;

      case PNUT_UI_INPUT_ACTION_MIDDLE:
        chessapp_middle_key(d, in->square);
        break;

      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
        chessapp_option(d, in->option);
        break;

      case PNUT_UI_INPUT_ACTION_BACK:
        chessapp_back(d);
        break;

      default:
        break;
    }
}

static void chessapp_games_input(FAR struct chessapp_s *d,
                                 FAR const pnut_ui_input_t *in)
{
  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_ROW_OPENED:
        if (in->row == CHESSAPP_ROW_NEW)
          {
            chessapp_new_game(d, CHESSAPP_LEVEL);
          }
        else
          {
            chessapp_want(d, CHESSAPP_WANT_OPEN, in->row);
          }

        break;

      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
        if (in->option == CHESSAPP_OPT_NEW)
          {
            chessapp_new_game(d, CHESSAPP_LEVEL);
          }
        else if (in->option == CHESSAPP_OPT_DELETE &&
                 in->row != CHESSAPP_ROW_NEW)
          {
            d->subject = in->row;
            chessapp_ask(d, CHESSAPP_ASK_DELETE);
          }

        break;

      case PNUT_UI_INPUT_ACTION_BACK:
        chessapp_leave(d);
        break;

      default:
        break;
    }
}

static void chessapp_new_input(FAR struct chessapp_s *d,
                               FAR const pnut_ui_input_t *in)
{
  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_ROW_OPENED:
        chessapp_ask(d, in->row == CHESSAPP_ROW_LEVEL ?
                     CHESSAPP_ASK_LEVEL : CHESSAPP_ASK_COLOUR);
        break;

      case PNUT_UI_INPUT_ACTION_MIDDLE:
        chessapp_want(d, CHESSAPP_WANT_NEW, 0);
        break;

      case PNUT_UI_INPUT_ACTION_BACK:
        chessapp_show_games(d);
        chessapp_place(d);
        break;

      default:
        break;
    }
}

static void chessapp_moves_input(FAR struct chessapp_s *d,
                                 FAR const pnut_ui_input_t *in)
{
  int pairs = chessapp_pairs(d);

  if (in->action == PNUT_UI_INPUT_ACTION_BACK)
    {
      d->screen = CHESSAPP_BOARD;
      chessapp_answer(d, 0, false);
    }
  else if (in->action == PNUT_UI_INPUT_ACTION_OPTION_CHOSEN)
    {
      if (in->option == CHESSAPP_OPT_EARLIER)
        {
          d->first = d->first > CHESSAPP_ROWS ? d->first - CHESSAPP_ROWS : 0;
        }
      else if (d->first + 2 * CHESSAPP_ROWS < pairs)
        {
          d->first += CHESSAPP_ROWS;
        }
      else
        {
          d->first = pairs > CHESSAPP_ROWS ? pairs - CHESSAPP_ROWS : 0;
        }

      chessapp_show_moves(d);
    }
}

static void chessapp_input(FAR struct chessapp_s *d,
                           FAR const pnut_ui_input_t *in)
{
  if (in->screen == CHESSAPP_SHEET)
    {
      chessapp_answered(d, in);
      return;
    }

  /* Told of a screen the app has left since: nothing.  An option or the
   * like given just as a sheet came: nothing under it.
   */

  if (in->screen != d->screen || d->ask != CHESSAPP_ASK_NONE)
    {
      return;
    }

  switch (in->screen)
    {
      case CHESSAPP_GAMES:
        chessapp_games_input(d, in);
        break;

      case CHESSAPP_NEW:
        chessapp_new_input(d, in);
        break;

      case CHESSAPP_BOARD:
        chessapp_board_input(d, in);
        break;

      case CHESSAPP_MOVES:
        chessapp_moves_input(d, in);
        break;

      default:
        break;
    }
}

/* A page of the games' rows */

static void chessapp_page(FAR struct chessapp_s *d, uint32_t first)
{
  FAR pnut_ui_rows_request_t *in = &d->rows;
  uint32_t i;
  int ret;

  memset(in, 0, sizeof(*in));
  in->screen = CHESSAPP_GAMES;
  in->first  = first;
  for (i = first; i <= (uint32_t)d->ngames &&
                  in->rows_count < CHESSAPP_ROWS; i++)
    {
      chessapp_row(d, &in->rows[in->rows_count++], i);
    }

  ret = pnut_ui_rows(&d->ui, in, CHESSAPP_TIMEOUT, chessapp_done, d);
  if (ret < 0)
    {
      chessapp_unsent(d, ret);
    }
}

/* On top again: the screen it was on, what was typed forgotten, as the
 * system UI's line is empty after Home; games that could not be read are
 * tried again
 */

static void chessapp_again(FAR struct chessapp_s *d)
{
  switch (d->screen)
    {
      case CHESSAPP_BOARD:
        chessapp_afresh(d);
        chessapp_answer(d, 0, false);
        break;

      case CHESSAPP_MOVES:
        chessapp_show_moves(d);
        break;

      case CHESSAPP_NEW:
        chessapp_show_new(d);
        break;

      case CHESSAPP_GAMES:
        if (!d->listed)
          {
            d->relist = true;
            chessapp_pump(d);
            break;
          }

        chessapp_show_games(d);
        break;

      default:
        break;                    /* Nothing yet: it comes once listed */
    }
}

/* The first event: the games read, and the one open when the app was
 * stopped opened again
 */

static void chessapp_welcome(FAR struct chessapp_s *d,
                             FAR const pnut_ui_welcome_t *w)
{
  uint16_t number;

  if (d->welcomed)
    {
      return;
    }

  d->welcomed = true;
  if (w->reason == PNUT_UI_WELCOME_REASON_RESUMED && w->token.size == 2)
    {
      number = w->token.bytes[0] | w->token.bytes[1] << 8;
      if (number > 0 && number <= CHESSSTORE_NUMBERS)
        {
          d->want        = CHESSAPP_WANT_OPEN;
          d->want_number = number;
        }
    }

  d->relist = true;
  chessapp_pump(d);
}

static void chessapp_event(FAR struct pnut_ui_client_s *client, int status,
                           FAR const pnut_ui_event_t *ev, FAR void *arg)
{
  FAR struct chessapp_s *d = arg;

  if (ev == NULL)
    {
      pnut_log(&d->module, PNUT_LOG_INFO, "the system UI ended it: %d",
               status);
      d->ui_open = false;
      pnut_loop_stop(d->module.loop, d->ret);
      return;
    }

  pnut_ui_open_credit(client, d->stream, 1);
  switch (ev->which_kind)
    {
      case PNUT_UI_EVENT_WELCOME_TAG:
        chessapp_welcome(d, &ev->kind.welcome);
        break;

      case PNUT_UI_EVENT_INPUT_TAG:
        chessapp_input(d, &ev->kind.input);
        break;

      case PNUT_UI_EVENT_TEXT_TAG:
        if (ev->kind.text.screen == CHESSAPP_BOARD &&
            d->screen == CHESSAPP_BOARD && d->ask == CHESSAPP_ASK_NONE)
          {
            chessapp_text(d, &ev->kind.text);
          }

        break;

      case PNUT_UI_EVENT_PAGE_TAG:
        if (ev->kind.page.screen == CHESSAPP_GAMES)
          {
            chessapp_page(d, ev->kind.page.first);
          }

        break;

      case PNUT_UI_EVENT_HIDDEN_TAG:
        d->hidden = true;         /* The phone thinks on */
        break;

      case PNUT_UI_EVENT_SHOWN_TAG:
        d->hidden = false;
        chessapp_again(d);
        break;

      case PNUT_UI_EVENT_STOP_TAG:
        chessapp_leave(d);
        break;

      default:
        break;
    }
}

static void chessapp_ui_opened(FAR struct pnut_ui_client_s *client,
                               int status, FAR const pnut_error_t *err,
                               FAR void *arg)
{
  FAR struct chessapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_ERROR, "open: %d", status);
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static void chessapp_ui_state(FAR struct pnut_ui_client_s *client,
                              bool connected, FAR void *arg)
{
  FAR struct chessapp_s *d = arg;
  pnut_ui_open_request_t in;

  if (!connected)
    {
      if (d->ui_open)
        {
          pnut_log(&d->module, PNUT_LOG_INFO, "the system UI went");
          pnut_loop_stop(d->module.loop, 0);
        }

      return;
    }

  d->ui_open = true;
  memset(&in, 0, sizeof(in));
  in.level = CHESSAPP_ASKS;
  if (pnut_ui_open(client, &in, CHESSAPP_CREDIT, CHESSAPP_TIMEOUT,
                   chessapp_ui_opened, chessapp_event, d, &d->stream) < 0)
    {
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static int chessapp_start(FAR struct pnut_module_s *module,
                          FAR struct pnut_loop_s *loop)
{
  FAR struct chessapp_s *d = (FAR struct chessapp_s *)module;
  int ret;

  ret = pnut_ui_connect(loop, CHESSAPP_UI, chessapp_ui_state, d, &d->ui);
  if (ret < 0)
    {
      return ret;
    }

  pnut_module_ready(module);
  return 0;
}

/* The loop is to stop, whoever asked: the think stopped, the game written
 * if it changed since
 */

static int chessapp_finish(FAR struct pnut_module_s *module,
                           FAR struct pnut_loop_s *loop)
{
  FAR struct chessapp_s *d = (FAR struct chessapp_s *)module;

  chessapp_halt(d);
  d->unsaved = 0;
  if (d->busy == CHESSAPP_IDLE && !d->changed && d->remove == 0)
    {
      return OK;
    }

  d->finishing = true;
  chessapp_pump(d);
  return -EINPROGRESS;
}

static void chessapp_stop(FAR struct pnut_module_s *module,
                          FAR struct pnut_loop_s *loop)
{
  FAR struct chessapp_s *d = (FAR struct chessapp_s *)module;

  chessapp_halt(d);
  pnut_ui_disconnect(&d->ui);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void chessapp_init(FAR struct chessapp_s *d)
{
  memset(d, 0, sizeof(*d));
  d->module.name   = "chess-app";
  d->module.start  = chessapp_start;
  d->module.stop   = chessapp_stop;
  d->module.finish = chessapp_finish;
  d->dir           = CHESSAPP_DIR;
  d->now           = chessapp_now;
  d->random        = chessapp_random;
  d->level         = CHESSAPP_LEVEL;
  d->colour        = CHESSAPP_RANDOM;
  d->file.app      = d;
  d->brain.app     = d;
  d->brain.think   = chess_think;
  chess_game_new(&d->game);
  chessapp_afresh(d);
}

void chessapp_free(FAR struct chessapp_s *d)
{
  chess_engine_free(d->brain.engine);
  d->brain.engine = NULL;
}

bool chessapp_turn(FAR const struct chessapp_s *d)
{
  return d->game.result == CHESS_ONGOING &&
         d->game.pos.side == d->game.meta.colour;
}

bool chessapp_hinting(FAR const struct chessapp_s *d)
{
  return d->think == CHESSAPP_THINK_HINT;
}

int chessapp_flip(FAR const struct chessapp_s *d, int square)
{
  bool black = d->game.meta.colour == CHESS_BLACK;

  return square ^ (black != d->game.meta.flipped ? 7 : 56);
}
