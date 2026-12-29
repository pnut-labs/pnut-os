/****************************************************************************
 * pnut-os/tests/unit/test_chessstore.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Chess's games on flash (chessstore.c), in a folder of the computer's:
 * listed in their order, with what each row needs; written, read and
 * deleted; and what a crash or a power cut may leave: a new file whole
 * beside the old one, or alone, or half written, and files that hold no
 * game at all.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cmocka.h>

#include "chessstore.h"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[64];
static char g_games[80];
static struct chess_game_s g_game;
static uint8_t g_buf[CHESSSTORE_BUF];
static struct chessstore_game_s g_list[CHESSSTORE_MAX];
static uint8_t g_taken[CHESSSTORE_TAKEN];

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A game of so many plies of a knight's walk, both sides', as bytes */

static size_t game(int level, int colour, int plies, uint32_t last,
                   FAR uint8_t *buf)
{
  static FAR const char *const moves[] =
  {
    "Nf3", "Nf6", "Ng1", "Ng8", "Nc3", "Nc6", "e4", "e5"
  };

  int i;
  int n;

  chess_game_new(&g_game);
  g_game.meta.level  = level;
  g_game.meta.colour = colour;
  g_game.meta.last   = last;
  for (i = 0; i < plies; i++)
    {
      assert_int_equal(chess_game_play(&g_game, chess_parse(&g_game.pos,
                                                            moves[i])), 0);
    }

  n = chess_game_save(&g_game, buf, CHESSSTORE_BUF);
  assert_true(n > 0);
  return n;
}

static void put(FAR const char *name, FAR const uint8_t *buf, size_t len)
{
  char path[128];
  FILE *f;

  snprintf(path, sizeof(path), "%s/data", g_dir);
  mkdir(path, 0700);
  mkdir(g_games, 0700);
  snprintf(path, sizeof(path), "%s/%s", g_games, name);
  f = fopen(path, "wb");
  assert_non_null(f);
  assert_int_equal(fwrite(buf, 1, len, f), len);
  fclose(f);
}

static bool there(FAR const char *name)
{
  char path[128];

  snprintf(path, sizeof(path), "%s/%s", g_games, name);
  return access(path, F_OK) == 0;
}

static int list(void)
{
  return chessstore_list(g_games, g_buf, g_list, g_taken);
}

