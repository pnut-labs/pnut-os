/****************************************************************************
 * pnut-os/tests/unit/test_states.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/msg.h>
#include <pnut/timer.h>

#include "programs.h"
#include "states.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FAKE_CLIENTS  4
#define FAKE_SERVICES 8
#define CHECK_MS      10
#define GIVEUP_MS     3000

/* Two services of NxInit's longest name, 63 bytes: reverse-DNS ids */

#define LONG_LISTED "org.example.applications." \
                    "a-long-reverse-dns-id.listed-from-boot"
#define LONG_LATE   "org.example.applications." \
                    "a-long-reverse-dns-id.started-as-later"

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A stand-in for NxInit's control socket, on a thread of its own: the
 * module asks it "who" while the loop waits
 */

struct fake_service_s
{
  char name[64];
  char state[16];
  int pid;
};

struct fake_s
{
  pthread_t thread;
  pthread_mutex_t lock;
  int listener;
  int wake[2];
  int clients[FAKE_CLIENTS];
  char in[FAKE_CLIENTS][128];
  size_t len[FAKE_CLIENTS];
  bool watching[FAKE_CLIENTS];
  struct fake_service_s table[FAKE_SERVICES];
  int ntable;
  int asks;                             /* "who" commands */
  char last[128];                       /* The last start or stop */
  char stops[128];                      /* Every stop, ';' after each */
  bool silent;                          /* Leaves "who" unanswered */
  bool broken;                          /* A write failed */
  bool hold;                            /* Leaves "state" unanswered */
  int held;                             /* The client it left, or -1 */
  int accepts;                          /* Clients taken */
};

struct fixture_s
{
  char dir[64];
  char path[96];
  char programs[96];
  struct fake_s fake;
  FAR struct pnut_loop_s *loop;
  struct states_s states;
  uint32_t elapsed;
  CODE bool (*until)(FAR struct fixture_s *f);
  CODE void (*then)(FAR struct fixture_s *f);
  bool done;

  /* What the steps saw, kept before the loop stops and the module frees
   * its table
   */

  bool ready;
  uint8_t nservices;
  struct states_service_s services[4];
  uint32_t seq;
  bool runs[2];
  char who[8][64];
  int rets[8];
  int asks[8];
  bool answered;
  FAR struct call_s *call;
  CODE void (*after)(FAR struct fixture_s *f);
  struct pnut_services_client_s client;
  int readies;                    /* config.ready told */
  uint32_t told_at;               /* now_ms(), at its first tell */
  uint32_t mark;                  /* now_ms(), at a step */
  int mark2;
  int accepts;                    /* The fake's clients taken, at a step */
  int socks[2];                   /* Connections to Service states */

  /* A new list's lines, then the state and task of the watch's line about
   * "late" after it (NULL: none)
   */

  FAR const char *list;
  FAR const char *next;
  int next_pid;

  /* NxInit's older lines about "late", unread when Who finds its task;
   * the step once they are read
   */

  FAR const char *older;
  CODE void (*later)(FAR struct fixture_s *f);

  /* The state and task of a line about "late" published before the watch
   * is lost
   */

  FAR const char *told;
  int told_pid;

  /* The services topic, for a test that reads it: the first messages,
   * and how many came
   */

