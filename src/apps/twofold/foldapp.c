/****************************************************************************
 * pnut-os/src/apps/twofold/foldapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Twofold app (RFC 0037; the note of 2026-12-03), org.pnut.twofold:
 * its game (fold.c) on one screen, a Grid: the board's tiles by level,
 * bold, 6 and up inverted, the score and the best under the header.  Each
 * move the system UI sends is played and answered with the board at once
 * (now: one partial refresh), and the game is kept: written to its file
 * two seconds after the change, with those made meanwhile, and at once
 * when the app goes, so that it is there after the app is left or the
 * phone restarts.  Undo is
 * the primary action, U and Options › Undo too; Options › New game asks
 * first while a game is under way; Options › Board size, 4 x 4 or 5 x 5,
 * a new game.  No moves left: a sheet says so, New game; Cancel leaves the
 * board, to undo.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include <pnut/log.h>
#include <pnut/loop.h>
#include <pnut/msg.h>

#include "foldapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FOLDAPP_CREDIT    8
#define FOLDAPP_TIMEOUT   5000
#define FOLDAPP_LEVEL     5       /* Grid: catalogue level 5 */
#define FOLDAPP_PATH_MAX  96

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The random numbers of the device's generator */

static uint32_t foldapp_random(FAR void *arg)
{
  uint32_t v;

  arc4random_buf(&v, sizeof(v));
  return v;
}

/* The folders of a file's path made, those there kept */

static int foldapp_mkdirs(FAR const char *path)
{
  char dir[FOLDAPP_PATH_MAX];
  FAR char *p;

  if (strlcpy(dir, path, sizeof(dir)) >= sizeof(dir))
    {
      return -ENAMETOOLONG;
    }

  for (p = dir + 1; *p != '\0'; p++)
    {
      if (*p != '/')
        {
          continue;
        }

      *p = '\0';
      if (mkdir(dir, 0700) < 0 && errno != EEXIST)
        {
          return -errno;
        }

      *p = '/';
    }

  return 0;
}

/* A file read whole into buf: its length, or a negated errno */

static ssize_t foldapp_read(FAR const char *path, FAR uint8_t *buf,
                            size_t size)
{
  ssize_t got;
  int fd;

  fd = open(path, O_RDONLY);
  if (fd < 0)
    {
      return -errno;
    }

  got = read(fd, buf, size);
  if (got < 0)
    {
      got = -errno;
    }

  close(fd);
  return got;
}

/* The system UI answered a request: a refusal is logged */

static void foldapp_done(FAR struct pnut_ui_client_s *client, int status,
                         FAR const pnut_ui_reply_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct foldapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "ui refused: %d, %u", status,
               err != NULL ? (unsigned)err->code : 0);
    }
}

/* The game written to its file now if it changed since, the write due
 * then cancelled; a failure logged, the game still to write
 */

static void foldapp_write(FAR struct foldapp_s *d)
{
  int ret;

  if (d->keep != NULL)
    {
      pnut_timer_cancel(d->module.loop, d->keep);
      d->keep = NULL;
    }

  if (!d->changed)
    {
      return;
    }

  ret = foldapp_save(d);
  if (ret < 0)
    {
      /* Still changed: tried again with the next change, as it leaves or
       * as it stops
       */

      pnut_log(&d->module, PNUT_LOG_WARNING, "game not saved: %d", ret);
      return;
    }

  d->changed = false;
}

static void foldapp_keep_due(FAR struct pnut_loop_s *loop,
                             FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct foldapp_s *d = arg;

  d->keep = NULL;                 /* It ran once: its handle is gone */
  foldapp_write(d);
}

/* The game changed: written keep_delay after, with the changes made
 * meanwhile (FOLDAPP_KEEP_DELAY says why); at once without a timer
 */

static void foldapp_keep(FAR struct foldapp_s *d)
{
  d->changed = true;
  if (d->keep != NULL)
    {
      return;                     /* Due already */
    }

  if (pnut_timer_start(d->module.loop, d->keep_delay, 0, foldapp_keep_due,
                       d, &d->keep) < 0)
    {
      d->keep = NULL;
      foldapp_write(d);
    }
}

/* Leave: the app is done; its loop stops once the system UI answers */

static void foldapp_left(FAR struct pnut_ui_client_s *client, int status,
                         FAR const pnut_ui_reply_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct foldapp_s *d = arg;

  pnut_loop_stop(d->module.loop, d->ret);
}

