/****************************************************************************
 * pnut-os/tests/unit/test_contacts_notify.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A missed call's notification (contacts_notify.c), posted for the Phone
 * app against a fake Notifications: from Contacts' missed hook, as the
 * data program wires it (the real Contacts, a call kept), and alone: a
 * hidden number's, and those waiting for Notifications.  Made-up names
 * and numbers only.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/timer.h>

#include "contacts.h"
#include "contacts_notify.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define POSTS  8
#define NOW    1790078820

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct step_s
{
  uint32_t at;
  CODE void (*run)(void);
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[] = "/tmp/pnut-cnotify-XXXXXX";
static FAR struct pnut_loop_s *g_loop;
static FAR struct cnotify_s *g_n;
static FAR struct contacts_s *g_contacts;
static struct pnut_contacts_client_s g_client;
static uint32_t g_ada;

/* The fake Notifications: what was posted; served from a step, or at
 * once
 */

static struct pnut_notifications_server_s g_notifs;
static bool g_serving;
static bool g_late;
static pnut_notification_t g_posts[POSTS];
static bool g_quiet[POSTS];
static int g_nposts;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void notifs_post(FAR struct pnut_notifications_server_s *server,
                        FAR const struct pnut_request_s *req,
                        FAR const pnut_notifications_post_request_t *in,
                        FAR void *arg)
{
  pnut_notifications_post_reply_t out;

  assert_true(g_nposts < POSTS);
  g_quiet[g_nposts] = in->quiet;
  g_posts[g_nposts++] = in->notification;
  memset(&out, 0, sizeof(out));
  out.id = g_nposts;
  pnut_notifications_post_reply(server, req, PNUT_STATUS_OK, &out);
}

static const struct pnut_notifications_handlers_s g_handlers =
{
  .post = notifs_post,
};

static void serve(void)
{
  assert_int_equal(pnut_notifications_serve(g_loop, "notifications", 0,
                                            &g_handlers, NULL, &g_notifs),
                   0);
  g_serving = true;
}

static void missed(uint32_t call, FAR const char *name,
                   FAR const char *number)
{
  struct contacts_missed_s m;

  memset(&m, 0, sizeof(m));
  m.call   = call;
  m.name   = name;
  m.number = number;
  m.began  = NOW - 60;
  cnotify_missed(g_n, &m);
}

static void step_timer(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR const struct step_s *s = arg;

  if (s->run != NULL)
    {
      s->run();
    }
  else
    {
      pnut_loop_stop(loop, 0);
    }
}

/* Contacts with its missed hook, as the data program's main.c wires it */

static void contacts_state(FAR struct pnut_contacts_client_s *client,
                           bool connected, FAR void *arg)
{
}

static void run(FAR const struct step_s *steps, int nsteps, bool contacts)
{
  struct pnut_loop_config_s config;
  struct contacts_config_s cconfig;
  char store[96];
  int i;

  pnut_loop_defaults(&config);
  config.rundir = g_dir;
  config.timers = 32;
  assert_int_equal(pnut_loop_create(&config, &g_loop), 0);
  if (!g_late)
    {
      serve();
    }

  cnotify_init(g_n, "notifications");
  if (contacts)
    {
      snprintf(store, sizeof(store), "%s/store", g_dir);
      assert_int_equal(mkdir(store, 0755), 0);
      memset(&cconfig, 0, sizeof(cconfig));
      cconfig.dir        = store;
      cconfig.country    = "48";
      cconfig.missed     = cnotify_missed;
      cconfig.missed_arg = g_n;
      contacts_init(g_contacts, &cconfig);
      assert_int_equal(pnut_module_add(g_loop, &g_contacts->module), 0);
      assert_int_equal(pnut_contacts_connect(g_loop, CONTACTS_SERVICE,
                                             contacts_state, NULL,
                                             &g_client), 0);
    }

  assert_int_equal(pnut_module_add(g_loop, &g_n->module), 0);
  for (i = 0; i < nsteps; i++)
    {
      assert_int_equal(pnut_timer_start(g_loop, steps[i].at, 0,
                                        step_timer, (FAR void *)&steps[i],
                                        NULL), 0);
    }

  pnut_loop_run(g_loop);
  if (contacts)
    {
      pnut_contacts_disconnect(&g_client);
    }

  if (g_serving)
    {
      pnut_notifications_close(&g_notifs);
      g_serving = false;
    }

  pnut_loop_destroy(g_loop);
  if (contacts)
    {
      contacts_deinit(g_contacts);
    }
}

