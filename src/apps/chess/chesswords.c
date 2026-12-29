/****************************************************************************
 * pnut-os/src/apps/chess/chesswords.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Chess's screens, built from the app's state (chessapp.h): the games, New
 * game, the board with what its line says, the moves, the sheets.  Nothing
 * here sends anything or changes the game.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "chessapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define ARROW   " \xe2\x86\x92 "

/* The words of a line's or a row's part, whatever its field holds */

#define WORDS   64

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The pieces by type, as the picture set's letters (Black's in small ones)
 * and as the line under the board names them
 */

static const char g_letters[] = ".PNBRQK";

static FAR const char *const g_pieces[] =
{
  "", N_("pawn"), N_("knight"), N_("bishop"), N_("rook"), N_("queen"),
  N_("king")
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void words_option(FAR pnut_ui_show_request_t *in, uint32_t id,
                         FAR const char *label, FAR const char *letter)
{
  FAR pnut_ui_option_t *o = &in->options[in->options_count++];

  o->id = id;
  strlcpy(o->label, label, sizeof(o->label));
  strlcpy(o->letter, letter, sizeof(o->letter));
}

/* A square's name, a1 to h8, for a few at once */

static FAR const char *words_square(int square, FAR char *buf)
{
  buf[0] = 'a' + (square & 7);
  buf[1] = '1' + (square >> 3);
  buf[2] = '\0';
  return buf;
}

/* A piece on its square: "knight f3" */

static void words_piece(FAR struct chessapp_s *d, int square, FAR char *buf,
                        size_t size)
{
  char name[3];

  snprintf(buf, size, "%s %s",
           _(g_pieces[CHESS_TYPE(chess_at(&d->game.pos, square))]),
           words_square(square, name));
}

/* How a game ended, as the line's right says it: 112 px of it at most */

static FAR const char *words_end(FAR const struct chessapp_s *d)
{
  FAR const struct chess_game_s *g = &d->game;
  bool won = g->result == (g->meta.colour == CHESS_WHITE ?
                           CHESS_WHITE_WINS : CHESS_BLACK_WINS);

  switch (g->end)
    {
      case CHESS_END_MATE:
        return won ? _("Checkmate \xc2\xb7 you won") :
                     _("Checkmate \xc2\xb7 you lost");

      case CHESS_END_STALEMATE:
        return _("Stalemate \xc2\xb7 draw");

      case CHESS_END_FIVEFOLD:
        return _("Draw \xc2\xb7 fivefold repetition");

      case CHESS_END_SEVENTYFIVE:
        return _("Draw \xc2\xb7 75 moves");

      case CHESS_END_DEAD:
        return _("Draw \xc2\xb7 neither can mate");

      case CHESS_END_RESIGNED:
        return won ? _("You won") : _("You resigned");

      case CHESS_END_AGREED:
        return _("Draw agreed");

      case CHESS_END_REPETITION:
        return _("Draw \xc2\xb7 repetition");

      case CHESS_END_FIFTY:
        return _("Draw \xc2\xb7 50 moves");

      default:
        return g->result == CHESS_DRAWN ? _("Draw") :
               won ? _("You won") : _("You lost");
    }
}

/* The engine at work, or what it waits for */

static FAR const char *words_thinking(FAR const struct chessapp_s *d)
{
  return d->starved ? _("waiting for memory") :
                      _("thinking\xe2\x80\xa6");
}

/* What the owner is told at the line's right while it is his turn */

static FAR const char *words_turn(FAR struct chessapp_s *d)
{
  return chessapp_hinting(d) ? words_thinking(d) :
         chess_in_check(&d->game.pos) ? _("Check") :
         d->game.meta.offer != 0 ? _("draw offered") : _("your move");
}

/* What is typed, read against the board; EMPTY for nothing, or while it is
 * not the owner's turn
 */

static void words_typed(FAR struct chessapp_s *d,
                        FAR struct chess_input_s *in)
{
  chess_input(&d->game.pos, chessapp_turn(d) ? d->typed : "", in);
}

/* Several moves are written so: "Nbd2 or Nfd2? Type b or f", or for more of
 * them "Which one? Type b, d or f"
 */

static void words_which(FAR struct chessapp_s *d,
                        FAR const struct chess_input_s *in, FAR char *buf,
                        size_t size)
{
  char san[2][CHESS_SAN_MAX];
  char decide[3 * CHESS_DECIDE_MAX + 8];
  size_t n = strlen(in->decide);
  size_t len = 0;
  size_t i;

  decide[0] = '\0';
  for (i = 0; i < n && len < sizeof(decide); i++)
    {
      len += snprintf(decide + len, sizeof(decide) - len, "%s%c",
                      i == 0 ? "" : i + 1 < n ? ", " : _(" or "),
                      in->decide[i]);
    }

  if (in->nambig == 2 && n > 0)
    {
      chess_san(&d->game.pos, in->ambig[0], san[0]);
      chess_san(&d->game.pos, in->ambig[1], san[1]);
      snprintf(buf, size, _("%s or %s? Type %s"), san[0], san[1], decide);
    }
  else if (n > 0)
    {
      snprintf(buf, size, _("Which one? Type %s"), decide);
    }
  else
    {
      strlcpy(buf, _("Which one?"), size);
    }
}

/* The cursor's words, or those of a piece picked up without it: "Cursor ·
 * knight f3 → g5?"; or the hint's, whatever is under the cursor.  Whether
 * Enter does something: it plays the hint while the cursor is hidden.
 */

static bool words_cursor(FAR struct chessapp_s *d, FAR char *buf,
                         size_t size)
{
  FAR struct chess_pos_s *pos = &d->game.pos;
  int on = d->cursor < 0 ? CHESSAPP_NOWHERE : chessapp_flip(d, d->cursor);
  uint64_t quiet;
  uint64_t captures;
  uint16_t move = CHESS_NOMOVE;
  char one[WORDS];
  char what[WORDS + 16];
  char name[3];
  int piece;

  if (d->hint != CHESS_NOMOVE)
    {
      words_piece(d, d->picked, one, sizeof(one));
      snprintf(what, sizeof(what), "%s" ARROW "%s", one,
               words_square(CHESS_TO(d->hint), name));
      snprintf(buf, size, _("Hint \xc2\xb7 %s"), what);
      return on < 0 || on == CHESS_TO(d->hint);
    }

  if (d->picked >= 0)
    {
      words_piece(d, d->picked, one, sizeof(one));
      if (on >= 0)
        {
          move = chess_find(pos, d->picked, on, 0);
        }

      if (move == CHESS_NOMOVE)
        {
          snprintf(what, sizeof(what), "%s" ARROW "\xe2\x80\xa6", one);
        }
      else
        {
          snprintf(what, sizeof(what), _("%s \xe2\x86\x92 %s?"), one,
                   words_square(on, name));
        }

      if (d->cursor >= 0)
        {
          snprintf(buf, size, _("Cursor \xc2\xb7 %s"), what);
        }
      else
        {
          strlcpy(buf, what, size);
        }

      return move != CHESS_NOMOVE;
    }

  piece = chess_at(pos, on);
  if (piece != 0)
    {
      words_piece(d, on, what, sizeof(what));
    }
  else
    {
      words_square(on, what);
    }

  snprintf(buf, size, _("Cursor \xc2\xb7 %s"), what);
  if (piece == 0 || CHESS_SIDE(piece) != d->game.meta.colour)
    {
      return false;
    }

  chess_targets(pos, on, &quiet, &captures);
  return (quiet | captures) != 0;
}

/* The line under the board.  The phone's turn: inverted. */

static void words_line(FAR struct chessapp_s *d,
                       FAR const struct chess_input_s *typed,
                       FAR pnut_ui_board_line_t *l)
{
  FAR const char *right;
  char left[2 * WORDS];
  char name[3];
  bool enter = false;

  if (d->unsaved != 0)
    {
      strlcpy(left, d->unsaved == -ENOSPC ? _("Not saved: no room") :
                                            _("Not saved"), sizeof(left));
    }
  else if (d->declined)
    {
      snprintf(left, sizeof(left), _("%s \xc2\xb7 draw declined"), d->last);
    }
  else
    {
      strlcpy(left, d->last, sizeof(left));
    }

  right = d->game.result != CHESS_ONGOING ? words_end(d) :
          chessapp_turn(d) ? words_turn(d) : words_thinking(d);
  l->inverted = d->game.result == CHESS_ONGOING && !chessapp_turn(d);

  if (d->said != CHESSAPP_SAID_NONE)
    {
      strlcpy(left, d->said == CHESSAPP_SAID_NO_MOVE ? _("No such move") :
                    d->said == CHESSAPP_SAID_STUCK ? _("It can\xe2\x80\x99t "
                                                       "move") :
                    d->said == CHESSAPP_SAID_NO_UNDO ?
                    _("Nothing to take back") : _("No moves yet"),
              sizeof(left));
    }
  else if (chessapp_turn(d) && d->typed[0] != '\0')
    {
      switch (typed->state)
        {
          case CHESS_INPUT_NONE:
            strlcpy(left, _("No such move"), sizeof(left));
            break;

          case CHESS_INPUT_MOVE:
          case CHESS_INPUT_PROMOTE:
            words_piece(d, CHESS_FROM(typed->move), left, sizeof(left));
            strlcat(left, ARROW, sizeof(left));
            strlcat(left, words_square(CHESS_TO(typed->move), name),
                    sizeof(left));
            enter = true;
            break;

          case CHESS_INPUT_AMBIGUOUS:
            words_which(d, typed, left, sizeof(left));
            right = "";           /* Room for them */
            break;

          default:
            left[0] = '\0';       /* Typed so far, a move begins so */
            break;
        }
    }
  else if (chessapp_turn(d) && (d->picked >= 0 || d->cursor >= 0))
    {
      enter = words_cursor(d, left, sizeof(left));
    }

  strlcpy(l->left, left, sizeof(l->left));
  strlcpy(l->right, enter ? _("Enter") : right, sizeof(l->right));
}

static void words_mark(FAR struct chessapp_s *d, FAR pnut_ui_board_t *b,
                       int square, int mark)
{
  b->marks.bytes[chessapp_flip(d, square)] |= mark;
}

/* Where the piece picked up can go, or the move hinted */

static void words_targets(FAR struct chessapp_s *d, FAR pnut_ui_board_t *b)
{
  uint64_t quiet;
  uint64_t captures;
  int i;

  words_mark(d, b, d->picked, PNUT_UI_BOARD_MARK_PICKED_UP);
  if (d->hint != CHESS_NOMOVE)
    {
      quiet    = chess_captures(d->hint) ? 0 :
                 (uint64_t)1 << CHESS_TO(d->hint);
      captures = quiet != 0 ? 0 : (uint64_t)1 << CHESS_TO(d->hint);
    }
  else
    {
      chess_targets(&d->game.pos, d->picked, &quiet, &captures);
    }

  for (i = 0; i < 64; i++)
    {
      if ((quiet >> i & 1) != 0)
        {
          words_mark(d, b, i, PNUT_UI_BOARD_MARK_BOX);
        }

      if ((captures >> i & 1) != 0)
        {
          words_mark(d, b, i, PNUT_UI_BOARD_MARK_TRIANGLES);
        }
    }
}

/* What is typed, on the squares: the pieces it could mean dashed, where
 * they would go marked as for one picked up
 */

static void words_dashes(FAR struct chessapp_s *d,
                         FAR const struct chess_input_s *typed,
                         FAR pnut_ui_board_t *b)
{
  bool several = typed->state == CHESS_INPUT_AMBIGUOUS;
  uint16_t move;
  int i;

  if (!several && typed->state != CHESS_INPUT_MOVE &&
      typed->state != CHESS_INPUT_PROMOTE)
    {
      return;
    }

  for (i = 0; i < (several ? typed->nambig : 1); i++)
    {
      move = several ? typed->ambig[i] : typed->move;
      words_mark(d, b, CHESS_FROM(move), PNUT_UI_BOARD_MARK_DASHED);
      words_mark(d, b, CHESS_TO(move), chess_captures(move) ?
                 PNUT_UI_BOARD_MARK_TRIANGLES : PNUT_UI_BOARD_MARK_BOX);
    }
}

/* A move's words: "6. Nf3", or "6… O-O" for Black's, from the position it
 * is made in
 */

static void words_move(FAR struct chess_pos_s *pos, uint16_t move,
                       FAR char *buf, size_t size)
{
  char san[CHESS_SAN_MAX];

  chess_san(pos, move, san);
  snprintf(buf, size, pos->side == CHESS_WHITE ? "%u. %s" :
           "%u\xe2\x80\xa6 %s", (unsigned int)pos->fullmove, san);
}

/* A level's row in a Choice, or its value: "3 of 8 · up to 5 s" */

static void words_level(int level, FAR char *buf, size_t size)
{
  snprintf(buf, size, _("%d of %d \xc2\xb7 up to %lu s"), level,
           CHESS_LEVEL_MAX,
           (unsigned long)(chess_level(level)->ms / 1000));
}

static FAR const char *words_colour(int colour)
{
  return colour == CHESSAPP_WHITE ? _("White") :
         colour == CHESSAPP_BLACK ? _("Black") : _("Random colour");
}

/* The game of a number among those listed, or NULL */

static FAR const struct chessstore_game_s *
words_game(FAR struct chessapp_s *d, uint16_t number)
{
  int i;

  for (i = 0; i < d->ngames; i++)
    {
      if (d->games[i].number == number)
        {
          return &d->games[i];
        }
    }

  return NULL;
}

/* A game's title and what stands in it, as its row has them */

static void words_describe(FAR const struct chessstore_game_s *e,
                           FAR char *title, size_t tsize, FAR char *detail,
                           size_t dsize)
{
  bool white = e->colour == CHESS_WHITE;
  unsigned int n = e->moves;

  if (e->unread == CHESSSTORE_NEWER)
    {
      strlcpy(title, _("Game of a newer Chess"), tsize);
      strlcpy(detail, _("It can\xe2\x80\x99t be opened here"), dsize);
      return;
    }

  if (e->unread != CHESSSTORE_READ)
    {
      strlcpy(title, _("Damaged game"), tsize);
      strlcpy(detail, _("It can\xe2\x80\x99t be read"), dsize);
      return;
    }

  snprintf(title, tsize, _("Phone, level %d"), e->level);
  if (e->result == CHESS_DRAWN)
    {
      snprintf(detail, dsize, NG_("Draw \xc2\xb7 %u move",
                                  "Draw \xc2\xb7 %u moves", n), n);
    }
  else if (e->result != CHESS_ONGOING)
    {
      snprintf(detail, dsize, (e->result == CHESS_WHITE_WINS) == white ?
               NG_("You won \xc2\xb7 %u move", "You won \xc2\xb7 %u moves",
                   n) :
               NG_("You lost \xc2\xb7 %u move",
                   "You lost \xc2\xb7 %u moves", n), n);
    }
  else if (e->side == e->colour)
    {
      snprintf(detail, dsize, white ?
               _("You\xe2\x80\x99re white \xc2\xb7 your move \xc2\xb7 %u") :
               _("You\xe2\x80\x99re black \xc2\xb7 your move \xc2\xb7 %u"),
               n);
    }
  else
    {
      snprintf(detail, dsize, white ?
               _("You\xe2\x80\x99re white \xc2\xb7 its move \xc2\xb7 %u") :
               _("You\xe2\x80\x99re black \xc2\xb7 its move \xc2\xb7 %u"),
               n);
    }
}

/* A Choice's item, marked if it is the one chosen */

static void words_item(FAR pnut_ui_choice_t *c, uint32_t id,
                       FAR const char *title, FAR const char *detail)
{
  FAR pnut_ui_choice_item_t *item = &c->items[c->items_count++];

  item->id = id;
  strlcpy(item->title, title, sizeof(item->title));
  strlcpy(item->detail, detail, sizeof(item->detail));
}

static void words_levels(FAR pnut_ui_choice_t *c, int chosen)
{
  char title[sizeof(c->items[0].title)];
  char detail[sizeof(c->items[0].detail)];
  int level;

  for (level = CHESS_LEVEL_MIN; level <= CHESS_LEVEL_MAX; level++)
    {
      snprintf(title, sizeof(title), _("Level %d"), level);
      snprintf(detail, sizeof(detail), _("up to %lu s a move"),
               (unsigned long)(chess_level(level)->ms / 1000));
      words_item(c, level, title, detail);
    }

  c->chosen = chosen;
}

/* What went wrong, with no more to answer than OK */

static void words_failed(FAR struct chessapp_s *d,
                         FAR pnut_ui_confirm_t *c)
{
  FAR const char *question;
  FAR const char *detail = _("Try again in a moment.");

  switch (d->ask)
    {
      case CHESSAPP_ASK_FULL:
        question = _("No room for another game");
        snprintf(c->detail, sizeof(c->detail),
                 _("Chess keeps %d games. Delete one first."),
                 CHESSSTORE_MAX);
        detail = NULL;
        break;

      case CHESSAPP_ASK_NOT_OPENED:
        question = _("Couldn\xe2\x80\x99t open the game");
        break;

      case CHESSAPP_ASK_NEWER:
        question = _("Couldn\xe2\x80\x99t open the game");
        detail = _("A newer version of Chess made it.");
        break;

      case CHESSAPP_ASK_NOT_DELETED:
        question = _("Couldn\xe2\x80\x99t delete the game");
        break;

      default:
        question = _("Couldn\xe2\x80\x99t save the game");
        detail = d->unsaved == -ENOSPC ?
                 _("The phone\xe2\x80\x99s storage is full. Its last moves "
                   "may be lost.") : _("Its last moves may be lost.");
        break;
    }

  strlcpy(c->question, question, sizeof(c->question));
  if (detail != NULL)
    {
      strlcpy(c->detail, detail, sizeof(c->detail));
    }

  strlcpy(c->confirm, _("OK"), sizeof(c->confirm));
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void chessapp_row(FAR struct chessapp_s *d, FAR pnut_ui_row_t *row, int i)
{
  FAR const struct chessstore_game_s *e = &d->games[i];

  memset(row, 0, sizeof(*row));
  if (i == d->ngames)
    {
      row->id = CHESSAPP_ROW_NEW;
      strlcpy(row->lead, "plus", sizeof(row->lead));
      strlcpy(row->title, _("New game"), sizeof(row->title));
      strlcpy(row->detail, _("Against the phone"), sizeof(row->detail));
      return;
    }

  row->id = e->number;
  strlcpy(row->lead, e->unread ? "alert" : "chess", sizeof(row->lead));
  words_describe(e, row->title, sizeof(row->title), row->detail,
                 sizeof(row->detail));
  if (!e->unread)
    {
      row->which_value = PNUT_UI_ROW_AT_TAG;
      row->value.at    = e->last;
    }
}

void chessapp_new_row(FAR struct chessapp_s *d, FAR pnut_ui_row_t *row,
                      uint32_t id)
{
  memset(row, 0, sizeof(*row));
  row->id      = id;
  row->acts    = true;            /* Start, whichever is focused */
  row->trailer = PNUT_UI_ROW_TRAILER_CHEVRON;
  if (id == CHESSAPP_ROW_LEVEL)
    {
      strlcpy(row->title, _("Level"), sizeof(row->title));
      words_level(d->level, row->detail, sizeof(row->detail));
    }
  else
    {
      strlcpy(row->title, _("You play"), sizeof(row->title));
      strlcpy(row->detail, words_colour(d->colour), sizeof(row->detail));
    }
}

void chessapp_build_games(FAR struct chessapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_list_t *list = &in->content.list;
  int i;

  memset(in, 0, sizeof(*in));
  in->screen = CHESSAPP_GAMES;
  strlcpy(in->title, _("Chess"), sizeof(in->title));
  if (!d->listed)
    {
      in->which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
      in->middle_off = true;
      strlcpy(in->content.empty.icon, "chess",
              sizeof(in->content.empty.icon));
      strlcpy(in->content.empty.heading,
              _("Couldn\xe2\x80\x99t read the games"),
              sizeof(in->content.empty.heading));
      strlcpy(in->content.empty.text,
              _("They are read again when you come back."),
              sizeof(in->content.empty.text));
      return;
    }

  words_option(in, CHESSAPP_OPT_NEW, _("New game"), "n");
  if (d->ngames > 0)
    {
      words_option(in, CHESSAPP_OPT_DELETE, _("Delete"), "x");
    }

  in->which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  list->count = d->ngames + 1;
  for (i = 0; i <= d->ngames && i < CHESSAPP_ROWS; i++)
    {
      chessapp_row(d, &list->rows[i], i);
      if (list->rows[i].id == d->focus)
        {
          in->focus = d->focus;
        }
    }

  list->rows_count = i;
}

void chessapp_build_new(FAR struct chessapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_list_t *list = &in->content.list;

  memset(in, 0, sizeof(*in));
  in->screen = CHESSAPP_NEW;
  strlcpy(in->title, _("New game"), sizeof(in->title));
  strlcpy(in->middle, _("Start"), sizeof(in->middle));
  in->which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  list->count = 2;
  list->rows_count = 2;
  chessapp_new_row(d, &list->rows[0], CHESSAPP_ROW_LEVEL);
  chessapp_new_row(d, &list->rows[1], CHESSAPP_ROW_COLOUR);
}

void chessapp_board(FAR struct chessapp_s *d, FAR pnut_ui_board_t *b)
{
  FAR const struct chess_game_s *g = &d->game;
  bool turned = chessapp_flip(d, 0) != 56;
  struct chess_input_s typed;
  uint16_t move;
  int piece;
  int i;

  memset(b, 0, sizeof(*b));
  b->rows    = 8;
  b->columns = 8;
  b->shade   = PNUT_UI_BOARD_SHADE_SHADED;
  strlcpy(b->pictures, "chess", sizeof(b->pictures));
  strlcpy(b->row_labels, turned ? "12345678" : "87654321",
          sizeof(b->row_labels));
  strlcpy(b->column_labels, turned ? "hgfedcba" : "abcdefgh",
          sizeof(b->column_labels));
  for (i = 0; i < 64; i++)
    {
      piece = chess_at(&g->pos, chessapp_flip(d, i));
      b->squares[i] = g_letters[CHESS_TYPE(piece)];
      if (piece != 0 && CHESS_SIDE(piece) == CHESS_BLACK)
        {
          b->squares[i] += 'a' - 'A';
        }
    }

  b->marks.size = 64;
  if (g->plies > 0)
    {
      move = g->moves[g->plies - 1];
      words_mark(d, b, CHESS_FROM(move), PNUT_UI_BOARD_MARK_BRACKETS);
      words_mark(d, b, CHESS_TO(move), PNUT_UI_BOARD_MARK_BRACKETS);
    }

  if (d->picked >= 0)
    {
      words_targets(d, b);
      strlcpy(b->right, _("Cancel"), sizeof(b->right));
    }

  words_typed(d, &typed);
  words_dashes(d, &typed, b);

  /* The line takes the keys while the game goes on, the phone's turn too:
   * the owner may type ahead
   */

  if (g->result == CHESS_ONGOING)
    {
      strlcpy(b->accept, CHESS_INPUT_CHARS, sizeof(b->accept));
    }

  b->has_line = true;
  words_line(d, &typed, &b->line);
}

FAR const char *chessapp_middle(FAR struct chessapp_s *d)
{
  return d->game.result != CHESS_ONGOING ? _("New") :
         d->typed[0] != '\0' ||
         (chessapp_turn(d) && (d->hint != CHESS_NOMOVE || d->cursor >= 0)) ?
         _("Move") : _("Moves");
}

/* Typed ahead on the phone's turn, a move cannot be played yet */

bool chessapp_middle_off(FAR struct chessapp_s *d)
{
  return d->game.result == CHESS_ONGOING && !chessapp_turn(d) &&
         d->typed[0] != '\0';
}

void chessapp_tag(FAR struct chessapp_s *d, FAR char *tag, size_t size)
{
  snprintf(tag, size, d->game.meta.colour == CHESS_WHITE ?
           _("%u \xc2\xb7 white") : _("%u \xc2\xb7 black"),
           (unsigned int)d->game.pos.fullmove);
}

/* Bit 0 the game is over, 1 a draw may be claimed, 2 a move may be taken
 * back though it is over
 */

uint8_t chessapp_options(FAR struct chessapp_s *d)
{
  FAR struct chess_game_s *g = &d->game;

  return (g->result != CHESS_ONGOING) |
         (chess_game_claim_allowed(g) != CHESS_CLAIM_NONE) << 1 |
         (g->result != CHESS_ONGOING && g->end < CHESS_END_RESIGNED) << 2;
}

void chessapp_build_board(FAR struct chessapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  uint8_t options = chessapp_options(d);
  bool over = (options & 1) != 0;

  memset(in, 0, sizeof(*in));
  in->screen = CHESSAPP_BOARD;
  strlcpy(in->title, _("You vs phone"), sizeof(in->title));
  strlcpy(in->middle, chessapp_middle(d), sizeof(in->middle));
  in->middle_off = chessapp_middle_off(d);
  in->has_tag = true;
  chessapp_tag(d, in->tag.text, sizeof(in->tag.text));

  if (!over || (options & 4) != 0)
    {
      words_option(in, CHESSAPP_OPT_UNDO, _("Undo"), "u");
    }

  if (!over)
    {
      words_option(in, CHESSAPP_OPT_HINT, _("Hint"), "h");
    }

  words_option(in, CHESSAPP_OPT_MOVES, _("Moves"), "m");
  words_option(in, CHESSAPP_OPT_FLIP, _("Flip the board"), "f");
  if (over)
    {
      words_option(in, CHESSAPP_OPT_NEW, _("New game"), "n");
    }
  else
    {
      if ((options & 2) != 0)
        {
          words_option(in, CHESSAPP_OPT_DRAW, _("Claim a draw"), "c");
        }
      else
        {
          words_option(in, CHESSAPP_OPT_DRAW, _("Offer a draw"), "o");
        }

      words_option(in, CHESSAPP_OPT_RESIGN, _("Resign"), "r");
      words_option(in, CHESSAPP_OPT_LEVEL, _("Level"), "l");
    }

  in->which_content = PNUT_UI_SHOW_REQUEST_BOARD_TAG;
  chessapp_board(d, &in->content.board);
}

void chessapp_last(FAR struct chessapp_s *d)
{
  FAR const struct chess_game_s *g = &d->game;
  struct chess_pos_s pos = g->start;
  struct chess_undo_s undo;
  int i;

  d->last[0] = '\0';
  if (g->plies > 0)
    {
      for (i = 0; i < g->plies - 1; i++)
        {
          chess_make(&pos, g->moves[i], &undo);
        }

      words_move(&pos, g->moves[i], d->last, sizeof(d->last));
    }
}

int chessapp_pairs(FAR const struct chessapp_s *d)
{
  return (d->game.plies + (d->game.start.side == CHESS_BLACK) + 1) / 2;
}

/* A page of the moves, a row a pair, the newest at the foot and focused */

void chessapp_build_moves(FAR struct chessapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_list_t *list = &in->content.list;
  FAR const struct chess_game_s *g = &d->game;
  struct chess_pos_s pos = g->start;
  struct chess_undo_s undo;
  FAR pnut_ui_row_t *row;
  char san[CHESS_SAN_MAX];
  int pairs = chessapp_pairs(d);
  int black = g->start.side == CHESS_BLACK;
  int pair;
  int i;

  memset(in, 0, sizeof(*in));
  in->screen = CHESSAPP_MOVES;
  strlcpy(in->title, _("Moves"), sizeof(in->title));
  in->middle_off = true;          /* A move opens nothing */
  in->has_tag = true;
  chessapp_tag(d, in->tag.text, sizeof(in->tag.text));
  if (d->first > 0)
    {
      words_option(in, CHESSAPP_OPT_EARLIER, _("Earlier moves"), "p");
    }

  if (d->first + CHESSAPP_ROWS < pairs)
    {
      words_option(in, CHESSAPP_OPT_LATER, _("Later moves"), "n");
    }

  in->which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  for (i = 0; i < g->plies; i++)
    {
      pair = (i + black) / 2 - d->first;
      if (pair >= CHESSAPP_ROWS)
        {
          break;
        }

      if (pair >= 0)
        {
          row = &list->rows[pair];
          if (row->id == 0)
            {
              row->id = pair + 1;
              list->rows_count = pair + 1;
              words_move(&pos, g->moves[i], row->title, sizeof(row->title));
            }
          else
            {
              chess_san(&pos, g->moves[i], san);
              strlcat(row->title, " ", sizeof(row->title));
              strlcat(row->title, san, sizeof(row->title));
            }
        }

      chess_make(&pos, g->moves[i], &undo);
    }

  list->count = list->rows_count;
  in->focus = list->rows_count;
}

void chessapp_build_ask(FAR struct chessapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_confirm_t *c = &in->content.confirm;
  FAR pnut_ui_choice_t *ch = &in->content.choice;
  FAR const struct chessstore_game_s *e;
  char title[sizeof(((FAR pnut_ui_row_t *)0)->title)];
  char detail[sizeof(((FAR pnut_ui_row_t *)0)->detail)];
  int type;

  memset(in, 0, sizeof(*in));
  in->screen = CHESSAPP_SHEET + d->ask;
  in->sheet  = true;
  switch (d->ask)
    {
      case CHESSAPP_ASK_LEVEL:
      case CHESSAPP_ASK_RELEVEL:
        in->which_content = PNUT_UI_SHOW_REQUEST_CHOICE_TAG;
        strlcpy(in->title, _("Level"), sizeof(in->title));
        words_levels(ch, d->ask == CHESSAPP_ASK_LEVEL ? d->level :
                                                    d->game.meta.level);
        return;

      case CHESSAPP_ASK_COLOUR:
        in->which_content = PNUT_UI_SHOW_REQUEST_CHOICE_TAG;
        strlcpy(in->title, _("You play"), sizeof(in->title));
        for (type = CHESSAPP_RANDOM; type <= CHESSAPP_BLACK; type++)
          {
            words_item(ch, type, words_colour(type), "");
          }

        ch->chosen = d->colour;
        return;

      case CHESSAPP_ASK_PROMOTE:
        in->which_content = PNUT_UI_SHOW_REQUEST_CHOICE_TAG;
        strlcpy(in->title, _("The pawn becomes"), sizeof(in->title));
        words_item(ch, CHESS_QUEEN, _("Queen"), "");
        words_item(ch, CHESS_ROOK, _("Rook"), "");
        words_item(ch, CHESS_BISHOP, _("Bishop"), "");
        words_item(ch, CHESS_KNIGHT, _("Knight"), "");
        ch->chosen = CHESS_QUEEN;
        return;

      default:
        break;
    }

  in->which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
  switch (d->ask)
    {
      case CHESSAPP_ASK_RESIGN:
        strlcpy(c->question, _("Resign this game?"), sizeof(c->question));
        strlcpy(c->detail, _("The phone wins it."), sizeof(c->detail));
        strlcpy(c->confirm, _("Resign"), sizeof(c->confirm));
        break;

      case CHESSAPP_ASK_DELETE:
        e = words_game(d, d->subject);
        strlcpy(c->question, _("Delete this game?"), sizeof(c->question));
        strlcpy(c->confirm, _("Delete"), sizeof(c->confirm));
        if (e != NULL && !e->unread)
          {
            words_describe(e, title, sizeof(title), detail, sizeof(detail));
            snprintf(c->detail, sizeof(c->detail),
                     _("%s. %s. This can\xe2\x80\x99t be undone."), title,
                     detail);
          }
        else
          {
            strlcpy(c->detail, _("This can\xe2\x80\x99t be undone."),
                    sizeof(c->detail));
          }

        break;

      case CHESSAPP_ASK_DAMAGED:
        strlcpy(c->question, _("This game can\xe2\x80\x99t be read"),
                sizeof(c->question));
        strlcpy(c->detail, _("Its file is damaged. Delete it?"),
                sizeof(c->detail));
        strlcpy(c->confirm, _("Delete"), sizeof(c->confirm));
        break;

      default:
        words_failed(d, c);
        break;
    }
}