  struct pnut_service_change_reader_s reader;
  bool reading;
  pnut_service_change_t seen[8];
  int nseen;
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The fake NxInit */

/* On the fake's thread, where cmocka cannot fail a test: a write that
 * fails is noted, and the test checks the note
 */

static void fake_send(FAR struct fake_s *fake, int fd,
                      FAR const char *line)
{
  if (fd >= 0 && write(fd, line, strlen(line)) != (ssize_t)strlen(line))
    {
      fake->broken = true;
    }
}

static FAR struct fake_service_s *fake_find(FAR struct fake_s *fake,
                                            FAR const char *name)
{
  int i;

  for (i = 0; i < fake->ntable; i++)
    {
      if (strcmp(fake->table[i].name, name) == 0)
        {
          return &fake->table[i];
        }
    }

  return NULL;
}

static void fake_set(FAR struct fake_s *fake, FAR const char *name,
                     FAR const char *state, int pid, bool event)
{
  FAR struct fake_service_s *service;
  char line[128];
  int i;

  pthread_mutex_lock(&fake->lock);

  service = fake_find(fake, name);
  if (service == NULL)
    {
      assert_true(fake->ntable < FAKE_SERVICES);
      service = &fake->table[fake->ntable++];
      strlcpy(service->name, name, sizeof(service->name));
    }

  strlcpy(service->state, state, sizeof(service->state));
  service->pid = pid;

  if (event)
    {
      snprintf(line, sizeof(line), "event %s %s %d\n", name, state, pid);
      for (i = 0; i < FAKE_CLIENTS; i++)
        {
          if (fake->watching[i])
            {
              fake_send(fake, fake->clients[i], line);
            }
        }
    }

  pthread_mutex_unlock(&fake->lock);
}

static void fake_list(FAR struct fake_s *fake, int fd)
{
  char out[128];
  int j;

  snprintf(out, sizeof(out), "ok %d\n", fake->ntable);
  fake_send(fake, fd, out);
  for (j = 0; j < fake->ntable; j++)
    {
      snprintf(out, sizeof(out), "%s %s %d\n", fake->table[j].name,
               fake->table[j].state, fake->table[j].pid);
      fake_send(fake, fd, out);
    }
}

static void fake_line(FAR struct fake_s *fake, int i, FAR char *line)
{
  FAR struct fake_service_s *service;
  char out[128];
  int fd = fake->clients[i];
  int pid;
  int j;

  if (strcmp(line, "watch") == 0)
    {
      fake->watching[i] = true;
      fake_send(fake, fd, "ok\n");
    }
  else if (strcmp(line, "state") == 0)
    {
      if (fake->hold)
        {
          fake->held = i;
          return;
        }

      fake_list(fake, fd);
    }
  else if (sscanf(line, "who %d", &pid) == 1)
    {
      fake->asks++;
      if (fake->silent)
        {
          return;
        }

      for (j = 0; j < fake->ntable; j++)
        {
          if (fake->table[j].pid == pid && pid != 0)
            {
              break;
            }
        }

      if (j < fake->ntable)
        {
          snprintf(out, sizeof(out), "ok %s\n", fake->table[j].name);
          fake_send(fake, fd, out);
        }
      else
        {
          fake_send(fake, fd, "error 3 no such task\n");
        }
    }
  else if (strncmp(line, "start ", 6) == 0 || strncmp(line, "stop ", 5) == 0)
    {
      strlcpy(fake->last, line, sizeof(fake->last));
      if (strncmp(line, "stop ", 5) == 0)
        {
          strlcat(fake->stops, line, sizeof(fake->stops));
          strlcat(fake->stops, ";", sizeof(fake->stops));
        }

      service = fake_find(fake, strchr(line, ' ') + 1);
      fake_send(fake, fd, service != NULL ? "ok\n" :
                                            "error 2 no such service\n");
    }
  else
    {
      fake_send(fake, fd, "error 22 unknown command\n");
    }
}

static void fake_close(FAR struct fake_s *fake, int i)
{
  if (fake->held == i)
    {
      fake->held = -1;
    }

  close(fake->clients[i]);
  fake->clients[i]  = -1;
  fake->watching[i] = false;
  fake->len[i]      = 0;
}

static FAR void *fake_main(FAR void *arg)
{
  FAR struct fake_s *fake = arg;
  struct pollfd pfds[2 + FAKE_CLIENTS];
  FAR char *nl;
  ssize_t n;
  char c;
  int fd;
  int i;

  for (; ; )
    {
      pfds[0].fd     = fake->wake[0];
      pfds[0].events = POLLIN;
      pfds[1].fd     = fake->listener;
      pfds[1].events = POLLIN;
      for (i = 0; i < FAKE_CLIENTS; i++)
        {
          pfds[2 + i].fd     = fake->clients[i];
          pfds[2 + i].events = POLLIN;
        }

      if (poll(pfds, 2 + FAKE_CLIENTS, -1) < 0)
        {
          continue;
        }

      /* 'q' ends the thread; 'k' lets every client go, as an NxInit
       * that restarts would
       */

      if (pfds[0].revents != 0)
        {
          if (read(fake->wake[0], &c, 1) != 1 || c != 'k')
            {
              return NULL;
            }

          pthread_mutex_lock(&fake->lock);
          for (i = 0; i < FAKE_CLIENTS; i++)
            {
              if (fake->clients[i] >= 0)
                {
                  fake_close(fake, i);
                }
            }

          pthread_mutex_unlock(&fake->lock);
          continue;
        }

      pthread_mutex_lock(&fake->lock);

      if (pfds[1].revents & POLLIN)
        {
          fd = accept(fake->listener, NULL, NULL);
          if (fd >= 0)
            {
              fake->accepts++;
            }

          for (i = 0; fd >= 0 && i < FAKE_CLIENTS; i++)
            {
              if (fake->clients[i] < 0)
                {
                  fake->clients[i] = fd;
                  fake_send(fake, fd, "nxinit 1\n");
                  fd = -1;
                }
            }

          if (fd >= 0)
            {
              fake_send(fake, fd, "error 16 too many clients\n");
              close(fd);
            }
        }

      for (i = 0; i < FAKE_CLIENTS; i++)
        {
          if (fake->clients[i] < 0 || pfds[2 + i].revents == 0)
            {
              continue;
            }

          n = read(fake->clients[i], fake->in[i] + fake->len[i],
                   sizeof(fake->in[i]) - fake->len[i]);
          if (n <= 0)
            {
              fake_close(fake, i);
              continue;
            }

          fake->len[i] += n;
          while ((nl = memchr(fake->in[i], '\n', fake->len[i])) != NULL)
            {
              *nl = '\0';
              fake_line(fake, i, fake->in[i]);
              fake->len[i] -= nl + 1 - fake->in[i];
              memmove(fake->in[i], nl + 1, fake->len[i]);
            }
        }

      pthread_mutex_unlock(&fake->lock);
    }
}

static void fake_start(FAR struct fake_s *fake, FAR const char *path)
{
  struct sockaddr_un addr;
  int i;

  fake->listener = socket(AF_UNIX, SOCK_STREAM, 0);
  assert_true(fake->listener >= 0);

  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  strlcpy(addr.sun_path, path, sizeof(addr.sun_path));
  unlink(path);
  assert_int_equal(bind(fake->listener, (FAR struct sockaddr *)&addr,
                        sizeof(addr)), 0);
  assert_int_equal(listen(fake->listener, 4), 0);
  assert_int_equal(pipe(fake->wake), 0);

  for (i = 0; i < FAKE_CLIENTS; i++)
    {
      fake->clients[i] = -1;
    }

  fake->held = -1;
  pthread_mutex_init(&fake->lock, NULL);
  assert_int_equal(pthread_create(&fake->thread, NULL, fake_main, fake),
                   0);
}

static void fake_stop(FAR struct fake_s *fake)
{
  int i;

  assert_int_equal(write(fake->wake[1], "q", 1), 1);
  pthread_join(fake->thread, NULL);

  for (i = 0; i < FAKE_CLIENTS; i++)
    {
      if (fake->clients[i] >= 0)
        {
          close(fake->clients[i]);
        }
    }

  close(fake->listener);
  close(fake->wake[0]);
  close(fake->wake[1]);
  pthread_mutex_destroy(&fake->lock);
}

static int fake_asks(FAR struct fake_s *fake)
{
  int asks;

  pthread_mutex_lock(&fake->lock);
  asks = fake->asks;
  pthread_mutex_unlock(&fake->lock);
  return asks;
}

/* The program: a loop with the module, run step by step */

static void check(FAR struct pnut_loop_s *loop,
                  FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct fixture_s *f = arg;

  f->elapsed += CHECK_MS;
  if (f->elapsed >= GIVEUP_MS)
    {
      pnut_loop_stop(loop, -ETIMEDOUT);
      return;
    }

  if (f->until != NULL && f->until(f))
    {
      f->until = NULL;
      if (f->then != NULL)
        {
          f->then(f);
        }
      else
        {
          f->ready     = f->states.module.ready;
          f->nservices = f->states.nservices;
          f->seq       = f->states.seq;
          memcpy(f->services, f->states.services,
                 (f->nservices < 4 ? f->nservices : 4) *
                 sizeof(f->services[0]));
          f->done = true;
          pnut_loop_stop(loop, 0);
        }
    }
}

/* Each task's parent, for states_origin(): a command typed in the
 * console (30); one typed in a shell adb's daemon started (41, in 40); a
 * chain longer than the lookup goes (50 to 54); a task without a parent
 * (60); one whose parent cannot be told (70)
 */

static pid_t fake_parent(pid_t pid)
{
  static const pid_t parents[][2] =
    {
      { 30, 7 },
      { 41, 40 },
      { 40, 20 },
      { 50, 51 },
      { 51, 52 },
      { 52, 53 },
      { 53, 54 },
      { 54, 7 },
      { 60, 0 },
    };

  size_t i;

  for (i = 0; i < sizeof(parents) / sizeof(parents[0]); i++)
    {
      if (parents[i][0] == pid)
        {
          return parents[i][1];
        }
    }

  return -1;
}

/* The services topic's directory on the computer, with the latest message
 * in it, which a reader would get first in the next test (on NuttX the
 * topic keeps it: topic_seen leaves it out)
 */

static void topic_clean(FAR struct fixture_s *f)
{
  char path[128];

  snprintf(path, sizeof(path), "%s/topic.services/last", f->dir);
  unlink(path);
  snprintf(path, sizeof(path), "%s/topic.services", f->dir);
  rmdir(path);
}

static void fixture_setup(FAR struct fixture_s *f, FAR const char *table)
{
  struct pnut_loop_config_s config;
  struct states_config_s sconfig;
  int fd;

  memset(f, 0, sizeof(*f));
  memset(&sconfig, 0, sizeof(sconfig));

  /* On NuttX the directory is only a prefix of the sockets' names */

  snprintf(f->dir, sizeof(f->dir), "/tmp/pnut-states-%d", getpid());
  mkdir(f->dir, 0700);
  topic_clean(f);
  snprintf(f->path, sizeof(f->path), "%s/nxinit", f->dir);
  snprintf(f->programs, sizeof(f->programs), "/tmp/pnut-programs-%d",
           getpid());

  fd = open(f->programs, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  assert_true(fd >= 0);
  assert_int_equal(write(fd, table, strlen(table)), strlen(table));
  close(fd);

  fake_start(&f->fake, f->path);

  pnut_loop_defaults(&config);
  config.rundir  = f->dir;
  config.initctl = NULL;
  assert_int_equal(pnut_loop_create(&config, &f->loop), 0);

  sconfig.initctl  = f->path;
  sconfig.programs = f->programs;
  sconfig.services = 8;
  sconfig.parent   = fake_parent;
  sconfig.shells   = "console adbd";
  states_init(&f->states, &sconfig);
  assert_int_equal(pnut_module_add(f->loop, &f->states.module), 0);
}

static void fixture_run(FAR struct fixture_s *f)
{
  assert_int_equal(pnut_timer_start(f->loop, CHECK_MS, CHECK_MS, check, f,
                                    NULL), 0);
  assert_int_equal(pnut_loop_run(f->loop), 0);
  assert_true(f->done);
}

static void topic_seen(FAR struct pnut_service_change_reader_s *reader,
                       FAR const pnut_service_change_t *msg, FAR void *arg)
{
  FAR struct fixture_s *f = arg;

  /* A message numbered after what this test's Service states has
   * published, or before it has published anything, is an earlier
   * test's: NuttX's topic keeps its latest for a new reader
   */

  if (f->states.seq == 0 || msg->seq > f->states.seq)
    {
      return;
    }

  if (f->nseen < 8)
    {
      f->seen[f->nseen] = *msg;
    }

  f->nseen++;
}

static void fixture_read(FAR struct fixture_s *f)
{
  assert_int_equal(pnut_service_change_subscribe(f->loop, topic_seen, f,
                                                 &f->reader), 0);
  f->reading = true;
}

static void fixture_teardown(FAR struct fixture_s *f)
{
  if (f->reading)
    {
      pnut_service_change_unsubscribe(&f->reader);
    }

  pnut_loop_destroy(f->loop);
  states_deinit(&f->states);
  fake_stop(&f->fake);
  unlink(f->path);
  unlink(f->programs);
  topic_clean(f);
  rmdir(f->dir);
}

static bool listed(FAR struct fixture_s *f)
{
  return f->states.listed;
}

static FAR struct states_service_s *service(FAR struct fixture_s *f,
                                            FAR const char *name)
{
  FAR struct states_service_s *services = f->done ? f->services :
                                          f->states.services;
  uint8_t n = f->done ? f->nservices : f->states.nservices;
  uint8_t i;

  for (i = 0; i < n; i++)
    {
      if (strcmp(services[i].name, name) == 0)
        {
          return &services[i];
        }
    }

  return NULL;
}

#ifdef ETC_DIR
/* A table of len bytes, a program on its first line and blank lines
 * after, written to a file and loaded: ret expected
 */

static void programs_file(FAR char *text, size_t len,
                          FAR struct programs_s *programs, int ret)
{
  char path[] = "/tmp/test_states_XXXXXX";
  int fd;

  memset(text, '\n', len);
  memcpy(text, "system settings\n", 16);
  fd = mkstemp(path);
  assert_true(fd >= 0);
  assert_int_equal(write(fd, text, len), (ssize_t)len);
  close(fd);
  assert_int_equal(programs_load(programs, path, NULL), ret);
  unlink(path);
  if (ret == 0)
    {
      assert_true(programs_runs(programs, "system", "settings"));
    }
}

/* The programs with a permission: those listed, each in the table, and no
 * other
 */

static void programs_only(FAR const struct programs_s *programs,
                          FAR const char *permission, FAR const char *list)
{
  FAR const char *space;
  int found = 0;
  int count = 1;
  uint8_t i;

  for (space = strchr(list, ' '); space != NULL;
       space = strchr(space + 1, ' '))
    {
      count++;
    }

  for (i = 0; i < programs->nprograms; i++)
    {
      FAR const char *name = programs->programs[i].name;
      bool has = programs_permits(programs, name, permission);

      if (has != programs_listed(list, name))
        {
          fail_msg("%s %s %s", name, has ? "has" : "has not", permission);
        }

      found += has;
    }

  assert_int_equal(found, count);
}

#endif

/****************************************************************************
 * Name: test_states_programs
 *
 * Description:
 *   The programs' table: comments and blank lines, which program runs
 *   which service and has which permission, and the lines it refuses.
 ****************************************************************************/

static void test_states_programs(void **state)
{
  static const char good[] =
    "# program  services\n"
    "\n"
    "system   states settings   # the first\n"
    "ui\tui +radio.lora\n"
    "org.example.mesh +radio.lora mesh +wake\n"
    "runtime\n";
  static struct programs_s programs;   /* Off the simulator's stack */
  static char big[PROGRAMS_TEXT_MAX + 1];
  char permission[PROGRAMS_PERMISSION_MAX + 2];
  char name[65];
  int line = 0;
  int i;

  assert_int_equal(programs_parse(&programs, good, strlen(good), &line), 0);
  assert_int_equal(programs.nprograms, 4);
  assert_true(programs_runs(&programs, "system", "settings"));
  assert_true(programs_runs(&programs, "system", "states"));
  assert_true(programs_runs(&programs, "ui", "ui"));
  assert_false(programs_runs(&programs, "ui", "settings"));
  assert_false(programs_runs(&programs, "runtime", "runtime"));
  assert_false(programs_runs(&programs, "telephony", "telephony"));

  /* A permission is the program's whose line has it, and no service; two
   * programs may have the same one
   */

  assert_true(programs_permits(&programs, "ui", "radio.lora"));
  assert_true(programs_permits(&programs, "org.example.mesh",
                               "radio.lora"));
  assert_true(programs_permits(&programs, "org.example.mesh", "wake"));
  assert_true(programs_runs(&programs, "org.example.mesh", "mesh"));
  assert_false(programs_permits(&programs, "ui", "wake"));
  assert_false(programs_permits(&programs, "system", "radio.lora"));
  assert_false(programs_permits(&programs, "nosuch", "radio.lora"));
  assert_false(programs_permits(&programs, "ui", "ui"));
  assert_false(programs_permits(&programs, "ui", ""));
  assert_false(programs_runs(&programs, "ui", "radio.lora"));
  assert_false(programs_runs(&programs, "ui", "+radio.lora"));

  assert_int_equal(programs_parse(&programs, "a b\nA b\n", 8, &line),
                   -EINVAL);
  assert_int_equal(line, 2);
  assert_int_equal(programs.nprograms, 0);

  assert_int_equal(programs_parse(&programs, "a b\nc d\na e\n", 12,
                                  &line), -EINVAL);
  assert_int_equal(line, 3);

  /* A permission twice, one without a name, a program named as one */

  assert_int_equal(programs_parse(&programs, "a b\nc +p +p\n", 13, &line),
                   -EINVAL);
  assert_int_equal(line, 2);
  assert_int_equal(programs_parse(&programs, "a +\n", 4, &line), -EINVAL);
  assert_int_equal(programs_parse(&programs, "+a b\n", 5, &line), -EINVAL);

  memset(big, '\n', sizeof(big));
  assert_int_equal(programs_parse(&programs, big, sizeof(big), &line),
                   -E2BIG);

  for (i = 0; i <= PROGRAMS_MAX; i++)
    {
      snprintf(big + i * 4, 5, "p%02d\n", i);
    }

  assert_int_equal(programs_parse(&programs, big, (PROGRAMS_MAX + 1) * 4,
                                  &line), -E2BIG);
  assert_int_equal(line, PROGRAMS_MAX + 1);

  assert_int_equal(programs_load(&programs, "/nonexistent/programs", &line),
                   -ENOENT);

#ifdef ETC_DIR
  /* On the computer: a file filling the table's text but its NUL loads,
   * one byte more is too long; the table the system ships loads, within
   * the limits
   */

  programs_file(big, PROGRAMS_TEXT_MAX - 1, &programs, 0);
  programs_file(big, PROGRAMS_TEXT_MAX, &programs, -E2BIG);
  assert_int_equal(programs.nprograms, 0);

  line = 0;
  assert_int_equal(programs_load(&programs, ETC_DIR "/pnut/programs",
                                 &line), 0);
  assert_int_equal(line, 0);
  assert_true(programs_runs(&programs, "system", "settings"));
  assert_true(programs_has(&programs, "org.pnut.messages"));
  assert_true(programs_permits(&programs, "org.pnut.mesh.mc",
                               "radio.lora"));
  assert_false(programs_permits(&programs, "org.pnut.messages",
                                "radio.lora"));

  /* Each transport's one program (RFC 0029): SMS Telephony's, a mesh's
   * the mesh layer's, never its provider's
   */

  assert_true(programs_permits(&programs, "telephony",
                               "messages.carry.sms"));
  assert_true(programs_permits(&programs, "mesh",
                               "messages.carry.org.pnut.mesh.mc"));
  assert_true(programs_permits(&programs, "mesh",
                               "messages.carry.org.pnut.mesh.mt"));
  assert_false(programs_permits(&programs, "mesh", "messages.carry.sms"));
  assert_false(programs_permits(&programs, "org.pnut.mesh.mc",
                                "messages.carry.org.pnut.mesh.mc"));

  /* The mesh's permissions (RFC 0039) and the shake's (RFC 0036): theirs
   * alone, of every program in the table
   */

  programs_only(&programs, "mesh.provider",
                "org.pnut.mesh.mc org.pnut.mesh.mt");
  programs_only(&programs, "mesh.manage", "ui org.pnut.messages");
  programs_only(&programs, "mesh.nodes",
                "ui org.pnut.messages org.pnut.phone org.pnut.weather");
  programs_only(&programs, "motion.shake", "ui");
#endif

  /* A program and its service named by a reverse-DNS id of 63 bytes,
   * NxInit's longest name; one byte more is refused
   */

  memset(name, 'a', sizeof(name));
  memcpy(name, "org.", 4);
  name[63] = '\0';
  snprintf(big, sizeof(big), "%s %s\n", name, name);
  assert_int_equal(programs_parse(&programs, big, strlen(big), &line), 0);
  assert_true(programs_runs(&programs, name, name));

  /* A permission may end in such an id (RFC 0029's messages.carry): 79
   * bytes, as long as Who asks for; one more is refused
   */

  snprintf(permission, sizeof(permission), "messages.carry.%s", name);
  snprintf(big, sizeof(big), "%s +%s\n", name, permission);
  assert_int_equal(programs_parse(&programs, big, strlen(big), &line), 0);
  assert_true(programs_permits(&programs, name, permission));
  memset(permission, 'p', PROGRAMS_PERMISSION_MAX + 1);
  permission[PROGRAMS_PERMISSION_MAX + 1] = '\0';
  snprintf(big, sizeof(big), "%s +%s\n", name, permission);
  assert_int_equal(programs_parse(&programs, big, strlen(big), &line),
                   -EINVAL);

  name[63] = 'a';
  name[64] = '\0';
  snprintf(big, sizeof(big), "%s %s\n", name, name);
  assert_int_equal(programs_parse(&programs, big, strlen(big), &line),
                   -EINVAL);
}

/****************************************************************************
 * Name: test_states_watch
 *
 * Description:
 *   The module lists NxInit's services, in the order of their names, is
 *   ready once it has, then follows their changes.
 ****************************************************************************/

static bool late_seen(FAR struct fixture_s *f)
{
  FAR struct states_service_s *late = service(f, "late");

  return late != NULL &&
         late->state == PNUT_SERVICE_STATE_STATE_STARTING;
}

static void send_events(FAR struct fixture_s *f)
{
  fake_set(&f->fake, "system", "ready", 8, true);
  fake_set(&f->fake, "late", "starting", 12, true);
  f->until = late_seen;
  f->then  = NULL;
}

/****************************************************************************
 * Name: test_states_halt
 *
 * Description:
 *   The programs of the table that run, but the one named, are asked to
 *   stop; a stopped one, and a service that is no program (a shell), are
 *   not.  Told once they have stopped, or once the wait is over, with how
 *   many still run.
 *
 ****************************************************************************/

static void halted(FAR void *arg, int running)
{
  FAR struct fixture_s *f = arg;

  f->rets[0] = running;
  f->asks[0]++;
}

static bool told(FAR struct fixture_s *f)
{
  return f->asks[0] > 0;
}

static bool stops_sent(FAR struct fixture_s *f)
{
  bool sent;

  pthread_mutex_lock(&f->fake.lock);
  sent = strstr(f->fake.stops, "stop telephony;") != NULL &&
         strstr(f->fake.stops, "stop ui;") != NULL;
  pthread_mutex_unlock(&f->fake.lock);
  return sent;
}

static void mark_stopped(FAR struct fixture_s *f)
{
  fake_set(&f->fake, "telephony", "stopped", 0, true);
  fake_set(&f->fake, "ui", "stopped", 0, true);
  f->until = told;
  f->then  = NULL;
}

static void halt_programs(FAR struct fixture_s *f)
{
  assert_int_equal(states_halt(&f->states, "system", 2000, halted, f), 0);
  assert_int_equal(states_halt(&f->states, "system", 2000, halted, f),
                   -EBUSY);
  f->until = stops_sent;
  f->then  = mark_stopped;
}

static void halt_briefly(FAR struct fixture_s *f)
{
  assert_int_equal(states_halt(&f->states, "system", 100, halted, f), 0);
  f->until = told;
  f->then  = NULL;
}

static void halt_setup(FAR struct fixture_s *f)
{
  fixture_setup(f, "system states\ntelephony telephony\nui ui\n"
                   "radios radio\n");
  fake_set(&f->fake, "system", "ready", 8, false);
  fake_set(&f->fake, "telephony", "ready", 20, false);
  fake_set(&f->fake, "ui", "ready", 21, false);
  fake_set(&f->fake, "radios", "stopped", 0, false);
  fake_set(&f->fake, "console", "ready", 7, false);
}

static void test_states_halt(void **state)
{
  struct fixture_s f;

  /* Asked, and stopped: told with none running */

  halt_setup(&f);
  f.until = listed;
  f.then  = halt_programs;
  fixture_run(&f);

  assert_int_equal(f.asks[0], 1);
  assert_int_equal(f.rets[0], 0);
  pthread_mutex_lock(&f.fake.lock);
  assert_string_equal(f.fake.stops, "stop telephony;stop ui;");
  pthread_mutex_unlock(&f.fake.lock);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Asked, and not stopped in time: told with both running */

  halt_setup(&f);
  f.until = listed;
  f.then  = halt_briefly;
  fixture_run(&f);

  assert_int_equal(f.asks[0], 1);
  assert_int_equal(f.rets[0], 2);
  fixture_teardown(&f);

  /* None to stop but the shell, which is no program: told at once, on
   * the loop, NxInit asked nothing
   */

  fixture_setup(&f, "system states\ntelephony telephony\n");
  fake_set(&f.fake, "system", "ready", 8, false);
  fake_set(&f.fake, "telephony", "stopped", 0, false);
  fake_set(&f.fake, "console", "ready", 7, false);
  f.until = listed;
  f.then  = halt_briefly;
  fixture_run(&f);

  assert_int_equal(f.asks[0], 1);
  assert_int_equal(f.rets[0], 0);
  pthread_mutex_lock(&f.fake.lock);
  assert_string_equal(f.fake.stops, "");
  pthread_mutex_unlock(&f.fake.lock);
  fixture_teardown(&f);
}

static void test_states_watch(void **state)
{
  struct fixture_s f;

  fixture_setup(&f, "system states settings\n");
  fake_set(&f.fake, "system", "starting", 8, false);
  fake_set(&f.fake, "console", "ready", 7, false);

  f.until = listed;
  f.then  = send_events;
  fixture_run(&f);

  assert_true(f.ready);
  assert_int_equal(f.nservices, 3);
  assert_string_equal(f.services[0].name, "console");
  assert_string_equal(f.services[1].name, "late");
  assert_string_equal(f.services[2].name, "system");
  assert_int_equal(service(&f, "console")->pid, 7);
  assert_int_equal(service(&f, "system")->state,
                   PNUT_SERVICE_STATE_STATE_READY);
  assert_int_equal(service(&f, "late")->pid, 12);

  /* The list itself announces nothing; the two events do */

  assert_int_equal(f.seq, 2);
  assert_true(states_runs(&f.states, "system", "settings"));
  assert_false(states_runs(&f.states, "console", "settings"));

  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_ready
 *
 * Description:
 *   Told once every program of the table that NxInit has has stayed ready
 *   for the hold: not while one is stopped (not started yet) or starting;
 *   a program that crashes soon after saying it is ready, and comes back
 *   within the hold, starts the wait again from its return; a program
 *   NxInit does not have (radios) and a service that is no program
 *   (console, starting) are passed over.  A failed tell is told again a
 *   hold later; a done one is not.
 ****************************************************************************/

#define READY_HOLD_MS 300

/* The steps' waits are measured on the timers' own clock: the fixture's
 * elapsed counts its ticks, which a busy machine (or the simulator) runs
 * late, and a wait counted in them would end after the hold's timer
 */

static uint32_t now_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static int ready_told(FAR void *arg)
{
  FAR struct fixture_s *f = arg;

  f->readies++;
  return f->readies == 1 ? -EIO : 0;
}

static bool telephony_is(FAR struct fixture_s *f, uint8_t state)
{
  FAR struct states_service_s *s = service(f, "telephony");

  return s != NULL && s->state == state;
}

static bool telephony_starting(FAR struct fixture_s *f)
{
  return telephony_is(f, PNUT_SERVICE_STATE_STATE_STARTING);
}

static bool telephony_ready(FAR struct fixture_s *f)
{
  return telephony_is(f, PNUT_SERVICE_STATE_STATE_READY);
}

/* A third of a hold since the crash, telephony still restarting */

static bool crashed_a_while(FAR struct fixture_s *f)
{
  return telephony_is(f, PNUT_SERVICE_STATE_STATE_RESTARTING) &&
         now_ms() - f->mark >= READY_HOLD_MS / 3;
}

/* Five sixths of a hold since telephony came back: a wait not started
 * again at its return, but at its first ready, would be over
 */

static bool back_a_while(FAR struct fixture_s *f)
{
  return telephony_ready(f) && now_ms() - f->mark >= 5 * READY_HOLD_MS / 6;
}

/* Told twice, then two holds more for any tell still due */

static bool told_twice(FAR struct fixture_s *f)
{
  if (f->readies >= 2 && f->mark2 == 0)
    {
      f->mark  = now_ms();
      f->mark2 = 1;
    }

  return f->mark2 != 0 && now_ms() - f->mark >= 2 * READY_HOLD_MS;
}

static void not_yet(FAR struct fixture_s *f)
{
  f->rets[2] = f->readies;
  f->until   = told_twice;
  f->then    = NULL;
}

static void telephony_back(FAR struct fixture_s *f)
{
  fake_set(&f->fake, "telephony", "ready", 10, true);
  f->mark  = now_ms();
  f->until = back_a_while;
  f->then  = not_yet;
}

static void telephony_crash(FAR struct fixture_s *f)
{
  f->rets[1] = f->readies;
  fake_set(&f->fake, "telephony", "restarting", 0, true);
  f->mark  = now_ms();
  f->until = crashed_a_while;
  f->then  = telephony_back;
}

static void telephony_up(FAR struct fixture_s *f)
{
  fake_set(&f->fake, "telephony", "ready", 9, true);
  f->until = telephony_ready;
  f->then  = telephony_crash;
}

static void telephony_start(FAR struct fixture_s *f)
{
  f->rets[0] = f->readies;
  fake_set(&f->fake, "telephony", "starting", 9, true);
  f->until = telephony_starting;
  f->then  = telephony_up;
}

static void test_states_ready(void **state)
{
  struct fixture_s f;

  fixture_setup(&f, "system states\ntelephony telephony\n"
                    "radios radio\n");
  f.states.config.ready      = ready_told;
  f.states.config.ready_arg  = &f;
  f.states.config.ready_hold = READY_HOLD_MS;

  fake_set(&f.fake, "system", "ready", 8, false);
  fake_set(&f.fake, "telephony", "stopped", 0, false);
  fake_set(&f.fake, "console", "starting", 7, false);

  f.until = listed;
  f.then  = telephony_start;
  fixture_run(&f);

  /* Nothing while telephony was stopped or starting, nor when it crashed
   * at once, nor before a whole hold after it came back; then told,
   * failed, told again a hold later, done
   */

  assert_int_equal(f.rets[0], 0);
  assert_int_equal(f.rets[1], 0);
  assert_int_equal(f.rets[2], 0);
  assert_int_equal(f.readies, 2);
  assert_int_equal(service(&f, "telephony")->state,
                   PNUT_SERVICE_STATE_STATE_READY);
  assert_int_equal(service(&f, "telephony")->pid, 10);

  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_ready_relisted
 *
 * Description:
 *   After a lost watch the states are old until NxInit has listed them
 *   again: an event before the list starts no hold, though the old states
 *   were all ready (telephony has crashed meanwhile); the list does.
 ****************************************************************************/

static int ready_counted(FAR void *arg)
{
  FAR struct fixture_s *f = arg;

  f->readies++;
  return 0;
}

/* The fake has taken the module again, and it watches */

static bool rewatched(FAR struct fixture_s *f)
{
  bool watching = false;
  int i;

  pthread_mutex_lock(&f->fake.lock);
  for (i = 0; f->fake.accepts >= 2 && i < FAKE_CLIENTS; i++)
    {
      watching |= f->fake.watching[i];
    }

  pthread_mutex_unlock(&f->fake.lock);
  return watching;
}

static bool two_holds(FAR struct fixture_s *f)
{
  return now_ms() - f->mark >= 2 * READY_HOLD_MS;
}

static bool told_relisted(FAR struct fixture_s *f)
{
  return f->readies > 0 && two_holds(f);
}

static void relist(FAR struct fixture_s *f)
{
  FAR struct states_service_s *console = service(f, "console");

  /* The event came, before the list */

  assert_non_null(console);
  assert_int_equal(console->state, PNUT_SERVICE_STATE_STATE_READY);

  f->rets[1] = f->readies;
  fake_set(&f->fake, "telephony", "ready", 10, false);

  pthread_mutex_lock(&f->fake.lock);
  f->fake.hold = false;
  assert_true(f->fake.held >= 0);
  fake_list(&f->fake, f->fake.clients[f->fake.held]);
  pthread_mutex_unlock(&f->fake.lock);

  f->mark  = now_ms();
  f->until = told_relisted;
  f->then  = NULL;
}

static void event_unlisted(FAR struct fixture_s *f)
{
  fake_set(&f->fake, "console", "ready", 7, true);
  f->mark  = now_ms();
  f->until = two_holds;
  f->then  = relist;
}

static void kick(FAR struct fixture_s *f)
{
  f->rets[0] = f->readies;
  fake_set(&f->fake, "telephony", "restarting", 0, false);

  pthread_mutex_lock(&f->fake.lock);
  f->fake.hold = true;
  pthread_mutex_unlock(&f->fake.lock);

  assert_int_equal(write(f->fake.wake[1], "k", 1), 1);
  f->until = rewatched;
  f->then  = event_unlisted;
}

static void test_states_ready_relisted(void **state)
{
  struct fixture_s f;

  fixture_setup(&f, "system states\ntelephony telephony\n");
  f.states.config.ready      = ready_counted;
  f.states.config.ready_arg  = &f;
  f.states.config.ready_hold = READY_HOLD_MS;

  fake_set(&f.fake, "system", "ready", 8, false);
  fake_set(&f.fake, "telephony", "ready", 9, false);

  f.until = listed;
  f.then  = kick;
  fixture_run(&f);

  /* Not told before the watch was lost, nor in the two holds without a
   * list; told once from the list
   */

  assert_int_equal(f.rets[0], 0);
  assert_int_equal(f.rets[1], 0);
  assert_int_equal(f.readies, 1);
  assert_int_equal(service(&f, "telephony")->pid, 10);
  assert_false(f.fake.broken);

  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_who
 *
 * Description:
 *   A task the watch has shown is known at once; one it has not is asked
 *   of NxInit; one NxInit does not know is remembered as a stranger.
 ****************************************************************************/

static void ask_who(FAR struct fixture_s *f)
{
  static const pid_t pids[6] =
    {
      7, 12, 12, 99, 99, 0
    };

  FAR const char *name;
  int i;

  /* "late" is started without an event yet, as a program just spawned */

  fake_set(&f->fake, "late", "starting", 12, false);

  for (i = 0; i < 6; i++)
    {
      f->rets[i] = states_who(&f->states, pids[i], &name);
      strlcpy(f->who[i], name != NULL ? name : "(none)",
              sizeof(f->who[i]));
      f->asks[i] = fake_asks(&f->fake);
    }

  f->done = true;
  pnut_loop_stop(f->loop, 0);
}

static void test_states_who(void **state)
{
  struct fixture_s f;

  fixture_setup(&f, "");
  fake_set(&f.fake, "console", "ready", 7, false);

  f.until = listed;
  f.then  = ask_who;
  fixture_run(&f);

  assert_string_equal(f.who[0], "console");
  assert_int_equal(f.asks[0], 0);
  assert_string_equal(f.who[1], "late");
  assert_int_equal(f.asks[1], 1);
  assert_string_equal(f.who[2], "late");
  assert_int_equal(f.asks[2], 1);
  assert_string_equal(f.who[3], "(none)");
  assert_int_equal(f.rets[3], -ESRCH);
  assert_int_equal(f.asks[3], 2);
  assert_int_equal(f.rets[4], -ESRCH);
  assert_int_equal(f.asks[4], 2);
  assert_int_equal(f.rets[5], -ESRCH);
  assert_int_equal(f.asks[5], 2);
  assert_false(f.fake.broken);

  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_who_unanswered
 *
 * Description:
 *   When NxInit does not answer "who", the task cannot be told now, which
 *   is not the same as no service's; NxInit is not asked again at once.
 ****************************************************************************/

static void ask_unanswered(FAR struct fixture_s *f)
{
  FAR const char *name;

  pthread_mutex_lock(&f->fake.lock);
  f->fake.silent = true;
  pthread_mutex_unlock(&f->fake.lock);

  f->rets[0] = states_who(&f->states, 12, &name);
  f->asks[0] = fake_asks(&f->fake);
  f->rets[1] = states_who(&f->states, 12, &name);
  f->asks[1] = fake_asks(&f->fake);

  f->done = true;
  pnut_loop_stop(f->loop, 0);
}

static void test_states_who_unanswered(void **state)
{
  struct fixture_s f;

  fixture_setup(&f, "");
  fake_set(&f.fake, "console", "ready", 7, false);

  f.until = listed;
  f.then  = ask_unanswered;
  fixture_run(&f);

  assert_int_equal(f.rets[0], -EAGAIN);
  assert_int_equal(f.asks[0], 1);
  assert_int_equal(f.rets[1], -EAGAIN);
  assert_int_equal(f.asks[1], 1);

  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_calls
 *
 * Description:
 *   pnut.Services through a client.  The system UI and the system program
 *   start and stop services, answered with NxInit's answer; a service
 *   NxInit does not have is not found; another program may not.  Anyone
 *   asks who a task is.
 ****************************************************************************/

enum call_e
{
  CALL_START,
  CALL_STOP,
  CALL_WHO,
};

struct call_s
{
  enum call_e kind;
  FAR const char *name;           /* The service, or for Who a permission
                                   * asked, or NULL */
  pid_t pid;                      /* Who's; 0 for the caller's own */
  int status;
  uint32_t code;
  char answer[64];                /* Who's */
  bool shell;                     /* Who's: a shell's command */
  bool permitted;                 /* Who's: name is a permission asked */
};

static bool answered(FAR struct fixture_s *f)
{
  return f->answered;
}

static void call_record(FAR struct fixture_s *f, int status,
                        FAR const pnut_error_t *err)
{
  FAR struct call_s *call = f->call;

  call->status = status;
  call->code   = err != NULL ? err->code : 0;
  f->answered  = true;
}

static void call_replied(FAR struct pnut_services_client_s *client,
                         int status, FAR const pnut_services_reply_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  call_record(arg, status, err);
}

static void call_who_replied(FAR struct pnut_services_client_s *client,
                             int status,
                             FAR const pnut_services_who_reply_t *out,
                             FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct fixture_s *f = arg;

  if (out != NULL)
    {
      strlcpy(f->call->answer, out->name, sizeof(f->call->answer));
      f->call->shell     = out->shell;
      f->call->permitted = out->permitted;
    }

  call_record(f, status, err);
}

static void call_state(FAR struct pnut_services_client_s *client,
                       bool up, FAR void *arg)
{
  FAR struct fixture_s *f = arg;
  pnut_services_name_request_t in;
  pnut_services_who_request_t who;

  if (!up)
    {
      return;
    }

  memset(&in, 0, sizeof(in));
  if (f->call->name != NULL)
    {
      strlcpy(in.name, f->call->name, sizeof(in.name));
    }

  switch (f->call->kind)
    {
      case CALL_START:
        assert_int_equal(pnut_services_start(client, &in, 2000,
                                             call_replied, f), 0);
        break;

      case CALL_STOP:
        assert_int_equal(pnut_services_stop(client, &in, 2000,
                                            call_replied, f), 0);
        break;

      default:
        memset(&who, 0, sizeof(who));
        who.pid = f->call->pid != 0 ? f->call->pid : getpid();
        if (f->call->name != NULL)
          {
            strlcpy(who.permission, f->call->name, sizeof(who.permission));
          }

        assert_int_equal(pnut_services_who(client, &who, 2000,
                                           call_who_replied, f), 0);
        break;
    }
}

static void connect_client(FAR struct fixture_s *f)
{
  assert_int_equal(pnut_services_connect(f->loop, STATES_SERVICE,
                                         call_state, f, &f->client), 0);
  f->until = answered;
  f->then  = f->after;
}

/* Run one call as the program `me`, with a service "console" NxInit has,
 * and keep what NxInit was last asked to start or stop
 */

static void run_call(FAR const char *me, FAR struct call_s *call,
                     FAR char *last, size_t size)
{
  struct fixture_s f;

  fixture_setup(&f, "telephony telephony\nui ui +radio.lora\n");
  if (me != NULL)
    {
      fake_set(&f.fake, me, "ready", getpid(), false);
    }
  else
    {
      f.fake.silent = true;       /* Who calls cannot be told */
    }

  fake_set(&f.fake, "console", "ready", 7, false);

  f.call  = call;
  f.until = listed;
  f.then  = connect_client;
  fixture_run(&f);

  pthread_mutex_lock(&f.fake.lock);
  strlcpy(last, f.fake.last, size);
  pthread_mutex_unlock(&f.fake.lock);
  assert_false(f.fake.broken);

  pnut_services_disconnect(&f.client);
  fixture_teardown(&f);
}

static void test_states_calls(void **state)
{
  struct call_s call;
  char last[128];

  memset(&call, 0, sizeof(call));
  call.kind = CALL_START;
  call.name = "console";
  run_call("ui", &call, last, sizeof(last));
  assert_int_equal(call.status, PNUT_STATUS_OK);
  assert_string_equal(last, "start console");

  call.kind = CALL_STOP;
  run_call("system", &call, last, sizeof(last));
  assert_int_equal(call.status, PNUT_STATUS_OK);
  assert_string_equal(last, "stop console");

  call.kind = CALL_START;
  call.name = "nosuch";
  run_call("ui", &call, last, sizeof(last));
  assert_int_equal(call.status, PNUT_STATUS_NOTFOUND);
  assert_int_equal(call.code, PNUT_SERVICES_ERROR_CODE_UNKNOWN_SERVICE);
  assert_string_equal(last, "start nosuch");

  call.name = "console";
  run_call("telephony", &call, last, sizeof(last));
  assert_int_equal(call.status, PNUT_STATUS_DENIED);
  assert_string_equal(last, "");

  call.kind = CALL_START;
  run_call(NULL, &call, last, sizeof(last));
  assert_int_equal(call.status, PNUT_STATUS_UNAVAILABLE);
  assert_string_equal(last, "");

  call.kind = CALL_WHO;
  call.name = NULL;
  call.pid  = 0;
  run_call("telephony", &call, last, sizeof(last));
  assert_int_equal(call.status, PNUT_STATUS_OK);
  assert_string_equal(call.answer, "telephony");
  assert_false(call.shell);
  assert_false(call.permitted);

  /* A permission asked for: the table's line has it, or not */

  call.name = "radio.lora";
  run_call("ui", &call, last, sizeof(last));
  assert_int_equal(call.status, PNUT_STATUS_OK);
  assert_string_equal(call.answer, "ui");
  assert_true(call.permitted);
  run_call("telephony", &call, last, sizeof(last));
  assert_int_equal(call.status, PNUT_STATUS_OK);
  assert_string_equal(call.answer, "telephony");
  assert_false(call.permitted);

  /* A command typed in the console: no program's, the shell's, which has
   * every permission
   */

  call.pid = 30;
  run_call("telephony", &call, last, sizeof(last));
  assert_int_equal(call.status, PNUT_STATUS_OK);
  assert_string_equal(call.answer, "");
  assert_true(call.shell);
  assert_true(call.permitted);
  call.name = NULL;
  run_call("telephony", &call, last, sizeof(last));
  assert_true(call.shell);
  assert_false(call.permitted);

  /* A task without a parent: no one's */

  call.pid   = 60;
  call.shell = false;
  run_call("telephony", &call, last, sizeof(last));
  assert_int_equal(call.status, PNUT_STATUS_NOTFOUND);
  assert_false(call.shell);

  /* The longest names: a program's, whole in Who's answer; a service's,
   * whole in NxInit's command
   */

  call.pid = 0;
  run_call(LONG_LISTED, &call, last, sizeof(last));
  assert_int_equal(call.status, PNUT_STATUS_OK);
  assert_string_equal(call.answer, LONG_LISTED);

  call.kind = CALL_START;
  call.name = LONG_LATE;
  run_call("ui", &call, last, sizeof(last));
  assert_int_equal(call.status, PNUT_STATUS_NOTFOUND);
  assert_string_equal(last, "start " LONG_LATE);
}

/****************************************************************************
 * Name: test_states_conns
 *
 * Description:
 *   As many connections at once as the configuration says: with one, the
 *   first is kept and the second closed as it comes.
 ****************************************************************************/

static bool turned_away(FAR struct fixture_s *f)
{
  char c;

  if (read(f->socks[1], &c, 1) != 0)
    {
      return false;
    }

  f->rets[0] = read(f->socks[0], &c, 1) < 0 ? -errno : 0;
  return true;
}

static int connect_raw(FAR struct fixture_s *f)
{
  struct sockaddr_un addr;
  int fd;

  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  snprintf(addr.sun_path, sizeof(addr.sun_path), "%s/%s", f->dir,
           STATES_SERVICE);
  fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
  assert_true(fd >= 0);
  if (connect(fd, (FAR struct sockaddr *)&addr, sizeof(addr)) < 0)
    {
      assert_int_equal(errno, EINPROGRESS);
    }

  return fd;
}

static void connect_second(FAR struct fixture_s *f)
{
  f->socks[1] = connect_raw(f);
  f->until    = turned_away;
  f->then     = NULL;
}

/* The second a step later, once the loop has taken the first: NuttX lets
 * no more wait to be accepted than the service takes
 */

static void connect_first(FAR struct fixture_s *f)
{
  f->socks[0] = connect_raw(f);
  f->until    = listed;
  f->then     = connect_second;
}

static void test_states_conns(void **state)
{
  struct fixture_s f;

  fixture_setup(&f, "ui ui\n");
  f.states.config.conns = 1;
  f.until = listed;
  f.then  = connect_first;
  fixture_run(&f);
  assert_int_equal(f.rets[0], -EAGAIN);

  close(f.socks[0]);
  close(f.socks[1]);
  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_who_named
 *
 * Description:
 *   A pid another program names in Who is not remembered as a stranger:
 *   it may be one of a program about to start, which then is known.
 ****************************************************************************/

static void named_started(FAR struct fixture_s *f)
{
  FAR const char *name;

  fake_set(&f->fake, "late", "starting", 77, false);
  f->rets[0] = states_who(&f->states, 77, &name);
  strlcpy(f->who[0], name != NULL ? name : "(none)", sizeof(f->who[0]));

  f->done = true;
  pnut_loop_stop(f->loop, 0);
}

static void test_states_who_named(void **state)
{
  struct fixture_s f;
  struct call_s call;

  memset(&call, 0, sizeof(call));
  call.kind = CALL_WHO;
  call.pid  = 77;

  fixture_setup(&f, "");
  fake_set(&f.fake, "ui", "ready", getpid(), false);

  f.call  = &call;
  f.after = named_started;
  f.until = listed;
  f.then  = connect_client;
  fixture_run(&f);

  assert_int_equal(call.status, PNUT_STATUS_NOTFOUND);
  assert_int_equal(f.rets[0], OK);
  assert_string_equal(f.who[0], "late");

  pnut_services_disconnect(&f.client);
  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_long_name
 *
 * Description:
 *   A service with the longest name NxInit takes, 63 bytes, a reverse-DNS
 *   id, is listed and named whole: from NxInit's list, and from its answer
 *   to "who" for a task it has not shown yet.
 ****************************************************************************/

static void ask_long(FAR struct fixture_s *f)
{
  FAR const char *name;

  fake_set(&f->fake, LONG_LATE, "starting", 12, false);

  f->rets[0] = states_who(&f->states, 7, &name);
  strlcpy(f->who[0], name != NULL ? name : "(none)", sizeof(f->who[0]));
  f->rets[1] = states_who(&f->states, 12, &name);
  strlcpy(f->who[1], name != NULL ? name : "(none)", sizeof(f->who[1]));

  f->done = true;
  pnut_loop_stop(f->loop, 0);
}

static void test_states_long_name(void **state)
{
  struct fixture_s f;

  assert_int_equal(strlen(LONG_LISTED), 63);
  assert_int_equal(strlen(LONG_LATE), 63);

  fixture_setup(&f, "");
  fake_set(&f.fake, LONG_LISTED, "ready", 7, false);

  f.until = listed;
  f.then  = ask_long;
  fixture_run(&f);

  assert_int_equal(f.rets[0], OK);
  assert_string_equal(f.who[0], LONG_LISTED);
  assert_int_equal(f.rets[1], OK);
  assert_string_equal(f.who[1], LONG_LATE);
  assert_false(f.fake.broken);

  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_origin
 *
 * Description:
 *   The program that started a task: the console for a command typed in
 *   it, adb's daemon for one typed in the shell it started; none past
 *   STATES_ORIGIN_DEPTH parents, for a task without a parent, or for one
 *   whose parent cannot be told.  NxInit is asked about a parent it has
 *   not shown once only.
 ****************************************************************************/

static void ask_origin(FAR struct fixture_s *f)
{
  static const pid_t pids[7] =
    {
      30, 41, 41, 50, 60, 70, 7
    };

  FAR const char *name;
  int i;

  for (i = 0; i < 7; i++)
    {
      f->rets[i] = states_origin(&f->states, pids[i], &name);
      strlcpy(f->who[i], name != NULL ? name : "(none)",
              sizeof(f->who[i]));
      f->asks[i] = fake_asks(&f->fake);
    }

  f->done = true;
  pnut_loop_stop(f->loop, 0);
}

static void test_states_origin(void **state)
{
  struct fixture_s f;

  fixture_setup(&f, "");
  fake_set(&f.fake, "console", "ready", 7, false);
  fake_set(&f.fake, "adbd", "ready", 20, false);

  f.until = listed;
  f.then  = ask_origin;
  fixture_run(&f);

  assert_int_equal(f.rets[0], OK);
  assert_string_equal(f.who[0], "console");
  assert_int_equal(f.asks[0], 0);

  /* adb's shell is asked of NxInit the first time, then remembered */

  assert_int_equal(f.rets[1], OK);
  assert_string_equal(f.who[1], "adbd");
  assert_int_equal(f.asks[1], 1);
  assert_int_equal(f.rets[2], OK);
  assert_string_equal(f.who[2], "adbd");
  assert_int_equal(f.asks[2], 1);

  assert_int_equal(f.rets[3], -ESRCH);
  assert_string_equal(f.who[3], "(none)");
  assert_int_equal(f.asks[3], 1 + STATES_ORIGIN_DEPTH);
  assert_int_equal(f.rets[4], -ESRCH);
  assert_int_equal(f.rets[5], -ESRCH);

  /* The console itself has no parent among the programs */

  assert_int_equal(f.rets[6], -ESRCH);
  assert_int_equal(f.asks[6], 1 + STATES_ORIGIN_DEPTH);
  assert_false(f.fake.broken);

  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_who_published
 *
 * Description:
 *   A task Who finds before the watch has shown it changes its service in
 *   the table at once, but the change is held (the owner's answer L28):
 *   it is published on the services topic when NxInit's own line about
 *   that service comes, though that line is the same, and once only.  The
 *   service starting (L23) is held so, and so is its new task with the
 *   state the watch showed last.  Before the first whole list nothing is
 *   published, as for the watch's lines, and the list's line about the
 *   service settles what was held.
 ****************************************************************************/

static bool topic_has(FAR struct fixture_s *f, FAR const char *name,
                      uint8_t state, int pid)
{
  int i;

  for (i = 0; i < f->nseen && i < 8; i++)
    {
      if (strcmp(f->seen[i].name, name) == 0 &&
          f->seen[i].state == state && f->seen[i].pid == pid)
        {
          return true;
        }
    }

  return false;
}

static bool late_published(FAR struct fixture_s *f)
{
  return topic_has(f, "late", PNUT_SERVICE_STATE_STATE_READY, 12);
}

/* A service's state and task in the table, kept in rets[i] and
 * rets[i + 1] at a step: what Get and List answer then
 */

static void table_kept(FAR struct fixture_s *f, int i, FAR const char *name)
{
  FAR struct states_service_s *kept = service(f, name);

  f->rets[i]     = kept != NULL ? kept->state : -1;
  f->rets[i + 1] = kept != NULL ? (int)kept->pid : -1;
}

/* Another service's changes, which mark where the topic has got to */

static bool mark_published(FAR struct fixture_s *f)
{
  return topic_has(f, "mark", PNUT_SERVICE_STATE_STATE_READY, 50);
}

static bool mark_again(FAR struct fixture_s *f)
{
  return topic_has(f, "mark", PNUT_SERVICE_STATE_STATE_READY, 51);
}

static bool mark_last(FAR struct fixture_s *f)
{
  return topic_has(f, "mark", PNUT_SERVICE_STATE_STATE_READY, 52);
}

/* The watch's line about "late" with its new task and the old state, as a
 * list's line could be
 */

static void late_relined(FAR struct fixture_s *f)
{
  fake_set(&f->fake, "late", "ready", 13, true);
  fake_set(&f->fake, "mark", "ready", 52, true);
  f->until = mark_last;
  f->then  = NULL;
}

/* "late" again, as a new task while the watch still shows the old one
 * ready; then another service's change
 */

static void who_restarted(FAR struct fixture_s *f)
{
  FAR const char *name;

  fake_set(&f->fake, "late", "ready", 13, false);
  f->rets[1] = states_who(&f->states, 13, &name);
  table_kept(f, 2, "late");
  fake_set(&f->fake, "mark", "ready", 51, true);
  f->until = mark_again;
  f->then  = late_relined;
}

/* The watch's line about "late", the same as Who found, twice; then its
 * next
 */

static void late_lines(FAR struct fixture_s *f)
{
  fake_set(&f->fake, "late", "starting", 12, true);
  fake_set(&f->fake, "late", "starting", 12, true);
  fake_set(&f->fake, "late", "ready", 12, true);
  f->until = late_published;
  f->then  = who_restarted;
}

/* "late" started, Who asked before the watch's event; then another
 * service's change, on the topic before anything about "late"
 */

static void who_started(FAR struct fixture_s *f)
{
  FAR const char *name;

  fake_set(&f->fake, "late", "starting", 12, false);
  f->rets[0] = states_who(&f->states, 12, &name);
  table_kept(f, 4, "late");
  fake_set(&f->fake, "mark", "ready", 50, true);
  f->until = mark_published;
  f->then  = late_lines;
}

static bool list_held(FAR struct fixture_s *f)
{
  bool held;

  pthread_mutex_lock(&f->fake.lock);
  held = f->fake.held >= 0;
  pthread_mutex_unlock(&f->fake.lock);
  return held;
}

/* Who asked while the first list is held back; then the list, whose line
 * about "late" is the same as Who found, the watch's line the same again,
 * and its next
 */

static void who_unlisted(FAR struct fixture_s *f)
{
  FAR const char *name;

  fake_set(&f->fake, "late", "starting", 12, false);
  f->rets[0] = states_who(&f->states, 12, &name);
  f->rets[1] = f->states.listed;

  pthread_mutex_lock(&f->fake.lock);
  f->fake.hold = false;
  fake_list(&f->fake, f->fake.clients[f->fake.held]);
  pthread_mutex_unlock(&f->fake.lock);

  fake_set(&f->fake, "late", "starting", 12, true);
  fake_set(&f->fake, "late", "ready", 12, true);
  f->until = late_published;
  f->then  = NULL;
}

/* The topic's message i: its service, state, task and number; a failure
 * says which message, and what it was
 */

static void seen_is(FAR struct fixture_s *f, int i, FAR const char *name,
                    uint8_t state, int pid, uint32_t seq)
{
  FAR const pnut_service_change_t *msg;

  if (i >= f->nseen || i >= 8)
    {
      fail_msg("message %d not seen: %d came", i, f->nseen);
    }

  msg = &f->seen[i];
  if (strcmp(msg->name, name) != 0 || msg->state != state ||
      msg->pid != pid || msg->seq != seq)
    {
      fail_msg("message %d is %s %d %d #%u, not %s %d %d #%u", i,
               msg->name, (int)msg->state, (int)msg->pid,
               (unsigned)msg->seq, name, (int)state, pid, (unsigned)seq);
    }
}

static void test_states_who_published(void **state)
{
  struct fixture_s f;

  fixture_setup(&f, "");
  fake_set(&f.fake, "console", "ready", 7, false);
  fixture_read(&f);

  f.until = listed;
  f.then  = who_started;
  fixture_run(&f);

  /* In the table at Who: "late", which the list did not name, starting
   * with task 12; then task 13, with the state the watch showed last
   */

  assert_int_equal(f.rets[0], OK);
  assert_int_equal(f.rets[1], OK);
  assert_int_equal(f.rets[4], PNUT_SERVICE_STATE_STATE_STARTING);
  assert_int_equal(f.rets[5], 12);
  assert_int_equal(f.rets[2], PNUT_SERVICE_STATE_STATE_READY);
  assert_int_equal(f.rets[3], 13);

  /* Nothing at Who; the start when the watch's line came, once */

  seen_is(&f, 0, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 2);
  seen_is(&f, 2, "late", PNUT_SERVICE_STATE_STATE_READY, 12, 3);

  /* The new task, with the state the watch showed last: when the line
   * came
   */

  seen_is(&f, 3, "mark", PNUT_SERVICE_STATE_STATE_READY, 51, 4);
  seen_is(&f, 4, "late", PNUT_SERVICE_STATE_STATE_READY, 13, 5);
  seen_is(&f, 5, "mark", PNUT_SERVICE_STATE_STATE_READY, 52, 6);
  assert_int_equal(f.nseen, 6);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Before the first list: the list, then the events; only the one that
   * differs from the list
   */

  fixture_setup(&f, "");
  fake_set(&f.fake, "console", "ready", 7, false);
  f.fake.hold = true;
  fixture_read(&f);

  f.until = list_held;
  f.then  = who_unlisted;
  fixture_run(&f);

  assert_int_equal(f.rets[0], OK);
  assert_false(f.rets[1]);
  assert_int_equal(f.nseen, 1);
  assert_string_equal(f.seen[0].name, "late");
  assert_int_equal(f.seen[0].state, PNUT_SERVICE_STATE_STATE_READY);
  assert_int_equal(f.seen[0].pid, 12);
  assert_int_equal(f.seen[0].seq, 1);
  assert_false(f.fake.broken);
  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_who_restarting
 *
 * Description:
 *   A service the watch last showed restarting has no task (the owner's
 *   answer L22), nor has one it showed stopped: a task Who finds for
 *   either is its new start.  The table has it starting at once, as Get
 *   and List answer; the topic has it once, when the watch's line about
 *   it comes (L28).
 ****************************************************************************/

/* "late" crashed, or stopped; its new task asked of Who before the
 * watch's event
 */

static void who_after_crash(FAR struct fixture_s *f)
{
  FAR const char *name;

  fake_set(&f->fake, "late", "starting", 12, false);
  f->rets[0] = states_who(&f->states, 12, &name);
  table_kept(f, 1, "late");
  fake_set(&f->fake, "late", "starting", 12, true);
  fake_set(&f->fake, "late", "ready", 12, true);
  f->until = late_published;
  f->then  = NULL;
}

static void test_states_who_restarting(void **state)
{
  struct fixture_s f;

  /* Restarting */

  fixture_setup(&f, "");
  fake_set(&f.fake, "console", "ready", 7, false);
  fake_set(&f.fake, "late", "restarting", 0, false);
  fixture_read(&f);

  f.until = listed;
  f.then  = who_after_crash;
  fixture_run(&f);

  assert_int_equal(f.rets[0], OK);
  assert_int_equal(f.rets[1], PNUT_SERVICE_STATE_STATE_STARTING);
  assert_int_equal(f.rets[2], 12);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_READY, 12, 2);
  assert_int_equal(f.nseen, 2);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Stopped */

  fixture_setup(&f, "");
  fake_set(&f.fake, "console", "ready", 7, false);
  fake_set(&f.fake, "late", "stopped", 0, false);
  fixture_read(&f);

  f.until = listed;
  f.then  = who_after_crash;
  fixture_run(&f);

  assert_int_equal(f.rets[0], OK);
  assert_int_equal(f.rets[1], PNUT_SERVICE_STATE_STATE_STARTING);
  assert_int_equal(f.rets[2], 12);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_READY, 12, 2);
  assert_int_equal(f.nseen, 2);
  assert_false(f.fake.broken);
  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_who_order
 *
 * Description:
 *   What Who finds, held, does not go ahead of NxInit's older lines still
 *   unread about the service: the topic keeps NxInit's order (L28).  A:
 *   the watch showed "late" ready with task 11, which stopped; its task 12
 *   is found while "stopped" and "starting" are unread.  B: "late"
 *   started, crashed and started again; its task 12 is found while those
 *   three lines are unread.
 ****************************************************************************/

/* A: then "ready", and the same line again, which adds nothing */

static void order_stopped(FAR struct fixture_s *f)
{
  FAR const char *name;

  fake_set(&f->fake, "late", "stopped", 0, true);
  fake_set(&f->fake, "late", "starting", 12, true);
  f->rets[0] = states_who(&f->states, 12, &name);
  fake_set(&f->fake, "late", "ready", 12, true);
  fake_set(&f->fake, "late", "ready", 12, true);
  fake_set(&f->fake, "mark", "ready", 50, true);
  f->until = mark_published;
  f->then  = NULL;
}

static void order_restarted(FAR struct fixture_s *f)
{
  FAR const char *name;

  fake_set(&f->fake, "late", "starting", 11, true);
  fake_set(&f->fake, "late", "restarting", 0, true);
  fake_set(&f->fake, "late", "starting", 12, true);
  f->rets[0] = states_who(&f->states, 12, &name);
  fake_set(&f->fake, "mark", "ready", 50, true);
  f->until = mark_published;
  f->then  = NULL;
}

static void test_states_who_order(void **state)
{
  struct fixture_s f;

  /* A */

  fixture_setup(&f, "");
  fake_set(&f.fake, "console", "ready", 7, false);
  fake_set(&f.fake, "late", "ready", 11, false);
  fixture_read(&f);

  f.until = listed;
  f.then  = order_stopped;
  fixture_run(&f);

  assert_int_equal(f.rets[0], OK);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 2);
  seen_is(&f, 2, "late", PNUT_SERVICE_STATE_STATE_READY, 12, 3);
  seen_is(&f, 3, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 4);
  assert_int_equal(f.nseen, 4);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* B */

  fixture_setup(&f, "");
  fake_set(&f.fake, "console", "ready", 7, false);
  fake_set(&f.fake, "late", "stopped", 0, false);
  fixture_read(&f);

  f.until = listed;
  f.then  = order_restarted;
  fixture_run(&f);

  assert_int_equal(f.rets[0], OK);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STARTING, 11, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_RESTARTING, 0, 2);
  seen_is(&f, 2, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 3);
  seen_is(&f, 3, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 4);
  assert_int_equal(f.nseen, 4);
  assert_false(f.fake.broken);
  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_who_relisted
 *
 * Description:
 *   After a lost watch, while NxInit lists its services again.  C: a task
 *   Who finds is held behind the list's older line about its service,
 *   which differs and is published; the watch's line then publishes the
 *   start.  D: a start Who found before the watch was lost, for a service
 *   the new list does not name, is published, then the service stopped
 *   (the owner's answer L37); what Who found is held no more: a later
 *   line the same as the table publishes nothing.  E: Who found task 12
 *   before the loss and task 13 while the list is held back: 13 is found
 *   during the list, as in C, and the list's older line does not publish
 *   it; 12 is not published.  F: Who during the list, and the watch lost
 *   again before the list came: as in C.  G: as C, with a list that does
 *   not name the service.
 ****************************************************************************/

/* The module watches NxInit again; its list is held back */

static bool relisting(FAR struct fixture_s *f)
{
  return !f->states.current && list_held(f);
}

/* Half the list read: "console"; the line about "late" is to come */

static bool half_listed(FAR struct fixture_s *f)
{
  return f->states.listing == 1;
}

/* The fake's clients taken so far, kept at a step: Who's asks count, so
 * it is kept after them
 */

static void accepts_kept(FAR struct fixture_s *f)
{
  pthread_mutex_lock(&f->fake.lock);
  f->accepts = f->fake.accepts;
  pthread_mutex_unlock(&f->fake.lock);
}

/* A client taken since accepts_kept(): the module, watching again */

static bool watched_again(FAR struct fixture_s *f)
{
  int accepts;

  pthread_mutex_lock(&f->fake.lock);
  accepts = f->fake.accepts;
  pthread_mutex_unlock(&f->fake.lock);
  return accepts > f->accepts;
}

/* A whole list has come on the new watch */

static bool relisted(FAR struct fixture_s *f)
{
  return watched_again(f) && f->states.current;
}

/* The list held back on the new watch */

static bool relisting_again(FAR struct fixture_s *f)
{
  return watched_again(f) && list_held(f);
}

static void list_send(FAR struct fixture_s *f, FAR const char *lines)
{
  pthread_mutex_lock(&f->fake.lock);
  fake_send(&f->fake, f->fake.clients[f->fake.held], lines);
  pthread_mutex_unlock(&f->fake.lock);
}

/* The held list's lines, f->list; the watch's line about "late" after
 * them, if f->next; then another service's change
 */

static void list_then(FAR struct fixture_s *f)
{
  list_send(f, f->list);
  if (f->next != NULL)
    {
      fake_set(&f->fake, "late", f->next, f->next_pid, true);
    }

  fake_set(&f->fake, "mark", "ready", 50, true);
  f->until = mark_published;
  f->then  = NULL;
}

/* C, E, G: "late" started with task f->next_pid as NxInit took the list,
 * and found by Who; then list_then()
 */

static void relist_who(FAR struct fixture_s *f)
{
  FAR const char *name;

  fake_set(&f->fake, "late", "starting", f->next_pid, false);
  f->rets[1] = states_who(&f->states, f->next_pid, &name);
  list_then(f);
}

static void relist_half(FAR struct fixture_s *f)
{
  list_send(f, "ok 2\nconsole ready 7\n");
  f->until = half_listed;
  f->then  = relist_who;
}

/* The watch lost, and the new list held back; then f->after */

static void relist_held(FAR struct fixture_s *f)
{
  pthread_mutex_lock(&f->fake.lock);
  f->fake.hold = true;
  pthread_mutex_unlock(&f->fake.lock);

  assert_int_equal(write(f->fake.wake[1], "k", 1), 1);
  f->until = relisting;
  f->then  = f->after;
}

/* F: "late" started while the list is held back, and found by Who; the
 * watch lost again before the list came, the next held back too; then
 * list_then()
 */

static void relist_who_lost(FAR struct fixture_s *f)
{
  FAR const char *name;

  fake_set(&f->fake, "late", "starting", 12, false);
  f->rets[1] = states_who(&f->states, 12, &name);
  f->rets[2] = f->states.listed;
  accepts_kept(f);

  assert_int_equal(write(f->fake.wake[1], "k", 1), 1);
  f->until = relisting_again;
  f->then  = list_then;
}

/* D: after the list, a line about "late" the same as the table */

static void unnamed_line(FAR struct fixture_s *f)
{
  fake_set(&f->fake, "late", "stopped", 0, true);
  fake_set(&f->fake, "mark", "ready", 50, true);
  f->until = mark_published;
  f->then  = NULL;
}

/* D: "late" found by Who, then gone from NxInit (a oneshot that ended)
 * while the watch is lost
 */

static void who_then_gone(FAR struct fixture_s *f)
{
  FAR const char *name;
  bool last;

  fake_set(&f->fake, "late", "starting", 12, false);
  f->rets[0] = states_who(&f->states, 12, &name);

  pthread_mutex_lock(&f->fake.lock);
  last = strcmp(f->fake.table[f->fake.ntable - 1].name, "late") == 0;
  f->fake.ntable--;
  pthread_mutex_unlock(&f->fake.lock);
  assert_true(last);

  accepts_kept(f);
  assert_int_equal(write(f->fake.wake[1], "k", 1), 1);
  f->until = relisted;
  f->then  = unnamed_line;
}

/* "late" started and Who asked; the watch lost before NxInit's line about
 * it, and the new list held back; then f->after
 */

static void who_lost(FAR struct fixture_s *f)
{
  FAR const char *name;

  fake_set(&f->fake, "late", "starting", 12, false);
  f->rets[0] = states_who(&f->states, 12, &name);
  relist_held(f);
}

static void test_states_who_relisted(void **state)
{
  struct fixture_s f;

  /* C */

  fixture_setup(&f, "");
  fake_set(&f.fake, "console", "ready", 7, false);
  fake_set(&f.fake, "late", "stopped", 0, false);
  fixture_read(&f);

  f.list     = "late stopped 0\n";
  f.next     = "starting";
  f.next_pid = 12;
  f.until    = listed;
  f.then     = relist_held;
  f.after    = relist_half;
  fixture_run(&f);

  assert_int_equal(f.rets[1], OK);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 2);
  seen_is(&f, 2, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 3);
  assert_int_equal(f.nseen, 3);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* D */

  fixture_setup(&f, "");
  fake_set(&f.fake, "console", "ready", 7, false);
  fixture_read(&f);

  f.until = listed;
  f.then  = who_then_gone;
  fixture_run(&f);

  assert_int_equal(f.rets[0], OK);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 2);
  seen_is(&f, 2, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 3);
  assert_int_equal(f.nseen, 3);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* E */

  fixture_setup(&f, "");
  fake_set(&f.fake, "console", "ready", 7, false);
  fake_set(&f.fake, "late", "stopped", 0, false);
  fixture_read(&f);

  f.list     = "ok 2\nconsole ready 7\nlate stopped 0\n";
  f.next     = "starting";
  f.next_pid = 13;
  f.until    = listed;
  f.then     = who_lost;
  f.after    = relist_who;
  fixture_run(&f);

  assert_int_equal(f.rets[0], OK);
  assert_int_equal(f.rets[1], OK);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STARTING, 13, 2);
  seen_is(&f, 2, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 3);
  assert_int_equal(f.nseen, 3);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* F */

  fixture_setup(&f, "");
  fake_set(&f.fake, "console", "ready", 7, false);
  fake_set(&f.fake, "late", "stopped", 0, false);
  fixture_read(&f);

  f.list     = "ok 2\nconsole ready 7\nlate stopped 0\n";
  f.next     = "starting";
  f.next_pid = 12;
  f.until    = listed;
  f.then     = relist_held;
  f.after    = relist_who_lost;
  fixture_run(&f);

  assert_int_equal(f.rets[1], OK);
  assert_true(f.rets[2]);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 2);
  seen_is(&f, 2, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 3);
  assert_int_equal(f.nseen, 3);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* G */

  fixture_setup(&f, "");
  fake_set(&f.fake, "console", "ready", 7, false);
  fake_set(&f.fake, "late", "stopped", 0, false);
  fixture_read(&f);

  f.list     = "ok 1\nconsole ready 7\n";
  f.next     = "starting";
  f.next_pid = 12;
  f.until    = listed;
  f.then     = relist_held;
  f.after    = relist_who;
  fixture_run(&f);

  assert_int_equal(f.rets[1], OK);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 2);
  seen_is(&f, 2, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 3);
  assert_int_equal(f.nseen, 3);
  assert_false(f.fake.broken);
  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_who_lost
 *
 * Description:
 *   A start Who found outlasts a lost watch: it is still held while
 *   NxInit lists its services again, and the new list's line about the
 *   service, the same as the table, publishes it (L28), once; the watch's
 *   same line after it adds nothing.
 ****************************************************************************/

/* "late" stopped in the first list; its task 12 found by Who, the watch
 * lost, and the new list held back; then after, and list_then() with f's
 * list and line
 */

static void lost_run_after(FAR struct fixture_s *f, FAR const char *list,
                           FAR const char *next, int next_pid,
                           CODE void (*after)(FAR struct fixture_s *f))
{
  fixture_setup(f, "");
  fake_set(&f->fake, "console", "ready", 7, false);
  fake_set(&f->fake, "late", "stopped", 0, false);
  fixture_read(f);

  f->list     = list;
  f->next     = next;
  f->next_pid = next_pid;
  f->until    = listed;
  f->then     = who_lost;
  f->after    = after;
  fixture_run(f);

  assert_int_equal(f->rets[0], OK);
}

static void lost_run(FAR struct fixture_s *f, FAR const char *list,
                     FAR const char *next, int next_pid)
{
  lost_run_after(f, list, next, next_pid, list_then);
}

static void test_states_who_lost(void **state)
{
  struct fixture_s f;

  lost_run(&f, "ok 2\nconsole ready 7\nlate starting 12\n", "starting",
           12);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 1);
  seen_is(&f, 1, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 2);
  assert_int_equal(f.nseen, 2);
  assert_false(f.fake.broken);
  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_who_lost_differs
 *
 * Description:
 *   A start Who found before the watch was lost, when the new list's line
 *   about the service has it stopped, restarting or with another task (in
 *   another state or starting too), or the list does not name it: the
 *   start is published just before that line (the owner's answer L37),
 *   and once.  NxInit's lines from the loss on are newer than what Who
 *   found.  A line with the same task in another state publishes only
 *   itself, as before.  A service Who did not find is published as its
 *   line has it.
 ****************************************************************************/

static void test_states_who_lost_differs(void **state)
{
  struct fixture_s f;

  /* Stopped */

  lost_run(&f, "ok 2\nconsole ready 7\nlate stopped 0\n", NULL, 0);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 2);
  seen_is(&f, 2, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 3);
  assert_int_equal(f.nseen, 3);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Restarting, then its new task */

  lost_run(&f, "ok 2\nconsole ready 7\nlate restarting 0\n", "starting",
           13);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_RESTARTING, 0, 2);
  seen_is(&f, 2, "late", PNUT_SERVICE_STATE_STATE_STARTING, 13, 3);
  seen_is(&f, 3, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 4);
  assert_int_equal(f.nseen, 4);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Another task; "console" has another too, and Who did not find it */

  lost_run(&f, "ok 2\nconsole ready 8\nlate ready 13\n", NULL, 0);
  seen_is(&f, 0, "console", PNUT_SERVICE_STATE_STATE_READY, 8, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 2);
  seen_is(&f, 2, "late", PNUT_SERVICE_STATE_STATE_READY, 13, 3);
  seen_is(&f, 3, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 4);
  assert_int_equal(f.nseen, 4);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Another task, starting too */

  lost_run(&f, "ok 2\nconsole ready 7\nlate starting 13\n", NULL, 0);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STARTING, 13, 2);
  seen_is(&f, 2, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 3);
  assert_int_equal(f.nseen, 3);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Not named, then a new task */

  lost_run(&f, "ok 1\nconsole ready 7\n", "starting", 14);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 2);
  seen_is(&f, 2, "late", PNUT_SERVICE_STATE_STATE_STARTING, 14, 3);
  seen_is(&f, 3, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 4);
  assert_int_equal(f.nseen, 4);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* The same task, ready: only the line */

  lost_run(&f, "ok 2\nconsole ready 7\nlate ready 12\n", NULL, 0);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_READY, 12, 1);
  seen_is(&f, 1, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 2);
  assert_int_equal(f.nseen, 2);
  assert_false(f.fake.broken);
  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_who_lost_task
 *
 * Description:
 *   A new task Who found before the watch was lost, for a service the
 *   watch showed ready, is held with that state (L28): no start, which is
 *   what L37 publishes early.  When the new list's line has the service
 *   stopped, or the list does not name it, only the stop is published:
 *   never a "ready" NxInit did not say.  The same for a service the
 *   watch showed stopping.  A service Who did not find, starting when the
 *   watch was lost, is published as its line has it.  A new task of a
 *   service the watch showed starting is a start, and is published before
 *   the stop.
 ****************************************************************************/

/* "late" with task 11 in the first list, "console" starting; the new
 * task 13 of "late" found by Who; the watch lost, and the new list held
 * back; then list_then()
 */

static void who_lost_task(FAR struct fixture_s *f)
{
  FAR const char *name;

  fake_set(&f->fake, "late", "starting", 13, false);
  f->rets[0] = states_who(&f->states, 13, &name);
  table_kept(f, 1, "late");
  relist_held(f);
}

/* "late" first state: its name, and as the table holds it */

static void lost_task_run(FAR struct fixture_s *f, FAR const char *first,
                          uint8_t held, FAR const char *list)
{
  fixture_setup(f, "");
  fake_set(&f->fake, "console", "starting", 7, false);
  fake_set(&f->fake, "late", first, 11, false);
  fixture_read(f);

  f->list  = list;
  f->until = listed;
  f->then  = who_lost_task;
  f->after = list_then;
  fixture_run(f);

  assert_int_equal(f->rets[0], OK);
  assert_int_equal(f->rets[1], held);
  assert_int_equal(f->rets[2], 13);
}

static void test_states_who_lost_task(void **state)
{
  struct fixture_s f;

  /* Stopped; "console" has another task */

  lost_task_run(&f, "ready", PNUT_SERVICE_STATE_STATE_READY,
                "ok 2\nconsole ready 8\nlate stopped 0\n");
  seen_is(&f, 0, "console", PNUT_SERVICE_STATE_STATE_READY, 8, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 2);
  seen_is(&f, 2, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 3);
  assert_int_equal(f.nseen, 3);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Not named */

  lost_task_run(&f, "ready", PNUT_SERVICE_STATE_STATE_READY,
                "ok 1\nconsole starting 7\n");
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 1);
  seen_is(&f, 1, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 2);
  assert_int_equal(f.nseen, 2);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Stopping, then stopped */

  lost_task_run(&f, "stopping", PNUT_SERVICE_STATE_STATE_STOPPING,
                "ok 2\nconsole starting 7\nlate stopped 0\n");
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 1);
  seen_is(&f, 1, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 2);
  assert_int_equal(f.nseen, 2);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Starting, then stopped */

  lost_task_run(&f, "starting", PNUT_SERVICE_STATE_STATE_STARTING,
                "ok 2\nconsole starting 7\nlate stopped 0\n");
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STARTING, 13, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 2);
  seen_is(&f, 2, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 3);
  assert_int_equal(f.nseen, 3);
  assert_false(f.fake.broken);
  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_who_lost_later
 *
 * Description:
 *   A start Who found before the watch was lost stays early until NxInit
 *   says something about the service.  The new watch lost in turn, before
 *   its list came: the start is published just before the next list's
 *   line that differs.  NxInit's event about the service on the new
 *   watch, before the list: the start is published just before it, as
 *   before a list's line.  Who asked again for the same task while the
 *   list is held back: the table answers, NxInit is not asked, and the
 *   start stays early.
 ****************************************************************************/

/* The new watch lost in turn before its list came, the next held back
 * too; then list_then()
 */

static void relist_lost(FAR struct fixture_s *f)
{
  accepts_kept(f);
  assert_int_equal(write(f->fake.wake[1], "k", 1), 1);
  f->until = relisting_again;
  f->then  = list_then;
}

/* NxInit's event about "late" on the new watch, before the list; then
 * list_then()
 */

static void relist_event(FAR struct fixture_s *f)
{
  fake_set(&f->fake, "late", "stopped", 0, true);
  list_then(f);
}

/* Who asked again for task 12 while the list is held back; then
 * list_then()
 */

static void relist_asked(FAR struct fixture_s *f)
{
  FAR const char *name;

  f->asks[0] = fake_asks(&f->fake);
  f->rets[1] = states_who(&f->states, 12, &name);
  f->asks[1] = fake_asks(&f->fake);
  strlcpy(f->who[0], name != NULL ? name : "", sizeof(f->who[0]));
  list_then(f);
}

static void test_states_who_lost_later(void **state)
{
  struct fixture_s f;

  /* The new watch lost */

  lost_run_after(&f, "ok 2\nconsole ready 7\nlate stopped 0\n", NULL, 0,
                 relist_lost);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 2);
  seen_is(&f, 2, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 3);
  assert_int_equal(f.nseen, 3);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* NxInit's event before the list */

  lost_run_after(&f, "ok 2\nconsole ready 7\nlate stopped 0\n", NULL, 0,
                 relist_event);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 2);
  seen_is(&f, 2, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 3);
  assert_int_equal(f.nseen, 3);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Who again */

  lost_run_after(&f, "ok 2\nconsole ready 7\nlate stopped 0\n", NULL, 0,
                 relist_asked);
  assert_int_equal(f.rets[1], OK);
  assert_string_equal(f.who[0], "late");
  assert_int_equal(f.asks[1], f.asks[0]);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 2);
  seen_is(&f, 2, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 3);
  assert_int_equal(f.nseen, 3);
  assert_false(f.fake.broken);
  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_who_unwatched
 *
 * Description:
 *   Who while the module waits to watch NxInit again, no watch open: what
 *   it finds is held as on a watch (L28), and the new list's line about
 *   the service, the same, publishes it, once.  When the list's line
 *   differs, the list is newer than what Who found: the line is published,
 *   and the table takes it, as for any line read while no whole watch is
 *   open (L39 keeps a start only on a whole watch).
 ****************************************************************************/

/* The watch lost; the module waits to watch again */

static bool unwatched(FAR struct fixture_s *f)
{
  return f->states.fd < 0 && !f->states.current;
}

/* "late" started and found by Who with no watch open; then, the new list
 * held back, list_then()
 */

static void who_unwatched(FAR struct fixture_s *f)
{
  FAR const char *name;

  fake_set(&f->fake, "late", "starting", 12, false);
  f->rets[0] = states_who(&f->states, 12, &name);
  f->rets[1] = f->states.fd < 0;
  accepts_kept(f);
  f->until = relisting_again;
  f->then  = list_then;
}

/* The watch lost, and the new list to be held back; then f->after.  The
 * wait to watch again is made long enough for a step to come in it.
 */

static void watch_lost(FAR struct fixture_s *f)
{
  pthread_mutex_lock(&f->fake.lock);
  f->fake.hold = true;
  pthread_mutex_unlock(&f->fake.lock);

  f->states.backoff = 500;
  assert_int_equal(write(f->fake.wake[1], "k", 1), 1);
  f->until = unwatched;
  f->then  = f->after;
}

static void test_states_who_unwatched(void **state)
{
  FAR struct states_service_s *late;
  struct fixture_s f;

  fixture_setup(&f, "");
  fake_set(&f.fake, "console", "ready", 7, false);
  fake_set(&f.fake, "late", "stopped", 0, false);
  fixture_read(&f);

  f.list  = "ok 2\nconsole ready 7\nlate starting 12\n";
  f.after = who_unwatched;
  f.until = listed;
  f.then  = watch_lost;
  fixture_run(&f);

  assert_int_equal(f.rets[0], OK);
  assert_true(f.rets[1]);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 1);
  seen_is(&f, 1, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 2);
  assert_int_equal(f.nseen, 2);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Task 12 gone before NxInit listed again: the list's line is newer
   * than what Who found, and the table takes it (L41, as built)
   */

