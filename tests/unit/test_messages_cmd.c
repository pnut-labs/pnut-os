/****************************************************************************
 * pnut-os/tests/unit/test_messages_cmd.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The developer's messages command (src/commands/messages.c), typed at a
 * fake Messages: what it asks to send, to a peer and into a group.  The
 * command is compiled here, its main() called from a job of the loop that
 * the fake runs on, and what it prints kept.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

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

/* The command itself, its loop at the test's sockets and what it prints
 * kept
 */

static void said_defaults(FAR struct pnut_loop_config_s *config);
static void said_print(FAR FILE *file, FAR const char *fmt, ...)
  __attribute__((format(printf, 2, 3)));

#define main                    messages_command
#define pnut_loop_defaults      said_defaults
#define printf(...)             said_print(stdout, __VA_ARGS__)
#define fprintf                 said_print
#include "../../src/commands/messages.c"
#undef main
#undef pnut_loop_defaults
#undef printf
#undef fprintf

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NTYPED  8
#define NARGS   10
#define NSAID   2048

#define MC      "org.pnut.mesh.mc"

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct fixture_s
{
  FAR struct pnut_loop_s *loop;
  struct pnut_module_s module;            /* Messages */
  struct pnut_messages_server_s server;
  FAR const char * const *typed;          /* The words of each line after
                                           * the command's name, a |
                                           * between them */
  int ntyped;
  int now;                                /* The line running */
  int exit[NTYPED];
  char said[NTYPED][NSAID];
  char erred[NTYPED][NSAID];              /* On its standard error */
  char asked[NTYPED][NSAID];              /* What the fake was asked */
  FAR const uint32_t *refusals;           /* The code each send is refused
                                           * with */
  int nrefusals;
  bool done;
};

