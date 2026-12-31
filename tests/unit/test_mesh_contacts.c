/****************************************************************************
 * pnut-os/tests/unit/test_mesh_contacts.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The contacts' nodes for the mesh layer (mesh_contacts.c), against the real
 * Contacts, a program of its own that this one starts (main()), so that it
 * can be killed and come again; and against a fake one, where an answer has
 * to wait or to fail.  Every name and every node is made up.
 *
 * A test is a row of steps.  Each is called every few ms until it says that
 * it is done.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/node.h>
#include <pnut/timer.h>

#include "contacts.h"
#include "mesh_contacts.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CN_STEP_MS  10
#define CN_SETTLE   30            /* What the module waits, in ms */
#define CN_RETRY    40
#define CN_STILL    (300 / CN_STEP_MS)  /* Steps without a word */

#define MC          PNUT_NODE_MESHCORE
#define MT          "org.pnut.mesh.mt"
#define TAIL        "23456789abcdef0123456789abcdef" \
                    "fedcba9876543210fedcba9876543210"
#define KEY_A       "0a" TAIL
#define KEY_B       "0b" TAIL
#define KEY_C       "0c" TAIL
#define KEY_D       "0d" TAIL
#define KEY_D_CAPS  "0D23456789ABCDEF0123456789ABCDEF" \
                    "FEDCBA9876543210FEDCBA9876543210"

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct cn_s;
typedef bool (*cn_step_t)(FAR struct cn_s *t);

struct cn_s
{
  FAR struct pnut_loop_s *loop;
  struct pnut_module_s module;
  struct mesh_contacts_s contacts;
  struct pnut_contacts_client_s owner;    /* Changes the contacts */
  bool up;
  char dir[64];
  char store[80];
  pid_t pid;                      /* Contacts' */
  uint16_t max;
  bool alone;                     /* Not started with the loop */

  /* What was given last for each of two meshes, and how often */

  char ids[2][64][PNUT_NODE_ID_MAX];
  int count[2];
  int given[2];
  bool stops;                     /* Stop from inside */
  bool names;                     /* Name both meshes from inside, once */

  /* The owner's calls */

  int asked;
  int answered;
  int status;
  pnut_contacts_put_t put;
  uint32_t id[4];                 /* Contacts the steps come back to */

  /* The fake Contacts */

  struct pnut_contacts_server_s fake;
  FAR struct pnut_publisher_s *topic;
  bool serving;
  bool holds;                     /* No answer until cn_release() */
  int fails;                      /* A status for each call, or 0 */
  int fails_one;                  /* A status for contact 2's */
  int fails_other;                /* A status for contact 3's */
  bool empty;                     /* A page of none, and more to come */
  uint32_t shift;                 /* Added to its nodes' first digits */
  bool odd;                       /* The first's is in capitals, the last's
                                   * is none of its mesh's */
  int waiting;
  struct pnut_request_s req;
  uint32_t get;                   /* The contact asked for; 0 for the list */
  int lists;
  int gets;
  int row;                        /* Where a row of cases is */