  fixture_setup(&f, "");
  fake_set(&f.fake, "console", "ready", 7, false);
  fake_set(&f.fake, "late", "stopped", 0, false);
  fixture_read(&f);

  f.list  = "ok 2\nconsole ready 7\nlate stopped 0\n";
  f.after = who_unwatched;
  f.until = listed;
  f.then  = watch_lost;
  fixture_run(&f);

  assert_int_equal(f.rets[0], OK);
  assert_true(f.rets[1]);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 1);
  seen_is(&f, 1, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 2);
  assert_int_equal(f.nseen, 2);
  late = service(&f, "late");
  assert_non_null(late);
  assert_int_equal(late->state, PNUT_SERVICE_STATE_STATE_STOPPED);
  assert_int_equal(late->pid, 0);
  assert_false(f.fake.broken);
  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_who_older
 *
 * Description:
 *   A start Who finds on a whole watch is kept past NxInit's older lines
 *   about its service (the owner's answer L39).  NxInit tells its
 *   watchers of a new task before it answers "who" about it, and of a
 *   task gone (stopped or restarting, task 0) before the next starts: a
 *   line with another task, or none, read while the start is held, is
 *   older than the start.  It is published as it is; the table keeps the
 *   start, still held, as Get and List answer, and Who answers from it
 *   without asking NxInit.  When the watch is lost then (NxInit drops a
 *   watcher too slow to take a line, here its line about the start), the
 *   start is early, and the new list's line, which differs, publishes it
 *   first (L37): the topic has NxInit's lines in NxInit's order.
 *   NxInit's own line about the start, with its task, publishes it once
 *   and ends the hold, as before; a line after it moves the table.  A new
 *   task held with the state the watch showed, ready or stopping (L43),
 *   is no start: an older line ends its hold as before.
 ****************************************************************************/

/* Lines to the module's watch, as NxInit's; read after the step */

static void watch_send(FAR struct fixture_s *f, FAR const char *lines)
{
  int i;

  pthread_mutex_lock(&f->fake.lock);
  for (i = 0; i < FAKE_CLIENTS; i++)
    {
      if (f->fake.watching[i])
        {
          fake_send(&f->fake, f->fake.clients[i], lines);
        }
    }

  pthread_mutex_unlock(&f->fake.lock);
}

/* Every older line on the topic: the first of its messages */

static bool older_read(FAR struct fixture_s *f)
{
  FAR const char *c;
  int lines = 0;

  for (c = f->older; *c != '\0'; c++)
    {
      lines += *c == '\n';
    }

  return f->nseen >= lines;
}

/* The table once the older lines are read; then f->later */

static void older_kept(FAR struct fixture_s *f)
{
  table_kept(f, 3, "late");
  f->later(f);
}

/* "late"'s older lines sent, not read yet; its task 12 started, with no
 * line yet, and found by Who; then older_kept()
 */

static void who_older(FAR struct fixture_s *f)
{
  FAR const char *name;

  watch_send(f, f->older);
  fake_set(&f->fake, "late", "starting", 12, false);
  f->rets[0] = states_who(&f->states, 12, &name);
  table_kept(f, 1, "late");
  f->until = older_read;
  f->then  = older_kept;
}

/* Who asked again for task 12; then the watch lost */

static void older_asked(FAR struct fixture_s *f)
{
  FAR const char *name;

  f->asks[0] = fake_asks(&f->fake);
  f->rets[5] = states_who(&f->states, 12, &name);
  f->asks[1] = fake_asks(&f->fake);
  strlcpy(f->who[0], name != NULL ? name : "", sizeof(f->who[0]));
  relist_held(f);
}

static bool own_read(FAR struct fixture_s *f)
{
  return topic_has(f, "late", PNUT_SERVICE_STATE_STATE_RESTARTING, 0);
}

/* The table after NxInit's own lines; then the watch lost */

static void own_kept(FAR struct fixture_s *f)
{
  table_kept(f, 6, "late");
  relist_held(f);
}

/* NxInit's own line about the start, then task 12 gone */

static void own_lines(FAR struct fixture_s *f)
{
  fake_set(&f->fake, "late", "starting", 12, true);
  fake_set(&f->fake, "late", "restarting", 0, true);
  f->until = own_read;
  f->then  = own_kept;
}

/* "late" first as the list has it, then who_older() with older's lines,
 * and later; the new list after the loss has task 12 gone
 */

static void older_run(FAR struct fixture_s *f, FAR const char *first,
                      int first_pid, FAR const char *older,
                      CODE void (*later)(FAR struct fixture_s *f))
{
  fixture_setup(f, "");
  fake_set(&f->fake, "console", "ready", 7, false);
  fake_set(&f->fake, "late", first, first_pid, false);
  fixture_read(f);

  f->older = older;
  f->later = later;
  f->list  = "ok 2\nconsole ready 7\nlate stopped 0\n";
  f->after = list_then;
  f->until = listed;
  f->then  = who_older;
  fixture_run(f);

  assert_int_equal(f->rets[0], OK);
}

static void test_states_who_older(void **state)
{
  struct fixture_s f;

  /* Stopped: task 11, starting, has gone; its line is unread when Who
   * finds task 12.  NxInit's lines: stopped 0, starting 12 (not sent: the
   * watch dropped), stopped 0 (task 12 gone too, in the new list).
   */

  older_run(&f, "starting", 11, "event late stopped 0\n", relist_held);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 2);
  seen_is(&f, 2, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 3);
  seen_is(&f, 3, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 4);
  assert_int_equal(f.nseen, 4);
  assert_int_equal(f.rets[1], PNUT_SERVICE_STATE_STATE_STARTING);
  assert_int_equal(f.rets[2], 12);
  assert_int_equal(f.rets[3], PNUT_SERVICE_STATE_STATE_STARTING);
  assert_int_equal(f.rets[4], 12);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* The same, and Who asked again for task 12 after the older line: the
   * table answers, NxInit is not asked
   */

  older_run(&f, "starting", 11, "event late stopped 0\n", older_asked);
  assert_int_equal(f.rets[5], OK);
  assert_string_equal(f.who[0], "late");
  assert_int_equal(f.asks[1], f.asks[0]);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 2);
  seen_is(&f, 2, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 3);
  seen_is(&f, 3, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 4);
  assert_int_equal(f.nseen, 4);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Another task: task 11's start read, the watch dropped at NxInit's
   * next line.  NxInit's lines: starting 11, its task gone and starting
   * 12 (not sent), stopped 0 (the new list).
   */

  older_run(&f, "stopped", 0, "event late starting 11\n", relist_held);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STARTING, 11, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 2);
  seen_is(&f, 2, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 3);
  seen_is(&f, 3, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 4);
  assert_int_equal(f.nseen, 4);
  assert_int_equal(f.rets[3], PNUT_SERVICE_STATE_STATE_STARTING);
  assert_int_equal(f.rets[4], 12);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Started and crashed: NxInit's lines starting 11, restarting 0,
   * starting 12 (not sent), stopped 0 (the new list)
   */

  older_run(&f, "stopped", 0,
            "event late starting 11\nevent late restarting 0\n",
            relist_held);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STARTING, 11, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_RESTARTING, 0, 2);
  seen_is(&f, 2, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 3);
  seen_is(&f, 3, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 4);
  seen_is(&f, 4, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 5);
  assert_int_equal(f.nseen, 5);
  assert_int_equal(f.rets[3], PNUT_SERVICE_STATE_STATE_STARTING);
  assert_int_equal(f.rets[4], 12);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* NxInit's own line about the start comes after the older one: the
   * start once, then its task gone moves the table, and the watch lost
   * makes nothing early
   */

  older_run(&f, "starting", 11, "event late stopped 0\n", own_lines);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 2);
  seen_is(&f, 2, "late", PNUT_SERVICE_STATE_STATE_RESTARTING, 0, 3);
  seen_is(&f, 3, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 4);
  seen_is(&f, 4, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 5);
  assert_int_equal(f.nseen, 5);
  assert_int_equal(f.rets[3], PNUT_SERVICE_STATE_STATE_STARTING);
  assert_int_equal(f.rets[4], 12);
  assert_int_equal(f.rets[6], PNUT_SERVICE_STATE_STATE_RESTARTING);
  assert_int_equal(f.rets[7], 0);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Task 11 ready, as the review's probe: Who's task 12 is held ready,
   * no start (L43), and the older line ends the hold, as before
   */

  older_run(&f, "ready", 11, "event late stopped 0\n", relist_held);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 1);
  seen_is(&f, 1, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 2);
  assert_int_equal(f.nseen, 2);
  assert_int_equal(f.rets[1], PNUT_SERVICE_STATE_STATE_READY);
  assert_int_equal(f.rets[2], 12);
  assert_int_equal(f.rets[3], PNUT_SERVICE_STATE_STATE_STOPPED);
  assert_int_equal(f.rets[4], 0);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Task 11 stopping: task 12 is held stopping, no start either (L43),
   * and the older line ends the hold: the table takes it, and the new
   * list's line, the same, publishes nothing more
   */

  older_run(&f, "stopping", 11, "event late stopped 0\n", relist_held);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 1);
  seen_is(&f, 1, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 2);
  assert_int_equal(f.nseen, 2);
  assert_int_equal(f.rets[1], PNUT_SERVICE_STATE_STATE_STOPPING);
  assert_int_equal(f.rets[2], 12);
  assert_int_equal(f.rets[3], PNUT_SERVICE_STATE_STATE_STOPPED);
  assert_int_equal(f.rets[4], 0);
  assert_false(f.fake.broken);
  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_who_repeated
 *
 * Description:
 *   NxInit says "restarting 0" again when a restart's spawn fails.  While
 *   a start Who found is held on a whole watch, an older line the same as
 *   the last NxInit showed about the service is not published again (the
 *   owner's answer L48), as a line the same as the table is not when no
 *   start is held; the table keeps the start (L39).  The last NxInit
 *   showed is what the table had when Who found the start, then each
 *   older line published.  Two starts found before any line is read, task
 *   12 and then task 13: NxInit's lines about both are published once
 *   each, in its order.
 ****************************************************************************/

/* The older lines read; then NxInit's own line about the start, and
 * another service's change
 */

static void repeat_kept(FAR struct fixture_s *f)
{
  table_kept(f, 3, "late");
  fake_set(&f->fake, "late", "starting", 12, true);
  fake_set(&f->fake, "mark", "ready", 51, true);
  f->until = mark_again;
  f->then  = NULL;
}

/* "late"'s older lines sent, not read yet; its task 12 started, with no
 * line yet, and found by Who; then another service's change, read after
 * the older lines, and repeat_kept()
 */

static void who_repeated(FAR struct fixture_s *f)
{
  FAR const char *name;

  watch_send(f, f->older);
  fake_set(&f->fake, "late", "starting", 12, false);
  f->rets[0] = states_who(&f->states, 12, &name);
  table_kept(f, 1, "late");
  fake_set(&f->fake, "mark", "ready", 50, true);
  f->until = mark_published;
  f->then  = repeat_kept;
}

/* Task 12 started, and found by Who; it crashed, and task 13 started, and
 * was found too; none of NxInit's lines about them read yet.  Then
 * another service's change.
 */

static void who_twice(FAR struct fixture_s *f)
{
  FAR const char *name;

  fake_set(&f->fake, "late", "starting", 12, true);
  f->rets[0] = states_who(&f->states, 12, &name);
  fake_set(&f->fake, "late", "restarting", 0, true);
  fake_set(&f->fake, "late", "starting", 13, true);
  f->rets[5] = states_who(&f->states, 13, &name);
  table_kept(f, 1, "late");
  fake_set(&f->fake, "mark", "ready", 50, true);
  f->until = mark_published;
  f->then  = NULL;
}

/* "late" first as the list has it, then the step who, with f->older */

static void repeat_run(FAR struct fixture_s *f, FAR const char *first,
                       int first_pid, FAR const char *older,
                       CODE void (*who)(FAR struct fixture_s *f))
{
  fixture_setup(f, "");
  fake_set(&f->fake, "console", "ready", 7, false);
  fake_set(&f->fake, "late", first, first_pid, false);
  fixture_read(f);

  f->older = older;
  f->until = listed;
  f->then  = who;
  fixture_run(f);

  assert_int_equal(f->rets[0], OK);
}

static void test_states_who_repeated(void **state)
{
  struct fixture_s f;

  /* The review's probe: the list has "late" restarting, and NxInit says
   * so twice more before its line about task 12.  Neither line changes
   * what NxInit showed: the start alone, at its own line.
   */

  repeat_run(&f, "restarting", 0,
             "event late restarting 0\nevent late restarting 0\n",
             who_repeated);
  seen_is(&f, 0, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 2);
  seen_is(&f, 2, "mark", PNUT_SERVICE_STATE_STATE_READY, 51, 3);
  assert_int_equal(f.nseen, 3);
  assert_int_equal(f.rets[1], PNUT_SERVICE_STATE_STATE_STARTING);
  assert_int_equal(f.rets[2], 12);
  assert_int_equal(f.rets[3], PNUT_SERVICE_STATE_STATE_STARTING);
  assert_int_equal(f.rets[4], 12);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Task 11, starting, crashed, and its restart's spawn failed: the first
   * "restarting 0" is a change, published; the second repeats it
   */

  repeat_run(&f, "starting", 11,
             "event late restarting 0\nevent late restarting 0\n",
             who_repeated);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_RESTARTING, 0, 1);
  seen_is(&f, 1, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 2);
  seen_is(&f, 2, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 3);
  seen_is(&f, 3, "mark", PNUT_SERVICE_STATE_STATE_READY, 51, 4);
  assert_int_equal(f.nseen, 4);
  assert_int_equal(f.rets[3], PNUT_SERVICE_STATE_STATE_STARTING);
  assert_int_equal(f.rets[4], 12);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Another state with the same task, none (stopped while restarting), is
   * another line: published
   */

  repeat_run(&f, "restarting", 0, "event late stopped 0\n", who_repeated);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 1);
  seen_is(&f, 1, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 2);
  seen_is(&f, 2, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 3);
  seen_is(&f, 3, "mark", PNUT_SERVICE_STATE_STATE_READY, 51, 4);
  assert_int_equal(f.nseen, 4);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* The table had task 11 starting: that line again is not published;
   * the same state with another task is another line, published
   */

  repeat_run(&f, "starting", 11,
             "event late starting 11\nevent late starting 10\n",
             who_repeated);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STARTING, 10, 1);
  seen_is(&f, 1, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 2);
  seen_is(&f, 2, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 3);
  seen_is(&f, 3, "mark", PNUT_SERVICE_STATE_STATE_READY, 51, 4);
  assert_int_equal(f.nseen, 4);
  assert_int_equal(f.rets[3], PNUT_SERVICE_STATE_STATE_STARTING);
  assert_int_equal(f.rets[4], 12);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Two starts found, the list having "late" restarting: starting 12,
   * restarting 0 and starting 13, each once
   */

  repeat_run(&f, "restarting", 0, NULL, who_twice);
  assert_int_equal(f.rets[5], OK);
  assert_int_equal(f.rets[1], PNUT_SERVICE_STATE_STATE_STARTING);
  assert_int_equal(f.rets[2], 13);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_RESTARTING, 0, 2);
  seen_is(&f, 2, "late", PNUT_SERVICE_STATE_STATE_STARTING, 13, 3);
  seen_is(&f, 3, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 4);
  assert_int_equal(f.nseen, 4);
  assert_false(f.fake.broken);
  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_who_relisted_same
 *
 * Description:
 *   After a lost watch, a line of the new list the same as the services
 *   topic carried last about its service is not published again (the
 *   owner's answer L54), as for L48's older lines.  "late" restarting is
 *   published; a start Who finds while the new list is read, or while no
 *   watch is open, is held, and the list's line, restarting again,
 *   differs from the start in the table but not from the topic.  The
 *   table takes the line all the same, and the watch's line about the
 *   start publishes it.  What the topic carried is what was published,
 *   not what the table had: a state only a first list showed was not (C
 *   of test_states_who_relisted).  A start Who found before the loss is
 *   published early, just before the line (L37), which then differs from
 *   what the topic carried last, and is published too.  Another state,
 *   or another task, is published.
 ****************************************************************************/

/* A whole list has come on the watch */

static bool watch_whole(FAR struct fixture_s *f)
{
  return f->states.current;
}

/* The table once the list is whole; then the watch's line about "late",
 * if f->next, and another service's change
 */

static void same_listed(FAR struct fixture_s *f)
{
  table_kept(f, 3, "late");
  if (f->next != NULL)
    {
      fake_set(&f->fake, "late", f->next, f->next_pid, true);
    }

  fake_set(&f->fake, "mark", "ready", 50, true);
  f->until = mark_published;
  f->then  = NULL;
}

/* The held list's lines, f->list; then same_listed() */

static void same_list(FAR struct fixture_s *f)
{
  list_send(f, f->list);
  f->until = watch_whole;
  f->then  = same_listed;
}

/* Task 12 of "late" started, with no line yet, and found by Who */

static void same_who(FAR struct fixture_s *f)
{
  FAR const char *name;

  fake_set(&f->fake, "late", "starting", 12, false);
  f->rets[0] = states_who(&f->states, 12, &name);
  table_kept(f, 1, "late");
}

/* Who during the new list, after its line about "console" */

static void same_half_who(FAR struct fixture_s *f)
{
  same_who(f);
  same_list(f);
}

static void same_half(FAR struct fixture_s *f)
{
  list_send(f, "ok 2\nconsole ready 7\n");
  f->until = half_listed;
  f->then  = same_half_who;
}

/* Who while no watch is open; then the new list, held back */

static void same_unwatched(FAR struct fixture_s *f)
{
  same_who(f);
  accepts_kept(f);
  f->until = relisting_again;
  f->then  = same_list;
}

/* Who on the whole watch; then the watch lost, the new list held back */

static void same_before(FAR struct fixture_s *f)
{
  same_who(f);
  relist_held(f);
}

static bool late_told(FAR struct fixture_s *f)
{
  return f->nseen >= 1;
}

/* NxInit's line about "late", f->told, published; then f->later */

static void same_told(FAR struct fixture_s *f)
{
  fake_set(&f->fake, "late", f->told, f->told_pid, true);
  f->until = late_told;
  f->then  = f->later;
}

/* "late" stopped in the first list, then told as told and told_pid; the
 * watch lost by later, after it after; the new list's lines list, and the
 * watch's line next about task 12 (NULL: none)
 */

static void same_run(FAR struct fixture_s *f, FAR const char *told,
                     int told_pid,
                     CODE void (*later)(FAR struct fixture_s *f),
                     CODE void (*after)(FAR struct fixture_s *f),
                     FAR const char *list, FAR const char *next)
{
  fixture_setup(f, "");
  fake_set(&f->fake, "console", "ready", 7, false);
  fake_set(&f->fake, "late", "stopped", 0, false);
  fixture_read(f);

  f->told     = told;
  f->told_pid = told_pid;
  f->later    = later;
  f->after    = after;
  f->list     = list;
  f->next     = next;
  f->next_pid = 12;
  f->until    = listed;
  f->then     = same_told;
  fixture_run(f);

  assert_int_equal(f->rets[0], OK);
}

static void test_states_who_relisted_same(void **state)
{
  struct fixture_s f;

  /* Who during the new list: restarting once, then the start */

  same_run(&f, "restarting", 0, relist_held, same_half,
           "late restarting 0\n", "starting");
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_RESTARTING, 0, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 2);
  seen_is(&f, 2, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 3);
  assert_int_equal(f.nseen, 3);
  assert_int_equal(f.rets[1], PNUT_SERVICE_STATE_STATE_STARTING);
  assert_int_equal(f.rets[2], 12);
  assert_int_equal(f.rets[3], PNUT_SERVICE_STATE_STATE_RESTARTING);
  assert_int_equal(f.rets[4], 0);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Who with no watch open: the same */

  same_run(&f, "restarting", 0, watch_lost, same_unwatched,
           "ok 2\nconsole ready 7\nlate restarting 0\n", "starting");
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_RESTARTING, 0, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 2);
  seen_is(&f, 2, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 3);
  assert_int_equal(f.nseen, 3);
  assert_int_equal(f.rets[3], PNUT_SERVICE_STATE_STATE_RESTARTING);
  assert_int_equal(f.rets[4], 0);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Who before the loss: the start early, then restarting again, then
   * the start the watch's line has
   */

  same_run(&f, "restarting", 0, same_before, same_list,
           "ok 2\nconsole ready 7\nlate restarting 0\n", "starting");
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_RESTARTING, 0, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 2);
  seen_is(&f, 2, "late", PNUT_SERVICE_STATE_STATE_RESTARTING, 0, 3);
  seen_is(&f, 3, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 4);
  seen_is(&f, 4, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 5);
  assert_int_equal(f.nseen, 5);
  assert_int_equal(f.rets[3], PNUT_SERVICE_STATE_STATE_RESTARTING);
  assert_int_equal(f.rets[4], 0);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Another state, no task either: stopped while restarting */

  same_run(&f, "restarting", 0, relist_held, same_half,
           "late stopped 0\n", "starting");
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_RESTARTING, 0, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 2);
  seen_is(&f, 2, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 3);
  seen_is(&f, 3, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 4);
  assert_int_equal(f.nseen, 4);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* Task 11 was published ready, and Who's task 12 is held ready (L43):
   * the list's line, taken before task 12 started, is the same as the
   * topic's last; with a newer task 13, ready too, it is another line
   */

  same_run(&f, "ready", 11, relist_held, same_half, "late ready 11\n",
           NULL);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_READY, 11, 1);
  seen_is(&f, 1, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 2);
  assert_int_equal(f.nseen, 2);
  assert_int_equal(f.rets[1], PNUT_SERVICE_STATE_STATE_READY);
  assert_int_equal(f.rets[2], 12);
  assert_int_equal(f.rets[3], PNUT_SERVICE_STATE_STATE_READY);
  assert_int_equal(f.rets[4], 11);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  same_run(&f, "ready", 11, relist_held, same_half, "late ready 13\n",
           NULL);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_READY, 11, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_READY, 13, 2);
  seen_is(&f, 2, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 3);
  assert_int_equal(f.nseen, 3);
  assert_int_equal(f.rets[1], PNUT_SERVICE_STATE_STATE_READY);
  assert_int_equal(f.rets[2], 12);
  assert_int_equal(f.rets[3], PNUT_SERVICE_STATE_STATE_READY);
  assert_int_equal(f.rets[4], 13);
  assert_false(f.fake.broken);
  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_told
 *
 * Description:
 *   What the services topic carried last about a service (L54) is kept at
 *   each of its publishes, so that a line the topic did not carry last is
 *   published.  "late" restarting is published, then: the start Who
 *   found, published at NxInit's own line about it, and a crash; the stop
 *   a list that does not name the service counts, and a crash; an older
 *   line read while a start is held (L39), then, after a loss and a
 *   second lookup with no watch open, the new list's line, restarting.
 ****************************************************************************/