static void foldapp_leave(FAR struct foldapp_s *d)
{
  pnut_ui_leave_request_t in;

  if (d->leaving)
    {
      return;
    }

  foldapp_write(d);               /* Kept before it goes */
  d->leaving = true;
  memset(&in, 0, sizeof(in));
  if (pnut_ui_leave(&d->ui, &in, FOLDAPP_TIMEOUT, foldapp_left, d) < 0)
    {
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static void foldapp_show(FAR struct foldapp_s *d)
{
  foldapp_build(d);
  d->ask = FOLDAPP_ASK_NONE;
  if (pnut_ui_show(&d->ui, &d->show, FOLDAPP_TIMEOUT, foldapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "board not shown");
    }
}

/* The board as the game stands (an Update, drawn at once: the answer to
 * a move), and Undo's softkey when it came or went
 */

static void foldapp_refresh(FAR struct foldapp_s *d)
{
  FAR pnut_ui_update_request_t *in = &d->update;

  memset(in, 0, sizeof(*in));
  in->screen = FOLDAPP_SCREEN;
  in->which_change = PNUT_UI_UPDATE_REQUEST_GRID_TAG;
  in->now = true;
  foldapp_grid(d, &in->change.grid);
  if (pnut_ui_update(&d->ui, in, FOLDAPP_TIMEOUT, foldapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "board not sent");
    }

  if (d->undo_on == d->game.undo)
    {
      return;
    }

  d->undo_on = d->game.undo;
  memset(in, 0, sizeof(*in));
  in->screen = FOLDAPP_SCREEN;
  in->which_change = PNUT_UI_UPDATE_REQUEST_MIDDLE_TAG;
  in->now = true;
  strlcpy(in->change.middle.label, _("Undo"),
          sizeof(in->change.middle.label));
  in->change.middle.off = !d->undo_on;
  if (pnut_ui_update(&d->ui, in, FOLDAPP_TIMEOUT, foldapp_done, d) < 0)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "undo not sent");
    }
}

/* A sheet over the board */

static void foldapp_ask(FAR struct foldapp_s *d, uint8_t ask)
{
  foldapp_build_ask(d, ask);
  d->ask = ask;
  if (pnut_ui_show(&d->ui, &d->show, FOLDAPP_TIMEOUT, foldapp_done, d) < 0)
    {
      d->ask = FOLDAPP_ASK_NONE;
      pnut_log(&d->module, PNUT_LOG_WARNING, "sheet not shown");
    }
}

/* A new game on a board of side: shown, kept */

static void foldapp_new(FAR struct foldapp_s *d, uint8_t side)
{
  fold_new(&d->game, side, d->random, d->random_arg);
  foldapp_refresh(d);
  foldapp_keep(d);
}

/* A move the owner made: answered with the board whatever it did (the
 * system UI waits for it before it tells the next one); played unless a
 * sheet asks, the game kept after it is shown, no move left said
 */

static void foldapp_move(FAR struct foldapp_s *d, int direction)
{
  static const int8_t ways[] =
  {
    -1, FOLD_UP, FOLD_DOWN, FOLD_LEFT, FOLD_RIGHT
  };

  int way = direction > 0 && direction < (int)sizeof(ways) ?
            ways[direction] : -1;
  int ret = FOLD_STILL;

  if (d->ask == FOLDAPP_ASK_NONE && way >= 0)
    {
      ret = fold_move(&d->game, way, d->random, d->random_arg);
    }

  foldapp_refresh(d);
  if (ret != FOLD_STILL)
    {
      foldapp_keep(d);
    }

  if (d->ask == FOLDAPP_ASK_NONE && !fold_can_move(&d->game))
    {
      foldapp_ask(d, FOLDAPP_ASK_OVER);
    }
}

static void foldapp_undo(FAR struct foldapp_s *d)
{
  if (fold_undo(&d->game))
    {
      foldapp_refresh(d);
      foldapp_keep(d);
    }
}

/* New game: asked first while a game is under way */

static void foldapp_ask_new(FAR struct foldapp_s *d)
{
  if (fold_playing(&d->game))
    {
      foldapp_ask(d, FOLDAPP_ASK_NEW);
    }
  else
    {
      foldapp_new(d, d->game.side);
    }
}

