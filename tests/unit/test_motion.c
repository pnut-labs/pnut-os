/****************************************************************************
 * pnut-os/tests/unit/test_motion.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Motion (RFC 0036) against a fake hub, whose sensors the test makes say
 * things.  What the hub lacks, Motion says it cannot tell; still or
 * moving, and the facing read from the accelerometer, which is on only
 * meanwhile; today's steps counted from the hub's count, kept across a
 * restart of Motion and of the hub, and started again at local midnight;
 * activity; gestures; the settings turning sensors off.
 *
 * And the shake for a new key (RFC 0039), a hand's readings said at every
 * step: how long the device moved, its pauses left out, and how long it has
 * been still; what the others are told meanwhile and right after; who may
 * have it, one at a time, whatever another program asks; a caller that
 * goes, or asks again; no accelerometer, or one that fails.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/module.h>
#include <pnut/timer.h>
#include <pnut/topic.h>

#include "pnut/services.pnut.h"
#include "pnut/settings.pnut.h"

#include "motion.h"
#include "settings.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MOTION_SERVICE "motion"
#define MOTION_STATES  "services"
#define BIT(s)         (1u << (s))
#define G              9.80665f

#define ACT(k)         PNUT_MOTION_ACTIVITY_KIND_MOTION_ACTIVITY_##k
#define MOVEMENT(k)    PNUT_MOTION_MOVEMENT_MOTION_MOVEMENT_##k
#define FACING(k)      PNUT_MOTION_FACING_MOTION_FACING_##k

/* 10 s before local midnight, an hour east of UTC */

#define EVENING        (20405 * 86400 + 86390 - 3600)
#define SUMMER_DAY     20300      /* 2025-07-31, in CEST */
#define SUMMER_EVENING (SUMMER_DAY * 86400 + 86390 - 7200)

#define TICK           20         /* Between two of the test's steps, ms */
#define SHAKES         5          /* The test's shakes at once */

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct mot_s;
typedef CODE bool (*mot_step_t)(FAR struct mot_s *t);

/* What the hand that holds the device does: the accelerometer's readings,
 * one a step while it is open
 */

enum hand_e
{
  HAND_NONE = 0,                  /* No readings */
  HAND_REST,                      /* Held, turned over now and then */
  HAND_SHAKE                      /* Back and forth: a strong reading at
                                   * each turn, every fifth */
};

/* A shake, as its caller sees it */

struct shake_s
{
  FAR struct mot_s *t;
  FAR struct pnut_motion_client_s *client;
  uint16_t stream;
  bool hold;                      /* Give no credit back */
  bool answered;
  int status;
  uint32_t code;
  int items;
  int ended;                      /* Its end's status, once it ended */
  pnut_motion_shaking_t first;
  pnut_motion_shaking_t item;
};

struct mot_s
{
  FAR struct pnut_loop_s *loop;
  mot_step_t steps;
  int last;
  int step;
  struct motion_s mo;
  struct settings_s settings;
  struct pnut_module_s module;
  struct pnut_motion_client_s client;
  struct pnut_settings_client_s set;
  struct pnut_motion_info_reader_s reader;
  struct pnut_motion_gesture_reader_s greader;
  FAR struct pnut_publisher_s *time_pub;
  char dir[64];
  char sdir[80];
  bool connected;                 /* To Motion and Settings */
  bool set_connected;

  bool answered;                  /* The last call's answer came */
  int status;
  uint32_t code;
  pnut_motion_steps_t steps_out;
  pnut_motion_activity_t act_out;
  pnut_motion_abilities_t abilities;
  bool set_done;

  pnut_motion_info_t info;
  int infos;
  pnut_motion_gesture_t gesture;
  int gestures;

  /* A stream following steps or the activity */

  uint16_t stream;
  uint16_t act_stream;
  int items;
  int ended;                      /* Its end's status, once it ended */
  pnut_motion_steps_t step_item;
  pnut_motion_activity_t act_item;

  /* Who shakes: the system UI's connection, or the first one; the fake
   * Service states; what the hand does
   */

  struct pnut_motion_client_s ui;
  bool ui_open;
  bool ui_connected;
  struct shake_s shakes[SHAKES];
  struct pnut_module_s states_module;
  struct pnut_services_server_s states;
  bool hold_who;                  /* Who is answered by the steps */
  struct pnut_request_s who[SHAKES];
  int nwho;
  bool denied;
  bool shell;
  int who_status;
  int asked;
  uint8_t hand;                   /* enum hand_e */
  int readings;
  uint64_t from;                  /* Times the steps keep, ms */
  uint64_t to;
  uint32_t moved;
  int seen;

  /* The fake hub: a pipe for each sensor open, written by the worker */

