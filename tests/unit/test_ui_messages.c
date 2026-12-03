/****************************************************************************
 * pnut-os/tests/unit/test_ui_messages.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Messages app's screens as the system UI draws them, those built by
 * the app's own code (msgapp_build_*) from a made-up thread: a message
 * read whole (Enter on its bubble) in the Editor's read-only mode, its
 * text written down after the Show as the app's edtext.c does, drawn,
 * and kept as tests/screens/messages-*.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include "msgapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A message longer than its bubble holds (320 bytes of it): 562 */

#define SATURDAY \
  "Plan for Saturday, since the group chat is a mess: we meet at the " \
  "station at 06:30, the bus to Base camp leaves at 06:40 sharp and the " \
  "next one is not until 09:15. Bring 2 l of water, a head torch and " \
  "something warm for the evening, it drops to 4\xc2\xb0" "C up there. " \
  "Ada Example has the stove and the gas, I have the tent and the " \
  "first-aid kit. If the weather turns we take the lower trail by the " \
  "lake instead: it adds an hour but it is sheltered. No signal past " \
  "the hut, so keep your LoRa node on channel 2 and check in at 18:00. " \
  "Reply when you have read this, please!"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_templates[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_LIST,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONVERSATION,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_EMPTY,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_BUSY,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_EDITOR
};

/* The app's state its screens are built from; its Editor's text written
 * down
 */

static FAR struct msgapp_s *g_d;
static struct edtext_s g_ed;
static int g_written;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void connect_app(void)
{
  app_connect(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, NULL, 32);
}

static void written(FAR struct edtext_s *ed, int status)
{
  g_written = status;
}

/* The message read whole: titled by its peer, its text in the Editor */

static void show_whole(void)
{
  strcpy(g_d->thread.peer, "+10005550100");
  strcpy(g_d->thread.transport, "sms");
  strlcpy(g_d->whole, SATURDAY, sizeof(g_d->whole));
  msgapp_build_whole(g_d);
  edtext_init(&g_ed, &g_app.client, NULL, 0, written, NULL, NULL);
  assert_int_equal(edtext_show(&g_ed, &g_d->show, g_d->whole,
                               strlen(g_d->whole)), 0);
}

static void page_on(void)
{
  key(' ', false);
}

static void img_whole(void)
{
  save("messages-whole");
}

static void img_whole_2(void)
{
  save("messages-whole-2");
}

static int setup(void **state)
{
  fake_setup(state);
  strcpy(g_named, MSGAPP_ID);
  g_manifest_name = "Messages";
  write_manifest(MSGAPP_ID, "messages", 6, g_templates);
  g_d = calloc(1, sizeof(*g_d));
  assert_non_null(g_d);
  msgapp_init(g_d);
  g_written = -1;
  return 0;
}

static int teardown(void **state)
{
  free(g_d);
  return fake_teardown(state);
}

/****************************************************************************
 * Name: test_messages_whole
 *
 * Description:
 *   A message read whole (the owner's decision, 2026-12): the Editor's
 *   read-only mode, titled by the peer, its text in pages; Space turns
 *   it.
 ****************************************************************************/

static void test_messages_whole(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, show_whole },
    { 900, img_whole },
    { 950, page_on },
    { 1900, img_whole_2 },
    { 1950, NULL },
  };

  assert_int_equal(strlen(SATURDAY), 562);
  run(steps, 7);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  assert_int_equal(g_written, PNUT_STATUS_OK);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_messages_whole, setup, teardown),
  };

  return cmocka_run_group_tests_name("ui_messages", tests, NULL, NULL);
}
