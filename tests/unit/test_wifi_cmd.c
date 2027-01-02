/****************************************************************************
 * pnut-os/tests/unit/test_wifi_cmd.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The developer's wifi command (src/commands/wifi.c), typed alone: what it
 * says of Wi-Fi's state, from the topics' last messages, which the test
 * published before: off, off for airplane mode, and off while Board has not
 * said whether that is on.  The command is compiled here, and what it prints
 * kept, its errors apart.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <pthread.h>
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
#include <pnut/timer.h>

#include "pnut/board.topics.h"
#include "pnut/wifi.topics.h"

/* The command itself, its loop at the test's topics, what it prints kept,
 * and its waits ten times shorter
 */

static void said_defaults(FAR struct pnut_loop_config_s *config);
static void said_print(FAR FILE *file, FAR const char *fmt, ...)
  __attribute__((format(printf, 2, 3)));

#define main                    wifi_command
#define pnut_loop_defaults      said_defaults
#define printf(...)             said_print(stdout, __VA_ARGS__)
#define putchar(c)              said_print(stdout, "%c", c)
#define fprintf                 said_print
#define pnut_timer_start(loop, ms, ...) \
  pnut_timer_start(loop, (ms) / 10, __VA_ARGS__)
#include "../../src/commands/wifi.c"
#undef main
#undef pnut_loop_defaults
#undef printf
#undef putchar
#undef fprintf
#undef pnut_timer_start

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NSAID   512

/* What Board has said, or that it has not */

#define MODE_OFF      0
#define MODE_ON       1
#define MODE_UNKNOWN  2
#define MODE_LATE     3           /* On, said after the command asked */

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[40];
static char g_said[NSAID];
static char g_erred[NSAID];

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
  FAR char *said = file == stderr ? g_erred : g_said;
  size_t len = strlen(said);
  va_list ap;

  va_start(ap, fmt);
  vsnprintf(said + len, NSAID - len, fmt, ap);
  va_end(ap);
}

static void say_airplane(FAR struct pnut_publisher_s *airplane, bool on)
{
  pnut_airplane_mode_t msg;

  memset(&msg, 0, sizeof(msg));
  msg.on = on;
  assert_int_equal(pnut_airplane_mode_publish(airplane, &msg), 0);
}

static FAR void *say_late(FAR void *arg)
{
  usleep(100 * 1000);             /* A third of the command's wait */
  say_airplane(arg, true);
  return NULL;
}

/* `wifi` typed once Wi-Fi and Board have said this: its exit status */

static int typed(int state, int mode)
{
  FAR char *argv[] =
  {
    "wifi", NULL
  };

  FAR struct pnut_publisher_s *wifi;
  FAR struct pnut_publisher_s *airplane;
  struct pnut_loop_config_s config;
  FAR struct pnut_loop_s *loop;
  pnut_wifi_info_t info;
  pthread_t late;
  char cmd[64];
  int ret;

  memset(g_said, 0, sizeof(g_said));
  memset(g_erred, 0, sizeof(g_erred));
  snprintf(g_dir, sizeof(g_dir), "/tmp/pnut-wifi-cmd-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  said_defaults(&config);
  config.workers = 0;
  assert_int_equal(pnut_loop_create(&config, &loop), 0);
  assert_int_equal(pnut_wifi_info_advertise(loop, &wifi), 0);
  assert_int_equal(pnut_airplane_mode_advertise(loop, &airplane), 0);

  memset(&info, 0, sizeof(info));
  info.state = state;
  if (state == PNUT_WIFI_INFO_STATE_JOINED)
    {
      strlcpy(info.name, "home", sizeof(info.name));
      info.signal  = -52;
      info.address = htonl(0x0a000005);
    }

  assert_int_equal(pnut_wifi_info_publish(wifi, &info), 0);
  if (mode == MODE_LATE)
    {
      assert_int_equal(pthread_create(&late, NULL, say_late, airplane), 0);
    }
  else if (mode != MODE_UNKNOWN)
    {
      say_airplane(airplane, mode == MODE_ON);
    }

  ret = wifi_command(1, argv);
  if (mode == MODE_LATE)
    {
      assert_int_equal(pthread_join(late, NULL), 0);
    }

  pnut_topic_unadvertise(wifi);
  pnut_topic_unadvertise(airplane);
  pnut_loop_destroy(loop);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
  assert_int_equal(system(cmd), 0);
  return ret;
}

static void test_wifi_cmd_state(void **state)
{
  assert_int_equal(typed(PNUT_WIFI_INFO_STATE_OFF, MODE_OFF), EXIT_SUCCESS);
  assert_string_equal(g_said, "state     off\n");
  assert_int_equal(typed(PNUT_WIFI_INFO_STATE_ON, MODE_OFF), EXIT_SUCCESS);
  assert_string_equal(g_said, "state     on\n");
  assert_int_equal(typed(PNUT_WIFI_INFO_STATE_JOINED, MODE_OFF),
                   EXIT_SUCCESS);
  assert_string_equal(g_said, "state     joined\nnetwork   home\n"
                              "signal    -52 dBm\naddress   10.0.0.5\n");
  assert_string_equal(g_erred, "");
}

static void test_wifi_cmd_airplane(void **state)
{
  assert_int_equal(typed(PNUT_WIFI_INFO_STATE_OFF, MODE_ON), EXIT_SUCCESS);
  assert_string_equal(g_said, "state     off (airplane mode)\n");

  /* Board slow: waited for; silent: said after a while, and not waited for
   * if Wi-Fi is on
   */

  assert_int_equal(typed(PNUT_WIFI_INFO_STATE_OFF, MODE_LATE),
                   EXIT_SUCCESS);
  assert_string_equal(g_said, "state     off (airplane mode)\n");

  assert_int_equal(typed(PNUT_WIFI_INFO_STATE_OFF, MODE_UNKNOWN),
                   EXIT_SUCCESS);
  assert_string_equal(g_said,
                      "state     off (airplane mode not known yet)\n");
  assert_int_equal(typed(PNUT_WIFI_INFO_STATE_ON, MODE_UNKNOWN),
                   EXIT_SUCCESS);
  assert_string_equal(g_said, "state     on\n");
  assert_string_equal(g_erred, "");

  /* What a scan or a join is refused with */

  assert_string_equal(wifi_failure(PNUT_WIFI_ERROR_CODE_OFF),
                      "Wi-Fi is off, or airplane mode is on");
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_wifi_cmd_state),
    cmocka_unit_test(test_wifi_cmd_airplane),
  };

  return cmocka_run_group_tests_name("wifi_cmd", tests, NULL, NULL);
}