  pthread_mutex_t lock;
  uint32_t absent;
  uint32_t fail_open;             /* Fail an open once: -EIO */
  uint32_t fail_read;             /* Fail a read once: -EIO */
  int pipe[MOTION_NSENSORS][2];
  bool opened[MOTION_NSENSORS];
  int opens[MOTION_NSENSORS];
  uint32_t latency[MOTION_NSENSORS];
  uint32_t interval[MOTION_NSENSORS];
  bool gate;                      /* No sensor opens until it is off */
  bool stopped;                   /* The step stopped Motion */
  int save_fd;                    /* A held save's other end; 0: none */
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void mot_ui_connected(FAR struct pnut_motion_client_s *client,
                             bool connected, FAR void *arg);

/****************************************************************************
 * Private Data
 ****************************************************************************/

static time_t g_now;
static uint32_t g_save_ms = 100;  /* Motion's saves of a changed count */
static uint32_t g_retry_ms = 100; /* And its wait after the hub failed */
static uint32_t g_shake_ms;       /* The longest shake; 0: as shipped */
static uint32_t g_fail_open;      /* The fake hub's next run's */
static bool g_gate;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static time_t fake_now(void)
{
  return g_now != 0 ? g_now : time(NULL);
}

static int fake_open(FAR void *arg, int sensor, uint32_t latency_ms)
{
  FAR struct mot_s *t = arg;
  int ret;

  pthread_mutex_lock(&t->lock);
  while (t->gate)
    {
      pthread_mutex_unlock(&t->lock);
      usleep(1000);
      pthread_mutex_lock(&t->lock);
    }

  if ((t->absent & BIT(sensor)) != 0)
    {
      ret = -ENODEV;
    }
  else if ((t->fail_open & BIT(sensor)) != 0)
    {
      t->fail_open &= ~BIT(sensor);
      ret = -EIO;
    }
  else
    {
      assert_false(t->opened[sensor]);
      assert_int_equal(pipe(t->pipe[sensor]), 0);
      assert_int_equal(fcntl(t->pipe[sensor][0], F_SETFL, O_NONBLOCK), 0);
      t->opened[sensor]  = true;
      t->latency[sensor] = latency_ms;
      t->interval[sensor] = 0;
      t->opens[sensor]++;
      ret = t->pipe[sensor][0];
    }

  pthread_mutex_unlock(&t->lock);
  return ret;
}

static void fake_close(FAR void *arg, int sensor, int fd)
{
  FAR struct mot_s *t = arg;

  pthread_mutex_lock(&t->lock);
  assert_true(t->opened[sensor]);
  assert_int_equal(fd, t->pipe[sensor][0]);
  close(t->pipe[sensor][0]);
  close(t->pipe[sensor][1]);
  t->opened[sensor] = false;
  pthread_mutex_unlock(&t->lock);
}

static int fake_read(FAR void *arg, int sensor, int fd,
                     FAR struct motion_event_s *ev)
{
  FAR struct mot_s *t = arg;
  bool fail;
  ssize_t n;

  pthread_mutex_lock(&t->lock);
  fail = (t->fail_read & BIT(sensor)) != 0;
  t->fail_read &= ~BIT(sensor);
  pthread_mutex_unlock(&t->lock);
  if (fail)
    {
      return -EIO;
    }

  n = read(fd, ev, sizeof(*ev));
  return n == sizeof(*ev) ? 1 : 0;
}

static int fake_batch(FAR void *arg, int sensor, int fd, uint32_t latency_ms)
{
  FAR struct mot_s *t = arg;

  pthread_mutex_lock(&t->lock);
  t->latency[sensor] = latency_ms;
  pthread_mutex_unlock(&t->lock);
  return 0;
}

static int fake_interval(FAR void *arg, int sensor, int fd, uint32_t ms)
{
  FAR struct mot_s *t = arg;

  pthread_mutex_lock(&t->lock);
  assert_true(t->opened[sensor]);
  t->interval[sensor] = ms;
  pthread_mutex_unlock(&t->lock);
  return 0;
}

static const struct motion_hub_ops_s g_fake =
{
  fake_open,
  fake_close,
  fake_read,
  fake_batch,
  fake_interval
};

/* The fake Service states: Who alone, asked for the shake's permission */

static void fake_say_who(FAR struct mot_s *t,
                         FAR const struct pnut_request_s *req,
                         bool permitted)
{
  pnut_services_who_reply_t out;

  memset(&out, 0, sizeof(out));
  strlcpy(out.name, t->shell ? "" : "ui", sizeof(out.name));
  out.shell     = t->shell;
  out.permitted = permitted;
  pnut_services_who_reply(&t->states, req, PNUT_STATUS_OK, &out);
}

static void fake_who(FAR struct pnut_services_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_services_who_request_t *in,
                     FAR void *arg)
{
  FAR struct mot_s *t = arg;

  assert_int_equal(in->pid, getpid());
  assert_string_equal(in->permission, "motion.shake");
  t->asked++;
  if (t->hold_who)
    {
      assert_true(t->nwho < SHAKES);
      t->who[t->nwho++] = *req;
      return;
    }

  if (t->who_status != PNUT_STATUS_OK)
    {
      pnut_services_fail(server, req, t->who_status, 0, "cannot tell");
      return;
    }

  fake_say_who(t, req, !t->denied);
}

static const struct pnut_services_handlers_s g_states =
{
  .who = fake_who
};

static bool is_open(FAR struct mot_s *t, int sensor)
{
  bool open;

  pthread_mutex_lock(&t->lock);
  open = t->opened[sensor];
  pthread_mutex_unlock(&t->lock);
  return open;
}

static uint32_t latency(FAR struct mot_s *t, int sensor)
{
  uint32_t ms;

  pthread_mutex_lock(&t->lock);
  ms = t->latency[sensor];
  pthread_mutex_unlock(&t->lock);
  return ms;
}

/* What the hub's sensor says */

static void say(FAR struct mot_s *t, int sensor, uint32_t value, float x,
                float y, float z)
{
  struct motion_event_s ev;

  assert_true(is_open(t, sensor));
  memset(&ev, 0, sizeof(ev));
  ev.value = value;
  ev.x     = x;
  ev.y     = y;
  ev.z     = z;
  assert_int_equal(write(t->pipe[sensor][1], &ev, sizeof(ev)),
                   sizeof(ev));
}

static void say_accel(FAR struct mot_s *t, float x, float y, float z)
{
  int i;

  for (i = 0; i < MOTION_SAMPLES; i++)
    {
      say(t, MOTION_SENSOR_ACCEL, 0, x, y, z);
    }
}

/* Calls */

static void mot_failed(FAR struct mot_s *t, int status,
                       FAR const pnut_error_t *err)
{
  t->status   = status;
  t->code     = err != NULL ? err->code : 0;
  t->answered = true;
}

static void mot_steps_done(FAR struct pnut_motion_client_s *client,
                           int status, FAR const pnut_motion_steps_t *out,
                           FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mot_s *t = arg;

  if (out != NULL)
    {
      t->steps_out = *out;
    }

  mot_failed(t, status, err);
}

static void mot_steps(FAR struct mot_s *t)
{
  pnut_motion_steps_request_t req;

  memset(&req, 0, sizeof(req));
  memset(&t->steps_out, 0, sizeof(t->steps_out));
  t->answered = false;
  assert_int_equal(pnut_motion_steps(&t->client, &req, 5000,
                                     mot_steps_done, t), 0);
}

static void mot_activity_done(FAR struct pnut_motion_client_s *client,
                              int status,
                              FAR const pnut_motion_activity_t *out,
                              FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mot_s *t = arg;

  if (out != NULL)
    {
      t->act_out = *out;
    }

  mot_failed(t, status, err);
}

static void mot_activity(FAR struct mot_s *t)
{
  pnut_motion_activity_request_t req;

  memset(&req, 0, sizeof(req));
  memset(&t->act_out, 0, sizeof(t->act_out));
  t->answered = false;
  assert_int_equal(pnut_motion_activity(&t->client, &req, 5000,
                                        mot_activity_done, t), 0);
}

static void mot_abilities_done(FAR struct pnut_motion_client_s *client,
                               int status,
                               FAR const pnut_motion_abilities_t *out,
                               FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mot_s *t = arg;

  if (out != NULL)
    {
      t->abilities = *out;
    }

  mot_failed(t, status, err);
}

static void mot_abilities(FAR struct mot_s *t)
{
  pnut_motion_abilities_request_t req;

  memset(&req, 0, sizeof(req));
  memset(&t->abilities, 0, sizeof(t->abilities));
  t->answered = false;
  assert_int_equal(pnut_motion_abilities(&t->client, &req, 5000,
                                         mot_abilities_done, t), 0);
}

static void mot_opened(FAR struct pnut_motion_client_s *client, int status,
                       FAR const pnut_error_t *err, FAR void *arg)
{
  mot_failed(arg, status, err);
}

static void mot_step_item(FAR struct pnut_motion_client_s *client,
                          int status, FAR const pnut_motion_steps_t *item,
                          FAR void *arg)
{
  FAR struct mot_s *t = arg;

  if (item == NULL)
    {
      t->ended = status;
      return;
    }

  t->step_item = *item;
  t->items++;
  pnut_motion_follow_steps_credit(client, t->stream, 1);
}

static void mot_follow_steps(FAR struct mot_s *t)
{
  pnut_motion_steps_request_t req;

  memset(&req, 0, sizeof(req));
  t->answered = false;
  t->items    = 0;
  t->ended    = 0;
  assert_int_equal(pnut_motion_follow_steps(&t->client, &req, 2, 5000,
                                            mot_opened, mot_step_item, t,
                                            &t->stream), 0);
}

static void mot_act_item(FAR struct pnut_motion_client_s *client,
                         int status, FAR const pnut_motion_activity_t *item,
                         FAR void *arg)
{
  FAR struct mot_s *t = arg;

  if (item == NULL)
    {
      t->ended = status;
      return;
    }

  t->act_item = *item;
  t->items++;
  pnut_motion_follow_activity_credit(client, t->act_stream, 1);
}

static void mot_follow_activity(FAR struct mot_s *t)
{
  pnut_motion_activity_request_t req;

  memset(&req, 0, sizeof(req));
  t->answered = false;
  t->items    = 0;
  t->ended    = 0;
  assert_int_equal(pnut_motion_follow_activity(&t->client, &req, 2, 5000,
                                               mot_opened, mot_act_item, t,
                                               &t->act_stream), 0);
}

static uint64_t mono_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static void mot_shake_opened(FAR struct pnut_motion_client_s *client,
                             int status, FAR const pnut_error_t *err,
                             FAR void *arg)
{
  FAR struct shake_s *shake = arg;

  shake->status   = status;
  shake->code     = err != NULL ? err->code : 0;
  shake->answered = true;
}

static void mot_shake_item(FAR struct pnut_motion_client_s *client,
                           int status, FAR const pnut_motion_shaking_t *item,
                           FAR void *arg)
{
  FAR struct shake_s *shake = arg;

  if (item == NULL)
    {
      shake->ended = status;
      return;
    }

  if (shake->items == 0)
    {
      shake->first = *item;
    }

  shake->item = *item;
  shake->items++;
  if (!shake->hold)
    {
      pnut_motion_shake_credit(client, shake->stream, 1);
    }
}

/* Shake: the system UI (0), or another program (the others) */

static FAR struct shake_s *mot_shake(FAR struct mot_s *t, int who)
{
  FAR struct shake_s *shake = &t->shakes[who];
  pnut_motion_shake_request_t req;

  memset(&req, 0, sizeof(req));
  memset(shake, 0, sizeof(*shake));
  shake->t      = t;
  shake->client = who == 0 ? &t->ui : &t->client;
  assert_int_equal(pnut_motion_shake(shake->client, &req, 1, 5000,
                                     mot_shake_opened, mot_shake_item,
                                     shake, &shake->stream), 0);
  return shake;
}

static void mot_shake_cancel(FAR struct shake_s *shake)
{
  assert_int_equal(pnut_motion_shake_cancel(shake->client, shake->stream),
                   0);
}

static void mot_gate(FAR struct mot_s *t, bool on)
{
  pthread_mutex_lock(&t->lock);
  t->gate = on;
  pthread_mutex_unlock(&t->lock);
}

/* The system UI's connection goes, and another comes: the steps wait for
 * it
 */

static void mot_ui_goes(FAR struct mot_s *t)
{
  pnut_motion_disconnect(&t->ui);
  t->ui_open = false;
}

static void mot_ui_comes(FAR struct mot_s *t)
{
  t->ui_connected = false;
  t->ui_open      = true;
  assert_int_equal(pnut_motion_connect(t->loop, MOTION_SERVICE,
                                       mot_ui_connected, t, &t->ui), 0);
}

/* Motion's next save holds the worker until it is let go: the file it
 * writes first is a pipe nobody reads yet.  It fails then, since a pipe
 * cannot be synced.
 */

static void mot_hold_save(FAR struct mot_s *t)
{
  char path[96];

  snprintf(path, sizeof(path), "%s/steps.new", t->dir);
  assert_int_equal(mkfifo(path, 0600), 0);
  t->save_fd = -1;
}

static void mot_let_save(FAR struct mot_s *t)
{
  char path[96];

  if (t->save_fd < 0)
    {
      snprintf(path, sizeof(path), "%s/steps.new", t->dir);
      t->save_fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    }
}

/* The hand's reading of this step */

static void mot_hand(FAR struct mot_s *t)
{
  int n;

  if (t->hand == HAND_NONE || !is_open(t, MOTION_SENSOR_ACCEL))
    {
      return;
    }

  n = t->readings++;
  if (t->hand == HAND_SHAKE && n % 5 == 0)
    {
      say(t, MOTION_SENSOR_ACCEL, 0, n % 10 == 0 ? 15.0f : -15.0f, 0.4f, G);
    }
  else if (n % 40 < 20)
    {
      say(t, MOTION_SENSOR_ACCEL, 0, 0.3f, -0.2f, G);
    }
  else
    {
      say(t, MOTION_SENSOR_ACCEL, 0, 0.2f, -G, 0.5f);
    }
}

static void mot_set_done(FAR struct pnut_settings_client_s *client,
                         int status, FAR const pnut_settings_reply_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mot_s *t = arg;

  assert_int_equal(status, PNUT_STATUS_OK);
  t->set_done = true;
}

static void mot_set(FAR struct mot_s *t, FAR const char *key, bool on)
{
  pnut_settings_set_request_t req;

  memset(&req, 0, sizeof(req));
  strlcpy(req.owner, PNUT_MOTION_SETTINGS_OWNER, sizeof(req.owner));
  strlcpy(req.key, key, sizeof(req.key));
  req.has_value               = true;
  req.value.which_value       = PNUT_SETTING_VALUE_BOOLEAN_TAG;
  req.value.value.boolean     = on;
  t->set_done = false;
  assert_int_equal(pnut_settings_set(&t->set, &req, 0, mot_set_done, t),
                   0);
}

static void mot_time_rule(FAR struct mot_s *t, int source, int32_t offset,
                          FAR const char *rule)
{
  pnut_time_change_t msg;

  memset(&msg, 0, sizeof(msg));
  msg.source = source;
  msg.offset = offset;
  msg.seq    = 1;
  strlcpy(msg.rule, rule, sizeof(msg.rule));
  assert_int_equal(pnut_time_change_publish(t->time_pub, &msg), 0);
}

static void mot_time(FAR struct mot_s *t, int source, int32_t offset)
{
  mot_time_rule(t, source, offset, "");
}

/****************************************************************************
 * Name: mot_abilities_steps
 *
 * Description:
 *   A hub without activity and glances: Motion says so, and opens the rest
 *   the settings want; the accelerometer only until it tells the facing.
 *
 ****************************************************************************/

static bool mot_lacks(FAR struct mot_s *t)
{
  switch (t->step)
    {
      case 0:
        if (!t->mo.started)
          {
            return false;
          }

        mot_abilities(t);
        return true;

      case 1:
        if (!t->answered)
          {
            return false;
          }

        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_true(t->abilities.still);
        assert_true(t->abilities.facing);
        assert_true(t->abilities.steps);
        assert_false(t->abilities.activity);
        assert_true(t->abilities.picked_up);
        assert_false(t->abilities.glance);
        mot_activity(t);
        return true;

      case 2:
        if (!t->answered)
          {
            return false;
          }

        assert_int_equal(t->status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(t->code, PNUT_MOTION_ERROR_CODE_NOT_ABLE);
        assert_true(is_open(t, MOTION_SENSOR_STILL));
        assert_true(is_open(t, MOTION_SENSOR_MOVING));
        assert_true(is_open(t, MOTION_SENSOR_TILT));
        assert_true(is_open(t, MOTION_SENSOR_STEPS));
        assert_true(is_open(t, MOTION_SENSOR_PICKUP));
        assert_true(is_open(t, MOTION_SENSOR_ACCEL));
        assert_int_equal(latency(t, MOTION_SENSOR_STEPS), 60000);
        say_accel(t, 0.3f, -0.2f, G);
        return true;

      case 3:
        if (t->info.facing != FACING(UP))
          {
            return false;
          }

        assert_false(is_open(t, MOTION_SENSOR_ACCEL));
        assert_int_equal(t->info.movement, MOVEMENT(UNKNOWN));
        return true;
    }

  return false;
}

/****************************************************************************
 * Name: mot_still
 *
 * Description:
 *   Moving, then still: the accelerometer read again for the facing; an
 *   angle changed with no readings given up after a while.
 *
 ****************************************************************************/

static bool mot_still(FAR struct mot_s *t)
{
  switch (t->step)
    {
      case 0:
        if (!t->mo.started || !is_open(t, MOTION_SENSOR_ACCEL))
          {
            return false;
          }

        say_accel(t, 0.5f, G, 0.4f);
        return true;

      case 1:
        if (t->info.facing != FACING(UPRIGHT) ||
            is_open(t, MOTION_SENSOR_ACCEL))
          {
            return false;
          }

        say(t, MOTION_SENSOR_MOVING, 1, 0, 0, 0);
        return true;

      case 2:
        if (t->info.movement != MOVEMENT(MOVING))
          {
            return false;
          }

        assert_false(is_open(t, MOTION_SENSOR_ACCEL));
        say(t, MOTION_SENSOR_STILL, 1, 0, 0, 0);
        return true;

      case 3:
        if (t->info.movement != MOVEMENT(STILL) ||
            !is_open(t, MOTION_SENSOR_ACCEL))
          {
            return false;
          }

        say_accel(t, 0.1f, 0.2f, -G);
        return true;

      case 4:
        if (t->info.facing != FACING(DOWN) ||
            is_open(t, MOTION_SENSOR_ACCEL))
          {
            return false;
          }

        say(t, MOTION_SENSOR_TILT, 1, 0, 0, 0);
        return true;

      case 5:
        if (!is_open(t, MOTION_SENSOR_ACCEL))
          {
            return false;
          }

        return true;

      case 6:

        /* No readings: closed after a while, the facing as it was */

        if (is_open(t, MOTION_SENSOR_ACCEL))
          {
            return false;
          }

        assert_int_equal(t->info.facing, FACING(DOWN));
        assert_int_equal(t->opens[MOTION_SENSOR_ACCEL], 3);
        return true;
    }

  return false;
}

/****************************************************************************
 * Name: mot_count, mot_recount
 *
 * Description:
 *   Steps from the hub's count; followed, the hub holds them less long.
 *   Then, Motion started again: the count kept, the hub's going on, and
 *   the hub started again.
 *
 ****************************************************************************/

static bool mot_count(FAR struct mot_s *t)
{
  switch (t->step)
    {
      case 0:
        if (!t->mo.started)
          {
            return false;
          }

        mot_steps(t);
        return true;

      case 1:
        if (!t->answered)
          {
            return false;
          }

        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->steps_out.count, 0);
        assert_int_equal(t->steps_out.changed, 0);
        say(t, MOTION_SENSOR_STEPS, 10, 0, 0, 0);
        mot_follow_steps(t);
        return true;

      case 2:
        if (t->items < 1 || t->step_item.count != 10)
          {
            return false;
          }

        assert_int_equal(latency(t, MOTION_SENSOR_STEPS), 2000);
        assert_int_equal(t->step_item.changed, g_now);
        say(t, MOTION_SENSOR_STEPS, 25, 0, 0, 0);
        return true;

      case 3:
        if (t->step_item.count != 25)
          {
            return false;
          }

        assert_int_equal(pnut_motion_follow_steps_cancel(&t->client,
                                                         t->stream), 0);
        return true;

      case 4:
        if (latency(t, MOTION_SENSOR_STEPS) != 60000)
          {
            return false;
          }

        mot_steps(t);
        return true;

      case 5:
        if (!t->answered)
          {
            return false;
          }

        assert_int_equal(t->steps_out.count, 25);
        return true;
    }

  return false;
}

static bool mot_recount(FAR struct mot_s *t)
{
  switch (t->step)
    {
      case 0:
        if (!t->mo.started)
          {
            return false;
          }

        mot_steps(t);
        return true;

      case 1:
        if (!t->answered)
          {
            return false;
          }

        assert_int_equal(t->steps_out.count, 25);
        say(t, MOTION_SENSOR_STEPS, 31, 0, 0, 0);    /* The hub went on */
        say(t, MOTION_SENSOR_STEPS, 4, 0, 0, 0);     /* It started again */
        return true;

      case 2:
        if (t->mo.steps.count != 35)
          {
            return false;
          }

        assert_int_equal(t->mo.steps.hub_last, 4);
        return true;
    }

  return false;
}

/****************************************************************************
 * Name: mot_midnight
 *
 * Description:
 *   No day while the clock has no source, then today's; the count starts
 *   again at local midnight, which a follower hears.
 *
 ****************************************************************************/

static bool mot_midnight(FAR struct mot_s *t)
{
  switch (t->step)
    {
      case 0:
        if (!t->mo.started)
          {
            return false;
          }

        say(t, MOTION_SENSOR_STEPS, 100, 0, 0, 0);
        return true;

      case 1:
        if (t->mo.steps.count != 100)
          {
            return false;
          }

        assert_int_equal(t->mo.steps.day, -1);
        mot_time(t, PNUT_TIME_INFO_SOURCE_NONE, 3600);
        t->items = 0;
        return true;

      case 2:

        /* A clock never set tells no day, however long it waits */

        if (++t->items < 10)
          {
            return false;
          }

        assert_int_equal(t->mo.steps.day, -1);
        mot_time(t, PNUT_TIME_INFO_SOURCE_NETWORK, 3600);
        return true;

      case 3:
        if (t->mo.steps.day != 20405)
          {
            return false;
          }

        /* Counted before the day was known: today's */

        mot_follow_steps(t);
        return true;

      case 4:
        if (t->items < 1)
          {
            return false;
          }

        assert_int_equal(t->step_item.count, 100);
        say(t, MOTION_SENSOR_STEPS, 150, 0, 0, 0);
        return true;

      case 5:
        if (t->step_item.count != 150)
          {
            return false;
          }

        g_now += 20;                /* Past midnight */
        return true;

      case 6:
        if (t->step_item.count != 0 || t->mo.steps.day != 20406)
          {
            return false;
          }

        say(t, MOTION_SENSOR_STEPS, 157, 0, 0, 0);
        return true;

      case 7:
        if (t->step_item.count != 7)
          {
            return false;
          }

        assert_int_equal(t->step_item.changed, g_now);
        return true;
    }

  return false;
}

/****************************************************************************
 * Name: mot_glitch
 *
 * Description:
 *   The hub failing (not a sensor it lacks) leaves nothing absent: the
 *   sensors are opened again a little later; so too after a read fails.
 *
 ****************************************************************************/

static int opens(FAR struct mot_s *t, int sensor)
{
  int n;

  pthread_mutex_lock(&t->lock);
  n = t->opens[sensor];
  pthread_mutex_unlock(&t->lock);
  return n;
}

static bool mot_glitch(FAR struct mot_s *t)
{
  switch (t->step)
    {
      case 0:
        if (!t->mo.started)
          {
            return false;
          }

        assert_false(is_open(t, MOTION_SENSOR_STEPS));
        mot_abilities(t);
        return true;

      case 1:
        if (!t->answered)
          {
            return false;
          }

        assert_true(t->abilities.steps);
        assert_true(t->abilities.still);
        return true;

      case 2:
        if (!is_open(t, MOTION_SENSOR_STILL))
          {
            return false;
          }

        assert_true(is_open(t, MOTION_SENSOR_STEPS));
        assert_int_equal(t->mo.absent, 0);
        pthread_mutex_lock(&t->lock);
        t->fail_read = BIT(MOTION_SENSOR_STILL);
        pthread_mutex_unlock(&t->lock);
        say(t, MOTION_SENSOR_STILL, 1, 0, 0, 0);
        return true;

      case 3:
        if (opens(t, MOTION_SENSOR_STILL) < 2 ||
            !is_open(t, MOTION_SENSOR_STILL))
          {
            return false;
          }

        assert_int_equal(t->mo.absent, 0);
        return true;
    }

  return false;
}

/****************************************************************************
 * Name: mot_summer
 *
 * Description:
 *   Summer time begun since Time last announced the offset (it announces
 *   none for that): the day turns at the zone's rule's midnight, an hour
 *   before the stale offset's.
 *
 ****************************************************************************/

static bool mot_summer(FAR struct mot_s *t)
{
  switch (t->step)
    {
      case 0:
        if (!t->mo.started)
          {
            return false;
          }

        mot_time_rule(t, PNUT_TIME_INFO_SOURCE_NTP, 3600,
                      "CET-1CEST,M3.5.0,M10.5.0/3");
        say(t, MOTION_SENSOR_STEPS, 100, 0, 0, 0);
        return true;

      case 1:
        if (t->mo.steps.count != 100 || t->mo.steps.day != SUMMER_DAY)
          {
            return false;
          }

        g_now += 20;                /* Past midnight in summer time */
        return true;

      case 2:
        if (t->mo.steps.day != SUMMER_DAY + 1)
          {
            return false;
          }

        assert_int_equal(t->mo.steps.count, 0);
        return true;
    }

  return false;
}

/****************************************************************************
 * Name: mot_activities
 ****************************************************************************/

static bool mot_activities(FAR struct mot_s *t)
{
  switch (t->step)
    {
      case 0:
        if (!t->mo.started)
          {
            return false;
          }

        say(t, MOTION_SENSOR_ACTIVITY, MOTION_STARTED(ACT(WALKING)), 0, 0,
            0);
        return true;

      case 1:
        if (t->mo.activity != ACT(WALKING))
          {
            return false;
          }

        mot_activity(t);
        return true;

      case 2:
        if (!t->answered)
          {
            return false;
          }

        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->act_out.kind, ACT(WALKING));
        assert_int_equal(t->act_out.since, g_now);
        mot_follow_activity(t);
        return true;

      case 3:
        if (t->items < 1)
          {
            return false;
          }

        assert_int_equal(t->act_item.kind, ACT(WALKING));
        say(t, MOTION_SENSOR_ACTIVITY,
            MOTION_ENDED(ACT(WALKING)) | MOTION_STARTED(ACT(STILL)) |
            MOTION_STARTED(ACT(VEHICLE)), 0, 0, 0);
        return true;

      case 4:
        if (t->act_item.kind != ACT(VEHICLE))
          {
            return false;
          }

        say(t, MOTION_SENSOR_ACTIVITY, MOTION_ENDED(ACT(STILL)), 0, 0, 0);
        say(t, MOTION_SENSOR_ACTIVITY, MOTION_ENDED(ACT(VEHICLE)), 0, 0,
            0);
        return true;

      case 5:
        if (t->act_item.kind != ACT(UNKNOWN))
          {
            return false;
          }

        assert_int_equal(t->items, 3);
        return true;
    }