static int setup(void **state)
{
  strcpy(g_dir, "/tmp/pnut-chessstore-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  snprintf(g_games, sizeof(g_games), "%s/data/games", g_dir);
  return 0;
}

static int teardown(void **state)
{
  char cmd[192];

  snprintf(cmd, sizeof(cmd), "chmod -R u+rwx %s && rm -rf %s", g_dir, g_dir);
  assert_int_equal(system(cmd), 0);
  return 0;
}

/****************************************************************************
 * Name: test_store_kept
 *
 * Description:
 *   No folder yet: no games.  Games written make it, and are read as they
 *   were; listed the last changed first, two of one second by their
 *   numbers; each with its level, colour, whose move and its number, or how
 *   many moves it had.  The first free number is one no game has.  Deleted:
 *   gone; again: no error.
 ****************************************************************************/

static void test_store_kept(void **state)
{
  static uint8_t back[CHESSSTORE_BUF];
  uint8_t buf[CHESSSTORE_BUF];
  size_t len;

  assert_int_equal(list(), 0);
  len = game(3, CHESS_WHITE, 0, 1000, buf);
  assert_int_equal(chessstore_write(g_games, 1, buf, len), 0);
  len = game(5, CHESS_BLACK, 5, 3000, buf);
  assert_int_equal(chessstore_write(g_games, 2, buf, len), 0);
  assert_int_equal(chessstore_read(g_games, 2, back), len);
  assert_memory_equal(back, buf, len);

  len = game(8, CHESS_WHITE, 3, 1000, buf);
  assert_int_equal(chess_game_resign(&g_game, CHESS_WHITE), 0);
  len = chess_game_save(&g_game, buf, sizeof(buf));
  assert_int_equal(chessstore_write(g_games, 4, buf, len), 0);

  assert_int_equal(list(), 3);
  assert_int_equal(g_list[0].number, 2);
  assert_int_equal(g_list[0].last, 3000);
  assert_int_equal(g_list[0].level, 5);
  assert_int_equal(g_list[0].colour, CHESS_BLACK);
  assert_int_equal(g_list[0].side, CHESS_BLACK);
  assert_int_equal(g_list[0].moves, 3);
  assert_int_equal(g_list[0].result, CHESS_ONGOING);
  assert_false(g_list[0].unread);

  /* Over: two moves, the second White's alone */

  assert_int_equal(g_list[1].number, 4);
  assert_int_equal(g_list[1].result, CHESS_BLACK_WINS);
  assert_int_equal(g_list[1].moves, 2);
  assert_int_equal(g_list[2].number, 1);
  assert_int_equal(g_list[2].moves, 1);
  assert_int_equal(chessstore_free(g_list, 3, g_taken), 3);
  assert_int_equal(chessstore_free(g_list, 0, g_taken), 3);
  chessstore_gone(g_taken, 1);
  assert_int_equal(chessstore_free(g_list, 0, g_taken), 1);

  /* The open game's row is the one its file gives */

  game(5, CHESS_BLACK, 5, 3000, buf);
  chessstore_of(&g_list[3], 2, &g_game);
  assert_memory_equal(&g_list[3], &g_list[0], sizeof(g_list[0]));

  assert_int_equal(chessstore_delete(g_games, 2), 0);
  assert_int_equal(chessstore_delete(g_games, 2), 0);
  assert_int_equal(chessstore_read(g_games, 2, back), -ENOENT);
  assert_int_equal(list(), 2);
}

/****************************************************************************
 * Name: test_store_cut
 *
 * Description:
 *   A write cut short.  The new file whole: it takes the old one's place,
 *   or stands alone, as the old one was gone already.  Half of it: the old
 *   one stays, and the half goes; alone, there is no game.  A game deleted
 *   does not come back from the one beside it.
 ****************************************************************************/

static void test_store_cut(void **state)
{
  uint8_t old[CHESSSTORE_BUF];
  uint8_t fresh[CHESSSTORE_BUF];
  size_t nold = game(3, CHESS_WHITE, 2, 1000, old);
  size_t nfresh = game(3, CHESS_WHITE, 3, 2000, fresh);

  put("1.game", old, nold);
  put("1.game.new", fresh, nfresh);
  put("2.game.new", fresh, nfresh);
  put("3.game", old, nold);
  put("3.game.new", fresh, nfresh / 2);
  put("4.game.new", fresh, nfresh - 1);
  put("5.game", old, nold);
  put("5.game.new", fresh, 0);

  assert_int_equal(list(), 4);
  assert_int_equal(g_list[0].number, 2);
  assert_int_equal(g_list[0].last, 2000);
  assert_int_equal(g_list[1].number, 1);
  assert_int_equal(g_list[1].last, 2000);
  assert_int_equal(g_list[2].number, 5);
  assert_int_equal(g_list[3].number, 3);
  assert_int_equal(g_list[3].last, 1000);
  assert_true(there("1.game") && there("2.game"));
  assert_false(there("1.game.new") || there("2.game.new"));
  assert_false(there("3.game.new") || there("4.game.new"));
  assert_false(there("4.game") || there("5.game.new"));
  assert_int_equal(chessstore_read(g_games, 1, g_buf), nfresh);
  assert_memory_equal(g_buf, fresh, nfresh);
  assert_int_equal(chessstore_read(g_games, 3, g_buf), nold);

  put("3.game.new", fresh, nfresh);
  assert_int_equal(chessstore_delete(g_games, 3), 0);
  assert_int_equal(list(), 3);
}

/****************************************************************************
 * Name: test_store_damaged
 *
 * Description:
 *   Files that hold no game: every length of one cut, a byte changed, one
 *   too long: listed at the end, as damaged, and kept.  Names that are none
 *   of Chess's are left alone.  One that cannot be opened is damaged too,
 *   not deleted.
 ****************************************************************************/

static void test_store_damaged(void **state)
{
  uint8_t buf[2 * CHESSSTORE_BUF];
  char path[128];
  size_t len = game(3, CHESS_WHITE, 4, 1000, buf);
  size_t i;

  put("7.game", buf, len);
  for (i = 0; i < len; i++)
    {
      put("8.game", buf, i);
      assert_int_equal(list(), 2);
      assert_int_equal(g_list[0].number, 7);
      assert_int_equal(g_list[1].number, 8);
      assert_int_equal(g_list[1].unread, CHESSSTORE_DAMAGED);
      assert_true(there("8.game"));
    }

  buf[len - 6] ^= 4;
  put("8.game", buf, len);
  assert_int_equal(list(), 2);
  assert_true(g_list[1].unread);

  memset(buf, 'x', sizeof(buf));
  put("8.game", buf, sizeof(buf));
  assert_int_equal(list(), 2);
  assert_true(g_list[1].unread);
  assert_int_equal(chessstore_read(g_games, 8, g_buf), CHESSSTORE_BUF);

  put("06.game", buf, 4);
  put("0.game", buf, 4);
  put("10000.game", buf, 4);
  put("9.games", buf, 4);
  put("9.game.old", buf, 4);
  put("notes.txt", buf, 4);
  put(".game", buf, 4);
  assert_int_equal(list(), 2);
  assert_true(there("06.game") && there("notes.txt") && there(".game"));

  if (geteuid() != 0)
    {
      snprintf(path, sizeof(path), "%s/7.game", g_games);
      assert_int_equal(chmod(path, 0), 0);
      assert_int_equal(list(), 2);
      assert_true(g_list[0].unread);
      assert_true(g_list[1].unread);
      assert_true(there("7.game"));
    }
}

/****************************************************************************
 * Name: test_store_newer
 *
 * Description:
 *   A game a later version of Chess saved, and one against a person, which
 *   this Chess has no opponent for: listed after the games, before a damaged
 *   one, as a newer Chess's.  One such written beside its old file, or
 *   alone, stays: whether it is whole only that Chess can tell; its number
 *   is not free.
 ****************************************************************************/

static void test_store_newer(void **state)
{
  uint8_t buf[CHESSSTORE_BUF];
  uint8_t later[CHESSSTORE_BUF];
  size_t len = game(3, CHESS_WHITE, 4, 1000, buf);
  int n;

  memcpy(later, buf, len);
  later[4]++;                     /* The version, after "pchs" */
  put("1.game", buf, len);
  put("1.game.new", later, len);
  put("2.game", later, len);
  put("3.game.new", later, len / 2);
  put("5.game", buf, len / 2);
  chess_game_new(&g_game);
  g_game.meta.opponent = CHESS_VS_LORA;
  n = chess_game_save(&g_game, buf, sizeof(buf));
  assert_true(n > 0);
  put("4.game", buf, n);

  assert_int_equal(list(), 5);
  assert_int_equal(g_list[0].number, 1);
  assert_int_equal(g_list[0].unread, CHESSSTORE_READ);
  assert_int_equal(g_list[1].number, 4);
  assert_int_equal(g_list[2].number, 3);
  assert_int_equal(g_list[3].number, 2);
  for (n = 1; n < 4; n++)
    {
      assert_int_equal(g_list[n].unread, CHESSSTORE_NEWER);
    }

  assert_int_equal(g_list[4].number, 5);
  assert_int_equal(g_list[4].unread, CHESSSTORE_DAMAGED);
  assert_true(there("1.game.new") && there("3.game.new"));
  assert_int_equal(chessstore_free(g_list, 5, g_taken), 6);
}

/****************************************************************************
 * Name: test_store_full
 *
 * Description:
 *   As many games as Chess keeps, and more files than that: those it keeps
 *   are listed, none twice.  Files whose names are none of Chess's ("0201")
 *   take no game's place.
 ****************************************************************************/

static void test_store_full(void **state)
{
  uint8_t buf[CHESSSTORE_BUF];
  bool seen[CHESSSTORE_MAX + 10];
  char name[16];
  size_t len;
  int i;

  for (i = 1; i <= CHESSSTORE_MAX + 5; i++)
    {
      len = game(3, CHESS_WHITE, i % 8, i, buf);
      snprintf(name, sizeof(name), "%d.game", i);
      put(name, buf, len);
    }

  assert_int_equal(list(), CHESSSTORE_MAX);
  memset(seen, 0, sizeof(seen));
  for (i = 0; i < CHESSSTORE_MAX; i++)
    {
      assert_false(seen[g_list[i].number]);
      seen[g_list[i].number] = true;
      assert_int_equal(g_list[i].last, g_list[i].number);
      assert_true(i == 0 || g_list[i].last < g_list[i - 1].last);
    }

  /* The oldest are those left out, whatever order the folder gives */

  assert_int_equal(g_list[CHESSSTORE_MAX - 1].number, 6);

  /* ... and no new game takes their numbers */

  assert_int_equal(chessstore_free(g_list, CHESSSTORE_MAX - 1, g_taken),
                   CHESSSTORE_MAX + 6);

  /* Halves of files that never were take no game's place */

  assert_int_equal(teardown(state), 0);
  assert_int_equal(setup(state), 0);
  for (i = 1; i <= CHESSSTORE_MAX; i++)
    {
      len = game(3, CHESS_WHITE, 0, i, buf);
      snprintf(name, sizeof(name), "%d.game", i);
      put(name, buf, len);
      snprintf(name, sizeof(name), "%d.game.new", CHESSSTORE_MAX + i);
      put(name, buf, len / 2);
    }

  assert_int_equal(list(), CHESSSTORE_MAX);

  /* As many as it keeps, and the others' among them, in whatever order the
   * folder gives them
   */

  assert_int_equal(teardown(state), 0);
  assert_int_equal(setup(state), 0);
  for (i = 1; i <= CHESSSTORE_MAX; i++)
    {
      len = game(3, CHESS_WHITE, 0, i, buf);
      snprintf(name, sizeof(name), "%d.game", i);
      put(name, buf, len);
      snprintf(name, sizeof(name), "0%d.game", CHESSSTORE_MAX + i);
      put(name, buf, len);
    }

  assert_int_equal(list(), CHESSSTORE_MAX);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_store_kept, setup, teardown),
    cmocka_unit_test_setup_teardown(test_store_cut, setup, teardown),
    cmocka_unit_test_setup_teardown(test_store_damaged, setup, teardown),
    cmocka_unit_test_setup_teardown(test_store_newer, setup, teardown),
    cmocka_unit_test_setup_teardown(test_store_full, setup, teardown),
  };

  return cmocka_run_group_tests_name("chessstore", tests, NULL, NULL);
}