/* Task 12 found by Who; NxInit's line about it, then its crash */

static void told_crash(FAR struct fixture_s *f)
{
  same_who(f);
  fake_set(&f->fake, "late", "starting", 12, true);
  fake_set(&f->fake, "late", "restarting", 0, true);
  fake_set(&f->fake, "mark", "ready", 50, true);
  f->until = mark_published;
  f->then  = NULL;
}

/* After the new list: "late" back, crashing again */

static void told_back(FAR struct fixture_s *f)
{
  fake_set(&f->fake, "late", "restarting", 0, true);
  fake_set(&f->fake, "mark", "ready", 50, true);
  f->until = mark_published;
  f->then  = NULL;
}

/* "late" gone from NxInit while the watch is lost; then told_back() */

static void told_gone(FAR struct fixture_s *f)
{
  bool last;

  f->rets[0] = OK;
  pthread_mutex_lock(&f->fake.lock);
  last = strcmp(f->fake.table[f->fake.ntable - 1].name, "late") == 0;
  f->fake.ntable--;
  pthread_mutex_unlock(&f->fake.lock);
  assert_true(last);

  accepts_kept(f);
  assert_int_equal(write(f->fake.wake[1], "k", 1), 1);
  f->until = relisted;
  f->then  = told_back;
}