  return false;
}

/****************************************************************************
 * Name: mot_settings
 *
 * Description:
 *   Gestures while motion.wake is on; steps and activity off with
 *   motion.steps, which ends who follows, and back on.
 *
 ****************************************************************************/

static bool mot_settings(FAR struct mot_s *t)
{
  switch (t->step)
    {
      case 0:
        if (!t->mo.started)
          {
            return false;
          }

        mot_follow_steps(t);
        say(t, MOTION_SENSOR_PICKUP, 1, 0, 0, 0);
        say(t, MOTION_SENSOR_GLANCE, 1, 0, 0, 0);
        return true;

      case 1:
        if (t->items < 1 || t->gestures < 2)
          {
            return false;
          }

        assert_int_equal(t->gesture.kind, PNUT_MOTION_GESTURE_KIND_GLANCE);
        mot_set(t, "steps", false);
        return true;

      case 2:
        if (!t->set_done || is_open(t, MOTION_SENSOR_STEPS) ||
            is_open(t, MOTION_SENSOR_ACTIVITY) || t->ended == 0)
          {
            return false;
          }

        assert_int_equal(t->ended, PNUT_STATUS_UNAVAILABLE);
        mot_steps(t);
        return true;

      case 3:
        if (!t->answered)
          {
            return false;
          }

        assert_int_equal(t->status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(t->code, PNUT_MOTION_ERROR_CODE_OFF);
        mot_set(t, "wake", false);
        return true;

      case 4:
        if (!t->set_done || is_open(t, MOTION_SENSOR_PICKUP) ||
            is_open(t, MOTION_SENSOR_GLANCE))
          {
            return false;
          }

        assert_true(is_open(t, MOTION_SENSOR_STILL));
        mot_set(t, "steps", true);
        return true;

      case 5:
        if (!is_open(t, MOTION_SENSOR_STEPS) ||
            !is_open(t, MOTION_SENSOR_ACTIVITY))
          {
            return false;
          }

        assert_int_equal(t->opens[MOTION_SENSOR_STEPS], 2);
        assert_false(is_open(t, MOTION_SENSOR_PICKUP));
        return true;
    }

  return false;
}

/****************************************************************************
 * Name: mot_nohub
 ****************************************************************************/

static bool mot_nohub(FAR struct mot_s *t)
{
  switch (t->step)
    {
      case 0:
        if (!t->mo.started)
          {
            return false;
          }

        mot_abilities(t);
        return true;

      case 1:
        if (!t->answered)
          {
            return false;
          }

        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_false(t->abilities.still || t->abilities.facing ||
                     t->abilities.steps || t->abilities.activity ||
                     t->abilities.picked_up || t->abilities.glance);
        mot_steps(t);
        return true;

      case 2:
        if (!t->answered)
          {
            return false;
          }

        assert_int_equal(t->code, PNUT_MOTION_ERROR_CODE_NOT_ABLE);
        assert_int_equal(t->info.movement, MOVEMENT(UNKNOWN));
        assert_int_equal(t->info.facing, FACING(UNKNOWN));
        assert_false(t->mo.job);
        return true;
    }

  return false;
}

/****************************************************************************
 * Name: mot_moves
 *
 * Description:
 *   A shake: nothing counted while the device lies still or is turned over,
 *   nor for a knock; then the time it is shaken, the time between two turns
 *   too, without the pause in the middle; at most four items a second, and
 *   the newest to a caller that had no credit.  Another shake, asked for as
 *   soon as this one is given up, begins at nothing.
 *
 ****************************************************************************/

static bool mot_moves(FAR struct mot_s *t)
{
  FAR struct shake_s *shake = &t->shakes[0];

  switch (t->step)
    {
      case 0:
        if (!t->mo.started)
          {
            return false;
          }

        mot_shake(t, 0);
        return true;

      case 1:
        if (!shake->answered)
          {
            return false;
          }

        assert_int_equal(shake->status, PNUT_STATUS_OK);
        assert_true(is_open(t, MOTION_SENSOR_ACCEL));
        assert_int_equal(t->interval[MOTION_SENSOR_ACCEL], MOTION_SHAKE_MS);
        t->from = mono_ms();
        t->hand = HAND_REST;
        return true;

      case 2:
        if (mono_ms() < t->from + 400)
          {
            return false;
          }

        say(t, MOTION_SENSOR_ACCEL, 0, 0, 0, 2.5f * G);
        t->seen = shake->items;
        return true;

      case 3:
        if (shake->items < t->seen + 3)
          {
            return false;
          }

        /* A knock is no movement, and does not start the rest again */

        assert_int_equal(shake->item.moved_ms, 0);
        t->moved = mono_ms() - t->from;
        assert_in_range(shake->item.still_ms, t->moved - 200,
                        t->moved + 200);
        t->from     = mono_ms();
        t->readings = 0;
        t->hand     = HAND_SHAKE;
        t->seen     = shake->items;
        return true;

      case 4:
        if (mono_ms() < t->from + 1000)
          {
            return false;
          }

        /* What the last item said, up to 250 ms ago */

        t->hand  = HAND_REST;
        t->moved = mono_ms() - t->from;
        assert_in_range(shake->item.moved_ms, t->moved - 500, t->moved);
        assert_int_equal(shake->item.still_ms, 0);
        assert_in_range(shake->items - t->seen, 3, 5);
        t->from = mono_ms();
        return true;

      case 5:
        if (mono_ms() < t->from + 1000)
          {
            return false;
          }

        /* The last turn was up to 100 ms before the rest */

        assert_in_range(shake->item.moved_ms, t->moved - 200, t->moved);
        assert_in_range(shake->item.still_ms, 600, 1300);
        t->moved    = shake->item.moved_ms;
        t->from     = mono_ms();
        t->readings = 0;
        t->hand     = HAND_SHAKE;
        return true;

      case 6:
        if (mono_ms() < t->from + 600)
          {
            return false;
          }

        t->hand = HAND_NONE;      /* A silent sensor: still */
        t->to   = mono_ms();
        return true;

      case 7:
        if (mono_ms() < t->to + 800)
          {
            return false;
          }

        t->moved += t->to - t->from;
        assert_in_range(shake->item.moved_ms, t->moved - 200, t->moved);
        assert_in_range(shake->item.still_ms, 500, 1100);

        /* The credit given back for the next item is its last */

        shake->hold = true;
        t->seen     = shake->items;
        t->from     = mono_ms();
        return true;

      case 8:
        if (mono_ms() < t->from + 800)
          {
            return false;
          }

        assert_int_equal(shake->items, t->seen + 1);
        assert_int_equal(pnut_motion_shake_credit(shake->client,
                                                  shake->stream, 1), 0);
        return true;

      case 9:
        if (shake->items == t->seen + 1)
          {
            return false;
          }

        assert_true(shake->item.still_ms > 1300);
        assert_int_equal(shake->ended, 0);
        mot_shake_cancel(shake);
        mot_shake(t, 0);
        return true;

      case 10:
        if (shake->items < 1)
          {
            return false;
          }

        /* Too early to say that it is still: both 0 (motion.proto) */

        assert_int_equal(shake->status, PNUT_STATUS_OK);
        assert_int_equal(shake->item.moved_ms, 0);
        assert_int_equal(shake->first.moved_ms, 0);
        assert_int_equal(shake->first.still_ms, 0);
        return true;
    }

  return false;
}

/****************************************************************************
 * Name: mot_hides
 *
 * Description:
 *   While the owner shakes the device, the topic says unknown, once, and
 *   who follows steps or the activity hears nothing; who asks is told what
 *   was known before.  Right after, all of it as it is by then, and the
 *   facing read anew.
 *
 ****************************************************************************/

static bool mot_hides(FAR struct mot_s *t)
{
  FAR struct shake_s *shake = &t->shakes[0];

  switch (t->step)
    {
      case 0:
        if (!t->mo.started || !is_open(t, MOTION_SENSOR_ACCEL))
          {
            return false;
          }

        say_accel(t, 0, 0, G);
        say(t, MOTION_SENSOR_MOVING, 1, 0, 0, 0);
        say(t, MOTION_SENSOR_STEPS, 10, 0, 0, 0);
        return true;

      case 1:
        if (t->info.facing != FACING(UP) || t->mo.steps.count != 10 ||
            t->info.movement != MOVEMENT(MOVING))
          {
            return false;
          }

        mot_follow_activity(t);
        mot_follow_steps(t);
        return true;

      case 2:
        if (t->items < 2)
          {
            return false;
          }

        assert_int_equal(t->step_item.count, 10);
        mot_shake(t, 0);
        return true;

      case 3:
        if (!shake->answered || t->info.movement != MOVEMENT(UNKNOWN))
          {
            return false;
          }

        assert_int_equal(shake->status, PNUT_STATUS_OK);
        assert_int_equal(t->info.facing, FACING(UNKNOWN));
        t->seen     = t->infos;
        t->gestures = 0;
        say(t, MOTION_SENSOR_STILL, 1, 0, 0, 0);
        say(t, MOTION_SENSOR_TILT, 1, 0, 0, 0);
        say(t, MOTION_SENSOR_PICKUP, 1, 0, 0, 0);
        say(t, MOTION_SENSOR_GLANCE, 1, 0, 0, 0);
        say(t, MOTION_SENSOR_STEPS, 40, 0, 0, 0);
        say(t, MOTION_SENSOR_ACTIVITY, MOTION_STARTED(ACT(WALKING)), 0, 0,
            0);
        t->hand = HAND_SHAKE;
        t->from = mono_ms();
        mot_steps(t);
        return true;

      case 4:
        if (!t->answered || mono_ms() < t->from + 400)
          {
            return false;
          }

        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->steps_out.count, 10);
        t->hand = HAND_NONE;
        mot_activity(t);
        return true;

      case 5:
        if (!t->answered)
          {
            return false;
          }

        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->act_out.kind, ACT(UNKNOWN));
        assert_int_equal(t->mo.steps.count, 40);
        assert_int_equal(t->infos, t->seen);
        assert_int_equal(t->gestures, 0);
        assert_int_equal(t->items, 2);

        /* Another one, who follows from now on, waits too */

        mot_follow_steps(t);
        t->from = mono_ms();
        return true;

      case 6:
        if (!t->answered || mono_ms() < t->from + 200)
          {
            return false;
          }

        assert_int_equal(t->status, PNUT_STATUS_OK);
        assert_int_equal(t->items, 0);
        mot_shake_cancel(shake);
        return true;

      case 7:
        if (t->infos == t->seen || t->items < 3 ||
            t->interval[MOTION_SENSOR_ACCEL] == MOTION_SHAKE_MS)
          {
            return false;
          }

        assert_int_equal(t->info.movement, MOVEMENT(STILL));
        assert_int_equal(t->info.facing, FACING(UNKNOWN));
        assert_int_equal(t->step_item.count, 40);
        assert_int_equal(t->act_item.kind, ACT(WALKING));
        assert_int_equal(t->items, 3);
        assert_true(is_open(t, MOTION_SENSOR_ACCEL));
        say_accel(t, 0, 0, -G);
        say(t, MOTION_SENSOR_PICKUP, 1, 0, 0, 0);
        return true;

      case 8:
        if (t->info.facing != FACING(DOWN) || t->gestures == 0)
          {
            return false;
          }

        assert_int_equal(t->gestures, 1);
        assert_int_equal(t->info.movement, MOVEMENT(STILL));
        assert_false(is_open(t, MOTION_SENSOR_ACCEL));
        assert_null(t->mo.shake.timer);

        /* Once more, and the hub says nothing meanwhile */

        mot_shake(t, 0);
        return true;

      case 9:
        if (shake->items < 1)
          {
            return false;
          }

        mot_shake_cancel(shake);
        return true;

      case 10:
        if (t->info.movement != MOVEMENT(STILL))
          {
            return false;
          }

        assert_int_equal(t->info.facing, FACING(UNKNOWN));
        assert_true(is_open(t, MOTION_SENSOR_ACCEL));
        say_accel(t, 0, G, 0);
        return true;

      case 11:
        return t->info.facing == FACING(UPRIGHT) &&
               !is_open(t, MOTION_SENSOR_ACCEL);
    }

  return false;
}

