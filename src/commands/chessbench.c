/****************************************************************************
 * pnut-os/src/commands/chessbench.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* chessbench: Chess's engine measured on the phone, so that its levels
 * can be tuned (the design note's question 4).
 *
 *   chessbench [-t kb]             chessbench's positions searched to
 *                                  fixed depths: nodes, ms, nodes a
 *                                  second, each and all
 *   chessbench [-t kb] levels [n]  each level, 1 to 8 (or level n), on
 *                                  the same positions as a game would
 *                                  ask: ms, the depth reached, nodes,
 *                                  the move; the longest think and all
 *
 * The positions and depths are the engine's (chess_bench()), so the
 * nodes counted here are the same as on a computer: only the time
 * differs.  -t sets the transposition table's size in KB (the default
 * PNUT_APP_CHESS_TABLE_KB), emptied before each position.  The search
 * runs on a thread of its own with the engine's stack
 * (PNUT_APP_CHESS_ENGINE_STACKSIZE), as the app's background job will,
 * at the shell's priority.  Levels 6, 7 and 8 think up to 5, 10 and 20 s a
 * position, so `levels` takes a few minutes.  Ctrl-C stops the think
 * under way and what is left.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "chess.h"
#include "chessengine.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#ifndef CONFIG_PNUT_APP_CHESS_TABLE_KB
#  define CONFIG_PNUT_APP_CHESS_TABLE_KB  256
#endif

#ifndef CONFIG_PNUT_APP_CHESS_ENGINE_STACKSIZE
#  define CONFIG_PNUT_APP_CHESS_ENGINE_STACKSIZE 16384
#endif

#define BENCH_TABLE_MAX   4096  /* KB */

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A think: what it is asked and what it found, the thread's */

struct bench_s
{
  FAR struct chess_engine_s *engine;
  struct chess_think_s think;
  struct chess_result_s result;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static atomic_bool g_interrupted;    /* Set by Ctrl-C, read by the thread */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void bench_usage(void)
{
  fprintf(stderr, "usage: chessbench [-t kb]\n"
                  "       chessbench [-t kb] levels [1-8]\n");
}

static void bench_sigint(int signo)
{
  g_interrupted = true;
}

static uint32_t bench_now(FAR void *arg)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint32_t)ts.tv_sec * 1000 + (uint32_t)(ts.tv_nsec / 1000000);
}

static FAR void *bench_main(FAR void *arg)
{
  FAR struct bench_s *b = arg;

  chess_think(b->engine, &b->think, &b->result);
  return NULL;
}

/* A think on bench position i, at level, to depth (0: the level's), on
 * the engine's own thread: 0 or an error
 */

static int bench_think(FAR struct bench_s *b, int i, int level, int depth)
{
  pthread_attr_t attr;
  pthread_t thread;
  int fixed;
  int ret;

  memset(&b->think, 0, sizeof(b->think));
  if (chess_fen_read(&b->think.pos, chess_bench(i, &fixed)) < 0)
    {
      return -EINVAL;
    }

  b->think.level = level;
  b->think.depth = depth;
  b->think.seed = (uint32_t)(i + 1);
  b->think.only = CHESS_NOMOVE;
  b->think.clock = bench_now;
  b->think.cancel = &g_interrupted;
  chess_engine_clear(b->engine);

  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, CONFIG_PNUT_APP_CHESS_ENGINE_STACKSIZE);
  ret = -pthread_create(&thread, &attr, bench_main, b);
  pthread_attr_destroy(&attr);
  if (ret < 0)
    {
      return ret;
    }

  /* The engine and its result are the thread's until it has ended */

  return -pthread_join(thread, NULL);
}

static unsigned long bench_rate(uint32_t nodes, uint32_t ms)
{
  return ms != 0 ? (unsigned long)((uint64_t)nodes * 1000 / ms) : 0;
}

/* The positions to their fixed depths */

static int bench_depths(FAR struct bench_s *b)
{
  FAR struct chess_result_s *r = &b->result;
  char lan[CHESS_LAN_MAX];
  uint32_t nodes = 0;
  uint32_t ms = 0;
  int depth;
  int ret;
  int i;

  for (i = 0; i < CHESS_BENCH_COUNT && !g_interrupted; i++)
    {
      chess_bench(i, &depth);
      ret = bench_think(b, i, CHESS_LEVEL_MAX, depth);
      if (ret < 0)
        {
          return ret;
        }

      chess_lan(r->move, lan);
      printf("%d depth %d: %lu nodes, %lu ms, %lu nodes/s, %s%s\n",
             i + 1, r->depth, (unsigned long)r->nodes,
             (unsigned long)r->ms,
             bench_rate(r->nodes, r->ms), lan,
             r->stopped ? " (stopped)" : "");
      nodes += r->nodes;
      ms += r->ms;
    }

  printf("all: %lu nodes, %lu ms, %lu nodes/s\n", (unsigned long)nodes,
         (unsigned long)ms, bench_rate(nodes, ms));
  return 0;
}