/* A size chosen: another one a new game, asked first while a game is
 * under way
 */

static void foldapp_sized(FAR struct foldapp_s *d, uint32_t side)
{
  if (side < FOLD_SIDE_MIN || side > FOLD_SIDE_MAX ||
      side == d->game.side)
    {
      return;
    }

  if (fold_playing(&d->game))
    {
      d->size = side;
      foldapp_ask(d, FOLDAPP_ASK_RESIZE);
    }
  else
    {
      foldapp_new(d, side);
    }
}

/* Welcome: the game saved, or a new one, on the board; no moves left in
 * it said
 */

static void foldapp_welcome(FAR struct foldapp_s *d,
                            FAR const pnut_ui_welcome_t *w)
{
  int ret;

  if (d->welcomed)
    {
      return;
    }

  d->welcomed = true;
  ret = foldapp_load(d);
  if (ret < 0 && ret != -ENOENT)
    {
      pnut_log(&d->module, PNUT_LOG_WARNING, "game not read: %d", ret);
    }

  foldapp_show(d);
  if (!fold_can_move(&d->game))
    {
      foldapp_ask(d, FOLDAPP_ASK_OVER);
    }
}

/* The sheet answered: it closed as it was */

static void foldapp_answer(FAR struct foldapp_s *d,
                           FAR const pnut_ui_input_t *in)
{
  uint8_t ask = d->ask;

  d->ask = FOLDAPP_ASK_NONE;
  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_CONFIRMED:
        if (ask == FOLDAPP_ASK_RESIZE)
          {
            foldapp_new(d, d->size);
          }
        else if (ask == FOLDAPP_ASK_NEW || ask == FOLDAPP_ASK_OVER)
          {
            foldapp_new(d, d->game.side);
          }

        break;

      case PNUT_UI_INPUT_ACTION_CHOICE_MADE:
        if (ask == FOLDAPP_ASK_SIZE)
          {
            foldapp_sized(d, in->row);
          }

        break;

      default:
        break;                    /* Cancelled: the board as it was */
    }
}

static void foldapp_input(FAR struct foldapp_s *d,
                          FAR const pnut_ui_input_t *in)
{
  if (in->screen == FOLDAPP_SHEET)
    {
      foldapp_answer(d, in);
      return;
    }

  if (in->screen != FOLDAPP_SCREEN)
    {
      return;
    }

  /* Undo or an option the owner gave as a sheet came (the system UI sends
   * none while it is open): nothing under it, which its answer would undo
   */

  if (d->ask != FOLDAPP_ASK_NONE &&
      (in->action == PNUT_UI_INPUT_ACTION_MIDDLE ||
       in->action == PNUT_UI_INPUT_ACTION_OPTION_CHOSEN))
    {
      return;
    }

  switch (in->action)
    {
      case PNUT_UI_INPUT_ACTION_MOVE:
        foldapp_move(d, in->which_value == PNUT_UI_INPUT_DIRECTION_TAG ?
                        (int)in->value.direction : 0);
        break;

      case PNUT_UI_INPUT_ACTION_MIDDLE:
        foldapp_undo(d);
        break;

      case PNUT_UI_INPUT_ACTION_BACK:
        foldapp_leave(d);
        break;

      case PNUT_UI_INPUT_ACTION_OPTION_CHOSEN:
        switch (in->option)
          {
            case FOLDAPP_OPT_NEW:
              foldapp_ask_new(d);
              break;

            case FOLDAPP_OPT_UNDO:
              foldapp_undo(d);
              break;

            case FOLDAPP_OPT_SIZE:
              foldapp_ask(d, FOLDAPP_ASK_SIZE);
              break;

            default:
              break;
          }

        break;

      default:
        break;                    /* A cell tapped: nothing */
    }
}

static void foldapp_event(FAR struct pnut_ui_client_s *client, int status,
                          FAR const pnut_ui_event_t *ev, FAR void *arg)
{
  FAR struct foldapp_s *d = arg;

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
        foldapp_welcome(d, &ev->kind.welcome);
        break;

      case PNUT_UI_EVENT_INPUT_TAG:
        foldapp_input(d, &ev->kind.input);
        break;

      case PNUT_UI_EVENT_SHOWN_TAG:

        /* On top again: the board, as the owner left it (a sheet over it
         * is gone)
         */

        if (d->welcomed)
          {
            foldapp_show(d);
          }

        break;

      case PNUT_UI_EVENT_STOP_TAG:

        /* It leaves, the game written first */

        foldapp_leave(d);
        break;

      default:
        break;
    }
}