  FAR const cn_step_t *steps;
  int step;
  int turns;                      /* Of this step */
  int64_t since;                  /* When it began, in ms */
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* What the mesh layer is given */

static void cn_nodes(FAR void *arg, FAR const char *mesh,
                     FAR const char (*ids)[PNUT_NODE_ID_MAX], size_t count)
{
  FAR struct cn_s *t = arg;
  int which = strcmp(mesh, MC) == 0 ? 0 : 1;

  assert_true(which == 0 || strcmp(mesh, MT) == 0);
  assert_true(count <= 64);
  t->given[which]++;
  t->count[which] = (int)count;
  if (count > 0)
    {
      memcpy(t->ids[which], ids, count * sizeof(t->ids[which][0]));
    }

  if (t->stops)
    {
      mesh_contacts_stop(&t->contacts);
    }

  if (t->names)
    {
      t->names = false;
      assert_int_equal(mesh_contacts_mesh(&t->contacts, MC), 0);
      assert_int_equal(mesh_contacts_mesh(&t->contacts, MT), 0);
    }
}

/* The mesh's ids as given last, first digits alone: "0a 0b" */

static void cn_has(FAR struct cn_s *t, int which, int given,
                   FAR const char *starts)
{
  char text[64 * 3 + 1] = "";
  int i;

  for (i = 0; i < t->count[which]; i++)
    {
      assert_string_equal(&t->ids[which][i][2], &KEY_A[2]);
      snprintf(&text[strlen(text)], sizeof(text) - strlen(text), "%s%.2s",
               i > 0 ? " " : "", t->ids[which][i]);
    }

  assert_string_equal(text, starts);
  assert_int_equal(t->given[which], given);
}

/* Time enough for a word that must not come */

static bool cn_still(FAR struct cn_s *t)
{
  return t->turns >= CN_STILL;
}

/* The real Contacts */

static void cn_spawn(FAR struct cn_s *t)
{
  t->pid = fork();
  assert_true(t->pid >= 0);
  if (t->pid == 0)
    {
      prctl(PR_SET_PDEATHSIG, SIGKILL);
      execl("/proc/self/exe", "contacts", t->dir, t->store, NULL);
      _exit(127);
    }
}

static void cn_kill(FAR struct cn_s *t)
{
  if (t->pid > 0)
    {
      kill(t->pid, SIGKILL);
      waitpid(t->pid, NULL, 0);
      t->pid = 0;
    }
}

static int cn_program(FAR const char *dir, FAR const char *store)
{
  static struct contacts_s contacts;
  struct pnut_loop_config_s config;
  struct contacts_config_s cconfig;
  FAR struct pnut_loop_s *loop;

  pnut_loop_defaults(&config);
  config.rundir = dir;
  if (pnut_loop_create(&config, &loop) < 0)
    {
      return EXIT_FAILURE;
    }

  memset(&cconfig, 0, sizeof(cconfig));
  cconfig.dir     = store;
  cconfig.country = "48";
  contacts_init(&contacts, &cconfig);
  return pnut_module_add(loop, &contacts.module) < 0 ||
         pnut_loop_run(loop) < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}

/* The owner's changes */

static void cn_put_done(FAR struct pnut_contacts_client_s *client,
                        int status, FAR const pnut_contacts_put_t *out,
                        FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct cn_s *t = arg;

  t->answered++;
  t->status = status;
  if (out != NULL)
    {
      t->put = *out;
    }
}

static void cn_done(FAR struct pnut_contacts_client_s *client, int status,
                    FAR const pnut_contacts_reply_t *out,
                    FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct cn_s *t = arg;

  t->answered++;
  t->status = status;
}

/* A contact with up to two nodes on MeshCore and one on the other mesh; id
 * and revision are 0 for a new one
 */

static void cn_put(FAR struct cn_s *t, uint32_t id, int64_t revision,
                   FAR const char *name, FAR const char *one,
                   FAR const char *two, FAR const char *other)
{
  FAR const char *nodes[3] =
  {
    one, two, other
  };

  pnut_contacts_contact_t in;
  int i;

  memset(&in, 0, sizeof(in));
  in.id        = id;
  in.revision  = revision;
  in.favourite = name[0] == '*';
  strlcpy(in.first, name, sizeof(in.first));
  for (i = 0; i < 3; i++)
    {
      if (nodes[i] != NULL)
        {
          strcpy(in.nodes[in.nodes_count].id, nodes[i]);
          strcpy(in.nodes[in.nodes_count++].mesh, i < 2 ? MC : MT);
        }
    }

  t->asked++;
  assert_int_equal(pnut_contacts_put(&t->owner, &in, 0, cn_put_done, t), 0);
}

static void cn_delete(FAR struct cn_s *t, uint32_t id)
{
  pnut_contacts_delete_request_t in;

  memset(&in, 0, sizeof(in));
  in.id = id;
  t->asked++;
  assert_int_equal(pnut_contacts_delete(&t->owner, &in, 0, cn_done, t), 0);
}

static bool cn_answered(FAR struct cn_s *t)
{
  if (t->answered < t->asked)
    {
      return false;
    }

  assert_int_equal(t->status, PNUT_STATUS_OK);
  return true;
}

static void cn_owner(FAR struct pnut_contacts_client_s *client,
                     bool connected, FAR void *arg)
{
  FAR struct cn_s *t = arg;

  t->up = connected;
}

/* The fake: three contacts with a node each, one call answered at a time */

static void cn_answer(FAR struct cn_s *t)
{
  pnut_contacts_page_t page;
  pnut_contacts_contact_t contact;
  int fails = t->get == 2 && t->fails_one != 0 ? t->fails_one :
              t->get == 3 && t->fails_other != 0 ? t->fails_other : t->fails;
  uint32_t i;

  t->waiting--;
  if (fails != 0)
    {
      pnut_contacts_fail(&t->fake, &t->req, fails, 0, "it fails");
      return;
    }

  if (t->get == 0)
    {
      memset(&page, 0, sizeof(page));
      page.rows_count = t->empty ? 0 : 3;
      page.more       = t->empty;
      for (i = 0; i < page.rows_count; i++)
        {
          page.rows[i].id    = i + 1;
          page.rows[i].nodes = 1;
        }

      pnut_contacts_list_reply(&t->fake, &t->req, PNUT_STATUS_OK, &page);
      return;
    }

  memset(&contact, 0, sizeof(contact));
  contact.id          = t->get;
  contact.nodes_count = 1;
  strcpy(contact.nodes[0].mesh, MC);
  strcpy(contact.nodes[0].id, KEY_A);
  contact.nodes[0].id[1] = (char)('0' + t->get + t->shift);
  if (t->odd && t->get != 2)
    {
      strcpy(contact.nodes[0].id, t->get == 1 ? KEY_D_CAPS : "0123");
    }

  pnut_contacts_get_reply(&t->fake, &t->req, PNUT_STATUS_OK, &contact);
}

static void cn_asked(FAR struct cn_s *t,
                     FAR const struct pnut_request_s *req, uint32_t get)
{
  assert_int_equal(t->waiting, 0);        /* One call at a time */
  t->waiting++;
  t->req = *req;
  t->get = get;
  if (!t->holds)
    {
      cn_answer(t);
    }
}

static void fake_list(FAR struct pnut_contacts_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_contacts_list_request_t *in,
                      FAR void *arg)
{
  FAR struct cn_s *t = arg;

  assert_true(in->nodes);
  assert_int_equal(in->after, 0);
  t->lists++;
  cn_asked(t, req, 0);
}

static void fake_get(FAR struct pnut_contacts_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_contacts_get_request_t *in,
                     FAR void *arg)
{
  FAR struct cn_s *t = arg;

  t->gets++;
  cn_asked(t, req, in->id);
}

static const struct pnut_contacts_handlers_s g_fake =
{
  .list = fake_list,
  .get  = fake_get
};

static void cn_fake(FAR struct cn_s *t, bool serve)
{
  if (serve)
    {
      assert_int_equal(pnut_contacts_serve(t->loop, CONTACTS_SERVICE, 4,
                                           &g_fake, t, &t->fake), 0);
    }
  else
    {
      pnut_contacts_close(&t->fake);
      t->waiting = 0;
    }

  t->serving = serve;
}

static void cn_say(FAR struct cn_s *t, uint32_t contacts, uint32_t calls)
{
  pnut_contacts_change_t msg;

  if (t->topic == NULL)
    {
      assert_int_equal(pnut_contacts_change_advertise(t->loop, &t->topic),
                       0);
    }

  memset(&msg, 0, sizeof(msg));
  msg.contacts = contacts;
  msg.calls    = calls;
  assert_int_equal(pnut_contacts_change_publish(t->topic, &msg), 0);
}

/* The harness */

static void cn_begin(FAR struct cn_s *t)
{
  struct mesh_contacts_config_s config;

  memset(&config, 0, sizeof(config));
  config.service = CONTACTS_SERVICE;
  config.max     = t->max;
  config.nodes   = cn_nodes;
  config.arg     = t;
  config.settle  = CN_SETTLE;
  config.retry   = CN_RETRY;
  assert_int_equal(mesh_contacts_start(&t->contacts, &t->module, &config),
                   0);
}

static int64_t cn_now(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void cn_turn(FAR struct pnut_loop_s *loop,
                    FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct cn_s *t = arg;

  if (t->turns == 0)
    {
      t->since = cn_now();
    }

  if (!t->steps[t->step](t))
    {
      if (++t->turns > 8000 / CN_STEP_MS)
        {
          fail_msg("step %d is not done", t->step);
        }

      return;
    }

  t->turns = 0;
  if (t->steps[++t->step] == NULL)
    {
      pnut_loop_stop(loop, 0);
    }
}

static int cn_start(FAR struct pnut_module_s *module,
                    FAR struct pnut_loop_s *loop)
{
  FAR struct cn_s *t = (FAR struct cn_s *)
    ((FAR char *)module - offsetof(struct cn_s, module));

  assert_int_equal(pnut_contacts_connect(loop, CONTACTS_SERVICE, cn_owner, t,
                                         &t->owner), 0);
  if (!t->alone)
    {
      cn_begin(t);
    }

  assert_int_equal(pnut_timer_start(loop, CN_STEP_MS, CN_STEP_MS, cn_turn, t,
                                    NULL), 0);
  pnut_module_ready(module);
  return 0;
}

static void cn_stop(FAR struct pnut_module_s *module,
                    FAR struct pnut_loop_s *loop)
{
  FAR struct cn_s *t = (FAR struct cn_s *)
    ((FAR char *)module - offsetof(struct cn_s, module));

  mesh_contacts_stop(&t->contacts);
  mesh_contacts_stop(&t->contacts);
  pnut_contacts_disconnect(&t->owner);
  if (t->serving)
    {
      cn_fake(t, false);
    }

  if (t->topic != NULL)
    {
      pnut_topic_unadvertise(t->topic);
      t->topic = NULL;
    }
}

static void cn_run(FAR struct cn_s *t, FAR const cn_step_t *steps)
{
  struct pnut_loop_config_s config;

  pnut_loop_defaults(&config);
  config.rundir = t->dir;
  assert_int_equal(pnut_loop_create(&config, &t->loop), 0);
  t->module.name  = "test";
  t->module.start = cn_start;
  t->module.stop  = cn_stop;
  t->steps        = steps;
  assert_int_equal(pnut_module_add(t->loop, &t->module), 0);
  assert_int_equal(pnut_loop_run(t->loop), 0);
  pnut_loop_destroy(t->loop);
}

static int setup(void **state)
{
  FAR struct cn_s *t = calloc(1, sizeof(*t));

  assert_non_null(t);
  strcpy(t->dir, "/tmp/pnut-cnodes-XXXXXX");
  assert_non_null(mkdtemp(t->dir));
  snprintf(t->store, sizeof(t->store), "%s/store", t->dir);
  t->max = 64;
  *state = t;
  return 0;
}

static int teardown(void **state)
{
  FAR struct cn_s *t = *state;
  char cmd[96];

  cn_kill(t);
  snprintf(cmd, sizeof(cmd), "rm -r %s", t->dir);
  assert_int_equal(system(cmd), 0);
  free(t);
  return 0;
}

/****************************************************************************
 * Name: test_contacts_nodes
 *
 * Description:
 *   With the real Contacts.  A mesh is given its contacts' nodes, each once,
 *   in the form they are kept in, once it is named, and none for one without
 *   any; then whenever they are others: a node given to a contact, taken
 *   from one, a contact deleted.  A change of anything else gives nothing,
 *   nor does a change on one mesh to another.
 *
 ****************************************************************************/

static bool nd_begin(FAR struct cn_s *t)
{
  if (t->turns == 0)
    {
      cn_spawn(t);
    }

  if (!t->up)
    {
      return false;
    }

  assert_int_equal(mesh_contacts_mesh(&t->contacts, MC), 0);
  return true;
}

static bool nd_none(FAR struct cn_s *t)
{
  if (t->given[0] == 0)
    {
      return false;
    }

  cn_has(t, 0, 1, "");
  cn_put(t, 0, 0, "Ada", KEY_A, KEY_D_CAPS, KEY_B);
  cn_put(t, 0, 0, "Ben", NULL, NULL, NULL);
  cn_put(t, 0, 0, "Cleo", KEY_C, KEY_A, NULL);
  return true;
}

static bool nd_three(FAR struct cn_s *t)
{
  if (!cn_answered(t) || t->count[0] < 3)
    {
      return false;
    }

  return true;
}

static bool nd_other(FAR struct cn_s *t)
{
  if (!cn_still(t))
    {
      return false;
    }

  cn_has(t, 0, t->given[0], "0a 0c 0d");
  assert_int_equal(t->given[1], 0);
  t->given[0] = 0;
  assert_int_equal(mesh_contacts_mesh(&t->contacts, MT), 0);
  return true;
}

static bool nd_two_meshes(FAR struct cn_s *t)
{
  if (t->given[1] == 0)
    {
      return false;
    }

  cn_has(t, 1, 1, "0b");
  assert_int_equal(t->given[0], 0);

  /* Cleo's name alone */

  cn_put(t, t->put.id, t->put.revision, "Cloe", KEY_C, KEY_A, NULL);
  return true;
}

static bool nd_name(FAR struct cn_s *t)
{
  if (!cn_still(t) || !cn_answered(t))
    {
      return false;
    }

  assert_int_equal(t->given[0], 0);
  assert_int_equal(t->given[1], 1);

  /* Ada's node on MeshCore is Cleo's too, and Cleo gives hers up */

  cn_put(t, t->put.id, t->put.revision, "Cloe", KEY_A, NULL, NULL);
  return true;
}

static bool nd_taken(FAR struct cn_s *t)
{
  if (t->given[0] == 0 || !cn_answered(t))
    {
      return false;
    }

  cn_has(t, 0, 1, "0a 0d");
  assert_int_equal(t->given[1], 1);
  cn_delete(t, 1);                /* Ada, the first there was */
  return true;
}

static bool nd_deleted(FAR struct cn_s *t)
{
  if (t->given[0] < 2 || t->given[1] < 2 || !cn_answered(t))
    {
      return false;
    }

  cn_has(t, 0, 2, "0a");
  cn_has(t, 1, 2, "");
  cn_delete(t, t->put.id);
  return true;
}

static bool nd_last(FAR struct cn_s *t)
{
  if (t->given[0] < 3)
    {
      return false;
    }

  cn_has(t, 0, 3, "");
  assert_int_equal(mesh_contacts_mesh(&t->contacts, MC), 0);
  return true;
}

static bool nd_again(FAR struct cn_s *t)
{
  return t->given[0] == 4;        /* Named again: the same again */
}

static void test_contacts_nodes(void **state)
{
  static const cn_step_t steps[] =
  {
    nd_begin, nd_none, nd_three, nd_other, nd_two_meshes, nd_name, nd_taken,
    nd_deleted, nd_last, nd_again, cn_still, NULL
  };

  FAR struct cn_s *t = *state;

  cn_run(t, steps);
  assert_int_equal(t->given[0], 4);
  assert_int_equal(t->given[1], 2);
}

/****************************************************************************
 * Name: test_contacts_named_inside
 *
 * Description:
 *   With the real Contacts.  Meshes named from inside, as the nodes of one
 *   are given: a new one gets its nodes, not a word before that there are
 *   none, and the one named again gets the same again.
 *
 ****************************************************************************/

static bool ni_begin(FAR struct cn_s *t)
{
  if (t->turns == 0)
    {
      cn_spawn(t);
    }

  if (!t->up)
    {
      return false;
    }

  cn_put(t, 0, 0, "Ada", KEY_A, NULL, KEY_B);
  return true;
}

static bool ni_name(FAR struct cn_s *t)
{
  if (!cn_answered(t))
    {
      return false;
    }

  t->names = true;
  cn_begin(t);
  assert_int_equal(mesh_contacts_mesh(&t->contacts, MC), 0);
  return true;
}

static bool ni_whole(FAR struct cn_s *t)
{
  if (t->given[1] == 0)
    {
      return false;
    }

  cn_has(t, 1, 1, "0b");
  cn_has(t, 0, 2, "0a");
  return true;
}

static void test_contacts_named_inside(void **state)
{
  static const cn_step_t steps[] =
  {
    ni_begin, ni_name, ni_whole, cn_still, NULL
  };

  FAR struct cn_s *t = *state;

  t->alone = true;
  cn_run(t, steps);
  assert_int_equal(t->given[0], 2);
  assert_int_equal(t->given[1], 1);
}

/****************************************************************************
 * Name: test_contacts_away
 *
 * Description:
 *   Contacts is not there yet: nothing is given, not even that there are
 *   none.  It comes; it is killed: what was given still holds.  It comes
 *   again: nothing new, since nothing changed, and a change is seen as
 *   before, though its counts began anew.
 *
 ****************************************************************************/

static bool aw_named(FAR struct cn_s *t)
{
  assert_int_equal(mesh_contacts_mesh(&t->contacts, MC), 0);
  return true;
}

static bool aw_nothing(FAR struct cn_s *t)
{
  if (!cn_still(t))
    {
      return false;
    }

  /* Nor is it tried in vain meanwhile */

  assert_int_equal(t->given[0], 0);
  assert_null(t->contacts.timer);
  assert_false(t->contacts.failing);
  cn_spawn(t);
  return true;
}

static bool aw_came(FAR struct cn_s *t)
{
  if (!t->up || t->given[0] == 0)
    {
      return false;
    }

  cn_has(t, 0, 1, "");
  cn_put(t, 0, 0, "Ada", KEY_A, NULL, NULL);
  return true;
}

static bool aw_given(FAR struct cn_s *t)
{
  if (!cn_answered(t) || t->given[0] < 2)
    {
      return false;
    }

  cn_has(t, 0, 2, "0a");
  cn_kill(t);
  return true;
}

static bool aw_killed(FAR struct cn_s *t)
{
  if (!cn_still(t))
    {
      return false;
    }

  assert_false(t->up);
  assert_int_equal(t->given[0], 2);
  cn_spawn(t);
  return true;
}

static bool aw_back(FAR struct cn_s *t)
{
  return t->up;
}

static bool aw_same(FAR struct cn_s *t)
{
  if (!cn_still(t))
    {
      return false;
    }

  assert_int_equal(t->given[0], 2);
  cn_put(t, 0, 0, "Ben", KEY_B, NULL, NULL);
  return true;
}

static bool aw_changed(FAR struct cn_s *t)
{
  if (!cn_answered(t) || t->given[0] < 3)
    {
      return false;
    }

  cn_has(t, 0, 3, "0a 0b");
  return true;
}

static void test_contacts_away(void **state)
{
  static const cn_step_t steps[] =
  {
    aw_named, aw_nothing, aw_came, aw_given, aw_killed, aw_back, aw_same,
    aw_changed, NULL
  };

  cn_run(*state, steps);
}

/****************************************************************************
 * Name: test_contacts_many
 *
 * Description:
 *   More contacts than a page has, more favourites too, and more nodes than
 *   the mesh's table has room for: the first by Contacts' order, favourites
 *   before all, however late they were added.  With room for all, all.
 *
 ****************************************************************************/

static bool mn_put(FAR struct cn_s *t)
{
  char name[16];
  char id[PNUT_NODE_ID_MAX + 8];
  int n;

  if (!t->up || !cn_answered(t))
    {
      return false;
    }

  if (t->asked < 40)
    {
      n = 39 - t->asked;
      snprintf(name, sizeof(name), "%sN%02d", n < 20 ? "*" : "", n);
      snprintf(id, sizeof(id), "%02x" TAIL, n > 0 ? n : 0xff);

      cn_put(t, 0, 0, name, id, NULL, NULL);
      return false;
    }

  cn_begin(t);
  assert_int_equal(mesh_contacts_mesh(&t->contacts, MC), 0);
  return true;
}

static bool mn_spawn(FAR struct cn_s *t)
{
  cn_spawn(t);
  t->status = PNUT_STATUS_OK;
  return true;
}

static bool mn_first(FAR struct cn_s *t)
{
  if (t->given[0] == 0)
    {
      return false;
    }

  cn_has(t, 0, 1, "01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f 10 11 12 13 "
                  "ff");
  mesh_contacts_stop(&t->contacts);
  t->max = 40;
  cn_begin(t);
  assert_int_equal(mesh_contacts_mesh(&t->contacts, MC), 0);
  return true;
}

static bool mn_all(FAR struct cn_s *t)
{
  if (t->given[0] == 1)
    {
      return false;
    }

  assert_int_equal(t->count[0], 40);
  assert_string_equal(t->ids[0][38], "27" TAIL);
  assert_string_equal(t->ids[0][39], "ff" TAIL);
  return true;
}

static void test_contacts_many(void **state)
{
  static const cn_step_t steps[] =
  {
    mn_spawn, mn_put, mn_first, mn_all, NULL
  };

  FAR struct cn_s *t = *state;

  t->alone = true;
  t->max   = 20;
  cn_run(t, steps);
}

/****************************************************************************
 * Name: test_contacts_damaged
 *
 * Description:
 *   A contact's file is damaged under Contacts, which still lists it.  The
 *   nodes given last hold while it is tried again; then the others' are
 *   given without it, a new one among them, and it is not tried for ever.
 *
 ****************************************************************************/

static void dm_damage(FAR struct cn_s *t, uint32_t id)
{
  char path[600];
  struct dirent *de;
  DIR *d;
  int fd;

  snprintf(path, sizeof(path), "%s/%02u", t->store, (unsigned)(id & 0x0f));
  d = opendir(path);
  assert_non_null(d);
  while ((de = readdir(d)) != NULL)
    {
      if (strtoul(de->d_name, NULL, 10) == id && de->d_name[0] != '.')
        {
          snprintf(path, sizeof(path), "%s/%02u/%s", t->store,
                   (unsigned)(id & 0x0f), de->d_name);
          break;
        }
    }

  assert_non_null(de);
  closedir(d);
  fd = open(path, O_WRONLY);
  assert_true(fd >= 0);
  assert_int_equal(pwrite(fd, "\xff\xff\xff\xff", 4, 0), 4);
  close(fd);
}

static bool dm_two(FAR struct cn_s *t)
{
  if (!t->up || t->given[0] == 0)
    {
      return false;
    }

  cn_put(t, 0, 0, "Ada", KEY_A, NULL, NULL);
  cn_put(t, 0, 0, "Ben", KEY_B, NULL, NULL);
  return true;
}

static bool dm_given(FAR struct cn_s *t)
{
  if (!cn_answered(t) || t->count[0] < 2)
    {
      return false;
    }

  cn_has(t, 0, t->given[0], "0a 0b");
  t->given[0] = 0;
  dm_damage(t, 1);
  cn_put(t, 0, 0, "Cleo", KEY_C, NULL, NULL);
  return true;
}

static bool dm_tries(FAR struct cn_s *t)
{
  if (!cn_answered(t) || t->contacts.tries < 2)
    {
      return false;
    }

  assert_int_equal(t->given[0], 0);
  return true;
}

static bool dm_without(FAR struct cn_s *t)
{
  if (t->given[0] == 0)
    {
      return false;
    }

  cn_has(t, 0, 1, "0b 0c");
  return true;
}

static bool dm_over(FAR struct cn_s *t)
{
  if (!cn_still(t))
    {
      return false;
    }

  assert_null(t->contacts.timer);
  assert_false(t->contacts.reading);
  assert_int_equal(t->given[0], 1);
  return true;
}

static void test_contacts_damaged(void **state)
{
  static const cn_step_t steps[] =
  {
    nd_begin, dm_two, dm_given, dm_tries, dm_without, dm_over, NULL
  };

  cn_run(*state, steps);
}

/****************************************************************************
 * Name: test_contacts_calls
 *
 * Description:
 *   With a fake Contacts, which checks that it is asked one thing at a time.
 *   A contact that changes while they are read: read from the beginning, and
 *   given once, as it is in the end.  Several changes in a row are read
 *   once; the calls' count and the same count again are none.  A contact
 *   deleted between the list and its own reading is left out, and so is an
 *   id that is none of its mesh's.
 *
 ****************************************************************************/

static bool cl_begin(FAR struct cn_s *t)
{
  t->holds = true;
  cn_fake(t, true);
  assert_int_equal(mesh_contacts_mesh(&t->contacts, MC), 0);
  return true;
}

static bool cl_list(FAR struct cn_s *t)
{
  if (t->waiting == 0)
    {
      return false;
    }

  assert_int_equal(t->lists, 1);
  cn_answer(t);
  return true;
}

static bool cl_get(FAR struct cn_s *t)
{
  if (t->waiting == 0)
    {
      return false;
    }

  assert_int_equal(t->get, 1);
  t->shift = 3;
  cn_say(t, 7, 1);
  return true;
}

static bool cl_changed(FAR struct cn_s *t)
{
  if (!t->contacts.again)
    {
      return false;
    }

  cn_say(t, 8, 1);
  cn_answer(t);
  t->holds = false;
  return true;
}

static bool cl_given(FAR struct cn_s *t)
{
  if (t->given[0] == 0)
    {
      return false;
    }

  cn_has(t, 0, 1, "04 05 06");
  assert_int_equal(t->lists, 2);
  assert_int_equal(t->gets, 4);
  t->lists = 0;
  t->shift = 4;
  cn_say(t, 9, 1);
  cn_say(t, 10, 1);
  return true;
}

static bool cl_once(FAR struct cn_s *t)
{
  if (!cn_still(t))
    {
      return false;
    }

  cn_has(t, 0, 2, "05 06 07");
  assert_int_equal(t->lists, 1);
  cn_say(t, 10, 2);
  cn_say(t, 10, 2);
  return true;
}

static bool cl_none(FAR struct cn_s *t)
{
  if (!cn_still(t))
    {
      return false;
    }

  assert_int_equal(t->lists, 1);
  t->fails_one = PNUT_STATUS_NOTFOUND;
  cn_say(t, 1, 1);                /* Its counts began anew */
  return true;
}

static bool cl_deleted(FAR struct cn_s *t)
{
  if (!cn_still(t))
    {
      return false;
    }

  cn_has(t, 0, 3, "05 07");
  assert_int_equal(t->lists, 2);
  t->fails_one = 0;
  t->odd       = true;
  cn_say(t, 2, 1);
  return true;
}

static bool cl_odd(FAR struct cn_s *t)
{
  if (!cn_still(t))
    {
      return false;
    }

  cn_has(t, 0, 4, "06 0d");
  return true;
}

static void test_contacts_calls(void **state)
{
  static const cn_step_t steps[] =
  {
    cl_begin, cl_list, cl_get, cl_changed, cl_given, cl_once, cl_none,
    cl_deleted, cl_odd, NULL
  };

  cn_run(*state, steps);
}

/****************************************************************************
 * Name: test_contacts_fails
 *
 * Description:
 *   A fake Contacts that is busy, does not know who asks, or refuses: asked
 *   again, later each time, and nothing is given.  It comes back with
 *   others, without a word on the topic: they are read as it is there.  A
 *   contact that fails to be read for a moment only is waited for.
 *
 ****************************************************************************/

static bool fa_begin(FAR struct cn_s *t)
{
  t->fails = PNUT_STATUS_BUSY;
  cn_fake(t, true);
  assert_int_equal(mesh_contacts_mesh(&t->contacts, MC), 0);
  return true;
}

static bool fa_waits(FAR struct cn_s *t)
{
  /* At 0, 40, 120 and 280 ms, were it asked at once */

  if (t->lists < 4)
    {
      return false;
    }

  assert_true(cn_now() - t->since >= 250);
  assert_int_equal(t->given[0], 0);
  assert_int_equal(t->gets, 0);
  assert_true(t->contacts.wait > 8 * CN_RETRY);
  cn_fake(t, false);
  return true;
}

static bool fa_anew(FAR struct cn_s *t)
{
  if (t->contacts.connected)
    {
      return false;
    }

  t->holds = true;
  t->lists = 0;
  cn_fake(t, true);
  return true;
}

/* It is there again: the waits begin anew.  Then the second contact cannot
 * be read, after the first gave a node that it has no more the next time.
 */

static bool fa_there(FAR struct cn_s *t)
{
  if (t->waiting == 0)
    {
      return false;
    }

  assert_int_equal(t->lists, 1);
  assert_int_equal(t->contacts.wait, CN_RETRY);
  t->fails     = 0;
  t->fails_one = PNUT_STATUS_UNAVAILABLE;
  t->shift     = 5;
  t->holds     = false;
  cn_answer(t);
  return true;
}

static bool fa_one(FAR struct cn_s *t)
{
  if (t->gets < 2)
    {
      return false;
    }

  assert_int_equal(t->given[0], 0);
  assert_int_equal(t->gets, 2);   /* The third is not asked for any more */
  t->fails_one = 0;
  t->shift     = 0;
  return true;
}

static bool fa_given(FAR struct cn_s *t)
{
  if (t->given[0] == 0)
    {
      return false;
    }

  cn_has(t, 0, 1, "01 02 03");
  assert_false(t->contacts.failing);
  assert_int_equal(t->contacts.wait, CN_RETRY);
  t->holds = true;
  cn_say(t, 5, 0);
  return true;
}

static bool fa_goes(FAR struct cn_s *t)
{
  if (t->waiting == 0)
    {
      return false;
    }

  cn_fake(t, false);              /* With a call unanswered */
  return true;
}

static bool fa_back(FAR struct cn_s *t)
{
  if (!cn_still(t))
    {
      return false;
    }

  assert_int_equal(t->given[0], 1);
  t->holds = false;
  t->shift = 1;
  cn_fake(t, true);
  return true;
}

static bool fa_others(FAR struct cn_s *t)
{
  if (t->given[0] == 1)
    {
      return false;
    }

  cn_has(t, 0, 2, "02 03 04");
  t->fails_one = PNUT_STATUS_INTERNAL;
  t->shift     = 2;
  cn_say(t, 6, 0);
  return true;
}

static bool fa_moment(FAR struct cn_s *t)
{
  if (t->contacts.tries == 0)
    {
      return false;
    }

  assert_int_equal(t->given[0], 2);
  t->fails_one = 0;
  return true;
}

static bool fa_whole(FAR struct cn_s *t)
{
  if (t->given[0] == 2)
    {
      return false;
    }

  cn_has(t, 0, 3, "03 04 05");
  assert_int_equal(t->contacts.missing, 0);
  assert_int_equal(t->contacts.tries, 0);
  return true;
}

static void test_contacts_fails(void **state)
{
  static const cn_step_t steps[] =
  {
    fa_begin, fa_waits, fa_anew, fa_there, fa_one, fa_given, fa_goes,
    fa_back, fa_others, fa_moment, fa_whole, NULL
  };

  cn_run(*state, steps);
}

/****************************************************************************
 * Name: test_contacts_without
 *
 * Description:
 *   A fake Contacts with a contact that cannot be read, and stays so.  Once
 *   the others' nodes were given without it, the next change is read once,
 *   not tried again as if the flash had failed.  Another one that cannot be
 *   read is new: that is tried again.  And once all could be read, the first
 *   is as well.
 *
 ****************************************************************************/

static bool wo_begin(FAR struct cn_s *t)
{
  t->fails_one = PNUT_STATUS_INTERNAL;
  cn_fake(t, true);
  assert_int_equal(mesh_contacts_mesh(&t->contacts, MC), 0);
  return true;
}

static bool wo_first(FAR struct cn_s *t)
{
  if (t->given[0] < 1)
    {
      return false;
    }

  cn_has(t, 0, 1, "01 03");
  assert_int_equal(t->lists, 5);
  t->lists = 0;
  t->shift = 1;
  cn_say(t, 1, 0);
  return true;
}

static bool wo_change(FAR struct cn_s *t)
{
  if (t->given[0] < 2)
    {
      return false;
    }

  cn_has(t, 0, 2, "02 04");
  assert_int_equal(t->lists, 1);
  t->lists       = 0;
  t->shift       = 2;
  t->fails_other = PNUT_STATUS_INTERNAL;
  cn_say(t, 2, 0);
  return true;
}

static bool wo_other(FAR struct cn_s *t)
{
  if (t->given[0] < 3)
    {
      return false;
    }

  cn_has(t, 0, 3, "03");
  assert_int_equal(t->lists, 5);
  t->lists       = 0;
  t->fails_one   = 0;
  t->fails_other = 0;
  cn_say(t, 3, 0);
  return true;
}

static bool wo_whole(FAR struct cn_s *t)
{
  if (t->given[0] < 4)
    {
      return false;
    }

  cn_has(t, 0, 4, "03 04 05");
  assert_int_equal(t->lists, 1);
  t->lists     = 0;
  t->fails_one = PNUT_STATUS_INTERNAL;
  cn_say(t, 4, 0);
  return true;
}

static bool wo_again(FAR struct cn_s *t)
{
  if (t->given[0] < 5)
    {
      return false;
    }

  cn_has(t, 0, 5, "03 05");
  assert_int_equal(t->lists, 5);
  return true;
}

static void test_contacts_without(void **state)
{
  static const cn_step_t steps[] =
  {
    wo_begin, wo_first, wo_change, wo_other, wo_whole, wo_again, NULL
  };

  cn_run(*state, steps);
}

/****************************************************************************
 * Name: test_contacts_refused
 *
 * Description:
 *   A contact that Contacts does not give because it is busy, away, slow or
 *   does not permit it is none that cannot be read: nothing is ever given
 *   without it, however often it is tried, and the ones after it are not
 *   asked for.
 *
 ****************************************************************************/

static bool rf_next(FAR struct cn_s *t)
{
  static const int why[] =
  {
    PNUT_STATUS_BUSY, PNUT_STATUS_UNAVAILABLE, PNUT_STATUS_TIMEOUT,
    PNUT_STATUS_DENIED
  };

  if (!t->serving)
    {
      cn_fake(t, true);
      t->fails_one = why[0];
      assert_int_equal(mesh_contacts_mesh(&t->contacts, MC), 0);
    }

  /* Each three times, with the change that begins the first of them */

  if (t->lists < 3 || t->gets < 6)
    {
      return false;
    }

  assert_int_equal(t->gets, 6);
  assert_int_equal(t->given[0], 0);
  assert_int_equal(t->contacts.tries, 0);
  t->lists = 0;
  t->gets  = 0;
  if (++t->row == (int)(sizeof(why) / sizeof(why[0])))
    {
      return true;
    }

  t->fails_one     = why[t->row];
  t->contacts.wait = CN_RETRY;
  cn_say(t, t->row, 0);
  return false;
}

static void test_contacts_refused(void **state)
{
  static const cn_step_t steps[] =
  {
    rf_next, NULL
  };

  cn_run(*state, steps);
}

/****************************************************************************
 * Name: test_contacts_empty
 *
 * Description:
 *   A page of none that says there are more: the end, and not asked for ever
 *   after the same one.
 *
 ****************************************************************************/

static bool em_begin(FAR struct cn_s *t)
{
  t->empty = true;
  cn_fake(t, true);
  assert_int_equal(mesh_contacts_mesh(&t->contacts, MC), 0);
  return true;
}

static bool em_given(FAR struct cn_s *t)
{
  if (!cn_still(t))
    {
      return false;
    }

  cn_has(t, 0, 1, "");
  assert_int_equal(t->lists, 1);
  return true;
}

static void test_contacts_empty(void **state)
{
  static const cn_step_t steps[] =
  {
    em_begin, em_given, NULL
  };

  cn_run(*state, steps);
}

/****************************************************************************
 * Name: test_contacts_stopped
 *
 * Description:
 *   No mesh named: Contacts is not asked.  Names that are none, and one more
 *   than there is room for.  Stopped from inside, as the nodes are given:
 *   nothing more is given, asked or taken.
 *
 ****************************************************************************/

static bool sp_begin(FAR struct cn_s *t)
{
  char long_name[PNUT_NODE_MESH_MAX + 1];

  if (t->turns == 0)
    {
      cn_fake(t, true);
    }

  if (!cn_still(t))
    {
      return false;
    }

  assert_true(t->contacts.connected);
  assert_int_equal(t->lists, 0);

  memset(long_name, 'a', sizeof(long_name));
  long_name[PNUT_NODE_MESH_MAX] = '\0';
  assert_int_equal(mesh_contacts_mesh(&t->contacts, long_name), -EINVAL);
  assert_int_equal(mesh_contacts_mesh(&t->contacts, ""), -EINVAL);
  t->stops = true;
  assert_int_equal(mesh_contacts_mesh(&t->contacts, MC), 0);
  assert_int_equal(mesh_contacts_mesh(&t->contacts, MT), 0);
  return true;
}

static bool sp_stopped(FAR struct cn_s *t)
{
  if (t->given[0] == 0)
    {
      return false;
    }

  assert_int_equal(mesh_contacts_mesh(&t->contacts, MC), -EAGAIN);
  t->lists = 0;
  cn_say(t, 9, 9);
  return true;
}

static bool sp_silent(FAR struct cn_s *t)
{
  int i;
  char name[32];

  if (!cn_still(t))
    {
      return false;
    }

  assert_int_equal(t->lists, 0);
  assert_int_equal(t->given[0], 1);
  assert_int_equal(t->given[1], 0);
  assert_int_not_equal(t->contacts.seq, 9);

  /* And with a reading planned */

  cn_begin(t);
  assert_int_equal(mesh_contacts_mesh(&t->contacts, MC), 0);
  assert_non_null(t->contacts.timer);
  mesh_contacts_stop(&t->contacts);
  assert_null(t->contacts.timer);

  cn_begin(t);
  for (i = 0; i < MESH_CONTACTS_MESHES; i++)
    {
      snprintf(name, sizeof(name), "org.example.mesh%d", i);
      assert_int_equal(mesh_contacts_mesh(&t->contacts, name), 0);
    }

  assert_int_equal(mesh_contacts_mesh(&t->contacts, MC), -ENOSPC);
  assert_int_equal(mesh_contacts_mesh(&t->contacts, name), 0);
  return true;
}

static void test_contacts_stopped(void **state)
{
  static const cn_step_t steps[] =
  {
    sp_begin, sp_stopped, sp_silent, NULL
  };

  cn_run(*state, steps);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

#define CN_TEST(name) cmocka_unit_test_setup_teardown(name, setup, teardown)

int main(int argc, FAR char *argv[])
{
  const struct CMUnitTest tests[] =
  {
    CN_TEST(test_contacts_nodes),
    CN_TEST(test_contacts_named_inside),
    CN_TEST(test_contacts_away),
    CN_TEST(test_contacts_many),
    CN_TEST(test_contacts_damaged),
    CN_TEST(test_contacts_calls),
    CN_TEST(test_contacts_fails),
    CN_TEST(test_contacts_without),
    CN_TEST(test_contacts_refused),
    CN_TEST(test_contacts_empty),
    CN_TEST(test_contacts_stopped),
  };

  if (argc == 3)
    {
      return cn_program(argv[1], argv[2]);
    }

  return cmocka_run_group_tests_name("mesh_contacts", tests, NULL, NULL);
}