static int setup(void **state)
{
  strcpy(g_dir, "/tmp/pnut-cnotify-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  g_n = calloc(1, sizeof(*g_n));
  g_contacts = calloc(1, sizeof(*g_contacts));
  assert_non_null(g_n);
  assert_non_null(g_contacts);
  g_nposts = 0;
  g_late = false;
  g_serving = false;
  g_ada = 0;
  return 0;
}

static int teardown(void **state)
{
  char cmd[64];

  free(g_n);
  free(g_contacts);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
  assert_int_equal(system(cmd), 0);
  return 0;
}

/****************************************************************************
 * Name: test_cnotify_contact
 *
 * Description:
 *   A missed call of a contact: posted for org.pnut.phone on "missed",
 *   titled with the name, its initials, "Missed call", when it rang;
 *   opened, Recent on that call (the action's data, its id).
 ****************************************************************************/

static void missed_ada(void)
{
  missed(7, "Ada Example", "+10005550100");
}

static void test_cnotify_contact(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, missed_ada },
    { 300, NULL },
  };

  FAR const pnut_notification_t *p = &g_posts[0];
  uint32_t call;

  run(steps, 2, false);
  assert_int_equal(g_nposts, 1);
  assert_string_equal(p->app, "org.pnut.phone");
  assert_string_equal(p->channel, "missed");
  assert_string_equal(p->group, "missed-7");
  assert_string_equal(p->title, "Ada Example");
  assert_string_equal(p->text, "Missed call");
  assert_string_equal(p->lead, "AE");
  assert_int_equal(p->time, NOW - 60);
  assert_false(g_quiet[0]);
  assert_true(p->has_main);
  assert_string_equal(p->main.name, "recent");
  assert_int_equal(p->main.data.size, 4);
  memcpy(&call, p->main.data.bytes, 4);
  assert_int_equal(call, 7);
}

/****************************************************************************
 * Name: test_cnotify_numbers
 *
 * Description:
 *   No contact: the number for a title, no initials (the app's icon); a
 *   hidden number: "Unknown caller".
 ****************************************************************************/

static void missed_numbers(void)
{
  missed(8, "", "+48221234567");
  missed(9, "", "");
}

static void test_cnotify_numbers(void **state)
{
  static const struct step_s steps[] =
  {
    { 100, missed_numbers },
    { 300, NULL },
  };

  run(steps, 2, false);
  assert_int_equal(g_nposts, 2);
  assert_string_equal(g_posts[0].title, "+48221234567");
  assert_string_equal(g_posts[0].lead, "");
  assert_string_equal(g_posts[1].title, "Unknown caller");
  assert_string_equal(g_posts[1].group, "missed-9");
}

/****************************************************************************
 * Name: test_cnotify_waits
 *
 * Description:
 *   Notifications not reached: the newest four wait, and are posted once
 *   it is, the oldest first.
 ****************************************************************************/

static void missed_six(void)
{
  int i;

  for (i = 1; i <= 6; i++)
    {
      missed(i, "\xc5\x81ucja \xc5\xbb" "ak", "601234567");
    }
}

static void test_cnotify_waits(void **state)
{
  static const struct step_s steps[] =
  {
    { 50, missed_six },
    { 100, serve },
    { 1500, NULL },
  };

  g_late = true;
  run(steps, 3, false);
  assert_int_equal(g_nposts, 4);
  assert_string_equal(g_posts[0].group, "missed-3");
  assert_string_equal(g_posts[3].group, "missed-6");
  assert_string_equal(g_posts[0].lead, "\xc5\x81\xc5\xbb");
}

/****************************************************************************
 * Name: test_cnotify_from_contacts
 *
 * Description:
 *   As the data program wires it: a missed call kept by Contacts (the
 *   number a contact's) is posted with that contact's name; an answered
 *   one is not.
 ****************************************************************************/

static void put_done(FAR struct pnut_contacts_client_s *client, int status,
                     FAR const pnut_contacts_put_t *out,
                     FAR const pnut_error_t *err, FAR void *arg)
{
  assert_int_equal(status, PNUT_STATUS_OK);
  g_ada = out->id;
}

static void put_ada(void)
{
  pnut_contacts_contact_t c;

  memset(&c, 0, sizeof(c));
  strcpy(c.first, "Ada");
  strcpy(c.last, "Example");
  strcpy(c.numbers[0].number, "+48 600 000 001");
  c.numbers_count = 1;
  assert_int_equal(pnut_contacts_put(&g_client, &c, 0, put_done, NULL), 0);
}

static void calls_end(void)
{
  pnut_contacts_call_t call;

  memset(&call, 0, sizeof(call));
  strcpy(call.number, "600000001");
  call.direction = PNUT_CONTACTS_CALL_DIRECTION_IN;
  call.result    = PNUT_CONTACTS_CALL_RESULT_ANSWERED;
  call.began     = NOW - 600;
  call.seconds   = 30;
  assert_int_equal(contacts_call(g_contacts, &call), 0);
  call.result    = PNUT_CONTACTS_CALL_RESULT_MISSED;
  call.began     = NOW - 60;
  call.seconds   = 0;
  assert_int_equal(contacts_call(g_contacts, &call), 0);
}

static void test_cnotify_from_contacts(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, put_ada },
    { 800, calls_end },
    { 1600, NULL },
  };

  run(steps, 3, true);
  assert_true(g_ada != 0);
  assert_int_equal(g_nposts, 1);
  assert_string_equal(g_posts[0].title, "Ada Example");
  assert_string_equal(g_posts[0].lead, "AE");
  assert_string_equal(g_posts[0].app, "org.pnut.phone");
  assert_int_equal(g_posts[0].time, NOW - 60);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_cnotify_contact, setup, teardown),
    cmocka_unit_test_setup_teardown(test_cnotify_numbers, setup, teardown),
    cmocka_unit_test_setup_teardown(test_cnotify_waits, setup, teardown),
    cmocka_unit_test_setup_teardown(test_cnotify_from_contacts, setup,
                                    teardown),
  };

  return cmocka_run_group_tests_name("contacts_notify", tests, NULL, NULL);
}