/****************************************************************************
 * Name: mot_unable, mot_breaks
 *
 * Description:
 *   No accelerometer: not able.  One that does not open: not able, until
 *   it works again; one that fails in the middle ends the shake.
 *
 ****************************************************************************/

static bool mot_unable(FAR struct mot_s *t)
{
  FAR struct shake_s *shake = &t->shakes[0];

  switch (t->step)
    {
      case 0:
        if (!t->mo.started)
          {
            return false;
          }

        mot_shake(t, 0);
        return true;

      case 1:
        if (!shake->answered)
          {
            return false;
          }

        assert_int_equal(shake->status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(shake->code, PNUT_MOTION_ERROR_CODE_NOT_ABLE);

        /* The rest goes on */

        say(t, MOTION_SENSOR_MOVING, 1, 0, 0, 0);
        return true;

      case 2:
        return t->info.movement == MOVEMENT(MOVING);
    }

  return false;
}

static bool mot_breaks(FAR struct mot_s *t)
{
  FAR struct shake_s *shake = &t->shakes[0];

  switch (t->step)
    {
      case 0:
        if (!t->mo.started || !is_open(t, MOTION_SENSOR_ACCEL))
          {
            return false;
          }

        say_accel(t, 0, 0, G);
        say(t, MOTION_SENSOR_MOVING, 1, 0, 0, 0);
        return true;

      case 1:
        if (is_open(t, MOTION_SENSOR_ACCEL) ||
            t->info.movement != MOVEMENT(MOVING))
          {
            return false;
          }

        pthread_mutex_lock(&t->lock);
        t->fail_open = BIT(MOTION_SENSOR_ACCEL);
        pthread_mutex_unlock(&t->lock);
        mot_shake(t, 0);
        return true;

      case 2:
        if (!shake->answered)
          {
            return false;
          }

        assert_int_equal(shake->status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(shake->code, PNUT_MOTION_ERROR_CODE_NOT_ABLE);
        assert_int_equal(t->info.movement, MOVEMENT(MOVING));

        /* The hub is left alone for a while: not able meanwhile */

        t->seen = 0;
        mot_shake(t, 0);
        return true;

      case 3:
        if (!shake->answered)
          {
            return false;
          }

        if (shake->status != PNUT_STATUS_OK)
          {
            assert_int_equal(shake->code, PNUT_MOTION_ERROR_CODE_NOT_ABLE);
            t->seen++;
            mot_shake(t, 0);
            return false;
          }

        assert_true(t->seen > 0);
        assert_int_equal(opens(t, MOTION_SENSOR_ACCEL), 2);
        pthread_mutex_lock(&t->lock);
        t->fail_read = BIT(MOTION_SENSOR_ACCEL);
        pthread_mutex_unlock(&t->lock);
        say(t, MOTION_SENSOR_ACCEL, 0, 0, 0, G);
        return true;

      case 4:
        if (shake->ended == 0 || t->info.movement != MOVEMENT(MOVING))
          {
            return false;
          }

        assert_int_equal(shake->ended, PNUT_STATUS_UNAVAILABLE);
        return true;
    }

  return false;
}

/****************************************************************************
 * Name: mot_alone
 *
 * Description:
 *   One at a time: another is refused, until the first one's caller goes,
 *   which ends it at once, not with the item that finds nobody there; so
 *   too one whose caller goes before the hub was looked at.
 *
 ****************************************************************************/

static bool mot_alone(FAR struct mot_s *t)
{
  FAR struct shake_s *shake = &t->shakes[1];

  switch (t->step)
    {
      case 0:
        assert_false(t->mo.started);
        mot_shake(t, 0);
        t->seen = 0;
        return true;

      case 1:

        /* Both wait for the hub, the system UI's first */

        if (++t->seen == 3)
          {
            mot_shake(t, 1);
          }

        if (t->seen < 6)
          {
            return false;
          }

        assert_false(t->shakes[0].answered || shake->answered);
        mot_gate(t, false);
        return true;

      case 2:
        if (!t->shakes[0].answered || !shake->answered)
          {
            return false;
          }

        assert_int_equal(t->shakes[0].status, PNUT_STATUS_OK);
        assert_int_equal(shake->status, PNUT_STATUS_BUSY);
        assert_int_equal(shake->code, PNUT_MOTION_ERROR_CODE_BUSY);
        assert_int_equal(t->info.movement, MOVEMENT(UNKNOWN));
        say(t, MOTION_SENSOR_MOVING, 1, 0, 0, 0);
        t->seen = 0;
        return true;

      case 3:
        if (++t->seen < 5)
          {
            return false;
          }

        /* The first goes on */

        assert_int_equal(t->shakes[0].ended, 0);
        assert_int_equal(t->info.movement, MOVEMENT(UNKNOWN));
        t->seen = t->shakes[0].items;
        return true;

      case 4:
        if (t->shakes[0].items == t->seen)
          {
            return false;
          }

        mot_ui_goes(t);             /* The next item: in 250 ms */
        t->seen = 0;
        return true;

      case 5:
        if (++t->seen < 3)
          {
            return false;
          }

        assert_int_equal(t->mo.shake.state, MOTION_SHAKE_NONE);
        return true;

      case 6:
        if (t->info.movement != MOVEMENT(MOVING))
          {
            return false;
          }

        mot_shake(t, 1);
        return true;

      case 7:
        if (!shake->answered || shake->items < 1)
          {
            return false;
          }

        assert_int_equal(shake->status, PNUT_STATUS_OK);
        mot_shake_cancel(shake);
        return true;

      case 8:
        if (t->info.movement != MOVEMENT(MOVING) ||
            !is_open(t, MOTION_SENSOR_ACCEL))
          {
            return false;
          }

        say_accel(t, 0, 0, G);
        return true;

      case 9:
        return !is_open(t, MOTION_SENSOR_ACCEL);
    }

  return false;
}

/* A caller gone while its shake waits for the hub: nothing is left of it */

static bool mot_leaves(FAR struct mot_s *t)
{
  FAR struct shake_s *shake = &t->shakes[1];

  switch (t->step)
    {
      case 0:
        assert_false(t->mo.started);
        mot_shake(t, 0);
        t->seen = 0;
        return true;

      case 1:
        if (++t->seen < 5)
          {
            return false;
          }

        mot_ui_goes(t);
        return true;

      case 2:
        mot_gate(t, false);
        return true;

      case 3:
        if (!t->mo.started || !is_open(t, MOTION_SENSOR_ACCEL))
          {
            return false;
          }

        say(t, MOTION_SENSOR_MOVING, 1, 0, 0, 0);
        return true;

      case 4:
        if (t->info.movement != MOVEMENT(MOVING))
          {
            return false;
          }

        mot_shake(t, 1);
        return true;

      case 5:
        if (!shake->answered)
          {
            return false;
          }

        assert_int_equal(shake->status, PNUT_STATUS_OK);
        return true;
    }

  return false;
}

/****************************************************************************
 * Name: mot_allowed
 *
 * Description:
 *   A program without the permission is denied, and disturbs nobody; one
 *   that cannot be told apart yet is not let in either; the developer's
 *   shell may.
 *
 ****************************************************************************/

static bool mot_allowed(FAR struct mot_s *t)
{
  FAR struct shake_s *shake = &t->shakes[0];

  switch (t->step)
    {
      case 0:
        if (!t->mo.started || !is_open(t, MOTION_SENSOR_ACCEL))
          {
            return false;
          }

        say_accel(t, 0, 0, G);
        say(t, MOTION_SENSOR_MOVING, 1, 0, 0, 0);
        return true;

      case 1:
        if (is_open(t, MOTION_SENSOR_ACCEL) ||
            t->info.movement != MOVEMENT(MOVING))
          {
            return false;
          }

        t->seen   = t->infos;
        t->denied = true;
        mot_shake(t, 0);
        return true;

      case 2:
        if (!shake->answered)
          {
            return false;
          }

        assert_int_equal(shake->status, PNUT_STATUS_DENIED);
        t->who_status = PNUT_STATUS_NOTFOUND;
        mot_shake(t, 0);
        return true;

      case 3:
        if (!shake->answered)
          {
            return false;
          }

        assert_int_equal(shake->status, PNUT_STATUS_DENIED);
        t->who_status = PNUT_STATUS_UNAVAILABLE;
        mot_shake(t, 0);
        return true;

      case 4:
        if (!shake->answered)
          {
            return false;
          }

        assert_int_equal(shake->status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(shake->code, PNUT_MOTION_ERROR_CODE_NONE);
        assert_int_equal(t->asked, 3);
        assert_int_equal(opens(t, MOTION_SENSOR_ACCEL), 1);
        assert_int_equal(t->infos, t->seen);
        t->who_status = PNUT_STATUS_OK;
        t->denied     = false;
        t->shell      = true;
        mot_shake(t, 0);
        return true;

      case 5:
        if (!shake->answered)
          {
            return false;
          }

        assert_int_equal(shake->status, PNUT_STATUS_OK);
        return true;
    }

  return false;
}

/****************************************************************************
 * Name: mot_settled
 *
 * Description:
 *   The first two steps of the cases below: the facing told, the device
 *   moving, the accelerometer off.
 *
 ****************************************************************************/

static bool mot_settled(FAR struct mot_s *t)
{
  if (t->step == 0)
    {
      if (!t->mo.started || !is_open(t, MOTION_SENSOR_ACCEL))
        {
          return false;
        }

      say_accel(t, 0, 0, G);
      say(t, MOTION_SENSOR_MOVING, 1, 0, 0, 0);
      return true;
    }

  return !is_open(t, MOTION_SENSOR_ACCEL) &&
         t->info.facing == FACING(UP) &&
         t->info.movement == MOVEMENT(MOVING);
}

/****************************************************************************
 * Name: mot_crowd
 *
 * Description:
 *   A program that asks many times at once keeps nobody else out, whatever
 *   Service states takes to tell that it may not: it is asked about once,
 *   for its newest call.
 *
 ****************************************************************************/

static bool mot_crowd(FAR struct mot_s *t)
{
  FAR struct shake_s *shake = &t->shakes[0];
  int i;

  switch (t->step)
    {
      case 0:
        if (!t->mo.started)
          {
            return false;
          }

        t->hold_who = true;
        for (i = 1; i < SHAKES; i++)
          {
            mot_shake(t, i);
          }

        t->seen = 0;
        return true;

      case 1:
        if (t->nwho < 1 || ++t->seen < 3)
          {
            return false;
          }

        mot_shake(t, 0);
        t->seen = 0;
        return true;

      case 2:
        if (++t->seen < 3)
          {
            return false;
          }

        assert_false(shake->answered);
        assert_int_equal(t->nwho, 2);
        fake_say_who(t, &t->who[1], true);
        return true;

      case 3:
        if (!shake->answered)
          {
            return false;
          }

        assert_int_equal(shake->status, PNUT_STATUS_OK);
        for (i = 1; i < SHAKES - 1; i++)
          {
            assert_int_equal(t->shakes[i].status, PNUT_STATUS_BUSY);
            assert_int_equal(t->shakes[i].code,
                             PNUT_MOTION_ERROR_CODE_BUSY);
          }

        assert_false(t->shakes[i].answered);
        fake_say_who(t, &t->who[0], false);
        return true;

      case 4:
        if (!t->shakes[SHAKES - 1].answered)
          {
            return false;
          }

        assert_int_equal(t->shakes[SHAKES - 1].status,
                         PNUT_STATUS_DENIED);
        assert_int_equal(shake->ended, 0);
        return true;
    }

  return false;
}

/****************************************************************************
 * Name: mot_again
 *
 * Description:
 *   A shake given up before its answer, and asked for again at once: the
 *   newer has it, while Service states is asked and while the sensor is
 *   being opened; and once the older is open too, since its caller may have
 *   given it up without the word having come.  Another program is refused.
 *
 ****************************************************************************/

static bool mot_again(FAR struct mot_s *t)
{
  FAR struct shake_s *shake = &t->shakes[0];

  switch (t->step)
    {
      case 0:
      case 1:
        return mot_settled(t);

      case 2:
        mot_gate(t, true);
        t->hold_who = true;
        mot_shake(t, 0);
        return true;

      case 3:
        if (t->nwho < 1)
          {
            return false;
          }

        mot_shake_cancel(shake);
        mot_shake(t, 0);
        t->seen = 0;
        return true;

      case 4:
        if (++t->seen < 3)
          {
            return false;
          }

        assert_int_equal(t->nwho, 1);
        t->hold_who = false;
        fake_say_who(t, &t->who[0], true);
        return true;

      case 5:
        if (t->mo.shake.state != MOTION_SHAKE_OPENING)
          {
            return false;
          }

        assert_false(shake->answered);
        mot_shake_cancel(shake);
        mot_shake(t, 0);
        mot_shake(t, 1);
        return true;

      case 6:
        if (!t->shakes[1].answered)
          {
            return false;
          }

        assert_int_equal(t->shakes[1].status, PNUT_STATUS_BUSY);
        assert_int_equal(t->shakes[1].code, PNUT_MOTION_ERROR_CODE_BUSY);
        assert_false(shake->answered);
        mot_gate(t, false);
        return true;

      case 7:
        if (shake->items < 1)
          {
            return false;
          }

        assert_int_equal(shake->status, PNUT_STATUS_OK);
        assert_int_equal(t->info.movement, MOVEMENT(UNKNOWN));
        assert_int_equal(shake->ended, 0);

        /* The older's end comes to the same place as the newer's answer */

        mot_shake(t, 0);
        return true;

      case 8:
        if (shake->ended == 0 || !shake->answered)
          {
            return false;
          }

        assert_int_equal(shake->ended, PNUT_STATUS_BUSY);
        assert_int_equal(shake->status, PNUT_STATUS_OK);
        shake->items = 0;
        return true;

      case 9:
        if (shake->items < 2)
          {
            return false;
          }

        assert_int_equal(t->mo.shake.state, MOTION_SHAKE_ON);
        assert_int_equal(t->info.movement, MOVEMENT(UNKNOWN));
        assert_int_equal(t->interval[MOTION_SENSOR_ACCEL], MOTION_SHAKE_MS);
        return true;
    }

  return false;
}

/****************************************************************************
 * Name: mot_gone
 *
 * Description:
 *   A caller that goes before its shake begins leaves no trace: nothing on
 *   the topic, the accelerometer off, not opened at all for one that went
 *   while Service states was asked; and it is in nobody's way.
 *
 ****************************************************************************/

static bool mot_gone(FAR struct mot_s *t)
{
  switch (t->step)
    {
      case 0:
      case 1:
        return mot_settled(t);

      case 2:
        t->seen     = t->infos;
        t->hold_who = true;
        mot_shake(t, 0);
        return true;

      case 3:
        if (t->nwho < 1)
          {
            return false;
          }

        mot_ui_goes(t);
        t->moved = 0;
        return true;

      case 4:
        if (++t->moved == 3)
          {
            fake_say_who(t, &t->who[0], true);
          }

        if (t->moved < 8)
          {
            return false;
          }

        assert_int_equal(opens(t, MOTION_SENSOR_ACCEL), 1);
        t->hold_who = false;
        mot_gate(t, true);
        mot_ui_comes(t);
        return true;

      case 5:
        mot_shake(t, 0);
        return true;

      case 6:
        if (t->mo.shake.state != MOTION_SHAKE_OPENING)
          {
            return false;
          }

        mot_ui_goes(t);
        mot_gate(t, false);
        return true;

      case 7:
        if (t->mo.shake.state != MOTION_SHAKE_NONE)
          {
            return false;
          }

        assert_int_equal(opens(t, MOTION_SENSOR_ACCEL), 2);
        assert_false(is_open(t, MOTION_SENSOR_ACCEL));
        assert_null(t->mo.shake.timer);
        t->moved = 0;
        return true;

      case 8:
        if (++t->moved < 3)
          {
            return false;
          }

        assert_int_equal(t->infos, t->seen);
        mot_gate(t, true);
        mot_ui_comes(t);
        return true;

      case 9:
        mot_shake(t, 0);
        return true;

      case 10:
        if (t->mo.shake.state != MOTION_SHAKE_OPENING)
          {
            return false;
          }

        mot_ui_goes(t);
        t->moved = 0;
        return true;

      case 11:
        if (++t->moved == 3)
          {
            mot_shake(t, 1);
          }

        if (t->moved < 8)
          {
            return false;
          }

        assert_false(t->shakes[1].answered);
        mot_gate(t, false);
        return true;

      case 12:
        if (!t->shakes[1].answered)
          {
            return false;
          }

        assert_int_equal(t->shakes[1].status, PNUT_STATUS_OK);
        return true;
    }

  return false;
}

/****************************************************************************
 * Name: mot_unsaid
 *
 * Description:
 *   Service states that never answers: the caller hears so before its own
 *   time is over, and may ask again.
 *
 ****************************************************************************/

static bool mot_unsaid(FAR struct mot_s *t)
{
  FAR struct shake_s *shake = &t->shakes[0];

  switch (t->step)
    {
      case 0:
        if (!t->mo.started)
          {
            return false;
          }

        t->hold_who = true;
        mot_shake(t, 0);
        return true;

      case 1:
        if (!shake->answered)
          {
            return false;
          }

        assert_int_equal(t->nwho, 1);
        assert_int_equal(shake->status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(shake->code, PNUT_MOTION_ERROR_CODE_NONE);
        t->hold_who = false;
        mot_shake(t, 0);
        return true;

      case 2:
        if (!shake->answered)
          {
            return false;
          }

        assert_int_equal(shake->status, PNUT_STATUS_OK);
        return true;
    }

  return false;
}

/****************************************************************************
 * Name: mot_busy
 *
 * Description:
 *   A shake asked for while the steps are saved, and the hub fails before
 *   that is done: not able, at once, not when the hub is tried again.
 *
 ****************************************************************************/

static bool mot_busy(FAR struct mot_s *t)
{
  FAR struct shake_s *shake = &t->shakes[0];

  switch (t->step)
    {
      case 0:
      case 1:
        return mot_settled(t);

      case 2:
        mot_hold_save(t);
        say(t, MOTION_SENSOR_STEPS, 5, 0, 0, 0);
        return true;

      case 3:
        if (!t->mo.job_save)
          {
            return false;
          }

        mot_shake(t, 0);
        return true;

      case 4:
        if (t->mo.shake.state != MOTION_SHAKE_OPENING)
          {
            return false;
          }

        pthread_mutex_lock(&t->lock);
        t->fail_read = BIT(MOTION_SENSOR_TILT);
        pthread_mutex_unlock(&t->lock);
        say(t, MOTION_SENSOR_TILT, 1, 0, 0, 0);
        return true;

      case 5:
        if (is_open(t, MOTION_SENSOR_TILT))
          {
            return false;
          }

        assert_true(t->mo.job_save);
        assert_false(shake->answered);
        mot_let_save(t);
        return true;

      case 6:
        if (!shake->answered)
          {
            return false;
          }

        assert_int_equal(shake->status, PNUT_STATUS_UNAVAILABLE);
        assert_int_equal(shake->code, PNUT_MOTION_ERROR_CODE_NOT_ABLE);
        return true;
    }

  return false;
}

/****************************************************************************
 * Name: mot_lasts
 *
 * Description:
 *   A shake that its caller never ends is ended for it, as one that is over,
 *   not one that failed, and with all that was told till then.  The same
 *   caller may have another at once, which counts from nothing; and one that
 *   gives no credit any more, as a program that hangs, does not keep the
 *   sensor on.
 *
 ****************************************************************************/

static bool mot_lasts(FAR struct mot_s *t)
{
  FAR struct shake_s *shake = &t->shakes[0];

  switch (t->step)
    {
      case 0:
        if (!t->mo.started)
          {
            return false;
          }

        say(t, MOTION_SENSOR_STILL, 1, 0, 0, 0);
        return true;

      case 1:
        if (t->info.movement != MOVEMENT(STILL))
          {
            return false;
          }

        t->hand = HAND_SHAKE;
        t->from = mono_ms();
        mot_shake(t, 0);
        return true;

      case 2:
        if (shake->ended == 0)
          {
            return false;
          }

        assert_int_equal(shake->status, PNUT_STATUS_OK);
        assert_int_equal(shake->ended, PNUT_STATUS_ENDED);
        t->to = mono_ms();
        assert_in_range(t->to - t->from, g_shake_ms, g_shake_ms + 1000);
        assert_in_range(shake->item.moved_ms, g_shake_ms - 300,
                        t->to - t->from);
        assert_int_equal(t->mo.shake.state, MOTION_SHAKE_NONE);
        assert_null(t->mo.shake.timer);
        mot_shake(t, 0);
        shake->hold = true;
        return true;

      case 3:
        if (shake->items < 1)
          {
            return false;
          }

        assert_int_equal(shake->status, PNUT_STATUS_OK);
        assert_true(shake->item.moved_ms < 400);
        assert_int_equal(t->info.movement, MOVEMENT(UNKNOWN));
        return true;

      case 4:
        if (shake->ended == 0)
          {
            return false;
          }

        assert_int_equal(shake->ended, PNUT_STATUS_ENDED);
        assert_int_equal(shake->items, 1);
        t->hand = HAND_REST;
        return true;

      case 5:
        return t->info.movement == MOVEMENT(STILL) &&
               !is_open(t, MOTION_SENSOR_ACCEL);
    }

  return false;
}

/****************************************************************************
 * Name: mot_stops
 *
 * Description:
 *   Motion stops while the device is shaken: its caller hears that it
 *   ended, and nothing stays on.
 *
 ****************************************************************************/

static bool mot_stops(FAR struct mot_s *t)
{
  FAR struct shake_s *shake = &t->shakes[0];
  int s;

  switch (t->step)
    {
      case 0:
        if (!t->mo.started)
          {
            return false;
          }

        mot_shake(t, 0);
        return true;

      case 1:
        if (shake->items < 1)
          {
            return false;
          }

        assert_int_equal(shake->ended, 0);
        t->stopped           = true;
        t->mo.module.started = false;
        t->mo.module.stop(&t->mo.module, t->loop);
        assert_null(t->mo.shake.timer);
        for (s = 0; s < MOTION_NSENSORS; s++)
          {
            assert_false(is_open(t, s));
          }

        return true;

      case 2:
        if (shake->ended == 0)
          {
            return false;
          }

        assert_int_equal(shake->ended, PNUT_STATUS_UNAVAILABLE);
        return true;
    }

  return false;
}

/****************************************************************************
 * Name: mot_tick, mot_start, mot_stop, mot_run
 ****************************************************************************/

static void mot_tick(FAR struct pnut_loop_s *loop,
                     FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct mot_s *t = arg;

  mot_hand(t);
  if (!t->set_connected || t->step > t->last ||
      (!t->stopped &&
       (!t->connected || (t->ui_open && !t->ui_connected))) ||
      !t->steps(t))
    {
      return;
    }

  if (t->step++ == t->last)
    {
      pnut_loop_stop(loop, 0);
    }
}

static void mot_info(FAR struct pnut_motion_info_reader_s *reader,
                     FAR const pnut_motion_info_t *msg, FAR void *arg)
{
  FAR struct mot_s *t = arg;

  t->info = *msg;
  t->infos++;
}

static void mot_gesture(FAR struct pnut_motion_gesture_reader_s *reader,
                        FAR const pnut_motion_gesture_t *msg, FAR void *arg)
{
  FAR struct mot_s *t = arg;

  t->gesture = *msg;
  t->gestures++;
}

static void mot_connected(FAR struct pnut_motion_client_s *client,
                          bool connected, FAR void *arg)
{
  FAR struct mot_s *t = arg;

  t->connected = connected;
}

static void mot_ui_connected(FAR struct pnut_motion_client_s *client,
                             bool connected, FAR void *arg)
{
  FAR struct mot_s *t = arg;

  t->ui_connected = connected;
}

static void mot_set_connected(FAR struct pnut_settings_client_s *client,
                              bool connected, FAR void *arg)
{
  FAR struct mot_s *t = arg;

  t->set_connected = connected;
}

static int mot_start(FAR struct pnut_module_s *module,
                     FAR struct pnut_loop_s *loop)
{
  FAR struct mot_s *t = (FAR struct mot_s *)
    ((FAR uint8_t *)module - offsetof(struct mot_s, module));

  assert_int_equal(pnut_motion_info_subscribe(loop, mot_info, t,
                                              &t->reader), 0);
  assert_int_equal(pnut_motion_gesture_subscribe(loop, mot_gesture, t,
                                                 &t->greader), 0);
  assert_int_equal(pnut_time_change_advertise(loop, &t->time_pub), 0);
  assert_int_equal(pnut_motion_connect(loop, MOTION_SERVICE, mot_connected,
                                       t, &t->client), 0);
  assert_int_equal(pnut_motion_connect(loop, MOTION_SERVICE,
                                       mot_ui_connected, t, &t->ui), 0);
  t->ui_open = true;
  assert_int_equal(pnut_settings_connect(loop, SETTINGS_SERVICE,
                                         mot_set_connected, t, &t->set), 0);
  assert_int_equal(pnut_timer_start(loop, TICK, TICK, mot_tick, t, NULL),
                   0);
  pnut_module_ready(module);
  return 0;
}

static void mot_stop(FAR struct pnut_module_s *module,
                     FAR struct pnut_loop_s *loop)
{
  FAR struct mot_s *t = (FAR struct mot_s *)
    ((FAR uint8_t *)module - offsetof(struct mot_s, module));

  pnut_motion_info_unsubscribe(&t->reader);
  pnut_motion_gesture_unsubscribe(&t->greader);
  pnut_topic_unadvertise(t->time_pub);
  pnut_motion_disconnect(&t->client);
  if (t->ui_open)
    {
      pnut_motion_disconnect(&t->ui);
    }

  pnut_settings_disconnect(&t->set);
}

/* Service states runs before Motion asks it */

static int mot_states_start(FAR struct pnut_module_s *module,
                            FAR struct pnut_loop_s *loop)
{
  FAR struct mot_s *t = (FAR struct mot_s *)
    ((FAR uint8_t *)module - offsetof(struct mot_s, states_module));

  assert_int_equal(pnut_services_serve(loop, MOTION_STATES, 0, &g_states, t,
                                       &t->states), 0);
  pnut_module_ready(module);
  return 0;
}

static void mot_states_stop(FAR struct pnut_module_s *module,
                            FAR struct pnut_loop_s *loop)
{
  FAR struct mot_s *t = (FAR struct mot_s *)
    ((FAR uint8_t *)module - offsetof(struct mot_s, states_module));

  pnut_services_close(&t->states);
}

static void mot_timeout(FAR struct pnut_loop_s *loop,
                        FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct mot_s *t = arg;

  print_error("Stuck at step %d (answered %d, started %d, items %d, "
              "connected %d %d)\n", t->step, t->answered, t->mo.started,
              t->items, t->connected, t->set_connected);

  /* A sensor held is let go, or the loop would wait for its worker */

  mot_gate(t, false);
  mot_let_save(t);
  pnut_loop_stop(loop, -ETIMEDOUT);
}

/* Motion's settings are the sensors program's */

static int mot_who(FAR void *arg, pid_t pid, FAR const char **programp)
{
  *programp = "sensors";
  return OK;
}

static bool mot_runs(FAR void *arg, FAR const char *program,
                     FAR const char *service)
{
  return strcmp(program, "sensors") == 0;
}

/* Run Motion and the test's steps; fresh, a new directory for its steps
 * and settings, else the last run's
 */

static void mot_run(mot_step_t steps, int last, uint32_t absent, bool fresh)
{
  static const struct settings_limits_s limits =
  {
    .owners   = 4,
    .per_owner = 16,
    .secrets  = 2,
  };

  FAR struct mot_s *t = calloc(1, sizeof(*t));
  struct pnut_loop_config_s config;
  struct settings_config_s sconfig;
  struct motion_config_s mconfig;
  char cmd[96];
  int ret;
  int s;

  assert_non_null(t);
  t->steps     = steps;
  t->last      = last;
  t->absent    = absent;
  t->fail_open = g_fail_open;
  g_fail_open  = 0;
  t->gate      = g_gate;
  g_gate       = false;
  pthread_mutex_init(&t->lock, NULL);
  snprintf(t->dir, sizeof(t->dir), "/tmp/pnut-motion-%d", (int)getpid());
  snprintf(t->sdir, sizeof(t->sdir), "%s/s", t->dir);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", t->dir);
  if (fresh)
    {
      assert_int_equal(system(cmd), 0);
      assert_int_equal(mkdir(t->dir, 0700), 0);
      assert_int_equal(mkdir(t->sdir, 0700), 0);
    }

  pnut_loop_defaults(&config);
  config.rundir  = t->dir;
  config.workers = 1;
  config.jobs    = 2;
  config.fds    += MOTION_NSENSORS + 6;
  config.timers += 8;
  assert_int_equal(pnut_loop_create(&config, &t->loop), 0);

  memset(&sconfig, 0, sizeof(sconfig));
  sconfig.dir    = t->sdir;
  sconfig.limits = limits;
  sconfig.delay  = 20;
  sconfig.who    = mot_who;
  sconfig.runs   = mot_runs;
  settings_init(&t->settings, &sconfig);
  assert_int_equal(pnut_module_add(t->loop, &t->settings.module), 0);

  t->states_module.name  = "states";
  t->states_module.start = mot_states_start;
  t->states_module.stop  = mot_states_stop;
  assert_int_equal(pnut_module_add(t->loop, &t->states_module), 0);

  memset(&mconfig, 0, sizeof(mconfig));
  mconfig.ops     = &g_fake;
  mconfig.arg     = t;
  mconfig.dir     = t->dir;
  mconfig.save_ms = g_save_ms;
  mconfig.retry_ms = g_retry_ms;
  mconfig.shake_ms = g_shake_ms;
  mconfig.now     = fake_now;
  mconfig.services = MOTION_STATES;
  motion_init(&t->mo, &mconfig);
  assert_int_equal(pnut_module_add(t->loop, &t->mo.module), 0);

  t->module.name  = "test";
  t->module.start = mot_start;
  t->module.stop  = mot_stop;
  assert_int_equal(pnut_module_add(t->loop, &t->module), 0);

  pnut_timer_start(t->loop, 10000, 0, mot_timeout, t, NULL);
  ret = pnut_loop_run(t->loop);
  pnut_loop_destroy(t->loop);
  motion_deinit(&t->mo);
  settings_deinit(&t->settings);
  assert_int_equal(ret, 0);
  assert_int_equal(t->step, last + 1);
  for (s = 0; s < MOTION_NSENSORS; s++)
    {
      assert_false(t->opened[s]);
    }

  if (t->save_fd > 0)
    {
      close(t->save_fd);
    }

  pthread_mutex_destroy(&t->lock);
  free(t);
}

static void test_motion_lacks(void **state)
{
  g_now = EVENING;
  mot_run(mot_lacks, 3, BIT(MOTION_SENSOR_ACTIVITY) |
          BIT(MOTION_SENSOR_GLANCE), true);
}

static void test_motion_still(void **state)
{
  g_now = EVENING;
  mot_run(mot_still, 6, 0, true);
}

static void test_motion_steps(void **state)
{
  /* Saved as Motion stops alone */

  g_now     = EVENING;
  g_save_ms = 3600000;
  mot_run(mot_count, 5, 0, true);
  mot_run(mot_recount, 2, 0, false);
  g_save_ms = 100;
}

static void test_motion_midnight(void **state)
{
  g_now = EVENING;
  mot_run(mot_midnight, 7, 0, true);
}

static void test_motion_glitch(void **state)
{
  g_now       = EVENING;
  g_fail_open = BIT(MOTION_SENSOR_STEPS);
  mot_run(mot_glitch, 3, 0, true);
}

static void test_motion_summer(void **state)
{
  g_now = SUMMER_EVENING;
  mot_run(mot_summer, 2, 0, true);
}

static void test_motion_activity(void **state)
{
  g_now = EVENING;
  mot_run(mot_activities, 5, 0, true);
}

static void test_motion_settings(void **state)
{
  g_now = EVENING;
  mot_run(mot_settings, 5, 0, true);
}

static void test_motion_nohub(void **state)
{
  g_now = EVENING;
  mot_run(mot_nohub, 2, BIT(MOTION_NSENSORS) - 1, true);
}

static void test_motion_shake(void **state)
{
  g_now = EVENING;
  mot_run(mot_moves, 10, 0, true);
}

static void test_motion_shake_hidden(void **state)
{
  g_now = EVENING;
  mot_run(mot_hides, 11, 0, true);
}

static void test_motion_shake_unable(void **state)
{
  g_now = EVENING;
  mot_run(mot_unable, 2, BIT(MOTION_SENSOR_ACCEL), true);
  mot_run(mot_breaks, 4, 0, true);
}

static void test_motion_shake_alone(void **state)
{
  g_now  = EVENING;
  g_gate = true;
  mot_run(mot_alone, 9, 0, true);
  g_gate = true;
  mot_run(mot_leaves, 5, 0, true);
}

static void test_motion_shake_allowed(void **state)
{
  g_now = EVENING;
  mot_run(mot_allowed, 5, 0, true);
}

static void test_motion_shake_crowd(void **state)
{
  g_now = EVENING;
  mot_run(mot_crowd, 4, 0, true);
}

static void test_motion_shake_again(void **state)
{
  g_now = EVENING;
  mot_run(mot_again, 9, 0, true);
}

static void test_motion_shake_gone(void **state)
{
  g_now = EVENING;
  mot_run(mot_gone, 12, 0, true);
}

static void test_motion_shake_unsaid(void **state)
{
  g_now = EVENING;
  mot_run(mot_unsaid, 2, 0, true);
}

static void test_motion_shake_busy(void **state)
{
  g_now      = EVENING;
  g_retry_ms = 60000;
  mot_run(mot_busy, 6, 0, true);
  g_retry_ms = 100;
}

static void test_motion_shake_lasts(void **state)
{
  assert_int_equal(MOTION_SHAKE_LIMIT, 2 * 60 * 1000);  /* motion.proto */
  g_now      = EVENING;
  g_shake_ms = 1000;
  mot_run(mot_lasts, 5, 0, true);
  g_shake_ms = 0;
}

static void test_motion_shake_stops(void **state)
{
  g_now = EVENING;
  mot_run(mot_stops, 2, 0, true);
}

static void test_motion_facing(void **state)
{
  assert_int_equal(motion_facing(0, 0, G), FACING(UP));
  assert_int_equal(motion_facing(0.2f, -0.3f, -G), FACING(DOWN));
  assert_int_equal(motion_facing(0, G, 0), FACING(UPRIGHT));
  assert_int_equal(motion_facing(0, -G, 0), FACING(UPRIGHT));
  assert_int_equal(motion_facing(-G, 0, 0.1f), FACING(SIDE));

  /* Held at 45 degrees: the screen's up wins a tie */

  assert_int_equal(motion_facing(0, 0.7071f * G, 0.7071f * G), FACING(UP));

  /* Between three axes, or falling: unknown */

  assert_int_equal(motion_facing(0.55f * G, 0.55f * G, 0.55f * G),
                   FACING(UNKNOWN));
  assert_int_equal(motion_facing(0, 0, 0.1f), FACING(UNKNOWN));
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_motion_facing),
    cmocka_unit_test(test_motion_lacks),
    cmocka_unit_test(test_motion_still),
    cmocka_unit_test(test_motion_steps),
    cmocka_unit_test(test_motion_midnight),
    cmocka_unit_test(test_motion_summer),
    cmocka_unit_test(test_motion_glitch),
    cmocka_unit_test(test_motion_activity),
    cmocka_unit_test(test_motion_settings),
    cmocka_unit_test(test_motion_nohub),
    cmocka_unit_test(test_motion_shake),
    cmocka_unit_test(test_motion_shake_hidden),
    cmocka_unit_test(test_motion_shake_unable),
    cmocka_unit_test(test_motion_shake_alone),
    cmocka_unit_test(test_motion_shake_allowed),
    cmocka_unit_test(test_motion_shake_crowd),
    cmocka_unit_test(test_motion_shake_again),
    cmocka_unit_test(test_motion_shake_gone),
    cmocka_unit_test(test_motion_shake_unsaid),
    cmocka_unit_test(test_motion_shake_busy),
    cmocka_unit_test(test_motion_shake_lasts),
    cmocka_unit_test(test_motion_shake_stops),
  };

  return cmocka_run_group_tests(tests, NULL, NULL);
}