static bool two_seen(FAR struct fixture_s *f)
{
  return f->nseen >= 2;
}

/* With no watch open, task 13 found by Who; then the new list, held back,
 * and the watch's line about task 13
 */

static void told_who13(FAR struct fixture_s *f)
{
  FAR const char *name;

  fake_set(&f->fake, "late", "starting", 13, false);
  f->rets[5] = states_who(&f->states, 13, &name);
  f->next_pid = 13;
  accepts_kept(f);
  f->until = relisting_again;
  f->then  = same_list;
}

/* Task 11's start, unread when Who finds task 12; once it is published,
 * the watch lost, then told_who13()
 */

static void told_older(FAR struct fixture_s *f)
{
  FAR const char *name;

  watch_send(f, "event late starting 11\n");
  fake_set(&f->fake, "late", "starting", 12, false);
  f->rets[0] = states_who(&f->states, 12, &name);
  f->until = two_seen;
  f->then  = watch_lost;
}

static void test_states_told(void **state)
{
  struct fixture_s f;

  same_run(&f, "restarting", 0, told_crash, NULL, NULL, NULL);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_RESTARTING, 0, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 2);
  seen_is(&f, 2, "late", PNUT_SERVICE_STATE_STATE_RESTARTING, 0, 3);
  seen_is(&f, 3, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 4);
  assert_int_equal(f.nseen, 4);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  same_run(&f, "restarting", 0, told_gone, NULL, NULL, NULL);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_RESTARTING, 0, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STOPPED, 0, 2);
  seen_is(&f, 2, "late", PNUT_SERVICE_STATE_STATE_RESTARTING, 0, 3);
  seen_is(&f, 3, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 4);
  assert_int_equal(f.nseen, 4);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  same_run(&f, "restarting", 0, told_older, told_who13,
           "ok 2\nconsole ready 7\nlate restarting 0\n", "starting");
  assert_int_equal(f.rets[5], OK);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_RESTARTING, 0, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_STARTING, 11, 2);
  seen_is(&f, 2, "late", PNUT_SERVICE_STATE_STATE_RESTARTING, 0, 3);
  seen_is(&f, 3, "late", PNUT_SERVICE_STATE_STATE_STARTING, 13, 4);
  seen_is(&f, 4, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 5);
  assert_int_equal(f.nseen, 5);
  assert_int_equal(f.rets[3], PNUT_SERVICE_STATE_STATE_RESTARTING);
  assert_int_equal(f.rets[4], 0);
  assert_false(f.fake.broken);
  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_who_first_list
 *
 * Description:
 *   Who during the first list, after the list's line about the service:
 *   what it finds is held all the same, and nothing is published before
 *   the whole list has come; then the watch's line, the same as the
 *   table, publishes the start, once.  Who before the first list, which
 *   does not name the service: the list has it stopped in the table, and
 *   publishes nothing about it.  Who before the first list, and the watch
 *   lost before the list came: what Who found was not found on a whole
 *   watch, and the new list's line, which differs, publishes nothing
 *   either; the watch's line then publishes the start.
 ****************************************************************************/