/* Each level from first to last on the positions, as a game asks */

static int bench_levels(FAR struct bench_s *b, int first, int last)
{
  FAR const struct chess_level_s *l;
  FAR struct chess_result_s *r = &b->result;
  char lan[CHESS_LAN_MAX];
  uint32_t longest;
  uint32_t nodes;
  uint32_t ms;
  int level;
  int ret;
  int i;

  for (level = first; level <= last && !g_interrupted; level++)
    {
      l = chess_level(level);
      if (l->depth != 0)
        {
          printf("level %d: %d half-moves, mistakes within %d, "
                 "at most %lu ms\n", level, l->depth, l->margin,
                 (unsigned long)l->ms);
        }
      else
        {
          printf("level %d: by time, at most %lu ms\n", level,
                 (unsigned long)l->ms);
        }

      longest = 0;
      nodes = 0;
      ms = 0;
      for (i = 0; i < CHESS_BENCH_COUNT && !g_interrupted; i++)
        {
          ret = bench_think(b, i, level, 0);
          if (ret < 0)
            {
              return ret;
            }

          chess_lan(r->move, lan);
          printf("  %d: %lu ms, depth %d, %lu nodes, %s%s\n", i + 1,
                 (unsigned long)r->ms, r->depth, (unsigned long)r->nodes,
                 lan, r->stopped ? " (stopped)" : "");
          if (r->ms > longest)
            {
              longest = r->ms;
            }

          nodes += r->nodes;
          ms += r->ms;
        }

      printf("  longest %lu ms, all %lu ms, %lu nodes/s\n",
             (unsigned long)longest, (unsigned long)ms,
             bench_rate(nodes, ms));
    }

  return 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct sigaction act;
  FAR struct bench_s *b;
  FAR char *end;
  FAR void *table;
  long kb = CONFIG_PNUT_APP_CHESS_TABLE_KB;
  int first = CHESS_LEVEL_MIN;
  int last = CHESS_LEVEL_MAX;
  bool levels = false;
  int arg = 1;
  int ret;

  if (arg + 1 < argc && strcmp(argv[arg], "-t") == 0)
    {
      kb = strtol(argv[arg + 1], &end, 10);
      if (*end != '\0' || kb < 0 || kb > BENCH_TABLE_MAX)
        {
          fprintf(stderr, "chessbench: a table of 0 to %d KB\n",
                  BENCH_TABLE_MAX);
          return EXIT_FAILURE;
        }

      arg += 2;
    }

  if (arg < argc && strcmp(argv[arg], "levels") == 0)
    {
      levels = true;
      arg++;
      if (arg < argc)
        {
          first = (int)strtol(argv[arg], &end, 10);
          if (*end != '\0' || first < CHESS_LEVEL_MIN ||
              first > CHESS_LEVEL_MAX)
            {
              bench_usage();
              return EXIT_FAILURE;
            }

          last = first;
          arg++;
        }
    }

  if (arg != argc)
    {
      bench_usage();
      return EXIT_FAILURE;
    }

  b = calloc(1, sizeof(*b));
  if (b == NULL)
    {
      fprintf(stderr, "chessbench: no memory\n");
      return EXIT_FAILURE;
    }

  b->engine = chess_engine_new((size_t)kb * 1024);
  if (b->engine == NULL)
    {
      fprintf(stderr, "chessbench: no memory\n");
      free(b);
      return EXIT_FAILURE;
    }

  g_interrupted = false;
  memset(&act, 0, sizeof(act));
  act.sa_handler = bench_sigint;
  sigaction(SIGINT, &act, NULL);

  printf("chessbench: table %lu KB, stack %d bytes\n",
         (unsigned long)(chess_engine_table(b->engine, &table) / 1024),
         CONFIG_PNUT_APP_CHESS_ENGINE_STACKSIZE);
  ret = levels ? bench_levels(b, first, last) : bench_depths(b);
  if (g_interrupted)
    {
      printf("chessbench: stopped\n");
    }

  signal(SIGINT, SIG_DFL);
  chess_engine_free(b->engine);
  free(b);
  if (ret < 0)
    {
      fprintf(stderr, "chessbench: %s\n", strerror(-ret));
      return EXIT_FAILURE;
    }

  return EXIT_SUCCESS;
}
