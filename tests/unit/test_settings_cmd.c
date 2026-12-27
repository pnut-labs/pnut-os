/****************************************************************************
 * pnut-os/tests/unit/test_settings_cmd.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The developer's settings command (src/commands/settings.c), typed at the
 * real Settings, about the secrets of a program: what it says of each in a
 * list, and of a reset.  The command is compiled here, its main() called
 * from a job of the loop that Settings runs on, and what it prints kept.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <setjmp.h>
#include <stdarg.h>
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

#include "pnut/test/prefs.settings.h"
#include "settings.h"

/* The command itself, its loop at the test's sockets and what it prints
 * kept
 */

static void said_defaults(FAR struct pnut_loop_config_s *config);
static void said_print(FAR const char *fmt, ...)
  __attribute__((format(printf, 1, 2)));

#define main                    settings_command
#define pnut_loop_defaults      said_defaults
#define printf(...)             said_print(__VA_ARGS__)
#define fprintf(file, ...)      said_print(__VA_ARGS__)
#include "../../src/commands/settings.c"
#undef main
#undef pnut_loop_defaults
#undef printf
#undef fprintf

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NTYPED  8
#define NSAID   1024

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct fixture_s
{
  FAR struct pnut_loop_s *loop;
  struct settings_s settings;
  struct pnut_module_s module;            /* The program */
  struct pnut_test_prefs_s prefs;         /* Its settings */
  FAR const char *typed[NTYPED];          /* Until the first NULL */
  int exit[NTYPED];
  char said[NTYPED][NSAID];
  bool done;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[40];

/* Where the command running now prints */

static FAR char *g_said;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void said_defaults(FAR struct pnut_loop_config_s *config)
{
  pnut_loop_defaults(config);
  config->rundir = g_dir;
}

static void said_print(FAR const char *fmt, ...)
{
  size_t len = strlen(g_said);
  va_list ap;

  va_start(ap, fmt);
  vsnprintf(g_said + len, NSAID - len, fmt, ap);
  va_end(ap);
}

static int setup(void **state)
{
  snprintf(g_dir, sizeof(g_dir), "/tmp/pnut-settings-cmd-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  return 0;
}

static int teardown(void **state)
{
  static const char * const files[] =
  {
    "test.prefs.pb", "secrets.key", "settings", "topic.settings/last",
    "topic.settings"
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

static void late(FAR struct pnut_loop_s *loop,
                 FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_loop_stop(loop, 0);
}

/* On a worker: each line as the shell gives it to the command */

static void typed_run(FAR void *arg)
{
  FAR struct fixture_s *f = arg;
  FAR char *argv[8];
  FAR char *save;
  char line[80];
  int argc;
  int i;

  for (i = 0; i < NTYPED && f->typed[i] != NULL; i++)
    {
      strlcpy(line, f->typed[i], sizeof(line));
      argc = 0;
      for (argv[0] = strtok_r(line, " ", &save); argv[argc] != NULL;
           argv[argc] = strtok_r(NULL, " ", &save))
        {
          argc++;
        }

      g_said     = f->said[i];
      f->exit[i] = settings_command(argc, argv);
    }
}

static void typed_done(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  FAR struct fixture_s *f = arg;

  f->done = true;
  pnut_loop_stop(loop, 0);
}

/* The program's settings registered, the commands may run */

static void program_changed(FAR struct pnut_settings_cache_s *cache,
                            int index, FAR void *arg)
{
  FAR struct fixture_s *f = arg;

  if (index == PNUT_SETTINGS_CACHE_ALL)
    {
      assert_true(pnut_job_submit(f->loop, typed_run, typed_done, f) >= 0);
    }
}

static int program_start(FAR struct pnut_module_s *module,
                         FAR struct pnut_loop_s *loop)
{
  FAR struct fixture_s *f = (FAR struct fixture_s *)
    ((FAR uint8_t *)module - offsetof(struct fixture_s, module));

  pnut_module_ready(module);
  return pnut_test_prefs_open(module, program_changed, f, &f->prefs);
}

static void program_stop(FAR struct pnut_module_s *module,
                         FAR struct pnut_loop_s *loop)
{
  FAR struct fixture_s *f = (FAR struct fixture_s *)
    ((FAR uint8_t *)module - offsetof(struct fixture_s, module));

  pnut_test_prefs_close(&f->prefs);
}

/* Settings and the program, until the commands of f->typed have run */

static void run(FAR struct fixture_s *f)
{
  struct pnut_loop_config_s config;
  struct settings_config_s sconfig;

  pnut_loop_defaults(&config);
  config.rundir = g_dir;
  assert_int_equal(pnut_loop_create(&config, &f->loop), 0);

  memset(&sconfig, 0, sizeof(sconfig));
  sconfig.dir              = g_dir;
  sconfig.limits.owners    = 2;
  sconfig.limits.per_owner = 16;
  sconfig.limits.secrets   = 2;
  sconfig.delay            = 20;
  settings_init(&f->settings, &sconfig);
  assert_int_equal(pnut_module_add(f->loop, &f->settings.module), 0);

  f->module.name  = "program";
  f->module.start = program_start;
  f->module.stop  = program_stop;
  assert_int_equal(pnut_module_add(f->loop, &f->module), 0);

  pnut_timer_start(f->loop, 20000, 0, late, NULL, NULL);
  assert_int_equal(pnut_loop_run(f->loop), 0);
  pnut_loop_destroy(f->loop);
  settings_deinit(&f->settings);
  assert_true(f->done);
}

/* A list never gives a secret, only which one a reset leaves.  A reset of
 * that one alone fails, and says why; of another, or of them all, it is
 * done, without a word.
 */

static void test_settings_cmd_kept(void **state)
{
  static struct fixture_s f =
  {
    .typed =
    {
      "settings set test.prefs level 3",
      "settings list test.prefs",
      "settings reset test.prefs token",
      "settings reset test.prefs phrase",
      "settings reset test.prefs",
      "settings get test.prefs level",
    }
  };

  run(&f);
  assert_string_equal(f.said[0], "");
  assert_int_equal(f.exit[0], EXIT_SUCCESS);

  assert_string_equal(f.said[1],
                      "big.number = 5000000000\n"
                      "colour = green\n"
                      "count = 0\n"
                      "level = 3\n"
                      "loud = true\n"
                      "name = pnut\n"
                      "phrase = (secret)\n"
                      "token = (secret, kept on a reset)\n");
  assert_int_equal(f.exit[1], EXIT_SUCCESS);

  assert_string_equal(f.said[2], "settings: test.prefs/token: a secret that "
                                 "a reset leaves as it is\n");
  assert_int_equal(f.exit[2], EXIT_FAILURE);
  assert_string_equal(f.said[3], "");
  assert_int_equal(f.exit[3], EXIT_SUCCESS);
  assert_string_equal(f.said[4], "");
  assert_int_equal(f.exit[4], EXIT_SUCCESS);
  assert_string_equal(f.said[5], "10\n");
  assert_int_equal(f.exit[5], EXIT_SUCCESS);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_settings_cmd_kept, setup, teardown),
  };

  return cmocka_run_group_tests_name("settings_cmd", tests, NULL, NULL);
}