/* "late" started after NxInit took the list; the rest of the list, then
 * the watch's lines
 */

static void first_list_who(FAR struct fixture_s *f)
{
  FAR const char *name;

  fake_set(&f->fake, "late", "starting", 12, false);
  f->rets[0] = states_who(&f->states, 12, &name);
  f->rets[1] = f->states.listed;
  list_send(f, "console ready 7\n");
  fake_set(&f->fake, "late", "starting", 12, true);
  fake_set(&f->fake, "late", "ready", 12, true);
  f->until = late_published;
  f->then  = NULL;
}

static void first_list_half(FAR struct fixture_s *f)
{
  list_send(f, "ok 2\nlate stopped 0\n");
  f->until = half_listed;
  f->then  = first_list_who;
}

/* "late" started as NxInit took the list, which does not name it; Who
 * asked before the list, then another service's change
 */

static void who_before_list(FAR struct fixture_s *f)
{
  FAR const char *name;

  fake_set(&f->fake, "late", "starting", 12, false);
  f->rets[0] = states_who(&f->states, 12, &name);
  f->rets[1] = f->states.listed;
  list_send(f, "ok 1\nconsole ready 7\n");
  fake_set(&f->fake, "mark", "ready", 50, true);
  f->until = mark_published;
  f->then  = NULL;
}