static void foldapp_opened(FAR struct pnut_ui_client_s *client, int status,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct foldapp_s *d = arg;

  if (status != PNUT_STATUS_OK)
    {
      pnut_log(&d->module, PNUT_LOG_ERROR, "open: %d", status);
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static void foldapp_ui_state(FAR struct pnut_ui_client_s *client,
                             bool connected, FAR void *arg)
{
  FAR struct foldapp_s *d = arg;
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
  in.level = FOLDAPP_LEVEL;
  if (pnut_ui_open(client, &in, FOLDAPP_CREDIT, FOLDAPP_TIMEOUT,
                   foldapp_opened, foldapp_event, d, &d->stream) < 0)
    {
      d->ret = -EIO;
      pnut_loop_stop(d->module.loop, d->ret);
    }
}

static int foldapp_start(FAR struct pnut_module_s *module,
                         FAR struct pnut_loop_s *loop)
{
  FAR struct foldapp_s *d = (FAR struct foldapp_s *)module;
  int ret;

  ret = pnut_ui_connect(loop, FOLDAPP_UI, foldapp_ui_state, d, &d->ui);
  if (ret < 0)
    {
      return ret;
    }

  pnut_module_ready(module);
  return 0;
}

static void foldapp_stop(FAR struct pnut_module_s *module,
                         FAR struct pnut_loop_s *loop)
{
  FAR struct foldapp_s *d = (FAR struct foldapp_s *)module;

  foldapp_write(d);               /* However it ends: the game kept */
  pnut_ui_disconnect(&d->ui);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int foldapp_load(FAR struct foldapp_s *d)
{
  char temp[FOLDAPP_PATH_MAX];
  uint8_t buf[FOLD_SAVED];
  ssize_t got;
  int ret;

  got = foldapp_read(d->path, buf, sizeof(buf));
  if (got == -ENOENT)
    {
      /* NuttX removes the old file before renaming the new over it: a
       * restart between the two leaves only the new
       */

      snprintf(temp, sizeof(temp), "%s.new", d->path);
      got = foldapp_read(temp, buf, sizeof(buf));
    }

  ret = got < 0 ? (int)got : fold_load(&d->game, buf, got);
  if (ret < 0)
    {
      fold_new(&d->game, FOLD_SIDE_MIN, d->random, d->random_arg);
    }

  d->undo_on = d->game.undo;
  return ret;
}

int foldapp_save(FAR struct foldapp_s *d)
{
  char temp[FOLDAPP_PATH_MAX];
  uint8_t buf[FOLD_SAVED];
  ssize_t put;
  int ret;
  int fd;

  if (snprintf(temp, sizeof(temp), "%s.new", d->path) >= (int)sizeof(temp))
    {
      return -ENAMETOOLONG;
    }

  ret = foldapp_mkdirs(d->path);
  if (ret < 0)
    {
      return ret;
    }

  fold_save(&d->game, buf);
  fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0)
    {
      return -errno;
    }

  put = write(fd, buf, sizeof(buf));
  ret = put == (ssize_t)sizeof(buf) ? 0 : put < 0 ? -errno : -EIO;
  if (close(fd) < 0 && ret == 0)
    {
      ret = -errno;
    }

  if (ret == 0 && rename(temp, d->path) < 0)
    {
      ret = -errno;
    }

  if (ret < 0)
    {
      unlink(temp);
    }

  return ret;
}

void foldapp_grid(FAR struct foldapp_s *d, FAR pnut_ui_grid_t *g)
{
  FAR const struct fold_s *game = &d->game;
  uint8_t level;
  int i;

  memset(g, 0, sizeof(*g));
  g->rows    = game->side;
  g->columns = game->side;
  g->cells_count = game->side * game->side;
  for (i = 0; i < g->cells_count; i++)
    {
      level = game->now.squares[i];
      if (level == 0)
        {
          continue;               /* Empty */
        }

      snprintf(g->cells[i].text, sizeof(g->cells[i].text), "%u",
               (unsigned int)level);
      g->cells[i].style = level >= FOLDAPP_INVERTED ?
                          PNUT_UI_GRID_CELL_STYLE_INVERTED :
                          PNUT_UI_GRID_CELL_STYLE_BOLD;
    }

  snprintf(g->status, sizeof(g->status), _("Score %lu \xc2\xb7 Best %lu"),
           (unsigned long)game->now.score, (unsigned long)fold_best(game));
}

void foldapp_build(FAR struct foldapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;

  memset(in, 0, sizeof(*in));
  in->screen = FOLDAPP_SCREEN;
  strlcpy(in->title, _("Twofold"), sizeof(in->title));
  strlcpy(in->middle, _("Undo"), sizeof(in->middle));
  in->middle_off = !d->game.undo;
  d->undo_on = d->game.undo;

  in->options_count = 3;
  in->options[0].id = FOLDAPP_OPT_NEW;
  strlcpy(in->options[0].label, _("New game"),
          sizeof(in->options[0].label));
  strlcpy(in->options[0].letter, "n", sizeof(in->options[0].letter));
  in->options[1].id = FOLDAPP_OPT_UNDO;
  strlcpy(in->options[1].label, _("Undo"), sizeof(in->options[1].label));
  strlcpy(in->options[1].letter, "u", sizeof(in->options[1].letter));
  in->options[2].id = FOLDAPP_OPT_SIZE;
  strlcpy(in->options[2].label, _("Board size"),
          sizeof(in->options[2].label));
  strlcpy(in->options[2].letter, "b", sizeof(in->options[2].letter));

  in->which_content = PNUT_UI_SHOW_REQUEST_GRID_TAG;
  foldapp_grid(d, &in->content.grid);
}

void foldapp_build_ask(FAR struct foldapp_s *d, uint8_t ask)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_confirm_t *c = &in->content.confirm;
  FAR pnut_ui_choice_t *ch = &in->content.choice;
  unsigned long score = d->game.now.score;
  unsigned int side;

  memset(in, 0, sizeof(*in));
  in->screen = FOLDAPP_SHEET;
  in->sheet  = true;
  if (ask == FOLDAPP_ASK_SIZE)
    {
      strlcpy(in->title, _("Board size"), sizeof(in->title));
      in->which_content = PNUT_UI_SHOW_REQUEST_CHOICE_TAG;
      ch->items_count = FOLD_SIZES;
      for (side = FOLD_SIDE_MIN; side <= FOLD_SIDE_MAX; side++)
        {
          ch->items[side - FOLD_SIDE_MIN].id = side;
          snprintf(ch->items[side - FOLD_SIDE_MIN].title,
                   sizeof(ch->items[0].title), "%u \xc3\x97 %u", side,
                   side);
          snprintf(ch->items[side - FOLD_SIDE_MIN].detail,
                   sizeof(ch->items[0].detail), _("Best %lu"),
                   (unsigned long)d->game.best[side - FOLD_SIDE_MIN]);
        }

      ch->chosen = d->game.side;
      return;
    }

  in->which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  strlcpy(c->confirm, _("New game"), sizeof(c->confirm));
  switch (ask)
    {
      case FOLDAPP_ASK_OVER:
        strlcpy(c->question, _("No moves left"), sizeof(c->question));
        snprintf(c->detail, sizeof(c->detail),
                 NG_("%lu point \xc2\xb7 best %lu",
                     "%lu points \xc2\xb7 best %lu", score),
                 score, (unsigned long)fold_best(&d->game));
        break;

      case FOLDAPP_ASK_RESIZE:
        snprintf(c->question, sizeof(c->question),
                 _("A new game on %u \xc3\x97 %u?"), (unsigned int)d->size,
                 (unsigned int)d->size);
        snprintf(c->detail, sizeof(c->detail),
                 NG_("This game ends at %lu point.",
                     "This game ends at %lu points.", score), score);
        break;

      default:
        strlcpy(c->question, _("Start a new game?"), sizeof(c->question));
        snprintf(c->detail, sizeof(c->detail),
                 NG_("This game ends at %lu point.",
                     "This game ends at %lu points.", score), score);
        break;
    }
}

void foldapp_init(FAR struct foldapp_s *d)
{
  memset(d, 0, sizeof(*d));
  d->module.name  = "fold-app";
  d->module.start = foldapp_start;
  d->module.stop  = foldapp_stop;
  d->path         = FOLDAPP_PATH;
  d->random       = foldapp_random;
  d->keep_delay   = FOLDAPP_KEEP_DELAY;
}
