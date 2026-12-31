/****************************************************************************
 * pnut-os/tests/unit/test_clock_cmd.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The developer's clock command (src/commands/clock.c), typed at the real
 * Time on a fake clock: the time and where it came from, and the time set as
 * from one of the developer's shells.  The command is compiled here, its
 * main() called from a job of the loop that Time runs on, and what it prints
 * kept, its errors apart.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/timer.h>
#include <pnut/worker.h>

#include "wallclock.h"

/* The command itself, its loop at the test's sockets, what it prints kept,
 * and its wait ten times shorter
 */

static void said_defaults(FAR struct pnut_loop_config_s *config);
static void said_print(FAR FILE *file, FAR const char *fmt, ...)
  __attribute__((format(printf, 2, 3)));

#define main                    clock_command
#define pnut_loop_defaults      said_defaults
#define printf(...)             said_print(stdout, __VA_ARGS__)
#define fprintf                 said_print
#define pnut_timer_start(loop, ms, ...) \
  pnut_timer_start(loop, (ms) / 10, __VA_ARGS__)
#include "../../src/commands/clock.c"
#undef main
#undef pnut_loop_defaults
#undef printf
#undef fprintf
#undef pnut_timer_start

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NTYPED  12
#define NARGS   5
#define NSAID   512

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct fixture_s
{
  FAR struct pnut_loop_s *loop;
  struct wallclock_s wall;
  struct pnut_module_s module;            /* What types */
  FAR const char * const *typed;          /* The words of each line after
                                           * the command's name, a |
                                           * between them */
  int ntyped;
  int now;                                /* The line running */
  FAR const char *shell;                  /* Where it is typed; NULL: in
                                           * none */
  bool absent;                            /* No Time runs */
  int64_t clock;
  int exit[NTYPED];
  char said[NTYPED][NSAID];
  char erred[NTYPED][NSAID];              /* On its standard error */
  bool done;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[40];
static struct fixture_s g_f;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void said_defaults(FAR struct pnut_loop_config_s *config)
{
  pnut_loop_defaults(config);
  config->rundir = g_dir;
}

static void said_print(FAR FILE *file, FAR const char *fmt, ...)
{
  FAR char *said = file == stderr ? g_f.erred[g_f.now] :
                                    g_f.said[g_f.now];
  size_t len = strlen(said);
  va_list ap;

  va_start(ap, fmt);
  vsnprintf(said + len, NSAID - len, fmt, ap);
  va_end(ap);
}

static int setup(void **state)
{
  snprintf(g_dir, sizeof(g_dir), "/tmp/pnut-clock-cmd-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  memset(&g_f, 0, sizeof(g_f));
  g_f.clock = 1000;
  *state = &g_f;
  return 0;
}

static int teardown(void **state)
{
  static const char * const files[] =
  {
    "time", "topic.time/last", "topic.time", "topic.sleep_rate/last",
    "topic.sleep_rate", "topic.settings", "topic.network_time",
    "topic.gnss_time", "topic.network"
  };

  char path[80];
  size_t i;

  for (i = 0; i < sizeof(files) / sizeof(files[0]); i++)
    {
      snprintf(path, sizeof(path), "%s/%s", g_dir, files[i]);
      remove(path);
    }

  assert_int_equal(rmdir(g_dir), 0);
  return 0;
}

/* The fake clock, and who calls: a command, which is no program */

static int fake_gettime(FAR void *arg, clockid_t id,
                        FAR struct timespec *ts)
{
  ts->tv_sec  = id == CLOCK_REALTIME ? (time_t)g_f.clock : 1000;
  ts->tv_nsec = 0;
  return 0;
}

static int fake_settime(FAR void *arg, FAR const struct timespec *ts)
{
  g_f.clock = ts->tv_sec;
  return 0;
}

static int fake_who(FAR void *arg, pid_t pid, FAR const char **programp)
{
  return -ESRCH;
}

static int fake_origin(FAR void *arg, pid_t pid, FAR const char **programp)
{
  if (g_f.shell == NULL)
    {
      return -ESRCH;
    }

  *programp = g_f.shell;
  return 0;
}

static void late(FAR struct pnut_loop_s *loop,
                 FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_loop_stop(loop, 0);
}

/* On a worker: each line as the shell gives it to the command */

static void typed_run(FAR void *arg)
{
  FAR char *argv[NARGS];
  FAR char *rest;
  char line[40];
  int argc;
  int i;

  for (i = 0; i < g_f.ntyped; i++)
    {
      strlcpy(line, g_f.typed[i], sizeof(line));
      rest    = line[0] != '\0' ? line : NULL;
      argv[0] = "clock";
      for (argc = 1; argc < NARGS - 1 && rest != NULL; argc++)
        {
          argv[argc] = strsep(&rest, "|");
        }

      argv[argc]  = NULL;
      g_f.now     = i;
      g_f.exit[i] = clock_command(argc, argv);
    }
}

static void typed_done(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  g_f.done = true;
  pnut_loop_stop(loop, 0);
}

static int typing_start(FAR struct pnut_module_s *module,
                        FAR struct pnut_loop_s *loop)
{
  pnut_module_ready(module);
  assert_true(pnut_job_submit(loop, typed_run, typed_done, NULL) >= 0);
  return 0;
}

/* Time, until the lines typed have all run */

static void run(FAR const char * const *typed, int ntyped)
{
  struct wallclock_config_s wconfig;
  struct pnut_loop_config_s config;

  assert_true(ntyped <= NTYPED);
  g_f.typed  = typed;
  g_f.ntyped = ntyped;
  g_f.done   = false;
  memset(g_f.said, 0, sizeof(g_f.said));
  memset(g_f.erred, 0, sizeof(g_f.erred));

  pnut_loop_defaults(&config);
  config.rundir = g_dir;
  assert_int_equal(pnut_loop_create(&config, &g_f.loop), 0);

  if (!g_f.absent)
    {
      memset(&wconfig, 0, sizeof(wconfig));
      wconfig.tolerance = 120;
      wconfig.who       = fake_who;
      wconfig.origin    = fake_origin;
      wconfig.shells    = "console adbd";
      wconfig.gettime   = fake_gettime;
      wconfig.settime   = fake_settime;
      wallclock_init(&g_f.wall, &wconfig);
      assert_int_equal(pnut_module_add(g_f.loop, &g_f.wall.module), 0);
    }

  memset(&g_f.module, 0, sizeof(g_f.module));
  g_f.module.name  = "typing";
  g_f.module.start = typing_start;
  assert_int_equal(pnut_module_add(g_f.loop, &g_f.module), 0);

  pnut_timer_start(g_f.loop, 20000, 0, late, NULL, NULL);
  assert_int_equal(pnut_loop_run(g_f.loop), 0);
  pnut_loop_destroy(g_f.loop);
  assert_true(g_f.done);
}

#define RUN(typed) run(typed, sizeof(typed) / sizeof(typed[0]))

/* A line that did what was typed, or failed: its words are all on the one
 * output
 */

static void check_done(int i, FAR const char *said)
{
  assert_string_equal(g_f.said[i], said);
  assert_string_equal(g_f.erred[i], "");
  assert_int_equal(g_f.exit[i], EXIT_SUCCESS);
}

static void check_failed(int i, FAR const char *erred)
{
  assert_string_equal(g_f.said[i], "");
  assert_string_equal(g_f.erred[i], erred);
  assert_int_equal(g_f.exit[i], EXIT_FAILURE);
}

/* The time read, set in a shell, and read again: the owner's */

static void test_clock_cmd_set(void **state)
{
  static FAR const char * const typed[] =
  {
    "", "1798575667", ""
  };

  static FAR const char * const words =
    "2026-12-29 20:21:07 UTC (1798575667), set by the owner\n";

  g_f.shell = "console";
  RUN(typed);
  check_done(0, "1970-01-01 00:16:40 UTC (1000), not set\n");
  check_done(1, words);
  check_done(2, words);
  assert_true(g_f.clock == 1798575667);
}

/* The first and the last time that a clock may have */

static void test_clock_cmd_limits(void **state)
{
  static FAR const char * const typed[] =
  {
    "1577836800", "4102444800"
  };

  g_f.shell = "console";
  RUN(typed);
  check_done(0, "2020-01-01 00:00:00 UTC (1577836800), set by the "
                "owner\n");
  check_done(1, "2100-01-01 00:00:00 UTC (4102444800), set by the "
                "owner\n");
}

/* Where each time came from, in words */

static void test_clock_cmd_sources(void **state)
{
  int i;
  int j;

  for (i = 0; i <= _PNUT_TIME_INFO_SOURCE_MAX; i++)
    {
      assert_string_not_equal(CLOCK_WORD(g_clock_sources, i), "?");
      for (j = 0; j < i; j++)
        {
          assert_string_not_equal(g_clock_sources[i], g_clock_sources[j]);
        }
    }

  assert_string_equal(CLOCK_WORD(g_clock_sources, i), "?");
}

/* Refused: a time no clock has, no time at all or a word more, and a
 * command that was not typed in a shell
 */

static void test_clock_cmd_refused(void **state)
{
  static FAR const char * const typed[] =
  {
    "1577836799", "4102444801", "0", "-5", "noon", "17985756670000000000000",
    "1798575667s", "1798575667|1", "1798575667|"
  };

  static FAR const char * const good[] =
  {
    "1798575667"
  };

  int i;

  g_f.shell = "adbd";
  RUN(typed);
  for (i = 0; i < 2; i++)
    {
      check_failed(i, "clock: a time from 1 January 2020 to 1 January "
                      "2100, in seconds since 1970\n");
    }

  for (; i < g_f.ntyped; i++)
    {
      check_failed(i, "usage: clock                        the time\n"
                      "       clock <seconds since 1970>   set it\n");
    }

  assert_true(g_f.clock == 1000);

  g_f.shell = NULL;
  RUN(good);
  check_failed(0, "clock: denied: only a command typed in one of the "
                  "developer's shells (PNUT_SETTINGS_SHELLS) may set the "
                  "time\n");
  assert_true(g_f.clock == 1000);
}

/* No Time: said so after a while */

static void test_clock_cmd_away(void **state)
{
  static FAR const char * const typed[] =
  {
    ""
  };

  g_f.absent = true;
  RUN(typed);
  check_failed(0, "clock: Time does not answer (is the system program "
                  "running?)\n");
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_clock_cmd_set, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_cmd_limits, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_cmd_sources, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_cmd_refused, setup, teardown),
    cmocka_unit_test_setup_teardown(test_clock_cmd_away, setup, teardown),
  };

  return cmocka_run_group_tests_name("clock_cmd", tests, NULL, NULL);
}