static void test_states_who_first_list(void **state)
{
  FAR struct states_service_s *late;
  struct fixture_s f;

  fixture_setup(&f, "");
  fake_set(&f.fake, "console", "ready", 7, false);
  f.fake.hold = true;
  fixture_read(&f);

  f.until = list_held;
  f.then  = first_list_half;
  fixture_run(&f);

  assert_int_equal(f.rets[0], OK);
  assert_false(f.rets[1]);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 1);
  seen_is(&f, 1, "late", PNUT_SERVICE_STATE_STATE_READY, 12, 2);
  assert_int_equal(f.nseen, 2);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* The list does not name "late" */

  fixture_setup(&f, "");
  fake_set(&f.fake, "console", "ready", 7, false);
  f.fake.hold = true;
  fixture_read(&f);

  f.until = list_held;
  f.then  = who_before_list;
  fixture_run(&f);

  assert_int_equal(f.rets[0], OK);
  assert_false(f.rets[1]);
  late = service(&f, "late");
  assert_non_null(late);
  assert_int_equal(late->state, PNUT_SERVICE_STATE_STATE_STOPPED);
  assert_int_equal(late->pid, 0);
  seen_is(&f, 0, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 1);
  assert_int_equal(f.nseen, 1);
  assert_false(f.fake.broken);
  fixture_teardown(&f);

  /* The watch lost before the list came */

  fixture_setup(&f, "");
  fake_set(&f.fake, "console", "ready", 7, false);
  f.fake.hold = true;
  fixture_read(&f);

  f.list     = "ok 2\nconsole ready 7\nlate stopped 0\n";
  f.next     = "starting";
  f.next_pid = 12;
  f.until    = list_held;
  f.then     = relist_who_lost;
  fixture_run(&f);

  assert_int_equal(f.rets[1], OK);
  assert_false(f.rets[2]);
  seen_is(&f, 0, "late", PNUT_SERVICE_STATE_STATE_STARTING, 12, 1);
  seen_is(&f, 1, "mark", PNUT_SERVICE_STATE_STATE_READY, 50, 2);
  assert_int_equal(f.nseen, 2);
  assert_false(f.fake.broken);
  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_ready_who
 *
 * Description:
 *   A program of the table that NxInit's list did not name, found by Who
 *   before the watch has shown it, is waited for as a program started
 *   late: the hold begun before it is given up, and config.ready is told
 *   once it has stayed ready for a whole hold of its own.
 ****************************************************************************/