struct broken_s                           /* A text and how it is shown */
{
  FAR const char *text;
  FAR const char *said;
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
  snprintf(g_dir, sizeof(g_dir), "/tmp/pnut-msg-cmd-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  memset(&g_f, 0, sizeof(g_f));
  return 0;
}

static int teardown(void **state)
{
  char path[80];

  snprintf(path, sizeof(path), "%s/messages", g_dir);
  remove(path);
  assert_int_equal(rmdir(g_dir), 0);
  return 0;
}

static void late(FAR struct pnut_loop_s *loop,
                 FAR struct pnut_timer_s *timer, FAR void *arg)
{
  pnut_loop_stop(loop, 0);
}

static void fake_send(FAR struct pnut_messages_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_messages_send_request_t *in,
                      FAR void *arg)
{
  pnut_messages_sent_t out;

  snprintf(g_f.asked[g_f.now], NSAID, "%s [%s] [%s] [%s]",
           in->group ? "group" : "peer", in->transport, in->peer, in->text);
  if (g_f.now < g_f.nrefusals)
    {
      pnut_messages_fail(server, req, PNUT_STATUS_INVALID,
                         g_f.refusals[g_f.now], "in the service's words");
      return;
    }

  memset(&out, 0, sizeof(out));
  out.conversation = 7;
  out.message      = 3;
  out.status       = PNUT_MESSAGES_MESSAGE_STATUS_QUEUED;
  pnut_messages_send_reply(server, req, PNUT_STATUS_OK, &out);
}

/* What a stranger may write: a terminal's escape in one byte and in two, a
 * line's end, and letters that stay
 */

#define OUTSIDE "\x1b[2JJe\xc5\xbc\xc2\x9b" "1m\xc2\xa0\nHill\x7f\r"

static void fake_conversations(FAR struct pnut_messages_server_s *server,
                               FAR const struct pnut_request_s *req,
                               FAR const pnut_messages_page_request_t *in,
                               FAR void *arg)
{
  static pnut_messages_conversations_t out;

  memset(&out, 0, sizeof(out));
  out.conversations_count = 1;
  out.conversations[0].id = 7;
  strcpy(out.conversations[0].transport, "s\x1b" "ms");
  strcpy(out.conversations[0].peer, "A\x1b" "B");
  strcpy(out.conversations[0].title, OUTSIDE);
  strcpy(out.conversations[0].latest, "new\x1b[3J\x9b" "2J");
  pnut_messages_conversations_reply(server, req, PNUT_STATUS_OK, &out);
}

static void fake_read(FAR struct pnut_messages_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_messages_read_request_t *in,
                      FAR void *arg)
{
  static pnut_messages_page_t out;

  memset(&out, 0, sizeof(out));
  out.messages_count = 1;
  out.messages[0].id = 3;
  strcpy(out.messages[0].sender, OUTSIDE);
  strcpy(out.messages[0].reason, "no\x1b[1m");
  strcpy(out.messages[0].text, OUTSIDE);
  pnut_messages_read_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_messages_handlers_s g_fake =
{
  .conversations = fake_conversations,
  .read          = fake_read,
  .send          = fake_send
};

/* On a worker: each line as the shell gives it to the command */

static void typed_run(FAR void *arg)
{
  FAR char *argv[NARGS];
  FAR char *rest;
  char line[128];
  int argc;
  int i;

  for (i = 0; i < g_f.ntyped; i++)
    {
      strlcpy(line, g_f.typed[i], sizeof(line));
      rest    = line;
      argv[0] = "messages";
      for (argc = 1; argc < NARGS - 1 && rest != NULL && line[0] != '\0';
           argc++)
        {
          argv[argc] = strsep(&rest, "|");
        }

      argv[argc]  = NULL;
      g_f.now     = i;
      g_f.exit[i] = messages_command(argc, argv);
    }
}

static void typed_done(FAR struct pnut_loop_s *loop, FAR void *arg)
{
  g_f.done = true;
  pnut_loop_stop(loop, 0);
}

static int program_start(FAR struct pnut_module_s *module,
                         FAR struct pnut_loop_s *loop)
{
  assert_int_equal(pnut_messages_serve(loop, "messages", 4, &g_fake, NULL,
                                       &g_f.server), 0);
  pnut_module_ready(module);
  assert_true(pnut_job_submit(loop, typed_run, typed_done, NULL) >= 0);
  return 0;
}

static void program_stop(FAR struct pnut_module_s *module,
                         FAR struct pnut_loop_s *loop)
{
  pnut_messages_close(&g_f.server);
}

/* The fake, until the lines typed have all run */

static void run(FAR const char * const *typed, int ntyped)
{
  struct pnut_loop_config_s config;

  assert_true(ntyped <= NTYPED);
  g_f.typed  = typed;
  g_f.ntyped = ntyped;

  pnut_loop_defaults(&config);
  config.rundir = g_dir;
  assert_int_equal(pnut_loop_create(&config, &g_f.loop), 0);

  g_f.module.name  = "program";
  g_f.module.start = program_start;
  g_f.module.stop  = program_stop;
  assert_int_equal(pnut_module_add(g_f.loop, &g_f.module), 0);

  pnut_timer_start(g_f.loop, 20000, 0, late, NULL, NULL);
  assert_int_equal(pnut_loop_run(g_f.loop), 0);
  pnut_loop_destroy(g_f.loop);
  assert_true(g_f.done);
}

/* A text to a peer, and with -g into a group, such as a mesh's channel.  The
 * option is only that before the transport: later it is the text's.
 */

static void test_messages_cmd_send(void **state)
{
  static FAR const char * const typed[] =
  {
    "send|" MC "|cc01|see|you|there",
    "send|-g|" MC "|ch:0011|see|you|there",
    "send|" MC "|cc01|-g",
    "send|-g|" MC "|ch:0011",
    "send|-g",
  };

  int i;

  run(typed, sizeof(typed) / sizeof(typed[0]));
  assert_string_equal(g_f.asked[0], "peer [" MC "] [cc01] [see you there]");
  assert_string_equal(g_f.asked[1],
                      "group [" MC "] [ch:0011] [see you there]");
  assert_string_equal(g_f.asked[2], "peer [" MC "] [cc01] [-g]");
  for (i = 0; i < 3; i++)
    {
      assert_non_null(strstr(g_f.said[i], "message 3 in conversation 7"));
      assert_string_equal(g_f.erred[i], "");
      assert_int_equal(g_f.exit[i], EXIT_SUCCESS);
    }

  for (; i < g_f.ntyped; i++)
    {
      assert_string_equal(g_f.asked[i], "");
      assert_int_equal(strncmp(g_f.erred[i], "usage: ", 7), 0);
      assert_string_equal(g_f.said[i], "");
      assert_int_equal(g_f.exit[i], EXIT_FAILURE);
    }
}

/* A send that is refused: a text that its transport does not take, for a
 * character in it, in words that say what to look for; any other in the
 * service's own
 */

static void test_messages_cmd_refused(void **state)
{
  static FAR const char * const typed[] =
  {
    "send|" MC "|cc01|ring\a", "send|" MC "|cc01|long"
  };

  static const uint32_t refusals[] =
  {
    PNUT_MESSAGES_ERROR_CODE_BAD_TEXT, PNUT_MESSAGES_ERROR_CODE_TOO_LONG
  };

  int i;

  g_f.refusals  = refusals;
  g_f.nrefusals = 2;
  run(typed, sizeof(typed) / sizeof(typed[0]));
  assert_string_equal(g_f.erred[0],
                      "messages: not sent: a character of the text is "
                      "broken or cannot be seen, such as a tab\n");
  assert_string_equal(g_f.erred[1],
                      "messages: invalid: in the service's words\n");
  for (i = 0; i < 2; i++)
    {
      assert_string_equal(g_f.said[i], "");
      assert_int_equal(g_f.exit[i], EXIT_FAILURE);
    }
}

/* Names and texts of strangers: nothing in them that a terminal obeys.  A
 * text keeps its lines, a name is one.
 */

static void test_messages_cmd_outside(void **state)
{
  static FAR const char * const typed[] =
  {
    "", "show|7"
  };

  run(typed, sizeof(typed) / sizeof(typed[0]));
  assert_int_equal(g_f.exit[0], EXIT_SUCCESS);
  assert_non_null(strstr(g_f.said[0],
                         "7    s?ms A?B "
                         "?[2JJe\xc5\xbc?1m\xc2\xa0?Hill??  "));
  assert_non_null(strstr(g_f.said[0], " unread  new?[3J?2J\n"));
  assert_int_equal(g_f.exit[1], EXIT_SUCCESS);
  assert_non_null(strstr(g_f.said[1],
                         ": no?[1m, from "
                         "?[2JJe\xc5\xbc?1m\xc2\xa0?Hill??\n"
                         "  ?[2JJe\xc5\xbc?1m\xc2\xa0\n  Hill??\n"));
}

/* Bytes that are no UTF-8: a terminal may take one of 0x80 to 0x9f for an
 * order of its own, so each is shown as '?'; what is whole stays
 */

static void test_messages_cmd_broken(void **state)
{
  static const struct broken_s cases[] =
  {
    { "a\x9b" "b", "a?b" },                           /* One alone */
    { "\xc5\xbc \xe2\x82\xac \xf0\x9f\x98\x80",
      "\xc5\xbc \xe2\x82\xac \xf0\x9f\x98\x80" },     /* Whole */
    { "\xc5", "?" },                                  /* Cut short */
    { "\xe2\x82", "??" },
    { "\xf0\x9f\x98", "???" },
    { "\xe2\x82" "a\xf0" "bcd", "??a?bcd" },          /* Broken off */
    { "\xc0\x9b\xc1\xbf", "????" },                   /* Overlong */
    { "\xe0\x82\x9b\xf0\x80\x82\x9b", "???????" },
    { "\xed\xa0\x80", "???" },                        /* A surrogate */
    { "\xf4\x90\x80\x80\xf5\x80", "??????" },         /* Past the last */
    { "\xc2\x80\xc2\x9f\xc2\xa0", "??\xc2\xa0" },     /* U+0080 to 9F */
    { "", "" }
  };

  char text[16];
  size_t i;

  for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
      g_f.said[0][0] = '\0';
      outside_print(cases[i].text, strlen(cases[i].text) + 1, NULL);
      assert_string_equal(g_f.said[0], cases[i].said);

      /* The same with nothing after it, not even its end */

      memset(text, 0x9b, sizeof(text));
      memcpy(text, cases[i].text, strlen(cases[i].text));
      g_f.said[0][0] = '\0';
      outside_print(text, strlen(cases[i].text), NULL);
      assert_string_equal(g_f.said[0], cases[i].said);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_messages_cmd_send, setup, teardown),
    cmocka_unit_test_setup_teardown(test_messages_cmd_refused, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_messages_cmd_outside, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_messages_cmd_broken, setup,
                                    teardown),
  };

  return cmocka_run_group_tests_name("messages_cmd", tests, NULL, NULL);
}