static bool half_hold(FAR struct fixture_s *f)
{
  return now_ms() - f->mark >= READY_HOLD_MS / 2;
}

/* Five sixths of a hold since "late" was found: the hold begun before it
 * would be over
 */

static bool late_ready_a_while(FAR struct fixture_s *f)
{
  FAR struct states_service_s *late = service(f, "late");

  return late != NULL && late->state == PNUT_SERVICE_STATE_STATE_READY &&
         now_ms() - f->mark >= 5 * READY_HOLD_MS / 6;
}

static void late_held(FAR struct fixture_s *f)
{
  f->rets[2] = f->readies;
  f->mark    = now_ms();
  f->until   = told_relisted;
  f->then    = NULL;
}

static void program_found(FAR struct fixture_s *f)
{
  FAR const char *name;

  f->rets[0] = f->readies;
  fake_set(&f->fake, "late", "starting", 12, false);
  f->rets[1] = states_who(&f->states, 12, &name);
  fake_set(&f->fake, "late", "starting", 12, true);
  fake_set(&f->fake, "late", "ready", 12, true);
  f->mark  = now_ms();
  f->until = late_ready_a_while;
  f->then  = late_held;
}

static void hold_begun(FAR struct fixture_s *f)
{
  f->mark  = now_ms();
  f->until = half_hold;
  f->then  = program_found;
}

static void test_states_ready_who(void **state)
{
  struct fixture_s f;

  fixture_setup(&f, "system states\nlate late\n");
  f.states.config.ready      = ready_counted;
  f.states.config.ready_arg  = &f;
  f.states.config.ready_hold = READY_HOLD_MS;

  fake_set(&f.fake, "system", "ready", 8, false);
  fake_set(&f.fake, "console", "ready", 7, false);

  f.until = listed;
  f.then  = hold_begun;
  fixture_run(&f);

  /* Not told within half a hold of the list, nor within a hold of
   * "late" coming; then told once
   */

  assert_int_equal(f.rets[0], 0);
  assert_int_equal(f.rets[1], OK);
  assert_int_equal(f.rets[2], 0);
  assert_int_equal(f.readies, 1);
  assert_false(f.fake.broken);
  fixture_teardown(&f);
}

/****************************************************************************
 * Name: test_states_ready_task
 *
 * Description:
 *   A new task Who finds for a program the table shows ready, before
 *   NxInit's lines about it are read, is held with "ready" (L43), but the
 *   program has started again: the wait for every program to stay ready
 *   begins again, as at a start (the owner's answer L49).  The wait begun
 *   before would end before the line that says the program crashed is
 *   read, and config.ready, the firmware's confirm (RFC 0013), would be
 *   told.  With no line after, the wait begun at the lookup ends a hold
 *   later, and config.ready is told.  A new task of a service that is no
 *   program (a shell) makes no wait begin again, as its start does not.
 *   The hold is longer than READY_HOLD_MS: the steps come late on a busy
 *   machine, and the simulator.
 ****************************************************************************/

#define TASK_HOLD_MS 600

static int ready_timed(FAR void *arg)
{
  FAR struct fixture_s *f = arg;

  if (f->readies++ == 0)
    {
      f->told_at = now_ms();
    }

  return 0;
}

static bool readied(FAR struct fixture_s *f)
{
  return f->readies > 0;
}

/* Two thirds of a hold since the lookup: the wait begun at the list, half
 * a hold before the lookup, is over
 */

static bool found_a_while(FAR struct fixture_s *f)
{
  return now_ms() - f->mark >= 2 * TASK_HOLD_MS / 3;
}

/* Told or not by then; then NxInit's lines about "late": its task 11
 * crashed, task 12 started and ready
 */

static void found_lines(FAR struct fixture_s *f)
{
  f->rets[4] = f->readies;
  fake_set(&f->fake, "late", "restarting", 0, true);
  fake_set(&f->fake, "late", "starting", 12, true);
  fake_set(&f->fake, "late", "ready", 12, true);
  f->until = readied;
  f->then  = NULL;
}

/* A new task of service name found by Who, NxInit's lines about it not
 * sent yet; the table then, and when
 */

static void found_task(FAR struct fixture_s *f, FAR const char *name,
                       int pid)
{
  FAR const char *found;

  f->rets[0] = f->readies;
  fake_set(&f->fake, name, "starting", pid, false);
  f->mark    = now_ms();
  f->rets[1] = states_who(&f->states, pid, &found);
  table_kept(f, 2, name);
}

static void program_restarted(FAR struct fixture_s *f)
{
  found_task(f, "late", 12);
  f->until = found_a_while;
  f->then  = found_lines;
}

/* A program's new task, or a shell's, and no line after */

static void program_alone(FAR struct fixture_s *f)
{
  found_task(f, "late", 12);
  f->until = readied;
  f->then  = NULL;
}

static void shell_restarted(FAR struct fixture_s *f)
{
  found_task(f, "console", 9);
  f->until = readied;
  f->then  = NULL;
}

static bool task_half_hold(FAR struct fixture_s *f)
{
  return now_ms() - f->mark >= TASK_HOLD_MS / 2;
}

/* Half a hold after the list: f->after */

static void half_held(FAR struct fixture_s *f)
{
  f->mark  = now_ms();
  f->until = task_half_hold;
  f->then  = f->after;
}

static void ready_task_run(FAR struct fixture_s *f,
                           CODE void (*after)(FAR struct fixture_s *f))
{
  fixture_setup(f, "system states\nlate late\n");
  f->states.config.ready      = ready_timed;
  f->states.config.ready_arg  = f;
  f->states.config.ready_hold = TASK_HOLD_MS;

  fake_set(&f->fake, "system", "ready", 8, false);
  fake_set(&f->fake, "late", "ready", 11, false);
  fake_set(&f->fake, "console", "ready", 7, false);

  f->after = after;
  f->until = listed;
  f->then  = half_held;
  fixture_run(f);

  /* Not told before the lookup; the new task held with "ready" */

  assert_int_equal(f->rets[0], 0);
  assert_int_equal(f->rets[1], OK);
  assert_int_equal(f->rets[2], PNUT_SERVICE_STATE_STATE_READY);
  assert_int_equal(f->readies, 1);
  assert_false(f->fake.broken);
}

static void test_states_ready_task(void **state)
{
  struct fixture_s f;

  /* A program's: not told in the hold after the lookup; told a hold
   * after NxInit's line that has it ready, sent two thirds of a hold
   * after the lookup
   */

  ready_task_run(&f, program_restarted);
  assert_int_equal(f.rets[3], 12);
  assert_int_equal(f.rets[4], 0);
  assert_true(f.told_at - f.mark >= 2 * TASK_HOLD_MS / 3 + TASK_HOLD_MS);
  fixture_teardown(&f);

  /* A program's, and no line after: told a hold after the lookup */

  ready_task_run(&f, program_alone);
  assert_int_equal(f.rets[3], 12);
  assert_true(f.told_at - f.mark >= TASK_HOLD_MS);
  fixture_teardown(&f);

  /* A shell's: told when the wait begun at the list ends */

  ready_task_run(&f, shell_restarted);
  assert_int_equal(f.rets[3], 9);
  assert_true(f.told_at - f.mark < TASK_HOLD_MS);
  fixture_teardown(&f);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_states_programs),
    cmocka_unit_test(test_states_watch),
    cmocka_unit_test(test_states_ready),
    cmocka_unit_test(test_states_ready_relisted),
    cmocka_unit_test(test_states_halt),
    cmocka_unit_test(test_states_who),
    cmocka_unit_test(test_states_who_unanswered),
    cmocka_unit_test(test_states_calls),
    cmocka_unit_test(test_states_conns),
    cmocka_unit_test(test_states_who_named),
    cmocka_unit_test(test_states_long_name),
    cmocka_unit_test(test_states_origin),
    cmocka_unit_test(test_states_who_published),
    cmocka_unit_test(test_states_who_restarting),
    cmocka_unit_test(test_states_who_order),
    cmocka_unit_test(test_states_who_relisted),
    cmocka_unit_test(test_states_who_lost),
    cmocka_unit_test(test_states_who_lost_differs),
    cmocka_unit_test(test_states_who_lost_task),
    cmocka_unit_test(test_states_who_lost_later),
    cmocka_unit_test(test_states_who_unwatched),
    cmocka_unit_test(test_states_who_older),
    cmocka_unit_test(test_states_who_repeated),
    cmocka_unit_test(test_states_who_relisted_same),
    cmocka_unit_test(test_states_told),
    cmocka_unit_test(test_states_who_first_list),
    cmocka_unit_test(test_states_ready_who),
    cmocka_unit_test(test_states_ready_task),
  };

  return cmocka_run_group_tests_name("states", tests, NULL, NULL);
}
